// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#pragma once

#include "GenericQuadTree.h"
#include "GeometryScript/GeometryScriptTypes.h"
#include "Templates/UniquePtr.h"

struct FLCWaterShape
{
	FTransform Transform;
	TArray<FVector> Outline;
	TArray<TArray<FVector>> Holes;
	bool bLine = false;
	double LineWidth = 0;
	bool bFollowTerrain = false;
	double TerrainOffset = 0;
	double TerrainEdgeLength = 0;
	double BankSmoothing = 0;
	double BankOverlap = 0;
	TSet<int32> UnknownPoints;
	bool bSphere = false;
	FVector SphereCenter = FVector::ZeroVector;

	TOptional<FVector> SurfacePoint;

	bool Build();

	const FGeometryScriptGeneralPolygonList& GetPolygons() const { return Polygons; }

	FBox2D GetBounds() const;

	double GetLevel() const { return Level; }

	/* Unset around the points whose height is unknown */
	TOptional<double> GetSurfaceHeight(const FVector2D& Point) const;

	FVector AtHeight(const FVector2D& Point, double Height) const;

private:
	struct FBankSegment
	{
		FVector2D A = FVector2D::ZeroVector;
		FVector2D B = FVector2D::ZeroVector;
		double HeightA = 0;
		double HeightB = 0;
	};

	FGeometryScriptGeneralPolygonList Polygons;
	TArray<FVector2D> BankPoints;
	TArray<double> BankHeights;
	TArray<FBankSegment> Segments;
	TUniquePtr<TQuadTree<int32>> SegmentTree;
	double MaxTreeExtent = 0;
	double Level = 0;

	bool BuildPolygons();
	bool KeepKnownPart();
	void BuildSegmentTree();
	TOptional<double> GetBankHeight(const FVector2D& Point) const;
	double GetHeight(const FVector& Point) const;
};
