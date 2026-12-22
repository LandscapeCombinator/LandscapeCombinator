// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#include "ImageDownloader/Transformers/HMTerrainShapes.h"
#include "ImageDownloader/LogImageDownloader.h"
#include "Misc/ScopeExit.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"

THIRD_PARTY_INCLUDES_START
#include "gdal_priv.h"
#include "ogr_spatialref.h"
THIRD_PARTY_INCLUDES_END

namespace
{
	constexpr double MetersPerDegree = 111320;
	constexpr double ShapesMarginDegrees = 0.01;

	double GetPercentile(TArray<double>& Values, ELCTerrainShapeBlend Blend)
	{
		if (Values.IsEmpty()) return NAN;
		Values.Sort();
		const double Percentile = Blend == ELCTerrainShapeBlend::Lower ? 0.1 : Blend == ELCTerrainShapeBlend::Raise ? 0.9 : 0.5;
		return Values[FMath::FloorToInt(Percentile * (Values.Num() - 1))];
	}

	using FTransformPtr = std::unique_ptr<OGRCoordinateTransformation, void(*)(OGRCoordinateTransformation*)>;

	FTransformPtr MakeTransform(const OGRSpatialReference& From, const OGRSpatialReference& To)
	{
		return FTransformPtr(OGRCreateCoordinateTransformation(&From, &To), OGRCoordinateTransformation::DestroyCT);
	}

	void PixelRange(double A, double B, double Pixel, int Num, int& OutLo, int& OutHi)
	{
		const double FA = A / Pixel - 0.5;
		const double FB = B / Pixel - 0.5;
		OutLo = FMath::Max(0, FMath::FloorToInt(FMath::Min(FA, FB)));
		OutHi = FMath::Min(Num - 1, FMath::CeilToInt(FMath::Max(FA, FB)));
	}

	struct FRaster
	{
		int Width = 0;
		int Height = 0;
		FVector2D Pixel = FVector2D::UnitVector;
		FVector2D CenterLonLat = FVector2D::ZeroVector;
		FVector2D LonLatStepX = FVector2D::ZeroVector;
		FVector2D LonLatStepY = FVector2D::ZeroVector;
		TArray<float> Heights;
		TOptional<float> NoData;

		FVector2D LonLatAt(const FVector2D& Pos) const
		{
			return CenterLonLat + LonLatStepX * (Pos.X / Pixel.X - Width * 0.5) + LonLatStepY * (Pos.Y / Pixel.Y - Height * 0.5);
		}

		bool HasHeight(int64 Index) const { return !FMath::IsNaN(Heights[Index]) && (!NoData || Heights[Index] != *NoData); }

		bool Contains(const FVector2D& Position) const
		{
			const FVector2D Pixels = Position / Pixel;
			return Pixels.X >= 0 && Pixels.Y >= 0 && Pixels.X <= Width && Pixels.Y <= Height;
		}

		FVector2D Center(int X, int Y) const { return FVector2D(X + 0.5, Y + 0.5) * Pixel; }

		template<typename FFunction>
		void ForEachPixel(const FBox2D& Box, FFunction&& Function) const
		{
			int X0, X1, Y0, Y1;
			PixelRange(Box.Min.X, Box.Max.X, Pixel.X, Width, X0, X1);
			PixelRange(Box.Min.Y, Box.Max.Y, Pixel.Y, Height, Y0, Y1);
			for (int Y = Y0; Y <= Y1; Y++)
			{
				for (int X = X0; X <= X1; X++) Function((int64) Y * Width + X, Center(X, Y));
			}
		}

