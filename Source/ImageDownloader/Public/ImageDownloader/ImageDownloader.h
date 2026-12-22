// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#pragma once

#include "ImageDownloader/OGCProvider.h"
#include "ImageDownloader/HMFetcher.h"
#include "ImageDownloader/Transformers/HMPercentResolution.h"
#include "ImageDownloader/ParametersSelection.h"
#include "ConsoleHelpers/ExternalTool.h"
#include "Coordinates/LevelCoordinates.h"
#include "LCCommon/ActorSelection.h"

#include "CoreMinimal.h"
#include "Templates/Function.h"
#include "GenericPlatform/GenericPlatformMisc.h" 
#include "Delegates/Delegate.h"
#include "Landscape.h"

#include "ImageDownloader.generated.h"

#define LOCTEXT_NAMESPACE "FImageDownloaderModule"

UENUM(BlueprintType)
enum class EImageSourceKind : uint8
{
	Select_A_Source,

	IGN,
	USGS_3DEPElevation,
	USGS_Topo,
	USGS_Imagery,
	EOX_Satellite UMETA(DisplayName = "EOX Satellite (Sentinel-2 / Blue Marble)"),
	SHOM,
	Australia_LiDAR5m UMETA(DisplayName = "Australia LiDAR 5m"),
	Uruguay_Imagery UMETA(DisplayName = "Uruguay Imagery 32cm (IDEuy)"),
	GenericWMS,
	GenericWCS UMETA(DisplayName = "Generic WCS"),
	GenericArcGIS UMETA(DisplayName = "Generic ArcGIS Image Service"),
	
	MapTiler_Heightmaps UMETA(DisplayName = "MapTiler Heightmaps"),
	MapTiler_Satellite UMETA(DisplayName = "MapTiler Satellite"),
	Mapbox_Heightmaps UMETA(DisplayName = "Mapbox Heightmaps"),
	Mapbox_Satellite UMETA(DisplayName = "Mapbox Satellite"),
	NextZen_Heightmaps UMETA(DisplayName = "NextZen Heightmaps"),
	AWS_TerrainTiles UMETA(DisplayName = "AWS Terrain Tiles"),
	Meta_CanopyHeight UMETA(DisplayName = "Meta Canopy Height 1m v2"),
	GenericXYZ,

	Napoli,

	Viewfinder15,
	Viewfinder3,
	Viewfinder1,

	SwissALTI_3D,
	USGS_OneThird,
	Litto3D_Guadeloupe,
	Netherlands_AHN4 UMETA(DisplayName = "Netherlands AHN4 DTM 0.5m (WCS)"),
	Spain_MDT5 UMETA(DisplayName = "Spain MDT 5m (IGN, WCS)"),

	LocalFile,
	LocalFolder,
	URL,

	// non-Earth bodies
	Mars_Elevation UMETA(DisplayName = "Mars Elevation (USGS MOLA)"),
	Mars_Imagery UMETA(DisplayName = "Mars Imagery (USGS)"),
	Mercury_Elevation UMETA(DisplayName = "Mercury Elevation (USGS MESSENGER)"),
	Mercury_Imagery UMETA(DisplayName = "Mercury Imagery (USGS)"),
	Venus_Imagery UMETA(DisplayName = "Venus Imagery (USGS Magellan)"),
	Io_Imagery UMETA(DisplayName = "Io Imagery (USGS)"),
	Europa_Imagery UMETA(DisplayName = "Europa Imagery (USGS)"),
	Ganymede_Imagery UMETA(DisplayName = "Ganymede Imagery (USGS)"),
	Callisto_Imagery UMETA(DisplayName = "Callisto Imagery (USGS)"),
	Titan_Imagery UMETA(DisplayName = "Titan Imagery (USGS)"),
	Enceladus_Imagery UMETA(DisplayName = "Enceladus Imagery (USGS)"),
	Pluto_Imagery UMETA(DisplayName = "Pluto Imagery (USGS)"),
	Charon_Imagery UMETA(DisplayName = "Charon Imagery (USGS)"),
	Ceres_Imagery UMETA(DisplayName = "Ceres Imagery (USGS)"),
	Vesta_Imagery UMETA(DisplayName = "Vesta Imagery (USGS)"),
	Triton_Imagery UMETA(DisplayName = "Triton Imagery (USGS)"),
	Moon_Elevation UMETA(DisplayName = "Moon Elevation (USGS LOLA)"),
	Moon_Imagery UMETA(DisplayName = "Moon Imagery (USGS)"),
};

UENUM(BlueprintType)
enum class EImageCoverage : uint8
{
	None,
	Country,
	OverpassShortQuery,
	LocalFile
};

DECLARE_MULTICAST_DELEGATE_OneParam(FLCOnSourceLoaded, bool);

UCLASS()
class IMAGEDOWNLOADER_API UImageDownloader : public UActorComponent
{
	GENERATED_BODY()

public:
	UImageDownloader();

	static constexpr int MetaCanopyHeightZoom = 10;

