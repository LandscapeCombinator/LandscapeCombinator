// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#pragma once

#include "LCCommon/ActorsFromSplines.h"
#include "LCWater/LCWaterBody.h"
#include "LCWater/LCWaterLineWidths.h"

#include "LCWaterFromSplines.generated.h"

class UOSMUserData;

UCLASS(PrioritizeCategories = "Water")
class LCWATER_API ALCWaterFromSplines : public AActorsFromSplines
{
	GENERATED_BODY()

public:
	ALCWaterFromSplines();

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Water")
	FLCWaterSettings Settings;

	/* Areas that have one of these OSM keys become water only if they match one of these `key=value` tags, so that islands and untagged outlines are skipped. Lines that have a `waterway` key need a value. Splines without these keys are kept. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Water")
	TArray<FString> AreaTags = { TEXT("natural=water"), TEXT("waterway=riverbank") };

	/* Areas whose OSM `water` or `waterway` tag has one of these values take the height of their banks, the others get a level surface */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Water")
	TArray<FString> TerrainFollowingValues = { TEXT("river"), TEXT("riverbank"), TEXT("canal"), TEXT("stream"), TEXT("ditch"), TEXT("drain"), TEXT("rapids") };

	/* Width of the open splines */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Water")
	FLCWaterLineWidths LineWidths;

	UFUNCTION(BlueprintCallable, CallInEditor, Category = "Water", meta = (DisplayName = "Generate Water"))
	void GenerateWater() { GenerateFromGameThread(FName(), true); }

	UFUNCTION(BlueprintCallable, CallInEditor, Category = "Water", meta = (DisplayName = "Clear Water"))
	void ClearWater() { Execute_Cleanup(this, false); }

protected:
	virtual void OnSplinesFound(const TSet<TObjectPtr<USplineComponent>>& SplineComponents) override;
	virtual bool SpawnActorForSpline(USplineComponent* SplineComponent, const UGlobalCoordinates* GlobalCoordinates, AActor*& OutActor) override;
	virtual bool BuildsActorsOffGameThread() const override { return true; }
	virtual bool PrepareActor(AActor* Actor) override;
	virtual bool BuildActor(AActor* Actor) override;
	virtual bool FinishActor(AActor* Actor, FName SpawnedActorsPathOverride) override;
	virtual void AbortActor(AActor* Actor) override;
	virtual void OnCleanup() override;

private:
	bool IsWater(const UOSMUserData* OSMUserData, bool bLine) const;
	bool FollowsTerrain(const UOSMUserData* OSMUserData) const;

	TMultiMap<FString, TWeakObjectPtr<USplineComponent>> InnerRings;
};
