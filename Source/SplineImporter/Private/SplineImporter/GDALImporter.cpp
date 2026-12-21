// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#include "SplineImporter/GDALImporter.h"
#include "SplineImporter/LogSplineImporter.h"
#include "GDALInterface/Overpass.h"
#include "FileDownloader/Download.h"
#include "ImageDownloader/Directories.h"
#include "GDALInterface/GDALInterface.h"
#include "OSMUserData/OSMUserData.h"
#include "ConcurrencyHelpers/Concurrency.h"
#include "ConcurrencyHelpers/LCReporter.h"
#include "LCCommon/LCBlueprintLibrary.h"

#include "LandscapeSplineActor.h"
#include "ILandscapeSplineInterface.h"
#include "EditorSupportDelegates.h"
#include "LandscapeStreamingProxy.h"
#include "LandscapeSplineControlPoint.h" 
#include "LandscapeSplinesComponent.h"
#include "Kismet/GameplayStatics.h"
#include "Widgets/SWindow.h"
#include "Misc/CString.h"
#include "Logging/StructuredLog.h"
#include "Async/Async.h"
#include "Stats/Stats.h"
#include "Stats/StatsMisc.h"
#include "ObjectEditorUtils.h"
#include "Misc/MessageDialog.h"

#if ENGINE_MAJOR_VERSION > 5 || (ENGINE_MAJOR_VERSION == 5 && ENGINE_MINOR_VERSION >= 7)
#include "Subsystems/PCGSubsystem.h"
#endif

#define LOCTEXT_NAMESPACE "FLandscapeCombinatorModule"

AGDALImporter::AGDALImporter()
{
	PrimaryActorTick.bCanEverTick = false;

	SetRootComponent(CreateDefaultSubobject<USceneComponent>(TEXT("RootComponent")));
	RootComponent->SetMobility(EComponentMobility::Static);

	PositionBasedGeneration = CreateDefaultSubobject<ULCPositionBasedGeneration>(TEXT("PositionBasedGeneration"));

	ImageDownloader = CreateDefaultSubobject<UImageDownloader>(TEXT("ImageDownloader"));

	SetOverpassShortQuery();
}

void AGDALImporter::SetOverpassShortQuery()
{
	if (Source == EVectorSource::OSM_Roads)
	{
		OverpassShortQuery = "way[\"highway\"~\"^(motorway|trunk|primary|secondary|tertiary|unclassified|residential|living_street|service|road|motorway_link|trunk_link|primary_link|secondary_link|tertiary_link)$\"][\"service\"!~\"driveway\"][\"tunnel\"!~\"^(yes|building_passage|avalanche_protector)$\"][\"covered\"!=\"yes\"];";
	}
	else if (Source == EVectorSource::OSM_Buildings)
	{
		OverpassShortQuery = "nwr[\"building\"][\"building\"!=\"no\"][\"location\"!=\"underground\"];";
	}
	else if (Source == EVectorSource::OSM_Rivers)
	{
		OverpassShortQuery = "way[\"waterway\"=\"river\"];";
	}
	else if (Source == EVectorSource::OSM_Streams)
	{
		OverpassShortQuery = "way[\"waterway\"~\"^(stream|ditch|drain)$\"][!\"tunnel\"][\"covered\"!=\"yes\"][\"layer\"!~\"-\"];";
	}
	else if (Source == EVectorSource::OSM_Forests)
	{
		OverpassShortQuery = "nwr[\"landuse\"=\"forest\"];nwr[\"natural\"=\"wood\"];";
	}
	else if (Source == EVectorSource::OSM_Beaches)
	{
		OverpassShortQuery = "nwr[\"natural\"=\"beach\"];";
	}
	else if (Source == EVectorSource::OSM_Parks)
	{
		OverpassShortQuery = "nwr[\"leisure\"=\"park\"];";
	}
	else if (Source == EVectorSource::OSM_SkiSlopes)
	{
		OverpassShortQuery = ImportsAreas() ? "nwr[\"piste:type\"=\"downhill\"][\"area\"];" : "way[\"piste:type\"=\"downhill\"][!\"area\"];";
	}
	else if (Source == EVectorSource::OSM_Grass)
	{
		OverpassShortQuery = "nwr[\"landuse\"=\"grass\"];nwr[\"natural\"=\"grassland\"];";
	}
	else if (Source == EVectorSource::OSM_Farmland)
	{
		OverpassShortQuery = "nwr[\"landuse\"=\"farmland\"];";
	}
	else if (Source == EVectorSource::OSM_Orchards)
	{
		OverpassShortQuery = "nwr[\"landuse\"=\"orchard\"];";
	}
	else if (Source == EVectorSource::OSM_Vineyards)
	{
		OverpassShortQuery = "nwr[\"landuse\"=\"vineyard\"];";
	}
	else if (Source == EVectorSource::OSM_Meadows)
	{
		OverpassShortQuery = "nwr[\"landuse\"=\"meadow\"];";
	}
	else if (Source == EVectorSource::OSM_Water)
	{
		OverpassShortQuery = "nwr[\"natural\"=\"water\"];";
	}
	else if (Source == EVectorSource::OSM_Wetlands)
	{
		OverpassShortQuery = "nwr[\"natural\"=\"wetland\"];";
	}

	if (IsOverpassPreset()) OverpassShortQueryPreset = OverpassShortQuery;
}

