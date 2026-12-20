// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "LandscapeCombinator/LandscapeFoliageStreamer.h"

class FOGRArealIndex;
class OGRCoordinateTransformation;
class UGlobalCoordinates;

struct FLCFoliageCellFrame
{
	FVector Center = FVector::ZeroVector;
	FVector2D CenterLonLat = FVector2D::ZeroVector;
	FVector2D LonLatStepEast = FVector2D::ZeroVector;
	FVector2D LonLatStepNorth = FVector2D::ZeroVector;
	bool bHasLonLat = false;
	bool bIsSphere = false;
	FVector SphereCenter = FVector::ZeroVector;
	double BodyRadiusCm = 0.0;
	FVector East = FVector::ForwardVector;
	FVector North = FVector::RightVector;
	FVector Up = FVector::UpVector;
	double HalfExtentEast = 0.0;
	double HalfExtentNorth = 0.0;

	bool EvalLonLat(double SignedEast, double SignedNorth, double& OutLon, double& OutLat) const;
};

namespace LCFoliageGrid
{
	int64 PositiveMod(int64 Value, int64 Modulus);
	int64 ComputeSphereColsForRow(int64 Row, double DeltaLatDeg);
	int32 MakeLayerCellSeed(const FLCFoliageCellKey& Key, int32 LayerIndex, int32 SeedOffset);
	double ComputeAltitudeCm(const UGlobalCoordinates* Coordinates, const FVector& WorldPos);
	FLCFoliageCellFrame ComputeCellFrame(UGlobalCoordinates* Coordinates, const FLCFoliageCellKey& Key, double CellSizeCm, double ReferenceAltCm, OGRCoordinateTransformation* FlatToWGS84 = nullptr);
	void EnumerateCellsInRadius(UGlobalCoordinates* Coordinates, const FVector& GroundPos, double CellSizeCm, double MaxRadiusCm, TFunctionRef<void(const FLCFoliageCellKey&, const FVector&, const FVector2D&, bool, double)> Visitor);
	float SampleSurfaceNoise(const FLCFoliageCellFrame& Frame, const FVector& WorldPos, double WavelengthCm, const FVector& Offset);
	bool PassesOGRFilters(const FLCFoliageCellFrame& Frame, double SignedEast, double SignedNorth, bool bHasIncludeFilters, const TArray<TSharedPtr<const FOGRArealIndex>>& IncludeIndices, const TArray<TSharedPtr<const FOGRArealIndex>>& ExcludeIndices);
	bool OverlapsLonLatBox(const FVector2D& LonLat, const FBox2D& Bounds, double CellSizeCm = 0.0, double BodyRadiusCm = 637100000.0);
}
