// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#include "LCCommon/LCBlueprintLibrary.h"
#include "LCCommon/LogLCCommon.h"
#include "ConcurrencyHelpers/LCReporter.h"
#include "EngineUtils.h"
#include "Kismet/GameplayStatics.h"
#include "Components/SplineComponent.h"
#include "Engine/Level.h"
#include "Engine/OverlapResult.h"
#include "Engine/World.h"
#include "DrawDebugHelpers.h"
#include "UObject/ObjectKey.h"

#if WITH_EDITOR
#include "EditorViewportClient.h"
#include "EditorActorFolders.h"
#include "Editor/EditorEngine.h"
#include "Editor.h"
#include "ScopedTransaction.h"
#include "Subsystems/EditorActorSubsystem.h"
#endif

#define LOCTEXT_NAMESPACE "FLandscapeCombinatorModule"

void ULCBlueprintLibrary::SortByLabel(UPARAM(ref) TArray<AActor*> &Actors)
{
	Actors.Sort([](const AActor& Actor1, const AActor& Actor2) {
		return Actor1.GetActorNameOrLabel().Compare(Actor2.GetActorNameOrLabel()) < 0;
	});
}

FString ULCBlueprintLibrary::Replace(FString Original, FString String1, FString String2)
{
	return Original.Replace(*String1, *String2);
}

FName ULCBlueprintLibrary::ReplaceName(FName Original, FName String1, FName String2)
{
	return FName(Replace(Original.ToString(), String1.ToString(), String2.ToString()));
}

template<typename T>
void ULCBlueprintLibrary::GetSortedActorsOfClassWithTag(const UWorld* World, FName Tag, TArray<T*>& OutActors)
{
	for (TActorIterator<T> It(World); It; ++It)
	{
		T* Actor = *It;
		if (IsValid(Actor) && Actor->ActorHasTag(Tag))
		{
			OutActors.Add(Actor);
		}
	}
	
	OutActors.Sort([](const T& Actor1, const T& Actor2) {
		return Actor1.GetActorNameOrLabel().Compare(Actor2.GetActorNameOrLabel()) < 0;
	});
}

bool ULCBlueprintLibrary::GetCmPerPixelForCRS(FString CRS, int &CmPerPixel)
{
	if (CRS == "EPSG:4326" || CRS == "IGNF:WGS84G" || CRS == "EPSG:4269" || CRS == "EPSG:497" || CRS == "CRS:84")
	{
		CmPerPixel = 11111111;
		return true;
	}
	else if (CRS == "IGNF:LAMB93" || CRS == "EPSG:2154" || CRS == "EPSG:4559" || CRS == "EPSG:2056" || CRS == "EPSG:3857" || CRS == "EPSG:25832" || CRS == "EPSG:2975" || CRS == "EPSG:32633")
	{
		CmPerPixel = 100;
		return true;
	}
	else
	{
		return false;
	}
}

bool ULCBlueprintLibrary::TraceActorWithTag(const UWorld* World, const FVector& Start, const FVector& End, FName Tag, FHitResult& OutHit)
{
	if (!IsValid(World) || Tag.IsNone()) return false;
	TArray<FHitResult> Hits;
	World->LineTraceMultiByObjectType(Hits, Start, End, FCollisionObjectQueryParams(ECC_WorldStatic));
	const FHitResult* BestHit = nullptr;
	for (const FHitResult& Candidate : Hits)
	{
		const AActor* Actor = Candidate.GetActor();
		if (Actor && Actor->ActorHasTag(Tag) && (!BestHit || Candidate.Distance < BestHit->Distance)) BestHit = &Candidate;
	}
	if (BestHit) OutHit = *BestHit;
	return BestHit != nullptr;
}

bool ULCBlueprintLibrary::GetEditorViewClientPosition(FVector &OutPosition)
{
#if WITH_EDITOR
	if (!GEditor) return false;

	for (FEditorViewportClient* ViewClient : GEditor->GetAllViewportClients())
	{
		if (ViewClient && ViewClient->IsPerspective())
		{
			OutPosition = ViewClient->GetViewLocation();
			return true;
		}
	}
	return false;
#else
	return false;
#endif
}

