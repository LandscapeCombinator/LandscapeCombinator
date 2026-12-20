// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#include "LCCommonModule.h"
#include "LCCommon/LCBlueprintLibrary.h"

void FLCCommonModule::ShutdownModule()
{
	ULCBlueprintLibrary::ClearWorldTagCache();
}

IMPLEMENT_MODULE(FLCCommonModule, LCCommon)
