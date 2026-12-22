// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "UObject/Interface.h"
#include "LCHoleProvider.generated.h"

UINTERFACE()
class LCCOMMON_API ULCHoleProvider : public UInterface
{
	GENERATED_BODY()
};

class LCCOMMON_API ILCHoleProvider
{
	GENERATED_BODY()

public:
	virtual void GetHoleRingsWorld(TArray<TArray<FVector>>& OutHoles) const = 0;
};
