// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#include "LandscapeCombinator/LandscapeCombination.h"
#include "LandscapeCombinator/LogLandscapeCombinator.h"
#include "LCCommon/LCBlueprintLibrary.h"
#include "SplineImporter/SplineImporter.h"
#include "ConcurrencyHelpers/Concurrency.h"
#include "HeightmapModifier/BlendLandscape.h"
#include "Kismet/GameplayStatics.h"
#include "Modules/ModuleManager.h"

#if WITH_EDITOR
#include "Editor.h"
#include "FileHelpers.h"
#include "Selection.h"
#include "Subsystems/EditorActorSubsystem.h"
#endif

#define LOCTEXT_NAMESPACE "FLandscapeCombinatorModule"

TArray<ILCGenerator*> ALandscapeCombination::GetEnabledGenerators() const
{
	TArray<ILCGenerator*> Result;
	for (const FGeneratorWrapper& GeneratorWrapper : Generators)
	{
		if (!GeneratorWrapper.bIsEnabled) continue;
		if (ILCGenerator* Generator = Cast<ILCGenerator>(GeneratorWrapper.Generator.Get())) Result.Add(Generator);
	}
	return Result;
}

TArray<ILCGenerator*> ALandscapeCombination::ChainGenerators() const
{
	TArray<ILCGenerator*> EnabledGenerators;
	TArray<TWeakObjectPtr<AActor>> Previous = Dependencies;
	for (const FGeneratorWrapper& GeneratorWrapper : Generators)
	{
		ILCGenerator* Generator = Cast<ILCGenerator>(GeneratorWrapper.Generator.Get());
		if (!Generator) continue;
		Generator->Dependencies = GeneratorWrapper.bIsEnabled ? Previous : TArray<TWeakObjectPtr<AActor>>();
		if (!GeneratorWrapper.bIsEnabled) continue;
		EnabledGenerators.Add(Generator);
		if (!bRunGeneratorsConcurrently) Previous.Add(GeneratorWrapper.Generator.Get());
	}
	return EnabledGenerators;
}

void ALandscapeCombination::GenerateInBackground()
{
	for (ILCGenerator* Generator : ChainGenerators()) Generator->GenerateInBackground();
}

void ALandscapeCombination::GetUnreadyAreas(TArray<FVector4d>& OutAreas, const TArray<FLCGenerationPosition>* ExtraPositions)
{
	for (ILCGenerator* Generator : GetEnabledGenerators()) Generator->GetUnreadyAreas(OutAreas, ExtraPositions);
}

uint32 ALandscapeCombination::GetGenerationCount() const
{
	uint32 Count = 0;
	for (const FGeneratorWrapper& GeneratorWrapper : Generators)
	{
		if (ILCGenerator* Generator = Cast<ILCGenerator>(GeneratorWrapper.Generator.Get())) Count += Generator->GetGenerationCount();
	}
	return Count;
}

bool ALandscapeCombination::OnGenerate(FName SpawnedActorsPathOverride, bool bIsUserInitiated)
{
	UE_LOG(LogLandscapeCombinator, Log, TEXT("Starting Combination with %d Generators"), Generators.Num());

	TWeakObjectPtr<ALandscapeCombination> WeakThis(this);
	TArray<TWeakObjectPtr<AActor>> EnabledGenerators;
	if (!Concurrency::RunOnGameThreadAndWait([&]() {
		if (!WeakThis.IsValid()) return false;
		Modify();
		for (const FGeneratorWrapper& GeneratorWrapper : Generators)
		{
			AActor* Generator = GeneratorWrapper.Generator.Get();
			if (!IsValid(Generator) || !Generator->Implements<ULCGenerator>())
			{
				LCReporter::ShowError(FText::Format(
					LOCTEXT("NonGeneratorActor", "Invalid or non-generator actor in combination {0}"),
					FText::FromString(GetActorNameOrLabel())
				));
				return false;
			}
			Cast<ILCGenerator>(Generator)->ResetGeneratorStatus();
		}
		for (ILCGenerator* Generator : ChainGenerators()) EnabledGenerators.Add(Cast<AActor>(Generator));
		return true;
	}))
	{
		return false;
	}

	TArray<double> Durations;
	Durations.SetNumZeroed(EnabledGenerators.Num());

	auto Run = [&](int32 Index)
	{
#if WITH_EDITOR
		Concurrency::RunOnGameThreadThrottledAndWait([]() {
			FModuleManager::LoadModuleChecked<FPropertyEditorModule>("PropertyEditor").NotifyCustomizationModuleChanged();
			return true;
		});
#endif

		AActor* Generator = EnabledGenerators[Index].Get();
		if (!WeakThis.IsValid() || !IsValid(Generator) || Concurrency::IsCancelRequested()) return false;

		const FString GeneratorName = Generator->GetActorNameOrLabel();
		UE_LOG(LogLandscapeCombinator, Log, TEXT("Starting Generation with %s"), *GeneratorName);
		const double StartTime = FPlatformTime::Seconds();

		const FName Path = SpawnedActorsPathOverride.IsNone() ? FName() : FName(SpawnedActorsPathOverride.ToString() / GeneratorName);
		if (!Cast<ILCGenerator>(Generator)->Generate(Path, false) || !WeakThis.IsValid()) return false;

#if WITH_EDITOR
		if (bSaveAfterEachGenerator)
		{
			UE_LOG(LogLandscapeCombinator, Log, TEXT("Saving Level"));
			if (!Concurrency::RunOnGameThreadAndWait([bIsUserInitiated]() {
				return FEditorFileUtils::SaveDirtyPackages(bIsUserInitiated, true, true, false, false, false);
			}))
			{
				if (IsValid(Generator)) Cast<ILCGenerator>(Generator)->SetGeneratorStatus(EGeneratorStatus::Error);
				return false;
			}
		}
#endif

		Durations[Index] = FPlatformTime::Seconds() - StartTime;
		return true;
	};

	const bool bSuccess = Concurrency::RunManyAndWait(bRunGeneratorsConcurrently, EnabledGenerators.Num(), Run);

	return Concurrency::RunOnGameThreadAndWait([&] {
		if (!WeakThis.IsValid()) return false;
		for (int32 i = 0; i < EnabledGenerators.Num(); i++)
		{
			AActor* Generator = EnabledGenerators[i].Get();
			if (!IsValid(Generator)) continue;
			const double Total = TimeSpent.FindOrAdd(Generator) += Durations[i];
			UE_LOG(LogLandscapeCombinator, Log, TEXT("Total generation time for %s: %f seconds"), *Generator->GetActorNameOrLabel(), Total);
		}
		return bSuccess;
	});
}

