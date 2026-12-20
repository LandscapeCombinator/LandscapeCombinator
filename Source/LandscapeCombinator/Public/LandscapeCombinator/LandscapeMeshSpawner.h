// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#pragma once

#include "Coordinates/GlobalCoordinates.h"
#include "ImageDownloader/ImageDownloader.h"

#include "ConcurrencyHelpers/LCReporter.h"
#include "ConsoleHelpers/ExternalTool.h"
#include "LCCommon/LCGenerator.h"
#include "LCCommon/ActorSelection.h"
#include "LandscapeMesh.h"

#include "GenericPlatform/GenericPlatformMisc.h"
#include "Components/DynamicMeshComponent.h"
#include "Landscape.h"
#include "Engine/DecalActor.h"

#include "LandscapeMeshSpawner.generated.h"

#define LOCTEXT_NAMESPACE "FLandscapeCombinatorModule"

UCLASS(BlueprintType)
class LANDSCAPECOMBINATOR_API ALandscapeMeshSpawner : public AActor, public ILCGenerator
{
	GENERATED_BODY()

public:
	ALandscapeMeshSpawner();

	virtual TArray<UObject*> GetGeneratedObjects() const override;
	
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

	/********************
	 * General Settings *
	 ********************/

	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "LandscapeMeshSpawner",
		meta = (DisplayPriority = "-1")
	)
	/* Label of the landscape to create. */
	FString LandscapeMeshLabel = "SpawnedLandscapeMesh";

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "LandscapeMeshSpawner", meta = (DisplayPriority = "5"))
	/* Add the heightmaps to an existing landscape mesh */
	bool bReuseExistingMesh = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "LandscapeMeshSpawner",
		meta = (EditCondition = "bReuseExistingMesh", EditConditionHides, DisplayPriority = "6")
	)
	FActorSelection ExistingLandscapeMesh;

	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "LandscapeMeshSpawner",
		meta = (DisplayPriority = "1")
	)
	/* Material to apply to the landscape */
	TObjectPtr<UMaterialInterface> LandscapeMaterial = nullptr;

	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "LandscapeMeshSpawner",
		meta = (DisplayPriority = "2")
	)
	/* The scale in the Z-axis of your heightmap, ZScale = 1 corresponds to real-world size. */
	double ZScale = 1;

	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "LandscapeMeshSpawner",
		meta = (EditCondition = "!bReuseExistingMesh", EditConditionHides, DisplayPriority = "4")
	)
	/* Folder used to spawn the actors. This setting is unused when generating from a combination or from blueprints. */
	FName SpawnedActorsPath;
	
	UPROPERTY(
		VisibleAnywhere, BlueprintReadWrite, Category = "LandscapeMeshSpawner",
		meta = (DisplayPriority = "10", ShowOnlyInnerProperties)
	)
	TObjectPtr<UImageDownloader> HeightmapDownloader = nullptr;

	UPROPERTY(
		VisibleAnywhere, BlueprintReadWrite, Category = "LandscapeMeshSpawner",
		meta = (DisplayPriority = "11", ShowOnlyInnerProperties)
	)
	TObjectPtr<ULCPositionBasedGeneration> PositionBasedGeneration = nullptr;

	UPROPERTY(AdvancedDisplay, EditAnywhere, BlueprintReadWrite, Category = "LandscapeMeshSpawner", meta = (DisplayPriority = "11"))
	double SplitNormalsAngle = 0;

	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "LandscapeMeshSpawner",
		meta = (EditCondition = "!bReuseExistingMesh", EditConditionHides, DisplayPriority = "12")
	)
	bool bDeleteExistingMeshesBeforeSpawningMeshes = false;

	UPROPERTY(AdvancedDisplay, EditAnywhere, BlueprintReadWrite, Category = "LandscapeMeshSpawner", meta = (DisplayPriority = "13"))
	int HeightmapPriority = 0;

	/* Depth of the terrain where the altitude is exactly 0, in cm: many sources give no depth to the sea, which would leave its floor at the surface */
	UPROPERTY(AdvancedDisplay, EditAnywhere, BlueprintReadWrite, Category = "LandscapeMeshSpawner", meta = (ClampMin = "0", DisplayPriority = "13"))
	double UnknownSeaDepth = 0;

	UPROPERTY(AdvancedDisplay, EditAnywhere, BlueprintReadWrite, Category = "LandscapeMeshSpawner", meta = (DisplayPriority = "14"))
	/* How each grid quad is split into two triangles. */
	EGridSplitDirection GridSplitDirection = EGridSplitDirection::Checkerboard;

	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "LandscapeMeshSpawner",
		meta = (EditCondition = "!bReuseExistingMesh", EditConditionHides, DisplayPriority = "16")
	)
	/* Length of the apron along the tile edges, in cm, measured along its surface */
	double ApronLength = 10000.0;

	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "LandscapeMeshSpawner",
		meta = (EditCondition = "!bReuseExistingMesh", EditConditionHides, DisplayPriority = "17")
	)
	/* in degrees: the apron goes down this much steeper than the terrain slope at the edge, and never rises (a rising edge counts as flat) */
	double ApronExtraAngle = 30.0;

	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "LandscapeMeshSpawner",
		meta = (EditCondition = "!bReuseExistingMesh", EditConditionHides, ClampMin = "0.0", DisplayPriority = "18")
	)
	double InnerApronCellMultiplier = 1.25;

	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "LandscapeMeshSpawner",
		meta = (EditCondition = "!bReuseExistingMesh", EditConditionHides, ClampMin = "0.0", ClampMax = "85.0", DisplayPriority = "19")
	)
	double InnerApronExtraAngle = 45.0;

	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "LandscapeMeshSpawner",
		meta = (DisplayPriority = "20")
	)
	/* Query Only keeps traces (spline importer, reprojection) but removes physical collision. */
	TEnumAsByte<ECollisionEnabled::Type> CollisionEnabled = ECollisionEnabled::QueryAndPhysics;

	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "LandscapeMeshSpawner",
		meta = (DisplayPriority = "21")
	)
	FCollisionProfileName CollisionProfile;

	UPROPERTY(AdvancedDisplay,
		EditAnywhere, BlueprintReadWrite, Category = "LandscapeMeshSpawner",
		meta = (EditCondition = "!bReuseExistingMesh", EditConditionHides, DisplayPriority = "22")
	)
	/* Tags to add on the spawned landscape meshes. */
	TArray<FName> SpawnedLandscapeMeshesTags;

	
	/***********
	 * Actions *
	 ***********/

	/* Spawn the Landscape. */
	UFUNCTION(BlueprintCallable, CallInEditor, Category = "LandscapeMeshSpawner",
		meta = (DisplayPriority = "-1")
	)
	void SpawnLandscape() {
		GenerateFromGameThread(SpawnedActorsPath, true);
	};

	virtual bool OnGenerate(FName SpawnedActorsPathOverride, bool bIsUserInitiated) override;

	virtual bool Cleanup_Implementation(bool bSkipPrompt) override;

#if WITH_EDITOR
	virtual AActor* Duplicate(FName FromName, FName ToName) override;
#endif

	/* Delete the previously spawned landscape */
	UFUNCTION(BlueprintCallable, CallInEditor, Category = "LandscapeMeshSpawner",
		meta = (DisplayPriority = "0")
	)
	void DeleteLandscape();

protected:

	UPROPERTY(
		EditAnywhere, DuplicateTransient, Category = "LandscapeMeshSpawner",
		meta = (EditCondition = "false", EditConditionHides)
	)
	TArray<TSoftObjectPtr<ALandscapeMesh>> SpawnedLandscapeMeshes;
};

#undef LOCTEXT_NAMESPACE
