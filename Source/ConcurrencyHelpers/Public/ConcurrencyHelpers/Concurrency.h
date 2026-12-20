// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#pragma once

#include <atomic>

#include "LCReporter.h"
#include "Templates/Function.h"
#include "Async/Async.h"

#define LOCTEXT_NAMESPACE "FConcurrencyHelpersModule"

struct FScopedAllocatorCaches
{
	FScopedAllocatorCaches() { FMemory::SetupTLSCachesOnCurrentThread(); }
	~FScopedAllocatorCaches() { FMemory::ClearAndDisableTLSCachesOnCurrentThread(); }
	UE_NONCOPYABLE(FScopedAllocatorCaches)
};

class CONCURRENCYHELPERS_API Concurrency
{
public:

	static TSharedPtr<FEvent, ESPMode::ThreadSafe> MakeSharedSynchEvent(bool bIsManualReset = false);
	static bool WaitForEvent(FEvent* SyncEvent);

	template<typename T>
	static void RunMany(TArray<T> Elements, TFunction<void( T Element, TFunction<void(bool)> )> Action, TFunction<void(bool)> OnComplete)
	{
		int32 NumberOfTasks = Elements.Num();
		if (NumberOfTasks == 0)
		{
			if (OnComplete) OnComplete(true);
			return;
		}

		std::atomic<int32> *SuccessfulTasks = new std::atomic<int>(0);
		std::atomic<int32> *FinishedTasks = new std::atomic<int>(0);
		UE_LOG(LogTemp, Log, TEXT("Starting %d tasks asynchronously"), NumberOfTasks);

		TFunction<void(bool)> OnCompleteAction = [FinishedTasks, SuccessfulTasks, NumberOfTasks, OnComplete](bool bWasSuccessful) {
			if (bWasSuccessful) (*SuccessfulTasks)++;
			int FinishedTasksLocal = ++(*FinishedTasks);

			if (FinishedTasksLocal == NumberOfTasks)
			{
				bool bSuccess = *SuccessfulTasks == NumberOfTasks;
				delete SuccessfulTasks;
				delete FinishedTasks;
				if (OnComplete) OnComplete(bSuccess);
			}
		};

		for (const T& Element : Elements)
		{
			// async and not the safe run async, so that we continue with "OnCompleteAction"
			Async(EAsyncExecution::Thread, [Element, Action, OnCompleteAction]() {
				if (IsEngineExitRequested())
				{
					OnCompleteAction(false);
					return;
				}
				Action(Element, OnCompleteAction);
			});
		}

		return;
	}

	template<typename T>
	static bool RunManyAndWait(TArray<T> Elements, TFunction<bool( T Element )> Action, int32 MaxThreads = 0, bool bContinueDespiteErrors = false)
	{
		TArray<int> UnusedResults;
		return RunArrayAndWait<T, int>(MoveTemp(Elements), UnusedResults, [Action = MoveTemp(Action)](T Element, int &UnusedResult) {
			return Action(MoveTemp(Element));
		}, MaxThreads, bContinueDespiteErrors);
	}

