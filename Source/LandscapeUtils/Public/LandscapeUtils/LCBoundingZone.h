// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#pragma once

#include "LCCommon/ActorSelection.h"

#include "LCBoundingZone.generated.h"

UENUM(BlueprintType)
enum class EBoundingMethod: uint8 {
	BoundingActor,
	TileNumbers
};

USTRUCT(BlueprintType)
struct LANDSCAPEUTILS_API FLCBoundingZone
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "BoundingZone", meta = (DisplayPriority = "0"))
	EBoundingMethod Method = EBoundingMethod::BoundingActor;

	/* Use a volume, a landscape, or another rectangular actor to specify the area. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "BoundingZone",
		meta = (EditCondition = "Method == EBoundingMethod::BoundingActor", EditConditionHides, DisplayPriority = "1")
	)
	FActorSelection ActorSelection;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "BoundingZone",
		meta = (EditCondition = "Method == EBoundingMethod::TileNumbers", EditConditionHides, DisplayPriority = "2")
	)
	int Zoom = 14;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "BoundingZone",
		meta = (EditCondition = "Method == EBoundingMethod::TileNumbers", EditConditionHides, DisplayPriority = "3")
	)
	int MinX = 0;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "BoundingZone",
		meta = (EditCondition = "Method == EBoundingMethod::TileNumbers", EditConditionHides, DisplayPriority = "4")
	)
	int MaxX = 0;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "BoundingZone",
		meta = (EditCondition = "Method == EBoundingMethod::TileNumbers", EditConditionHides, DisplayPriority = "5")
	)
	int MinY = 0;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "BoundingZone",
		meta = (EditCondition = "Method == EBoundingMethod::TileNumbers", EditConditionHides, DisplayPriority = "6")
	)
	int MaxY = 0;

	/* Tiles of the geodetic grid (EPSG:4326) instead of Web Mercator */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "BoundingZone",
		meta = (EditCondition = "Method == EBoundingMethod::TileNumbers", EditConditionHides, DisplayPriority = "7")
	)
	bool bGeodetic = false;

	void SetTiles(int InZoom, int InMinX, int InMaxX, int InMinY, int InMaxY, bool bInGeodetic);

	bool GetBounds4326(const UWorld* World, double& South, double& West, double& North, double& East) const;
};
