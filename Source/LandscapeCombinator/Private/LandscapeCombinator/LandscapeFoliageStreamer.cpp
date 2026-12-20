// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#include "LandscapeCombinator/LandscapeFoliageStreamer.h"
#include "LandscapeCombinator/LandscapeFoliageChunks.h"
#include "LandscapeCombinator/LandscapeFoliageGrid.h"
#include "LandscapeCombinator/LandscapeFoliageSampling.h"
#include "LandscapeCombinator/LandscapeMesh.h"
#include "LCCommon/LCBlueprintLibrary.h"
#include "LandscapeCombinator/LandscapeMeshSpawner.h"
#include "LandscapeCombinator/LandscapeSpawner.h"

#include "Algo/Sort.h"
#include "Async/Async.h"
#include "Components/HierarchicalInstancedStaticMeshComponent.h"
#include "Components/SceneComponent.h"
#include "ConcurrencyHelpers/Concurrency.h"
#include "Coordinates/GlobalCoordinates.h"
#include "Coordinates/LevelCoordinates.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerController.h"
#include "GDALInterface/GDALInterface.h"
#include "HAL/PlatformTime.h"
#include "LandscapeProxy.h"
#include "LandscapeStreamingProxy.h"
#include "LCCommon/LCPositionBasedGeneration.h"
#include "Misc/EngineVersionComparison.h"
#include "Misc/ScopeLock.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "SplineImporter/OGRArealIndex.h"
#include "SplineImporter/OGRGeometry.h"
#include <memory>

#if WITH_EDITOR
#include "LevelEditorViewport.h"
#endif

namespace
{
	constexpr double AglProbeUpCm = 500.0;
	constexpr double AglProbeExtraDownCm = 500.0;
	constexpr double EditorProbeDownCm = 200000.0;
	constexpr double ScanMoveThresholdCm = 300.0;
	constexpr double AnchorRecenterDistanceCm = 500000.0;
	constexpr double DefaultVerticalTraceSpanCm = 200000.0;
	constexpr float MinDensityClamp = 0.0001f;
	constexpr uint8 MaxEmptyRetries = 3;
	constexpr double EmptyRetryDelaySeconds = 1.5;
	constexpr int32 CommitDeadlineCheckMask = 15;

#if UE_VERSION_OLDER_THAN(5, 4, 0)
	constexpr bool AllowShrinkingNo = false;
#else
	constexpr EAllowShrinking AllowShrinkingNo = EAllowShrinking::No;
#endif

	void EnsureBitCount(TBitArray<>& Bits, int32 Count)
	{
		if (Bits.Num() != Count)
		{
			Bits.SetNum(Count, false);
		}
	}

	bool HasAnyBitSet(const TBitArray<>& Bits)
	{
		return Bits.Find(true) != INDEX_NONE;
	}

	bool IsBitSet(const TBitArray<>& Bits, int32 Index)
	{
		return Index >= 0 && Index < Bits.Num() && Bits[Index];
	}

	int32 GetTerrainActorPriority(const AActor* Actor)
	{
		if (const ALandscapeMesh* Mesh = Cast<ALandscapeMesh>(Actor))
		{
			int32 MaxPriority = MIN_int32;
			for (const FLandscapeMeshHeightmap& Heightmap : Mesh->Heightmaps)
			{
				MaxPriority = FMath::Max(MaxPriority, Heightmap.Priority);
			}
			return MaxPriority;
		}
		return Actor ? MAX_int32 : MIN_int32;
	}

	struct FProjectedBounds
	{
		FBox ExpandedBox;
		FVector Center = FVector::ZeroVector;
		FVector Up = FVector::UpVector;
		int32 Priority = MAX_int32;
	};

	void AppendProjectedBounds(TArray<FProjectedBounds>& Out, const UGlobalCoordinates* Coordinates, const FBox& Box, double ExpandCm, int32 Priority)
	{
		if (!Box.IsValid) return;
		const FVector BoxCenter = Box.GetCenter();
		FVector LocalUp = UGlobalCoordinates::Up(Coordinates, BoxCenter);
		if (LocalUp.IsNearlyZero()) LocalUp = FVector::UpVector;
		Out.Add({ Box.ExpandBy(ExpandCm), BoxCenter, LocalUp, Priority });
	}

	double TangentDistSquared(const FVector& A, const FVector& B, const FVector& Up)
	{
		const FVector Delta = A - B;
		const double V = FVector::DotProduct(Delta, Up);
		return FMath::Max(0.0, Delta.SizeSquared() - V * V);
	}

	bool OverlapsProjectedBounds(const FProjectedBounds& Bounds, const FVector& Point)
	{
		const FVector Delta = Point - Bounds.Center;
		const FVector Flattened = Point - Bounds.Up * FVector::DotProduct(Delta, Bounds.Up);
		return Bounds.ExpandedBox.IsInsideOrOn(Flattened);
	}
}

struct ALandscapeFoliageStreamer::FInProgressCommit
{
	FLCFoliageCompletedBatch Batch;
	TBitArray<> ValidCommit;
	TArray<double> MinSlopeDots;
	TArray<TArray<FTransform>> LocalTransformsByMesh;
	int32 NextCandidateIndex = 0;
	int32 MaxHitTerrainPriority = MIN_int32;
	bool bDidTrace = false;
	bool bAnyBlockingHit = false;
	int32 TotalAdded = 0;
};

ALandscapeFoliageStreamer::ALandscapeFoliageStreamer()
{
	PrimaryActorTick.bCanEverTick = true;
	PrimaryActorTick.bStartWithTickEnabled = true;

	USceneComponent* Root = CreateDefaultSubobject<USceneComponent>(TEXT("Root"));
	Root->SetMobility(EComponentMobility::Static);
	SetRootComponent(Root);

	SetActorEnableCollision(false);
	SetCanBeDamaged(false);

	ChunkStore = MakeUnique<FLCFoliageChunkStore>();
	Mailbox = MakeShared<FLCFoliageAsyncMailbox, ESPMode::ThreadSafe>();
}

ALandscapeFoliageStreamer::ALandscapeFoliageStreamer(FVTableHelper& Helper)
	: Super(Helper)
{
}

ALandscapeFoliageStreamer::~ALandscapeFoliageStreamer() = default;

bool ALandscapeFoliageStreamer::ShouldTickIfViewportsOnly() const
{
	return bEditorPreviewActive && bEnabled;
}

void ALandscapeFoliageStreamer::OnConstruction(const FTransform& Transform)
{
	Super::OnConstruction(Transform);

	if (!GetActorQuat().Equals(FQuat::Identity, KINDA_SMALL_NUMBER) || !GetActorScale3D().Equals(FVector::OneVector, KINDA_SMALL_NUMBER))
	{
		if (USceneComponent* Root = GetRootComponent())
		{
			const EComponentMobility::Type PrevMobility = Root->Mobility;
			if (PrevMobility != EComponentMobility::Movable)
			{
				Root->SetMobility(EComponentMobility::Movable);
			}
			SetActorTransform(FTransform(FQuat::Identity, GetActorLocation(), FVector::OneVector));
			if (PrevMobility != EComponentMobility::Movable)
			{
				Root->SetMobility(PrevMobility);
			}
		}
	}
}

void ALandscapeFoliageStreamer::BeginPlay()
{
	Super::BeginPlay();
	RebindExternalDelegates();
	bMeshComponentsDirty = true;
	bGridDirty = true;
}

