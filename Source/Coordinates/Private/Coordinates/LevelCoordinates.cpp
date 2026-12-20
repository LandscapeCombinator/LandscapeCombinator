// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#include "Coordinates/LevelCoordinates.h"
#include "Coordinates/LCBodyBinding.h"
#if WITH_EDITOR
#include "UDynamicMesh.h"
#include "GeometryScript/MeshPrimitiveFunctions.h"
#include "AssetUtils/CreateStaticMeshUtil.h"
#include "PhysicsEngine/BodySetup.h"
#endif
#include "Coordinates/BodyNavigation.h"
#include "Components/SceneComponent.h"
#include "Components/SkyAtmosphereComponent.h"
#include "Components/LightComponent.h"
#include "Engine/DirectionalLight.h"
#include "Misc/EngineVersionComparison.h"
#include "EngineUtils.h"
#if WITH_EDITOR
#include "Editor.h"
#include "EditorViewportClient.h"
#include "LevelEditorViewport.h"
#include "SceneViewExtension.h"
#endif
#include "Coordinates/DecalCoordinates.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "GDALInterface/GDALInterface.h"
#include "Coordinates/LCMaterialBinding.h"
#include "UObject/UObjectIterator.h"
#include "FileDownloader/Download.h"
#include "ConcurrencyHelpers/Concurrency.h"
#include "ConcurrencyHelpers/ConcurrencySettings.h"
#include "ConcurrencyHelpers/LCReporter.h"

#include "Engine/DecalActor.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshActor.h" 
#include "Engine/Level.h"
#include "Engine/World.h"
#include "UObject/UObjectHash.h"
#include "UObject/GarbageCollection.h"
#include "Stats/Stats.h"
#include "Internationalization/TextLocalizationResource.h"
#include "Misc/Paths.h"
#include "Misc/MessageDialog.h"
#include "Materials/Material.h"

#define LOCTEXT_NAMESPACE "FCoordinatesModule"

ALevelCoordinates::ALevelCoordinates()
{
	PrimaryActorTick.bCanEverTick = false;

	RootComponent = CreateDefaultSubobject<USceneComponent>(TEXT("Root"));
	GlobalCoordinates = CreateDefaultSubobject<UGlobalCoordinates>(TEXT("Global Coordinates"));
}

namespace
{
	ALevelCoordinates* GetOwnBinding(const AActor* Actor)
	{
		if (!IsValid(Actor)) return nullptr;
		const ULCBodyBinding* Binding = Actor->FindComponentByClass<ULCBodyBinding>();
		return Binding && IsValid(Binding->Body) ? Binding->Body.Get() : nullptr;
	}
}

ALevelCoordinates* ALevelCoordinates::GetBoundBody(const AActor* Actor)
{
	// Walk attach parents, then owners (bounded, to be safe against cycles).
	const AActor* Current = Actor;
	for (int32 Depth = 0; Current && Depth < 16; Depth++)
	{
		if (ALevelCoordinates* Body = GetOwnBinding(Current)) return Body;
		const AActor* Next = Current->GetAttachParentActor();
		Current = Next ? Next : Current->GetOwner();
	}
	return nullptr;
}

void ALevelCoordinates::InheritBody(AActor* Child, const AActor* Parent)
{
	if (!IsValid(Child) || !IsValid(Parent)) return;
	ALevelCoordinates* Body = GetBoundBody(Parent);
	if (!Body) return;
	BindBody(Child, Body);
}

void ALevelCoordinates::BindBody(AActor* Actor, ALevelCoordinates* Body)
{
	if (!IsValid(Actor)) return;
	ULCBodyBinding* Binding = Actor->FindComponentByClass<ULCBodyBinding>();
	if (!Binding)
	{
		if (!IsValid(Body)) return;
		Actor->Modify();
		Binding = NewObject<ULCBodyBinding>(Actor, NAME_None, RF_Transactional);
		Actor->AddInstanceComponent(Binding);
		Binding->RegisterComponent();
	}
	Binding->Modify();
	Binding->Body = Body;
}

TObjectPtr<UGlobalCoordinates> ALevelCoordinates::GetGlobalCoordinates(TWeakObjectPtr<UWorld> World, bool bShowDialog)
{
	return GetGlobalCoordinatesImpl(World, nullptr, bShowDialog);
}

