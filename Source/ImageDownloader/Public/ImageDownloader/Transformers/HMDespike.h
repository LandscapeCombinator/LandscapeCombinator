// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#pragma once

#include "ImageDownloader/HMFetcher.h"

class HMDespike : public HMFetcher
{
public:
	HMDespike(FString Name0, float ThresholdMeters0);

	FString GetOutputDir() override
	{
		return FPaths::Combine(ImageDownloaderDir, Name + TEXT("-Despike"));
	}

	bool OnFetch(FString InputCRS, TArray<FString> InputFiles) override;

private:
	FString Name;
	float ThresholdMeters;

	bool ProcessFile(const FString& InputFile, const FString& OutputFile, bool& bOutChanged) const;
};
