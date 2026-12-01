// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#pragma once

#include "BuildingsFromSplines/LogBuildingsFromSplines.h"
#include "BuildingsFromSplines/Building.h"
#include "LCCommon/LCGenerator.h"
#include "ConcurrencyHelpers/LCReporter.h"

#include "Components/SplineComponent.h" 
#include <atomic>

#include "BuildingsFromSplines.generated.h"

#define LOCTEXT_NAMESPACE "FBuildingsFromSplinesModule"

class UGlobalCoordinates;
class UOSMUserData;

USTRUCT(BlueprintType)
struct FWeightedBuildingConfiguration
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "WeightedConfig")
	TObjectPtr<UBuildingConfiguration> BuildingConfiguration;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "WeightedConfig")
	double Weight = 1;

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


UCLASS(PrioritizeCategories = "Buildings")
class BUILDINGSFROMSPLINES_API ABuildingsFromSplines : public AActor, public ILCGenerator
{
	GENERATED_BODY()

public:
	ABuildingsFromSplines();

	/* Delete previous buildings before generating new ones */
	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "Buildings",
		meta = (DisplayPriority = "-7")
	)
	bool bDeleteOldBuildingsWhenCreatingBuildings = true;

	/* Check this to skip splines for which there already exist a building from previous runs */
	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "Buildings",
		meta = (DisplayPriority = "-6")
	)
	bool bSkipExistingBuildings = true;

	/* Maximum number of buildings generated at the same time, 1 to generate them one by one */
	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "Buildings",
		meta = (DisplayPriority = "-5", ClampMin = "1")
	)
	int32 MaxParallelBuildings = 8;

	/* Continue generating buildings even when some have errors */
	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "Buildings",
		meta = (DisplayPriority = "-5")
	)
	bool bContinueDespiteErrors = false;

	/* The folder in which to create the buildings.  This setting is unused when generating from a combination or from blueprints. */
	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "Buildings",
		meta = (DisplayPriority = "-4")
	)
	FName SpawnedActorsPath = TEXT("BuildingsFromSplines");

	/* The tag of the actors containing spline components to search for. If None, all actors will be used. */
	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "Buildings",
		meta = (DisplayPriority = "-3")
	)
	FName SplinesTag;
	
	/* The tag of the Spline Components to use to generate buildings. If None, all spline components will be used. */
	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "Buildings",
		meta = (DisplayPriority = "-2")
	)
	FName SplineComponentsTag;
	
	/* Whether the generated buildings are spatially loaded. */
	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "Buildings",
		meta = (DisplayPriority = "0")
	)
	bool bBuildingsSpatiallyLoaded = false;
	
	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Buildings",
		meta = (DisplayPriority = "2")
	)
	TArray<FWeightedBuildingConfiguration> BuildingConfigurations;

	UPROPERTY(
		EditAnywhere, DuplicateTransient, Category = "Buildings",
		meta = (EditCondition = "false", EditConditionHides)
	)
	TArray<TSoftObjectPtr<ABuilding>> Buildings;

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

	virtual TArray<UObject*> GetGeneratedObjects() const {
		TArray<UObject*> GeneratedObjects;
		for (const TSoftObjectPtr<ABuilding>& Building : Buildings)
		{
			if (Building.IsValid())
			{
				GeneratedObjects.Add(Building.Get());
			}
		}
		return GeneratedObjects;
	}

	virtual bool Cleanup_Implementation(bool bSkipPrompt) override;

	UFUNCTION(BlueprintCallable, CallInEditor, Category = "Buildings",
		meta = (DisplayPriority = "4", DisplayName = "Clear Buildings")
	)
	void ClearBuildings();

#if WITH_EDITOR
	virtual AActor* Duplicate(FName FromName, FName ToName) override;
#endif

protected:

	static bool GenerateBuilding(TWeakObjectPtr<ABuildingsFromSplines> WeakThis, TWeakObjectPtr<USplineComponent> WeakSpline, TWeakObjectPtr<UGlobalCoordinates> WeakCoordinates, FName SpawnedActorsPathOverride);
	bool SpawnBuilding(USplineComponent* SplineComponent, const UGlobalCoordinates* GlobalCoordinates, FName SpawnedActorsPathOverride, TWeakObjectPtr<ABuilding>& OutBuilding);
	TSet<USplineComponent*> ProcessedSplines;
	static std::atomic<int32> NumGenerating;
};

#undef LOCTEXT_NAMESPACE