void ALandscapeFoliageStreamer::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	Clear();
	UnbindExternalDelegates();
	Super::EndPlay(EndPlayReason);
}

void ALandscapeFoliageStreamer::Destroyed()
{
	Clear();
	UnbindExternalDelegates();
	Super::Destroyed();
}

void ALandscapeFoliageStreamer::BeginDestroy()
{
	CancelInFlightJobs();
	UnbindExternalDelegates();
	Super::BeginDestroy();
}

#if WITH_EDITOR
void ALandscapeFoliageStreamer::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
	Super::PostEditChangeProperty(PropertyChangedEvent);
	bMeshComponentsDirty = true;
	if (bEditorPreviewActive || (GetWorld() && (GetWorld()->WorldType == EWorldType::Game || GetWorld()->WorldType == EWorldType::PIE)))
	{
		Refresh();
	}
}
#endif

void ALandscapeFoliageStreamer::AbortInProgressCommit()
{
	if (!InProgressCommit.IsValid()) return;

	const FLCFoliageCellKey Key = InProgressCommit->Batch.Key;
	const TBitArray<> ValidCommit = InProgressCommit->ValidCommit;
	InProgressCommit.Reset();

	FCellData* Cell = ActiveCells.Find(Key);
	if (!Cell) return;

	const int32 NumLayers = FoliageLayers.Num();
	EnsureBitCount(Cell->BuiltLayers, NumLayers);
	EnsureBitCount(Cell->InFlightLayers, NumLayers);
	EnsureBitCount(Cell->StaleLayers, NumLayers);

	for (int32 LayerIdx = 0; LayerIdx < NumLayers; ++LayerIdx)
	{
		if (IsBitSet(ValidCommit, LayerIdx))
		{
			Cell->InFlightLayers[LayerIdx] = false;
			Cell->StaleLayers[LayerIdx] = false;
		}
	}

	if (!HasAnyBitSet(Cell->BuiltLayers) && !HasAnyBitSet(Cell->InFlightLayers) && !HasAnyInstances(*Cell))
	{
		ActiveCells.Remove(Key);
	}
}

void ALandscapeFoliageStreamer::CancelInFlightJobs()
{
	if (HasAnyFlags(RF_BeginDestroyed | RF_FinishDestroyed) || ActiveCells.IsEmpty())
	{
		InProgressCommit.Reset();
	}
	else
	{
		AbortInProgressCommit();
	}
	if (!Mailbox.IsValid()) return;
	Mailbox->Epoch.IncrementExchange();
	FScopeLock Lock(&Mailbox->Mutex);
	Mailbox->Completed.Reset();
}

void ALandscapeFoliageStreamer::Refresh()
{
	if (!Mailbox.IsValid())
	{
		Mailbox = MakeShared<FLCFoliageAsyncMailbox, ESPMode::ThreadSafe>();
	}
	ClearCellsOnly();
	CancelInFlightJobs();
	bMeshComponentsDirty = true;
	bHasScanned = false;
	bGridDirty = true;

	if (const UWorld* World = GetWorld(); World && World->WorldType == EWorldType::Editor)
	{
		bEditorPreviewActive = true;
		RebindExternalDelegates();
	}
}

void ALandscapeFoliageStreamer::Clear()
{
	ClearCellsOnly();
	CancelInFlightJobs();
	bHasScanned = false;
	bGridDirty = true;
	bEditorPreviewActive = false;
}

void ALandscapeFoliageStreamer::SetPointFilter(FLCFoliagePointFilter InFilter)
{
	PointFilter = MoveTemp(InFilter);
}

void ALandscapeFoliageStreamer::SetCandidateFilter(FLCFoliageCandidateFilter InFilter)
{
	if (InFilter)
	{
		CandidateFilter = MakeShared<FLCFoliageCandidateFilter, ESPMode::ThreadSafe>(MoveTemp(InFilter));
	}
	else
	{
		CandidateFilter.Reset();
	}
}

bool ALandscapeFoliageStreamer::OnGenerate(FName SpawnedActorsPathOverride, bool bIsUserInitiated)
{
	TWeakObjectPtr<ALandscapeFoliageStreamer> WeakThis(this);
	auto Execute = [WeakThis]() -> bool
	{
		if (!WeakThis.IsValid()) return false;
		WeakThis->bEnabled = true;
		WeakThis->RebindExternalDelegates();
		WeakThis->Refresh();
		return true;
	};
	return IsInGameThread() ? Execute() : Concurrency::RunOnGameThreadAndWait(Execute);
}

bool ALandscapeFoliageStreamer::Cleanup_Implementation(bool bSkipPrompt)
{
	ResetCancelIfIdle();
	TWeakObjectPtr<ALandscapeFoliageStreamer> WeakThis(this);
	auto Execute = [WeakThis]() -> bool
	{
		if (!WeakThis.IsValid()) return false;
		WeakThis->bEnabled = false;
		WeakThis->Clear();
		return true;
	};
	return IsInGameThread() ? Execute() : Concurrency::RunOnGameThreadAndWait(Execute);
}

void ALandscapeFoliageStreamer::RebindExternalDelegates()
{
	UnbindExternalDelegates();

	UWorld* World = GetWorld();
	if (!World) return;

	TSet<ULCPositionBasedGeneration*> BoundTiles;
	auto BindTiles = [&](ULCPositionBasedGeneration* Tiles)
	{
		if (!IsValid(Tiles) || BoundTiles.Contains(Tiles)) return;
		BoundTiles.Add(Tiles);
		FDelegateHandle Handle = Tiles->OnTilesGenerated.AddUObject(this, &ALandscapeFoliageStreamer::OnTerrainTilesGenerated);
		TerrainTileHandles.Emplace(Tiles, Handle);
	};

	for (TActorIterator<ALandscapeMeshSpawner> It(World); It; ++It)
	{
		BindTiles(It->PositionBasedGeneration);
	}
	for (TActorIterator<ALandscapeSpawner> It(World); It; ++It)
	{
		BindTiles(It->PositionBasedGeneration);
	}

	TSet<AOGRGeometry*> BoundGeometries;
	auto BindList = [&](const TArray<TObjectPtr<AOGRGeometry>>& List)
	{
		for (AOGRGeometry* Geom : List)
		{
			if (!IsValid(Geom) || BoundGeometries.Contains(Geom)) continue;
			BoundGeometries.Add(Geom);
			FDelegateHandle Handle = Geom->OnGeometriesAdded.AddUObject(this, &ALandscapeFoliageStreamer::OnGeometryDataAdded);
			GeometryHandles.Emplace(Geom, Handle);
		}
	};

	BindList(IncludeGeometries);
	BindList(ExcludeGeometries);
}

void ALandscapeFoliageStreamer::UnbindExternalDelegates()
{
	for (const TPair<TWeakObjectPtr<ULCPositionBasedGeneration>, FDelegateHandle>& Entry : TerrainTileHandles)
	{
		if (ULCPositionBasedGeneration* Tiles = Entry.Key.Get())
		{
			Tiles->OnTilesGenerated.Remove(Entry.Value);
		}
	}
	TerrainTileHandles.Reset();

	for (const TPair<TWeakObjectPtr<AOGRGeometry>, FDelegateHandle>& Entry : GeometryHandles)
	{
		if (AOGRGeometry* Geom = Entry.Key.Get())
		{
			Geom->OnGeometriesAdded.Remove(Entry.Value);
		}
	}
	GeometryHandles.Reset();
}

