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
#include "Materials/Material.h"
#include "Materials/MaterialInterface.h"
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

#if WITH_EDITOR
#include "Editor.h"
#include "Subsystems/EditorActorSubsystem.h"
#endif
#include "Stats/Stats.h"
#include "Kismet/KismetSystemLibrary.h"
#include "Misc/MessageDialog.h"
#include "Engine/OverlapResult.h"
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

	void ConfigureInteriorMeshComponent(UStaticMeshComponent& Comp, int32 CullDistance, bool bCastShadow, bool bReceiveDecals, bool bBlocksPawn)
	{
		Comp.SetMobility(EComponentMobility::Static);
		Comp.SetCanEverAffectNavigation(false);
		Comp.SetCullDistance(CullDistance);
		Comp.SetCastShadow(bCastShadow);
		Comp.bAffectDistanceFieldLighting = bCastShadow;
		Comp.bAffectDynamicIndirectLighting = bCastShadow;
		Comp.bReceivesDecals = bReceiveDecals;
		if (!bBlocksPawn) Comp.SetCollisionResponseToChannel(ECC_Pawn, ECR_Ignore);
		Comp.ComponentTags.AddUnique(ABuilding::InteriorObjectTag);
		Comp.ComponentTags.AddUnique(ULCBlueprintLibrary::NoPushComponentTag);
	}

	namespace ExteriorDoorStairs
	{
		constexpr double LandingDepth = 80.0;
		constexpr double ParallelDropThreshold = 70.0;
		constexpr double SideMargin = 20.0;
		constexpr double DefaultMaxRiser = 18.0;
		constexpr double DefaultTreadDepth = 28.0;
		constexpr double EmbedDepth = 50.0;
		constexpr double MinStairWidth = 40.0;
		constexpr int32 MaxSteps = 24;

		double GetMaxRiser(const UBuildingConfiguration* Cfg) { return (IsValid(Cfg) && Cfg->StairsMaxRiser > 0.0) ? Cfg->StairsMaxRiser : DefaultMaxRiser; }
		double GetTreadDepth(const UBuildingConfiguration* Cfg) { return (IsValid(Cfg) && Cfg->StairsTreadDepth > 0.0) ? Cfg->StairsTreadDepth : DefaultTreadDepth; }
		bool IsDoorSegment(const UWallSegment& Segment, bool bHasExplicitDoors) { return bHasExplicitDoors ? Segment.bIsDoor : (Segment.HoleDistanceToFloor <= BuildingInterior::DoorSillMaxHeightCm); }
	}
}

const FName ABuilding::InteriorObjectTag(TEXT("LCInteriorObject"));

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
	const bool bHadInteriors = InteriorState != EBuildingInteriorState::None;
	InteriorGeneration++;
	bPrepared = false;

	DestroySpawnedInteriorActors();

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
	InteriorStaticMeshComponents.Empty();
	MeshToISM.Empty();
	InteriorMeshToISM.Empty();
	bInteriorLocked = false;
	InteriorState = EBuildingInteriorState::None;
	PreparedExteriorDoorStairs.Empty();
	ClearInteriorBuildData();
	ResetRoomSubdivision();
	if (bHadInteriors) OnInteriorsDespawned.Broadcast(this);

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
	DestroySpawnedInteriorActors();
	Execute_Cleanup(this, true);
	Super::Destroyed();
}

void ABuilding::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	{
		FScopeLock Lock(&GeometryLock);
		bPrepared = false;
	}
	InteriorGeneration++;
	InteriorState = EBuildingInteriorState::None;
	bInteriorLocked = false;
	PreparedExteriorDoorStairs.Empty();
	ClearInteriorBuildData();
	ResetRoomSubdivision();
	if (EndPlayReason != EEndPlayReason::Quit && EndPlayReason != EEndPlayReason::EndPlayInEditor)
	{
		DestroySpawnedInteriorActors();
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

	const FVector2D Intersection = GetIntersection(PointShift1, WallDirection1, PointShift2, WallDirection2);
	const double MaxMiter = FMath::Abs(Offset) * 4.0;
	const FVector2D Delta = Intersection - Point;
	if (MaxMiter > 0.0 && Delta.SizeSquared() > MaxMiter * MaxMiter)
	{
		if (bOutValid) *bOutValid = false;
		return Point + Delta.GetSafeNormal() * MaxMiter;
	}
	return Intersection;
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
		Mesh, 0, FTransform(WallYaw, FVector::ZeroVector, FVector(100, 100, 100)), Selection, 1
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
			UGeometryScriptLibrary_MeshUVFunctions::SetMeshUVsFromBoxProjection(FloorMesh, 0, BoxTransform, FGeometryScriptMeshSelection(), 1);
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
		const FString& BottomMaterialExpr = ResolvedBCfg->ExtraWallBottomMaterialExpr.IsEmpty()
			? ResolvedBCfg->ExteriorMaterialExpr
			: ResolvedBCfg->ExtraWallBottomMaterialExpr;
		AppendAlongSpline(
			TargetMesh, false, 0, BaseClockwiseSplineComponent->GetSplineLength(),
			EffectiveExtraWallBottom, MinHeightLocal,
			ResolvedBCfg->ExternalWallThickness,
			ResolvedBCfg->ResolveMaterial(BottomMaterialExpr)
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
					UGeometryScriptLibrary_MeshUVFunctions::SetMeshUVsFromBoxProjection(RoofFace, 0, BoxTransform, FGeometryScriptMeshSelection(), 1);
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

bool ABuilding::AddFillerSegment(ULevelDescription* LevelDescription, const FString& LevelDescriptionKey, double GapLength, TArray<UWallSegment*>& Out, TArray<FString>& OutKeys)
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
	OutKeys.Add(LevelDescription->FillerKey);
	return true;
}

bool ABuilding::BuildOpeningSegments(ULevelDescription* LevelDescription, const FString& LevelDescriptionKey, double Length, TArray<UWallSegment*>& Out, TArray<FString>& OutKeys)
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

		if (!AddFillerSegment(LevelDescription, LevelDescriptionKey, Opening.Position - Cursor, Out, OutKeys)) return false;
		Out.Add(Segment);
		OutKeys.Add(Opening.SegmentKey);
		Cursor = Opening.Position + Segment->SegmentLength;
	}

	return AddFillerSegment(LevelDescription, LevelDescriptionKey, Length - Cursor, Out, OutKeys);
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

		WallSegmentsAtFloorAndSplinePoint[FloorIndex].SetNum(NumSplinePoints);
		WallSegmentKeysAtFloorAndSplinePoint[FloorIndex].SetNum(NumSplinePoints);
		FillersSizeAtFloorAndSplinePoint[FloorIndex].SetNum(NumSplinePoints);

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
				if (!BuildOpeningSegments(LevelDescription, LevelDescriptionKey, Length, WallSegmentsAtFloorAndSplinePoint[FloorIndex][SplinePointIndex], WallSegmentKeysAtFloorAndSplinePoint[FloorIndex][SplinePointIndex])) return false;
				continue;
			}

			
			TArray<FString> ExpandedWallSegmentsKeys;
			const uint32 WallSeed = HashCombine(WallsSeed, SplinePointIndex);
			const FRandomStream WallRandom(static_cast<int32>(ResolvedBCfg->bCacheLevelsWithinBuilding ? WallSeed : HashCombine(WallSeed, FloorIndex)));

			if (!FExpression::ExpandBounded(
				Length,
				LevelDescription->WallSegmentsExpression,
				[LevelDescription](const FString& WallSegmentKey) -> TPair<double, double> {
					if (LevelDescription->HasSegment(WallSegmentKey))
					{
						const UWallSegment* Seg = LevelDescription->GetSegment(WallSegmentKey);
						return { Seg->SegmentLength, Seg->bAutoExpand ? DBL_MAX : Seg->SegmentLength };
					}
					return { 300.0, 300.0 };
				},
				ExpandedWallSegmentsKeys,
				&WallRandom
			))
			{
				return false;
			}

			const int NumExpandedWallSegments = ExpandedWallSegmentsKeys.Num();
			TArray<UWallSegment*>& ThisWallSegments = WallSegmentsAtFloorAndSplinePoint[FloorIndex][SplinePointIndex];
			TArray<FString>& ThisWallSegmentKeys = WallSegmentKeysAtFloorAndSplinePoint[FloorIndex][SplinePointIndex];
			ThisWallSegments.SetNum(NumExpandedWallSegments);
			ThisWallSegmentKeys.SetNum(NumExpandedWallSegments);

			int NumFillers = 0;
			double NonFillersSegmentsSize = 0;
			for (int j = 0; j < NumExpandedWallSegments; j++)
			{
				const FString& SegmentKey = ExpandedWallSegmentsKeys[j];
				if (!LevelDescription->RequireSegment(SegmentKey, LevelDescriptionKey)) return false;

				UWallSegment* WallSegment = LevelDescription->GetSegment(SegmentKey);
				ThisWallSegments[j] = WallSegment;
				ThisWallSegmentKeys[j] = SegmentKey;
				if (WallSegment->bAutoExpand) NumFillers++;
				else NonFillersSegmentsSize += WallSegment->SegmentLength;
			}

			if (NonFillersSegmentsSize > Length)
			{
				NumShortWalls++;
				ShortestWall = FMath::Min(ShortestWall, Length);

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
	if (IsGenerating()) return;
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

	TryPushOutOfCollision();

	ComputeMinMaxHeight();
	if (ResolvedBCfg->bAutoPadWallBottom)
	{
		EffectiveExtraWallBottom = MaxHeightLocal - MinHeightLocal + ResolvedBCfg->PadBottom;
	}
	ComputeBaseVertices();
	if (!InitializeWallSegments()) return false;

	if (NeedsStairs()) PlaceStairsHandle();
	PrepareExteriorDoorStairs();
	GatherCutouts();

	if (!IsValid(DetachedMesh)) DetachedMesh = NewObject<UDynamicMesh>(this);
	DetachedMesh->Reset();

	RandomSeed = FMath::Rand();
	PrepareRoomSubdivision();
	const bool bDeferInteriors = GetWorld() && GetWorld()->IsGameWorld() && GetInteriorSpawnDistance() > 0;
	if (!bDeferInteriors)
	{
		PrepareInteriorInput();
	}
	else
	{
		ClearInteriorBuildData();
	}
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

	if (bBuilt && PreparedInteriorInput.HasAnyRules())
	{
		const TArray<FVector2D>* InnerVerts = InternalWallPolygons.Find(ResolvedBCfg->InternalWallThickness);
		if (!InnerVerts || InnerVerts->Num() < 3) InnerVerts = &BaseVertices2D;
		PreparedInteriorInput.Subdivisions = FloorSubdivisions;
		BuildingInterior::BuildInteriorPlacements(*InnerVerts, PreparedInteriorInput, ComputedInteriorPlacements);
		bInteriorPlacementsComputed = true;
	}
	else
	{
		ComputedInteriorPlacements.Empty();
		bInteriorPlacementsComputed = false;
	}

	FGCScopeGuard Guard;
	for (UDynamicMesh* Scratch : ScratchMeshes)
	{
		if (IsValid(Scratch)) Scratch->Reset();
	}
	FreeScratchMeshes.Empty();
	ScratchMeshes.Empty();
	return bBuilt;
}