void ALevelCoordinates::ForEachInWorld(const UWorld* World, TFunctionRef<void(ALevelCoordinates*)> Visitor)
{
	if (!World) return;
	FGCScopeGuard GCGuard;
	if (!IsValid(World)) return;

	TArray<ALevelCoordinates*, TInlineAllocator<4>> Bodies;
	ForEachObjectOfClass(ALevelCoordinates::StaticClass(), [&](UObject* Obj)
	{
		ALevelCoordinates* Body = static_cast<ALevelCoordinates*>(Obj);
		if (!IsValid(Body) || Body->IsTemplate() || Body->IsActorBeingDestroyed()) return;
		const ULevel* Level = Body->GetLevel();
		if (Level && Level->OwningWorld == World
			&& (!World->IsInitialized() || (Level->bIsVisible && !Level->bIsBeingRemoved) || Level->bIsAssociatingLevel || Level->bIsDisassociatingLevel))
		{
			Bodies.Add(Body);
		}
	}, true, RF_ClassDefaultObject, EInternalObjectFlags::Garbage);

	for (ALevelCoordinates* Body : Bodies) Visitor(Body);
}

TObjectPtr<UGlobalCoordinates> ALevelCoordinates::GetGlobalCoordinatesFor(const AActor* Context, bool bShowDialog)
{
	TWeakObjectPtr<UWorld> World;
	TWeakObjectPtr<const AActor> WeakContext;
	{
		FGCScopeGuard GCGuard;
		if (!IsValid(Context)) return nullptr;
		World = Context->GetWorld();
		WeakContext = Context;
	}
	return GetGlobalCoordinatesImpl(World, WeakContext, bShowDialog);
}

TObjectPtr<UGlobalCoordinates> ALevelCoordinates::GetGlobalCoordinatesImpl(TWeakObjectPtr<UWorld> World, TWeakObjectPtr<const AActor> Context, bool bShowDialog)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("LevelCoordinates::GetGlobalCoordinates");
	TArray<TWeakObjectPtr<UGlobalCoordinates>, TInlineAllocator<4>> Visible;
	int32 Total = 0;
	bool bHasContext = false;
	{
		FGCScopeGuard GCGuard;
		UWorld* WorldPtr = World.Get();
		if (!IsValid(WorldPtr)) return nullptr;

		if (IsInGameThread() && Context.IsValid())
		{
			if (ALevelCoordinates* Body = GetBoundBody(Context.Get()); Body && IsValid(Body->GlobalCoordinates)) return Body->GlobalCoordinates;
		}
		bHasContext = !IsInGameThread() && Context.IsValid();

		ForEachInWorld(WorldPtr, [&](ALevelCoordinates* Body)
		{
			Total++;
			if (!Body->IsHidden() && IsValid(Body->GlobalCoordinates)) Visible.Add(Body->GlobalCoordinates);
		});
		if (Total == 1 && Visible.Num() == 1) return Visible[0].Get();
	}

	if (bHasContext)
	{
		TWeakObjectPtr<UGlobalCoordinates> Bound;
		if (!Concurrency::RunOnGameThreadAndWait([Context, &Bound]()
		{
			if (ALevelCoordinates* Body = Context.IsValid() ? GetBoundBody(Context.Get()) : nullptr) Bound = Body->GlobalCoordinates;
			return true;
		}))
		{
			return nullptr;
		}
		FGCScopeGuard GCGuard;
		if (UGlobalCoordinates* Resolved = Bound.Get()) return Resolved;
	}

	if (Visible.Num() == 0)
	{
		if (bShowDialog) LCReporter::ShowError(LOCTEXT("NoLevelCoordinates", "Could not find a visible Level Coordinates actor in the level. Please add one, or unhide the existing one."));
		return nullptr;
	}
	if (Visible.Num() > 1)
	{
		if (bShowDialog) LCReporter::ShowError(LOCTEXT("MoreThanOneLevelCoordinates", "Found more than one visible Level Coordinates actor in the level. Please add an LC Body Binding component to the actor you are using, or keep only one visible."));
		return nullptr;
	}

	FGCScopeGuard GCGuard;
	return Visible[0].Get();
}


OGRCoordinateTransformation *ALevelCoordinates::GetCRSTransformer(UWorld* World, FString CRS, const AActor* Context)
{
	TObjectPtr<UGlobalCoordinates> GlobalCoordinates = ALevelCoordinates::GetGlobalCoordinatesImpl(World, Context, true);
	if (!GlobalCoordinates) return nullptr;
	return GlobalCoordinates->GetCRSTransformer(CRS);
}

bool ALevelCoordinates::GetUnrealCoordinatesFromCRS(UWorld* World, double Longitude, double Latitude, FString CRS, FVector2D& OutXY, const AActor* Context)
{
	TObjectPtr<UGlobalCoordinates> GlobalCoordinates = ALevelCoordinates::GetGlobalCoordinatesImpl(World, Context, true);
	if (!GlobalCoordinates) return false;
	if (!GlobalCoordinates->GetUnrealCoordinatesFromCRS(Longitude, Latitude, CRS, OutXY)) return false;

	return true;
}

