
// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#include "BuildingsFromSplines/BuildingsFromSplines.h"

#include "OSMUserData/OSMUserData.h"
#include "LCCommon/LCBlueprintLibrary.h"
#include "Coordinates/LevelCoordinates.h"
#include "ConcurrencyHelpers/Concurrency.h"
#include "ConcurrencyHelpers/LCReporter.h"

#include "Components/SplineMeshComponent.h"
#include "Logging/StructuredLog.h"
#include "Kismet/GameplayStatics.h"
#include "Misc/MessageDialog.h"
#include "Misc/ScopeExit.h"
#include "Misc/EngineVersionComparison.h"
#include "Engine/World.h"
#include "Engine/Engine.h"

#if UE_VERSION_OLDER_THAN(5, 8, 0)
#include "TransactionCommon.h"
#else
#include "Misc/TransactionCommon.h"
#endif

#include UE_INLINE_GENERATED_CPP_BY_NAME(BuildingsFromSplines)

#define LOCTEXT_NAMESPACE "FBuildingsFromSplinesModule"

bool FWeightedBuildingConfiguration::MatchesTag(const UOSMUserData* OSMUserData) const
{
	const FString* Value = IsValid(OSMUserData) ? OSMUserData->Fields.Find(Tag) : nullptr;
	return Value && TagValues.Contains(*Value);
}

bool FWeightedBuildingConfiguration::MatchesArea(double Area) const
{
	return Area >= MinArea && (MaxArea <= 0 || Area <= MaxArea);
}

TObjectPtr<UBuildingConfiguration> FWeightedBuildingConfiguration::GetRandomBuildingConfiguration(const TArray<FWeightedBuildingConfiguration>& BuildingConfigurations, const UOSMUserData* OSMUserData, double Area)
{
	TArray<FWeightedBuildingConfiguration> Candidates = BuildingConfigurations.FilterByPredicate(
		[OSMUserData, Area](const FWeightedBuildingConfiguration& Configuration) { return Configuration.MatchesTag(OSMUserData) && Configuration.MatchesArea(Area); }
	);

	if (Candidates.IsEmpty())
	{
		Candidates = BuildingConfigurations.FilterByPredicate(
			[Area](const FWeightedBuildingConfiguration& Configuration) { return Configuration.TagValues.IsEmpty() && Configuration.MatchesArea(Area); }
		);
	}

	if (Candidates.IsEmpty()) Candidates = BuildingConfigurations;

	int Index = ULCBlueprintLibrary::GetRandomIndex<FWeightedBuildingConfiguration>(Candidates);
	if (0 <= Index && Index < Candidates.Num()) return Candidates[Index].BuildingConfiguration;
	else return nullptr;
}

std::atomic<int32> ABuildingsFromSplines::NumGenerating = 0;

ABuildingsFromSplines::ABuildingsFromSplines()
{
	PrimaryActorTick.bCanEverTick = false;

	FWeightedBuildingConfiguration WBCFG;
	WBCFG.BuildingConfiguration = CreateDefaultSubobject<UBuildingConfiguration>(TEXT("BuildingConfiguration"));
	BuildingConfigurations.Add(MoveTemp(WBCFG));
}

bool ABuildingsFromSplines::OnGenerate(FName SpawnedActorsPathOverride, bool bIsUserInitiated)
{
	return GenerateBuildings(SpawnedActorsPathOverride, bIsUserInitiated);
}

bool ABuildingsFromSplines::Cleanup_Implementation(bool bSkipPrompt)
{
	if (GetGeneratorStatus() != EGeneratorStatus::Generating) Concurrency::SetCancelRequested(false);
	Modify();
	
	if (DeleteGeneratedObjects(bSkipPrompt))
	{
		Buildings.Empty();
		ProcessedSplines.Empty();
		return true;
	}
	else
	{
		return false;
	}
}

