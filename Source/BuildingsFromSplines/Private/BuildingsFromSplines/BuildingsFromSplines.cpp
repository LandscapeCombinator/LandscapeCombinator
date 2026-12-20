
// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#include "BuildingsFromSplines/BuildingsFromSplines.h"

#include "OSMUserData/OSMUserData.h"
#include "LCCommon/LCBlueprintLibrary.h"
#include "Coordinates/GlobalCoordinates.h"
#include "ConcurrencyHelpers/LCReporter.h"

#include "Misc/ScopeExit.h"
#include "Engine/World.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(BuildingsFromSplines)

#define LOCTEXT_NAMESPACE "FBuildingsFromSplinesModule"

bool FWeightedBuildingConfiguration::MatchesTag(const UOSMUserData* OSMUserData) const
{
	const FString* Value = UOSMUserData::FindField(OSMUserData, *Tag);
	if (!Value || Value->IsEmpty()) return false;
	if (TagValues.Contains(*Value)) return true;
	return TagValues.Contains(TEXT("*")) && *Value != TEXT("no");
}

bool FWeightedBuildingConfiguration::MatchesArea(double Area) const
{
	return Area >= MinArea && (MaxArea <= 0 || Area <= MaxArea);
}

TObjectPtr<UBuildingConfiguration> FWeightedBuildingConfiguration::GetRandomBuildingConfiguration(const TArray<FWeightedBuildingConfiguration>& BuildingConfigurations, const UOSMUserData* OSMUserData, double Area)
{
	bool bMatched = true;
	TArray<FWeightedBuildingConfiguration> Candidates = BuildingConfigurations.FilterByPredicate(
		[OSMUserData, Area](const FWeightedBuildingConfiguration& Configuration) { return Configuration.MatchesTag(OSMUserData) && Configuration.MatchesArea(Area); }
	);

	if (Candidates.IsEmpty())
	{
		Candidates = BuildingConfigurations.FilterByPredicate(
			[Area](const FWeightedBuildingConfiguration& Configuration) { return Configuration.TagValues.IsEmpty() && Configuration.MatchesArea(Area); }
		);
	}

	if (Candidates.IsEmpty())
	{
		bMatched = false;
		Candidates = BuildingConfigurations.FilterByPredicate(
			[Area](const FWeightedBuildingConfiguration& Configuration) { return Configuration.MatchesArea(Area); }
		);
		if (Candidates.IsEmpty()) Candidates = BuildingConfigurations;

		TArray<FWeightedBuildingConfiguration> Generic = Candidates.FilterByPredicate(
			[](const FWeightedBuildingConfiguration& Configuration) { return Configuration.TagValues.IsEmpty() || Configuration.TagValues.Contains(TEXT("*")); }
		);
		if (!Generic.IsEmpty())
		{
			Candidates = MoveTemp(Generic);
		}
		else if (!Candidates.IsEmpty())
		{
			int32 LowestPriority = Candidates[0].Priority;
			for (const FWeightedBuildingConfiguration& Candidate : Candidates)
			{
				LowestPriority = FMath::Min(LowestPriority, Candidate.Priority);
			}
			Candidates = Candidates.FilterByPredicate(
				[LowestPriority](const FWeightedBuildingConfiguration& Candidate) { return Candidate.Priority == LowestPriority; }
			);
		}
	}

	if (bMatched && !Candidates.IsEmpty())
	{
		int32 BestPriority = Candidates[0].Priority;
		for (const FWeightedBuildingConfiguration& Candidate : Candidates)
		{
			BestPriority = FMath::Max(BestPriority, Candidate.Priority);
		}
		Candidates = Candidates.FilterByPredicate(
			[BestPriority](const FWeightedBuildingConfiguration& Candidate) { return Candidate.Priority == BestPriority; }
		);
	}

	int Index = ULCBlueprintLibrary::GetRandomIndex<FWeightedBuildingConfiguration>(Candidates);
	if (0 <= Index && Index < Candidates.Num()) return Candidates[Index].BuildingConfiguration;
	else return nullptr;
}