void ALandscapeFoliageStreamer::OnTerrainTilesGenerated(const TArray<TSoftObjectPtr<UObject>>& TerrainObjects)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(LandscapeFoliageStreamer_OnTerrainTilesGenerated);

	if (ActiveCells.IsEmpty())
	{
		CancelInFlightJobs();
		bGridDirty = true;
		return;
	}

	const double ExpandCm = static_cast<double>(FMath::Max(GridCellSizeCm, 200.f)) * 0.75;
	const UGlobalCoordinates* Coordinates = GetCoordinates();
	TArray<FProjectedBounds> BoundsList;
	BoundsList.Reserve(TerrainObjects.Num());
	for (const TSoftObjectPtr<UObject>& Obj : TerrainObjects)
	{
		if (const AActor* Actor = Cast<AActor>(Obj.Get()); IsValidSurfaceActor(Actor))
		{
			AppendProjectedBounds(BoundsList, Coordinates, Actor->GetComponentsBoundingBox(true), ExpandCm, GetTerrainActorPriority(Actor));
		}
	}

	if (BoundsList.IsEmpty()) return;

	InvalidateCellsByPredicate([&BoundsList](const FCellData& Cell)
	{
		for (const FProjectedBounds& Bounds : BoundsList)
		{
			if (Cell.TerrainPriority > MIN_int32 && Bounds.Priority < Cell.TerrainPriority) continue;
			if (OverlapsProjectedBounds(Bounds, Cell.Center))
			{
				return true;
			}
		}
		return false;
	});
}

void ALandscapeFoliageStreamer::OnGeometryDataAdded(const FBox2D& LonLatBounds)
{
	if (!IsInGameThread())
	{
		TWeakObjectPtr<ALandscapeFoliageStreamer> WeakThis(this);
		AsyncTask(ENamedThreads::GameThread, [WeakThis, LonLatBounds]()
		{
			if (WeakThis.IsValid())
			{
				WeakThis->OnGeometryDataAdded(LonLatBounds);
			}
		});
		return;
	}

	TRACE_CPUPROFILER_EVENT_SCOPE(LandscapeFoliageStreamer_OnGeometryDataAdded);

	if (ActiveCells.IsEmpty())
	{
		CancelInFlightJobs();
		bGridDirty = true;
		return;
	}

	if (!LonLatBounds.bIsValid)
	{
		InvalidateAll();
		return;
	}

	const double CellSizeCm = static_cast<double>(FMath::Max(GridCellSizeCm, 200.f));
	const UGlobalCoordinates* Coordinates = GetCoordinates();
	const double BodyRadiusCm = Coordinates ? Coordinates->BodyRadiusCm : 637100000.0;
	InvalidateCellsByPredicate([&LonLatBounds, CellSizeCm, BodyRadiusCm](const FCellData& Cell)
	{
		return !Cell.bHasLonLat || LCFoliageGrid::OverlapsLonLatBox(Cell.CenterLonLat, LonLatBounds, CellSizeCm, BodyRadiusCm);
	});
}

void ALandscapeFoliageStreamer::InvalidateBounds(const TArray<FBox>& WorldBounds)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(LandscapeFoliageStreamer_InvalidateBounds);

	if (WorldBounds.IsEmpty() || ActiveCells.IsEmpty()) return;

	const double ExpandCm = static_cast<double>(FMath::Max(GridCellSizeCm, 200.f)) * 0.75;
	const UGlobalCoordinates* Coordinates = GetCoordinates();
	TArray<FProjectedBounds> BoundsList;
	BoundsList.Reserve(WorldBounds.Num());
	for (const FBox& Box : WorldBounds)
	{
		AppendProjectedBounds(BoundsList, Coordinates, Box, ExpandCm, MAX_int32);
	}

	if (BoundsList.IsEmpty()) return;

	InvalidateCellsByPredicate([&BoundsList](const FCellData& Cell)
	{
		for (const FProjectedBounds& Bounds : BoundsList)
		{
			if (OverlapsProjectedBounds(Bounds, Cell.Center))
			{
				return true;
			}
		}
		return false;
	});
}

void ALandscapeFoliageStreamer::InvalidateAll()
{
	if (ActiveCells.IsEmpty())
	{
		bGridDirty = true;
		return;
	}
	InvalidateCellsByPredicate([](const FCellData&) { return true; });
}

bool ALandscapeFoliageStreamer::HasAnyInstances(const FCellData& Cell) const
{
	for (const TArray<int32>& List : Cell.MeshInstances)
	{
		if (!List.IsEmpty()) return true;
	}
	return false;
}

bool ALandscapeFoliageStreamer::HasInstancesForLayer(const FCellData& Cell, int32 LayerIdx) const
{
	if (!LayerMeshSlots.IsValidIndex(LayerIdx)) return false;
	for (const int32 MeshIdx : LayerMeshSlots[LayerIdx])
	{
		if (Cell.MeshInstances.IsValidIndex(MeshIdx) && !Cell.MeshInstances[MeshIdx].IsEmpty())
		{
			return true;
		}
	}
	return false;
}

void ALandscapeFoliageStreamer::ApplyChunkRemovalBatch(FLCFoliageRemovalBatch& Batch, bool bForceFlushTrees)
{
	if (Batch.IsEmpty()) return;

	ChunkStore->ApplyRemovalBatch(Batch, MeshComponents, [this](const FLCFoliageCellKey& MovedKey, int32 MeshIdx, int32 SlotIndex, int32 NewIdx)
	{
		if (FCellData* MovedCell = ActiveCells.Find(MovedKey))
		{
			if (MovedCell->MeshInstances.IsValidIndex(MeshIdx) && MovedCell->MeshInstances[MeshIdx].IsValidIndex(SlotIndex))
			{
				MovedCell->MeshInstances[MeshIdx][SlotIndex] = NewIdx;
			}
		}
	});

	if (bForceFlushTrees)
	{
		ChunkStore->FlushDirtyTrees(FPlatformTime::Seconds(), true);
	}
}

void ALandscapeFoliageStreamer::InvalidateCellsByPredicate(TFunctionRef<bool(const FCellData&)> Predicate)
{
	const int32 NumLayers = FoliageLayers.Num();
	bool bAnyInvalidated = false;
	bool bAbortInProgress = false;

	for (TPair<FLCFoliageCellKey, FCellData>& Pair : ActiveCells)
	{
		if (!Predicate(Pair.Value)) continue;

		FCellData& Cell = Pair.Value;
		EnsureBitCount(Cell.BuiltLayers, NumLayers);
		EnsureBitCount(Cell.InFlightLayers, NumLayers);
		EnsureBitCount(Cell.StaleLayers, NumLayers);

		if (InProgressCommit.IsValid() && InProgressCommit->Batch.Key == Pair.Key)
		{
			bAbortInProgress = true;
		}

		for (int32 LayerIdx = 0; LayerIdx < NumLayers; ++LayerIdx)
		{
			if (Cell.InFlightLayers[LayerIdx])
			{
				Cell.StaleLayers[LayerIdx] = true;
			}
			Cell.BuiltLayers[LayerIdx] = false;
		}
		Cell.EmptyRetryCount = 0;
		Cell.NextRetryTime = 0.0;
		bAnyInvalidated = true;
	}

	if (!bAnyInvalidated) return;

	if (bAbortInProgress)
	{
		AbortInProgressCommit();
	}

	bGridDirty = true;
}

