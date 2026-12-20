// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#pragma once

#include "LogSplineImporter.h"
#include "SplineImporter/GDALImporter.h"
#include "SplineImporter/SplineCollection.h"
#include "Coordinates/LevelCoordinates.h"

#include "Landscape.h"
#include "Components/SplineComponent.h" 

THIRD_PARTY_INCLUDES_START
#include "gdal.h"
#include "gdal_priv.h"
THIRD_PARTY_INCLUDES_END

#include "SplineImporter.generated.h"

struct FLCSurfaceFilter;

#define LOCTEXT_NAMESPACE "FSplineImporterModule"

UENUM(BlueprintType)
enum class ESplineOwnerKind : uint8
{
	SingleSplineCollection,
	ManySplineCollections,
	CustomActor
};

UENUM(BlueprintType)
enum class ESplineDirection : uint8
{
	Any,
	Clockwise,
	CounterClockwise
};

USTRUCT()
struct FSplineOwnerFeatures
{
	GENERATED_BODY()

	UPROPERTY()
	TSet<FString> Ids;
};

UCLASS()
class SPLINEIMPORTER_API ASplineImporter : public AGDALImporter
{
	GENERATED_BODY()

public:
	ASplineImporter() : AGDALImporter() {};

	virtual bool NeedsBoundingMethod() override { return Super::NeedsBoundingMethod() && !(Source == EVectorSource::LocalFile && bSkipCoordinateConversion); }

	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "GDALImporter",
		meta = (DisplayPriority = "-100")
	)
	bool bDebugLineTraces = false;

	UPROPERTY(AdvancedDisplay, EditAnywhere, BlueprintReadWrite, Category = "GDALImporter",
		meta = (EditCondition = "Source == EVectorSource::LocalFile", EditConditionHides, DisplayPriority = "0")
	)
	bool bSkipCoordinateConversion = false;

	UPROPERTY(AdvancedDisplay, EditAnywhere, BlueprintReadWrite, Category = "GDALImporter",
		meta = (EditCondition = "Source == EVectorSource::LocalFile && bSkipCoordinateConversion", EditConditionHides, DisplayPriority = "0")
	)
	double ScaleX = 1;

	UPROPERTY(AdvancedDisplay, EditAnywhere, BlueprintReadWrite, Category = "GDALImporter",
		meta = (EditCondition = "Source == EVectorSource::LocalFile && bSkipCoordinateConversion", EditConditionHides, DisplayPriority = "1")
	)
	double ScaleY = 1;

	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "GDALImporter",
		meta = (DisplayPriority = "1000")
	)
	bool bDeleteOldSplinesWhenCreatingSplines = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "GDALImporter",
		meta = (DisplayPriority = "1001")
	)
	FActorSelection ActorsOrLandscapesToPlaceSplinesSelection;
	
	/* Tag to apply to the Spline Owners which are created. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "GDALImporter",
		meta = (DisplayPriority = "1005")
	)
	FName SplinesTag;

	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "GDALImporter",
		meta = (EditCondition = "!bUseLandscapeSplines", EditConditionHides, DisplayPriority = "2000")
	)
	// When true, will resample the imported splines at a given internal
	bool bResamplePointsAtDistance = false;

	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "GDALImporter",
		meta = (EditCondition = "!bUseLandscapeSplines && bResamplePointsAtDistance", EditConditionHides, DisplayPriority = "2001")
	)
	// in cm
	double ResampleDistance = 1500;

	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "GDALImporter",
		meta = (EditCondition = "!bUseLandscapeSplines && bResamplePointsAtDistance", EditConditionHides, DisplayPriority = "2002")
	)
	// Sample points spaced exactly by the resample distance. If this is false, then the distance can be less, depending on the lengths of the splines.
	bool bExactDistance = false;

	UPROPERTY(AdvancedDisplay, EditAnywhere, BlueprintReadWrite, Category = "GDALImporter",
		meta = (DisplayPriority = "1002")
	)
	/* Check this only if `ActorToPlaceSplines` is a landscape and if you want to use landscape splines instead of normal spline components.
	 * For roads, it is recommended you use landscape splines (checked).
	 * For buildings, it is recommended you use normal spline components (unchecked). */
	bool bUseLandscapeSplines = false;

	/* Increasing this value (before generating splines) makes your landscape splines less curvy. This does not apply to regular splines. */
	UPROPERTY(AdvancedDisplay, EditAnywhere, BlueprintReadWrite, Category = "GDALImporter",
		meta = (EditCondition = "bUseLandscapeSplines", EditConditionHides, DisplayPriority = "1004")
	)
	double LandscapeSplinesStraightness = 1;
	
	UPROPERTY(AdvancedDisplay, EditAnywhere, BlueprintReadWrite, Category = "GDALImporter",
		meta = (EditCondition = "!bUseLandscapeSplines", EditConditionHides, DisplayPriority = "1005")
	)
	/* Whether to put the created spline components in a single Spline Collection actor, or use one Spline Collection per actor, or use a custom actor. */
	ESplineOwnerKind SplineOwnerKind = ESplineOwnerKind::SingleSplineCollection;

	/* Tag to apply to the Spline Components which are created. */
	UPROPERTY(AdvancedDisplay, EditAnywhere, BlueprintReadWrite, Category = "GDALImporter",
		meta = (EditCondition = "!bUseLandscapeSplines", EditConditionHides, DisplayPriority = "1006")
	)
	FName SplineComponentsTag;
	
	/* Spawn an actor of this type for each imported spline, and copy the imported spline points to the spawned actor's spline component. */
	UPROPERTY(AdvancedDisplay, EditAnywhere, BlueprintReadWrite, Category = "GDALImporter",
		meta = (EditCondition = "!bUseLandscapeSplines && SplineOwnerKind == ESplineOwnerKind::CustomActor", EditConditionHides, DisplayPriority = "1010")
	)
	TSubclassOf<AActor> ActorToSpawn;

	/* Splines that are closed loops can be forced to be Clockwise or CounterClockwise (when seen from top). */
	UPROPERTY(AdvancedDisplay, EditAnywhere, BlueprintReadWrite, Category = "GDALImporter",
		meta = (EditCondition = "!bUseLandscapeSplines", EditConditionHides, DisplayPriority = "1200")
	)
	ESplineDirection SplineDirection = ESplineDirection::Any;

	/* An offset which is added to all spline points that are generated. */
	UPROPERTY(AdvancedDisplay, EditAnywhere, BlueprintReadWrite, Category = "GDALImporter",
		meta = (DisplayPriority = "1300")
	)
	FVector SplinePointsOffset;

	/* An offset which is added to all spline points that are generated. */
	UPROPERTY(AdvancedDisplay, EditAnywhere, BlueprintReadWrite, Category = "GDALImporter",
		meta = (DisplayPriority = "1301")
	)
	bool bSkip2DColinearVertices = false;

	/* When true, point geometries will be added as single-point lists. */
	UPROPERTY(AdvancedDisplay, EditAnywhere, BlueprintReadWrite, Category = "GDALImporter",
		meta = (DisplayPriority = "1303")
	)
	bool bAddSinglePoints = false;

	/* Import only the outer ring of each polygon. Otherwise inner rings (holes) are also imported, tagged with their ring and polygon. */
	UPROPERTY(AdvancedDisplay, EditAnywhere, BlueprintReadWrite, Category = "GDALImporter",
		meta = (DisplayPriority = "1304")
	)
	bool bExteriorRingsOnly = true;

	UPROPERTY(AdvancedDisplay, EditAnywhere, BlueprintReadWrite, Category = "GDALImporter",
		meta = (EditCondition = "Source != EVectorSource::OSM_Buildings", EditConditionHides, DisplayPriority = "1305")
	)
	bool bPolygonsOnly = false;

	UPROPERTY(AdvancedDisplay, EditAnywhere, BlueprintReadWrite, Category = "GDALImporter",
		meta = (EditCondition = "!bUseLandscapeSplines && Source != EVectorSource::OSM_Buildings", EditConditionHides, DisplayPriority = "1306")
	)
	bool bLinearSplines = false;

	/* The angle in ° under which two vectors are considered colinear, so that we can skip a vertex. */
	UPROPERTY(AdvancedDisplay, EditAnywhere, BlueprintReadWrite, Category = "GDALImporter",
		meta = (EditCondition = "bSkip2DColinearVertices", EditConditionHides, DisplayPriority = "1302")
	)
	double ColinearityAngleThreshold = 1;

	bool OnGenerate(FName SpawnedActorsPathOverride, bool bIsUserInitiated) override;

	virtual FLCGenerationJob PrepareGeneration(FName SpawnedActorsPathOverride, bool bIsUserInitiated) override;

	virtual void OnObjectsEvicted(const ILCGenerator* Generator, const TSet<UObject*>& Objects) override;

	UFUNCTION(BlueprintNativeEvent, Category = "GDALImporter")
	void OnSplineCreated(AActor* SplineOwner, USplineComponent* SplineComponent);
	
	UPROPERTY(
		EditAnywhere, DuplicateTransient, Category = "GDALImporter",
		meta = (EditCondition = "false", EditConditionHides)
	)
	TArray<TSoftObjectPtr<AActor>> SplineOwners;

	virtual TArray<UObject*> GetGeneratedObjects() const {
		TArray<UObject*> GeneratedObjects;
		for (const TSoftObjectPtr<AActor>& SplineOwner : SplineOwners)
		{
			if (SplineOwner.IsValid())
			{
				GeneratedObjects.Add(SplineOwner.Get());
			}
		}
		return GeneratedObjects;
	}

	virtual bool Cleanup_Implementation(bool bSkipPrompt) override;

