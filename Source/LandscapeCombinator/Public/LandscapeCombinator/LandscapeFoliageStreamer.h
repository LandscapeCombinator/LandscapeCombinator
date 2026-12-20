// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Containers/BitArray.h"
#include "GameFramework/Actor.h"
#include "LCCommon/ActorSelection.h"
#include "LCCommon/LCGenerator.h"
#include "Templates/Function.h"
#include "Templates/UniquePtr.h"
#include "LandscapeFoliageStreamer.generated.h"

class AOGRGeometry;
class UGlobalCoordinates;
class UHierarchicalInstancedStaticMeshComponent;
class ULCPositionBasedGeneration;
class UStaticMesh;
class FLCFoliageChunkStore;
struct FLCFoliageAsyncMailbox;
struct FLCFoliageCompletedBatch;
struct FLCFoliageRemovalBatch;

using FLCFoliagePointFilter = TFunction<bool(const FVector&, const FVector&, const FVector&)>;
using FLCFoliageCandidateFilter = TFunction<bool(const FVector&, const FVector&)>;

struct FLCFoliageCellKey
{
	int64 X = 0;
	int64 Y = 0;

	bool operator==(const FLCFoliageCellKey& Other) const
	{
		return X == Other.X && Y == Other.Y;
	}
};

FORCEINLINE uint32 GetTypeHash(const FLCFoliageCellKey& Key)
{
	return HashCombine(::GetTypeHash(Key.X), ::GetTypeHash(Key.Y));
}

USTRUCT(BlueprintType)
struct LANDSCAPECOMBINATOR_API FLCFoliageMeshEntry
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Foliage")
	TObjectPtr<UStaticMesh> Mesh = nullptr;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Foliage", meta = (ClampMin = "0.01"))
	float Weight = 1.f;
};

USTRUCT(BlueprintType)
struct LANDSCAPECOMBINATOR_API FLCFoliageLayer
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Foliage")
	FName Name = NAME_None;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Foliage")
	bool bEnabled = true;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Foliage")
	TArray<FLCFoliageMeshEntry> Meshes;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Foliage|Sampling", meta = (ClampMin = "5.0"))
	float CellSize = 200.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Foliage|Sampling", meta = (ClampMin = "0.05"))
	float ScaleMin = 0.85f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Foliage|Sampling", meta = (ClampMin = "0.05"))
	float ScaleMax = 1.35f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Foliage|Streaming", meta = (ClampMin = "500.0"))
	float StreamRadiusCm = 6000.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Foliage|Streaming", meta = (ClampMin = "500.0"))
	float EvictRadiusCm = 7500.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Foliage|Rendering", meta = (ClampMin = "0"))
	int32 CullStartCm = 4500;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Foliage|Rendering", meta = (ClampMin = "0"))
	int32 CullEndCm = 7200;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Foliage|Placement", meta = (ClampMin = "0.0", ClampMax = "89.0"))
	float MaxSlopeDeg = 32.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Foliage|Placement")
	bool bClampAltitude = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Foliage|Placement", meta = (EditCondition = "bClampAltitude"))
	float MinAltitudeM = -100000.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Foliage|Placement", meta = (EditCondition = "bClampAltitude"))
	float MaxAltitudeFadeStartM = 100000.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Foliage|Placement", meta = (EditCondition = "bClampAltitude"))
	float MaxAltitudeM = 100000.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Foliage|Placement")
	float SurfaceEmbedCm = 2.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Foliage|Rendering")
	bool bCastShadow = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Foliage|Rendering")
	bool bEvaluateWorldPositionOffset = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Foliage|Placement")
	bool bAlignToTerrainNormal = true;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Foliage|Placement", meta = (ClampMin = "0.0", ClampMax = "1.0", EditCondition = "bAlignToTerrainNormal"))
	float NormalAlignStrength = 0.55f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Foliage|Clustering", meta = (ClampMin = "0.0"))
	float NoiseClusterFrequency = 0.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Foliage|Clustering", meta = (ClampMin = "-1.0", ClampMax = "1.0"))
	float NoiseClusterThreshold = 0.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Foliage|Clustering", meta = (ClampMin = "0.0", ClampMax = "1.0"))
	float SpeciesClusterStrength = 0.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Foliage|Sampling")
	int32 SeedOffset = 0;
};