bool ALevelCoordinates::GetCRSCoordinatesFromUnrealLocation(UWorld* World, FVector2D Location, FVector2D& OutCoordinates, const AActor* Context)
{
	TObjectPtr<UGlobalCoordinates> GlobalCoordinates = ALevelCoordinates::GetGlobalCoordinatesImpl(World, Context, true);
	if (!GlobalCoordinates) return false;
	GlobalCoordinates->GetCRSCoordinatesFromUnrealLocation(Location, OutCoordinates);
	return true;
}

bool ALevelCoordinates::GetCRSCoordinatesFromUnrealLocation(UWorld* World, FVector2D Location, FString CRS, FVector2D &OutCoordinates, const AActor* Context)
{
	TObjectPtr<UGlobalCoordinates> GlobalCoordinates = ALevelCoordinates::GetGlobalCoordinatesImpl(World, Context, true);
	if (!GlobalCoordinates) return false;
	if (!GlobalCoordinates->GetCRSCoordinatesFromUnrealLocation(Location, CRS, OutCoordinates)) return false;

	return true;
}

bool ALevelCoordinates::GetCRSCoordinatesFromUnrealLocations(UWorld* World, FVector4d Locations, FString CRS, FVector4d &OutCoordinates, const AActor* Context)
{
	TObjectPtr<UGlobalCoordinates> GlobalCoordinates = ALevelCoordinates::GetGlobalCoordinatesImpl(World, Context, true);
	if (!GlobalCoordinates) return false;
	if (!GlobalCoordinates->GetCRSCoordinatesFromUnrealLocations(Locations, CRS, OutCoordinates)) return false;

	return true;
}

bool ALevelCoordinates::GetCRSCoordinatesFromUnrealLocations(UWorld* World, FVector4d Locations, FVector4d& OutCoordinates, const AActor* Context)
{
	TObjectPtr<UGlobalCoordinates> GlobalCoordinates = ALevelCoordinates::GetGlobalCoordinatesImpl(World, Context, true);
	if (!GlobalCoordinates) return false;

	GlobalCoordinates->GetCRSCoordinatesFromUnrealLocations(Locations, OutCoordinates);
	return true;
}

bool ALevelCoordinates::GetCRSCoordinatesFromFBox(UWorld* World, FBox Box, FString ToCRS, FVector4d& OutCoordinates, const AActor* Context)
{
	TObjectPtr<UGlobalCoordinates> GlobalCoordinates = ALevelCoordinates::GetGlobalCoordinatesImpl(World, Context, true);
	if (!GlobalCoordinates) return false;

	return GlobalCoordinates->GetCRSCoordinatesFromFBox(Box, ToCRS, OutCoordinates);
}

bool ALevelCoordinates::GetCRSCoordinatesFromOriginExtent(UWorld* World, FVector Origin, FVector Extent, FString ToCRS, FVector4d& OutCoordinates, const AActor* Context)
{
	TObjectPtr<UGlobalCoordinates> GlobalCoordinates = ALevelCoordinates::GetGlobalCoordinatesImpl(World, Context, true);
	if (!GlobalCoordinates) return false;
	
	return GlobalCoordinates->GetCRSCoordinatesFromOriginExtent(Origin, Extent, ToCRS, OutCoordinates);
}

void ALevelCoordinates::ComputeSubsolarPoint(const FDateTime& TimeUtc, double& OutLongitude, double& OutLatitude)
{
	const double N = TimeUtc.GetJulianDay() - 2451545.0;
	const double G = FMath::DegreesToRadians(357.528 + 0.9856003 * N);
	const double Lambda = FMath::DegreesToRadians(280.460 + 0.9856474 * N + 1.915 * FMath::Sin(G));
	const double Epsilon = FMath::DegreesToRadians(23.439);
	const double RightAscension = FMath::RadiansToDegrees(FMath::Atan2(FMath::Cos(Epsilon) * FMath::Sin(Lambda), FMath::Cos(Lambda)));
	OutLatitude = FMath::RadiansToDegrees(FMath::Asin(FMath::Sin(Epsilon) * FMath::Sin(Lambda)));
	OutLongitude = FRotator::NormalizeAxis(RightAscension - (280.46061837 + 360.98564736629 * N));
}

void ALevelCoordinates::MatchSunToTime()
{
	if (!IsValid(GlobalCoordinates) || !GlobalCoordinates->IsSphere()) return;

	double Longitude, Latitude;
	ComputeSubsolarPoint(SunTimeUtc, Longitude, Latitude);
	ApplySunDirection(GlobalCoordinates->SurfaceNormal(Longitude, Latitude));
}

