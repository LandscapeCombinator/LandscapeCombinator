// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "BuildingsFromSplines/AssetLink.h"
#include "BuildingsFromSplines/BuildingAttachment.h"
#include "Engine/TimerHandle.h"
#include "Polygon2.h"
#include "Subsystems/WorldSubsystem.h"

#include "BuildingInterior.generated.h"

class AActor;
class ABuilding;
class UStaticMesh;

UENUM(BlueprintType)
enum class EInteriorPlacement : uint8
{
	OnFloor,
	AgainstWall,
	OnCeiling,
	RelativeToObject,
};

UENUM(BlueprintType)
enum class EInteriorAnchor : uint8
{
	Pivot,
	Top,
	Above,
	Front,
	Left,
	Right,
	EitherSide,
	Under,
	Around,
};

USTRUCT(BlueprintType)
struct BUILDINGSFROMSPLINES_API FInteriorMeshVariant
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Interior")
	TSoftObjectPtr<UStaticMesh> Mesh;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Interior", meta = (ClampMin = "0"))
	double Weight = 1.0;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Interior")
	FRotator RotationOffset = FRotator::ZeroRotator;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Interior")
	FVector Scale = FVector::OneVector;
};

USTRUCT(BlueprintType)
struct BUILDINGSFROMSPLINES_API FInteriorObject
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Interior")
	FName Tag = NAME_None;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Interior")
	FName Style = NAME_None;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Interior")
	FName FloorStyle = NAME_None;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Interior")
	TArray<FInteriorMeshVariant> Meshes;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Interior")
	bool bVaryPerInstance = true;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Interior")
	TSoftClassPtr<AActor> ActorClass;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Interior", meta = (ClampMin = "0"))
	int32 MinCount = 1;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Interior", meta = (ClampMin = "0"))
	int32 MaxCount = 1;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Interior", meta = (ClampMin = "0"))
	int32 MaxCountPerBuilding = 0;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Interior", meta = (ClampMin = "0"))
	double AreaPerInstanceSqM = 0.0;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Interior", meta = (ClampMin = "0", ClampMax = "1"))
	float Chance = 1.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Interior")
	EInteriorPlacement Placement = EInteriorPlacement::OnFloor;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Interior",
		meta = (EditConditionHides, EditCondition = "Placement == EInteriorPlacement::RelativeToObject"))
	EInteriorAnchor Anchor = EInteriorAnchor::Top;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Interior",
		meta = (EditConditionHides, EditCondition = "Placement == EInteriorPlacement::AgainstWall || Placement == EInteriorPlacement::RelativeToObject"))
	FName TargetTag = NAME_None;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Interior",
		meta = (EditConditionHides, EditCondition = "Placement == EInteriorPlacement::RelativeToObject"))
	FVector RelativeOffset = FVector::ZeroVector;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Interior",
		meta = (EditConditionHides, EditCondition = "Placement == EInteriorPlacement::AgainstWall"))
	double HeightAboveFloor = 0.0;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Interior",
		meta = (EditConditionHides, EditCondition = "Placement == EInteriorPlacement::AgainstWall"))
	bool bAvoidWindows = true;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Interior",
		meta = (EditConditionHides, EditCondition = "Placement == EInteriorPlacement::OnFloor || Placement == EInteriorPlacement::AgainstWall || (Placement == EInteriorPlacement::RelativeToObject && Anchor == EInteriorAnchor::Pivot)"))
	bool bOccupyFloor = true;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Interior",
		meta = (EditConditionHides, EditCondition = "Placement == EInteriorPlacement::AgainstWall", ClampMin = "0"))
	double Distance = 20.0;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Interior", meta = (ClampMin = "0"))
	double FrontClearance = 40.0;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Interior", meta = (ClampMin = "0"))
	double SideClearance = 0.0;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Interior",
		meta = (EditConditionHides, EditCondition = "!ActorClass.IsNull()"))
	FRotator RotationOffset = FRotator::ZeroRotator;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Interior",
		meta = (EditConditionHides, EditCondition = "!ActorClass.IsNull()"))
	FVector Scale = FVector::OneVector;
};

UCLASS(BlueprintType, Blueprintable, EditInlineNew, DefaultToInstanced)
class BUILDINGSFROMSPLINES_API UInteriorPreset : public UObject
{
	GENERATED_BODY()

public:
	UPROPERTY()
	bool bLinkedToAsset = true;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Interior")
	FName DefaultStyle = NAME_None;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Interior")
	FName DefaultFloorStyle = NAME_None;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Interior", meta = (ClampMin = "0", ClampMax = "1"))
	float DoorProbability = 1.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Interior", meta = (ClampMin = "50"))
	double DoorWidth = 110.0;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Interior", meta = (ClampMin = "100"))
	double DoorHeight = 210.0;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Interior")
	TArray<FAttachment> DoorAttachments;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Interior")
	TArray<FInteriorObject> InteriorObjects;

	void CollectInteriorObjects(TArray<FInteriorObject>& Out) const;
};

USTRUCT(BlueprintType)
struct BUILDINGSFROMSPLINES_API FRoomRequirement
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Interior")
	TObjectPtr<UInteriorPreset> Preset = nullptr;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Interior", meta = (ClampMin = "0"))
	int32 MinCount = 1;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Interior", meta = (ClampMin = "-1"))
	int32 MaxCount = 1;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Interior", meta = (ClampMin = "0"))
	double Weight = 1.0;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Interior", meta = (ClampMin = "0"))
	double MinArea = 10.0;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Interior", meta = (ClampMin = "0"))
	double MaxArea = 0.0;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Interior")
	TArray<TObjectPtr<UInteriorPreset>> NoWallWith;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Interior", meta = (ClampMin = "0", ClampMax = "1"))
	float NoWallChance = 1.f;

	UInteriorPreset* GetPreset() const { return AssetLink::Resolve(Preset.Get()); }
};

