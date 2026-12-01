// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#include "LCCommon/LCGenerator.h"
#include "LCCommon/LCBlueprintLibrary.h"
#include "LCCommon/LCGenerationSource.h"
#include "LCCommon/LogLCCommon.h"
#include "Coordinates/LevelCoordinates.h"
#include "ConcurrencyHelpers/Concurrency.h"
#include "HAL/ThreadManager.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"

#if WITH_EDITOR
#include "EditorActorFolders.h"
#endif

#define LOCTEXT_NAMESPACE "FActorGeneratorModule"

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

static int GetNumRows(int Zoom, bool bGeodeticTiles)
{
	return bGeodeticTiles ? FMath::Max(1, (1 << Zoom) / 2) : 1 << Zoom;
}

static FTile GetTileAt(const FLCGenerationPosition& Position, int Zoom, bool bGeodeticTiles)
{
	const double FractionX = (Position.Longitude + 180.0) / 360.0;
	const double FractionY = bGeodeticTiles ? (90.0 - Position.Latitude) / 180.0 : (1.0 - asinh(FMath::Tan(FMath::DegreesToRadians(Position.Latitude))) / UE_PI) / 2.0;
	const int NumRows = GetNumRows(Zoom, bGeodeticTiles);
	return FTile(Zoom, FMath::FloorToInt(FractionX * (1 << Zoom)), FMath::Clamp(FMath::FloorToInt(FractionY * NumRows), 0, NumRows - 1));
}

static TArray<FTile> GetTilesAround(const FTile& Center, int Distance, bool bGeodeticTiles)
{
	const int NumColumns = 1 << Center.Zoom;
	const int NumRows = GetNumRows(Center.Zoom, bGeodeticTiles);

	TArray<FTile> Tiles;
	for (int X = Center.X - Distance; X <= Center.X + Distance; X++)
		for (int Y = FMath::Max(Center.Y - Distance, 0); Y <= FMath::Min(Center.Y + Distance, NumRows - 1); Y++)
			Tiles.Add(FTile(Center.Zoom, (X % NumColumns + NumColumns) % NumColumns, Y));
	return Tiles;
}

static double GetGroundAltitudeCm(const ULCPositionBasedGeneration* PBG, const FLCGenerationPosition& Position)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("GetGroundAltitudeCm");
	const double RayHalfLengthCm = 10000000.0;
	UGlobalCoordinates* GlobalCoordinates = ALevelCoordinates::GetGlobalCoordinatesFor(PBG->GetOwner(), false);
	if (!UGlobalCoordinates::IsSphere(GlobalCoordinates)) return 0;
	const FVector Surface = GlobalCoordinates->ToWorld(Position.Longitude, Position.Latitude);
	const FVector Ray = GlobalCoordinates->Up(Surface) * RayHalfLengthCm;

	TArray<FHitResult> Hits;
	PBG->GetWorld()->LineTraceMultiByObjectType(Hits, Surface + Ray, Surface - Ray, FCollisionObjectQueryParams(ECC_WorldStatic));
	for (const FHitResult& Hit : Hits)
	{
		const AActor* Actor = Hit.GetActor();
		if (Actor && Actor->ActorHasTag(PBG->GroundTag)) return RayHalfLengthCm - Hit.Distance;
	}
	return 0;
}

static bool GetWantedTiles(const ULCPositionBasedGeneration* PBG, TSet<FTile>& OutTiles, FText& OutError)
{
	TArray<FLCGenerationPosition> Positions;
	if (!GetPositions(PBG, Positions, OutError)) return false;

	const bool bFromGround = !PBG->GroundTag.IsNone() && (PBG->MinGenerationAltitudeKm > 0 || PBG->MaxGenerationAltitudeKm > 0);
	for (const FLCGenerationPosition& Position : Positions)
	{
		const double AltitudeKm = (Position.AltitudeCm - (bFromGround ? GetGroundAltitudeCm(PBG, Position) : 0.0)) / 100000.0;
		if (PBG->MaxGenerationAltitudeKm > 0 && AltitudeKm > PBG->MaxGenerationAltitudeKm) continue;
		if (PBG->MinGenerationAltitudeKm > 0 && AltitudeKm < PBG->MinGenerationAltitudeKm) continue;
		OutTiles.Append(GetTilesAround(GetTileAt(Position, PBG->ZoomLevel, PBG->bGeodeticTiles), PBG->GenerateAllTilesAtDistance, PBG->bGeodeticTiles));
	}
	return true;
}

