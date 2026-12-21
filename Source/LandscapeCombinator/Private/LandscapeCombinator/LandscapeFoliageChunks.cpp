// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#include "LandscapeCombinator/LandscapeFoliageChunks.h"

#include "Algo/Sort.h"
#include "Components/HierarchicalInstancedStaticMeshComponent.h"
#include "Components/SceneComponent.h"
#include "Engine/StaticMesh.h"
#include "Misc/EngineVersionComparison.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "Templates/Greater.h"

namespace
{
	constexpr double TreeFlushIntervalSeconds = 0.25;
	constexpr int32 MaxTreeFlushesPerTick = 4;

#if UE_VERSION_OLDER_THAN(5, 4, 0)
	constexpr bool ChunkAllowShrinkingNo = false;
#else
	constexpr EAllowShrinking ChunkAllowShrinkingNo = EAllowShrinking::No;
#endif

	void SyncComponentBounds(UHierarchicalInstancedStaticMeshComponent* HISM)
	{
		if (!IsValid(HISM)) return;
		HISM->UpdateBounds();
		HISM->MarkRenderTransformDirty();
	}
}

FLCFoliageCellKey FLCFoliageChunkStore::CellToChunkKey(const FLCFoliageCellKey& CellKey) const
{
	const int64 Size = static_cast<int64>(ChunkSpanCells);
	const auto FloorDiv = [Size](int64 V) -> int64 { return V >= 0 ? (V / Size) : -((-V + Size - 1) / Size); };
	return { FloorDiv(CellKey.X), FloorDiv(CellKey.Y) };
}

void FLCFoliageChunkStore::Configure(
	const TArray<FLCFoliageLayer>& Layers,
	int32 InCellsPerChunk,
	TArray<TObjectPtr<UHierarchicalInstancedStaticMeshComponent>>& MeshComponents,
	TArray<TArray<int32>>& OutLayerMeshSlots,
	double& OutMaxStreamRadiusCm)
{
	Reset(MeshComponents);
	ChunkSpanCells = FMath::Clamp(InCellsPerChunk, 1, 16);

	const int32 NumLayers = Layers.Num();
	OutLayerMeshSlots.Reset();
	OutLayerMeshSlots.SetNum(NumLayers);
	OutMaxStreamRadiusCm = 0.0;

	for (int32 LayerIdx = 0; LayerIdx < NumLayers; ++LayerIdx)
	{
		const FLCFoliageLayer& Layer = Layers[LayerIdx];
		if (!Layer.bEnabled) continue;

		bool bLayerHasValidMesh = false;
		for (const FLCFoliageMeshEntry& Entry : Layer.Meshes)
		{
			if (!Entry.Mesh || Entry.Weight <= 0.f) continue;

			const int32 SlotIndex = Slots.Num();
			FMeshSlot& Slot = Slots.AddDefaulted_GetRef();
			Slot.LayerIndex = LayerIdx;
			Slot.Mesh = Entry.Mesh;
			OutLayerMeshSlots[LayerIdx].Add(SlotIndex);
			bLayerHasValidMesh = true;
		}

		if (bLayerHasValidMesh)
		{
			OutMaxStreamRadiusCm = FMath::Max(OutMaxStreamRadiusCm, static_cast<double>(Layer.StreamRadiusCm));
		}
	}
}

void FLCFoliageChunkStore::DestroyAllComponents(TArray<TObjectPtr<UHierarchicalInstancedStaticMeshComponent>>& MeshComponents)
{
	for (UHierarchicalInstancedStaticMeshComponent* HISM : MeshComponents)
	{
		if (IsValid(HISM))
		{
			HISM->DestroyComponent();
		}
	}
	MeshComponents.Reset();
}

void FLCFoliageChunkStore::Reset(TArray<TObjectPtr<UHierarchicalInstancedStaticMeshComponent>>& MeshComponents)
{
	Slots.Reset();
	DestroyAllComponents(MeshComponents);
	NextTreeFlushTime = 0.0;
	NextTreeFlushSlot = 0;
}

