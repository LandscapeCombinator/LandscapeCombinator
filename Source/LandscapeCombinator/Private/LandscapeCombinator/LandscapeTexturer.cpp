// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#include "LandscapeCombinator/LandscapeTexturer.h"
#include "Coordinates/LCMaterialBinding.h"
#include "LandscapeCombinator/LandscapeController.h"
#include "ImageDownloader/HMDebugFetcher.h"
#include "ImageDownloader/Transformers/HMCrop.h"
#include "LandscapeUtils/LandscapeUtils.h"
#include "Coordinates/DecalCoordinates.h"
#include "LCCommon/LCBlueprintLibrary.h"
#include "ConcurrencyHelpers/Concurrency.h"
#include "ConcurrencyHelpers/LCReporter.h"
#include "GDALInterface/GDALInterface.h"
#include "Components/DecalComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/StaticMeshActor.h"
#include "EngineUtils.h"
#include "Materials/MaterialInstanceDynamic.h"


#define LOCTEXT_NAMESPACE "FLandscapeCombinatorModule"

static bool IsStillAlive(TWeakObjectPtr<ALandscapeTexturer> WeakThis, TWeakObjectPtr<UGlobalCoordinates> WeakCoordinates, bool bHasCoordinates)
{
	return Concurrency::RunOnGameThreadAndWait([WeakThis, WeakCoordinates, bHasCoordinates]() {
		if (!WeakThis.IsValid() || (bHasCoordinates && !WeakCoordinates.IsValid())) return false;
		const UWorld* World = WeakThis->GetWorld();
		return IsValid(World) && !World->bIsTearingDown;
	});
}

ALandscapeTexturer::ALandscapeTexturer()
{
	PrimaryActorTick.bCanEverTick = false;

	ImageDownloader = CreateDefaultSubobject<UImageDownloader>(TEXT("TextureDownloader"));
	ImageDownloader->bRemap = false;
	PositionBasedGeneration = CreateDefaultSubobject<ULCPositionBasedGeneration >(TEXT("PositionBasedGeneration"));
}

void ALandscapeTexturer::RemoveMaterialBindings()
{
	Concurrency::RunOnGameThreadAndWait([this]()
	{
		const FString KeyPrefix = ULCMaterialBinding::GetSourceKeyOf(this) + TEXT("_");
		for (AActor* Target : MaterialTargetSelection.GetAllActors(GetWorld(), false))
		{
			ULCMaterialBinding::RemoveSourcesWithPrefix(Target, KeyPrefix);
		}
		return true;
	});
}

FLCGenerationJob ALandscapeTexturer::PrepareGeneration(FName SpawnedActorsPathOverride, bool bIsUserInitiated)
{
	if (!IsValid(ImageDownloader))
	{
		if (bIsUserInitiated)
		{
			LCReporter::ShowError(
				LOCTEXT(
					"ALandscapeTexturer::CreateDecal::NoImageDownloader",
					"ImageDownloader is not set, you may want to create one, or create a new LandscapeTexturer"
				)
			);
		}

		return nullptr;
	}

	UGlobalCoordinates* GlobalCoordinates = ALevelCoordinates::GetGlobalCoordinatesFor(this, false);
	const TSharedPtr<HMFetcher> ImagesFetcher = ImageDownloader->CreateImagesFetcher(bIsUserInitiated, false, GlobalCoordinates);
	if (!ImagesFetcher) return nullptr;

	return [WeakThis = TWeakObjectPtr<ALandscapeTexturer>(this), ImagesFetcher, SpawnedActorsPathOverride, bIsUserInitiated](TArray<TSoftObjectPtr<UObject>>& OutObjects)
	{
		return WeakThis.IsValid() && WeakThis->CreateDecals(
			ALevelCoordinates::GetGlobalCoordinatesFor(WeakThis.Get(), false), *ImagesFetcher, SpawnedActorsPathOverride, bIsUserInitiated, OutObjects
		);
	};
}