void ALevelCoordinates::ApplySunDirection(const FVector& DirectionToSun)
{
	UWorld* World = GetWorld();
	if (!IsValid(World)) return;

	for (TActorIterator<ADirectionalLight> It(World); It; ++It)
	{
		ULightComponent* Light = It->GetLightComponent();
		if (!IsValid(Light) || !Light->IsUsedAsAtmosphereSunLight() || Light->GetAtmosphereSunLightIndex() != 0) continue;

		ALevelCoordinates* LightBody = GetBoundBody(*It);
		if (LightBody && LightBody != this) continue;

		// In the editor the change is recorded; the running game updates the sun every frame
		if (!World->IsGameWorld())
		{
			It->Modify();
			Light->SetMobility(EComponentMobility::Movable);
		}
		It->SetActorRotation((-DirectionToSun).Rotation());
	}
}

void ALevelCoordinates::MatchSkyAtmosphereToBody()
{
	UWorld* World = GetWorld();
	if (!IsValid(World) || !IsValid(GlobalCoordinates)) return;

	int32 Count = 0;
	SyncBodyLocation();

	// Atmosphere ground below sphere facets and sea level, air rescaled to keep sea level density
	const double BodyRadiusKm = GlobalCoordinates->BodyRadiusCm / 100000.0;
	const double OffsetKm = SphereRadiusOffsetCm / 100000.0;
	// Cube-sphere facets sag about R / Steps^2 below the sphere (largest at face centers)
	const double SagKm = (BodyRadiusKm + OffsetKm) / FMath::Square((double) FMath::Max(SphereSteps, 1));
	const double DepthMarginKm = 0.5;
	const double DropKm = FMath::Max(0.0, 1.1 * SagKm + DepthMarginKm - OffsetKm);
	UE_LOG(LogTemp, Verbose, TEXT("MatchSkyAtmosphereToBody: sag %.3f km, ground drop %.3f km"), SagKm, DropKm);
	const USkyAtmosphereComponent* DefaultSky = GetDefault<USkyAtmosphereComponent>();

	for (TActorIterator<AActor> It(World); It; ++It)
	{
		USkyAtmosphereComponent* Sky = It->FindComponentByClass<USkyAtmosphereComponent>();
		if (!IsValid(Sky)) continue;

		// Skies bound to another body belong to that body
		ALevelCoordinates* SkyBody = GetBoundBody(*It);
		if (SkyBody && SkyBody != this) continue;

		Sky->Modify();
		Sky->TransformMode = ESkyAtmosphereTransformMode::PlanetCenterAtComponentTransform;
		Sky->SetWorldLocation(GlobalCoordinates->SphereCenter());
		Sky->BottomRadius = BodyRadiusKm - DropKm;
		Sky->AtmosphereHeight = DefaultSky->AtmosphereHeight + DropKm;
		Sky->RayleighScatteringScale = DefaultSky->RayleighScatteringScale * FMath::Exp(DropKm / Sky->RayleighExponentialDistribution);
		Sky->MieScatteringScale = DefaultSky->MieScatteringScale * FMath::Exp(DropKm / Sky->MieExponentialDistribution);
		Sky->MieAbsorptionScale = DefaultSky->MieAbsorptionScale * FMath::Exp(DropKm / Sky->MieExponentialDistribution);
		Sky->MarkRenderStateDirty();
		Count++;
	}

	if (Count == 0)
	{
		UE_LOG(LogTemp, Warning, TEXT("MatchSkyAtmosphereToBody: no SkyAtmosphere actor found in the level"));
	}
}

#if WITH_EDITOR
namespace
{
	UStaticMesh* CreateSphereStaticMesh(UObject* Outer, int32 Steps, double Radius)
	{
		const FString AssetName = FString::Printf(TEXT("SM_Sphere_%d_%lld"), Steps, FMath::RoundToInt64(Radius));
		const FString AssetPath = FString("/Game/LandscapeCombinator/Generated/Spheres/") + AssetName;
		if (UStaticMesh* Existing = LoadObject<UStaticMesh>(nullptr, *(AssetPath + "." + AssetName), nullptr, LOAD_NoWarn)) return Existing;

		UDynamicMesh* SphereMesh = NewObject<UDynamicMesh>(Outer);
		UGeometryScriptLibrary_MeshPrimitiveFunctions::AppendSphereBox(
			SphereMesh, FGeometryScriptPrimitiveOptions(), FTransform(),
			Radius, Steps, Steps, Steps, EGeometryScriptPrimitiveOriginMode::Center
		);

		UE::AssetUtils::FStaticMeshAssetOptions Options;
		Options.NewAssetPath = AssetPath;
		Options.NumMaterialSlots = 1;
		Options.SourceMeshes.DynamicMeshes.Add(SphereMesh->GetMeshPtr());

		UE::AssetUtils::FStaticMeshResults Results;
		if (UE::AssetUtils::CreateStaticMeshAsset(Options, Results) != UE::AssetUtils::ECreateStaticMeshResult::Ok || !IsValid(Results.StaticMesh))
		{
			LCReporter::ShowError(LOCTEXT("ALevelCoordinates::SpawnSphere::NoMesh", "Could not create the sphere static mesh, please check log output."));
			return nullptr;
		}

		UStaticMesh* Mesh = Results.StaticMesh;
		Mesh->Modify();
		if (!Mesh->GetBodySetup()) Mesh->CreateBodySetup();
		if (UBodySetup* BodySetup = Mesh->GetBodySetup())
		{
			BodySetup->Modify();
			BodySetup->RemoveSimpleCollision();
			BodySetup->CollisionTraceFlag = ECollisionTraceFlag::CTF_UseComplexAsSimple;
			BodySetup->InvalidatePhysicsData();
			BodySetup->CreatePhysicsMeshes();
		}
		Mesh->MarkPackageDirty();
		return Mesh;
	}