bool ABuildingsFromSplines::GenerateBuildings(FName SpawnedActorsPathOverride, bool bIsUserInitiated)
{
	Modify();

	if (BuildingConfigurations.IsEmpty())
	{
		LCReporter::ShowError(
			LOCTEXT("NoBuildingConfiguration", "BuildingsFromSplines: No Building Configurations.")
		);
		return false;
	}

	if (bDeleteOldBuildingsWhenCreatingBuildings)
	{
		if (!Execute_Cleanup(this, !bIsUserInitiated)) return false;
	}

	TArray<TWeakObjectPtr<USplineComponent>> NewSplines;

	if (!Concurrency::RunOnGameThreadAndWait([&]() {
		if (!IsValid(GetWorld())) return false;
		const auto SplineComponents = ULCBlueprintLibrary::FindSplineComponents(GetWorld(), bIsUserInitiated, SplinesTag, SplineComponentsTag);
		UE_LOG(LogBuildingsFromSplines, Log, TEXT("Found %d spline components to create buildings"), SplineComponents.Num());

		for (USplineComponent* SplineComponent : SplineComponents)
		{
			if (!bSkipExistingBuildings || !ProcessedSplines.Contains(SplineComponent)) NewSplines.Add(SplineComponent);
		}
		return true;
	}))
		return false; // fail silently because the world has ended

	if (!IsValid(GetWorld())) return false; // fail silently because the world has ended

	TWeakObjectPtr<UGlobalCoordinates> WeakCoordinates = ALevelCoordinates::GetGlobalCoordinatesFor(this, false).Get();
	TWeakObjectPtr<ABuildingsFromSplines> WeakThis(this);

	NumGenerating++;
	ON_SCOPE_EXIT { NumGenerating--; };

	const bool bContinue = bContinueDespiteErrors;
	std::atomic<bool> bStop = false;
	const bool bSuccess = Concurrency::RunManyAndWait<TWeakObjectPtr<USplineComponent>>(NewSplines, [&](TWeakObjectPtr<USplineComponent> WeakSpline)
	{
		if (bStop) return false;
		if (GenerateBuilding(WeakThis, WeakSpline, WeakCoordinates, SpawnedActorsPathOverride)) return true;
		if (!bContinue) bStop = true;
		return false;
	}, IsInGameThread() ? 1 : FMath::Max(1, MaxParallelBuildings));

	return bSuccess || bContinue;
}

void ABuildingsFromSplines::ClearBuildings()
{
	Execute_Cleanup(this, false);
}

bool ABuildingsFromSplines::GenerateBuilding(TWeakObjectPtr<ABuildingsFromSplines> WeakThis, TWeakObjectPtr<USplineComponent> WeakSpline, TWeakObjectPtr<UGlobalCoordinates> WeakCoordinates, FName SpawnedActorsPathOverride)
{
	TSharedRef<TWeakObjectPtr<ABuilding>, ESPMode::ThreadSafe> Building = MakeShared<TWeakObjectPtr<ABuilding>, ESPMode::ThreadSafe>();

	auto MarkProcessed = [WeakThis, WeakSpline]()
	{
		if (WeakThis.IsValid() && WeakSpline.IsValid()) WeakThis->ProcessedSplines.Add(WeakSpline.Get());
	};

	const bool bSpawned = Concurrency::RunOnGameThreadThrottledAndWait([WeakThis, WeakSpline, WeakCoordinates, SpawnedActorsPathOverride, Building, MarkProcessed]() {
		if (!WeakThis.IsValid() || !IsValid(WeakThis->GetWorld()) || !WeakSpline.IsValid()) return false; // fail silently, the game has probably ended
		if (!WeakThis->SpawnBuilding(WeakSpline.Get(), WeakCoordinates.Get(), SpawnedActorsPathOverride, *Building)) return false;
		if (Building->IsExplicitlyNull()) MarkProcessed();
		return true;
	});

	if (bSpawned && (Building->IsExplicitlyNull() || ABuilding::BuildAndFinish(*Building, SpawnedActorsPathOverride, MarkProcessed))) return true;

	const bool bDestroyed = bSpawned && !Building->IsValid();
	AsyncTask(ENamedThreads::GameThread, [WeakThis, Building]()
	{
		ABuilding* FailedBuilding = Building->Get();
		if (!FailedBuilding) return;
		if (WeakThis.IsValid()) WeakThis->Buildings.Remove(FailedBuilding);
		FailedBuilding->Destroy();
	});
	return bDestroyed;
}

