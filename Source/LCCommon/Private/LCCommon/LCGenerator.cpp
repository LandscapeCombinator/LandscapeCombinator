// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#include "LCCommon/LCGenerator.h"
#include "LCCommon/LCBlueprintLibrary.h"
#include "LCCommon/LCGenerationSource.h"
#include "LCCommon/LogLCCommon.h"
#include "Coordinates/LevelCoordinates.h"
#include "ConcurrencyHelpers/Concurrency.h"
#include "HAL/ThreadManager.h"
#include "Algo/Sort.h"
#include "Kismet/GameplayStatics.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"

#if WITH_EDITOR
#include "Editor.h"
#include "Editor/EditorEngine.h"
#include "EditorActorFolders.h"
#include "Subsystems/EditorActorSubsystem.h"
#endif

#define LOCTEXT_NAMESPACE "FActorGeneratorModule"

std::atomic<uint64> ILCGenerator::GlobalGenerationVersion{ 1 };

void ILCGenerator::GenerateFromGameThread(FName SpawnedActorsPath, bool bIsUserInitiated, TFunction<void(bool)> OnComplete, bool bNearestOnly)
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

void ILCGenerator::CancelGeneration()
{
	Concurrency::SetCancelRequested(true);
}

EGeneratorStatus ILCGenerator::FailedStatus() const
{
	return Concurrency::IsCancelRequested() ? EGeneratorStatus::Idle : EGeneratorStatus::Error;
}

void ILCGenerator::ResetCancelIfIdle() const
{
	if (CurrentStatus != EGeneratorStatus::Generating) Concurrency::SetCancelRequested(false);
}

void ILCGenerator::GenerationFinished(bool bSuccess)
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

static bool GetPositions(const ULCPositionBasedGeneration* PBG, TArray<FLCGenerationPosition>& OutPositions, FText& OutError)
{
	UWorld* World = PBG->GetWorld();
	UGlobalCoordinates* GlobalCoordinates = ALevelCoordinates::GetGlobalCoordinatesFor(PBG->GetOwner(), false);
	if (!World || !IsValid(GlobalCoordinates))
	{
		OutError = LOCTEXT("NoGlobalCoordinates", "You must add a Level Coordinates actor before using Position Based Generation");
		return false;
	}

	FVector Location(0, 0, 0);
	if (PBG->bUsePlayerPosition && (ULCBlueprintLibrary::GetFirstPlayerPosition(World, Location) || ULCBlueprintLibrary::GetEditorViewClientPosition(Location)))
	{
		FLCGenerationPosition& Position = OutPositions.AddDefaulted_GetRef();
		if (!GlobalCoordinates->GetLonLatAltFromWorld(Location, Position.Longitude, Position.Latitude, Position.AltitudeCm)) return false;
	}

	const ULCGenerationSourceRegistry* Registry = PBG->bUseRegisteredSources ? World->GetSubsystem<ULCGenerationSourceRegistry>() : nullptr;
	if (Registry) OutPositions.Append(Registry->GetPositions());

	if (OutPositions.IsEmpty() && PBG->bUsePlayerPosition)
	{
		OutError = LOCTEXT("NoPosition", "Could not get a generation position (player or registered source)");
		return false;
	}
	return true;
}

static TArray<FTile> GetTilesAround(const FTile& Center, int Distance, bool bGeodeticTiles)
{
	const int NumColumns = 1 << Center.Zoom;
	const int NumRows = FTile::NumRows(Center.Zoom, bGeodeticTiles);

	TArray<FTile> Tiles;
	for (int X = Center.X - Distance; X <= Center.X + Distance; X++)
		for (int Y = FMath::Max(Center.Y - Distance, 0); Y <= FMath::Min(Center.Y + Distance, NumRows - 1); Y++)
			Tiles.Add(FTile(Center.Zoom, (X % NumColumns + NumColumns) % NumColumns, Y));
	return Tiles;
}

