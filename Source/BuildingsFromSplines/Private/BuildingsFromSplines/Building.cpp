// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.


#include "BuildingsFromSplines/Building.h"
#include "BuildingsFromSplines/LogBuildingsFromSplines.h"
#include "OSMUserData/OSMUserData.h"
#include "LCCommon/LCBlueprintLibrary.h"
#include "LCCommon/LCDynamicMeshComponent.h"
#include "LCCommon/ActorsGenerator.h"
#include "LCCommon/Expression.h"
#include "LCCommon/ActorSelection.h"
#include "ConcurrencyHelpers/Concurrency.h"
#include "ConcurrencyHelpers/LCReporter.h"
#include "StraightSkeletonWrapper/StraightSkeletonFunctionLibrary.h"
#include "LandscapeUtils/LandscapeUtils.h"
#include "Coordinates/LevelCoordinates.h"

#include "Components/BrushComponent.h"
#include "Components/ShapeComponent.h"
#include "Kismet/GameplayStatics.h"
#include "Kismet/KismetMathLibrary.h"
#include "GeometryScript/MeshPrimitiveFunctions.h"
#include "GeometryScript/MeshTransformFunctions.h"
#include "GeometryScript/MeshAssetFunctions.h"
#include "GeometryScript/MeshMaterialFunctions.h"
#include "GeometryScript/MeshPolygroupFunctions.h"
#include "GeometryScript/MeshQueryFunctions.h"
#include "GeometryScript/MeshSelectionFunctions.h"
#include "GeometryScript/MeshBasicEditFunctions.h"
#include "GeometryScript/MeshNormalsFunctions.h"
#include "GeometryScript/MeshBooleanFunctions.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "GeometryScript/MeshSimplifyFunctions.h"
#include "GeometryScript/MeshUVFunctions.h"
#include "GeometryScript/PolyPathFunctions.h"
#include "GeometryScript/PolygonFunctions.h"
#include "Logging/StructuredLog.h"
#include "Polygon2.h"
#include "Misc/ScopeLock.h"
#include "UObject/GarbageCollection.h"
#include "UObject/StrongObjectPtr.h"
#include "Algo/Reverse.h"
#include "Stats/Stats.h"
#include "Kismet/KismetSystemLibrary.h"
#include "Misc/MessageDialog.h"
#include "Engine/World.h"
#include "Misc/EngineVersionComparison.h"


#if WITH_EDITOR

#include "GeometryScript/CreateNewAssetUtilityFunctions.h"
#include "AssetUtils/CreateStaticMeshUtil.h"
#include "Editor/EditorEngine.h"

#endif

#include UE_INLINE_GENERATED_CPP_BY_NAME(Building)

#define LOCTEXT_NAMESPACE "FBuildingsFromSplinesModule"
#define MILLIMETER 0.1

using namespace UE::Geometry;

namespace
{
#if UE_VERSION_OLDER_THAN(5, 4, 0)
	void RemoveSelfIntersections(TArray<FVector2D>& Poly) {}
#else
	void RemoveSelfIntersections(TArray<FVector2D>& Poly)
	{
		FGeometryScriptSimplePolygon SimplePolygon = UGeometryScriptLibrary_SimplePolygonFunctions::Conv_ArrayOfVector2DToGeometryScriptSimplePolygon(Poly);
		FGeometryScriptGeneralPolygonList PolygonList = UGeometryScriptLibrary_PolygonListFunctions::CreatePolygonListFromSimplePolygons({ SimplePolygon });
		PolygonList = UGeometryScriptLibrary_PolygonListFunctions::PolygonsUnion(PolygonList);

		int32 BestIndex = -1;
		double BestArea = -1;
		for (int32 i = 0; i < UGeometryScriptLibrary_PolygonListFunctions::GetPolygonCount(PolygonList); i++)
		{
			bool bValidIndex = false;
			const double Area = UGeometryScriptLibrary_PolygonListFunctions::GetPolygonArea(PolygonList, bValidIndex, i);
			if (bValidIndex && Area > BestArea)
			{
				BestArea = Area;
				BestIndex = i;
			}
		}
		if (BestIndex < 0) return;

		bool bValidIndices = false;
		TArray<FVector2D> NewVertices;
		UGeometryScriptLibrary_PolygonListFunctions::GetPolygonVertices(PolygonList, NewVertices, bValidIndices, BestIndex, -1);
		if (bValidIndices && NewVertices.Num() >= 3) Poly = MoveTemp(NewVertices);
	}
#endif
}

ABuilding::ABuilding() : AActor()
{
	PrimaryActorTick.bCanEverTick = false;

	EmptySceneComponent = CreateDefaultSubobject<USceneComponent>(TEXT("EmptySceneComponent"));
	EmptySceneComponent->SetMobility(EComponentMobility::Static);
	RootComponent = EmptySceneComponent;
	
	DynamicMeshComponent = CreateDefaultSubobject<ULCDynamicMeshComponent>(TEXT("DynamicMeshComponent"));
	DynamicMeshComponent->SetMobility(EComponentMobility::Static);
	DynamicMeshComponent->SetupAttachment(RootComponent);
	DynamicMeshComponent->SetNumMaterials(0);
	DynamicMeshComponent->SetNotifyRigidBodyCollision(true);

	SplineComponent = CreateDefaultSubobject<USplineComponent>(TEXT("SplineComponent"));
	SplineComponent->SetMobility(EComponentMobility::Static);
	SplineComponent->SetupAttachment(RootComponent);
	SplineComponent->SetClosedLoop(true);
	SplineComponent->ClearSplinePoints();
	SplineComponent->AddSplinePoint(FVector(0, 0, 0), ESplineCoordinateSpace::Local, false);
	SplineComponent->AddSplinePoint(FVector(0, 1200, 0), ESplineCoordinateSpace::Local, false);
	SplineComponent->AddSplinePoint(FVector(1200, 1200, 0), ESplineCoordinateSpace::Local, false);
	SplineComponent->AddSplinePoint(FVector(1200, 0, 0), ESplineCoordinateSpace::Local, false);
	SplineComponent->SetSplinePointType(0, ESplinePointType::Linear, false);
	SplineComponent->SetSplinePointType(1, ESplinePointType::Linear, false);
	SplineComponent->SetSplinePointType(2, ESplinePointType::Linear, false);
	SplineComponent->SetSplinePointType(3, ESplinePointType::Linear, false);
	SplineComponent->UpdateSpline();
	SplineComponent->bSplineHasBeenEdited = true;

	BaseClockwiseSplineComponent = CreateDefaultSubobject<USplineComponent>(TEXT("BaseClockwiseSplineComponent"));
	BaseClockwiseSplineComponent->SetMobility(EComponentMobility::Static);
	BaseClockwiseSplineComponent->SetupAttachment(RootComponent);
	BaseClockwiseSplineComponent->SetClosedLoop(true);
	BaseClockwiseSplineComponent->ClearSplinePoints();

	StairsHandle = CreateDefaultSubobject<USceneComponent>(TEXT("StairsHandle"));
	StairsHandle->SetupAttachment(RootComponent);
	OpeningsVisualizerComponent = CreateEditorOnlyDefaultSubobject<UOpeningsVisualizerComponent>(TEXT("OpeningsVisualizerComponent"));
	if (OpeningsVisualizerComponent) OpeningsVisualizerComponent->SetupAttachment(RootComponent); // null outside the editor
	
	CutoutSelection.ActorTag = "building-cutout";
	ULCBlueprintLibrary::AddActorTag(this, "can-push-buildings");
}

bool ABuilding::Cleanup_Implementation(bool bSkipPrompt)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("ABuilding::Cleanup");
	FScopeLock Lock(&GeometryLock);

	Modify();

	if (!DeleteGeneratedObjects(bSkipPrompt)) return false;
	bPrepared = false;

	TArray<AActor*> AttachedActors;
	GetAttachedActors(AttachedActors);

	for (AActor* Actor : AttachedActors)
	{
		if (IsValid(Actor)) Actor->Destroy();
	}

	if (IsValid(DynamicMeshComponent))
	{
		DynamicMeshComponent->SetNumMaterials(0);
		DynamicMeshComponent->GetDynamicMesh()->Reset();
	}

	if (IsValid(BaseClockwiseSplineComponent))
		BaseClockwiseSplineComponent->ClearSplinePoints();

	WallSegmentsAtFloorAndSplinePoint.Empty();
	WallSegmentKeysAtFloorAndSplinePoint.Empty();
	GeneratedSegments.Empty();
	FillersSizeAtFloorAndSplinePoint.Empty();
	Volume = nullptr;
	SplineMeshComponents.Empty();
	InstancedStaticMeshComponents.Empty();
	MeshToISM.Empty();

	return true;
}

void ABuilding::DeleteBuilding()
{
	Execute_Cleanup(this, true);
}

void ABuilding::PreRegisterAllComponents()
{
	Super::PreRegisterAllComponents();

	if (GetWorld()->IsGameWorld())
	{
		SplineComponent->SetDrawDebug(false);
		BaseClockwiseSplineComponent->SetDrawDebug(false);
	}
}

void ABuilding::Destroyed()
{
	Execute_Cleanup(this, true);
	Super::Destroyed();
}

void ABuilding::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	{
		FScopeLock Lock(&GeometryLock);
		bPrepared = false;
	}
	Super::EndPlay(EndPlayReason);
}

static bool HasPitchedCeiling(const UBuildingConfiguration* Config)
{
	return IsValid(Config)
		&& Config->bBuildFloorTiles
		&& Config->bBuildCeilingUnderPitchedRoof
		&& Config->RoofKind != ERoofKind::None
		&& Config->RoofKind != ERoofKind::Flat;
}

bool ABuilding::TryInsetClosedPolygon(const TArray<FVector2D>& InPolygon, double Offset, TArray<FVector2D>& OutPolygon)
{
	const int N = InPolygon.Num();
	if (N < 3 || Offset <= 0.0) return false;

	const double MaxMiterSq = FMath::Square(Offset * 4.0);
	OutPolygon.SetNum(N);

	for (int i = 0; i < N; i++)
	{
		bool bValid = true;
		const FVector2D Shifted = GetShiftedPoint(InPolygon, i, Offset, true, &bValid);
		if (!bValid || FVector2D::DistSquared(Shifted, InPolygon[i]) > MaxMiterSq) return false;
		OutPolygon[i] = Shifted;
	}

	for (int i = 0; i < N; i++)
	{
		const FVector2D OrigEdge = InPolygon[(i + 1) % N] - InPolygon[i];
		const FVector2D NewEdge = OutPolygon[(i + 1) % N] - OutPolygon[i];
		if (OrigEdge.SizeSquared() > 1.0 && (FVector2D::DotProduct(NewEdge, OrigEdge) <= 0.0 || NewEdge.SizeSquared() < 1.0))
		{
			return false;
		}
	}

	const TPolygon2<double> OrigPoly(InPolygon);
	const TPolygon2<double> ShiftedPoly(OutPolygon);
	if (ShiftedPoly.IsClockwise() || FMath::Abs(ShiftedPoly.SignedArea()) <= 100.0 || !OrigPoly.Contains(ShiftedPoly)) return false;

	for (int i = 0; i < N; i++)
	{
		const FVector2D& A1 = OutPolygon[i];
		const FVector2D& A2 = OutPolygon[(i + 1) % N];
		if ((A2 - A1).SizeSquared() <= 1e-4) continue;
		const TSegment2<double> SegA(A1, A2);
		for (int j = i + 2; j < N; j++)
		{
			if (i == 0 && j == N - 1) continue;
			const FVector2D& B1 = OutPolygon[j];
			const FVector2D& B2 = OutPolygon[(j + 1) % N];
			if ((B2 - B1).SizeSquared() <= 1e-4) continue;
			if (SegA.Intersects(TSegment2<double>(B1, B2))) return false;
		}
	}

	return true;
}

void ABuilding::ComputeBaseVertices()
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("ComputeBaseVertices");

	int NumPoints = SplineComponent->GetNumberOfSplinePoints();
	if (NumPoints == 0) return;

	BaseVertices2D.Empty();
	SplineIndexToBaseSplineIndex.Empty();
	SplineIndexToBaseSplineIndex.SetNum(NumPoints + 1);

	/* Compute the projection of the spline (with subdivisions) in BaseVertices2D */

	for (int i = 0; i < NumPoints; i++)
	{
		SplineIndexToBaseSplineIndex[i] = BaseVertices2D.Num();

		FTransform Transform = SplineComponent->GetRelativeTransform();
		FVector Location = Transform.TransformPosition(SplineComponent->GetLocationAtSplinePoint(i, ESplineCoordinateSpace::Local));
		BaseVertices2D.Add({ Location[0], Location[1] });
		float Distance1 = SplineComponent->GetDistanceAlongSplineAtSplinePoint(i);
		float Distance2 = SplineComponent->GetDistanceAlongSplineAtSplinePoint(i + 1); // i + 1 = NumPoints seems to be OK here
		float Length = Distance2 - Distance1;

		if (Length == 0) continue;
		if (i == NumPoints - 1 && !SplineComponent->IsClosedLoop()) continue;

		for (int j = 0; j < ResolvedBCfg->WallSubdivisions; j++)
		{
			FVector SubLocation =
				Transform.TransformPosition(
					SplineComponent->GetLocationAtDistanceAlongSpline(
						Distance1 + (j + 1) * Length / (ResolvedBCfg->WallSubdivisions + 1),
						ESplineCoordinateSpace::Local
					)
				);
			BaseVertices2D.Add({ SubLocation[0], SubLocation[1] });
		}
	}

	// we also add an entry for `NumPoints` to avoid an edge case when querying the distance along spline
	SplineIndexToBaseSplineIndex[NumPoints] = BaseVertices2D.Num();

	
	/* If BaseVertices2D is counter-clockwise, flip the points (the first point remains the first) */

	TPolygon2<double> BasePolygon(BaseVertices2D);

	int NumSubPoints = BaseVertices2D.Num();

	TArray<FVector2D> ClockwiseBaseVertices2D;
	ClockwiseBaseVertices2D.SetNum(NumSubPoints);

	// clockwise for TPolygon2 is counter-clockwise in game (inverted Y axis)
	// (we only switch the order for closed loops)
	if (SplineComponent->IsClosedLoop() && BasePolygon.IsClockwise())
	{
		ClockwiseBaseVertices2D[0] = BaseVertices2D[0];
		for (int i = 1; i < NumSubPoints; i++)
		{
			ClockwiseBaseVertices2D[i] = BaseVertices2D[NumSubPoints - i];
		}

		BaseVertices2D = ClockwiseBaseVertices2D;
	}

	if (
		SplineComponent->IsClosedLoop() &&
		ResolvedBCfg->bKeepWallsInsideSpline &&
		ResolvedBCfg->GetBuildingGeometry() == EBuildingGeometry::BuildingWithFloorsAndEmptyInside &&
		ResolvedBCfg->ExternalWallThickness > 0
	)
	{
		TArray<FVector2D> InsetVertices2D;
		if (TryInsetClosedPolygon(BaseVertices2D, ResolvedBCfg->ExternalWallThickness, InsetVertices2D))
		{
			BaseVertices2D = MoveTemp(InsetVertices2D);
		}
	}
	
	/* Initialize the new spline corresponding to these base vertices */
	
	BaseClockwiseSplineComponent->ClearSplinePoints();
	for (int i = 0; i < NumSubPoints; i++)
	{
		FVector2D Point2D = BaseVertices2D[i];
		BaseClockwiseSplineComponent->AddSplinePoint(FVector(Point2D[0], Point2D[1], MinHeightLocal), ESplineCoordinateSpace::Local, false);
		BaseClockwiseSplineComponent->SetSplinePointType(i, ESplinePointType::Linear, false);
	}
	BaseClockwiseSplineComponent->SetClosedLoop(SplineComponent->IsClosedLoop());
	BaseClockwiseSplineComponent->UpdateSpline();

	
	/* Sample transform splines from the new spline */

	FGeometryScriptSplineSamplingOptions SamplingOptions;
	SamplingOptions.SampleSpacing = EGeometryScriptSampleSpacing::UniformTime;
	SamplingOptions.NumSamples = BaseClockwiseSplineComponent->GetNumberOfSplinePoints();

	UGeometryScriptLibrary_PolyPathFunctions::SampleSplineToTransforms(
		BaseClockwiseSplineComponent,
		BaseClockwiseFrames,
		BaseClockwiseFramesTimes,
		SamplingOptions,
		FTransform()
	);
}

