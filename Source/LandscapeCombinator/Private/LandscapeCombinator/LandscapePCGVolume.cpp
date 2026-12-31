// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#include "LandscapeCombinator/LandscapePCGVolume.h"
#include "Misc/EngineVersionComparison.h"
#include "LandscapeCombinator/LogLandscapeCombinator.h"
#include "LCCommon/LCBlueprintLibrary.h"
#include "Coordinates/LevelCoordinates.h"
#include "ConcurrencyHelpers/LCReporter.h"
#include "ConcurrencyHelpers/Concurrency.h"

#include "PCGGraph.h"
#include "Helpers/PCGGraphParametersHelpers.h"

#if WITH_EDITOR
#include "Editor.h"
#include "Subsystems/EditorActorSubsystem.h"
#endif

#define LOCTEXT_NAMESPACE "FLandscapeCombinatorModule"

void ALandscapePCGVolume::SetPositionAndBounds()
{
	AActor *TargetActor = LandscapeSelection.GetActor(GetWorld(), false);
	if (!IsValid(TargetActor)) return; // silently return when tag is invalid

	FVector2D MinMaxX, MinMaxY, MinMaxZ;
	if (!LandscapeUtils::GetActorBounds(TargetActor, MinMaxX, MinMaxY, MinMaxZ))
	{
		UE_LOG(LogLandscapeCombinator, Error, TEXT("Could not compute bounds of actor %s."), *TargetActor->GetActorNameOrLabel());
		return;
	}

	Position = FVector((MinMaxX[0] + MinMaxX[1]) / 2, (MinMaxY[0] + MinMaxY[1]) / 2, 0);
	Bounds = FVector((MinMaxX[1] - MinMaxX[0]) / 2, (MinMaxY[1] - MinMaxY[0]) / 2, 10000000);

	UGlobalCoordinates *GlobalCoordinates = ALevelCoordinates::GetGlobalCoordinatesFor(this, false);
	if (IsValid(GlobalCoordinates) && GlobalCoordinates->IsSphere())
	{
		Position.Z = (MinMaxZ[0] + MinMaxZ[1]) / 2;
		Bounds.Z = (MinMaxZ[1] - MinMaxZ[0]) / 2 + 10000000;
	}

	if (GetRootComponent()) GetRootComponent()->SetMobility(EComponentMobility::Movable);
	SetActorLocation(Position);
	SetActorScale3D(Bounds / 100);
}

void ALandscapePCGVolume::SetHugeBounds()
{
	if (GetRootComponent()) GetRootComponent()->SetMobility(EComponentMobility::Movable);
	SetActorLocation(FVector::ZeroVector);
	SetActorScale3D(FVector(HALF_WORLD_MAX / 200.0)); // half-extent ~ HALF_WORLD_MAX / 2, centered on the origin
}

bool ALandscapePCGVolume::OnGenerate(FName SpawnedActorsPathOverride, bool bIsUserInitiated)
{
	if (!IsValid(PCGComponent)) return false;

	TWeakObjectPtr<ALandscapePCGVolume> WeakThis(this);
	return Concurrency::RunOnGameThreadAndWait([this, WeakThis]() {
		if (!WeakThis.IsValid() || !IsValid(PCGComponent)) return false;
		Modify();
		SetPositionAndBounds();
		PCGComponent->bActivated = true;
#if !UE_VERSION_OLDER_THAN(5, 4, 0)
		if (PCGComponent->GenerationTrigger == EPCGComponentGenerationTrigger::GenerateAtRuntime) return true;
#endif
		PCGComponent->Generate(true);
		return true;
	});
}

void ALandscapePCGVolume::PostRegisterAllComponents()
{
	Super::PostRegisterAllComponents();

#if !UE_VERSION_OLDER_THAN(5, 4, 0)
	if (IsValid(PCGComponent) && PCGComponent->GenerationTrigger == EPCGComponentGenerationTrigger::GenerateAtRuntime)
		PCGComponent->bActivated = false;
#endif
}

bool ALandscapePCGVolume::Cleanup_Implementation(bool bSkipPrompt)
{
	ResetCancelIfIdle();
	Modify();
	
	if (!IsValid(PCGComponent)) return false;

#if !UE_VERSION_OLDER_THAN(5, 4, 0)
	if (PCGComponent->GenerationTrigger == EPCGComponentGenerationTrigger::GenerateAtRuntime)
	{
		PCGComponent->bActivated = false;
		return true;
	}
#endif
	PCGComponent->Cleanup();
	return true;
}

#if WITH_EDITOR

AActor *ALandscapePCGVolume::Duplicate(FName FromName, FName ToName)
{
	if (ALandscapePCGVolume *NewLandscapePCGVolume =
		Cast<ALandscapePCGVolume>(GEditor->GetEditorSubsystem<UEditorActorSubsystem>()->DuplicateActor(this)))
	{
		NewLandscapePCGVolume->LandscapeSelection.ActorTag =
			ULCBlueprintLibrary::ReplaceName(LandscapeSelection.ActorTag, FromName, ToName);

		UPCGGraphInstance *NewGraphInstance = NewLandscapePCGVolume->PCGComponent->GetGraphInstance();
		FPCGOverrideInstancedPropertyBag &NewParametersOverrides = NewGraphInstance->ParametersOverrides;
		for (TFieldIterator<FProperty> It(NewParametersOverrides.Parameters.GetPropertyBagStruct()); It; ++It)
		{
			FProperty* Property = *It;
			FName OldPropertyValue = UPCGGraphParametersHelpers::GetNameParameter(NewGraphInstance, Property->GetFName());
			UPCGGraphParametersHelpers::SetNameParameter(NewGraphInstance, Property->GetFName(), ULCBlueprintLibrary::ReplaceName(OldPropertyValue, FromName, ToName));
		}

		return NewLandscapePCGVolume;
	}
	else
	{
		LCReporter::ShowError(LOCTEXT("ALandscapePCGVolume::DuplicateActor", "Failed to duplicate actor."));
		return nullptr;
	}
}

#endif

#undef LOCTEXT_NAMESPACE