void FLCFoliageChunkStore::ClearChunks(TArray<TObjectPtr<UHierarchicalInstancedStaticMeshComponent>>& MeshComponents)
{
	DestroyAllComponents(MeshComponents);
	for (FMeshSlot& Slot : Slots)
	{
		Slot.Chunks.Reset();
	}
	NextTreeFlushSlot = 0;
}

void FLCFoliageChunkStore::ShiftAnchor(
	AActor& Owner,
	TArray<TObjectPtr<UHierarchicalInstancedStaticMeshComponent>>& MeshComponents,
	const FVector& NewAnchor,
	const FVector& AnchorDelta)
{
	if (USceneComponent* Root = Owner.GetRootComponent())
	{
		for (UHierarchicalInstancedStaticMeshComponent* HISM : MeshComponents)
		{
			if (IsValid(HISM)) HISM->SetMobility(EComponentMobility::Movable);
		}
		Root->SetMobility(EComponentMobility::Movable);
		Owner.SetActorTransform(FTransform(FQuat::Identity, NewAnchor, FVector::OneVector));
		Root->SetMobility(EComponentMobility::Static);
		for (UHierarchicalInstancedStaticMeshComponent* HISM : MeshComponents)
		{
			if (IsValid(HISM)) HISM->SetMobility(EComponentMobility::Static);
		}
	}

	TArray<FTransform> ShiftedTransforms;
	for (FMeshSlot& Slot : Slots)
	{
		for (TPair<FLCFoliageCellKey, FChunkBucket>& ChunkPair : Slot.Chunks)
		{
			UHierarchicalInstancedStaticMeshComponent* HISM = ChunkPair.Value.Component.Get();
			if (!IsValid(HISM)) continue;

			const int32 Count = HISM->GetInstanceCount();
			if (Count <= 0) continue;

			ShiftedTransforms.Reset(Count);
			for (int32 Idx = 0; Idx < Count; ++Idx)
			{
				FTransform LocalT;
				HISM->GetInstanceTransform(Idx, LocalT, false);
				LocalT.AddToTranslation(-AnchorDelta);
				ShiftedTransforms.Add(LocalT);
			}
			HISM->BatchUpdateInstancesTransforms(0, ShiftedTransforms, false, true, true);
			SyncComponentBounds(HISM);
			ChunkPair.Value.bTreeDirty = true;
		}
	}
}

bool FLCFoliageChunkStore::IsAnyTargetChunkAsyncBuilding(
	const FLCFoliageCellKey& CellKey,
	const TArray<TArray<FTransform>>& LocalTransformsByMesh,
	const TArray<TArray<int32>>& ExistingCellMeshInstances,
	const TBitArray<>& ReplacingLayers) const
{
	const FLCFoliageCellKey ChunkKey = CellToChunkKey(CellKey);
	const int32 NumMeshes = Slots.Num();
	for (int32 MeshIdx = 0; MeshIdx < NumMeshes; ++MeshIdx)
	{
		const bool bHasNew = MeshIdx < LocalTransformsByMesh.Num() && !LocalTransformsByMesh[MeshIdx].IsEmpty();
		const int32 LayerIdx = Slots[MeshIdx].LayerIndex;
		const bool bHasOld = LayerIdx >= 0 && LayerIdx < ReplacingLayers.Num() && ReplacingLayers[LayerIdx]
			&& MeshIdx < ExistingCellMeshInstances.Num() && !ExistingCellMeshInstances[MeshIdx].IsEmpty();
		if (!bHasNew && !bHasOld) continue;
		if (const FChunkBucket* Bucket = Slots[MeshIdx].Chunks.Find(ChunkKey))
		{
			if (const UHierarchicalInstancedStaticMeshComponent* HISM = Bucket->Component.Get(); IsValid(HISM) && HISM->IsAsyncBuilding())
			{
				return true;
			}
		}
	}
	return false;
}

