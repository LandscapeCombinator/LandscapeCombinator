// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#pragma once

#include "Coordinates/GlobalCoordinates.h"
#include "Components/DynamicMeshComponent.h"
#include "DynamicMesh/DynamicMesh3.h"
#include "HAL/ThreadSafeCounter64.h"
#include "HAL/CriticalSection.h"
#include <atomic>

#include "LandscapeMesh.generated.h"

UENUM(BlueprintType)
enum class EGridSplitDirection : uint8
{
	Forward,
	Backward,
	Checkerboard // diagonal alternates from quad to quad
};

USTRUCT()
struct FLastMeshSettings
{
	GENERATED_BODY()

	// false until the mesh has been regenerated once
	UPROPERTY()
	bool bValid = false;

	UPROPERTY()
	double SplitNormalsAngle = 0.0;

	UPROPERTY()
	EGridSplitDirection SplitDirection = EGridSplitDirection::Checkerboard;

	UPROPERTY()
	double ApronLength = 0.0;

	UPROPERTY()
	double ApronExtraAngle = 0.0;

	UPROPERTY()
	double InnerApronCellMultiplier = 1.25;

	UPROPERTY()
	double InnerApronExtraAngle = 45.0;
};

inline bool ComputeLandscapeGridStep(const FVector4d& SourceCoordinates, int32 Width, int32 Height, const UGlobalCoordinates* GlobalCoordinates, double& OutOriginX, double& OutStepX, double& OutOriginY, double& OutStepY)
{
	if (Width <= 0 || Height <= 0 || SourceCoordinates[0] >= SourceCoordinates[1] || SourceCoordinates[2] >= SourceCoordinates[3]) return false;
	double SpanX = 0.0, SpanY = 0.0;
	if (UGlobalCoordinates::IsSphere(GlobalCoordinates))
	{
		OutOriginX = SourceCoordinates[0];
		SpanX = SourceCoordinates[1] - SourceCoordinates[0];
		OutOriginY = SourceCoordinates[3];
		SpanY = SourceCoordinates[2] - SourceCoordinates[3];
	}
	else if (GlobalCoordinates)
	{
		OutOriginX = (SourceCoordinates[0] - GlobalCoordinates->WorldOriginLong) * GlobalCoordinates->CmPerLongUnit;
		SpanX = (SourceCoordinates[1] - SourceCoordinates[0]) * GlobalCoordinates->CmPerLongUnit;
		OutOriginY = (SourceCoordinates[3] - GlobalCoordinates->WorldOriginLat) * GlobalCoordinates->CmPerLatUnit;
		SpanY = (SourceCoordinates[2] - SourceCoordinates[3]) * GlobalCoordinates->CmPerLatUnit;
	}
	if (FMath::IsNearlyZero(SpanX) || FMath::IsNearlyZero(SpanY)) return false;
	OutStepX = SpanX / Width;
	OutStepY = SpanY / Height;
	return true;
}

USTRUCT()
struct FLandscapeMeshHeightmap
{
	GENERATED_BODY()

	UPROPERTY()
	FName Owner;

	UPROPERTY()
	FVector4d SourceCoordinates = FVector4d(0, 0, 0, 0);

	UPROPERTY()
	int Priority = 0;

	UPROPERTY()
	int Width = 0;

	UPROPERTY()
	int Height = 0;

	// Axis-aligned bounding rectangle of the heightmap, in Unreal world space (Left, Right, Bottom, Top).
	UPROPERTY()
	FVector4d Rect = FVector4d(0, 0, 0, 0);

	// The heightmap's points, in Unreal world space, stored row-major (Width x Height).
	UPROPERTY()
	TArray<FVector> Points;

};

USTRUCT()
struct FRegisteredHeightmap
{
	GENERATED_BODY()

	int Priority = 0;

	// Axis-aligned bounding rectangle of the heightmap, in Unreal world space (Left, Right, Bottom, Top).
	FVector4d Rect = FVector4d(0, 0, 0, 0);

	TWeakObjectPtr<class ALandscapeMesh> Mesh;

	FName MeshName;

};

struct FLandscapeMeshGrid;

UCLASS(BlueprintType)
class LANDSCAPECOMBINATOR_API ALandscapeMesh : public AActor
{
	GENERATED_BODY()

public:
	ALandscapeMesh();

