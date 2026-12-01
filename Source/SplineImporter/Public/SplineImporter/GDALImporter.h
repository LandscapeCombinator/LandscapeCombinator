// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#pragma once

#include "LogSplineImporter.h"
#include "LCCommon/ActorSelection.h"
#include "SplineImporter/SplineCollection.h"
#include "Coordinates/LevelCoordinates.h"
#include "ImageDownloader/ImageDownloader.h"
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
	OSM_Farmland,
	OSM_Orchards,
	OSM_Vineyards,
	OSM_Meadows,
	OSM_Water,
	OSM_Wetlands,
	OverpassShortQuery,
	OverpassQuery,
	LocalFile,
	Meta_Trees UMETA(DisplayName = "Meta Canopy Height: Trees 1m"),
	WorldCover_Trees UMETA(DisplayName = "ESA WorldCover: Trees 10m"),
	WorldCover_Shrubland UMETA(DisplayName = "ESA WorldCover: Shrubland"),
	WorldCover_Grassland UMETA(DisplayName = "ESA WorldCover: Grassland"),
	WorldCover_Cropland UMETA(DisplayName = "ESA WorldCover: Cropland"),
	WorldCover_BuiltUp UMETA(DisplayName = "ESA WorldCover: Built-up"),
	WorldCover_Bare UMETA(DisplayName = "ESA WorldCover: Bare and Sparse Vegetation"),
	WorldCover_SnowIce UMETA(DisplayName = "ESA WorldCover: Snow and Ice"),
	WorldCover_Water UMETA(DisplayName = "ESA WorldCover: Permanent Water"),
	WorldCover_Wetlands UMETA(DisplayName = "ESA WorldCover: Wetlands and Mangroves"),
	WorldCover_MossLichen UMETA(DisplayName = "ESA WorldCover: Moss and Lichen"),
	Raster
};

UENUM(BlueprintType)
enum class ERasterMatch: uint8 {
	ValueRange,
	Color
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

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "GDALImporter",
		meta = (EditCondition = "Source == EVectorSource::Meta_Trees", EditConditionHides, DisplayPriority = "20", ClampMin = "0")
	)
	double MinTreeHeight = 3;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "GDALImporter",
		meta = (EditCondition = "Source == EVectorSource::Raster", EditConditionHides, DisplayPriority = "20")
	)
	ERasterMatch RasterMatch = ERasterMatch::ValueRange;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "GDALImporter",
		meta = (EditCondition = "Source == EVectorSource::Raster && RasterMatch == ERasterMatch::ValueRange", EditConditionHides, DisplayPriority = "21")
	)
	double MinValue = 0;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "GDALImporter",
		meta = (EditCondition = "Source == EVectorSource::Raster && RasterMatch == ERasterMatch::ValueRange", EditConditionHides, DisplayPriority = "22")
	)
	double MaxValue = 0;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "GDALImporter",
		meta = (EditCondition = "Source == EVectorSource::Raster && RasterMatch == ERasterMatch::Color", EditConditionHides, DisplayPriority = "21")
	)
	FColor Color = FColor(19, 36, 33);

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "GDALImporter",
		meta = (EditCondition = "Source == EVectorSource::Raster && RasterMatch == ERasterMatch::Color", EditConditionHides, DisplayPriority = "22", ClampMin = "0", ClampMax = "255")
	)
	int ColorTolerance = 18;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "GDALImporter",
		meta = (EditCondition = "IsRaster()", EditConditionHides, DisplayPriority = "23", ClampMin = "0")
	)
	double MinAreaM2 = 50;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "GDALImporter",
		meta = (EditCondition = "IsRaster()", EditConditionHides, DisplayPriority = "24", ClampMin = "0")
	)
	double SimplifyPixels = 1;

	UPROPERTY(VisibleAnywhere, Category = "GDALImporter",
		meta = (EditCondition = "Source == EVectorSource::Raster", EditConditionHides, DisplayPriority = "30")
	)
	TObjectPtr<UImageDownloader> ImageDownloader = nullptr;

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
	bool IsRaster();
	
	UFUNCTION()
	virtual bool NeedsBoundingMethod() { return Source == EVectorSource::OverpassShortQuery || IsOverpassPreset() || Source == EVectorSource::LocalFile || IsRaster(); }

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
	GDALDataset* LoadGDALDatasetFromRaster(bool bIsUserInitiated);
	bool GetWorldCoverRange(double& MinClass, double& MaxClass);
	bool DownloadWorldCoverTiles(const double (&Bounds)[4], TArray<FString>& OutFiles);
	bool DownloadRasterImages(const double (&Bounds)[4], bool bIsUserInitiated, TArray<FString>& OutFiles, FString& OutCRS);
	bool GetBounds4326(double& South, double& West, double& North, double& East);
	/* Local files only: gets the WGS84 crop bounds {South, West, North, East}. Returns false (with a warning if the bounds are unavailable) when the file must be imported without cropping. */
	bool GetLocalFileCropBounds(double (&Bounds)[4]);

	virtual void SetOverpassShortQuery();

	// Shows an error and returns true if the dataset had features, but all were already handled
	bool ReportAllFeaturesHandled(bool bHadHandledFeatures);
};

#undef LOCTEXT_NAMESPACE
