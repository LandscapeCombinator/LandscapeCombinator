// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#include "ConcurrencyHelpers/Concurrency.h"
#include "ConcurrencyHelpers/LCReporter.h"
#include "ConcurrencyHelpers/LogConcurrencyHelpers.h"
#include "ConcurrencyHelpers/ConcurrencySettings.h"

#include "Async/Async.h"
#include "Misc/MessageDialog.h"
#include "Misc/EngineVersionComparison.h"
#include "Misc/ScopeLock.h"
#include "Misc/CoreDelegates.h"
#include "Containers/Ticker.h"
#include "Containers/Queue.h"
#include "HAL/PlatformTime.h"
#include "HAL/PlatformProcess.h"

#define LOCTEXT_NAMESPACE "FConcurrencyHelpersModule"

namespace
{
	TQueue<TFunction<void()>, EQueueMode::Mpsc> GThrottledActions;
	FTSTicker::FDelegateHandle GThrottleTickerHandle;

	TQueue<TFunction<void()>, EQueueMode::Mpsc> GMainTickActions;
	FTSTicker::FDelegateHandle GMainTickHandle;

	bool ProcessMainTickActions(float DeltaTime)
	{
		if (IsEngineExitRequested()) return false;

		TFunction<void()> Action;
		while (GMainTickActions.Dequeue(Action))
		{
			if (IsEngineExitRequested()) return false;
			Action();
		}
		return true;
	}

	void EnqueueMainTick(TFunction<void()> Action)
	{
		if (IsEngineExitRequested()) return;

		static FCriticalSection MainTickInitLock;
		static bool bMainTickExited = false;
		FScopeLock Lock(&MainTickInitLock);
		if (bMainTickExited || IsEngineExitRequested()) return;

		if (!GMainTickHandle.IsValid())
		{
			GMainTickHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateStatic(&ProcessMainTickActions), 0.0f);

			FCoreDelegates::OnEnginePreExit.AddLambda([]()
			{
				FScopeLock ExitLock(&MainTickInitLock);
				bMainTickExited = true;
				FTSTicker::GetCoreTicker().RemoveTicker(GMainTickHandle);
				GMainTickHandle.Reset();
				GMainTickActions.Empty();
			});
		}

		GMainTickActions.Enqueue(MoveTemp(Action));
	}

	bool ProcessThrottledActions(float DeltaTime)
	{
		if (IsEngineExitRequested()) return false;

		const double BudgetSeconds = GetDefault<UConcurrencySettings>()->GameThreadWorkBudgetPerTickSeconds;
		const double StartTime = FPlatformTime::Seconds();

		int32 NumRun = 0;
		TFunction<void()> Action;
		while (GThrottledActions.Dequeue(Action))
		{
			if (IsEngineExitRequested()) return false;
			Action();
			NumRun++;
			if (FPlatformTime::Seconds() - StartTime >= BudgetSeconds) break;
		}

		if (NumRun > 0)
		{
			UE_LOG(LogConcurrencyHelpers, Verbose,
				TEXT("RunOnGameThreadThrottled: Ran %d task(s) in %fs (budget %fs)"),
				NumRun, FPlatformTime::Seconds() - StartTime, BudgetSeconds);
		}

		return true;
	}

	TFunction<void()> MakeExitSafe(TFunction<void()> Action)
	{
		return [Action = MoveTemp(Action)]()
		{
			if (Concurrency::IsCancelRequested()) return;
			Action();
		};
	}

	TFunction<bool()> MakeExitSafeBool(TFunction<bool()> Action)
	{
		return [Action = MoveTemp(Action)]() -> bool
		{
			if (Concurrency::IsCancelRequested()) return false;
			return Action();
		};
	}
}

