// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#include "GDALInterface/GDALInterface.h"
#include "GDALInterface/LogGDALInterface.h"

#include "FileDownloader/Download.h"
#include "ConcurrencyHelpers/Concurrency.h"
#include "ConcurrencyHelpers/ConcurrencySettings.h"
#include "ConcurrencyHelpers/LCReporter.h"
#include "OSMUserData/OSMUserData.h"

#include "Async/Async.h"
#include "Async/TaskGraphInterfaces.h"
#include "Internationalization/Regex.h"
#include "Internationalization/TextLocalizationResource.h" 
#include "GenericPlatform/GenericPlatformHttp.h"
#include "Misc/Paths.h"
#include "Misc/MessageDialog.h"
#include "Misc/Guid.h"
#include "Misc/ScopeExit.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "Polygon2.h"

#include "HAL/FileManager.h"

#define LOCTEXT_NAMESPACE "FGDALInterfaceModule"

bool GDALInterface::SetWellKnownGeogCRS(OGRSpatialReference& InRs, FString CRS)
{
	OGRErr Err = InRs.SetWellKnownGeogCS(TCHAR_TO_ANSI(*CRS));

	if (Err != OGRERR_NONE)
	{
		LCReporter::ShowError(FText::Format(
			LOCTEXT("SetWellKnownGeogCRS", "Unable to set spatial reference from string: {0}.\nError: {1}"),
			FText::FromString(CRS),
			FText::AsNumber(Err, &FNumberFormattingOptions::DefaultNoGrouping())
		));
		return false;
	}

	InRs.SetAxisMappingStrategy(OAMS_TRADITIONAL_GIS_ORDER);
	return true;
}

bool GDALInterface::HasCRS(FString File)
{
	GDALDataset* Dataset = (GDALDataset *) GDALOpen(TCHAR_TO_UTF8(*File), GA_ReadOnly);

	if (!Dataset) return false;

	const char* ProjectionRef = Dataset->GetProjectionRef();
	OGRSpatialReference UnusedRs;
	bool bHasCRS = UnusedRs.importFromWkt(ProjectionRef) == OGRERR_NONE;
	GDALClose(Dataset);
	return bHasCRS;
}

bool GDALInterface::SetCRSFromFile(OGRSpatialReference &InRs, FString File, bool bDialog)
{
	GDALDataset* Dataset = (GDALDataset *) GDALOpen(TCHAR_TO_UTF8(*File), GA_ReadOnly);
	if (!Dataset)
	{
		if (bDialog)
		{
			LCReporter::ShowError(FText::Format(
				LOCTEXT("GetSpatialReferenceError", "Unable to open file {0} to read its spatial reference."),
				FText::FromString(File)
			));
		}
		return false;
	}

	bool bSuccess = SetCRSFromDataset(InRs, Dataset, bDialog);
	GDALClose(Dataset);
	return bSuccess;
}

bool GDALInterface::SetCRSFromDataset(OGRSpatialReference& InRs, GDALDataset* Dataset, bool bDialog)
{
	if (!Dataset)
	{
		if (bDialog)
		{
			LCReporter::ShowError(
				LOCTEXT("GetSpatialReferenceError", "Unable to get spatial reference from dataset (null pointer).")
			);
		}
		return false;
	}

	const char* ProjectionRef = Dataset->GetProjectionRef();
	OGRErr Err = InRs.importFromWkt(ProjectionRef);

	if (Err != OGRERR_NONE)
	{
		if (bDialog)
		{
			LCReporter::ShowError(FText::Format(
				LOCTEXT("GetSpatialReferenceError2", "Unable to get spatial reference from dataset (Error {0})."),
				FText::AsNumber(Err, &FNumberFormattingOptions::DefaultNoGrouping())
			));
		}
		return false;
	}
	InRs.SetAxisMappingStrategy(OAMS_TRADITIONAL_GIS_ORDER);

	return true;
}

bool GDALInterface::AddGeoreference(FString InputFile, FString OutputFile, FString CRS, double MinLong, double MaxLong, double MinLat, double MaxLat, TArray<FString> OpenOptions)
{
	FString TempFile = FPaths::Combine(FPaths::GetPath(OutputFile), FPaths::GetBaseFilename(OutputFile) + "-Temp.tif");

	FIntPoint Pixels;
	if (!GetPixels(Pixels, InputFile))
	{
		return false;
	}

	bool bTranslateSuccess =
		GDALInterface::Translate(InputFile, TempFile, {
			"-of",
			"GTiff",
			"-a_srs",
			CRS,
			"-a_ullr",
			FString::SanitizeFloat(MinLong),
			FString::SanitizeFloat(MaxLat),
			FString::SanitizeFloat(MaxLong),
			FString::SanitizeFloat(MinLat)
		}, OpenOptions);

	if (!bTranslateSuccess)
	{
		return false;
	}

	bool bWarpSuccess = GDALInterface::Warp(TempFile, OutputFile, {
		"-t_srs",
		CRS,
		"-ts",
		FString::FromInt(Pixels[0]),
		FString::FromInt(Pixels[1])
	});

	IFileManager::Get().Delete(*TempFile);

	return bWarpSuccess;
}

bool GDALInterface::SetCRSFromEPSG(OGRSpatialReference& InRs, int EPSG)
{
	OGRErr Err = InRs.importFromEPSG(EPSG);
	if (Err != OGRERR_NONE)
	{
		LCReporter::ShowError(
			FText::Format(
				LOCTEXT("StartupModuleError1", "Could not create spatial reference from EPSG {0} (Error {1})."),
				FText::AsNumber(EPSG, &FNumberFormattingOptions::DefaultNoGrouping()),
				FText::AsNumber(Err, &FNumberFormattingOptions::DefaultNoGrouping())
			)
		);
		return false;
	}
	InRs.SetAxisMappingStrategy(OAMS_TRADITIONAL_GIS_ORDER);
	return true;
}

bool GDALInterface::SetCRSFromUserInput(OGRSpatialReference& InRs, FString CRS, bool bDialog)
{
	OGRErr Err = InRs.SetFromUserInput(TCHAR_TO_ANSI(*CRS));
	if (Err != OGRERR_NONE)
	{
		if (bDialog)
		{
			LCReporter::ShowError(
				FText::Format(
					LOCTEXT("StartupModuleError1", "Could not create spatial reference from user input '{0}' (Error {1})."),
					FText::FromString(CRS),
					FText::AsNumber(Err, &FNumberFormattingOptions::DefaultNoGrouping())
				)
			);
		}
		return false;
	}
	InRs.SetAxisMappingStrategy(OAMS_TRADITIONAL_GIS_ORDER);
	return true;
}

bool GDALInterface::GetCoordinates(FVector4d& Coordinates, GDALDataset* Dataset)
{
	if (!Dataset) return false;

	double AdfTransform[6];
	if (Dataset->GetGeoTransform(AdfTransform) != CE_None)
	{
		UE_LOG(LogGDALInterface, Error, TEXT("GetGeoTransform failed on GDAL Dataset"));
		return false;
	}
		
	double LeftCoord	= AdfTransform[0];
	double RightCoord   = AdfTransform[0] + Dataset->GetRasterXSize()*AdfTransform[1];
	double TopCoord	 = AdfTransform[3];
	double BottomCoord  = AdfTransform[3] + Dataset->GetRasterYSize()*AdfTransform[5];
	
	Coordinates[0] = LeftCoord;
	Coordinates[1] = RightCoord;
	Coordinates[2] = BottomCoord;
	Coordinates[3] = TopCoord;
	return true;
}

bool GDALInterface::GetCoordinates(FVector4d& Coordinates, FString File)
{
	GDALDataset *Dataset = (GDALDataset *)GDALOpen(TCHAR_TO_UTF8(*File), GA_ReadOnly);
	if (!Dataset)
	{
		LCReporter::ShowError(
			FText::Format(
				LOCTEXT("GetCoordinatesError", "Could not open file '{0}' to read the coordinates.\n{1}"),
				FText::FromString(File),
				FText::FromString(FString(CPLGetLastErrorMsg()))
			)
		);
		return false;
	}

	bool bSuccess = GDALInterface::GetCoordinates(Coordinates, Dataset);
	if (!bSuccess)
	{
		LCReporter::ShowError(
			FText::Format(
				LOCTEXT("GetCoordinatesError", "Could not read coordinates from file '{0}'.\n{1}"),
				FText::FromString(File),
				FText::FromString(FString(CPLGetLastErrorMsg()))
			)
		);
	}
	GDALClose(Dataset);
	return bSuccess;
}

bool GDALInterface::GetCoordinates(FVector4d& Coordinates, TArray<FString> Files)
{
	double MinCoordWidth = DBL_MAX;
	double MaxCoordWidth = -DBL_MAX;
	double MinCoordHeight = DBL_MAX;
	double MaxCoordHeight = -DBL_MAX;

	if (Files.IsEmpty())
	{
		LCReporter::ShowError(
			LOCTEXT("GetCoordinatesError", "GetCoordinates requires a non-empty array of files.")
		);
		return false;
	}

	for (auto& File : Files)
	{
		FVector4d FileCoordinates;
		if (!GDALInterface::GetCoordinates(FileCoordinates, File)) return false;
		MinCoordWidth  = FMath::Min(MinCoordWidth, FileCoordinates[0]);
		MaxCoordWidth  = FMath::Max(MaxCoordWidth, FileCoordinates[1]);
		MinCoordHeight = FMath::Min(MinCoordHeight, FileCoordinates[2]);
		MaxCoordHeight = FMath::Max(MaxCoordHeight, FileCoordinates[3]);
	}

	Coordinates[0] = MinCoordWidth;
	Coordinates[1] = MaxCoordWidth;
	Coordinates[2] = MinCoordHeight;
	Coordinates[3] = MaxCoordHeight;

	return true;
}


OGRCoordinateTransformation *GDALInterface::MakeTransform(FString InCRS, FString OutCRS)
{
	OGRSpatialReference InRs, OutRs;
	if (
		!GDALInterface::SetCRSFromUserInput(InRs, InCRS) ||
		!GDALInterface::SetCRSFromUserInput(OutRs, OutCRS)
	)
	{
		LCReporter::ShowError(
			FText::Format(
				LOCTEXT("GDALInterface::MakeTransform::1", "Internal error while setting CRS.\n{0}"),
				FText::FromString(FString(CPLGetLastErrorMsg()))
			)
		);
		return nullptr;
	}

	OGRCoordinateTransformation *CoordinateTransformation = OGRCreateCoordinateTransformation(&InRs, &OutRs);
	if (!CoordinateTransformation )
	{
		LCReporter::ShowError(
			FText::Format(
				LOCTEXT("GDALInterface::MakeTransform::3", "Internal error while creating coordinate transformation.\n{0}"),
				FText::FromString(FString(CPLGetLastErrorMsg()))
			)
		);
		return nullptr;
	}

	return CoordinateTransformation;
}

bool GDALInterface::Transform(OGRCoordinateTransformation* CoordinateTransformation, double *Longitude, double *Latitude)
{
	if (!CoordinateTransformation)
	{
		LCReporter::ShowError(LOCTEXT("GDALInterface::Transform", "Invalid Coordinate Transformation"));
		return false;
	}
		
	if (!CoordinateTransformation->Transform(1, Longitude, Latitude))
	{
		LCReporter::ShowError(
			FText::Format(
				LOCTEXT("GDALInterface::Transform", "Internal error while transforming coordinates ({0}, {1}).\n{2}"),
				FText::AsNumber(*Longitude),
				FText::AsNumber(*Latitude),
				FText::FromString(FString(CPLGetLastErrorMsg()))
			)
		);
		return false;
	}
	return true;
}

bool GDALInterface::Transform2(OGRCoordinateTransformation* CoordinateTransformation, double *xs, double *ys)
{
	if (!CoordinateTransformation || !CoordinateTransformation->Transform(2, xs, ys))
	{
		LCReporter::ShowError(
			FText::Format(
				LOCTEXT("GDALInterface::Transform2", "Internal error while transforming coordinates.\n{0}"),
				FText::FromString(FString(CPLGetLastErrorMsg()))
			)
		);
		return false;
	}
	return true;
}

bool GDALInterface::ConvertCoordinates(double *Longitude, double *Latitude, FString InCRS, FString OutCRS)
{
	OGRCoordinateTransformation* CoordinateTransformation = MakeTransform(InCRS, OutCRS);
	bool bSuccess = Transform(CoordinateTransformation, Longitude, Latitude);
	OGRCoordinateTransformation::DestroyCT(CoordinateTransformation);
	return bSuccess;
}

bool GDALInterface::ConvertCoordinates2(double *xs, double *ys, FString InCRS, FString OutCRS)
{
	OGRCoordinateTransformation* CoordinateTransformation = MakeTransform(InCRS, OutCRS);
	bool bSuccess = Transform2(CoordinateTransformation, xs, ys);
	OGRCoordinateTransformation::DestroyCT(CoordinateTransformation);
	return bSuccess;
}

bool GDALInterface::ConvertCoordinates(FVector4d& OriginalCoordinates, bool bCrop, FVector4d& NewCoordinates, FString InCRS, FString OutCRS)
{
	OGRSpatialReference InRs, OutRs;
	if (!SetCRSFromUserInput(InRs, InCRS) || !SetCRSFromUserInput(OutRs, OutCRS)) return false;

	return ConvertCoordinates(OriginalCoordinates, bCrop, NewCoordinates, InRs, OutRs);
}

