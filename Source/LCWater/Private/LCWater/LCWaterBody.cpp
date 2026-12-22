// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#include "LCWater/LCWaterBody.h"
#include "LCWater/LCWaterShape.h"
#include "LCWater/LogLCWater.h"
#include "Coordinates/GlobalCoordinates.h"
#include "Coordinates/LevelCoordinates.h"
#include "OSMUserData/OSMUserData.h"
#include "LCCommon/LCBlueprintLibrary.h"
#include "LCCommon/LCDynamicMeshComponent.h"

#include "Components/SplineComponent.h"
#include "Components/DynamicMeshComponent.h"
#include "UDynamicMesh.h"
#include "GeometryScript/MeshPrimitiveFunctions.h"
#include "GeometryScript/MeshRemeshFunctions.h"
#include "GeometryScript/MeshNormalsFunctions.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(LCWaterBody)

namespace
{
	constexpr double MaxSphereSagittaCm = 10;
}

ALCWaterBody::ALCWaterBody()
{
	PrimaryActorTick.bCanEverTick = false;

	SplineComponent = CreateDefaultSubobject<USplineComponent>(TEXT("SplineComponent"));
	SplineComponent->SetMobility(EComponentMobility::Static);
	SplineComponent->SetClosedLoop(true);
	RootComponent = SplineComponent;

	DynamicMeshComponent = CreateDefaultSubobject<ULCDynamicMeshComponent>(TEXT("DynamicMeshComponent"));
	DynamicMeshComponent->SetMobility(EComponentMobility::Static);
	DynamicMeshComponent->SetupAttachment(RootComponent);
}

ALCWaterBody::~ALCWaterBody() = default;

ALCWaterBody* ALCWaterBody::Spawn(UWorld* World, const UGlobalCoordinates* GlobalCoordinates, const FVector& Location)
{
	ALCWaterBody* WaterBody = World->SpawnActor<ALCWaterBody>(Location, UGlobalCoordinates::Alignment(GlobalCoordinates, Location).Rotator());
	if (!IsValid(WaterBody))
	{
		UE_LOG(LogLCWater, Error, TEXT("Could not spawn a water body"));
		return nullptr;
	}
	return WaterBody;
}

TUniquePtr<FLCWaterShape> ALCWaterBody::MakeShape() const
{
	TUniquePtr<FLCWaterShape> NewShape = MakeUnique<FLCWaterShape>();
	NewShape->Transform = GetActorTransform();

	const UGlobalCoordinates* GlobalCoordinates = ALevelCoordinates::GetGlobalCoordinatesFor(this, false);
	NewShape->bSphere = UGlobalCoordinates::IsSphere(GlobalCoordinates);
	if (NewShape->bSphere) NewShape->SphereCenter = NewShape->Transform.InverseTransformPosition(GlobalCoordinates->SphereCenter());

	NewShape->Outline = ULCBlueprintLibrary::GetSplinePoints(SplineComponent, NewShape->Transform);
	for (const FLCWaterRing& Hole : Holes) NewShape->Holes.Add(Hole.Points);

	if (bOverrideElevation && !NewShape->Outline.IsEmpty())
	{
		const FVector RefWorld = SplineComponent->GetLocationAtSplinePoint(0, ESplineCoordinateSpace::World);
		const double RefAltitude = NewShape->bSphere
			? FVector::Dist(RefWorld, GlobalCoordinates->SphereCenter()) - GlobalCoordinates->BodyRadiusCm
			: RefWorld.Z;
		const FVector SurfaceWorld = RefWorld + UGlobalCoordinates::Up(GlobalCoordinates, RefWorld) * (Elevation - RefAltitude);
		NewShape->SurfacePoint = NewShape->Transform.InverseTransformPosition(SurfaceWorld);
	}

	NewShape->bLine = !SplineComponent->IsClosedLoop();
	NewShape->LineWidth = LineWidth;
	NewShape->bFollowTerrain = bFollowTerrain;
	NewShape->TerrainOffset = Settings.TerrainOffset;
	NewShape->TerrainEdgeLength = Settings.TerrainEdgeLength;
	NewShape->BankOverlap = Settings.BankOverlap;
	NewShape->UnknownPoints = UnknownPoints;
	NewShape->HeightSamples = HeightSamples;
	NewShape->SampleRadius = SampleRadius;
	return NewShape;
}

bool ALCWaterBody::Prepare()
{
	Shape = MakeShape();

	if (!IsValid(DetachedMesh)) DetachedMesh = NewObject<UDynamicMesh>(this);
	DetachedMesh->Reset();
	return true;
}