	bool ConfigureForTiles(int Zoom, int MinX, int MaxX, int MinY, int MaxY, int PaddingPx = 0, bool bGeodetic = false);
	bool IsTileOutsideCoverage();
	bool bTileOutsideCoverage = false;
	bool bCropToGeodeticTile = false;
	FString TileSuffix;

	/**********************
	 *  Heightmap Source  *
	 **********************/
	
	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Source",
		meta = (DisplayPriority = "-20")
	)
	/* Please select the source from which to download the images. */
	EImageSourceKind ImageSourceKind;
	
	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "Source",
		meta = (DisplayPriority = "-18")
	)
	/* Merge all downloaded images into a single image */
	bool bMergeImages = false;
	
	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Source",
		meta = (
			EditCondition = "AllowsParametersSelection() && ((ImageSourceKind != EImageSourceKind::LocalFile && ImageSourceKind != EImageSourceKind::LocalFolder) || (bCropCoordinates && bCropFollowingParametersSelection))",
			EditConditionHides, DisplayPriority = "-15"
		)
	)
	FParametersSelection ParametersSelection;

	/*******
	 * XYZ *
	 *******/
	
	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Source",
		meta = (EditCondition = "IsMapTiler() && !HasMapTilerToken()", EditConditionHides, DisplayPriority = "1", DisplayName = "MapTiler Token")
	)
	/* The MapTiler token can be set in the Editor Preferences, in Plugins -> Landscape Combinator. */
	FString MapTiler_Token;
	
	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Source",
		meta = (EditCondition = "IsMapbox() && !HasMapboxToken()", EditConditionHides, DisplayPriority = "1")
	)
	/* The Mapbox token can be set in the Editor Preferences, in Plugins -> Landscape Combinator. */
	FString Mapbox_Token;
	
	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Source",
		meta = (EditCondition = "IsNextZen() && !HasNextZenToken()", EditConditionHides, DisplayPriority = "1", DisplayName = "NextZen Token")
	)
	/* The NextZen token can be set in the Editor Preferences, in Plugins -> Landscape Combinator. */
	FString NextZen_Token;
	
	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "Source",
		meta = (EditCondition = "IsMapbox()", EditConditionHides, DisplayPriority = "2")
	)
	/* Add @2x to the Mapbox query URL, tiles become 512x512 pixels instead of 256x256 pixels. This counts for more API requests than usual. */
	bool Mapbox_2x = false;

	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Source",
		meta = (EditCondition = "ImageSourceKind == EImageSourceKind::GenericXYZ", EditConditionHides, DisplayPriority = "3")
	)
	FString XYZ_URL;

	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Source",
		meta = (EditCondition = "ImageSourceKind == EImageSourceKind::GenericXYZ", EditConditionHides, DisplayPriority = "4")
	)
	/* Simple name for the downloaded files. */
	FString XYZ_Name;

	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Source",
		meta = (EditCondition = "ImageSourceKind == EImageSourceKind::GenericXYZ", EditConditionHides, DisplayPriority = "5")
	)
	/* File format of the downloaded files (e.g. tif or png or xyz or xyz.gz). If the format contains a dot,
	   the tile will first be uncompressed using 7-Zip. */
	FString XYZ_Format;

	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Source",
		meta = (EditCondition = "IsXYZ() && ImageSourceKind != EImageSourceKind::Meta_CanopyHeight", EditConditionHides, DisplayPriority = "7")
	)
	int XYZ_Zoom = 10;

	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Source",
		meta = (EditCondition = "IsXYZ() && ManualParametersSelection()", EditConditionHides, DisplayPriority = "10")
	)
	int XYZ_MinX;

	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Source",
		meta = (EditCondition = "IsXYZ() && ManualParametersSelection()", EditConditionHides, DisplayPriority = "11")
	)
	int XYZ_MaxX;

	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Source",
		meta = (EditCondition = "IsXYZ() && ManualParametersSelection()", EditConditionHides, DisplayPriority = "12")
	)
	int XYZ_MinY;

	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Source",
		meta = (EditCondition = "IsXYZ() && ManualParametersSelection()", EditConditionHides, DisplayPriority = "13")
	)
	int XYZ_MaxY;

	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "Source",
		meta = (EditCondition = "ImageSourceKind == EImageSourceKind::GenericXYZ", EditConditionHides, DisplayPriority = "20")
	)
	/* For XYZ or Slippy Tiles, MaxY is usually South, so you can leave this unchecked. */
	bool bMaxY_IsNorth = false;

	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "Source",
		meta = (EditCondition = "ImageSourceKind == EImageSourceKind::GenericXYZ", EditConditionHides, DisplayPriority = "21")
	)
	/* Add georeference to downloaded files using the Slippy Tile / XYZ convention. */
	bool bGeoreferenceSlippyTiles = true;

	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "Source",
		meta = (EditCondition = "ImageSourceKind == EImageSourceKind::GenericXYZ && !bGeoreferenceSlippyTiles", EditConditionHides, DisplayPriority = "22")
	)
	/* The coordinate system used by the downloaded files. */
	FString XYZ_CRS = "";

	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "Source",
		meta = (EditCondition = "IsXYZ()", EditConditionHides, DisplayPriority = "23")
	)
	/* Ignore errors when the XYZ provider has missing tiles */
	bool bAllowInvalidTiles = true;

	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "Source",
		meta = (EditCondition = "IsXYZ()", EditConditionHides, DisplayPriority = "100")
	)
	bool bEnableXYZParallelDownload = false;




	/***********************
	 *  Generic WMS / WCS  *
	 ***********************/
	
	UPROPERTY()
	FOGCProvider OGC_Provider;

	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Source",
		meta = (EditCondition = "IsGenericOGC()", EditConditionHides, DisplayPriority = "-10")
	)
	FString CapabilitiesURL = "";

	UPROPERTY(AdvancedDisplay,
		EditAnywhere, Category = "Source",
		meta = (EditCondition = "ImageSourceKind == EImageSourceKind::GenericWMS", EditConditionHides, DisplayPriority = "3")
	)
	bool OGC_X_IsLong = true;

	UPROPERTY(
		EditAnywhere, Category = "Source",
		meta = (
			EditCondition = "IsOGC() && HasMultipleLayers()",
			EditConditionHides, GetOptions=GetTitles, DisplayPriority = "4"
		)
	)
	FString OGC_Title;

	UFUNCTION()
	TArray<FString> GetTitles();
	
	UPROPERTY(AdvancedDisplay,
		VisibleAnywhere, Category = "Source",
		meta = (
			EditCondition = "IsOGC() && HasMultipleLayers()",
			EditConditionHides, DisplayPriority = "5"
		)
	)
	FString OGC_Name = "";

	UPROPERTY(AdvancedDisplay,
		VisibleAnywhere, BlueprintReadWrite, Category = "Source",
		meta = (
			EditCondition = "IsOGC() && HasMultipleLayers()",
			EditConditionHides, DisplayPriority = "6"
		)
	)
	FString OGC_Abstract;

	UPROPERTY(
		VisibleAnywhere, Category = "Source",
		meta = (
			EditCondition = "IsOGC()",
			EditConditionHides, DisplayPriority = "7"
		)
	)
	FString OGC_Help = "";

	UPROPERTY(AdvancedDisplay,
		EditAnywhere, Category = "Source",
		meta = (
			EditCondition = "IsOGC()",
			EditConditionHides, DisplayPriority = "8"
		)
	)
	// This should not (almost never) be modified manually, as the server may not support it
	// the given CRS. There are rare cases where the parsed CRS is not correct, and in that
	// case the CRS can be edited to the correct value (as found in the capabilities of the server).
	FString OGC_CRS = "";

	UPROPERTY(AdvancedDisplay,
		VisibleAnywhere, Category = "Source",
		meta = (
			EditCondition = "IsOGC()",
			EditConditionHides, DisplayPriority = "9"
		)
	)
	FString OGC_SearchCRS = "";

	UPROPERTY(AdvancedDisplay,
		VisibleAnywhere, Category = "Source",
		meta = (
			EditCondition = "IsOGC() && ManualParametersSelection()",
			EditConditionHides, DisplayPriority = "12"
		)
	)
	double OGC_MinAllowedLong;

	UPROPERTY(AdvancedDisplay,
		VisibleAnywhere, Category = "Source",
		meta = (
			EditCondition = "IsOGC() && ManualParametersSelection()",
			EditConditionHides, DisplayPriority = "13"
		)
	)
	double OGC_MaxAllowedLong;

	UPROPERTY(AdvancedDisplay,
		VisibleAnywhere, Category = "Source",
		meta = (
			EditCondition = "IsOGC() && ManualParametersSelection()",
			EditConditionHides, DisplayPriority = "14"
		)
	)
	double OGC_MinAllowedLat;

	UPROPERTY(AdvancedDisplay,
		VisibleAnywhere, Category = "Source",
		meta = (
			EditCondition = "IsOGC() && ManualParametersSelection()",
			EditConditionHides, DisplayPriority = "15"
		)
	)
	double OGC_MaxAllowedLat;
	
	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Source",
		meta = (
			EditCondition = "IsOGC() && ManualParametersSelection()",
			EditConditionHides, DisplayPriority = "20"
		)
	)
	/* Enter the minimum longitude of the bounding box (left coordinate). Greater or equal than OGC_MinAllowedLong. */
	double OGC_MinLong;
	
	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Source",
		meta = (
			EditCondition = "IsOGC() && ManualParametersSelection()",
			EditConditionHides, DisplayPriority = "21"
		)
	)
	/* Enter the maximum longitude of the bounding box (right coordinate). Smaller or equal than OGC_MaxAllowedLong. */
	double OGC_MaxLong;
	
	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Source",
		meta = (
			EditCondition = "IsOGC() && ManualParametersSelection()",
			EditConditionHides, DisplayPriority = "22"
		)
	)
	/* Enter the minimum latitude of the bounding box (bottom coordinate). Greater or equal than OGC_MinAllowedLat. */
	double OGC_MinLat;
	
	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Source",
		meta = (
			EditCondition = "IsOGC() && ManualParametersSelection()",
			EditConditionHides, DisplayPriority = "23"
		)
	)
	/* Enter the maximum latitude of the bounding box (top coordinate). Smaller or equal than OGC_MaxAllowedLat. */
	double OGC_MaxLat;
	
	UPROPERTY(AdvancedDisplay,
		VisibleAnywhere, BlueprintReadWrite, Category = "Source",
		meta = (
			EditCondition = "IsOGC()",
			EditConditionHides, DisplayPriority = "30"
		)
	)
	/* Maximum allowed width from the provider (WMS only). */
	int OGC_MaxWidth = 0;

	UPROPERTY(AdvancedDisplay,
		VisibleAnywhere, BlueprintReadWrite, Category = "Source",
		meta = (
			EditCondition = "IsOGC()",
			EditConditionHides, DisplayPriority = "31"
		)
	)
	/* Maximum allowed width from the provider (WMS only). */
	int OGC_MaxHeight = 0;
	
	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Source",
		meta = (
			EditCondition = "CanAutoSetResolution()",
			EditConditionHides, DisplayPriority = "32"
		)
	)
	/* Use the best resolution when downloading images from a WMS or WCS */
	bool bAutoSetResolution = false;

	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "Source",
		meta = (
			EditCondition = "IsOGC()",
			EditConditionHides, DisplayPriority = "33", DisplayName = "Single Tile"
		)
	)
	/**
	 * If true, a single tile with the required dimensions will be downloaded. If false, multiple
	 * tiles may be downloaded, each tile having maximum dimensions OGC_MaxTileWidth x OGC_MaxTileHeight.
	 * The number of tiles is determined by the user-given resolution.
	 */
	bool bOGCSingleTile = true;

	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "Source",
		meta = (
			EditCondition = "IsOGC()",
			EditConditionHides, DisplayPriority = "34"
		)
	)
	/* WMS only: ask for transparent pixels where the layer has no data (adds TRANSPARENT=TRUE to the GetMap request). */
	bool bOGCTransparent = false;

	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "Source",
		meta = (
			EditCondition = "IsOGC()",
			EditConditionHides, DisplayPriority = "40"
		)
	)
	/* Enter desired width for the downloaded heightmap tiles from the WMS or WCS. Smaller or equal than OGC_MaxWidth. */
	int OGC_MaxTileWidth = 1000;

	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "Source",
		meta = (
			EditCondition = "IsOGC()",
			EditConditionHides, DisplayPriority = "41"
		)
	)
	/* Enter desired height for the downloaded heightmap tiles from the WMS or WCS. Smaller or equal than OGC_MaxHeight. */
	int OGC_MaxTileHeight = 1000;

	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Source",
		meta = (
			EditCondition = "IsOGC() && bOGCSingleTile && (!CanAutoSetResolution() || !bAutoSetResolution)",
			EditConditionHides, DisplayPriority = "50"
		)
	)
	/* Download at the highest resolution allowed by the maximum tile size. */
	bool bOGC_MaxResolution = true;

	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Source",
		meta = (
			EditCondition = "IsOGC() && (!CanAutoSetResolution() || !bAutoSetResolution) && (!bOGCSingleTile || !bOGC_MaxResolution)",
			EditConditionHides, DisplayPriority = "51"
		)
	)
	/* Enter the number of pixels per units (the higher the number, the higher the resolution). */
	double OGC_ResolutionPixelsPerUnit = 1;

	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "Source",
		meta = (EditCondition = "IsOGC()", EditConditionHides, DisplayPriority = "100")
	)
	bool bEnableOGCParallelDownload = false;


	/**********
	 * Napoli *
	 **********/

	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Source",
		meta = (
			EditCondition = "ImageSourceKind == EImageSourceKind::Napoli && ManualParametersSelection()",
			EditConditionHides, DisplayPriority = "20"
		)
	)
	/* Enter the minimum longitude of the bounding box (left coordinate) using EPSG:32633. */
	double Napoli_MinLong;
	
	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Source",
		meta = (
			EditCondition = "ImageSourceKind == EImageSourceKind::Napoli && ManualParametersSelection()",
			EditConditionHides, DisplayPriority = "21"
		)
	)
	/* Enter the maximum longitude of the bounding box (right coordinate) using EPSG:32633. */
	double Napoli_MaxLong;
	
	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Source",
		meta = (
			EditCondition = "ImageSourceKind == EImageSourceKind::Napoli && ManualParametersSelection()",
			EditConditionHides, DisplayPriority = "22"
		)
	)
	/* Enter the minimum latitude of the bounding box (bottom coordinate) using EPSG:32633. */
	double Napoli_MinLat;
	
	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Source",
		meta = (
			EditCondition = "ImageSourceKind == EImageSourceKind::Napoli && ManualParametersSelection()",
			EditConditionHides, DisplayPriority = "23"
		)
	)
	/* Enter the maximum latitude of the bounding box (top coordinate) using EPSG:32633. */
	double Napoli_MaxLat;


	/**************************
	 *  Viewfinder Panoramas  *
	 **************************/
		
	UPROPERTY(
		VisibleAnywhere, Category = "Source",
		meta = (EditCondition = "ImageSourceKind == EImageSourceKind::Viewfinder15", EditConditionHides, DisplayPriority = "3")
	)
	FString Viewfinder15_Help = "Enter the comma-separated list of rectangles (e.g. 15-A, 15-B, 15-G, 15-H) from http://viewfinderpanoramas.org/Coverage%20map%20viewfinderpanoramas_org15.htm";
		
	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Source",
		meta = (EditCondition =
			"ImageSourceKind == EImageSourceKind::Viewfinder15 || ImageSourceKind == EImageSourceKind::Viewfinder3 || ImageSourceKind == EImageSourceKind::Viewfinder1",
			EditConditionHides, DisplayPriority = "4"
		)
	)
	FString Viewfinder_TilesString;

	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "Source",
		meta = (EditCondition =
			"ImageSourceKind == EImageSourceKind::Viewfinder3 || ImageSourceKind == EImageSourceKind::Viewfinder1",
			EditConditionHides, DisplayPriority = "5")
	)
	/* The tiles of Viewfinder Panoramas 1" and 3" contain subtiles, use this option if you want to filter them. */
	bool bFilterDegrees = false;

	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "Source",
		meta = (EditCondition =
			"bFilterDegrees && (ImageSourceKind == EImageSourceKind::Viewfinder3 || ImageSourceKind == EImageSourceKind::Viewfinder1)",
			EditConditionHides, DisplayPriority = "6")
	)
	int FilterMinLong = 0;

	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "Source",
		meta = (EditCondition =
			"bFilterDegrees && (ImageSourceKind == EImageSourceKind::Viewfinder3 || ImageSourceKind == EImageSourceKind::Viewfinder1)",
			EditConditionHides, DisplayPriority = "7")
	)
	int FilterMaxLong = 0;

	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "Source",
		meta = (EditCondition =
			"bFilterDegrees && (ImageSourceKind == EImageSourceKind::Viewfinder3 || ImageSourceKind == EImageSourceKind::Viewfinder1)",
			EditConditionHides, DisplayPriority = "8")
	)
	int FilterMinLat = 0;

	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "Source",
		meta = (EditCondition =
			"bFilterDegrees && (ImageSourceKind == EImageSourceKind::Viewfinder3 || ImageSourceKind == EImageSourceKind::Viewfinder1)",
			EditConditionHides, DisplayPriority = "9")
	)
	int FilterMaxLat = 0;
		
	UPROPERTY(
		VisibleAnywhere, Category = "Source",
		meta = (EditCondition = "ImageSourceKind == EImageSourceKind::Viewfinder3", EditConditionHides, DisplayPriority = "3")
	)
	FString Viewfinder3_Help = "Enter the comma-separated list of rectangles (e.g. L31, L32) from http://viewfinderpanoramas.org/Coverage%20map%20viewfinderpanoramas_org3.htm";
		
	UPROPERTY(
		VisibleAnywhere, Category = "Source",
		meta = (EditCondition = "ImageSourceKind == EImageSourceKind::Viewfinder1", EditConditionHides, DisplayPriority = "3")
	)
	FString Viewfinder1_Help = "Enter the comma-separated list of rectangles (e.g. L31, L32) from http://viewfinderpanoramas.org/Coverage%20map%20viewfinderpanoramas_org1.htm";


	/************
	 *  Litto3D *
	 ************/

	UPROPERTY(
		VisibleAnywhere, Category = "Source",
		meta = (EditCondition = "ImageSourceKind == EImageSourceKind::Litto3D_Guadeloupe", EditConditionHides, DisplayPriority = "3")
	)
	FString Litto3D_Help =
		"Enter C:\\Path\\To\\Folder containing 7z files downloaded from https://diffusion.shom.fr/multiproduct/product/configure/id/108";

	UPROPERTY(
			EditAnywhere, BlueprintReadWrite, Category = "Source",
			meta = (EditCondition = "ImageSourceKind == EImageSourceKind::Litto3D_Guadeloupe", EditConditionHides, DisplayPriority = "4")
	)
	/* Enter C:\Path\To\Folder\ containing 7z files downloaded from https://diffusion.shom.fr/multiproduct/product/configure/id/108 */
	FString Litto3D_Folder;

	UPROPERTY(
			EditAnywhere, BlueprintReadWrite, Category = "Source",
			meta = (EditCondition = "ImageSourceKind == EImageSourceKind::Litto3D_Guadeloupe", EditConditionHides, DisplayPriority = "5")
	)
	/* Check this if you prefer to use the less precise 5m data instead of 1m data */
	bool bUse5mData = false;

	UPROPERTY(AdvancedDisplay,
			EditAnywhere, BlueprintReadWrite, Category = "Source",
			meta = (EditCondition = "ImageSourceKind == EImageSourceKind::Litto3D_Guadeloupe", EditConditionHides, DisplayPriority = "6")
	)
	/* Check this if the files have already been extracted once. Keep it checked if unsure. */
	bool bSkipExtraction = false;


	/*****************
	 *  SwissALTI3D  *
	 *****************/

	UPROPERTY(
		VisibleAnywhere, Category = "Source",
		meta = (EditCondition = "ImageSourceKind == EImageSourceKind::SwissALTI_3D", EditConditionHides, DisplayPriority = "3")
	)
	FString SwissALTI3D_Help =
		"Download a CSV file from: https://www.swisstopo.admin.ch/fr/geodata/height/alti3d.html\n"
		"Then, enter the path on your computer to the CSV file below.";

	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Source",
		meta = (EditCondition = "ImageSourceKind == EImageSourceKind::SwissALTI_3D", EditConditionHides, DisplayPriority = "4")
	)
	/* Enter C:\Path\To\ListOfLinks.csv (see documentation for more details) */
	FString SwissALTI3D_ListOfLinks;

	
	/********************
	 *  USGS One Third  *
	 ********************/

	UPROPERTY(
		VisibleAnywhere, Category = "Source",
		meta = (EditCondition = "ImageSourceKind == EImageSourceKind::USGS_OneThird", EditConditionHides, DisplayPriority = "3")
	)
	FString USGS_OneThird_Help =
		"Download a TXT file from https://apps.nationalmap.gov/downloader/ with\n"
		"Elevation Products (3DEP) > 1/3 arc second (DEM) > Current.\n"
		"Then, enter the path on your computer to the TXT file below.";

	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Source",
		meta = (EditCondition = "ImageSourceKind == EImageSourceKind::USGS_OneThird", EditConditionHides, DisplayPriority = "4")
	)
	/* Enter C:\Path\To\ListOfLinks.txt (see the help above, or the documentation for more details) */
	FString USGS_OneThird_ListOfLinks;


	/***************
	 * Local Files *
	 ***************/
	
	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Source",
		meta = (EditCondition = "ImageSourceKind == EImageSourceKind::LocalFile", EditConditionHides, DisplayPriority = "3")
	)
	/* Enter your C:\\Path\\To\\MyHeightmap.tif in GeoTIFF format */
	FString LocalFilePath;


	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Source",
		meta = (EditCondition = "ImageSourceKind == EImageSourceKind::LocalFile || ImageSourceKind == EImageSourceKind::LocalFolder || ImageSourceKind == EImageSourceKind::URL", EditConditionHides, DisplayPriority = "3")
	)
	/* Enter the name of the CRS of your file(s) (e.g. EPSG:4326) */
	FString CRS = "EPSG:4326";



	/******************
	 *  Local Folder  *
	 ******************/

	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Source",
		meta = (EditCondition = "ImageSourceKind == EImageSourceKind::LocalFolder", EditConditionHides, DisplayPriority = "3")
	)
	/* Enter C:\Path\To\Folder\ containing heightmaps following the _x0_y0 convention */
	FString LocalFolderPath;

	

	/*******
	 * URL *
	 *******/	
	
	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Source",
		meta = (EditCondition = "ImageSourceKind == EImageSourceKind::URL", EditConditionHides, DisplayPriority = "3")
	)
	/* Enter URL to a heightmap in GeoTIFF format */
	FString URL;

	
	/***************
	 * Remap value *
	 ***************/

	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "Remap",
		meta = (DisplayPriority = "1")
	)
	/* Some sources use -99999 as no data. Check this option to remap -99999 to -10 (or any other mapping). */
	bool bRemap = true;

	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "Remap",
		meta = (DisplayPriority = "2")
	)
	/** Remove NoData flag from downloaded images */
	bool bHideNoDataFlag = true;

	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "Remap",
		meta = (
			EditCondition = "bRemap",
			EditConditionHides, DisplayPriority = "3"
		)
	)
	float OriginalValue = -99999;

	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "Remap",
		meta = (
			EditCondition = "bRemap",
			EditConditionHides, DisplayPriority = "4"
		)
	)
	float TransformedValue = -10;

	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "Remap",
		meta = (DisplayPriority = "5")
	)
	bool bDespike = false;

	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "Remap",
		meta = (
			EditCondition = "bDespike",
			EditConditionHides, DisplayPriority = "6",
			ClampMin = "0.0"
		)
	)
	float DespikeThreshold = 300.0f;


	/*****************
	 * Preprocessing *
	 *****************/

	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "Preprocessing",
		meta = (DisplayPriority = "10")
	)
	/* Check this option if you want to run an external binary to prepare the heightmaps right after fetching them. */
	bool bPreprocess = false;

	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "Preprocessing",
		meta = (EditCondition = "bPreprocess", EditConditionHides, DisplayPriority = "11")
	)
	TObjectPtr<UExternalTool> PreprocessingTool;


	/**************
	 * Resolution *
	 **************/

	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "Resolution",
		meta = (DisplayPriority = "20")
	)
	/* Check this if you wish to scale up or down the resolution of your heightmaps. */
	bool bScaleResolution = false;

	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "Resolution",
		meta = (EditCondition = "bScaleResolution", EditConditionHides, DisplayPriority = "21")
	)
	/* When different than 100%, your heightmap resolution will be scaled up or down using GDAL. */
	int PrecisionPercent = 100;

	/** GDAL resampling method used when scaling the heightmap resolution. */
	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "Resolution",
		meta = (EditCondition = "bScaleResolution", EditConditionHides, DisplayPriority = "22")
	)
	EGDALResamplingMethod ScaleResamplingMethod = EGDALResamplingMethod::Nearest;

	/**********************
	 * Adapt to Landscape *
	 **********************/

	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "AdaptToLandscape",
		meta = (DisplayPriority = "1")
	)
	/* Check this if you want to resize the image to match the TargetLandscape's resolution. */
	bool bAdaptResolution = false;
	
	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "AdaptToLandscape",
		meta = (EditCondition = "bAdaptResolution", EditConditionHides, DisplayPriority = "2")
	)
	TObjectPtr<ALandscape> TargetLandscape;


	/****************
	 * Crop to Area *
	 ****************/

	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "CropCoordinates",
		meta = (DisplayPriority = "1")
	)
	/**
	  * Check this if you want to crop the coordinates following the bounds given in the parameters selection or a CroppingActor.
	  * This is typically not needed for WMS and WCS sources where you choose the coordinates upfront.
	  **/
	bool bCropCoordinates = false;
	
	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "CropCoordinates",
		meta = (EditCondition = "bCropCoordinates && AllowsParametersSelection()", EditConditionHides, DisplayPriority = "2")
	)
	bool bCropFollowingParametersSelection = true;
	
	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "CropCoordinates",
		meta = (EditCondition = "bCropCoordinates && !CropsFollowingParametersSelection()", EditConditionHides, DisplayPriority = "3")
	)
	TObjectPtr<AActor> CroppingActor;

	/* Area where the source is used: the pixels outside are transparent, and the tiles of Position Based Generation outside are skipped */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Coverage",
		meta = (DisplayPriority = "1")
	)
	EImageCoverage Coverage = EImageCoverage::None;

	/* ISO 3166-1 code of the country, for example FR. Its OpenStreetMap boundary is downloaded from Overpass. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Coverage",
		meta = (EditCondition = "Coverage == EImageCoverage::Country", EditConditionHides, DisplayPriority = "2")
	)
	FString CoverageCountry;

	UPROPERTY(AdvancedDisplay, EditAnywhere, BlueprintReadWrite, Category = "Coverage",
		meta = (EditCondition = "Coverage == EImageCoverage::OverpassShortQuery", EditConditionHides, DisplayPriority = "3")
	)
	FString CoverageShortQuery;

	/**
	 * Choose an Overpass API server from https://wiki.openstreetmap.org/wiki/Overpass_API#Public_Overpass_API_instances
	 * (while respecting their limitations)
	 */
	UPROPERTY(AdvancedDisplay, EditAnywhere, BlueprintReadWrite, Category = "Coverage",
		meta = (EditCondition = "Coverage == EImageCoverage::Country || Coverage == EImageCoverage::OverpassShortQuery", EditConditionHides, DisplayPriority = "4")
	)
	FString CoverageOverpassServer = "https://overpass-api.de/api/interpreter";

	/* Vector file whose polygons are the coverage */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Coverage",
		meta = (EditCondition = "Coverage == EImageCoverage::LocalFile", EditConditionHides, DisplayPriority = "2")
	)
	FString CoverageFile;


	/*****************
	 * TerrainShapes *
	 *****************/

	/* Flatten or dig the heightmap with the terrain shapes of other actors, for example roads */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TerrainShapes",
		meta = (DisplayPriority = "1")
	)
	bool bApplyTerrainShapes = false;

	/* The actors that provide the terrain shapes */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TerrainShapes",
		meta = (EditCondition = "bApplyTerrainShapes", EditConditionHides, DisplayPriority = "2")
	)
	FActorSelection TerrainShapesSelection;



	/***********
	 * Actions *
	 ***********/

	 bool DownloadImages(bool bIsUserInitiated, bool bEnsureOneBand, TObjectPtr<UGlobalCoordinates> GlobalCoordinates, TArray<FString> &OutDownloadedImages, FString &OutImagesCRS);
	 TSharedPtr<HMFetcher> CreateImagesFetcher(bool bIsUserInitiated, bool bEnsureOneBand, TObjectPtr<UGlobalCoordinates> GlobalCoordinates);
	 static bool FetchImages(HMFetcher &Fetcher, TArray<FString> &OutDownloadedImages, FString &OutImagesCRS);
	 bool IsParallelDownloadEnabled() { return (IsOGC() && bEnableOGCParallelDownload) || (IsXYZ() && bEnableXYZParallelDownload); }

	/* Click this to force reloading the provider (WMS or WCS) from the URL */
	UFUNCTION(BlueprintCallable, CallInEditor, Category = "ImageDownloader",
		meta = (EditCondition = "IsOGC()", EditConditionHides, DisplayPriority = "3")
	)
	void ForceReloadOGC() { OnImageSourceChanged(); }

	/* Click this to set the coordinates to the largest possible bounds */
	UFUNCTION(BlueprintCallable, CallInEditor, Category = "ImageDownloader",
		meta = (EditCondition = "IsOGC()", EditConditionHides, DisplayPriority = "4")
	)
	void SetLargestPossibleCoordinates();

	/* Click this to set the coordinates from a Cube or any other actor */
	UFUNCTION(BlueprintCallable, CallInEditor, Category = "ImageDownloader",
		meta = (EditCondition = "IsOGC()", EditConditionHides, DisplayPriority = "5")
	)
	void SetSourceParameters();

	UFUNCTION(BlueprintCallable, Category = "ImageDownloader")
	bool SetSourceParametersBool(bool bDialog);

	UFUNCTION(BlueprintCallable, Category = "ImageDownloader")
	bool SetSourceParametersFromActor(bool bDialog);

	UFUNCTION(BlueprintCallable, Category = "ImageDownloader")
	bool SetSourceParametersFromEPSG4326Box(bool bDialog);

	UFUNCTION(BlueprintCallable, Category = "ImageDownloader")
	bool SetSourceParametersFromEPSG4326Coordinates(bool bDialog);
	
