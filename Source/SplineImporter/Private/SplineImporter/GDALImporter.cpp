// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#include "SplineImporter/GDALImporter.h"
#include "SplineImporter/LogSplineImporter.h"
#include "SplineImporter/Overpass.h"
#include "FileDownloader/Download.h"
#include "LandscapeUtils/LandscapeUtils.h"
#include "GDALInterface/GDALInterface.h"
#include "OSMUserData/OSMUserData.h"
#include "ConcurrencyHelpers/Concurrency.h"
#include "ConcurrencyHelpers/LCReporter.h"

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

	SetOverpassShortQuery();
}

void AGDALImporter::SetOverpassShortQuery()
{
	if (IsOverpassPreset()) OverpassShortQueryPreset = OverpassShortQuery;
}

bool AGDALImporter::IsOverpassPreset()
{
	return
		Source == EVectorSource::OSM_Roads ||
		Source == EVectorSource::OSM_Buildings ||
		Source == EVectorSource::OSM_Rivers ||
		Source == EVectorSource::OSM_Forests ||
		Source == EVectorSource::OSM_Beaches ||
		Source == EVectorSource::OSM_Parks ||
		Source == EVectorSource::OSM_SkiSlopes ||
		Source == EVectorSource::OSM_Grass;
}

bool AGDALImporter::IsOverpass()
{
	return IsOverpassPreset() ||
		Source == EVectorSource::OverpassQuery ||
		Source == EVectorSource::OverpassShortQuery;
}

bool AGDALImporter::GetBounds4326(double& South, double& West, double& North, double& East)
{
	if (BoundingMethod == EBoundingMethod::BoundingActor)
	{
		FVector4d Coordinates;
		AActor *BoundingActor = nullptr;
		Concurrency::RunOnGameThreadAndWait([&BoundingActor, this]() {
			BoundingActor = BoundingActorSelection.GetActor(this->GetWorld());
			return true;
		});

		if (!IsValid(BoundingActor)) return false;

		if (!BoundingActor->IsA<ALandscape>())
		{
			FVector Origin, BoxExtent;
			BoundingActor->GetActorBounds(true, Origin, BoxExtent);
			if (!ALevelCoordinates::GetCRSCoordinatesFromOriginExtent(BoundingActor->GetWorld(), Origin, BoxExtent, "EPSG:4326", Coordinates, this))
			{
				LCReporter::ShowError(
					LOCTEXT("LoadGDALDatasetFromShortQuery2", "Internal error while reading coordinates. Make sure that your level coordinates are valid.")
				);
				return false;
			}
		}
		else
		{
			ALandscape *Landscape = Cast<ALandscape>(BoundingActor);

			if (!Concurrency::RunOnGameThreadAndWait([Landscape, &Coordinates]() {
				return LandscapeUtils::GetLandscapeCRSBounds(Landscape, "EPSG:4326", Coordinates);
			}))
			{
				return false;
			}
		}

		// EPSG 4326
		South = Coordinates[2];
		West = Coordinates[0];
		North = Coordinates[3];
		East = Coordinates[1];
		return true;
	}
	else if (BoundingMethod == EBoundingMethod::TileNumbers)
	{
		const double n = 1 << BoundingZoneZoom;
		West = BoundingZoneMinX / n * 360.0 - 180;
		East = (BoundingZoneMaxX + 1) / n * 360.0 - 180;
		North = bBoundingZoneGeodetic ? 90.0 - BoundingZoneMinY / n * 360.0 : FMath::RadiansToDegrees(FMath::Atan(FMath::Sinh(UE_PI * (1 - 2 * BoundingZoneMinY / n))));
		South = bBoundingZoneGeodetic ? 90.0 - (BoundingZoneMaxY + 1) / n * 360.0 : FMath::RadiansToDegrees(FMath::Atan(FMath::Sinh(UE_PI * (1 - 2 * (BoundingZoneMaxY + 1) / n))));
		return true;
	}
	else
	{
		check(false);
		return false;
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

	return GDALInterface::LoadGDALVectorDatasetFromQuery(Overpass::QueryFromShortQuery(OverpassServer, South, West, North, East, ShortQuery), bIsUserInitiated);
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
	else
	{
		check(false);
		return nullptr;
	}
}

#if WITH_EDITOR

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
