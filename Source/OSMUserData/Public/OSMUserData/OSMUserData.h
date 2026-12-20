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
	static constexpr const TCHAR* RingField = TEXT("lc_ring");
	static constexpr const TCHAR* RingOuter = TEXT("outer");
	static constexpr const TCHAR* RingInner = TEXT("inner");

	static constexpr const TCHAR* PolygonField = TEXT("lc_polygon");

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

	static TOptional<double> ParseMeters(const FString& Field);
};

#undef LOCTEXT_NAMESPACE