protected:
	UPROPERTY(DuplicateTransient)
	TMap<TSoftObjectPtr<AActor>, FSplineOwnerFeatures> SplineOwnerFeatures;

	TArray<TSoftObjectPtr<UObject>> ReusedSplineOwners;

	bool GetUECoordinates(
		double Longitude, double Latitude,
		OGRCoordinateTransformation *OGRTransform, UGlobalCoordinates *GlobalCoordinates,
		double &OutX, double &OutY
	);

	bool GenerateRegularSplines(
		bool bIsUserInitiated,
		FName SpawnedActorsPathOverride,
		const FLCSurfaceFilter& SurfaceFilter,
		OGRCoordinateTransformation *OGRTransform,
		UGlobalCoordinates *GlobalCoordinates,
		TArray<FPointList> &PointLists
	);

	bool AddRegularSpline(
		AActor* SplineOwner,
		const FLCSurfaceFilter& SurfaceFilter,
		OGRCoordinateTransformation *OGRTransform,
		UGlobalCoordinates *GlobalCoordinates,
		FPointList &PointList
	);

#if WITH_EDITOR
	bool GenerateLandscapeSplines(
		bool bIsUserInitiated,
		ALandscape* Landscape,
		const FLCSurfaceFilter& SurfaceFilter,
		OGRCoordinateTransformation* OGRTransform,
		UGlobalCoordinates* GlobalCoordinates,
		TArray<FPointList>& PointLists
	);

	void AddLandscapeSplinesPoints(
		const FLCSurfaceFilter& SurfaceFilter,
		OGRCoordinateTransformation* OGRTransform,
		UGlobalCoordinates* GlobalCoordinates,
		ULandscapeSplinesComponent* LandscapeSplinesComponent,
		FPointList& PointList,
		TMap<FVector2D, ULandscapeSplineControlPoint*>& Points
	);

	void AddLandscapeSplines(
		ULandscapeSplinesComponent* LandscapeSplinesComponent,
		FPointList& PointList,
		TMap<FVector2D, ULandscapeSplineControlPoint*>& Points
	);

	virtual AActor* Duplicate(FName FromName, FName ToName) override;
#endif

};

#undef LOCTEXT_NAMESPACE