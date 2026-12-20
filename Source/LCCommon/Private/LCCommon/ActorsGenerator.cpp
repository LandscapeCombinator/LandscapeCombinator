// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#include "LCCommon/ActorsGenerator.h"
#include "LCCommon/LCBlueprintLibrary.h"
#include "Coordinates/LevelCoordinates.h"
#include "ConcurrencyHelpers/Concurrency.h"

#include "Async/Async.h"
#include "Engine/World.h"
#include "UObject/StrongObjectPtr.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(ActorsGenerator)

namespace
{
	using FPinnedObjects = TArray<TStrongObjectPtr<UObject>, TInlineAllocator<2>>;

	TSharedRef<FPinnedObjects, ESPMode::ThreadSafe> MakePinnedObjects()
	{
		return MakeShareable(new FPinnedObjects(), [](FPinnedObjects* Ptr)
		{
			if (IsInGameThread() || Ptr->IsEmpty()) delete Ptr;
			else if (!IsEngineExitRequested()) AsyncTask(ENamedThreads::GameThread, [Ptr]() { delete Ptr; });
		});
	}

	bool FinishPinnedBuild(
		const TSharedRef<FPinnedObjects, ESPMode::ThreadSafe>& Pinned,
		bool bBuilt,
		TFunction<bool()> Finish,
		TFunction<void()> Abort)
	{
		TSharedRef<std::atomic<bool>, ESPMode::ThreadSafe> bHandled = MakeShared<std::atomic<bool>, ESPMode::ThreadSafe>(false);

		const bool bOk = Concurrency::RunOnGameThreadThrottledAndWait([Pinned, bBuilt, Finish = MoveTemp(Finish), Abort, bHandled]()
		{
			bHandled->store(true, std::memory_order_relaxed);
			const bool bFinished = bBuilt && Finish();
			if (!bFinished && Abort) Abort();
			Pinned->Empty();
			return bFinished;
		});

		if (!bOk && !bHandled->load(std::memory_order_relaxed) && !IsEngineExitRequested())
		{
			AsyncTask(ENamedThreads::GameThread, [Pinned, Abort = MoveTemp(Abort)]()
			{
				if (!IsEngineExitRequested() && Abort) Abort();
				Pinned->Empty();
			});
		}
		return bOk;
	}
}

AActorsGenerator::AActorsGenerator()
{
	PrimaryActorTick.bCanEverTick = false;
}

TArray<UObject*> AActorsGenerator::GetGeneratedObjects() const
{
	TArray<UObject*> GeneratedObjects;
	for (const TSoftObjectPtr<AActor>& SpawnedActor : SpawnedActors)
	{
		if (SpawnedActor.IsValid()) GeneratedObjects.Add(SpawnedActor.Get());
	}
	return GeneratedObjects;
}

bool AActorsGenerator::Cleanup_Implementation(bool bSkipPrompt)
{
	ResetCancelIfIdle();
	TWeakObjectPtr<AActorsGenerator> WeakThis(this);
	return Concurrency::RunOnGameThreadAndWait([WeakThis, bSkipPrompt]()
	{
		AActorsGenerator* This = WeakThis.Get();
		if (!IsValid(This)) return false;
		This->Modify();
		if (!This->DeleteGeneratedObjects_GameThread(bSkipPrompt)) return false;
		This->SpawnedActors.Empty();
		This->OnCleanup();
		return true;
	});
}

void AActorsGenerator::ReleaseActor(AActor* Actor)
{
	SpawnedActors.Remove(Actor);
}

void AActorsGenerator::DeleteSpawnedActors(const TSet<AActor*>& Actors)
{
	SpawnedActors.RemoveAll([&Actors](const TSoftObjectPtr<AActor>& SpawnedActor)
	{
		AActor* Actor = SpawnedActor.Get();
		if (!Actor || !Actors.Contains(Actor)) return false;

		Concurrency::RunOnGameThreadThrottled([WeakActor = TWeakObjectPtr<AActor>(Actor)]()
		{
			if (WeakActor.IsValid()) WeakActor->Destroy();
		});
		return true;
	});
}

