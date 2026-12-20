// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#pragma once

#include "LCCommon/ActorSelection.h"
#include "LCCommon/ActorsGenerator.h"
#include "LCWater/LCWaterBody.h"
#include "LCWater/LCWaterLineWidths.h"

#include "LCWaterFromTerrainShapes.generated.h"

struct FLCTerrainShape;
class UGlobalCoordinates;
class OGRCoordinateTransformation;

USTRUCT()
struct FLCBuiltWaterEntry
{
	GENERATED_BODY()

	UPROPERTY()
	TObjectPtr<AActor> Source = nullptr;

	UPROPERTY()
	int32 Index = INDEX_NONE;

	UPROPERTY()
	int32 Revision = 0;

	UPROPERTY()
	TObjectPtr<ALCWaterBody> Body = nullptr;

	UPROPERTY()
	bool bEmpty = false;
};

/* Water over the terrain shapes that dig its bed: one water body per lake, river or stream, whatever the number of terrain tiles under it.
 * The heights come from the shapes. A river is built where they are known, and replaced by a longer one when more of its bed is dug. */
UCLASS(PrioritizeCategories = "Water")
class LCWATER_API ALCWaterFromTerrainShapes : public AActorsGenerator
{
	GENERATED_BODY()

public:
	ALCWaterFromTerrainShapes();

	/* Terrain Shapes actors that dig the beds */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Water")
	FActorSelection TerrainShapesSelection;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Water")
	FLCWaterSettings Settings;

	/* Width of the shapes that are lines */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Water")
	FLCWaterLineWidths LineWidths;

	/* Tag of the water bodies and of their splines */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Water")
	FName WaterTag = TEXT("Water");

	virtual bool NeedsGeneration() override;
	virtual void GetUnreadyAreas(TArray<FVector4d>& OutAreas, const TArray<FLCGenerationPosition>* ExtraPositions = nullptr) override;

	UFUNCTION(BlueprintCallable, CallInEditor, Category = "Water", meta = (DisplayName = "Generate Water"))
	void GenerateWater() { GenerateFromGameThread(FName(), true); }

	UFUNCTION(BlueprintCallable, CallInEditor, Category = "Water", meta = (DisplayName = "Clear Water"))
	void ClearWater() { Execute_Cleanup(this, false); }

protected:
	virtual bool BeginGeneration() override;
	virtual TArray<FLCActorSpawner> GetSpawners(bool bIsUserInitiated) override;
	virtual bool BuildsActorsOffGameThread() const override { return true; }
	virtual bool PrepareActor(AActor* Actor) override;
	virtual bool BuildActor(AActor* Actor) override;
	virtual bool FinishActor(AActor* Actor, FName SpawnedActorsPathOverride) override;
	virtual void AbortActor(AActor* Actor) override;
	virtual void OnCleanup() override;

private:
	struct FShapeId
	{
		TWeakObjectPtr<AActor> Source;
		int32 Index = INDEX_NONE;

		bool operator==(const FShapeId& Other) const { return Source == Other.Source && Index == Other.Index; }
		friend uint32 GetTypeHash(const FShapeId& Id) { return HashCombineFast(GetTypeHash(Id.Source), GetTypeHash(Id.Index)); }
	};

	struct FBuiltWater
	{
		int32 Revision = 0;
		TWeakObjectPtr<ALCWaterBody> Body;
		bool bEmpty = false;
	};

	UPROPERTY(DuplicateTransient)
	TArray<FLCBuiltWaterEntry> BuiltWaterEntries;

	mutable TMap<FShapeId, FBuiltWater> BuiltWater;
	mutable bool bBuiltWaterLoaded = false;

	void EnsureBuiltWaterLoaded() const;
	void SyncBuiltWaterEntries();
	bool HasStaleWater() const;
	TArray<FShapeId> FindChangedShapes() const;
	static const FLCTerrainShape* FindShape(const FShapeId& Id);
	ALCWaterBody* SpawnWater(const FLCTerrainShape& Shape, const UGlobalCoordinates* GlobalCoordinates, OGRCoordinateTransformation* FromWGS84);
};
