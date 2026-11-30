// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#pragma once

#include "LogSplineImporter.h"
#include "LCCommon/ActorSelection.h"
#include "SplineImporter/SplineCollection.h"
#include "Coordinates/LevelCoordinates.h"
#include "LCCommon/LCGenerator.h"
#include "ConcurrencyHelpers/Concurrency.h"

#include "Landscape.h"
#include "Components/SplineComponent.h" 

THIRD_PARTY_INCLUDES_START
#include "gdal.h"
#include "gdal_priv.h"
THIRD_PARTY_INCLUDES_END

#include "GDALImporter.generated.h"

#define LOCTEXT_NAMESPACE "FSplineImporterModule"

UENUM(BlueprintType)
enum class EVectorSource: uint8 {
	OSM_Roads,
	OSM_Rivers,
	OSM_Buildings,
	OSM_Forests,
	OSM_Beaches,
	OSM_Parks,
	OSM_SkiSlopes,
	OSM_Grass,
	OverpassShortQuery,
	OverpassQuery,
	LocalFile
};

UENUM(BlueprintType)
enum class EBoundingMethod: uint8 {
	BoundingActor,
	TileNumbers
};

UCLASS()
class SPLINEIMPORTER_API AGDALImporter : public AActor, public ILCGenerator
{
	GENERATED_BODY()

public:
	AGDALImporter();
	
	virtual bool ConfigureForTiles(int Zoom, int MinX, int MaxX, int MinY, int MaxY) override
	{
		bBoundingZoneGeodetic = bGeodeticTiles;
		BoundingMethod = EBoundingMethod::TileNumbers;
		BoundingZoneZoom = Zoom;
		BoundingZoneMinX = MinX;
		BoundingZoneMaxX = MaxX;
		BoundingZoneMinY = MinY;
		BoundingZoneMaxY = MaxY;
		return true;
	}

	UPROPERTY(VisibleAnywhere, Category = "GDALImporter", meta = (DisplayPriority = "-1000"))
	TObjectPtr<ULCPositionBasedGeneration> PositionBasedGeneration = nullptr;
	