void ABuilding::AddExternalThickness(double Thickness)
{
	if (ExternalWallPolygons.Contains(Thickness)) return;
	const int NumVertices = BaseVertices2D.Num();
	ExternalWallPolygons.Add(Thickness, TArray<FVector2D>());
	ExternalWallPolygons[Thickness].Reserve(NumVertices);
	for (int i = 0; i < NumVertices; i++)
		ExternalWallPolygons[Thickness].Add(GetShiftedPoint(BaseVertices2D, i, -Thickness, true));
}

void ABuilding::AddInternalThickness(double Thickness)
{
	if (InternalWallPolygons.Contains(Thickness)) return;
	const int NumVertices = BaseVertices2D.Num();
	InternalWallPolygons.Add(Thickness, TArray<FVector2D>());
	InternalWallPolygons[Thickness].Reserve(NumVertices);
	IndexToInternalIndex.Add(Thickness, TArray<int>());
	DeflatePolygon(
		BaseVertices2D,
		InternalWallPolygons[Thickness],
		IndexToInternalIndex[Thickness],
		Thickness
	);
}

void ABuilding::ComputeOffsetPolygons()
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("ComputeOffsetPolygons");

	if (BaseVertices2D.IsEmpty()) return;
	
	ExternalWallPolygons.Empty();
	InternalWallPolygons.Empty();
	IndexToInternalIndex.Empty();

	AddExternalThickness(ResolvedBCfg->ExternalWallThickness);
	AddInternalThickness(ResolvedBCfg->InternalWallThickness);

	LastFloorExternalWallThickness = 0;
	bool bHasLastFloorSegments = false;
	for (int i = 0; i < ExpandedLevelDescriptionsKeys.Num(); i++)
	{
		auto &LevelDescriptionKey = ExpandedLevelDescriptionsKeys[i];
		if (!ResolvedBCfg->HasLevel(LevelDescriptionKey)) continue;
		const bool bLastFloor = (i == ExpandedLevelDescriptionsKeys.Num() - 1);
		for (auto &[_, Ptr]: ResolvedBCfg->GetLevel(LevelDescriptionKey)->WallSegmentsMap)
		{
			UWallSegment* WallSegment = AssetLink::Resolve(Ptr.Get());
			if (!IsValid(WallSegment)) continue;
			if (bLastFloor)
			{
				bHasLastFloorSegments = true;
				const double SegmentExtThick = WallSegment->bOverrideWallThickness ? WallSegment->ExternalWallThickness : ResolvedBCfg->ExternalWallThickness;
				LastFloorExternalWallThickness = FMath::Max(LastFloorExternalWallThickness, SegmentExtThick);
			}
			if (WallSegment->bOverrideWallThickness)
			{
				AddExternalThickness(WallSegment->ExternalWallThickness);
				AddInternalThickness(WallSegment->InternalWallThickness);
			}
		}
	}
	if (!bHasLastFloorSegments)
	{
		LastFloorExternalWallThickness = ResolvedBCfg->ExternalWallThickness;
	}
}

FVector2D To2D(FVector Vector)
{
	return FVector2D(Vector[0], Vector[1]);
}

FVector To3D(FVector2D Vector)
{
	return FVector(Vector[0], Vector[1], 0);
}

FVector2D ABuilding::GetShiftedPoint(const TArray<FVector2D>& Polygon, int Index, double Offset, bool bIsLoop, bool* bOutValid)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("GetShiftedPoint");

	if (bOutValid) *bOutValid = true;
	const int NumPoints = Polygon.Num();
	check(0 <= Index && Index < NumPoints);

	const FVector2D& Point = Polygon[Index];
	if (NumPoints == 1 || Offset == 0.0)
	{
		return Point;
	}

	int PrevIndex = (Index + NumPoints - 1) % NumPoints;
	int NextIndex = (Index + 1) % NumPoints;
	if (bIsLoop)
	{
		for (int Steps = 0; Steps < NumPoints - 1 && (Point - Polygon[PrevIndex]).SizeSquared() <= 1e-4; Steps++)
		{
			PrevIndex = (PrevIndex + NumPoints - 1) % NumPoints;
		}
		for (int Steps = 0; Steps < NumPoints - 1 && (Polygon[NextIndex] - Point).SizeSquared() <= 1e-4; Steps++)
		{
			NextIndex = (NextIndex + 1) % NumPoints;
		}
	}

	const FVector2D WallDirection1 = (Point - Polygon[PrevIndex]).GetSafeNormal();
	const FVector2D WallDirection2 = (Polygon[NextIndex] - Point).GetSafeNormal();
	const FVector2D PointShift1 = Point + Offset * WallDirection1.GetRotated(90.0);
	const FVector2D PointShift2 = Point + Offset * WallDirection2.GetRotated(90.0);

	if (Index == 0 && !bIsLoop)
	{
		return PointShift2;
	}
	if (Index == NumPoints - 1 && !bIsLoop)
	{
		return PointShift1;
	}

	if (WallDirection1.IsNearlyZero() || WallDirection2.IsNearlyZero() ||
		(FMath::IsNearlyEqual(FVector2D::CrossProduct(WallDirection1, WallDirection2), 0.0, 1e-4) && FVector2D::DotProduct(WallDirection1, WallDirection2) <= 0.0))
	{
		if (bOutValid) *bOutValid = false;
		return Point;
	}

	return GetIntersection(PointShift1, WallDirection1, PointShift2, WallDirection2);
}

FVector2D ABuilding::GetIntersection(FVector2D Point1, FVector2D Direction1, FVector2D Point2, FVector2D Direction2)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("GetIntersection");

	// Point1.X + t * Direction1.X = Point2.X + t' * Direction2.X
	// Point1.Y + t * Direction1.Y = Point2.Y + t' * Direction2.Y

	// t * Direction1.X - t' * Direction2.X = Point2.X - Point1.X
	// t * Direction1.Y - t' * Direction2.Y = Point2.Y - Point1.Y

	double Det = -Direction1.X * Direction2.Y + Direction1.Y * Direction2.X;

	FVector2D Intersection;

	if (FMath::IsNearlyEqual(Det, 0.0, 1e-4))
	{
		Intersection = Point2;
	}
	else
	{
		double Num = -(Point2.X - Point1.X) * Direction2.Y + (Point2.Y - Point1.Y) * Direction2.X;
		double t = Num / Det;
		Intersection = Point1 + t * Direction1;
	}

	return Intersection;
}

void ABuilding::DeflatePolygon(const TArray<FVector2D>& Polygon, TArray<FVector2D>& OutOffsetPolygon, TArray<int>& OutIndexToOffsetIndex, double Offset)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("DeflatePolygon");

	const int NumVertices = Polygon.Num();
	OutOffsetPolygon.Empty();
	OutIndexToOffsetIndex.Empty();
	OutIndexToOffsetIndex.SetNum(NumVertices);

	for (int i = 0; i < NumVertices; i++)
	{
		const FVector2D Point = GetShiftedPoint(Polygon, i, Offset, true);

		bool bIsTooClose = false;
		if (Offset > 0)
		{
			for (int j = 0; j < NumVertices; j++)
			{
				const double Distance = TSegment2<double>::FastDistanceSquared(Polygon[j], Polygon[(j + 1) % NumVertices], Point);
				if (Distance < Offset * Offset - MILLIMETER)
				{
					bIsTooClose = true;
					break;
				}
			}
		}

		if (!bIsTooClose)
		{
			OutOffsetPolygon.Add(Point);
		}

		OutIndexToOffsetIndex[i] = OutOffsetPolygon.IsEmpty() ? 0 : OutOffsetPolygon.Num() - 1;
	}
}

static void ProjectWallUVs(UDynamicMesh* Mesh, const FVector2D& WallDirection, const FGeometryScriptMeshSelection& Selection = FGeometryScriptMeshSelection())
{
	const FRotator WallYaw(0, FMath::RadiansToDegrees(FMath::Atan2(WallDirection.Y, WallDirection.X)), 0);
	UGeometryScriptLibrary_MeshUVFunctions::SetMeshUVsFromBoxProjection(
		Mesh, 0, FTransform(WallYaw, FVector::ZeroVector, FVector(100, 100, 100)), Selection
	);
}

void ABuilding::AppendAlongSpline(UDynamicMesh* TargetMesh, bool bInternalWall, double BeginDistance, double Length, double Height, double ZOffset, double Thickness, int MaterialID)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("AppendAlongSpline");

	if (Length <= 0) return;

	TArray<FVector2D> Polygon;
	{
		TRACE_CPUPROFILER_EVENT_SCOPE_STR("AppendAlongSpline/MakePolygon");
		Polygon = MakePolygon(bInternalWall, BeginDistance, Length, Thickness);
	}
	if (Polygon.Num() < 3)
	{
		UE_LOG(LogBuildingsFromSplines, Verbose, TEXT("%s: skipping a degenerate wall piece (%d vertices, length %f, thickness %f)"), *GetName(), Polygon.Num(), Length, Thickness);
		return;
	}

	UDynamicMesh* WallMesh = AcquireScratchMesh();

	{
		TRACE_CPUPROFILER_EVENT_SCOPE_STR("AppendAlongSpline/AppendSimpleExtrudePolygon");
		UGeometryScriptLibrary_MeshPrimitiveFunctions::AppendSimpleExtrudePolygon(
			WallMesh,
			FGeometryScriptPrimitiveOptions(),
			FTransform(FVector(0, 0, ZOffset)),
			Polygon,
			Height
		);
	}

	/* Remap the material ID */

	{
		TRACE_CPUPROFILER_EVENT_SCOPE_STR("AppendAlongSpline/RemapMaterialIDs");
		UGeometryScriptLibrary_MeshMaterialFunctions::RemapMaterialIDs(WallMesh, 0, MaterialID);
	}

	/* Project UVs from position (box rotated to the wall direction) so all pieces of a wall share the same mapping */

	{
		TRACE_CPUPROFILER_EVENT_SCOPE_STR("AppendAlongSpline/UVBoxProjection");

		const FVector Tangent = BaseClockwiseSplineComponent->GetTangentAtDistanceAlongSpline(BeginDistance + Length / 2, ESplineCoordinateSpace::Local);
		ProjectWallUVs(WallMesh, FVector2D(Tangent));
	}

	/* Add WallMesh to our TargetMesh */

	{
		TRACE_CPUPROFILER_EVENT_SCOPE_STR("AppendAlongSpline/AppendMesh");
		UGeometryScriptLibrary_MeshBasicEditFunctions::AppendMesh(TargetMesh, WallMesh, FTransform(), true);
	}

	ReleaseScratchMesh(WallMesh);
}

static bool FindCapPolygroups(UDynamicMesh* Mesh, int& OutBottomID, int& OutTopID)
{
	TMap<int, double> AreaWeightedNormalZ;
	Mesh->ProcessMesh([&AreaWeightedNormalZ](const UE::Geometry::FDynamicMesh3& EditMesh)
	{
		for (int TID : EditMesh.TriangleIndicesItr())
		{
			FVector3d Normal, Centroid;
			double Area;
			EditMesh.GetTriInfo(TID, Normal, Area, Centroid);
			AreaWeightedNormalZ.FindOrAdd(EditMesh.GetTriangleGroup(TID)) += Normal.Z * Area;
		}
	});

	OutBottomID = INDEX_NONE;
	OutTopID = INDEX_NONE;
	double MinZ = TNumericLimits<double>::Max();
	double MaxZ = TNumericLimits<double>::Lowest();
	for (const TPair<int, double>& Pair : AreaWeightedNormalZ)
	{
		if (Pair.Value < MinZ) { MinZ = Pair.Value; OutBottomID = Pair.Key; }
		if (Pair.Value > MaxZ) { MaxZ = Pair.Value; OutTopID = Pair.Key; }
	}
	return OutBottomID != INDEX_NONE && OutTopID != INDEX_NONE && OutBottomID != OutTopID;
}

static bool SetBottomCapMaterialID(UDynamicMesh* Mesh, int MaterialID)
{
	int BottomID, TopID;
	if (!FindCapPolygroups(Mesh, BottomID, TopID)) return false;
	bool bIsValidPolygroupID;
	UGeometryScriptLibrary_MeshMaterialFunctions::SetPolygroupMaterialID(
		Mesh, FGeometryScriptGroupLayer(), BottomID, MaterialID, bIsValidPolygroupID, false, nullptr
	);
	return bIsValidPolygroupID;
}

bool ABuilding::AppendFloors(UDynamicMesh* TargetMesh)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("AppendFloors");

	/* Create one floor tile in FloorMesh */

	UDynamicMesh* FloorMesh = AcquireScratchMesh();

	if (BaseVertices2D.Num() < 3)
	{
		UE_LOG(LogBuildingsFromSplines, Warning, TEXT("%s has only %d base vertices, skipping its floors"), *GetName(), BaseVertices2D.Num());
		ReleaseScratchMesh(FloorMesh);
		return true;
	}
	UGeometryScriptLibrary_MeshPrimitiveFunctions::AppendSimpleExtrudePolygon(FloorMesh, FGeometryScriptPrimitiveOptions(), FTransform(), BaseVertices2D, 1);

	{
		TRACE_CPUPROFILER_EVENT_SCOPE_STR("AppendBuilding/FloorUVBoxProjection");

		if (ResolvedBCfg->bAutoGenerateUVsFloors)
		{
			double MaxCoordinate = 0;
			for (const FVector2D& P : BaseVertices2D)
			{
				MaxCoordinate = FMath::Max(MaxCoordinate, FMath::Abs(P.X));
				MaxCoordinate = FMath::Max(MaxCoordinate, FMath::Abs(P.Y));
			}
			if (MaxCoordinate <= 0) MaxCoordinate = 100;

			FTransform BoxTransform = FTransform(FRotator::ZeroRotator, FVector(), FVector(100, 100, 100));
			UGeometryScriptLibrary_MeshUVFunctions::SetMeshUVsFromBoxProjection(FloorMesh, 0, BoxTransform, FGeometryScriptMeshSelection());
		}
	}

	/* Set the Polygroup ID of ceiling to CeilingMaterialID in FloorMesh */

	FGeometryScriptIndexList PolygroupIDs0;
	UGeometryScriptLibrary_MeshPolygroupFunctions::GetPolygroupIDsInMesh(FloorMesh, FGeometryScriptGroupLayer(), PolygroupIDs0);
	TArray<int> PolygroupIDs = *PolygroupIDs0.List;

	int CeilingID, FloorID;
	if (!FindCapPolygroups(FloorMesh, CeilingID, FloorID))
	{
		UE_LOGFMT(LogBuildingsFromSplines, Error, "Internal error: something went wrong with the floor tile materials");
		return false;
	}

	/* Add several copies of the FloorMesh at every floor */

	double CurrentHeight = MinHeightLocal + EffectiveExtraWallBottom;
	double LastFloorThickness = 0.0;
	for (auto &LevelDescriptionKey: ExpandedLevelDescriptionsKeys)
	{
		if (!ResolvedBCfg->RequireLevel(LevelDescriptionKey)) return false;

		ULevelDescription* LevelDescription = ResolvedBCfg->GetLevel(LevelDescriptionKey);
		LastFloorThickness = LevelDescription->FloorThickness;

		if (ResolvedBCfg->bBuildFloorTiles)
		{
			bool bIsValidPolygroupID;
			UGeometryScriptLibrary_MeshMaterialFunctions::SetPolygroupMaterialID(
				FloorMesh,
				FGeometryScriptGroupLayer(),
				CeilingID,
				ResolvedBCfg->ResolveMaterial(LevelDescription->UnderFloorMaterialExpr),
				bIsValidPolygroupID,
				false,
				nullptr
			);
			UGeometryScriptLibrary_MeshMaterialFunctions::SetPolygroupMaterialID(
				FloorMesh,
				FGeometryScriptGroupLayer(),
				FloorID,
				ResolvedBCfg->ResolveMaterial(LevelDescription->FloorMaterialExpr),
				bIsValidPolygroupID,
				false,
				nullptr
			);
			for (int SideID : PolygroupIDs)
			{
				if (SideID == CeilingID || SideID == FloorID) continue;
				UGeometryScriptLibrary_MeshMaterialFunctions::SetPolygroupMaterialID(
					FloorMesh,
					FGeometryScriptGroupLayer(),
					SideID,
					ResolvedBCfg->ResolveMaterial(LevelDescription->FloorMaterialExpr),
					bIsValidPolygroupID,
					false,
					nullptr
				);
			}

			UGeometryScriptLibrary_MeshBasicEditFunctions::AppendMesh(
				TargetMesh, FloorMesh,
				FTransform(
					FRotator::ZeroRotator,
					FVector(0, 0, CurrentHeight),
					FVector(1, 1, LevelDescription->FloorThickness)
				),
				true
			);
		}

		// we update the CurrentHeight outside the "if" as we need the height in case we're adding a flat roof
		CurrentHeight += LevelDescription->LevelHeight;
	}
	

	/* Add the last floor with roof material for flat roof kind */
	if (ResolvedBCfg->RoofKind == ERoofKind::Flat)
	{
		const int32 RoofMatID = ResolvedBCfg->ResolveMaterial(ResolvedBCfg->RoofMaterialExpr);
		const int32 UnderRoofMatID = ResolvedBCfg->ResolveMaterial(ResolvedBCfg->UnderRoofMaterialExpr);
		for (int PolygroupID : PolygroupIDs)
		{
			bool bIsValidPolygroupID;
			UGeometryScriptLibrary_MeshMaterialFunctions::SetPolygroupMaterialID(
				FloorMesh, FGeometryScriptGroupLayer(), PolygroupID,
				PolygroupID == CeilingID ? UnderRoofMatID : RoofMatID,
				bIsValidPolygroupID, false, nullptr
			);
			if (!bIsValidPolygroupID) return false;
		}
	
		UGeometryScriptLibrary_MeshBasicEditFunctions::AppendMesh(
			TargetMesh, FloorMesh,
			FTransform(
				FRotator::ZeroRotator,
				FVector(0, 0, CurrentHeight),
				FVector(1, 1, 20)
			),
			true
		);
	}
	else if (HasPitchedCeiling(ResolvedBCfg) && LastFloorThickness > 0.0)
	{
		const int CeilingMaterialID = ResolvedBCfg->ResolveMaterial(ResolvedBCfg->UnderRoofMaterialExpr);
		bool bIsValidPolygroupID = false;
		for (int PolygroupID : PolygroupIDs)
		{
			UGeometryScriptLibrary_MeshMaterialFunctions::SetPolygroupMaterialID(
				FloorMesh, FGeometryScriptGroupLayer(), PolygroupID,
				CeilingMaterialID, bIsValidPolygroupID, false, nullptr
			);
		}

		UGeometryScriptLibrary_MeshBasicEditFunctions::AppendMesh(
			TargetMesh, FloorMesh,
			FTransform(
				FRotator::ZeroRotator,
				FVector(0, 0, CurrentHeight - LastFloorThickness),
				FVector(1, 1, LastFloorThickness)
			),
			true
		);
	}

	ReleaseScratchMesh(FloorMesh);

	return true;
}