UHierarchicalInstancedStaticMeshComponent* FLCFoliageChunkStore::GetOrCreateChunkComponent(
	AActor& Owner,
	const TArray<FLCFoliageLayer>& Layers,
	TArray<TObjectPtr<UHierarchicalInstancedStaticMeshComponent>>& MeshComponents,
	int32 MeshIdx,
	FChunkBucket& Bucket)
{
	if (UHierarchicalInstancedStaticMeshComponent* Existing = Bucket.Component.Get(); IsValid(Existing))
	{
		return Existing;
	}

	USceneComponent* Root = Owner.GetRootComponent();
	if (!Root || !Slots.IsValidIndex(MeshIdx)) return nullptr;

	const FMeshSlot& Slot = Slots[MeshIdx];
	if (!Layers.IsValidIndex(Slot.LayerIndex)) return nullptr;

	UStaticMesh* StaticMesh = Slot.Mesh.Get();
	if (!IsValid(StaticMesh)) return nullptr;

	const FLCFoliageLayer& Layer = Layers[Slot.LayerIndex];
	UHierarchicalInstancedStaticMeshComponent* HISM = NewObject<UHierarchicalInstancedStaticMeshComponent>(&Owner, NAME_None, RF_Transient);
	HISM->SetupAttachment(Root);
	HISM->SetMobility(EComponentMobility::Static);
	HISM->SetStaticMesh(StaticMesh);
	HISM->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	HISM->SetCanEverAffectNavigation(false);
	HISM->SetReceivesDecals(false);
	HISM->SetGenerateOverlapEvents(false);
	HISM->SetAffectDistanceFieldLighting(false);
	HISM->SetAffectDynamicIndirectLighting(false);
	HISM->bCastInsetShadow = false;
	HISM->bCastStaticShadow = false;
	HISM->bCastFarShadow = false;
	HISM->bUseAsOccluder = false;
	HISM->bEvaluateWorldPositionOffset = Layer.bEvaluateWorldPositionOffset;
	HISM->bEnableDensityScaling = false;
	HISM->bAllowCullDistanceVolume = false;
	HISM->SetCastShadow(Layer.bCastShadow);
	HISM->bCastDynamicShadow = Layer.bCastShadow;
	HISM->bAutoRebuildTreeOnInstanceChanges = false;
	HISM->SetCullDistances(Layer.CullStartCm, Layer.CullEndCm);
	HISM->RegisterComponent();

	MeshComponents.Add(HISM);
	Bucket.Component = HISM;
	return HISM;
}

void FLCFoliageChunkStore::DestroyChunkComponent(
	FChunkBucket& Bucket,
	TArray<TObjectPtr<UHierarchicalInstancedStaticMeshComponent>>& MeshComponents)
{
	if (UHierarchicalInstancedStaticMeshComponent* HISM = Bucket.Component.Get())
	{
		MeshComponents.RemoveSingleSwap(HISM);
		if (IsValid(HISM))
		{
			HISM->DestroyComponent();
		}
	}
	Bucket.Component.Reset();
	Bucket.Owners.Reset();
	Bucket.bTreeDirty = false;
	Bucket.bHasBuiltOnce = false;
	Bucket.bPendingBoundsUpdate = false;
}