bool ALandscapeTexturer::CreateDecals(TObjectPtr<UGlobalCoordinates> GlobalCoordinates, HMFetcher& ImagesFetcher, FName SpawnedActorsPathOverride, bool bIsUserInitiated, TArray<TSoftObjectPtr<UObject>>& OutObjects)
{
	TWeakObjectPtr<ALandscapeTexturer> WeakThis(this);
	const TWeakObjectPtr<UGlobalCoordinates> WeakCoordinates(GlobalCoordinates.Get());
	const bool bHasCoordinates = GlobalCoordinates != nullptr;

	if (bDeleteOldDecalsWhenCreatingDecals)
	{
		if (!Concurrency::RunOnGameThreadAndWait([WeakThis, bIsUserInitiated]() { return WeakThis.IsValid() && Execute_Cleanup(WeakThis.Get(), !bIsUserInitiated); }))
		{
			return false;
		}
	}

	TArray<FString> DownloadedImages;
	FString ImageCRS;
	if (!UImageDownloader::FetchImages(ImagesFetcher, DownloadedImages, ImageCRS)) return false;
	if (!IsStillAlive(WeakThis, WeakCoordinates, bHasCoordinates)) return false;

	if (bApplyToBodySphere && UGlobalCoordinates::IsSphere(GlobalCoordinates))
	{
		if (Output == ETexturerOutput::MaterialLayer && bIsUserInitiated)
		{
			Concurrency::RunOnGameThreadAndWait([]() {
				LCReporter::ShowError(LOCTEXT(
					"ALandscapeTexturer::CreateDecals::SphereLayerIgnored",
					"Satellite Layer Name is ignored when Apply To Body Sphere is enabled: the images are applied to the body sphere only."
				));
				return true;
			});
		}
		return ApplyToBodySphere(GlobalCoordinates, DownloadedImages, bIsUserInitiated);
	}

	if (Output == ETexturerOutput::MaterialLayer)
	{
		return BindImagesToMaterialLayer(GlobalCoordinates, DownloadedImages, bIsUserInitiated, OutObjects);
	}

	TWeakObjectPtr<UWorld> World;
	TWeakObjectPtr<UMaterialInterface> Material;
	TWeakObjectPtr<ALevelCoordinates> Body;
	if (!Concurrency::RunOnGameThreadAndWait([WeakThis, &World, &Material, &Body]() {
		ALandscapeTexturer* Self = WeakThis.Get();
		if (!Self) return false;
		World = Self->GetWorld();
		Material = Self->DecalMaterial.Get();
		Body = ALevelCoordinates::GetBoundBody(Self);
		return true;
	}))
	{
		return false;
	}
	const TArray<TWeakObjectPtr<ADecalActor>> NewDecals = UDecalCoordinates::CreateDecals(World, Material, DownloadedImages, Body);

	if (!Concurrency::RunOnGameThreadAndWait([WeakThis, &NewDecals, &OutObjects, SpawnedActorsPathOverride](){
		ALandscapeTexturer* Self = WeakThis.Get();
		if (!IsValid(Self)) return false;
		Self->Modify();
		const ULCPositionBasedGeneration* PBG = Self->GetPositionBasedGeneration();
		const bool bFadeWithDistance = PBG && PBG->MaxGenerationAltitudeKm > 0;
		for (const TWeakObjectPtr<ADecalActor>& WeakDecalActor : NewDecals)
		{
			ADecalActor* DecalActor = WeakDecalActor.Get();
			if (!DecalActor) continue;
			Self->DecalActors.Add(DecalActor);
			ALevelCoordinates::InheritBody(DecalActor, Self);
#if WITH_EDITOR
			ULCBlueprintLibrary::SetFolderPath2(DecalActor, SpawnedActorsPathOverride, Self->SpawnedActorsPath);
#endif
			DecalActor->GetDecal()->SetSortOrder(Self->DecalsSortOrder);
			if (bFadeWithDistance)
			{
				UDecalCoordinates* DecalCoordinates = DecalActor->FindComponentByClass<UDecalCoordinates>();
				const FVector Size = DecalActor->GetDecal()->DecalSize;
				if (DecalCoordinates) DecalCoordinates->SetFadeDistance(2 * FMath::Max(Size.Y, Size.Z));
			}
			OutObjects.Add(TSoftObjectPtr<UObject>(DecalActor));
		}
		return true;
	}))
	{
		return false;
	}

	if (bIsUserInitiated)
	{
		Concurrency::RunOnGameThreadAndWait([&NewDecals](){
			if (NewDecals.Num() > 0)
			{
				LCReporter::ShowInfo(
					FText::Format(
						LOCTEXT("LandscapeCreated2", "Successfully created {0} Decals"),
						FText::AsNumber(NewDecals.Num())
					),
					"SuppressSpawnedDecalsInfo",
					LOCTEXT("SpawnedDecalsTitle", "Spawned Decals")
				);
			}
			else
			{
				LCReporter::ShowError(
					LOCTEXT("LandscapeCreatedError", "There was an error while creating decals")
				);
			}
			return true;
		});
	}

	return NewDecals.Num() > 0;
}

