// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#include "LandscapeCombinator/GeneratorsStatusOverlayManager.h"
#include "LandscapeCombinator/SGeneratorsStatus.h"
#include "HAL/IConsoleManager.h"
#include "Engine/Engine.h"
#include "Engine/GameViewportClient.h"
#include "Engine/World.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SDPIScaler.h"
#include "Components/InputComponent.h"
#include "GameFramework/PlayerController.h"
#include "InputCoreTypes.h"

namespace
{
	TWeakPtr<SGeneratorsStatus> OverlayStatus;
	TWeakObjectPtr<UInputComponent> BoundInput;

	void BindTab(UWorld* World)
	{
		APlayerController* PC = World ? World->GetFirstPlayerController() : nullptr;
		if (!PC || !PC->InputComponent || BoundInput == PC->InputComponent) return;

		FInputKeyBinding Binding(FInputChord(EKeys::Tab), IE_Pressed);
		Binding.bConsumeInput = false;
		Binding.KeyDelegate.GetDelegateForManualSet().BindLambda([]()
		{
			if (TSharedPtr<SGeneratorsStatus> Status = OverlayStatus.Pin()) Status->CycleTab();
		});
		PC->InputComponent->KeyBindings.Add(Binding);
		BoundInput = PC->InputComponent;
	}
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
			.MaxDesiredHeight(500.f)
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
	BindTab(World);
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

void FGeneratorsStatusOverlayManager::ToggleInGameViewport(UWorld* World)
{
	IsVisibleInGameViewport() ? HideFromGameViewport() : ShowInGameViewport(World);
}

static FAutoConsoleCommandWithWorld CVarOverlay(
	TEXT("LC.Overlay"),
	TEXT("Toggles the Landscape Combinator generators status overlay."),
	FConsoleCommandWithWorldDelegate::CreateStatic(
		[](UWorld* World)
		{
			FGeneratorsStatusOverlayManager::ToggleInGameViewport(World);
		}
	)
);
