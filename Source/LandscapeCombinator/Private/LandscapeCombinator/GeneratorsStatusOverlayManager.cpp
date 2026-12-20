// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#include "LandscapeCombinator/GeneratorsStatusOverlayManager.h"
#include "LandscapeCombinator/SGeneratorsStatus.h"
#include "HAL/IConsoleManager.h"
#include "Engine/Engine.h"
#include "Engine/GameViewportClient.h"
#include "Engine/World.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SDPIScaler.h"

namespace
{
	TWeakPtr<SGeneratorsStatus> OverlayStatus;
}

TWeakPtr<SWidget> FGeneratorsStatusOverlayManager::GameViewportOverlay;

TSharedRef<SWidget> FGeneratorsStatusOverlayManager::CreateOverlayWidget(UWorld* World)
{
	TSharedPtr<SGeneratorsStatus> Status;
	TSharedRef<SWidget> Overlay = SNew(SBox)
	.Visibility(EVisibility::SelfHitTestInvisible)
	.HAlign(HAlign_Left)
	.VAlign(VAlign_Top)
	.Padding(16.f)
	[
		SNew(SDPIScaler)
		.Visibility(EVisibility::SelfHitTestInvisible)
		.DPIScale_Lambda([]() { return SGeneratorsStatus::GetUIScale(); })
		[
			SNew(SBox)
			.Visibility(EVisibility::Visible)
			.MinDesiredWidth(280.f)
			[
				SAssignNew(Status, SGeneratorsStatus)
				.World(World)
			]
		]
	];
	OverlayStatus = Status;
	return Overlay;
}

void FGeneratorsStatusOverlayManager::ShowInGameViewport(UWorld* World)
{
	if (IsVisibleInGameViewport()) return;
	if (!GEngine || !GEngine->GameViewport) return;

	TSharedRef<SWidget> Overlay = CreateOverlayWidget(World);
	GEngine->GameViewport->AddViewportWidgetContent(Overlay);
	GameViewportOverlay = Overlay;
}

void FGeneratorsStatusOverlayManager::HideFromGameViewport()
{
	TSharedPtr<SWidget> Overlay = GameViewportOverlay.Pin();
	if (Overlay.IsValid() && GEngine && GEngine->GameViewport)
	{
		GEngine->GameViewport->RemoveViewportWidgetContent(Overlay.ToSharedRef());
	}
	GameViewportOverlay.Reset();
}

void FGeneratorsStatusOverlayManager::CycleInGameViewport(UWorld* World)
{
	if (!IsVisibleInGameViewport())
	{
		ShowInGameViewport(World);
		return;
	}
	TSharedPtr<SGeneratorsStatus> Status = OverlayStatus.Pin();
	if (!Status.IsValid() || !Status->CycleTab()) HideFromGameViewport();
}

static FAutoConsoleCommandWithWorld CVarOverlay(
	TEXT("LC.Overlay"),
	TEXT("Shows the Landscape Combinator generators status overlay, then its next tab, then hides it after the last tab."),
	FConsoleCommandWithWorldDelegate::CreateStatic(
		[](UWorld* World)
		{
			FGeneratorsStatusOverlayManager::CycleInGameViewport(World);
		}
	)
);
