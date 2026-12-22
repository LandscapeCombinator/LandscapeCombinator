// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#include "LCWater/LCWaterFromTerrainShapes.h"
#include "Coordinates/GlobalCoordinates.h"
#include "GDALInterface/GDALInterface.h"
#include "LCCommon/LCBlueprintLibrary.h"
#include "LCCommon/LCTerrainShape.h"
#include "OSMUserData/OSMUserData.h"

#include "Components/SplineComponent.h"
#include "Engine/World.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(LCWaterFromTerrainShapes)

namespace
{
	constexpr double MetersPerDegree = 111320.0;
}

ALCWaterFromTerrainShapes::ALCWaterFromTerrainShapes()
{
	SpawnedActorsPath = TEXT("WaterFromTerrainShapes");
	bDeleteOldActors = false;
}

void ALCWaterFromTerrainShapes::EnsureBuiltWaterLoaded() const
{
	if (bBuiltWaterLoaded) return;
	bBuiltWaterLoaded = true;
	BuiltWater.Reset();
	for (const FLCBuiltWaterEntry& Entry : BuiltWaterEntries)
	{
		if (IsValid(Entry.Source) && Entry.Index != INDEX_NONE && (Entry.bEmpty || IsValid(Entry.Body)))
		{
			BuiltWater.Add({ Entry.Source, Entry.Index }, { Entry.Revision, Entry.Body, Entry.bEmpty });
		}
	}
}

void ALCWaterFromTerrainShapes::SyncBuiltWaterEntries()
{
	BuiltWaterEntries.Reset();
	BuiltWaterEntries.Reserve(BuiltWater.Num());
	for (const TPair<FShapeId, FBuiltWater>& Pair : BuiltWater)
	{
		if (Pair.Key.Source.IsValid() && (Pair.Value.bEmpty || Pair.Value.Body.IsValid()))
		{
			BuiltWaterEntries.Add({ Pair.Key.Source.Get(), Pair.Key.Index, Pair.Value.Revision, Pair.Value.Body.Get(), Pair.Value.bEmpty });
		}
	}
}

const FLCTerrainShape* ALCWaterFromTerrainShapes::FindShape(const FShapeId& Id)
{
	const ILCTerrainShapeSource* Source = Cast<ILCTerrainShapeSource>(Id.Source.Get());
	return Source && Source->GetAllTerrainShapes().IsValidIndex(Id.Index) ? &Source->GetAllTerrainShapes()[Id.Index] : nullptr;
}

bool ALCWaterFromTerrainShapes::HasStaleWater() const
{
	EnsureBuiltWaterLoaded();
	if (BuiltWater.IsEmpty()) return false;

	TSet<AActor*> SelectedSources(TerrainShapesSelection.GetAllActors(GetWorld(), false));
	for (const TPair<FShapeId, FBuiltWater>& Pair : BuiltWater)
	{
		AActor* SourceActor = Pair.Key.Source.Get();
		const ILCTerrainShapeSource* Source = SelectedSources.Contains(SourceActor) ? Cast<ILCTerrainShapeSource>(SourceActor) : nullptr;
		const bool bActive = Source && Source->GetAllTerrainShapes().IsValidIndex(Pair.Key.Index) && Source->GetAllTerrainShapes()[Pair.Key.Index].Revision > 0;
		if (!bActive) return true;
	}
	return false;
}

TArray<ALCWaterFromTerrainShapes::FShapeId> ALCWaterFromTerrainShapes::FindChangedShapes() const
{
	EnsureBuiltWaterLoaded();
	TArray<FShapeId> Changed;
	for (AActor* Actor : TerrainShapesSelection.GetAllActors(GetWorld(), false))
	{
		const ILCTerrainShapeSource* Source = Cast<ILCTerrainShapeSource>(Actor);
		if (!Source) continue;

		const TArray<FLCTerrainShape>& Shapes = Source->GetAllTerrainShapes();
		for (int32 Index = 0; Index < Shapes.Num(); Index++)
		{
			if (Shapes[Index].Revision <= 0) continue;
			const FShapeId Id{ Actor, Index };
			const FBuiltWater* Built = BuiltWater.Find(Id);
			if (!Built || Built->Revision != Shapes[Index].Revision || (!Built->bEmpty && !Built->Body.IsValid())) Changed.Add(Id);
		}
	}
	return Changed;
}

bool ALCWaterFromTerrainShapes::NeedsGeneration()
{
	return HasStaleWater() || !FindChangedShapes().IsEmpty();
}

void ALCWaterFromTerrainShapes::GetUnreadyAreas(TArray<FVector4d>& OutAreas, const TArray<FLCGenerationPosition>*)
{
	if (CurrentStatus == EGeneratorStatus::Generating || NeedsGeneration()) OutAreas.Add(FVector4d(-180, 180, -90, 90));
}

void ALCWaterFromTerrainShapes::OnCleanup()
{
	BuiltWater.Empty();
	BuiltWaterEntries.Empty();
	bBuiltWaterLoaded = true;
}