void FLCFoliageChunkStore::AddCellInstances(
	AActor& Owner,
	const TArray<FLCFoliageLayer>& Layers,
	TArray<TObjectPtr<UHierarchicalInstancedStaticMeshComponent>>& MeshComponents,
	const FLCFoliageCellKey& CellKey,
	TArray<TArray<int32>>& CellMeshInstances,
	const TArray<TArray<FTransform>>& LocalTransformsByMesh)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(LandscapeFoliageStreamer_AddCellInstances);

	const int32 NumMeshes = Slots.Num();
	if (CellMeshInstances.Num() < NumMeshes)
	{
		CellMeshInstances.SetNum(NumMeshes);
	}
	const FLCFoliageCellKey ChunkKey = CellToChunkKey(CellKey);
	for (int32 MeshIdx = 0; MeshIdx < NumMeshes && MeshIdx < LocalTransformsByMesh.Num(); ++MeshIdx)
	{
		const TArray<FTransform>& Transforms = LocalTransformsByMesh[MeshIdx];
		if (Transforms.IsEmpty()) continue;

		FMeshSlot& Slot = Slots[MeshIdx];
		FChunkBucket& Bucket = Slot.Chunks.FindOrAdd(ChunkKey);
		UHierarchicalInstancedStaticMeshComponent* HISM = GetOrCreateChunkComponent(Owner, Layers, MeshComponents, MeshIdx, Bucket);
		if (!IsValid(HISM)) continue;

		const int32 StartIndex = HISM->GetInstanceCount();
		HISM->AddInstances(Transforms, false, false);
		SyncComponentBounds(HISM);

		TArray<int32>& CellList = CellMeshInstances[MeshIdx];
		const int32 BaseLocalSlot = CellList.Num();
		const int32 AddedCount = Transforms.Num();
		CellList.Reserve(BaseLocalSlot + AddedCount);
		Bucket.Owners.Reserve(Bucket.Owners.Num() + AddedCount);

		for (int32 Offset = 0; Offset < AddedCount; ++Offset)
		{
			CellList.Add(StartIndex + Offset);
			Bucket.Owners.Add({ CellKey, BaseLocalSlot + Offset });
		}
		Bucket.bTreeDirty = true;
	}
}

FLCFoliageRemovalBatch FLCFoliageChunkStore::BeginRemovalBatch() const
{
	FLCFoliageRemovalBatch Batch;
	Batch.IndicesByMeshChunk.SetNum(Slots.Num());
	return Batch;
}

void FLCFoliageChunkStore::QueueCellMeshRemoval(FLCFoliageRemovalBatch& Batch, const FLCFoliageCellKey& CellKey, int32 MeshIdx, const TArray<int32>& Indices) const
{
	if (Indices.IsEmpty() || !Batch.IndicesByMeshChunk.IsValidIndex(MeshIdx)) return;
	Batch.IndicesByMeshChunk[MeshIdx].FindOrAdd(CellToChunkKey(CellKey)).Append(Indices);
	Batch.bAny = true;
}

void FLCFoliageChunkStore::ApplyRemovalBatch(
	FLCFoliageRemovalBatch& Batch,
	TArray<TObjectPtr<UHierarchicalInstancedStaticMeshComponent>>& MeshComponents,
	TFunctionRef<void(const FLCFoliageCellKey&, int32, int32, int32)> OnOwnerMoved)
{
	if (Batch.IsEmpty()) return;

	TRACE_CPUPROFILER_EVENT_SCOPE(LandscapeFoliageStreamer_RemoveInstancesForMeshes);

	const int32 NumMeshes = FMath::Min(Slots.Num(), Batch.IndicesByMeshChunk.Num());
	for (int32 MeshIdx = 0; MeshIdx < NumMeshes; ++MeshIdx)
	{
		FMeshSlot& Slot = Slots[MeshIdx];
		for (TPair<FLCFoliageCellKey, TArray<int32>>& ChunkPair : Batch.IndicesByMeshChunk[MeshIdx])
		{
			const FLCFoliageCellKey ChunkKey = ChunkPair.Key;
			TArray<int32>& ToRemove = ChunkPair.Value;
			if (ToRemove.IsEmpty()) continue;

			FChunkBucket* Bucket = Slot.Chunks.Find(ChunkKey);
			if (!Bucket) continue;

			UHierarchicalInstancedStaticMeshComponent* HISM = Bucket->Component.Get();
			if (!IsValid(HISM))
			{
				DestroyChunkComponent(*Bucket, MeshComponents);
				Slot.Chunks.Remove(ChunkKey);
				continue;
			}

			const int32 InstanceCount = HISM->GetInstanceCount();
			Algo::Sort(ToRemove, TGreater<int32>());

			int32 UniqueWrite = 0;
			for (int32 ReadIdx = 0; ReadIdx < ToRemove.Num(); ++ReadIdx)
			{
				const int32 Candidate = ToRemove[ReadIdx];
				if (Candidate < 0 || Candidate >= InstanceCount) continue;
				if (UniqueWrite > 0 && ToRemove[UniqueWrite - 1] == Candidate) continue;
				ToRemove[UniqueWrite++] = Candidate;
			}
			ToRemove.SetNum(UniqueWrite, ChunkAllowShrinkingNo);
			if (ToRemove.IsEmpty()) continue;

			if (ToRemove.Num() >= InstanceCount)
			{
				DestroyChunkComponent(*Bucket, MeshComponents);
				Slot.Chunks.Remove(ChunkKey);
				continue;
			}

			if (!HISM->RemoveInstances(ToRemove, true))
			{
				continue;
			}

			TArray<FInstanceOwner>& Owners = Bucket->Owners;
			for (const int32 RemovedIdx : ToRemove)
			{
				if (!Owners.IsValidIndex(RemovedIdx)) continue;
				const int32 LastIdx = Owners.Num() - 1;
				if (RemovedIdx != LastIdx)
				{
					const FInstanceOwner Moved = Owners[LastIdx];
					Owners[RemovedIdx] = Moved;
					OnOwnerMoved(Moved.CellKey, MeshIdx, Moved.SlotIndex, RemovedIdx);
				}
				Owners.Pop(ChunkAllowShrinkingNo);
			}

			if (HISM->GetInstanceCount() <= 0)
			{
				DestroyChunkComponent(*Bucket, MeshComponents);
				Slot.Chunks.Remove(ChunkKey);
			}
			else
			{
				SyncComponentBounds(HISM);
				Bucket->bTreeDirty = true;
			}
		}
	}
}