void ABuilding::AbortBuilding()
{
	if (IsInGameThread())
	{
		ClearInteriorBuildData();
		InteriorState = EBuildingInteriorState::None;
	}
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

	ApplyMaterials();
	ApplyCollisionSettings();
	PublishMesh(SpawnedActorsPathOverride);
	SetReceivesDecals();

	PreparedInteriorInput.Reset();
	if (!GetWorld() || !IsValid(BaseClockwiseSplineComponent))
	{
		ClearInteriorBuildData();
		InteriorState = EBuildingInteriorState::None;
		bIsGenerating = false;
		return true;
	}

	if (GetWorld()->IsGameWorld() && GetInteriorSpawnDistance() > 0)
	{
		DestroyInteriorVisuals();
		if (!HasInteriorRules())
		{
			ClearInteriorBuildData();
			InteriorState = EBuildingInteriorState::None;
			bIsGenerating = false;
			return true;
		}
		InteriorState = EBuildingInteriorState::Deferred;
		bInteriorLocked = false;
		if (UBuildingInteriorSubsystem* Subsystem = GetWorld()->GetSubsystem<UBuildingInteriorSubsystem>())
		{
			Subsystem->RegisterBuilding(this);
		}
		bIsGenerating = false;
		return true;
	}

	bInteriorLocked = true;
	MaterializeComputedInteriors(++InteriorGeneration, true);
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
		DynamicMeshComponent->bUseAsyncCooking = true;
		DynamicMeshComponent->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
		DynamicMeshComponent->SetCollisionProfileName("BlockAll");
		DynamicMeshComponent->SetComplexAsSimpleCollisionEnabled(true);
	}
	else if (ResolvedBCfg->bAttemptToPushOutOfCollision)
	{
		DynamicMeshComponent->bUseAsyncCooking = true;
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

	for (auto& Component : InteriorStaticMeshComponents)
		if (Component.IsValid()) Result.Add(Component.Get());

	for (const TWeakObjectPtr<AActor>& InteriorActor : SpawnedInteriorActors)
		if (InteriorActor.IsValid()) Result.AddUnique(InteriorActor.Get());

	TArray<AActor*> AttachedActors;
	GetAttachedActors(AttachedActors);
	for (AActor* Attached : AttachedActors)
		if (IsValid(Attached)) Result.AddUnique(Attached);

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

namespace
{
	struct FInteriorDoorwayGeometry
	{
		FVector2D Dir = FVector2D::ZeroVector;
		FVector2D Normal = FVector2D::ZeroVector;
		double BotOff = 0.0;
		double WallH = 0.0;
		double DoorH = 0.0;
		double SMin = 0.0;
		double SMax = 0.0;
		double D0 = 0.0;
		double D1 = 0.0;
		bool bHasDoorway = false;
	};

	bool ComputeInteriorWallAndDoorway(
		const UBuildingConfiguration* Config,
		const ULevelDescription* Level,
		int32 FloorIndex,
		int32 NumFloors,
		bool bPitched,
		double HalfT,
		const TArray<FInteriorPartitionWall>& Walls,
		int32 WallIdx,
		FInteriorDoorwayGeometry& Out)
	{
		if (!IsValid(Config) || !IsValid(Level) || !Walls.IsValidIndex(WallIdx)) return false;
		Out.BotOff = Config->bBuildFloorTiles ? Level->FloorThickness : 0.0;
		const double TopOff = (FloorIndex == NumFloors - 1 && bPitched && Level->FloorThickness > 0.0) ? Level->FloorThickness : 0.0;
		Out.WallH = Level->LevelHeight - Out.BotOff - TopOff;
		if (Out.WallH <= 1.0) return false;

		const FInteriorPartitionWall& Wall = Walls[WallIdx];
		const double Len = FVector2D::Distance(Wall.Start, Wall.End);
		if (Len <= 1.0) return false;

		Out.Dir = (Wall.End - Wall.Start) / Len;
		Out.Normal = FVector2D(-Out.Dir.Y, Out.Dir.X);
		Out.SMin = 0.0;
		Out.SMax = Len;
		for (int32 p = 0; p < WallIdx; p++)
		{
			if (TSegment2<double>::FastDistanceSquared(Walls[p].Start, Walls[p].End, Wall.Start) < 1.0) Out.SMin = HalfT;
			if (TSegment2<double>::FastDistanceSquared(Walls[p].Start, Walls[p].End, Wall.End) < 1.0) Out.SMax = Len - HalfT;
		}
		if (Out.SMax - Out.SMin <= 1.0) return false;

		Out.DoorH = FMath::Min(Wall.DoorHeight, Out.WallH - 10.0);
		const double HalfDoorW = Wall.DoorWidth * 0.5;
		Out.D0 = FMath::Clamp(Wall.DoorDist - HalfDoorW, Out.SMin, Out.SMax);
		Out.D1 = FMath::Clamp(Wall.DoorDist + HalfDoorW, Out.SMin, Out.SMax);
		Out.bHasDoorway = Wall.DoorDist >= 0.0 && Out.D1 - Out.D0 > 1.0 && Out.DoorH > 10.0;
		return true;
	}
}

void ABuilding::SpawnAttachmentsAt(
	const TArray<FAttachment>& Attachments,
	const FVector& LocalLocation,
	double TangentAngleDeg,
	double SegmentWidth,
	double SegmentHeight,
	double HoleHeight,
	double HoleDistanceToFloor,
	double WallThickness,
	double ExteriorFaceOffset,
	double SplineStartDistance,
	double ZOffset,
	TMap<UStaticMesh*, TArray<FTransform>>& OutBatchedISM)
{
	const FQuat LocalRotation(FVector::UpVector, FMath::DegreesToRadians(TangentAngleDeg));
	const FTransform ActorTransform = GetActorTransform();
	const bool bWithoutInside = ResolvedBCfg->GetBuildingGeometry() == EBuildingGeometry::BuildingWithoutInside;

	for (const FAttachment& Attachment : Attachments)
	{
		if (Attachment.Probability == 0 || FMath::RandRange(0.0, 1.0) > Attachment.Probability) continue;

		const double TargetWidth = Attachment.bFitToWallSegmentWidth ? SegmentWidth * Attachment.WidthScale : Attachment.OverrideWidth;
		const double TargetHeight = Attachment.bFitToHoleHeight ? HoleHeight : (Attachment.bFitToWallSegmentHeight ? SegmentHeight : Attachment.OverrideHeight);
		const double TargetThickness = Attachment.bFitToWallSegmentThickness ? WallThickness : Attachment.OverrideThickness;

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

		auto ComputeBoxTransform = [&](const FVector& Extent, FTransform& OutTransform)
		{
			const FVector Scale(
				GetScale(Attachment.XAxis, 0, Extent),
				GetScale(Attachment.YAxis, 1, Extent),
				GetScale(Attachment.ZAxis, 2, Extent)
			);
			FVector Offset2 = Attachment.AxisOffsetMultiplier;
			Offset2[0] *= GetSize(EAxisKind::Width, Extent);
			Offset2[1] *= GetSize(EAxisKind::Thickness, Extent);
			Offset2[2] *= GetSize(EAxisKind::Height, Extent);
			FVector Offset = Attachment.Offset + Offset2;
			if (Attachment.bAttachToExteriorFace)
			{
				if (!bWithoutInside) Offset.Y -= ExteriorFaceOffset;
			}
			else if (bWithoutInside)
			{
				Offset.Y -= GetSize(EAxisKind::Thickness, Extent) / 2;
			}
			if (Attachment.bAddHoleZOffset) Offset.Z += HoleDistanceToFloor;
			const FVector RotatedOffset = Offset.RotateAngleAxis(TangentAngleDeg, FVector(0, 0, 1));
			OutTransform.SetLocation(ActorTransform.TransformPosition(LocalLocation + RotatedOffset + FVector(0, 0, ZOffset)));
			OutTransform.SetRotation(ActorTransform.GetRotation() * LocalRotation * FQuat(Attachment.ExtraRotation));
			OutTransform.SetScale3D(Scale);
		};

		switch (Attachment.AttachmentKind)
		{
			case EAttachmentKind::InstancedStaticMeshComponent:
			{
				UStaticMesh* Mesh = Cast<UStaticMesh>(FWeightedObject::GetRandomObject(Attachment.MeshSelection));
				if (!IsValid(Mesh)) break;

				FTransform Transform;
				ComputeBoxTransform(Mesh->GetBoundingBox().GetExtent(), Transform);
				OutBatchedISM.FindOrAdd(Mesh).Add(Transform);
				break;
			}
			case EAttachmentKind::SplineMeshComponent:
			{
				if (SplineStartDistance < 0.0) break;
				UStaticMesh* Mesh = Cast<UStaticMesh>(FWeightedObject::GetRandomObject(Attachment.MeshSelection));
				if (!IsValid(Mesh)) break;

				const double Width = TargetWidth > 0 ? TargetWidth : SegmentWidth;
				FVector Offset = Attachment.Offset;
				if (Attachment.bAddHoleZOffset) Offset.Z += HoleDistanceToFloor;
				const FVector SimpleRotatedOffset = Offset.RotateAngleAxis(TangentAngleDeg, FVector(0, 0, 1));
				AddSplineMesh(
					Mesh, SplineStartDistance, Width, TargetThickness, TargetHeight,
					SimpleRotatedOffset + FVector(0, 0, MinHeightLocal + ZOffset), Attachment.SplineMeshAxis
				);
				break;
			}
			case EAttachmentKind::Actor:
			{
				if (!IsValid(Attachment.ActorClass)) break;

				FActorSpawnParameters SpawnParams;
				SpawnParams.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
				AActor* NewActor = GetWorld()->SpawnActor<AActor>(Attachment.ActorClass, FTransform::Identity, SpawnParams);
				if (!IsValid(NewActor)) break;

				FBox Box(ForceInit);
				NewActor->ForEachComponent<UPrimitiveComponent>(false, [&Box](UPrimitiveComponent* Comp)
				{
					if (Comp->IsA<UShapeComponent>()) return;
					Box += Comp->Bounds.GetBox();
				});
				const FVector ActorExtent = Box.IsValid ? Box.GetExtent() : FVector(50);
				NewActor->AttachToComponent(RootComponent, FAttachmentTransformRules::KeepRelativeTransform);

				FTransform Transform;
				ComputeBoxTransform(ActorExtent, Transform);
				NewActor->SetActorTransform(Transform);
				break;
			}
		}
	}
}

bool ABuilding::AddAttachments(int FloorIndex, ULevelDescription* LevelDescription, double ZOffset, TMap<UStaticMesh*, TArray<FTransform>>& OutBatchedISM)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("AddAttachments");

	const int NumSplinePoints = SplineComponent->GetNumberOfSplinePoints();
	for (int i = 0; i < NumSplinePoints; i++)
	{
		double CurrentDistance = BaseClockwiseSplineComponent->GetDistanceAlongSplineAtSplinePoint(SplineIndexToBaseSplineIndex[i]);
		for (auto& WallSegment : WallSegmentsAtFloorAndSplinePoint[FloorIndex][i])
		{
			const double FinalSegmentLength = WallSegment->bAutoExpand ? FillersSizeAtFloorAndSplinePoint[FloorIndex][i] : WallSegment->SegmentLength;
			if (!WallSegment->Attachments.IsEmpty())
			{
				const FVector LocalLocation = BaseClockwiseSplineComponent->GetLocationAtDistanceAlongSpline(CurrentDistance, ESplineCoordinateSpace::Local);
				const FVector LocalTangent = BaseClockwiseSplineComponent->GetTangentAtDistanceAlongSpline(CurrentDistance, ESplineCoordinateSpace::Local);
				const double TangentAngle = FMath::RadiansToDegrees(FMath::Atan2(LocalTangent.Y, LocalTangent.X));
				const double ExtThick = WallSegment->bOverrideWallThickness ? WallSegment->ExternalWallThickness : ResolvedBCfg->ExternalWallThickness;
				const double IntThick = WallSegment->bOverrideWallThickness ? WallSegment->InternalWallThickness : ResolvedBCfg->InternalWallThickness;
				SpawnAttachmentsAt(
					WallSegment->Attachments, LocalLocation, TangentAngle,
					FinalSegmentLength, LevelDescription->LevelHeight, WallSegment->HoleHeight, WallSegment->HoleDistanceToFloor,
					ExtThick + IntThick, ExtThick, CurrentDistance, ZOffset, OutBatchedISM
				);
			}
			CurrentDistance += FinalSegmentLength;
		}
	}

	return true;
}
	
