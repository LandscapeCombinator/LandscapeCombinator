// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#include "ImageDownloader/RasterDownload.h"
#include "ImageDownloader/LogImageDownloader.h"
#include "FileDownloader/Download.h"
#include "GDALInterface/GDALInterface.h"

#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"

bool RasterDownload::FromURL(const FString& URL, const FString& File, bool* bOutMissing)
{
	if (!Download::SynchronousFromURL(URL, File, false, bOutMissing)) return false;

	if (GDALDatasetH Dataset = GDALOpenEx(TCHAR_TO_UTF8(*File), GDAL_OF_RASTER, nullptr, nullptr, nullptr))
	{
		GDALClose(Dataset);
		return true;
	}

	FString Content;
	FFileHelper::LoadFileToString(Content, *File);
	UE_LOG(LogImageDownloader, Error, TEXT("Downloaded file '%s' is not an image, deleting it. URL: '%s'. Start of the file: %s"), *File, *URL, *Content.Left(500));
	IFileManager::Get().Delete(*File);
	return false;
}
