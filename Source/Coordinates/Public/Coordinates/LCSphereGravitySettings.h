// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#pragma once

#include "Engine/DeveloperSettings.h"

#include "LCSphereGravitySettings.generated.h"

UCLASS(Config = Game, DefaultConfig, meta = (DisplayName = "Landscape Combinator Gravity"))
class COORDINATES_API ULCSphereGravitySettings : public UDeveloperSettings
{
	GENERATED_BODY()

public:
	ULCSphereGravitySettings() { CategoryName = "Plugins"; }

	/** In game, pull the physics bodies of the gravity group below toward the center of the nearest sphere body (Level Coordinates with the sphere model), instead of along -Z. */
	UPROPERTY(Config, EditAnywhere, Category = "Gravity")
	bool bEnabled = false;

	/** Chaos gravity group of the bodies to pull (Gravity Group Index on their body instance). Its own gravity is set to zero. */
	UPROPERTY(Config, EditAnywhere, Category = "Gravity", meta = (EditCondition = "bEnabled", ClampMin = "1", ClampMax = "7"))
	int32 GravityGroupIndex = 1;
};