bool ABuilding::AddAttachments()
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("AddAttachments");

	double CurrentHeight = EffectiveExtraWallBottom;
	TMap<UStaticMesh*, TArray<FTransform>> BatchedISM;

	int NumFloors = ExpandedLevelDescriptionsKeys.Num();
	const bool bPitched = HasPitchedCeiling(ResolvedBCfg);
	const double PartThickness = FMath::Max(10.0, ResolvedBCfg->InternalWallThickness);
	const double PartHalfT = PartThickness * 0.5;
	for (int FloorIndex = 0; FloorIndex < NumFloors; FloorIndex++)
	{
		auto &LevelDescriptionKey = ExpandedLevelDescriptionsKeys[FloorIndex];

		if (!ResolvedBCfg->RequireLevel(LevelDescriptionKey)) return false;

		ULevelDescription *LevelDescription = ResolvedBCfg->GetLevel(LevelDescriptionKey);

		if (!AddAttachments(FloorIndex, LevelDescription, CurrentHeight, BatchedISM)) return false;

		if (FloorSubdivisions.IsValidIndex(FloorIndex))
		{
			const TArray<FInteriorPartitionWall>& Walls = FloorSubdivisions[FloorIndex].Walls;
			for (int32 w = 0; w < Walls.Num(); w++)
			{
				const FInteriorPartitionWall& Wall = Walls[w];
				if (!Wall.bSpawnDoor || !PreparedRoomPresets.IsValidIndex(Wall.DoorPresetIndex)) continue;
				const UInteriorPreset* Preset = PreparedRoomPresets[Wall.DoorPresetIndex];
				if (!IsValid(Preset) || Preset->DoorAttachments.IsEmpty()) continue;

				FInteriorDoorwayGeometry Geom;
				if (!ComputeInteriorWallAndDoorway(ResolvedBCfg, LevelDescription, FloorIndex, NumFloors, bPitched, PartHalfT, Walls, w, Geom) || !Geom.bHasDoorway) continue;

				const FVector2D DoorStart = Wall.Start + Geom.Dir * Geom.D0;
				const double TangentAngle = FMath::RadiansToDegrees(FMath::Atan2(Geom.Dir.Y, Geom.Dir.X));
				SpawnAttachmentsAt(
					Preset->DoorAttachments,
					FVector(DoorStart.X, DoorStart.Y, MinHeightLocal + Geom.BotOff),
					TangentAngle,
					Geom.D1 - Geom.D0,
					Geom.WallH,
					Geom.DoorH,
					0.0,
					PartThickness,
					PartHalfT,
					-1.0,
					CurrentHeight,
					BatchedISM
				);
			}
		}

		CurrentHeight += LevelDescription->LevelHeight;
	}

	for (TPair<UStaticMesh*, TArray<FTransform>>& Pair : BatchedISM)
	{
		if (Pair.Value.IsEmpty()) continue;
		UInstancedStaticMeshComponent* ISM = GetOrCreateISM(Pair.Key);
		if (!ISM)
		{
			UE_LOG(LogBuildingsFromSplines, Error, TEXT("Could not create ISM for window meshes"));
			return false;
		}
		ISM->AddInstances(Pair.Value, false, true);
	}

	return true;
}

UInstancedStaticMeshComponent* ABuilding::GetOrCreateISM(UStaticMesh* Mesh, bool bInterior, bool bBlocksPawn)
{
	if (!IsValid(Mesh)) return nullptr;
	if (bInterior)
	{
		if (TWeakObjectPtr<UInstancedStaticMeshComponent>* Found = InteriorMeshToISM.Find({ Mesh, bBlocksPawn }))
		{
			if (UInstancedStaticMeshComponent* Existing = Found->Get()) return Existing;
		}
	}
	else if (TWeakObjectPtr<UInstancedStaticMeshComponent>* Found = MeshToISM.Find(Mesh))
	{
		if (UInstancedStaticMeshComponent* Existing = Found->Get()) return Existing;
	}

	UInstancedStaticMeshComponent* ISM = NewObject<UInstancedStaticMeshComponent>(RootComponent);
	ISM->SetStaticMesh(Mesh);
	ISM->SetCanEverAffectNavigation(false);
	ISM->ComponentTags.AddUnique(ULCBlueprintLibrary::NoPushComponentTag);
	if (bInterior)
	{
		const int32 CullDistance = IsValid(ResolvedBCfg) ? FMath::Max(0, ResolvedBCfg->InteriorCullDistance) : 4000;
		const bool bCastShadow = IsValid(ResolvedBCfg) ? ResolvedBCfg->bInteriorCastShadow : false;
		const bool bReceiveDecals = IsValid(ResolvedBCfg) ? ResolvedBCfg->bBuildingReceiveDecals : true;
		ConfigureInteriorMeshComponent(*ISM, CullDistance, bCastShadow, bReceiveDecals, bBlocksPawn);
		ISM->SetCullDistances(0, CullDistance);
	}
	ISM->AttachToComponent(RootComponent, FAttachmentTransformRules::KeepRelativeTransform);
	ISM->CreationMethod = EComponentCreationMethod::UserConstructionScript;
	ISM->RegisterComponent();
	AddInstanceComponent(ISM);
	if (bInterior) InteriorMeshToISM.Add({ Mesh, bBlocksPawn }, ISM);
	else MeshToISM.Add(Mesh, ISM);
	InstancedStaticMeshComponents.Add(ISM);
	return ISM;
}

void ABuilding::DestroySpawnedInteriorActors()
{
	for (const TWeakObjectPtr<AActor>& WeakActor : SpawnedInteriorActors)
	{
		if (AActor* Actor = WeakActor.Get())
		{
			Actor->Destroy();
		}
	}
	SpawnedInteriorActors.Empty();
}

bool ABuilding::HasInteriorRules() const
{
	if (!IsValid(ResolvedBCfg) || ResolvedBCfg->GetBuildingGeometry() != EBuildingGeometry::BuildingWithFloorsAndEmptyInside) return false;
	if (!IsValid(BaseClockwiseSplineComponent) || BaseVertices2D.Num() < 3) return false;
	if (ExpandedLevelDescriptionsKeys.IsEmpty()) return ResolvedBCfg->HasInteriorObjects();
	for (const FString& LevelKey : ExpandedLevelDescriptionsKeys)
	{
		if (!ResolvedBCfg->HasLevel(LevelKey)) continue;
		const ULevelDescription* Level = ResolvedBCfg->GetLevel(LevelKey);
		if (!IsValid(Level)) continue;
		for (const FRoomRequirement& Room : Level->InteriorRooms)
		{
			const UInteriorPreset* Preset = Room.GetPreset();
			if (IsValid(Preset) && Room.MaxCount != 0 && !Preset->InteriorObjects.IsEmpty()) return true;
		}
	}
	return false;
}

void ABuilding::BuildFloorInputs(TArray<FInteriorFloorInput>& OutFloors) const
{
	OutFloors.Reset();
	if (!IsValid(ResolvedBCfg) || !IsValid(BaseClockwiseSplineComponent) || BaseVertices2D.Num() < 3) return;

	const FPolygon2d BasePoly(BaseVertices2D);
	const FTransform LocalToWorld = BaseClockwiseSplineComponent->GetComponentTransform();
	const int32 NumFloors = ExpandedLevelDescriptionsKeys.Num();
	const bool bHasPitchedCeilingConfig = HasPitchedCeiling(ResolvedBCfg);

	ForEachLevelFloor(ResolvedBCfg, [&](int32 FloorIndex, ULevelDescription* LevelDescription, double ZOffset)
	{
		FInteriorFloorInput FloorInput;
		FloorInput.FloorIndex = FloorIndex;
		const double FloorBaseZ = MinHeightLocal + ZOffset;
		FloorInput.FloorTopZ = FloorBaseZ + (ResolvedBCfg->bBuildFloorTiles ? LevelDescription->FloorThickness : 0.0);
		const bool bTopFloor = (FloorIndex == NumFloors - 1);
		const bool bHasPitchedCeiling = bHasPitchedCeilingConfig && LevelDescription->FloorThickness > 0.0;
		FloorInput.CeilingZ = FloorBaseZ + LevelDescription->LevelHeight - (bTopFloor && bHasPitchedCeiling ? LevelDescription->FloorThickness : 0.0);
		FloorInput.bHasCeiling = bTopFloor
			? (ResolvedBCfg->RoofKind == ERoofKind::Flat || bHasPitchedCeiling)
			: ResolvedBCfg->bBuildFloorTiles;

		bool bHasExplicitDoors = false;
		ForEachFloorHole(FloorIndex, [&](const UWallSegment& Segment, const FString&, double, double)
		{
			if (Segment.bIsDoor) bHasExplicitDoors = true;
		});

		ForEachFloorHole(FloorIndex, [&](const UWallSegment& Segment, const FString&, double StartDistance, double SegLen)
		{
			const double MidDist = StartDistance + SegLen * 0.5;
			const FVector2D MidPos(BaseClockwiseSplineComponent->GetLocationAtDistanceAlongSpline(MidDist, ESplineCoordinateSpace::Local));
			const FVector2D Dir = FVector2D(BaseClockwiseSplineComponent->GetTangentAtDistanceAlongSpline(MidDist, ESplineCoordinateSpace::Local)).GetSafeNormal();
			FVector2D Inward(-Dir.Y, Dir.X);
			if (!BasePoly.Contains(MidPos + Inward * BuildingInterior::InwardProbeDistanceCm)) Inward = -Inward;

			if (ExteriorDoorStairs::IsDoorSegment(Segment, bHasExplicitDoors))
			{
				const double DoorYaw = FMath::RadiansToDegrees(FMath::Atan2(Inward.Y, Inward.X));
				const double DoorHalfDepth = FMath::Max(0.0, ResolvedBCfg->DoorKeepoutHalfDepth);
				const double DoorSideMargin = FMath::Max(0.0, ResolvedBCfg->DoorKeepoutSideMargin);
				FloorInput.Keepouts.Add(BuildingInterior::MakeOrientedRect(
					MidPos + Inward * DoorHalfDepth,
					DoorYaw,
					DoorHalfDepth,
					SegLen * 0.5 + DoorSideMargin));
			}
			else
			{
				const FVector2D StartPos(BaseClockwiseSplineComponent->GetLocationAtDistanceAlongSpline(StartDistance, ESplineCoordinateSpace::Local));
				const FVector2D EndPos(BaseClockwiseSplineComponent->GetLocationAtDistanceAlongSpline(StartDistance + SegLen, ESplineCoordinateSpace::Local));
				FVector2D SegDir = (EndPos - StartPos).GetSafeNormal(1e-4);
				if (SegDir.IsNearlyZero()) SegDir = Dir;
				const FVector2D InnerOffset = Inward * FMath::Max(0.0, ResolvedBCfg->InternalWallThickness);
				const double WinMargin = FMath::Max(0.0, ResolvedBCfg->WindowKeepoutMargin);
				FloorInput.Windows.Add({ StartPos + InnerOffset - SegDir * WinMargin, EndPos + InnerOffset + SegDir * WinMargin });
			}
		});

		if (NeedsStairs() && IsValid(StairsHandle))
		{
			const FVector Start = LocalToWorld.InverseTransformPosition(StairsHandle->GetComponentLocation());
			const double StairYaw = LocalToWorld.InverseTransformRotation(StairsHandle->GetComponentQuat()).Rotator().Yaw;
			const double StairRad = FMath::DegreesToRadians(StairYaw);
			const FVector2D StairDir(FMath::Cos(StairRad), FMath::Sin(StairRad));
			const int32 NumRisers = FMath::Max(2, FMath::CeilToInt(LevelDescription->LevelHeight / FMath::Max(1.0, ResolvedBCfg->StairsMaxRiser)));
			const double StairRun = ResolvedBCfg->StairsTreadDepth * NumRisers;
			const double Clearance = ResolvedBCfg->StairsEntryClearance;
			const double TotalLen = StairRun + Clearance * 2.0;
			const FVector2D StairCenter = FVector2D(Start) + StairDir * (StairRun * 0.5);
			FloorInput.Keepouts.Add(BuildingInterior::MakeOrientedRect(
				StairCenter,
				StairYaw,
				TotalLen * 0.5,
				ResolvedBCfg->StairsWidth * 0.5 + FMath::Max(0.0, ResolvedBCfg->StairKeepoutSideMargin)));
		}

		OutFloors.Add(MoveTemp(FloorInput));
	});
}

