// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"

#include "SplineImporter/GDALImporter.h"
#include "SplineImporter/OGRArealIndex.h"
#include "GDALInterface/GDALInterface.h"
#include "Coordinates/LCMaterialBinding.h"

#include "Materials/Material.h"
#include "OGRGeometry.generated.h"

class UDecalComponent;
class UMaterialInterface;
class UTexture2D;

UCLASS(BlueprintType)
class SPLINEIMPORTER_API AOGRGeometry : public AGDALImporter
{
	GENERATED_BODY()

public:

	AOGRGeometry();

	/* Tag to apply to the current actor when importing the area. */
	UPROPERTY(AdvancedDisplay, EditAnywhere, BlueprintReadWrite, Category = "GDALImporter",
		meta = (DisplayPriority = "5")
	)
	FName AreaTag;

	UPROPERTY(AdvancedDisplay, EditAnywhere, BlueprintReadWrite, Category = "GDALImporter",
		meta = (DisplayPriority = "6")
	)
	bool bClearGeometryBeforeImporting = true;

	/* Keep only the features whose OSM id modulo Feature Subset Count equals Feature Subset Index, to split one source into several masks. 1 keeps every feature. */
	UPROPERTY(AdvancedDisplay, EditAnywhere, BlueprintReadWrite, Category = "GDALImporter",
		meta = (DisplayPriority = "7", ClampMin = "1")
	)
	int32 FeatureSubsetCount = 1;

	UPROPERTY(AdvancedDisplay, EditAnywhere, BlueprintReadWrite, Category = "GDALImporter",
		meta = (DisplayPriority = "8", ClampMin = "0", EditCondition = "FeatureSubsetCount > 1")
	)
	int32 FeatureSubsetIndex = 0;

	/* Show a colored decal overlay of Geometry on the landscape. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "GDALImporter|Preview",
		meta = (DisplayPriority = "10")
	)
	bool bShowGeometryPreview = false;

	UPROPERTY(AdvancedDisplay, EditAnywhere, BlueprintReadWrite, Category = "GDALImporter|Preview",
		meta = (DisplayPriority = "11")
	)
	TObjectPtr<UMaterialInterface> PreviewMaterial = nullptr;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "GDALImporter|Preview", meta = (DisplayPriority = "12"))
	int32 PreviewResolution = 256;

	UPROPERTY(AdvancedDisplay, EditAnywhere, BlueprintReadWrite, Category = "GDALImporter|Preview", meta = (DisplayPriority = "13"))
	FLinearColor PreviewColor = FLinearColor(1.0f, 1.0f, 1.0f, 0.1f);

	UPROPERTY(VisibleAnywhere, BlueprintReadWrite, Category = "GDALImporter|Preview",
		meta = (DisplayPriority = "13", ShowOnlyInnerProperties)
	)
	TObjectPtr<UDecalComponent> PreviewDecal = nullptr;

	UPROPERTY()
	TObjectPtr<UTexture2D> PreviewTexture = nullptr;

	UPROPERTY()
	bool bPreviewSphere = false;

	UPROPERTY()
	FVector2D PreviewBoundsMin = FVector2D::ZeroVector;

	UPROPERTY()
	FVector2D PreviewBoundsMax = FVector2D::ZeroVector;

	/* Texture asset to create or update, for example /Game/Masks/T_Forest. Leave empty to skip the export. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "GDALImporter|Mask",
		meta = (DisplayPriority = "21")
	)
	FString MaskAssetPath;

	/* Size in pixels of the longer side of the mask, for targets other than a landscape (a landscape uses one pixel per vertex). */
	UPROPERTY(AdvancedDisplay, EditAnywhere, BlueprintReadWrite, Category = "GDALImporter|Mask",
		meta = (DisplayPriority = "22")
	)
	int32 MaskResolution = 4096;

	/* The mask is rasterized at this many times its resolution and averaged down, so its edges follow the polygons instead of the pixel grid. */
	UPROPERTY(AdvancedDisplay, EditAnywhere, BlueprintReadWrite, Category = "GDALImporter|Mask",
		meta = (DisplayPriority = "23", ClampMin = "1", ClampMax = "8")
	)
	int32 MaskSupersampling = 4;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "GDALImporter|Mask",
		meta = (DisplayPriority = "23")
	)
	FName MaskLayerName;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "GDALImporter|Mask",
		meta = (DisplayPriority = "24")
	)
	FActorSelection MaskTargetSelection;

	UPROPERTY()
	FVector2D MaskWorldBoundsMin = FVector2D::ZeroVector;

	UPROPERTY()
	FVector2D MaskWorldBoundsMax = FVector2D::ZeroVector;

	/* Simple cache, the serialized data is saved in a UPROPERTY */
	OGRGeometry *Geometry = nullptr;

	DECLARE_MULTICAST_DELEGATE_OneParam(FOnGeometriesAdded, const FBox2D& /*LonLatBounds*/);
	FOnGeometriesAdded OnGeometriesAdded;

	bool OnGenerate(FName SpawnedActorsPathOverride, bool bIsUserInitiated) override;
	virtual TArray<UObject*> GetGeneratedObjects() const override;
	virtual bool RefreshGeneratedTiles_GameThread(bool bIsUserInitiated) override;

	UFUNCTION(BlueprintCallable, CallInEditor, Category = "GDALImporter")
	void UpdateGeometryPreview();

	virtual bool Cleanup_Implementation(bool bSkipPrompt) override;

	virtual void PostLoad() override;
	virtual void PostInitializeComponents() override;
	virtual void BeginDestroy() override;

#if WITH_EDITOR
	virtual AActor* Duplicate(FName FromName, FName ToName) override;
	virtual void PostEditChangeProperty(FPropertyChangedEvent& Event) override;
#endif

	OGRGeometry* CloneGeometry() const;

	TSharedPtr<const FOGRArealIndex> GetArealIndex() const;

	/* Rasterizes Geometry on the extent of the Bounding Actor and saves it as a G8 texture asset at MaskAssetPath. */
	bool ExportMask(bool bIsUserInitiated);
	bool ExportTileMask(bool bIsUserInitiated);
	void RemoveMaskBinding();

	UFUNCTION(BlueprintCallable, CallInEditor, Category = "GDALImporter|Mask")
	bool ApplyMaskToMaterial();

protected:
	virtual bool ImportsAreas() const override { return true; }

	void HideGeometryPreview();
	OGRGeometry* CloneProjectedGeometry(UGlobalCoordinates* GlobalCoordinates) const;
	void GetCRSBoundsOfWorldBox(UGlobalCoordinates* GlobalCoordinates, double WorldMinX, double WorldMaxX, double WorldMinY, double WorldMaxY, double& MinCX, double& MaxCX, double& MinCY, double& MaxCY) const;

	UPROPERTY(DuplicateTransient)
	TArray<FLCBoundTile> MaskTiles;
	void ApplyPreviewTexture();

	UPROPERTY()
	TArray<uint8> SerializedGeometry;

	void SetGeometry(OGRGeometry* NewGeometry);
	void RebuildGeometryFromSerialized();

	mutable FCriticalSection GeometryLock;

	mutable TSharedPtr<const FOGRArealIndex> ArealIndexCache;
	mutable const OGRGeometry* ArealIndexSource = nullptr;
};
