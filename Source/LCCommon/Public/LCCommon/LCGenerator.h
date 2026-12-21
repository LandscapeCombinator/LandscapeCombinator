// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "UObject/Interface.h"
#include "Delegates/Delegate.h"
#include "Kismet/BlueprintAsyncActionBase.h"
#include "Async/Async.h"
#include <atomic>
#include "ConcurrencyHelpers/Concurrency.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"

#if WITH_EDITOR
#include "Subsystems/EditorActorSubsystem.h"
#include "Editor/EditorEngine.h"
#include "Editor.h"
#endif

#include "LCCommon/LogLCCommon.h"
#include "LCPositionBasedGeneration.h"

#include "LCGenerator.generated.h"

struct FLCGenerationPosition;

UENUM(BlueprintType, meta = (ScriptName = "LCGeneratorStatus"))
enum class EGeneratorStatus : uint8
{
	Idle,
	Generating,
	Error,
	Success
};

using FLCGenerationJob = TFunction<bool(TArray<TSoftObjectPtr<UObject>>& OutObjects)>;

UINTERFACE(Blueprintable)
class LCCOMMON_API ULCGenerator : public UInterface
{
	GENERATED_BODY()

};

class LCCOMMON_API ILCGenerator
{	
	GENERATED_BODY()

public:
	
	virtual TArray<UObject*> GetGeneratedObjects() const = 0;

	virtual bool IsTileOutsideCoverage() { return false; }

	bool bGeodeticTiles = false;

	virtual bool ConfigureForTiles(int Zoom, int MinX, int MaxX, int MinY, int MaxY) {
		return false;
	}

	virtual bool OnGenerate(FName SpawnedActorsPathOverride, bool bIsUserInitiated) { return true; }

	virtual FLCGenerationJob PrepareGeneration(FName SpawnedActorsPathOverride, bool bIsUserInitiated);

	virtual bool SupportsConcurrentGeneration() { return false; }

	/* Called under position-based generation when every wanted tile is already generated, to apply them to new targets */
	virtual bool RefreshGeneratedTiles_GameThread(bool bIsUserInitiated) { return true; }

	/* Called on every generator before the objects of evicted tiles are destroyed, to delete what was made from them */
	virtual void OnObjectsEvicted(const ILCGenerator* Source, const TSet<UObject*>& Objects) {}

	bool Generate(FName SpawnedActorsPath, bool bIsUserInitiated, bool bNearestOnly = false);

	virtual bool NeedsGeneration();

	virtual void GenerateInBackground();

	virtual void GetUnreadyAreas(TArray<FVector4d>& OutAreas, const TArray<FLCGenerationPosition>* ExtraPositions = nullptr);

	virtual uint32 GetGenerationCount() const { return GenerationCount; }

	static void BumpGlobalGenerationVersion() { GlobalGenerationVersion.fetch_add(1, std::memory_order_relaxed); }

	TArray<TWeakObjectPtr<AActor>> Dependencies;

	void GenerateFromGameThread(FName SpawnedActorsPath, bool bIsUserInitiated, TFunction<void(bool)> OnComplete = nullptr, bool bNearestOnly = false)
	{
		TWeakObjectPtr<AActor> WeakThis(Cast<AActor>(this));
		Concurrency::RunAsync([WeakThis, SpawnedActorsPath, bIsUserInitiated, OnComplete, bNearestOnly]() {
			FScopedAllocatorCaches AllocatorCaches;
			ILCGenerator* Generator = Cast<ILCGenerator>(WeakThis.Get());
			if (!Generator)
			{
				if (OnComplete) OnComplete(false);
				return;
			}
			bool bSuccess = Generator->Generate(SpawnedActorsPath, bIsUserInitiated, bNearestOnly);
			if (OnComplete) OnComplete(bSuccess);
		});
	}

	UFUNCTION(BlueprintNativeEvent, BlueprintCallable, CallInEditor, Category = "LCGenerator")
	// return false if the user doesn't want to cleanup
	bool Cleanup(bool bSkipPrompt);

	void CancelGeneration() { Concurrency::SetCancelRequested(true); }

	bool DeleteGeneratedObjects(bool bSkipPrompt);
	bool DeleteGeneratedObjects_GameThread(bool bSkipPrompt);
	static void DestroyObjects(const TArray<UObject*>& Objects);

#if WITH_EDITOR

	void ChangeRootPath(FName FromRootPath, FName ToRootPath);

	virtual AActor* Duplicate(FName FromName, FName ToName)
	{
		return GEditor->GetEditorSubsystem<UEditorActorSubsystem>()->DuplicateActor(Cast<AActor>(this));
	}
#endif

	EGeneratorStatus GetGeneratorStatus() const { return CurrentStatus; }
	void SetGeneratorStatus(EGeneratorStatus NewStatus) { CurrentStatus = NewStatus; }
	void ResetGeneratorStatus() { CurrentStatus = EGeneratorStatus::Idle; LastDependenciesGenerationCount = 0; LastRefreshGlobalVersion = 0; }
	static uint64 GetGlobalGenerationVersion() { return GlobalGenerationVersion.load(std::memory_order_relaxed); }

protected:
	static std::atomic<uint64> GlobalGenerationVersion;
	std::atomic<EGeneratorStatus> CurrentStatus = EGeneratorStatus::Idle;
	std::atomic<uint32> GenerationCount = 0;
	std::atomic<uint32> LastDependenciesGenerationCount = 0;
	std::atomic<uint64> LastRefreshGlobalVersion{ 0 };
	uint32 GetDependenciesGenerationCount() const;
	bool HasStaleOutput() const;
	EGeneratorStatus FailedStatus() const { return Concurrency::IsCancelRequested() ? EGeneratorStatus::Idle : EGeneratorStatus::Error; }
	void ResetCancelIfIdle() const { if (CurrentStatus != EGeneratorStatus::Generating) Concurrency::SetCancelRequested(false); }
	TWeakObjectPtr<AActor> Self;

	void GenerationFinished(bool bSuccess)
	{
		TWeakObjectPtr<AActor> WeakSelf = Self;
		Concurrency::RunOnGameThread([this, WeakSelf, bSuccess]() {
			if (WeakSelf.IsValid())
			{
				if (bSuccess)
				{
					UE_LOG(LogLCCommon, Log, TEXT("Generation for %s finished successfully"), *WeakSelf->GetActorNameOrLabel())
				}
				else
				{
					UE_LOG(LogLCCommon, Error, TEXT("Generation for %s failed"), *WeakSelf->GetActorNameOrLabel())
				}
			}
			else
			{
				UE_LOG(LogLCCommon, Error, TEXT("ILCGenerator::GenerationFinished, calling actor became invalid (success: %d)"), bSuccess);
			}
		});
	}

	ULCPositionBasedGeneration* GetPositionBasedGeneration() const;

private:
	TFunction<bool()> PrepareTiles(TWeakObjectPtr<ULCPositionBasedGeneration> WeakPBG, const TArray<FTile>& Tiles, FName SpawnedActorsPath, bool bIsUserInitiated);
};
