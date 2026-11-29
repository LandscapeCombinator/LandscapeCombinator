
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

	TSet<TObjectPtr<USplineComponent>> SplineComponents;
	
	if (!Concurrency::RunOnGameThreadAndWait([&]() {
		if (!IsValid(GetWorld())) return false;
		SplineComponents = ULCBlueprintLibrary::FindSplineComponents(GetWorld(), bIsUserInitiated, SplinesTag, SplineComponentsTag);
		return true;
	}))
		return false; // fail silently because the world has ended

	if (!IsValid(GetWorld())) return false; // fail silently because the world has ended
	
	UGlobalCoordinates* GlobalCoordinates = ALevelCoordinates::GetGlobalCoordinatesFor(this, false);

	const int NumComponents = SplineComponents.Num();
	UE_LOG(LogBuildingsFromSplines, Log, TEXT("Found %d spline components to create buildings"), NumComponents);

	for (TObjectPtr<USplineComponent> SplineComponent : SplineComponents)
	{
		if (bSkipExistingBuildings && ProcessedSplines.Contains(SplineComponent)) continue;

		if (GenerateBuilding(SplineComponent, GlobalCoordinates, SpawnedActorsPathOverride, bIsUserInitiated))
			ProcessedSplines.Add(SplineComponent);
		else if (!bContinueDespiteErrors)
			return false;
	}

	return true;
}

void ABuildingsFromSplines::ClearBuildings()
{
	Execute_Cleanup(this, false);
}

bool ABuildingsFromSplines::GenerateBuilding(USplineComponent* SplineComponent, const UGlobalCoordinates* GlobalCoordinates, FName SpawnedActorsPathOverride, bool bIsUserInitiated)
{
	TWeakObjectPtr<ABuildingsFromSplines> WeakThis(this);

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
	ABuilding* Building = nullptr;
	
	return Concurrency::RunOnGameThreadThrottledAndWait([WeakThis, &Building, &Location, &SpawnRotator, &SpawnedActorsPathOverride, NumPoints, SplineComponent, AreaInSquareMeters]() -> bool
	{
		if (!WeakThis.IsValid() || !IsValid(WeakThis->GetWorld())) return false; // fail silently, the game has probably ended
		Building = WeakThis->GetWorld()->SpawnActor<ABuilding>(Location, SpawnRotator);
		if (!IsValid(Building))
		{
			LCReporter::ShowError(
				LOCTEXT("CannotSpawnBuilding", "Internal Error: Cannot Spawn Building")
			);
			return false;
		}

		ALevelCoordinates::InheritBody(Building, WeakThis.Get());

#if WITH_EDITOR
		ULCBlueprintLibrary::SetFolderPath2(Building, SpawnedActorsPathOverride, WeakThis->SpawnedActorsPath);
#endif

		WeakThis->Buildings.Add(Building);

		UOSMUserData *SplineOSMUserData = Cast<UOSMUserData>(SplineComponent->GetAssetUserDataOfClass(UOSMUserData::StaticClass()));
		Building->BCfg = FWeightedBuildingConfiguration::GetRandomBuildingConfiguration(WeakThis->BuildingConfigurations, SplineOSMUserData, AreaInSquareMeters);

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
		Building->SetIsSpatiallyLoaded(WeakThis->bBuildingsSpatiallyLoaded);
#endif
		return Building->GenerateBuilding_Internal(SpawnedActorsPathOverride);
	});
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