std::atomic<int32> ABuildingsFromSplines::NumGenerating = 0;

ABuildingsFromSplines::ABuildingsFromSplines()
{
	SpawnedActorsPath = TEXT("BuildingsFromSplines");

	FWeightedBuildingConfiguration WBCFG;
	WBCFG.BuildingConfiguration = CreateDefaultSubobject<UBuildingConfiguration>(TEXT("BuildingConfiguration"));
	BuildingConfigurations.Add(MoveTemp(WBCFG));
}

bool ABuildingsFromSplines::OnGenerate(FName SpawnedActorsPathOverride, bool bIsUserInitiated)
{
	return GenerateBuildings(SpawnedActorsPathOverride, bIsUserInitiated);
}

bool ABuildingsFromSplines::GenerateBuildings(FName SpawnedActorsPathOverride, bool bIsUserInitiated)
{
	NumGenerating++;
	ON_SCOPE_EXIT { NumGenerating--; };
	return Super::OnGenerate(SpawnedActorsPathOverride, bIsUserInitiated);
}

void ABuildingsFromSplines::ClearBuildings()
{
	Execute_Cleanup(this, false);
}

bool ABuildingsFromSplines::BeginGeneration()
{
	if (!BuildingConfigurations.IsEmpty()) return true;

	LCReporter::ShowError(
		LOCTEXT("NoBuildingConfiguration", "BuildingsFromSplines: No Building Configurations.")
	);
	return false;
}

bool ABuildingsFromSplines::SpawnActorForSpline(USplineComponent* SplineComponent, const UGlobalCoordinates* GlobalCoordinates, AActor*& OutActor)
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

	UOSMUserData* SplineOSMUserData = UOSMUserData::Get(SplineComponent);
	Building->BCfg = FWeightedBuildingConfiguration::GetRandomBuildingConfiguration(BuildingConfigurations, SplineOSMUserData, AreaInSquareMeters);
	Building->SourceSpline = SplineComponent;
	CopySplinePoints(SplineComponent, Building->SplineComponent);

	OutActor = Building;
	return true;
}

bool ABuildingsFromSplines::PrepareActor(AActor* Actor)
{
	return CastChecked<ABuilding>(Actor)->PrepareBuilding();
}

bool ABuildingsFromSplines::BuildActor(AActor* Actor)
{
	return CastChecked<ABuilding>(Actor)->BuildMesh();
}

bool ABuildingsFromSplines::FinishActor(AActor* Actor, FName SpawnedActorsPathOverride)
{
	ABuilding* Building = CastChecked<ABuilding>(Actor);
	if (!Building->FinishBuilding(SpawnedActorsPathOverride)) return false;

	USplineComponent* SourceSpline = Building->SourceSpline.Get();
	if (IsValid(SourceSpline) && IsValid(Building->SplineComponent))
	{
		const int32 OldNum = SourceSpline->GetNumberOfSplinePoints();
		const int32 NewNum = Building->SplineComponent->GetNumberOfSplinePoints();
		if (OldNum > 0 && NewNum > 0)
		{
			bool bChanged = (OldNum != NewNum);
			for (int32 i = 0; !bChanged && i < OldNum; i++)
			{
				const FVector OldPoint = SourceSpline->GetLocationAtSplinePoint(i, ESplineCoordinateSpace::World);
				const FVector NewPoint = Building->SplineComponent->GetLocationAtSplinePoint(i, ESplineCoordinateSpace::World);
				bChanged = FVector::DistSquared(OldPoint, NewPoint) > 1.0;
			}
			if (bChanged)
			{
				const bool bWasClosed = SourceSpline->IsClosedLoop();
				CopySplinePoints(Building->SplineComponent, SourceSpline);
				SourceSpline->SetClosedLoop(bWasClosed, true);
			}
		}
	}
	return true;
}

void ABuildingsFromSplines::AbortActor(AActor* Actor)
{
	CastChecked<ABuilding>(Actor)->AbortBuilding();
}

#undef LOCTEXT_NAMESPACE