bool AActorsGenerator::RunOffGameThreadActorBuild(
	TWeakObjectPtr<AActor> WeakActor,
	TFunction<bool()> Prepare,
	TFunctionRef<bool()> Build,
	TFunction<bool()> Finish,
	TFunction<void()> Abort)
{
	TSharedRef<FPinnedObjects, ESPMode::ThreadSafe> Pinned = MakePinnedObjects();

	if (!Concurrency::RunOnGameThreadAndWait([WeakActor, Pinned, Prepare = MoveTemp(Prepare)]()
	{
		AActor* LiveActor = WeakActor.Get();
		if (!IsValid(LiveActor) || !Prepare()) return false;
		Pinned->Emplace(LiveActor);
		return true;
	}))
	{
		return false;
	}

	const bool bBuilt = Build();
	return FinishPinnedBuild(
		Pinned,
		bBuilt,
		[WeakActor, Finish = MoveTemp(Finish)]() { return IsValid(WeakActor.Get()) && Finish(); },
		[WeakActor, Abort = MoveTemp(Abort)]() { if (Abort && WeakActor.Get()) Abort(); }
	);
}

bool AActorsGenerator::OnGenerate(FName SpawnedActorsPathOverride, bool bIsUserInitiated)
{
	TWeakObjectPtr<AActorsGenerator> WeakThis(this);
	TArray<FLCActorSpawner> Spawners;
	TWeakObjectPtr<UGlobalCoordinates> WeakCoordinates;
	bool bOffGameThread = false;
	bool bKeepGoing = false;
	int32 MaxThreads = 1;

	if (!Concurrency::RunOnGameThreadAndWait([&, WeakThis]()
	{
		AActorsGenerator* This = WeakThis.Get();
		if (!IsValid(This) || !IsValid(This->GetWorld())) return false;
		This->Modify();
		if (!This->BeginGeneration()) return false;
		if (This->bDeleteOldActors && !IsValid(This->GetPositionBasedGeneration()) && !Execute_Cleanup(This, !bIsUserInitiated)) return false;
		if (!IsValid(This->GetWorld())) return false;

		if (!This->bSpatiallyLoaded)
		{
			This->SpawnedActors.RemoveAll([](const TSoftObjectPtr<AActor>& Actor) { return !Actor.IsValid(); });
		}
		WeakCoordinates = ALevelCoordinates::GetGlobalCoordinatesFor(This, false).Get();
		Spawners = This->GetSpawners(bIsUserInitiated);
		bOffGameThread = This->BuildsActorsOffGameThread();
		bKeepGoing = This->bContinueDespiteErrors;
		MaxThreads = FMath::Max(1, This->MaxParallel);
		return true;
	}))
	{
		return false;
	}

	if (Spawners.IsEmpty()) return true;

	if (!bOffGameThread)
	{
		return Concurrency::RunManyOnGameThreadThrottledAndWait(Spawners.Num(), [&, WeakThis](int32 Index)
		{
			AActorsGenerator* This = WeakThis.Get();
			if (!IsValid(This) || !IsValid(This->GetWorld())) return false;

			AActor* NewActor = nullptr;
			bool bOk = This->SpawnAndPrepareOnGameThread(Spawners[Index], WeakCoordinates.Get(), SpawnedActorsPathOverride, NewActor);
			if (bOk && NewActor && (!This->BuildActor(NewActor) || !This->FinishAndNotifyOnGameThread(NewActor, Spawners[Index].OnFinished, SpawnedActorsPathOverride)))
			{
				This->FailActor(NewActor);
				bOk = false;
			}
			return bOk || bKeepGoing;
		});
	}

	TSharedRef<std::atomic<bool>, ESPMode::ThreadSafe> bGeneratorInvalid = MakeShared<std::atomic<bool>, ESPMode::ThreadSafe>(false);
	const bool bCompleted = Concurrency::RunManyAndWait<FLCActorSpawner>(MoveTemp(Spawners), [WeakThis, WeakCoordinates, SpawnedActorsPathOverride, bGeneratorInvalid](FLCActorSpawner Spawner)
	{
		return GenerateActorOffGameThread(WeakThis, MoveTemp(Spawner), WeakCoordinates, SpawnedActorsPathOverride, bGeneratorInvalid);
	}, MaxThreads, bKeepGoing);
	return bCompleted && !bGeneratorInvalid->load(std::memory_order_relaxed);
}