	AStaticMeshActor* FindOrSpawnSphereActor(UWorld* World, const FVector& Center, ALevelCoordinates* Body)
	{
		static const FName SphereTag("LCBodySphere");
		AStaticMeshActor* Unbound = nullptr;
		for (TActorIterator<AStaticMeshActor> It(World); It; ++It)
		{
			if (!It->ActorHasTag(SphereTag)) continue;
			ALevelCoordinates* SphereBody = ALevelCoordinates::GetBoundBody(*It);
			if (SphereBody == Body)
			{
				It->Modify();
				return *It;
			}
			if (!SphereBody && !Unbound) Unbound = *It;
		}

		if (Unbound)
		{
			Unbound->Modify();
			ALevelCoordinates::BindBody(Unbound, Body);
			return Unbound;
		}

		AStaticMeshActor* Actor = World->SpawnActor<AStaticMeshActor>(Center, FRotator::ZeroRotator);
		if (!IsValid(Actor)) return nullptr;
		Actor->Tags.Add(SphereTag);
		ALevelCoordinates::BindBody(Actor, Body);
		Actor->SetActorLabel(TEXT("BodySphere"));
		return Actor;
	}
}

bool ALevelCoordinates::SpawnSphere()
{
	UWorld* World = GetWorld();
	if (!IsValid(World)) return false;

	UStaticMesh* Mesh = CreateSphereStaticMesh(this, SphereSteps, FMath::Max(GlobalCoordinates->BodyRadiusCm + SphereRadiusOffsetCm, 1.0));
	if (!IsValid(Mesh)) return false;

	SyncBodyLocation();
	const FVector Center = GlobalCoordinates->SphereCenter();

	AStaticMeshActor* SphereActor = FindOrSpawnSphereActor(World, Center, this);
	if (!IsValid(SphereActor)) return false;

	UStaticMeshComponent* Component = SphereActor->GetStaticMeshComponent();
	Component->SetMobility(EComponentMobility::Movable);
	Component->SetStaticMesh(Mesh);
	Component->SetCollisionProfileName(TEXT("BlockAll"));
	Component->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
	Component->SetCastShadow(false);
	SphereActor->SetActorLocation(Center);
	SphereActor->SetActorScale3D(FVector::OneVector);
	Component->SetMobility(EComponentMobility::Static);
	return true;
}
#endif

bool ALevelCoordinates::IsSphereModel() const
{
	return UGlobalCoordinates::IsSphere(GlobalCoordinates);
}

FLinearColor ALevelCoordinates::MakeBodyVector(const UGlobalCoordinates* G)
{
	if (!IsValid(G)) return FLinearColor(0.f, 0.f, 0.f, 0.f);
	return FLinearColor(
		(float) UGlobalCoordinates::GetSphereRadiusCm(G),
		(float) G->WorldOriginLat,
		(float) G->WorldOriginLong,
		G->IsSphere() ? 1.f : 0.f
	);
}

void ALevelCoordinates::UpdateBodyParameters()
{
	UWorld* World = GetWorld();
	if (IsTemplate() || !IsValid(World) || !IsValid(GlobalCoordinates)) return;

	for (TObjectIterator<ULCMaterialBinding> It; It; ++It)
	{
		if (IsValid(*It) && It->GetWorld() == World) It->RequestRebuild();
	}
}

void ALevelCoordinates::PostRegisterAllComponents()
{
	Super::PostRegisterAllComponents();
	UpdateViewportTicker();
	SyncBodyLocation();
	UpdateBodyParameters();
}

void ALevelCoordinates::SyncBodyLocation()
{
	if (IsValid(GlobalCoordinates)) GlobalCoordinates->BodyLocation = bBodyAtActorLocation ? GetActorLocation() : FVector::ZeroVector;
}

bool ALevelCoordinates::IsNearestSphereBody(const FVector& Location) const
{
	return bSphereViewportNavigation && FindNearestSphereBody(GetWorld(), Location, true) == this;
}