bool ALandscapeCombination::Cleanup_Implementation(bool bSkipPrompt)
{
	ResetCancelIfIdle();
	Modify();

	for (auto &GeneratorWrapper: Generators)
	{
		if (GeneratorWrapper.Generator.IsValid() && GeneratorWrapper.Generator->Implements<ULCGenerator>())
		{
			Cast<ILCGenerator>(GeneratorWrapper.Generator.Get())->ResetGeneratorStatus();
		}
	}

	if (!bSkipPrompt)
	{
		TArray<UObject*> ObjectsToDelete;
		for (auto &GeneratorWrapper : Generators)
		{
			if (GeneratorWrapper.Generator.IsValid() && GeneratorWrapper.Generator->Implements<ULCGenerator>())
			{
				ObjectsToDelete.Append(Cast<ILCGenerator>(GeneratorWrapper.Generator.Get())->GetGeneratedObjects());
			}
		}

		FString ObjectsString;
		for (UObject* Object : ObjectsToDelete)
		{
			if (IsValid(Object)) ObjectsString += Object->GetName() + "\n";
		}

		if (!ObjectsString.Replace(TEXT("\n"), TEXT("")).Replace(TEXT("  "), TEXT("")).IsEmpty())
		{
			if (!LCReporter::ShowMessage(
				FText::Format(
					LOCTEXT("ALandscapeCombination::Cleanup_Implementation",
						"The following objects will be deleted:\n{0}\nContinue?"),
					FText::FromString(ObjectsString)
				),
				"SuppressConfirmCleanup",
				LOCTEXT("ConfirmCleanup", "Confirm Cleanup")
			))
			{
				return false;
			}
		}
	}

	for (auto &GeneratorWrapper : Generators)
	{
		if (GeneratorWrapper.Generator.IsValid() && GeneratorWrapper.Generator->Implements<ULCGenerator>())
		{
			if (!Cast<ILCGenerator>(GeneratorWrapper.Generator.Get())->Execute_Cleanup(GeneratorWrapper.Generator.Get(), true)) return false;
		}
	}
	return true;
}

#if WITH_EDITOR

AActor* ALandscapeCombination::Duplicate(FName FromName, FName ToName)
{
	if (ALandscapeCombination *NewCombination =
		Cast<ALandscapeCombination>(GEditor->GetEditorSubsystem<UEditorActorSubsystem>()->DuplicateActor(Cast<AActor>(this)))
	)
	{
		NewCombination->Generators.Empty();
		for (auto &GeneratorWrapper : Generators)
		{
			if (!GeneratorWrapper.Generator.IsValid())
			{
				LCReporter::ShowError(LOCTEXT("FailedDuplicateError1", "Invalid generator found during duplication."));
				continue;
			}

			if (!GeneratorWrapper.Generator->Implements<ULCGenerator>())
			{
				LCReporter::ShowError(LOCTEXT("FailedDuplicateError2", "Generator does not implement the LCGenerator interface."));
				continue;
			}

			if (AActor *DuplicatedGenerator = Cast<ILCGenerator>(GeneratorWrapper.Generator.Get())->Duplicate(FromName, ToName))
			{
				FGeneratorWrapper NewGeneratorWrapper;
				DuplicatedGenerator->SetFolderPath(ToName);
				NewGeneratorWrapper.bIsEnabled = GeneratorWrapper.bIsEnabled;
				NewGeneratorWrapper.Generator = DuplicatedGenerator;
				NewCombination->Generators.Add(NewGeneratorWrapper);
			}
			else
			{
				LCReporter::ShowError(LOCTEXT("FailedDuplicateError1", "Failed to duplicate generator."));
			}
		}

		NewCombination->SpawnedActorsPath = ULCBlueprintLibrary::ReplaceName(SpawnedActorsPath, FromName, ToName);
		NewCombination->SetActorLabel(ULCBlueprintLibrary::Replace(GetActorLabel(), FromName.ToString(), ToName.ToString()));
		NewCombination->SetFolderPath(ToName);
		return NewCombination;
	}
	else
	{
		return nullptr;
	}
}

#endif

#undef LOCTEXT_NAMESPACE