static TArray<FTile> GetMissingTiles(const ULCPositionBasedGeneration* PBG, const TSet<FTile>& WantedTiles)
{
	return WantedTiles.Array().FilterByPredicate([PBG](const FTile& Tile) { return !PBG->GeneratedTiles.Contains(Tile); });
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
		if (!Objects.IsEmpty()) WeakPBG->OnTilesGenerated.Broadcast(Objects);
		return true;
	});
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

	if (!ConfigureForTiles(Zoom, Min.X, Max.X, Min.Y, Max.Y))
	{
		UE_LOG(LogLCCommon, Error, TEXT("Failed to configure for %s"), *Description);
		return nullptr;
	}

	if (!bIsUserInitiated && IsTileOutsideCoverage())
	{
		UE_LOG(LogLCCommon, Log, TEXT("Skipping %s, outside of the source coverage"), *Description);
		MarkTilesGenerated(Self, WeakPBG, Tiles);
		return []() { return true; };
	}

	const FLCGenerationJob Job = PrepareGeneration(SpawnedActorsPath, bIsUserInitiated);
	if (!Job)
	{
		UE_LOG(LogLCCommon, Error, TEXT("Failed to prepare %s"), *Description);
		return nullptr;
	}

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
	const ULCPositionBasedGeneration* PBG = GetPositionBasedGeneration();
	TSet<FTile> WantedTiles;
	FText Error;
	return !PBG || !GetWantedTiles(PBG, WantedTiles, Error) || !GetMissingTiles(PBG, WantedTiles).IsEmpty();
}

bool ILCGenerator::Generate(FName SpawnedActorsPath, bool bIsUserInitiated)
{
	if (IsInGameThread())
	{
		LCReporter::ShowError(LOCTEXT("GenerateGameThread", "ILCGenerator::Generate cannot be called from the game thread. Use ILCGenerator::GenerateFromGameThread instead."));
		return false;
	}

	Self = Cast<AActor>(this);
	if (!Self.IsValid()) return false;

	if (CurrentStatus != EGeneratorStatus::Generating) Concurrency::SetCancelRequested(false);
	CurrentStatus = EGeneratorStatus::Generating;

	const TWeakObjectPtr<AActor> WeakSelf = Self;
	auto Finish = [this, WeakSelf](bool bSuccess)
	{
		if (!WeakSelf.IsValid()) return false;
		CurrentStatus = bSuccess ? EGeneratorStatus::Success : FailedStatus();
		GenerationFinished(bSuccess);
		return bSuccess;
	};

	TWeakObjectPtr<ULCPositionBasedGeneration> WeakPBG;
	TSet<FTile> WantedTiles;
	TArray<FTile> MissingTiles;
	FText Error;
	bool bFoundTiles = false;
	bool bGroupFirstTiles = false;

	bool bPositionBased = false;

	if (!Concurrency::RunOnGameThreadAndWait([&]() {
		if (!WeakSelf.IsValid()) return false;
		ULCPositionBasedGeneration* PBG = GetPositionBasedGeneration();
		if (!PBG) return true;
		bPositionBased = true;
		WeakPBG = PBG;
		bGroupFirstTiles = PBG->bGroupFirstTiles;
		bGeodeticTiles = PBG->bGeodeticTiles;
		bFoundTiles = GetWantedTiles(PBG, WantedTiles, Error);
		MissingTiles = GetMissingTiles(PBG, WantedTiles);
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

		if (WantedTiles.IsEmpty())
		{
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
		}
		if (!Concurrency::RunManyAndWait<TFunction<bool()>>(ConcurrentRuns, [](TFunction<bool()> Run) { return Run(); })) bSuccess = false;

		Concurrency::RunOnGameThreadAndWait([WeakPBG, WantedTiles]() {
			if (!WeakPBG.IsValid()) return false;
			DestroyObjects(WeakPBG->EvictTiles(WantedTiles));
			return true;
		});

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
		if (CurrentStatus != EGeneratorStatus::Generating) CurrentStatus = EGeneratorStatus::Idle;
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

	if (CurrentStatus != EGeneratorStatus::Generating) CurrentStatus = EGeneratorStatus::Idle;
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

#endif

#undef LOCTEXT_NAMESPACE
