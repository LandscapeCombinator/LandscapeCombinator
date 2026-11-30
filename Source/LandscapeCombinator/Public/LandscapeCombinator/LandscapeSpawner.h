// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#pragma once

#include "Coordinates/GlobalCoordinates.h"
#include "ImageDownloader/ImageDownloader.h"
#include "ConcurrencyHelpers/Concurrency.h"
#include "ConsoleHelpers/ExternalTool.h"
#include "LCCommon/LCGenerator.h"
#include "LCCommon/ActorSelection.h"
#include "HeightmapModifier/BlendLandscape.h"

#include "GenericPlatform/GenericPlatformMisc.h"
#include "CoreMinimal.h"
#include "Landscape.h"
#include "Engine/DecalActor.h"
#include "WorldPartition/WorldPartition.h"
#include "Kismet/GameplayStatics.h"
#include "Landscape.h"
#include "LandscapeStreamingProxy.h"
#include "HAL/ThreadManager.h"

#include "Materials/Material.h"
#include "LandscapeSpawner.generated.h"

#define LOCTEXT_NAMESPACE "FLandscapeCombinatorModule"

UENUM(BlueprintType)
enum class EComponentsMethod : uint8
{
	/* Enter the Quads Per Section, Section per Components, and Components Counts manually */
	Manual,

	/* When the landscape components do not exactly match with the total size of the heightmaps,
	 * Unreal Engine adds some padding at the border. Check this option if you are willing to
	 * drop some data at the border in order to make your heightmaps match the landscape
	 * components. */
	AutoWithoutBorder,
	
	/* Let Unreal Engine decide the component count based on the heightmap resolution. */
	Auto,

	Preset_8129_8129,
	Preset_4033_4033,
	Preset_2017_2017,
	Preset_1009_1009,
	Preset_1009_1009_2,
	Preset_505_505,
	Preset_505_505_2,
	Preset_253_253,
	Preset_253_253_2,
	Preset_127_127,
	Preset_127_127_2,
};

UENUM(BlueprintType)
enum class EDecalCreation : uint8
{
	None,
	Mapbox,
	MapTiler UMETA(DisplayName = "MapTiler"),
};

UENUM(BlueprintType)
enum class ESpawnMethod : uint8
{
	CreateFreshLandscape,

	CreateFreshLandscapeIncrementally,

	/**
	 * This option lets you extend an existing landscape. It will apply the heightmaps to the
	 * landscape. It will add components as necessary to extend the landscape if the downloaded
	 * heightmaps extend beyond the current landscape size. The landscape needs to be already placed
	 * in the rough correct location for the downloaded heightmaps.
	 */
	ExtendExistingLandscape
};

UCLASS(BlueprintType)
class LANDSCAPECOMBINATOR_API ALandscapeSpawner : public AActor, public ILCGenerator
{
	GENERATED_BODY()

public:
	ALandscapeSpawner();
	
	virtual bool IsTileOutsideCoverage() override { return IsValid(HeightmapDownloader) && HeightmapDownloader->IsTileOutsideCoverage(); }
	virtual bool ConfigureForTiles(int Zoom, int MinX, int MaxX, int MinY, int MaxY) override
	{
		if (IsValid(HeightmapDownloader)) return HeightmapDownloader->ConfigureForTiles(Zoom, MinX, MaxX, MinY, MaxY, 0, bGeodeticTiles);
		else
		{
			LCReporter::ShowError(LOCTEXT("Error", "HeightmapDownloader is not set"));
			return false;
		}
	}

	virtual TArray<UObject*> GetGeneratedObjects() const override;