#if WITH_EDITOR
	void PostEditChangeProperty(struct FPropertyChangedEvent&);
#endif
	
	HMFetcher* CreateFetcher(
		bool bIsUserInitiated, FString Name, bool bEnsureOneBand, bool bScaleAltitude,
		bool bConvertToPNG, bool bConvertFirstOnly, bool bAddMissingTiles,
		TFunction<bool(HMFetcher*)> RunBeforePNG, TObjectPtr<UGlobalCoordinates> GlobalCoordinates
	);

	UFUNCTION(BlueprintPure, Category = "ImageDownloader")
	bool IsLoadingOGC() const { return bLoadingOGC; }

	FLCOnSourceLoaded OnSourceLoaded;

	UFUNCTION()
	static bool HasMapboxToken();

	UFUNCTION()
	static bool HasMapTilerToken();

	UFUNCTION()
	static bool HasNextZenToken();

	UFUNCTION()
	/** WMS and WCS sources (generic or preset) */
	bool IsOGC();

	UFUNCTION()
	/** The generic WMS and WCS sources, where the capabilities URL is entered by the user */
	bool IsGenericOGC();

	/** WMS or WCS, for the sources where IsOGC() is true */
	EOGCService GetOGCService();

	/** Layer (or coverage) title selected when the provider of a preset is loaded, instead of the first one */
	FString PreferredLayerTitle;

	UFUNCTION()
	bool ManualParametersSelection() { return ParametersSelection.ParametersSelectionMethod == EParametersSelectionMethod::Manual; }

	UFUNCTION()
	bool IsXYZ();

	UFUNCTION()
	bool AllowsParametersSelection();

	UFUNCTION()
	bool CropsFollowingParametersSelection();

	UFUNCTION()
	bool CanAutoSetResolution();

	/** True if the WMS or WCS download uses the highest resolution allowed by the maximum tile size */
	bool UsesMaxOGCResolution();

	UFUNCTION()
	void AutoSetResolution();

	UFUNCTION()
	bool IsMapbox();

	UFUNCTION()
	bool IsMapTiler();

	UFUNCTION()
	bool IsNextZen();

	UFUNCTION()
	bool IsAWSTerrainTiles();

protected:
	void OnLayerChanged();
	void OnImageSourceChanged();
	void ResetOGCProvider();
	void ResetOGCLayer();
	void SetOGCProvider(const FOGCProvider& Provider, bool bLoaded);
	bool CheckOGCLayer() const;
	int32 OGCProviderRequest = 0;
	bool bLoadingOGC = false;

	HMFetcher* CreateInitialFetcher(bool bIsUserInitiated, FString Name);

	FString GetCoverageSource() const;
	bool IsCoverageOverpass() const { return Coverage == EImageCoverage::Country || Coverage == EImageCoverage::OverpassShortQuery; }
	FVector4d TileBoundsWGS84;

	UFUNCTION()
	bool HasMultipleLayers();
	
	FString GetMapboxToken();
	FString GetMapTilerToken();
	FString GetNextZenToken();

	static bool ShowMapboxFreeTierWarning();
	static bool ShowMapTilerFreeTierWarning();
};

#undef LOCTEXT_NAMESPACE