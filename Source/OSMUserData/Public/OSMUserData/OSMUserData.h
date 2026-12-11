// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#pragma once

#include "Engine/AssetUserData.h"

#include "OSMUserData.generated.h"

class UActorComponent;

#define LOCTEXT_NAMESPACE "FOSMUserDataModule"

UCLASS()
class OSMUSERDATA_API UOSMUserData : public UAssetUserData
{
	GENERATED_BODY()

public:
	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "OSMUserData",
		meta = (EditConditionHides, DisplayPriority = "1")
	)
	TMap<FString, FString> Fields;

	static UOSMUserData* Get(UActorComponent* Component);

	static const FString* FindField(const UOSMUserData* OSMUserData, const TCHAR* Key);

	static void Set(UActorComponent* Component, const TMap<FString, FString>& Fields);

	static void Copy(UActorComponent* From, UActorComponent* To);

	static TOptional<double> GetMeters(const UOSMUserData* OSMUserData, const TCHAR* Key);
};

#undef LOCTEXT_NAMESPACE