		template<typename FFunction>
		void ForEachInside(const TArray<TArray<FVector2D>>& Rings, FFunction&& Function) const
		{
			const FBox2D Box(Rings[0]);
			int X0, X1, Y0, Y1;
			PixelRange(Box.Min.Y, Box.Max.Y, Pixel.Y, Height, Y0, Y1);
			TArray<double> Crossings;
			for (int Y = Y0; Y <= Y1; Y++)
			{
				const double CY = (Y + 0.5) * Pixel.Y;
				Crossings.Reset();
				for (const TArray<FVector2D>& Ring : Rings)
				{
					for (int I = 0; I + 1 < Ring.Num(); I++)
					{
						const FVector2D& A = Ring[I];
						const FVector2D& B = Ring[I + 1];
						if ((A.Y <= CY) != (B.Y <= CY)) Crossings.Add(A.X + (CY - A.Y) / (B.Y - A.Y) * (B.X - A.X));
					}
				}
				Crossings.Sort();
				for (int K = 0; K + 1 < Crossings.Num(); K += 2)
				{
					PixelRange(Crossings[K], Crossings[K + 1], Pixel.X, Width, X0, X1);
					for (int X = X0; X <= X1; X++)
					{
						const double CX = (X + 0.5) * Pixel.X;
						if (CX >= Crossings[K] && CX <= Crossings[K + 1]) Function((int64) Y * Width + X);
					}
				}
			}
		}

		double Sample(const FVector2D& Position) const
		{
			const FVector2D Pixels = Position / Pixel;
			if (Width < 2 || Height < 2 || Pixels.X < -1 || Pixels.Y < -1 || Pixels.X > Width + 1 || Pixels.Y > Height + 1) return NAN;
			const FVector2D F(FMath::Clamp(Pixels.X - 0.5, 0.0, Width - 1.0), FMath::Clamp(Pixels.Y - 0.5, 0.0, Height - 1.0));
			const int X = FMath::Min(FMath::FloorToInt32(F.X), Width - 2);
			const int Y = FMath::Min(FMath::FloorToInt32(F.Y), Height - 2);
			const int64 I = (int64) Y * Width + X;
			if (!HasHeight(I) || !HasHeight(I + 1) || !HasHeight(I + Width) || !HasHeight(I + Width + 1)) return NAN;
			return FMath::BiLerp<double>(Heights[I], Heights[I + 1], Heights[I + Width], Heights[I + Width + 1], F.X - X, F.Y - Y);
		}
	};

	void SmoothLineHeights(const FRaster& Raster, const TArray<FVector2D>& Line, double Smoothing, ELCTerrainShapeBlend Blend, TArray<double>& OutHeights)
	{
		const int32 Num = FMath::Min(Line.Num(), OutHeights.Num());
		if (Num <= 0) return;
		TArray<double> Lengths, Samples, Window;
		Lengths.SetNumUninitialized(Num);
		Samples.SetNumUninitialized(Num);
		for (int32 I = 0; I < Num; I++)
		{
			Lengths[I] = I > 0 ? Lengths[I - 1] + FVector2D::Distance(Line[I - 1], Line[I]) : 0.0;
			Samples[I] = Raster.Sample(Line[I]);
		}
		for (int32 I = 0; I < Num; I++)
		{
			if (!FMath::IsNaN(OutHeights[I]) || FMath::IsNaN(Samples[I])) continue;
			double Span = Smoothing * 0.5;
			for (int32 J = I - 1; J >= 0 && Lengths[I] - Lengths[J] <= Span; J--) if (FMath::IsNaN(Samples[J])) { Span = Lengths[I] - Lengths[J + 1]; break; }
			for (int32 J = I + 1; J < Num && Lengths[J] - Lengths[I] <= Span; J++) if (FMath::IsNaN(Samples[J])) { Span = Lengths[J - 1] - Lengths[I]; break; }
			Window.Reset();
			for (int32 J = I; J >= 0 && Lengths[I] - Lengths[J] <= Span; J--) Window.Add(Samples[J]);
			for (int32 J = I + 1; J < Num && Lengths[J] - Lengths[I] <= Span; J++) Window.Add(Samples[J]);
			OutHeights[I] = GetPercentile(Window, Blend);
		}
	}

	double LineHeightAt(const TArray<double>& Heights, int32 I, double T)
	{
		const double H0 = Heights.IsValidIndex(I) ? Heights[I] : NAN;
		const double H1 = Heights.IsValidIndex(I + 1) ? Heights[I + 1] : NAN;
		if (FMath::IsNaN(H0)) return H1;
		if (FMath::IsNaN(H1)) return H0;
		return FMath::Lerp(H0, H1, T);
	}