bool AActorsGenerator::SpawnAndPrepareOnGameThread(const FLCActorSpawner& Spawner, const UGlobalCoordinates* GlobalCoordinates, FName SpawnedActorsPathOverride, AActor*& OutActor)
{
	OutActor = nullptr;
	if (!IsValid(GetWorld()) || !Spawner.Spawn(GlobalCoordinates, OutActor))
	{
		if (IsValid(OutActor)) OutActor->Destroy();
		OutActor = nullptr;
		return false;
	}
	if (!OutActor)
	{
		if (Spawner.OnFinished) Spawner.OnFinished();
		return true;
	}

	ALevelCoordinates::InheritBody(OutActor, this);
#if WITH_EDITOR
	ULCBlueprintLibrary::SetFolderPath2(OutActor, SpawnedActorsPathOverride, SpawnedActorsPath);
	if (OutActor->CanChangeIsSpatiallyLoadedFlag()) OutActor->SetIsSpatiallyLoaded(bSpatiallyLoaded);
#endif

	if (!PrepareActor(OutActor))
	{
		OutActor->Destroy();
		OutActor = nullptr;
		return false;
	}

	SpawnedActors.Add(OutActor);
	return true;
}

bool AActorsGenerator::FinishAndNotifyOnGameThread(AActor* Actor, const TFunction<void()>& OnFinished, FName SpawnedActorsPathOverride)
{
	const TSoftObjectPtr<AActor> SoftActor(Actor);
	if (!IsValid(Actor) || !IsValid(GetWorld()) || !FinishActor(Actor, SpawnedActorsPathOverride)) return false;
	if (IsValid(Actor)) OnActorFinished(Actor);
	if (!IsValid(Actor)) SpawnedActors.RemoveSingleSwap(SoftActor);
	if (OnFinished) OnFinished();
	return true;
}

void AActorsGenerator::FailActor(AActor* Actor)
{
	if (!Actor) return;
	SpawnedActors.RemoveSingleSwap(Actor);
	AbortActor(Actor);
	if (IsValid(Actor)) Actor->Destroy();
}

bool AActorsGenerator::GenerateActorOffGameThread(TWeakObjectPtr<AActorsGenerator> WeakThis, FLCActorSpawner Spawner, TWeakObjectPtr<UGlobalCoordinates> WeakCoordinates, FName SpawnedActorsPathOverride, const TSharedRef<std::atomic<bool>, ESPMode::ThreadSafe>& bGeneratorInvalid)
{
	if (bGeneratorInvalid->load(std::memory_order_relaxed)) return false;

	AActorsGenerator* PinnedThis = nullptr;
	AActor* PinnedActor = nullptr;
	TWeakObjectPtr<AActor> WeakActor;
	TSharedRef<FPinnedObjects, ESPMode::ThreadSafe> Pinned = MakePinnedObjects();

	if (!Concurrency::RunOnGameThreadThrottledAndWait([&]()
	{
		AActorsGenerator* This = WeakThis.Get();
		if (!IsValid(This) || !IsValid(This->GetWorld()))
		{
			bGeneratorInvalid->store(true, std::memory_order_relaxed);
			return false;
		}

		AActor* NewActor = nullptr;
		if (!This->SpawnAndPrepareOnGameThread(Spawner, WeakCoordinates.Get(), SpawnedActorsPathOverride, NewActor)) return false;
		if (NewActor)
		{
			PinnedThis = This;
			PinnedActor = NewActor;
			WeakActor = NewActor;
			Pinned->Emplace(This);
			Pinned->Emplace(NewActor);
		}
		return true;
	}))
	{
		return false;
	}

	if (Pinned->IsEmpty()) return true;

	const bool bBuilt = PinnedThis->BuildActor(PinnedActor);

	return FinishPinnedBuild(
		Pinned,
		bBuilt,
		[WeakThis, WeakActor, OnFinished = MoveTemp(Spawner.OnFinished), SpawnedActorsPathOverride, bGeneratorInvalid]()
		{
			AActorsGenerator* LiveThis = WeakThis.Get();
			AActor* LiveActor = WeakActor.Get();
			if (!LiveActor) return true;
			if (!IsValid(LiveThis) || !IsValid(LiveThis->GetWorld()))
			{
				bGeneratorInvalid->store(true, std::memory_order_relaxed);
				return false;
			}
			return LiveThis->FinishAndNotifyOnGameThread(LiveActor, OnFinished, SpawnedActorsPathOverride);
		},
		[WeakThis, WeakActor]()
		{
			AActor* LiveActor = WeakActor.Get();
			if (!LiveActor) return;
			if (AActorsGenerator* LiveThis = WeakThis.Get()) LiveThis->FailActor(LiveActor);
			else if (IsValid(LiveActor)) LiveActor->Destroy();
		}
	);
}