UGlobalCoordinates* ALandscapeFoliageStreamer::GetCoordinates()
{
	if (!CachedCoordinates.IsValid())
	{
		CachedCoordinates = ALevelCoordinates::GetGlobalCoordinatesFor(this, false);
	}
	return CachedCoordinates.Get();
}

void ALandscapeFoliageStreamer::EnsureAnchorAt(const FVector& Anchor)
{
	if (!bHasAnchor)
	{
		if (USceneComponent* Root = GetRootComponent())
		{
			Root->SetMobility(EComponentMobility::Movable);
			SetActorTransform(FTransform(FQuat::Identity, Anchor, FVector::OneVector));
			Root->SetMobility(EComponentMobility::Static);
		}
		AnchorLocation = Anchor;
		bHasAnchor = true;
		bMeshComponentsDirty = true;
		return;
	}

	const bool bTransformDrifted = !GetActorQuat().Equals(FQuat::Identity, KINDA_SMALL_NUMBER)
		|| !GetActorScale3D().Equals(FVector::OneVector, KINDA_SMALL_NUMBER);
	if (!bTransformDrifted && FVector::DistSquared(Anchor, AnchorLocation) <= FMath::Square(AnchorRecenterDistanceCm))
	{
		return;
	}

	ShiftAnchorTo(Anchor);
}

void ALandscapeFoliageStreamer::ShiftAnchorTo(const FVector& NewAnchor)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(LandscapeFoliageStreamer_ShiftAnchorTo);

	const FVector AnchorDelta = NewAnchor - AnchorLocation;
	CancelInFlightJobs();

	for (TPair<FLCFoliageCellKey, FCellData>& Pair : ActiveCells)
	{
		Pair.Value.InFlightLayers.Init(false, FoliageLayers.Num());
		Pair.Value.StaleLayers.Init(false, FoliageLayers.Num());
	}

	ChunkStore->ShiftAnchor(*this, MeshComponents, NewAnchor, AnchorDelta);
	AnchorLocation = NewAnchor;
	bGridDirty = true;
}

void ALandscapeFoliageStreamer::EnsureMeshComponents()
{
	if (!bMeshComponentsDirty) return;

	DestroyMeshComponents();
	if (!GetRootComponent()) return;

	ChunkStore->Configure(FoliageLayers, CellsPerChunk, MeshComponents, LayerMeshSlots, MaxActiveStreamRadiusCm);
	bMeshComponentsDirty = false;
}

void ALandscapeFoliageStreamer::DestroyMeshComponents()
{
	InProgressCommit.Reset();
	ActiveCells.Reset();
	PendingCells.Reset();
	LayerMeshSlots.Reset();
	ChunkStore->Reset(MeshComponents);
	MaxActiveStreamRadiusCm = 0.0;
}

void ALandscapeFoliageStreamer::ClearCellsOnly()
{
	InProgressCommit.Reset();
	ActiveCells.Reset();
	PendingCells.Reset();
	ChunkStore->ClearChunks(MeshComponents);
}

bool ALandscapeFoliageStreamer::ResolveViewGround(const UWorld& World, const UGlobalCoordinates* Coordinates, FVector& OutGroundPos, FVector& OutUp, AActor*& OutIgnoredActor) const
{
	FVector ReferencePos = FVector::ZeroVector;
	bool bHaveView = false;
	bool bIsEditorCamera = false;
	OutIgnoredActor = nullptr;

	if (const APlayerController* Controller = World.GetFirstPlayerController())
	{
		if (APawn* Pawn = Controller->GetPawn())
		{
			ReferencePos = Pawn->GetActorLocation();
			OutIgnoredActor = Pawn;
		}
		else
		{
			FRotator ViewRot;
			Controller->GetPlayerViewPoint(ReferencePos, ViewRot);
		}
		bHaveView = true;
	}
#if WITH_EDITOR
	else if (World.WorldType == EWorldType::Editor && ULCBlueprintLibrary::GetEditorViewClientPosition(ReferencePos))
	{
		bHaveView = true;
		bIsEditorCamera = true;
	}
#endif

	if (!bHaveView) return false;

	OutUp = UGlobalCoordinates::Up(Coordinates, ReferencePos);

	FCollisionQueryParams Params(SCENE_QUERY_STAT(LandscapeFoliageStreamerAgl), false);
	if (OutIgnoredActor)
	{
		Params.AddIgnoredActor(OutIgnoredActor);
	}

	const double MaxAglCm = static_cast<double>(MaxAltitudeAGLM) * 100.0;
	const double ProbeDownCm = bIsEditorCamera ? FMath::Max(MaxAglCm, EditorProbeDownCm) : (MaxAglCm + AglProbeExtraDownCm);
	TArray<FHitResult> Hits;
	const FVector TraceStart = ReferencePos + OutUp * AglProbeUpCm;
	const FVector TraceEnd = ReferencePos - OutUp * ProbeDownCm;
	World.LineTraceMultiByChannel(Hits, TraceStart, TraceEnd, ECC_Visibility, Params);
	const FHitResult* BestHit = nullptr;
	for (const FHitResult& Candidate : Hits)
	{
		if (IsValidSurfaceActor(Candidate.GetActor()) && (!BestHit || Candidate.Distance < BestHit->Distance))
		{
			BestHit = &Candidate;
		}
	}
	if (!BestHit) return false;
	const FHitResult& Hit = *BestHit;

	if (!bIsEditorCamera)
	{
		const double AglCm = FVector::DotProduct(ReferencePos - Hit.ImpactPoint, OutUp);
		if (AglCm > MaxAglCm)
		{
			return false;
		}
	}

	OutGroundPos = Hit.ImpactPoint;
	return true;
}

bool ALandscapeFoliageStreamer::IsValidSurfaceActor(const AActor* Actor) const
{
	if (!Actor) return false;

	if (SurfaceSelection.ActorSelectionMode == EActorSelectionMode::Actor)
	{
		const AActor* Target = SurfaceSelection.Actor.Get();
		if (!Target) return false;
		if (Actor == Target) return true;
		if (const ALandscapeProxy* Proxy = Cast<ALandscapeProxy>(Actor))
		{
			return Proxy->GetLandscapeActor() == Target;
		}
		return false;
	}

	if (SurfaceSelection.ActorTag.IsNone())
	{
		return Actor->IsA<ALandscapeMesh>() || Actor->IsA<ALandscapeProxy>();
	}

	if (Actor->ActorHasTag(SurfaceSelection.ActorTag))
	{
		return true;
	}

	if (const ALandscapeProxy* Proxy = Cast<ALandscapeProxy>(Actor))
	{
		if (const AActor* LandscapeActor = Proxy->GetLandscapeActor())
		{
			return LandscapeActor->ActorHasTag(SurfaceSelection.ActorTag);
		}
	}

	return false;
}

double ALandscapeFoliageStreamer::ComputeVerticalTraceSpanCm(const UGlobalCoordinates* Coordinates) const
{
	if (UGlobalCoordinates::IsSphere(Coordinates) && Coordinates->BodyRadiusCm > 0.0)
	{
		return FMath::Min(DefaultVerticalTraceSpanCm, Coordinates->BodyRadiusCm * 0.25);
	}
	return DefaultVerticalTraceSpanCm;
}