bool ABuilding::AppendBuildingWithoutInside(UDynamicMesh* TargetMesh)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("AppendBuildingWithoutInside");

	UDynamicMesh* SimpleBuildingMesh = AcquireScratchMesh();

	UGeometryScriptLibrary_MeshPrimitiveFunctions::AppendSimpleExtrudePolygon(
		SimpleBuildingMesh,
		FGeometryScriptPrimitiveOptions(),
		FTransform(FVector(0, 0, 0)),
		BaseVertices2D,
		EffectiveExtraWallBottom + LevelsHeightsSum + ResolvedBCfg->ExtraWallTop
	);


	/* Set the Polygroup ID of roof in SimpleBuildingMesh */

	FGeometryScriptIndexList PolygroupIDs0;
	UGeometryScriptLibrary_MeshPolygroupFunctions::GetPolygroupIDsInMesh(
		SimpleBuildingMesh,
		FGeometryScriptGroupLayer(),
		PolygroupIDs0
	);

	TArray<int> PolygroupIDs = *PolygroupIDs0.List;

	int BottomID, TopID;
	if (!FindCapPolygroups(SimpleBuildingMesh, BottomID, TopID))
	{
		UE_LOG(LogBuildingsFromSplines, Error, TEXT("Internal error: something went wrong with the simple building materials"));
		ReleaseScratchMesh(SimpleBuildingMesh);
		return false;
	}

	const int ExteriorMaterialID = ResolvedBCfg->ResolveMaterial(ResolvedBCfg->ExteriorMaterialExpr);

	ProjectWallUVs(SimpleBuildingMesh, FVector2D(1, 0));

	TMap<int, FVector2D> SideDirections;
	for (int32 TriangleID : SimpleBuildingMesh->GetMeshRef().TriangleIndicesItr())
	{
		const FVector Normal = SimpleBuildingMesh->GetMeshRef().GetTriNormal(TriangleID);
		SideDirections.Add(SimpleBuildingMesh->GetMeshRef().GetTriangleGroup(TriangleID), FVector2D(-Normal.Y, Normal.X));
	}

	bool bIsValidPolygroupID;
	for (int SideID : PolygroupIDs)
	{
		if (SideID == BottomID || SideID == TopID) continue;

#if !UE_VERSION_OLDER_THAN(5, 5, 0)
		FGeometryScriptMeshSelection Side;
		UGeometryScriptLibrary_MeshSelectionFunctions::SelectMeshElementsByPolygroup(SimpleBuildingMesh, FGeometryScriptGroupLayer(), SideID, Side);
		ProjectWallUVs(SimpleBuildingMesh, SideDirections.FindRef(SideID), Side);
#endif

		UGeometryScriptLibrary_MeshMaterialFunctions::SetPolygroupMaterialID(
			SimpleBuildingMesh,
			FGeometryScriptGroupLayer(),
			SideID,
			ExteriorMaterialID,
			bIsValidPolygroupID,
			false,
			nullptr
		);
	}

	if (ResolvedBCfg->RoofKind == ERoofKind::None || ResolvedBCfg->RoofKind == ERoofKind::Flat)
	{
		UGeometryScriptLibrary_MeshMaterialFunctions::SetPolygroupMaterialID(
			SimpleBuildingMesh,
			FGeometryScriptGroupLayer(),
			TopID,
			ResolvedBCfg->ResolveMaterial(ResolvedBCfg->RoofMaterialExpr),
			bIsValidPolygroupID,
			false,
			nullptr
		);
	}

	UGeometryScriptLibrary_MeshBasicEditFunctions::AppendMesh(
		TargetMesh, SimpleBuildingMesh,
		FTransform(FVector(0, 0, MinHeightLocal)),
		true
	);
	ReleaseScratchMesh(SimpleBuildingMesh);
	
	return true;
}

TArray<FVector2D> ABuilding::MakePolygon(bool bInternalWall, double BeginDistance, double Length, double Thickness)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("MakePolygon");

	TArray<FVector2D> Result;

	FTransform FirstTransform = BaseClockwiseSplineComponent->GetTransformAtDistanceAlongSpline(BeginDistance, ESplineCoordinateSpace::Local);
	FTransform LastTransform = BaseClockwiseSplineComponent->GetTransformAtDistanceAlongSpline(BeginDistance + Length, ESplineCoordinateSpace::Local);

	FVector2D FirstLocation = To2D(FirstTransform.GetLocation());
	FVector2D LastLocation = To2D(LastTransform.GetLocation());

	double FirstTime = BaseClockwiseSplineComponent->GetTimeAtDistanceAlongSpline(BeginDistance);
	double LastTime = BaseClockwiseSplineComponent->GetTimeAtDistanceAlongSpline(BeginDistance + Length);

	/* Add to Result all the frames whose frame time is between FirstTime and LastTime */

	int NumFrames = BaseClockwiseFrames.Num();

	bool bStartOnSplinePoint = false;
	bool bEndOnSplinePoint = false;
	for (int i = 0; i < NumFrames; i++)
	{
		if ((To2D(BaseClockwiseFrames[i].GetLocation()) - FirstLocation).IsNearlyZero(MILLIMETER)) bStartOnSplinePoint = true;
		if ((To2D(BaseClockwiseFrames[i].GetLocation()) - LastLocation).IsNearlyZero(MILLIMETER)) bEndOnSplinePoint = true;
	}
	
	// We add a millimeter tolerance, otherwise we might skip a point and increment 'i' beyond the actual beginning
	double SplineLength = BaseClockwiseSplineComponent->GetSplineLength();
	int i = 0;
	while (i < NumFrames && BaseClockwiseFramesTimes[i] + MILLIMETER / SplineLength < FirstTime) i++;

	// from here, all frames with an index higher or equal than `i` have frame times larger or equal to `FirstTime`

	// we only add a frame if its location is different from the previous one
	auto Add = [this, &Result](FVector2D Location)
	{
		if (Result.IsEmpty() || !(Result.Last() - Location).IsNearlyZero(MILLIMETER))
			Result.Add(Location);
	};
	
	Add(FirstLocation);


	const int BeginIndex = i;

	bool bAddedPoints = false;

	while (i < NumFrames && BaseClockwiseFramesTimes[i] <= LastTime)
	{
		Add(To2D(BaseClockwiseFrames[i].GetLocation()));
		i++;
		bAddedPoints = true;
	}
	int LastIndex = i - 1;

	if (FMath::IsNearlyEqual(LastTime, 1, MILLIMETER / SplineLength))
	{
		if (SplineComponent->IsClosedLoop())
		{
			Add(To2D(BaseClockwiseFrames[0].GetLocation()));
			LastIndex = NumFrames;
		}
		else
		{
			Add(To2D(BaseClockwiseFrames[NumFrames - 1].GetLocation()));
			LastIndex = NumFrames - 1;
		}
	}
	else
	{
		Add(LastLocation);
	}

	// if the last point is not on the spline
	if (Result.Num() >= 2 && !bEndOnSplinePoint)
	{
		// add a shifted location corresponding to LastLocation, on the internal or external wall
		FVector2D PrevPoint = Result.Last(1);
		FVector2D WallDirection = (LastLocation - PrevPoint).GetSafeNormal();
		FVector2D InsideDirection = WallDirection.GetRotated(90);
		if (bInternalWall)
			Add(LastLocation + Thickness * InsideDirection);
		else
			Add(LastLocation - Thickness * InsideDirection);
	}

	if (bInternalWall && !InternalWallPolygons[Thickness].IsEmpty())
		for (i = LastIndex; i >= BeginIndex; i--)
			Add(InternalWallPolygons[Thickness][IndexToInternalIndex[Thickness][i % NumFrames]]);

	if (!bInternalWall)
		for (i = LastIndex; i >= BeginIndex; i--)
			Add(ExternalWallPolygons[Thickness][i % NumFrames]);
	
	// If the first point is not on the spline
	if (Result.Num() >= 2 && !bStartOnSplinePoint)
	{
		// add a shifted location corresponding to FirstLocation, on the internal or external wall
		FVector2D NextPoint = Result[1];
		FVector2D WallDirection = (NextPoint - FirstLocation).GetSafeNormal();
		FVector2D InsideDirection = WallDirection.GetRotated(90);

		if (bInternalWall)
			Add(FirstLocation + Thickness * InsideDirection);
		else
			Add(FirstLocation - Thickness * InsideDirection);
	}

	if (!bInternalWall) Algo::Reverse(Result);

	return Result;
}

void ABuilding::AddSplineMesh(UStaticMesh* StaticMesh, double BeginDistance, double Length, double Thickness, double Height, FVector Offset, ESplineMeshAxis::Type SplineMeshAxis)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("AddSplineMesh");

	if (!StaticMesh) return;

	USplineMeshComponent *SplineMeshComponent = NewObject<USplineMeshComponent>(RootComponent);
	SplineMeshComponents.Add(SplineMeshComponent);
	SplineMeshComponent->SetStaticMesh(StaticMesh);
	SplineMeshComponent->SetForwardAxis(SplineMeshAxis, false);
	SplineMeshComponent->AttachToComponent(RootComponent, FAttachmentTransformRules::KeepRelativeTransform);
	SplineMeshComponent->CreationMethod = EComponentCreationMethod::UserConstructionScript;
	SplineMeshComponent->RegisterComponent();
	AddInstanceComponent(SplineMeshComponent);

	FVector StartPos = BaseClockwiseSplineComponent->GetLocationAtDistanceAlongSpline(BeginDistance, ESplineCoordinateSpace::Local);
	FVector StartTangent = BaseClockwiseSplineComponent->GetTangentAtDistanceAlongSpline(BeginDistance, ESplineCoordinateSpace::Local);
	FVector EndPos = BaseClockwiseSplineComponent->GetLocationAtDistanceAlongSpline(BeginDistance + Length, ESplineCoordinateSpace::Local);
	FVector EndTangent = BaseClockwiseSplineComponent->GetTangentAtDistanceAlongSpline(BeginDistance + Length, ESplineCoordinateSpace::Local);

	StartTangent = StartTangent.GetSafeNormal() * Length;
	EndTangent = EndTangent.GetSafeNormal() * Length;

	FBox BoundingBox = StaticMesh->GetBoundingBox();
	int YIndex, ZIndex;
	if (SplineMeshAxis == ESplineMeshAxis::X)
	{
		YIndex = 1;
		ZIndex = 2;
	}
	else if (SplineMeshAxis == ESplineMeshAxis::Y)
	{
		YIndex = 2;
		ZIndex = 0;
	}
	else
	{
		YIndex = 0;
		ZIndex = 1;
	}
	double NewScaleY = Thickness > 0 ? Thickness / BoundingBox.GetExtent()[YIndex] / 2 : 1;
	double NewScaleZ = Height > 0 ? Height / BoundingBox.GetExtent()[ZIndex] / 2 : 1;
	SplineMeshComponent->SetStartAndEnd(StartPos, StartTangent, EndPos, EndTangent, false);
	SplineMeshComponent->SetStartScale( { NewScaleY, NewScaleZ }, false);
	SplineMeshComponent->SetEndScale( { NewScaleY, NewScaleZ }, false);
	SplineMeshComponent->SetRelativeLocation(Offset - FVector(0, 0, MinHeightLocal));

	SplineMeshComponent->MarkRenderStateDirty();
}

bool ABuilding::AppendWallsWithHoles(UDynamicMesh* TargetMesh, bool bInternalWall, double ZOffset, int FloorIndex, ULevelDescription *LevelDescription)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("AppendWallsWithHolesPerLevel");

	if (!IsValid(LevelDescription))
	{
		LCReporter::ShowError(
			LOCTEXT("InvalidLevelDescription", "Internal Error: LevelDescription is null.")
		);
		return false;
	}

	double OffsetIfInternal = 0;
	if (bInternalWall && ResolvedBCfg->bBuildFloorTiles)
	{
		OffsetIfInternal = LevelDescription->FloorThickness;
	}
	const double TopOffsetIfInternal = (bInternalWall && FloorIndex == ExpandedLevelDescriptionsKeys.Num() - 1 && HasPitchedCeiling(ResolvedBCfg) && LevelDescription->FloorThickness > 0.0)
		? LevelDescription->FloorThickness
		: 0.0;

	// original number of spline points (without subdivisions)
	const int NumSplinePoints = SplineComponent->GetNumberOfSplinePoints();
	int NumIterations = 1; // when !ResetsOnCorners()
	if (LevelDescription->ResetsOnCorners())
	{
		if (SplineComponent->IsClosedLoop()) NumIterations = NumSplinePoints;
		else NumIterations = NumSplinePoints - 1;
	}

	TRACE_CPUPROFILER_EVENT_SCOPE_STR("AppendWallsWithHolesPerLevel/SegmentLoop");

	for (int i = 0; i < NumIterations; i++)
	{
		double CurrentDistance = BaseClockwiseSplineComponent->GetDistanceAlongSplineAtSplinePoint(SplineIndexToBaseSplineIndex[i]);
		for (auto WallSegment : WallSegmentsAtFloorAndSplinePoint[FloorIndex][i])
		{
			if (!WallSegment) continue;

			double FinalSegmentLength = WallSegment->bAutoExpand ? FillersSizeAtFloorAndSplinePoint[FloorIndex][i] : WallSegment->SegmentLength;
			if (FinalSegmentLength <= MILLIMETER) continue;

			double Thickness = bInternalWall ? ResolvedBCfg->InternalWallThickness : ResolvedBCfg->ExternalWallThickness;
			if (WallSegment->bOverrideWallThickness)
			{
				Thickness = bInternalWall ? WallSegment->InternalWallThickness : WallSegment->ExternalWallThickness;
			}
			if (Thickness <= 0)
			{
				CurrentDistance += FinalSegmentLength;
				continue;
			}

			switch (WallSegment->WallSegmentKind)
			{
			case EWallSegmentKind::Wall:
			{
				const double WallHeight = LevelDescription->LevelHeight - OffsetIfInternal - TopOffsetIfInternal;
				if (WallHeight > 0)
				{
					AppendAlongSpline(
						TargetMesh, bInternalWall, CurrentDistance, FinalSegmentLength,
						WallHeight, ZOffset + OffsetIfInternal, Thickness,
						ResolvedBCfg->ResolveMaterial(bInternalWall ? WallSegment->InteriorWallMaterialExpr : WallSegment->ExteriorWallMaterialExpr)
					);
				}
				CurrentDistance += FinalSegmentLength;
				break;
			}
			case EWallSegmentKind::Hole:
			{
				// below the hole
				double BelowHoleHeight = FMath::Max(0, WallSegment->HoleDistanceToFloor - OffsetIfInternal);
				if (BelowHoleHeight > 0)
				{
					AppendAlongSpline(
						TargetMesh, bInternalWall, CurrentDistance, FinalSegmentLength,
						BelowHoleHeight, ZOffset + OffsetIfInternal, Thickness,
						ResolvedBCfg->ResolveMaterial(bInternalWall ? WallSegment->UnderHoleInteriorMaterialExpr : WallSegment->UnderHoleExteriorMaterialExpr)
					);
				}

				// above the hole
				const double RemainingHeight = LevelDescription->LevelHeight - OffsetIfInternal - TopOffsetIfInternal - BelowHoleHeight - WallSegment->HoleHeight;
				if (RemainingHeight > 0)
				{
					AppendAlongSpline(
						TargetMesh, bInternalWall, CurrentDistance, FinalSegmentLength,
						RemainingHeight, ZOffset + OffsetIfInternal + BelowHoleHeight + WallSegment->HoleHeight, Thickness,
						ResolvedBCfg->ResolveMaterial(bInternalWall ? WallSegment->OverHoleInteriorMaterialExpr : WallSegment->OverHoleExteriorMaterialExpr)
					);
				}

				CurrentDistance += FinalSegmentLength;
				break;
			}
			}
		}
	}

	return true;
}