bool GDALInterface::ConvertCoordinates(FVector4d& OriginalCoordinates, FVector4d& Coordinates, FString InCRS, FString OutCRS)
{
	double MinCoordWidth = OriginalCoordinates[0];
	double MaxCoordWidth = OriginalCoordinates[1];
	double MinCoordHeight = OriginalCoordinates[2];
	double MaxCoordHeight = OriginalCoordinates[3];
	double xs[2] = { MinCoordWidth,  MaxCoordWidth  };
	double ys[2] = { MaxCoordHeight, MinCoordHeight };

	OGRSpatialReference InRs, OutRs;
	if (!SetCRSFromUserInput(InRs, InCRS) || !SetCRSFromUserInput(OutRs, OutCRS)) return false;

	OGRCoordinateTransformation* CoordinateTransformation = OGRCreateCoordinateTransformation(&InRs, &OutRs);
	if (!CoordinateTransformation || !CoordinateTransformation->Transform(2, xs, ys))
	{
		LCReporter::ShowError(
			LOCTEXT("GDALInterface::ConvertCoordinates", "Internal error while transforming coordinates.")
		);
		OGRCoordinateTransformation::DestroyCT(CoordinateTransformation);
		return false;
	}
	OGRCoordinateTransformation::DestroyCT(CoordinateTransformation);

	Coordinates[0] = xs[0];
	Coordinates[1] = xs[1];
	Coordinates[2] = ys[1];
	Coordinates[3] = ys[0];
	return true;
}

bool GDALInterface::ConvertCoordinates(FVector4d& OriginalCoordinates, bool bCrop, FVector4d& NewCoordinates, OGRSpatialReference InRs, OGRSpatialReference OutRs)
{
	double MinCoordWidth = OriginalCoordinates[0];
	double MaxCoordWidth = OriginalCoordinates[1];
	double MinCoordHeight = OriginalCoordinates[2];
	double MaxCoordHeight = OriginalCoordinates[3];

	double xs[4] = { MinCoordWidth,  MinCoordWidth,  MaxCoordWidth,  MaxCoordWidth };
	double ys[4] = { MinCoordHeight, MaxCoordHeight, MaxCoordHeight, MinCoordHeight };

	OGRCoordinateTransformation* CoordinateTransformation = OGRCreateCoordinateTransformation(&InRs, &OutRs);
	if (!CoordinateTransformation || !CoordinateTransformation->Transform(4, xs, ys))
	{
		LCReporter::ShowError(LOCTEXT("GDALInterface::ConvertCoordinates", "Internal error while transforming coordinates."));
		OGRCoordinateTransformation::DestroyCT(CoordinateTransformation);
		return false;
	}
	OGRCoordinateTransformation::DestroyCT(CoordinateTransformation);

	if (bCrop)
	{
		NewCoordinates[0] = FMath::Max(xs[0], xs[1]);
		NewCoordinates[1] = FMath::Min(xs[2], xs[3]);
		NewCoordinates[2] = FMath::Max(ys[0], ys[3]);
		NewCoordinates[3] = FMath::Min(ys[1], ys[2]);
	}
	else
	{
		NewCoordinates[0] = FMath::Min(xs[0], xs[1]);
		NewCoordinates[1] = FMath::Max(xs[2], xs[3]);
		NewCoordinates[2] = FMath::Min(ys[0], ys[3]);
		NewCoordinates[3] = FMath::Max(ys[1], ys[2]);
	}

	return true;
}

bool GDALInterface::GetPixels(FIntPoint& Pixels, FString File)
{
	GDALDataset *Dataset = (GDALDataset *)GDALOpen(TCHAR_TO_UTF8(*File), GA_ReadOnly);

	if (!Dataset) {
		LCReporter::ShowError(
			FText::Format(LOCTEXT("GetInsidePixelsError", "Could not open heightmap file '{0}' to read its size.\n{1}"),
				FText::FromString(File),
				FText::FromString(FString(CPLGetLastErrorMsg()))
			)
		);
		return false;
	}

	Pixels[0] = Dataset->GetRasterXSize();
	Pixels[1] = Dataset->GetRasterYSize();
	GDALClose(Dataset);
	return true;
}

bool GDALInterface::GetMinMax(FVector2D &MinMax, TArray<FString> Files)
{
	MinMax[0] = DBL_MAX;
	MinMax[1] = -DBL_MAX;

	for (auto& File : Files) {

		GDALDataset *Dataset = (GDALDataset *)GDALOpen(TCHAR_TO_UTF8(*File), GA_ReadOnly);

		if (!Dataset)
		{
			LCReporter::ShowError(
				FText::Format(LOCTEXT("GetMinMaxError", "Could not open heightmap file '{0}' to compute min/max altitudes.\n{1}"),
					FText::FromString(File),
					FText::FromString(FString(CPLGetLastErrorMsg()))
				)
			);
			return false;
		}
		
		double AdfMinMax[2];

		if (GDALComputeRasterMinMax(Dataset->GetRasterBand(1), false, AdfMinMax) != CE_None)
		{
			LCReporter::ShowError(
				FText::Format(LOCTEXT("GetMinMaxError2", "Could not compute min/max altitudes of file '{0}'.\n{1}"),
					FText::FromString(File),
					FText::FromString(FString(CPLGetLastErrorMsg()))
				)
			);
			GDALClose(Dataset);
			return false;
		}
		GDALClose(Dataset);

		MinMax[0] = FMath::Min(MinMax[0], AdfMinMax[0]);
		MinMax[1] = FMath::Max(MinMax[1], AdfMinMax[1]);
	}

	return true;
}

bool GDALInterface::HasValuesBelow(const FString &File, double Threshold)
{
	GDALDataset *Dataset = (GDALDataset *)GDALOpen(TCHAR_TO_UTF8(*File), GA_ReadOnly);
	if (!Dataset) return false;

	double MinMax[2];
	const bool bBelow = GDALComputeRasterMinMax(Dataset->GetRasterBand(1), false, MinMax) == CE_None && MinMax[0] < Threshold;
	GDALClose(Dataset);
	return bBelow;
}

FString GDALInterface::GetColorInterpretation(const FString &File)
{
	GDALDataset *Dataset = (GDALDataset *)GDALOpen(TCHAR_TO_UTF8(*File), GA_ReadOnly);
	if (!Dataset) {
		LCReporter::ShowError(
			FText::Format(LOCTEXT("GetColorInterpretationError", "Could not open file '{0}' to read color interpretation.\n{1}"),
				FText::FromString(File),
				FText::FromString(FString(CPLGetLastErrorMsg()))
			)
		);
		return "";
	}

	if (Dataset->GetRasterCount() < 1)
	{
		LCReporter::ShowError(
			FText::Format(LOCTEXT("GetColorInterpretationError2", "File '{0}' should have at least one band to read color interpretation"),
				FText::FromString(File)
			)
		);
		GDALClose(Dataset);
		return "";
	}

	GDALRasterBand* Band = Dataset->GetRasterBand(1);
	if (!Band) {
		LCReporter::ShowError(
			FText::Format(LOCTEXT("GetColorInterpretationError3", "Could not get band for file '{0}'"),
				FText::FromString(File),
				FText::FromString(FString(CPLGetLastErrorMsg()))
			)
		);
		GDALClose(Dataset);
		return "";
	}

	GDALColorInterp ColorInterp = Band->GetColorInterpretation();
	const char* ColorInterpName = GDALGetColorInterpretationName(ColorInterp);
	GDALClose(Dataset);

	return FString(ColorInterpName);
}

bool GDALInterface::ConvertToPNG(FString SourceFile, FString TargetFile, int MinAltitude, int MaxAltitude, int PrecisionPercent, bool bHideNoDataFlag)
{
	FString InputFile = SourceFile;
	FString RamVirtualFile = TEXT("/vsimem/temp_strip_nodata.vrt");
	
	// 1. Optionally create a RAM-only Virtual Dataset (VRT) that hides the NoData flag
	if (bHideNoDataFlag)
	{
		TArray<FString> VrtArgs;
		VrtArgs.Add("-of");
		VrtArgs.Add("VRT");
		VrtArgs.Add("-a_nodata");
		VrtArgs.Add("none");

		if (!Translate(SourceFile, RamVirtualFile, VrtArgs)) return false;
		
		InputFile = RamVirtualFile;
	}

	// 2. Perform the actual scaling
	TArray<FString> Args;
	Args.Add("-scale");
	Args.Add(FString::SanitizeFloat(MinAltitude));
	Args.Add(FString::SanitizeFloat(MaxAltitude));
	Args.Add("0");
	Args.Add("65535");
	Args.Add("-outsize");
	Args.Add(FString::Format(TEXT("{0}%"), { PrecisionPercent }));
	Args.Add(FString::Format(TEXT("{0}%"), { PrecisionPercent }));
	Args.Add("-ot");
	Args.Add("UInt16");
	Args.Add("-of");
	Args.Add("PNG");

	bool bResult = Translate(InputFile, TargetFile, Args);

	// 3. Clean up RAM file if it was created
	if (bHideNoDataFlag)
	{
		VSIUnlink(TCHAR_TO_UTF8(*RamVirtualFile));
	}

	return bResult;
}

bool GDALInterface::ConvertToPNG(FString SourceFile, FString TargetFile, bool bHideNoDataFlag)
{
	FString InputFile = SourceFile;
	FString RamVirtualFile = TEXT("/vsimem/temp_strip_nodata.vrt");
	
	if (bHideNoDataFlag)
	{
		TArray<FString> VrtArgs;
		VrtArgs.Add("-of");
		VrtArgs.Add("VRT");
		VrtArgs.Add("-a_nodata");
		VrtArgs.Add("none");

		if (!Translate(SourceFile, RamVirtualFile, VrtArgs)) return false;
		
		InputFile = RamVirtualFile;
	}

	TArray<FString> Args;
	Args.Add("-ot");
	Args.Add("UInt16");
	Args.Add("-of");
	Args.Add("PNG");

	bool bResult = Translate(InputFile, TargetFile, Args);

	if (bHideNoDataFlag)
	{
		VSIUnlink(TCHAR_TO_UTF8(*RamVirtualFile));
	}

	return bResult;
}

bool GDALInterface::ChangeResolution(FString SourceFile, FString TargetFile, int PrecisionPercent, FString ResamplingMethod)
{
	TArray<FString> Args;
	Args.Add("-outsize");
	Args.Add(FString::Format(TEXT("{0}%"), { PrecisionPercent }));
	Args.Add(FString::Format(TEXT("{0}%"), { PrecisionPercent }));
	Args.Add("-r");
	Args.Add(MoveTemp(ResamplingMethod));
	return Translate(SourceFile, TargetFile, Args);
}

bool GDALInterface::Translate(FString SourceFile, FString TargetFile, TArray<FString> Args, TArray<FString> OpenOptions)
{
	UE_LOG(LogGDALInterface, Log, TEXT("Opening SourceFile: '%s'"), *SourceFile);
	char** OpenOptionsArgv = nullptr;
	for (const FString& OpenOption : OpenOptions)
	{
		OpenOptionsArgv = CSLAddString(OpenOptionsArgv, TCHAR_TO_UTF8(*OpenOption));
	}
	GDALDatasetH SourceDataset = GDALOpenEx(TCHAR_TO_UTF8(*SourceFile), GDAL_OF_RASTER | GDAL_OF_READONLY, nullptr, OpenOptionsArgv, nullptr);
	CSLDestroy(OpenOptionsArgv);

	if (!SourceDataset)
	{
		LCReporter::ShowError(FText::Format(
			LOCTEXT("ConvertGDALOpenError", "Could not open file {0}."),
			FText::FromString(SourceFile)
		));
		return false;
	}
	UE_LOG(LogGDALInterface, Log, TEXT("Opened SourceFile: '%s'"), *SourceFile);

	char** TranslateArgv = nullptr;

	for (auto& Arg : Args)
	{
		TranslateArgv = CSLAddString(TranslateArgv, TCHAR_TO_UTF8(*Arg));
	}

	GDALTranslateOptions* Options = GDALTranslateOptionsNew(TranslateArgv, NULL);
	CSLDestroy(TranslateArgv);

	if (!Options)
	{
		FString Error = FString(CPLGetLastErrorMsg());
		LCReporter::ShowError(FText::Format(
			LOCTEXT("ConvertParseOptionsError", "Internal GDAL error while parsing GDALTranslate options for file {0}.\n{1}"),
			FText::FromString(SourceFile),
			FText::FromString(Error)
		));
		GDALClose(SourceDataset);
		return false;
	}

	UE_LOG(LogGDALInterface, Log, TEXT("Translating using gdal_translate --config GDAL_PAM_ENABLED NO %s \"%s\" \"%s\""),
		*FString::Join(Args, TEXT(" ")),
		*SourceFile,
		*TargetFile
	);

	GDALDataset* DstDataset = (GDALDataset *) GDALTranslate(TCHAR_TO_UTF8(*TargetFile), SourceDataset, Options, nullptr);
	GDALClose(SourceDataset);
	GDALTranslateOptionsFree(Options);

	if (!DstDataset)
	{
		FString Error = FString(CPLGetLastErrorMsg());
		UE_LOG(LogGDALInterface, Error, TEXT("Error while translating: %s to %s:\n%s"), *SourceFile, *TargetFile, *Error);
		LCReporter::ShowError(FText::Format(
			LOCTEXT("ConvertGDALTranslateError",
				"Internal GDALTranslate error on file {0}.\n{1}"),
			FText::FromString(SourceFile),
			FText::FromString(Error)
		));
		return false;
	}
		
	UE_LOG(LogGDALInterface, Log, TEXT("Finished translating: %s to %s"), *SourceFile, *TargetFile);
	GDALClose(DstDataset);

	return true;
}