	/********************
	 * General Settings *
	 ********************/

	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "LandscapeSpawner",
		meta = (DisplayPriority = "1")
	)
	ESpawnMethod SpawnMethod = ESpawnMethod::CreateFreshLandscape;

	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "LandscapeSpawner",
		meta = (EditCondition = "SpawnMethod == ESpawnMethod::ExtendExistingLandscape", EditConditionHides, DisplayPriority = "2")
	)
	FActorSelection LandscapeToExtendSelection;

	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "LandscapeSpawner",
		meta = (EditCondition = "SpawnMethod != ESpawnMethod::ExtendExistingLandscape", EditConditionHides, DisplayPriority = "2")
	)
	/* Label of the landscape to create. */
	FString LandscapeLabel = "SpawnedLandscape";

	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "LandscapeSpawner",
		meta = (EditCondition = "SpawnMethod != ESpawnMethod::ExtendExistingLandscape", EditConditionHides, DisplayPriority = "5")
	)
	/* Tag to add on the spawned landscape. */
	FName LandscapeTag = "lc";

	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "LandscapeSpawner",
		meta = (EditCondition = "SpawnMethod != ESpawnMethod::ExtendExistingLandscape", EditConditionHides, DisplayPriority = "3")
	)
	/* Material to apply to the landscape */
	TObjectPtr<UMaterialInterface> LandscapeMaterial = nullptr;

	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "LandscapeSpawner",
		meta = (EditCondition = "SpawnMethod != ESpawnMethod::ExtendExistingLandscape", EditConditionHides, DisplayPriority = "6")
	)
	/**
	 * If you are using World Partition, check this option if you want to create landscape streaming proxies.
	 * This is useful if you have a large landscape, but it might slow things down for small landscapes.
	 * When using this option, it's important to use a preset for the component counts, or the generation
	 * will freeze or be very slow.
	 */
	bool bCreateLandscapeStreamingProxies = false;

	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "LandscapeSpawner",
		meta = (DisplayPriority = "7")
	)
	/* Folder used to spawn the actors. This setting is unused when generating from a combination or from blueprints. */
	FName SpawnedActorsPath;

	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "LandscapeSpawner",
		meta = (DisplayPriority = "3")
	)
	/* The scale in the Z-axis of your heightmap, ZScale = 1 corresponds to real-world size. */
	double ZScale = 1;


	/************
	 * Blending *
	 ************/

	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "LandscapeSpawner|Blending",
		meta = (DisplayPriority = "0")
	)
	/**
	 * This is used if you want to create a "hole" in another, larger background landscape, so that the
	 * newly spawned landscape doesn't get hidden by the background landscape.
	 */
	bool bBlendLandscapeWithAnotherLandscape = false;

	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "LandscapeSpawner|Blending",
		meta = (EditCondition = "bBLendLandscapeWithAnotherLandscape", EditConditionHides, DisplayPriority = "1", ShowOnlyInnerProperties)
	)
	TObjectPtr<UBlendLandscape> BlendLandscape;

	/**********
	 * Decals *
	 **********/

	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "LandscapeSpawner|Decals",
		meta = (DisplayPriority = "-10")
	)
	EDecalCreation DecalCreation = EDecalCreation::None;

	
	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "LandscapeSpawner|Decals",
		meta = (EditCondition = "DecalCreation != EDecalCreation::None", EditConditionHides, DisplayPriority = "-9")
	)
	TObjectPtr<UMaterialInterface> DecalMaterial =
		Cast<UMaterial>(
			StaticLoadObject(
				UMaterial::StaticClass(),
				nullptr,
				*FString("/Script/Engine.Material'/LandscapeCombinator/Materials/M_GeoDecal.M_GeoDecal'")
			)
		);

	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "LandscapeSpawner|Decals",
		meta = (EditCondition = "DecalCreation != EDecalCreation::None", EditConditionHides, DisplayPriority = "-5")
	)
	bool bDecalMergeImages = false;

	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "LandscapeSpawner|Decals",
		meta = (EditCondition = "DecalCreation != EDecalCreation::None", EditConditionHides, DisplayPriority = "0")
	)
	int DecalsSortOrder = 0;

	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "LandscapeSpawner|Decals",
		meta = (EditCondition = "DecalCreation == EDecalCreation::Mapbox && !HasMapboxToken()", EditConditionHides, DisplayPriority = "1")
	)
	FString Decals_Mapbox_Token = "";

	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "LandscapeSpawner|Decals",
		meta = (EditCondition = "DecalCreation == EDecalCreation::Mapbox", EditConditionHides, DisplayPriority = "2")
	)
	int Decals_Mapbox_Zoom = 9;

	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "LandscapeSpawner|Decals",
		meta = (EditCondition = "DecalCreation == EDecalCreation::Mapbox", EditConditionHides, DisplayPriority = "3")
	)
	bool Decals_Mapbox_2x = false;

	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "LandscapeSpawner|Decals",
		meta = (EditCondition = "DecalCreation == EDecalCreation::MapTiler && !HasMapTilerToken()", EditConditionHides, DisplayPriority = "1")
	)
	FString Decals_MapTiler_Token = "";

	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "LandscapeSpawner|Decals",
		meta = (EditCondition = "DecalCreation == EDecalCreation::MapTiler", EditConditionHides, DisplayPriority = "2")
	)
	int Decals_MapTiler_Zoom = 9;
	
	

	/********************
	 * Components Count *
	 ********************/	

	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "LandscapeSpawner|Components",
		meta = (
			EditCondition = "SpawnMethod != ESpawnMethod::ExtendExistingLandscape",
			EditConditionHides, DisplayPriority = "3"
		)
	)
	EComponentsMethod ComponentsMethod = EComponentsMethod::AutoWithoutBorder;
	
	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "LandscapeSpawner|Components",
		meta = (
			EditCondition = "SpawnMethod != ESpawnMethod::ExtendExistingLandscape && ComponentsMethod != EComponentsMethod::Auto && ComponentsMethod != EComponentsMethod::AutoWithoutBorder",
			EditConditionHides, DisplayPriority = "4"
		)
	)
	int QuadsPerSubsection;
	
	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "LandscapeSpawner|Components",
		meta = (
			EditCondition = "SpawnMethod != ESpawnMethod::ExtendExistingLandscape && ComponentsMethod != EComponentsMethod::Auto && ComponentsMethod != EComponentsMethod::AutoWithoutBorder",
			EditConditionHides, DisplayPriority = "5"
		)
	)
	int SectionsPerComponent;
	
	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "LandscapeSpawner|Components",
		meta = (
			EditCondition = "SpawnMethod != ESpawnMethod::ExtendExistingLandscape && ComponentsMethod != EComponentsMethod::Auto && ComponentsMethod != EComponentsMethod::AutoWithoutBorder",
			EditConditionHides, DisplayPriority = "6"
		)
	)
	FIntPoint ComponentCount;
	
	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "LandscapeSpawner|Components",
		meta = (
			EditCondition = "SpawnMethod != ESpawnMethod::ExtendExistingLandscape && bCreateLandscapeStreamingProxies",
			EditConditionHides, DisplayPriority = "7", ClampMin = "1"
		)
	)
	int WorldPartitionGridSize = 4;
	
	UPROPERTY(
		DuplicateTransient, VisibleAnywhere, BlueprintReadWrite, Category = "LandscapeSpawner",
		meta = (DisplayPriority = "10", ShowOnlyInnerProperties)
	)
	TObjectPtr<UImageDownloader> HeightmapDownloader = nullptr;
	
	UPROPERTY(BlueprintReadWrite, Category = "LandscapeSpawner")
	TObjectPtr<UImageDownloader> DecalDownloader = nullptr;

	UPROPERTY(
		VisibleAnywhere, BlueprintReadWrite, Category = "LandscapeSpawner",
		meta = (DisplayPriority = "11", ShowOnlyInnerProperties)
	)
	TObjectPtr<ULCPositionBasedGeneration> PositionBasedGeneration = nullptr;
	
	/***********
	 * Actions *
	 ***********/
	
