// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#include "LandscapeCombinator/LandscapeMeshSpawner.h"
#include "LandscapeCombinator/LogLandscapeCombinator.h"
#include "LandscapeCombinator/LandscapeController.h"
#include "Coordinates/LCMaterialBinding.h"

#include "ImageDownloader/TilesCounter.h"
#include "LandscapeUtils/LandscapeUtils.h"
#include "Coordinates/LevelCoordinates.h"
#include "ImageDownloader/HMDebugFetcher.h"
#include "ImageDownloader/Transformers/HMMerge.h"
#include "LCCommon/LCSettings.h"
#include "LCCommon/LCBlueprintLibrary.h"
#include "ConcurrencyHelpers/Concurrency.h"
#include "ConcurrencyHelpers/LCReporter.h"

#include "Async/Async.h"
#include "Components/DecalComponent.h"
#include "Internationalization/Regex.h"
#include "Kismet/GameplayStatics.h"
#include "LandscapeSubsystem.h"
#include "Misc/MessageDialog.h"
#include "Engine/World.h"
#include "Materials/MaterialInterface.h"
#include "UObject/GarbageCollection.h"

#if WITH_EDITOR
#include "Editor.h"
#include "Subsystems/EditorActorSubsystem.h"
#endif

#define LOCTEXT_NAMESPACE "FLandscapeCombinatorModule"

ALandscapeMeshSpawner::ALandscapeMeshSpawner()
{
	PrimaryActorTick.bCanEverTick = false;

	HeightmapDownloader = CreateDefaultSubobject<UImageDownloader>(TEXT("HeightmapDownloader"));
	CollisionProfile.Name = FName(TEXT("BlockAll"));
	PositionBasedGeneration = CreateDefaultSubobject<ULCPositionBasedGeneration >(TEXT("PositionBasedGeneration"));
}

TArray<UObject*> ALandscapeMeshSpawner::GetGeneratedObjects() const
{
	TArray<UObject*> Result;
	for (auto &SpawnedLandscapeMesh : SpawnedLandscapeMeshes)
	{
		if (SpawnedLandscapeMesh.IsValid()) Result.Add(SpawnedLandscapeMesh.Get());
	}
	return Result;
}

void ALandscapeMeshSpawner::DeleteLandscape()
{
	Execute_Cleanup(this, false);
}

bool ALandscapeMeshSpawner::Cleanup_Implementation(bool bSkipPrompt)
{
	ResetCancelIfIdle();
	Modify();

	if (!DeleteGeneratedObjects(bSkipPrompt)) return false;
	SpawnedLandscapeMeshes.Empty();

	if (!bReuseExistingMesh) return true;

	const FName OwnerName = GetFName();
	TWeakObjectPtr<ALandscapeMesh> MeshToRegenerate;
	FLastMeshSettings Settings;

	Concurrency::RunOnGameThreadAndWait([&]() {
		ALandscapeMesh* SharedMesh = Cast<ALandscapeMesh>(ExistingLandscapeMesh.GetActor(GetWorld(), false));
		if (!IsValid(SharedMesh)) return true;

		if (SharedMesh->RemoveHeightmaps(OwnerName) == 0) { SharedMesh->Clear(); return true; }

		MeshToRegenerate = SharedMesh;
		Settings = SharedMesh->GetLastSettings();
		return true;
	});

	if (MeshToRegenerate.IsValid())
	{
		Concurrency::RunAsync([MeshToRegenerate, Settings]() {
			ALandscapeMesh* Mesh = MeshToRegenerate.Get();
			if (!IsValid(Mesh)) return;
			if (Mesh->RegenerateMesh(Settings))
				ALandscapeMesh::RegisterAndCutLowerPriority(Mesh, Settings);
		});
	}

	return true;
}

#if WITH_EDITOR

AActor *ALandscapeMeshSpawner::Duplicate(FName FromName, FName ToName)
{
	if (ALandscapeMeshSpawner *NewLandscapeSpawner =
		Cast<ALandscapeMeshSpawner>(GEditor->GetEditorSubsystem<UEditorActorSubsystem>()->DuplicateActor(this)))
	{
		for (FName& Tag : NewLandscapeSpawner->SpawnedLandscapeMeshesTags) Tag = ULCBlueprintLibrary::ReplaceName(Tag, FromName, ToName);
		NewLandscapeSpawner->LandscapeMeshLabel = ULCBlueprintLibrary::Replace(LandscapeMeshLabel, FromName.ToString(), ToName.ToString());
		return NewLandscapeSpawner;
	}
	else
	{
		LCReporter::ShowError(LOCTEXT("ALandscapeMeshSpawner::DuplicateActor", "Failed to duplicate actor."));
		return nullptr;
	}
}

#endif