	template<typename A, typename B>
	static bool RunArrayAndWait(TArray<A> Elements, TArray<B> &OutResults, TFunction<bool( A Element, B &OutResult )> Function, int32 MaxThreads = 0, bool bContinueDespiteErrors = false)
	{
		const bool bOnGameThread = IsInGameThread();
		if (bOnGameThread) MaxThreads = 1;

		if (MaxThreads == 1)
		{
			auto IsStopped = [bOnGameThread]() { return bOnGameThread ? IsEngineExitRequested() : IsCancelRequested(); };
			bool bSuccess = true;
			OutResults.SetNum(Elements.Num());
			for (int32 i = 0; i < Elements.Num(); i++)
			{
				if (IsStopped()) return false;
				if (!Function(MoveTemp(Elements[i]), OutResults[i]))
				{
					bSuccess = false;
					if (!bContinueDespiteErrors) break;
				}
			}
			return !IsStopped() && (bSuccess || bContinueDespiteErrors);
		}

		if (IsCancelRequested()) return false;

		int32 NumberOfTasks = Elements.Num();
		if (NumberOfTasks == 0) return true;

		TSharedRef<TArray<A>> SharedElements = MakeShared<TArray<A>>(MoveTemp(Elements));
		TSharedRef<TArray<B>> SharedResults  = MakeShared<TArray<B>>();
		SharedResults->SetNum(NumberOfTasks);

		TSharedRef<std::atomic<int32>> SuccessfulTasks = MakeShared<std::atomic<int32>>(0);
		TSharedRef<std::atomic<bool>> bStop = MakeShared<std::atomic<bool>>(false);
		const int32 NumberOfThreads = MaxThreads > 0 ? FMath::Min(MaxThreads, NumberOfTasks) : NumberOfTasks;
		TSharedRef<std::atomic<int32>> NextTask = MakeShared<std::atomic<int32>>(0);
		TSharedRef<std::atomic<int32>> RemainingThreads = MakeShared<std::atomic<int32>>(NumberOfThreads);

		TSharedPtr<FEvent, ESPMode::ThreadSafe> SharedEvent = MakeSharedSynchEvent(false);
		if (!SharedEvent.IsValid())
		{
			LCReporter::ShowError(
				LOCTEXT("RunArrayAndWaitEvent", "Failed to create sync event for RunArrayAndWait.")
			);
			return false;
		}

		UE_LOG(LogTemp, Log, TEXT("Starting %d tasks in parallel on %d threads"), NumberOfTasks, NumberOfThreads);

		for (int32 Thread = 0; Thread < NumberOfThreads; Thread++)
		{
			Async(EAsyncExecution::Thread,
				[Function, SuccessfulTasks, bStop, bContinueDespiteErrors, NextTask, RemainingThreads, NumberOfTasks, SharedEvent, SharedElements, SharedResults]()
				{
					FScopedAllocatorCaches AllocatorCaches;
					for (int32 i = (*NextTask)++; i < NumberOfTasks; i = (*NextTask)++)
					{
						if (bStop->load(std::memory_order_relaxed) || IsCancelRequested()) break;
						if (Function(MoveTemp((*SharedElements)[i]), (*SharedResults)[i]))
						{
							(*SuccessfulTasks)++;
						}
						else if (!bContinueDespiteErrors)
						{
							bStop->store(true, std::memory_order_relaxed);
							break;
						}
					}

					if (--(*RemainingThreads) == 0)
						SharedEvent->Trigger();
				}
			);
		}

		SharedEvent->Wait();

		OutResults = MoveTemp(*SharedResults);
		return !IsCancelRequested() && (*SuccessfulTasks == NumberOfTasks || bContinueDespiteErrors);
	}
	
	template<typename T>
	static void RunSuccessivelyFrom(TSharedRef<TArray<T>> Elements, int Index, TFunction<void(T Element, TFunction<void(bool)> OnCompleteOne)> Action, TFunction<void(bool)> OnCompleteAll)
	{
		if (Index >= Elements->Num())
		{
			if (OnCompleteAll) OnCompleteAll(true);
			return;
		}

		Action((*Elements)[Index], [Elements, OnCompleteAll, Index, Action](bool bSuccess)
		{
			if (!bSuccess) { if (OnCompleteAll) OnCompleteAll(false); return; }

			Concurrency::RunAsync([Elements, OnCompleteAll, Index, Action]()
			{
				RunSuccessivelyFrom(Elements, Index + 1, Action, OnCompleteAll);
			});
		});
	}

	template<typename T>
	static void RunSuccessively(const TArray<T> &Elements, TFunction<void(T Element, TFunction<void(bool)> OnCompleteOne)> Action, TFunction<void(bool)> OnCompleteAll)
	{
		RunSuccessivelyFrom(MakeShared<TArray<T>>(Elements), 0, Action, OnCompleteAll);
	}

	static void RunAsync(TFunction<void()> Action);
	static void RunMany(int n, TFunction<void( int i, TFunction<void(bool)> )> Action, TFunction<void(bool)> OnComplete);
	static bool RunManyAndWait(bool bEnableParallelDownload, int n, TFunction<bool( int i )> Action);
	static void RunOnGameThread(TFunction<void()> Action);
	static void RunOnGameThreadThrottled(TFunction<void()> Action);
	static bool RunOnGameThreadThrottledAndWait(TFunction<bool()> Action);
	static bool RunManyOnGameThreadThrottledAndWait(int n, TFunction<bool(int i)> Action);

	static bool RunOnThreadAndWait(bool bRunOnGameThread, TFunction<bool()> Action);
	static bool RunOnGameThreadAndWait(TFunction<bool()> Action);
	static bool RunAsyncAndWait(TFunction<bool()> Action);

	static inline std::atomic<bool> GCancelRequested{false};
	static bool IsCancelRequested() { return GCancelRequested.load() || IsEngineExitRequested(); }
	static void SetCancelRequested(bool b) { GCancelRequested = b; }
};

#undef LOCTEXT_NAMESPACE
