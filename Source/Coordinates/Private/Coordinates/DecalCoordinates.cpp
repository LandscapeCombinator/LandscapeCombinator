// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#include "Coordinates/DecalCoordinates.h"
#include "Coordinates/LevelCoordinates.h"
#include "Coordinates/LogCoordinates.h"
#include "GDALInterface/GDALInterface.h"
#include "ConcurrencyHelpers/Concurrency.h"
#include "ConcurrencyHelpers/ConcurrencySettings.h"
#include "ConcurrencyHelpers/LCReporter.h"

#include "Components/DecalComponent.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "HAL/FileManager.h"
#include "Internationalization/TextLocalizationResource.h"
#include "Misc/Paths.h"
#include "Misc/FileHelper.h"
#include "Misc/MessageDialog.h"
#include "ImageUtils.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/Material.h"
#include "Materials/MaterialInterface.h"
#include "Engine/World.h"
#include "TextureResource.h"
#include "Engine/Texture2D.h"
#include "UObject/ConstructorHelpers.h"
#include "UObject/Package.h"

#define LOCTEXT_NAMESPACE "FCoordinatesModule"

UDecalCoordinates::UDecalCoordinates()
{
	static ConstructorHelpers::FObjectFinder<UMaterialInterface> FlatFinder(TEXT("/LandscapeCombinator/Materials/M_GeoDecal.M_GeoDecal"));
	if (FlatFinder.Succeeded()) DefaultFlatDecalMaterial = FlatFinder.Object;

	static ConstructorHelpers::FObjectFinder<UMaterialInterface> SphereFinder(TEXT("/LandscapeCombinator/Materials/M_GeoDecalSphere.M_GeoDecalSphere"));
	if (SphereFinder.Succeeded()) DefaultSphereDecalMaterial = SphereFinder.Object;
}

static UTexture2D* CreateTextureFromData(int Width, int Height, const uint8* Data, bool bMask, UObject* Outer, FString TextureName, bool bSaveWithOuter)
{
	if (Width <= 0 || Height <= 0 || !Data) return nullptr;

	UTexture2D* Result = nullptr;
	TWeakObjectPtr<UObject> WeakOuter(Outer);
	const int32 BytesPerPixel = bMask ? 1 : 4;
	const EPixelFormat PixelFormat = bMask ? PF_G8 : PF_B8G8R8A8;

	TUniquePtr<FTexturePlatformData> PreparedPlatformData;
#if WITH_EDITOR
	const bool bPrepareOffGameThread = !bSaveWithOuter;
#else
	const bool bPrepareOffGameThread = true;
#endif
	if (bPrepareOffGameThread)
	{
		PreparedPlatformData = MakeUnique<FTexturePlatformData>();
		PreparedPlatformData->SizeX = Width;
		PreparedPlatformData->SizeY = Height;
		PreparedPlatformData->SetNumSlices(1);
		PreparedPlatformData->PixelFormat = PixelFormat;

		FTexture2DMipMap* Mip = new FTexture2DMipMap();
		Mip->SizeX = Width;
		Mip->SizeY = Height;
		Mip->SizeZ = 1;
		Mip->BulkData.Lock(LOCK_READ_WRITE);
		void* MipData = Mip->BulkData.Realloc((int64) Width * Height * BytesPerPixel);
		FMemory::Memcpy(MipData, Data, (SIZE_T) Width * Height * BytesPerPixel);
		Mip->BulkData.Unlock();
		PreparedPlatformData->Mips.Add(Mip);
	}

	Concurrency::RunOnGameThreadThrottledAndWait([&]() {
		TRACE_CPUPROFILER_EVENT_SCOPE_STR("CreateDecalTexture");
		if (!WeakOuter.IsValid()) return false;
#if WITH_EDITOR
		if (bSaveWithOuter)
		{
			Result = NewObject<UTexture2D>(WeakOuter.Get(), MakeUniqueObjectName(WeakOuter.Get(), UTexture2D::StaticClass(), FName(*TextureName)), RF_Transactional);
			Result->Source.Init(Width, Height, 1, 1, bMask ? TSF_G8 : TSF_BGRA8, Data);
			Result->SRGB = !bMask;
			if (bMask) Result->CompressionSettings = TC_Grayscale;
			Result->MipGenSettings = TMGS_NoMipmaps;
			Result->NeverStream = true;
			Result->AddressX = TA_Clamp;
			Result->AddressY = TA_Clamp;
			Result->PostEditChange();
			return true;
		}
#endif
		Result = NewObject<UTexture2D>(GetTransientPackage(), MakeUniqueObjectName(GetTransientPackage(), UTexture2D::StaticClass(), FName(*TextureName)), RF_Transient);
		Result->SetPlatformData(PreparedPlatformData.Release());
		Result->bNotOfflineProcessed = true;
		Result->NeverStream = true;
		Result->SRGB = !bMask;
		if (bMask) Result->CompressionSettings = TC_Grayscale;
		Result->AddressX = TA_Clamp;
		Result->AddressY = TA_Clamp;
		Result->UpdateResource();
		return true;
	});
	return Result;
}