void ALandscapeFoliageStreamer::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);

	TRACE_CPUPROFILER_EVENT_SCOPE(LandscapeFoliageStreamer_Tick);

	UWorld* World = GetWorld();
	if (!World) return;
	const bool bPlayWorld = World->WorldType == EWorldType::Game || World->WorldType == EWorldType::PIE;
	const bool bEditorWorld = World->WorldType == EWorldType::Editor && bEditorPreviewActive;
	if (!bPlayWorld && !bEditorWorld) return;
	if (!bEnabled || FoliageLayers.IsEmpty()) return;

	UGlobalCoordinates* Coordinates = GetCoordinates();
	FVector GroundPos;
	FVector Up;
	AActor* IgnoredActor = nullptr;
	if (!ResolveViewGround(*World, Coordinates, GroundPos, Up, IgnoredActor))
	{
		return;
	}

	const double NowSeconds = FPlatformTime::Seconds();
	const bool bMovedEnough = !bHasScanned || FVector::DistSquared(GroundPos, LastScanLocation) >= FMath::Square(ScanMoveThresholdCm);
	if (bGridDirty || bMovedEnough)
	{
		EvictOutOfRangeCells(GroundPos, Up);
	}

	EnsureAnchorAt(GroundPos);
	EnsureMeshComponents();
	if (ChunkStore->IsEmpty() || MaxActiveStreamRadiusCm <= 0.0) return;

	DrainCompletedBatches(*World, Coordinates, GroundPos, Up, IgnoredActor, NowSeconds);
	QueueRetryCells(GroundPos, Up, NowSeconds);

	if (bGridDirty || bMovedEnough)
	{
		RebuildPendingQueue(Coordinates, GroundPos);
		LastScanLocation = GroundPos;
		bHasScanned = true;
		bGridDirty = false;
	}

	const double ReferenceAltCm = LCFoliageGrid::ComputeAltitudeCm(Coordinates, GroundPos);
	DispatchAsyncCells(Coordinates, ReferenceAltCm);

	bool bHasCompletedQueued = false;
	if (Mailbox.IsValid())
	{
		FScopeLock Lock(&Mailbox->Mutex);
		bHasCompletedQueued = !Mailbox->Completed.IsEmpty();
	}
	const bool bFinishedStreaming = PendingCells.IsEmpty()
		&& !InProgressCommit.IsValid()
		&& !bHasCompletedQueued
		&& (!Mailbox.IsValid() || Mailbox->InFlightCount.Load() == 0);
	ChunkStore->FlushDirtyTrees(NowSeconds, bFinishedStreaming);
}

void ALandscapeFoliageStreamer::EvictOutOfRangeCells(const FVector& GroundPos, const FVector& Up)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(LandscapeFoliageStreamer_EvictOutOfRangeCells);

	if (ActiveCells.IsEmpty()) return;

	const int32 NumLayers = FoliageLayers.Num();
	const int32 NumMeshes = ChunkStore->GetMeshCount();

	TArray<double> LayerEvictSq;
	LayerEvictSq.SetNum(NumLayers);
	for (int32 LayerIdx = 0; LayerIdx < NumLayers; ++LayerIdx)
	{
		const float EvictCm = FMath::Max(FoliageLayers[LayerIdx].EvictRadiusCm, FoliageLayers[LayerIdx].StreamRadiusCm + 200.f);
		LayerEvictSq[LayerIdx] = FMath::Square(static_cast<double>(EvictCm));
	}

	FLCFoliageRemovalBatch RemovalBatch = ChunkStore->BeginRemovalBatch();
	TArray<FLCFoliageCellKey> FullEvictKeys;
	TBitArray<> EvictLayers(false, NumLayers);

	for (TPair<FLCFoliageCellKey, FCellData>& Pair : ActiveCells)
	{
		FCellData& Cell = Pair.Value;
		EnsureBitCount(Cell.BuiltLayers, NumLayers);
		EnsureBitCount(Cell.InFlightLayers, NumLayers);
		EnsureBitCount(Cell.StaleLayers, NumLayers);

		const double DistSq = TangentDistSquared(Cell.Center, GroundPos, Up);
		EvictLayers.Init(false, NumLayers);
		bool bAnyLayerEvicted = false;
		const bool bIsInProgressCell = InProgressCommit.IsValid() && InProgressCommit->Batch.Key == Pair.Key;

		for (int32 LayerIdx = 0; LayerIdx < NumLayers; ++LayerIdx)
		{
			if (DistSq <= LayerEvictSq[LayerIdx]) continue;
			const bool bEvictInProgress = bIsInProgressCell && IsBitSet(InProgressCommit->ValidCommit, LayerIdx);
			if (Cell.BuiltLayers[LayerIdx] || bEvictInProgress || HasInstancesForLayer(Cell, LayerIdx))
			{
				EvictLayers[LayerIdx] = true;
				bAnyLayerEvicted = true;
				if (bEvictInProgress)
				{
					InProgressCommit->ValidCommit[LayerIdx] = false;
					Cell.InFlightLayers[LayerIdx] = false;
					Cell.StaleLayers[LayerIdx] = false;
				}
			}
		}

		if (bIsInProgressCell && !HasAnyBitSet(InProgressCommit->ValidCommit))
		{
			InProgressCommit.Reset();
		}

		if (bAnyLayerEvicted)
		{
			for (int32 MeshIdx = 0; MeshIdx < NumMeshes; ++MeshIdx)
			{
				const int32 LayerIdx = ChunkStore->GetLayerIndex(MeshIdx);
				if (!IsBitSet(EvictLayers, LayerIdx)) continue;
				if (bIsInProgressCell && InProgressCommit.IsValid() && InProgressCommit->LocalTransformsByMesh.IsValidIndex(MeshIdx))
				{
					InProgressCommit->TotalAdded -= InProgressCommit->LocalTransformsByMesh[MeshIdx].Num();
					InProgressCommit->LocalTransformsByMesh[MeshIdx].Reset();
				}
				if (MeshIdx < Cell.MeshInstances.Num() && !Cell.MeshInstances[MeshIdx].IsEmpty())
				{
					ChunkStore->QueueCellMeshRemoval(RemovalBatch, Pair.Key, MeshIdx, Cell.MeshInstances[MeshIdx]);
					Cell.MeshInstances[MeshIdx].Reset();
				}
			}
			for (int32 LayerIdx = 0; LayerIdx < NumLayers; ++LayerIdx)
			{
				if (EvictLayers[LayerIdx])
				{
					Cell.BuiltLayers[LayerIdx] = false;
				}
			}
		}

		if (!HasAnyBitSet(Cell.BuiltLayers) && !HasAnyBitSet(Cell.InFlightLayers) && !HasAnyInstances(Cell))
		{
			FullEvictKeys.Add(Pair.Key);
		}
	}

	for (const FLCFoliageCellKey& Key : FullEvictKeys)
	{
		ActiveCells.Remove(Key);
	}

	ApplyChunkRemovalBatch(RemovalBatch, false);
}

void ALandscapeFoliageStreamer::QueueRetryCells(const FVector& GroundPos, const FVector& Up, double NowSeconds)
{
	if (ActiveCells.IsEmpty()) return;

	const double MaxRadiusSq = FMath::Square(MaxActiveStreamRadiusCm);
	for (TPair<FLCFoliageCellKey, FCellData>& Pair : ActiveCells)
	{
		FCellData& Cell = Pair.Value;
		if (Cell.EmptyRetryCount == 0 || Cell.EmptyRetryCount > MaxEmptyRetries) continue;
		if (HasAnyBitSet(Cell.InFlightLayers)) continue;
		if (NowSeconds < Cell.NextRetryTime) continue;
		if (TangentDistSquared(Cell.Center, GroundPos, Up) > MaxRadiusSq) continue;

		Cell.BuiltLayers.Init(false, FoliageLayers.Num());
		bGridDirty = true;
	}
}