bool ULCBlueprintLibrary::GetFirstPlayerPosition(const UWorld *World, FVector &OutPosition)
{
	if (APlayerController* PlayerController = UGameplayStatics::GetPlayerController(World, 0))
	{
		if (APawn* Pawn = PlayerController->GetPawn())
		{
			OutPosition = Pawn->GetActorLocation();
			return true;
		}
	}
	return false;
}


const FName ULCBlueprintLibrary::NoPushComponentTag(TEXT("LCNoPush"));

namespace
{
	struct FWorldTagCacheEntry
	{
		TWeakObjectPtr<UWorld> World;
		FDelegateHandle ActorSpawnedHandle;
		TMap<FName, TSet<TWeakObjectPtr<AActor>>> TaggedActors;
	};

	TMap<FObjectKey, FWorldTagCacheEntry> WorldTagCache;
	FDelegateHandle WorldTearDownHandle;
	FDelegateHandle WorldCleanupHandle;
	FDelegateHandle LevelAddedHandle;

	bool IsCachedActorActiveInWorld(const AActor* Actor, const UWorld* World)
	{
		if (!IsValid(Actor) || Actor->IsActorBeingDestroyed() || Actor->GetWorld() != World) return false;
		const ULevel* Level = Actor->GetLevel();
		return Level && (!World->IsInitialized() || (Level->bIsVisible && !Level->bIsBeingRemoved) || Level->bIsAssociatingLevel || Level->bIsDisassociatingLevel);
	}

	void IndexActorInWorldCache(FWorldTagCacheEntry& CacheEntry, AActor* Actor)
	{
		if (!IsValid(Actor) || Actor->Tags.IsEmpty()) return;
		for (const FName& ActorTag : Actor->Tags)
		{
			if (TSet<TWeakObjectPtr<AActor>>* Bucket = CacheEntry.TaggedActors.Find(ActorTag)) Bucket->Add(Actor);
		}
	}

	void RemoveWorldTagCache(UWorld* World)
	{
		if (!World) return;
		const FObjectKey Key(World);
		if (FWorldTagCacheEntry* Entry = WorldTagCache.Find(Key))
		{
			if (Entry->ActorSpawnedHandle.IsValid()) World->RemoveOnActorSpawnedHandler(Entry->ActorSpawnedHandle);
			WorldTagCache.Remove(Key);
		}
	}

	void OnWorldTagCacheCleanup(UWorld* World, bool, bool)
	{
		RemoveWorldTagCache(World);
	}

	void OnWorldTagCacheLevelAdded(ULevel* Level, UWorld* World)
	{
		if (!Level || !World) return;
		if (FWorldTagCacheEntry* Entry = WorldTagCache.Find(FObjectKey(World)))
		{
			for (AActor* Actor : Level->Actors) IndexActorInWorldCache(*Entry, Actor);
		}
	}

	FWorldTagCacheEntry& GetOrCreateWorldTagCache(UWorld* World)
	{
		if (!WorldTearDownHandle.IsValid())
		{
			WorldTearDownHandle = FWorldDelegates::OnWorldBeginTearDown.AddStatic(&RemoveWorldTagCache);
			WorldCleanupHandle = FWorldDelegates::OnWorldCleanup.AddStatic(&OnWorldTagCacheCleanup);
			LevelAddedHandle = FWorldDelegates::LevelAddedToWorld.AddStatic(&OnWorldTagCacheLevelAdded);
		}
		const FObjectKey Key(World);
		if (FWorldTagCacheEntry* Existing = WorldTagCache.Find(Key)) return *Existing;

		FWorldTagCacheEntry& Entry = WorldTagCache.Add(Key);
		Entry.World = World;
		Entry.ActorSpawnedHandle = World->AddOnActorSpawnedHandler(FOnActorSpawned::FDelegate::CreateLambda([Key](AActor* Spawned)
		{
			if (FWorldTagCacheEntry* CacheEntry = WorldTagCache.Find(Key)) IndexActorInWorldCache(*CacheEntry, Spawned);
		}));
		return Entry;
	}
}

