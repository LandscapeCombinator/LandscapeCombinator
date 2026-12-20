// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "UObject/Interface.h"
#include "GameFramework/Actor.h"

#include "LCTerrainShape.generated.h"

UENUM(BlueprintType)
enum class ELCTerrainShapeBlend : uint8
{
	Flatten,
	Lower,
	Raise
};

USTRUCT(BlueprintType)
struct LCCOMMON_API FLCTerrainRing
{
	GENERATED_BODY()

	/* Longitudes and latitudes */
	UPROPERTY()
	TArray<FVector2D> Points;

	/* Target height of each point before the offset, in meters. NaN until a heightmap that covers the point is shaped. Unused when the shape has a level. */
	UPROPERTY()
	TArray<double> Heights;
};

USTRUCT(BlueprintType)
struct LCCOMMON_API FLCTerrainShape
{
	GENERATED_BODY()

	/* The line or the outline of the area, then the holes of the area */
	UPROPERTY()
	TArray<FLCTerrainRing> Rings;

	/* OSM tags */
	UPROPERTY()
	TMap<FString, FString> Fields;

	/* Grows each time that the level or some heights become known, 0 while nothing is known */
	UPROPERTY()
	int32 Revision = 0;

	UPROPERTY()
	FBox2D BoundsWGS84 = FBox2D(ForceInit);

	UPROPERTY()
	bool bArea = false;

	bool bInsideOnly = false;

	/* The whole area has the same target height */
	UPROPERTY()
	bool bHasLevel = false;

	UPROPERTY()
	double Level = 0;

	UPROPERTY()
	bool bHasFallbackLevel = false;

	UPROPERTY()
	double FallbackLevel = 0;

	UPROPERTY()
	double Width = 0;

	double Falloff = 0;

	double Smoothing = 0;

	double Offset = 0;

	ELCTerrainShapeBlend Blend = ELCTerrainShapeBlend::Flatten;

	TWeakObjectPtr<AActor> Source;
	int32 SourceIndex = INDEX_NONE;
	uint64 SourceEpoch = 0;
};

UINTERFACE(MinimalAPI, meta = (CannotImplementInterfaceInBlueprint))
class ULCTerrainShapeSource : public UInterface
{
	GENERATED_BODY()
};

class LCCOMMON_API ILCTerrainShapeSource
{
	GENERATED_BODY()

public:
	/* Copies the shapes that touch the bounds, with their settings */
	virtual void GetTerrainShapes(const FBox2D& BoundsWGS84, TArray<FLCTerrainShape>& OutShapes) = 0;

	/* Keeps the heights found while shaping a heightmap, so that the next heightmaps and the water use the same ones */
	virtual void LearnHeights(const FLCTerrainShape& Shape) = 0;

	virtual const TArray<FLCTerrainShape>& GetAllTerrainShapes() const = 0;
};