UTexture2D* UDecalCoordinates::CreateDecalTexture(int Width, int Height, TArray<FColor>& Colors, UObject* Outer, FString TextureName, bool bSaveWithOuter)
{
	if (Width <= 0 || Height <= 0 || static_cast<int64>(Colors.Num()) < static_cast<int64>(Width) * Height) return nullptr;
	return CreateTextureFromData(Width, Height, reinterpret_cast<const uint8*>(Colors.GetData()), false, Outer, TextureName, bSaveWithOuter);
}

UTexture2D* UDecalCoordinates::CreateMaskTexture(int Width, int Height, const TArray<uint8>& Mask, UObject* Outer, FString TextureName, bool bSaveWithOuter)
{
	if (Width <= 0 || Height <= 0 || static_cast<int64>(Mask.Num()) < static_cast<int64>(Width) * Height) return nullptr;
	return CreateTextureFromData(Width, Height, Mask.GetData(), true, Outer, TextureName, bSaveWithOuter);
}

UMaterialInstanceDynamic* UDecalCoordinates::SetDecalTexture(UDecalComponent* Decal, UMaterialInterface* Material, UTexture2D* DecalTexture, UObject* Outer)
{
	UMaterialInstanceDynamic* MID = nullptr;
	TWeakObjectPtr<UDecalComponent> WeakDecal(Decal);
	TWeakObjectPtr<UMaterialInterface> WeakMaterial(Material);
	TWeakObjectPtr<UTexture2D> WeakTexture(DecalTexture);
	TWeakObjectPtr<UObject> WeakOuter(Outer);
	Concurrency::RunOnGameThreadThrottledAndWait([&]() {
		TRACE_CPUPROFILER_EVENT_SCOPE_STR("SetDecalTexture");
		if (!WeakDecal.IsValid() || !WeakMaterial.IsValid() || !WeakTexture.IsValid() || !WeakOuter.IsValid()) return false;
		MID = UMaterialInstanceDynamic::Create(WeakMaterial.Get(), WeakOuter.Get());
		MID->SetTextureParameterValue(FName("Texture"), WeakTexture.Get());
		WeakDecal->SetDecalMaterial(MID);
		WeakDecal->SetVisibility(true);
		return true;
	});
	return MID;
}

UMaterialInstanceDynamic* UDecalCoordinates::SetDecalTextureFromColors(
	UDecalComponent* Decal, UMaterialInterface* Material,
	int Width, int Height, TArray<FColor>& Colors, UObject* Outer, FString TextureName)
{
	UTexture2D* NewTexture = CreateDecalTexture(Width, Height, Colors, Outer, TextureName);
	if (!IsValid(NewTexture)) return nullptr;
	return SetDecalTexture(Decal, Material, NewTexture, Outer);
}

UMaterialInterface* UDecalCoordinates::ResolveDecalMaterial(UMaterialInterface* Material, bool bSphere)
{
	if (IsValid(Material)) return Material;
	const UDecalCoordinates* Defaults = GetDefault<UDecalCoordinates>();
	return bSphere ? Defaults->DefaultSphereDecalMaterial.Get() : Defaults->DefaultFlatDecalMaterial.Get();
}

bool UDecalCoordinates::PlaceDecal(UMaterialInterface *Material)
{
	FVector4d Unused;
	return PlaceDecal(this, Material, Unused);
}

