// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#pragma once

#include "GameFramework/Pawn.h"
#include "Kismet/BlueprintFunctionLibrary.h"
#include "GameFramework/Actor.h"
#include "Components/SplineComponent.h"
#include "LCBlueprintLibrary.generated.h"

#define LOCTEXT_NAMESPACE "FLandscapeCombinatorModule"

UCLASS()
class LCCOMMON_API ULCBlueprintLibrary : public UBlueprintFunctionLibrary
{
	GENERATED_BODY()

public:

	UFUNCTION(BlueprintCallable, Category="LandscapeCombinator")
	static void SortByLabel(UPARAM(ref) TArray<AActor*>& Actors);

	/* Similar to UGameplayStatics::GetAllActorsOfClassWithTag, but with the correct type */
	template<typename T>
	static void GetSortedActorsOfClassWithTag(const UWorld* World, FName Tag, TArray<T*>& OutActors);

	UFUNCTION(BlueprintCallable, Category="LandscapeCombinator")
	static FString Replace(FString Original, FString String1, FString String2);

	UFUNCTION(BlueprintCallable, Category="LandscapeCombinator")
	static FName ReplaceName(FName Original, FName String1, FName String2);

	UFUNCTION(BlueprintCallable, Category="LandscapeCombinator")
	static bool GetCmPerPixelForCRS(FString CRS, int &CmPerPixel);

	UFUNCTION(BlueprintCallable, Category="LandscapeCombinator")
	static bool GetEditorViewClientPosition(FVector &OutPosition);

	UFUNCTION(BlueprintCallable, Category="LandscapeCombinator")
	static bool GetFirstPlayerPosition(const UWorld *World, FVector &OutPosition);

	template<class T>
	static int GetRandomIndex(const TArray<T> &WeightedElements, const FRandomStream* RandomStream = nullptr)
	{
		int NumWeights = WeightedElements.Num();
		if (NumWeights == 0) return -1;

		double TotalWeight = 0.0;
		for (const auto &Element: WeightedElements) TotalWeight += Element.Weight;

		const double RandomValue = RandomStream ? RandomStream->FRandRange(0.0, TotalWeight) : FMath::RandRange(0.0, TotalWeight);
		double CurrentWeight = 0.0;
		for (int i = 0; i < NumWeights; i++)
		{
			CurrentWeight += WeightedElements[i].Weight;
			if (RandomValue <= CurrentWeight) return i;
		}
		return -1;
	}

	/* First hit of an actor with this tag, through the other actors */
	static bool TraceActorWithTag(const UWorld* World, const FVector& Start, const FVector& End, FName Tag, FHitResult& OutHit);

	UFUNCTION(BlueprintCallable, Category="LandscapeCombinator")
	static TArray<AActor*> FindActors(UWorld *World, FName Tag);

	UFUNCTION(BlueprintCallable, Category="LandscapeCombinator")
	static void AddActorTag(AActor* Actor, FName Tag);

	static void ClearWorldTagCache();

	static TSet<TObjectPtr<USplineComponent>> GetSplineComponents(const TSet<UObject*>& Actors);

	static TSet<TObjectPtr<USplineComponent>> FindSplineComponents(UWorld *World, bool bIsUserInitiated, FName Tag, FName ComponentTag);

	static TArray<FVector> GetSplinePoints(const USplineComponent* SplineComponent, const FTransform& Frame = FTransform::Identity);

	static const FName NoPushComponentTag;

	static bool FindPushOffset(TWeakObjectPtr<AActor> Actor, UPrimitiveComponent* TestComponent, FName RequiredPusherTag, int MaxSteps, double StepSize, FVector& OutOffset, bool bShowDebug);

#if WITH_EDITOR

	UFUNCTION(BlueprintCallable, Category="LandscapeCombinator")
	static void SetFolderPath2(AActor *Actor, FName FolderPathOverride, FName FolderPath);

	static bool HasActor(UWorld &World, FFolder Folder);

	static void DeleteFolder(UWorld &World, FFolder Folder);

#endif
};

#undef LOCTEXT_NAMESPACE
