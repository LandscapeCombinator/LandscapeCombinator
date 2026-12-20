// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#include "LandscapeCombinator/LandscapeFoliageGrid.h"

#include "Coordinates/GlobalCoordinates.h"
#include "GDALInterface/GDALInterface.h"
#include "SplineImporter/OGRArealIndex.h"

namespace
{
	constexpr double MinCosLat = 0.05;
	constexpr double MaxSphereLatDeg = 89.5;
	constexpr double LayerCellMarginDeg = 0.0005;

	double WrapLonDelta(double DeltaDeg)
	{
		return FMath::Fmod(DeltaDeg + 540.0, 360.0) - 180.0;
	}

	double WrapLon(double LonDeg)
	{
		return FMath::Fmod(FMath::Fmod(LonDeg + 180.0, 360.0) + 360.0, 360.0) - 180.0;
	}

	bool ConvertFlatUnrealToLonLat(UGlobalCoordinates* Coordinates, OGRCoordinateTransformation* FlatToWGS84, const FVector& WorldPos, FVector2D& OutLonLat)
	{
		if (!Coordinates) return false;
		const FVector2D XY(WorldPos.X, WorldPos.Y);
		if (Coordinates->CRS.Equals(TEXT("EPSG:4326"), ESearchCase::IgnoreCase))
		{
			Coordinates->GetCRSCoordinatesFromUnrealLocation(XY, OutLonLat);
			OutLonLat.X = WrapLon(OutLonLat.X);
			return true;
		}
		if (!FlatToWGS84) return false;
		if (!Coordinates->GetCRSCoordinatesFromUnrealLocation(XY, FlatToWGS84, OutLonLat)) return false;
		OutLonLat.X = WrapLon(OutLonLat.X);
		return true;
	}
}

bool FLCFoliageCellFrame::EvalLonLat(double SignedEast, double SignedNorth, double& OutLon, double& OutLat) const
{
	if (!bHasLonLat) return false;
	OutLon = WrapLon(CenterLonLat.X + SignedEast * LonLatStepEast.X + SignedNorth * LonLatStepNorth.X);
	OutLat = FMath::Clamp(CenterLonLat.Y + SignedEast * LonLatStepEast.Y + SignedNorth * LonLatStepNorth.Y, -90.0, 90.0);
	return true;
}

int64 LCFoliageGrid::PositiveMod(int64 Value, int64 Modulus)
{
	const int64 R = Value % Modulus;
	return R < 0 ? R + Modulus : R;
}

int64 LCFoliageGrid::ComputeSphereColsForRow(int64 Row, double DeltaLatDeg)
{
	const double CenterLat = (static_cast<double>(Row) + 0.5) * DeltaLatDeg;
	const double CosLat = FMath::Max(FMath::Cos(FMath::DegreesToRadians(CenterLat)), MinCosLat);
	return FMath::Max<int64>(1, FMath::RoundToInt64((360.0 * CosLat) / DeltaLatDeg));
}

int32 LCFoliageGrid::MakeLayerCellSeed(const FLCFoliageCellKey& Key, int32 LayerIndex, int32 SeedOffset)
{
	uint64 H = static_cast<uint64>(Key.X) * 0x9E3779B97F4A7C15ULL;
	H ^= static_cast<uint64>(Key.Y) * 0xBF58476D1CE4E5B9ULL;
	H ^= (static_cast<uint64>(static_cast<uint32>(LayerIndex)) << 32) | static_cast<uint64>(static_cast<uint32>(SeedOffset));
	H ^= 0x243F6A8885A308D3ULL;
	H = (H ^ (H >> 30)) * 0xBF58476D1CE4E5B9ULL;
	H = (H ^ (H >> 27)) * 0x94D049BB133111EBULL;
	H ^= (H >> 31);
	return static_cast<int32>(H ^ (H >> 32));
}