	double DistanceSquaredToSegment(const FVector2D& C, const FVector2D& A, const FVector2D& B, double& OutT)
	{
		const FVector2D Closest = FMath::ClosestPointOnSegment2D(C, A, B);
		const FVector2D AB = B - A;
		const double Length2 = AB.SizeSquared();
		OutT = Length2 > 0 ? FMath::Clamp((Closest - A).Dot(AB) / Length2, 0.0, 1.0) : 0.0;
		return FVector2D::DistSquared(C, Closest);
	}

	bool Apply(FRaster& Raster, const TArray<TArray<TArray<FVector2D>>>& ShapeRings, TArray<FLCTerrainShape>& Shapes)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(HMTerrainShapes_Apply);
		const int64 Num = (int64) Raster.Width * Raster.Height;
		const double Step = FMath::Min(FMath::Abs(Raster.Pixel.X), FMath::Abs(Raster.Pixel.Y));
		TArray<float> Excess;
		TArray<float> Target;
		TArray<int32> Owner;
		TBitArray<> LowerAreaMask(false, Num);
		Excess.Init(TNumericLimits<float>::Max(), Num);
		Target.SetNumZeroed(Num);
		Owner.Init(INDEX_NONE, Num);

		for (int32 Index = 0; Index < Shapes.Num(); Index++)
		{
			if (Shapes[Index].bArea && Shapes[Index].Blend == ELCTerrainShapeBlend::Lower && !ShapeRings[Index].IsEmpty() && ShapeRings[Index][0].Num() >= 2)
			{
				Raster.ForEachInside(ShapeRings[Index], [&](int64 P) { LowerAreaMask[P] = true; });
			}
		}