#if WITH_EDITOR

	/* Spawn the Landscape. */
	UFUNCTION(BlueprintCallable, CallInEditor, Category = "LandscapeSpawner",
		meta = (DisplayPriority = "-1")
	)
	void SpawnLandscape() {
		GenerateFromGameThread(SpawnedActorsPath, true);
	};

	bool SpawnLandscape(FName SpawnedActorsPathOverride, bool bIsUserInitiated, TObjectPtr<ALandscape>& OutLandscape, TArray<ADecalActor*>& OutDecals);
	virtual bool OnGenerate(FName SpawnedActorsPathOverride, bool bIsUserInitiated) override;

	virtual bool Cleanup_Implementation(bool bSkipPrompt) override
	{
	if (GetGeneratorStatus() != EGeneratorStatus::Generating) Concurrency::SetCancelRequested(false);
		Modify();

		if (DeleteGeneratedObjects(bSkipPrompt))
		{
			SpawnedLandscape = nullptr;
			DecalActors.Empty();
			SpawnedLandscapeStreamingProxies.Empty();
			return true;
		}
		else
		{
			return false;
		}
	}
	virtual AActor* Duplicate(FName FromName, FName ToName) override;

#endif
	
	/* Delete the previously spawned landscape and decal. */
	UFUNCTION(BlueprintCallable, CallInEditor, Category = "LandscapeSpawner",
		meta = (DisplayPriority = "0")
	)
	void DeleteLandscape();

	/* Click this to force reloading the WMS Provider from the URL */
	UFUNCTION(BlueprintCallable, CallInEditor, Category = "LandscapeSpawner",
		meta = (EditCondition = "IsOGC()", EditConditionHides, DisplayPriority = "4")
	)
	void ForceReloadOGC()
	{
		if (HeightmapDownloader) HeightmapDownloader->ForceReloadOGC();
	}

	/* Click this to set the min and max coordinates to the largest possible bounds */
	UFUNCTION(BlueprintCallable, CallInEditor, Category = "LandscapeSpawner",
		meta = (EditCondition = "IsOGC()", EditConditionHides, DisplayPriority = "5")
	)
	void SetLargestPossibleCoordinates()
	{
		if (HeightmapDownloader) HeightmapDownloader->SetLargestPossibleCoordinates();
	}

	/* Click this to set the WMS coordinates from a Cube or any other actor */
	UFUNCTION(BlueprintCallable, CallInEditor, Category = "LandscapeSpawner",
		meta = (EditCondition = "IsOGC()", EditConditionHides, DisplayPriority = "6")
	)
	void SetSourceParameters()
	{
		if (HeightmapDownloader) HeightmapDownloader->SetSourceParameters();
	}
	
	UFUNCTION()
	void SetComponentCountFromMethod();