double LCFoliageGrid::ComputeAltitudeCm(const UGlobalCoordinates* Coordinates, const FVector& WorldPos)
{
	if (UGlobalCoordinates::IsSphere(Coordinates))
	{
		return (WorldPos - Coordinates->SphereCenter()).Size() - Coordinates->BodyRadiusCm;
	}
	return WorldPos.Z;
}

FLCFoliageCellFrame LCFoliageGrid::ComputeCellFrame(UGlobalCoordinates* Coordinates, const FLCFoliageCellKey& Key, double CellSizeCm, double ReferenceAltCm, OGRCoordinateTransformation* FlatToWGS84)
{
	FLCFoliageCellFrame Frame;

	if (UGlobalCoordinates::IsSphere(Coordinates))
	{
		const double DeltaLatDeg = FMath::RadiansToDegrees(CellSizeCm / Coordinates->BodyRadiusCm);
		const int64 NumCols = ComputeSphereColsForRow(Key.Y, DeltaLatDeg);
		const double DeltaLonDeg = 360.0 / static_cast<double>(NumCols);
		const double CenterLat = (static_cast<double>(Key.Y) + 0.5) * DeltaLatDeg;
		const double CenterLon = -180.0 + (static_cast<double>(Key.X) + 0.5) * DeltaLonDeg;

		Frame.bIsSphere = true;
		Frame.SphereCenter = Coordinates->SphereCenter();
		Frame.BodyRadiusCm = Coordinates->BodyRadiusCm;
		Frame.Center = Coordinates->ToWorld(CenterLon, CenterLat, ReferenceAltCm);
		Frame.CenterLonLat = FVector2D(CenterLon, CenterLat);
		Frame.LonLatStepEast = FVector2D(0.5 * DeltaLonDeg, 0.0);
		Frame.LonLatStepNorth = FVector2D(0.0, 0.5 * DeltaLatDeg);
		Frame.bHasLonLat = true;

		Coordinates->GetLocalFrame(CenterLon, CenterLat, Frame.East, Frame.North, Frame.Up);

		const double R = Coordinates->BodyRadiusCm + ReferenceAltCm;
		const double CosLat = FMath::Max(FMath::Cos(FMath::DegreesToRadians(CenterLat)), MinCosLat);
		Frame.HalfExtentEast = 0.5 * FMath::DegreesToRadians(DeltaLonDeg) * R * CosLat;
		Frame.HalfExtentNorth = 0.5 * FMath::DegreesToRadians(DeltaLatDeg) * R;
	}
	else
	{
		Frame.Center = FVector((static_cast<double>(Key.X) + 0.5) * CellSizeCm, (static_cast<double>(Key.Y) + 0.5) * CellSizeCm, ReferenceAltCm);
		Frame.East = FVector::ForwardVector;
		Frame.North = FVector::RightVector;
		Frame.Up = FVector::UpVector;
		Frame.HalfExtentEast = 0.5 * CellSizeCm;
		Frame.HalfExtentNorth = 0.5 * CellSizeCm;

		if (Coordinates)
		{
			FVector2D LonLat0 = FVector2D::ZeroVector;
			FVector2D LonLatE = FVector2D::ZeroVector;
			FVector2D LonLatN = FVector2D::ZeroVector;
			if (ConvertFlatUnrealToLonLat(Coordinates, FlatToWGS84, Frame.Center, LonLat0)
				&& ConvertFlatUnrealToLonLat(Coordinates, FlatToWGS84, Frame.Center + Frame.East * Frame.HalfExtentEast, LonLatE)
				&& ConvertFlatUnrealToLonLat(Coordinates, FlatToWGS84, Frame.Center + Frame.North * Frame.HalfExtentNorth, LonLatN))
			{
				Frame.CenterLonLat = LonLat0;
				Frame.LonLatStepEast = FVector2D(WrapLonDelta(LonLatE.X - LonLat0.X), LonLatE.Y - LonLat0.Y);
				Frame.LonLatStepNorth = FVector2D(WrapLonDelta(LonLatN.X - LonLat0.X), LonLatN.Y - LonLat0.Y);
				Frame.bHasLonLat = true;
			}
		}
	}

	return Frame;
}

