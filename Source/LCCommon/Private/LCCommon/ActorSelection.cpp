// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#include "LCCommon/ActorSelection.h"
#include "LCCommon/LCBlueprintLibrary.h"

#include "CoreMinimal.h"
#include "Engine/World.h"
#include "ConcurrencyHelpers/LCReporter.h"

#define LOCTEXT_NAMESPACE "FLandscapeCombinatorModule"

AActor* FActorSelection::GetActor(const UWorld* World, bool bShowDialog) const
{
	const TArray<AActor*> Actors = GetAllActors(World, bShowDialog);
	return Actors.IsEmpty() ? nullptr : Actors[0];
}

TArray<AActor*> FActorSelection::GetAllActors(const UWorld* World, bool bShowDialog) const
{
	check(IsInGameThread());

	if (!IsValid(World)) return {};

	switch (ActorSelectionMode)
	{
		case EActorSelectionMode::Actor:
		{
			AActor* ResolvedActor = Actor.IsValid() ? Actor.Get() : nullptr;
			if (!IsValid(ResolvedActor))
			{
				if (bShowDialog)
				{
					LCReporter::ShowError(
						LOCTEXT("ActorSelection::GetAllActors", "Landscape Combinator Actor Selection: Please select a valid actor")
					);
				}
				return {};
			}
			return { ResolvedActor };
		}

		case EActorSelectionMode::ActorTag:
		{
			const TArray<AActor*> Actors = ActorTag.IsNone()
				? TArray<AActor*>()
				: ULCBlueprintLibrary::FindActors(const_cast<UWorld*>(World), ActorTag);

			if (Actors.IsEmpty() && bShowDialog)
			{
				LCReporter::ShowError(FText::Format(
					LOCTEXT("ActorSelection::GetAllActorsTag", "Landscape Combinator Actor Selection: Could not find actor with tag {0}"),
					FText::FromName(ActorTag)
				));
			}
			return Actors;
		}

		default:
			return {};
	}
}

#undef LOCTEXT_NAMESPACE