bool GDALInterface::Merge(TArray<FString> SourceFiles, FString TargetFile, bool bStrict)
{
	UE_LOG(LogGDALInterface, Log, TEXT("Merging %s into %s"), *FString::Join(SourceFiles, TEXT(", ")), *TargetFile);
	const int NumFiles = SourceFiles.Num();
	
	char** papszSrcDSNames = nullptr;
	for (int i = 0; i < NumFiles; i++)
	{
		papszSrcDSNames = CSLAddString(papszSrcDSNames, TCHAR_TO_UTF8(*SourceFiles[i]));
	}

	char** papszArgv = bStrict ? CSLAddString(nullptr, "-strict") : nullptr;
	GDALBuildVRTOptions* Options = GDALBuildVRTOptionsNew(papszArgv, nullptr);
	CSLDestroy(papszArgv);

	int pbUsageError;
	GDALDatasetH DatasetVRT = GDALBuildVRT(
		TCHAR_TO_UTF8(*TargetFile),
		SourceFiles.Num(),
		NULL,
		papszSrcDSNames,
		Options,
		&pbUsageError
	);
	GDALBuildVRTOptionsFree(Options);
	CSLDestroy(papszSrcDSNames);
	
	if (!DatasetVRT)
	{
		LCReporter::ShowError(FText::Format(
			LOCTEXT("GDALInterfaceMergeError", "Could not merge the files {0}.\n{1}."),
			FText::FromString(FString::Join(SourceFiles, TEXT(", "))),
			FText::FromString(FString(CPLGetLastErrorMsg()))
		));
		return false;
	}

	GDALClose(DatasetVRT);
	UE_LOG(LogGDALInterface, Log, TEXT("Finished merging %s into %s"), *FString::Join(SourceFiles, TEXT(", ")), *TargetFile);
	return true;
}

bool GDALInterface::ReadHeightmapFromFile(FString File, int& OutWidth, int& OutHeight, TArray<float>& OutHeightmap)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("GDALInterface::ReadHeightmapFromFile");
	GDALDataset* Dataset = (GDALDataset*)GDALOpen(TCHAR_TO_UTF8(*File), GA_ReadOnly);

	if (!Dataset)
	{
		LCReporter::ShowError(
			FText::Format(LOCTEXT("GDALInterface::ReadHeightsFromFile", "Could not open file '{0}' to read heightmap."),
				FText::FromString(File)
			)
		);
		return false;
	}

	OutWidth = Dataset->GetRasterXSize();
	OutHeight = Dataset->GetRasterYSize();
	int NumBands = Dataset->GetRasterCount();

	if (NumBands != 1)
	{
		UE_LOG(LogGDALInterface, Error, TEXT("Could not read heightmap, expecting one band and got %d."), NumBands);
		GDALClose(Dataset);
		return false;
	}

	UE_LOG(LogGDALInterface, Log, TEXT("Reading heightmap from image %s of size %d x %d"), *File, OutWidth, OutHeight);

	const int64 SampleCount = (int64)OutWidth * OutHeight;
	GDALRasterBand* Band = Dataset->GetRasterBand(1);
	if (OutWidth <= 0 || OutHeight <= 0 || SampleCount > MAX_int32 || !Band)
	{
		GDALClose(Dataset);
		return false;
	}
	int bHasNoData = 0;
	const double NoData = Band->GetNoDataValue(&bHasNoData);

	OutHeightmap.Reset();
	OutHeightmap.SetNumUninitialized((int32)SampleCount);

	if (Band->RasterIO(GF_Read, 0, 0, OutWidth, OutHeight, OutHeightmap.GetData(), OutWidth, OutHeight, GDT_Float32, 0, 0) != CE_None)
	{
		GDALClose(Dataset);
		OutHeightmap.Reset();
		UE_LOG(LogGDALInterface, Error, TEXT("Could not read heightmap in buffer."));
		return false;
	}

	const float NoDataFloat = static_cast<float>(NoData);
	for (float& Value : OutHeightmap)
	{
		if (!FMath::IsFinite(Value) || (bHasNoData && Value == NoDataFloat))
		{
			Value = NAN;
		}
	}

	GDALClose(Dataset);
	UE_LOG(LogGDALInterface, Log, TEXT("Finished reading heightmap from image %s of size %d x %d"), *File, OutWidth, OutHeight);
	return true;
}

namespace
{
	bool HasAlphaBand(GDALDataset* Dataset)
	{
		const int NumBands = Dataset ? Dataset->GetRasterCount() : 0;
		return NumBands > 0 && Dataset->GetRasterBand(NumBands)->GetColorInterpretation() == GCI_AlphaBand;
	}
}

bool GDALInterface::ReadColorsFromFile(FString File, int &OutWidth, int &OutHeight, TArray<FColor> &OutColors)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("GDALInterface::ReadColorsFromFile");
	GDALDataset *Dataset = (GDALDataset *)GDALOpen(TCHAR_TO_UTF8(*File), GA_ReadOnly);
	if (!Dataset)
	{
		LCReporter::ShowError(
			FText::Format(LOCTEXT("GDALInterface::ReadTextureFromFile", "Could not open file '{0}' to create a texture."),
				FText::FromString(File)
			)
		);
		return false;
	}
	ON_SCOPE_EXIT { GDALClose(Dataset); };

	OutWidth = Dataset->GetRasterXSize();
	OutHeight = Dataset->GetRasterYSize();
	const int NumBands = Dataset->GetRasterCount();

	UE_LOG(LogGDALInterface, Log, TEXT("Reading colors from image %s of size %d x %d with %d band(s)"), *File, OutWidth, OutHeight, NumBands);

	const int64 PixelCount = (int64)OutWidth * OutHeight;
	if (OutWidth <= 0 || OutHeight <= 0 || NumBands <= 0 || PixelCount > MAX_int32)
	{
		return false;
	}
	const bool bGrayAlpha = NumBands == 2 && HasAlphaBand(Dataset);
	OutColors.Reset();
	if (NumBands >= 4)
	{
		OutColors.SetNumUninitialized((int32)PixelCount);
	}
	else
	{
		OutColors.Init(FColor::Black, (int32)PixelCount);
	}

	const GSpacing PixelSpace = sizeof(FColor);
	const GSpacing LineSpace = (GSpacing)OutWidth * PixelSpace;
	uint8* BasePtr = reinterpret_cast<uint8*>(OutColors.GetData());
	CPLErr Err = CE_None;

#if PLATFORM_LITTLE_ENDIAN
	if (NumBands >= 4)
	{
		int BandMap[4] = { 3, 2, 1, 4 };
		Err = Dataset->RasterIO(GF_Read, 0, 0, OutWidth, OutHeight, BasePtr, OutWidth, OutHeight, GDT_Byte, 4, BandMap, PixelSpace, LineSpace, 1);
	}
	else if (NumBands == 3)
	{
		int BandMap[3] = { 3, 2, 1 };
		Err = Dataset->RasterIO(GF_Read, 0, 0, OutWidth, OutHeight, BasePtr, OutWidth, OutHeight, GDT_Byte, 3, BandMap, PixelSpace, LineSpace, 1);
	}
	else if (bGrayAlpha)
	{
		int BandMap[2] = { 1, 2 };
		Err = Dataset->RasterIO(GF_Read, 0, 0, OutWidth, OutHeight, BasePtr + 2, OutWidth, OutHeight, GDT_Byte, 2, BandMap, PixelSpace, LineSpace, 1);
		if (Err == CE_None)
		{
			for (FColor& C : OutColors) { C.B = C.R; C.G = C.R; }
		}
	}
	else if (NumBands == 2)
	{
		int BandMap[2] = { 2, 1 };
		Err = Dataset->RasterIO(GF_Read, 0, 0, OutWidth, OutHeight, BasePtr + 1, OutWidth, OutHeight, GDT_Byte, 2, BandMap, PixelSpace, LineSpace, 1);
	}
	else
	{
		int BandMap[1] = { 1 };
		Err = Dataset->RasterIO(GF_Read, 0, 0, OutWidth, OutHeight, BasePtr + 2, OutWidth, OutHeight, GDT_Byte, 1, BandMap, PixelSpace, LineSpace, 1);
		if (Err == CE_None)
		{
			for (FColor& C : OutColors) { C.B = C.R; C.G = C.R; }
		}
	}
#else
	if (NumBands >= 4)
	{
		int BandMap[4] = { 4, 1, 2, 3 };
		Err = Dataset->RasterIO(GF_Read, 0, 0, OutWidth, OutHeight, BasePtr, OutWidth, OutHeight, GDT_Byte, 4, BandMap, PixelSpace, LineSpace, 1);
	}
	else if (bGrayAlpha)
	{
		int BandMap[2] = { 2, 1 };
		Err = Dataset->RasterIO(GF_Read, 0, 0, OutWidth, OutHeight, BasePtr, OutWidth, OutHeight, GDT_Byte, 2, BandMap, PixelSpace, LineSpace, 1);
		if (Err == CE_None)
		{
			for (FColor& C : OutColors) { C.G = C.R; C.B = C.R; }
		}
	}
	else
	{
		int BandMap[3] = { 1, 2, 3 };
		Err = Dataset->RasterIO(GF_Read, 0, 0, OutWidth, OutHeight, BasePtr + 1, OutWidth, OutHeight, GDT_Byte, NumBands, BandMap, PixelSpace, LineSpace, 1);
		if (Err == CE_None && NumBands == 1)
		{
			for (FColor& C : OutColors) { C.G = C.R; C.B = C.R; }
		}
	}
#endif

	if (Err != CE_None)
	{
		UE_LOG(LogGDALInterface, Error, TEXT("Could not read color bands from '%s'."), *File);
		OutColors.Reset();
		return false;
	}

	return true;
}

namespace
{
	bool TryGetUniformByteRGBNoData(GDALDataset* Dataset, uint8& OutNoData)
	{
		if (!Dataset || Dataset->GetRasterCount() != 3) return false;
		double FirstValue = 0;
		for (int i = 1; i <= 3; i++)
		{
			GDALRasterBand* Band = Dataset->GetRasterBand(i);
			if (!Band || Band->GetRasterDataType() != GDT_Byte || Band->GetColorInterpretation() == GCI_AlphaBand) return false;
			int bHasNoData = 0;
			const double Value = Band->GetNoDataValue(&bHasNoData);
			if (!bHasNoData || Value < 0 || Value > 255 || FMath::FloorToDouble(Value) != Value) return false;
			if (i == 1) FirstValue = Value;
			else if (Value != FirstValue) return false;
		}
		OutNoData = (uint8) FMath::RoundToInt(FirstValue);
		return true;
	}

	bool HasEdgeNoDataRun(GDALDataset* Dataset, int XOff, int YOff, int SizeX, int SizeY, uint8 NoData, int MinRun)
	{
		const int Count = SizeX * SizeY;
		TArray<uint8> R, G, B;
		R.SetNumUninitialized(Count);
		G.SetNumUninitialized(Count);
		B.SetNumUninitialized(Count);
		if (
			Dataset->GetRasterBand(1)->RasterIO(GF_Read, XOff, YOff, SizeX, SizeY, R.GetData(), SizeX, SizeY, GDT_Byte, 0, 0) != CE_None ||
			Dataset->GetRasterBand(2)->RasterIO(GF_Read, XOff, YOff, SizeX, SizeY, G.GetData(), SizeX, SizeY, GDT_Byte, 0, 0) != CE_None ||
			Dataset->GetRasterBand(3)->RasterIO(GF_Read, XOff, YOff, SizeX, SizeY, B.GetData(), SizeX, SizeY, GDT_Byte, 0, 0) != CE_None
		)
		{
			return false;
		}
		const int Needed = FMath::Min(MinRun, Count);
		int Run = 0;
		for (int i = 0; i < Count; i++)
		{
			if (R[i] == NoData && G[i] == NoData && B[i] == NoData)
			{
				if (++Run >= Needed) return true;
			}
			else
			{
				Run = 0;
			}
		}
		return false;
	}

	bool HasBorderNoDataRun(GDALDataset* Dataset, uint8 NoData, int MinRun = 8)
	{
		const int Width = Dataset->GetRasterXSize();
		const int Height = Dataset->GetRasterYSize();
		if (Width <= 0 || Height <= 0) return false;
		return
			HasEdgeNoDataRun(Dataset, 0, 0, Width, 1, NoData, MinRun) ||
			HasEdgeNoDataRun(Dataset, 0, Height - 1, Width, 1, NoData, MinRun) ||
			HasEdgeNoDataRun(Dataset, 0, 0, 1, Height, NoData, MinRun) ||
			HasEdgeNoDataRun(Dataset, Width - 1, 0, 1, Height, NoData, MinRun);
	}