void ALandscapeFoliageStreamer::RebuildPendingQueue(UGlobalCoordinates* Coordinates, const FVector& GroundPos)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(LandscapeFoliageStreamer_RebuildPendingQueue);

	PendingCells.Reset();

	const int32 NumLayers = FoliageLayers.Num();
	const double CellSizeCm = static_cast<double>(FMath::Max(GridCellSizeCm, 200.f));

	TArray<double> LayerStreamSq;
	LayerStreamSq.SetNum(NumLayers);
	for (int32 LayerIdx = 0; LayerIdx < NumLayers; ++LayerIdx)
	{
		const bool bValidLayer = FoliageLayers[LayerIdx].bEnabled && LayerMeshSlots.IsValidIndex(LayerIdx) && !LayerMeshSlots[LayerIdx].IsEmpty();
		LayerStreamSq[LayerIdx] = bValidLayer ? FMath::Square(static_cast<double>(FoliageLayers[LayerIdx].StreamRadiusCm)) : -1.0;
	}

	LCFoliageGrid::EnumerateCellsInRadius(Coordinates, GroundPos, CellSizeCm, MaxActiveStreamRadiusCm,
		[&](const FLCFoliageCellKey& Key, const FVector& CellCenter, const FVector2D& CenterLonLat, bool bHasLonLat, double DistSq)
	{
		TBitArray<> Wanted(false, NumLayers);
		const FCellData* Existing = ActiveCells.Find(Key);
		bool bAnyWanted = false;

		for (int32 LayerIdx = 0; LayerIdx < NumLayers; ++LayerIdx)
		{
			if (LayerStreamSq[LayerIdx] < 0.0 || DistSq > LayerStreamSq[LayerIdx]) continue;
			if (Existing && (IsBitSet(Existing->BuiltLayers, LayerIdx) || IsBitSet(Existing->InFlightLayers, LayerIdx))) continue;
			Wanted[LayerIdx] = true;
			bAnyWanted = true;
		}
		if (!bAnyWanted) return;

		FPendingCell& Entry = PendingCells.AddDefaulted_GetRef();
		Entry.Key = Key;
		Entry.Center = CellCenter;
		Entry.CenterLonLat = CenterLonLat;
		Entry.bHasLonLat = bHasLonLat;
		Entry.DistSq = DistSq;
		Entry.WantedLayers = MoveTemp(Wanted);
	});

	Algo::Sort(PendingCells, [](const FPendingCell& A, const FPendingCell& B)
	{
		return A.DistSq > B.DistSq;
	});
}

void ALandscapeFoliageStreamer::DispatchAsyncCells(UGlobalCoordinates* Coordinates, double ReferenceAltCm)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(LandscapeFoliageStreamer_DispatchAsyncCells);

	if (PendingCells.IsEmpty() || !Mailbox.IsValid()) return;

	const int32 MaxInFlight = FMath::Clamp(MaxInFlightAsyncCells, 1, 16);
	int32 QueuedCompleted = 0;
	{
		FScopeLock Lock(&Mailbox->Mutex);
		QueuedCompleted = Mailbox->Completed.Num();
	}
	int32 ActiveBacklog = Mailbox->InFlightCount.Load() + QueuedCompleted + (InProgressCommit.IsValid() ? 1 : 0);
	if (ActiveBacklog >= MaxInFlight) return;

	const double CellSizeCm = static_cast<double>(FMath::Max(GridCellSizeCm, 200.f));
	const float EffectiveDensity = FMath::Max(DensityMultiplier, MinDensityClamp);
	const float InvSqrtDensity = 1.f / FMath::Sqrt(EffectiveDensity);
	const int32 EffectiveMaxSamplesPerCell = FMath::Max(64, MaxSamplesPerLayerPerCell);
	const uint64 JobEpoch = Mailbox->Epoch.Load();

	bool bHasIncludeFilters = false;
	TArray<TSharedPtr<const FOGRArealIndex>> IncludeIndices;
	for (const AOGRGeometry* Geom : IncludeGeometries)
	{
		if (!IsValid(Geom)) continue;
		bHasIncludeFilters = true;
		if (TSharedPtr<const FOGRArealIndex> Idx = Geom->GetArealIndex())
		{
			IncludeIndices.Add(MoveTemp(Idx));
		}
	}

	TArray<TSharedPtr<const FOGRArealIndex>> ExcludeIndices;
	for (const AOGRGeometry* Geom : ExcludeGeometries)
	{
		if (!IsValid(Geom)) continue;
		if (TSharedPtr<const FOGRArealIndex> Idx = Geom->GetArealIndex())
		{
			ExcludeIndices.Add(MoveTemp(Idx));
		}
	}

	const int32 NumLayers = FoliageLayers.Num();
	const int32 NumMeshes = ChunkStore->GetMeshCount();

	std::unique_ptr<OGRCoordinateTransformation, void(*)(OGRCoordinateTransformation*)> FlatToWGS84(nullptr, OGRCoordinateTransformation::DestroyCT);
	const bool bHasGeometryFilters = !IncludeGeometries.IsEmpty() || !ExcludeGeometries.IsEmpty();
	if (bHasGeometryFilters && Coordinates && !Coordinates->IsSphere() && !Coordinates->CRS.IsEmpty() && !Coordinates->CRS.Equals(TEXT("EPSG:4326"), ESearchCase::IgnoreCase))
	{
		FlatToWGS84.reset(GDALInterface::MakeTransform(Coordinates->CRS, TEXT("EPSG:4326")));
	}

	while (ActiveBacklog < MaxInFlight && !PendingCells.IsEmpty())
	{
		const FPendingCell Request = PendingCells.Pop(AllowShrinkingNo);

		FCellData& Cell = ActiveCells.FindOrAdd(Request.Key);
		if (Cell.MeshInstances.Num() != NumMeshes)
		{
			Cell.MeshInstances.SetNum(NumMeshes);
		}
		EnsureBitCount(Cell.BuiltLayers, NumLayers);
		EnsureBitCount(Cell.InFlightLayers, NumLayers);
		EnsureBitCount(Cell.StaleLayers, NumLayers);
		Cell.Center = Request.Center;
		Cell.CenterLonLat = Request.CenterLonLat;
		Cell.bHasLonLat = Request.bHasLonLat;

		TBitArray<> Requested(false, NumLayers);
		TArray<FLCFoliageLayerWorkerSpec> WorkerSpecs;
		for (int32 LayerIdx = 0; LayerIdx < NumLayers; ++LayerIdx)
		{
			if (!IsBitSet(Request.WantedLayers, LayerIdx)) continue;
			if (Cell.BuiltLayers[LayerIdx] || Cell.InFlightLayers[LayerIdx]) continue;
			if (!LayerMeshSlots.IsValidIndex(LayerIdx)) continue;

			FLCFoliageLayerWorkerSpec Spec;
			if (LCFoliageSampling::BuildLayerWorkerSpec(FoliageLayers[LayerIdx], LayerIdx, LayerMeshSlots[LayerIdx], InvSqrtDensity, EffectiveMaxSamplesPerCell, Spec))
			{
				Requested[LayerIdx] = true;
				WorkerSpecs.Add(MoveTemp(Spec));
			}
		}

		if (WorkerSpecs.IsEmpty()) continue;

		for (int32 LayerIdx = 0; LayerIdx < NumLayers; ++LayerIdx)
		{
			if (Requested[LayerIdx])
			{
				Cell.InFlightLayers[LayerIdx] = true;
				Cell.StaleLayers[LayerIdx] = false;
			}
		}

		const FLCFoliageCellFrame Frame = LCFoliageGrid::ComputeCellFrame(Coordinates, Request.Key, CellSizeCm, ReferenceAltCm, FlatToWGS84.get());
		Cell.Center = Frame.Center;
		Cell.CenterLonLat = Frame.CenterLonLat;
		Cell.bHasLonLat = Frame.bHasLonLat;

		Mailbox->InFlightCount.IncrementExchange();
		++ActiveBacklog;
		TSharedPtr<FLCFoliageAsyncMailbox, ESPMode::ThreadSafe> MailboxRef = Mailbox;
		const FLCFoliageCellKey CellKey = Request.Key;

		TSharedPtr<FLCFoliageCandidateFilter, ESPMode::ThreadSafe> CandidateFilterRef = CandidateFilter;
		Async(EAsyncExecution::ThreadPool, [MailboxRef, JobEpoch, CellKey, Frame, Requested = MoveTemp(Requested), bHasIncludeFilters, IncludeIndices, ExcludeIndices, CandidateFilterRef, WorkerSpecs = MoveTemp(WorkerSpecs)]()
		{
			LCFoliageSampling::BuildCandidatesOnWorker(MailboxRef, JobEpoch, CellKey, Frame, Requested, bHasIncludeFilters, IncludeIndices, ExcludeIndices, CandidateFilterRef, WorkerSpecs);
		});
	}
}