bool ALandscapeTexturer::BindImagesToMaterialLayer(TObjectPtr<UGlobalCoordinates> GlobalCoordinates, const TArray<FString>& Images, bool bIsUserInitiated, TArray<TSoftObjectPtr<UObject>>& OutObjects)
{
	if (SatelliteLayerName.IsNone() || !IsValid(GlobalCoordinates))
	{
		LCReporter::ShowError(LOCTEXT(
			"ALandscapeTexturer::BindImagesToMaterialLayer::Invalid",
			"Please set the Satellite Layer Name, and make sure the level has a Level Coordinates actor."
		));
		return false;
	}

	const TWeakObjectPtr<ALandscapeTexturer> WeakThis(this);
	const TWeakObjectPtr<UGlobalCoordinates> WeakCoordinates(GlobalCoordinates.Get());

	bool bSphere = false;
	bool bPerTile = false;
	TArray<TWeakObjectPtr<AActor>> Targets;
	if (!Concurrency::RunOnGameThreadAndWait([&]() {
		ALandscapeTexturer* Self = WeakThis.Get();
		if (!Self || !WeakCoordinates.IsValid()) return false;
		bSphere = WeakCoordinates->IsSphere();
		bPerTile = IsValid(Self->GetPositionBasedGeneration());
		Self->Modify();
		if (!bPerTile)
		{
			for (AActor* Target : Self->MaterialTargetSelection.GetAllActors(Self->GetWorld(), bIsUserInitiated)) Targets.Add(Target);
			Self->RemoveMaterialBindings();
			Self->LayerTiles.Empty();
		}
		return true;
	}))
	{
		return false;
	}

	for (int32 i = 0; i < Images.Num(); i++)
	{
		if (!IsStillAlive(WeakThis, WeakCoordinates, true)) return false;

		FVector4d Bounds, WorldBounds;
		if (!UDecalCoordinates::ReprojectImage(Images[i], WeakCoordinates, Bounds, WorldBounds)) return false;

		int Width, Height;
		TArray<FColor> Colors;
		if (!UDecalCoordinates::ReadTextureColors(UDecalCoordinates::ReprojectedPath(Images[i]), Width, Height, Colors)) return false;

		const FVector2D BoundsMin = bSphere ? FVector2D(Bounds[0], Bounds[2]) : FVector2D(WorldBounds[0], WorldBounds[3]);
		const FVector2D BoundsMax = bSphere ? FVector2D(Bounds[1], Bounds[3]) : FVector2D(WorldBounds[1], WorldBounds[2]);

		if (!Concurrency::RunOnGameThreadThrottledAndWait([&]() {
			ALandscapeTexturer* Self = WeakThis.Get();
			if (!Self) return false;

			UTexture2D* Texture = UDecalCoordinates::CreateDecalTexture(
				Width, Height, Colors, Self, FString::Printf(TEXT("T_%s_%d"), *Self->GetActorNameOrLabel(), i), true
			);
			if (!IsValid(Texture)) return false;
			Self->LayerTiles.Add({ Texture, BoundsMin, BoundsMax });

			if (bPerTile)
			{
				OutObjects.Add(Texture);
				return true;
			}

			const FString SourceKey = FString::Printf(TEXT("%s_%d"), *ULCMaterialBinding::GetSourceKeyOf(Self), i);
			const FName LayerName = i == 0 ? Self->SatelliteLayerName : FName(*FString::Printf(TEXT("%s_%d"), *Self->SatelliteLayerName.ToString(), i));
			for (const TWeakObjectPtr<AActor>& Target : Targets)
			{
				if (!ULCMaterialBinding::BindTexture(Target.Get(), SourceKey, LayerName, Texture, BoundsMin, BoundsMax)) return false;
			}
			return true;
		}))
		{
			return false;
		}
	}

	return true;
}

bool ALandscapeTexturer::RefreshGeneratedTiles_GameThread(bool bIsUserInitiated)
{
	if (Output != ETexturerOutput::MaterialLayer || SatelliteLayerName.IsNone()) return true;
	if (const ULCPositionBasedGeneration* PBG = GetPositionBasedGeneration())
	{
		ULCMaterialBinding::RemoveTilesExcept(LayerTiles, PBG->GetGeneratedObjects());
	}
	return ULCMaterialBinding::BindTilesToTargets(this, LayerTiles, SatelliteLayerName, false, MaterialTargetSelection.GetAllActors(GetWorld(), bIsUserInitiated));
}

