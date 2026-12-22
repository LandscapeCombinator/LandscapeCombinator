// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#include "LCWater/LCWaterShape.h"
#include "LCWater/LogLCWater.h"

#include "Curve/GeneralPolygon2.h"
#include "GeometryScript/PolygonFunctions.h"

using UE::Geometry::FGeneralPolygon2d;
using UE::Geometry::FPolygon2d;

namespace
{
	constexpr double BankLevelPercentile = 0.1;

	FPolygon2d ToPolygon(const TArray<FVector>& Points)
	{
		FPolygon2d Polygon;
		for (const FVector& Point : Points) Polygon.AppendVertex(FVector2d(Point.X, Point.Y));
		return Polygon;
	}
}

bool FLCWaterShape::Build()
{
	Samples.Reset();
	SampleBuckets.Reset();
	OutlinePoints.Reset();
	OutlineHeights.Reset();

	if (bFollowTerrain && SampleRadius > 0 && !HeightSamples.IsEmpty())
	{
		Samples.Reserve(HeightSamples.Num());
		for (const FVector& Point : HeightSamples)
		{
			const int32 Idx = Samples.Add({ FVector2D(Point), GetHeight(Point) });
			const FIntPoint Key(FMath::FloorToInt32(Point.X / SampleRadius), FMath::FloorToInt32(Point.Y / SampleRadius));
			SampleBuckets.FindOrAdd(Key).Add(Idx);
		}
		Level = Samples[0].Height;
	}
	else
	{
		OutlinePoints.Reserve(Outline.Num());
		OutlineHeights.Reserve(Outline.Num());
		for (const FVector& Point : Outline)
		{
			OutlinePoints.Add(FVector2D(Point));
			OutlineHeights.Add(GetHeight(Point));
		}
		for (const int32 i : UnknownPoints)
		{
			if (OutlineHeights.IsValidIndex(i)) OutlineHeights[i] = NAN;
		}

		TArray<double> SortedHeights = OutlineHeights;
		SortedHeights.RemoveAll([](double Height) { return FMath::IsNaN(Height); });
		if (SortedHeights.IsEmpty()) return false;
		SortedHeights.Sort();
		const double BankLevel = SortedHeights[FMath::FloorToInt32(BankLevelPercentile * (SortedHeights.Num() - 1))];
		Level = SurfacePoint && !bFollowTerrain ? GetHeight(*SurfacePoint) : BankLevel;
	}

	return BuildPolygons() && KeepKnownPart();
}

bool FLCWaterShape::KeepKnownPart()
{
	if (UnknownPoints.IsEmpty() || !bFollowTerrain) return true;

	FBox2D Known(ForceInit);
	if (!Samples.IsEmpty())
	{
		for (const FSample& Sample : Samples) Known += Sample.Position;
		Known = Known.ExpandBy(SampleRadius + BankOverlap + TerrainEdgeLength);
	}
	else
	{
		for (int32 i = 0; i < OutlinePoints.Num(); i++)
		{
			if (!FMath::IsNaN(OutlineHeights[i])) Known += OutlinePoints[i];
		}
		if (Known.bIsValid) Known = Known.ExpandBy(BankOverlap + 2 * TerrainEdgeLength);
	}
	if (!Known.bIsValid) return false;

	FGeometryScriptGeneralPolygonList KnownPart;
	KnownPart.Reset();
	KnownPart.Polygons->Add(FGeneralPolygon2d(FPolygon2d::MakeRectangle((Known.Min + Known.Max) / 2, Known.GetSize().X, Known.GetSize().Y)));
	Polygons = UGeometryScriptLibrary_PolygonListFunctions::PolygonsIntersection(Polygons, KnownPart);
	return Polygons.Polygons.IsValid() && !Polygons.Polygons->IsEmpty();
}

bool FLCWaterShape::BuildPolygons()
{
	Polygons = FGeometryScriptGeneralPolygonList();
	Polygons.Reset();

	if (bLine)
	{
		if (Outline.Num() < 2) return false;

		TArray<FVector2D> Path;
		Path.Reserve(Outline.Num());
		for (const FVector& Point : Outline) Path.Add(FVector2D(Point));

		FGeometryScriptOpenPathOffsetOptions OffsetOptions;
		OffsetOptions.JoinType = EGeometryScriptPolyOffsetJoinType::Round;
		OffsetOptions.EndType = EGeometryScriptPathOffsetEndType::Round;
		bool bSuccess = false;
		Polygons = UGeometryScriptLibrary_PolygonListFunctions::CreatePolygonsFromPathOffset(Path, OffsetOptions, LineWidth / 2 + BankOverlap, bSuccess, false);
		return bSuccess && Polygons.Polygons.IsValid() && !Polygons.Polygons->IsEmpty();
	}

	if (Outline.Num() < 3) return false;

	FPolygon2d Outer = ToPolygon(Outline);
	if (Outer.IsClockwise()) Outer.Reverse();
	Polygons.Polygons->Add(FGeneralPolygon2d(MoveTemp(Outer)));
	if (!Holes.IsEmpty())
	{
		FGeometryScriptGeneralPolygonList HolePolygons;
		HolePolygons.Reset();
		for (const TArray<FVector>& Points : Holes)
		{
			if (Points.Num() < 3) continue;
			FPolygon2d Hole = ToPolygon(Points);
			if (Hole.IsClockwise()) Hole.Reverse();
			HolePolygons.Polygons->Add(FGeneralPolygon2d(MoveTemp(Hole)));
		}
		if (!HolePolygons.Polygons->IsEmpty())
		{
			Polygons = UGeometryScriptLibrary_PolygonListFunctions::PolygonsDifference(Polygons, HolePolygons);
			if (!Polygons.Polygons.IsValid() || Polygons.Polygons->IsEmpty()) return false;
		}
	}
	if (BankOverlap <= 0) return true;

	bool bSuccess = false;
	Polygons = UGeometryScriptLibrary_PolygonListFunctions::PolygonsOffset(Polygons, FGeometryScriptPolygonOffsetOptions(), BankOverlap, bSuccess, true);
	return Polygons.Polygons.IsValid() && !Polygons.Polygons->IsEmpty();
}

