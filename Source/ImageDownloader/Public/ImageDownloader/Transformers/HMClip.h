// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#pragma once

#include "ImageDownloader/HMFetcher.h"

class OGRMultiPolygon;

class HMClip : public HMFetcher
{
public:
	HMClip(FString Name0, FString CoverageSource0, bool bOverpassQuery0) : Name(Name0), CoverageSource(CoverageSource0), bOverpassQuery(bOverpassQuery0) {};

	static TSharedPtr<OGRMultiPolygon> LoadCoverage(const FString& CoverageSource, bool bOverpassQuery, bool bIsUserInitiated);

	FString GetOutputDir() override
	{
		return FPaths::Combine(ImageDownloaderDir, Name + "-Clip");
	}

	bool OnFetch(FString InputCRS, TArray<FString> InputFiles) override;

private:
	FString Name;
	FString CoverageSource;
	bool bOverpassQuery;
};