bool UDecalCoordinates::PlaceDecal(TWeakObjectPtr<UDecalCoordinates> WeakThis, TWeakObjectPtr<UMaterialInterface> WeakMaterial, FVector4d &OutCoordinates)
{
	FString Image;
	TWeakObjectPtr<UGlobalCoordinates> WeakCoordinates;

	if (!Concurrency::RunOnGameThreadAndWait([&]()
	{
		TRACE_CPUPROFILER_EVENT_SCOPE_STR("PlaceDecal::FindCoordinates");
		const UDecalCoordinates* This = WeakThis.Get();
		if (!This) return false;

		if (WeakMaterial.IsStale())
		{
			LCReporter::ShowError(LOCTEXT("UDecalCoordinates::PlaceDecal", "Invalid Material."));
			return false;
		}

		const ADecalActor* DecalActor = Cast<ADecalActor>(This->GetOwner());
		if (!IsValid(DecalActor))
		{
			LCReporter::ShowError(
				LOCTEXT("UDecalCoordinates::PlaceDecal::NoDecalActor", "UDecalCoordinates must be placed on a Decal Actor.")
			);
			return false;
		}

		Image = This->PathToGeoreferencedImage;
		WeakCoordinates = ALevelCoordinates::GetGlobalCoordinatesFor(DecalActor, true).Get();
		return WeakCoordinates.IsValid();
	}))
	{
		return false;
	}

	{
		TRACE_CPUPROFILER_EVENT_SCOPE_STR("PlaceDecal::FileExists");
		if (!FPaths::FileExists(Image))
		{
			LCReporter::ShowError(FText::Format(
				LOCTEXT("UDecalCoordinates::PlaceDecal::NoFile", "File {0} does not exist."),
				FText::FromString(Image)
			));
			return false;
		}
	}

	FVector4d Coordinates;
	if (!ReprojectImage(Image, WeakCoordinates, Coordinates, OutCoordinates)) return false;

	if (!Concurrency::RunOnGameThreadThrottledAndWait([&]()
	{
		UDecalCoordinates* This = WeakThis.Get();
		const UGlobalCoordinates* GlobalCoordinates = WeakCoordinates.Get();
		if (!This || !GlobalCoordinates || WeakMaterial.IsStale()) return false;

		ADecalActor* DecalActor = Cast<ADecalActor>(This->GetOwner());
		if (!IsValid(DecalActor) || !IsValid(DecalActor->GetDecal())) return false;

		// In the image coordinates
		const FVector2D BoundsMin(Coordinates[0], Coordinates[2]);
		const FVector2D BoundsMax(Coordinates[1], Coordinates[3]);

		// Unreal Coordinates
		const double Left = OutCoordinates[0];
		const double Right = OutCoordinates[1];
		const double Bottom = OutCoordinates[2];
		const double Top = OutCoordinates[3];

		const bool bSphere = GlobalCoordinates->IsSphere();
		if (bSphere)
		{
			FVector Center, Size;
			FQuat Rotation;
			UGlobalCoordinates::ComputeSphereDecalPlacement(GlobalCoordinates, BoundsMin, BoundsMax, Center, Rotation, Size);
			DecalActor->GetDecal()->DecalSize = Size;
			DecalActor->SetActorRotation(Rotation);
			DecalActor->SetActorLocation(Center);
		}
		else
		{
			DecalActor->GetDecal()->DecalSize = FVector(10000000, (Bottom - Top) / 2, (Right - Left) / 2);
			DecalActor->SetActorRotation(FRotator(-90, 0, 0));
			DecalActor->SetActorLocation(FVector((Left + Right) / 2, (Top + Bottom) / 2, DecalActor->GetActorLocation().Z));
		}

		This->Modify();
		This->Texture = nullptr;
		This->bTextureApplied = false;
		This->DecalMaterial = ResolveDecalMaterial(WeakMaterial.Get(), bSphere);
		This->bSphereDecal = bSphere;
		This->DecalBoundsMin = BoundsMin;
		This->DecalBoundsMax = BoundsMax;
		This->DecalWorldBoundsMin = FVector2D(Left, Top);
		This->DecalWorldBoundsMax = FVector2D(Right, Bottom);
		return true;
	}))
	{
		return false;
	}

	return ApplyDecalTexture(WeakThis);
}

FString UDecalCoordinates::ReprojectedImagePath() const
{
	return ReprojectedPath(PathToGeoreferencedImage);
}

FString UDecalCoordinates::ReprojectedPath(const FString& Image)
{
	const FString ReprojectedDir = UConcurrencySettings::GetTemporaryFolder() / TEXT("Coordinates") / TEXT("Reprojected");
	const uint32 Hash = FTextLocalizationResource::HashString(FPaths::ConvertRelativePathToFull(Image));
	return ReprojectedDir / FString::Printf(TEXT("%s_%u.tif"), *FPaths::GetBaseFilename(Image), Hash);
}