void ULCBlueprintLibrary::ClearWorldTagCache()
{
	if (WorldTearDownHandle.IsValid()) FWorldDelegates::OnWorldBeginTearDown.Remove(WorldTearDownHandle);
	if (WorldCleanupHandle.IsValid()) FWorldDelegates::OnWorldCleanup.Remove(WorldCleanupHandle);
	if (LevelAddedHandle.IsValid()) FWorldDelegates::LevelAddedToWorld.Remove(LevelAddedHandle);
	WorldTearDownHandle.Reset();
	WorldCleanupHandle.Reset();
	LevelAddedHandle.Reset();
	for (TPair<FObjectKey, FWorldTagCacheEntry>& Pair : WorldTagCache)
	{
		if (UWorld* World = Pair.Value.World.Get(); World && Pair.Value.ActorSpawnedHandle.IsValid())
		{
			World->RemoveOnActorSpawnedHandler(Pair.Value.ActorSpawnedHandle);
		}
	}
	WorldTagCache.Empty();
}

void ULCBlueprintLibrary::AddActorTag(AActor* Actor, FName Tag)
{
	if (!Actor || Tag.IsNone()) return;
	if (Actor->HasAnyFlags(RF_ClassDefaultObject | RF_ArchetypeObject | RF_NeedInitialization))
	{
		Actor->Tags.AddUnique(Tag);
		return;
	}
	check(IsInGameThread());
	if (!IsValid(Actor)) return;
	Actor->Tags.AddUnique(Tag);

	UWorld* World = Actor->GetWorld();
	if (!IsValid(World) || !World->IsGameWorld() || World->bIsTearingDown) return;
	if (FWorldTagCacheEntry* Entry = WorldTagCache.Find(FObjectKey(World)))
	{
		if (TSet<TWeakObjectPtr<AActor>>* Bucket = Entry->TaggedActors.Find(Tag)) Bucket->Add(Actor);
	}
}

TArray<AActor*> ULCBlueprintLibrary::FindActors(UWorld *World, FName Tag)
{
	check(IsInGameThread());

	TArray<AActor*> Actors;
	if (!IsValid(World) || World->bIsTearingDown) return Actors;
	if (Tag.IsNone())
	{
		UGameplayStatics::GetAllActorsOfClass(World, AActor::StaticClass(), Actors);
		return Actors;
	}
	if (!World->IsGameWorld())
	{
		UGameplayStatics::GetAllActorsWithTag(World, Tag, Actors);
		return Actors;
	}

	FWorldTagCacheEntry& Entry = GetOrCreateWorldTagCache(World);
	TSet<TWeakObjectPtr<AActor>>* Bucket = Entry.TaggedActors.Find(Tag);
	if (!Bucket)
	{
		UGameplayStatics::GetAllActorsWithTag(World, Tag, Actors);
		TSet<TWeakObjectPtr<AActor>>& NewBucket = Entry.TaggedActors.Add(Tag);
		NewBucket.Reserve(Actors.Num());
		for (AActor* Actor : Actors) if (IsValid(Actor)) NewBucket.Add(Actor);
		return Actors;
	}

	Actors.Reserve(Bucket->Num());
	for (auto It = Bucket->CreateIterator(); It; ++It)
	{
		AActor* Actor = It->Get();
		if (!IsCachedActorActiveInWorld(Actor, World) || !Actor->ActorHasTag(Tag)) It.RemoveCurrent();
		else Actors.Add(Actor);
	}
	return Actors;
}

TArray<FVector> ULCBlueprintLibrary::GetSplinePoints(const USplineComponent* SplineComponent, const FTransform& Frame)
{
	TArray<FVector> Points;
	if (!IsValid(SplineComponent)) return Points;
	const int32 NumPoints = SplineComponent->GetNumberOfSplinePoints();
	Points.Reserve(NumPoints);
	for (int32 i = 0; i < NumPoints; i++)
	{
		Points.Add(Frame.InverseTransformPosition(SplineComponent->GetLocationAtSplinePoint(i, ESplineCoordinateSpace::World)));
	}
	return Points;
}

TSet<TObjectPtr<USplineComponent>> ULCBlueprintLibrary::GetSplineComponents(const TSet<UObject*>& Actors)
{
	TSet<TObjectPtr<USplineComponent>> Result;
	for (const UObject* Object : Actors)
	{
		const AActor* Actor = Cast<AActor>(Object);
		if (!Actor) continue;

		TInlineComponentArray<USplineComponent*> SplineComponents(Actor);
		for (USplineComponent* SplineComponent : SplineComponents) Result.Add(SplineComponent);
	}
	return Result;
}

