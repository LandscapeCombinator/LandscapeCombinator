// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#pragma once
#include "LCCommon/ActorSelection.h"

#include "BuildingsFromSplines/BuildingConfiguration.h"
#include "BuildingsFromSplines/OpeningsVisualizerComponent.h"
#include "LCCommon/LCGenerator.h"
#include "ConcurrencyHelpers/LCReporter.h"

#include "Components/SplineComponent.h"
#include "Components/SplineMeshComponent.h"
#include "Components/DynamicMeshComponent.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "SegmentTypes.h"
#include "GameFramework/Volume.h"
#include <atomic>

#include "Building.generated.h"

#define LOCTEXT_NAMESPACE "FBuildingsFromSplinesModule"

using namespace UE::Geometry;

struct BUILDINGSFROMSPLINES_API FBuildingOpening
{
	FTransform WorldTransform = FTransform::Identity;
	FTransform LocalTransform = FTransform::Identity;
	double Width = 0.0;
	double Height = 0.0;
	double SillHeight = 0.0;
	double WallThickness = 0.0;
	int FloorIndex = 0;
	FString SegmentKey;
	bool bHasAttachments = false;
	bool bIsInterior = false;
};

class ABuilding;

enum class EBuildingInteriorState : uint8
{
	None,
	Deferred,
	Materializing,
	Materialized
};

DECLARE_MULTICAST_DELEGATE_OneParam(FOnBuildingInteriorsChanged, ABuilding*);

UCLASS()
class BUILDINGSFROMSPLINES_API ABuilding : public AActor, public ILCGenerator
{
	GENERATED_BODY()

public:
	ABuilding();

	virtual void PreRegisterAllComponents() override;
	virtual void Destroyed() override;
	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;
	
	double MinHeightLocal = MAX_dbl;
	double MinHeightWorld = MAX_dbl;
	double MaxHeightLocal = -MAX_dbl;
	
	UPROPERTY(AdvancedDisplay, EditAnywhere, BlueprintReadWrite, Category = "Building")
	TObjectPtr<USceneComponent> EmptySceneComponent;
	
	UPROPERTY(AdvancedDisplay,
		VisibleAnywhere, BlueprintReadWrite, Category = "Building",
		meta = (DisplayPriority = "50")
	)
	TObjectPtr<USplineComponent> SplineComponent;
	
	UPROPERTY(AdvancedDisplay, VisibleAnywhere, Category = "Building")
	TObjectPtr<UStaticMeshComponent> StaticMeshComponent;
	
	UPROPERTY(AdvancedDisplay, VisibleAnywhere, Category = "Building")
	TObjectPtr<UDynamicMeshComponent> DynamicMeshComponent;

	UPROPERTY(Transient)
	TArray<TObjectPtr<UDynamicMesh>> ScratchMeshes;

	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "Building",
		meta = (DisplayPriority = "-1")
	)
	/* Folder used to spawn the volume. This setting is unused when generating from a combination or from blueprints. */
	FName SpawnedActorsPath;

	/* Automatically regenerate the building when a property is modified. */
	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Building",
		meta = (DisplayPriority = "0")
	)
	bool bGenerateWhenModified = false;

	UPROPERTY(AdvancedDisplay, VisibleAnywhere, Category = "Stairs")
	TObjectPtr<USceneComponent> StairsHandle;

	void AppendStairs(UDynamicMesh* TargetMesh);
	void AppendExteriorDoorStairs(UDynamicMesh* TargetMesh);

	UPROPERTY(AdvancedDisplay, EditAnywhere, BlueprintReadWrite, Category = "Cutouts")
	FActorSelection CutoutSelection;

	void ApplyCutouts(UDynamicMesh* TargetMesh);

	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Building",
		meta = (ShowOnlyInnerProperties, DisplayName="Building Configuration", DisplayPriority = "1")
	)
	TObjectPtr<UBuildingConfiguration> BCfg;

	mutable UBuildingConfiguration* ResolvedBCfg = nullptr;
	double EffectiveExtraWallBottom = 0;
	int EffectiveNumFloors = 0;

	virtual bool Cleanup_Implementation(bool bSkipPrompt) override;

	UFUNCTION(BlueprintCallable, CallInEditor, Category = "Building",
		meta = (DisplayPriority = "101")
	)
	void DeleteBuilding();

	bool GenerateBuilding_Internal(FName SpawnedActorsPathOverride);

	bool PrepareBuilding();
	bool BuildMesh();
	bool FinishBuilding(FName SpawnedActorsPathOverride);
	void AbortBuilding();
	bool IsGenerating() const { return bIsGenerating.load() || GetGeneratorStatus() == EGeneratorStatus::Generating; }

	UFUNCTION(BlueprintCallable, CallInEditor, Category = "Building",
		meta = (DisplayPriority = "100")
	)
	void GenerateBuilding();

	virtual bool OnGenerate(FName SpawnedActorsPathOverride, bool bIsUserInitiated) override;
	virtual TArray<UObject*> GetGeneratedObjects() const override;

