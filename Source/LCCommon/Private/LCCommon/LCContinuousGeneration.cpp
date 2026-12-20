// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#include "LCCommon/LCContinuousGeneration.h"
#include "LCCommon/LCGenerator.h"
#include "LCCommon/LogLCCommon.h"
#include "ConcurrencyHelpers/Concurrency.h"
#include "ConcurrencyHelpers/LCReporter.h"
#include "Engine/World.h"
#include "TimerManager.h"

#define LOCTEXT_NAMESPACE "FLandscapeCombinatorModule"

namespace
{
	constexpr uint32 ContinuousStaggerBuckets = 20;
	constexpr double ContinuousStaggerStepSeconds = 0.05;

	uint32 GContinuousStartIndex = 0;
}

void ULCContinuousGeneration::StartContinuousGeneration()
{
	AActor *Owner = GetOwner();
	if (IsValid(Owner) && IsValid(GetWorld()))
	{
		bRunning = true;
		Concurrency::SetCancelRequested(false);
		UE_LOG(LogLCCommon, Log, TEXT("Starting Continuous Generation (pause of %f seconds between generations)"), PauseBetweenGenerationsSeconds);

		const double StaggerOffset = GetWorld()->IsGameWorld()
			? static_cast<double>(GContinuousStartIndex++ % ContinuousStaggerBuckets) * ContinuousStaggerStepSeconds
			: 0.0;
		const double TotalDelay = FMath::Max(StartupDelay, 0.0) + StaggerOffset;
		if (TotalDelay <= 0.0)
		{
			ClearSchedules();
			GenerateAndRearm();
		}
		else
		{
			Schedule(TotalDelay);
		}
	}
	else
	{
		LCReporter::ShowError(
			LOCTEXT("NoOwner", "Position Based Generation cannot start: Invalid Owner or World")
		);
	}
}

void ULCContinuousGeneration::SetRunWhenPaused(bool bInRunWhenPaused)
{
	if (bRunWhenPaused == bInRunWhenPaused) return;
	bRunWhenPaused = bInRunWhenPaused;
	if (bRunning && IsValid(GetWorld()))
	{
		double Delay = PauseBetweenGenerationsSeconds;
		if (GetWorld()->GetTimerManager().IsTimerActive(ContinuousGenerationTimer))
		{
			Delay = GetWorld()->GetTimerManager().GetTimerRemaining(ContinuousGenerationTimer);
		}
		if (ClearSchedules())
		{
			Schedule(FMath::Max(Delay, 0.001));
		}
	}
}

void ULCContinuousGeneration::GenerateAndRearm()
{
	ILCGenerator *Generator = Cast<ILCGenerator>(GetOwner());
	UWorld *World = GetWorld();
	if (!bRunning || !Generator || !IsValid(World) || World->bIsTearingDown) return;

	if (Concurrency::IsCancelRequested())
	{
		StopContinuousGeneration();
		return;
	}

	Generator->GenerateInBackground();
	Rearm();
}

void ULCContinuousGeneration::Rearm()
{
	Schedule(FMath::Max(PauseBetweenGenerationsSeconds, 0.001));
}

void ULCContinuousGeneration::Schedule(double DelaySeconds)
{
	ClearSchedules();
	UWorld *World = GetWorld();
	if (!bRunning || !IsValid(World) || World->bIsTearingDown) return;

	if (bRunWhenPaused)
	{
		TickerHandle = FTSTicker::GetCoreTicker().AddTicker(
			FTickerDelegate::CreateWeakLambda(this, [this](float)
			{
				TickerHandle.Reset();
				GenerateAndRearm();
				return false;
			}),
			static_cast<float>(FMath::Max(DelaySeconds, 0.001))
		);
	}
	else
	{
		GetWorld()->GetTimerManager().SetTimer(
			ContinuousGenerationTimer,
			FTimerDelegate::CreateUObject(this, &ULCContinuousGeneration::GenerateAndRearm),
			FMath::Max(DelaySeconds, 0.001), false
		);
	}
}

bool ULCContinuousGeneration::ClearSchedules()
{
	bool bHadPending = false;
	if (TickerHandle.IsValid())
	{
		FTSTicker::GetCoreTicker().RemoveTicker(TickerHandle);
		TickerHandle.Reset();
		bHadPending = true;
	}
	if (IsValid(GetWorld()))
	{
		FTimerManager& TimerManager = GetWorld()->GetTimerManager();
		if (TimerManager.IsTimerActive(ContinuousGenerationTimer))
		{
			TimerManager.ClearTimer(ContinuousGenerationTimer);
			bHadPending = true;
		}
	}
	return bHadPending;
}

void ULCContinuousGeneration::StopContinuousGeneration()
{
	TWeakObjectPtr<ULCContinuousGeneration> WeakThis(this);
	Concurrency::RunOnGameThread([WeakThis]() {
		if (!WeakThis.IsValid()) return;
		WeakThis->bRunning = false;
		WeakThis->ClearSchedules();
	});
}

void ULCContinuousGeneration::BeginPlay()
{
	Super::BeginPlay();
	if (bStartContinuousGenerationOnBeginPlay) StartContinuousGeneration();
}

void ULCContinuousGeneration::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	bRunning = false;
	ClearSchedules();
	Super::EndPlay(EndPlayReason);
}

void ULCContinuousGeneration::BeginDestroy()
{
	bRunning = false;
	if (TickerHandle.IsValid())
	{
		FTSTicker::GetCoreTicker().RemoveTicker(TickerHandle);
		TickerHandle.Reset();
	}
	Super::BeginDestroy();
}

#undef LOCTEXT_NAMESPACE
