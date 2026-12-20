// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#include "LCCommon/NodeGenerator.h"
#include "ConcurrencyHelpers/Concurrency.h"

UNodeGenerator* UNodeGenerator::Generate(
		const UObject* WorldContextObject,
		TScriptInterface<ILCGenerator> Generator,
		FName SpawnedActorsPath)
{
	UNodeGenerator* Node = NewObject<UNodeGenerator>();
	Node->SpawnedActorsPath = SpawnedActorsPath;
	Node->Generator = Generator;
	Node->RegisterWithGameInstance(WorldContextObject);
	Node->SetFlags(RF_StrongRefOnFrame);
	return Node;
}

void UNodeGenerator::Cancel()
{
	if (Generator.GetInterface()) Generator.GetInterface()->CancelGeneration();
}

void UNodeGenerator::Activate()
{
	if (Generator.GetInterface())
	{
		AddToRoot();
		Generator.GetInterface()->GenerateFromGameThread(SpawnedActorsPath, true, [this](bool bSuccess) { Concurrency::RunOnGameThread([this, bSuccess]() { TaskComplete(bSuccess); }); });
	}
}

void UNodeGenerator::TaskComplete(bool bSuccess)
{
	if (bSuccess) OnSuccess.Broadcast();
	else OnFailure.Broadcast();
	RemoveFromRoot();
	SetReadyToDestroy();
}