		for (int32 Index = 0; Index < Shapes.Num(); Index++)
		{
			FLCTerrainShape& Shape = Shapes[Index];
			const TArray<TArray<FVector2D>>& Rings = ShapeRings[Index];
			if (Rings.IsEmpty() || Rings[0].Num() < 2) continue;
			const bool bInsideOnly = Shape.bArea && Shape.bInsideOnly;
			const bool bIsLower = Shape.Blend == ELCTerrainShapeBlend::Lower;
			const double Margin = bInsideOnly ? 0 : Shape.Width / 2;
			const double EffectiveFalloff = bInsideOnly ? FMath::Max(Shape.Falloff, Step) : Shape.Falloff;
			const double Reach = bInsideOnly ? EffectiveFalloff : Margin + Shape.Falloff;
			const double Reach2 = FMath::Square(Reach);

			FBox2D ShapeBox(ForceInit);
			for (const TArray<FVector2D>& R : Rings) ShapeBox += FBox2D(R);
			ShapeBox = ShapeBox.ExpandBy(Reach);
			int BX0 = 0, BX1 = -1, BY0 = 0, BY1 = -1;
			PixelRange(ShapeBox.Min.X, ShapeBox.Max.X, Raster.Pixel.X, Raster.Width, BX0, BX1);
			PixelRange(ShapeBox.Min.Y, ShapeBox.Max.Y, Raster.Pixel.Y, Raster.Height, BY0, BY1);
			const int32 BWidth = BX1 - BX0 + 1;
			const int32 BHeight = BY1 - BY0 + 1;
			const int64 BNum = (BWidth > 0 && BHeight > 0) ? (int64) BWidth * BHeight : 0;
			auto LocalIdx = [&](int64 P) -> int64
			{
				const int32 X = (int32)(P % Raster.Width);
				const int32 Y = (int32)(P / Raster.Width);
				return (int64)(Y - BY0) * BWidth + (X - BX0);
			};

			TBitArray<> Inside;
			TArray<int64> InsidePixels;
			TArray<double> InsideHeights;
			if (Shape.bArea && BNum > 0)
			{
				Inside.Init(false, BNum);
				Raster.ForEachInside(Rings, [&](int64 P)
				{
					Inside[LocalIdx(P)] = true;
					InsidePixels.Add(P);
					if (Raster.HasHeight(P)) InsideHeights.Add(Raster.Heights[P]);
				});
			}
			const bool bLevel = Shape.bArea && Shape.Smoothing <= 0;
			if (bLevel && !Shape.bHasLevel)
			{
				if (!InsideHeights.IsEmpty())
				{
					Shape.Level = GetPercentile(InsideHeights, Shape.Blend);
					Shape.bHasLevel = true;
				}
				else
				{
					const double Sample = Raster.Sample(Rings[0][0]);
					if (!FMath::IsNaN(Sample))
					{
						Shape.Level = Sample;
						Shape.bHasLevel = true;
					}
					else if (Shape.bHasFallbackLevel && Raster.Contains(Rings[0][0]))
					{
						Shape.Level = Shape.FallbackLevel;
						Shape.bHasLevel = true;
					}
					else
					{
						continue;
					}
				}
			}

			if (Shape.bArea && !bLevel && Shape.Smoothing > 0)
			{
				if (Shape.CellSize.X <= 0 || Shape.CellSize.Y <= 0)
				{
					const double CenterLat = Shape.BoundsWGS84.bIsValid ? Shape.BoundsWGS84.GetCenter().Y : Shape.Rings[0].Points[0].Y;
					const double SizeLat = Shape.Smoothing / MetersPerDegree;
					Shape.CellSize = FVector2D(SizeLat / FMath::Max(FMath::Cos(FMath::DegreesToRadians(CenterLat)), 0.1), SizeLat);
				}
				TMap<FIntPoint, TArray<double>> NewBuckets;
				auto AddSample = [&](const FVector2D& Pos, double H)
				{
					const FVector2D LonLat = Raster.LonLatAt(Pos);
					const FIntPoint Key(FMath::FloorToInt32(LonLat.X / Shape.CellSize.X), FMath::FloorToInt32(LonLat.Y / Shape.CellSize.Y));
					if (!Shape.CellHeights.Contains(Key)) NewBuckets.FindOrAdd(Key).Add(H);
				};
				for (int64 P : InsidePixels)
				{
					if (Raster.HasHeight(P)) AddSample(Raster.Center((int32)(P % Raster.Width), (int32)(P / Raster.Width)), Raster.Heights[P]);
				}
				if (InsideHeights.IsEmpty())
				{
					const double SampleStep = FMath::Max(Step, Shape.Smoothing * 0.5);
					const TArray<FVector2D>& Outer = Rings[0];
					for (int32 I = 0; I + 1 < Outer.Num(); I++)
					{
						const FVector2D& A = Outer[I];
						const FVector2D& B = Outer[I + 1];
						const int32 Steps = FMath::Max(1, FMath::CeilToInt(FVector2D::Distance(A, B) / SampleStep));
						for (int32 K = 0; K <= Steps; K++)
						{
							const FVector2D Pt = FMath::Lerp(A, B, (double)K / Steps);
							if (!Raster.Contains(Pt)) continue;
							const double H = Raster.Sample(Pt);
							if (!FMath::IsNaN(H)) AddSample(Pt, H);
						}
					}
				}
				for (TPair<FIntPoint, TArray<double>>& Bucket : NewBuckets)
				{
					Shape.CellHeights.Add(Bucket.Key, GetPercentile(Bucket.Value, Shape.Blend));
				}
			}

			auto SampleArea = [&](const FVector2D& Pos) -> double
			{
				if (bLevel) return Shape.Level;
				return Shape.SampleCells(Raster.LonLatAt(Pos)).Get(NAN);
			};

			auto Offer = [&](int64 P, double E, double TargetHeight)
			{
				if (!((E <= 0 || E < EffectiveFalloff) && !FMath::IsNaN(TargetHeight))) return;
				const int32 ExistingOwner = Owner[P];
				if (ExistingOwner != INDEX_NONE)
				{
					const bool bOldLower = Shapes[ExistingOwner].Blend == ELCTerrainShapeBlend::Lower;
					if (!bIsLower && bOldLower) return;
					if (bIsLower && bOldLower && E <= 0 && Excess[P] <= 0)
					{
						if (TargetHeight >= Target[P]) return;
					}
					else if (bIsLower == bOldLower && E >= Excess[P]) return;
				}
				Excess[P] = E;
				Target[P] = TargetHeight;
				Owner[P] = Index;
			};

			TArray<float> ShapeDist;
			if (bInsideOnly && BNum > 0)
			{
				ShapeDist.Init(TNumericLimits<float>::Max(), BNum);
			}
			else if (Shape.bArea)
			{
				for (int64 P : InsidePixels)
				{
					const double H = SampleArea(Raster.Center((int32)(P % Raster.Width), (int32)(P / Raster.Width)));
					Offer(P, -Reach, H + Shape.Offset);
				}
			}

			for (int32 RingIndex = 0; RingIndex < Rings.Num(); RingIndex++)
			{
				const TArray<FVector2D>& Ring = Rings[RingIndex];
				if (Ring.Num() < 2) continue;

				TArray<double>& Heights = Shape.Rings[RingIndex].Heights;
				if (!Shape.bArea) SmoothLineHeights(Raster, Ring, Shape.Smoothing, Shape.Blend, Heights);

				for (int I = 0; I + 1 < Ring.Num(); I++)
				{
					const FVector2D& A = Ring[I];
					const FVector2D& B = Ring[I + 1];
					if (bInsideOnly && bIsLower)
					{
						const FVector2D Dir = (B - A).GetSafeNormal();
						const FVector2D Normal(-Dir.Y, Dir.X);
						const FVector2D Mid = (A + B) * 0.5;
						auto IsLowerWater = [&](const FVector2D& Pos)
						{
							const int32 PX = FMath::FloorToInt32(Pos.X / Raster.Pixel.X);
							const int32 PY = FMath::FloorToInt32(Pos.Y / Raster.Pixel.Y);
							return PX >= 0 && PX < Raster.Width && PY >= 0 && PY < Raster.Height && LowerAreaMask[(int64)PY * Raster.Width + PX];
						};
						if (IsLowerWater(Mid + Normal * Step) && IsLowerWater(Mid - Normal * Step)) continue;
					}
					if (BNum > 0) Raster.ForEachPixel(FBox2D(FVector2D::Min(A, B), FVector2D::Max(A, B)).ExpandBy(Reach), [&](int64 P, const FVector2D& C)
					{
						const int64 LP = LocalIdx(P);
						if (bInsideOnly && !Inside[LP]) return;
						double T;
						const double D2 = DistanceSquaredToSegment(C, A, B, T);
						if (D2 > Reach2) return;
						const double D = FMath::Sqrt(D2);
						if (bInsideOnly)
						{
							if (D < ShapeDist[LP]) ShapeDist[LP] = D;
							return;
						}
						if (Shape.bArea && Inside[LP]) return;
						double H = Shape.bArea ? SampleArea(C) : LineHeightAt(Heights, I, T);
						if (Shape.bArea && !bLevel && FMath::IsNaN(H)) H = SampleArea(FMath::Lerp(A, B, T));
						Offer(P, D - Margin, H + Shape.Offset);
					});
				}
			}

			if (bInsideOnly && BNum > 0)
			{
				for (int64 P : InsidePixels)
				{
					const int64 LP = LocalIdx(P);
					const double W = SampleArea(Raster.Center((int32)(P % Raster.Width), (int32)(P / Raster.Width)));
					if (FMath::IsNaN(W)) continue;
					const double E = ShapeDist[LP] < EffectiveFalloff ? EffectiveFalloff - ShapeDist[LP] : 0.0;
					Offer(P, E, W + Shape.Offset);
				}
			}
		}

