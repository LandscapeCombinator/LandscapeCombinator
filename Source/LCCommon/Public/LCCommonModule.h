// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Modules/ModuleManager.h"

class FLCCommonModule : public IModuleInterface
{
public:
	virtual void ShutdownModule() override;
};