void ALCWaterBody::Abort()
{
	Shape.Reset();
	if (IsInGameThread()) DetachedMesh = nullptr;
}

bool ALCWaterBody::BuildMesh()
{
	if (!Shape) return false;
	if (Shape->Build())
	{
		bool bTriangulationError = false;
		UGeometryScriptLibrary_MeshPrimitiveFunctions::AppendPolygonListTriangulation(
			DetachedMesh, FGeometryScriptPrimitiveOptions(), FTransform::Identity, Shape->GetPolygons(), FGeometryScriptPolygonsTriangulationOptions(), bTriangulationError
		);
	}
	if (DetachedMesh->GetTriangleCount() == 0) return true;

	double EdgeLength = TNumericLimits<double>::Max();
	if (Shape->bSphere && Shape->GetLevel() > 0) EdgeLength = FMath::Sqrt(8 * Shape->GetLevel() * MaxSphereSagittaCm);
	if (Shape->bFollowTerrain && Shape->TerrainEdgeLength > 0) EdgeLength = FMath::Min(EdgeLength, Shape->TerrainEdgeLength);

	if (EdgeLength > 1.0 && EdgeLength < TNumericLimits<double>::Max() && Shape->GetBounds().GetSize().GetMax() > EdgeLength)
	{
		FGeometryScriptRemeshOptions RemeshOptions;
		RemeshOptions.MeshBoundaryConstraint = EGeometryScriptRemeshEdgeConstraintType::Refine;
		FGeometryScriptUniformRemeshOptions UniformOptions;
		UniformOptions.TargetType = EGeometryScriptUniformRemeshTargetType::TargetEdgeLength;
		UniformOptions.TargetEdgeLength = static_cast<float>(EdgeLength);
		UGeometryScriptLibrary_RemeshingFunctions::ApplyUniformRemesh(DetachedMesh, RemeshOptions, UniformOptions);
	}

	DetachedMesh->EditMesh([this](UE::Geometry::FDynamicMesh3& Mesh)
	{
		TArray<int32> HiddenVertices;
		for (int32 VertexID : Mesh.VertexIndicesItr())
		{
			const FVector2D Point(Mesh.GetVertex(VertexID));
			if (const TOptional<double> Height = Shape->GetSurfaceHeight(Point)) Mesh.SetVertex(VertexID, Shape->AtHeight(Point, *Height));
			else HiddenVertices.Add(VertexID);
		}
		for (const int32 VertexID : HiddenVertices) Mesh.RemoveVertex(VertexID);
	});
	if (DetachedMesh->GetTriangleCount() > 0) UGeometryScriptLibrary_MeshNormalsFunctions::SetPerVertexNormals(DetachedMesh);
	return true;
}

void ALCWaterBody::Finish()
{
	UDynamicMesh* BuiltMesh = DetachedMesh;
	DetachedMesh = nullptr;
	Shape.Reset();

	if (!IsValid(BuiltMesh) || BuiltMesh->GetTriangleCount() == 0)
	{
		const FString* OSMId = UOSMUserData::FindField(UOSMUserData::Get(SplineComponent), TEXT("osm_id"));
		UE_LOG(LogLCWater, Warning, TEXT("%s (osm_id %s): skipped, could not build a surface from the water outline"), *GetActorNameOrLabel(), OSMId ? **OSMId : TEXT("?"));
		Destroy();
		return;
	}

	DynamicMeshComponent->SetCollisionProfileName(Settings.CollisionProfile.Name);
	DynamicMeshComponent->SetComplexAsSimpleCollisionEnabled(DynamicMeshComponent->IsCollisionEnabled());
	DynamicMeshComponent->SetMaterial(0, Settings.Material.LoadSynchronous());
	DynamicMeshComponent->GetDynamicMesh()->SetMesh(MoveTemp(*BuiltMesh->ExtractMesh()));
}

void ALCWaterBody::GetHoleRingsWorld(TArray<TArray<FVector>>& OutHoles) const
{
	if (Holes.IsEmpty()) return;
	const FTransform Transform = GetActorTransform();
	OutHoles.Reserve(OutHoles.Num() + Holes.Num());
	for (const FLCWaterRing& Hole : Holes)
	{
		if (Hole.Points.Num() < 3) continue;
		TArray<FVector>& Ring = OutHoles.AddDefaulted_GetRef();
		Ring.Reserve(Hole.Points.Num());
		for (const FVector& Point : Hole.Points) Ring.Add(Transform.TransformPosition(Point));
	}
}
