// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#pragma once

#include "Coordinates/LevelCoordinates.h"
#include "Coordinates/LCMaterialBinding.h"
#include "ImageDownloader/ImageDownloader.h"
#include "LCCommon/LCGenerator.h"
#include "LCCommon/ActorSelection.h"
#include "ConcurrencyHelpers/Concurrency.h"

#include "CoreMinimal.h"
#include "Landscape.h"
#include "Engine/DecalActor.h"

#include "Materials/Material.h"
#include "LandscapeTexturer.generated.h"

UENUM(BlueprintType)
enum class ETexturerOutput : uint8
{
	Decal,
	MaterialLayer UMETA(DisplayName = "Material Layer")
};

#define LOCTEXT_NAMESPACE "FLandscapeCombinatorModule"

UCLASS(BlueprintType)
class LANDSCAPECOMBINATOR_API ALandscapeTexturer : public AActor, public ILCGenerator
{
	GENERATED_BODY()

public:
	ALandscapeTexturer();

	/***********
	 * Actions *
	 ***********/
	
	virtual bool IsTileOutsideCoverage() override { return IsValid(ImageDownloader) && ImageDownloader->IsTileOutsideCoverage(); }
	virtual bool ConfigureForTiles(int Zoom, int MinX, int MaxX, int MinY, int MaxY) override
	{
		if (IsValid(ImageDownloader)) return ImageDownloader->ConfigureForTiles(Zoom, MinX, MaxX, MinY, MaxY, 2, bGeodeticTiles);
		else
		{
			LCReporter::ShowError(LOCTEXT("Error", "ImageDownloader is not set"));
			return false;
		}
	}

	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "LandscapeTexturer",
		meta = (DisplayPriority = "-1")
	)
	/* Folder used to spawn the actors. This setting is unused when generating from a combination or from blueprints. */
	FName SpawnedActorsPath;

	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "LandscapeTexturer",
		meta = (EditCondition = "Output == ETexturerOutput::Decal", EditConditionHides, DisplayPriority = "0")
	)
	TObjectPtr<UMaterialInterface> DecalMaterial = nullptr;

	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "LandscapeTexturer",
		meta = (EditCondition = "Output == ETexturerOutput::Decal", EditConditionHides, DisplayPriority = "1")
	)
	int DecalsSortOrder = 0;

	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "LandscapeTexturer",
		meta = (EditCondition = "Output == ETexturerOutput::Decal", EditConditionHides, DisplayPriority = "2")
	)
	bool bDeleteOldDecalsWhenCreatingDecals = false;

	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "LandscapeTexturer",
		meta = (DisplayPriority = "3")
	)
	bool bApplyToBodySphere = false;

	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "LandscapeTexturer",
		meta = (EditCondition = "bApplyToBodySphere", EditConditionHides, DisplayPriority = "4")
	)
	TObjectPtr<UMaterialInterface> BodySphereMaterial =
		Cast<UMaterial>(
			StaticLoadObject(
				UMaterial::StaticClass(),
				nullptr,
				*FString("/Script/Engine.Material'/LandscapeCombinator/Materials/M_GeoSphere.M_GeoSphere'")
			)
		);

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "LandscapeTexturer")
	ETexturerOutput Output = ETexturerOutput::Decal;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "LandscapeTexturer|MaterialLayer", meta = (EditCondition = "Output == ETexturerOutput::MaterialLayer", EditConditionHides))
	FActorSelection MaterialTargetSelection;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "LandscapeTexturer|MaterialLayer", meta = (EditCondition = "Output == ETexturerOutput::MaterialLayer", EditConditionHides))
	FName SatelliteLayerName;

	void RemoveMaterialBindings();
	bool BindImagesToMaterialLayer(TObjectPtr<UGlobalCoordinates> GlobalCoordinates, const TArray<FString>& Images, bool bIsUserInitiated, TArray<TSoftObjectPtr<UObject>>& OutObjects);

	virtual TArray<UObject*> GetGeneratedObjects() const override
	{
		TArray<UObject*> Result;
		for (auto &DecalActor : DecalActors)
		{
			if (DecalActor.IsValid()) Result.Add(DecalActor.Get());
		}
		for (const FLCBoundTile& Tile : LayerTiles)
		{
			if (IsValid(Tile.Texture)) Result.Add(Tile.Texture);
		}
		return Result;
	}

	virtual bool OnGenerate(FName SpawnedActorsPathOverride, bool bIsUserInitiated) override
	{
		const FLCGenerationJob Job = PrepareGeneration(SpawnedActorsPathOverride, bIsUserInitiated);
		TArray<TSoftObjectPtr<UObject>> NewObjects;
		return Job && Job(NewObjects);
	}

	virtual FLCGenerationJob PrepareGeneration(FName SpawnedActorsPathOverride, bool bIsUserInitiated) override;

	virtual bool RefreshGeneratedTiles_GameThread(bool bIsUserInitiated) override;

	virtual bool SupportsConcurrentGeneration() override
	{
		return IsValid(ImageDownloader) && ImageDownloader->IsParallelDownloadEnabled() &&
			Output == ETexturerOutput::Decal && !bApplyToBodySphere && !bDeleteOldDecalsWhenCreatingDecals;
	}

	virtual bool Cleanup_Implementation(bool bSkipPrompt) override
	{
		ResetCancelIfIdle();
		Modify();

		if (DeleteGeneratedObjects(bSkipPrompt))
		{
			DecalActors.Empty();
			LayerTiles.Empty();
			RemoveMaterialBindings();
			return true;
		}
		else return false;
	}

	void DownloadImages(TFunction<void(bool)> OnComplete);
	
	/* Download an image and create a decal. */
	UFUNCTION(BlueprintCallable, CallInEditor, Category = "LandscapeTexturer",
		meta = (DisplayPriority = "10")
	)
	void CreateDecals() { 
		GenerateFromGameThread(SpawnedActorsPath, true);
	}
	
	/* Delete all decal actors asoociated with this Landscape Texturer */
	UFUNCTION(BlueprintCallable, CallInEditor, Category = "LandscapeTexturer",
		meta = (DisplayPriority = "10")
	)
	void ClearDecals() { Execute_Cleanup(this, false); }
	
	bool CreateDecals(TObjectPtr<UGlobalCoordinates> GlobalCoordinates, HMFetcher& ImagesFetcher, FName SpawnedActorsPathOverride, bool bIsUserInitiated, TArray<TSoftObjectPtr<UObject>>& OutObjects);

	/* Click this to force reloading the WMS Provider from the URL */
	UFUNCTION(BlueprintCallable, CallInEditor, Category = "LandscapeTexturer",
		meta = (EditCondition = "IsOGC()", EditConditionHides, DisplayPriority = "13")
	)
	void ForceReloadOGC()
	{
		if (ImageDownloader) ImageDownloader->ForceReloadOGC();
	}

	/* Click this to set the min and max coordinates to the largest possible bounds */
	UFUNCTION(BlueprintCallable, CallInEditor, Category = "LandscapeTexturer",
		meta = (EditCondition = "IsOGC()", EditConditionHides, DisplayPriority = "14")
	)
	void SetLargestPossibleCoordinates()
	{
		if (ImageDownloader) ImageDownloader->SetLargestPossibleCoordinates();
	}

	/* Click this to set the WMS coordinates from a Cube or any other actor */
	UFUNCTION(BlueprintCallable, CallInEditor, Category = "LandscapeTexturer",
		meta = (EditCondition = "IsOGC()", EditConditionHides, DisplayPriority = "15")
	)
	void SetSourceParameters()
	{
		if (ImageDownloader) ImageDownloader->SetSourceParameters();
	}

	/********************
	 * Image Downloader *
	 ********************/
	
	UPROPERTY(
		VisibleAnywhere, Category = "LandscapeTexturer",
		meta = (DisplayPriority = "20")
	)
	TObjectPtr<UImageDownloader> ImageDownloader;

	UPROPERTY(
		VisibleAnywhere, Category = "LandscapeTexturer",
		meta = (DisplayPriority = "21")
	)
	TObjectPtr<ULCPositionBasedGeneration> PositionBasedGeneration = nullptr;

protected:

	bool ApplyToBodySphere(TObjectPtr<UGlobalCoordinates> GlobalCoordinates, const TArray<FString>& DownloadedImages, bool bIsUserInitiated);

	UPROPERTY(
		EditAnywhere, DuplicateTransient, Category = "LandscapeTexturer",
		meta = (EditCondition = "false", EditConditionHides, DisplayPriority = "1000")
	)
	TArray<TSoftObjectPtr<ADecalActor>> DecalActors;

	UPROPERTY(DuplicateTransient)
	TArray<FLCBoundTile> LayerTiles;
};

#undef LOCTEXT_NAMESPACE