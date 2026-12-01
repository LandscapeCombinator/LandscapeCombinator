// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"

class FILEDOWNLOADER_API Download {
public:
	
	static bool SynchronousFromURL(const FString& URL, const FString& File, bool bProgress = false, bool* bOutMissing = nullptr);

	static TArray<FString> DownloadManyAndWait(TArray<FString> URLs, TArray<FString> Files);
	static TArray<FString> DownloadManyAndWait(TArray<FString> URLs, FString Directory);

	static void AddExpectedSize(FString URL, int64 ExpectedSize);
	static FString ExpectedSizeCacheFile();
	static void LoadExpectedSizeCache();
	static void SaveExpectedSizeCache();
};