bool ALandscapeTexturer::ApplyToBodySphere(TObjectPtr<UGlobalCoordinates> GlobalCoordinates, const TArray<FString>& DownloadedImages, bool bIsUserInitiated)
{
	if (DownloadedImages.Num() != 1)
	{
		if (bIsUserInitiated)
		{
			Concurrency::RunOnGameThreadAndWait([&]() {
				LCReporter::ShowError(FText::Format(
					LOCTEXT("ALandscapeTexturer::ApplyToBodySphere::NotOneImage", "Apply To Body Sphere needs exactly one downloaded image, got {0}. Use a single WMS tile."),
					FText::AsNumber(DownloadedImages.Num())
				));
				return true;
			});
		}
		return false;
	}

	const TWeakObjectPtr<ALandscapeTexturer> WeakThis(this);
	const TWeakObjectPtr<UGlobalCoordinates> WeakCoordinates(GlobalCoordinates.Get());

	const FString& Image = DownloadedImages[0];
	const FString Reprojected = FPaths::GetPath(Image) / (FPaths::GetBaseFilename(Image) + "-sphere.tif");
	if (!GDALInterface::Warp(Image, Reprojected, "", GlobalCoordinates->CRS, true, 0)) return false;

	FVector4d Coordinates;
	if (!GDALInterface::GetCoordinates(Coordinates, Reprojected)) return false;

	int Width, Height;
	TArray<FColor> Colors;
	if (!GDALInterface::ReadColorsFromFile(Reprojected, Width, Height, Colors))
	{
		if (bIsUserInitiated)
		{
			Concurrency::RunOnGameThreadAndWait([&]() {
				LCReporter::ShowError(FText::Format(
					LOCTEXT("ALandscapeTexturer::ApplyToBodySphere::ReadColors", "Could not read colors from file {0}."),
					FText::FromString(Reprojected)
				));
				return true;
			});
		}
		return false;
	}

	return Concurrency::RunOnGameThreadAndWait([&]() {
		if (!WeakThis.IsValid() || !WeakCoordinates.IsValid()) return false;

		static const FName SphereTag("LCBodySphere");
		ALevelCoordinates* Body = ALevelCoordinates::GetBoundBody(this);

		AStaticMeshActor* Sphere = nullptr;
		for (TActorIterator<AStaticMeshActor> It(GetWorld()); It; ++It)
		{
			if (It->ActorHasTag(SphereTag) && (!Body || ALevelCoordinates::GetBoundBody(*It) == Body))
			{
				Sphere = *It;
				break;
			}
		}

		if (!IsValid(Sphere) || !IsValid(BodySphereMaterial))
		{
			if (bIsUserInitiated)
			{
				LCReporter::ShowError(LOCTEXT("ALandscapeTexturer::ApplyToBodySphere::NoSphere", "Could not find the body sphere of this texturer's body. Click Create World Map on its Level Coordinates first."));
			}
			return false;
		}

		UStaticMeshComponent* Component = Sphere->GetStaticMeshComponent();
		UTexture2D* Texture = UDecalCoordinates::CreateDecalTexture(Width, Height, Colors, Sphere, FString("T_BodySphere_") + GetActorNameOrLabel(), true);
		if (!IsValid(Texture)) return false;

		Sphere->Modify();
		Component->Modify();
		UMaterialInstanceDynamic* MID = UMaterialInstanceDynamic::Create(BodySphereMaterial, Component);
		MID->SetTextureParameterValue(FName("Texture"), Texture);
		GlobalCoordinates->SetSphereMappingParameters(MID, FVector2D(Coordinates[0], Coordinates[2]), FVector2D(Coordinates[1], Coordinates[3]));
		Component->SetMaterial(0, MID);

		if (bIsUserInitiated)
		{
			LCReporter::ShowInfo(
				FText::Format(
					LOCTEXT("ALandscapeTexturer::ApplyToBodySphere::Done", "Applied a {0}x{1} texture to {2}"),
					FText::AsNumber(Width), FText::AsNumber(Height), FText::FromString(Sphere->GetActorNameOrLabel())
				),
				"SuppressSpawnedDecalsInfo",
				LOCTEXT("SpawnedDecalsTitle", "Spawned Decals")
			);
		}
		return true;
	});
}


#undef LOCTEXT_NAMESPACE
