// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#include "OSMUserData/OSMUserData.h"
#include "Components/ActorComponent.h"

UOSMUserData* UOSMUserData::Get(UActorComponent* Component)
{
	return IsValid(Component) ? Component->GetAssetUserData<UOSMUserData>() : nullptr;
}

const FString* UOSMUserData::FindField(const UOSMUserData* OSMUserData, const TCHAR* Key)
{
	return IsValid(OSMUserData) ? OSMUserData->Fields.Find(Key) : nullptr;
}

void UOSMUserData::Set(UActorComponent* Component, const TMap<FString, FString>& Fields)
{
	if (!IsValid(Component)) return;

	UOSMUserData* OSMUserData = NewObject<UOSMUserData>(Component);
	OSMUserData->Fields = Fields;
	Component->AddAssetUserData(OSMUserData);
}

void UOSMUserData::Copy(UActorComponent* From, UActorComponent* To)
{
	if (const UOSMUserData* Source = Get(From)) Set(To, Source->Fields);
}

namespace
{
	TOptional<double> SplitNumber(const FString& Text, FString& OutRest)
	{
		const FString Trimmed = Text.TrimStart();
		int32 End = Trimmed.StartsWith(TEXT("-")) ? 1 : 0;
		while (End < Trimmed.Len() && (FChar::IsDigit(Trimmed[End]) || Trimmed[End] == TEXT('.'))) End++;
		OutRest = Trimmed.Mid(End).TrimStartAndEnd();

		double Number = 0;
		return LexTryParseString(Number, *Trimmed.Left(End)) ? Number : TOptional<double>();
	}
}

TOptional<double> UOSMUserData::GetMeters(const UOSMUserData* OSMUserData, const TCHAR* Key)
{
	const FString* Field = FindField(OSMUserData, Key);
	return Field ? ParseMeters(*Field) : TOptional<double>();
}

TOptional<double> UOSMUserData::ParseMeters(const FString& Field)
{
	FString Value, Unit;
	if (!Field.Split(TEXT(";"), &Value, nullptr)) Value = Field;
	const TOptional<double> Number = SplitNumber(Value, Unit);
	if (!Number) return TOptional<double>();

	if (Unit.IsEmpty() || Unit == TEXT("m")) return *Number;
	if (Unit == TEXT("km")) return *Number * 1000;
	if (Unit == TEXT("ft") || Unit == TEXT("'")) return *Number * 0.3048;
	if (Unit.StartsWith(TEXT("'")) && Unit.EndsWith(TEXT("\"")))
	{
		FString Rest;
		const TOptional<double> Inches = SplitNumber(Unit.Mid(1), Rest);
		if (Inches && Rest == TEXT("\"")) return *Number * 0.3048 + *Inches * 0.0254;
	}
	return TOptional<double>();
}