void ABuilding::ResetRoomSubdivision(bool bKeepWalls)
{
	PreparedRoomPresets.Empty();
	PreparedFloors.Empty();
	if (bKeepWalls)
	{
		for (FFloorSubdivision& Sub : FloorSubdivisions) Sub.Cells.Empty();
	}
	else
	{
		FloorSubdivisions.Empty();
	}
}

void ABuilding::PrepareRoomSubdivision()
{
	ResetRoomSubdivision();
	if (!IsValid(ResolvedBCfg) || ResolvedBCfg->GetBuildingGeometry() != EBuildingGeometry::BuildingWithFloorsAndEmptyInside) return;
	if (!IsValid(SplineComponent) || !SplineComponent->IsClosedLoop() || BaseVertices2D.Num() < 3) return;

	TArray<TArray<FPreparedRoomRequirement>> FloorRooms;
	ForEachLevelFloor(ResolvedBCfg, [&](int32, ULevelDescription* LevelDescription, double)
	{
		TArray<FPreparedRoomRequirement>& Dst = FloorRooms.AddDefaulted_GetRef();
		if (!IsValid(LevelDescription)) return;
		for (const FRoomRequirement& Req : LevelDescription->InteriorRooms)
		{
			UInteriorPreset* Preset = Req.GetPreset();
			if (!IsValid(Preset) || Req.MaxCount == 0 || Req.MinArea <= 0.0) continue;
			FPreparedRoomRequirement Copy;
			Copy.PresetIndex = PreparedRoomPresets.AddUnique(Preset);
			Copy.MinCount = Req.MinCount;
			Copy.MaxCount = Req.MaxCount;
			Copy.Weight = Req.Weight;
			Copy.MinArea = Req.MinArea;
			Copy.MaxArea = Req.MaxArea;
			Copy.NoWallChance = Req.NoWallChance;
			Copy.DoorProbability = Preset->DoorProbability;
			Copy.DoorWidth = Preset->DoorWidth;
			Copy.DoorHeight = Preset->DoorHeight;
			Copy.bHasDoorAttachments = !Preset->DoorAttachments.IsEmpty();
			Dst.Add(MoveTemp(Copy));
		}
	});
	if (PreparedRoomPresets.IsEmpty()) return;

	int32 FloorIdx = 0;
	ForEachLevelFloor(ResolvedBCfg, [&](int32, ULevelDescription* LevelDescription, double)
	{
		if (!FloorRooms.IsValidIndex(FloorIdx)) return;
		TArray<FPreparedRoomRequirement>& Dst = FloorRooms[FloorIdx++];
		if (!IsValid(LevelDescription)) return;
		int32 DstIdx = 0;
		for (const FRoomRequirement& Req : LevelDescription->InteriorRooms)
		{
			UInteriorPreset* Preset = Req.GetPreset();
			if (!IsValid(Preset) || Req.MaxCount == 0 || Req.MinArea <= 0.0) continue;
			if (!Dst.IsValidIndex(DstIdx)) break;
			FPreparedRoomRequirement& Entry = Dst[DstIdx++];
			for (const TObjectPtr<UInteriorPreset>& Partner : Req.NoWallWith)
			{
				if (UInteriorPreset* ResolvedPartner = AssetLink::Resolve(Partner.Get()); IsValid(ResolvedPartner))
				{
					const int32 PartnerIdx = PreparedRoomPresets.IndexOfByKey(ResolvedPartner);
					if (PartnerIdx != INDEX_NONE) Entry.NoWallPresetIndices.AddUnique(PartnerIdx);
				}
			}
		}
	});

	BuildFloorInputs(PreparedFloors);
	for (int32 i = 0; i < PreparedFloors.Num() && i < FloorRooms.Num(); i++)
	{
		PreparedFloors[i].Rooms = MoveTemp(FloorRooms[i]);
	}
}

void ABuilding::AppendInteriorPartitionWalls(UDynamicMesh* TargetMesh)
{
	FloorSubdivisions.Empty();
	if (PreparedRoomPresets.IsEmpty() || PreparedFloors.IsEmpty() || !IsValid(ResolvedBCfg)) return;

	const TArray<FVector2D>* InnerPtr = InternalWallPolygons.Find(ResolvedBCfg->InternalWallThickness);
	const TArray<FVector2D>& InnerVerts = (InnerPtr && InnerPtr->Num() >= 3) ? *InnerPtr : BaseVertices2D;
	const double Thickness = FMath::Max(10.0, ResolvedBCfg->InternalWallThickness);
	const double HalfT = Thickness * 0.5;
	BuildingInterior::SubdivideFloors(InnerVerts, PreparedFloors, Thickness, RandomSeed ^ 0x3C91B7, FloorSubdivisions);
	if (FloorSubdivisions.IsEmpty()) return;

	const int32 NumFloors = ExpandedLevelDescriptionsKeys.Num();
	const int32 MatID = ResolvedBCfg->ResolveMaterial(ResolvedBCfg->InteriorMaterialExpr);
	const bool bPitched = HasPitchedCeiling(ResolvedBCfg);
	UDynamicMesh* WallMesh = AcquireScratchMesh();

	ForEachLevelFloor(ResolvedBCfg, [&](int32 FloorIndex, ULevelDescription* Level, double ZOffset)
	{
		if (!FloorSubdivisions.IsValidIndex(FloorIndex) || FloorSubdivisions[FloorIndex].Walls.IsEmpty()) return;
		const TArray<FInteriorPartitionWall>& Walls = FloorSubdivisions[FloorIndex].Walls;
		for (int32 w = 0; w < Walls.Num(); w++)
		{
			FInteriorDoorwayGeometry Geom;
			if (!ComputeInteriorWallAndDoorway(ResolvedBCfg, Level, FloorIndex, NumFloors, bPitched, HalfT, Walls, w, Geom)) continue;

			const FInteriorPartitionWall& Wall = Walls[w];
			const double ZBot = MinHeightLocal + ZOffset + Geom.BotOff;
			const auto EmitBox = [&](double S0, double S1, double SZ, double SH)
			{
				if (S1 - S0 <= 1.0 || SH <= 0.5) return;
				const FVector2D A = Wall.Start + Geom.Dir * S0;
				const FVector2D B = Wall.Start + Geom.Dir * S1;
				WallMesh->Reset();
				UGeometryScriptLibrary_MeshPrimitiveFunctions::AppendSimpleExtrudePolygon(
					WallMesh, FGeometryScriptPrimitiveOptions(), FTransform(FVector(0, 0, SZ)),
					{ A - Geom.Normal * HalfT, B - Geom.Normal * HalfT, B + Geom.Normal * HalfT, A + Geom.Normal * HalfT }, SH);
				UGeometryScriptLibrary_MeshMaterialFunctions::RemapMaterialIDs(WallMesh, 0, MatID);
				ProjectWallUVs(WallMesh, Geom.Dir);
				UGeometryScriptLibrary_MeshBasicEditFunctions::AppendMesh(TargetMesh, WallMesh, FTransform(), true);
			};

			if (Geom.bHasDoorway)
			{
				EmitBox(Geom.SMin, Geom.D0, ZBot, Geom.WallH);
				EmitBox(Geom.D0, Geom.D1, ZBot + Geom.DoorH, Geom.WallH - Geom.DoorH);
				EmitBox(Geom.D1, Geom.SMax, ZBot, Geom.WallH);
			}
			else
			{
				EmitBox(Geom.SMin, Geom.SMax, ZBot, Geom.WallH);
			}
		}
	});
	ReleaseScratchMesh(WallMesh);
}

void ABuilding::PrepareInteriorInput()
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("PrepareInteriorInput");
	PreparedInteriorInput.Reset();
	PreparedInteriorAssets.Empty();
	ComputedInteriorPlacements.Empty();
	bInteriorPlacementsComputed = false;
	if (!HasInteriorRules()) return;

	PreparedInteriorInput.RandomSeed = RandomSeed ^ 0x5A17C3;
	PreparedInteriorInput.PartitionHalfThickness = FMath::Max(10.0, IsValid(ResolvedBCfg) ? ResolvedBCfg->InternalWallThickness : 10.0) * 0.5;

	if (PreparedRoomPresets.IsEmpty()) return;

	PreparedInteriorInput.RoomRules.SetNum(PreparedRoomPresets.Num());
	TArray<FInteriorObject> Objs;
	TArray<TObjectPtr<UObject>> Assets;
	for (int32 i = 0; i < PreparedRoomPresets.Num(); i++)
	{
		if (!IsValid(PreparedRoomPresets[i])) continue;
		Objs.Reset();
		Assets.Reset();
		PreparedRoomPresets[i]->CollectInteriorObjects(Objs);
		BuildingInterior::ResolveInteriorRules(Objs, PreparedInteriorInput.RoomRules[i], Assets);
		for (const TObjectPtr<UObject>& A : Assets) PreparedInteriorAssets.AddUnique(A);
	}
	PreparedInteriorInput.Floors = PreparedFloors;
	PreparedInteriorInput.Subdivisions = FloorSubdivisions;
}

void ABuilding::ClearInteriorBuildData()
{
	ComputedInteriorPlacements.Empty();
	PreparedInteriorInput.Reset();
	PreparedInteriorAssets.Empty();
	bInteriorPlacementsComputed = false;
}

int32 ABuilding::GetInteriorSpawnDistance() const
{
	return IsValid(ResolvedBCfg) ? FMath::Max(0, ResolvedBCfg->InteriorSpawnDistance) : 8000;
}

int32 ABuilding::GetInteriorDespawnDistance() const
{
	return IsValid(ResolvedBCfg) ? FMath::Max(0, ResolvedBCfg->InteriorDespawnDistance) : 12000;
}

FBox ABuilding::GetInteriorBounds() const
{
	if (IsValid(DynamicMeshComponent) && DynamicMeshComponent->Bounds.BoxExtent.SizeSquared() > 1.0)
	{
		return DynamicMeshComponent->Bounds.GetBox();
	}
	if (IsValid(StaticMeshComponent) && StaticMeshComponent->Bounds.BoxExtent.SizeSquared() > 1.0)
	{
		return StaticMeshComponent->Bounds.GetBox();
	}
	return FBox::BuildAABB(GetActorLocation(), FVector(500.0));
}

