// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#pragma once

#include "GeometryScript/GeometryScriptTypes.h"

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
	double BankOverlap = 0;
	TSet<int32> UnknownPoints;
	TArray<FVector> HeightSamples;
	double SampleRadius = 0;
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
	struct FSample
	{
		FVector2D Position = FVector2D::ZeroVector;
		double Height = 0;
	};

	FGeometryScriptGeneralPolygonList Polygons;
	TArray<FSample> Samples;
	TMap<FIntPoint, TArray<int32>> SampleBuckets;
	TArray<FVector2D> OutlinePoints;
	TArray<double> OutlineHeights;
	double Level = 0;

	bool BuildPolygons();
	bool KeepKnownPart();
	TOptional<double> SampleHeight(const FVector2D& Point) const;
	TOptional<double> GetOutlineHeight(const FVector2D& Point) const;
	double GetHeight(const FVector& Point) const;
};
