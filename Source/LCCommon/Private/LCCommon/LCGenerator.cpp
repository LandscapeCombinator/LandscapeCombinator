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

static double DistanceToLonLatRect(double Lon, double Lat, double MinLon, double MaxLon, double MinLat, double MaxLat)
{
	if (FMath::Fmod(FMath::Fmod(Lon - MinLon, 360.0) + 360.0, 360.0) <= MaxLon - MinLon)
	{
		return FMath::Max3(0.0, MinLat - Lat, Lat - MaxLat);
	}

	const double Phi = FMath::DegreesToRadians(Lat);
	double Best = 180.0;
	for (double EdgeLon : { MinLon, MaxLon })
	{
		const double DLon = FMath::DegreesToRadians(EdgeLon - Lon);
		const double Closest = FMath::RadiansToDegrees(FMath::Atan2(FMath::Sin(Phi), FMath::Cos(Phi) * FMath::Cos(DLon)));
		const double EdgeLats[3] = { MinLat, MaxLat, FMath::Clamp(Closest, MinLat, MaxLat) };
		for (double EdgeLat : EdgeLats)
		{
			const double Psi = FMath::DegreesToRadians(EdgeLat);
			const double CosDistance = FMath::Sin(Phi) * FMath::Sin(Psi) + FMath::Cos(Phi) * FMath::Cos(Psi) * FMath::Cos(DLon);
			Best = FMath::Min(Best, FMath::RadiansToDegrees(FMath::Acos(FMath::Clamp(CosDistance, -1.0, 1.0))));
		}
	}
	return Best;
}

static TArray<FTile> EnumerateTiles(double Longitude, double Latitude, int Zoom, int TileDist, bool bGeodeticTiles, bool bIsSphere)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("EnumerateTiles");
	const int NT = 1 << Zoom;
	const int NY = bGeodeticTiles ? FMath::Max(1, NT / 2) : NT;
	if (bIsSphere) Longitude = FMath::Fmod(FMath::Fmod(Longitude + 180.0, 360.0) + 360.0, 360.0) - 180.0;

	const double LatRad = FMath::DegreesToRadians(Latitude);
	int CurrentX = (Longitude + 180) / 360 * NT;
	int CurrentY = bGeodeticTiles ? (90.0 - Latitude) / 360.0 * NT : (1.0 - asinh(FMath::Tan(LatRad)) / UE_PI) / 2.0 * NT;
	CurrentX = FMath::Clamp(CurrentX, 0, NT - 1);
	CurrentY = FMath::Clamp(CurrentY, 0, NY - 1);
	const int MinY = FMath::Clamp(CurrentY - TileDist, 0, NY - 1);
	const int MaxY = FMath::Clamp(CurrentY + TileDist, 0, NY - 1);

	UE_LOG(LogLCCommon, Log, TEXT("Zoom = %d, CurrentX = %d, CurrentY = %d, Lon = %.3f, Lat = %.3f"), Zoom, CurrentX, CurrentY, Longitude, Latitude);

	TArray<FTile> Tiles;
	if (bGeodeticTiles)
	{
		const double TileDegrees = 360.0 / NT;
		const double MaxDistance = TileDist * TileDegrees + 1e-9;
		for (int Y = MinY; Y <= MaxY; ++Y)
		{
			for (int X = 0; X < NT; ++X)
			{
				const double TileMinLon = -180.0 + X * TileDegrees;
				const double TileMaxLat = 90.0 - Y * TileDegrees;
				if (DistanceToLonLatRect(Longitude, Latitude, TileMinLon, TileMinLon + TileDegrees, TileMaxLat - TileDegrees, TileMaxLat) > MaxDistance) continue;
				Tiles.Add(FTile(Zoom, X, Y));
			}
		}
	}
	else
	{
		TArray<int> XList;
		for (int DX = -TileDist; DX <= TileDist; ++DX)
		{
			XList.AddUnique(bIsSphere ? ((CurrentX + DX) % NT + NT) % NT : FMath::Clamp(CurrentX + DX, 0, NT - 1));
		}
		for (int X : XList)
		{
			for (int Y = MinY; Y <= MaxY; ++Y)
			{
				Tiles.Add(FTile(Zoom, X, Y));
			}
		}
	}
	return Tiles;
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
			Record.LastUsedPass = WeakPBG->CurrentPass;
			WeakPBG->PendingTiles.Remove(Tile);
		}
		if (!Objects.IsEmpty()) WeakPBG->OnTilesGenerated.Broadcast(Objects);
		return true;
	});
}