void ABuilding::DestroyInteriorVisuals()
{
	DestroySpawnedInteriorActors();

	for (const TPair<TPair<UStaticMesh*, bool>, TWeakObjectPtr<UInstancedStaticMeshComponent>>& Pair : InteriorMeshToISM)
	{
		if (UInstancedStaticMeshComponent* ISM = Pair.Value.Get())
		{
			InstancedStaticMeshComponents.Remove(ISM);
			RemoveInstanceComponent(ISM);
			ISM->DestroyComponent();
		}
	}
	InteriorMeshToISM.Empty();

	for (const TSoftObjectPtr<UStaticMeshComponent>& SoftSMC : InteriorStaticMeshComponents)
	{
		if (UStaticMeshComponent* SMC = SoftSMC.Get())
		{
			RemoveInstanceComponent(SMC);
			SMC->DestroyComponent();
		}
	}
	InteriorStaticMeshComponents.Empty();
}

void ABuilding::LockInteriors()
{
	bInteriorLocked = true;
	if (InteriorState == EBuildingInteriorState::Materialized)
	{
		ClearInteriorBuildData();
		ResetRoomSubdivision(true);
	}
}

void ABuilding::AbortInteriorMaterialization()
{
	InteriorGeneration++;
	DestroyInteriorVisuals();
	InteriorState = HasInteriorRules() ? EBuildingInteriorState::Deferred : EBuildingInteriorState::None;
}

bool ABuilding::MaterializeComputedInteriors(uint32 Gen, bool bImmediate)
{
	TArray<TFunction<bool(ABuilding&)>> Steps;
	CollectInteriorSpawnSteps(Steps, bInteriorLocked);
	if (Steps.IsEmpty())
	{
		InteriorState = EBuildingInteriorState::None;
		ClearInteriorBuildData();
		return false;
	}

	Steps.Add([](ABuilding& Building)
	{
		if (!Building.bPrepared) return false;
		Building.InteriorState = EBuildingInteriorState::Materialized;
		if (Building.bInteriorLocked)
		{
			Building.ClearInteriorBuildData();
			Building.ResetRoomSubdivision(true);
		}
		Building.OnInteriorsMaterialized.Broadcast(&Building);
		return true;
	});

	if (bImmediate)
	{
		for (TFunction<bool(ABuilding&)>& Step : Steps)
		{
			if (!bPrepared || InteriorGeneration != Gen || !Step(*this))
			{
				AbortInteriorMaterialization();
				return false;
			}
		}
		return true;
	}

	InteriorState = EBuildingInteriorState::Materializing;
	TWeakObjectPtr<ABuilding> WeakThis(this);
	TSharedPtr<uint8, ESPMode::ThreadSafe> DropGuard = MakeShareable(new uint8(0), [WeakThis, Gen](uint8* Ptr)
	{
		delete Ptr;
		auto AbortIfStuck = [WeakThis, Gen]()
		{
			if (ABuilding* B = WeakThis.Get(); B && B->bPrepared && B->InteriorGeneration == Gen && B->InteriorState == EBuildingInteriorState::Materializing)
				B->AbortInteriorMaterialization();
		};
		if (IsInGameThread()) AbortIfStuck();
		else if (!IsEngineExitRequested()) AsyncTask(ENamedThreads::GameThread, MoveTemp(AbortIfStuck));
	});
	for (TFunction<bool(ABuilding&)>& Step : Steps)
	{
		Concurrency::RunOnGameThreadThrottled([WeakThis, Gen, DropGuard, Step = MoveTemp(Step)]()
		{
			ABuilding* Building = WeakThis.Get();
			if (!Building || !Building->bPrepared || Building->InteriorGeneration != Gen) return;
			if (!Step(*Building)) Building->AbortInteriorMaterialization();
		});
	}
	return true;
}

bool ABuilding::RequestMaterializeInteriors(bool bImmediate)
{
	check(IsInGameThread());
	if (!bPrepared || IsActorBeingDestroyed()) return false;
	if (InteriorState == EBuildingInteriorState::Materialized) return true;
	if (InteriorState == EBuildingInteriorState::None) return false;
	if (!bImmediate && InteriorState == EBuildingInteriorState::Materializing) return true;
	if (InteriorState == EBuildingInteriorState::Materializing) DestroyInteriorVisuals();

	const uint32 Gen = ++InteriorGeneration;

	if (!bInteriorPlacementsComputed)
	{
		PrepareInteriorInput();
		if (!PreparedInteriorInput.HasAnyRules())
		{
			InteriorState = EBuildingInteriorState::None;
			ClearInteriorBuildData();
			return false;
		}

		const TArray<FVector2D>* InnerVertsPtr = IsValid(ResolvedBCfg) ? InternalWallPolygons.Find(ResolvedBCfg->InternalWallThickness) : nullptr;
		TArray<FVector2D> InnerVerts = (InnerVertsPtr && InnerVertsPtr->Num() >= 3) ? *InnerVertsPtr : BaseVertices2D;
		FInteriorPlanInput PlanInput = MoveTemp(PreparedInteriorInput);
		PreparedInteriorInput.Reset();

		if (bImmediate)
		{
			BuildingInterior::BuildInteriorPlacements(InnerVerts, PlanInput, ComputedInteriorPlacements);
			bInteriorPlacementsComputed = true;
		}
		else
		{
			InteriorState = EBuildingInteriorState::Materializing;
			TWeakObjectPtr<ABuilding> WeakThis(this);
			TSharedPtr<bool, ESPMode::ThreadSafe> HandedOff = MakeShareable(new bool(false), [WeakThis, Gen](bool* bDone)
			{
				const bool bHandedOff = *bDone;
				delete bDone;
				if (bHandedOff || IsEngineExitRequested()) return;
				auto AbortIfStuck = [WeakThis, Gen]()
				{
					if (ABuilding* B = WeakThis.Get(); B && B->bPrepared && B->InteriorGeneration == Gen && B->InteriorState == EBuildingInteriorState::Materializing)
						B->AbortInteriorMaterialization();
				};
				if (IsInGameThread()) AbortIfStuck();
				else AsyncTask(ENamedThreads::GameThread, MoveTemp(AbortIfStuck));
			});
			Async(EAsyncExecution::ThreadPool, [WeakThis, Gen, HandedOff, InnerVerts = MoveTemp(InnerVerts), PlanInput = MoveTemp(PlanInput)]()
			{
				if (IsEngineExitRequested()) return;
				TSharedRef<TArray<FInteriorPlacement>, ESPMode::ThreadSafe> Built = MakeShared<TArray<FInteriorPlacement>, ESPMode::ThreadSafe>();
				BuildingInterior::BuildInteriorPlacements(InnerVerts, PlanInput, *Built);
				if (IsEngineExitRequested()) return;
				Concurrency::RunOnGameThreadThrottled([WeakThis, Gen, HandedOff, Built]()
				{
					ABuilding* Building = WeakThis.Get();
					if (!Building || !Building->bPrepared || Building->InteriorGeneration != Gen) return;
					*HandedOff = true;
					Building->ComputedInteriorPlacements = MoveTemp(*Built);
					Building->bInteriorPlacementsComputed = true;
					Building->MaterializeComputedInteriors(Gen, false);
				});
			});
			return true;
		}
	}

	return MaterializeComputedInteriors(Gen, bImmediate);
}

bool ABuilding::DespawnInteriors()
{
	check(IsInGameThread());
	if (bInteriorLocked || !bPrepared) return false;
	if (InteriorState != EBuildingInteriorState::Materialized && InteriorState != EBuildingInteriorState::Materializing) return false;

	InteriorGeneration++;
	DestroyInteriorVisuals();
	InteriorState = HasInteriorRules() ? EBuildingInteriorState::Deferred : EBuildingInteriorState::None;
	OnInteriorsDespawned.Broadcast(this);
	return true;
}

void ABuilding::CollectInteriorSpawnSteps(TArray<TFunction<bool(ABuilding&)>>& OutSteps, bool bClearPlacementsAfter)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("CollectInteriorSpawnSteps");
	DestroyInteriorVisuals();

	if (ComputedInteriorPlacements.IsEmpty() || !GetWorld() || !IsValid(BaseClockwiseSplineComponent))
	{
		if (bClearPlacementsAfter) ClearInteriorBuildData();
		return;
	}

	const FTransform LocalToWorld = BaseClockwiseSplineComponent->GetComponentTransform();
	const int32 CullDistance = IsValid(ResolvedBCfg) ? FMath::Max(0, ResolvedBCfg->InteriorCullDistance) : 4000;
	const bool bCastShadow = IsValid(ResolvedBCfg) ? ResolvedBCfg->bInteriorCastShadow : false;
	const bool bReceiveDecals = IsValid(ResolvedBCfg) ? ResolvedBCfg->bBuildingReceiveDecals : true;

	const auto CanUseInstancedStaticMesh = [](const UStaticMesh* Mesh) -> bool
	{
		if (!IsValid(Mesh)) return false;
		for (const FStaticMaterial& Slot : Mesh->GetStaticMaterials())
		{
			if (const UMaterialInterface* Mat = Slot.MaterialInterface)
			{
				const UMaterial* BaseMat = Mat->GetMaterial();
				if (!BaseMat || !BaseMat->GetUsageByFlag(MATUSAGE_InstancedStaticMeshes)) return false;
			}
		}
		return true;
	};

	TMap<TPair<UStaticMesh*, bool>, TArray<FTransform>> BatchedInstances;
	TArray<FInteriorPlacement> ActorPlacements;
	for (const FInteriorPlacement& Placement : ComputedInteriorPlacements)
	{
		const FTransform WorldT = Placement.LocalTransform * LocalToWorld;
		if (IsValid(Placement.Mesh))
		{
			BatchedInstances.FindOrAdd({ Placement.Mesh, Placement.bBlocksPawn }).Add(WorldT);
		}
		else if (IsValid(Placement.ActorClass))
		{
			ActorPlacements.Add({ WorldT, nullptr, Placement.ActorClass, Placement.Scale, Placement.bBlocksPawn });
		}
	}

	for (TPair<TPair<UStaticMesh*, bool>, TArray<FTransform>>& Pair : BatchedInstances)
	{
		UStaticMesh* Mesh = Pair.Key.Key;
		const bool bBlocksPawn = Pair.Key.Value;
		TWeakObjectPtr<UStaticMesh> WeakMesh(Mesh);
		if (CanUseInstancedStaticMesh(Mesh))
		{
			OutSteps.Add([WeakMesh, bBlocksPawn, Transforms = MoveTemp(Pair.Value)](ABuilding& Building)
			{
				TRACE_CPUPROFILER_EVENT_SCOPE_STR("SpawnInteriorISM");
				if (!Building.bPrepared) return false;
				if (UStaticMesh* ValidMesh = WeakMesh.Get())
				{
					if (!Transforms.IsEmpty())
					{
						if (UInstancedStaticMeshComponent* ISM = Building.GetOrCreateISM(ValidMesh, true, bBlocksPawn))
						{
							ISM->AddInstances(Transforms, false, true);
						}
					}
				}
				return true;
			});
		}
		else
		{
			for (const FTransform& WorldT : Pair.Value)
			{
				OutSteps.Add([WeakMesh, WorldT, CullDistance, bCastShadow, bReceiveDecals, bBlocksPawn](ABuilding& Building)
				{
					TRACE_CPUPROFILER_EVENT_SCOPE_STR("SpawnInteriorSMC");
					if (!Building.bPrepared || !IsValid(Building.RootComponent)) return false;
					if (UStaticMesh* ValidMesh = WeakMesh.Get())
					{
						UStaticMeshComponent* SMC = NewObject<UStaticMeshComponent>(Building.RootComponent);
						SMC->SetStaticMesh(ValidMesh);
						ConfigureInteriorMeshComponent(*SMC, CullDistance, bCastShadow, bReceiveDecals, bBlocksPawn);
						SMC->AttachToComponent(Building.RootComponent, FAttachmentTransformRules::KeepWorldTransform);
						SMC->SetWorldTransform(WorldT);
						SMC->CreationMethod = EComponentCreationMethod::UserConstructionScript;
						SMC->RegisterComponent();
						Building.AddInstanceComponent(SMC);
						Building.InteriorStaticMeshComponents.Add(SMC);
					}
					return true;
				});
			}
		}
	}

	for (const FInteriorPlacement& ActorPlacement : ActorPlacements)
	{
		TWeakObjectPtr<UClass> WeakActorClass(ActorPlacement.ActorClass);
		const FTransform WorldT = ActorPlacement.LocalTransform;
		const bool bBlocksPawn = ActorPlacement.bBlocksPawn;
		OutSteps.Add([WeakActorClass, WorldT, bBlocksPawn](ABuilding& Building)
		{
			TRACE_CPUPROFILER_EVENT_SCOPE_STR("SpawnInteriorActor");
			UWorld* World = Building.GetWorld();
			if (!Building.bPrepared || !World || !IsValid(Building.RootComponent)) return false;
			if (UClass* ValidActorClass = WeakActorClass.Get())
			{
				FActorSpawnParameters SpawnParams;
				SpawnParams.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
				if (AActor* Spawned = World->SpawnActor<AActor>(ValidActorClass, WorldT, SpawnParams))
				{
					Spawned->Tags.AddUnique(ABuilding::InteriorObjectTag);
					Spawned->ForEachComponent<UPrimitiveComponent>(false, [bBlocksPawn](UPrimitiveComponent* Comp)
					{
						Comp->ComponentTags.AddUnique(ABuilding::InteriorObjectTag);
						Comp->ComponentTags.AddUnique(ULCBlueprintLibrary::NoPushComponentTag);
						if (!bBlocksPawn) Comp->SetCollisionResponseToChannel(ECC_Pawn, ECR_Ignore);
					});
					Spawned->AttachToComponent(Building.RootComponent, FAttachmentTransformRules::KeepWorldTransform);
					Building.SpawnedInteriorActors.Add(Spawned);
				}
			}
			return true;
		});
	}

	if (bClearPlacementsAfter)
	{
		ComputedInteriorPlacements.Empty();
	}
	PreparedInteriorInput.Reset();
}

