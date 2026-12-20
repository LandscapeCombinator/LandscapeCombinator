// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#include "LCCommon/LCPositionBasedGeneration.h"

void ULCPositionBasedGeneration::ClearGeneratedTilesCache()
{
	GeneratedTiles.Empty();
	PendingTiles.Empty();
	NumWaitingTiles = 0;
	WaitingFor.Reset();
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

TArray<UObject*> ULCPositionBasedGeneration::EvictTiles(const TSet<FTile>& WantedTiles)
{
	if (MaxTiles <= 0 || GeneratedTiles.Num() <= MaxTiles) return {};

	Modify();
	TSet<TSoftObjectPtr<UObject>> Kept, Evicted;
	for (auto It = GeneratedTiles.CreateIterator(); It; ++It)
	{
		const bool bWanted = WantedTiles.Contains(It->Key);
		(bWanted ? Kept : Evicted).Append(It->Value.Objects);
		if (!bWanted) It.RemoveCurrent();
	}

	TArray<UObject*> Objects;
	const TArray<TSoftObjectPtr<UObject>> Destroyed = Evicted.Difference(Kept).Array();
	for (const TSoftObjectPtr<UObject>& Object : Destroyed)
	{
		if (UObject* Resolved = Object.Get()) Objects.Add(Resolved);
	}
	if (!Destroyed.IsEmpty()) OnTilesDestroyed.Broadcast(Destroyed);
	return Objects;
}