bool ABuilding::AppendWallsWithHoles(UDynamicMesh* TargetMesh)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("AppendWallsWithHoles3");

	// ExtraWallBottom (inside wall)

	if (ResolvedBCfg->InternalWallThickness > 0 && EffectiveExtraWallBottom > 0)
	{
		AppendAlongSpline(
			TargetMesh, true, 0, BaseClockwiseSplineComponent->GetSplineLength(),
			EffectiveExtraWallBottom, MinHeightLocal,
			ResolvedBCfg->InternalWallThickness,
			ResolvedBCfg->ResolveMaterial(ResolvedBCfg->InteriorMaterialExpr)
		);
	}

	// ExtraWallBottom (outside wall)

	if (ResolvedBCfg->ExternalWallThickness > 0 && EffectiveExtraWallBottom > 0)
	{
		AppendAlongSpline(
			TargetMesh, false, 0, BaseClockwiseSplineComponent->GetSplineLength(),
			EffectiveExtraWallBottom, MinHeightLocal,
			ResolvedBCfg->ExternalWallThickness,
			ResolvedBCfg->ResolveMaterial(ResolvedBCfg->ExteriorMaterialExpr)
		);
	}

	// ExtraWallTop (inside wall)

	if (ResolvedBCfg->InternalWallThickness > 0 && ResolvedBCfg->ExtraWallTop > 0)
	{
		AppendAlongSpline(
			TargetMesh, true, 0, BaseClockwiseSplineComponent->GetSplineLength(),
			ResolvedBCfg->ExtraWallTop,
			MinHeightLocal + EffectiveExtraWallBottom + LevelsHeightsSum,
			ResolvedBCfg->InternalWallThickness,
			ResolvedBCfg->ResolveMaterial(ResolvedBCfg->InteriorMaterialExpr)
		);
	}

	// ExtraWallTop (outside wall)
	
	if (ResolvedBCfg->ExternalWallThickness > 0 && ResolvedBCfg->ExtraWallTop > 0)
	{
		AppendAlongSpline(
			TargetMesh, false, 0, BaseClockwiseSplineComponent->GetSplineLength(),
			ResolvedBCfg->ExtraWallTop,
			MinHeightLocal + EffectiveExtraWallBottom + LevelsHeightsSum,
			ResolvedBCfg->ExternalWallThickness,
			ResolvedBCfg->ResolveMaterial(ResolvedBCfg->ExteriorMaterialExpr)
		);
	}

	TMap<ULevelDescription*, UDynamicMesh*> LevelMeshes;

	auto AddMesh = [this, TargetMesh, &LevelMeshes](int FloorIndex, ULevelDescription *LevelDescription, double CurrentHeight) -> bool
	{
		const bool bTopPitchedTrim = FloorIndex == ExpandedLevelDescriptionsKeys.Num() - 1 && HasPitchedCeiling(ResolvedBCfg) && LevelDescription->FloorThickness > 0.0;
		const bool bCanCache = ResolvedBCfg->bCacheLevelsWithinBuilding && !bTopPitchedTrim;
		UDynamicMesh* SourceMesh = bCanCache ? LevelMeshes.FindRef(LevelDescription) : nullptr;
		UDynamicMesh* TempMesh = nullptr;
		if (!SourceMesh)
		{
			SourceMesh = AcquireScratchMesh();
			if (bCanCache) LevelMeshes.Add(LevelDescription, SourceMesh);
			else TempMesh = SourceMesh;

			if (!AppendWallsWithHoles(SourceMesh, true, 0, FloorIndex, LevelDescription) ||
				!AppendWallsWithHoles(SourceMesh, false, 0, FloorIndex, LevelDescription))
			{
				if (TempMesh) ReleaseScratchMesh(TempMesh);
				return false;
			}
		}

		TRACE_CPUPROFILER_EVENT_SCOPE_STR("AppendWallsWithHoles3/AppendMesh");
		UGeometryScriptLibrary_MeshBasicEditFunctions::AppendMesh(
			TargetMesh, SourceMesh,
			FTransform(FVector(0, 0, CurrentHeight)),
			true
		);
		if (TempMesh) ReleaseScratchMesh(TempMesh);

		return true;
	};
	
	double CurrentHeigth = MinHeightLocal + EffectiveExtraWallBottom;
	int NumFloors = ExpandedLevelDescriptionsKeys.Num();
	for (int FloorIndex = 0; FloorIndex < NumFloors; FloorIndex++)
	{
		auto &LevelDescriptionKey = ExpandedLevelDescriptionsKeys[FloorIndex];

		if (!ResolvedBCfg->RequireLevel(LevelDescriptionKey)) return false;

		if (!AddMesh(FloorIndex, ResolvedBCfg->GetLevel(LevelDescriptionKey), CurrentHeigth)) return false;
		CurrentHeigth += ResolvedBCfg->GetLevel(LevelDescriptionKey)->LevelHeight;
	}

	for (auto& [_, LevelMesh] : LevelMeshes)
		ReleaseScratchMesh(LevelMesh);

	return true;
}

void ABuilding::AppendRoof(UDynamicMesh* TargetMesh)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("AppendRoof");

	// One roll per building: a random lookup expression must not pick a different material per face
	const int RoofMaterialID = ResolvedBCfg->ResolveMaterial(ResolvedBCfg->RoofMaterialExpr);
	const int UnderRoofMaterialID = ResolvedBCfg->ResolveMaterial(ResolvedBCfg->UnderRoofMaterialExpr);
	const int GableMaterialID = ResolvedBCfg->ResolveMaterial(ResolvedBCfg->GableMaterialExpr);

	/* Allocate RoofMesh */

	UDynamicMesh* RoofMesh = AcquireScratchMesh();
	
	/* Top of the roof */
	
	int NumFrames = BaseClockwiseFrames.Num();
	if (NumFrames == 0) return;
	
	const double WallTopHeight = MinHeightLocal + EffectiveExtraWallBottom + LevelsHeightsSum + ResolvedBCfg->ExtraWallTop;
	const double RoofTopHeight = WallTopHeight + ResolvedBCfg->RoofHeight;


	if (ResolvedBCfg->RoofKind == ERoofKind::Gable || ResolvedBCfg->RoofKind == ERoofKind::Hip)
	{
		if (ResolvedBCfg->GetBuildingGeometry() == EBuildingGeometry::BuildingWithoutInside)
		{
			LastFloorExternalWallThickness = 0;
		}
		else if (ResolvedBCfg->ExtraWallTop > 0)
		{
			LastFloorExternalWallThickness = ResolvedBCfg->ExternalWallThickness;
		}
		double TanAngle = FMath::Tan(FMath::DegreesToRadians(ResolvedBCfg->RoofAngle));

		TArray<FVector2D> OuterRoofVertices;
		for (int i = 0; i < BaseVertices2D.Num(); i++)
		{
			OuterRoofVertices.Add(GetShiftedPoint(BaseVertices2D, i, -ResolvedBCfg->OuterRoofDistance, true));
		}

		TArray<FVector2D> OriginalRoofVertices = OuterRoofVertices;
		RemoveSelfIntersections(OuterRoofVertices);

		FStraightSkeleton StraightSkeleton;

		const TArray<FVector2D>* GableWallVertices =
			LastFloorExternalWallThickness > 0 ? ExternalWallPolygons.Find(LastFloorExternalWallThickness) : nullptr;
		const TArray<FVector2D>& GableBoundaryVertices =
			(GableWallVertices && GableWallVertices->Num() == BaseVertices2D.Num()) ? *GableWallVertices : BaseVertices2D;

		auto GetGableBase = [&](const FSkeletonEdgeResult& EdgeResult, FVector2D& OutOuterOrigin, double& OutLength) -> bool
		{
			const int N = BaseVertices2D.Num();
			const FVector MidPoint = FVector((EdgeResult.Begin + EdgeResult.End) / 2, 0.0);
			int K = 0;
			double BestDistSq = TNumericLimits<double>::Max();
			for (int i = 0; i < N; i++)
			{
				const double DistSq = FMath::PointDistToSegmentSquared(MidPoint, FVector(OriginalRoofVertices[i], 0.0), FVector(OriginalRoofVertices[(i + 1) % N], 0.0));
				if (DistSq < BestDistSq)
				{
					BestDistSq = DistSq;
					K = i;
				}
			}

			const FVector2D& WallA = GableBoundaryVertices[K];
			const FVector2D& WallB = GableBoundaryVertices[(K + 1) % N];
			const FVector2D WallDir = (WallB - WallA).GetSafeNormal();

			auto ToWall = [&](const FVector2D& RoofPoint) -> FVector2D
			{
				if (RoofPoint.Equals(OriginalRoofVertices[K], 0.1)) return WallA;
				if (RoofPoint.Equals(OriginalRoofVertices[(K + 1) % N], 0.1)) return WallB;
				return WallA + WallDir * FVector2D::DotProduct(RoofPoint - WallA, WallDir);
			};

			OutOuterOrigin = ToWall(EdgeResult.Begin);
			OutLength = FVector2D::Distance(OutOuterOrigin, ToWall(EdgeResult.End));
			return OutLength > 1;
		};

		if (UStraightSkeletonFunctionLibrary::ComputeStraightSkeleton(OuterRoofVertices, StraightSkeleton))
		{
			TMap<FVector2D, FVector2D> GableTransform;
			TSet<int32> GableEdgeIndices;
			if (ResolvedBCfg->RoofKind == ERoofKind::Gable)
			{
				TMap<FVector2D, int32> TriangleApexCounts;
				for (const FSkeletonEdgeResult& EdgeResult : StraightSkeleton.Edges)
				{
					if (EdgeResult.Polygon.Num() != 3) continue;
					for (const FVector2D& P : EdgeResult.Polygon)
					{
						if (P != EdgeResult.Begin && P != EdgeResult.End)
						{
							TriangleApexCounts.FindOrAdd(P)++;
						}
					}
				}

				for (int32 EdgeIndex = 0; EdgeIndex < StraightSkeleton.Edges.Num(); EdgeIndex++)
				{
					const FSkeletonEdgeResult& EdgeResult = StraightSkeleton.Edges[EdgeIndex];
					if (EdgeResult.Polygon.Num() != 3) continue;

					FVector2D EdgeDir = EdgeResult.End - EdgeResult.Begin;
					if (!EdgeDir.Normalize()) continue;

					FVector2D Apex = FVector2D::ZeroVector;
					bool bFoundApex = false;
					for (const FVector2D& P : EdgeResult.Polygon)
					{
						if (P != EdgeResult.Begin && P != EdgeResult.End)
						{
							Apex = P;
							bFoundApex = true;
							break;
						}
					}
					if (!bFoundApex || TriangleApexCounts.FindRef(Apex) != 1) continue;

					FVector2D PrevDir = FVector2D::ZeroVector;
					FVector2D NextDir = FVector2D::ZeroVector;
					bool bHasPrev = false;
					bool bHasNext = false;
					for (int32 OtherIndex = 0; OtherIndex < StraightSkeleton.Edges.Num(); OtherIndex++)
					{
						if (OtherIndex == EdgeIndex) continue;
						const FSkeletonEdgeResult& Other = StraightSkeleton.Edges[OtherIndex];
						if (!bHasPrev && Other.End.Equals(EdgeResult.Begin, 0.1))
						{
							PrevDir = (Other.End - Other.Begin).GetSafeNormal();
							bHasPrev = !PrevDir.IsNearlyZero();
						}
						if (!bHasNext && Other.Begin.Equals(EdgeResult.End, 0.1))
						{
							NextDir = (Other.End - Other.Begin).GetSafeNormal();
							bHasNext = !NextDir.IsNearlyZero();
						}
					}
					if (!bHasPrev || !bHasNext) continue;
					if (FMath::Abs(FVector2D::DotProduct(EdgeDir, PrevDir)) >= 0.25 || FMath::Abs(FVector2D::DotProduct(EdgeDir, NextDir)) >= 0.25) continue;

					GableEdgeIndices.Add(EdgeIndex);
					GableTransform.Add(Apex, (EdgeResult.Begin + EdgeResult.End) * 0.5);
				}
			}

			// max coordinate to use for the size of the Box Projection for UVs
			double MaxCoordinate = 0;
			for (const FSkeletonEdgeResult &EdgeResult: StraightSkeleton.Edges)
			{
				for (auto &P: EdgeResult.Polygon)
				{
					MaxCoordinate = FMath::Max(MaxCoordinate, FMath::Abs(P.X));
					MaxCoordinate = FMath::Max(MaxCoordinate, FMath::Abs(P.Y));
				}
			}

			for (int EdgeIndex = 0; EdgeIndex < StraightSkeleton.Edges.Num(); EdgeIndex++)
			{
				UDynamicMesh* RoofFace = AcquireScratchMesh();
				const FSkeletonEdgeResult &EdgeResult = StraightSkeleton.Edges[EdgeIndex];

				FVector2D EdgeDir = (EdgeResult.End - EdgeResult.Begin).GetSafeNormal();
				float EdgeAngle = FMath::Atan2(EdgeDir.Y, EdgeDir.X);
				FRotator EdgeAngleYaw = FRotator(0, FMath::RadiansToDegrees(EdgeAngle), 0);
				FTransform BoxTransform = FTransform(EdgeAngleYaw, FVector(), FVector(3*MaxCoordinate, 3*MaxCoordinate, 3*MaxCoordinate));

				FVector2D GableOuterOrigin;
				double OriginalEdgeLength = 0;
				if (GableEdgeIndices.Contains(EdgeIndex) && GetGableBase(EdgeResult, GableOuterOrigin, OriginalEdgeLength))
				{
					double TopVertexHeight = 0;
					for (auto &P: EdgeResult.Polygon)
						if (P != EdgeResult.Begin && P != EdgeResult.End) TopVertexHeight = (StraightSkeleton.Distances.FindRef(P) - (ResolvedBCfg->OuterRoofDistance - LastFloorExternalWallThickness)) * TanAngle;

					if (TopVertexHeight > 0)
					{
						const double GableThickness = LastFloorExternalWallThickness > 0 ? LastFloorExternalWallThickness : ResolvedBCfg->RoofThickness;
						const FVector2D InsideDir = EdgeDir.GetRotated(90.0);
						const FVector2D GableOrigin = GableOuterOrigin + InsideDir * GableThickness;
						const FVector2D RidgeMidPoint = (EdgeResult.Begin + EdgeResult.End) / 2;
						const double PeakX = FMath::Clamp(FVector2D::DotProduct(RidgeMidPoint - GableOuterOrigin, EdgeDir), 0.0, OriginalEdgeLength);

						FVector GablePosition =
							To3D(GableOrigin) +
							FVector(0, 0, WallTopHeight);

						UGeometryScriptLibrary_MeshPrimitiveFunctions::AppendSimpleExtrudePolygon(
							RoofFace,
							FGeometryScriptPrimitiveOptions(),
							FTransform(EdgeAngleYaw + FRotator(0, 0, -90), GablePosition),
							{ FVector2D(0, 0), FVector2D(OriginalEdgeLength, 0), FVector2D(PeakX, TopVertexHeight) },
							GableThickness
						);
						UGeometryScriptLibrary_MeshMaterialFunctions::RemapMaterialIDs(RoofFace, 0, GableMaterialID);
						ProjectWallUVs(RoofFace, EdgeDir);
						UGeometryScriptLibrary_MeshBasicEditFunctions::AppendMesh(TargetMesh, RoofFace, FTransform(), true);
					}
					ReleaseScratchMesh(RoofFace);
				}
				// build roof faces
				else if (EdgeResult.Polygon.Num() >= 3)
				{
					UGeometryScriptLibrary_MeshPrimitiveFunctions::AppendSimpleExtrudePolygon(
						RoofFace,
						FGeometryScriptPrimitiveOptions(),
						// move the roof down a bit so that it touches the top of the wall
						FTransform(FVector(0, 0, WallTopHeight - (ResolvedBCfg->OuterRoofDistance - LastFloorExternalWallThickness) * TanAngle)),
						// FTransform(FVector(0, 0, WallTopHeight)),
						EdgeResult.Polygon,
						ResolvedBCfg->RoofThickness
					);
					UGeometryScriptLibrary_MeshMaterialFunctions::RemapMaterialIDs(RoofFace, 0, RoofMaterialID);
					if (!SetBottomCapMaterialID(RoofFace, UnderRoofMaterialID)) return;

					for (int32 VID : RoofFace->GetMeshRef().VertexIndicesItr())
					{
						FVector V = RoofFace->GetMeshRef().GetVertex(VID);
						FVector2D V2 = FVector2D(V.X, V.Y);
						V.Z += StraightSkeleton.Distances.FindRef(V2) * TanAngle;
						
						if (!GableEdgeIndices.Contains(EdgeIndex) && GableTransform.Contains(V2))
						{
							FVector2D MidPoint = GableTransform[V2];
							V.X = MidPoint.X;
							V.Y = MidPoint.Y;
						}
						RoofFace->GetMeshRef().SetVertex(VID, V);
					}
					UGeometryScriptLibrary_MeshUVFunctions::SetMeshUVsFromBoxProjection(RoofFace, 0, BoxTransform, FGeometryScriptMeshSelection());
					UGeometryScriptLibrary_MeshUVFunctions::ScaleMeshUVs(RoofFace, 0, FVector2D(MaxCoordinate / 100, MaxCoordinate / 100), FVector2D(), FGeometryScriptMeshSelection());

					UGeometryScriptLibrary_MeshBasicEditFunctions::AppendMesh(RoofMesh, RoofFace, FTransform(), true);
					ReleaseScratchMesh(RoofFace);
				}
			}
			UGeometryScriptLibrary_MeshBasicEditFunctions::AppendMesh(TargetMesh, RoofMesh, FTransform(), true);
			ReleaseScratchMesh(RoofMesh);

			return;
		}

		UE_LOG(LogBuildingsFromSplines, Warning, TEXT("Failed to compute straight skeleton, falling back to point roof"));
	}

	// we continue here if we failed for gable or hip roof, or if we're using inner spline or point options
	TArray<FVector2D> RoofPolygon;
	TArray<int> IndexToRoofIndex;

	if (ResolvedBCfg->RoofKind == ERoofKind::InnerSpline)
	{
		DeflatePolygon(BaseVertices2D, RoofPolygon, IndexToRoofIndex, ResolvedBCfg->InnerRoofDistance);
	}
	else
	{
		IndexToRoofIndex.Empty();
		IndexToRoofIndex.SetNum(NumFrames);
	}
	
	if (RoofPolygon.Num() < 3 || ResolvedBCfg->RoofKind == ERoofKind::Point)
	{
		double MiddleX = 0;
		double MiddleY = 0;
		int n = BaseVertices2D.Num();
		for (int i = 0; i < n; i++)
		{
			MiddleX += BaseVertices2D[i].X / n;
			MiddleY += BaseVertices2D[i].Y / n;
		}

		RoofPolygon = TArray<FVector2D>({ { MiddleX, MiddleY } });
		for (int i = 0; i < NumFrames; i++)
		{
			IndexToRoofIndex[i] = 0;
		}
	}
	else
	{
		UGeometryScriptLibrary_MeshPrimitiveFunctions::AppendSimpleExtrudePolygon(
			RoofMesh,
			FGeometryScriptPrimitiveOptions(),
			FTransform(FVector(0, 0, RoofTopHeight)),
			RoofPolygon,
			ResolvedBCfg->RoofThickness
		);

		UGeometryScriptLibrary_MeshMaterialFunctions::RemapMaterialIDs(RoofMesh, 0, RoofMaterialID);
		if (!SetBottomCapMaterialID(RoofMesh, UnderRoofMaterialID)) return;
	}


	/* Connection from the walls to the roof, outside */
	
	FTransform BuildingTransform = this->GetTransform();

	
	double ExternalWallThickness = ResolvedBCfg->ExternalWallThickness;
	double InternalWallThickness = ResolvedBCfg->InternalWallThickness;

	TArray<FTransform> SweepPath;
	for (int i = 0; i < NumFrames; i++)
	{
		FVector2D WallPoint = ExternalWallPolygons[ExternalWallThickness][i];
		FVector2D RoofPoint = RoofPolygon[IndexToRoofIndex[i]];

		FVector Source(WallPoint[0], WallPoint[1], WallTopHeight);
		FVector Target(RoofPoint[0], RoofPoint[1], RoofTopHeight + ResolvedBCfg->RoofThickness);

		const FVector UnitDirection = (Target - Source).GetSafeNormal();
		Source -= UnitDirection * ResolvedBCfg->OuterRoofDistance;
		
		const FVector UnitDirectionXY = FVector(UnitDirection.X, UnitDirection.Y, 0);
		const FVector UnitDirectionYZ = FVector(0, UnitDirection.Y, UnitDirection.Z);

		FTransform NewTransform;
		NewTransform.SetLocation(Source);
		
		FQuat QuatYaw = FQuat::FindBetweenVectors(FVector(0, 1, 0), UnitDirectionXY);
		FQuat QuatRoll = FQuat::FindBetweenVectors(FVector(0, 0, 1), UnitDirection);
		NewTransform.SetRotation(QuatRoll * QuatYaw);
		NewTransform.SetScale3D(FVector(1, 1, FVector::Distance(Source, Target)));

		SweepPath.Add(NewTransform);
	}

	FGeometryScriptPrimitiveOptions Options;
	Options.bFlipOrientation = true;
	UGeometryScriptLibrary_MeshPrimitiveFunctions::AppendSweepPolyline(
		RoofMesh, Options,
		FTransform(), { {0, 0}, {0, 0.01}, {0, 0.02}, {0, 0.05}, {0, 0.1}, {0, 0.2}, {0, 0.4}, {0, 0.6}, {0, 0.8},  {0, 0.9},  {0, 0.95},  {0, 0.98},  {0, 0.99}, {0, 1} },
		SweepPath, {}, {}, true
	);

	UGeometryScriptLibrary_MeshMaterialFunctions::RemapMaterialIDs(RoofMesh, 0, RoofMaterialID);

	/* Connection from the walls to the roof, inside */

	if (
		ResolvedBCfg->GetBuildingGeometry() == EBuildingGeometry::BuildingWithFloorsAndEmptyInside &&
		!InternalWallPolygons[InternalWallThickness].IsEmpty()
	)
	{
		SweepPath.Empty();
		for (int i = 0; i < NumFrames; i++)
		{
			FVector2D WallPoint = InternalWallPolygons[InternalWallThickness][IndexToInternalIndex[InternalWallThickness][i]];
			FVector2D RoofPoint = RoofPolygon[IndexToRoofIndex[i]];

			FVector Source(WallPoint[0], WallPoint[1], WallTopHeight);
			const FVector Target(RoofPoint[0], RoofPoint[1], RoofTopHeight);

			const FVector UnitDirection = (Target - Source).GetSafeNormal();
			Source -= UnitDirection * ResolvedBCfg->OuterRoofDistance;

			FTransform NewTransform;
			NewTransform.SetLocation(Source);
			NewTransform.SetRotation(FQuat::FindBetweenVectors(FVector(0, 0, 1), UnitDirection));
			NewTransform.SetScale3D(FVector(1, 1, FVector::Distance(Source, Target)));

			SweepPath.Add(NewTransform);
		}

		Options.bFlipOrientation = false;
		UGeometryScriptLibrary_MeshPrimitiveFunctions::AppendSweepPolyline(
			RoofMesh, Options,
			FTransform(), { {0, 0}, {0, 0.01}, {0, 0.02}, {0, 0.05}, {0, 0.1}, {0, 0.2}, {0, 0.4}, {0, 0.6}, {0, 0.8},  {0, 0.9},  {0, 0.95},  {0, 0.98},  {0, 0.99}, {0, 1} },
			SweepPath, {}, {}, true
		);
		UGeometryScriptLibrary_MeshMaterialFunctions::RemapMaterialIDs(RoofMesh, 0, ResolvedBCfg->ResolveMaterial(ResolvedBCfg->InteriorMaterialExpr));
	}
	

	/* Add the RoofMesh to our TargetMesh */

	UGeometryScriptLibrary_MeshBasicEditFunctions::AppendMesh(TargetMesh, RoofMesh, FTransform(), true);

	ReleaseScratchMesh(RoofMesh);
}