void ABuilding::AppendBuildingStructure(UDynamicMesh* TargetMesh)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("AppendBuildingStructure");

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
		AppendInteriorPartitionWalls(TargetMesh);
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
	UWorld* World = GetWorld();
	if (!IsValid(World)) return;

	if ((CutoutSelection.ActorSelectionMode == EActorSelectionMode::ActorTag && CutoutSelection.ActorTag.IsNone()) ||
		(CutoutSelection.ActorSelectionMode == EActorSelectionMode::Actor && CutoutSelection.Actor.IsNull()))
	{
		return;
	}

	const FTransform ToLocal = DynamicMeshComponent->GetComponentTransform().Inverse();

	const TArray<AActor*> CutoutActors = CutoutSelection.GetAllActors(World, false);

	for (AActor* Cutout : CutoutActors)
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

void ABuilding::PrepareExteriorDoorStairs()
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("PrepareExteriorDoorStairs");

	PreparedExteriorDoorStairs.Reset();
	if (!IsValid(ResolvedBCfg) || !ResolvedBCfg->bAutoExteriorDoorStairs || ResolvedBCfg->MaxExteriorDoorStairs <= 0) return;
	if (ResolvedBCfg->GetBuildingGeometry() != EBuildingGeometry::BuildingWithFloorsAndEmptyInside) return;
	if (ExpandedLevelDescriptionsKeys.IsEmpty() || BaseVertices2D.Num() < 3) return;
	if (!IsValid(BaseClockwiseSplineComponent) || !IsValid(SplineComponent)) return;

	const double MinDrop = FMath::Max(0.0, ResolvedBCfg->ExteriorDoorStairsMinDrop);
	const double MaxDrop = FMath::Max(MinDrop, ResolvedBCfg->ExteriorDoorStairsMaxDrop);
	if (MaxDrop <= MinDrop) return;

	const FString& Level0Key = ExpandedLevelDescriptionsKeys[0];
	ULevelDescription* Level0 = ResolvedBCfg->HasLevel(Level0Key) ? ResolvedBCfg->GetLevel(Level0Key) : nullptr;
	const double Floor0BaseZ = MinHeightLocal + EffectiveExtraWallBottom;
	const double Floor0TopOffset = (ResolvedBCfg->bBuildFloorTiles && IsValid(Level0)) ? FMath::Max(0.0, Level0->FloorThickness) : 0.0;
	const double MaxRiser = ExteriorDoorStairs::GetMaxRiser(ResolvedBCfg);
	const double TreadDepth = ExteriorDoorStairs::GetTreadDepth(ResolvedBCfg);

	const TPolygon2<double> BasePoly(BaseVertices2D);
	const FTransform SplineRelTransform = SplineComponent->GetRelativeTransform();
	UWorld* World = GetWorld();
	const FTransform ActorTransform = GetActorTransform();

	FLCSurfaceFilter SurfaceFilter;
	UGlobalCoordinates* GlobalCoordinates = nullptr;
	const bool bHasReprojectionSelection =
		ResolvedBCfg->bReprojectSplineOnLandscapeAfterPush ||
		(ResolvedBCfg->ReprojectionActorSelection.ActorSelectionMode == EActorSelectionMode::Actor
			? !ResolvedBCfg->ReprojectionActorSelection.Actor.IsNull()
			: !ResolvedBCfg->ReprojectionActorSelection.ActorTag.IsNone());
	if (IsValid(World) && bHasReprojectionSelection)
	{
		SurfaceFilter = FLCSurfaceFilter::FromSelection(World, ResolvedBCfg->ReprojectionActorSelection, false);
		if (SurfaceFilter.IsValid()) GlobalCoordinates = ALevelCoordinates::GetGlobalCoordinatesFor(this, false);
	}

	FCollisionQueryParams TraceParams(SCENE_QUERY_STAT(ExteriorDoorStairs), true, this);
	FCollisionQueryParams ClearanceParams(SCENE_QUERY_STAT(ExteriorDoorStairsClearance), false, this);

	auto TraceGroundLocalZ = [&](const FVector2D& Point2D, double RefThresholdZ, double& OutLocalZ) -> bool
	{
		if (!IsValid(World)) return false;

		if (SurfaceFilter.IsValid())
		{
			FVector SurfaceWorld;
			const FVector QueryWorld = ActorTransform.TransformPosition(FVector(Point2D.X, Point2D.Y, RefThresholdZ));
			if (!LandscapeUtils::GetSurfaceLocation(World, SurfaceFilter, GlobalCoordinates, QueryWorld, SurfaceWorld, false)) return false;
			const double HitLocalZ = ActorTransform.InverseTransformPosition(SurfaceWorld).Z;
			if (!FMath::IsFinite(HitLocalZ) || HitLocalZ > RefThresholdZ + 10.0) return false;
			OutLocalZ = HitLocalZ;
			return true;
		}

		const FVector StartWorld = ActorTransform.TransformPosition(FVector(Point2D.X, Point2D.Y, RefThresholdZ + 50.0));
		const FVector EndWorld = ActorTransform.TransformPosition(FVector(Point2D.X, Point2D.Y, MinHeightLocal - MaxDrop));
		FCollisionQueryParams LocalParams = TraceParams;
		for (int32 Attempt = 0; Attempt < 4; Attempt++)
		{
			TArray<FHitResult> Hits;
			if (!World->LineTraceMultiByChannel(Hits, StartWorld, EndWorld, ECC_WorldStatic, LocalParams)) return false;
			bool bIgnoredBlocking = false;
			for (const FHitResult& Hit : Hits)
			{
				const AActor* HitActor = Hit.GetActor();
				const UPrimitiveComponent* HitComp = Hit.GetComponent();
				if ((HitActor && HitActor->IsA<ABuilding>()) || (HitComp && (HitComp->IsA<UInstancedStaticMeshComponent>() || HitComp->ComponentHasTag(ULCBlueprintLibrary::NoPushComponentTag))))
				{
					if (Hit.bBlockingHit && HitComp)
					{
						LocalParams.AddIgnoredComponent(HitComp);
						bIgnoredBlocking = true;
					}
					continue;
				}
				const double HitLocalZ = ActorTransform.InverseTransformPosition(Hit.ImpactPoint).Z;
				if (!FMath::IsFinite(HitLocalZ) || HitLocalZ > RefThresholdZ + 10.0) continue;
				OutLocalZ = HitLocalZ;
				return true;
			}
			if (!bIgnoredBlocking) return false;
		}
		return false;
	};

	auto IsFootprintClear = [&](const FVector2D& Origin, const FVector2D& Outward, const FVector2D& Axis, double MinOut, double MaxOut, double MinAxis, double MaxAxis, double GroundZ, double ThresholdZ, int32 NumSteps, TPolygon2<double>& OutPoly) -> bool
	{
		OutPoly = TPolygon2<double>({
			Origin + Outward * MinOut + Axis * MinAxis,
			Origin + Outward * MaxOut + Axis * MinAxis,
			Origin + Outward * MaxOut + Axis * MaxAxis,
			Origin + Outward * MinOut + Axis * MaxAxis
		});
		if (BasePoly.Overlaps(OutPoly)) return false;

		if (IsValid(World))
		{
			const double CheckMinZ = GroundZ - 10.0;
			const double CheckMaxZ = FMath::Max(GroundZ + (ThresholdZ - GroundZ) / NumSteps + 40.0, ThresholdZ + 20.0);
			const FVector2D BoxCenter2D = Origin + Outward * ((MinOut + MaxOut) * 0.5) + Axis * ((MinAxis + MaxAxis) * 0.5);
			const FVector CenterWorld = ActorTransform.TransformPosition(FVector(BoxCenter2D.X, BoxCenter2D.Y, (CheckMinZ + CheckMaxZ) * 0.5));
			const FQuat WorldRot = ActorTransform.GetRotation() * FRotator(0.0, FMath::RadiansToDegrees(FMath::Atan2(Outward.Y, Outward.X)), 0.0).Quaternion();
			const FVector Scale = ActorTransform.GetScale3D().GetAbs();
			const FVector HalfExtent(
				FMath::Max(1.0, (MaxOut - MinOut) * 0.5) * Scale.X,
				FMath::Max(1.0, (MaxAxis - MinAxis) * 0.5) * Scale.Y,
				FMath::Max(1.0, (CheckMaxZ - CheckMinZ) * 0.5) * Scale.Z
			);

			TArray<FOverlapResult> Overlaps;
			World->OverlapMultiByChannel(Overlaps, CenterWorld, WorldRot, ECC_Visibility, FCollisionShape::MakeBox(HalfExtent), ClearanceParams);
			for (const FOverlapResult& Overlap : Overlaps)
			{
				const AActor* HitActor = Overlap.GetActor();
				const UPrimitiveComponent* HitComp = Overlap.GetComponent();
				if (!HitActor || HitActor == this) continue;
				if (HitComp && HitComp->ComponentHasTag(ULCBlueprintLibrary::NoPushComponentTag)) continue;
				if (HitActor->IsA<ABuilding>() || (!ResolvedBCfg->PusherTag.IsNone() && HitActor->ActorHasTag(ResolvedBCfg->PusherTag))) return false;
			}
		}

		return true;
	};

	bool bHasExplicitDoors = false;
	ForEachFloorHole(0, [&](const UWallSegment& Segment, const FString&, double, double)
	{
		if (Segment.bIsDoor) bHasExplicitDoors = true;
	});

	struct FStairCandidate
	{
		FExteriorDoorStairInfo Info;
		TPolygon2<double> Footprint;
	};
	TArray<FStairCandidate> Candidates;

	ForEachFloorHole(0, [&](const UWallSegment& Segment, const FString&, double StartDistance, double SegLen)
	{
		if (!ExteriorDoorStairs::IsDoorSegment(Segment, bHasExplicitDoors)) return;

		const double MidDist = StartDistance + SegLen * 0.5;
		const FVector2D MidPos(BaseClockwiseSplineComponent->GetLocationAtDistanceAlongSpline(MidDist, ESplineCoordinateSpace::Local));
		FVector2D Dir(BaseClockwiseSplineComponent->GetTangentAtDistanceAlongSpline(MidDist, ESplineCoordinateSpace::Local));
		if (!Dir.Normalize()) return;

		FVector2D Inward(-Dir.Y, Dir.X);
		if (!BasePoly.Contains(MidPos + Inward * BuildingInterior::InwardProbeDistanceCm)) Inward = -Inward;
		const FVector2D Outward = -Inward;

		const double ExtThick = Segment.bOverrideWallThickness ? Segment.ExternalWallThickness : ResolvedBCfg->ExternalWallThickness;
		const FVector2D WallOuterPos = MidPos + Outward * ExtThick;
		const double ThresholdZ = Floor0BaseZ + FMath::Max(FMath::Max(0.0, Segment.HoleDistanceToFloor), Floor0TopOffset);
		const double StairWidth = SegLen + ExteriorDoorStairs::SideMargin;
		if (StairWidth < ExteriorDoorStairs::MinStairWidth) return;

		double BaseGroundZ = 0.0;
		if (!TraceGroundLocalZ(WallOuterPos + Outward * (ExteriorDoorStairs::LandingDepth * 0.5), ThresholdZ, BaseGroundZ))
		{
			const FVector QueryWorld = ActorTransform.TransformPosition(FVector(MidPos.X, MidPos.Y, MinHeightLocal));
			BaseGroundZ = SplineRelTransform.TransformPosition(SplineComponent->FindLocationClosestToWorldLocation(QueryWorld, ESplineCoordinateSpace::Local)).Z;
		}

		const double InitialDrop = ThresholdZ - BaseGroundZ;
		if (!FMath::IsFinite(InitialDrop) || InitialDrop <= MinDrop || InitialDrop > MaxDrop) return;

		auto TryBuildCandidate = [&](double ParallelDir, FExteriorDoorStairInfo& OutInfo, TPolygon2<double>& OutPoly) -> bool
		{
			double GroundZ = BaseGroundZ;
			const int32 EstSteps = FMath::Clamp(FMath::CeilToInt(InitialDrop / MaxRiser), 1, ExteriorDoorStairs::MaxSteps);
			const double EstRun = EstSteps * TreadDepth;
			const FVector2D FootProbe = ParallelDir != 0.0
				? WallOuterPos + Outward * (ExteriorDoorStairs::LandingDepth * 0.5) + Dir * (ParallelDir * (StairWidth * 0.5 + EstRun))
				: WallOuterPos + Outward * (ExteriorDoorStairs::LandingDepth + EstRun);
			double FootGroundZ = GroundZ;
			if (TraceGroundLocalZ(FootProbe, ThresholdZ, FootGroundZ) && FootGroundZ < GroundZ)
			{
				GroundZ = FMath::Max(ThresholdZ - MaxDrop, FootGroundZ);
			}

			const double FinalDrop = ThresholdZ - GroundZ;
			if (!FMath::IsFinite(FinalDrop) || FinalDrop <= MinDrop || FinalDrop > MaxDrop) return false;

			const int32 NumSteps = FMath::Clamp(FMath::CeilToInt(FinalDrop / MaxRiser), 1, ExteriorDoorStairs::MaxSteps);
			const double RunLen = NumSteps * TreadDepth;
			const FVector2D Axis = ParallelDir != 0.0 ? Dir * ParallelDir : Dir;
			const double MaxOut = ParallelDir != 0.0 ? ExteriorDoorStairs::LandingDepth : ExteriorDoorStairs::LandingDepth + RunLen;
			const double MaxAxis = ParallelDir != 0.0 ? StairWidth * 0.5 + RunLen : StairWidth * 0.5;
			if (!IsFootprintClear(WallOuterPos, Outward, Axis, 1.0, MaxOut, -StairWidth * 0.5, MaxAxis, GroundZ, ThresholdZ, NumSteps, OutPoly)) return false;

			OutInfo = { WallOuterPos, Outward, Dir, StairWidth, FMath::Min(FMath::Max(0.0, ExtThick) * 0.25, 2.0), ThresholdZ, GroundZ, ParallelDir };
			return true;
		};

		FExteriorDoorStairInfo BestInfo;
		TPolygon2<double> BestPoly;
		bool bFound = false;

		if (ResolvedBCfg->bParallelExteriorDoorStairs && InitialDrop > ExteriorDoorStairs::ParallelDropThreshold)
		{
			for (const double Sign : { 1.0, -1.0 })
			{
				FExteriorDoorStairInfo TrialInfo;
				TPolygon2<double> TrialPoly;
				if (TryBuildCandidate(Sign, TrialInfo, TrialPoly) &&
					(!bFound || (TrialInfo.ThresholdZ - TrialInfo.GroundZ) < (BestInfo.ThresholdZ - BestInfo.GroundZ)))
				{
					BestInfo = TrialInfo;
					BestPoly = MoveTemp(TrialPoly);
					bFound = true;
				}
			}
		}

		if (!bFound) bFound = TryBuildCandidate(0.0, BestInfo, BestPoly);
		if (bFound) Candidates.Add({ BestInfo, MoveTemp(BestPoly) });
	});

	Candidates.Sort([](const FStairCandidate& A, const FStairCandidate& B)
	{
		return (A.Info.ThresholdZ - A.Info.GroundZ) < (B.Info.ThresholdZ - B.Info.GroundZ);
	});

	TArray<TPolygon2<double>> AcceptedFootprints;
	for (const FStairCandidate& Candidate : Candidates)
	{
		if (PreparedExteriorDoorStairs.Num() >= ResolvedBCfg->MaxExteriorDoorStairs) break;
		if (AcceptedFootprints.ContainsByPredicate([&](const TPolygon2<double>& P) { return P.Overlaps(Candidate.Footprint); })) continue;
		PreparedExteriorDoorStairs.Add(Candidate.Info);
		AcceptedFootprints.Add(Candidate.Footprint);
	}
}

