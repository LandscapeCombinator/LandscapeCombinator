// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#include "LandscapeUtils/LCBoundingZone.h"
#include "LandscapeUtils/LandscapeUtils.h"
#include "LCCommon/LCTile.h"
#include "ConcurrencyHelpers/Concurrency.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(LCBoundingZone)

void FLCBoundingZone::SetTiles(int InZoom, int InMinX, int InMaxX, int InMinY, int InMaxY, bool bInGeodetic)
{
	Method = EBoundingMethod::TileNumbers;
	Zoom = InZoom;
	MinX = InMinX;
	MaxX = InMaxX;
	MinY = InMinY;
	MaxY = InMaxY;
	bGeodetic = bInGeodetic;
}

bool FLCBoundingZone::GetBounds4326(const UWorld* World, double& South, double& West, double& North, double& East) const
{
	FVector4d Coordinates;
	if (Method == EBoundingMethod::TileNumbers)
	{
		Coordinates = FTile::Bounds(Zoom, MinX, MaxX, MinY, MaxY, bGeodetic);
	}
	else if (!Concurrency::RunOnGameThreadAndWait([this, World, &Coordinates]() {
		AActor* BoundingActor = ActorSelection.GetActor(World);
		return IsValid(BoundingActor) && LandscapeUtils::GetActorCRSBounds(BoundingActor, "EPSG:4326", Coordinates);
	}))
	{
		return false;
	}

	West = Coordinates[0];
	East = Coordinates[1];
	South = Coordinates[2];
	North = Coordinates[3];
	return true;
}