UCLASS(BlueprintType)
class LANDSCAPECOMBINATOR_API ALandscapeFoliageStreamer : public AActor, public ILCGenerator
{
	GENERATED_BODY()

public:
	ALandscapeFoliageStreamer();
	ALandscapeFoliageStreamer(FVTableHelper& Helper);
	virtual ~ALandscapeFoliageStreamer() override;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "LandscapeFoliageStreamer", meta = (DisplayPriority = "0"))
	bool bEnabled = true;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "LandscapeFoliageStreamer", meta = (DisplayPriority = "1"))
	FActorSelection SurfaceSelection;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "LandscapeFoliageStreamer", meta = (DisplayPriority = "2", ClampMin = "200.0"))
	float GridCellSizeCm = 1400.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "LandscapeFoliageStreamer", meta = (DisplayPriority = "3", ClampMin = "0.01"))
	float DensityMultiplier = 1.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "LandscapeFoliageStreamer", meta = (DisplayPriority = "4", ClampMin = "10.0"))
	float MaxAltitudeAGLM = 120.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "LandscapeFoliageStreamer", meta = (DisplayPriority = "5", ClampMin = "1", ClampMax = "16"))
	int32 MaxCellsPerTick = 2;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "LandscapeFoliageStreamer", meta = (DisplayPriority = "6", ClampMin = "1", ClampMax = "16"))
	int32 MaxInFlightAsyncCells = 4;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "LandscapeFoliageStreamer", meta = (DisplayPriority = "7", ClampMin = "0.2", ClampMax = "50.0"))
	float MaxCommitTimeMsPerTick = 2.5f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, AdvancedDisplay, Category = "LandscapeFoliageStreamer|Performance", meta = (ClampMin = "64"))
	int32 MaxSamplesPerLayerPerCell = 8192;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, AdvancedDisplay, Category = "LandscapeFoliageStreamer|Performance", meta = (ClampMin = "1", ClampMax = "16"))
	int32 CellsPerChunk = 4;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "LandscapeFoliageStreamer|Filtering", meta = (DisplayPriority = "10"))
	TArray<TObjectPtr<AOGRGeometry>> IncludeGeometries;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "LandscapeFoliageStreamer|Filtering", meta = (DisplayPriority = "11"))
	TArray<TObjectPtr<AOGRGeometry>> ExcludeGeometries;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "LandscapeFoliageStreamer|Layers", meta = (DisplayPriority = "20"))
	TArray<FLCFoliageLayer> FoliageLayers;

	UFUNCTION(CallInEditor, BlueprintCallable, Category = "LandscapeFoliageStreamer")
	void Refresh();

	UFUNCTION(CallInEditor, BlueprintCallable, Category = "LandscapeFoliageStreamer")
	void Clear();

	void RebindExternalDelegates();
	void InvalidateBounds(const TArray<FBox>& WorldBounds);
	void InvalidateAll();
	void SetPointFilter(FLCFoliagePointFilter InFilter);
	void SetCandidateFilter(FLCFoliageCandidateFilter InFilter);

	virtual TArray<UObject*> GetGeneratedObjects() const override { return TArray<UObject*>(); }
	virtual bool OnGenerate(FName SpawnedActorsPathOverride, bool bIsUserInitiated) override;
	virtual bool Cleanup_Implementation(bool bSkipPrompt) override;
	virtual bool ShouldTickIfViewportsOnly() const override;

protected:
	virtual void OnConstruction(const FTransform& Transform) override;
	virtual void BeginPlay() override;
	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;
	virtual void Destroyed() override;
	virtual void BeginDestroy() override;
	virtual void Tick(float DeltaSeconds) override;

#if WITH_EDITOR
	virtual void PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent) override;
#endif