void ABuilding::AppendExteriorDoorStairs(UDynamicMesh* TargetMesh)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("AppendExteriorDoorStairs");

	if (!IsValid(TargetMesh) || !IsValid(ResolvedBCfg) || !ResolvedBCfg->bAutoExteriorDoorStairs || PreparedExteriorDoorStairs.IsEmpty()) return;

	const double MinDrop = FMath::Max(0.0, ResolvedBCfg->ExteriorDoorStairsMinDrop);
	const double MaxDrop = FMath::Max(MinDrop, ResolvedBCfg->ExteriorDoorStairsMaxDrop);
	ULevelDescription* Level0 = (!ExpandedLevelDescriptionsKeys.IsEmpty() && ResolvedBCfg->HasLevel(ExpandedLevelDescriptionsKeys[0]))
		? ResolvedBCfg->GetLevel(ExpandedLevelDescriptionsKeys[0])
		: nullptr;
	const FString& StairMaterialExpr = !ResolvedBCfg->StairsMaterialExpr.IsEmpty()
		? ResolvedBCfg->StairsMaterialExpr
		: (!ResolvedBCfg->ExtraWallBottomMaterialExpr.IsEmpty()
			? ResolvedBCfg->ExtraWallBottomMaterialExpr
			: (IsValid(Level0) && !Level0->FloorMaterialExpr.IsEmpty()
				? Level0->FloorMaterialExpr
				: ResolvedBCfg->ExteriorMaterialExpr));
	const int32 MaterialID = ResolvedBCfg->ResolveMaterial(StairMaterialExpr);
	const double MaxRiser = ExteriorDoorStairs::GetMaxRiser(ResolvedBCfg);
	const double TreadDepth = ExteriorDoorStairs::GetTreadDepth(ResolvedBCfg);

	UDynamicMesh* StairMesh = AcquireScratchMesh();
	for (const FExteriorDoorStairInfo& Info : PreparedExteriorDoorStairs)
	{
		const double Drop = Info.ThresholdZ - Info.GroundZ;
		if (!FMath::IsFinite(Drop) || Drop <= MinDrop || Drop > MaxDrop || Info.StairWidth <= 1.0) continue;

		const int32 NumSteps = FMath::Clamp(FMath::CeilToInt(Drop / MaxRiser), 1, ExteriorDoorStairs::MaxSteps);
		const double StepHeight = Drop / NumSteps;
		const double EmbedBottomZ = Info.GroundZ - ExteriorDoorStairs::EmbedDepth;
		const bool bParallel = Info.ParallelDir != 0.0;
		const double StartX = bParallel ? -Info.StairWidth * 0.5 : -Info.WallOverlap;
		const double LandingEndX = bParallel ? Info.StairWidth * 0.5 : ExteriorDoorStairs::LandingDepth;

		TArray<FVector2D> Profile;
		Profile.Reserve(4 + NumSteps * 2);
		Profile.Add(FVector2D(StartX, EmbedBottomZ));
		Profile.Add(FVector2D(StartX, Info.ThresholdZ));
		Profile.Add(FVector2D(LandingEndX, Info.ThresholdZ));
		for (int32 i = 0; i < NumSteps; i++)
		{
			const double StepZ = Info.ThresholdZ - (i + 1) * StepHeight;
			Profile.Add(FVector2D(LandingEndX + i * TreadDepth, StepZ));
			Profile.Add(FVector2D(LandingEndX + (i + 1) * TreadDepth, StepZ));
		}
		Profile.Add(FVector2D(LandingEndX + NumSteps * TreadDepth, EmbedBottomZ));
		if (TPolygon2<double>(Profile).IsClockwise()) Algo::Reverse(Profile);

		const FVector2D RunDir = bParallel ? Info.Tangent * Info.ParallelDir : Info.Outward;
		const FVector AxisX(RunDir.X, RunDir.Y, 0.0);
		const FVector AxisY = FVector::UpVector;
		const FVector AxisZ = FVector::CrossProduct(AxisX, AxisY);
		const FVector OutVec(Info.Outward.X, Info.Outward.Y, 0.0);
		const FVector BaseOrigin(Info.WallOuterPos.X, Info.WallOuterPos.Y, 0.0);
		const FVector Origin = bParallel
			? BaseOrigin + OutVec * (FVector::DotProduct(AxisZ, OutVec) >= 0.0 ? -Info.WallOverlap : ExteriorDoorStairs::LandingDepth)
			: BaseOrigin - AxisZ * (Info.StairWidth * 0.5);
		const float ExtrudeDist = static_cast<float>(bParallel ? (ExteriorDoorStairs::LandingDepth + Info.WallOverlap) : Info.StairWidth);

		StairMesh->Reset();
		UGeometryScriptLibrary_MeshPrimitiveFunctions::AppendSimpleExtrudePolygon(
			StairMesh,
			FGeometryScriptPrimitiveOptions(),
			FTransform(AxisX, AxisY, AxisZ, Origin),
			Profile,
			ExtrudeDist
		);
		UGeometryScriptLibrary_MeshMaterialFunctions::RemapMaterialIDs(StairMesh, 0, MaterialID);
		ProjectWallUVs(StairMesh, Info.Tangent);
		UGeometryScriptLibrary_MeshBasicEditFunctions::AppendMesh(TargetMesh, StairMesh, FTransform(), true);
	}
	ReleaseScratchMesh(StairMesh);
}

