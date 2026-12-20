// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#pragma once

#include "Components/ActorComponent.h"
#include "Containers/Ticker.h"
#include "LCContinuousGeneration.generated.h"

UCLASS(BlueprintType, meta=(BlueprintSpawnableComponent))
class LCCOMMON_API ULCContinuousGeneration : public UActorComponent
{
	GENERATED_BODY()

public:
	UPROPERTY(AdvancedDisplay, EditAnywhere, Category = "ContinuousGeneration", meta=(DisplayPriority=100))
	double PauseBetweenGenerationsSeconds = 0.1;

	UPROPERTY(AdvancedDisplay, EditAnywhere, Category = "ContinuousGeneration", meta=(DisplayPriority=101))
	bool bStartContinuousGenerationOnBeginPlay = false;

	// delay to let the world start, start continuous generation after n seconds
	UPROPERTY(AdvancedDisplay, EditAnywhere, Category = "ContinuousGeneration", meta=(DisplayPriority=102))
	double StartupDelay = 2;

	UPROPERTY(AdvancedDisplay, EditAnywhere, Category = "ContinuousGeneration", meta=(DisplayPriority=103))
	bool bRunWhenPaused = false;

	UFUNCTION(CallInEditor, BlueprintCallable, Category = "ContinuousGeneration")
	void StartContinuousGeneration();

	UFUNCTION(CallInEditor, BlueprintCallable, Category = "ContinuousGeneration")
	void StopContinuousGeneration();

	void SetRunWhenPaused(bool bInRunWhenPaused);

protected:
	virtual void BeginPlay() override;
	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;
	virtual void BeginDestroy() override;

	void GenerateAndRearm();
	void Rearm();
	void Schedule(double DelaySeconds);
	bool ClearSchedules();

	bool bRunning = false;
	FTimerHandle ContinuousGenerationTimer;
	FTSTicker::FDelegateHandle TickerHandle;
};