#if WITH_EDITOR
	
	UFUNCTION(BlueprintCallable, Category = "Building")
	void GenerateStaticMesh();

	UFUNCTION(BlueprintCallable, Category = "Building")
	void GenerateVolume(FName SpawnedActorsPathOverride);

#endif
	
	void ComputeMinMaxHeight();

	static const FName InteriorObjectTag;

	FOnBuildingInteriorsChanged OnInteriorsMaterialized;
	FOnBuildingInteriorsChanged OnInteriorsDespawned;

	EBuildingInteriorState GetInteriorState() const { return InteriorState; }
	bool HasDeferredInteriors() const { return InteriorState == EBuildingInteriorState::Deferred; }
	bool AreInteriorsMaterialized() const { return InteriorState == EBuildingInteriorState::Materialized; }
	bool IsInteriorLocked() const { return bInteriorLocked; }
	int32 GetInteriorSpawnDistance() const;
	int32 GetInteriorDespawnDistance() const;
	FBox GetInteriorBounds() const;
	bool RequestMaterializeInteriors(bool bImmediate = false);
	bool DespawnInteriors();
	void LockInteriors();

	UFUNCTION()
	void SetReceivesDecals();

	UFUNCTION(BlueprintCallable, Category = "Building")
	bool TryPushOutOfCollision();

	UPROPERTY()
	TObjectPtr<UOpeningsVisualizerComponent> OpeningsVisualizerComponent;

	void GetOpenings(TArray<FBuildingOpening>& Out, bool bIncludeInterior = false) const;

#if WITH_EDITOR
	void GetOpeningHandles(TArray<FOpeningHandle>& Out) const;

	/* Holes produced by the Wall Segments Expression of the level at the given floor, as fixed openings (from the last generation) */
	void GetExpressionOpenings(int FloorIndex, ULevelDescription* Level, TArray<FWallOpening>& Out) const;

	/* Replaces the Wall Segments Expression of the level by fixed Openings (same holes, gaps filled by the filler) */
	bool ConvertExpressionToOpenings(ULevelDescription* Level);

	void OnOpeningsEdited() { if (bGenerateWhenModified) GenerateBuilding(); }
#endif

	// same as SplineComponent, but all points have the same Z coordinate as the lowest point,
	// and there are subdivisions (depending on the WallSubdivions property of the BuildingConfiguration)
	// and the points are clockwise (when seen from above in Unreal, which isn't the same as clockwise in TPolygon2
	// because of inverted Y-axis)
	UPROPERTY(AdvancedDisplay, VisibleAnywhere, Category = "Building")
	TObjectPtr<USplineComponent> BaseClockwiseSplineComponent;

	TWeakObjectPtr<USplineComponent> SourceSpline;

protected:
	double LastFloorExternalWallThickness = 0;
	double LevelsHeightsSum = 0;
	UDataTable *LevelsTable;
	UDataTable *WallSegmentsTable;
	TArray<FString> ExpandedLevelDescriptionsKeys;

	TArray<TArray<TArray<UWallSegment*>>> WallSegmentsAtFloorAndSplinePoint;
	TArray<TArray<TArray<FString>>> WallSegmentKeysAtFloorAndSplinePoint; // same shape as above; lets GetExpressionOpenings skip the pointer-to-key lookup
	TArray<TArray<double>> FillersSizeAtFloorAndSplinePoint;
	bool InitializeWallSegments();

#if WITH_EDITOR
	virtual void PostEditChangeProperty(FPropertyChangedEvent &PropertyChangedEvent) override;
	virtual void PostInitProperties() override;
	virtual void BeginDestroy() override;
	void OnAssetPropertyChanged(UObject* Obj, FPropertyChangedEvent& Event);
	bool UsesAsset(const UObject* Obj) const;
	mutable TSet<const UObject*> UsedAssets;
	mutable TWeakObjectPtr<UBuildingConfiguration> UsedAssetsCfg;
	mutable bool bUsedAssetsDirty = true;
	FDelegateHandle AssetChangedHandle;