bool UDecalCoordinates::ReprojectImage(const FString& Image, TWeakObjectPtr<UGlobalCoordinates> WeakCoordinates, FVector4d& OutCRSBounds, FVector4d& OutWorldBounds)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("ReprojectImage");

	FString CRS;
	if (!Concurrency::RunOnGameThreadAndWait([&]()
	{
		if (!WeakCoordinates.IsValid()) return false;
		CRS = WeakCoordinates->CRS;
		return true;
	}))
	{
		return false;
	}

	const FString ReprojectedImage = ReprojectedPath(Image);
	const FString ReprojectedDir = FPaths::GetPath(ReprojectedImage);
	if (!IFileManager::Get().MakeDirectory(*ReprojectedDir, true))
	{
		LCReporter::ShowError(FText::Format(
			LOCTEXT("UDecalCoordinates::ReprojectImage::MakeDirectory", "Could not create directory {0}."),
			FText::FromString(ReprojectedDir)
		));
		return false;
	}

	bool bReusedCached = false;
	if (IFileManager::Get().FileExists(*ReprojectedImage) && IFileManager::Get().FileSize(*ReprojectedImage) > 0 &&
		IFileManager::Get().GetTimeStamp(*ReprojectedImage) >= IFileManager::Get().GetTimeStamp(*Image))
	{
		TRACE_CPUPROFILER_EVENT_SCOPE_STR("ReprojectImage::ReuseCached");
		if (GDALDataset* CachedDataset = (GDALDataset*)GDALOpen(TCHAR_TO_UTF8(*ReprojectedImage), GA_ReadOnly))
		{
			OGRSpatialReference CachedSRS, TargetSRS;
			if (GDALInterface::SetCRSFromDataset(CachedSRS, CachedDataset, false) &&
				GDALInterface::SetCRSFromUserInput(TargetSRS, CRS, false) &&
				CachedSRS.IsSame(&TargetSRS))
			{
				bReusedCached = GDALInterface::GetCoordinates(OutCRSBounds, CachedDataset);
			}
			GDALClose(CachedDataset);
		}
	}

	if (!bReusedCached)
	{
		if (!GDALInterface::Warp(Image, ReprojectedImage, "", CRS, true, 0)) return false;
		if (!GDALInterface::GetCoordinates(OutCRSBounds, { ReprojectedImage })) return false;
	}

	return Concurrency::RunOnGameThreadAndWait([&]()
	{
		UGlobalCoordinates* GlobalCoordinates = WeakCoordinates.Get();
		if (!GlobalCoordinates) return false;

		const double West = OutCRSBounds[0];
		const double East = OutCRSBounds[1];
		const double South = OutCRSBounds[2];
		const double North = OutCRSBounds[3];

		FVector2D TopLeft, BottomRight;
		if (GlobalCoordinates->IsSphere())
		{
			TopLeft = FVector2D(GlobalCoordinates->ToWorld(West, North));
			BottomRight = FVector2D(GlobalCoordinates->ToWorld(East, South));
		}
		else
		{
			if (!GlobalCoordinates->GetUnrealCoordinatesFromCRS(West, North, GlobalCoordinates->CRS, TopLeft)) return false;
			if (!GlobalCoordinates->GetUnrealCoordinatesFromCRS(East, South, GlobalCoordinates->CRS, BottomRight)) return false;
		}

		OutWorldBounds = FVector4d(TopLeft.X, BottomRight.X, BottomRight.Y, TopLeft.Y);
		return true;
	});
}

