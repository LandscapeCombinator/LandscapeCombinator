// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#pragma once

#include "ImageDownloader/HMFetcher.h"
#include "LCCommon/LCTerrainShape.h"

class HMTerrainShapes : public HMFetcher
{
public:
	using FGetShapes = TFunction<bool(const FBox2D&, TArray<FLCTerrainShape>&)>;
	using FLearnHeights = TFunction<bool(const TArray<FLCTerrainShape>&)>;

	HMTerrainShapes(FString Name0, FGetShapes GetShapes0, FLearnHeights LearnHeights0) : Name(Name0), GetShapes(MoveTemp(GetShapes0)), LearnHeights(MoveTemp(LearnHeights0)) {};

	FString GetOutputDir() override
	{
		return FPaths::Combine(ImageDownloaderDir, Name + "-TerrainShapes");
	}

	bool OnFetch(FString InputCRS, TArray<FString> InputFiles) override;

private:
	FString Name;
	FGetShapes GetShapes;
	FLearnHeights LearnHeights;

	bool ApplyShapes(const FString& InputFile, const FString& OutputFile, bool& bOutChanged);
};
