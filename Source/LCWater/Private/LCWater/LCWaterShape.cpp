// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#include "LCWater/LCWaterShape.h"
#include "LCWater/LogLCWater.h"

#include "Curve/GeneralPolygon2.h"
#include "GeometryScript/PolygonFunctions.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"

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
	BankPoints.Reset();
	BankHeights.Reset();
	Segments.Reset();
	SegmentTree.Reset();
	MaxTreeExtent = 0;

	TArray<TPair<int32, int32>> RingRanges;
	auto AddBank = [&](const TArray<FVector>& Points)
	{
		const int32 Start = BankPoints.Num();
		for (const FVector& Point : Points)
		{
			BankPoints.Add(FVector2D(Point));
			BankHeights.Add(GetHeight(Point));
		}
		RingRanges.Emplace(Start, Points.Num());
	};
	AddBank(Outline);
	for (const TArray<FVector>& Hole : Holes) AddBank(Hole);
	for (const int32 i : UnknownPoints)
	{
		if (BankHeights.IsValidIndex(i)) BankHeights[i] = NAN;
	}

	TArray<double> SortedHeights = BankHeights;
	SortedHeights.RemoveAll([](double Height) { return FMath::IsNaN(Height); });
	if (SortedHeights.IsEmpty()) return false;
	SortedHeights.Sort();
	const double BankLevel = SortedHeights[FMath::FloorToInt32(BankLevelPercentile * (SortedHeights.Num() - 1))];
	for (double& Bank : BankHeights) Bank -= BankLevel;
	Level = SurfacePoint && !bFollowTerrain ? GetHeight(*SurfacePoint) : BankLevel;

	if (!BuildPolygons() || !KeepKnownPart()) return false;

	if (bFollowTerrain)
	{
		for (int32 RingIdx = 0; RingIdx < RingRanges.Num(); RingIdx++)
		{
			const int32 Start = RingRanges[RingIdx].Key;
			const int32 Count = RingRanges[RingIdx].Value;
			if (Count <= 0) continue;
			if (Count == 1)
			{
				Segments.Add({ BankPoints[Start], BankPoints[Start], BankHeights[Start], BankHeights[Start] });
				continue;
			}
			for (int32 i = 0; i + 1 < Count; i++)
			{
				Segments.Add({ BankPoints[Start + i], BankPoints[Start + i + 1], BankHeights[Start + i], BankHeights[Start + i + 1] });
			}
			if (RingIdx > 0 || !bLine)
			{
				Segments.Add({ BankPoints[Start + Count - 1], BankPoints[Start], BankHeights[Start + Count - 1], BankHeights[Start] });
			}
		}
		BuildSegmentTree();
	}
	return true;
}

void FLCWaterShape::BuildSegmentTree()
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("FLCWaterShape::BuildSegmentTree");
	if (Segments.IsEmpty()) return;

	const FBox2D Bounds = FBox2D(BankPoints).ExpandBy(100.0);
	MaxTreeExtent = Bounds.GetSize().GetMax() * 2.0 + 1000.0;
	SegmentTree = MakeUnique<TQuadTree<int32>>(Bounds, 100.0);
	for (int32 i = 0; i < Segments.Num(); i++)
	{
		const FBankSegment& Seg = Segments[i];
		SegmentTree->Insert(i, FBox2D(FVector2D::Min(Seg.A, Seg.B), FVector2D::Max(Seg.A, Seg.B)).ExpandBy(1.0));
	}
}

bool FLCWaterShape::KeepKnownPart()
{
	if (UnknownPoints.IsEmpty() || !bFollowTerrain) return true;

	FBox2D Known(ForceInit);
	for (int32 i = 0; i < BankPoints.Num(); i++)
	{
		if (!FMath::IsNaN(BankHeights[i])) Known += BankPoints[i];
	}
	if (!Known.bIsValid) return false;
	Known = Known.ExpandBy(BankOverlap + 2 * TerrainEdgeLength);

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
	FGeneralPolygon2d Polygon(MoveTemp(Outer));
	for (const TArray<FVector>& Points : Holes)
	{
		if (Points.Num() < 3) continue;
		FPolygon2d Hole = ToPolygon(Points);
		if (!Hole.IsClockwise()) Hole.Reverse();
		if (!Polygon.AddHole(Hole)) UE_LOG(LogLCWater, Warning, TEXT("Skipping a water hole that is not inside its outline or overlaps another hole"));
	}
	Polygons.Polygons->Add(MoveTemp(Polygon));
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
	const TOptional<double> Bank = GetBankHeight(Point);
	return Bank ? Level + *Bank + TerrainOffset : TOptional<double>();
}