bool UDecalCoordinates::ReadTextureColors(const FString& Image, int& Width, int& Height, TArray<FColor>& Colors)
{
	UE_LOG(LogCoordinates, Log, TEXT("Creating texture from file: %s"), *Image);

	bool bRead = false;
	{
		TRACE_CPUPROFILER_EVENT_SCOPE_STR("ReadColorsFromFile");
		bRead = GDALInterface::ReadColorsFromFile(Image, Width, Height, Colors);
	}
	if (!bRead)
	{
		LCReporter::ShowError(FText::Format(
			LOCTEXT("UDecalCoordinates::ReadTextureColors::ReadColorsFromFile", "Coordinates Internal Error: Could not read colors from file {0}."),
			FText::FromString(Image)
		));
		return false;
	}

	constexpr int MaxTextureSize = 16384;
	if (Width > MaxTextureSize || Height > MaxTextureSize)
	{
		const double Scale = FMath::Min((double) MaxTextureSize / Width, (double) MaxTextureSize / Height);
		const int NewWidth = FMath::Max(1, FMath::FloorToInt(Width * Scale));
		const int NewHeight = FMath::Max(1, FMath::FloorToInt(Height * Scale));
		TArray<FColor> Resized;
		Resized.SetNumUninitialized(NewWidth * NewHeight);
		for (int Y = 0; Y < NewHeight; Y++)
		{
			const int64 SourceRow = (int64) Y * Height / NewHeight * Width;
			for (int X = 0; X < NewWidth; X++)
			{
				Resized[Y * NewWidth + X] = Colors[SourceRow + (int64) X * Width / NewWidth];
			}
		}
		UE_LOG(LogCoordinates, Log, TEXT("Downscaling texture from %dx%d to %dx%d"), Width, Height, NewWidth, NewHeight);
		Colors = MoveTemp(Resized);
		Width = NewWidth;
		Height = NewHeight;
	}

	return true;
}

bool UDecalCoordinates::ApplyDecalTexture(TWeakObjectPtr<UDecalCoordinates> WeakThis)
{
	FString Image;
	bool bHasTexture = false;

	if (!Concurrency::RunOnGameThreadAndWait([&]()
	{
		const UDecalCoordinates* This = WeakThis.Get();
		if (!This) return false;
		Image = This->ReprojectedImagePath();
		bHasTexture = IsValid(This->Texture);
		return true;
	}))
	{
		return false;
	}

	int Width = 0, Height = 0;
	TArray<FColor> Colors;
	if (!bHasTexture && !ReadTextureColors(Image, Width, Height, Colors)) return false;

	return Concurrency::RunOnGameThreadThrottledAndWait([&]()
	{
		UDecalCoordinates* This = WeakThis.Get();
		if (!This) return false;

		ADecalActor* DecalActor = Cast<ADecalActor>(This->GetOwner());
		if (!IsValid(DecalActor) || !IsValid(This->DecalMaterial)) return false;

		if (!bHasTexture)
		{
			UTexture2D* NewTexture = CreateDecalTexture(Width, Height, Colors, This, FString("T_GeoDecal_") + DecalActor->GetActorNameOrLabel(), true);
			if (!IsValid(NewTexture)) return false;
			This->Modify();
			This->Texture = NewTexture;
		}

		UMaterialInstanceDynamic* MID = SetDecalTexture(DecalActor->GetDecal(), This->DecalMaterial, This->Texture, This);
		if (MID) MID->SetScalarParameterValue(FName("FadeDistance"), This->FadeDistance);
		if (This->bSphereDecal && MID)
		{
			const UGlobalCoordinates* G = ALevelCoordinates::GetGlobalCoordinatesFor(DecalActor, false);
			if (!G) UE_LOG(LogCoordinates, Warning, TEXT("ApplyDecalTexture: no LevelCoordinates found, the sphere mapping parameters were not set"));
			if (G) G->SetSphereMappingParameters(MID, This->DecalBoundsMin, This->DecalBoundsMax);
		}
		This->bTextureApplied = MID != nullptr;
		return This->bTextureApplied;
	});
}

void UDecalCoordinates::RefreshSphereMapping(const UGlobalCoordinates* GlobalCoordinates)
{
	if (!bSphereDecal || !IsValid(GlobalCoordinates)) return;
	ADecalActor* DecalActor = Cast<ADecalActor>(GetOwner());
	if (!IsValid(DecalActor) || !IsValid(DecalActor->GetDecal())) return;
	UMaterialInstanceDynamic* MID = Cast<UMaterialInstanceDynamic>(DecalActor->GetDecal()->GetDecalMaterial());
	if (IsValid(MID)) GlobalCoordinates->SetSphereMappingParameters(MID, DecalBoundsMin, DecalBoundsMax);
}

void UDecalCoordinates::SetFadeDistance(double InFadeDistance)
{
	Modify();
	FadeDistance = InFadeDistance;
	ADecalActor* DecalActor = Cast<ADecalActor>(GetOwner());
	if (!IsValid(DecalActor) || !IsValid(DecalActor->GetDecal())) return;
	UMaterialInstanceDynamic* MID = Cast<UMaterialInstanceDynamic>(DecalActor->GetDecal()->GetDecalMaterial());
	if (IsValid(MID)) MID->SetScalarParameterValue(FName("FadeDistance"), FadeDistance);
}