		bool bChanged = false;
		for (int64 P = 0; P < Num; P++)
		{
			if (Owner[P] == INDEX_NONE || !Raster.HasHeight(P)) continue;
			const FLCTerrainShape& Shape = Shapes[Owner[P]];
			const double Terrain = Raster.Heights[P];
			const double EffectiveFalloff = Shape.bArea && Shape.bInsideOnly ? FMath::Max(Shape.Falloff, Step) : Shape.Falloff;
			const double Alpha = Excess[P] <= 0 ? 1 : (EffectiveFalloff > 0 ? 1 - FMath::SmoothStep(0.0, EffectiveFalloff, (double) Excess[P]) : 0);
			double Height = FMath::Lerp(Terrain, (double) Target[P], Alpha);
			if (Shape.Blend == ELCTerrainShapeBlend::Lower || LowerAreaMask[P]) Height = FMath::Min(Height, Terrain);
			if (Shape.Blend == ELCTerrainShapeBlend::Raise && !LowerAreaMask[P]) Height = FMath::Max(Height, Terrain);
			bChanged |= Height != Terrain;
			Raster.Heights[P] = Height;
		}
		return bChanged;
	}
}

bool HMTerrainShapes::OnFetch(FString InputCRS, TArray<FString> InputFiles)
{
	OutputCRS = InputCRS;
	for (int32 Index = 0; Index < InputFiles.Num(); Index++)
	{
		const FString& InputFile = InputFiles[Index];
		const FString FileName = InputFiles.Num() == 1
			? FPaths::GetBaseFilename(InputFile) + TEXT(".tif")
			: FString::Printf(TEXT("%s_%d.tif"), *FPaths::GetBaseFilename(InputFile), Index);
		const FString OutputFile = FPaths::Combine(OutputDir, FileName);
		bool bChanged = false;
		if (!ApplyShapes(InputFile, OutputFile, bChanged)) return false;
		OutputFiles.Add(bChanged ? OutputFile : InputFile);
	}
	return true;
}