static double GetGroundAltitudeCm(const ULCPositionBasedGeneration* PBG, const FLCGenerationPosition& Position)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("GetGroundAltitudeCm");
	UWorld* World = PBG->GetWorld();
	if (!IsValid(World)) return 0;
	UGlobalCoordinates* GlobalCoordinates = ALevelCoordinates::GetGlobalCoordinatesFor(PBG->GetOwner(), false);
	if (!UGlobalCoordinates::IsSphere(GlobalCoordinates)) return 0;

	struct FFrameEntry
	{
		TWeakObjectPtr<UWorld> World;
		TWeakObjectPtr<UGlobalCoordinates> Coordinates;
		FName GroundTag;
		double Longitude;
		double Latitude;
		double AltitudeCm;
	};
	static uint64 CachedFrame = MAX_uint64;
	static uint64 CachedVersion = MAX_uint64;
	static TArray<FFrameEntry> FrameCache;
	if (IsInGameThread())
	{
		const uint64 GenVersion = ILCGenerator::GetGlobalGenerationVersion();
		if (CachedFrame != GFrameCounter || CachedVersion != GenVersion)
		{
			CachedFrame = GFrameCounter;
			CachedVersion = GenVersion;
			FrameCache.Reset();
		}
		for (const FFrameEntry& Entry : FrameCache)
		{
			if (Entry.World.Get() == World && Entry.Coordinates.Get() == GlobalCoordinates && Entry.GroundTag == PBG->GroundTag && Entry.Longitude == Position.Longitude && Entry.Latitude == Position.Latitude)
			{
				return Entry.AltitudeCm;
			}
		}
	}

	const double RayHalfLengthCm = 10000000.0;
	const FVector Surface = GlobalCoordinates->ToWorld(Position.Longitude, Position.Latitude, 0);
	const FVector Ray = GlobalCoordinates->Up(Surface) * RayHalfLengthCm;

	FHitResult Ground;
	const double ResultCm = ULCBlueprintLibrary::TraceActorWithTag(World, Surface + Ray, Surface - Ray, PBG->GroundTag, Ground) ? RayHalfLengthCm - Ground.Distance : 0;
	if (IsInGameThread()) FrameCache.Add({ World, GlobalCoordinates, PBG->GroundTag, Position.Longitude, Position.Latitude, ResultCm });
	return ResultCm;
}

static void AddTilesForPositions(const ULCPositionBasedGeneration* PBG, const TArray<FLCGenerationPosition>& Positions, TSet<FTile>& OutTiles)
{
	const bool bFromGround = !PBG->GroundTag.IsNone() && (PBG->MinGenerationAltitudeKm > 0 || PBG->MaxGenerationAltitudeKm > 0);
	for (const FLCGenerationPosition& Position : Positions)
	{
		const double AltitudeKm = (Position.AltitudeCm - (bFromGround ? GetGroundAltitudeCm(PBG, Position) : 0.0)) / 100000.0;
		if (PBG->MaxGenerationAltitudeKm > 0 && AltitudeKm > PBG->MaxGenerationAltitudeKm) continue;
		if (PBG->MinGenerationAltitudeKm > 0 && AltitudeKm < PBG->MinGenerationAltitudeKm) continue;
		OutTiles.Append(GetTilesAround(FTile::At(PBG->ZoomLevel, Position.Longitude, Position.Latitude, PBG->bGeodeticTiles), PBG->GenerateAllTilesAtDistance, PBG->bGeodeticTiles));
	}
}

static bool GetWantedTiles(const ULCPositionBasedGeneration* PBG, TSet<FTile>& OutTiles, TArray<FLCGenerationPosition>& Positions, FText& OutError)
{
	if (!GetPositions(PBG, Positions, OutError)) return false;
	AddTilesForPositions(PBG, Positions, OutTiles);
	return true;
}

static FVector4d TileArea(const FTile& Tile, bool bGeodeticTiles)
{
	return FTile::Bounds(Tile.Zoom, Tile.X, Tile.X, Tile.Y, Tile.Y, bGeodeticTiles);
}

static const FVector4d WholeWorld(-180, 180, -90, 90);

static bool Overlaps(const FVector4d& A, const FVector4d& B)
{
	return A.X < B.Y && B.X < A.Y && A.Z < B.W && B.Z < A.W;
}

static bool HasUnreadyDependencies(const TArray<TWeakObjectPtr<AActor>>& Dependencies)
{
	TArray<FVector4d> Unready;
	for (const TWeakObjectPtr<AActor>& Dependency : Dependencies)
	{
		if (ILCGenerator* G = Cast<ILCGenerator>(Dependency.Get()))
		{
			G->GetUnreadyAreas(Unready, nullptr);
			if (!Unready.IsEmpty()) return true;
		}
	}
	return false;
}