void ABuilding::ComputeMinMaxHeight()
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("ComputeMinMaxHeight");
	int NumPoints = SplineComponent->GetNumberOfSplinePoints();
	MinHeightLocal = MAX_dbl;
	MinHeightWorld = MAX_dbl;
	MaxHeightLocal = -MAX_dbl;

	for (int i = 0; i < NumPoints; i++)
	{
		double HeightLocal = SplineComponent->GetLocationAtSplinePoint(i, ESplineCoordinateSpace::Local)[2];
		double HeightWorld = SplineComponent->GetLocationAtSplinePoint(i, ESplineCoordinateSpace::World)[2];
		if (HeightLocal < MinHeightLocal) MinHeightLocal = HeightLocal;
		if (HeightWorld < MinHeightWorld) MinHeightWorld = HeightWorld;
		if (HeightLocal > MaxHeightLocal) MaxHeightLocal = HeightLocal;
	}
}

void ABuilding::SetReceivesDecals()
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("SetReceivesDecals");
	
	if (IsValid(StaticMeshComponent)) StaticMeshComponent->bReceivesDecals = ResolvedBCfg->bBuildingReceiveDecals; 
	if (IsValid(DynamicMeshComponent)) DynamicMeshComponent->bReceivesDecals = ResolvedBCfg->bBuildingReceiveDecals;

	for (auto& SplineMeshComponent : SplineMeshComponents)
	{
		if (SplineMeshComponent.IsValid()) SplineMeshComponent->bReceivesDecals = ResolvedBCfg->bBuildingReceiveDecals;
	}

	for (auto& InstancedStaticMeshComponent : InstancedStaticMeshComponents)
	{
		if (InstancedStaticMeshComponent.IsValid()) InstancedStaticMeshComponent->bReceivesDecals = ResolvedBCfg->bBuildingReceiveDecals;
	}
}

bool ABuilding::AddFillerSegment(ULevelDescription* LevelDescription, const FString& LevelDescriptionKey, double GapLength, TArray<UWallSegment*>& Out)
{
	if (GapLength <= MILLIMETER) return true;
	if (!LevelDescription->RequireSegment(LevelDescription->FillerKey, LevelDescriptionKey)) return false;

	UWallSegment* FillerTemplate = LevelDescription->GetSegment(LevelDescription->FillerKey);
	UWallSegment* Gap = nullptr;

	if (!Concurrency::RunOnGameThreadAndWait([this, FillerTemplate, GapLength, &Gap]() -> bool {
		Gap = DuplicateObject<UWallSegment>(FillerTemplate, this);
		if (!IsValid(Gap)) return false;

		Gap->bAutoExpand = false;
		Gap->SegmentLength = GapLength;
		GeneratedSegments.Add(Gap);
		return true;
	}))
	{
		LCReporter::ShowError(
			LOCTEXT("DuplicateSegmentError", "Internal Error: Could not create filler wall segment")
		);
		return false;
	}

	Out.Add(Gap);
	return true;
}

bool ABuilding::BuildOpeningSegments(ULevelDescription* LevelDescription, const FString& LevelDescriptionKey, double Length, TArray<UWallSegment*>& Out)
{
	TArray<FWallOpening> Sorted = LevelDescription->Openings;
	Sorted.Sort([](const FWallOpening& A, const FWallOpening& B) { return A.Position < B.Position; });

	double Cursor = 0;
	for (const FWallOpening& Opening : Sorted)
	{
		if (!LevelDescription->RequireSegment(Opening.SegmentKey, LevelDescriptionKey)) return false;
		UWallSegment* Segment = LevelDescription->GetSegment(Opening.SegmentKey);

		if (Opening.Position < Cursor - MILLIMETER)
		{
			UE_LOG(LogBuildingsFromSplines, Warning, TEXT("Opening '%s' at %f overlaps the previous opening and is skipped"), *Opening.SegmentKey, Opening.Position);
			continue;
		}

		if (Opening.Position + Segment->SegmentLength > Length + MILLIMETER)
		{
			LCReporter::ShowError(FText::Format(
				LOCTEXT("OpeningOutOfRange", "Opening '{0}' at {1} exceeds the wall length."),
				FText::FromString(Opening.SegmentKey), FText::AsNumber(Opening.Position)
			));
			return false;
		}

		if (!AddFillerSegment(LevelDescription, LevelDescriptionKey, Opening.Position - Cursor, Out)) return false;
		Out.Add(Segment);
		Cursor = Opening.Position + Segment->SegmentLength;
	}

	return AddFillerSegment(LevelDescription, LevelDescriptionKey, Length - Cursor, Out);
}