bool HMTerrainShapes::ApplyShapes(const FString& InputFile, const FString& OutputFile, bool& bOutChanged)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(HMTerrainShapes_ApplyShapes);
	GDALDataset* Input = (GDALDataset*) GDALOpen(TCHAR_TO_UTF8(*InputFile), GA_ReadOnly);
	if (!Input)
	{
		UE_LOG(LogImageDownloader, Error, TEXT("Could not open '%s' to apply terrain shapes"), *InputFile);
		return false;
	}
	ON_SCOPE_EXIT { GDALClose(Input); };

	double GeoTransform[6];
	const OGRSpatialReference* InputSRS = Input->GetSpatialRef();
	if (!InputSRS || Input->GetGeoTransform(GeoTransform) != CE_None || GeoTransform[1] == 0 || GeoTransform[2] != 0 || GeoTransform[4] != 0 || GeoTransform[5] == 0)
	{
		UE_LOG(LogImageDownloader, Warning, TEXT("'%s' is not georeferenced north up, terrain shapes are not applied"), *InputFile);
		return true;
	}

	OGRSpatialReference RasterSRS(*InputSRS);
	OGRSpatialReference WGS84;
	WGS84.SetWellKnownGeogCS("WGS84");
	RasterSRS.SetAxisMappingStrategy(OAMS_TRADITIONAL_GIS_ORDER);
	WGS84.SetAxisMappingStrategy(OAMS_TRADITIONAL_GIS_ORDER);
	const FTransformPtr ToWGS84 = MakeTransform(RasterSRS, WGS84);
	const FTransformPtr ToRaster = MakeTransform(WGS84, RasterSRS);
	if (!ToWGS84 || !ToRaster)
	{
		UE_LOG(LogImageDownloader, Error, TEXT("Could not transform between WGS84 and the CRS of '%s'"), *InputFile);
		return false;
	}

	FRaster Raster;
	Raster.Width = Input->GetRasterXSize();
	Raster.Height = Input->GetRasterYSize();
	if (Raster.Width <= 0 || Raster.Height <= 0 || Input->GetRasterCount() < 1) return false;
	const double X0 = GeoTransform[0];
	const double X1 = X0 + Raster.Width * GeoTransform[1];
	const double Y0 = GeoTransform[3];
	const double Y1 = Y0 + Raster.Height * GeoTransform[5];
	const double CenterX = (X0 + X1) / 2;
	const double CenterY = (Y0 + Y1) / 2;
	FBox2D Bounds;
	double ProbeX[3] = { CenterX, CenterX + GeoTransform[1], CenterX };
	double ProbeY[3] = { CenterY, CenterY, CenterY + GeoTransform[5] };
	if (!ToWGS84->TransformBounds(FMath::Min(X0, X1), FMath::Min(Y0, Y1), FMath::Max(X0, X1), FMath::Max(Y0, Y1), &Bounds.Min.X, &Bounds.Min.Y, &Bounds.Max.X, &Bounds.Max.Y, 21) || !ToWGS84->Transform(3, ProbeX, ProbeY))
	{
		UE_LOG(LogImageDownloader, Error, TEXT("Could not compute the WGS84 bounds of '%s'"), *InputFile);
		return false;
	}
	Bounds.bIsValid = true;

	TArray<FLCTerrainShape> Shapes;
	if (!GetShapes(Bounds.ExpandBy(ShapesMarginDegrees), Shapes)) return false;
	if (Shapes.IsEmpty()) return true;

	auto WGS84Meters = [&](int Probe)
	{
		const double LongitudeScale = FMath::Cos(FMath::DegreesToRadians(ProbeY[0]));
		return MetersPerDegree * FVector2D((ProbeX[Probe] - ProbeX[0]) * LongitudeScale, ProbeY[Probe] - ProbeY[0]).Size();
	};
	const FVector2D Meters(WGS84Meters(1) / FMath::Abs(GeoTransform[1]), WGS84Meters(2) / FMath::Abs(GeoTransform[5]));
	Raster.Pixel = FVector2D(GeoTransform[1], GeoTransform[5]) * Meters;
	Raster.CenterLonLat = FVector2D(ProbeX[0], ProbeY[0]);
	Raster.LonLatStepX = FVector2D(ProbeX[1] - ProbeX[0], ProbeY[1] - ProbeY[0]);
	Raster.LonLatStepY = FVector2D(ProbeX[2] - ProbeX[0], ProbeY[2] - ProbeY[0]);

	auto ToLocal = [&](const TArray<FVector2D>& Points, bool bClose, TArray<FVector2D>& OutPoints)
	{
		TArray<double> X, Y;
		for (const FVector2D& Point : Points)
		{
			X.Add(Point.X);
			Y.Add(Point.Y);
		}
		if (X.IsEmpty() || !ToRaster->Transform(X.Num(), X.GetData(), Y.GetData())) return;
		for (int I = 0; I < X.Num(); I++) OutPoints.Add(FVector2D(X[I] - GeoTransform[0], Y[I] - GeoTransform[3]) * Meters);
		if (bClose && OutPoints[0] != OutPoints.Last()) OutPoints.Add(FVector2D(OutPoints[0]));
	};

	TArray<TArray<TArray<FVector2D>>> ShapeRings;
	ShapeRings.SetNum(Shapes.Num());
	for (int32 Index = 0; Index < Shapes.Num(); Index++)
	{
		for (const FLCTerrainRing& Ring : Shapes[Index].Rings) ToLocal(Ring.Points, Shapes[Index].bArea, ShapeRings[Index].AddDefaulted_GetRef());
	}

	GDALRasterBand* Band = Input->GetRasterBand(1);
	if (!Band) return false;
	int bHasNoData = 0;
	const double NoData = Band->GetNoDataValue(&bHasNoData);
	if (bHasNoData) Raster.NoData = (float) NoData;
	Raster.Heights.SetNumUninitialized((int64) Raster.Width * Raster.Height);
	if (Band->RasterIO(GF_Read, 0, 0, Raster.Width, Raster.Height, Raster.Heights.GetData(), Raster.Width, Raster.Height, GDT_Float32, 0, 0) != CE_None)
	{
		UE_LOG(LogImageDownloader, Error, TEXT("Could not read the heights of '%s'"), *InputFile);
		return false;
	}

	bOutChanged = Apply(Raster, ShapeRings, Shapes);
	if (!LearnHeights(Shapes)) return false;
	if (!bOutChanged) return true;

	GDALDriver* Driver = GetGDALDriverManager()->GetDriverByName("GTiff");
	GDALDataset* Output = Driver ? Driver->Create(TCHAR_TO_UTF8(*OutputFile), Raster.Width, Raster.Height, 1, GDT_Float32, nullptr) : nullptr;
	if (!Output)
	{
		UE_LOG(LogImageDownloader, Error, TEXT("Could not create '%s'"), *OutputFile);
		return false;
	}
	ON_SCOPE_EXIT { GDALClose(Output); };

	Output->SetGeoTransform(GeoTransform);
	Output->SetSpatialRef(InputSRS);
	GDALRasterBand* OutputBand = Output->GetRasterBand(1);
	if (bHasNoData) OutputBand->SetNoDataValue(NoData);
	if (OutputBand->RasterIO(GF_Write, 0, 0, Raster.Width, Raster.Height, Raster.Heights.GetData(), Raster.Width, Raster.Height, GDT_Float32, 0, 0) != CE_None)
	{
		UE_LOG(LogImageDownloader, Error, TEXT("Could not write '%s'"), *OutputFile);
		return false;
	}

	UE_LOG(LogImageDownloader, Log, TEXT("Applied %d terrain shapes to '%s'"), Shapes.Num(), *InputFile);
	return true;
}