bool AGDALImporter::IsOverpassPreset()
{
	return
		Source == EVectorSource::OSM_Roads ||
		Source == EVectorSource::OSM_Buildings ||
		Source == EVectorSource::OSM_Rivers ||
		Source == EVectorSource::OSM_Streams ||
		Source == EVectorSource::OSM_Forests ||
		Source == EVectorSource::OSM_Beaches ||
		Source == EVectorSource::OSM_Parks ||
		Source == EVectorSource::OSM_SkiSlopes ||
		Source == EVectorSource::OSM_Grass ||
		Source == EVectorSource::OSM_Farmland ||
		Source == EVectorSource::OSM_Orchards ||
		Source == EVectorSource::OSM_Vineyards ||
		Source == EVectorSource::OSM_Meadows ||
		Source == EVectorSource::OSM_Water ||
		Source == EVectorSource::OSM_Wetlands;
}

bool AGDALImporter::IsOverpass()
{
	return IsOverpassPreset() ||
		Source == EVectorSource::OverpassQuery ||
		Source == EVectorSource::OverpassShortQuery;
}

bool AGDALImporter::GetBounds4326(double& South, double& West, double& North, double& East)
{
	return BoundingZone.GetBounds4326(GetWorld(), South, West, North, East);
}

void AGDALImporter::PostLoad()
{
	Super::PostLoad();

	auto Migrate = [](auto& Old, auto& New, const auto& Default)
	{
		if (Old == Default) return;
		New = Old;
		Old = Default;
	};
	Migrate(BoundingMethod_DEPRECATED, BoundingZone.Method, EBoundingMethod::BoundingActor);
	Migrate(BoundingZoneZoom_DEPRECATED, BoundingZone.Zoom, 14);
	Migrate(BoundingZoneMinX_DEPRECATED, BoundingZone.MinX, 0);
	Migrate(BoundingZoneMaxX_DEPRECATED, BoundingZone.MaxX, 0);
	Migrate(BoundingZoneMinY_DEPRECATED, BoundingZone.MinY, 0);
	Migrate(BoundingZoneMaxY_DEPRECATED, BoundingZone.MaxY, 0);

	const FActorSelection& OldSelection = BoundingActorSelection_DEPRECATED;
	if (OldSelection.ActorSelectionMode != EActorSelectionMode::ActorTag || !OldSelection.Actor.IsNull() || !OldSelection.ActorTag.IsNone())
	{
		BoundingZone.ActorSelection = OldSelection;
		BoundingActorSelection_DEPRECATED = FActorSelection();
	}
}

bool AGDALImporter::GetLocalFileCropBounds(double (&Bounds)[4])
{
	if (Source != EVectorSource::LocalFile) return false;
	if (GetBounds4326(Bounds[0], Bounds[1], Bounds[2], Bounds[3])) return true;
	UE_LOG(LogSplineImporter, Warning, TEXT("Could not get the bounds of the Bounding Actor, importing the whole local file without cropping"));
	return false;
}

GDALDataset* AGDALImporter::LoadGDALDatasetFromShortQuery(FString ShortQuery, bool bIsUserInitiated)
{
	UE_LOG(LogSplineImporter, Log, TEXT("Loading Dataset with Short Overpass Query: '%s'"), *ShortQuery);

	double South, West, North, East;
	if (!GetBounds4326(South, West, North, East)) return nullptr;

	return GDALInterface::LoadGDALVectorDatasetFromQuery(Overpass::QueryFromShortQuery(OverpassServer, South, West, North, East, ShortQuery, bIncludeEnclosingAreas), bIsUserInitiated);
}