ALevelCoordinates* ALevelCoordinates::FindNearestSphereBody(const UWorld* World, const FVector& Location, bool bViewportNavigationOnly)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("LevelCoordinates::FindNearestSphereBody");
	if (!World) return nullptr;
	ALevelCoordinates* Nearest = nullptr;
	double BestDist = DBL_MAX;
	ForEachInWorld(World, [&](ALevelCoordinates* Candidate)
	{
		if (Candidate->IsHidden() || (bViewportNavigationOnly && !Candidate->bSphereViewportNavigation) || !UGlobalCoordinates::IsSphere(Candidate->GlobalCoordinates)) return;
		const double Dist = FMath::Abs((Location - Candidate->GlobalCoordinates->SphereCenter()).Size() - Candidate->GlobalCoordinates->BodyRadiusCm);
		if (Dist < BestDist)
		{
			BestDist = Dist;
			Nearest = Candidate;
		}
	});
	return Nearest;
}

FVector ALevelCoordinates::UpAt(const UWorld* World, const FVector& Location)
{
	const ALevelCoordinates* Body = FindNearestSphereBody(World, Location);
	return Body ? Body->GlobalCoordinates->Up(Location) : FVector::UpVector;
}

void ALevelCoordinates::BeginDestroy()
{
	if (ViewportTickHandle.IsValid()) FTSTicker::GetCoreTicker().RemoveTicker(ViewportTickHandle);
	Super::BeginDestroy();
}

#if WITH_EDITOR
void ALevelCoordinates::PostEditMove(bool bFinished)
{
	Super::PostEditMove(bFinished);
	if (bFinished) RefreshBodyLocation();
}

void ALevelCoordinates::RefreshBodyLocation()
{
	if (!IsValid(GlobalCoordinates)) return;
	const FVector OldLocation = GlobalCoordinates->BodyLocation;
	SyncBodyLocation();
	UpdateBodyParameters();
	if (!GlobalCoordinates->IsSphere() || GlobalCoordinates->BodyLocation.Equals(OldLocation)) return;

	static const FName SphereTag("LCBodySphere");
	for (TActorIterator<AStaticMeshActor> It(GetWorld()); It; ++It)
	{
		if (!It->ActorHasTag(SphereTag) || GetBoundBody(*It) != this) continue;
		UStaticMeshComponent* Component = It->GetStaticMeshComponent();
		It->Modify();
		Component->SetMobility(EComponentMobility::Movable);
		It->SetActorLocation(GlobalCoordinates->SphereCenter());
		Component->SetMobility(EComponentMobility::Static);
	}
	MatchSkyAtmosphereToBody();
}

void ALevelCoordinates::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
	Super::PostEditChangeProperty(PropertyChangedEvent);
	UpdateViewportTicker();
	if (PropertyChangedEvent.GetPropertyName() == GET_MEMBER_NAME_CHECKED(ALevelCoordinates, bBodyAtActorLocation)) RefreshBodyLocation();
}
#endif

void ALevelCoordinates::SetSphereViewportNavigation(bool bEnabled)
{
	Modify();
	bSphereViewportNavigation = bEnabled;
	UpdateViewportTicker();
}

#if WITH_EDITOR && !UE_VERSION_OLDER_THAN(5, 2, 0)
#define LC_VIEWPORT_EXTENSION 1
#else
#define LC_VIEWPORT_EXTENSION 0
#endif

#if LC_VIEWPORT_EXTENSION
class FBodyViewportExtension : public FSceneViewExtensionBase
{
public:
	FBodyViewportExtension(const FAutoRegister& AutoRegister, TFunction<void()> InCallback)
		: FSceneViewExtensionBase(AutoRegister), Callback(MoveTemp(InCallback)) {}

	virtual void SetupViewFamily(FSceneViewFamily& InViewFamily) override { if (Callback) Callback(); }
	virtual void SetupView(FSceneViewFamily& InViewFamily, FSceneView& InView) override {}
	virtual void BeginRenderViewFamily(FSceneViewFamily& InViewFamily) override {}
	virtual void PreRenderViewFamily_RenderThread(FRDGBuilder& GraphBuilder, FSceneViewFamily& InViewFamily) override {}
	virtual void PreRenderView_RenderThread(FRDGBuilder& GraphBuilder, FSceneView& InView) override {}

private:
	TFunction<void()> Callback;
};
#endif

void ALevelCoordinates::UpdateViewportTicker()
{
#if WITH_EDITOR
	if (ViewportTickHandle.IsValid())
	{
		FTSTicker::GetCoreTicker().RemoveTicker(ViewportTickHandle);
		ViewportTickHandle.Reset();
	}
	ViewportExtension.Reset();
	ViewportLastLocations.Reset();
	ViewportLastRotators.Reset();
	UWorld* ThisWorld = GetWorld();
	if (!bSphereViewportNavigation || IsTemplate() || !ThisWorld || ThisWorld->WorldType != EWorldType::Editor) return;
	ViewportTickHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateUObject(this, &ALevelCoordinates::TickViewport), 0.0f);