TOptional<double> FLCWaterShape::GetBankHeight(const FVector2D& Point) const
{
	if (!SegmentTree || Segments.IsEmpty()) return 0.0;

	double BestDist2 = TNumericLimits<double>::Max();
	int32 BestSeg = INDEX_NONE;
	double SearchExtent = FMath::Max3(TerrainEdgeLength * 2.0, LineWidth + BankOverlap, 1000.0);
	TArray<int32> Candidates;

	for (;;)
	{
		Candidates.Reset();
		SegmentTree->GetElements(FBox2D(Point - FVector2D(SearchExtent), Point + FVector2D(SearchExtent)), Candidates);
		for (const int32 SegIdx : Candidates)
		{
			const FBankSegment& Seg = Segments[SegIdx];
			const FVector2D Closest = FMath::ClosestPointOnSegment2D(Point, Seg.A, Seg.B);
			const double Dist2 = FVector2D::DistSquared(Point, Closest);
			if (Dist2 < BestDist2)
			{
				BestDist2 = Dist2;
				BestSeg = SegIdx;
			}
		}
		if ((BestSeg != INDEX_NONE && BestDist2 <= FMath::Square(SearchExtent)) || SearchExtent >= MaxTreeExtent) break;
		SearchExtent = FMath::Min(SearchExtent * 2.0, MaxTreeExtent);
	}

	if (BestSeg == INDEX_NONE) return {};

	auto EvalSegmentHeight = [&](const FBankSegment& Seg, double T) -> TOptional<double>
	{
		const bool bHasA = !FMath::IsNaN(Seg.HeightA);
		const bool bHasB = !FMath::IsNaN(Seg.HeightB);
		if (!bHasA && !bHasB) return {};
		if (!bHasA) return T < 0.5 ? TOptional<double>() : Seg.HeightB;
		if (!bHasB) return T > 0.5 ? TOptional<double>() : Seg.HeightA;
		return FMath::Lerp(Seg.HeightA, Seg.HeightB, T);
	};

	auto ProjectT = [&](const FBankSegment& Seg) -> double
	{
		const FVector2D AB = Seg.B - Seg.A;
		const double Len2 = AB.SizeSquared();
		return Len2 > 0 ? FMath::Clamp((Point - Seg.A).Dot(AB) / Len2, 0.0, 1.0) : 0.0;
	};

	const FBankSegment& NearestSeg = Segments[BestSeg];
	const TOptional<double> NearestHeight = EvalSegmentHeight(NearestSeg, ProjectT(NearestSeg));
	if (!NearestHeight) return {};
	if (bLine) return NearestHeight;

	double Height = *NearestHeight;
	const double NearestDistance = FMath::Sqrt(BestDist2);
	const double Radius = NearestDistance + (BankSmoothing > 0 ? BankSmoothing : NearestDistance);
	const double Radius2 = FMath::Square(Radius);
	Candidates.Reset();
	SegmentTree->GetElements(FBox2D(Point - FVector2D(Radius), Point + FVector2D(Radius)), Candidates);
	for (const int32 SegIdx : Candidates)
	{
		const FBankSegment& Seg = Segments[SegIdx];
		if (!FMath::IsNaN(Seg.HeightA) && FVector2D::DistSquared(Point, Seg.A) <= Radius2) Height = FMath::Min(Height, Seg.HeightA);
		if (!FMath::IsNaN(Seg.HeightB) && FVector2D::DistSquared(Point, Seg.B) <= Radius2) Height = FMath::Min(Height, Seg.HeightB);
		if (!FMath::IsNaN(Seg.HeightA) && !FMath::IsNaN(Seg.HeightB))
		{
			const FVector2D Closest = FMath::ClosestPointOnSegment2D(Point, Seg.A, Seg.B);
			if (FVector2D::DistSquared(Point, Closest) <= Radius2)
			{
				Height = FMath::Min(Height, FMath::Lerp(Seg.HeightA, Seg.HeightB, ProjectT(Seg)));
			}
		}
	}
	return Height;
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