bool ALandscapeMeshSpawner::OnGenerate(FName SpawnedActorsPathOverride, bool bIsUserInitiated)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR(__FUNCTION__);

	Modify();

	if (bDeleteExistingMeshesBeforeSpawningMeshes && !bReuseExistingMesh)
	{
		if (!Execute_Cleanup(this, !bIsUserInitiated)) return false;
	}

	if (!IsValid(HeightmapDownloader))
	{
		LCReporter::ShowError(
			LOCTEXT("ALandscapeMeshSpawner::OnGenerate", "HeightmapDownloader is not set, you may want to create one, or create a new LandscapeMeshSpawner")
		);

		return false;
	}

	UWorld *World = GetWorld();
	if (!IsValid(World))
	{
		LCReporter::ShowError(
			LOCTEXT("ALandscapeMeshSpawner::OnGenerate", "Invalid World in LandscapeMeshSpawner")
		);

		return false;
	}

	TWeakObjectPtr<ALandscapeMeshSpawner> WeakThis(this);

	TWeakObjectPtr<ALandscapeMesh> ExistingMesh;
	if (bReuseExistingMesh)
	{
		ALandscapeMesh* FoundMesh = nullptr;
		if (!Concurrency::RunOnGameThreadThrottledAndWait([&]() {
			FoundMesh = Cast<ALandscapeMesh>(ExistingLandscapeMesh.GetActor(World, false));
			return IsValid(FoundMesh);
		}))
		{
			LCReporter::ShowError(
				LOCTEXT("NoExistingMesh",
					"Could not find the existing Landscape Mesh to reuse.\n"
					"Please spawn it first, and check the \"Existing Landscape Mesh\" setting."
				)
			);

			return false;
		}
		ExistingMesh = FoundMesh;
	}

	TWeakObjectPtr<UGlobalCoordinates> GlobalCoordinates = ALevelCoordinates::GetGlobalCoordinatesFor(this, false).Get();
	const bool bHadGlobalCoordinates = GlobalCoordinates.IsValid();
	if (bHadGlobalCoordinates)
	{
		if (bIsUserInitiated && !bReuseExistingMesh && !GlobalCoordinates->IsSphere() && !LCReporter::ShowMessage(
			LOCTEXT(
				"ALandscapeMeshSpawner::OnGenerate::ExistingGlobal",
				"There already exists a LevelCoordinates actor. Continue?\n"
				"Press Yes if you want to spawn your landscape with respect to these level coordinates.\n"
				"Press No if you want to stop, then manually delete the existing LevelCoordinates, and then try again."
			),
			"SuppressExistingLevelCoordinates",
			LOCTEXT("ExistingGlobalTitle", "Already Existing Level Coordinates")
		))
		{
			return false;
		}
	}

	FString Name = World->GetName() + "-" + LandscapeMeshLabel;
	HMFetcher* Fetcher = HeightmapDownloader->CreateFetcher(bIsUserInitiated, Name, true, false, false, false, false, nullptr, GlobalCoordinates.Get());

	if (!Fetcher)
	{
		LCReporter::ShowError(
			FText::Format(
				LOCTEXT("NoFetcher", "There was an error while creating the fetcher for Landscape {0}."),
				FText::FromString(LandscapeMeshLabel)
			)
		);

		return false;
	}

	Fetcher->bIsUserInitiated = bIsUserInitiated;

	TArray<FString> Files;
	FString FilesCRS;
	{
		if (Fetcher->Fetch("", TArray<FString>()))
		{
			Files = Fetcher->OutputFiles;
			FilesCRS = Fetcher->OutputCRS;
		}
	}

	delete Fetcher;

	int CmPerPixel = 0;

	if (bHadGlobalCoordinates && !GlobalCoordinates.IsValid())
	{
		LCReporter::ShowError(
			LOCTEXT("LevelCoordinatesDestroyed", "The Level Coordinates actor was destroyed during the generation.")
		);

		return false;
	}

	if (!bHadGlobalCoordinates)
	{
		if (ULCBlueprintLibrary::GetCmPerPixelForCRS(FilesCRS, CmPerPixel))
		{
			bool bThreadSuccess = Concurrency::RunOnGameThreadThrottledAndWait([WeakThis, &GlobalCoordinates, &Files, FilesCRS, CmPerPixel]() {
				if (!WeakThis.IsValid() || !IsValid(WeakThis->GetWorld())) return false;
				UWorld *World = WeakThis->GetWorld();
				ALevelCoordinates *LevelCoordinates = World->SpawnActor<ALevelCoordinates>();
				if (!IsValid(LevelCoordinates)) return false;
				UGlobalCoordinates* NewGlobalCoordinates = LevelCoordinates->GlobalCoordinates;
				if (!IsValid(NewGlobalCoordinates)) return false;
				GlobalCoordinates = NewGlobalCoordinates;

				FVector4d Coordinates = FVector4d();
				if (!GDALInterface::GetCoordinates(Coordinates, Files)) return false;

				NewGlobalCoordinates->CRS = FilesCRS;
				NewGlobalCoordinates->CmPerLongUnit = CmPerPixel;
				NewGlobalCoordinates->CmPerLatUnit = -CmPerPixel;

				double MinCoordWidth = Coordinates[0];
				double MaxCoordWidth = Coordinates[1];
				double MinCoordHeight = Coordinates[2];
				double MaxCoordHeight = Coordinates[3];
				NewGlobalCoordinates->WorldOriginLong = (MinCoordWidth + MaxCoordWidth) / 2;
				NewGlobalCoordinates->WorldOriginLat = (MinCoordHeight + MaxCoordHeight) / 2;
				return true;
			});

			if (!bThreadSuccess)
			{
				LCReporter::ShowError(
					LOCTEXT("CouldNotCreateLevelCoordinates",
						"There was an error while spawning a Level Coordinates actor."
					)
				);
			}
		}
		else
		{
			LCReporter::ShowError(
				FText::Format(
					LOCTEXT("ErrorBound",
						"Please create a LevelCoordinates actor with CRS: '{0}', and set the scale that you wish here.\n"
						"Then, try again to spawn your landscape."
					),
					FText::FromString(FilesCRS)
				)
			);

			return false;
		}
	}

	if (Files.Num() == 0)
	{
		LCReporter::ShowError(
			FText::Format(
				LOCTEXT("NoFiles", "No output files for Landscape {0}."),
				FText::FromString(LandscapeMeshLabel)
			)
		);

		return false;
	}

	const FName OwnerName = GetFName();
	bool bAddedToSharedMesh = false;
	FLastMeshSettings MeshSettings;
	MeshSettings.bValid = true;
	MeshSettings.SplitNormalsAngle = SplitNormalsAngle;
	MeshSettings.SplitDirection = GridSplitDirection;
	MeshSettings.ApronLength = ApronLength;
	MeshSettings.ApronExtraAngle = ApronExtraAngle;
	MeshSettings.InnerApronCellMultiplier = InnerApronCellMultiplier;
	MeshSettings.InnerApronExtraAngle = InnerApronExtraAngle;

	for (auto &OutputFile : Files)
	{
		const double LowestValidAltitude = -12000;
		if (GDALInterface::HasValuesBelow(OutputFile, LowestValidAltitude))
		{
			UE_LOG(LogLandscapeCombinator, Error, TEXT("Skipping heightmap '%s', it has void pixels below %.0f m"), *OutputFile, LowestValidAltitude);
			continue;
		}

		FVector4d ThisFileCoordinates = FVector4d();
		if (!GDALInterface::GetCoordinates(ThisFileCoordinates, OutputFile)) return false;

		bool bReuse = false;
		int32 LocalPriority = 0;
		double LocalUnknownSeaDepth = 0;
		{
			FGCScopeGuard GCScope;
			ALandscapeMeshSpawner* StrongThis = WeakThis.Get();
			if (!IsValid(StrongThis)) return false;
			bReuse = StrongThis->bReuseExistingMesh;
			LocalPriority = StrongThis->HeightmapPriority;
			LocalUnknownSeaDepth = StrongThis->UnknownSeaDepth;
			if (bReuse)
			{
				ALandscapeMesh* SharedMesh = ExistingMesh.Get();
				if (IsValid(SharedMesh) && SharedMesh->HasHeightmap(OwnerName, ThisFileCoordinates))
				{
					UE_LOG(LogLandscapeCombinator, Log, TEXT("Skipping heightmap '%s': this area was already added by %s"), *OutputFile, *OwnerName.ToString());
					continue;
				}
			}
		}

		TWeakObjectPtr<ALandscapeMesh> WeakLandscapeMesh;
		bool bThreadSuccess = Concurrency::RunOnGameThreadThrottledAndWait([WeakThis, ExistingMesh, &WeakLandscapeMesh, SpawnedActorsPathOverride]()
		{
			if (!WeakThis.IsValid() || !IsValid(WeakThis->GetWorld())) return false;

			if (WeakThis->bReuseExistingMesh)
			{
				ALandscapeMesh* LandscapeMesh = ExistingMesh.Get();
				if (!IsValid(LandscapeMesh)) return false;
				WeakLandscapeMesh = LandscapeMesh;
				LandscapeMesh->MeshComponent->SetCollisionProfileName(WeakThis->CollisionProfile.Name.IsNone() ? FName(TEXT("BlockAll")) : WeakThis->CollisionProfile.Name);
				LandscapeMesh->MeshComponent->SetCollisionEnabled(WeakThis->CollisionEnabled);
				if (IsValid(WeakThis->LandscapeMaterial))
				{
					LandscapeMesh->MeshComponent->SetMaterial(0, WeakThis->LandscapeMaterial);
					ULCMaterialBinding::FindOrAdd(LandscapeMesh)->Rebuild();
				}
				for (const FName& Tag : WeakThis->SpawnedLandscapeMeshesTags)
				{
					if (Tag.IsNone() || LandscapeMesh->Tags.Contains(Tag)) continue;
					LandscapeMesh->Modify();
					ULCBlueprintLibrary::AddActorTag(LandscapeMesh, Tag);
				}
				return true;
			}

			UWorld *World = WeakThis->GetWorld();
			ALandscapeMesh* LandscapeMesh = World->SpawnActor<ALandscapeMesh>();
			if (!IsValid(LandscapeMesh)) return false;
			WeakLandscapeMesh = LandscapeMesh;

			WeakThis->SpawnedLandscapeMeshes.Add(LandscapeMesh);
			ALevelCoordinates::InheritBody(LandscapeMesh, WeakThis.Get());

#if WITH_EDITOR
			if (!WeakThis->LandscapeMeshLabel.IsEmpty())
				LandscapeMesh->SetActorLabel(WeakThis->LandscapeMeshLabel);
			ULCBlueprintLibrary::SetFolderPath2(LandscapeMesh, SpawnedActorsPathOverride, WeakThis->SpawnedActorsPath);
#endif

			for (const FName& Tag : WeakThis->SpawnedLandscapeMeshesTags) ULCBlueprintLibrary::AddActorTag(LandscapeMesh, Tag);
			LandscapeMesh->MeshComponent->SetCollisionProfileName(WeakThis->CollisionProfile.Name.IsNone() ? FName(TEXT("BlockAll")) : WeakThis->CollisionProfile.Name);
			LandscapeMesh->MeshComponent->SetCollisionEnabled(WeakThis->CollisionEnabled);
			LandscapeMesh->MeshComponent->SetMaterial(0, WeakThis->LandscapeMaterial);
			ULCMaterialBinding::FindOrAdd(LandscapeMesh)->Rebuild();
			return true;
		});

		if (!bThreadSuccess || !WeakLandscapeMesh.IsValid(false, true))
		{
			LCReporter::ShowError(
				LOCTEXT(
					"ALandscapeMeshSpawner::OnGenerate::CouldNotSpawnLandscapeMesh",
					"Could not spawn LandscapeMesh"
				)
			);

			return false;
		}

		bool bHasValidPoints = false;
		if (!ALandscapeMesh::AddHeightmap(WeakLandscapeMesh, LocalPriority, ThisFileCoordinates, GlobalCoordinates, OutputFile, bReuse ? OwnerName : NAME_None, LocalUnknownSeaDepth, &bHasValidPoints))
		{
			UE_LOG(LogLandscapeCombinator, Error, TEXT("Failed to add heightmap '%s'"), *OutputFile);
			return false;
		}

		if (!bHasValidPoints)
		{
			if (!bReuse)
			{
				Concurrency::RunOnGameThreadAndWait([WeakThis, WeakLandscapeMesh]() {
					if (ALandscapeMesh* EmptyMesh = WeakLandscapeMesh.Get())
					{
						if (WeakThis.IsValid()) WeakThis->SpawnedLandscapeMeshes.Remove(EmptyMesh);
						EmptyMesh->Destroy();
					}
					return true;
				});
			}
			continue;
		}

		if (bReuse)
		{
			bAddedToSharedMesh = true;
			continue;
		}

		if (!ALandscapeMesh::RegenerateMesh(WeakLandscapeMesh, MeshSettings)) { UE_LOG(LogLandscapeCombinator, Error, TEXT("RegenerateMesh failed after adding '%s'"), *OutputFile); return false; }
		if (IsEngineExitRequested() || !WeakThis.IsValid(false, true)) return false;
		ALandscapeMesh::RegisterAndCutLowerPriority(WeakLandscapeMesh, MeshSettings);
	}

	if (bAddedToSharedMesh)
	{
		if (!ExistingMesh.IsValid(false, true)) return false;

		if (!ALandscapeMesh::RegenerateMesh(ExistingMesh, MeshSettings))
		{
			UE_LOG(LogLandscapeCombinator, Error, TEXT("RegenerateMesh failed after adding the heightmaps of %s"), *OwnerName.ToString());
			return false;
		}
		if (IsEngineExitRequested() || !WeakThis.IsValid(false, true)) return false;
		ALandscapeMesh::RegisterAndCutLowerPriority(ExistingMesh, MeshSettings);
	}

	return true;
}

#undef LOCTEXT_NAMESPACE