bool ABuilding::InitializeWallSegments()
{
	// original number of spline points (without subdivisions)
	const int NumSplinePoints = SplineComponent->GetNumberOfSplinePoints();
	if (NumSplinePoints == 0)
	{
		LCReporter::ShowError(LOCTEXT("EmptySpline", "Attempting to create a building with an empty spline"));
		return false;
	}

	int NumFloors = ExpandedLevelDescriptionsKeys.Num();
	int NumShortWalls = 0; // walls shorter than their non-filler segments, reported once at the end
	double ShortestWall = DBL_MAX;
	const uint32 WallsSeed = FMath::Rand();
	WallSegmentsAtFloorAndSplinePoint.SetNum(NumFloors);
	WallSegmentKeysAtFloorAndSplinePoint.SetNum(NumFloors);
	FillersSizeAtFloorAndSplinePoint.SetNum(NumFloors);

	for (int FloorIndex = 0; FloorIndex < NumFloors; FloorIndex++)
	{
		FString LevelDescriptionKey = ExpandedLevelDescriptionsKeys[FloorIndex];
		if (!ResolvedBCfg->RequireLevel(LevelDescriptionKey)) return false;

		ULevelDescription *LevelDescription = ResolvedBCfg->GetLevel(LevelDescriptionKey);

		if (LevelDescription->LevelHeight < 0)
		{
			LCReporter::ShowError(LOCTEXT("NegativeWallHeight", "Attempting to create a building with negative Wall height"));
			return false;
		}

		TArray<TArray<UWallSegment*>> ThisFloorWallSegmentsAtSplinePoint;
		ThisFloorWallSegmentsAtSplinePoint.SetNum(NumSplinePoints);
		WallSegmentsAtFloorAndSplinePoint[FloorIndex] = ThisFloorWallSegmentsAtSplinePoint;
		TArray<TArray<FString>> ThisFloorWallSegmentKeysAtSplinePoint;
		ThisFloorWallSegmentKeysAtSplinePoint.SetNum(NumSplinePoints);
		WallSegmentKeysAtFloorAndSplinePoint[FloorIndex] = ThisFloorWallSegmentKeysAtSplinePoint;

		TArray<double> ThisFloorFillersSizeAtSplinePoint;
		ThisFloorFillersSizeAtSplinePoint.SetNum(NumSplinePoints);
		FillersSizeAtFloorAndSplinePoint[FloorIndex] = ThisFloorFillersSizeAtSplinePoint;

		int NumIterations = 1; // when !ResetsOnCorners()
		if (LevelDescription->ResetsOnCorners())
		{
			if (SplineComponent->IsClosedLoop()) NumIterations = NumSplinePoints;
			else NumIterations = NumSplinePoints - 1;
		}
		for (int SplinePointIndex = 0; SplinePointIndex < NumIterations; SplinePointIndex++)
		{
			double Length;

			if (LevelDescription->ResetsOnCorners())
			{
				int BaseIndex = SplineIndexToBaseSplineIndex[SplinePointIndex];
				int BaseIndexNext = SplineIndexToBaseSplineIndex[SplinePointIndex + 1];
				double Distance1 = BaseClockwiseSplineComponent->GetDistanceAlongSplineAtSplinePoint(BaseIndex);
				double Distance2 = BaseClockwiseSplineComponent->GetDistanceAlongSplineAtSplinePoint(BaseIndexNext);
				Length = Distance2 - Distance1;
			}
			else
			{
				Length = BaseClockwiseSplineComponent->GetSplineLength();
			}

			if (!LevelDescription->Openings.IsEmpty())
			{
				if (!BuildOpeningSegments(LevelDescription, LevelDescriptionKey, Length, WallSegmentsAtFloorAndSplinePoint[FloorIndex][SplinePointIndex])) return false;
				continue;
			}

			
			TArray<FString> ExpandedWallSegmentsKeys;
			const uint32 WallSeed = HashCombine(WallsSeed, SplinePointIndex);
			const FRandomStream WallRandom(static_cast<int32>(ResolvedBCfg->bCacheLevelsWithinBuilding ? WallSeed : HashCombine(WallSeed, FloorIndex)));

			if (!FExpression::Expand(
				Length,
				LevelDescription->WallSegmentsExpression,
				[this, LevelDescription](FString WallSegmentKey) -> double {
					if (LevelDescription->HasSegment(WallSegmentKey))
						return LevelDescription->GetSegment(WallSegmentKey)->SegmentLength;
					else
						return 300;
				},
				ExpandedWallSegmentsKeys,
				&WallRandom
			))
			{
				return false;
			}

			int NumFillers = 0;
			for (auto &ExpandedWallSegmentsKey: ExpandedWallSegmentsKeys)
			{
				if (!LevelDescription->RequireSegment(ExpandedWallSegmentsKey, LevelDescriptionKey)) return false;

				if (LevelDescription->GetSegment(ExpandedWallSegmentsKey)->bAutoExpand) NumFillers++;
			}

			// this is the count after all insertions
			const int NumExpandedWallSegments = ExpandedWallSegmentsKeys.Num();

			// Copy the actual wall segments in the array
			WallSegmentsAtFloorAndSplinePoint[FloorIndex][SplinePointIndex].SetNum(NumExpandedWallSegments);
			WallSegmentKeysAtFloorAndSplinePoint[FloorIndex][SplinePointIndex].SetNum(NumExpandedWallSegments);
			for (int j = 0; j < NumExpandedWallSegments; j++)
			{
				if (!LevelDescription->RequireSegment(ExpandedWallSegmentsKeys[j], LevelDescriptionKey)) return false;

				WallSegmentsAtFloorAndSplinePoint[FloorIndex][SplinePointIndex][j] =
					LevelDescription->GetSegment(ExpandedWallSegmentsKeys[j]);
				WallSegmentKeysAtFloorAndSplinePoint[FloorIndex][SplinePointIndex][j] = ExpandedWallSegmentsKeys[j];
			}
			
			// we then recount the number of fillers, as well as the non-fillers segments size
			NumFillers = 0;
			double NonFillersSegmentsSize = 0;
			for (auto WallSegment : WallSegmentsAtFloorAndSplinePoint[FloorIndex][SplinePointIndex])
			{
				if (WallSegment->bAutoExpand) NumFillers++;
				else NonFillersSegmentsSize += WallSegment->SegmentLength;
			}

			if (NonFillersSegmentsSize > Length)
			{
				NumShortWalls++;
				ShortestWall = FMath::Min(ShortestWall, Length);

				TArray<UWallSegment*>& ThisWallSegments = WallSegmentsAtFloorAndSplinePoint[FloorIndex][SplinePointIndex];
				TArray<FString>& ThisWallSegmentKeys = WallSegmentKeysAtFloorAndSplinePoint[FloorIndex][SplinePointIndex];
				for (int j = ThisWallSegments.Num() - 1; j >= 0; j--)
				{
					if (!ThisWallSegments[j]->bAutoExpand)
					{
						ThisWallSegments.RemoveAt(j);
						ThisWallSegmentKeys.RemoveAt(j);
					}
				}

				NonFillersSegmentsSize = 0;
			}

			FillersSizeAtFloorAndSplinePoint[FloorIndex][SplinePointIndex] = (Length - NonFillersSegmentsSize) / NumFillers;
		}
	}

	if (NumShortWalls > 0)
		UE_LOG(LogBuildingsFromSplines, Log, TEXT("%s: %d wall(s) shorter than their non-filler segments (shortest: %f), those segments were removed there"), *GetName(), NumShortWalls, ShortestWall);
	return true;
}

void ABuilding::GenerateBuilding()
{
	if (GetGeneratorStatus() == EGeneratorStatus::Generating) return;
	Modify();
	GenerateFromGameThread(SpawnedActorsPath, true);
}

bool ABuilding::GenerateBuilding_Internal(FName SpawnedActorsPathOverride)
{
	return AActorsGenerator::RunOffGameThreadActorBuild(
		!Self.IsExplicitlyNull() ? Self : TWeakObjectPtr<AActor>(this),
		[this]() { return PrepareBuilding(); },
		[this]() { return BuildMesh(); },
		[this, SpawnedActorsPathOverride]() { return FinishBuilding(SpawnedActorsPathOverride); },
		[this]() { AbortBuilding(); }
	);
}

bool ABuilding::ResolveLevels()
{
	UOSMUserData* BuildingOSMUserData = UOSMUserData::Get(GetRootComponent());
	EffectiveNumFloors = ResolvedBCfg->NumFloors;
	bool bFetchFromUserData = ResolvedBCfg->AutoComputeNumFloors(BuildingOSMUserData, EffectiveNumFloors);

	if (!bFetchFromUserData && ResolvedBCfg->bUseRandomNumFloors)
	{
		EffectiveNumFloors = UKismetMathLibrary::RandomIntegerInRange(ResolvedBCfg->MinNumFloors, ResolvedBCfg->MaxNumFloors);
	}

	if (!FExpression::Expand(
		EffectiveNumFloors,
		ResolvedBCfg->LevelsExpression,
		[](FString LevelDescriptionKey) -> double { return 1; },
		ExpandedLevelDescriptionsKeys
	))
	{
		return false;
	}

	LevelsHeightsSum = 0;
	for (auto &LevelDescriptionKey : ExpandedLevelDescriptionsKeys)
	{
		if (!ResolvedBCfg->RequireLevel(LevelDescriptionKey)) return false;

		LevelsHeightsSum += ResolvedBCfg->GetLevel(LevelDescriptionKey)->LevelHeight;
	}
	return true;
}

bool ABuilding::PrepareBuilding()
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("PrepareBuilding");

	if (bIsGenerating || !Execute_Cleanup(this, false)) return false;

	ResolvedBCfg = AssetLink::Resolve(BCfg.Get());
	if (!IsValid(ResolvedBCfg))
	{
		LCReporter::ShowError(
			LOCTEXT("NoBuildingConfiguration", "Internal Error: Building Configuration is not valid.")
		);
		return false;
	}

	if (!IsValid(DynamicMeshComponent) || !IsValid(GetRootComponent()))
	{
		LCReporter::ShowError(
			LOCTEXT("InvalidDynamicMeshComponent", "Internal Error: DynamicMeshComponent is null.")
		);
		return false;
	}

	LastFloorExternalWallThickness = 0;
	EffectiveExtraWallBottom = ResolvedBCfg->ExtraWallBottom;
	DynamicMeshComponent->SetCustomPrimitiveDataFloat(0, FMath::FRand());
	DynamicMeshComponent->SetCollisionEnabled(ECollisionEnabled::NoCollision);

	if (!ResolveLevels()) return false;

	ComputeMinMaxHeight();
	ComputeBaseVertices();
	if (!InitializeWallSegments()) return false;

	if (NeedsStairs()) PlaceStairsHandle();
	GatherCutouts();

	if (!IsValid(DetachedMesh)) DetachedMesh = NewObject<UDynamicMesh>(this);
	DetachedMesh->Reset();

	RandomSeed = FMath::Rand();
	bPrepared = true;
	bIsGenerating = true;
	return true;
}

bool ABuilding::BuildMesh()
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("GenerateBuilding");

	FScopeLock Lock(&GeometryLock);
	if (!bPrepared || !IsValid(this)) return false;

	if (!IsInGameThread()) FMath::RandInit(RandomSeed);
	const bool bBuilt = AppendBuilding(DetachedMesh);

	FGCScopeGuard Guard;
	FreeScratchMeshes.Empty();
	ScratchMeshes.Empty();
	return bBuilt;
}

void ABuilding::AbortBuilding()
{
	bIsGenerating = false;
}

bool ABuilding::FinishBuilding(FName SpawnedActorsPathOverride)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("FinishBuilding");

	if (!bPrepared)
	{
		AbortBuilding();
		return false;
	}

	auto Publish = [&]()
	{
		ApplyMaterials();
		ApplyCollisionSettings();
		PublishMesh(SpawnedActorsPathOverride);
		SetReceivesDecals();
	};
	Publish();

	if (TryPushOutOfCollision() && ResolvedBCfg->bReprojectSplineOnLandscapeAfterPush)
	{
		bIsGenerating = false;
		if (!PrepareBuilding() || !BuildMesh())
		{
			AbortBuilding();
			return false;
		}
		Publish();
	}

	bIsGenerating = false;
	return true;
}

UDynamicMesh* ABuilding::AcquireScratchMesh()
{
	if (!FreeScratchMeshes.IsEmpty())
	{
		UDynamicMesh* Mesh = FreeScratchMeshes.Pop();
		Mesh->Reset();
		return Mesh;
	}

	FGCScopeGuard Guard;
	UDynamicMesh* Mesh = NewObject<UDynamicMesh>(this);
	ScratchMeshes.Add(Mesh);
	Mesh->AtomicallyClearInternalFlags(EInternalObjectFlags::Async);
	return Mesh;
}

void ABuilding::ReleaseScratchMesh(UDynamicMesh* Mesh)
{
	FreeScratchMeshes.Add(Mesh);
}

void ABuilding::ApplyCollisionSettings()
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("ApplyCollisionSettings");

	if (ResolvedBCfg->bEnableComplexCollision)
	{
		DynamicMeshComponent->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
		DynamicMeshComponent->SetCollisionProfileName("BlockAll");
		DynamicMeshComponent->SetComplexAsSimpleCollisionEnabled(true);
	}
	else if (ResolvedBCfg->bAttemptToPushOutOfCollision)
	{
		DynamicMeshComponent->SetCollisionEnabled(ECollisionEnabled::QueryOnly);
		DynamicMeshComponent->SetCollisionProfileName("OverlapAll");
		DynamicMeshComponent->SetComplexAsSimpleCollisionEnabled(true);
	}
	else
	{
		DynamicMeshComponent->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	}
	DynamicMeshComponent->SetGenerateOverlapEvents(ResolvedBCfg->bAttemptToPushOutOfCollision);
}

void ABuilding::PublishMesh(FName SpawnedActorsPathOverride)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("PublishMesh");

	DynamicMeshComponent->GetDynamicMesh()->SetMesh(MoveTemp(*DetachedMesh->ExtractMesh()));

	const bool bConvert = ResolvedBCfg->bConvertToStaticMesh || ResolvedBCfg->bConvertToVolume;

#if WITH_EDITOR
	if (ResolvedBCfg->bConvertToStaticMesh) GenerateStaticMesh();
	if (ResolvedBCfg->bConvertToVolume) GenerateVolume(SpawnedActorsPathOverride);
	if (bConvert) DynamicMeshComponent->GetDynamicMesh()->Reset();
#else
	if (bConvert) UE_LOG(LogBuildingsFromSplines, Warning, TEXT("Cannot convert building to static mesh or volume at runtime"));
#endif

	AddAttachments();
}

bool ABuilding::OnGenerate(FName SpawnedActorsPathOverride, bool bIsUserInitiated)
{
	return GenerateBuilding_Internal(SpawnedActorsPathOverride);
}

TArray<UObject *> ABuilding::GetGeneratedObjects() const
{
	TArray<UObject*> Result;
	for (auto& Component : InstancedStaticMeshComponents)
		if (Component.IsValid()) Result.Add(Component.Get());

	for (auto& Component : SplineMeshComponents)
		if (Component.IsValid()) Result.Add(Component.Get());

	if (Volume.IsValid()) Result.Add(Volume.Get());
	if (IsValid(StaticMeshComponent)) Result.Add(StaticMeshComponent);

	// sometimes the pointers are lost, this is a fallback to make sure the components are deleted

	TArray<UInstancedStaticMeshComponent*> InstancedStaticMeshComponents2;
	GetComponents<UInstancedStaticMeshComponent>(InstancedStaticMeshComponents2);
	for (auto& Component : InstancedStaticMeshComponents2)
		if (IsValid(Component)) Result.Add(Component);

	TArray<USplineMeshComponent*> SplineMeshComponents2;
	GetComponents<USplineMeshComponent>(SplineMeshComponents2);
	for (auto& Component : SplineMeshComponents2)
		if (IsValid(Component)) Result.Add(Component);

	return Result;
}