#if LC_VIEWPORT_EXTENSION
	TWeakObjectPtr<ALevelCoordinates> WeakThis(this);
	ViewportExtension = FSceneViewExtensions::NewExtension<FBodyViewportExtension>([WeakThis]()
	{
		if (ALevelCoordinates* Self = WeakThis.Get()) Self->TickViewport(0.0f);
	});
#endif
#endif
}

bool ALevelCoordinates::TickViewport(float DeltaTime)
{
#if WITH_EDITOR
	if (!GEditor || !IsValid(GlobalCoordinates)) return true;
	if (!GlobalCoordinates->IsSphere())
	{
		ViewportLastLocations.Reset();
		ViewportLastRotators.Reset();
		return true;
	}
	for (FEditorViewportClient* VC : GEditor->GetLevelViewportClients())
	{
		if (!VC || !VC->IsPerspective()) continue;
		void* Key = static_cast<void*>(VC);
		const FVector CurrentLocation = VC->GetViewLocation();
		if (VC->GetViewTransform().IsPlaying())
		{
			ViewportLastLocations.Add(Key, CurrentLocation);
			ViewportLastRotators.Add(Key, VC->GetViewRotation());
			continue;
		}
		if (!IsNearestSphereBody(CurrentLocation))
		{
			ViewportLastLocations.Remove(Key);
			ViewportLastRotators.Remove(Key);
			continue;
		}
		const FRotator CurrentRotation = VC->GetViewRotation();
		FVector Location = CurrentLocation;
		FRotator Rotation = CurrentRotation;
		FBodyNavigation::Apply(*GlobalCoordinates, ViewportLastLocations.Find(Key), ViewportLastRotators.Find(Key), Location, Rotation);

		if (!Location.Equals(CurrentLocation, 0.01) || !Rotation.Equals(CurrentRotation, 0.001))
		{
			VC->SetViewLocation(Location);
			VC->SetViewRotation(Rotation);
			VC->Invalidate();
		}
		ViewportLastLocations.Add(Key, VC->GetViewLocation());
		ViewportLastRotators.Add(Key, VC->GetViewRotation());
	}
#endif
	return true;
}

static FString DownloadWorldMap(bool bSphere, int Width, int Height)
{
	const double MinLong = bSphere ? -180 : -179.999989;
	const double MaxLong = bSphere ? 180 : 179.999988;
	const double MinLat = bSphere ? -90 : -89;
	const double MaxLat = bSphere ? 90 : 89;

	const FString Layer = bSphere ?
		TEXT("https://gibs.earthdata.nasa.gov/wms/epsg4326/best/wms.cgi?LAYERS=BlueMarble_ShadedRelief_Bathymetry") :
		TEXT("https://basemap.nationalmap.gov:443/arcgis/services/USGSImageryOnly/MapServer/WmsServer?LAYERS=0");

	const FString URL = Layer + FString::Format(
		TEXT("&FORMAT=image/tiff&SERVICE=WMS&VERSION=1.3.0&REQUEST=GetMap&CRS=CRS:84&STYLES=&BBOX={0},{1},{2},{3}&WIDTH={4}&HEIGHT={5}"),
		{
			MinLong, MinLat, MaxLong, MaxLat,
			Width, Height
		}
	);

	const FString CoordinatesDir = FPaths::Combine(UConcurrencySettings::GetTemporaryFolder(), "Coordinates");
	const FString DownloadedWorldMapPath = FPaths::Combine(CoordinatesDir, FString::Format(TEXT("DownloadedWorldMap_{0}.tif"), { FTextLocalizationResource::HashString(URL) }));
	const FString WorldMapPath = FPaths::Combine(CoordinatesDir, "WorldMap.tif");

	if (!Download::SynchronousFromURL(URL, DownloadedWorldMapPath, true))
	{
		LCReporter::ShowError(
			LOCTEXT("ALevelCoordinates::DownloadWorldMap::Download", "Could not download world map.")
		);
		return "";
	}

	if (!GDALInterface::AddGeoreference(DownloadedWorldMapPath, WorldMapPath, "EPSG:4326", MinLong, MaxLong, MinLat, MaxLat))
	{
		LCReporter::ShowError(
			LOCTEXT("ALevelCoordinates::DownloadWorldMap::Georeference", "Could not write coordinate system to world map.")
		);
		return "";
	}

	return WorldMapPath;
}