struct FPreparedRoomRequirement
{
	int32 PresetIndex = INDEX_NONE;
	int32 MinCount = 1;
	int32 MaxCount = 1;
	double Weight = 1.0;
	double MinArea = 10.0;
	double MaxArea = 0.0;
	float NoWallChance = 1.f;
	float DoorProbability = 1.f;
	double DoorWidth = 110.0;
	double DoorHeight = 210.0;
	bool bHasDoorAttachments = false;
	TArray<int32> NoWallPresetIndices;
};

struct FSubdividedRoomCell
{
	TArray<FVector2D> Polygon;
	int32 RoomIndex = INDEX_NONE;
};

struct FInteriorPartitionWall
{
	FVector2D Start = FVector2D::ZeroVector;
	FVector2D End = FVector2D::ZeroVector;
	double DoorDist = -1.0;
	double DoorWidth = 110.0;
	double DoorHeight = 210.0;
	int32 DoorPresetIndex = INDEX_NONE;
	bool bSpawnDoor = false;
	bool bHasDoorAttachments = false;
};

struct FFloorSubdivision
{
	TArray<FSubdividedRoomCell> Cells;
	TArray<FInteriorPartitionWall> Walls;
};

struct FInteriorWindowSpan
{
	FVector2D Start = FVector2D::ZeroVector;
	FVector2D End = FVector2D::ZeroVector;
};

struct FInteriorFloorInput
{
	int32 FloorIndex = 0;
	double FloorTopZ = 0.0;
	double CeilingZ = 0.0;
	bool bHasCeiling = true;
	TArray<FPreparedRoomRequirement> Rooms;
	TArray<UE::Geometry::FPolygon2d> Keepouts;
	TArray<FInteriorWindowSpan> Windows;
};

struct FResolvedInteriorVariant
{
	UStaticMesh* Mesh = nullptr;
	UClass* ActorClass = nullptr;
	FRotator RotationOffset = FRotator::ZeroRotator;
	FVector Scale = FVector::OneVector;
	double Weight = 1.0;
	double HalfX = 0.0;
	double HalfY = 0.0;
	double ObjHeight = 0.0;
	FVector2D BoxCenterXY = FVector2D::ZeroVector;
	double BottomOffsetZ = 0.0;
	double CeilingOffsetZ = 0.0;
};

struct FResolvedInteriorRule
{
	FInteriorObject Rule;
	TArray<FResolvedInteriorVariant> Variants;
	double RefHalfX = 0.0;
	double RefHalfY = 0.0;
	double MinHalfY = 0.0;
};

struct FInteriorPlanInput
{
	int32 RandomSeed = 0;
	double PartitionHalfThickness = 6.0;
	TArray<FInteriorFloorInput> Floors;
	TArray<TArray<FResolvedInteriorRule>> RoomRules;
	TArray<FFloorSubdivision> Subdivisions;

	bool HasAnyRules() const
	{
		for (const TArray<FResolvedInteriorRule>& Group : RoomRules)
			if (!Group.IsEmpty()) return true;
		return false;
	}

	void Reset()
	{
		RandomSeed = 0;
		PartitionHalfThickness = 6.0;
		Floors.Empty();
		RoomRules.Empty();
		Subdivisions.Empty();
	}
};

struct FInteriorPlacement
{
	FTransform LocalTransform = FTransform::Identity;
	UStaticMesh* Mesh = nullptr;
	UClass* ActorClass = nullptr;
	FVector Scale = FVector::OneVector;
	bool bBlocksPawn = true;
};

namespace BuildingInterior
{
	constexpr double DoorSillMaxHeightCm = 30.0;
	constexpr double InwardProbeDistanceCm = 30.0;
	constexpr double InteriorDoorWidthCm = 110.0;
	constexpr double InteriorDoorHeightCm = 210.0;

	UE::Geometry::FPolygon2d MakeOrientedRect(const FVector2D& Center, double YawDeg, double HalfX, double HalfY);
	void SubdivideFloors(const TArray<FVector2D>& InteriorVerts, const TArray<FInteriorFloorInput>& Floors, double WallThickness, int32 Seed, TArray<FFloorSubdivision>& Out);
	void ResolveInteriorRules(const TArray<FInteriorObject>& Rules, TArray<FResolvedInteriorRule>& OutRules, TArray<TObjectPtr<UObject>>& OutReferencedAssets);
	void BuildInteriorPlacements(const TArray<FVector2D>& InteriorVerts, const FInteriorPlanInput& Input, TArray<FInteriorPlacement>& OutPlacements);
}

UCLASS()
class BUILDINGSFROMSPLINES_API UBuildingInteriorSubsystem : public UWorldSubsystem
{
	GENERATED_BODY()

public:
	virtual bool ShouldCreateSubsystem(UObject* Outer) const override;
	virtual void Deinitialize() override;

	void RegisterBuilding(ABuilding* Building);

private:
	struct FTrackedBuilding
	{
		FVector CachedActorLocation = FVector::ZeroVector;
		FBox Bounds = FBox(ForceInit);
		double SpawnDistSq = 0.0;
		double DespawnDistSq = 0.0;
	};

	void UpdateStreaming();
	void StopStreaming();

	FTimerHandle StreamingTimer;
	TMap<TWeakObjectPtr<ABuilding>, FTrackedBuilding> TrackedBuildings;
};
