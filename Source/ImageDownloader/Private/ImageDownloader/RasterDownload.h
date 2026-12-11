// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"

namespace RasterDownload
{
	bool FromURL(const FString& URL, const FString& File, bool* bOutMissing = nullptr);
}