TSet<TObjectPtr<USplineComponent>> ULCBlueprintLibrary::FindSplineComponents(UWorld *World, bool bIsUserInitiated, FName Tag, FName ComponentTag)
{
	check(IsInGameThread());

	TSet<TObjectPtr<USplineComponent>> Result;

	bool bFound = false;
	
	for (auto& Actor : FindActors(World, Tag))
	{
		if (ComponentTag.IsNone())
		{
			TArray<USplineComponent*> SplineComponents;
			Actor->GetComponents<USplineComponent>(SplineComponents, true);

			for (auto &SplineComponent : SplineComponents)
				Result.Add(Cast<USplineComponent>(SplineComponent));
		}
		else
		{
			for (auto &SplineComponent : Actor->GetComponentsByTag(USplineComponent::StaticClass(), ComponentTag))
				Result.Add(Cast<USplineComponent>(SplineComponent));
		}
	}

	if (bIsUserInitiated && Result.Num() == 0)
	{
		LCReporter::ShowError(
			LOCTEXT("NoSplineComponentTagged", "Could not find spline components with the given tags.")
		);
	}
	
	return Result;
}

bool ULCBlueprintLibrary::FindPushOffset(TWeakObjectPtr<AActor> Actor, UPrimitiveComponent* TestComponent, FName RequiredPusherTag, int MaxSteps, double StepSize, FVector& OutOffset, bool bShowDebug)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("FindPushOffset");
	check(IsInGameThread());

	if (!Actor.IsValid() || !IsValid(TestComponent)) return false;
	UWorld* World = Actor->GetWorld();
	if (!IsValid(World)) return false;

	const FVector Origin = TestComponent->GetComponentLocation();
	const FQuat Rotation = TestComponent->GetComponentQuat();

	const FBoxSphereBounds LocalBounds = TestComponent->CalcBounds(FTransform::Identity);
	const FVector LocalCenter = Rotation.RotateVector(LocalBounds.Origin);
	FVector ShapeExtent = LocalBounds.BoxExtent;
	ShapeExtent.Z = FMath::Max(ShapeExtent.Z * 10.0, 2000.0);
	const FCollisionShape Shape = FCollisionShape::MakeBox(ShapeExtent);
	auto DrawShape = [&](const FVector& Loc, const FColor& Color)
	{
		if (!bShowDebug) return;
		DrawDebugBox(World, Loc + LocalCenter, LocalBounds.BoxExtent, Rotation, Color, false, 5.f, 0, 10.f);
	};

	const FVector InitialBoxCenter = Origin + LocalCenter;
	const FVector RotatedWorldExtent = FBox::BuildAABB(FVector::ZeroVector, ShapeExtent).TransformBy(FTransform(Rotation)).GetExtent();

	FComponentQueryParams QueryParams(SCENE_QUERY_STAT(FindPushOffset), Actor.Get());
	QueryParams.bTraceComplex = false;
	QueryParams.bSkipNarrowPhase = true;

	struct FPusherCandidate
	{
		UPrimitiveComponent* Comp = nullptr;
		FBox WorldBox = FBox(ForceInit);
	};

	auto CollectOverlaps = [&](const FCollisionShape& QueryShape, TArray<FPusherCandidate>& OutCandidates)
	{
		OutCandidates.Reset();
		TArray<FOverlapResult> Overlaps;
		World->OverlapMultiByChannel(Overlaps, InitialBoxCenter, Rotation, ECC_Visibility, QueryShape, QueryParams);
		TSet<UPrimitiveComponent*> Seen;
		OutCandidates.Reserve(Overlaps.Num());
		for (const FOverlapResult& Overlap : Overlaps)
		{
			UPrimitiveComponent* Comp = Overlap.GetComponent();
			if (!IsValid(Comp) || Comp->ComponentHasTag(NoPushComponentTag)) continue;
			if (!RequiredPusherTag.IsNone())
			{
				const AActor* Owner = Comp->GetOwner();
				if (!IsValid(Owner) || !Owner->ActorHasTag(RequiredPusherTag)) continue;
			}
			bool bAlreadySeen = false;
			Seen.Add(Comp, &bAlreadySeen);
			if (bAlreadySeen) continue;
			OutCandidates.Add({ Comp, Comp->Bounds.GetBox() });
		}
	};

	bool bInitialOverlap = false;
	{
		TRACE_CPUPROFILER_EVENT_SCOPE_STR("FindPushOffset::InitialOverlap");
		TArray<FPusherCandidate> InitialCandidates;
		CollectOverlaps(Shape, InitialCandidates);
		for (const FPusherCandidate& Cand : InitialCandidates)
		{
			if (Cand.Comp->OverlapComponent(InitialBoxCenter, Rotation, Shape))
			{
				bInitialOverlap = true;
				break;
			}
		}
	}

	DrawShape(Origin, bInitialOverlap ? FColor::Red : FColor::Green);
	if (!bInitialOverlap || MaxSteps <= 0 || StepSize <= 0.0) return false;

	const double MaxReach = static_cast<double>(MaxSteps) * StepSize;
	const FVector BroadExtent = ShapeExtent + FVector(MaxReach, MaxReach, 0.0);
	TArray<FPusherCandidate> PusherCandidates;
	{
		TRACE_CPUPROFILER_EVENT_SCOPE_STR("FindPushOffset::Broadphase");
		CollectOverlaps(FCollisionShape::MakeBox(BroadExtent), PusherCandidates);
	}

	auto HasCandidateOverlap = [&](const FVector& TestLocation) -> bool
	{
		TRACE_CPUPROFILER_EVENT_SCOPE_STR("FindPushOffset::CandidateOverlap");
		const FVector BoxCenter = TestLocation + LocalCenter;
		const FBox CandidateAABB = FBox::BuildAABB(BoxCenter, RotatedWorldExtent);
		for (const FPusherCandidate& Cand : PusherCandidates)
		{
			if (!CandidateAABB.Intersect(Cand.WorldBox)) continue;
			if (Cand.Comp->OverlapComponent(BoxCenter, Rotation, Shape)) return true;
		}
		return false;
	};

	static const FVector2D Directions[] =
	{
		{ 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 },
		{ 0.7071f,  0.7071f }, { 0.7071f, -0.7071f },
		{ -0.7071f, 0.7071f }, { -0.7071f, -0.7071f }
	};

	const FQuat Tilt = FQuat::FindBetweenNormals(FVector::UpVector, Rotation.GetUpVector());

	for (int Step = 1; Step <= MaxSteps; Step++)
	{
		for (const FVector2D& D2 : Directions)
		{
			const FVector Dir = Tilt.RotateVector(FVector(D2.X, D2.Y, 0));
			const FVector Candidate = Origin + Dir * (StepSize * Step);
			const bool bCandidateOverlap = HasCandidateOverlap(Candidate);
			DrawShape(Candidate, bCandidateOverlap ? FColor::Red : FColor::Green);

			if (!bCandidateOverlap)
			{
				OutOffset = Dir * (StepSize * Step);
				return true;
			}
		}
	}

	return false;
}