void LCFoliageGrid::EnumerateCellsInRadius(UGlobalCoordinates* Coordinates, const FVector& GroundPos, double CellSizeCm, double MaxRadiusCm, TFunctionRef<void(const FLCFoliageCellKey&, const FVector&, const FVector2D&, bool, double)> Visitor)
{
	const double MaxRadiusSq = FMath::Square(MaxRadiusCm);

	if (UGlobalCoordinates::IsSphere(Coordinates))
	{
		double PlayerLon = 0.0;
		double PlayerLat = 0.0;
		double PlayerAltCm = 0.0;
		Coordinates->FromWorld(GroundPos, PlayerLon, PlayerLat, PlayerAltCm);

		const double DeltaLatDeg = FMath::RadiansToDegrees(CellSizeCm / Coordinates->BodyRadiusCm);
		const int64 CenterRow = FMath::FloorToInt64(PlayerLat / DeltaLatDeg);
		const int64 MaxRow = FMath::FloorToInt64(MaxSphereLatDeg / DeltaLatDeg);
		const int64 RowSpan = FMath::CeilToInt64(MaxRadiusCm / CellSizeCm);

		for (int64 Row = CenterRow - RowSpan; Row <= CenterRow + RowSpan; ++Row)
		{
			if (Row < -MaxRow || Row > MaxRow) continue;

			const double RowCenterLat = (static_cast<double>(Row) + 0.5) * DeltaLatDeg;
			const double DeltaLatCm = FMath::DegreesToRadians(RowCenterLat - PlayerLat) * Coordinates->BodyRadiusCm;
			const double DeltaLatSq = DeltaLatCm * DeltaLatCm;
			if (DeltaLatSq > MaxRadiusSq) continue;

			const double CosLat = FMath::Max(FMath::Cos(FMath::DegreesToRadians(RowCenterLat)), MinCosLat);
			const int64 NumCols = ComputeSphereColsForRow(Row, DeltaLatDeg);
			const double DeltaLonDeg = 360.0 / static_cast<double>(NumCols);
			const int64 CenterCol = PositiveMod(FMath::FloorToInt64((PlayerLon + 180.0) / DeltaLonDeg), NumCols);

			const double RemainingCm = FMath::Sqrt(FMath::Max(0.0, MaxRadiusSq - DeltaLatSq));
			const int64 ColSpan = FMath::Min<int64>((NumCols - 1) / 2, FMath::CeilToInt64(RemainingCm / CellSizeCm) + 1);

			for (int64 DeltaCol = -ColSpan; DeltaCol <= ColSpan; ++DeltaCol)
			{
				const int64 Col = PositiveMod(CenterCol + DeltaCol, NumCols);
				const double CenterLon = -180.0 + (static_cast<double>(Col) + 0.5) * DeltaLonDeg;
				const double DeltaLonCm = FMath::DegreesToRadians(WrapLonDelta(CenterLon - PlayerLon)) * Coordinates->BodyRadiusCm * CosLat;
				const double DistSq = DeltaLatSq + DeltaLonCm * DeltaLonCm;
				if (DistSq > MaxRadiusSq) continue;

				const FLCFoliageCellKey Key{ Col, Row };
				const FVector CellCenter = Coordinates->ToWorld(CenterLon, RowCenterLat, PlayerAltCm);
				Visitor(Key, CellCenter, FVector2D(CenterLon, RowCenterLat), true, DistSq);
			}
		}
	}
	else
	{
		const int64 CenterX = FMath::FloorToInt64(GroundPos.X / CellSizeCm);
		const int64 CenterY = FMath::FloorToInt64(GroundPos.Y / CellSizeCm);
		const int64 Span = FMath::CeilToInt64(MaxRadiusCm / CellSizeCm);

		for (int64 Y = CenterY - Span; Y <= CenterY + Span; ++Y)
		{
			const double WorldY = (static_cast<double>(Y) + 0.5) * CellSizeCm;
			const double DY = WorldY - GroundPos.Y;
			if (DY * DY > MaxRadiusSq) continue;

			for (int64 X = CenterX - Span; X <= CenterX + Span; ++X)
			{
				const double WorldX = (static_cast<double>(X) + 0.5) * CellSizeCm;
				const double DX = WorldX - GroundPos.X;
				const double DistSq = DX * DX + DY * DY;
				if (DistSq > MaxRadiusSq) continue;

				const FLCFoliageCellKey Key{ X, Y };
				const FVector CellCenter(WorldX, WorldY, GroundPos.Z);
				Visitor(Key, CellCenter, FVector2D::ZeroVector, false, DistSq);
			}
		}
	}
}