	GDALDataset* StripNearNoDataCollar(GDALDataset* SrcDataset, uint8 NoData)
	{
		const FString Color = FString::Printf(TEXT("%d,%d,%d"), NoData, NoData, NoData);
		const TArray<FString> NearblackArgs = {
			TEXT("-of"), TEXT("MEM"),
			TEXT("-alg"), TEXT("floodfill"),
			TEXT("-setalpha"),
			TEXT("-color"), Color,
			TEXT("-near"), TEXT("15"),
			TEXT("-nb"), TEXT("2")
		};
		char** Argv = nullptr;
		for (const FString& Arg : NearblackArgs)
		{
			Argv = CSLAddString(Argv, TCHAR_TO_UTF8(*Arg));
		}

		GDALNearblackOptions* Options = GDALNearblackOptionsNew(Argv, nullptr);
		CSLDestroy(Argv);
		if (!Options) return nullptr;

		int UsageError = 0;
		GDALDataset* Cleaned = (GDALDataset*) GDALNearblack("", nullptr, SrcDataset, Options, &UsageError);
		GDALNearblackOptionsFree(Options);
		if (!Cleaned) return nullptr;

		const int SrcBands = SrcDataset->GetRasterCount();
		const int DstBands = Cleaned->GetRasterCount();
		for (int i = 1; i <= DstBands; i++)
		{
			GDALRasterBand* DstBand = Cleaned->GetRasterBand(i);
			if (!DstBand) continue;
			DstBand->DeleteNoDataValue();
			if (i <= SrcBands)
			{
				if (GDALRasterBand* SrcBand = SrcDataset->GetRasterBand(i))
				{
					DstBand->SetColorInterpretation(SrcBand->GetColorInterpretation());
				}
			}
		}

		return Cleaned;
	}

	bool WarpDataset(GDALDatasetH SrcDataset, const FString& SourceFile, const FString& TargetFile, const TArray<FString>& Args)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE_STR("GDALInterface::WarpDataset");
		TArray<FString> FinalArgs = Args;
		if (!FinalArgs.Contains(TEXT("-wm")))
		{
			FinalArgs.Add(TEXT("-wm"));
			FinalArgs.Add(TEXT("128"));
		}
		bool bHasNumThreads = false;
		for (const FString& Arg : FinalArgs)
		{
			if (Arg.StartsWith(TEXT("NUM_THREADS=")))
			{
				bHasNumThreads = true;
				break;
			}
		}
		if (!bHasNumThreads)
		{
			FinalArgs.Add(TEXT("-wo"));
			FinalArgs.Add(TEXT("NUM_THREADS=2"));
		}

		UE_LOG(LogGDALInterface, Log, TEXT("Reprojecting using gdalwarp --config GDAL_PAM_ENABLED NO %s \"%s\" \"%s\""),
			*FString::Join(FinalArgs, TEXT(" ")),
			*SourceFile,
			*TargetFile
		);

		char** WarpArgv = nullptr;
		for (const FString& Arg : FinalArgs)
		{
			WarpArgv = CSLAddString(WarpArgv, TCHAR_TO_UTF8(*Arg));
		}

		GDALWarpAppOptions* Options = GDALWarpAppOptionsNew(WarpArgv, NULL);
		CSLDestroy(WarpArgv);

		if (!Options)
		{
			LCReporter::ShowError(FText::Format(
				LOCTEXT("GDALWarpError", "Could not parse gdalwarp options for file {0}.\nError: {1}"),
				FText::FromString(SourceFile),
				FText::FromString(FString(CPLGetLastErrorMsg()))
			));
			return false;
		}

		int WarpError = 0;
		GDALDataset* WarpedDataset = (GDALDataset*) GDALWarp(TCHAR_TO_UTF8(*TargetFile), nullptr, 1, &SrcDataset, Options, &WarpError);
		GDALWarpAppOptionsFree(Options);

		if (!WarpedDataset)
		{
			LCReporter::ShowError(FText::Format(
				LOCTEXT("GDALWarpError", "Internal GDALWarp error ({0}):\n{1}"),
				FText::AsNumber(WarpError, &FNumberFormattingOptions::DefaultNoGrouping()),
				FText::FromString(FString(CPLGetLastErrorMsg()))
			));
			return false;
		}
		GDALClose(WarpedDataset);

		UE_LOG(LogGDALInterface, Log, TEXT("Finished reprojecting using gdalwarp --config GDAL_PAM_ENABLED NO %s \"%s\" \"%s\""),
			*FString::Join(FinalArgs, TEXT(" ")),
			*SourceFile,
			*TargetFile
		);

		return true;
	}
}

bool GDALInterface::Warp(TArray<FString> SourceFiles, FString TargetFile, FString InCRS, FString OutCRS, bool bCrop, int NoData)
{
	check(SourceFiles.Num() > 0);

	if (SourceFiles.Num() == 1) return Warp(SourceFiles[0], TargetFile, InCRS, OutCRS, bCrop, NoData);
	else
	{
		FString MergedFile = FPaths::Combine(FPaths::GetPath(TargetFile), FPaths::GetBaseFilename(TargetFile) + ".vrt");
		return Merge(SourceFiles, MergedFile) && Warp(MergedFile, TargetFile, InCRS, OutCRS, bCrop, NoData);
	}
}

bool GDALInterface::Warp(FString SourceFile, FString TargetFile, TArray<FString> Args)
{
	GDALDatasetH SrcDataset = GDALOpen(TCHAR_TO_UTF8(*SourceFile), GA_ReadOnly);

	if (!SrcDataset)
	{
		LCReporter::ShowError(FText::Format(
			LOCTEXT("GDALWarpOpenError", "Could not open file {0}.\n{1}"),
			FText::FromString(SourceFile),
			FText::FromString(FString(CPLGetLastErrorMsg()))
		));

		return false;
	}

	ON_SCOPE_EXIT { GDALClose(SrcDataset); };
	return WarpDataset(SrcDataset, SourceFile, TargetFile, Args);
}

bool GDALInterface::Warp(FString SourceFile, FString TargetFile, FString InCRS, FString OutCRS, bool bCrop, int NoData)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("GDALInterface::Warp");
	GDALDataset* SrcDataset = (GDALDataset*) GDALOpen(TCHAR_TO_UTF8(*SourceFile), GA_ReadOnly);
	if (!SrcDataset)
	{
		LCReporter::ShowError(FText::Format(
			LOCTEXT("GDALWarpOpenError", "Could not open file {0}.\n{1}"),
			FText::FromString(SourceFile),
			FText::FromString(FString(CPLGetLastErrorMsg()))
		));
		return false;
	}
	ON_SCOPE_EXIT { if (SrcDataset) GDALClose(SrcDataset); };

	TArray<FString> Args;
	Args.Add("-r");
	Args.Add("bilinear");
	if (!InCRS.IsEmpty())
	{
		Args.Add("-s_srs");
		Args.Add(InCRS);
	}
	Args.Add("-t_srs");
	Args.Add(OutCRS);

	FVector4d Coordinates, Converted;
	OGRSpatialReference InRs, OutRs;
	const bool bOutOk = SetCRSFromUserInput(OutRs, OutCRS);
	if (bCrop && !bOutOk) return false;
	const bool bOutGeographic = bOutOk && OutRs.IsGeographic();
	bool bInRsReady = false;

	if (bCrop || bOutGeographic)
	{
		if (!GDALInterface::GetCoordinates(Coordinates, SrcDataset)) return false;
		if (!SetCRSFromUserInput(InRs, InCRS, false) && !SetCRSFromDataset(InRs, SrcDataset, true)) return false;
		bInRsReady = true;
		if (!GDALInterface::ConvertCoordinates(Coordinates, bCrop, Converted, InRs, OutRs)) return false;
		bool bAddExtent = bCrop;

		if (bOutGeographic)
		{
			if (Converted[0] > Converted[1])
			{
				if (Converted[1] <= -179.999) Converted[1] += 360;
				else if (Converted[0] >= 179.999) Converted[0] -= 360;
				bAddExtent = true;
			}
			else if (Converted[1] >= 179.999 || Converted[0] <= -179.999) bAddExtent = true;
		}

		if (bAddExtent)
		{
			Args.Add("-te");
			Args.Add(FString::SanitizeFloat(FMath::Min(Converted[0], Converted[1])));
			Args.Add(FString::SanitizeFloat(FMath::Min(Converted[2], Converted[3])));
			Args.Add(FString::SanitizeFloat(FMath::Max(Converted[0], Converted[1])));
			Args.Add(FString::SanitizeFloat(FMath::Max(Converted[2], Converted[3])));
		}
	}

	int NumBands = SrcDataset->GetRasterCount();
	bool bHasAlpha = HasAlphaBand(SrcDataset);
	uint8 RGBNoData = 0;
	const bool bUniformRGBNoData = !bHasAlpha && TryGetUniformByteRGBNoData(SrcDataset, RGBNoData);
	const bool bNeedsCollarStrip = bUniformRGBNoData && HasBorderNoDataRun(SrcDataset, RGBNoData);

	if (bCrop && bInRsReady && bOutOk && !bUniformRGBNoData && Coordinates[0] <= Coordinates[1])
	{
		GDALDriver* Driver = SrcDataset->GetDriver();
		const bool bIsGTiff = Driver && FCStringAnsi::Stricmp(Driver->GetDescription(), "GTiff") == 0;
		const FString TargetExt = FPaths::GetExtension(TargetFile);
		const bool bTargetIsTiff = TargetExt.Equals(TEXT("tif"), ESearchCase::IgnoreCase) || TargetExt.Equals(TEXT("tiff"), ESearchCase::IgnoreCase);
		bool bSingleFile = false;
		if (bIsGTiff && bTargetIsTiff)
		{
			char** FileList = SrcDataset->GetFileList();
			bSingleFile = FileList && FileList[0] && !FileList[1];
			CSLDestroy(FileList);
		}
		OGRSpatialReference EmbeddedRs;
		const bool bHasEmbeddedCRS = bSingleFile && SetCRSFromDataset(EmbeddedRs, SrcDataset, false) && !EmbeddedRs.IsEmpty();
		double GeoTransform[6];
		const bool bNorthUp = bHasEmbeddedCRS && SrcDataset->GetGeoTransform(GeoTransform) == CE_None && GeoTransform[1] > 0 && GeoTransform[2] == 0 && GeoTransform[4] == 0 && GeoTransform[5] < 0;
		if (bNorthUp && EmbeddedRs.IsSame(&OutRs) && InRs.IsSame(&OutRs))
			{
				TRACE_CPUPROFILER_EVENT_SCOPE_STR("GDALInterface::Warp::CopyNoOp");
				GDALClose(SrcDataset);
				SrcDataset = nullptr;
				if (FPaths::IsSamePath(SourceFile, TargetFile)) return true;
				if (IFileManager::Get().Copy(*TargetFile, *SourceFile) == COPY_OK) return true;
				SrcDataset = (GDALDataset*) GDALOpen(TCHAR_TO_UTF8(*SourceFile), GA_ReadOnly);
				if (!SrcDataset) return false;
			}
	}

	if (bUniformRGBNoData)
	{
		if (bNeedsCollarStrip)
		{
			if (GDALDataset* Cleaned = StripNearNoDataCollar(SrcDataset, RGBNoData))
			{
				GDALClose(SrcDataset);
				SrcDataset = Cleaned;
				NumBands = SrcDataset->GetRasterCount();
				bHasAlpha = HasAlphaBand(SrcDataset);
			}
		}
		else
		{
			Args.Add("-srcnodata");
			Args.Add("None");
		}
	}

	if (NumBands > 1)
	{
		Args.Add("-wo");
		Args.Add("UNIFIED_SRC_NODATA=YES");
	}

	if (!bCrop || bHasAlpha || NumBands >= 3)
	{
		Args.Add("-wo");
		Args.Add("INIT_DEST=0");
		if (!bCrop && !bHasAlpha) Args.Add("-dstalpha");
	}
	else
	{
		if (NumBands == 1 && NoData < 0)
		{
			GDALRasterBand* FirstBand = SrcDataset->GetRasterBand(1);
			const GDALDataType BandType = FirstBand ? FirstBand->GetRasterDataType() : GDT_Unknown;
			if (BandType == GDT_Byte || BandType == GDT_UInt16 || BandType == GDT_UInt32)
			{
				Args.Add("-ot");
				Args.Add("Float32");
			}
		}
		Args.Add("-dstnodata");
		Args.Add(FString::SanitizeFloat(NoData));
	}

	return WarpDataset(SrcDataset, SourceFile, TargetFile, Args);
}

namespace
{
	constexpr const TCHAR* OtherTagsField = TEXT("other_tags");

	void SkipSpaces(const FString& Text, int32& Index)
	{
		while (Index < Text.Len() && FChar::IsWhitespace(Text[Index])) Index++;
	}

	bool ReadQuoted(const FString& Text, int32& Index, FString& Out)
	{
		SkipSpaces(Text, Index);
		if (Index >= Text.Len() || Text[Index] != TEXT('"')) return false;
		Out.Reset();
		for (Index++; Index < Text.Len(); Index++)
		{
			if (Text[Index] == TEXT('"')) { Index++; return true; }
			if (Text[Index] == TEXT('\\') && Index + 1 < Text.Len()) Index++;
			Out.AppendChar(Text[Index]);
		}
		return false;
	}

