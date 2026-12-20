// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#include "LCWater/LCWaterFromSplines.h"
#include "LCWater/LogLCWater.h"
#include "Coordinates/GlobalCoordinates.h"
#include "OSMUserData/OSMUserData.h"
#include "LCCommon/LCBlueprintLibrary.h"

#include "Components/SplineComponent.h"
#include "Engine/World.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(LCWaterFromSplines)

ALCWaterFromSplines::ALCWaterFromSplines()
{
	SpawnedActorsPath = TEXT("WaterFromSplines");
}

namespace
{
	bool IsInnerRing(const UOSMUserData* OSMUserData)
	{
		const FString* Ring = UOSMUserData::FindField(OSMUserData, UOSMUserData::RingField);
		return Ring && *Ring == UOSMUserData::RingInner;
	}

	TArray<FString> GetWaterTypes(const UOSMUserData* OSMUserData)
	{
		TArray<FString> Types;
		for (const TCHAR* Key : { TEXT("water"), TEXT("waterway") })
		{
			if (const FString* Value = UOSMUserData::FindField(OSMUserData, Key)) Types.Add(*Value);
		}
		return Types;
	}
}

bool ALCWaterFromSplines::IsWater(const UOSMUserData* OSMUserData, bool bLine) const
{
	if (!IsValid(OSMUserData)) return true;

	if (bLine)
	{
		const FString* Waterway = UOSMUserData::FindField(OSMUserData, TEXT("waterway"));
		return !Waterway || !Waterway->IsEmpty();
	}

	bool bHasKey = false;
	for (const FString& Tag : AreaTags)
	{
		FString Key, Value;
		if (!Tag.Split(TEXT("="), &Key, &Value)) continue;

		const FString* Field = UOSMUserData::FindField(OSMUserData, *Key);
		if (!Field) continue;
		if (*Field == Value) return true;
		bHasKey = true;
	}
	return !bHasKey;
}

bool ALCWaterFromSplines::FollowsTerrain(const UOSMUserData* OSMUserData) const
{
	return GetWaterTypes(OSMUserData).ContainsByPredicate([this](const FString& Type) { return TerrainFollowingValues.Contains(Type); });
}

void ALCWaterFromSplines::OnSplinesFound(const TSet<TObjectPtr<USplineComponent>>& SplineComponents)
{
	InnerRings.Reset();
	for (USplineComponent* SplineComponent : SplineComponents)
	{
		if (!IsValid(SplineComponent) || Cast<ALCWaterBody>(SplineComponent->GetOwner())) continue;
		const UOSMUserData* OSMUserData = UOSMUserData::Get(SplineComponent);
		const FString* Polygon = UOSMUserData::FindField(OSMUserData, UOSMUserData::PolygonField);
		if (Polygon && IsInnerRing(OSMUserData)) InnerRings.Add(*Polygon, SplineComponent);
	}
}

bool ALCWaterFromSplines::SpawnActorForSpline(USplineComponent* SplineComponent, const UGlobalCoordinates* GlobalCoordinates, AActor*& OutActor)
{
	if (!IsValid(SplineComponent) || Cast<ALCWaterBody>(SplineComponent->GetOwner())) return true;
	const UOSMUserData* OSMUserData = UOSMUserData::Get(SplineComponent);
	if (IsInnerRing(OSMUserData)) return true;

	const bool bLine = !SplineComponent->IsClosedLoop();
	const int32 NumPoints = SplineComponent->GetNumberOfSplinePoints();
	if (NumPoints < (bLine ? 2 : 3))
	{
		UE_LOG(LogLCWater, Log, TEXT("Skipping water spline with too few points"));
		return true;
	}

	if (!IsWater(OSMUserData, bLine)) return true;

	ALCWaterBody* WaterBody = ALCWaterBody::Spawn(GetWorld(), GlobalCoordinates, FBox(ULCBlueprintLibrary::GetSplinePoints(SplineComponent)).GetCenter());
	if (!WaterBody) return false;

	WaterBody->Settings = Settings;
	WaterBody->bFollowTerrain = bLine || FollowsTerrain(OSMUserData);
	if (bLine) WaterBody->LineWidth = LineWidths.Get(IsValid(OSMUserData) ? OSMUserData->Fields : TMap<FString, FString>());
	if (const TOptional<double> Elevation = UOSMUserData::GetMeters(OSMUserData, TEXT("ele")); Elevation && !WaterBody->bFollowTerrain)
	{
		WaterBody->bOverrideElevation = true;
		WaterBody->Elevation = *Elevation * 100;
	}
	WaterBody->SplineComponent->SetClosedLoop(!bLine, false);
	CopySplinePoints(SplineComponent, WaterBody->SplineComponent);

	TArray<TWeakObjectPtr<USplineComponent>> Holes;
	if (const FString* Polygon = UOSMUserData::FindField(OSMUserData, UOSMUserData::PolygonField)) InnerRings.MultiFind(*Polygon, Holes);
	const FTransform WaterTransform = WaterBody->GetActorTransform();
	for (const TWeakObjectPtr<USplineComponent>& Hole : Holes)
	{
		if (!Hole.IsValid()) continue;
		WaterBody->Holes.AddDefaulted_GetRef().Points = ULCBlueprintLibrary::GetSplinePoints(Hole.Get(), WaterTransform);
	}

	OutActor = WaterBody;
	return true;
}

bool ALCWaterFromSplines::PrepareActor(AActor* Actor)
{
	return CastChecked<ALCWaterBody>(Actor)->Prepare();
}

bool ALCWaterFromSplines::BuildActor(AActor* Actor)
{
	return CastChecked<ALCWaterBody>(Actor)->BuildMesh();
}

bool ALCWaterFromSplines::FinishActor(AActor* Actor, FName)
{
	CastChecked<ALCWaterBody>(Actor)->Finish();
	return true;
}

void ALCWaterFromSplines::AbortActor(AActor* Actor)
{
	CastChecked<ALCWaterBody>(Actor)->Abort();
}

void ALCWaterFromSplines::OnCleanup()
{
	InnerRings.Reset();
}
