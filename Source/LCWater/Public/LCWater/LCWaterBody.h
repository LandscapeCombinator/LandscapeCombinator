// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#pragma once


#include "Engine/CollisionProfile.h"
#include "GameFramework/Actor.h"
#include "Materials/MaterialInterface.h"
#include "Templates/UniquePtr.h"

#include "LCWaterBody.generated.h"

class USplineComponent;
class UDynamicMeshComponent;
class UDynamicMesh;
class UGlobalCoordinates;
struct FLCWaterShape;

USTRUCT()
struct LCWATER_API FLCWaterRing
{
	GENERATED_BODY()

	UPROPERTY()
	TArray<FVector> Points;
};

USTRUCT(BlueprintType)
struct LCWATER_API FLCWaterSettings
{
	GENERATED_BODY()

	/* The default comes from the Water plugin. When the material cannot be loaded, the engine default material is used. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Water")
	TSoftObjectPtr<UMaterialInterface> Material = TSoftObjectPtr<UMaterialInterface>(FSoftObjectPath(TEXT("/Water/Materials/WaterSurface/Water_Material_CustomMesh.Water_Material_CustomMesh")));

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Water")
	FCollisionProfileName CollisionProfile = FCollisionProfileName(UCollisionProfile::NoCollision_ProfileName);

	/* Height of the surface above the points of the outline, negative to lower it below its banks (in cm). Unused when the elevation is overridden. */
	UPROPERTY(AdvancedDisplay, EditAnywhere, BlueprintReadWrite, Category = "Water")
	double TerrainOffset = 30;

	/* Spacing of the surface vertices, for water that follows the terrain (in cm) */
	UPROPERTY(AdvancedDisplay, EditAnywhere, BlueprintReadWrite, Category = "Water", meta = (ClampMin = "100"))
	double TerrainEdgeLength = 2000;

	/* Water that follows the terrain takes the height of its lowest spline point up to this distance beyond the nearest one (in cm). 0: up to twice the distance of the nearest one. */
	UPROPERTY(AdvancedDisplay, EditAnywhere, BlueprintReadWrite, Category = "Water", meta = (ClampMin = "0"))
	double BankSmoothing = 0;

	/* Distance by which the surface extends under its banks, so that the terrain hides its edge (in cm) */
	UPROPERTY(AdvancedDisplay, EditAnywhere, BlueprintReadWrite, Category = "Water", meta = (ClampMin = "0"))
	double BankOverlap = 0;
};

UCLASS()
class LCWATER_API ALCWaterBody : public AActor
{
	GENERATED_BODY()

public:
	ALCWaterBody();
	virtual ~ALCWaterBody() override;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Water")
	TObjectPtr<USplineComponent> SplineComponent;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Water")
	TObjectPtr<UDynamicMeshComponent> DynamicMeshComponent;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Water")
	FLCWaterSettings Settings;

	/* Take the height of the lowest nearby spline points, which the importer places on the terrain (rivers, canals), instead of a level surface (lakes) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Water")
	bool bFollowTerrain = false;

	/* Width of the water when the spline is open (a river drawn as a line), in cm */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Water", meta = (ClampMin = "0"))
	double LineWidth = 300;

	UPROPERTY(meta = (InlineEditConditionToggle))
	bool bOverrideElevation = false;

	/* Elevation of a level surface above sea level, in cm (OSM `ele`). Otherwise the level is a low percentile of the spline point heights. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Water", meta = (EditCondition = "bOverrideElevation"))
	double Elevation = 0;

	/* Islands, in the local space of the actor */
	UPROPERTY()
	TArray<FLCWaterRing> Holes;

	/* Indices of the points (outline, then islands) whose height is not known yet: the surface is not built around them */
	UPROPERTY()
	TSet<int32> UnknownPoints;

	static ALCWaterBody* Spawn(UWorld* World, const UGlobalCoordinates* GlobalCoordinates, const FVector& Location);

	bool Prepare();
	bool BuildMesh();
	void Finish();
	void Abort();


private:
	UPROPERTY(Transient)
	TObjectPtr<UDynamicMesh> DetachedMesh;

	TUniquePtr<FLCWaterShape> Shape;

	TUniquePtr<FLCWaterShape> MakeShape() const;
};