#if WITH_EDITOR

	void PostEditChangeProperty(struct FPropertyChangedEvent&);

 #endif

	UPROPERTY(EditAnywhere, BlueprintReadWrite, DuplicateTransient, Category = "LandscapeSpawner",
		meta = (EditCondition = "false", EditConditionHides)
	)
	TSoftObjectPtr<ALandscape> SpawnedLandscape = nullptr;

	UPROPERTY(EditAnywhere, DuplicateTransient, Category = "LandscapeSpawner",
		meta = (EditCondition = "false", EditConditionHides)
	)
	TArray<TSoftObjectPtr<ALandscapeStreamingProxy>> SpawnedLandscapeStreamingProxies;
	
	UPROPERTY(EditAnywhere, DuplicateTransient, Category = "LandscapeSpawner",
		meta = (EditCondition = "false", EditConditionHides)
	)
	TArray<TSoftObjectPtr<ADecalActor>> DecalActors;

protected:

	UFUNCTION()
	bool IsOGC()
	{
		return IsValid(HeightmapDownloader) && HeightmapDownloader->IsOGC();
	}

	UFUNCTION()
	bool IsMapbox()
	{
		return IsValid(HeightmapDownloader) && HeightmapDownloader->IsMapbox();
	}

	UFUNCTION()
	static bool HasMapboxToken();

	UFUNCTION()
	static bool HasMapTilerToken();
};

#undef LOCTEXT_NAMESPACE