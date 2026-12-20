// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#include "LCCommon/ActorsFromSplines.h"
#include "LCCommon/LCBlueprintLibrary.h"
#include "LCCommon/LogLCCommon.h"
#include "Coordinates/LevelCoordinates.h"
#include "OSMUserData/OSMUserData.h"
#include "ConcurrencyHelpers/LCReporter.h"

#include "Components/SplineComponent.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(ActorsFromSplines)

#define LOCTEXT_NAMESPACE "FLCCommonModule"

void AActorsFromSplines::OnCleanup()
{
	ProcessedSplines.Empty();
	ActorsBySpline.Empty();
}

void AActorsFromSplines::OnObjectsEvicted(const ILCGenerator* Source, const TSet<UObject*>& Objects)
{
	TSet<AActor*> EvictedActors;
	for (USplineComponent* SplineComponent : ULCBlueprintLibrary::GetSplineComponents(Objects))
	{
		ProcessedSplines.Remove(SplineComponent);
		TArray<TWeakObjectPtr<AActor>> Actors;
		ActorsBySpline.RemoveAndCopyValue(SplineComponent, Actors);
		for (const TWeakObjectPtr<AActor>& Actor : Actors)
		{
			if (Actor.IsValid()) EvictedActors.Add(Actor.Get());
		}
	}
	if (!EvictedActors.IsEmpty()) DeleteSpawnedActors(EvictedActors);
}

bool AActorsFromSplines::IsSplineProcessed(const USplineComponent* SplineComponent) const
{
	return ProcessedSplines.Contains(SplineComponent);
}

bool AActorsFromSplines::SpawnActorForSpline(USplineComponent*, const UGlobalCoordinates*, AActor*&)
{
	ensureMsgf(false, TEXT("%s must override SpawnActorForSpline or GetSpawnersForSpline"), *GetClass()->GetName());
	return false;
}

TArray<FLCActorSpawner> AActorsFromSplines::GetSpawners(bool bIsUserInitiated)
{
	const auto SplineComponents = ULCBlueprintLibrary::FindSplineComponents(GetWorld(), bIsUserInitiated, SplinesTag, SplineComponentsTag);
	UE_LOG(LogLCCommon, Log, TEXT("%s: found %d spline components"), *GetActorNameOrLabel(), SplineComponents.Num());
	OnSplinesFound(SplineComponents);

	const UGlobalCoordinates* GlobalCoordinates = ALevelCoordinates::GetGlobalCoordinatesFor(this, false).Get();
	TWeakObjectPtr<AActorsFromSplines> WeakThis(this);
	TArray<FLCActorSpawner> Spawners;
	for (USplineComponent* SplineComponent : SplineComponents)
	{
		if (!IsValid(SplineComponent) || (bSkipExistingActors && ProcessedSplines.Contains(SplineComponent))) continue;

		TArray<FLCActorSpawner> SplineSpawners = GetSpawnersForSpline(SplineComponent, GlobalCoordinates);
		if (SplineSpawners.IsEmpty())
		{
			ProcessedSplines.Add(SplineComponent);
			continue;
		}

		TWeakObjectPtr<USplineComponent> WeakSpline(SplineComponent);
		TSharedRef<int32> Remaining = MakeShared<int32>(SplineSpawners.Num());
		for (FLCActorSpawner& Spawner : SplineSpawners)
		{
			Spawner.Spawn = [WeakThis, WeakSpline, Spawn = MoveTemp(Spawner.Spawn)](const UGlobalCoordinates* Coordinates, AActor*& OutActor)
			{
				if (!WeakSpline.IsValid()) return true;
				if (!WeakThis.IsValid() || !Spawn(Coordinates, OutActor)) return false;
				if (OutActor) WeakThis->ActorsBySpline.FindOrAdd(WeakSpline.Get()).Add(OutActor);
				return true;
			};
			Spawner.OnFinished = [WeakThis, WeakSpline, Remaining, OnFinished = MoveTemp(Spawner.OnFinished)]()
			{
				if (OnFinished) OnFinished();
				if (--(*Remaining) == 0 && WeakThis.IsValid() && WeakSpline.IsValid())
				{
					WeakThis->ProcessedSplines.Add(WeakSpline.Get());
				}
			};
		}
		Spawners.Append(MoveTemp(SplineSpawners));
	}
	return Spawners;
}

TArray<FLCActorSpawner> AActorsFromSplines::GetSpawnersForSpline(USplineComponent* SplineComponent, const UGlobalCoordinates*)
{
	TWeakObjectPtr<AActorsFromSplines> WeakThis(this);
	TWeakObjectPtr<USplineComponent> WeakSpline(SplineComponent);
	TArray<FLCActorSpawner> Spawners;
	Spawners.Add({
		[WeakThis, WeakSpline](const UGlobalCoordinates* GlobalCoordinates, AActor*& OutActor)
		{
			USplineComponent* LiveSpline = WeakSpline.Get();
			if (!IsValid(LiveSpline)) return true;
			AActorsFromSplines* This = WeakThis.Get();
			if (!IsValid(This) || !This->SpawnActorForSpline(LiveSpline, GlobalCoordinates, OutActor)) return false;
			if (IsValid(OutActor) && IsValid(OutActor->GetRootComponent()))
			{
				UOSMUserData::Copy(LiveSpline, OutActor->GetRootComponent());
			}
			return true;
		}
	});
	return Spawners;
}

void AActorsFromSplines::CopySplinePoints(const USplineComponent* From, USplineComponent* To)
{
	if (!IsValid(From) || !IsValid(To)) return;
	To->ClearSplinePoints(false);
	const int32 NumPoints = From->GetNumberOfSplinePoints();
	for (int32 i = 0; i < NumPoints; i++)
	{
		To->AddSplinePoint(From->GetLocationAtSplinePoint(i, ESplineCoordinateSpace::World), ESplineCoordinateSpace::World, false);
		const ESplinePointType::Type PointType = From->GetSplinePointType(i);
		if (PointType == ESplinePointType::CurveCustomTangent)
		{
			To->SetTangentsAtSplinePoint(
				i,
				From->GetArriveTangentAtSplinePoint(i, ESplineCoordinateSpace::World),
				From->GetLeaveTangentAtSplinePoint(i, ESplineCoordinateSpace::World),
				ESplineCoordinateSpace::World,
				false
			);
		}
		else
		{
			To->SetSplinePointType(i, PointType, false);
		}
	}
	To->UpdateSpline();
}

#if WITH_EDITOR

AActor* AActorsFromSplines::Duplicate(FName FromName, FName ToName)
{
	AActorsFromSplines* NewActor = Cast<AActorsFromSplines>(Super::Duplicate(FromName, ToName));
	if (!NewActor)
	{
		LCReporter::ShowError(LOCTEXT("AActorsFromSplines::Duplicate", "Failed to duplicate actor."));
		return nullptr;
	}

	NewActor->SplinesTag = ULCBlueprintLibrary::ReplaceName(SplinesTag, FromName, ToName);
	NewActor->SplineComponentsTag = ULCBlueprintLibrary::ReplaceName(SplineComponentsTag, FromName, ToName);
	return NewActor;
}

#endif

#undef LOCTEXT_NAMESPACE