static TArray<FTile> GetMissingTiles(
	ULCPositionBasedGeneration* PBG,
	const TSet<FTile>& WantedTiles,
	const TArray<TWeakObjectPtr<AActor>>* Dependencies = nullptr,
	const TArray<FLCGenerationPosition>* Positions = nullptr)
{
	TArray<FTile> Missing;
	PBG->NumWaitingTiles = 0;
	PBG->WaitingFor.Reset();
	TOptional<TArray<TPair<AActor*, TArray<FVector4d>>>> UnreadyByDep;
	for (const FTile& Tile : WantedTiles)
	{
		if (PBG->GeneratedTiles.Contains(Tile)) continue;
		if (Dependencies && !Dependencies->IsEmpty())
		{
			if (!UnreadyByDep.IsSet())
			{
				UnreadyByDep.Emplace();
				for (const TWeakObjectPtr<AActor>& Dependency : *Dependencies)
				{
					ILCGenerator* G = Cast<ILCGenerator>(Dependency.Get());
					if (!G) continue;
					TArray<FVector4d> Areas;
					G->GetUnreadyAreas(Areas, Positions);
					if (!Areas.IsEmpty()) UnreadyByDep->Emplace(Dependency.Get(), MoveTemp(Areas));
				}
			}
			const FVector4d Area = TileArea(Tile, PBG->bGeodeticTiles);
			AActor* Blocker = nullptr;
			for (const TPair<AActor*, TArray<FVector4d>>& Entry : *UnreadyByDep)
			{
				if (Entry.Value.ContainsByPredicate([&Area](const FVector4d& Unready) { return Overlaps(Area, Unready); }))
				{
					Blocker = Entry.Key;
					break;
				}
			}
			if (Blocker)
			{
				PBG->NumWaitingTiles++;
				if (!PBG->WaitingFor.IsValid()) PBG->WaitingFor = Blocker;
				continue;
			}
		}
		Missing.Add(Tile);
	}
	return Missing;
}

static void SortByDistance(TArray<FTile>& Tiles, const TArray<FLCGenerationPosition>& Positions, bool bGeodeticTiles)
{
	TArray<TPair<double, FTile>> Sorted;
	for (const FTile& Tile : Tiles)
	{
		const FVector4d Area = TileArea(Tile, bGeodeticTiles);
		const FVector2d Center((Area.X + Area.Y) / 2, (Area.Z + Area.W) / 2);
		double Distance = DBL_MAX;
		for (const FLCGenerationPosition& Position : Positions)
		{
			const double DX = FMath::Abs(Center.X - Position.Longitude);
			const double Scale = FMath::Cos(FMath::DegreesToRadians(Position.Latitude));
			Distance = FMath::Min(Distance, FMath::Square(Scale * FMath::Min(DX, 360 - DX)) + FMath::Square(Center.Y - Position.Latitude));
		}
		Sorted.Emplace(Distance, Tile);
	}
	Algo::SortBy(Sorted, &TPair<double, FTile>::Key);
	for (int32 i = 0; i < Tiles.Num(); i++) Tiles[i] = Sorted[i].Value;
}

static void GetTileBounds(const TArray<FTile>& Tiles, FIntPoint& OutMin, FIntPoint& OutMax)
{
	OutMin = FIntPoint(MAX_int32, MAX_int32);
	OutMax = FIntPoint(MIN_int32, MIN_int32);
	for (const FTile& Tile : Tiles)
	{
		OutMin = OutMin.ComponentMin(FIntPoint(Tile.X, Tile.Y));
		OutMax = OutMax.ComponentMax(FIntPoint(Tile.X, Tile.Y));
	}
}

static FString DescribeTiles(int Zoom, FIntPoint Min, FIntPoint Max)
{
	if (Min == Max) return FString::Printf(TEXT("Tile (%d, %d, %d)"), Zoom, Min.X, Min.Y);
	return FString::Printf(TEXT("Tiles from (%d, %d, %d) to (%d, %d, %d)"), Zoom, Min.X, Min.Y, Zoom, Max.X, Max.Y);
}