	void AddOtherTags(const FString& OtherTags, TMap<FString, FString>& Fields)
	{
		FString Key, Value;
		int32 Index = 0;
		while (ReadQuoted(OtherTags, Index, Key))
		{
			SkipSpaces(OtherTags, Index);
			if (!FStringView(OtherTags).Mid(Index, 2).Equals(TEXT("=>"))) return;
			Index += 2;
			if (!ReadQuoted(OtherTags, Index, Value)) return;
			FString* Existing = Fields.Find(Key);
			if (!Existing || Existing->IsEmpty()) Fields.Add(Key, Value);
			SkipSpaces(OtherTags, Index);
			if (Index < OtherTags.Len() && OtherTags[Index] == TEXT(',')) Index++;
		}
	}
}

TMap<FString, FString> GDALInterface::FieldsFromFeature(OGRFeature* Feature)
{
	TMap<FString, FString> Result;
	FString OtherTags;

	int n = Feature->GetFieldCount();

	for (int i = 0; i < n; i++)
	{
		FString Key = FString(Feature->GetFieldDefnRef(i)->GetNameRef());
		FString Value = FString(UTF8_TO_TCHAR(Feature->GetFieldAsString(i)));
		if (Key == OtherTagsField) OtherTags = MoveTemp(Value);
		else Result.Add(Key, Value);
	}

	AddOtherTags(OtherTags, Result);
	return Result;
}

void GDALInterface::AddPointLists(OGRMultiPolygon* MultiPolygon, TArray<FPointList> &PointLists, TMap<FString, FString> &Fields, bool bExteriorRingsOnly)
{
	for (OGRPolygon* &Polygon : MultiPolygon)
	{
		AddPointLists(Polygon, PointLists, Fields, bExteriorRingsOnly);
	}
}

const double Radius = 6378137.0;
const double HalfPerimeter = PI * Radius;
const double Perimeter = 2 * HalfPerimeter;

void GDALInterface::XYZTileToEPSG3857(double X, double Y, int Zoom, double& OutLong, double& OutLat)
{
	double N = 1 << Zoom;
	OutLong = X * Perimeter / N - HalfPerimeter;
	OutLat  = HalfPerimeter - Y * Perimeter / N;
}

void GDALInterface::EPSG3857ToXYZTile(double Long, double Lat, int Zoom, int& OutX, int& OutY)
{
	double N = 1 << Zoom;
	OutX = (Long + HalfPerimeter) * N / Perimeter;
	OutY = (HalfPerimeter - Lat) * N / Perimeter;
}

void GDALInterface::AddPointLists(OGRPolygon* Polygon, TArray<FPointList> &PointLists, TMap<FString, FString> &Fields, bool bExteriorRingsOnly)
{
	TMap<FString, FString> RingFields = Fields;
	if (!bExteriorRingsOnly && Polygon->getNumInteriorRings() > 0)
	{
		RingFields.Add(UOSMUserData::PolygonField, FGuid::NewGuid().ToString());
	}

	if (OGRLinearRing* ExteriorRing = Polygon->getExteriorRing())
	{
		RingFields.Add(UOSMUserData::RingField, UOSMUserData::RingOuter);
		AddPointList(ExteriorRing, PointLists, RingFields);
	}
	if (bExteriorRingsOnly) return;

	RingFields.Add(UOSMUserData::RingField, UOSMUserData::RingInner);
	for (int i = 0; i < Polygon->getNumInteriorRings(); i++)
	{
		AddPointList(Polygon->getInteriorRing(i), PointLists, RingFields);
	}
}

void GDALInterface::AddPointList(OGRLineString* LineString, TArray<FPointList> &PointLists, TMap<FString, FString> &Fields)
{
	FPointList NewList;
	NewList.Fields = Fields;
	for (OGRPoint &Point : LineString)
	{
		NewList.Points.Add(Point);
	}
	PointLists.Add(NewList);
}

void GDALInterface::AddPointList(OGRPoint* Point, TArray<FPointList> &PointLists, TMap<FString, FString> &Fields)
{
	FPointList NewList;
	NewList.Fields = Fields;
	NewList.Points.Add(*Point);
	PointLists.Add(NewList);
}

void GDALInterface::AddPointLists(OGRMultiLineString* MultiLineString, TArray<FPointList> &PointLists, TMap<FString, FString> &Fields)
{
	for (OGRGeometry* Geometry : MultiLineString)
	{
		if (OGRLineString* LineString = Geometry->toLineString())
		{
			AddPointList(LineString, PointLists, Fields);
		}
	}
}

namespace
{
	struct FGDALDatasetCloser
	{
		void operator()(GDALDataset* Dataset) const { GDALClose(Dataset); }
	};

	struct FCoordinateTransformationDestroyer
	{
		void operator()(OGRCoordinateTransformation* Transformation) const { OGRCoordinateTransformation::DestroyCT(Transformation); }
	};

	using FCoordinateTransformationPtr = TUniquePtr<OGRCoordinateTransformation, FCoordinateTransformationDestroyer>;
	using FGDALDatasetPtr = TUniquePtr<GDALDataset, FGDALDatasetCloser>;

	OGRPolygon MakeBoxPolygon(double MinX, double MaxX, double MinY, double MaxY)
	{
		OGRLinearRing Ring;
		Ring.addPoint(MinX, MinY);
		Ring.addPoint(MaxX, MinY);
		Ring.addPoint(MaxX, MaxY);
		Ring.addPoint(MinX, MaxY);
		Ring.addPoint(MinX, MinY);
		OGRPolygon Box;
		Box.addRing(&Ring);
		return Box;
	}

	template<typename PolygonVisitor>
	void ForEachPolygon(const OGRGeometry* Geometry, PolygonVisitor&& Visit)
	{
		if (!Geometry) return;
		const OGRwkbGeometryType Type = wkbFlatten(Geometry->getGeometryType());
		if (Type == wkbPolygon) Visit(Geometry->toPolygon());
		else if (Type == wkbMultiPolygon || Type == wkbGeometryCollection) for (const OGRGeometry* Sub : *Geometry->toGeometryCollection()) ForEachPolygon(Sub, Visit);
	}

	void AddPolygons(OGRMultiPolygon* Target, const OGRGeometry* Source)
	{
		ForEachPolygon(Source, [Target](const OGRPolygon* Polygon) { Target->addGeometry(Polygon); });
	}

	template<typename FeatureVisitor>
	void ForEachFeatureGeometry(GDALDataset* Dataset, bool bToWGS84, const double* Bounds4326, FeatureVisitor&& Visit)
	{
		TMap<OGRLayer*, FCoordinateTransformationPtr> LayerTransforms;
		TSet<OGRLayer*> FailedLayers;
		if (bToWGS84)
		{
			for (int i = 0, n = Dataset->GetLayerCount(); i < n; i++)
			{
				OGRLayer* Layer = Dataset->GetLayer(i);
				if (!Layer) continue;
				OGRCoordinateTransformation* ToWGS84 = nullptr;
				if (!GDALInterface::PrepareLayerForWGS84(Layer, Bounds4326, ToWGS84))
				{
					LCReporter::ShowError(FText::Format(LOCTEXT("LayerNoCT", "Could not create a coordinate transformation from layer {0} to WGS84: {1}"), FText::AsNumber(i), FText::FromString(FString(CPLGetLastErrorMsg()))));
					FailedLayers.Add(Layer);
					continue;
				}
				if (ToWGS84) LayerTransforms.Add(Layer, FCoordinateTransformationPtr(ToWGS84));
			}
			Dataset->ResetReading();
		}

		OGRLayer* Layer = nullptr;
		while (OGRFeature* Feature = Dataset->GetNextFeature(&Layer, nullptr, nullptr, nullptr))
		{
			OGRGeometry* Geometry = Feature->GetGeometryRef();
			const FCoordinateTransformationPtr* ToWGS84 = LayerTransforms.Find(Layer);
			if (!FailedLayers.Contains(Layer) && Geometry && (!ToWGS84 || Geometry->transform(ToWGS84->Get()) == OGRERR_NONE))
			{
				Visit(Feature, Geometry);
			}
			OGRFeature::DestroyFeature(Feature);
		}
	}
}

TArray<FPointList> GDALInterface::GetPointLists(GDALDataset *Dataset, TSet<FString> &AlreadyHandledFeatures, bool bAddSinglePoints, bool bToWGS84, const double* Bounds4326, bool bExteriorRingsOnly, TSet<FString>* OutSkippedFeatures, bool bPolygonsOnly)
{
	TArray<FPointList> PointLists;
	int NumFeatures = 0;
	ForEachFeatureGeometry(Dataset, bToWGS84, Bounds4326, [&](OGRFeature* Feature, OGRGeometry* Geometry)
	{
		OGRwkbGeometryType GeometryType = wkbFlatten(Geometry->getGeometryType());
		if (bPolygonsOnly && GeometryType != wkbPolygon && GeometryType != wkbMultiPolygon)
		{
			return;
		}

		TMap<FString, FString> Fields = FieldsFromFeature(Feature);
		TArray<FString> FeatureIds;
		if (!AddFeature(AlreadyHandledFeatures, Fields, &FeatureIds))
		{
			if (OutSkippedFeatures) OutSkippedFeatures->Append(FeatureIds);
			return;
		}
		NumFeatures += 1;

		if (GeometryType == wkbMultiPolygon)
		{
			AddPointLists(Geometry->toMultiPolygon(), PointLists, Fields, bExteriorRingsOnly);
		}
		else if (GeometryType == wkbPolygon)
		{
			AddPointLists(Geometry->toPolygon(), PointLists, Fields, bExteriorRingsOnly);
		}
		else if (GeometryType == wkbLineString)
		{
			AddPointList(Geometry->toLineString(), PointLists, Fields);
		}
		else if (GeometryType == wkbPoint)
		{
			if (bAddSinglePoints)
			{
				AddPointList(Geometry->toPoint(), PointLists, Fields);
			}
		}
		else if (GeometryType == wkbMultiLineString)
		{
			AddPointLists(Geometry->toMultiLineString(), PointLists, Fields);
		}
		else
		{
			UE_LOG(LogGDALInterface, Warning, TEXT("Found an unsupported feature %d"), GeometryType);
		}
	});

	UE_LOG(LogGDALInterface, Log, TEXT("Explored %d features"), NumFeatures);
	UE_LOG(LogGDALInterface, Log, TEXT("Found %d lists of points"), PointLists.Num());

	return PointLists;
}

namespace
{
	GDALDataset* PolygonizeError(const FText& Message)
	{
		LCReporter::ShowError(FText::Format(
			LOCTEXT("PolygonizeRasterError", "Could not extract polygons from the image.\n{0}\n{1}"),
			Message,
			FText::FromString(FString(UTF8_TO_TCHAR(CPLGetLastErrorMsg())))
		));
		return nullptr;
	}

	bool GetPixelWindow(const OGREnvelope& Bounds, const double (&GeoTransform)[6], int SizeX, int SizeY, FIntRect& OutWindow)
	{
		const double X0 = (Bounds.MinX - GeoTransform[0]) / GeoTransform[1];
		const double X1 = (Bounds.MaxX - GeoTransform[0]) / GeoTransform[1];
		const double Y0 = (Bounds.MinY - GeoTransform[3]) / GeoTransform[5];
		const double Y1 = (Bounds.MaxY - GeoTransform[3]) / GeoTransform[5];
		OutWindow.Min.X = FMath::FloorToInt32(FMath::Clamp(FMath::Min(X0, X1), 0.0, (double) SizeX));
		OutWindow.Max.X = FMath::CeilToInt32(FMath::Clamp(FMath::Max(X0, X1), 0.0, (double) SizeX));
		OutWindow.Min.Y = FMath::FloorToInt32(FMath::Clamp(FMath::Min(Y0, Y1), 0.0, (double) SizeY));
		OutWindow.Max.Y = FMath::CeilToInt32(FMath::Clamp(FMath::Max(Y0, Y1), 0.0, (double) SizeY));
		return OutWindow.Width() > 0 && OutWindow.Height() > 0;
	}