bool ALandscapeFoliageStreamer::PopNextCompletedBatch(uint64 CurrentEpoch, FLCFoliageCompletedBatch& OutBatch)
{
	if (!Mailbox.IsValid()) return false;

	FScopeLock Lock(&Mailbox->Mutex);
	while (!Mailbox->Completed.IsEmpty())
	{
		FLCFoliageCompletedBatch Candidate = MoveTemp(Mailbox->Completed[0]);
		Mailbox->Completed.RemoveAt(0, 1, AllowShrinkingNo);
		if (Candidate.Epoch == CurrentEpoch)
		{
			OutBatch = MoveTemp(Candidate);
			return true;
		}
	}
	return false;
}

void ALandscapeFoliageStreamer::DrainCompletedBatches(const UWorld& World, const UGlobalCoordinates* Coordinates, const FVector& GroundPos, const FVector& Up, const AActor* IgnoredActor, double NowSeconds)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(LandscapeFoliageStreamer_DrainCompletedBatches);

	if (!Mailbox.IsValid()) return;

	const uint64 CurrentEpoch = Mailbox->Epoch.Load();
	const int32 Budget = FMath::Clamp(MaxCellsPerTick, 1, 16);
	const double DeadlineSeconds = NowSeconds + static_cast<double>(FMath::Clamp(MaxCommitTimeMsPerTick, 0.2f, 50.f)) * 0.001;
	int32 CellsFinished = 0;

	while (CellsFinished < Budget)
	{
		if (InProgressCommit.IsValid())
		{
			StepInProgressCommit(World, Coordinates, IgnoredActor, NowSeconds, DeadlineSeconds);
			if (InProgressCommit.IsValid())
			{
				break;
			}
			++CellsFinished;
			if (FPlatformTime::Seconds() >= DeadlineSeconds)
			{
				break;
			}
			continue;
		}

		if (CellsFinished > 0 && FPlatformTime::Seconds() >= DeadlineSeconds)
		{
			break;
		}

		FLCFoliageCompletedBatch NextBatch;
		if (!PopNextCompletedBatch(CurrentEpoch, NextBatch))
		{
			break;
		}

		if (!BeginCommitBatch(GroundPos, Up, MoveTemp(NextBatch)))
		{
			if (FPlatformTime::Seconds() >= DeadlineSeconds)
			{
				break;
			}
			continue;
		}
	}
}

bool ALandscapeFoliageStreamer::BeginCommitBatch(const FVector& GroundPos, const FVector& Up, FLCFoliageCompletedBatch&& Batch)
{
	FCellData* Cell = ActiveCells.Find(Batch.Key);
	if (!Cell) return false;

	const int32 NumLayers = FoliageLayers.Num();
	const int32 NumMeshes = ChunkStore->GetMeshCount();
	EnsureBitCount(Cell->BuiltLayers, NumLayers);
	EnsureBitCount(Cell->InFlightLayers, NumLayers);
	EnsureBitCount(Cell->StaleLayers, NumLayers);
	if (Cell->MeshInstances.Num() != NumMeshes)
	{
		Cell->MeshInstances.SetNum(NumMeshes);
	}

	Cell->Center = Batch.Center;
	Cell->CenterLonLat = Batch.CenterLonLat;
	Cell->bHasLonLat = Batch.bHasLonLat;

	const double DistSq = TangentDistSquared(Batch.Center, GroundPos, Up);
	TBitArray<> ValidCommit(false, NumLayers);
	bool bAnyValidCommit = false;
	bool bAnyStaleDiscarded = false;

	for (int32 LayerIdx = 0; LayerIdx < NumLayers; ++LayerIdx)
	{
		if (!IsBitSet(Batch.BuiltLayerFlags, LayerIdx)) continue;

		if (IsBitSet(Cell->StaleLayers, LayerIdx))
		{
			Cell->InFlightLayers[LayerIdx] = false;
			Cell->StaleLayers[LayerIdx] = false;
			bAnyStaleDiscarded = true;
			continue;
		}

		const float EvictCm = FMath::Max(FoliageLayers[LayerIdx].EvictRadiusCm, FoliageLayers[LayerIdx].StreamRadiusCm + 200.f);
		if (DistSq <= FMath::Square(static_cast<double>(EvictCm)) && !Cell->BuiltLayers[LayerIdx])
		{
			ValidCommit[LayerIdx] = true;
			bAnyValidCommit = true;
		}
		else
		{
			Cell->InFlightLayers[LayerIdx] = false;
		}
	}

	if (bAnyStaleDiscarded)
	{
		bGridDirty = true;
	}

	if (!bAnyValidCommit)
	{
		if (!HasAnyBitSet(Cell->BuiltLayers) && !HasAnyBitSet(Cell->InFlightLayers) && !HasAnyInstances(*Cell))
		{
			ActiveCells.Remove(Batch.Key);
		}
		return false;
	}

	TUniquePtr<FInProgressCommit> Commit = MakeUnique<FInProgressCommit>();
	Commit->Batch = MoveTemp(Batch);
	Commit->ValidCommit = MoveTemp(ValidCommit);
	Commit->MinSlopeDots.SetNum(NumLayers);
	Commit->LocalTransformsByMesh.SetNum(NumMeshes);
	for (int32 LayerIdx = 0; LayerIdx < NumLayers; ++LayerIdx)
	{
		Commit->MinSlopeDots[LayerIdx] = FMath::Cos(FMath::DegreesToRadians(static_cast<double>(FoliageLayers[LayerIdx].MaxSlopeDeg)));
	}

	InProgressCommit = MoveTemp(Commit);
	return true;
}