static bool MarkTilesGenerated(TWeakObjectPtr<AActor> WeakSelf, TWeakObjectPtr<ULCPositionBasedGeneration> WeakPBG, const TArray<FTile>& Tiles, const TArray<TSoftObjectPtr<UObject>>& Objects = {})
{
	return Concurrency::RunOnGameThreadAndWait([WeakSelf, WeakPBG, Tiles, Objects]() {
		if (!WeakSelf.IsValid() || !WeakPBG.IsValid()) return false;
		WeakSelf->Modify();
		WeakPBG->Modify();
		for (const FTile& Tile : Tiles)
		{
			FTileRecord& Record = WeakPBG->GeneratedTiles.FindOrAdd(Tile);
			Record.Objects = Objects;
			WeakPBG->PendingTiles.Remove(Tile);
		}
		if (!Objects.IsEmpty())
		{
			WeakPBG->OnTilesGenerated.Broadcast(Objects);
		}
		ILCGenerator::BumpGlobalGenerationVersion();
		return true;
	});
}

static bool HasEvictableTiles(const ULCPositionBasedGeneration* PBG, const TSet<FTile>& WantedTiles)
{
	if (PBG->MaxTiles <= 0 || PBG->GeneratedTiles.Num() <= PBG->MaxTiles) return false;
	for (const TPair<FTile, FTileRecord>& Record : PBG->GeneratedTiles)
	{
		if (!WantedTiles.Contains(Record.Key)) return true;
	}
	return false;
}

static void EvictFarthestTiles(const ILCGenerator* Source, ULCPositionBasedGeneration* PBG, const TSet<FTile>& WantedTiles, const TArray<FLCGenerationPosition>& Positions)
{
	const int32 NumExcess = PBG->GeneratedTiles.Num() - PBG->MaxTiles;
	if (PBG->MaxTiles <= 0 || NumExcess <= 0) return;

	TArray<FTile> Tiles;
	for (const TPair<FTile, FTileRecord>& Record : PBG->GeneratedTiles)
	{
		if (!WantedTiles.Contains(Record.Key)) Tiles.Add(Record.Key);
	}
	if (Tiles.IsEmpty()) return;

	SortByDistance(Tiles, Positions, PBG->bGeodeticTiles);
	Tiles.RemoveAt(0, FMath::Max(0, Tiles.Num() - NumExcess));

	const TSet<UObject*> Objects = PBG->EvictTiles(Tiles);
	if (Objects.IsEmpty()) return;

	TArray<AActor*> Generators;
	UGameplayStatics::GetAllActorsWithInterface(PBG, ULCGenerator::StaticClass(), Generators);
	for (AActor* Actor : Generators)
	{
		if (ILCGenerator* Generator = Cast<ILCGenerator>(Actor)) Generator->OnObjectsEvicted(Source, Objects);
	}
	ILCGenerator::DestroyObjects(Objects.Array());
}

FLCGenerationJob ILCGenerator::PrepareGeneration(FName SpawnedActorsPathOverride, bool bIsUserInitiated)
{
	return [this, WeakSelf = Self, SpawnedActorsPathOverride, bIsUserInitiated](TArray<TSoftObjectPtr<UObject>>& OutObjects)
	{
		auto Snapshot = [this, WeakSelf]()
		{
			TSet<TSoftObjectPtr<UObject>> Result;
			Concurrency::RunOnGameThreadAndWait([this, WeakSelf, &Result]() {
				if (!WeakSelf.IsValid()) return false;
				for (UObject* Object : GetGeneratedObjects())
				{
					if (IsValid(Object)) Result.Add(TSoftObjectPtr<UObject>(Object));
				}
				return true;
			});
			return Result;
		};

		const TSet<TSoftObjectPtr<UObject>> Before = Snapshot();
		const bool bSuccess = WeakSelf.IsValid() && OnGenerate(SpawnedActorsPathOverride, bIsUserInitiated);
		for (const TSoftObjectPtr<UObject>& Object : Snapshot())
		{
			if (!Before.Contains(Object)) OutObjects.Add(Object);
		}
		return bSuccess;
	};
}