#endif
	
	std::atomic<bool> bIsGenerating = false;
	bool bPrepared = false;
	int32 RandomSeed = 0;
	EBuildingInteriorState InteriorState = EBuildingInteriorState::None;
	uint32 InteriorGeneration = 0;
	bool bInteriorLocked = false;
	bool bInteriorPlacementsComputed = false;
	
	/* Holds a pointer to the volume generated by this actor. We destroy the volume when generating a new one. */
	UPROPERTY(
		EditAnywhere, DuplicateTransient, Category = "Building",
		meta = (EditCondition = "false", EditConditionHides)
	)
	TSoftObjectPtr<AVolume> Volume = nullptr;
	
	UPROPERTY(
		EditAnywhere, DuplicateTransient, Category = "Building",
		meta = (EditCondition = "false", EditConditionHides)
	)
	TArray<TSoftObjectPtr<USplineMeshComponent>> SplineMeshComponents;
	
	UPROPERTY(
		EditAnywhere, DuplicateTransient, Category = "Building",
		meta = (EditCondition = "false", EditConditionHides)
	)
	TArray<TSoftObjectPtr<UInstancedStaticMeshComponent>> InstancedStaticMeshComponents;

	UPROPERTY(
		EditAnywhere, DuplicateTransient, Category = "Building",
		meta = (EditCondition = "false", EditConditionHides)
	)
	TArray<TSoftObjectPtr<UStaticMeshComponent>> InteriorStaticMeshComponents;

	UPROPERTY(DuplicateTransient)
	FString StaticMeshPath;

	UPROPERTY(Transient)
	TArray<TObjectPtr<UWallSegment>> GeneratedSegments;

	UPROPERTY(Transient)
	TObjectPtr<UDynamicMesh> DetachedMesh;

	UPROPERTY(Transient)
	TArray<TWeakObjectPtr<AActor>> SpawnedInteriorActors;

	UPROPERTY(Transient)
	TArray<TObjectPtr<UObject>> PreparedInteriorAssets;

	UPROPERTY(Transient)
	TArray<TObjectPtr<UInteriorPreset>> PreparedRoomPresets;

	TArray<FInteriorFloorInput> PreparedFloors;
	TArray<FFloorSubdivision> FloorSubdivisions;
	FInteriorPlanInput PreparedInteriorInput;
	TArray<FInteriorPlacement> ComputedInteriorPlacements;

	TArray<UDynamicMesh*> FreeScratchMeshes;
	UDynamicMesh* AcquireScratchMesh();
	void ReleaseScratchMesh(UDynamicMesh* Mesh);

	FCriticalSection GeometryLock;
	TArray<TPair<FTransform, FVector>> Cutouts;

	struct FExteriorDoorStairInfo
	{
		FVector2D WallOuterPos = FVector2D::ZeroVector;
		FVector2D Outward = FVector2D::UnitX();
		FVector2D Tangent = FVector2D::UnitY();
		double StairWidth = 0.0;
		double WallOverlap = 0.0;
		double ThresholdZ = 0.0;
		double GroundZ = 0.0;
		double ParallelDir = 0.0;
	};
	TArray<FExteriorDoorStairInfo> PreparedExteriorDoorStairs;

	bool ResolveLevels();
	bool NeedsStairs() const;
	void PlaceStairsHandle();
	void PrepareExteriorDoorStairs();
	void GatherCutouts();
	void ApplyMaterials();
	void ApplyCollisionSettings();
	void PublishMesh(FName SpawnedActorsPathOverride);

	void ReprojectSplineOnLandscape();
	void PushActor(const FVector& Offset);

	// wall segments of a level that has Openings, along a wall of the given Length: each opening at its Position, filler segments in between
	bool BuildOpeningSegments(ULevelDescription* LevelDescription, const FString& LevelDescriptionKey, double Length, TArray<UWallSegment*>& Out, TArray<FString>& OutKeys);
	bool AddFillerSegment(ULevelDescription* LevelDescription, const FString& LevelDescriptionKey, double GapLength, TArray<UWallSegment*>& Out, TArray<FString>& OutKeys);

	TArray<FTransform> BaseClockwiseFrames;
	TArray<double> BaseClockwiseFramesTimes;
	TArray<FVector2D> BaseVertices2D;

	// these three maps contain the shifted polygons, one entry per thickness given in the user's BuildingConfiguration
	TMap<double, TArray<FVector2D>> InternalWallPolygons;
	TMap<double, TArray<FVector2D>> ExternalWallPolygons;
	TMap<double, TArray<int>> IndexToInternalIndex;
	void ComputeBaseVertices();
	bool TryInsetClosedPolygon(const TArray<FVector2D>& InPolygon, double Offset, TArray<FVector2D>& OutPolygon);
	void AddInternalThickness(double Thickness);
	void AddExternalThickness(double Thickness);

	TMap<UStaticMesh*, TWeakObjectPtr<UInstancedStaticMeshComponent>> MeshToISM;
	TMap<TPair<UStaticMesh*, bool>, TWeakObjectPtr<UInstancedStaticMeshComponent>> InteriorMeshToISM;
	FVector2D GetIntersection(FVector2D Point1, FVector2D Direction1, FVector2D Point2, FVector2D Direction2);
	void DeflatePolygon(const TArray<FVector2D>& Polygon, TArray<FVector2D>& OutOffsetPolygon, TArray<int>& OutIndexToOffsetIndex, double Offset);

	TArray<int> SplineIndexToBaseSplineIndex;
	void ComputeOffsetPolygons();
	TArray<FVector2D> MakePolygon(bool bInternalWall, double BeginDistance, double Length, double Thickness);
	FVector2D GetShiftedPoint(const TArray<FVector2D>& Polygon, int Index, double Shift, bool bIsLoop, bool* bOutValid = nullptr);

	bool AppendWallsWithHoles(UDynamicMesh* TargetMesh, bool bInternalWall, double ZOffset, int FloorIndex, ULevelDescription* LevelDescription);
	bool AppendWallsWithHoles(UDynamicMesh* TargetMesh);
	void AddSplineMesh(UStaticMesh* StaticMesh, double BeginDistance, double Length, double Thickness, double Height, FVector Offset, ESplineMeshAxis::Type SplineMeshAxis);
	void AppendAlongSpline(UDynamicMesh* TargetMesh, bool bInternalWall, double BeginDistance, double Length, double Height, double ZOffset, double Thickness, int MaterialID);
	void AppendInteriorPartitionWalls(UDynamicMesh* TargetMesh);
	void AppendRoof(UDynamicMesh* TargetMesh);
	bool AppendFloors(UDynamicMesh *TargetMesh);
	bool AppendBuilding(UDynamicMesh* TargetMesh);
	void AppendBuildingStructure(UDynamicMesh* TargetMesh);
	bool AppendBuildingWithoutInside(UDynamicMesh *TargetMesh);
	
	bool AddAttachments();
	bool AddAttachments(int FloorIndex, ULevelDescription* LevelDescription, double ZOffset, TMap<UStaticMesh*, TArray<FTransform>>& OutBatchedISM);
	void SpawnAttachmentsAt(
		const TArray<FAttachment>& Attachments,
		const FVector& LocalLocation,
		double TangentAngleDeg,
		double SegmentWidth,
		double SegmentHeight,
		double HoleHeight,
		double HoleDistanceToFloor,
		double WallThickness,
		double ExteriorFaceOffset,
		double SplineStartDistance,
		double ZOffset,
		TMap<UStaticMesh*, TArray<FTransform>>& OutBatchedISM
	);
	UInstancedStaticMeshComponent* GetOrCreateISM(UStaticMesh* Mesh, bool bInterior = false, bool bBlocksPawn = true);
	bool HasInteriorRules() const;
	void BuildFloorInputs(TArray<FInteriorFloorInput>& OutFloors) const;
	void PrepareRoomSubdivision();
	void PrepareInteriorInput();
	void ResetRoomSubdivision(bool bKeepWalls = false);
	bool MaterializeComputedInteriors(uint32 Gen, bool bImmediate);
	void AbortInteriorMaterialization();
	void CollectInteriorSpawnSteps(TArray<TFunction<bool(ABuilding&)>>& OutSteps, bool bClearPlacementsAfter);
	void ClearInteriorBuildData();
	void DestroyInteriorVisuals();
	void DestroySpawnedInteriorActors();
	void ForEachLevelFloor(const UBuildingConfiguration* Config, TFunctionRef<void(int32, ULevelDescription*, double)> Callback) const;
	void ForEachFloorHole(int32 FloorIndex, TFunctionRef<void(const UWallSegment&, const FString&, double, double)> Callback) const;
};

#undef LOCTEXT_NAMESPACE
