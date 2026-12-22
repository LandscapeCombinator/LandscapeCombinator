// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#include "ImageDownloader/Transformers/HMDespike.h"
#include "ImageDownloader/LogImageDownloader.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include <algorithm>

THIRD_PARTY_INCLUDES_START
#include "gdal_priv.h"
#include "ogr_spatialref.h"
THIRD_PARTY_INCLUDES_END

namespace HMDespikeInternal
{
	constexpr double MetersPerDegree = 111320.0;
	constexpr double MaxNaturalSlope = 0.35;

	double EstimatePixelMeters(GDALDataset* Dataset, const double GeoTransform[6], int Width, int Height)
	{
		const OGRSpatialReference* InputSRS = Dataset->GetSpatialRef();
		if (!InputSRS) return 0.0;

		OGRSpatialReference RasterSRS(*InputSRS);
		RasterSRS.SetAxisMappingStrategy(OAMS_TRADITIONAL_GIS_ORDER);

		OGRSpatialReference WGS84;
		WGS84.SetWellKnownGeogCS("WGS84");
		WGS84.SetAxisMappingStrategy(OAMS_TRADITIONAL_GIS_ORDER);

		OGRCoordinateTransformation* RawTransform = OGRCreateCoordinateTransformation(&RasterSRS, &WGS84);
		if (!RawTransform) return 0.0;
		ON_SCOPE_EXIT { OGRCoordinateTransformation::DestroyCT(RawTransform); };

		const double CenterX = GeoTransform[0] + Width * 0.5 * GeoTransform[1];
		const double CenterY = GeoTransform[3] + Height * 0.5 * GeoTransform[5];
		double ProbeX[3] = { CenterX, CenterX + GeoTransform[1], CenterX };
		double ProbeY[3] = { CenterY, CenterY, CenterY + GeoTransform[5] };
		if (!RawTransform->Transform(3, ProbeX, ProbeY)) return 0.0;

		const double LonScale = FMath::Cos(FMath::DegreesToRadians(ProbeY[0]));
		const double StepX = MetersPerDegree * FVector2D((ProbeX[1] - ProbeX[0]) * LonScale, ProbeY[1] - ProbeY[0]).Size();
		const double StepY = MetersPerDegree * FVector2D((ProbeX[2] - ProbeX[0]) * LonScale, ProbeY[2] - ProbeY[0]).Size();
		return FMath::Max(StepX, StepY);
	}
}

HMDespike::HMDespike(FString Name0, float ThresholdMeters0)
	: Name(MoveTemp(Name0)), ThresholdMeters(ThresholdMeters0)
{
}

bool HMDespike::OnFetch(FString InputCRS, TArray<FString> InputFiles)
{
	OutputCRS = InputCRS;
	if (ThresholdMeters <= 0.0f)
	{
		OutputFiles = InputFiles;
		return true;
	}

	for (int32 Index = 0; Index < InputFiles.Num(); Index++)
	{
		const FString& InputFile = InputFiles[Index];
		const FString Suffix = InputFiles.Num() > 1 ? FString::Printf(TEXT("_%d"), Index) : FString();
		const FString OutputFile = FPaths::Combine(OutputDir, FPaths::GetBaseFilename(InputFile) + Suffix + TEXT(".tif"));
		bool bChanged = false;
		if (!ProcessFile(InputFile, OutputFile, bChanged)) return false;
		OutputFiles.Add(bChanged ? OutputFile : InputFile);
	}
	return true;
}