TFunction<bool()> ILCGenerator::PrepareTiles(TWeakObjectPtr<ULCPositionBasedGeneration> WeakPBG, const TArray<FTile>& Tiles, FName SpawnedActorsPath, bool bIsUserInitiated)
{
	FIntPoint Min, Max;
	GetTileBounds(Tiles, Min, Max);
	const int Zoom = Tiles[0].Zoom;
	const FString Description = DescribeTiles(Zoom, Min, Max);

	const bool bConfigured = Concurrency::RunOnGameThreadAndWait([&]() {
		if (!Self.IsValid()) return false;
		if (ConfigureForTiles(Zoom, Min.X, Max.X, Min.Y, Max.Y)) return true;
		UE_LOG(LogLCCommon, Error, TEXT("Failed to configure for %s"), *Description);
		return false;
	});
	if (!bConfigured) return nullptr;

	if (!bIsUserInitiated && IsTileOutsideCoverage())
	{
		UE_LOG(LogLCCommon, Log, TEXT("Skipping %s, outside of the source coverage"), *Description);
		MarkTilesGenerated(Self, WeakPBG, Tiles);
		return []() { return true; };
	}

	FLCGenerationJob Job;
	const bool bPrepared = Concurrency::RunOnGameThreadAndWait([&]() {
		if (!Self.IsValid()) return false;
		Job = PrepareGeneration(SpawnedActorsPath, bIsUserInitiated);
		if (!Job) UE_LOG(LogLCCommon, Error, TEXT("Failed to prepare %s"), *Description);
		return bool(Job);
	});
	if (!bPrepared) return nullptr;

	return [WeakSelf = Self, WeakPBG, Tiles, Description, Job]()
	{
		UE_LOG(LogLCCommon, Log, TEXT("Generating %s"), *Description);
		TArray<TSoftObjectPtr<UObject>> NewObjects;
		if (!Job(NewObjects))
		{
			UE_LOG(LogLCCommon, Error, TEXT("Failed to generate %s"), *Description);
			return false;
		}

		UE_LOG(LogLCCommon, Log, TEXT("Finished generating %s"), *Description);
		if (!MarkTilesGenerated(WeakSelf, WeakPBG, Tiles, NewObjects))
		{
			UE_LOG(LogLCCommon, Warning, TEXT("Generated %s, but failed to persist the GeneratedTiles cache (actor/component no longer valid)."), *Description);
		}
		return true;
	};
}

ULCPositionBasedGeneration* ILCGenerator::GetPositionBasedGeneration() const
{
	const AActor* Actor = Cast<AActor>(this);
	ULCPositionBasedGeneration* PBG = IsValid(Actor) ? Actor->FindComponentByClass<ULCPositionBasedGeneration>() : nullptr;
	return IsValid(PBG) && PBG->bEnablePositionBasedGeneration ? PBG : nullptr;
}

bool ILCGenerator::NeedsGeneration()
{
	ULCPositionBasedGeneration* PBG = GetPositionBasedGeneration();
	if (!PBG) return HasStaleOutput() && !HasUnreadyDependencies(Dependencies);

	TSet<FTile> WantedTiles;
	TArray<FLCGenerationPosition> Positions;
	FText Error;
	if (!GetWantedTiles(PBG, WantedTiles, Positions, Error)) return true;
	return !GetMissingTiles(PBG, WantedTiles, &Dependencies, &Positions).IsEmpty() || HasEvictableTiles(PBG, WantedTiles);
}

uint32 ILCGenerator::GetDependenciesGenerationCount() const
{
	uint32 Count = 0;
	for (const TWeakObjectPtr<AActor>& Dependency : Dependencies)
	{
		if (const ILCGenerator* G = Cast<ILCGenerator>(Dependency.Get())) Count += G->GetGenerationCount();
	}
	return Count;
}

bool ILCGenerator::HasStaleOutput() const
{
	return CurrentStatus == EGeneratorStatus::Idle || GetDependenciesGenerationCount() != LastDependenciesGenerationCount;
}

void ILCGenerator::GenerateInBackground()
{
	if (CurrentStatus == EGeneratorStatus::Generating) return;
	if (!NeedsGeneration())
	{
		const uint64 Version = GlobalGenerationVersion.load(std::memory_order_relaxed);
		if (LastRefreshGlobalVersion != Version)
		{
			if (RefreshGeneratedTiles_GameThread(false)) LastRefreshGlobalVersion = Version;
		}
		return;
	}
	CurrentStatus = EGeneratorStatus::Generating;
	GenerateFromGameThread(FName(), false, nullptr, true);
}

