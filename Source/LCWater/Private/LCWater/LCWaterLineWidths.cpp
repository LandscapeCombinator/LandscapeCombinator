// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#include "LCWater/LCWaterLineWidths.h"
#include "OSMUserData/OSMUserData.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(LCWaterLineWidths)

double FLCWaterLineWidths::Get(const TMap<FString, FString>& OSMFields) const
{
	if (const FString* Tag = OSMFields.Find(TEXT("width")))
	{
		if (const TOptional<double> Meters = UOSMUserData::ParseMeters(*Tag); Meters && *Meters > 0) return *Meters * 100;
	}

	const FString* Waterway = OSMFields.Find(TEXT("waterway"));
	const double* Width = Waterway ? Widths.Find(*Waterway) : nullptr;
	return Width ? *Width : DefaultWidth;
}
