// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#pragma once

#include "Engine/DecalActor.h"

#include "DecalCoordinates.generated.h"

class ALevelCoordinates;
class UGlobalCoordinates;

#define LOCTEXT_NAMESPACE "FCoordinatesModule"

UCLASS(BlueprintType, meta = (BlueprintSpawnableComponent))
class COORDINATES_API UDecalCoordinates : public UActorComponent
{
	GENERATED_BODY()

public:
	UDecalCoordinates();

	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "DecalCoordinates",
		meta = (DisplayPriority = "1")
	)
	FString PathToGeoreferencedImage;

	/* Move the Decal Actor to the correct position with respect to the global coordinate system. */
	UFUNCTION(BlueprintCallable, CallInEditor, Category = "DecalCoordinates",
		meta = (DisplayPriority = "5")
	)
	bool PlaceDecal(UMaterialInterface *Material);

	static bool PlaceDecal(TWeakObjectPtr<UDecalCoordinates> WeakThis, TWeakObjectPtr<UMaterialInterface> WeakMaterial, FVector4d &OutCoordinates);

	virtual void OnRegister() override;
	static bool ApplyDecalTexture(TWeakObjectPtr<UDecalCoordinates> WeakThis);
	void RefreshSphereMapping(const UGlobalCoordinates* GlobalCoordinates);
	FString ReprojectedImagePath() const;
	bool bTextureApplied = false;

	UPROPERTY()
	TObjectPtr<UMaterialInterface> DecalMaterial;

	UPROPERTY()
	bool bSphereDecal = false;

	UPROPERTY()
	FVector2D DecalBoundsMin = FVector2D::ZeroVector;

	UPROPERTY()
	FVector2D DecalBoundsMax = FVector2D::ZeroVector;

	UPROPERTY()
	FVector2D DecalWorldBoundsMin = FVector2D::ZeroVector;

	UPROPERTY()
	FVector2D DecalWorldBoundsMax = FVector2D::ZeroVector;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "DecalCoordinates|Internal")
	TObjectPtr<UTexture2D> Texture;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "DecalCoordinates")
	double FadeDistance = 0;

	void SetFadeDistance(double InFadeDistance);

	static UMaterialInterface* ResolveDecalMaterial(UMaterialInterface* Material, bool bSphere);

private:
	UPROPERTY()
	TObjectPtr<UMaterialInterface> DefaultFlatDecalMaterial;

	UPROPERTY()
	TObjectPtr<UMaterialInterface> DefaultSphereDecalMaterial;

public:

	static TWeakObjectPtr<ADecalActor> CreateDecal(TWeakObjectPtr<UWorld> World, TWeakObjectPtr<UMaterialInterface> Material, FString Path);
	static TArray<TWeakObjectPtr<ADecalActor>> CreateDecals(TWeakObjectPtr<UWorld> World, TWeakObjectPtr<UMaterialInterface> Material, TArray<FString> Paths, TWeakObjectPtr<ALevelCoordinates> Body = nullptr);
	static TWeakObjectPtr<ADecalActor> CreateDecal(TWeakObjectPtr<UWorld> World, TWeakObjectPtr<UMaterialInterface> Material, FString Path, FVector4d &OutCoordinates, TWeakObjectPtr<ALevelCoordinates> Body = nullptr);

	static UMaterialInstanceDynamic* SetDecalTextureFromColors(
		UDecalComponent* Decal, UMaterialInterface* Material,
		int Width, int Height, TArray<FColor>& Colors, UObject* Outer, FString TextureName
	);
	static UTexture2D* CreateDecalTexture(int Width, int Height, TArray<FColor>& Colors, UObject* Outer, FString TextureName, bool bSaveWithOuter = false);
	static UTexture2D* CreateMaskTexture(int Width, int Height, const TArray<uint8>& Mask, UObject* Outer, FString TextureName, bool bSaveWithOuter = false);
	static FString ReprojectedPath(const FString& Image);
	static bool ReprojectImage(const FString& Image, TWeakObjectPtr<UGlobalCoordinates> WeakCoordinates, FVector4d& OutCRSBounds, FVector4d& OutWorldBounds);
	static bool ReadTextureColors(const FString& Image, int& Width, int& Height, TArray<FColor>& Colors);
	static UMaterialInstanceDynamic* SetDecalTexture(UDecalComponent* Decal, UMaterialInterface* Material, UTexture2D* DecalTexture, UObject* Outer);
};

#undef LOCTEXT_NAMESPACE