void ILCGenerator::GetUnreadyAreas(TArray<FVector4d>& OutAreas, const TArray<FLCGenerationPosition>* ExtraPositions)
{
	ULCPositionBasedGeneration* PBG = GetPositionBasedGeneration();
	if (!PBG)
	{
		if (CurrentStatus == EGeneratorStatus::Generating || HasStaleOutput()) OutAreas.Add(WholeWorld);
		return;
	}

	TSet<FTile> WantedTiles;
	TArray<FLCGenerationPosition> Positions;
	FText Error;
	if (!GetWantedTiles(PBG, WantedTiles, Positions, Error))
	{
		OutAreas.Add(WholeWorld);
		return;
	}
	if (ExtraPositions) AddTilesForPositions(PBG, *ExtraPositions, WantedTiles);
	for (const FTile& Tile : WantedTiles)
	{
		if (!PBG->GeneratedTiles.Contains(Tile)) OutAreas.Add(TileArea(Tile, PBG->bGeodeticTiles));
	}
}

bool ILCGenerator::Generate(FName SpawnedActorsPath, bool bIsUserInitiated, bool bNearestOnly)
{
	if (IsInGameThread())
	{
		LCReporter::ShowError(LOCTEXT("GenerateGameThread", "ILCGenerator::Generate cannot be called from the game thread. Use ILCGenerator::GenerateFromGameThread instead."));
		return false;
	}

	Self = Cast<AActor>(this);
	if (!Self.IsValid()) return false;

	ResetCancelIfIdle();
	CurrentStatus = EGeneratorStatus::Generating;

	TWeakObjectPtr<ULCPositionBasedGeneration> WeakPBG;
	TSet<FTile> WantedTiles;
	TArray<FTile> MissingTiles;
	TArray<FLCGenerationPosition> Positions;
	FText Error;
	bool bFoundTiles = false;
	bool bGroupFirstTiles = false;
	bool bWaiting = false;
	bool bHasEvictable = false;
	bool bPositionBased = false;
	uint32 DepGenCount = 0;

	const TWeakObjectPtr<AActor> WeakSelf = Self;
	auto Finish = [this, WeakSelf, &bPositionBased, &DepGenCount, &MissingTiles](bool bSuccess)
	{
		if (!WeakSelf.IsValid()) return false;
		const EGeneratorStatus NextStatus = bSuccess ? EGeneratorStatus::Success : FailedStatus();
		if (!bPositionBased && NextStatus != EGeneratorStatus::Idle) LastDependenciesGenerationCount = DepGenCount;
		if (bSuccess)
		{
			if (!bPositionBased || !MissingTiles.IsEmpty()) GenerationCount++;
			if (!bPositionBased) BumpGlobalGenerationVersion();
		}
		CurrentStatus = NextStatus;
		GenerationFinished(bSuccess);
		return bSuccess;
	};

	if (!Concurrency::RunOnGameThreadAndWait([&]() {
		if (!WeakSelf.IsValid()) return false;
		ULCPositionBasedGeneration* PBG = GetPositionBasedGeneration();
		if (!PBG)
		{
			DepGenCount = GetDependenciesGenerationCount();
			return true;
		}
		bPositionBased = true;
		WeakPBG = PBG;
		bGroupFirstTiles = PBG->bGroupFirstTiles;
		bGeodeticTiles = PBG->bGeodeticTiles;
		bFoundTiles = GetWantedTiles(PBG, WantedTiles, Positions, Error);
		MissingTiles = GetMissingTiles(PBG, WantedTiles, bIsUserInitiated ? nullptr : &Dependencies, &Positions);
		bWaiting = PBG->NumWaitingTiles > 0;
		bHasEvictable = HasEvictableTiles(PBG, WantedTiles);
		SortByDistance(MissingTiles, Positions, PBG->bGeodeticTiles);
		PBG->PendingTiles = TSet<FTile>(MissingTiles);
		return true;
	}))
	{
		return Finish(false);
	}

	if (!WeakSelf.IsValid()) return false;

	if (bPositionBased)
	{
		if (!bFoundTiles)
		{
			if (!Error.IsEmpty()) LCReporter::ShowError(Error);
			CurrentStatus = FailedStatus();
			return false;
		}

		if ((WantedTiles.IsEmpty() || (MissingTiles.IsEmpty() && bWaiting)) && !bHasEvictable)
		{
			CurrentStatus = EGeneratorStatus::Idle;
			return true;
		}
		if (WantedTiles.IsEmpty() || (MissingTiles.IsEmpty() && bWaiting))
		{
			Concurrency::RunOnGameThreadAndWait([this, WeakSelf, WeakPBG, WantedTiles, Positions, bIsUserInitiated]() {
				if (!WeakSelf.IsValid() || !WeakPBG.IsValid()) return false;
				EvictFarthestTiles(this, WeakPBG.Get(), WantedTiles, Positions);
				const uint64 Version = GlobalGenerationVersion.load(std::memory_order_relaxed);
				if (RefreshGeneratedTiles_GameThread(bIsUserInitiated)) LastRefreshGlobalVersion = Version;
				return true;
			});
			CurrentStatus = EGeneratorStatus::Idle;
			return true;
		}

		FIntPoint Min, Max;
		GetTileBounds(MissingTiles.IsEmpty() ? WantedTiles.Array() : MissingTiles, Min, Max);

		TArray<TArray<FTile>> Batches;
		if (MissingTiles.IsEmpty())
		{
			UE_LOG(LogLCCommon, Log, TEXT("%s: already generated"), *DescribeTiles(WantedTiles.Array()[0].Zoom, Min, Max));
		}
		else if (bGroupFirstTiles && MissingTiles.Num() == (Max.X - Min.X + 1) * (Max.Y - Min.Y + 1))
		{
			Batches.Add(MissingTiles);
		}
		else
		{
			for (const FTile& Tile : MissingTiles) Batches.Add({ Tile });
		}

		const bool bConcurrent = SupportsConcurrentGeneration();
		const bool bOneBatch = bNearestOnly && !bConcurrent;
		bool bSuccess = true;
		TArray<TFunction<bool()>> ConcurrentRuns;
		for (const TArray<FTile>& Batch : Batches)
		{
			if (Concurrency::IsCancelRequested() || !WeakSelf.IsValid())
			{
				bSuccess = false;
				break;
			}

			TFunction<bool()> Run = PrepareTiles(WeakPBG, Batch, SpawnedActorsPath, bIsUserInitiated);
			if (!Run) bSuccess = false;
			else if (bConcurrent) ConcurrentRuns.Add(MoveTemp(Run));
			else if (!Run()) bSuccess = false;
			else if (bOneBatch) break;
		}
		if (!Concurrency::RunManyAndWait<TFunction<bool()>>(ConcurrentRuns, [](TFunction<bool()> Run) { return Run(); })) bSuccess = false;

		Concurrency::RunOnGameThreadAndWait([this, WeakSelf = Self, WeakPBG, WantedTiles, Positions]() {
			if (!WeakSelf.IsValid() || !WeakPBG.IsValid()) return false;
			EvictFarthestTiles(this, WeakPBG.Get(), WantedTiles, Positions);
			return true;
		});

		if (!Concurrency::RunOnGameThreadAndWait([this, WeakSelf, bIsUserInitiated]() {
			if (!WeakSelf.IsValid()) return false;
			const uint64 Version = GlobalGenerationVersion.load(std::memory_order_relaxed);
			if (!RefreshGeneratedTiles_GameThread(bIsUserInitiated)) return false;
			LastRefreshGlobalVersion = Version;
			return true;
		}))
		{
			bSuccess = false;
		}

		return Finish(bSuccess);
	}

	return Finish(OnGenerate(SpawnedActorsPath, bIsUserInitiated));
}