void UDecalCoordinates::OnRegister()
{
	Super::OnRegister();
	ADecalActor* DecalActor = Cast<ADecalActor>(GetOwner());
	if (!IsValid(DecalActor) || !IsValid(DecalMaterial) || !IsValid(Texture) || bTextureApplied) return;
	ApplyDecalTexture(this);
}

static bool IsWorldAlive(TWeakObjectPtr<UWorld> World)
{
	return Concurrency::RunOnGameThreadAndWait([World]() { return World.IsValid() && !World->bIsTearingDown; });
}

static void DestroyDecals(const TArray<TWeakObjectPtr<ADecalActor>>& DecalActors)
{
	Concurrency::RunOnGameThread([DecalActors]() {
		for (const TWeakObjectPtr<ADecalActor>& DecalActor : DecalActors) if (DecalActor.IsValid()) DecalActor->Destroy();
	});
}

TArray<TWeakObjectPtr<ADecalActor>> UDecalCoordinates::CreateDecals(TWeakObjectPtr<UWorld> World, TWeakObjectPtr<UMaterialInterface> Material, TArray<FString> Paths, TWeakObjectPtr<ALevelCoordinates> Body)
{
	TArray<TWeakObjectPtr<ADecalActor>> DecalActors;
	for (auto &Path : Paths)
	{
		FVector4d UnusedCoordinates;
		const TWeakObjectPtr<ADecalActor> DecalActor = CreateDecal(World, Material, Path, UnusedCoordinates, Body);
		if (DecalActor.IsValid())
		{
			DecalActors.Add(DecalActor);
		}
		else
		{
			if (IsWorldAlive(World))
			{
				LCReporter::ShowError(
					LOCTEXT("UDecalCoordinates::CreateDecals", "There was an error while creating a decal actor")
				);
			}
			DestroyDecals(DecalActors);
			return {};
		}
	}

	return DecalActors;
}

TWeakObjectPtr<ADecalActor> UDecalCoordinates::CreateDecal(TWeakObjectPtr<UWorld> World, TWeakObjectPtr<UMaterialInterface> Material, FString Path)
{
	FVector4d UnusedCoordinates;
	return CreateDecal(World, Material, Path, UnusedCoordinates);
}

TWeakObjectPtr<ADecalActor> UDecalCoordinates::CreateDecal(TWeakObjectPtr<UWorld> World, TWeakObjectPtr<UMaterialInterface> Material, FString Path, FVector4d &OutCoordinates, TWeakObjectPtr<ALevelCoordinates> Body)
{
	TWeakObjectPtr<ADecalActor> WeakDecalActor;
	TWeakObjectPtr<UDecalCoordinates> WeakDecalCoordinates;

	if (!Concurrency::RunOnGameThreadThrottledAndWait([&]() {
		TRACE_CPUPROFILER_EVENT_SCOPE_STR("SpawnDecal");
		if (!IsWorldAlive(World)) return false;

		ADecalActor* DecalActor = World->SpawnActor<ADecalActor>();
		if (!IsValid(DecalActor)) return false;
		DecalActor->GetDecal()->SetVisibility(false);
		if (Body.IsValid()) ALevelCoordinates::BindBody(DecalActor, Body.Get());

#if WITH_EDITOR
		DecalActor->SetActorLabel(FString("Decal_") + FPaths::GetBaseFilename(Path));
#endif

		UDecalCoordinates* DecalCoordinates = NewObject<UDecalCoordinates>(DecalActor->GetRootComponent());
		DecalCoordinates->CreationMethod = EComponentCreationMethod::Instance;
		DecalCoordinates->RegisterComponent();
		DecalCoordinates->PathToGeoreferencedImage = Path;
		DecalActor->AddInstanceComponent(DecalCoordinates);

		WeakDecalActor = DecalActor;
		WeakDecalCoordinates = DecalCoordinates;
		return true;
	}))
	{
		if (IsWorldAlive(World))
		{
			LCReporter::ShowError(
				LOCTEXT("UDecalCoordinates::CreateDecal", "Coordinates Internal Error: Could not spawn a Decal Actor.")
			);
		}
		return nullptr;
	}

	if (PlaceDecal(WeakDecalCoordinates, Material, OutCoordinates)) return WeakDecalActor;

	Concurrency::RunOnGameThread([WeakDecalActor]{
if (WeakDecalActor.IsValid()) WeakDecalActor->Destroy();
});
	return nullptr;
}

#undef LOCTEXT_NAMESPACE