bool AGDALImporter::GetWorldCoverRange(double& MinClass, double& MaxClass)
{
	switch (Source)
	{
		case EVectorSource::WorldCover_Trees: MinClass = 10; MaxClass = 10; return true;
		case EVectorSource::WorldCover_Shrubland: MinClass = 20; MaxClass = 20; return true;
		case EVectorSource::WorldCover_Grassland: MinClass = 30; MaxClass = 30; return true;
		case EVectorSource::WorldCover_Cropland: MinClass = 40; MaxClass = 40; return true;
		case EVectorSource::WorldCover_BuiltUp: MinClass = 50; MaxClass = 50; return true;
		case EVectorSource::WorldCover_Bare: MinClass = 60; MaxClass = 60; return true;
		case EVectorSource::WorldCover_SnowIce: MinClass = 70; MaxClass = 70; return true;
		case EVectorSource::WorldCover_Water: MinClass = 80; MaxClass = 80; return true;
		case EVectorSource::WorldCover_Wetlands: MinClass = 90; MaxClass = 95; return true;
		case EVectorSource::WorldCover_MossLichen: MinClass = 100; MaxClass = 100; return true;
		default: return false;
	}
}

bool AGDALImporter::IsRaster()
{
	double MinClass, MaxClass;
	return Source == EVectorSource::Raster || Source == EVectorSource::Meta_Trees || GetWorldCoverRange(MinClass, MaxClass);
}

bool AGDALImporter::DownloadWorldCoverTiles(const double (&Bounds)[4], TArray<FString>& OutFiles)
{
	const int TileDegrees = 3;
	TArray<FString> URLs;
	for (int Lat = FMath::FloorToInt32(Bounds[0] / TileDegrees) * TileDegrees; Lat < Bounds[2]; Lat += TileDegrees)
	{
		for (int Lon = FMath::FloorToInt32(Bounds[1] / TileDegrees) * TileDegrees; Lon < Bounds[3]; Lon += TileDegrees)
		{
			URLs.Add(FString::Printf(
				TEXT("https://esa-worldcover.s3.eu-central-1.amazonaws.com/v200/2021/map/ESA_WorldCover_10m_2021_v200_%s%02d%s%03d_Map.tif"),
				Lat >= 0 ? TEXT("N") : TEXT("S"), FMath::Abs(Lat), Lon >= 0 ? TEXT("E") : TEXT("W"), FMath::Abs(Lon)
			));
		}
	}

	const FString DownloadDir = Directories::DownloadDir();
	if (DownloadDir.IsEmpty()) return false;

	const bool bSuccess = Concurrency::RunArrayAndWait<FString, FString>(URLs, OutFiles, [DownloadDir](FString URL, FString& OutFile) {
		bool bMissing = false;
		const FString File = FPaths::Combine(DownloadDir, FPaths::GetCleanFilename(URL));
		if (Download::SynchronousFromURL(URL, File, false, &bMissing)) OutFile = File;
		return bMissing || !OutFile.IsEmpty();
	});
	if (!bSuccess)
	{
		LCReporter::ShowError(
			LOCTEXT("AGDALImporter::DownloadWorldCoverTiles", "Could not download the ESA WorldCover tiles. If your connection is slow, you can increase Download Timeout Seconds in the plugin settings.")
		);
		return false;
	}

	OutFiles.Remove(FString());
	return true;
}

bool AGDALImporter::DownloadRasterImages(const double (&Bounds)[4], bool bIsUserInitiated, TArray<FString>& OutFiles, FString& OutCRS)
{
	TSharedPtr<HMFetcher> Fetcher;
	Concurrency::RunOnGameThreadAndWait([this, &Bounds, bIsUserInitiated, &Fetcher]() {
		UImageDownloader* Downloader = ImageDownloader;
		if (Source == EVectorSource::Meta_Trees)
		{
			Downloader = NewObject<UImageDownloader>(this, NAME_None, RF_Transient);
			Downloader->ImageSourceKind = EImageSourceKind::Meta_CanopyHeight;
			Downloader->XYZ_Zoom = UImageDownloader::MetaCanopyHeightZoom;
			Downloader->bAllowInvalidTiles = false;
			Downloader->bEnableXYZParallelDownload = true;
		}

		if (Downloader->AllowsParametersSelection())
		{
			FParametersSelection& Selection = Downloader->ParametersSelection;
			Selection.ParametersSelectionMethod = EParametersSelectionMethod::FromEPSG4326Box;
			Selection.MinLat = Bounds[0];
			Selection.MinLong = Bounds[1];
			Selection.MaxLat = Bounds[2];
			Selection.MaxLong = Bounds[3];
		}
		Fetcher = Downloader->CreateImagesFetcher(bIsUserInitiated, false, nullptr);
		if (Downloader != ImageDownloader) Downloader->DestroyComponent();
		return Fetcher.IsValid();
	});
	return Fetcher && UImageDownloader::FetchImages(*Fetcher, OutFiles, OutCRS);
}

