// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"

class GDALINTERFACE_API Overpass
{
public:
	static FString QueryFromShortQuery(const FString& OverpassServer, double South, double West, double North, double East, const FString& ShortQuery, bool bIncludeEnclosingAreas = false);
};
