// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#include "ImageDownloader/Transformers/HMClip.h"
#include "ImageDownloader/LogImageDownloader.h"
#include "GDALInterface/GDALInterface.h"
#include "HAL/FileManager.h"

namespace
{
	struct FCoverageEntry
	{
		FCriticalSection Lock;
		FDateTime Timestamp;
		bool bLoaded = false;
		TSharedPtr<OGRMultiPolygon> Polygons;
	};
}

TSharedPtr<OGRMultiPolygon> HMClip::LoadCoverage(const FString& CoverageSource, bool bOverpassQuery, bool bIsUserInitiated)
{
	static FCriticalSection EntriesLock;
	static TMap<FString, TSharedPtr<FCoverageEntry>> Entries;

	TSharedPtr<FCoverageEntry> Entry;
	{
		FScopeLock Lock(&EntriesLock);
		TSharedPtr<FCoverageEntry>& Found = Entries.FindOrAdd(CoverageSource);
		if (!Found) Found = MakeShared<FCoverageEntry>();
		Entry = Found;
	}

	FScopeLock Lock(&Entry->Lock);
	const FDateTime Timestamp = bOverpassQuery ? FDateTime::MinValue() : IFileManager::Get().GetTimeStamp(*CoverageSource);
	if (!Entry->bLoaded || Entry->Timestamp != Timestamp || (bIsUserInitiated && !Entry->Polygons))
	{
		Entry->Polygons = GDALInterface::LoadPolygonsWGS84(CoverageSource, bOverpassQuery, bIsUserInitiated);
		Entry->Timestamp = Timestamp;
		Entry->bLoaded = true;
	}
	return Entry->Polygons;
}

bool HMClip::OnFetch(FString InputCRS, TArray<FString> InputFiles)
{
	OutputCRS = InputCRS;
	TSharedPtr<OGRMultiPolygon> Coverage = LoadCoverage(CoverageSource, bOverpassQuery, bIsUserInitiated);
	if (!Coverage)
	{
		UE_LOG(LogImageDownloader, Error, TEXT("Could not load the coverage from '%s'"), *CoverageSource);
		return false;
	}

	for (int32 i = 0; i < InputFiles.Num(); i++)
	{
		const FString& InputFile = InputFiles[i];
		const FString BaseName = FPaths::GetBaseFilename(InputFile);
		const FString OutputFile = FPaths::Combine(OutputDir, InputFiles.Num() == 1 ? BaseName + TEXT(".tif") : FString::Printf(TEXT("%s_%d.tif"), *BaseName, i));
		bool bFullyInside = false;
		if (!GDALInterface::MaskOutsidePolygons(InputFile, OutputFile, Coverage.Get(), bFullyInside)) return false;
		OutputFiles.Add(bFullyInside ? InputFile : OutputFile);
	}
	return true;
}