#if WITH_EDITOR

void ULCBlueprintLibrary::SetFolderPath2(AActor* Actor, FName FolderPathOverride, FName FolderPath)
{
	if (!IsValid(Actor)) return;

	if (!FolderPathOverride.IsNone())
	{
		Actor->SetFolderPath(FolderPathOverride);
	}
	else if (!FolderPath.IsNone())
	{
		Actor->SetFolderPath(FolderPath);
	}
}

bool ULCBlueprintLibrary::HasActor(UWorld &World, FFolder InFolder)
{
	FFolder RootObject = InFolder.GetRootObject();
	for (FActorIterator ActorIt(&World); ActorIt; ++ActorIt)
	{
		AActor* CurrentActor = *ActorIt;
		if (!IsValid(CurrentActor)) continue;
		FFolder Folder = CurrentActor->GetFolder();

		while (Folder != RootObject)
		{
			if (Folder == InFolder) return true;
			Folder = Folder.GetParent();
		}
	}

	return false;
}

void ULCBlueprintLibrary::DeleteFolder(UWorld &World, FFolder Folder)
{
	if (Folder != Folder.GetRootObject() && !HasActor(World, Folder))
	{
		FScopedTransaction Transaction(NSLOCTEXT("LandscapeCombinator", "DeleteFolder", "Delete Folder"));
		FActorFolders::Get().DeleteFolder(World, Folder);
		FFolder Parent = Folder.GetParent();
		if (Parent != Folder.GetRootObject()) DeleteFolder(World, Parent);
	}
}

#endif

#undef LOCTEXT_NAMESPACE