bool ILCGenerator::DeleteGeneratedObjects(bool bSkipPrompt)
{
	return Concurrency::RunOnGameThreadAndWait([this, bSkipPrompt]() {
		return DeleteGeneratedObjects_GameThread(bSkipPrompt);
	});
}

bool ILCGenerator::DeleteGeneratedObjects_GameThread(bool bSkipPrompt)
{
	Self = Cast<AActor>(this);
	if (!Self.IsValid()) return false;
	Self->Modify();

	ULCPositionBasedGeneration *PositionBasedGeneration = Self->FindComponentByClass<ULCPositionBasedGeneration>();
	if (IsValid(PositionBasedGeneration))
	{
		PositionBasedGeneration->ClearGeneratedTilesCache();
	}

	TArray<UObject*> GeneratedObjects = GetGeneratedObjects();

	if (GeneratedObjects.Num() == 0)
	{
		if (CurrentStatus != EGeneratorStatus::Generating) ResetGeneratorStatus();
		return true;
	}

	UE_LOG(LogLCCommon, Log, TEXT("There are %d object(s) to delete"), GeneratedObjects.Num());
	if (!bSkipPrompt)
	{
		FString ObjectsString;
		for (UObject* Object : GeneratedObjects)
		{
			if (IsValid(Object)) ObjectsString += Object->GetName() + "\n";
			else
			{
				UE_LOG(LogLCCommon, Warning, TEXT("Skipping delete invalid object"));
			}
		}

		if (!ObjectsString.Replace(TEXT("\n"), TEXT("")).Replace(TEXT("  "), TEXT("")).IsEmpty())
		{
			if (!LCReporter::ShowMessage(
				FText::Format(
					LOCTEXT("ILCGenerator::DeleteGeneratedObjects",
						"The following objects will be deleted:\n{0}\nContinue?"),
					FText::FromString(ObjectsString)
				),
				"SuppressConfirmCleanup",
				LOCTEXT("ConfirmCleanup", "Confirm Cleanup")
			))
			{
				return false;
			}
		}
	}

	TArray<TSoftObjectPtr<UObject>> Destroyed;
	for (UObject* Object : GeneratedObjects)
	{
		if (IsValid(Object)) Destroyed.Add(TSoftObjectPtr<UObject>(Object));
	}
	if (IsValid(PositionBasedGeneration) && !Destroyed.IsEmpty()) PositionBasedGeneration->OnTilesDestroyed.Broadcast(Destroyed);

	DestroyObjects(GeneratedObjects);
	BumpGlobalGenerationVersion();
	LastRefreshGlobalVersion = 0;

	if (CurrentStatus != EGeneratorStatus::Generating) ResetGeneratorStatus();
	return true;
}