	virtual TArray<UObject*> GetGeneratedObjects() const { return TArray<UObject*>(); };

	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "GDALImporter",
		meta = (DisplayPriority = "-10")
	)
	EVectorSource Source = EVectorSource::OSM_Roads;

	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "GDALImporter",
		meta = (EditCondition = "IsOverpass()", EditConditionHides, DisplayPriority = "-9")
	)
	/**
	 * Choose an Overpass API server from https://wiki.openstreetmap.org/wiki/Overpass_API#Public_Overpass_API_instances
	 * (while respecting their limitations)
	 */
	FString OverpassServer = "https://overpass-api.de/api/interpreter";

	UPROPERTY(AdvancedDisplay, EditAnywhere, BlueprintReadWrite, Category = "GDALImporter",
		meta = (EditCondition = "Source == EVectorSource::LocalFile", EditConditionHides, DisplayPriority = "-1")
	)
	FString LocalFile;

	UPROPERTY(AdvancedDisplay, EditAnywhere, BlueprintReadWrite, Category = "GDALImporter",
		meta = (EditCondition = "Source == EVectorSource::OverpassQuery", EditConditionHides, DisplayPriority = "-1")
	)
	FString OverpassQuery;

	UPROPERTY(AdvancedDisplay, EditAnywhere, BlueprintReadWrite, Category = "GDALImporter",
		meta = (EditCondition = "Source == EVectorSource::OverpassShortQuery", EditConditionHides, DisplayPriority = "-1")
	)
	FString OverpassShortQuery;

	UPROPERTY(AdvancedDisplay, VisibleAnywhere, BlueprintReadWrite, Category = "GDALImporter",
		meta = (EditCondition = "IsOverpassPreset()", EditConditionHides, DisplayPriority = "-1")
	)
	FString OverpassShortQueryPreset;
	
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "GDALImporter",
		meta = (EditCondition = "NeedsBoundingMethod()", EditConditionHides, DisplayPriority = "10")
	)
	EBoundingMethod BoundingMethod = EBoundingMethod::BoundingActor;

	/* Use a volume, a landscape, or another rectangular actor to specify the area on which you want to import vector data. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "GDALImporter",
		meta = (EditCondition = "NeedsBoundingMethod() && BoundingMethod == EBoundingMethod::BoundingActor", EditConditionHides, DisplayPriority = "11")
	)
	FActorSelection BoundingActorSelection;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "GDALImporter",
		meta = (EditCondition = "NeedsBoundingMethod() && BoundingMethod == EBoundingMethod::TileNumbers", EditConditionHides, DisplayPriority = "12")
	)
	int BoundingZoneZoom = 14;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "GDALImporter",
		meta = (EditCondition = "NeedsBoundingMethod() && BoundingMethod == EBoundingMethod::TileNumbers", EditConditionHides, DisplayPriority = "12")
	)
	int BoundingZoneMinX = 0;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "GDALImporter",
		meta = (EditCondition = "NeedsBoundingMethod() && BoundingMethod == EBoundingMethod::TileNumbers", EditConditionHides, DisplayPriority = "13")
	)
	int BoundingZoneMaxX = 0;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "GDALImporter",
		meta = (EditCondition = "NeedsBoundingMethod() && BoundingMethod == EBoundingMethod::TileNumbers", EditConditionHides, DisplayPriority = "14")
	)
	int BoundingZoneMinY = 0;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "GDALImporter",
		meta = (EditCondition = "NeedsBoundingMethod() && BoundingMethod == EBoundingMethod::TileNumbers", EditConditionHides, DisplayPriority = "15")
	)
	int BoundingZoneMaxY = 0;

	bool bBoundingZoneGeodetic = false;

	UPROPERTY(
		AdvancedDisplay, EditAnywhere, BlueprintReadWrite, Category = "GDALImporter",
		meta = (DisplayPriority = "4")
	)
	/* Folder used to spawn the actors. This setting is unused when generating from a combination. */
	FName SpawnedActorsPath;

	UFUNCTION(CallInEditor, Category = "GDALImporter")
	void Import() {
		GenerateFromGameThread(SpawnedActorsPath, true);
	}

	UFUNCTION(CallInEditor, Category = "GDALImporter")
	void Delete() { Execute_Cleanup(this, true); }
	
	UFUNCTION()
	bool IsOverpassPreset();
	
	UFUNCTION()
	bool IsOverpass(); 
	
	UFUNCTION()
	virtual bool NeedsBoundingMethod() { return Source == EVectorSource::OverpassShortQuery || IsOverpassPreset() || Source == EVectorSource::LocalFile; }

#if WITH_EDITOR
	virtual AActor* Duplicate(FName FromName, FName ToName) { return nullptr; };
#endif

protected:
	UPROPERTY(DuplicateTransient)
	TSet<FString> AlreadyHandledFeatures;

#if WITH_EDITOR
	void PostEditChangeProperty(struct FPropertyChangedEvent&);
#endif

	GDALDataset* LoadGDALDataset(bool bIsUserInitiated);
	GDALDataset* LoadGDALDatasetFromShortQuery(FString ShortQuery, bool bIsUserInitiated);
	bool GetBounds4326(double& South, double& West, double& North, double& East);
	/* Local files only: gets the WGS84 crop bounds {South, West, North, East}. Returns false (with a warning if the bounds are unavailable) when the file must be imported without cropping. */
	bool GetLocalFileCropBounds(double (&Bounds)[4]);

	virtual void SetOverpassShortQuery();

	// Shows an error and returns true if the dataset had features, but all were already handled
	bool ReportAllFeaturesHandled(bool bHadHandledFeatures);
};

#undef LOCTEXT_NAMESPACE