	bool ReadMatchingPixels(GDALDataset* Raster, const FIntRect& Window, const FPolygonizeParameters& Parameters, GDALRasterBand* Mask)
	{
		const int Width = Window.Width();
		const int NumBands = Parameters.bMatchColor ? 3 : 1;
		const double Color[3] = { (double) Parameters.Color.R, (double) Parameters.Color.G, (double) Parameters.Color.B };

		TArray<double> Values;
		TArray<uint8> Matches, Valid, BandValid;
		Values.SetNumUninitialized(Width);
		Matches.SetNumUninitialized(Width);
		Valid.SetNumUninitialized(Width);
		BandValid.SetNumUninitialized(Width);

		for (int Y = 0; Y < Window.Height(); Y++)
		{
			FMemory::Memset(Matches.GetData(), 1, Width);
			FMemory::Memzero(Valid.GetData(), Width);
			for (int Band = 0; Band < NumBands; Band++)
			{
				const double Min = Parameters.bMatchColor ? Color[Band] - Parameters.Tolerance : Parameters.MinValue;
				const double Max = Parameters.bMatchColor ? Color[Band] + Parameters.Tolerance : Parameters.MaxValue;
				GDALRasterBand* RasterBand = Raster->GetRasterBand(Band + 1);
				if (
					RasterBand->RasterIO(GF_Read, Window.Min.X, Window.Min.Y + Y, Width, 1, Values.GetData(), Width, 1, GDT_Float64, 0, 0) != CE_None ||
					RasterBand->GetMaskBand()->RasterIO(GF_Read, Window.Min.X, Window.Min.Y + Y, Width, 1, BandValid.GetData(), Width, 1, GDT_Byte, 0, 0) != CE_None
				)
				{
					return false;
				}

				for (int X = 0; X < Width; X++)
				{
					Matches[X] &= Values[X] >= Min && Values[X] <= Max;
					Valid[X] |= BandValid[X];
				}
			}
			for (int X = 0; X < Width; X++) Matches[X] &= Valid[X] != 0;
			if (Mask->RasterIO(GF_Write, 0, Y, Width, 1, Matches.GetData(), Width, 1, GDT_Byte, 0, 0) != CE_None) return false;
		}

		return true;
	}

	bool SimplifyRing(OGRLinearRing* Ring, const FVector2d& PixelSize, double SimplifyPixels)
	{
		FPolygon2d Polygon;
		for (int i = 0; i < Ring->getNumPoints() - 1; i++)
		{
			Polygon.AppendVertex(FVector2d(Ring->getX(i), Ring->getY(i)) / PixelSize);
		}

		Polygon.Simplify(0, SimplifyPixels);
		if (Polygon.VertexCount() < 3) return false;

		Ring->empty();
		for (const FVector2d& Vertex : Polygon.GetVertices()) Ring->addPoint(Vertex.X * PixelSize.X, Vertex.Y * PixelSize.Y);
		Ring->closeRings();
		return true;
	}

	bool SimplifyPolygon(OGRPolygon* Polygon, const FVector2d& PixelSize, double SimplifyPixels)
	{
		if (SimplifyPixels <= 0) return true;
		if (!SimplifyRing(Polygon->getExteriorRing(), PixelSize, SimplifyPixels)) return false;

		for (int i = Polygon->getNumInteriorRings() - 1; i >= 0; i--)
		{
			if (!SimplifyRing(Polygon->getInteriorRing(i), PixelSize, SimplifyPixels)) Polygon->removeRing(i + 1);
		}
		return true;
	}
}

GDALDataset* GDALInterface::PolygonizeRaster(const TArray<FString>& Files, const FString& DefaultCRS, const double* Bounds4326, const FPolygonizeParameters& Parameters)
{
	CPLErrorReset();
	GDALDriver* Driver = GetGDALDriverManager()->GetDriverByName("MEM");
	FGDALDatasetPtr Polygons(Driver ? Driver->Create("", 0, 0, 0, GDT_Unknown, nullptr) : nullptr);
	if (!Polygons) return PolygonizeError(LOCTEXT("PolygonizeRaster::Memory", "Could not create the in-memory dataset."));

	if (Files.IsEmpty())
	{
		UE_LOG(LogGDALInterface, Warning, TEXT("There is no image to polygonize"));
		return Polygons.Release();
	}

	FString File = Files[0];
	FString MergedFile;
	ON_SCOPE_EXIT { if (!MergedFile.IsEmpty()) VSIUnlink(TCHAR_TO_UTF8(*MergedFile)); };
	if (Files.Num() > 1)
	{
		MergedFile = FString::Printf(TEXT("/vsimem/%s.vrt"), *FGuid::NewGuid().ToString());
		if (!Merge(Files, MergedFile, true)) return nullptr;
		File = MergedFile;
	}

	FGDALDatasetPtr Raster((GDALDataset*) GDALOpenEx(TCHAR_TO_UTF8(*File), GDAL_OF_RASTER, nullptr, nullptr, nullptr));
	if (!Raster) return PolygonizeError(FText::FromString(File));

	double GeoTransform[6];
	if (Raster->GetGeoTransform(GeoTransform) != CE_None || GeoTransform[1] == 0 || GeoTransform[5] == 0 || GeoTransform[2] != 0 || GeoTransform[4] != 0)
	{
		return PolygonizeError(LOCTEXT("PolygonizeRaster::GeoTransform", "The image must be georeferenced and not rotated."));
	}

	if (Raster->GetRasterCount() < (Parameters.bMatchColor ? 3 : 1))
	{
		return PolygonizeError(LOCTEXT("PolygonizeRaster::Bands", "The image doesn't have enough bands, matching a color requires 3 bands."));
	}

	OGRSpatialReference WGS84, RasterSRS;
	if (!SetWellKnownGeogCRS(WGS84, "WGS84")) return nullptr;
	if (Raster->GetSpatialRef()) RasterSRS = *Raster->GetSpatialRef();
	else if (!SetCRSFromUserInput(RasterSRS, DefaultCRS)) return nullptr;
	RasterSRS.SetAxisMappingStrategy(OAMS_TRADITIONAL_GIS_ORDER);

	FCoordinateTransformationPtr FromWGS84(OGRCreateCoordinateTransformation(&WGS84, &RasterSRS));
	FCoordinateTransformationPtr ToWGS84(OGRCreateCoordinateTransformation(&RasterSRS, &WGS84));
	const double South = Bounds4326[0], West = Bounds4326[1], North = Bounds4326[2], East = Bounds4326[3];
	OGREnvelope Bounds;
	if (!FromWGS84 || !ToWGS84 || !FromWGS84->TransformBounds(West, South, East, North, &Bounds.MinX, &Bounds.MinY, &Bounds.MaxX, &Bounds.MaxY, 21))
	{
		return PolygonizeError(LOCTEXT("PolygonizeRaster::Transform", "Could not convert the bounds to the CRS of the image."));
	}

	FIntRect Window;
	if (!GetPixelWindow(Bounds, GeoTransform, Raster->GetRasterXSize(), Raster->GetRasterYSize(), Window))
	{
		UE_LOG(LogGDALInterface, Warning, TEXT("The image %s does not overlap the bounds"), *File);
		return Polygons.Release();
	}

	FGDALDatasetPtr Mask(Driver->Create("", Window.Width(), Window.Height(), 1, GDT_Byte, nullptr));
	if (!Mask) return PolygonizeError(LOCTEXT("PolygonizeRaster::Mask", "Could not create the in-memory mask."));

	GeoTransform[0] += Window.Min.X * GeoTransform[1];
	GeoTransform[3] += Window.Min.Y * GeoTransform[5];
	Mask->SetGeoTransform(GeoTransform);

	OGRLayer* Layer = Polygons->CreateLayer("polygons", &RasterSRS, wkbPolygon, nullptr);
	GDALRasterBand* MaskBand = Mask->GetRasterBand(1);
	if (
		!Layer ||
		!ReadMatchingPixels(Raster.Get(), Window, Parameters, MaskBand) ||
		GDALPolygonize(MaskBand, MaskBand, OGRLayer::ToHandle(Layer), -1, nullptr, nullptr, nullptr) != CE_None
	)
	{
		return PolygonizeError(LOCTEXT("PolygonizeRaster::Polygonize", "Could not read or polygonize the image."));
	}

	OGRLayer* ResultLayer = Polygons->CreateLayer("result", &WGS84, wkbPolygon, nullptr);
	if (!ResultLayer) return PolygonizeError(LOCTEXT("PolygonizeRaster::Memory2", "Could not create the in-memory layer."));

	const FVector2d PixelSize(FMath::Abs(GeoTransform[1]), FMath::Abs(GeoTransform[5]));
	for (auto& Feature : Layer)
	{
		OGRGeometry* Geometry = Feature->GetGeometryRef();
		if (!Geometry || wkbFlatten(Geometry->getGeometryType()) != wkbPolygon) continue;

		OGRPolygon* Polygon = Geometry->toPolygon();
		const double PixelArea = Polygon->get_Area();
		if (!SimplifyPolygon(Polygon, PixelSize, Parameters.SimplifyPixels)) continue;

		const double SimplifiedArea = Polygon->get_Area();
		if (SimplifiedArea <= 0 || Polygon->transform(ToWGS84.Get()) != OGRERR_NONE) continue;
		if (Polygon->get_GeodesicArea(&WGS84) * PixelArea / SimplifiedArea < Parameters.MinAreaM2) continue;

		OGRFeature ResultFeature(ResultLayer->GetLayerDefn());
		ResultFeature.SetGeometry(Polygon);
		if (ResultLayer->CreateFeature(&ResultFeature) != OGRERR_NONE)
		{
			return PolygonizeError(LOCTEXT("PolygonizeRaster::Feature", "Could not store a polygon."));
		}
	}

	Polygons->DeleteLayer(0);
	return Polygons.Release();
}

GDALDataset* GDALInterface::LoadGDALVectorDatasetFromFile(const FString &File)
{
	GDALDataset* Dataset = (GDALDataset*) GDALOpenEx(TCHAR_TO_UTF8(*File), GDAL_OF_VECTOR, NULL, NULL, NULL);

	if (!Dataset)
	{
		LCReporter::ShowError(
			FText::Format(
				LOCTEXT("FileNotFound", "Could not load vector file '{0}'.\n{1}"),
				FText::FromString(File),
				FText::FromString(FString(CPLGetLastErrorMsg()))
			)
		);
	}

	return Dataset;
}

static bool IsOverpassError(const FString& File)
{
	TUniquePtr<FArchive> Reader(IFileManager::Get().CreateFileReader(*File));
	if (!Reader) return true;
	const int64 Size = Reader->TotalSize();
	TArray<ANSICHAR> Head;
	Head.SetNumZeroed(FMath::Min<int64>(Size, 512) + 1);
	Reader->Serialize(Head.GetData(), Head.Num() - 1);
	if (FCStringAnsi::Stristr(Head.GetData(), "<html") || FCStringAnsi::Stristr(Head.GetData(), "<!doctype")) return true;

	const int64 TailSize = FMath::Min<int64>(Size, 4096);
	TArray<ANSICHAR> Tail;
	Tail.SetNumZeroed(TailSize + 1);
	Reader->Seek(Size - TailSize);
	Reader->Serialize(Tail.GetData(), TailSize);
	return FCStringAnsi::Stristr(Tail.GetData(), "runtime error") != nullptr;
}

static bool DownloadOverpassQuery(FString Query, bool bIsUserInitiated, FString& OutFile)
{
	UE_LOG(LogGDALInterface, Log, TEXT("Loading dataset from Overpass query: '%s'"), *Query);
	UE_LOG(LogGDALInterface, Log, TEXT("Decoded URL: '%s'"), *(FGenericPlatformHttp::UrlDecode(Query)));
	FString LandscapeCombinatorDir = FPaths::Combine(UConcurrencySettings::GetTemporaryFolder(), "LandscapeCombinator");
	FString DownloadDir = FPaths::Combine(LandscapeCombinatorDir, "Download");
	uint32 Hash = FTextLocalizationResource::HashString(Query);
	OutFile = FPaths::Combine(DownloadDir, FString::Format(TEXT("overpass_query_{0}.xml"), { Hash }));

	const bool bDownloaded = Download::SynchronousFromURL(Query.Replace(TEXT(" "), TEXT("+")), OutFile);
	const bool bOverpassError = bDownloaded && IsOverpassError(OutFile);
	if (!bDownloaded || bOverpassError)
	{
		if (bOverpassError)
		{
			UE_LOG(LogGDALInterface, Warning, TEXT("Overpass returned an error page or an incomplete result, deleting '%s'"), *OutFile);
			IFileManager::Get().Delete(*OutFile);
		}
		if (bIsUserInitiated)
		{
			LCReporter::ShowError(FText::Format(
				LOCTEXT("GetSpatialReferenceError", "Unable to get the result for the Overpass query: {0}."),
				FText::FromString(Query)
			));
		}
		return false;
	}
	return true;
}

GDALDataset* GDALInterface::LoadGDALVectorDatasetFromQuery(FString Query, bool bIsUserInitiated)
{
	FString XmlFilePath;
	if (!DownloadOverpassQuery(Query, bIsUserInitiated, XmlFilePath)) return nullptr;

	const char* const OpenOptions[] = { "USE_CUSTOM_INDEXING=NO", nullptr };
	GDALDataset* Dataset = (GDALDataset*) GDALOpenEx(TCHAR_TO_UTF8(*XmlFilePath), GDAL_OF_VECTOR, nullptr, OpenOptions, nullptr);
	if (!Dataset)
	{
		LCReporter::ShowError(
			FText::Format(
				LOCTEXT("FileNotFound", "Could not load vector file '{0}'.\n{1}"),
				FText::FromString(XmlFilePath),
				FText::FromString(FString(CPLGetLastErrorMsg()))
			)
		);
		IFileManager::Get().Delete(*XmlFilePath);
	}
	return Dataset;
}