TSharedPtr<FEvent, ESPMode::ThreadSafe> Concurrency::MakeSharedSynchEvent(bool bIsManualReset)
{
	FEvent* SyncEvent = FPlatformProcess::GetSynchEventFromPool(bIsManualReset);
	if (!SyncEvent) return nullptr;
	return MakeShareable(SyncEvent, [](FEvent* Event)
	{
		if (Event && !IsEngineExitRequested())
		{
			FPlatformProcess::ReturnSynchEventToPool(Event);
		}
	});
}

bool Concurrency::WaitForEvent(FEvent* SyncEvent)
{
	if (!SyncEvent || IsEngineExitRequested()) return false;
	while (!SyncEvent->Wait(20))
		if (IsEngineExitRequested()) return false;
	return true;
}

void Concurrency::RunAsync(TFunction<void()> Action)
{
	if (IsEngineExitRequested()) return;
	auto SafeAction = [Action = MoveTemp(Action)]()
	{
		if (!IsEngineExitRequested()) Action();
	};
	if (!IsInGameThread())
	{
		Async(EAsyncExecution::Thread, MoveTemp(SafeAction));
		return;
	}
	AsyncTask(ENamedThreads::AnyBackgroundThreadNormalTask, [SafeAction = MoveTemp(SafeAction)]() mutable
	{
		if (!IsEngineExitRequested()) Async(EAsyncExecution::Thread, MoveTemp(SafeAction));
	});
}

void Concurrency::RunMany(int n, TFunction<void( int i, TFunction<void(bool)> )> Action, TFunction<void(bool)> OnComplete)
{
	TArray<int> Elements;
	Elements.Reserve(n);
	for (int i = 0; i < n; i++)
	{
		Elements.Add(i);
	}
	RunMany(Elements, Action, OnComplete);
}

bool Concurrency::RunManyAndWait(bool bEnableParallelDownload, int n, TFunction<bool( int i )> Action)
{
	if (n <= 0) return true;
	TArray<int> Elements;
	Elements.Reserve(n);
	for (int i = 0; i < n; i++) Elements.Add(i);
	return RunManyAndWait(MoveTemp(Elements), MoveTemp(Action), bEnableParallelDownload ? 0 : 1);
}

void Concurrency::RunOnGameThread(TFunction<void()> Action)
{
	if (IsInGameThread())
	{
		Action();
		return;
	}

	if (IsEngineExitRequested()) return;

	#if UE_VERSION_OLDER_THAN(5, 6, 0)
		Async(EAsyncExecution::TaskGraphMainThread, MakeExitSafe(MoveTemp(Action)));
	#else
		EnqueueMainTick(MakeExitSafe(MoveTemp(Action)));
	#endif
}

static void EnqueueThrottled(TFunction<void()> Action)
{
	if (IsEngineExitRequested()) return;

	static FCriticalSection ThrottleInitLock;
	static bool bThrottleExited = false;
	FScopeLock Lock(&ThrottleInitLock);
	if (bThrottleExited || IsEngineExitRequested()) return;

	if (!GThrottleTickerHandle.IsValid())
	{
		GThrottleTickerHandle = FTSTicker::GetCoreTicker().AddTicker(
			FTickerDelegate::CreateStatic(&ProcessThrottledActions), 0.0f);

		FCoreDelegates::OnEnginePreExit.AddLambda([]()
		{
			FScopeLock ExitLock(&ThrottleInitLock);
			bThrottleExited = true;
			FTSTicker::GetCoreTicker().RemoveTicker(GThrottleTickerHandle);
			GThrottleTickerHandle.Reset();
			GThrottledActions.Empty();
		});
	}

	GThrottledActions.Enqueue(MoveTemp(Action));
}

void Concurrency::RunOnGameThreadThrottled(TFunction<void()> Action)
{
	EnqueueThrottled(MakeExitSafe(MoveTemp(Action)));
}