	UFUNCTION(CallInEditor, BlueprintCallable, Category = "LandscapeMesh")
	void Clear();

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "LandscapeMesh")
	TObjectPtr<UDynamicMeshComponent> MeshComponent;

	UPROPERTY()
	TArray<FLandscapeMeshHeightmap> Heightmaps;

	bool AddHeightmap(int Priority, FVector4d Coordinates, UGlobalCoordinates* GlobalCoordinates, FString File, FName OwnerName = NAME_None, double UnknownSeaDepth = 0);
	static bool AddHeightmap(const TWeakObjectPtr<ALandscapeMesh>& WeakThis, int Priority, FVector4d Coordinates, const TWeakObjectPtr<UGlobalCoordinates>& WeakCoordinates, FString File, FName OwnerName = NAME_None, double UnknownSeaDepth = 0);
	bool HasHeightmap(FName OwnerName, const FVector4d& SourceCoordinates);
	int32 RemoveHeightmaps(FName OwnerName);

	UFUNCTION(BlueprintCallable, Category = "LandscapeMesh")
	bool RegenerateMesh(double SplitNormalsAngle, EGridSplitDirection SplitDirection, double ApronLength = 0.0, double ApronExtraAngle = 0.0);

	bool RegenerateMesh(const FLastMeshSettings& Settings);
	static bool RegenerateMesh(const TWeakObjectPtr<ALandscapeMesh>& WeakThis, const FLastMeshSettings& InSettings);

	static void RegisterAndCutLowerPriority(const TWeakObjectPtr<ALandscapeMesh>& WeakMesh, const FLastMeshSettings& Settings);

	static void Unregister(ALandscapeMesh* Mesh, bool bRestoreCropped = true);

	FLastMeshSettings GetLastSettings();

protected:
	virtual void Destroyed() override;
	virtual void BeginPlay() override;
	virtual void PostRegisterAllComponents() override;

	struct FRebuildState
	{
		FCriticalSection Lock;
		std::atomic<bool> bPending{ false };
	};

	bool CookCollisionFromCurrentMesh();
	static bool CookCollisionFromCurrentMesh(const TWeakObjectPtr<ALandscapeMesh>& WeakThis);
	bool bHasCookedCollisionThisSession = false;

	TSharedRef<FCriticalSection, ESPMode::ThreadSafe> CookLock = MakeShared<FCriticalSection, ESPMode::ThreadSafe>();
	FCriticalSection HeightmapsLock;
	FThreadSafeCounter64 MeshGenerationCounter;

	TArray<TBitArray<>> BuiltCoverage;
	TSharedRef<FRebuildState, ESPMode::ThreadSafe> RebuildState = MakeShared<FRebuildState, ESPMode::ThreadSafe>();

	UPROPERTY()
	FLastMeshSettings LastSettings;

	static bool IsPointCoveredByHigherOrEqualPriority(const FVector2D& Point, int Priority, const TWeakObjectPtr<ALandscapeMesh>& SelfWeak, FName SelfName);

	static FCriticalSection RegistryLock;
	static TArray<FRegisteredHeightmap> GRegisteredHeightmaps;

	static TArray<FRegisteredHeightmap> MakeRegistryEntries(ALandscapeMesh* Mesh, FName MeshName);
	static void CollectMeshesCroppedBy(const TArray<FRegisteredHeightmap>& Entries, const TWeakObjectPtr<ALandscapeMesh>& Skip, TArray<TWeakObjectPtr<ALandscapeMesh>>& OutMeshes);
	static void RegenerateWithOwnSettings(const TArray<TWeakObjectPtr<ALandscapeMesh>>& Meshes, const FLastMeshSettings& Fallback, bool bAsync);
	static TBitArray<> ComputeCoverage(int32 HeightmapIndex, const TArray<FLandscapeMeshHeightmap>& AllHeightmaps, const UGlobalCoordinates* GlobalCoordinates, const TWeakObjectPtr<ALandscapeMesh>& SelfWeak, FName SelfName);
	static bool HasCoverageChanged(const TWeakObjectPtr<ALandscapeMesh>& WeakThis);
	static void BuildGridForHeightmap(UE::Geometry::FDynamicMesh3& Mesh, FLandscapeMeshGrid& Grid, const FTransform& WorldToMesh, EGridSplitDirection SplitDirection);
	static void BuildApronForHeightmap(UE::Geometry::FDynamicMesh3& Mesh, FLandscapeMeshGrid& Grid, const FTransform& WorldToMesh, const FLastMeshSettings& Settings, const UGlobalCoordinates* GlobalCoordinates);
	static void FillGapsWithCDT(UE::Geometry::FDynamicMesh3& Mesh, const FTransform& WorldToMesh, const TArray<FLandscapeMeshHeightmap>& AllHeightmaps, const UGlobalCoordinates* GlobalCoordinates, const TWeakObjectPtr<ALandscapeMesh>& SelfWeak, FName SelfName, const FString& ActorLabel);
};