private:
	struct FCellData
	{
		FVector Center = FVector::ZeroVector;
		FVector2D CenterLonLat = FVector2D::ZeroVector;
		bool bHasLonLat = false;
		TArray<TArray<int32>> MeshInstances;
		TBitArray<> BuiltLayers;
		TBitArray<> InFlightLayers;
		TBitArray<> StaleLayers;
		int32 TerrainPriority = MIN_int32;
		uint8 EmptyRetryCount = 0;
		double NextRetryTime = 0.0;
	};

	struct FPendingCell
	{
		FLCFoliageCellKey Key;
		FVector Center = FVector::ZeroVector;
		FVector2D CenterLonLat = FVector2D::ZeroVector;
		bool bHasLonLat = false;
		double DistSq = 0.0;
		TBitArray<> WantedLayers;
	};

	struct FInProgressCommit;

	void UnbindExternalDelegates();
	void OnTerrainTilesGenerated(const TArray<TSoftObjectPtr<UObject>>& TerrainObjects);
	void OnGeometryDataAdded(const FBox2D& LonLatBounds);

	void EnsureAnchorAt(const FVector& Anchor);
	void ShiftAnchorTo(const FVector& NewAnchor);
	void EnsureMeshComponents();
	void DestroyMeshComponents();
	void ClearCellsOnly();
	void AbortInProgressCommit();
	void CancelInFlightJobs();

	UGlobalCoordinates* GetCoordinates();
	bool ResolveViewGround(const UWorld& World, const UGlobalCoordinates* Coordinates, FVector& OutGroundPos, FVector& OutUp, AActor*& OutIgnoredActor) const;
	bool IsValidSurfaceActor(const AActor* Actor) const;
	double ComputeVerticalTraceSpanCm(const UGlobalCoordinates* Coordinates) const;

	void EvictOutOfRangeCells(const FVector& GroundPos, const FVector& Up);
	void QueueRetryCells(const FVector& GroundPos, const FVector& Up, double NowSeconds);
	void RebuildPendingQueue(UGlobalCoordinates* Coordinates, const FVector& GroundPos);
	void DispatchAsyncCells(UGlobalCoordinates* Coordinates, double ReferenceAltCm);
	bool PopNextCompletedBatch(uint64 CurrentEpoch, FLCFoliageCompletedBatch& OutBatch);
	void DrainCompletedBatches(const UWorld& World, const UGlobalCoordinates* Coordinates, const FVector& GroundPos, const FVector& Up, const AActor* IgnoredActor, double NowSeconds);

	bool BeginCommitBatch(const FVector& GroundPos, const FVector& Up, FLCFoliageCompletedBatch&& Batch);
	void StepInProgressCommit(const UWorld& World, const UGlobalCoordinates* Coordinates, const AActor* IgnoredActor, double NowSeconds, double DeadlineSeconds);
	bool HasAnyInstances(const FCellData& Cell) const;
	bool HasInstancesForLayer(const FCellData& Cell, int32 LayerIdx) const;
	void ApplyChunkRemovalBatch(FLCFoliageRemovalBatch& Batch, bool bForceFlushTrees);
	void InvalidateCellsByPredicate(TFunctionRef<bool(const FCellData&)> Predicate);

	UPROPERTY(Transient, DuplicateTransient)
	TArray<TObjectPtr<UHierarchicalInstancedStaticMeshComponent>> MeshComponents;

	TUniquePtr<FLCFoliageChunkStore> ChunkStore;
	TArray<TArray<int32>> LayerMeshSlots;
	TMap<FLCFoliageCellKey, FCellData> ActiveCells;
	TArray<FPendingCell> PendingCells;
	TUniquePtr<FInProgressCommit> InProgressCommit;

	TSharedPtr<FLCFoliageAsyncMailbox, ESPMode::ThreadSafe> Mailbox;
	TWeakObjectPtr<UGlobalCoordinates> CachedCoordinates;
	FLCFoliagePointFilter PointFilter;
	TSharedPtr<FLCFoliageCandidateFilter, ESPMode::ThreadSafe> CandidateFilter;

	TArray<TPair<TWeakObjectPtr<ULCPositionBasedGeneration>, FDelegateHandle>> TerrainTileHandles;
	TArray<TPair<TWeakObjectPtr<AOGRGeometry>, FDelegateHandle>> GeometryHandles;

	FVector AnchorLocation = FVector::ZeroVector;
	FVector LastScanLocation = FVector::ZeroVector;
	bool bHasAnchor = false;
	bool bHasScanned = false;
	bool bGridDirty = true;
	bool bMeshComponentsDirty = true;
	bool bEditorPreviewActive = false;
	double MaxActiveStreamRadiusCm = 0.0;
};