float LCFoliageGrid::SampleSurfaceNoise(const FLCFoliageCellFrame& Frame, const FVector& WorldPos, double WavelengthCm, const FVector& Offset)
{
	if (Frame.bIsSphere && Frame.BodyRadiusCm > KINDA_SMALL_NUMBER)
	{
		const FVector Dir = (WorldPos - Frame.SphereCenter).GetSafeNormal();
		const double Scale = Frame.BodyRadiusCm / WavelengthCm;
		return FMath::PerlinNoise3D(Dir * Scale + Offset);
	}
	return FMath::PerlinNoise2D(FVector2D(WorldPos.X / WavelengthCm + Offset.X, WorldPos.Y / WavelengthCm + Offset.Y));
}

bool LCFoliageGrid::PassesOGRFilters(const FLCFoliageCellFrame& Frame, double SignedEast, double SignedNorth, bool bHasIncludeFilters, const TArray<TSharedPtr<const FOGRArealIndex>>& IncludeIndices, const TArray<TSharedPtr<const FOGRArealIndex>>& ExcludeIndices)
{
	if (!bHasIncludeFilters && ExcludeIndices.IsEmpty())
	{
		return true;
	}

	double Lon = 0.0;
	double Lat = 0.0;
	if (!Frame.EvalLonLat(SignedEast, SignedNorth, Lon, Lat))
	{
		return !bHasIncludeFilters;
	}

	if (bHasIncludeFilters)
	{
		bool bInsideInclude = false;
		for (const TSharedPtr<const FOGRArealIndex>& Index : IncludeIndices)
		{
			if (Index.IsValid() && !Index->IsEmpty() && Index->ContainsLonLat(Lon, Lat))
			{
				bInsideInclude = true;
				break;
			}
		}
		if (!bInsideInclude)
		{
			return false;
		}
	}

	for (const TSharedPtr<const FOGRArealIndex>& Index : ExcludeIndices)
	{
		if (Index.IsValid() && !Index->IsEmpty() && Index->ContainsLonLat(Lon, Lat))
		{
			return false;
		}
	}

	return true;
}

bool LCFoliageGrid::OverlapsLonLatBox(const FVector2D& LonLat, const FBox2D& Bounds, double CellSizeCm, double BodyRadiusCm)
{
	const double Radius = BodyRadiusCm > 0.0 ? BodyRadiusCm : 637100000.0;
	const double MarginLatDeg = FMath::Max(LayerCellMarginDeg, FMath::RadiansToDegrees((0.5 * CellSizeCm) / Radius) * 1.1);
	const double CosLat = FMath::Max(FMath::Cos(FMath::DegreesToRadians(LonLat.Y)), MinCosLat);
	const double MarginLonDeg = MarginLatDeg / CosLat;
	const FBox2D Expanded(
		Bounds.Min - FVector2D(MarginLonDeg, MarginLatDeg),
		Bounds.Max + FVector2D(MarginLonDeg, MarginLatDeg)
	);
	for (const double Turn : { -360.0, 0.0, 360.0 })
	{
		if (Expanded.IsInsideOrOn(FVector2D(LonLat.X + Turn, LonLat.Y)))
		{
			return true;
		}
	}
	return false;
}