FBox2D FLCWaterShape::GetBounds() const
{
	FBox2D Bounds(ForceInit);
	if (!Polygons.Polygons.IsValid()) return Bounds;

	for (const FGeneralPolygon2d& Polygon : *Polygons.Polygons)
	{
		const UE::Geometry::FAxisAlignedBox2d Box = Polygon.Bounds();
		Bounds += FVector2D(Box.Min);
		Bounds += FVector2D(Box.Max);
	}
	return Bounds;
}

TOptional<double> FLCWaterShape::GetSurfaceHeight(const FVector2D& Point) const
{
	if (!bFollowTerrain) return SurfacePoint ? Level : Level + TerrainOffset;
	const TOptional<double> Height = !Samples.IsEmpty() ? SampleHeight(Point) : GetOutlineHeight(Point);
	return Height ? *Height + TerrainOffset : TOptional<double>();
}

TOptional<double> FLCWaterShape::SampleHeight(const FVector2D& Point) const
{
	if (Samples.IsEmpty() || SampleRadius <= 0) return {};
	const double Radius2 = FMath::Square(SampleRadius);
	const int32 CX = FMath::FloorToInt32(Point.X / SampleRadius);
	const int32 CY = FMath::FloorToInt32(Point.Y / SampleRadius);
	double SumW = 0, SumH = 0;
	for (int32 DY = -1; DY <= 1; DY++)
	{
		for (int32 DX = -1; DX <= 1; DX++)
		{
			const TArray<int32>* Bucket = SampleBuckets.Find(FIntPoint(CX + DX, CY + DY));
			if (!Bucket) continue;
			for (int32 Idx : *Bucket)
			{
				const FSample& Sample = Samples[Idx];
				const double D2 = FVector2D::DistSquared(Point, Sample.Position);
				if (D2 >= Radius2) continue;
				const double T = 1.0 - FMath::Sqrt(D2) / SampleRadius;
				const double W = T * T;
				SumW += W;
				SumH += W * Sample.Height;
			}
		}
	}
	return SumW > 0 ? SumH / SumW : TOptional<double>();
}

TOptional<double> FLCWaterShape::GetOutlineHeight(const FVector2D& Point) const
{
	const int32 Num = OutlinePoints.Num();
	if (Num == 0) return {};
	if (Num == 1) return FMath::IsNaN(OutlineHeights[0]) ? TOptional<double>() : OutlineHeights[0];

	const int32 NumSegs = bLine ? Num - 1 : Num;
	double BestDist2 = TNumericLimits<double>::Max();
	int32 BestA = INDEX_NONE;
	int32 BestB = INDEX_NONE;
	double BestT = 0;
	for (int32 i = 0; i < NumSegs; i++)
	{
		const int32 Next = (i + 1) % Num;
		const FVector2D& A = OutlinePoints[i];
		const FVector2D& B = OutlinePoints[Next];
		const FVector2D Closest = FMath::ClosestPointOnSegment2D(Point, A, B);
		const double Dist2 = FVector2D::DistSquared(Point, Closest);
		if (Dist2 < BestDist2)
		{
			BestDist2 = Dist2;
			BestA = i;
			BestB = Next;
			const FVector2D AB = B - A;
			const double Len2 = AB.SizeSquared();
			BestT = Len2 > 0 ? FMath::Clamp((Point - A).Dot(AB) / Len2, 0.0, 1.0) : 0.0;
		}
	}
	if (BestA == INDEX_NONE) return {};

	const bool bHasA = !FMath::IsNaN(OutlineHeights[BestA]);
	const bool bHasB = !FMath::IsNaN(OutlineHeights[BestB]);
	if (!bHasA && !bHasB) return {};
	if (!bHasA) return BestT < 0.5 ? TOptional<double>() : OutlineHeights[BestB];
	if (!bHasB) return BestT > 0.5 ? TOptional<double>() : OutlineHeights[BestA];
	return FMath::Lerp(OutlineHeights[BestA], OutlineHeights[BestB], BestT);
}

double FLCWaterShape::GetHeight(const FVector& Point) const
{
	return bSphere ? FVector::Dist(Point, SphereCenter) : Point.Z;
}

FVector FLCWaterShape::AtHeight(const FVector2D& Point, double Height) const
{
	if (!bSphere) return FVector(Point.X, Point.Y, Height);

	const double DX = Point.X - SphereCenter.X;
	const double DY = Point.Y - SphereCenter.Y;
	return FVector(Point.X, Point.Y, SphereCenter.Z + FMath::Sqrt(FMath::Max(0.0, Height * Height - DX * DX - DY * DY)));
}