void ALandscapeFoliageStreamer::StepInProgressCommit(const UWorld& World, const UGlobalCoordinates* Coordinates, const AActor* IgnoredActor, double NowSeconds, double DeadlineSeconds)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(LandscapeFoliageStreamer_CommitBatch);

	if (!InProgressCommit.IsValid()) return;

	FInProgressCommit& Commit = *InProgressCommit;
	FCellData* Cell = ActiveCells.Find(Commit.Batch.Key);
	if (!Cell)
	{
		InProgressCommit.Reset();
		return;
	}

	const int32 NumLayers = FoliageLayers.Num();
	const int32 NumMeshes = ChunkStore->GetMeshCount();
	EnsureBitCount(Cell->BuiltLayers, NumLayers);
	EnsureBitCount(Cell->InFlightLayers, NumLayers);
	if (Cell->MeshInstances.Num() != NumMeshes)
	{
		Cell->MeshInstances.SetNum(NumMeshes);
	}

	if (Commit.LocalTransformsByMesh.Num() != NumMeshes)
	{
		Commit.LocalTransformsByMesh.SetNum(NumMeshes);
	}

	const double TraceSpanCm = ComputeVerticalTraceSpanCm(Coordinates);
	FCollisionQueryParams Params(SCENE_QUERY_STAT(LandscapeFoliageStreamerSample), false);
	if (IgnoredActor)
	{
		Params.AddIgnoredActor(IgnoredActor);
	}

	int32 ProcessedThisSlice = 0;
	const int32 TotalCandidates = Commit.Batch.Candidates.Num();

	if (Commit.NextCandidateIndex < TotalCandidates)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(LandscapeFoliageStreamer_SampleTerrain);

		while (Commit.NextCandidateIndex < TotalCandidates)
		{
			if (ProcessedThisSlice > 0 && (ProcessedThisSlice & CommitDeadlineCheckMask) == 0 && FPlatformTime::Seconds() >= DeadlineSeconds)
			{
				break;
			}

			const FLCFoliageCandidate& Point = Commit.Batch.Candidates[Commit.NextCandidateIndex++];
			++ProcessedThisSlice;

			if (!IsBitSet(Commit.ValidCommit, Point.LayerIndex)) continue;
			if (Point.MeshSlotIndex < 0 || Point.MeshSlotIndex >= NumMeshes) continue;

			Commit.bDidTrace = true;
			FHitResult Hit;
			const FVector TraceStart = Point.SampleBase + Point.FrameUp * TraceSpanCm;
			const FVector TraceEnd = Point.SampleBase - Point.FrameUp * TraceSpanCm;
			if (!World.LineTraceSingleByChannel(Hit, TraceStart, TraceEnd, ECC_Visibility, Params) || !Hit.bBlockingHit)
			{
				continue;
			}

			Commit.bAnyBlockingHit = true;

			if (Hit.bStartPenetrating || !IsValidSurfaceActor(Hit.GetActor()))
			{
				continue;
			}

			Commit.MaxHitTerrainPriority = FMath::Max(Commit.MaxHitTerrainPriority, GetTerrainActorPriority(Hit.GetActor()));

			const FVector LocalUp = UGlobalCoordinates::Up(Coordinates, Hit.ImpactPoint);
			if (FVector::DotProduct(Hit.ImpactNormal, LocalUp) < Commit.MinSlopeDots[Point.LayerIndex])
			{
				continue;
			}

			const FLCFoliageLayer& Layer = FoliageLayers[Point.LayerIndex];
			const float AltitudeM = static_cast<float>(LCFoliageGrid::ComputeAltitudeCm(Coordinates, Hit.ImpactPoint) * 0.01);
			if (!LCFoliageSampling::PassesAltitudeRule(Layer, AltitudeM, Point.FadeRoll))
			{
				continue;
			}

			if (PointFilter && !PointFilter(Hit.ImpactPoint, LocalUp, Hit.ImpactNormal))
			{
				continue;
			}

			const FVector FinalUp = Layer.bAlignToTerrainNormal
				? FMath::Lerp(LocalUp, Hit.ImpactNormal, static_cast<double>(Layer.NormalAlignStrength)).GetSafeNormal()
				: LocalUp;
			const FVector LocalPos = (Hit.ImpactPoint - LocalUp * static_cast<double>(Layer.SurfaceEmbedCm)) - AnchorLocation;

			Commit.LocalTransformsByMesh[Point.MeshSlotIndex].Emplace(LCFoliageSampling::MakeAlignedYawQuat(FinalUp, Point.YawRad), LocalPos, Point.Scale);
			++Commit.TotalAdded;
		}
	}

	if (Commit.NextCandidateIndex < TotalCandidates)
	{
		return;
	}

	if (ChunkStore->IsAnyTargetChunkAsyncBuilding(Commit.Batch.Key, Commit.LocalTransformsByMesh, Cell->MeshInstances, Commit.ValidCommit))
	{
		return;
	}

	FLCFoliageRemovalBatch ReplaceRemovalBatch = ChunkStore->BeginRemovalBatch();
	for (int32 MeshIdx = 0; MeshIdx < NumMeshes && MeshIdx < Cell->MeshInstances.Num(); ++MeshIdx)
	{
		const int32 LayerIdx = ChunkStore->GetLayerIndex(MeshIdx);
		if (!IsBitSet(Commit.ValidCommit, LayerIdx) || Cell->MeshInstances[MeshIdx].IsEmpty()) continue;
		ChunkStore->QueueCellMeshRemoval(ReplaceRemovalBatch, Commit.Batch.Key, MeshIdx, Cell->MeshInstances[MeshIdx]);
		Cell->MeshInstances[MeshIdx].Reset();
	}
	if (!ReplaceRemovalBatch.IsEmpty())
	{
		ApplyChunkRemovalBatch(ReplaceRemovalBatch, false);
	}

	if (Commit.TotalAdded > 0)
	{
		ChunkStore->AddCellInstances(*this, FoliageLayers, MeshComponents, Commit.Batch.Key, Cell->MeshInstances, Commit.LocalTransformsByMesh);
	}

	if (Commit.MaxHitTerrainPriority > MIN_int32)
	{
		Cell->TerrainPriority = Commit.MaxHitTerrainPriority;
	}
	else if (Commit.bDidTrace && !Commit.bAnyBlockingHit && !HasAnyInstances(*Cell))
	{
		Cell->TerrainPriority = MIN_int32;
	}

	for (int32 LayerIdx = 0; LayerIdx < NumLayers; ++LayerIdx)
	{
		if (IsBitSet(Commit.ValidCommit, LayerIdx))
		{
			Cell->InFlightLayers[LayerIdx] = false;
			Cell->BuiltLayers[LayerIdx] = true;
		}
	}

	if (Commit.TotalAdded > 0)
	{
		Cell->EmptyRetryCount = 0;
		Cell->NextRetryTime = 0.0;
	}
	else if (Commit.bDidTrace && !Commit.bAnyBlockingHit && !HasAnyInstances(*Cell))
	{
		const FVector CenterUp = UGlobalCoordinates::Up(Coordinates, Commit.Batch.Center);
		const bool bRejectedCenter = PointFilter && !PointFilter(Commit.Batch.Center, CenterUp, CenterUp);
		if (!bRejectedCenter && Cell->EmptyRetryCount < MaxEmptyRetries)
		{
			++Cell->EmptyRetryCount;
			Cell->NextRetryTime = NowSeconds + EmptyRetryDelaySeconds;
		}
		else
		{
			Cell->EmptyRetryCount = MaxEmptyRetries + 1;
		}
	}
	else
	{
		Cell->EmptyRetryCount = 0;
	}

	InProgressCommit.Reset();
}