GDALDataset* AGDALImporter::LoadGDALDatasetFromRaster(bool bIsUserInitiated)
{
	double Bounds[4];
	if (!GetBounds4326(Bounds[0], Bounds[1], Bounds[2], Bounds[3])) return nullptr;

	TArray<FString> Files;
	FString CRS;
	FPolygonizeParameters Parameters;
	Parameters.MinAreaM2 = MinAreaM2;
	Parameters.SimplifyPixels = SimplifyPixels;

	if (Source == EVectorSource::Meta_Trees)
	{
		Parameters.MinValue = MinTreeHeight;
		Parameters.MaxValue = 254;
		if (!DownloadRasterImages(Bounds, bIsUserInitiated, Files, CRS)) return nullptr;
	}
	else if (GetWorldCoverRange(Parameters.MinValue, Parameters.MaxValue))
	{
		if (!DownloadWorldCoverTiles(Bounds, Files)) return nullptr;
	}
	else
	{
		Parameters.bMatchColor = RasterMatch == ERasterMatch::Color;
		Parameters.MinValue = MinValue;
		Parameters.MaxValue = MaxValue;
		Parameters.Color = Color;
		Parameters.Tolerance = ColorTolerance;
		if (!DownloadRasterImages(Bounds, bIsUserInitiated, Files, CRS)) return nullptr;
	}

	return GDALInterface::PolygonizeRaster(Files, CRS, Bounds, Parameters);
}

GDALDataset* AGDALImporter::LoadGDALDataset(bool bIsUserInitiated)
{
	if (Source == EVectorSource::LocalFile) return GDALInterface::LoadGDALVectorDatasetFromFile(LocalFile);
	else if (Source == EVectorSource::OverpassQuery)
	{
		return GDALInterface::LoadGDALVectorDatasetFromQuery(
			OverpassServer + "?data=" + OverpassQuery,
			bIsUserInitiated
		);
	}
	else if (Source == EVectorSource::OverpassShortQuery)
	{
		return LoadGDALDatasetFromShortQuery(OverpassShortQuery, bIsUserInitiated);
	}
	else if (IsOverpassPreset())
	{
		SetOverpassShortQuery();
		return LoadGDALDatasetFromShortQuery(OverpassShortQuery, bIsUserInitiated);
	}
	else if (IsRaster())
	{
		return LoadGDALDatasetFromRaster(bIsUserInitiated);
	}
	else
	{
		check(false);
		return nullptr;
	}
}

#if WITH_EDITOR

AActor* AGDALImporter::Duplicate(FName FromName, FName ToName)
{
	AGDALImporter* NewImporter = Cast<AGDALImporter>(ILCGenerator::Duplicate(FromName, ToName));
	if (!NewImporter)
	{
		LCReporter::ShowError(LOCTEXT("AGDALImporter::Duplicate", "Failed to duplicate actor."));
		return nullptr;
	}
	NewImporter->BoundingZone.ActorSelection.ActorTag = ULCBlueprintLibrary::ReplaceName(BoundingZone.ActorSelection.ActorTag, FromName, ToName);
	return NewImporter;
}


void AGDALImporter::PostEditChangeProperty(FPropertyChangedEvent& Event)
{
	if (!Event.Property)
	{
		Super::PostEditChangeProperty(Event);
		return;
	}

	FName PropertyName = Event.Property->GetFName();

	if (PropertyName == GET_MEMBER_NAME_CHECKED(AGDALImporter, Source))
	{
		SetOverpassShortQuery();
	}

	Super::PostEditChangeProperty(Event);
}

#endif

bool AGDALImporter::ReportAllFeaturesHandled(bool bHadHandledFeatures)
{
	if (!bHadHandledFeatures) return false;
	LCReporter::ShowError(
		LOCTEXT("All features handled", "Warning: All features of the dataset were already handled in a previous run. If you deleted the splines manually, please run Cleanup first.")
	);
	return true;
}

#undef LOCTEXT_NAMESPACE