FLCGenerationJob ILCGenerator::PrepareGeneration(FName SpawnedActorsPathOverride, bool bIsUserInitiated)
{
	return [this, SpawnedActorsPathOverride, bIsUserInitiated](TArray<TSoftObjectPtr<UObject>>& OutObjects)
	{
		auto Snapshot = [this]()
		{
			TSet<TSoftObjectPtr<UObject>> Result;
			Concurrency::RunOnGameThreadAndWait([this, &Result]() {
				for (UObject* Object : GetGeneratedObjects())
				{
					if (IsValid(Object)) Result.Add(TSoftObjectPtr<UObject>(Object));
				}
				return true;
			});
			return Result;
		};

		const TSet<TSoftObjectPtr<UObject>> Before = Snapshot();
		const bool bSuccess = OnGenerate(SpawnedActorsPathOverride, bIsUserInitiated);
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

	// Read everything we need from the component on the game thread, then only use these copies
	TWeakObjectPtr<ULCPositionBasedGeneration> WeakPBG;
	bool bGroupFirstTiles = false;
	bool bUsePlayerPosition = true;
	bool bUseRegisteredSources = true;
	int Zoom = 0, TileDist = 0;
	double MinAltitudeCm = 0, MaxAltitudeCm = 0;
	TSet<FTile> AlreadyGenerated;

	if (Concurrency::RunOnGameThreadAndWait([&]() {
		ULCPositionBasedGeneration* PBG = Self.IsValid() ? Self->FindComponentByClass<ULCPositionBasedGeneration>() : nullptr;
		if (!IsValid(PBG) || !PBG->bEnablePositionBasedGeneration) return false;
		WeakPBG = PBG;
		bGroupFirstTiles = PBG->bGroupFirstTiles;
		bUsePlayerPosition = PBG->bUsePlayerPosition;
		bUseRegisteredSources = PBG->bUseRegisteredSources;
		Zoom = PBG->ZoomLevel;
		TileDist = PBG->GenerateAllTilesAtDistance;
		MaxAltitudeCm = PBG->MaxGenerationAltitudeKm * 100000.0;
		MinAltitudeCm = PBG->MinGenerationAltitudeKm * 100000.0;
		bGeodeticTiles = PBG->bGeodeticTiles;
		PBG->GeneratedTiles.GetKeys(AlreadyGenerated);
		return true;
	}))
	{
		UGlobalCoordinates *GlobalCoordinates = ALevelCoordinates::GetGlobalCoordinatesFor(Self.Get(), true);
		if (!IsValid(GlobalCoordinates))
		{
			LCReporter::ShowError(LOCTEXT("NoGlobalCoordinates", "You must add a Level Coordinates actor before using Position Based Generation"));
			CurrentStatus = FailedStatus();
			return false;
		}

		TArray<FLCGenerationPosition> Positions;
		FVector Position(0, 0, 0);
		if (bUsePlayerPosition &&
			(ULCBlueprintLibrary::GetFirstPlayerPosition(Self->GetWorld(), Position) ||
			ULCBlueprintLibrary::GetEditorViewClientPosition(Position)))
		{
			FLCGenerationPosition PlayerPosition;
			if (!GlobalCoordinates->GetLonLatAltFromWorld(Position, PlayerPosition.Longitude, PlayerPosition.Latitude, PlayerPosition.AltitudeCm))
			{
				CurrentStatus = FailedStatus();
				return false;
			}
			Positions.Add(PlayerPosition);
		}

		Concurrency::RunOnGameThreadAndWait([&]() {
			UWorld* World = bUseRegisteredSources && Self.IsValid() ? Self->GetWorld() : nullptr;
			if (const ULCGenerationSourceRegistry* Registry = World ? World->GetSubsystem<ULCGenerationSourceRegistry>() : nullptr)
			{
				Positions.Append(Registry->GetPositions());
			}
			return true;
		});

		if (Positions.IsEmpty() && bUsePlayerPosition)
		{
			LCReporter::ShowError(LOCTEXT("NoPosition", "Could not get a generation position (player or registered source)"));
			CurrentStatus = FailedStatus();
			return false;
		}

		TSet<FTile> WantedTiles;
		TArray<FTile> MissingTiles;
		for (const FLCGenerationPosition& SourcePosition : Positions)
		{
			if ((MaxAltitudeCm > 0 && SourcePosition.AltitudeCm > MaxAltitudeCm) || (MinAltitudeCm > 0 && SourcePosition.AltitudeCm < MinAltitudeCm)) continue;

			for (const FTile& Tile : EnumerateTiles(SourcePosition.Longitude, SourcePosition.Latitude, Zoom, TileDist, bGeodeticTiles, GlobalCoordinates->IsSphere()))
			{
				bool bAlreadyWanted = false;
				WantedTiles.Add(Tile, &bAlreadyWanted);
				if (!bAlreadyWanted && !AlreadyGenerated.Contains(Tile)) MissingTiles.Add(Tile);
			}
		}

		if (WantedTiles.IsEmpty())
		{
			CurrentStatus = EGeneratorStatus::Idle;
			return true;
		}

		TArray<FTile> PendingSnapshot = MissingTiles;
		Concurrency::RunOnGameThreadAndWait([WeakPBG, PendingSnapshot, WantedTiles]() {
			TRACE_CPUPROFILER_EVENT_SCOPE_STR("EvictTiles");
			if (!WeakPBG.IsValid()) return false;
			WeakPBG->PendingTiles = TSet<FTile>(PendingSnapshot);
			DestroyObjects(WeakPBG->EvictTiles(WantedTiles, PendingSnapshot.Num()));
			return true;
		});

		FIntPoint Min, Max;
		GetTileBounds(MissingTiles.IsEmpty() ? WantedTiles.Array() : MissingTiles, Min, Max);

		TArray<TArray<FTile>> Batches;
		if (MissingTiles.IsEmpty())
		{
			UE_LOG(LogLCCommon, Log, TEXT("%s: already generated"), *DescribeTiles(Zoom, Min, Max));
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
			if (Concurrency::IsCancelRequested())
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

		CurrentStatus = bSuccess ? EGeneratorStatus::Success : FailedStatus();
		GenerationFinished(bSuccess);
		return bSuccess;
	}
	else
	{
		bool bSuccess = OnGenerate(SpawnedActorsPath, bIsUserInitiated);
		CurrentStatus = bSuccess ? EGeneratorStatus::Success : FailedStatus();
		GenerationFinished(bSuccess);
		return bSuccess;
	}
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