bool ABuildingsFromSplines::SpawnBuilding(USplineComponent* SplineComponent, const UGlobalCoordinates* GlobalCoordinates, FName SpawnedActorsPathOverride, TWeakObjectPtr<ABuilding>& OutBuilding)
{
	int NumPoints = SplineComponent->GetNumberOfSplinePoints();
	if (NumPoints <= 1)
	{
		UE_LOG(LogBuildingsFromSplines, Log, TEXT("Skipping building with zero or one point"));
		return true;
	}

	FVector Location = SplineComponent->GetWorldLocationAtSplinePoint(0);
	const FQuat Alignment = UGlobalCoordinates::Alignment(GlobalCoordinates, Location);

	/* Determine the rotation of the longest segment */
	/* This allows us to set the actor rotation, and we can then use Local Position */
	/* in the floor and roof material to have tiles that go "straight" */

	double MaxDistance = 0;
	FRotator RotatorForLargestSegment = FRotator();
	int MaxDistanceIndex = 0;
	double SignedArea = 0;
	for (int i = 0; i < NumPoints; i++)
	{
		FVector Point1 = SplineComponent->GetWorldLocationAtSplinePoint(i);
		FVector Point2 = SplineComponent->GetWorldLocationAtSplinePoint((i + 1) % NumPoints);
		SignedArea += FVector2D::CrossProduct(
			FVector2D(Alignment.UnrotateVector(Point1 - Location)),
			FVector2D(Alignment.UnrotateVector(Point2 - Location))
		) / 2;
		FVector Direction = Alignment.UnrotateVector(Point2 - Point1);
		Direction.Z = 0;
		double Distance = Direction.Size();
		if (Distance > MaxDistance)
		{
			MaxDistance = Distance;
			MaxDistanceIndex = i;
			RotatorForLargestSegment = FQuat::FindBetweenVectors(FVector(1, 0, 0), Direction).Rotator();
		}
	}

	const FRotator SpawnRotator = (Alignment * RotatorForLargestSegment.Quaternion()).Rotator();
	const double AreaInSquareMeters = FMath::Abs(SignedArea) / 10000;

	ABuilding* Building = GetWorld()->SpawnActor<ABuilding>(Location, SpawnRotator);
	if (!IsValid(Building))
	{
		LCReporter::ShowError(
			LOCTEXT("CannotSpawnBuilding", "Internal Error: Cannot Spawn Building")
		);
		return false;
	}

	ALevelCoordinates::InheritBody(Building, this);

#if WITH_EDITOR
	ULCBlueprintLibrary::SetFolderPath2(Building, SpawnedActorsPathOverride, SpawnedActorsPath);
#endif

	Buildings.Add(Building);

	UOSMUserData *SplineOSMUserData = Cast<UOSMUserData>(SplineComponent->GetAssetUserDataOfClass(UOSMUserData::StaticClass()));
	Building->BCfg = FWeightedBuildingConfiguration::GetRandomBuildingConfiguration(BuildingConfigurations, SplineOSMUserData, AreaInSquareMeters);

	Building->SplineComponent->ClearSplinePoints();
	for (int i = 0; i < NumPoints; i++)
	{
		Building->SplineComponent->AddSplinePoint(SplineComponent->GetLocationAtSplinePoint(i, ESplineCoordinateSpace::World), ESplineCoordinateSpace::World, false);
		Building->SplineComponent->SetSplinePointType(i, SplineComponent->GetSplinePointType(i), false);
	}
	Building->SplineComponent->UpdateSpline();
	
	if (IsValid(SplineOSMUserData) && Building->GetRootComponent())
	{
		UOSMUserData *BuildingOSMUserData = NewObject<UOSMUserData>(Building->GetRootComponent());
		BuildingOSMUserData->Fields = SplineOSMUserData->Fields;
		Building->GetRootComponent()->AddAssetUserData(BuildingOSMUserData);
	}

#if WITH_EDITOR
	Building->SetIsSpatiallyLoaded(bBuildingsSpatiallyLoaded);
#endif

	OutBuilding = Building;
	return Building->PrepareBuilding();
}

#if WITH_EDITOR

AActor *ABuildingsFromSplines::Duplicate(FName FromName, FName ToName)
{
	if (ABuildingsFromSplines *NewBuildingsFromSplines =
		Cast<ABuildingsFromSplines>(GEditor->GetEditorSubsystem<UEditorActorSubsystem>()->DuplicateActor(this)))
	{
		NewBuildingsFromSplines->SplinesTag = ULCBlueprintLibrary::ReplaceName(SplinesTag, FromName, ToName);
		NewBuildingsFromSplines->SplineComponentsTag = ULCBlueprintLibrary::ReplaceName(SplineComponentsTag, FromName, ToName);

		return NewBuildingsFromSplines;
	}
	else
	{
		LCReporter::ShowError(LOCTEXT("ABuildingsFromSplines::DuplicateActor", "Failed to duplicate actor."));
		return nullptr;
	}
}

#endif

#undef LOCTEXT_NAMESPACE