bool ABuilding::AddAttachments(int FloorIndex, ULevelDescription* LevelDescription, double ZOffset)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("AddAttachments");

	// original number of spline points (without subdivisions)
	const int NumSplinePoints = SplineComponent->GetNumberOfSplinePoints();
	const int MaxIterations = LevelDescription->ResetsOnCorners() ? NumSplinePoints : 1;
	for (int i = 0; i < NumSplinePoints; i++)
	{
		double CurrentDistance = BaseClockwiseSplineComponent->GetDistanceAlongSplineAtSplinePoint(SplineIndexToBaseSplineIndex[i]);
		for (auto &WallSegment : WallSegmentsAtFloorAndSplinePoint[FloorIndex][i])
		{
			double FinalSegmentLength = WallSegment->bAutoExpand ? FillersSizeAtFloorAndSplinePoint[FloorIndex][i] : WallSegment->SegmentLength;
			
			for (auto &Attachment: WallSegment->Attachments)
			{
				if (Attachment.Probability == 0 || FMath::RandRange(0.0, 1.0) > Attachment.Probability) continue;

				double TargetWidth = Attachment.bFitToWallSegmentWidth ? FinalSegmentLength : Attachment.OverrideWidth;
				double TargetHeight = Attachment.bFitToHoleHeight ? WallSegment->HoleHeight : (Attachment.bFitToWallSegmentHeight ? LevelDescription->LevelHeight : Attachment.OverrideHeight);
				double TargetThickness = 0;

				auto GetAxisIndex = [&Attachment](EAxisKind AxisKind) -> int
				{
					if (Attachment.XAxis == AxisKind) return 0;
					else if (Attachment.YAxis == AxisKind) return 1;
					else return 2;
				};

				auto GetSize = [&TargetWidth, &TargetThickness, &TargetHeight, &GetAxisIndex](EAxisKind AxisKind, FVector Extent) -> double
				{
					if (AxisKind == EAxisKind::Width)
						return TargetWidth > 0 ? TargetWidth : Extent[GetAxisIndex(AxisKind)] * 2;
					else if (AxisKind == EAxisKind::Thickness)
						return TargetThickness > 0 ? TargetThickness : Extent[GetAxisIndex(AxisKind)] * 2;
					else if (AxisKind == EAxisKind::Height)
						return TargetHeight > 0 ? TargetHeight : Extent[GetAxisIndex(AxisKind)] * 2;
					else
						return 1;
				};

				auto GetScale = [&TargetWidth, &TargetThickness, &TargetHeight](EAxisKind AxisKind, int AxisIndex, FVector Extent) -> double
				{
					if (AxisKind == EAxisKind::Width)
						return TargetWidth > 0 ? TargetWidth / Extent[AxisIndex] / 2 : 1;
					else if (AxisKind == EAxisKind::Thickness)
						return TargetThickness > 0 ? TargetThickness / Extent[AxisIndex] / 2 : 1;
					else if (AxisKind == EAxisKind::Height)
						return TargetHeight > 0 ? TargetHeight / Extent[AxisIndex] / 2 : 1;
					else
						return 1;
				};

				if (Attachment.bFitToWallSegmentThickness)
				{
					if (WallSegment->bOverrideWallThickness)
						TargetThickness = WallSegment->InternalWallThickness + WallSegment->ExternalWallThickness;
					else
						TargetThickness = ResolvedBCfg->InternalWallThickness + ResolvedBCfg->ExternalWallThickness;
				}
				else
				{
					TargetThickness = Attachment.OverrideThickness;
				}

				FVector LocalLocation = BaseClockwiseSplineComponent->GetLocationAtDistanceAlongSpline(CurrentDistance, ESplineCoordinateSpace::Local);
				FVector LocalTangent = BaseClockwiseSplineComponent->GetTangentAtDistanceAlongSpline(CurrentDistance, ESplineCoordinateSpace::Local);
				double AttachmentTangentAngle = FMath::RadiansToDegrees(FMath::Atan2(LocalTangent.Y, LocalTangent.X));
				FQuat LocalRotation(FVector::UpVector, FMath::DegreesToRadians(AttachmentTangentAngle));
				const FTransform ActorTransform = GetActorTransform();


				switch (Attachment.AttachmentKind)
				{
					case EAttachmentKind::InstancedStaticMeshComponent:
					{
						UStaticMesh *Mesh = Cast<UStaticMesh>(FWeightedObject::GetRandomObject(Attachment.MeshSelection));
						if (!IsValid(Mesh)) break;

						UInstancedStaticMeshComponent *ISM = nullptr;
						if (!MeshToISM.Contains(Mesh))
						{
							ISM = NewObject<UInstancedStaticMeshComponent>(RootComponent);
							ISM->SetStaticMesh(Mesh);
							ISM->AttachToComponent(RootComponent, FAttachmentTransformRules::KeepRelativeTransform);
							ISM->CreationMethod = EComponentCreationMethod::UserConstructionScript;
							ISM->RegisterComponent(); 
							AddInstanceComponent(ISM);
							MeshToISM.Add(Mesh, ISM);
							InstancedStaticMeshComponents.Add(ISM);
						}
						else
						{
							ISM = MeshToISM[Mesh];
						}

						if (!ISM)
						{
							UE_LOG(LogBuildingsFromSplines, Error, TEXT("Could not create ISM for window meshes"));
							return false;
						}
						
						FBox BoundingBox = Mesh->GetBoundingBox();
						FVector Extent = BoundingBox.GetExtent();
						FVector Scale(
							GetScale(Attachment.XAxis, 0, Extent),
							GetScale(Attachment.YAxis, 1, Extent),
							GetScale(Attachment.ZAxis, 2, Extent)
						);
						FVector Offset2 = Attachment.AxisOffsetMultiplier;
						Offset2[0] *= GetSize(EAxisKind::Width, Extent);
						Offset2[1] *= GetSize(EAxisKind::Thickness, Extent);
						Offset2[2] *= GetSize(EAxisKind::Height, Extent);
						FVector Offset = Attachment.Offset + Offset2;
						if (ResolvedBCfg->GetBuildingGeometry() == EBuildingGeometry::BuildingWithoutInside) Offset.Y -= GetSize(EAxisKind::Thickness, Extent) / 2;
						if (Attachment.bAddHoleZOffset) Offset.Z += WallSegment->HoleDistanceToFloor;
						FVector RotatedOffset = Offset.RotateAngleAxis(AttachmentTangentAngle, FVector(0, 0, 1));

						FTransform Transform;
						Transform.SetLocation(ActorTransform.TransformPosition(LocalLocation + RotatedOffset + FVector(0, 0, ZOffset)));
						Transform.SetRotation(ActorTransform.GetRotation() * LocalRotation * FQuat(Attachment.ExtraRotation));
						Transform.SetScale3D(Scale);
						ISM->AddInstance(Transform, true);
						break;
					}
					case EAttachmentKind::SplineMeshComponent:
					{
						UStaticMesh *Mesh = Cast<UStaticMesh>(FWeightedObject::GetRandomObject(Attachment.MeshSelection));
						if (!IsValid(Mesh)) break;

						double Width = TargetWidth > 0 ? TargetWidth : FinalSegmentLength;
						FVector Offset = Attachment.Offset;
						if (Attachment.bAddHoleZOffset) Offset.Z += WallSegment->HoleDistanceToFloor;
						FVector SimpleRotatedOffset = Offset.RotateAngleAxis(AttachmentTangentAngle, FVector(0, 0, 1));
						AddSplineMesh(
							Mesh, CurrentDistance, Width, TargetThickness, TargetHeight,
							SimpleRotatedOffset + FVector(0, 0, MinHeightLocal + ZOffset), Attachment.SplineMeshAxis
						);
						break;
					}
					case EAttachmentKind::Actor:
					{
						if (!IsValid(Attachment.ActorClass)) break;

						AActor *NewActor = GetWorld()->SpawnActor<AActor>(Attachment.ActorClass);
						FBox Box(ForceInit);
						NewActor->ForEachComponent<UPrimitiveComponent>(false, [&Box](UPrimitiveComponent* Comp)
						{
							if (Comp->IsA<UShapeComponent>()) return;
							Box += Comp->Bounds.GetBox();
						});
						FVector ActorExtent = Box.IsValid ? Box.GetExtent() : FVector(50);
						NewActor->AttachToComponent(RootComponent, FAttachmentTransformRules::KeepRelativeTransform);

						FVector Scale(
							GetScale(Attachment.XAxis, 0, ActorExtent),
							GetScale(Attachment.YAxis, 1, ActorExtent),
							GetScale(Attachment.ZAxis, 2, ActorExtent)
						);
						FVector Offset2 = Attachment.AxisOffsetMultiplier;
						Offset2[0] *= GetSize(EAxisKind::Width, ActorExtent);
						Offset2[1] *= GetSize(EAxisKind::Thickness, ActorExtent);
						Offset2[2] *= GetSize(EAxisKind::Height, ActorExtent);
						FVector Offset = Attachment.Offset + Offset2;
						if (Attachment.bAddHoleZOffset) Offset.Z += WallSegment->HoleDistanceToFloor;
						FVector RotatedOffset = Offset.RotateAngleAxis(AttachmentTangentAngle, FVector(0, 0, 1));

						NewActor->SetActorScale3D(Scale);
						NewActor->SetActorLocation(ActorTransform.TransformPosition(LocalLocation + RotatedOffset + FVector(0, 0, ZOffset)));
						NewActor->SetActorRotation(ActorTransform.GetRotation() * LocalRotation * FQuat(Attachment.ExtraRotation));
						break;
					}
				}
			}

			if (WallSegment->bAutoExpand)
			{
				CurrentDistance += FillersSizeAtFloorAndSplinePoint[FloorIndex][i];
			}
			else
			{
				CurrentDistance += WallSegment->SegmentLength;
			}
		}
	}

	return true;
}
	
bool ABuilding::AddAttachments()
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("AddAttachments");

	double CurrentHeight = EffectiveExtraWallBottom;

	int NumFloors = ExpandedLevelDescriptionsKeys.Num();
	for (int FloorIndex = 0; FloorIndex < NumFloors; FloorIndex++)
	{
		auto &LevelDescriptionKey = ExpandedLevelDescriptionsKeys[FloorIndex];

		if (!ResolvedBCfg->RequireLevel(LevelDescriptionKey)) return false;

		ULevelDescription *LevelDescription = ResolvedBCfg->GetLevel(LevelDescriptionKey);

		if (!AddAttachments(FloorIndex, LevelDescription, CurrentHeight)) return false;

		CurrentHeight += LevelDescription->LevelHeight;
	}

	return true;
}

void ABuilding::AppendBuildingStructure(UDynamicMesh* TargetMesh)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("AppendBuildingStructure");

	if (ResolvedBCfg->bAutoPadWallBottom)
	{
		EffectiveExtraWallBottom = MaxHeightLocal - MinHeightLocal + ResolvedBCfg->PadBottom;
	}

	if (
		ResolvedBCfg->GetBuildingGeometry() == EBuildingGeometry::BuildingWithFloorsAndEmptyInside ||
		ResolvedBCfg->RoofKind == ERoofKind::Point ||
		ResolvedBCfg->RoofKind == ERoofKind::InnerSpline
	)
	{
		ComputeOffsetPolygons();
	}

	if (ResolvedBCfg->GetBuildingGeometry() == EBuildingGeometry::BuildingWithFloorsAndEmptyInside)
	{
		AppendWallsWithHoles(TargetMesh);
		
		if (ResolvedBCfg->bBuildFloorTiles || ResolvedBCfg->RoofKind == ERoofKind::Flat)
		{
			if (!AppendFloors(TargetMesh)) return;
			AppendStairs(TargetMesh);
		}
	}
	else
	{
		AppendBuildingWithoutInside(TargetMesh);
	}
}

void ABuilding::ApplyMaterials()
{
	TArray<TObjectPtr<UMaterialInterface>> Mats;
	ResolvedBCfg->GetMaterialsArray(Mats);
	for (int i = 0; i < Mats.Num(); i++)
		DynamicMeshComponent->SetMaterial(i, Mats[i]);
}

void ABuilding::GatherCutouts()
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("GatherCutouts");

	Cutouts.Reset();
	const FTransform ToLocal = DynamicMeshComponent->GetComponentTransform().Inverse();

	for (AActor* Cutout : CutoutSelection.GetAllActors(GetWorld(), false))
	{
		if (!IsValid(Cutout) || Cutout == this) continue;

		UStaticMeshComponent* SMC = Cutout->FindComponentByClass<UStaticMeshComponent>();
		if (!IsValid(SMC) || !IsValid(SMC->GetStaticMesh())) continue;

		const FBox Box = SMC->GetStaticMesh()->GetBoundingBox();
		Cutouts.Emplace(FTransform(Box.GetCenter()) * SMC->GetComponentTransform() * ToLocal, Box.GetSize());
	}
}

void ABuilding::ApplyCutouts(UDynamicMesh* TargetMesh)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("ApplyCutouts");

	for (const TPair<FTransform, FVector>& Cutout : Cutouts)
	{
		UDynamicMesh* ToolMesh = AcquireScratchMesh();
		UGeometryScriptLibrary_MeshPrimitiveFunctions::AppendBox(
			ToolMesh, FGeometryScriptPrimitiveOptions(), Cutout.Key,
			Cutout.Value.X, Cutout.Value.Y, Cutout.Value.Z,
			0, 0, 0, EGeometryScriptPrimitiveOriginMode::Center
		);

		FGeometryScriptMeshBooleanOptions Options;
		Options.bFillHoles = false;
		Options.bSimplifyOutput = false;

		UGeometryScriptLibrary_MeshBooleanFunctions::ApplyMeshBoolean(
			TargetMesh, FTransform(), ToolMesh, FTransform(),
			EGeometryScriptBooleanOperation::Subtract, Options
		);
		ReleaseScratchMesh(ToolMesh);
	}
}

bool ABuilding::NeedsStairs() const
{
	return
		ResolvedBCfg->GetBuildingGeometry() == EBuildingGeometry::BuildingWithFloorsAndEmptyInside &&
		ResolvedBCfg->HasAutoStairs() &&
		ResolvedBCfg->bBuildFloorTiles &&
		ExpandedLevelDescriptionsKeys.Num() >= 2;
}

void ABuilding::PlaceStairsHandle()
{
	if (!IsValid(StairsHandle) || !StairsHandle->GetRelativeLocation().IsNearlyZero() || !StairsHandle->GetRelativeRotation().IsNearlyZero()) return;

	const int32 N = BaseVertices2D.Num();
	if (N == 0) return;

	int32 Longest = 0;
	double LongestSquared = 0;
	for (int32 i = 0; i < N; i++)
	{
		const double LengthSquared = FVector2D::DistSquared(BaseVertices2D[i], BaseVertices2D[(i + 1) % N]);
		if (LengthSquared > LongestSquared) { Longest = i; LongestSquared = LengthSquared; }
	}

	// BaseVertices2D is clockwise, so the inside is on the right of each edge
	const FTransform SplineT = BaseClockwiseSplineComponent->GetComponentTransform();
	const FVector2D A = BaseVertices2D[Longest];
	const FVector2D D = (BaseVertices2D[(Longest + 1) % N] - A).GetSafeNormal();
	const FVector2D P = A + D * ResolvedBCfg->StairsEntryClearance + FVector2D(-D.Y, D.X) * (ResolvedBCfg->StairsWidth / 2 + ResolvedBCfg->StairsWallGap);
	const FQuat Q = FVector(D.X, D.Y, 0).ToOrientationQuat();
	StairsHandle->SetWorldLocationAndRotation(SplineT.TransformPosition(FVector(P.X, P.Y, MinHeightLocal)), SplineT.TransformRotation(Q));
}

void ABuilding::AppendStairs(UDynamicMesh* TargetMesh)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("AppendStairs");

	const int32 NumFloors = ExpandedLevelDescriptionsKeys.Num();
	if (!NeedsStairs() || !IsValid(StairsHandle)) return;

	const FTransform SplineT = BaseClockwiseSplineComponent->GetComponentTransform();

	const FVector Start = SplineT.InverseTransformPosition(StairsHandle->GetComponentLocation());
	const FRotator Rotation(0, SplineT.InverseTransformRotation(StairsHandle->GetComponentQuat()).Rotator().Yaw, 0);
	auto StairsTransformAt = [&](double Z) { return FTransform(Rotation, FVector(Start.X, Start.Y, Z)); };

	UDynamicMesh* StairsMesh = AcquireScratchMesh();
	UDynamicMesh* HoleMesh = AcquireScratchMesh();

	FGeometryScriptMeshBooleanOptions BoolOptions;
	BoolOptions.bFillHoles = false;
	BoolOptions.bSimplifyOutput = false;

	FVector CachedKey(-1, -1, -1); // rise, upper floor thickness, material

	double Z = MinHeightLocal + EffectiveExtraWallBottom;
	for (int32 FloorIndex = 0; FloorIndex < NumFloors - 1; FloorIndex++)
	{
		if (!ResolvedBCfg->RequireLevel(ExpandedLevelDescriptionsKeys[FloorIndex])) return;
		if (!ResolvedBCfg->RequireLevel(ExpandedLevelDescriptionsKeys[FloorIndex + 1])) return;

		ULevelDescription* Lower = ResolvedBCfg->GetLevel(ExpandedLevelDescriptionsKeys[FloorIndex]);
		ULevelDescription* Upper = ResolvedBCfg->GetLevel(ExpandedLevelDescriptionsKeys[FloorIndex + 1]);
		if (!IsValid(Lower) || !IsValid(Upper)) return;

		const double LowerTop = Z + Lower->FloorThickness;
		Z += Lower->LevelHeight;
		const double UpperBottom = Z;
		const double Rise = UpperBottom + Upper->FloorThickness - LowerTop;

		const int32 NumRisers = FMath::CeilToInt(Rise / ResolvedBCfg->StairsMaxRiser);
		if (Rise <= 0 || NumRisers < 2) continue;

		const int32 MaterialID = ResolvedBCfg->ResolveMaterial(ResolvedBCfg->StairsMaterialExpr.IsEmpty() ? Lower->FloorMaterialExpr : ResolvedBCfg->StairsMaterialExpr);

		const FVector Key(Rise, Upper->FloorThickness, MaterialID);
		if (!Key.Equals(CachedKey, 0.01))
		{
			CachedKey = Key;

			const int32 FirstHoleStep = FMath::Max(0, FMath::FloorToInt(NumRisers * (1 - (ResolvedBCfg->StairsHeadroom + Upper->FloorThickness) / Rise)));
			const double HoleStart = ResolvedBCfg->StairsTreadDepth * FirstHoleStep;
			const double HoleLength = ResolvedBCfg->StairsTreadDepth * (NumRisers - FirstHoleStep);

			StairsMesh->Reset();
			UGeometryScriptLibrary_MeshPrimitiveFunctions::AppendLinearStairs(
				StairsMesh, FGeometryScriptPrimitiveOptions(), FTransform(),
				ResolvedBCfg->StairsWidth, Rise / NumRisers, ResolvedBCfg->StairsTreadDepth, NumRisers, true
			);
			UGeometryScriptLibrary_MeshMaterialFunctions::RemapMaterialIDs(StairsMesh, 0, MaterialID);

			HoleMesh->Reset();
			UGeometryScriptLibrary_MeshPrimitiveFunctions::AppendBox(
				HoleMesh, FGeometryScriptPrimitiveOptions(),
				FTransform(FVector(HoleStart + HoleLength / 2, 0, -1)),
				HoleLength, ResolvedBCfg->StairsWidth, Upper->FloorThickness + 2,
				0, 0, 0, EGeometryScriptPrimitiveOriginMode::Base
			);
			UGeometryScriptLibrary_MeshMaterialFunctions::RemapMaterialIDs(HoleMesh, 0, MaterialID);
		}

		{
			TRACE_CPUPROFILER_EVENT_SCOPE_STR("AppendStairs/ApplyMeshBoolean");
			UGeometryScriptLibrary_MeshBooleanFunctions::ApplyMeshBoolean(
				TargetMesh, FTransform(), HoleMesh, StairsTransformAt(UpperBottom),
				EGeometryScriptBooleanOperation::Subtract, BoolOptions
			);
		}
		{
			TRACE_CPUPROFILER_EVENT_SCOPE_STR("AppendStairs/AppendMesh");
			UGeometryScriptLibrary_MeshBasicEditFunctions::AppendMesh(TargetMesh, StairsMesh, StairsTransformAt(LowerTop), true);
		}
	}

	ReleaseScratchMesh(StairsMesh);
	ReleaseScratchMesh(HoleMesh);
}

