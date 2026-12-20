// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#pragma once

#include "LCWater/LCWaterBody.h"

#include "GameFramework/Actor.h"

#include "LCSea.generated.h"

class UGlobalCoordinates;

/* Sea surface at a fixed altitude on flat and sphere worlds: one sheet, up to the horizon, that follows the viewer.
 * The sheet is only visual: use FindSurface to know where the sea is. */
UCLASS(PrioritizeCategories = "Sea")
class LCWATER_API ALCSea : public AActor
{
	GENERATED_BODY()

public:
	ALCSea();

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Sea")
	TSoftObjectPtr<UMaterialInterface> Material = FLCWaterSettings().Material;

	/* Altitude of the sea surface, in cm */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Sea")
	double SeaLevel = 0;

	/* The sheet is hidden while there is no terrain with this actor tag under the viewer. None: always visible. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Sea")
	FName GroundTag;

	/* Altitude above which the sheet is hidden, 0: always visible */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Sea", meta = (ClampMin = "0"))
	double MaxAltitudeKm = 30;

	/* Distance from the viewer to the edge of the sheet */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Sea", meta = (ClampMin = "1"))
	double RadiusKm = 600;

	/* The point of the sea surface above or below the location. The sea also lies under the land. */
	static TOptional<FVector> FindSurface(const UWorld& World, const FVector& Location);

	virtual void Tick(float DeltaSeconds) override;
	virtual bool ShouldTickIfViewportsOnly() const override { return true; }
	virtual void PostRegisterAllComponents() override;

#if WITH_EDITOR
	virtual void PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent) override;
#endif

private:
	UPROPERTY(Transient)
	TObjectPtr<UDynamicMeshComponent> Sheet;

	double SheetBodyRadius = -1;
	double NextVisibilityCheckTime = -1.0;
	FVector LastVisibilityCheckLocation = FVector::ZeroVector;
	bool bHasCachedVisibility = false;
	bool bCachedGroundVisible = false;

	FVector GetSurface(const UGlobalCoordinates* GlobalCoordinates, const FVector& Location) const;
	bool IsVisibleFrom(const FVector& Viewer, const FVector& Surface, const FVector& Up);
	void BuildSheet(double BodyRadius);
};