void FLCFoliageChunkStore::FlushDirtyTrees(double NowSeconds, bool bForceFlush)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(LandscapeFoliageStreamer_FlushDirtyTrees);

	const int32 NumMeshes = Slots.Num();
	if (NumMeshes <= 0) return;

	const bool bIntervalElapsed = NowSeconds >= NextTreeFlushTime;
	int32 FlushedCount = 0;
	bool bFlushedRepeat = false;

	for (int32 Step = 0; Step < NumMeshes && FlushedCount < MaxTreeFlushesPerTick; ++Step)
	{
		const int32 MeshIdx = (NextTreeFlushSlot + Step) % NumMeshes;
		FMeshSlot& Slot = Slots[MeshIdx];
		bool bSlotFlushed = false;

		for (TPair<FLCFoliageCellKey, FChunkBucket>& ChunkPair : Slot.Chunks)
		{
			FChunkBucket& Bucket = ChunkPair.Value;
			UHierarchicalInstancedStaticMeshComponent* HISM = Bucket.Component.Get();
			if (!IsValid(HISM))
			{
				Bucket.bTreeDirty = false;
				Bucket.bPendingBoundsUpdate = false;
				continue;
			}

			if (HISM->IsAsyncBuilding())
			{
				continue;
			}

			if (Bucket.bPendingBoundsUpdate)
			{
				SyncComponentBounds(HISM);
				Bucket.bPendingBoundsUpdate = false;
			}

			if (!Bucket.bTreeDirty || FlushedCount >= MaxTreeFlushesPerTick) continue;

			if (!bForceFlush && Bucket.bHasBuiltOnce && !bIntervalElapsed)
			{
				continue;
			}

			HISM->BuildTreeIfOutdated(true, false);
			if (Bucket.bHasBuiltOnce) bFlushedRepeat = true;
			Bucket.bTreeDirty = false;
			Bucket.bHasBuiltOnce = true;
			if (HISM->IsAsyncBuilding())
			{
				Bucket.bPendingBoundsUpdate = true;
			}
			else
			{
				SyncComponentBounds(HISM);
			}
			++FlushedCount;
			bSlotFlushed = true;
		}

		if (bSlotFlushed)
		{
			NextTreeFlushSlot = (MeshIdx + 1) % NumMeshes;
		}
	}

	if (bFlushedRepeat && !bForceFlush)
	{
		NextTreeFlushTime = NowSeconds + TreeFlushIntervalSeconds;
	}
}
