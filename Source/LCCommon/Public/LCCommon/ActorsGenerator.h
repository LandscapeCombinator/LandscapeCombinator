// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#pragma once

#include "LCCommon/LCGenerator.h"

#include "Containers/Array.h"
#include "GameFramework/Actor.h"

#include "ActorsGenerator.generated.h"

class UGlobalCoordinates;

struct FLCActorSpawner
{
	TFunction<bool(const UGlobalCoordinates* GlobalCoordinates, AActor*& OutActor)> Spawn;
	TFunction<void()> OnFinished;
};

UCLASS(Abstract, PrioritizeCategories = "Generation")
class LCCOMMON_API AActorsGenerator : public AActor, public ILCGenerator
{
	GENERATED_BODY()

public:
	AActorsGenerator();

	/* Delete previously generated actors before generating new ones. Unused with Position Based Generation, which removes the actors of evicted tiles. */
	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "Generation",
		meta = (DisplayPriority = "-7")
	)
	bool bDeleteOldActors = true;

	/* Maximum number of actors generated at the same time, 1 to generate them one by one */
	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "Generation",
		meta = (DisplayPriority = "-5", ClampMin = "1")
	)
	int32 MaxParallel = 8;

	/* Continue generating actors even when some have errors */
	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "Generation",
		meta = (DisplayPriority = "-5")
	)
	bool bContinueDespiteErrors = false;

	/* The folder in which to create the actors. This setting is unused when generating from a combination or from blueprints. */
	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "Generation",
		meta = (DisplayPriority = "-4")
	)
	FName SpawnedActorsPath;

	/* Whether the generated actors are spatially loaded. */
	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "Generation",
		meta = (DisplayPriority = "0")
	)
	bool bSpatiallyLoaded = false;

	UPROPERTY(
		EditAnywhere, DuplicateTransient, Category = "Generation",
		meta = (EditCondition = "false", EditConditionHides)
	)
	TArray<TSoftObjectPtr<AActor>> SpawnedActors;

	virtual bool OnGenerate(FName SpawnedActorsPathOverride, bool bIsUserInitiated) override;

	virtual TArray<UObject*> GetGeneratedObjects() const override;

	virtual bool Cleanup_Implementation(bool bSkipPrompt) override;

	/* Stop tracking a generated actor, so that this generator no longer deletes it */
	UFUNCTION(BlueprintCallable, Category = "Generation")
	void ReleaseActor(AActor* Actor);

	static bool RunOffGameThreadActorBuild(
		TWeakObjectPtr<AActor> WeakActor,
		TFunction<bool()> Prepare,
		TFunctionRef<bool()> Build,
		TFunction<bool()> Finish,
		TFunction<void()> Abort = nullptr
	);

protected:
	virtual bool BeginGeneration() { return true; }

	virtual void OnCleanup() {}

	void DeleteSpawnedActors(const TSet<AActor*>& Actors);

	virtual TArray<FLCActorSpawner> GetSpawners(bool bIsUserInitiated) PURE_VIRTUAL(AActorsGenerator::GetSpawners, return {};);

	virtual bool BuildsActorsOffGameThread() const { return false; }

	virtual bool PrepareActor(AActor* Actor) { return true; }

	virtual bool BuildActor(AActor* Actor) { return true; }

	virtual bool FinishActor(AActor* Actor, FName SpawnedActorsPathOverride) { return true; }

	virtual void OnActorFinished(AActor* Actor) {}

	virtual void AbortActor(AActor* Actor) {}

private:
	bool SpawnAndPrepareOnGameThread(const FLCActorSpawner& Spawner, const UGlobalCoordinates* GlobalCoordinates, FName SpawnedActorsPathOverride, AActor*& OutActor);
	bool FinishAndNotifyOnGameThread(AActor* Actor, const TFunction<void()>& OnFinished, FName SpawnedActorsPathOverride);
	void FailActor(AActor* Actor);
	static bool GenerateActorOffGameThread(TWeakObjectPtr<AActorsGenerator> WeakThis, FLCActorSpawner Spawner, TWeakObjectPtr<UGlobalCoordinates> WeakCoordinates, FName SpawnedActorsPathOverride, const TSharedRef<std::atomic<bool>, ESPMode::ThreadSafe>& bGeneratorInvalid);
};
