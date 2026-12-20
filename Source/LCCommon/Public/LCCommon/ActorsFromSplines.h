// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#pragma once

#include "LCCommon/ActorsGenerator.h"
#include "UObject/ObjectKey.h"

#include "ActorsFromSplines.generated.h"

class USplineComponent;

UCLASS(Abstract)
class LCCOMMON_API AActorsFromSplines : public AActorsGenerator
{
	GENERATED_BODY()

public:
	/* Skip splines for which an actor was already generated in previous runs */
	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "Generation",
		meta = (DisplayPriority = "-6")
	)
	bool bSkipExistingActors = true;

	/* The tag of the actors containing spline components to search for. If None, all actors will be used. */
	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "Generation",
		meta = (DisplayPriority = "-3")
	)
	FName SplinesTag;

	/* The tag of the Spline Components to use. If None, all spline components will be used. */
	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "Generation",
		meta = (DisplayPriority = "-2")
	)
	FName SplineComponentsTag;

	virtual void OnObjectsEvicted(const ILCGenerator* Source, const TSet<UObject*>& Objects) override;

#if WITH_EDITOR
	virtual AActor* Duplicate(FName FromName, FName ToName) override;
#endif

protected:
	virtual TArray<FLCActorSpawner> GetSpawners(bool bIsUserInitiated) override;

	virtual void OnCleanup() override;

	virtual void OnSplinesFound(const TSet<TObjectPtr<USplineComponent>>& SplineComponents) {}

	virtual TArray<FLCActorSpawner> GetSpawnersForSpline(USplineComponent* SplineComponent, const UGlobalCoordinates* GlobalCoordinates);

	virtual bool SpawnActorForSpline(USplineComponent* SplineComponent, const UGlobalCoordinates* GlobalCoordinates, AActor*& OutActor);

	static void CopySplinePoints(const USplineComponent* From, USplineComponent* To);

	bool IsSplineProcessed(const USplineComponent* SplineComponent) const;

private:
	TSet<TObjectKey<USplineComponent>> ProcessedSplines;
	TMap<TObjectKey<USplineComponent>, TArray<TWeakObjectPtr<AActor>>> ActorsBySpline;
};
