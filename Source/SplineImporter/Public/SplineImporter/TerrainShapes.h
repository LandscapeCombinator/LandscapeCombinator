// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#pragma once

#include "SplineImporter/GDALImporter.h"
#include "LCCommon/LCTerrainShape.h"

#include "TerrainShapes.generated.h"

UCLASS()
class SPLINEIMPORTER_API ATerrainShapes : public AGDALImporter, public ILCTerrainShapeSource
{
	GENERATED_BODY()

public:
	/* Import areas (lakes, lots) instead of lines (roads, rivers) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TerrainShapes", meta = (DisplayPriority = "1"))
	bool bAreas = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TerrainShapes", meta = (DisplayPriority = "2", EditCondition = "bAreas"))
	bool bInsideOnly = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TerrainShapes", meta = (DisplayPriority = "2", EditCondition = "!bAreas"))
	bool bEndpointsOnly = false;

	/* Flatten the terrain to the shapes, or only lower or raise it */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TerrainShapes", meta = (DisplayPriority = "2"))
	ELCTerrainShapeBlend Blend = ELCTerrainShapeBlend::Flatten;

	/* Width in meters of the lines that have no width tag or a narrower one. Areas are extended by half of it on each side. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TerrainShapes", meta = (ClampMin = "0", DisplayPriority = "3"))
	double Width = 8;

	/* Distance in meters over which the shapes blend into the terrain */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TerrainShapes", meta = (ClampMin = "0", DisplayPriority = "4"))
	double Falloff = 15;

	/* Distance in meters over which the terrain heights are smoothed along the lines, or along the edges of the areas (rivers). 0 gives each area a single level (lakes). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TerrainShapes", meta = (ClampMin = "0", DisplayPriority = "5"))
	double Smoothing = 50;

	/* Meters added to the target height, negative to dig */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TerrainShapes", meta = (DisplayPriority = "6"))
	double Offset = 0;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TerrainShapes", meta = (DisplayPriority = "7"))
	bool bLearnHeights = true;

	virtual void GetTerrainShapes(const FBox2D& BoundsWGS84, TArray<FLCTerrainShape>& OutShapes) override;
	virtual void LearnHeights(const FLCTerrainShape& Shape) override;
	virtual const TArray<FLCTerrainShape>& GetAllTerrainShapes() const override { return Shapes; }
	virtual bool OnGenerate(FName SpawnedActorsPathOverride, bool bIsUserInitiated) override;
	virtual bool Cleanup_Implementation(bool bSkipPrompt) override;

protected:
	virtual bool ImportsAreas() const override { return bAreas; }

#if WITH_EDITOR
	virtual void PostEditChangeProperty(FPropertyChangedEvent& Event) override;
#endif

private:
	UPROPERTY(DuplicateTransient)
	TArray<FLCTerrainShape> Shapes;

	UPROPERTY(DuplicateTransient)
	int32 NextRevision = 1;

	uint64 CleanupEpoch = 0;

	FLCTerrainRing MakeRing(const TArray<OGRPoint>& Points) const;
	FLCTerrainRing MakePadRing(const OGRPoint& Center, double RadiusMeters) const;
};