TSharedPtr<OGRMultiPolygon> GDALInterface::LoadPolygonsWGS84(const FString& Source, bool bOverpassQuery, bool bIsUserInitiated)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("GDALInterface::LoadPolygonsWGS84");
	FGDALDatasetPtr Dataset(bOverpassQuery ? LoadGDALVectorDatasetFromQuery(Source, bIsUserInitiated) : LoadGDALVectorDatasetFromFile(Source));
	if (!Dataset) return nullptr;

	TSharedPtr<OGRMultiPolygon> Polygons(
		static_cast<OGRMultiPolygon*>(OGRGeometryFactory::createGeometry(wkbMultiPolygon)),
		[](OGRMultiPolygon* Geometry) { OGRGeometryFactory::destroyGeometry(Geometry); }
	);
	const bool bIsOSM = Dataset->GetDriverName() && FCStringAnsi::Stricmp(Dataset->GetDriverName(), "OSM") == 0;
	if (OGRLayer* MultiPolygonsLayer = bIsOSM ? Dataset->GetLayerByName("multipolygons") : nullptr)
	{
		MultiPolygonsLayer->ResetReading();
		while (OGRFeature* Feature = MultiPolygonsLayer->GetNextFeature())
		{
			AddPolygons(Polygons.Get(), Feature->GetGeometryRef());
			OGRFeature::DestroyFeature(Feature);
		}
	}
	if (Polygons->IsEmpty())
	{
		ForEachFeatureGeometry(Dataset.Get(), !bIsOSM, nullptr, [&Polygons](OGRFeature*, OGRGeometry* Geometry)
		{
			AddPolygons(Polygons.Get(), Geometry);
		});
	}

	if (Polygons->IsEmpty())
	{
		UE_LOG(LogGDALInterface, Warning, TEXT("No polygons in '%s'"), *Source);
		return nullptr;
	}
	UE_LOG(LogGDALInterface, Log, TEXT("Loaded %d polygons from '%s'"), Polygons->getNumGeometries(), *Source);
	return Polygons;
}

bool GDALInterface::IntersectsBoxWGS84(OGRGeometry* PolygonsWGS84, double West, double East, double South, double North)
{
	if (!PolygonsWGS84 || West >= East || South >= North) return false;

	OGREnvelope BoxEnv;
	BoxEnv.MinX = West; BoxEnv.MaxX = East; BoxEnv.MinY = South; BoxEnv.MaxY = North;

	OGREnvelope Envelope;
	PolygonsWGS84->getEnvelope(&Envelope);
	if (!BoxEnv.Intersects(Envelope)) return false;

	OGRMultiPolygon Overlapping;
	ForEachPolygon(PolygonsWGS84, [&](const OGRPolygon* Sub)
	{
		OGREnvelope SubEnv;
		Sub->getEnvelope(&SubEnv);
		if (BoxEnv.Intersects(SubEnv)) Overlapping.addGeometry(Sub);
	});
	if (Overlapping.IsEmpty()) return false;

	constexpr int Resolution = 16;
	TArray<uint8> Mask;
	if (!RasterizeGeometryMask(&Overlapping, West, East, South, North, Resolution, Resolution, Mask, true)) return true;
	return Mask.ContainsByPredicate([](uint8 Value) { return Value != 0; });
}

bool GDALInterface::MaskOutsidePolygons(const FString& SourceFile, const FString& TargetFile, OGRGeometry* PolygonsWGS84, bool& bOutFullyInside)
{
	bOutFullyInside = false;
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("GDALInterface::MaskOutsidePolygons");
	FGDALDatasetPtr Source((GDALDataset*) GDALOpen(TCHAR_TO_UTF8(*SourceFile), GA_ReadOnly));
	if (!Source || !PolygonsWGS84)
	{
		UE_LOG(LogGDALInterface, Error, TEXT("Could not open '%s' to mask it"), *SourceFile);
		return false;
	}

	double GeoTransform[6];
	const bool bNorthUp = Source->GetGeoTransform(GeoTransform) == CE_None && GeoTransform[1] > 0 && GeoTransform[2] == 0 && GeoTransform[4] == 0 && GeoTransform[5] < 0;
	const int Width = Source->GetRasterXSize();
	const int Height = Source->GetRasterYSize();
	const int NumBands = Source->GetRasterCount();
	const bool bIsPaletted = NumBands == 1 && Source->GetRasterBand(1)->GetColorInterpretation() == GCI_PaletteIndex;
	const bool bHasAlpha = NumBands > 0 && Source->GetRasterBand(NumBands)->GetColorInterpretation() == GCI_AlphaBand;
	const GDALDataType FirstBandType = NumBands > 0 ? Source->GetRasterBand(1)->GetRasterDataType() : GDT_Unknown;
	int bHasSrcNoData = 0;
	const double SrcNoData = NumBands > 0 ? Source->GetRasterBand(1)->GetNoDataValue(&bHasSrcNoData) : 0.0;
	const FString TargetExt = FPaths::GetExtension(TargetFile).ToLower();
	const bool bTargetSupportsFloat = TargetExt.IsEmpty() || TargetExt == TEXT("tif") || TargetExt == TEXT("tiff");
	const bool bMaskAsNoData = NumBands == 1 && !bIsPaletted && FirstBandType != GDT_Byte && (bHasSrcNoData || bTargetSupportsFloat);
	const bool bHasSRS = Source->GetSpatialRef() != nullptr;
	OGRSpatialReference SRS;
	if (bHasSRS) SRS = *Source->GetSpatialRef();
	Source.Reset();

	if (!bNorthUp || !bHasSRS || NumBands == 0)
	{
		UE_LOG(LogGDALInterface, Error, TEXT("Cannot mask '%s': it needs a north-up georeference and a CRS"), *SourceFile);
		return false;
	}

	const double MinX = GeoTransform[0], MaxX = GeoTransform[0] + GeoTransform[1] * Width;
	const double MaxY = GeoTransform[3], MinY = GeoTransform[3] + GeoTransform[5] * Height;

	OGRSpatialReference WGS84;
	WGS84.importFromEPSG(4326);
	WGS84.SetAxisMappingStrategy(OAMS_TRADITIONAL_GIS_ORDER);
	SRS.SetAxisMappingStrategy(OAMS_TRADITIONAL_GIS_ORDER);
	FCoordinateTransformationPtr ToWGS84(OGRCreateCoordinateTransformation(&SRS, &WGS84));
	FCoordinateTransformationPtr FromWGS84(OGRCreateCoordinateTransformation(&WGS84, &SRS));
	if (!FromWGS84)
	{
		UE_LOG(LogGDALInterface, Error, TEXT("Could not create coordinate transformation to mask '%s'"), *SourceFile);
		return false;
	}

	OGRPolygon RasterBox = MakeBoxPolygon(MinX, MaxX, MinY, MaxY);
	RasterBox.segmentize(FMath::Min(MaxX - MinX, MaxY - MinY) * 0.25);
	OGREnvelope BoxEnv;
	const bool bHasBox = ToWGS84 && RasterBox.transform(ToWGS84.Get()) == OGRERR_NONE;
	if (bHasBox) RasterBox.getEnvelope(&BoxEnv);
	OGRMultiPolygon LocalPolygons;
	ForEachPolygon(PolygonsWGS84, [&](const OGRPolygon* Sub)
	{
		if (!bHasBox) { LocalPolygons.addGeometry(Sub); return; }
		OGREnvelope Env;
		Sub->getEnvelope(&Env);
		if (BoxEnv.Intersects(Env)) LocalPolygons.addGeometry(Sub);
	});

	const int64 PixelCount = (int64) Width * Height;
	TArray<uint8> Mask;
	if (LocalPolygons.IsEmpty())
	{
		Mask.Init(0, PixelCount);
	}
	else if (LocalPolygons.transform(FromWGS84.Get()) != OGRERR_NONE || !RasterizeGeometryMask(&LocalPolygons, MinX, MaxX, MinY, MaxY, Width, Height, Mask, false))
	{
		UE_LOG(LogGDALInterface, Error, TEXT("Could not rasterize the mask of '%s'"), *SourceFile);
		return false;
	}

	bOutFullyInside = !Mask.Contains(0);
	if (bOutFullyInside) return true;

	TArray<FString> Args;
	if (bMaskAsNoData)
	{
		if (!bHasSrcNoData && !GDALDataTypeIsFloating(FirstBandType))
		{
			Args.Append({ TEXT("-ot"), TEXT("Float32") });
		}
	}
	else
	{
		if (bIsPaletted)
		{
			Args.Append({ TEXT("-expand"), TEXT("rgba") });
		}
		else if (!bHasAlpha)
		{
			for (int Band = 1; Band <= NumBands; Band++) Args.Append({ TEXT("-b"), FString::FromInt(Band) });
			Args.Append({ TEXT("-b"), TEXT("mask"), FString::Printf(TEXT("-colorinterp_%d"), NumBands + 1), TEXT("alpha") });
		}
	}
	if (!Translate(SourceFile, TargetFile, Args)) return false;

	FGDALDatasetPtr Target((GDALDataset*) GDALOpen(TCHAR_TO_UTF8(*TargetFile), GA_Update));
	if (!Target)
	{
		UE_LOG(LogGDALInterface, Error, TEXT("Could not open '%s' to write its mask"), *TargetFile);
		return false;
	}

	TRACE_CPUPROFILER_EVENT_SCOPE_STR("GDALInterface::MaskOutsidePolygons::WriteAlpha");
	auto ApplyMask = [&](GDALRasterBand* Band, auto MaskedValue, GDALDataType IOType)
	{
		using T = decltype(MaskedValue);
		TArray<T> Buffer;
		Buffer.SetNumUninitialized(PixelCount);
		if (Band->RasterIO(GF_Read, 0, 0, Width, Height, Buffer.GetData(), Width, Height, IOType, 0, 0) != CE_None) return false;
		for (int64 i = 0; i < PixelCount; ++i)
		{
			if (!Mask[i]) Buffer[i] = MaskedValue;
		}
		return Band->RasterIO(GF_Write, 0, 0, Width, Height, Buffer.GetData(), Width, Height, IOType, 0, 0) == CE_None;
	};

	if (bMaskAsNoData)
	{
		GDALRasterBand* Band = Target->GetRasterBand(1);
		const double NoDataVal = bHasSrcNoData ? SrcNoData : static_cast<double>(NAN);
		Band->SetNoDataValue(NoDataVal);
		const bool bOk = ApplyMask(Band, NoDataVal, GDT_Float64);
		if (!bOk) UE_LOG(LogGDALInterface, Error, TEXT("Could not write NoData mask of '%s'"), *TargetFile);
		return bOk;
	}

	GDALRasterBand* Alpha = Target->GetRasterBand(Target->GetRasterCount());
	const bool bOk = Alpha->GetRasterDataType() == GDT_Byte
		? ApplyMask(Alpha, uint8(0), GDT_Byte)
		: ApplyMask(Alpha, 0.0, GDT_Float64);
	if (!bOk) UE_LOG(LogGDALInterface, Error, TEXT("Could not write the alpha band of '%s'"), *TargetFile);
	return bOk;
}

bool GDALInterface::ExportMesh(const FDynamicMesh3 &Mesh, const FString &File)
{
	CPLSetConfigOption("DXF_WRITE_HATCH", "NO");
	GDALDriver *DXFDriver = GetGDALDriverManager()->GetDriverByName("DXF");
	if (!DXFDriver) {
		UE_LOG(LogGDALInterface, Error, TEXT("DXF driver not available"));
		return false;
	}

	GDALDataset *Dataset = DXFDriver->Create(TCHAR_TO_UTF8(*File), 0, 0, 0, GDT_Unknown, nullptr);
	if (!Dataset) {
		UE_LOG(LogGDALInterface, Error, TEXT("Failed to create DXF file: %s"), *File);
		return false;
	}

	OGRLayer *Layer = Dataset->CreateLayer("faces", nullptr, OGRwkbGeometryType::wkbPolygon25D);
	if (!Layer) {
		UE_LOG(LogGDALInterface, Error, TEXT("Failed to create DXF layer"));
		GDALClose(Dataset);
		return false;
	}

	OGRFeatureDefn *LayerDefn = Layer->GetLayerDefn();
	if (!LayerDefn) {
		UE_LOG(LogGDALInterface, Error, TEXT("Failed to get layer definition"));
		GDALClose(Dataset);
		return false;
	}

	int NumTriangles = Mesh.TriangleCount();
	for (int32 Index = 0; Index < NumTriangles; ++Index)
	{
		FIndex3i Tri = Mesh.GetTriangle(Index);
		OGRPolygon Triangle;
		OGRLinearRing Ring;

		for (int i = 0; i < 3; ++i) {
			FVector3d Vertex = Mesh.GetVertex(Tri[i]);
			Ring.addPoint(Vertex.X, Vertex.Y, Vertex.Z);
		}
		
		Triangle.addRing(&Ring);

		OGRFeature *Feature = OGRFeature::CreateFeature(LayerDefn);

		if (!Feature)
		{
			UE_LOG(LogGDALInterface, Error, TEXT("Failed to create feature for triangle %d"), Index);
			GDALClose(Dataset);
			return false;	
		}

		Feature->SetGeometry(&Triangle);

		if (Layer->CreateFeature(Feature) != OGRERR_NONE)
		{
			UE_LOG(LogGDALInterface, Error, TEXT("Failed to add feature to layer for triangle %d"), Index);
			OGRFeature::DestroyFeature(Feature);
			GDALClose(Dataset);
			return false;
		}

		OGRFeature::DestroyFeature(Feature);
	}

	GDALClose(Dataset);
	return true;
}