bool ABuilding::AppendBuilding(UDynamicMesh* TargetMesh)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("AppendBuilding");

	AppendBuildingStructure(TargetMesh);

	if (ResolvedBCfg->bAutoExteriorDoorStairs)
	{
		AppendExteriorDoorStairs(TargetMesh);
	}
		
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
		IsValid(SplineComponent) ? static_cast<UPrimitiveComponent*>(SplineComponent) :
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

void ABuilding::ForEachLevelFloor(const UBuildingConfiguration* Config, TFunctionRef<void(int32, ULevelDescription*, double)> Callback) const
{
	if (!IsValid(Config)) return;
	double ZOffset = EffectiveExtraWallBottom;
	for (int32 FloorIndex = 0; FloorIndex < ExpandedLevelDescriptionsKeys.Num(); FloorIndex++)
	{
		const FString& LevelKey = ExpandedLevelDescriptionsKeys[FloorIndex];
		if (!Config->HasLevel(LevelKey)) continue;
		ULevelDescription* Level = Config->GetLevel(LevelKey);
		if (!IsValid(Level)) continue;
		Callback(FloorIndex, Level, ZOffset);
		ZOffset += Level->LevelHeight;
	}
}

void ABuilding::ForEachFloorHole(int32 FloorIndex, TFunctionRef<void(const UWallSegment&, const FString&, double, double)> Callback) const
{
	if (!IsValid(BaseClockwiseSplineComponent)) return;
	if (!WallSegmentsAtFloorAndSplinePoint.IsValidIndex(FloorIndex) || !FillersSizeAtFloorAndSplinePoint.IsValidIndex(FloorIndex)) return;

	const TArray<TArray<UWallSegment*>>& SegmentsAtPoint = WallSegmentsAtFloorAndSplinePoint[FloorIndex];
	const TArray<double>& FillersAtPoint = FillersSizeAtFloorAndSplinePoint[FloorIndex];
	const bool bHasKeys = WallSegmentKeysAtFloorAndSplinePoint.IsValidIndex(FloorIndex);

	for (int32 i = 0; i < SegmentsAtPoint.Num(); i++)
	{
		if (!FillersAtPoint.IsValidIndex(i) || !SplineIndexToBaseSplineIndex.IsValidIndex(i)) continue;

		double CurrentDistance = BaseClockwiseSplineComponent->GetDistanceAlongSplineAtSplinePoint(SplineIndexToBaseSplineIndex[i]);
		const TArray<UWallSegment*>& Segments = SegmentsAtPoint[i];
		for (int32 SegmentIndex = 0; SegmentIndex < Segments.Num(); SegmentIndex++)
		{
			const UWallSegment* WallSegment = Segments[SegmentIndex];
			if (!IsValid(WallSegment)) continue;

			const double FinalSegmentLength = WallSegment->bAutoExpand ? FillersAtPoint[i] : WallSegment->SegmentLength;
			if (FinalSegmentLength <= MILLIMETER) continue;

			if (WallSegment->WallSegmentKind == EWallSegmentKind::Hole)
			{
				const FString EmptyKey;
				const FString& Key = (bHasKeys && WallSegmentKeysAtFloorAndSplinePoint[FloorIndex].IsValidIndex(i) && WallSegmentKeysAtFloorAndSplinePoint[FloorIndex][i].IsValidIndex(SegmentIndex))
					? WallSegmentKeysAtFloorAndSplinePoint[FloorIndex][i][SegmentIndex]
					: EmptyKey;
				Callback(*WallSegment, Key, CurrentDistance, FinalSegmentLength);
			}

			CurrentDistance += FinalSegmentLength;
		}
	}
}

void ABuilding::GetOpenings(TArray<FBuildingOpening>& Out, bool bIncludeInterior) const
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("ABuilding::GetOpenings");
	Out.Reset();
	if (bIsGenerating.load() || GetGeneratorStatus() == EGeneratorStatus::Generating) return;
	if (!IsValid(BaseClockwiseSplineComponent) || BaseClockwiseSplineComponent->GetNumberOfSplinePoints() < 2) return;

	const UBuildingConfiguration* Config = ResolvedBCfg ? ResolvedBCfg : AssetLink::Resolve(BCfg.Get());
	if (!IsValid(Config)) return;

	const FTransform ActorTransform = GetActorTransform();
	const bool bHasInside = Config->GetBuildingGeometry() != EBuildingGeometry::BuildingWithoutInside;
	const int32 NumFloors = ExpandedLevelDescriptionsKeys.Num();
	const bool bPitched = HasPitchedCeiling(Config);
	const double PartThickness = FMath::Max(10.0, Config->InternalWallThickness);
	const double PartHalfT = PartThickness * 0.5;

	ForEachLevelFloor(Config, [&](int32 FloorIndex, ULevelDescription* Level, double ZOffset)
	{
		ForEachFloorHole(FloorIndex, [&](const UWallSegment& WallSegment, const FString& SegmentKey, double StartDistance, double FinalSegmentLength)
		{
			const double MidDistance = StartDistance + FinalSegmentLength * 0.5;
			const FVector LocalLocation = BaseClockwiseSplineComponent->GetLocationAtDistanceAlongSpline(MidDistance, ESplineCoordinateSpace::Local);
			const FVector LocalTangent = BaseClockwiseSplineComponent->GetTangentAtDistanceAlongSpline(MidDistance, ESplineCoordinateSpace::Local);
			FVector2D Dir2D(LocalTangent.X, LocalTangent.Y);
			if (!Dir2D.Normalize()) return;

			const FVector LocalX(Dir2D.X, Dir2D.Y, 0.0);
			const FVector LocalY(-Dir2D.Y, Dir2D.X, 0.0);
			const FQuat LocalRotation = FRotationMatrix::MakeFromXZ(LocalX, FVector::UpVector).ToQuat();

			const double ExtThick = WallSegment.bOverrideWallThickness ? WallSegment.ExternalWallThickness : Config->ExternalWallThickness;
			const double IntThick = bHasInside ? (WallSegment.bOverrideWallThickness ? WallSegment.InternalWallThickness : Config->InternalWallThickness) : 0.0;
			const double CenterY = (IntThick - ExtThick) * 0.5;
			const FVector LocalCenter = LocalLocation + LocalY * CenterY + FVector(0.0, 0.0, ZOffset + WallSegment.HoleDistanceToFloor);

			FBuildingOpening Opening;
			Opening.LocalTransform = FTransform(LocalRotation, LocalCenter, FVector::OneVector);
			Opening.WorldTransform = FTransform(ActorTransform.GetRotation() * LocalRotation, ActorTransform.TransformPosition(LocalCenter), FVector::OneVector);
			Opening.Width = FinalSegmentLength;
			Opening.Height = WallSegment.HoleHeight;
			Opening.SillHeight = WallSegment.HoleDistanceToFloor;
			Opening.WallThickness = ExtThick + IntThick;
			Opening.FloorIndex = FloorIndex;
			Opening.SegmentKey = SegmentKey;
			Opening.bHasAttachments = !WallSegment.Attachments.IsEmpty();
			Opening.bIsInterior = false;
			Out.Add(MoveTemp(Opening));
		});

		if (bIncludeInterior && bHasInside && FloorSubdivisions.IsValidIndex(FloorIndex))
		{
			const TArray<FInteriorPartitionWall>& Walls = FloorSubdivisions[FloorIndex].Walls;
			for (int32 w = 0; w < Walls.Num(); w++)
			{
				FInteriorDoorwayGeometry Geom;
				if (!ComputeInteriorWallAndDoorway(Config, Level, FloorIndex, NumFloors, bPitched, PartHalfT, Walls, w, Geom) || !Geom.bHasDoorway) continue;

				const FInteriorPartitionWall& Wall = Walls[w];
				const FVector2D Mid2D = Wall.Start + Geom.Dir * ((Geom.D0 + Geom.D1) * 0.5);
				const FVector LocalCenter(Mid2D.X, Mid2D.Y, MinHeightLocal + ZOffset + Geom.BotOff);
				const FQuat LocalRotation = FRotationMatrix::MakeFromXZ(FVector(Geom.Dir.X, Geom.Dir.Y, 0.0), FVector::UpVector).ToQuat();

				FBuildingOpening Opening;
				Opening.LocalTransform = FTransform(LocalRotation, LocalCenter, FVector::OneVector);
				Opening.WorldTransform = FTransform(ActorTransform.GetRotation() * LocalRotation, ActorTransform.TransformPosition(LocalCenter), FVector::OneVector);
				Opening.Width = Geom.D1 - Geom.D0;
				Opening.Height = Geom.DoorH;
				Opening.SillHeight = 0.0;
				Opening.WallThickness = PartThickness;
				Opening.FloorIndex = FloorIndex;
				Opening.SegmentKey = TEXT("InteriorDoor");
				Opening.bHasAttachments = Wall.bHasDoorAttachments;
				Opening.bIsInterior = true;
				Out.Add(MoveTemp(Opening));
			}
		}
	});
}

#if WITH_EDITOR

void ABuilding::GetOpeningHandles(TArray<FOpeningHandle>& Out) const
{
	Out.Reset();
	ResolvedBCfg = AssetLink::Resolve(BCfg.Get());
	if (!IsValid(ResolvedBCfg) || BaseClockwiseSplineComponent->GetNumberOfSplinePoints() < 2) return;

	TSet<ULevelDescription*> SeenLevels;
	ForEachLevelFloor(ResolvedBCfg, [&](int32 FloorIndex, ULevelDescription* Level, double Z)
	{
		bool bAlreadySeen;
		SeenLevels.Add(Level, &bAlreadySeen);
		if (bAlreadySeen) return;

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
	});
}

void ABuilding::GetExpressionOpenings(int FloorIndex, ULevelDescription* Level, TArray<FWallOpening>& Out) const
{
	Out.Reset();
	if (GetGeneratorStatus() == EGeneratorStatus::Generating) return;
	if (!IsValid(Level)) return;

	ForEachFloorHole(FloorIndex, [&](const UWallSegment&, const FString& SegmentKey, double StartDistance, double)
	{
		if (SegmentKey.IsEmpty()) return;
		FWallOpening Opening;
		Opening.SegmentKey = SegmentKey;
		Opening.Position = StartDistance;
		Out.Add(Opening);
	});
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
			for (const FRoomRequirement& Room : Level->InteriorRooms)
			{
				if (UInteriorPreset* Preset = Room.GetPreset()) UsedAssets.Add(Preset);
				for (const TObjectPtr<UInteriorPreset>& Partner : Room.NoWallWith)
					if (UInteriorPreset* PartnerPreset = AssetLink::Resolve(Partner.Get())) UsedAssets.Add(PartnerPreset);
			}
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
