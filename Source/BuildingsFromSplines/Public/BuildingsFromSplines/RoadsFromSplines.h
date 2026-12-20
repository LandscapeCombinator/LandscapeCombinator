// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#pragma once

#include "BuildingsFromSplines/LogBuildingsFromSplines.h"
#include "BuildingsFromSplines/RoadGraph.h"
#include "BuildingsFromSplines/RoadStrips.h"
#include "LCCommon/LCGenerator.h"
#include "LCCommon/ActorSelection.h"
#include "ConcurrencyHelpers/LCReporter.h"
#include "Coordinates/GlobalCoordinates.h"

#include "Components/SplineComponent.h"
#include "Components/SplineMeshComponent.h"
#include "Components/DynamicMeshComponent.h"
#include <atomic>

#include "RoadsFromSplines.generated.h"

struct FLCSurfaceFilter;
class UOSMUserData;

struct FEdgeSplinePoints
{
	FVector StartLocal = FVector::ZeroVector;
	FVector StartTangentLocal = FVector::ZeroVector;
	FVector EndLocal = FVector::ZeroVector;
	FVector EndTangentLocal = FVector::ZeroVector;
	double TilingOffset = 0.0;
	double TilingLength = 0.0;
};

UENUM(BlueprintType)
enum class ERoadMeshMode : uint8
{
	SplineMeshes   UMETA(DisplayName = "Spline Meshes"),
	TerrainStrips  UMETA(DisplayName = "Terrain Strips")
};

UENUM(BlueprintType)
enum class ERoadJunctionFillMode : uint8
{
	CurvyCorners   UMETA(DisplayName = "Curvy Corner Meshes"),
	StraightStubs  UMETA(DisplayName = "Straight Stub Meshes")
};

struct FRoadEdgeSplineData
{
	TWeakObjectPtr<USplineComponent> OriginalSplineComponent;
	TWeakObjectPtr<UPrimitiveComponent> MeshComponent;
	TOptional<FVector> BlendedStartTangent;
	TOptional<FVector> BlendedEndTangent;
	bool bMeshSpawnPending = false;
	uint64 MeshGeneration = 0;
	int32 StripGroupId = INDEX_NONE;
};

UCLASS(Blueprintable, PrioritizeCategories = "RoadsFromSplines")
class BUILDINGSFROMSPLINES_API ARoadsFromSplines : public AActor, public ILCGenerator
{
	GENERATED_BODY()

public:
	ARoadsFromSplines();

	virtual void Destroyed() override;

	/** Components */

	UPROPERTY(AdvancedDisplay, EditAnywhere, BlueprintReadWrite, Category = "RoadsFromSplines|Other",
		meta = (DisplayPriority = "0")
	)
	TObjectPtr<USceneComponent> EmptySceneComponent;