bool ALCWaterFromTerrainShapes::BeginGeneration()
{
	EnsureBuiltWaterLoaded();
	TSet<AActor*> SelectedSources(TerrainShapesSelection.GetAllActors(GetWorld(), false));
	TSet<AActor*> StaleBodies;
	bool bPruned = false;
	for (auto It = BuiltWater.CreateIterator(); It; ++It)
	{
		AActor* SourceActor = It.Key().Source.Get();
		const ILCTerrainShapeSource* Source = SelectedSources.Contains(SourceActor) ? Cast<ILCTerrainShapeSource>(SourceActor) : nullptr;
		const bool bActive = Source && Source->GetAllTerrainShapes().IsValidIndex(It.Key().Index) && Source->GetAllTerrainShapes()[It.Key().Index].Revision > 0;
		if (!bActive)
		{
			if (It.Value().Body.IsValid()) StaleBodies.Add(It.Value().Body.Get());
			It.RemoveCurrent();
			bPruned = true;
		}
	}
	if (!StaleBodies.IsEmpty()) DeleteSpawnedActors(StaleBodies);
	if (bPruned) SyncBuiltWaterEntries();
	return true;
}

TArray<FLCActorSpawner> ALCWaterFromTerrainShapes::GetSpawners(bool bIsUserInitiated)
{
	TWeakObjectPtr<ALCWaterFromTerrainShapes> WeakThis(this);
	TSharedRef<TSharedPtr<OGRCoordinateTransformation>, ESPMode::ThreadSafe> CachedTransform = MakeShared<TSharedPtr<OGRCoordinateTransformation>, ESPMode::ThreadSafe>();
	TSharedRef<bool, ESPMode::ThreadSafe> bTransformAttempted = MakeShared<bool, ESPMode::ThreadSafe>(false);

	TArray<FLCActorSpawner> Spawners;
	for (const FShapeId& Id : FindChangedShapes())
	{
		const TSharedRef<FBuiltWater> NewWater = MakeShared<FBuiltWater>();
		Spawners.Add({
			[WeakThis, Id, NewWater, CachedTransform, bTransformAttempted](const UGlobalCoordinates* GlobalCoordinates, AActor*& OutActor)
			{
				const FLCTerrainShape* Shape = FindShape(Id);
				if (!WeakThis.IsValid() || !Shape || !GlobalCoordinates) return false;

				OGRCoordinateTransformation* FromWGS84 = nullptr;
				if (!GlobalCoordinates->IsSphere())
				{
					if (!*bTransformAttempted)
					{
						*bTransformAttempted = true;
						if (OGRCoordinateTransformation* Raw = const_cast<UGlobalCoordinates*>(GlobalCoordinates)->GetCRSTransformer(TEXT("EPSG:4326")))
						{
							*CachedTransform = MakeShareable(Raw, [](OGRCoordinateTransformation* CT) { OGRCoordinateTransformation::DestroyCT(CT); });
						}
					}
					FromWGS84 = CachedTransform->Get();
					if (!FromWGS84) return false;
				}

				NewWater->Revision = Shape->Revision;
				NewWater->Body = WeakThis->SpawnWater(*Shape, GlobalCoordinates, FromWGS84);
				OutActor = NewWater->Body.Get();
				return OutActor != nullptr;
			},
			[WeakThis, Id, NewWater]()
			{
				if (!WeakThis.IsValid()) return;
				FBuiltWater& Built = WeakThis->BuiltWater.FindOrAdd(Id);
				if (Built.Body.IsValid()) WeakThis->DeleteSpawnedActors({ Built.Body.Get() });
				NewWater->bEmpty = !NewWater->Body.IsValid();
				if (ALCWaterBody* NewBody = NewWater->Body.Get(); IsValid(NewBody) && !WeakThis->WaterTag.IsNone())
				{
					ULCBlueprintLibrary::AddActorTag(NewBody, WeakThis->WaterTag);
					NewBody->SplineComponent->ComponentTags.AddUnique(WeakThis->WaterTag);
				}
				Built = *NewWater;
				WeakThis->SyncBuiltWaterEntries();
			}
		});
	}
	return Spawners;
}

bool ALCWaterFromTerrainShapes::PrepareActor(AActor* Actor)
{
	return CastChecked<ALCWaterBody>(Actor)->Prepare();
}

bool ALCWaterFromTerrainShapes::BuildActor(AActor* Actor)
{
	return CastChecked<ALCWaterBody>(Actor)->BuildMesh();
}

bool ALCWaterFromTerrainShapes::FinishActor(AActor* Actor, FName)
{
	CastChecked<ALCWaterBody>(Actor)->Finish();
	return true;
}

void ALCWaterFromTerrainShapes::AbortActor(AActor* Actor)
{
	CastChecked<ALCWaterBody>(Actor)->Abort();
}

