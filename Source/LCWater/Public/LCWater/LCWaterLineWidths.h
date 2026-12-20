// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"

#include "LCWaterLineWidths.generated.h"

/* Width of the rivers and streams that are drawn as lines, in cm. Their OSM `width` tag takes precedence. */
USTRUCT(BlueprintType)
struct LCWATER_API FLCWaterLineWidths
{
	GENERATED_BODY()

	/* By OSM `waterway` value */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Water")
	TMap<FString, double> Widths = { { TEXT("river"), 1500 }, { TEXT("canal"), 1000 }, { TEXT("stream"), 300 }, { TEXT("ditch"), 150 }, { TEXT("drain"), 150 } };

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Water", meta = (ClampMin = "0"))
	double DefaultWidth = 300;

	double Get(const TMap<FString, FString>& OSMFields) const;
};