	/** Road & Intersection Meshes */

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RoadsFromSplines|Meshes",
		meta = (DisplayPriority = "-1")
	)
	ERoadMeshMode MeshMode = ERoadMeshMode::SplineMeshes;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RoadsFromSplines|Meshes",
		meta = (EditCondition = "MeshMode == ERoadMeshMode::SplineMeshes", EditConditionHides, DisplayPriority = "0")
	)
	TObjectPtr<UStaticMesh> RoadMesh;

	/* Mesh used to fill the curb-return arcs at junctions where more than 2 roads meet. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RoadsFromSplines|Meshes",
		meta = (EditCondition = "MeshMode == ERoadMeshMode::SplineMeshes", EditConditionHides, DisplayPriority = "1")
	)
	TObjectPtr<UStaticMesh> IntersectionMesh;

	UPROPERTY(AdvancedDisplay, EditAnywhere, BlueprintReadWrite, Category = "RoadsFromSplines|Meshes",
		meta = (EditCondition = "MeshMode == ERoadMeshMode::SplineMeshes", EditConditionHides, DisplayPriority = "2")
	)
	TEnumAsByte<ESplineMeshAxis::Type> RoadMeshAxis = ESplineMeshAxis::X;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RoadsFromSplines|Meshes",
		meta = (EditCondition = "MeshMode == ERoadMeshMode::SplineMeshes", EditConditionHides, DisplayPriority = "3")
	)
	double WidthScale = 1;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RoadsFromSplines|Meshes",
		meta = (EditCondition = "MeshMode == ERoadMeshMode::SplineMeshes", EditConditionHides, DisplayPriority = "4")
	)
	double HeightScale = 1;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RoadsFromSplines|Meshes",
		meta = (EditCondition = "MeshMode == ERoadMeshMode::SplineMeshes", EditConditionHides, DisplayPriority = "5")
	)
	double ZOffset = 0;

	UPROPERTY(AdvancedDisplay, EditAnywhere, BlueprintReadWrite, Category = "RoadsFromSplines|Meshes",
		meta = (EditCondition = "MeshMode == ERoadMeshMode::SplineMeshes", EditConditionHides, DisplayPriority = "6")
	)
	bool bUseCustomPrimitiveData = true;

	UPROPERTY(AdvancedDisplay, EditAnywhere, BlueprintReadWrite, Category = "RoadsFromSplines|Meshes",
		meta = (EditCondition = "MeshMode == ERoadMeshMode::SplineMeshes && bUseCustomPrimitiveData", EditConditionHides, ClampMin = "-1", ClampMax = "35", DisplayPriority = "7")
	)
	int32 UVTilingPrimitiveDataIndex = 2;

	UPROPERTY(AdvancedDisplay, EditAnywhere, BlueprintReadWrite, Category = "RoadsFromSplines|Meshes",
		meta = (EditCondition = "MeshMode == ERoadMeshMode::SplineMeshes && bUseCustomPrimitiveData", EditConditionHides, ClampMin = "-1", ClampMax = "35", DisplayPriority = "8")
	)
	int32 TilingOffsetPrimitiveDataIndex = 4;

	/* Name of a scalar material parameter that multiplies UV tiling along the road,
		so dashes/markings stay evenly spaced even when a segment stretches or compresses.
		Leave "None" to disable. */
	UPROPERTY(AdvancedDisplay, EditAnywhere, BlueprintReadWrite, Category = "RoadsFromSplines|Meshes",
		meta = (EditCondition = "MeshMode == ERoadMeshMode::SplineMeshes && !bUseCustomPrimitiveData", EditConditionHides, DisplayPriority = "9")
	)
	FName UVTilingParameterName = "TilingY";

	UPROPERTY(AdvancedDisplay, EditAnywhere, BlueprintReadWrite, Category = "RoadsFromSplines|Meshes",
		meta = (EditCondition = "MeshMode == ERoadMeshMode::SplineMeshes && !bUseCustomPrimitiveData", EditConditionHides, DisplayPriority = "10")
	)
	FName TilingOffsetParameterName = "TilingOffsetY";

	/* Get the default tiling */
	UPROPERTY(AdvancedDisplay, EditAnywhere, BlueprintReadWrite, Category = "RoadsFromSplines|Meshes",
		meta = (EditCondition = "MeshMode == ERoadMeshMode::SplineMeshes", EditConditionHides, DisplayPriority = "11")
	)
	double DefaultRoadMeshLength = 800.0;

	/* Get the default tiling */
	UPROPERTY(AdvancedDisplay, EditAnywhere, BlueprintReadWrite, Category = "RoadsFromSplines|Meshes",
		meta = (EditCondition = "MeshMode == ERoadMeshMode::SplineMeshes", EditConditionHides, DisplayPriority = "12")
	)
	double DefaultIntersectionMeshLength = 800.0;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RoadsFromSplines|Strips",
		meta = (EditCondition = "MeshMode == ERoadMeshMode::TerrainStrips", EditConditionHides, DisplayPriority = "0")
	)
	TObjectPtr<UMaterialInterface> RoadMaterial;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RoadsFromSplines|Strips",
		meta = (EditCondition = "MeshMode == ERoadMeshMode::TerrainStrips", EditConditionHides, ClampMin = "50", DisplayPriority = "1", ToolTip = "Distance between two cross-sections along the road (cm).")
	)
	double StripSpacing = 250.0;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RoadsFromSplines|Strips",
		meta = (EditCondition = "MeshMode == ERoadMeshMode::TerrainStrips", EditConditionHides, ClampMin = "2", ClampMax = "16", DisplayPriority = "2", ToolTip = "Number of terrain samples across the road, edges included.")
	)
	int32 StripSamplesAcross = 5;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RoadsFromSplines|Strips",
		meta = (EditCondition = "MeshMode == ERoadMeshMode::TerrainStrips", EditConditionHides, DisplayPriority = "3", ToolTip = "Height of the road surface above the terrain (cm).")
	)
	double StripOffset = 6.0;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RoadsFromSplines|Strips",
		meta = (EditCondition = "MeshMode == ERoadMeshMode::TerrainStrips", EditConditionHides, ClampMin = "0", DisplayPriority = "4", ToolTip = "Width of the shoulder that slopes from the road edge into the terrain (cm).")
	)
	double StripBevelWidth = 25.0;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RoadsFromSplines|Strips",
		meta = (EditCondition = "MeshMode == ERoadMeshMode::TerrainStrips", EditConditionHides, ClampMin = "0", DisplayPriority = "5", ToolTip = "Depth below the terrain of the outer shoulder edge (cm).")
	)
	double StripBevelDepth = 8.0;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RoadsFromSplines|Strips",
		meta = (EditCondition = "MeshMode == ERoadMeshMode::TerrainStrips", EditConditionHides, ClampMin = "0", DisplayPriority = "6", ToolTip = "Length (cm) over which a road blends to the average width where it meets a road of another width.")
	)
	double StripWidthTaperLength = 800.0;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RoadsFromSplines|Strips",
		meta = (EditCondition = "MeshMode == ERoadMeshMode::TerrainStrips", EditConditionHides, DisplayPriority = "6", ToolTip = "Subdivide interior strip and junction edges where a convex terrain ridge rises above the road chord.")
	)
	bool bConformToTerrainRidges = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RoadsFromSplines|Strips",
		meta = (EditCondition = "MeshMode == ERoadMeshMode::TerrainStrips", EditConditionHides, ClampMin = "0", DisplayPriority = "6", ToolTip = "Road width (cm) used when a spline has no OSM width, lanes or known highway type, e.g. hand-drawn splines.")
	)
	double DefaultRoadWidth = 680.0;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RoadsFromSplines|Strips",
		meta = (EditCondition = "MeshMode == ERoadMeshMode::TerrainStrips", EditConditionHides, ClampMin = "0", DisplayPriority = "7", ToolTip = "Multiplier applied to every road width.")
	)
	double RoadWidthScale = 1.0;

	UPROPERTY(AdvancedDisplay, EditAnywhere, BlueprintReadWrite, Category = "RoadsFromSplines|Strips",
		meta = (EditCondition = "MeshMode == ERoadMeshMode::TerrainStrips", EditConditionHides, ClampMin = "0", DisplayPriority = "8", ToolTip = "Width of one lane (cm), used with the OSM lanes tag.")
	)
	double RoadLaneWidth = 330.0;

	UPROPERTY(AdvancedDisplay, EditAnywhere, BlueprintReadWrite, Category = "RoadsFromSplines|Strips",
		meta = (EditCondition = "MeshMode == ERoadMeshMode::TerrainStrips", EditConditionHides, DisplayPriority = "9", ToolTip = "Road width (cm) per OSM highway type.")
	)
	TMap<FName, double> HighwayWidths;

	UPROPERTY(AdvancedDisplay, EditAnywhere, BlueprintReadWrite, Category = "RoadsFromSplines|Strips",
		meta = (EditCondition = "MeshMode == ERoadMeshMode::TerrainStrips", EditConditionHides, DisplayPriority = "10", ToolTip = "OSM highway types that get lane markings (roads with 2 lanes or more always do).")
	)
	TArray<FName> HighwaysWithMarkings;

	UPROPERTY(AdvancedDisplay, EditAnywhere, BlueprintReadWrite, Category = "RoadsFromSplines|Strips",
		meta = (EditCondition = "MeshMode == ERoadMeshMode::TerrainStrips", EditConditionHides, ClampMin = "-1", ClampMax = "35", DisplayPriority = "11", ToolTip = "Custom primitive data index receiving 1 on roads with lane markings, 0 otherwise (Markings parameter of M_RoadStrip). -1 disables it.")
	)
	int32 MarkingsPrimitiveDataIndex = 0;

	UPROPERTY(AdvancedDisplay, EditAnywhere, BlueprintReadWrite, Category = "RoadsFromSplines|Strips",
		meta = (EditCondition = "MeshMode == ERoadMeshMode::TerrainStrips", EditConditionHides, ClampMin = "-1", ClampMax = "35", DisplayPriority = "12", ToolTip = "Custom primitive data index receiving the road half width in meters (HalfWidth parameter of M_RoadStrip). Strip UVs are in meters: U across the road from its center, V along it. -1 disables it.")
	)
	int32 HalfWidthPrimitiveDataIndex = 1;

	UPROPERTY(AdvancedDisplay, EditAnywhere, BlueprintReadWrite, Category = "RoadsFromSplines|Strips",
		meta = (EditCondition = "MeshMode == ERoadMeshMode::TerrainStrips", EditConditionHides, ClampMin = "0", DisplayPriority = "13", ToolTip = "Maximum length (cm) of consecutive degree-2 road segments merged into one strip mesh. 0 disables merging.")
	)
	double StripMaxChunkLength = 7000.0;

	UPROPERTY(AdvancedDisplay, EditAnywhere, BlueprintReadWrite, Category = "RoadsFromSplines|Strips",
		meta = (EditCondition = "MeshMode == ERoadMeshMode::TerrainStrips", EditConditionHides, ClampMin = "1", ClampMax = "8", DisplayPriority = "14", ToolTip = "Maximum number of background worker tasks draping road strips concurrently.")
	)
	int32 MaxConcurrentDrapeTasks = 2;


	/** Landscape Adaptation */

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RoadsFromSplines|Landscape",
		meta = (EditCondition = "MeshMode == ERoadMeshMode::SplineMeshes", EditConditionHides, DisplayPriority = "0")
	)
	bool bAdaptSplineMeshRollToLandscape = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RoadsFromSplines|Landscape",
		meta = (EditCondition = "MeshMode == ERoadMeshMode::TerrainStrips || bAdaptSplineMeshRollToLandscape", EditConditionHides, DisplayPriority = "1")
	)
	FActorSelection LandscapeSelection;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RoadsFromSplines|Landscape",
		meta = (EditCondition = "MeshMode == ERoadMeshMode::SplineMeshes && bAdaptSplineMeshRollToLandscape", EditConditionHides, DisplayPriority = "2")
	)
	double AdaptSplineMeshRollAlpha = 0.7;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RoadsFromSplines|Landscape",
		meta = (EditCondition = "MeshMode == ERoadMeshMode::SplineMeshes && bAdaptSplineMeshRollToLandscape", EditConditionHides, DisplayPriority = "3")
	)
	// in °
	double AdaptSplineMeshMaxAngle = 30;


	/** Spline Source & Graph Building */

	/* The tag of the actors containing spline components to search for. If None, all actors will be used. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RoadsFromSplines|Graph",
		meta = (DisplayPriority = "0")
	)
	FName SplinesTag;

	/* The tag of the Spline Components to use to generate roads. If None, all spline components will be used. */
	UPROPERTY(AdvancedDisplay, EditAnywhere, BlueprintReadWrite, Category = "RoadsFromSplines|Graph",
		meta = (DisplayPriority = "1")
	)
	FName SplineComponentsTag;

	UPROPERTY(AdvancedDisplay, EditAnywhere, BlueprintReadWrite, Category = "RoadsFromSplines|Graph",
		meta = (DisplayPriority = "2")
	)
	bool bResampleSplines = true;

	UPROPERTY(AdvancedDisplay, EditAnywhere, BlueprintReadWrite, Category = "RoadsFromSplines|Graph",
		meta = (EditCondition = "bResampleSplines", EditConditionHides, DisplayPriority = "3")
	)
	double SplineMaxSpacing = 500.0;

	/* Points closer than this are considered the same graph node (and become a junction). */
	UPROPERTY(EditAnywhere, Category = "RoadsFromSplines|Graph",
		meta = (DisplayPriority = "4")
	)
	double JoinDistance = 200.0f;

	/* If true, every Generate call wipes everything and rebuilds from scratch.
	   If false (recommended), only new/removed splines are touched: fully incremental. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RoadsFromSplines|Graph",
		meta = (DisplayPriority = "5")
	)
	bool bDeleteOldRoadsWhenCreatingRoads = false;


	/** Junctions */

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RoadsFromSplines|Junctions",
		meta = (EditCondition = "MeshMode == ERoadMeshMode::SplineMeshes", EditConditionHides, DisplayPriority = "0")
	)
	ERoadJunctionFillMode JunctionFillMode = ERoadJunctionFillMode::CurvyCorners;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RoadsFromSplines|Junctions",
		meta = (DisplayPriority = "1")
	)
	double IntersectionSize = 500.0f;

	/* How much the corner arcs bulge into the junction. */
	UPROPERTY(AdvancedDisplay, EditAnywhere, BlueprintReadWrite, Category = "RoadsFromSplines|Junctions",
		meta = (EditCondition = "MeshMode == ERoadMeshMode::SplineMeshes", EditConditionHides, DisplayPriority = "4")
	)
	double CornerStraightness = 3;

	/* If true, fill the empty interior of curvy junctions with a mesh that follows the
	   (possibly sloped) boundary formed by the corner fillet meshes. Ignored in straight-stub mode. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RoadsFromSplines|Junctions",
		meta = (EditCondition = "MeshMode == ERoadMeshMode::SplineMeshes", EditConditionHides, DisplayPriority = "6")
	)
	bool bFillJunctions = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RoadsFromSplines|Junctions",
		meta = (DisplayPriority = "7", EditCondition = "MeshMode == ERoadMeshMode::TerrainStrips || bFillJunctions", EditConditionHides, ToolTip = "Junction surface material. In Terrain Strips mode, the Road Material is used when this is unset.")
	)
	TObjectPtr<UMaterialInterface> JunctionFillMaterial;

	UPROPERTY(AdvancedDisplay, EditAnywhere, BlueprintReadWrite, Category = "RoadsFromSplines|Junctions",
		meta = (DisplayPriority = "8", EditCondition = "MeshMode == ERoadMeshMode::SplineMeshes && bFillJunctions", EditConditionHides)
	)
	double FillJunctionUVScale = 1.0f;

	/* Vertical thickness of the junction fill slab. */
	UPROPERTY(AdvancedDisplay, EditAnywhere, BlueprintReadWrite, Category = "RoadsFromSplines|Junctions",
		meta = (DisplayPriority = "10", EditCondition = "MeshMode == ERoadMeshMode::SplineMeshes && bFillJunctions", EditConditionHides)
	)
	float JunctionFillHeight = 5.f;

	UPROPERTY(AdvancedDisplay, EditAnywhere, BlueprintReadWrite, Category = "RoadsFromSplines|Junctions",
		meta = (DisplayPriority = "100", EditCondition = "MeshMode == ERoadMeshMode::SplineMeshes && bFillJunctions", EditConditionHides)
	)
	bool bShowDebugJunctionFill = false;


	/** Collision */

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RoadsFromSplines|Other",
		meta = (DisplayPriority = "0")
	)
	/* Disable collision on the spawned road meshes. */
	bool bDisableCollision = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RoadsFromSplines|Other",
		meta = (DisplayPriority = "0")
	)
	/* Let roads receive decals */
	bool bRoadsReceiveDecals = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RoadsFromSplines|Other",
		meta = (DisplayPriority = "0")
	)
	bool bRoadsRenderCustomDepth = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RoadsFromSplines|Other",
		meta = (DisplayPriority = "0", ClampMin = "0", ClampMax = "255", EditCondition = "bRoadsRenderCustomDepth")
	)
	int32 RoadsCustomDepthStencilValue = 1;

	UPROPERTY(AdvancedDisplay, EditAnywhere, BlueprintReadWrite, Category = "RoadsFromSplines|Other",
		meta = (DisplayPriority = "0")
	)
	bool bCastShadow = true;

	UPROPERTY(AdvancedDisplay, EditAnywhere, BlueprintReadWrite, Category = "RoadsFromSplines|Other",
		meta = (DisplayPriority = "0")
	)
	bool bAffectDistanceFieldLighting = true;

	/** Push Out Of Collision */

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RoadsFromSplines|Other",
		meta = (DisplayPriority = "0")
	)
	bool bPushBuildingsOnSpawn = true;


	/** Debug */

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RoadsFromSplines|Other",
		meta = (DisplayPriority = "0")
	)
	bool bShowDebugGraph = false;


	/** Generation */

	UFUNCTION(BlueprintCallable, Category = "RoadsFromSplines",
		meta = (DisplayPriority = "0")
	)
	bool GenerateRoads(bool bIsUserInitiated);

	UFUNCTION(BlueprintCallable, CallInEditor, Category = "RoadsFromSplines",
		meta = (DisplayName = "Generate Roads", DisplayPriority = "1")
	)
	void GenerateRoadsEditor() { GenerateFromGameThread(FName(), true); }

	UFUNCTION(BlueprintCallable, CallInEditor, Category = "RoadsFromSplines",
		meta = (DisplayPriority = "2", DisplayName = "Clear Roads")
	)
	void ClearRoads();

	virtual bool OnGenerate(FName SpawnedActorsPathOverride, bool bIsUserInitiated) override;

	virtual TArray<UObject*> GetGeneratedObjects() const override;

	virtual void OnObjectsEvicted(const ILCGenerator* Source, const TSet<UObject*>& Objects) override;

	virtual bool Cleanup_Implementation(bool bSkipPrompt) override;