bool ABuilding::AppendBuilding(UDynamicMesh* TargetMesh)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("AppendBuilding");

	AppendBuildingStructure(TargetMesh);
		
	if (
		ResolvedBCfg->RoofKind != ERoofKind::None &&
		ResolvedBCfg->RoofKind != ERoofKind::Flat
	)
	{
		AppendRoof(TargetMesh);
	}
	

	ApplyCutouts(TargetMesh);
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("AppendBuilding/ComputeSplitNormals");
	UGeometryScriptLibrary_MeshNormalsFunctions::ComputeSplitNormals(TargetMesh, FGeometryScriptSplitNormalsOptions(), FGeometryScriptCalculateNormalsOptions());
	return true;
}

void ABuilding::PushActor(const FVector& Offset)
{
	RootComponent->SetMobility(EComponentMobility::Movable);
	AddActorWorldOffset(Offset);
	RootComponent->SetMobility(EComponentMobility::Static);

	ResolvedBCfg = AssetLink::Resolve(BCfg.Get());
	if (IsValid(ResolvedBCfg) && ResolvedBCfg->bReprojectSplineOnLandscapeAfterPush)
		ReprojectSplineOnLandscape();
}

bool ABuilding::TryPushOutOfCollision()
{
	if (!IsValid(ResolvedBCfg) || !ResolvedBCfg->bAttemptToPushOutOfCollision) return false;

	UPrimitiveComponent* TestComponent =
		(Volume.IsValid() && IsValid(Volume->GetBrushComponent())) ? static_cast<UPrimitiveComponent*>(Volume->GetBrushComponent()) :
		IsValid(StaticMeshComponent) ? static_cast<UPrimitiveComponent*>(StaticMeshComponent) :
		static_cast<UPrimitiveComponent*>(DynamicMeshComponent);

	if (!IsValid(TestComponent)) return false;

	FVector PushOffset;
	if (!ULCBlueprintLibrary::FindPushOffset(this, TestComponent, ResolvedBCfg->PusherTag, ResolvedBCfg->PushMaxSteps, ResolvedBCfg->PushStepSize, PushOffset, ResolvedBCfg->bShowPushDebug))
		return false;

	PushActor(PushOffset);
	return true;
}

void ABuilding::ReprojectSplineOnLandscape()
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("ReprojectSplineOnLandscape");
	ResolvedBCfg = AssetLink::Resolve(BCfg.Get());

	UWorld *World = GetWorld();
	if (!IsValid(World) || !IsValid(SplineComponent) || !IsValid(ResolvedBCfg)) return;

	FLCSurfaceFilter SurfaceFilter;

	if (!Concurrency::RunOnGameThreadAndWait([this, World, &SurfaceFilter]() {
		SurfaceFilter = FLCSurfaceFilter::FromSelection(World, ResolvedBCfg->ReprojectionActorSelection, false);
		return SurfaceFilter.IsValid();
	}))
		return;

	UGlobalCoordinates* GlobalCoordinates = ALevelCoordinates::GetGlobalCoordinatesFor(this, false);

	const int NumPoints = SplineComponent->GetNumberOfSplinePoints();
	for (int i = 0; i < NumPoints; i++)
	{
		FVector WorldLocation = SplineComponent->GetLocationAtSplinePoint(i, ESplineCoordinateSpace::World);

		FVector NewLocation;
		if (LandscapeUtils::GetSurfaceLocation(World, SurfaceFilter, GlobalCoordinates, WorldLocation, NewLocation, false))
		{
			SplineComponent->SetLocationAtSplinePoint(
				i,
				NewLocation,
				ESplineCoordinateSpace::World,
				false
			);
		}
		else
		{
			UE_LOG(LogBuildingsFromSplines, Warning, TEXT("ReprojectSplineOnLandscape: no collision found for spline point %d"), i);
		}
	}

	SplineComponent->UpdateSpline();
}

#if WITH_EDITOR

void ABuilding::GetOpeningHandles(TArray<FOpeningHandle>& Out) const
{
	Out.Reset();
	ResolvedBCfg = AssetLink::Resolve(BCfg.Get());
	if (!IsValid(ResolvedBCfg) || BaseClockwiseSplineComponent->GetNumberOfSplinePoints() < 2) return;

	TSet<ULevelDescription*> SeenLevels;
	double Z = EffectiveExtraWallBottom;
	for (int FloorIndex = 0; FloorIndex < ExpandedLevelDescriptionsKeys.Num(); FloorIndex++)
	{
		ULevelDescription* Level = ResolvedBCfg->GetLevel(ExpandedLevelDescriptionsKeys[FloorIndex]);
		if (!IsValid(Level)) continue;

		bool bAlreadySeen;
		SeenLevels.Add(Level, &bAlreadySeen);

		if (!bAlreadySeen)
		{
			TArray<FWallOpening> ExpressionOpenings;
			const bool bFromExpression = Level->Openings.IsEmpty();
			if (bFromExpression) GetExpressionOpenings(FloorIndex, Level, ExpressionOpenings);
			const TArray<FWallOpening>& Openings = bFromExpression ? ExpressionOpenings : Level->Openings;

			for (int i = 0; i < Openings.Num(); i++)
			{
				const FWallOpening& Opening = Openings[i];
				if (!Level->HasSegment(Opening.SegmentKey)) continue;

				const UWallSegment* Segment = Level->GetSegment(Opening.SegmentKey);
				const FVector P = BaseClockwiseSplineComponent->GetLocationAtDistanceAlongSpline(Opening.Position, ESplineCoordinateSpace::World);

				FOpeningHandle Handle;
				Handle.Level = Level;
				Handle.OpeningIndex = i;
				Handle.bFromExpression = bFromExpression;
				Handle.WorldLocation = P + GetActorTransform().TransformVector(FVector(0, 0, Z + Segment->HoleDistanceToFloor));
				Out.Add(Handle);
			}
		}

		Z += Level->LevelHeight;
	}
}

void ABuilding::GetExpressionOpenings(int FloorIndex, ULevelDescription* Level, TArray<FWallOpening>& Out) const
{
	Out.Reset();
	if (GetGeneratorStatus() == EGeneratorStatus::Generating) return; // the layout arrays are being rebuilt
	if (!IsValid(Level) || !WallSegmentKeysAtFloorAndSplinePoint.IsValidIndex(FloorIndex) || !FillersSizeAtFloorAndSplinePoint.IsValidIndex(FloorIndex)) return;

	const TArray<TArray<FString>>& KeysAtPoint = WallSegmentKeysAtFloorAndSplinePoint[FloorIndex];
	const TArray<double>& FillersAtPoint = FillersSizeAtFloorAndSplinePoint[FloorIndex];

	for (int i = 0; i < KeysAtPoint.Num(); i++)
	{
		if (!FillersAtPoint.IsValidIndex(i) || !SplineIndexToBaseSplineIndex.IsValidIndex(i))
		{
			Out.Reset();
			return;
		}

		double Distance = BaseClockwiseSplineComponent->GetDistanceAlongSplineAtSplinePoint(SplineIndexToBaseSplineIndex[i]);
		for (const FString& SegmentKey : KeysAtPoint[i])
		{
			const UWallSegment* Segment = Level->GetSegment(SegmentKey);
			if (!IsValid(Segment))
			{
				Out.Reset();
				return;
			}

			if (Segment->WallSegmentKind == EWallSegmentKind::Hole)
			{
				FWallOpening Opening;
				Opening.SegmentKey = SegmentKey;
				Opening.Position = Distance;
				Out.Add(Opening);
			}

			Distance += Segment->bAutoExpand ? FillersAtPoint[i] : Segment->SegmentLength;
		}
	}
}

bool ABuilding::ConvertExpressionToOpenings(ULevelDescription* Level)
{
	if (!IsValid(Level) || !IsValid(ResolvedBCfg)) return false;
	if (!Level->Openings.IsEmpty()) return true;

	for (int FloorIndex = 0; FloorIndex < ExpandedLevelDescriptionsKeys.Num(); FloorIndex++)
	{
		if (ResolvedBCfg->GetLevel(ExpandedLevelDescriptionsKeys[FloorIndex]) != Level) continue;

		TArray<FWallOpening> Converted;
		GetExpressionOpenings(FloorIndex, Level, Converted);
		if (Converted.IsEmpty()) return false;

		FString FillerKey = Level->FillerKey;
		if (!Level->HasSegment(FillerKey))
		{
			// the expression itself already has an auto-expand, non-hole segment: use that one as the filler
			FillerKey.Reset();
			for (const TArray<FString>& KeysAtPoint : WallSegmentKeysAtFloorAndSplinePoint[FloorIndex])
			{
				for (const FString& Key : KeysAtPoint)
				{
					const UWallSegment* Segment = Level->GetSegment(Key);
					if (IsValid(Segment) && Segment->bAutoExpand && Segment->WallSegmentKind != EWallSegmentKind::Hole) { FillerKey = Key; break; }
				}
				if (!FillerKey.IsEmpty()) break;
			}
		}
		if (!Level->RequireSegment(FillerKey, ExpandedLevelDescriptionsKeys[FloorIndex])) return false;

		Level->Modify();
		Level->FillerKey = FillerKey;
		Level->Openings = Converted;
		return true;
	}

	return false;
}

void ABuilding::GenerateStaticMesh()
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("GenerateStaticMesh");
	EGeometryScriptOutcomePins Outcome;

	FString Unused;
	FGeometryScriptUniqueAssetNameOptions GeometryScriptUniqueAssetNameOptions;
	GeometryScriptUniqueAssetNameOptions.UniqueIDDigits = 18;
	if (StaticMeshPath.IsEmpty())
	{
		UGeometryScriptLibrary_CreateNewAssetFunctions::CreateUniqueNewAssetPathName(
			FString("/Game/Buildings"),
			FString("SM_Building"),
			StaticMeshPath,
			Unused,
			GeometryScriptUniqueAssetNameOptions,
			Outcome
		);

		if (Outcome != EGeometryScriptOutcomePins::Success)
		{
			LCReporter::ShowError(
				LOCTEXT("StaticMeshError", "Internal error while creating unique asset path name.")
			);
			return;
		}
	}

	UE::AssetUtils::FStaticMeshAssetOptions StaticMeshAssetOptions;
	StaticMeshAssetOptions.NewAssetPath = StaticMeshPath;
	TArray<UMaterialInterface*> SlotMaterials;
	TArray<TObjectPtr<UMaterialInterface>> BuildingMaterials;
	ResolvedBCfg->GetMaterialsArray(BuildingMaterials);
	for (const TObjectPtr<UMaterialInterface>& Mat : BuildingMaterials) SlotMaterials.Add(Mat.Get());
	StaticMeshAssetOptions.NumMaterialSlots = SlotMaterials.Num();
	StaticMeshAssetOptions.bGenerateNaniteEnabledMesh = ResolvedBCfg->bEnableNanite;
	StaticMeshAssetOptions.NaniteSettings.bEnabled = true;
	StaticMeshAssetOptions.AssetMaterials = SlotMaterials;
	StaticMeshAssetOptions.SourceMeshes.DynamicMeshes.Add(DynamicMeshComponent->GetDynamicMesh()->GetMeshPtr());

	UE::AssetUtils::FStaticMeshResults StaticMeshResults;
	if (UE::AssetUtils::CreateStaticMeshAsset(StaticMeshAssetOptions, StaticMeshResults) != UE::AssetUtils::ECreateStaticMeshResult::Ok)
	{
		LCReporter::ShowError(
			LOCTEXT("StaticMeshError", "Internal error while creating static mesh from dynamic mesh, please check log output.")
		);
		return;
	}

	UStaticMesh *StaticMesh = StaticMeshResults.StaticMesh;
	if (!IsValid(StaticMesh))
	{
		LCReporter::ShowError(
			LOCTEXT("StaticMeshError", "Internal error while creating static mesh from dynamic mesh, invalid pointer, please check log output.")
		);
		return;
	}

	StaticMeshComponent = NewObject<UStaticMeshComponent>(RootComponent);
	StaticMeshComponent->SetStaticMesh(StaticMesh);
	StaticMeshComponent->AttachToComponent(RootComponent, FAttachmentTransformRules::KeepRelativeTransform);
	StaticMeshComponent->CreationMethod = EComponentCreationMethod::UserConstructionScript;
	StaticMeshComponent->RegisterComponent();

	AddInstanceComponent(StaticMeshComponent);
}

void ABuilding::GenerateVolume(FName SpawnedActorsPathOverride)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("GenerateVolume");

	if (Volume.IsValid()) Volume->Destroy();

	FGeometryScriptCreateNewVolumeFromMeshOptions Options;
	EGeometryScriptOutcomePins Outcome;
	Volume = UGeometryScriptLibrary_CreateNewAssetFunctions::CreateNewVolumeFromMesh(
		DynamicMeshComponent->GetDynamicMesh(),
		this->GetWorld(),
		this->GetTransform(),
		this->GetActorNameOrLabel() + "Volume",
		Options, Outcome
	);

	if (Outcome != EGeometryScriptOutcomePins::Success || !Volume.IsValid())
	{
		LCReporter::ShowError(
			LOCTEXT("StaticMeshError", "Internal error while creating volume.")
		);
		return;
	}
	
	ULCBlueprintLibrary::SetFolderPath2(Volume.Get(), SpawnedActorsPathOverride, SpawnedActorsPath);

	UOSMUserData::Copy(GetRootComponent(), Volume->GetRootComponent());
}

void ABuilding::PostInitProperties()
{
	Super::PostInitProperties();
	if (!HasAnyFlags(RF_ClassDefaultObject))
		AssetChangedHandle = FCoreUObjectDelegates::OnObjectPropertyChanged.AddUObject(this, &ABuilding::OnAssetPropertyChanged);
}

void ABuilding::BeginDestroy()
{
	if (AssetChangedHandle.IsValid()) FCoreUObjectDelegates::OnObjectPropertyChanged.Remove(AssetChangedHandle);
	Super::BeginDestroy();
}

bool ABuilding::UsesAsset(const UObject* Obj) const
{
	UBuildingConfiguration* Cfg = AssetLink::Resolve(BCfg.Get());
	if (!Cfg) return false;
	if (bUsedAssetsDirty || UsedAssetsCfg.Get() != Cfg)
	{
		UsedAssets.Reset();
		UsedAssets.Add(Cfg);
		for (const auto& [LevelKey, LevelPtr] : Cfg->LevelsMap)
		{
			ULevelDescription* Level = AssetLink::Resolve(LevelPtr.Get());
			if (!Level) continue;
			UsedAssets.Add(Level);
			for (const auto& [SegmentKey, SegmentPtr] : Level->WallSegmentsMap)
				if (UWallSegment* Segment = AssetLink::Resolve(SegmentPtr.Get())) UsedAssets.Add(Segment);
		}
		UsedAssetsCfg = Cfg;
		bUsedAssetsDirty = false;
	}

	const bool bUsed = UsedAssets.Contains(Obj);
	if (bUsed) bUsedAssetsDirty = true;
	return bUsed;
}

void ABuilding::OnAssetPropertyChanged(UObject* Obj, FPropertyChangedEvent& Event)
{
	if (!bGenerateWhenModified || !Obj) return;
	if (!GetWorld() || GetWorld()->IsGameWorld() || !AssetLink::IsLinkable(Obj->GetClass())) return;
	if (UsesAsset(Obj)) GenerateBuilding();
}

void ABuilding::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
	Super::PostEditChangeProperty(PropertyChangedEvent);

	if (bGenerateWhenModified) GenerateBuilding();
}

#endif

#undef LOCTEXT_NAMESPACE
