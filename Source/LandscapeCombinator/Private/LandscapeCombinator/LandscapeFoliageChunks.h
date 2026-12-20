// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "LandscapeCombinator/LandscapeFoliageStreamer.h"

class AActor;
class UHierarchicalInstancedStaticMeshComponent;
class UStaticMesh;

struct FLCFoliageRemovalBatch
{
	TArray<TMap<FLCFoliageCellKey, TArray<int32>>> IndicesByMeshChunk;
	bool bAny = false;

	bool IsEmpty() const { return !bAny; }
};

class FLCFoliageChunkStore
{
public:
	int32 GetMeshCount() const { return Slots.Num(); }
	bool IsEmpty() const { return Slots.IsEmpty(); }
	int32 GetLayerIndex(int32 MeshIdx) const { return Slots.IsValidIndex(MeshIdx) ? Slots[MeshIdx].LayerIndex : INDEX_NONE; }
	FLCFoliageCellKey CellToChunkKey(const FLCFoliageCellKey& CellKey) const;

	void Configure(
		const TArray<FLCFoliageLayer>& Layers,
		int32 InCellsPerChunk,
		TArray<TObjectPtr<UHierarchicalInstancedStaticMeshComponent>>& MeshComponents,
		TArray<TArray<int32>>& OutLayerMeshSlots,
		double& OutMaxStreamRadiusCm);

	void Reset(TArray<TObjectPtr<UHierarchicalInstancedStaticMeshComponent>>& MeshComponents);
	void ClearChunks(TArray<TObjectPtr<UHierarchicalInstancedStaticMeshComponent>>& MeshComponents);

	void ShiftAnchor(
		AActor& Owner,
		TArray<TObjectPtr<UHierarchicalInstancedStaticMeshComponent>>& MeshComponents,
		const FVector& NewAnchor,
		const FVector& AnchorDelta);

	bool IsAnyTargetChunkAsyncBuilding(
		const FLCFoliageCellKey& CellKey,
		const TArray<TArray<FTransform>>& LocalTransformsByMesh,
		const TArray<TArray<int32>>& ExistingCellMeshInstances,
		const TBitArray<>& ReplacingLayers) const;

	void AddCellInstances(
		AActor& Owner,
		const TArray<FLCFoliageLayer>& Layers,
		TArray<TObjectPtr<UHierarchicalInstancedStaticMeshComponent>>& MeshComponents,
		const FLCFoliageCellKey& CellKey,
		TArray<TArray<int32>>& CellMeshInstances,
		const TArray<TArray<FTransform>>& LocalTransformsByMesh);

	FLCFoliageRemovalBatch BeginRemovalBatch() const;
	void QueueCellMeshRemoval(FLCFoliageRemovalBatch& Batch, const FLCFoliageCellKey& CellKey, int32 MeshIdx, const TArray<int32>& Indices) const;

	void ApplyRemovalBatch(
		FLCFoliageRemovalBatch& Batch,
		TArray<TObjectPtr<UHierarchicalInstancedStaticMeshComponent>>& MeshComponents,
		TFunctionRef<void(const FLCFoliageCellKey&, int32, int32, int32)> OnOwnerMoved);

	void FlushDirtyTrees(double NowSeconds, bool bForceFlush);

private:
	struct FInstanceOwner
	{
		FLCFoliageCellKey CellKey;
		int32 SlotIndex = 0;
	};

	struct FChunkBucket
	{
		TWeakObjectPtr<UHierarchicalInstancedStaticMeshComponent> Component;
		TArray<FInstanceOwner> Owners;
		bool bTreeDirty = false;
		bool bHasBuiltOnce = false;
		bool bPendingBoundsUpdate = false;
	};

	struct FMeshSlot
	{
		int32 LayerIndex = INDEX_NONE;
		TWeakObjectPtr<UStaticMesh> Mesh;
		TMap<FLCFoliageCellKey, FChunkBucket> Chunks;
	};

	UHierarchicalInstancedStaticMeshComponent* GetOrCreateChunkComponent(
		AActor& Owner,
		const TArray<FLCFoliageLayer>& Layers,
		TArray<TObjectPtr<UHierarchicalInstancedStaticMeshComponent>>& MeshComponents,
		int32 MeshIdx,
		FChunkBucket& Bucket);

	void DestroyChunkComponent(
		FChunkBucket& Bucket,
		TArray<TObjectPtr<UHierarchicalInstancedStaticMeshComponent>>& MeshComponents);

	void DestroyAllComponents(TArray<TObjectPtr<UHierarchicalInstancedStaticMeshComponent>>& MeshComponents);

	TArray<FMeshSlot> Slots;
	int32 ChunkSpanCells = 4;
	double NextTreeFlushTime = 0.0;
	int32 NextTreeFlushSlot = 0;
};