#if WITH_EDITOR
	virtual AActor* Duplicate(FName FromName, FName ToName) override;
#endif

	double GetRoadHalfWidth(const UOSMUserData* OSMUserData) const;

	bool HasLaneMarkings(const UOSMUserData* OSMUserData) const;

	UFUNCTION(CallInEditor, BlueprintImplementableEvent, Category = "RoadsFromSplines",
		meta = (DisplayPriority = "3")
	)
	void OnSplineMeshCreated(USplineComponent *FromSplineComponent, USplineMeshComponent *SplineMeshCreated);

protected:
	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;

	/** Mesh Component Storage */

	UPROPERTY(DuplicateTransient)
	TArray<TObjectPtr<USplineMeshComponent>> SplineMeshComponents;

	UPROPERTY(DuplicateTransient)
	TArray<TObjectPtr<USplineMeshComponent>> CornerMeshComponents;

	UPROPERTY(DuplicateTransient)
	TMap<int32, TObjectPtr<UDynamicMeshComponent>> JunctionFillMeshComponents;

	TMap<int32, TSharedPtr<std::atomic<bool>, ESPMode::ThreadSafe>> JunctionFillCancelTokens;

	uint64 MeshGenerationCounter = 0;

	TMap<int32, TArray<TWeakObjectPtr<USplineMeshComponent>>> JunctionMeshComponents;

	struct FStripGroup
	{
		TArray<int32> EdgeIndices;
		TWeakObjectPtr<UDynamicMeshComponent> MeshComponent;
		TSharedPtr<std::atomic<bool>, ESPMode::ThreadSafe> PendingCancel;
	};

	struct FOrientedStripEdge
	{
		int32 EdgeIndex = INDEX_NONE;
		int32 StartNode = INDEX_NONE;
		int32 EndNode = INDEX_NONE;
		double Length = 0.0;
	};

	TMap<int32, FStripGroup> StripGroups;
	int32 NextStripGroupId = 0;
	double MaxObservedRoadHalfWidth = 0.0;

	RoadStrips::FDrapeQueue DrapeQueue;


	/** Graph Data */

	FRoadGraph RoadGraph;

	TMap<TWeakObjectPtr<USplineComponent>, TArray<int32>> SplineToEdgeIndices;
	TMap<int32, FRoadEdgeSplineData> EdgeSplineData;

	TSharedPtr<FLCSurfaceFilter> LandscapeSurfaceFilter;

	TWeakObjectPtr<UGlobalCoordinates> GlobalCoordinates;


	/** Graph & Edge Mesh Building */

	bool BuildEdgesForSpline(USplineComponent* OriginalSpline, const TArray<FVector>& Points, const TArray<FVector>& Tangents, bool bClosedLoop, TArray<int32>& OutNewEdgeIndices, TSet<int32>& OutTouchedNodeIndices);
	bool BuildResampledPoints(USplineComponent* Source, float MaxSpacing, TArray<FVector>& OutPoints, TArray<FVector>& OutTangents) const;

	USplineMeshComponent* SpawnSplineMeshComponent(const FEdgeSplinePoints& Points, UStaticMesh* Mesh, const float DefaultMeshLength);
	UPrimitiveComponent* DetachEdgeMesh(int32 EdgeIndex, TSet<int32>* OutOrphanedNodes = nullptr);
	void DestroyEdgeMesh(int32 EdgeIndex, TSet<int32>* OutOrphanedNodes = nullptr);
	bool CreateEdgeMesh(int32 EdgeIndex);
	bool CreateSplineMeshForEdge(int32 EdgeIndex, float ZStagger);
	bool CreateStripForEdge(int32 EdgeIndex);
	bool CreateStripGroup(const TArray<FOrientedStripEdge>& ChunkEdges, double HalfWidth, bool bHasMarkings);
	void CancelPendingDrapes();
	void ComputeEdgeTiling(const FRoadEdgeSplineData& Data, const FVector& StartWorld, const FVector& EndWorld, double& OutStartDistance, double& OutLength) const;
	const UOSMUserData* GetEdgeOSMUserData(int32 EdgeIndex) const;
	RoadStrips::FTaperEnd FindWidthChange(int32 NodeIndex, int32 FromEdge, double ReferenceHalfWidth) const;
	double GetNodeHalfWidth(int32 NodeIndex, double FallbackHalfWidth) const;
	TArray<int32, TInlineAllocator<4>> GetValidEdges(int32 NodeIndex) const { return RoadGraph.GetValidEdges(NodeIndex); }
	int32 GetOtherNode(int32 EdgeIndex, int32 NodeIndex) const { return RoadGraph.GetOtherNode(EdgeIndex, NodeIndex); }
	int32 FindChainEnd(int32 NodeIndex, int32 FromEdge, double& OutDistance, int32& OutEndEdge) const;

	void CreateMeshesForNewEdges(const TArray<int32>& EdgeIndices);
	bool EdgeTouchesJunction(int32 EdgeIndex) const;
	bool IsEdgeOwnedByJunction(int32 EdgeIndex) const;
	double MaxStripArmReach() const;

	void UpdateBlendedTangentsAtNode(int32 NodeIndex);


	/** Junction Mesh Building */

	void CreateStraightJunctionMeshes(int32 JunctionNode);
	void CreateCurvyJunctionMeshes(int32 JunctionNode);
	void CreateMeshesForJunctions(const TArray<int32>& TouchedNodeIndices);

	void DestroyJunctionMeshes(int32 JunctionNode);
	void DestroyMeshesAtJunctionNodes(const TArray<int32>& TouchedNodeIndices, TSet<int32>* OutOrphanedNodes = nullptr);
	void RebuildMeshesAtNodes(const TArray<int32>& NodeIndices);

	void CreateStripJunction(int32 JunctionNode);

	void SampleFilletInnerEdge(USplineMeshComponent* Mesh, const FVector& JunctionCenter, TArray<FVector>& OutPoints) const;
	void FillJunctionInterior(int32 JunctionNode, TArray<FVector> BoundaryWorld);

	UDynamicMeshComponent* SpawnSurfaceComponent(const FVector& RelativeLocation, const FQuat& RelativeRotation, UE::Geometry::FDynamicMesh3&& Mesh, UMaterialInterface* Material, const TArray<float>& CustomPrimitiveData);
	void DrapeSurfaceAsync(TUniqueFunction<bool(const UGlobalCoordinates*, RoadStrips::FSurfaceMesh&)> MakeSurface, const FVector& RelativeLocation, TFunction<void(ARoadsFromSplines&, UE::Geometry::FDynamicMesh3&&)> Commit, TSharedPtr<std::atomic<bool>, ESPMode::ThreadSafe> CancelToken = nullptr);
	TArray<float> MakeStripPrimitiveData(bool bMarkings, double HalfWidth) const;


	/** Landscape Roll */

	bool ComputeLandscapeRoll(const FVector& LocationWorld, const FVector& TangentWorld, float& OutRoll, const UStaticMesh* Mesh = nullptr) const;
	void ApplyLandscapeRoll(USplineMeshComponent* MeshComponent, const FEdgeSplinePoints& Points) const;


	/** Misc */

	struct FPendingBuildingPush
	{
		TWeakObjectPtr<UDynamicMeshComponent> Component;
		double Deadline = 0.0;
	};

	TArray<FPendingBuildingPush> PendingBuildingPushes;
	FTimerHandle PendingBuildingPushTimer;

	void PushOverlappingBuildings(UPrimitiveComponent* MeshComponent);
	void DrainPendingBuildingPushes();
	void ClearPendingBuildingPushes();
	void DebugDrawGraph();

	FVector LocalUp(const FVector& World) const;
};
