// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#include "LCWater/LCSea.h"
#include "Coordinates/GlobalCoordinates.h"
#include "Coordinates/LevelCoordinates.h"
#include "LCCommon/LCBlueprintLibrary.h"
#include "LCCommon/LCDynamicMeshComponent.h"

#include "Engine/World.h"
#include "EngineUtils.h"
#include "GeometryScript/MeshNormalsFunctions.h"
#include "HAL/PlatformTime.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(LCSea)

namespace
{
	constexpr int32 NumSectors = 96;
	constexpr double FirstRingCm = 10000;
	constexpr double MinMoveCm = 5000;
	constexpr double GroundSearchCm = 10000000;
	constexpr double VisibilityCheckIntervalSeconds = 0.5;
	constexpr double VisibilityCheckMoveCm = 50000.0;
}

ALCSea::ALCSea()
{
	PrimaryActorTick.bCanEverTick = true;
	PrimaryActorTick.TickGroup = TG_PostUpdateWork;

	RootComponent = CreateDefaultSubobject<USceneComponent>(TEXT("RootComponent"));

	Sheet = CreateDefaultSubobject<ULCDynamicMeshComponent>(TEXT("Sheet"), true);
	Sheet->SetupAttachment(RootComponent);
	Sheet->SetMobility(EComponentMobility::Movable);
	Sheet->SetUsingAbsoluteLocation(true);
	Sheet->SetUsingAbsoluteRotation(true);
	Sheet->SetUsingAbsoluteScale(true);
	Sheet->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	Sheet->SetCastShadow(false);
	Sheet->SetVisibility(false);
}

FVector ALCSea::GetSurface(const UGlobalCoordinates* GlobalCoordinates, const FVector& Location) const
{
	const double Altitude = UGlobalCoordinates::IsSphere(GlobalCoordinates)
		? FVector::Dist(Location, GlobalCoordinates->SphereCenter()) - GlobalCoordinates->BodyRadiusCm
		: Location.Z;
	return Location + UGlobalCoordinates::Up(GlobalCoordinates, Location) * (SeaLevel - Altitude);
}

TOptional<FVector> ALCSea::FindSurface(const UWorld& World, const FVector& Location)
{
	const TActorIterator<ALCSea> Sea(&World);
	if (!Sea) return {};
	return Sea->GetSurface(ALevelCoordinates::GetGlobalCoordinatesFor(*Sea, false), Location);
}

bool ALCSea::IsVisibleFrom(const FVector& Viewer, const FVector& Surface, const FVector& Up)
{
	if (MaxAltitudeKm > 0 && (Viewer - Surface).Dot(Up) > MaxAltitudeKm * 100000) return false;
	if (GroundTag.IsNone()) return true;

	const double Now = FPlatformTime::Seconds();
	const bool bMovedFar = FVector::DistSquared(Viewer, LastVisibilityCheckLocation) >= FMath::Square(VisibilityCheckMoveCm);
	if (!bHasCachedVisibility || Now >= NextVisibilityCheckTime || bMovedFar)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE_STR("ALCSea::CheckGroundVisibility");
		FHitResult Ground;
		bCachedGroundVisible = ULCBlueprintLibrary::TraceActorWithTag(GetWorld(), Surface + Up * GroundSearchCm, Surface - Up * GroundSearchCm, GroundTag, Ground);
		bHasCachedVisibility = true;
		LastVisibilityCheckLocation = Viewer;
		NextVisibilityCheckTime = Now + VisibilityCheckIntervalSeconds;
	}
	return bCachedGroundVisible;
}

void ALCSea::Tick(float DeltaSeconds)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("ALCSea::Tick");
	Super::Tick(DeltaSeconds);

	FVector Viewer;
	const bool bHasViewer = GetWorld()->IsGameWorld()
		? ULCBlueprintLibrary::GetFirstPlayerPosition(GetWorld(), Viewer)
		: ULCBlueprintLibrary::GetEditorViewClientPosition(Viewer);
	if (!bHasViewer) return;

	const UGlobalCoordinates* GlobalCoordinates = ALevelCoordinates::GetGlobalCoordinatesFor(this, false);
	const FVector Surface = GetSurface(GlobalCoordinates, Viewer);
	const bool bVisible = IsVisibleFrom(Viewer, Surface, UGlobalCoordinates::Up(GlobalCoordinates, Viewer));
	Sheet->SetVisibility(bVisible);
	if (!bVisible) return;

	const double BodyRadius = UGlobalCoordinates::GetSphereRadiusCm(GlobalCoordinates);
	const bool bRebuild = BodyRadius != SheetBodyRadius;
	if (bRebuild) BuildSheet(BodyRadius);
	if (!bRebuild && FVector::Dist(Surface, Sheet->GetComponentLocation()) < MinMoveCm) return;

	Sheet->SetWorldLocationAndRotation(Surface, UGlobalCoordinates::Alignment(GlobalCoordinates, Surface));
	Sheet->ResetSceneVelocity();
}

void ALCSea::BuildSheet(double BodyRadius)
{
	SheetBodyRadius = BodyRadius;

	UDynamicMesh* Mesh = Sheet->GetDynamicMesh();
	Mesh->Reset();
	Mesh->EditMesh([this, BodyRadius](UE::Geometry::FDynamicMesh3& Rings)
	{
		const double SeaRadius = BodyRadius + SeaLevel;
		const double LastRingCm = BodyRadius > 0 ? FMath::Min(RadiusKm * 100000, SeaRadius) : RadiusKm * 100000;
		const double Growth = 1 + UE_DOUBLE_TWO_PI / NumSectors;

		const int32 Center = Rings.AppendVertex(FVector3d::Zero());
		int32 Inner = INDEX_NONE;
		for (double Distance = FirstRingCm; Inner == INDEX_NONE || Distance < LastRingCm * Growth; Distance *= Growth)
		{
			const double Length = FMath::Min(Distance, LastRingCm);
			const double Angle = BodyRadius > 0 ? Length / SeaRadius : 0;
			const double Reach = BodyRadius > 0 ? SeaRadius * FMath::Sin(Angle) : Length;
			const double Height = BodyRadius > 0 ? -2 * SeaRadius * FMath::Square(FMath::Sin(Angle / 2)) : 0;

			const int32 Outer = Rings.MaxVertexID();
			for (int32 Sector = 0; Sector < NumSectors; Sector++)
			{
				const double Direction = UE_DOUBLE_TWO_PI * Sector / NumSectors;
				Rings.AppendVertex(FVector3d(Reach * FMath::Cos(Direction), Reach * FMath::Sin(Direction), Height));
			}
			for (int32 Sector = 0; Sector < NumSectors; Sector++)
			{
				const int32 Next = (Sector + 1) % NumSectors;
				if (Inner == INDEX_NONE)
				{
					Rings.AppendTriangle(Center, Outer + Next, Outer + Sector);
					continue;
				}
				Rings.AppendTriangle(Inner + Sector, Inner + Next, Outer + Next);
				Rings.AppendTriangle(Inner + Sector, Outer + Next, Outer + Sector);
			}
			Inner = Outer;
		}
	});
	UGeometryScriptLibrary_MeshNormalsFunctions::SetPerVertexNormals(Mesh);
}

void ALCSea::PostRegisterAllComponents()
{
	Super::PostRegisterAllComponents();
	if (!IsTemplate()) Sheet->SetMaterial(0, Material.LoadSynchronous());
}

#if WITH_EDITOR

void ALCSea::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
	SheetBodyRadius = -1;
	Super::PostEditChangeProperty(PropertyChangedEvent);
}

#endif