bool GDALInterface::ExportPolygons(const TArray<TArray<FVector>> &PointLists, const FString &File)
{
	CPLSetConfigOption("DXF_WRITE_HATCH", "NO");
	GDALDriver *DXFDriver = GetGDALDriverManager()->GetDriverByName("DXF");
	if (!DXFDriver) {
		UE_LOG(LogGDALInterface, Error, TEXT("DXF driver not available"));
		return false;
	}

	GDALDataset *Dataset = DXFDriver->Create(TCHAR_TO_UTF8(*File), 0, 0, 0, GDT_Unknown, nullptr);
	if (!Dataset) {
		UE_LOG(LogGDALInterface, Error, TEXT("Failed to create DXF file: %s"), *File);
		return false;
	}

	OGRLayer *Layer = Dataset->CreateLayer("polygons", nullptr, OGRwkbGeometryType::wkbPolygon25D);
	if (!Layer) {
		UE_LOG(LogGDALInterface, Error, TEXT("Failed to create DXF layer"));
		GDALClose(Dataset);
		return false;
	}

	OGRFeatureDefn *LayerDefn = Layer->GetLayerDefn();
	if (!LayerDefn) {
		UE_LOG(LogGDALInterface, Error, TEXT("Failed to get layer definition"));
		GDALClose(Dataset);
		return false;
	}

	for (const TArray<FVector> &Points: PointLists)
	{
		OGRPolygon Polygon;
		OGRLinearRing Ring;
		int NumPoints = Points.Num();
		for (int i = 0; i < NumPoints; ++i) {
			Ring.addPoint(Points[i].X, Points[i].Y, Points[i].Z);
		}
		
		Polygon.addRing(&Ring);

		OGRFeature *Feature = OGRFeature::CreateFeature(LayerDefn);

		if (!Feature)
		{
			UE_LOG(LogGDALInterface, Error, TEXT("Failed to create feature"));
			GDALClose(Dataset);
			return false;	
		}

		Feature->SetGeometry(&Polygon);

		if (Layer->CreateFeature(Feature) != OGRERR_NONE)
		{
			UE_LOG(LogGDALInterface, Error, TEXT("Failed to add feature to layer"));
			OGRFeature::DestroyFeature(Feature);
			GDALClose(Dataset);
			return false;
		}

		OGRFeature::DestroyFeature(Feature);
	}

	GDALClose(Dataset);
	return true;
}

bool GDALInterface::WriteHeightmapDataToTIF(const FString& File, int32 SizeX, int32 SizeY, uint16* HeightmapData)
{
	GDALDriver *MEMDriver = GetGDALDriverManager()->GetDriverByName("MEM");
	GDALDriver *TIFDriver = GetGDALDriverManager()->GetDriverByName("GTiff");

	if (!TIFDriver || !MEMDriver)
	{
		LCReporter::ShowError(
			LOCTEXT("GDALInterface::WriteHeightmapDataToTIF::3", "Could not load GDAL drivers.")
		);
		return false;
	}

	GDALDataset *Dataset = MEMDriver->Create(
		"",
		SizeX, SizeY,
		1, // nBands
		GDT_UInt16,
		nullptr
	);

	if (!Dataset)
	{
		LCReporter::ShowError(FText::Format(
			LOCTEXT("GDALInterface::WriteHeightmapDataToTIF::4", "There was an error while creating a GDAL Dataset."),
			FText::FromString(File)
		));
		return false;
	}

	if (Dataset->GetRasterCount() != 1)
	{
		LCReporter::ShowError(FText::Format(
			LOCTEXT("GDALInterface::WriteHeightmapDataToTIF::4", "There was an error while writing heightmap data to file {0}."),
			FText::FromString(File)
		));
		GDALClose(Dataset);
		return false;
	}


	CPLErr WriteErr = Dataset->GetRasterBand(1)->RasterIO(GF_Write, 0, 0, SizeX, SizeY, HeightmapData, SizeX, SizeY, GDT_UInt16, 0, 0);

	if (WriteErr != CE_None)
	{
		LCReporter::ShowError(FText::Format(
			LOCTEXT("GDALInterface::WriteHeightmapDataToTIF::5", "There was an error while writing heightmap data to file {0}. (Error: {1})"),
			FText::FromString(File),
			FText::AsNumber(WriteErr, &FNumberFormattingOptions::DefaultNoGrouping())
		));
		GDALClose(Dataset);
		return false;
	}

	GDALDataset *TIFDataset = TIFDriver->CreateCopy(TCHAR_TO_UTF8(*File), Dataset, 1, nullptr, nullptr, nullptr);
	GDALClose(Dataset);

	if (!TIFDataset)
	{
		LCReporter::ShowError(FText::Format(
			LOCTEXT("GDALInterface::WriteHeightmapDataToTIF::5", "Could not write heightmap to file {0}."),
			FText::FromString(File),
			FText::AsNumber(WriteErr, &FNumberFormattingOptions::DefaultNoGrouping())
		));
		return false;
	}
	
	GDALClose(TIFDataset);
	return true;
}

bool GDALInterface::PrepareLayerForWGS84(OGRLayer* Layer, const double* Bounds4326, OGRCoordinateTransformation*& OutToWGS84)
{
	OutToWGS84 = nullptr;
	if (!Layer) return true;

	OGRSpatialReference WGS84;
	WGS84.importFromEPSG(4326);
	WGS84.SetAxisMappingStrategy(OAMS_TRADITIONAL_GIS_ORDER);
	const OGRSpatialReference* LayerSRS = Layer->GetSpatialRef();
	if (LayerSRS)
	{
		OutToWGS84 = OGRCreateCoordinateTransformation(LayerSRS, &WGS84);
		if (!OutToWGS84) return false;
	}

	if (!Bounds4326) return true;

	const double South = Bounds4326[0], West = Bounds4326[1], North = Bounds4326[2], East = Bounds4326[3];
	OGRPolygon Box = MakeBoxPolygon(West, East, South, North);
	FCoordinateTransformationPtr FromWGS84(LayerSRS ? OGRCreateCoordinateTransformation(&WGS84, LayerSRS) : nullptr);
	if (LayerSRS && (!FromWGS84 || Box.transform(FromWGS84.Get()) != OGRERR_NONE))
	{
		UE_LOG(LogGDALInterface, Warning, TEXT("Could not transform the crop box to the CRS of layer %s, importing the layer without cropping"), UTF8_TO_TCHAR(Layer->GetName()));
		return true;
	}

	OGREnvelope Envelope;
	Box.getEnvelope(&Envelope);
	Layer->SetSpatialFilterRect(Envelope.MinX, Envelope.MinY, Envelope.MaxX, Envelope.MaxY);
	UE_LOG(LogGDALInterface, Log, TEXT("Cropping layer %s to [%f, %f] x [%f, %f]"), UTF8_TO_TCHAR(Layer->GetName()), Envelope.MinX, Envelope.MaxX, Envelope.MinY, Envelope.MaxY);
	return true;
}

bool GDALInterface::IsInFeatureSubset(OGRFeature* Feature, int32 SubsetCount, int32 SubsetIndex)
{
	if (SubsetCount <= 1) return true;
	if (!Feature || SubsetIndex < 0 || SubsetIndex >= SubsetCount) return false;

	int64 Value = Feature->GetFID();
	int FieldIdx = Feature->GetFieldIndex("osm_way_id");
	if (FieldIdx < 0 || !Feature->IsFieldSetAndNotNull(FieldIdx)) FieldIdx = Feature->GetFieldIndex("osm_id");
	if (FieldIdx >= 0 && Feature->IsFieldSetAndNotNull(FieldIdx)) Value = Feature->GetFieldAsInteger64(FieldIdx);
	if (Value < 0) Value = -(Value + 1);
	return Value % SubsetCount == SubsetIndex;
}

TArray<FString> GDALInterface::GetFeatureIds(const TMap<FString, FString>& Fields)
{
	TArray<FString> Ids;
	for (const TCHAR* Key : { TEXT("osm_id"), TEXT("osm_way_id") })
	{
		const FString* Id = Fields.Find(Key);
		if (Id && !Id->IsEmpty()) Ids.Add(FString(Key) + TEXT(":") + *Id);
	}
	return Ids;
}

namespace
{
	bool CommitFeatureIds(TSet<FString>& AlreadyHandledFeatures, TArray<FString>&& Ids, TArray<FString>* OutIds)
	{
		const bool bAlreadyHandled = Ids.ContainsByPredicate([&](const FString& Id) { return AlreadyHandledFeatures.Contains(Id); });
		if (!bAlreadyHandled) AlreadyHandledFeatures.Append(Ids);
		if (OutIds) *OutIds = MoveTemp(Ids);
		return !bAlreadyHandled;
	}
}

bool GDALInterface::AddFeature(TSet<FString> &AlreadyHandledFeatures, const TMap<FString, FString>& Fields, TArray<FString>* OutIds)
{
	return CommitFeatureIds(AlreadyHandledFeatures, GetFeatureIds(Fields), OutIds);
}

bool GDALInterface::AddFeature(TSet<FString> &AlreadyHandledFeatures, OGRFeature *Feature)
{
	if (!Feature) return false;
	TArray<FString> Ids;
	for (const char* Key : { "osm_id", "osm_way_id" })
	{
		const int FieldIdx = Feature->GetFieldIndex(Key);
		if (FieldIdx >= 0 && Feature->IsFieldSetAndNotNull(FieldIdx))
		{
			const FString Id(UTF8_TO_TCHAR(Feature->GetFieldAsString(FieldIdx)));
			if (!Id.IsEmpty()) Ids.Add(FString(UTF8_TO_TCHAR(Key)) + TEXT(":") + Id);
		}
	}
	return CommitFeatureIds(AlreadyHandledFeatures, MoveTemp(Ids), nullptr);
}

bool GDALInterface::RasterizeGeometryMask(OGRGeometry* Geometry, double MinX, double MaxX, double MinY, double MaxY, int Width, int Height, TArray<uint8>& OutMask, bool bAllTouched, int Supersampling)
{
	if (!Geometry || Width <= 0 || Height <= 0 || MaxX <= MinX || MaxY <= MinY || Supersampling < 1) return false;

	const int RasterWidth = Width * Supersampling;
	const int RasterHeight = Height * Supersampling;
	GDALDriver* Driver = GetGDALDriverManager()->GetDriverByName("MEM");
	if (!Driver) return false;
	GDALDataset* Mem = Driver->Create("", RasterWidth, RasterHeight, 1, GDT_Byte, nullptr);
	if (!Mem) return false;

	double GeoTransform[6] = { MinX, (MaxX - MinX) / RasterWidth, 0, MaxY, 0, -(MaxY - MinY) / RasterHeight };
	Mem->SetGeoTransform(GeoTransform);

	int Band = 1;
	OGRGeometryH Handle = OGRGeometry::ToHandle(Geometry);
	double Burn = 255;
	char** Opts = CSLSetNameValue(nullptr, "ALL_TOUCHED", bAllTouched ? "TRUE" : "FALSE");

	CPLErr Err = GDALRasterizeGeometries(Mem, 1, &Band, 1, &Handle, nullptr, nullptr, &Burn, Opts, nullptr, nullptr);
	CSLDestroy(Opts);
	if (Err != CE_None) { GDALClose(Mem); return false; }

	OutMask.SetNumUninitialized((int64) Width * Height);
	GDALRasterIOExtraArg ExtraArg;
	INIT_RASTERIO_EXTRA_ARG(ExtraArg);
	ExtraArg.eResampleAlg = GRIORA_Average;
	bool bReadOk = Mem->GetRasterBand(1)->RasterIO(GF_Read, 0, 0, RasterWidth, RasterHeight, OutMask.GetData(), Width, Height, GDT_Byte, 0, 0, &ExtraArg) == CE_None;
	GDALClose(Mem);
	if (!bReadOk)
	{
		UE_LOG(LogGDALInterface, Warning, TEXT("RasterIO failed"));
		return false;
	}
	return true;
}

bool GDALInterface::RasterizeGeometry(OGRGeometry* Geometry, int Resolution, TArray<FColor>& OutColors, int& OutWidth, int& OutHeight, FColor BurnColor)
{
	if (!Geometry) return false;

	OGREnvelope Envelope;
	Geometry->getEnvelope(&Envelope);
	double SizeX = Envelope.MaxX - Envelope.MinX;
	double SizeY = Envelope.MaxY - Envelope.MinY;
	if (SizeX <= 0 || SizeY <= 0) return false;

	double Ratio = SizeX / SizeY;
	OutWidth  = Ratio >= 1 ? Resolution : FMath::Max(1, FMath::RoundToInt(Resolution * Ratio));
	OutHeight = Ratio >= 1 ? FMath::Max(1, FMath::RoundToInt(Resolution / Ratio)) : Resolution;

	TArray<uint8> Mask;
	if (!RasterizeGeometryMask(Geometry, Envelope.MinX, Envelope.MaxX, Envelope.MinY, Envelope.MaxY, OutWidth, OutHeight, Mask, true)) return false;

	OutColors.SetNumUninitialized(Mask.Num());
	for (int i = 0; i < Mask.Num(); i++)
		OutColors[i] = Mask[i] > 0 ? BurnColor : FColor(0, 0, 0, 0);

	return true;
}


#undef LOCTEXT_NAMESPACE