void ALevelCoordinates::CreateWorldMap()
{
	if (!GlobalCoordinates)
	{
		LCReporter::ShowError(
			LOCTEXT("ALevelCoordinates::CreateWorldMap::1", "This LevelCoordinates Actor doesn't have GlobalCoordinates.")
		);
		return;
	}

	if (GlobalCoordinates->IsSphere())
	{
#if WITH_EDITOR
		if (!SpawnSphere()) return;
#endif
		MatchSkyAtmosphereToBody();
		if (!bApplyWorldMapTexture) return;
	}

	if (!IsValid(GlobalCoordinates->IsSphere() ? WorldMapSphereMaterial : WorldMapMaterial)) return;

	if (bUseLocalFile)
	{
		CreateWorldMapFromFile(PathToGeoreferencedWorldMap);
	}
	else
	{
		Async(EAsyncExecution::Thread, [WeakThis = TWeakObjectPtr<ALevelCoordinates>(this), bSphere = GlobalCoordinates->IsSphere(), MapWidth = Width, MapHeight = Height]()
		{
			const FString Path = DownloadWorldMap(bSphere, MapWidth, MapHeight);
			if (Path.IsEmpty()) return;

			ExecuteOnGameThread(TEXT("ALevelCoordinates::CreateWorldMap"), [WeakThis, Path]()
			{
				if (ALevelCoordinates* This = WeakThis.Get()) This->CreateWorldMapFromFile(Path);
			});
		});
	}
}

void ALevelCoordinates::CreateWorldMapFromFile(FString Path)
{
	if (!GlobalCoordinates) return;

	const bool bSphere = GlobalCoordinates->IsSphere();
	UMaterialInterface* Material = bSphere ? WorldMapSphereMaterial : WorldMapMaterial;
	if (!IsValid(Material)) return;

	if (bSphere)
	{
		Async(EAsyncExecution::Thread, [WeakThis = TWeakObjectPtr<ALevelCoordinates>(this), Path]()
		{
			int ImageWidth, ImageHeight;
			TArray<FColor> Colors;
			if (!GDALInterface::ReadColorsFromFile(Path, ImageWidth, ImageHeight, Colors))
			{
				LCReporter::ShowError(FText::Format(
					LOCTEXT("ALevelCoordinates::CreateWorldMapFromFile::ReadColors", "Could not read colors from file {0}."),
					FText::FromString(Path)
				));
				return;
			}

			ExecuteOnGameThread(TEXT("ALevelCoordinates::ApplyWorldMapToSphere"), [WeakThis, ImageWidth, ImageHeight, Colors = MoveTemp(Colors)]() mutable
			{
				if (ALevelCoordinates* This = WeakThis.Get()) This->ApplyWorldMapToSphere(ImageWidth, ImageHeight, Colors);
			});
		});
		return;
	}

	FVector4d Coordinates;
	if (!UDecalCoordinates::CreateDecal(GetWorld(), Material, Path, Coordinates).IsValid()) return;

	AStaticMeshActor* PlaneActor = GetWorld()->SpawnActor<AStaticMeshActor>();
#if WITH_EDITOR
	PlaneActor->SetActorLabel("WorldMapPlane");
#endif
	PlaneActor->GetStaticMeshComponent()->SetStaticMesh(LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Plane")));
	PlaneActor->SetActorLocation(FVector((Coordinates[1] + Coordinates[0]) / 2, (Coordinates[2] + Coordinates[3]) / 2, 0));

	// Z-scale = 1 has weird lighting issues when X and Y are large, so we use Z-scale = X-scale
	PlaneActor->SetActorScale3D(FVector((Coordinates[1] - Coordinates[0]) / 100, (Coordinates[2] - Coordinates[3]) / 100, (Coordinates[1] - Coordinates[0]) / 100));
}

void ALevelCoordinates::ApplyWorldMapToSphere(int ImageWidth, int ImageHeight, TArray<FColor>& Colors)
{
	if (!GlobalCoordinates || !IsValid(WorldMapSphereMaterial)) return;

	static const FName SphereTag("LCBodySphere");
	UStaticMeshComponent* SphereComponent = nullptr;
	for (TActorIterator<AStaticMeshActor> It(GetWorld()); It; ++It)
	{
		if (It->ActorHasTag(SphereTag)) { SphereComponent = It->GetStaticMeshComponent(); break; }
	}
	if (!IsValid(SphereComponent))
	{
		LCReporter::ShowError(LOCTEXT("ALevelCoordinates::CreateWorldMapFromFile::NoSphere", "Could not find the body sphere actor."));
		return;
	}

	UTexture2D* NewTexture = UDecalCoordinates::CreateDecalTexture(ImageWidth, ImageHeight, Colors, this, TEXT("T_WorldMapSphere"), true);
	if (!IsValid(NewTexture)) return;

	UMaterialInstanceDynamic* MID = UMaterialInstanceDynamic::Create(WorldMapSphereMaterial, this);
	MID->SetTextureParameterValue(FName("Texture"), NewTexture);
	GlobalCoordinates->SetSphereMappingParameters(MID, FVector2D(-180.0, -90.0), FVector2D(180.0, 90.0));
	SphereComponent->SetMaterial(0, MID);
}

#undef LOCTEXT_NAMESPACE