bool Concurrency::RunOnThreadAndWait(bool bRunOnGameThread, TFunction<bool()> Action)
{
	if (IsInGameThread())
	{
		if (bRunOnGameThread) return Action();
		else
		{
			LCReporter::ShowError(
				LOCTEXT("RunOnThreadAndWaitGameThread", "Internal error: Concurrency::RunOnThreadAndWait(false, _) cannot not be called from the game thread.")
			);
			return false;
		}
	}

	if (IsCancelRequested()) return false;

	TSharedPtr<FEvent, ESPMode::ThreadSafe> SyncEvent = MakeSharedSynchEvent(false);
	if (!SyncEvent.IsValid())
	{
		LCReporter::ShowError(
			LOCTEXT("RunOnThreadAndWaitEvent", "Failed to create sync event for RunOnGameThreadAndWait.")
		);
		return false;
	}

	TSharedRef<bool, ESPMode::ThreadSafe> bSuccess = MakeShared<bool, ESPMode::ThreadSafe>(false);
	auto Task = [SafeAction = MakeExitSafeBool(MoveTemp(Action)), bSuccess, SyncEvent]()
	{
		*bSuccess = SafeAction();
		SyncEvent->Trigger();
	};

	if (bRunOnGameThread)
	{
#if UE_VERSION_OLDER_THAN(5, 6, 0)
		Async(EAsyncExecution::TaskGraphMainThread, MoveTemp(Task));
#else
		EnqueueMainTick(MoveTemp(Task));
#endif
		if (!WaitForEvent(SyncEvent.Get())) return false;
	}
	else
	{
		Async(EAsyncExecution::Thread, MoveTemp(Task));
		SyncEvent->Wait();
	}

	return *bSuccess;
}

bool Concurrency::RunOnGameThreadThrottledAndWait(TFunction<bool()> Action)
{
	return RunManyOnGameThreadThrottledAndWait(1, [Action = MoveTemp(Action)](int) { return Action(); });
}

bool Concurrency::RunManyOnGameThreadThrottledAndWait(int n, TFunction<bool(int i)> Action)
{
	if (n <= 0) return true;

	if (IsInGameThread())
	{
		for (int i = 0; i < n; i++)
		{
			if (IsEngineExitRequested() || !Action(i)) return false;
		}
		return true;
	}

	if (IsCancelRequested()) return false;

	TSharedPtr<FEvent, ESPMode::ThreadSafe> SyncEvent = MakeSharedSynchEvent(false);
	if (!SyncEvent.IsValid())
	{
		LCReporter::ShowError(
			LOCTEXT("RunManyOnGameThreadThrottledAndWaitEvent", "Failed to create sync event for RunManyOnGameThreadThrottledAndWait.")
		);
		return false;
	}

	TSharedRef<bool, ESPMode::ThreadSafe> bSuccess = MakeShared<bool, ESPMode::ThreadSafe>(true);
	TSharedRef<TFunction<void()>, ESPMode::ThreadSafe> Step = MakeShared<TFunction<void()>, ESPMode::ThreadSafe>();
	*Step = [Action = MoveTemp(Action), bSuccess, SyncEvent, WeakStep = Step.ToWeakPtr(), n, i = 0]() mutable
	{
		if (IsCancelRequested() || !Action(i))
		{
			*bSuccess = false;
			SyncEvent->Trigger();
		}
		else if (++i == n)
		{
			SyncEvent->Trigger();
		}
		else if (TSharedPtr<TFunction<void()>, ESPMode::ThreadSafe> Next = WeakStep.Pin())
		{
			EnqueueThrottled([Next]() { (*Next)(); });
		}
	};
	EnqueueThrottled([Step]() { (*Step)(); });

	return WaitForEvent(SyncEvent.Get()) && *bSuccess;
}

bool Concurrency::RunOnGameThreadAndWait(TFunction<bool()> Action)
{
	if (IsInGameThread())
	{
		return Action();
	}

	return RunOnThreadAndWait(true, MoveTemp(Action));
}

bool Concurrency::RunAsyncAndWait(TFunction<bool()> Action)
{
	return RunOnThreadAndWait(false, MoveTemp(Action));
}

#undef LOCTEXT_NAMESPACE
