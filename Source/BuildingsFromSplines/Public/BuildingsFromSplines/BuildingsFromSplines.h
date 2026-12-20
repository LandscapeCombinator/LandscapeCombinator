// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#pragma once

#include "BuildingsFromSplines/LogBuildingsFromSplines.h"
#include "BuildingsFromSplines/Building.h"
#include "LCCommon/ActorsFromSplines.h"

#include <atomic>

#include "BuildingsFromSplines.generated.h"

class UOSMUserData;

USTRUCT(BlueprintType)
struct BUILDINGSFROMSPLINES_API FWeightedBuildingConfiguration
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "WeightedConfig")
	TObjectPtr<UBuildingConfiguration> BuildingConfiguration;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "WeightedConfig")
	double Weight = 1;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "WeightedConfig")
	int32 Priority = 0;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "WeightedConfig",
		meta = (ToolTip = "If not empty, only use this configuration for buildings whose Tag has one of these values. Configurations without values are used for the other buildings. If no configuration fits a building, any of them can be used.")
	)
	TArray<FString> TagValues;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "WeightedConfig",
		meta = (ToolTip = "The OSM tag compared with TagValues")
	)
	FString Tag = "building";

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "WeightedConfig",
		meta = (ClampMin = "0", ToolTip = "Minimum area of the footprint in square meters")
	)
	double MinArea = 0;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "WeightedConfig",
		meta = (ClampMin = "0", ToolTip = "Maximum area of the footprint in square meters (0 for no maximum)")
	)
	double MaxArea = 0;

	bool MatchesTag(const UOSMUserData* OSMUserData) const;
	bool MatchesArea(double Area) const;

	static TObjectPtr<UBuildingConfiguration> GetRandomBuildingConfiguration(const TArray<FWeightedBuildingConfiguration>& BuildingConfigurations, const UOSMUserData* OSMUserData, double Area);
};


UCLASS(PrioritizeCategories = ("Buildings", "Generation"))
class BUILDINGSFROMSPLINES_API ABuildingsFromSplines : public AActorsFromSplines
{
	GENERATED_BODY()

public:
	ABuildingsFromSplines();

	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Buildings",
		meta = (DisplayPriority = "2")
	)
	TArray<FWeightedBuildingConfiguration> BuildingConfigurations;

	UFUNCTION(BlueprintCallable, Category = "Buildings",
		meta = (DisplayPriority = "100")
	)
	bool GenerateBuildings(FName SpawnedActorsPathOverride, bool bIsUserInitiated);

	UFUNCTION(BlueprintCallable, CallInEditor, Category = "Buildings",
		meta = (DisplayName = "Generate Buildings", DisplayPriority = "101")
	)
	void GenerateBuildingsEditor() { GenerateFromGameThread(FName(), true); }

	virtual bool OnGenerate(FName SpawnedActorsPathOverride, bool bIsUserInitiated) override;

	static bool IsAnyGenerating() { return NumGenerating > 0; }

	UFUNCTION(BlueprintCallable, CallInEditor, Category = "Buildings",
		meta = (DisplayPriority = "4", DisplayName = "Clear Buildings")
	)
	void ClearBuildings();

protected:
	virtual bool BeginGeneration() override;
	virtual bool SpawnActorForSpline(USplineComponent* SplineComponent, const UGlobalCoordinates* GlobalCoordinates, AActor*& OutActor) override;
	virtual bool BuildsActorsOffGameThread() const override { return true; }
	virtual bool PrepareActor(AActor* Actor) override;
	virtual bool BuildActor(AActor* Actor) override;
	virtual bool FinishActor(AActor* Actor, FName SpawnedActorsPathOverride) override;
	virtual void AbortActor(AActor* Actor) override;

private:
	static std::atomic<int32> NumGenerating;
};