bool HMDespike::ProcessFile(const FString& InputFile, const FString& OutputFile, bool& bOutChanged) const
{
	bOutChanged = false;
	GDALDataset* Input = (GDALDataset*) GDALOpen(TCHAR_TO_UTF8(*InputFile), GA_ReadOnly);
	if (!Input)
	{
		UE_LOG(LogImageDownloader, Error, TEXT("Could not open '%s' for despiking"), *InputFile);
		return false;
	}
	ON_SCOPE_EXIT { GDALClose(Input); };

	if (Input->GetRasterCount() != 1) return true;

	GDALRasterBand* Band = Input->GetRasterBand(1);
	if (!Band) return false;

	const int Width = Input->GetRasterXSize();
	const int Height = Input->GetRasterYSize();
	if (Width <= 0 || Height <= 0) return true;

	int bHasNoData = 0;
	const double NoData = Band->GetNoDataValue(&bHasNoData);
	const float NoDataFloat = (float) NoData;

	TArray<float> Orig;
	Orig.SetNumUninitialized((int64) Width * Height);
	if (Band->RasterIO(GF_Read, 0, 0, Width, Height, Orig.GetData(), Width, Height, GDT_Float32, 0, 0) != CE_None)
	{
		UE_LOG(LogImageDownloader, Error, TEXT("Could not read '%s' for despiking"), *InputFile);
		return false;
	}

	double GeoTransform[6] = { 0, 1, 0, 0, 0, 1 };
	const bool bHasGeo = Input->GetGeoTransform(GeoTransform) == CE_None;
	const double PixelMeters = bHasGeo ? HMDespikeInternal::EstimatePixelMeters(Input, GeoTransform, Width, Height) : 0.0;
	const float MaxDelta = ThresholdMeters + (float) (HMDespikeInternal::MaxNaturalSlope * PixelMeters);

	TArray<float> Out;
	float Window[25];
	int32 FixedCount = 0;

	for (int Y = 0; Y < Height; Y++)
	{
		for (int X = 0; X < Width; X++)
		{
			const int64 Idx = (int64) Y * Width + X;
			const float Val = Orig[Idx];
			if (!FMath::IsFinite(Val) || (bHasNoData && Val == NoDataFloat)) continue;

			int Count = 0;
			for (int DY = -2; DY <= 2; DY++)
			{
				const int NY = FMath::Clamp(Y + DY, 0, Height - 1);
				for (int DX = -2; DX <= 2; DX++)
				{
					const float NVal = Orig[(int64) NY * Width + FMath::Clamp(X + DX, 0, Width - 1)];
					if (FMath::IsFinite(NVal) && (!bHasNoData || NVal != NoDataFloat))
					{
						Window[Count++] = NVal;
					}
				}
			}
			if (Count < 5) continue;

			std::sort(Window, Window + Count);
			const int Lo = Count / 5;
			const int Hi = Count - 1 - Lo;
			if (Val > Window[Hi] + MaxDelta || Val < Window[Lo] - MaxDelta)
			{
				if (Out.IsEmpty()) Out = Orig;
				Out[Idx] = Window[Count / 2];
				FixedCount++;
			}
		}
	}

	if (FixedCount == 0) return true;

	GDALDriver* Driver = GetGDALDriverManager()->GetDriverByName("GTiff");
	GDALDataset* Output = Driver ? Driver->Create(TCHAR_TO_UTF8(*OutputFile), Width, Height, 1, GDT_Float32, nullptr) : nullptr;
	if (!Output)
	{
		UE_LOG(LogImageDownloader, Error, TEXT("Could not create '%s'"), *OutputFile);
		return false;
	}
	ON_SCOPE_EXIT { GDALClose(Output); };

	if (bHasGeo) Output->SetGeoTransform(GeoTransform);
	if (const OGRSpatialReference* SRS = Input->GetSpatialRef()) Output->SetSpatialRef(SRS);
	GDALRasterBand* OutputBand = Output->GetRasterBand(1);
	if (bHasNoData) OutputBand->SetNoDataValue(NoData);
	if (OutputBand->RasterIO(GF_Write, 0, 0, Width, Height, Out.GetData(), Width, Height, GDT_Float32, 0, 0) != CE_None)
	{
		UE_LOG(LogImageDownloader, Error, TEXT("Could not write '%s'"), *OutputFile);
		return false;
	}

	bOutChanged = true;
	UE_LOG(LogImageDownloader, Log, TEXT("Despiked %d pixels in '%s' (threshold %.1f m)"), FixedCount, *InputFile, MaxDelta);
	return true;
}