void ILCGenerator::DestroyObjects(const TArray<UObject*>& Objects)
{
	for (UObject* Object: Objects)
	{
		if (AActor *Actor = Cast<AActor>(Object))
		{
			UE_LOG(LogLCCommon, Log, TEXT("DestroyObjects: destroying %s (%s)"),
				*Actor->GetActorNameOrLabel(), *Actor->GetClass()->GetName());
	#if WITH_EDITOR
			UWorld *World = Actor->GetWorld();
			FFolder Folder = Actor->GetFolder();
	#endif
			bool bDestroyed = Actor->Destroy();
			UE_LOG(LogLCCommon, Log, TEXT("DestroyObjects: Destroy() returned %s for %s"),
				bDestroyed ? TEXT("true") : TEXT("false"), *Actor->GetActorNameOrLabel());
	#if WITH_EDITOR
			if (World) ULCBlueprintLibrary::DeleteFolder(*World, Folder);
	#endif
		}
		else if (UActorComponent *Component = Cast<UActorComponent>(Object))
		{
			UE_LOG(LogLCCommon, Log, TEXT("DestroyObjects: destroying component %s"), *Component->GetName());
			Component->DestroyComponent();
		}
		else if (IsValid(Object))
		{
			Object->MarkAsGarbage();
		}
		else
		{
			UE_LOG(LogLCCommon, Warning, TEXT("DestroyObjects: skipped a null/invalid entry in GeneratedObjects"));
		}
	}
}

#if WITH_EDITOR

void ILCGenerator::ChangeRootPath(FName FromRootPath, FName ToRootPath)
{
	TArray<UObject*> GeneratedObjects = GetGeneratedObjects();
	for (auto Object : GeneratedObjects)
	{
		if (AActor *Actor = Cast<AActor>(Object))
		{
			FName CurrentPath = Actor->GetFolderPath();
			if (CurrentPath.ToString().StartsWith(FromRootPath.ToString()))
			{
				FName NewPath = FName(CurrentPath.ToString().Replace(*FromRootPath.ToString(), *ToRootPath.ToString()));
				Actor->SetFolderPath(NewPath);
			}
		}
	}
}

AActor* ILCGenerator::Duplicate(FName FromName, FName ToName)
{
	return GEditor->GetEditorSubsystem<UEditorActorSubsystem>()->DuplicateActor(Cast<AActor>(this));
}

#endif

#undef LOCTEXT_NAMESPACE
