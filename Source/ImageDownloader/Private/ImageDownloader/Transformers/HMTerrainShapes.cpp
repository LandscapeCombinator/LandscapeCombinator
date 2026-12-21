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
		TArray<float> Heights;
		TOptional<float> NoData;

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

	struct FProfile
	{
		double Step = 1;
		TArray<double> Lengths;
		TArray<double> Heights;

		FProfile(const FRaster& Raster, const TArray<FVector2D>& Line, double Step0, double Smoothing, ELCTerrainShapeBlend Blend, bool bClosed) : Step(Step0)
		{
			Lengths.Add(0);
			for (int I = 1; I < Line.Num(); I++) Lengths.Add(Lengths.Last() + FVector2D::Distance(Line[I - 1], Line[I]));

			TArray<double> Samples;
			const double TotalLength = Lengths.Last();
			if (TotalLength > 0)
			{
				const int NumSteps = FMath::Max(bClosed ? 3 : 1, FMath::CeilToInt(TotalLength / Step0));
				Step = TotalLength / NumSteps;
				int Segment = 0;
				for (int K = 0; K <= NumSteps; K++)
				{
					const double S = K == NumSteps ? TotalLength : K * Step;
					while (Segment + 2 < Lengths.Num() && Lengths[Segment + 1] < S) Segment++;
					const double SegmentLength = Lengths[Segment + 1] - Lengths[Segment];
					const double T = SegmentLength > 0 ? FMath::Clamp((S - Lengths[Segment]) / SegmentLength, 0.0, 1.0) : 0;
					Samples.Add(Raster.Sample(FMath::Lerp(Line[Segment], Line[Segment + 1], T)));
				}
			}
			else
			{
				Step = FMath::Max(Step0, 1.0);
				Samples.Add(Raster.Sample(Line[0]));
			}

			const bool bWrap = bClosed && Samples.Num() > 1;
			const int Period = bWrap ? Samples.Num() - 1 : Samples.Num();
			const int MaxRadius = bWrap ? FMath::Min(FMath::RoundToInt(Smoothing / (2 * Step)), Period / 2) : FMath::RoundToInt(Smoothing / (2 * Step));
			auto SampleAt = [&](int Idx) -> double
			{
				if (bWrap) return Samples[((Idx % Period) + Period) % Period];
				return (Idx >= 0 && Idx < Samples.Num()) ? Samples[Idx] : NAN;
			};

			TArray<double> Window;
			for (int K = 0; K < Samples.Num(); K++)
			{
				if (FMath::IsNaN(SampleAt(K)))
				{
					Heights.Add(NAN);
					continue;
				}
				int Half = 0;
				while (Half < MaxRadius && !FMath::IsNaN(SampleAt(K - Half - 1)) && !FMath::IsNaN(SampleAt(K + Half + 1)))
				{
					Half++;
				}
				Window.Reset();
				for (int I = K - Half; I <= K + Half; I++)
				{
					Window.Add(SampleAt(I));
				}
				Heights.Add(GetPercentile(Window, Blend));
			}
		}

		double At(double S) const
		{
			if (Heights.IsEmpty()) return NAN;
			const double F = FMath::Clamp(S / Step, 0.0, Heights.Num() - 1.0);
			const int K = FMath::FloorToInt(F);
			const double H0 = Heights[K];
			const double H1 = Heights[FMath::Min(K + 1, Heights.Num() - 1)];
			if (FMath::IsNaN(H0)) return H1;
			if (FMath::IsNaN(H1)) return H0;
			return FMath::Lerp(H0, H1, F - K);
		}
	};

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
			FLCTerrainShape& Shape = Shapes[Index];
			const TArray<TArray<FVector2D>>& Rings = ShapeRings[Index];
			if (Rings.IsEmpty() || Rings[0].Num() < 2) continue;
			const bool bInsideOnly = Shape.bArea && Shape.bInsideOnly;
			const bool bIsLower = Shape.Blend == ELCTerrainShapeBlend::Lower;
			const double Margin = bInsideOnly ? 0 : Shape.Width / 2;
			const double EffectiveFalloff = bInsideOnly ? FMath::Max(Shape.Falloff, Step) : Shape.Falloff;
			const double Reach = bInsideOnly ? FMath::Max(EffectiveFalloff, Shape.Smoothing) : Margin + FMath::Max(Shape.Falloff, Shape.bArea ? Shape.Smoothing : 0);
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
					if (bIsLower) LowerAreaMask[P] = true;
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

			auto Offer = [&](int64 P, double E, double Height)
			{
				if (!((E <= 0 || E < EffectiveFalloff) && !FMath::IsNaN(Height))) return;
				const int32 ExistingOwner = Owner[P];
				if (ExistingOwner != INDEX_NONE)
				{
					const bool bOldLower = Shapes[ExistingOwner].Blend == ELCTerrainShapeBlend::Lower;
					if (!bIsLower && bOldLower) return;
					if (bIsLower == bOldLower && E >= Excess[P]) return;
				}
				Excess[P] = E;
				Target[P] = Height + Shape.Offset;
				Owner[P] = Index;
			};

			TArray<float> ShapeDist;
			TArray<float> ShapeHeightDist;
			TArray<float> ShapeHeight;
			if (bInsideOnly && BNum > 0)
			{
				ShapeDist.Init(TNumericLimits<float>::Max(), BNum);
				if (!bLevel)
				{
					ShapeHeightDist.Init(TNumericLimits<float>::Max(), BNum);
					ShapeHeight.Init(NAN, BNum);
				}
			}
			else if (Shape.bArea)
			{
				for (int64 P : InsidePixels) Offer(P, -Reach, bLevel ? Shape.Level : (Raster.HasHeight(P) ? (double) Raster.Heights[P] : NAN));
			}

			for (int32 RingIndex = 0; RingIndex < Rings.Num(); RingIndex++)
			{
				const TArray<FVector2D>& Ring = Rings[RingIndex];
				if (Ring.Num() < 2) continue;

				TOptional<FProfile> Profile;
				TArray<double>& Heights = Shape.Rings[RingIndex].Heights;
				if (!bLevel)
				{
					Profile.Emplace(Raster, Ring, Step, Shape.Smoothing, Shape.Blend, Shape.bArea);
					for (int32 I = 0; I < Heights.Num(); I++)
					{
						if (FMath::IsNaN(Heights[I]) && !FMath::IsNaN(Raster.Sample(Ring[I]))) Heights[I] = Profile->At(Profile->Lengths[I]);
					}
				}
				auto HeightAt = [&](int32 I, double T)
				{
					if (bLevel) return Shape.Level;
					const double Height = FMath::Lerp(Heights[I], Heights[(I + 1) % Heights.Num()], T);
					return FMath::IsNaN(Height) ? Profile->At(FMath::Lerp(Profile->Lengths[I], Profile->Lengths[I + 1], T)) : Height;
				};
				for (int I = 0; I + 1 < Ring.Num(); I++)
				{
					const FVector2D& A = Ring[I];
					const FVector2D& B = Ring[I + 1];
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
							if (!bLevel && D < ShapeHeightDist[LP])
							{
								const double H = HeightAt(I, T);
								if (!FMath::IsNaN(H))
								{
									ShapeHeightDist[LP] = D;
									ShapeHeight[LP] = H;
								}
							}
							return;
						}
						const bool bInArea = Shape.bArea && Inside[LP];
						const double E = bInArea ? FMath::Min(D - Reach, 0.0) - Reach : D - Margin;
						double H = HeightAt(I, T);
						if (bInArea && !bLevel && D > Margin && Reach > Margin && Raster.HasHeight(P) && !FMath::IsNaN(H))
						{
							H = FMath::Lerp(H, (double) Raster.Heights[P], FMath::SmoothStep(Margin, Reach, D));
						}
						Offer(P, E, H);
					});
				}
			}

			if (bInsideOnly && BNum > 0)
			{
				for (int64 P : InsidePixels)
				{
					const int64 LP = LocalIdx(P);
					const double FallbackH = Raster.HasHeight(P) ? (double) Raster.Heights[P] : NAN;
					const double H = bLevel ? Shape.Level : (!FMath::IsNaN(ShapeHeight[LP]) ? (double) ShapeHeight[LP] : FallbackH);
					const double E = ShapeDist[LP] < EffectiveFalloff ? EffectiveFalloff - ShapeDist[LP] : 0.0;
					Offer(P, E, H);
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