ALCWaterBody* ALCWaterFromTerrainShapes::SpawnWater(const FLCTerrainShape& Shape, const UGlobalCoordinates* GlobalCoordinates, OGRCoordinateTransformation* FromWGS84)
{
	if (Shape.Rings.IsEmpty() || Shape.Rings[0].Points.IsEmpty()) return nullptr;
	const bool bSphere = GlobalCoordinates->IsSphere();
	const bool bHasGrid = !Shape.bHasLevel && Shape.CellSize.X > 0 && Shape.CellSize.Y > 0 && !Shape.CellHeights.IsEmpty();

	auto ToWorldPos = [&](const FVector2D& LonLat, double HeightMeters, FVector& OutWorld) -> bool
	{
		if (bSphere)
		{
			OutWorld = GlobalCoordinates->ToWorld(LonLat.X, LonLat.Y, HeightMeters * 100);
			return true;
		}
		FVector2D XY;
		if (!const_cast<UGlobalCoordinates*>(GlobalCoordinates)->GetUnrealCoordinatesFromCRS(LonLat.X, LonLat.Y, FromWGS84, XY)) return false;
		OutWorld = FVector(XY, HeightMeters * 100);
		return true;
	};

	double LastHeight = bHasGrid ? Shape.CellHeights.CreateConstIterator()->Value : Shape.Level;
	if (!Shape.bHasLevel && !bHasGrid)
	{
		for (const FLCTerrainRing& Ring : Shape.Rings)
		{
			if (const double* Known = Ring.Heights.FindByPredicate([](double Height) { return !FMath::IsNaN(Height); }))
			{
				LastHeight = *Known;
				break;
			}
		}
	}

	TSet<int32> UnknownPoints;
	TArray<TArray<FVector>> Rings;
	int32 NumPoints = 0;
	for (int32 RingIdx = 0; RingIdx < Shape.Rings.Num(); RingIdx++)
	{
		const FLCTerrainRing& Ring = Shape.Rings[RingIdx];
		TArray<FVector>& Points = Rings.AddDefaulted_GetRef();
		for (int32 i = 0; i < Ring.Points.Num(); i++, NumPoints++)
		{
			const FVector2D& LonLat = Ring.Points[i];
			if (bHasGrid)
			{
				if (const TOptional<double> Sampled = Shape.SampleCells(LonLat)) LastHeight = *Sampled;
				else if (RingIdx == 0) UnknownPoints.Add(NumPoints);
			}
			else if (!Shape.bHasLevel)
			{
				if (!Ring.Heights.IsValidIndex(i) || FMath::IsNaN(Ring.Heights[i])) UnknownPoints.Add(NumPoints);
				else LastHeight = Ring.Heights[i];
			}

			FVector WorldPos;
			if (!ToWorldPos(LonLat, LastHeight, WorldPos)) return nullptr;
			Points.Add(WorldPos);
		}
	}

	ALCWaterBody* WaterBody = ALCWaterBody::Spawn(GetWorld(), GlobalCoordinates, FBox(Rings[0]).GetCenter());
	if (!WaterBody) return nullptr;

	WaterBody->Settings = Settings;
	WaterBody->bFollowTerrain = !Shape.bHasLevel;
	WaterBody->LineWidth = LineWidths.Get(Shape.Fields);
	WaterBody->UnknownPoints = MoveTemp(UnknownPoints);

	USplineComponent* Spline = WaterBody->SplineComponent;
	Spline->SetClosedLoop(Shape.bArea, false);
	Spline->SetSplinePoints(Rings[0], ESplineCoordinateSpace::World);
	UOSMUserData::Set(Spline, Shape.Fields);

	const FTransform Frame = WaterBody->GetActorTransform();
	for (int32 Ring = 1; Ring < Rings.Num(); Ring++)
	{
		TArray<FVector>& Points = WaterBody->Holes.AddDefaulted_GetRef().Points;
		for (const FVector& Point : Rings[Ring]) Points.Add(Frame.InverseTransformPosition(Point));
	}

	if (bHasGrid)
	{
		const FVector2D RefCenter = (FVector2D(Shape.CellHeights.CreateConstIterator()->Key) + 0.5) * Shape.CellSize;
		FVector RefP0, RefP1;
		WaterBody->SampleRadius = (ToWorldPos(RefCenter, 0, RefP0) && ToWorldPos(RefCenter + FVector2D(0, Shape.CellSize.Y), 0, RefP1))
			? 2.0 * FVector::Distance(RefP0, RefP1)
			: 2.0 * Shape.CellSize.Y * MetersPerDegree * 100.0;
		WaterBody->HeightSamples.Reserve(Shape.CellHeights.Num());
		for (const TPair<FIntPoint, double>& Pair : Shape.CellHeights)
		{
			FVector WorldPos;
			if (ToWorldPos((FVector2D(Pair.Key) + 0.5) * Shape.CellSize, Pair.Value, WorldPos))
			{
				WaterBody->HeightSamples.Add(Frame.InverseTransformPosition(WorldPos));
			}
		}
	}
	return WaterBody;
}
