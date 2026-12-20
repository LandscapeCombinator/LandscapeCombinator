// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#include "LCCommon/LCPositionBasedGeneration.h"
#include "LCCommon/LCGenerator.h"

void ULCPositionBasedGeneration::ClearGeneratedTilesCache()
{
	GeneratedTiles.Empty();
	PendingTiles.Empty();
	NumWaitingTiles = 0;
	WaitingFor.Reset();
	ILCGenerator::BumpGlobalGenerationVersion();
}

TSet<UObject*> ULCPositionBasedGeneration::GetGeneratedObjects() const
{
	TSet<UObject*> Objects;
	for (const TPair<FTile, FTileRecord>& Record : GeneratedTiles)
	{
		for (const TSoftObjectPtr<UObject>& Object : Record.Value.Objects) Objects.Add(Object.Get());
	}
	return Objects;
}

TSet<UObject*> ULCPositionBasedGeneration::EvictTiles(const TArray<FTile>& Tiles)
{
	Modify();
	TSet<TSoftObjectPtr<UObject>> Evicted;
	bool bRemovedAny = false;
	for (const FTile& Tile : Tiles)
	{
		FTileRecord Record;
		if (GeneratedTiles.RemoveAndCopyValue(Tile, Record))
		{
			bRemovedAny = true;
			Evicted.Append(Record.Objects);
		}
	}
	for (const TPair<FTile, FTileRecord>& Kept : GeneratedTiles)
	{
		for (const TSoftObjectPtr<UObject>& Object : Kept.Value.Objects) Evicted.Remove(Object);
	}

	TSet<UObject*> Objects;
	for (const TSoftObjectPtr<UObject>& Object : Evicted)
	{
		if (UObject* Resolved = Object.Get()) Objects.Add(Resolved);
	}
	if (!Evicted.IsEmpty()) OnTilesDestroyed.Broadcast(Evicted.Array());
	if (bRemovedAny) ILCGenerator::BumpGlobalGenerationVersion();
	return Objects;
}
