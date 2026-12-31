// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#include "BuildingsFromSplines/RoadsFromSplines.h"
#include "TimerManager.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "UObject/StrongObjectPtr.h"

#include "LCCommon/LCBlueprintLibrary.h"
#include "LCCommon/LCDynamicMeshComponent.h"
#include "ConcurrencyHelpers/Concurrency.h"
#include "ConcurrencyHelpers/LCReporter.h"
#include "LandscapeUtils/LandscapeUtils.h"
#include "Coordinates/LevelCoordinates.h"
#include "Kismet/KismetMathLibrary.h"
#include "GeometryScript/MeshPrimitiveFunctions.h"
#include "GeometryScript/MeshUVFunctions.h"
#include "GeometryScript/MeshNormalsFunctions.h"
#include "GeometryScript/MeshRemeshFunctions.h"
#include "Engine/StaticMesh.h"
#include "StaticMeshResources.h"
#include "Algo/Reverse.h"

#include "BuildingsFromSplines/Building.h"
#include "Components/SplineMeshComponent.h"
#include "PhysicsEngine/BodySetup.h"
#include "Logging/StructuredLog.h"
#include "Engine/World.h"
#include "Engine/OverlapResult.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "Materials/MaterialLayersFunctions.h"
#include "OSMUserData/OSMUserData.h"
#include "Async/Async.h"
#include "Misc/ScopeExit.h"
#include "UObject/GarbageCollection.h"

#if WITH_EDITOR
#include "Editor.h"
#include "Subsystems/EditorActorSubsystem.h"
#endif

#include UE_INLINE_GENERATED_CPP_BY_NAME(RoadsFromSplines)

#define LOCTEXT_NAMESPACE "FBuildingsFromSplinesModule"

namespace
{
	void GetSortedJunctionArms(const FRoadGraph& RoadGraph, const TMap<int32, FRoadEdgeSplineData>& EdgeSplineData, const UGlobalCoordinates* GlobalCoordinates,
		int32 JunctionNode, TArray<TPair<int32, FVector>>& OutArms, TArray<FVector>& OutTangents)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE_STR(__FUNCTION__);

		const FVector Center = RoadGraph.Nodes[JunctionNode].Location;
		TArray<TPair<int32, FVector>> Arms;
		TArray<FVector> Tangents;
		for (int32 EdgeIndex : RoadGraph.Nodes[JunctionNode].EdgeIndices)
		{
			if (!RoadGraph.Edges.IsValidIndex(EdgeIndex) || !RoadGraph.Edges[EdgeIndex].bValid) continue;
			const FRoadEdge& Edge = RoadGraph.Edges[EdgeIndex];
			const bool bStartIsJunction = (Edge.StartNodeIndex == JunctionNode);
			const int32 FarNode = bStartIsJunction ? Edge.EndNodeIndex : Edge.StartNodeIndex;
			const FVector Dir = (RoadGraph.Nodes[FarNode].Location - Center).GetSafeNormal();

			const FRoadEdgeSplineData* Data = EdgeSplineData.Find(EdgeIndex);

			const FVector FarTangentAway = bStartIsJunction
				? (Data ? Data->BlendedEndTangent.Get(Edge.EndTangentWorld) : Edge.EndTangentWorld)
				: -(Data ? Data->BlendedStartTangent.Get(Edge.StartTangentWorld) : Edge.StartTangentWorld);

			Arms.Add(TPair<int32, FVector>(EdgeIndex, Dir));
			Tangents.Add(FarTangentAway);
		}

		const FQuat Alignment = UGlobalCoordinates::Alignment(GlobalCoordinates, Center);
		TArray<int32> Order;
		for (int32 i = 0; i < Arms.Num(); i++) Order.Add(i);
		Order.Sort([&](int32 A, int32 B) {
			const FVector DirA = Alignment.UnrotateVector(Arms[A].Value);
			const FVector DirB = Alignment.UnrotateVector(Arms[B].Value);
			return FMath::Atan2(DirA.Y, DirA.X) < FMath::Atan2(DirB.Y, DirB.X);
		});

		for (int32 i : Order) { OutArms.Add(Arms[i]); OutTangents.Add(Tangents[i]); }
	}

	using UE::Geometry::FDynamicMesh3;

	RoadStrips::FSettings StripSettings(const ARoadsFromSplines& Roads)
	{
		RoadStrips::FSettings Settings;
		Settings.Spacing = Roads.StripSpacing;
		Settings.SamplesAcross = Roads.StripSamplesAcross;
		Settings.Offset = Roads.StripOffset;
		Settings.BevelWidth = Roads.StripBevelWidth;
		Settings.BevelDepth = Roads.StripBevelDepth;
		Settings.WidthTaperLength = Roads.StripWidthTaperLength;
		return Settings;
	}
}

ARoadsFromSplines::ARoadsFromSplines()
{
	PrimaryActorTick.bCanEverTick = false;

	EmptySceneComponent = CreateDefaultSubobject<USceneComponent>(TEXT("EmptySceneComponent"));
	EmptySceneComponent->SetMobility(EComponentMobility::Static);
	RootComponent = EmptySceneComponent;

	ULCBlueprintLibrary::AddActorTag(this, "can-push-buildings");

	HighwayWidths = RoadStrips::DefaultHighwayWidths();
	HighwaysWithMarkings = RoadStrips::DefaultHighwaysWithMarkings();
}

double ARoadsFromSplines::GetRoadHalfWidth(const UOSMUserData* OSMUserData) const
{
	const TOptional<double> OSMWidth = UOSMUserData::GetMeters(OSMUserData, TEXT("width"));
	const FString* Lanes = UOSMUserData::FindField(OSMUserData, TEXT("lanes"));
	const int32 NumLanes = Lanes ? FCString::Atoi(**Lanes) : 0;
	const FString* Highway = UOSMUserData::FindField(OSMUserData, TEXT("highway"));
	const double* HighwayWidth = Highway ? HighwayWidths.Find(FName(**Highway)) : nullptr;

	double Width = DefaultRoadWidth;
	if (OSMWidth.IsSet() && OSMWidth.GetValue() > 0) Width = OSMWidth.GetValue() * 100.0;
	else if (NumLanes > 0) Width = NumLanes * RoadLaneWidth;
	else if (HighwayWidth)
	{
		Width = *HighwayWidth;
		const FString* OneWay = UOSMUserData::FindField(OSMUserData, TEXT("oneway"));
		if (OneWay && Width > RoadLaneWidth)
		{
			const FString OneWayTrimmed = OneWay->TrimStartAndEnd();
			if (OneWayTrimmed.Equals(TEXT("yes"), ESearchCase::IgnoreCase)
				|| OneWayTrimmed == TEXT("1")
				|| OneWayTrimmed == TEXT("-1"))
			{
				Width = FMath::Max(RoadLaneWidth, 0.5 * Width);
			}
		}
	}
	return 0.5 * Width * RoadWidthScale;
}

bool ARoadsFromSplines::HasLaneMarkings(const UOSMUserData* OSMUserData) const
{
	const FString* LaneMarkings = UOSMUserData::FindField(OSMUserData, TEXT("lane_markings"));
	if (LaneMarkings && LaneMarkings->TrimStartAndEnd().Equals(TEXT("no"), ESearchCase::IgnoreCase)) return false;
	const FString* Lanes = UOSMUserData::FindField(OSMUserData, TEXT("lanes"));
	const int32 NumLanes = Lanes ? FCString::Atoi(**Lanes) : 0;
	if (NumLanes == 1) return false;
	if (NumLanes >= 2) return true;
	const FString* Highway = UOSMUserData::FindField(OSMUserData, TEXT("highway"));
	return Highway && HighwaysWithMarkings.Contains(FName(**Highway));
}

double ARoadsFromSplines::MaxStripArmReach() const
{
	return FMath::Max(IntersectionSize, 3.0 * FMath::Max(MaxObservedRoadHalfWidth, 0.5 * DefaultRoadWidth * RoadWidthScale));
}

bool ARoadsFromSplines::IsEdgeOwnedByJunction(int32 EdgeIndex) const
{
	if (MeshMode != ERoadMeshMode::TerrainStrips) return EdgeTouchesJunction(EdgeIndex);
	return RoadStrips::IsEdgeOwnedByJunction(
		RoadGraph,
		GlobalCoordinates.Get(),
		EdgeIndex,
		IntersectionSize,
		MaxStripArmReach() + 1.0,
		[this](int32 E) { return GetRoadHalfWidth(GetEdgeOSMUserData(E)); });
}

void ARoadsFromSplines::CreateStraightJunctionMeshes(int32 JunctionNode)
{
	if (!IsValid(IntersectionMesh)) return;
	if (!RoadGraph.Nodes.IsValidIndex(JunctionNode) || !RoadGraph.IsJunctionNode(JunctionNode)) return;

	const FVector Center = RoadGraph.Nodes[JunctionNode].Location;
	const FTransform& ActorTransform = GetActorTransform();

	const TArray<int32, TInlineAllocator<4>> ValidEdgeIndices = RoadGraph.GetValidEdges(JunctionNode);

	const int32 NumArms = ValidEdgeIndices.Num();
	TArray<FEdgeSplinePoints> ArmPoints;
	ArmPoints.Reserve(NumArms);

	for (int32 StubIndex = 0; StubIndex < NumArms; StubIndex++)
	{
		const int32 EdgeIndex = ValidEdgeIndices[StubIndex];
		const FRoadEdge& Edge = RoadGraph.Edges[EdgeIndex];
		const bool bStartIsJunction = (Edge.StartNodeIndex == JunctionNode);
		const int32 FarNode = bStartIsJunction ? Edge.EndNodeIndex : Edge.StartNodeIndex;

		FRoadEdgeSplineData* Data = EdgeSplineData.Find(EdgeIndex);
		const FVector StartTangent = Data ? Data->BlendedStartTangent.Get(Edge.StartTangentWorld) : Edge.StartTangentWorld;
		const FVector EndTangent   = Data ? Data->BlendedEndTangent.Get(Edge.EndTangentWorld) : Edge.EndTangentWorld;
		const FVector NearTangent = bStartIsJunction ? StartTangent : -EndTangent;
		const FVector FarTangent  = bStartIsJunction ? EndTangent : -StartTangent;
		const float CenterZ = ZOffset;

		FEdgeSplinePoints Points;
		Points.StartLocal = ActorTransform.InverseTransformPosition(Center) + LocalUp(Center) * CenterZ;
		Points.EndLocal   = ActorTransform.InverseTransformPosition(RoadGraph.Nodes[FarNode].Location) + LocalUp(RoadGraph.Nodes[FarNode].Location) * ZOffset;
		Points.StartTangentLocal = ActorTransform.InverseTransformVector(NearTangent);
		Points.EndTangentLocal   = ActorTransform.InverseTransformVector(FarTangent);
		ArmPoints.Add(Points);
	}

	TWeakObjectPtr<ARoadsFromSplines> WeakThis(this);
	Concurrency::RunOnGameThreadThrottled([WeakThis, ArmPoints = MoveTemp(ArmPoints), JunctionNode]() {
		if (!WeakThis.IsValid() || !IsValid(WeakThis->GetWorld())) return;
		if (!WeakThis->RoadGraph.Nodes.IsValidIndex(JunctionNode) || !WeakThis->RoadGraph.Nodes[JunctionNode].bValid) return;

		WeakThis->DestroyJunctionMeshes(JunctionNode);

		for (const FEdgeSplinePoints& Points : ArmPoints)
		{
			USplineMeshComponent* Mesh = WeakThis->SpawnSplineMeshComponent(
				Points, WeakThis->IntersectionMesh, WeakThis->DefaultIntersectionMeshLength);
			if (!IsValid(Mesh)) continue;

			if (!WeakThis->RoadGraph.Nodes.IsValidIndex(JunctionNode) || !WeakThis->RoadGraph.Nodes[JunctionNode].bValid)
			{
				Mesh->DestroyComponent();
				continue;
			}
			WeakThis->CornerMeshComponents.Add(Mesh);
			WeakThis->JunctionMeshComponents.FindOrAdd(JunctionNode).Add(Mesh);
		}
	});
}

void ARoadsFromSplines::CreateCurvyJunctionMeshes(int32 JunctionNode)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR(__FUNCTION__);

	if (!IsValid(IntersectionMesh)) return;
	if (!RoadGraph.Nodes.IsValidIndex(JunctionNode) || !RoadGraph.IsJunctionNode(JunctionNode)) return;

	TArray<TPair<int32, FVector>> Arms;
	TArray<FVector> Tangents;
	GetSortedJunctionArms(RoadGraph, EdgeSplineData, GlobalCoordinates.Get(), JunctionNode, Arms, Tangents);
	if (Arms.Num() < 2) return;

	for (int32 i = 0; i < Arms.Num(); i++)
		UE_LOG(LogBuildingsFromSplines, Verbose, TEXT("CreateCurvyJunctionMeshes: Junction %d Arm %d -> Edge %d, Dir=%s, Angle=%.2f deg"),
			JunctionNode, i, Arms[i].Key, *Arms[i].Value.ToString(), FMath::RadiansToDegrees(FMath::Atan2(Arms[i].Value.Y, Arms[i].Value.X)));

	const FVector Center = RoadGraph.Nodes[JunctionNode].Location;
	const FTransform& ActorTransform = GetActorTransform();
	const int32 NumArms = Arms.Num();

	auto ArmEndpoint = [&](int32 ArmIdx, FVector& OutTangentDir) -> FVector
	{
		const FRoadEdge& Edge = RoadGraph.Edges[Arms[ArmIdx].Key];
		const int32 FarNode = (Edge.StartNodeIndex == JunctionNode) ? Edge.EndNodeIndex : Edge.StartNodeIndex;
		const FVector FarLocation = RoadGraph.Nodes[FarNode].Location;

		if (RoadGraph.IsJunctionNode(FarNode))
		{
			OutTangentDir = (FarLocation - Center).GetSafeNormal();
			return FMath::Lerp(Center, FarLocation, 0.5);
		}

		OutTangentDir = Tangents[ArmIdx].GetSafeNormal();
		return FarLocation;
	};

	struct FCornerData
	{
		FEdgeSplinePoints Points;
	};
	TArray<FCornerData> Corners;

	for (int32 i = 0; i < NumArms; i++)
	{
		const int32 j = (i + 1) % NumArms;

		FCornerData Corner;

		FVector StartDir, EndDir;
		const FVector StartWorld = ArmEndpoint(i, StartDir);
		const FVector EndWorld   = ArmEndpoint(j, EndDir);

		UE_LOG(LogBuildingsFromSplines, Verbose, TEXT("CreateCurvyJunctionMeshes: corner %d->%d StartWorld=%s EndWorld=%s"),
			i, j, *StartWorld.ToString(), *EndWorld.ToString());

		const double ChordDist = FVector::Dist(StartWorld, EndWorld);
		const FVector StartTangentWorld = -StartDir * ChordDist * 0.5 * CornerStraightness;
		const FVector EndTangentWorld   =  EndDir   * ChordDist * 0.5 * CornerStraightness;

		Corner.Points.StartLocal = ActorTransform.InverseTransformPosition(StartWorld) + LocalUp(StartWorld) * ZOffset;
		Corner.Points.EndLocal   = ActorTransform.InverseTransformPosition(EndWorld)   + LocalUp(EndWorld) * ZOffset;
		Corner.Points.StartTangentLocal = ActorTransform.InverseTransformVector(StartTangentWorld);
		Corner.Points.EndTangentLocal   = ActorTransform.InverseTransformVector(EndTangentWorld);
		Corners.Add(Corner);
	}

	TWeakObjectPtr<ARoadsFromSplines> WeakThis(this);
	Concurrency::RunOnGameThreadThrottled([WeakThis, Corners = MoveTemp(Corners), JunctionNode]() {
		if (!WeakThis.IsValid() || !IsValid(WeakThis->GetWorld())) return;
		if (!WeakThis->RoadGraph.Nodes.IsValidIndex(JunctionNode) || !WeakThis->RoadGraph.Nodes[JunctionNode].bValid) return;

		WeakThis->DestroyJunctionMeshes(JunctionNode);

		const FVector JunctionCenter = WeakThis->RoadGraph.Nodes[JunctionNode].Location;
		TArray<FVector> BoundaryWorld;

		for (const FCornerData& Corner : Corners)
		{
			USplineMeshComponent* Mesh = WeakThis->SpawnSplineMeshComponent(
				Corner.Points, WeakThis->IntersectionMesh, WeakThis->DefaultIntersectionMeshLength);
			if (!IsValid(Mesh)) continue;

			if (!WeakThis->RoadGraph.Nodes.IsValidIndex(JunctionNode) || !WeakThis->RoadGraph.Nodes[JunctionNode].bValid)
			{
				Mesh->DestroyComponent();
				continue;
			}

			WeakThis->CornerMeshComponents.Add(Mesh);
			WeakThis->JunctionMeshComponents.FindOrAdd(JunctionNode).Add(Mesh);

			WeakThis->SampleFilletInnerEdge(Mesh, JunctionCenter, BoundaryWorld);
			UE_LOG(LogBuildingsFromSplines, Verbose, TEXT("FillJunctionInterior: Junction %d boundary now has %d points after filled corner"), JunctionNode, BoundaryWorld.Num());
		}

		if (WeakThis->bFillJunctions)
			WeakThis->FillJunctionInterior(JunctionNode, MoveTemp(BoundaryWorld));
	});
}

void ARoadsFromSplines::SampleFilletInnerEdge(USplineMeshComponent* Mesh, const FVector& JunctionCenter, TArray<FVector>& OutPoints) const
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR(__FUNCTION__);

	if (!IsValid(Mesh) || !IsValid(IntersectionMesh)) return;

	const int32 FwdAxis   = (RoadMeshAxis == ESplineMeshAxis::X) ? 0 : (RoadMeshAxis == ESplineMeshAxis::Y) ? 1 : 2;
	const int32 WidthAxis = (RoadMeshAxis == ESplineMeshAxis::X) ? 1 : (RoadMeshAxis == ESplineMeshAxis::Y) ? 2 : 0;
	const int32 UpAxis    = 3 - FwdAxis - WidthAxis;
	const bool bMinIsInner = (RoadMeshAxis != ESplineMeshAxis::X);
	const FStaticMeshRenderData* RD = IntersectionMesh->GetRenderData();
	if (!RD || RD->LODResources.IsEmpty() || !IntersectionMesh->bAllowCPUAccess)
	{
		UE_LOG(LogBuildingsFromSplines, Warning, TEXT("SampleFilletInnerEdge: no CPU vertex data for %s"), *IntersectionMesh->GetName());
		return;
	}

	const FPositionVertexBuffer& Pos = RD->LODResources[0].VertexBuffers.PositionVertexBuffer;
	TArray<FVector> Verts;
	for (uint32 v = 0; v < Pos.GetNumVertices(); v++) Verts.Add(FVector(Pos.VertexPosition(v)));

	const FBox Box(Verts);
	const double Inner = bMinIsInner ? Box.Min[WidthAxis] : Box.Max[WidthAxis];
	const double Tol = Box.GetExtent().GetMax() * 1e-4;

	TMap<int32, FVector> Rim;
	for (const FVector& P : Verts)
		if (FMath::Abs(P[WidthAxis] - Inner) <= Tol)
		{
			FVector& Best = Rim.FindOrAdd(FMath::RoundToInt(P[FwdAxis] * 100.0), P);
			if (P[UpAxis] > Best[UpAxis]) Best = P;
		}
	Rim.KeySort(TLess<int32>());

	const FTransform ToWorld = Mesh->GetComponentTransform();
	for (TPair<int32, FVector>& It : Rim)
	{
		FVector P = It.Value;
		const double Distance = P[FwdAxis];
		P[FwdAxis] = 0.0;
		OutPoints.Add((Mesh->CalcSliceTransform(Distance) * ToWorld).TransformPosition(P));
	}
}

void ARoadsFromSplines::FillJunctionInterior(int32 JunctionNode, TArray<FVector> BoundaryWorld)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR(__FUNCTION__);

	UE_LOG(LogBuildingsFromSplines, Verbose, TEXT("FillJunctionInterior: Junction %d raw boundary (%d points):"), JunctionNode, BoundaryWorld.Num());
	for (int32 i = 0; i < BoundaryWorld.Num(); i++)
		UE_LOG(LogBuildingsFromSplines, Verbose, TEXT("  [%d] %s"), i, *BoundaryWorld[i].ToString());

	for (int32 i = BoundaryWorld.Num() - 1; i > 0; i--)
		if (FVector::DistSquared(BoundaryWorld[i], BoundaryWorld[i - 1]) < 1.0)
		{
			UE_LOG(LogBuildingsFromSplines, Verbose, TEXT("FillJunctionInterior: Junction %d dropping near-dup [%d]=%s (dist to [%d]=%.3f)"),
				JunctionNode, i, *BoundaryWorld[i].ToString(), i - 1, FVector::Dist(BoundaryWorld[i], BoundaryWorld[i - 1]));
			BoundaryWorld.RemoveAt(i);
		}
	if (BoundaryWorld.Num() >= 2 && FVector::DistSquared(BoundaryWorld[0], BoundaryWorld.Last()) < 1.0)
		BoundaryWorld.RemoveAt(BoundaryWorld.Num() - 1);

	UE_LOG(LogBuildingsFromSplines, Verbose, TEXT("FillJunctionInterior: Junction %d boundary after dedup (%d points)"), JunctionNode, BoundaryWorld.Num());

	if (BoundaryWorld.Num() < 3)
	{
		UE_LOG(LogBuildingsFromSplines, Verbose, TEXT("FillJunctionInterior: Junction %d ABORTING, fewer than 3 boundary points"), JunctionNode);
		return;
	}

	const FTransform& ActorTransform = GetActorTransform();

	FVector Pivot = FVector::ZeroVector;
	for (const FVector& World : BoundaryWorld) Pivot += ActorTransform.InverseTransformPosition(World);
	Pivot /= BoundaryWorld.Num();
	const FQuat ActorRotation = ActorTransform.GetRotation();
	const FQuat Frame = ActorRotation.Inverse() * UGlobalCoordinates::Alignment(GlobalCoordinates.Get(), ActorTransform.TransformPosition(Pivot)) * ActorRotation;
	auto ToFrame = [&](const FVector& World) { return Frame.UnrotateVector(ActorTransform.InverseTransformPosition(World) - Pivot); };

	TArray<FVector2D> Boundary2D;
	TArray<double> Heights;
	double MinZ = MAX_dbl;

	for (const FVector& World : BoundaryWorld)
		MinZ = FMath::Min(MinZ, ToFrame(World).Z);

	for (const FVector& World : BoundaryWorld)
	{
		const FVector Local = ToFrame(World);
		const FVector2D Point2D(Local.X, Local.Y);
		Boundary2D.Add(Point2D);
		Heights.Add(Local.Z - MinZ);
	}

	double SignedArea = 0.0;
	for (int32 i = 0; i < Boundary2D.Num(); i++)
	{
		const FVector2D& A = Boundary2D[i];
		const FVector2D& B = Boundary2D[(i + 1) % Boundary2D.Num()];
		SignedArea += A.X * B.Y - B.X * A.Y;
	}
	UE_LOG(LogBuildingsFromSplines, Verbose, TEXT("FillJunctionInterior: Junction %d SignedArea=%.2f (%s) MinZ=%.2f"),
		JunctionNode, SignedArea, SignedArea < 0 ? TEXT("REVERSING") : TEXT("kept as-is"), MinZ);
	if (SignedArea < 0)
	{ 
		Algo::Reverse(Boundary2D);
		Algo::Reverse(Heights);
	}

	TObjectPtr<UDynamicMeshComponent>& FillSlot = JunctionFillMeshComponents.FindOrAdd(JunctionNode);
	if (!IsValid(FillSlot))
		FillSlot = SpawnSurfaceComponent(Pivot, Frame, FDynamicMesh3(), nullptr, {});

	UDynamicMeshComponent* FillComponent = FillSlot.Get();
	if (!IsValid(FillComponent)) return;
	if (!FillComponent->GetRelativeLocation().Equals(Pivot) || !FillComponent->GetRelativeTransform().GetRotation().Equals(Frame))
	{
		if (GetWorld()->IsGameWorld()) FillComponent->SetMobility(EComponentMobility::Movable);
		FillComponent->SetRelativeLocationAndRotation(Pivot, Frame);
	}

	TSharedPtr<TStrongObjectPtr<UDynamicMesh>, ESPMode::ThreadSafe> ScratchMesh(
		new TStrongObjectPtr<UDynamicMesh>(NewObject<UDynamicMesh>()),
		[](TStrongObjectPtr<UDynamicMesh>* Ptr) { Concurrency::RunOnGameThread([Ptr]() { delete Ptr; }); }
	);
	if (TSharedPtr<std::atomic<bool>, ESPMode::ThreadSafe>* ExistingToken = JunctionFillCancelTokens.Find(JunctionNode); ExistingToken && *ExistingToken)
		(*ExistingToken)->store(true, std::memory_order_relaxed);
	TSharedPtr<std::atomic<bool>, ESPMode::ThreadSafe> CancelToken = MakeShared<std::atomic<bool>, ESPMode::ThreadSafe>(false);
	JunctionFillCancelTokens.Add(JunctionNode, CancelToken);
	const double FillHeight = JunctionFillHeight;
	const double UVScale = DefaultRoadMeshLength * FillJunctionUVScale;

	TWeakObjectPtr<ARoadsFromSplines> WeakThis(this);
	TWeakObjectPtr<UDynamicMeshComponent> WeakFill(FillComponent);

	Concurrency::RunAsync([WeakThis, WeakFill, ScratchMesh, JunctionNode, CancelToken, Boundary2D = MoveTemp(Boundary2D), Heights = MoveTemp(Heights), MinZ, FillHeight, UVScale]()
	{
		TRACE_CPUPROFILER_EVENT_SCOPE_STR("ARoadsFromSplines::FillJunctionInterior::Async");
		if (CancelToken->load(std::memory_order_relaxed)) return;
		UDynamicMesh* Scratch = ScratchMesh->Get();

		UGeometryScriptLibrary_MeshPrimitiveFunctions::AppendSimpleExtrudePolygon(
			Scratch, FGeometryScriptPrimitiveOptions(), FTransform(FVector(0, 0, MinZ - FillHeight)), Boundary2D, FillHeight);

		FGeometryScriptRemeshOptions RemeshOptions;
		RemeshOptions.MeshBoundaryConstraint = EGeometryScriptRemeshEdgeConstraintType::Fixed;
		RemeshOptions.GroupBoundaryConstraint = EGeometryScriptRemeshEdgeConstraintType::Fixed;
		RemeshOptions.RemeshIterations = 1;
		RemeshOptions.bReprojectToInputMesh = false;

		FGeometryScriptUniformRemeshOptions UniformOptions;
		UniformOptions.TargetType = EGeometryScriptUniformRemeshTargetType::TargetEdgeLength;
		UniformOptions.TargetEdgeLength = 200;
		UGeometryScriptLibrary_RemeshingFunctions::ApplyUniformRemesh(Scratch, RemeshOptions, UniformOptions);

		const int32 N = Boundary2D.Num();
		auto HeightAt = [&](const FVector2D& P)
		{
			double SumW = 0.0, SumH = 0.0;
			for (int32 i = 0; i < N; i++)
			{
				const int32 j = (i + 1) % N;
				const FVector2D AB = Boundary2D[j] - Boundary2D[i];
				const double T = FMath::Clamp(FVector2D::DotProduct(P - Boundary2D[i], AB) / FMath::Max(AB.SizeSquared(), 1e-8), 0.0, 1.0);
				const double W = 1.0 / (FVector2D::DistSquared(P, Boundary2D[i] + AB * T) + 1e-3);
				SumW += W;
				SumH += W * FMath::Lerp(Heights[i], Heights[j], T);
			}
			return SumH / SumW;
		};

		for (int32 VID : Scratch->GetMeshRef().VertexIndicesItr())
		{
			FVector V = Scratch->GetMeshRef().GetVertex(VID);
			V.Z += HeightAt(FVector2D(V.X, V.Y));
			Scratch->GetMeshRef().SetVertex(VID, V);
		}

		FTransform ProjectionTransform = FTransform::Identity;
		ProjectionTransform.SetScale3D(FVector(UVScale));
		UGeometryScriptLibrary_MeshUVFunctions::SetMeshUVsFromPlanarProjection(
			Scratch, 0, ProjectionTransform, FGeometryScriptMeshSelection());

		UGeometryScriptLibrary_MeshNormalsFunctions::RecomputeNormals(Scratch, FGeometryScriptCalculateNormalsOptions());
		if (CancelToken->load(std::memory_order_relaxed)) return;

		Concurrency::RunOnGameThreadThrottled([WeakThis, WeakFill, ScratchMesh, JunctionNode, CancelToken]()
		{
			TRACE_CPUPROFILER_EVENT_SCOPE_STR("ARoadsFromSplines::FillJunctionInterior::Commit");

			if (CancelToken->load(std::memory_order_relaxed)) return;
			ARoadsFromSplines* StrongThis = WeakThis.Get();
			UDynamicMeshComponent* Fill = WeakFill.Get();
			if (!IsValid(StrongThis) || !IsValid(Fill) || !IsValid(StrongThis->GetWorld()) || !ScratchMesh->IsValid()) return;

			if (TSharedPtr<std::atomic<bool>, ESPMode::ThreadSafe>* CurrentToken = StrongThis->JunctionFillCancelTokens.Find(JunctionNode); CurrentToken && *CurrentToken == CancelToken)
				StrongThis->JunctionFillCancelTokens.Remove(JunctionNode);

			Fill->GetDynamicMesh()->GetMeshRef() = MoveTemp((*ScratchMesh)->GetMeshRef());

			if (IsValid(StrongThis->JunctionFillMaterial))
				Fill->SetMaterial(0, StrongThis->JunctionFillMaterial);

			Fill->NotifyMeshUpdated();
			if (Fill->GetCollisionEnabled() != ECollisionEnabled::NoCollision) Fill->UpdateCollision(false);
		});
	});

	if (bShowDebugJunctionFill)
	{
		for (int32 i = 0; i < BoundaryWorld.Num(); i++)
			DrawDebugLine(GetWorld(), BoundaryWorld[i], BoundaryWorld[(i + 1) % BoundaryWorld.Num()], FColor::Orange, false, 20, 0, 6);
	}
}

void ARoadsFromSplines::CreateStripJunction(int32 JunctionNode)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR(__FUNCTION__);

	if (!RoadGraph.Nodes.IsValidIndex(JunctionNode) || !RoadGraph.IsJunctionNode(JunctionNode)) return;

	const FVector Center = RoadGraph.Nodes[JunctionNode].Location;
	const TArray<RoadStrips::FResolvedJunctionArm> ResolvedArms = RoadStrips::ResolveJunctionArms(
		RoadGraph,
		GlobalCoordinates.Get(),
		JunctionNode,
		IntersectionSize,
		[this](int32 E) { return GetRoadHalfWidth(GetEdgeOSMUserData(E)); });
	TArray<RoadStrips::FJunctionArm> Arms;
	Arms.Reserve(ResolvedArms.Num());
	for (const RoadStrips::FResolvedJunctionArm& Resolved : ResolvedArms)
	{
		RoadStrips::FJunctionArm& Arm = Arms.AddDefaulted_GetRef();
		Arm.Curves.Reserve(Resolved.EdgeIndices.Num());
		for (int32 k = 0; k < Resolved.EdgeIndices.Num(); k++)
		{
			const FRoadEdgeSplineData* Data = EdgeSplineData.Find(Resolved.EdgeIndices[k]);
			Arm.Curves.Add(RoadStrips::BuildEdgeCurve(
				RoadGraph,
				Resolved.EdgeIndices[k],
				Resolved.NodeIndices[k],
				Data ? Data->BlendedStartTangent : TOptional<FVector>(),
				Data ? Data->BlendedEndTangent : TOptional<FVector>()));
		}
		Arm.TEnd = Resolved.LastEdgeTEnd;
		Arm.HalfWidth = Resolved.HalfWidth;
		if (Arm.TEnd >= 1.0) Arm.EndTaper = FindWidthChange(Resolved.NodeIndices.Last(), Resolved.EdgeIndices.Last(), Arm.HalfWidth);
	}

	const FVector RelativeLocation = GetActorTransform().InverseTransformPosition(Center);
	if (TSharedPtr<std::atomic<bool>, ESPMode::ThreadSafe>* ExistingToken = JunctionFillCancelTokens.Find(JunctionNode); ExistingToken && *ExistingToken)
		(*ExistingToken)->store(true, std::memory_order_relaxed);
	TSharedPtr<std::atomic<bool>, ESPMode::ThreadSafe> CancelToken = MakeShared<std::atomic<bool>, ESPMode::ThreadSafe>(false);
	JunctionFillCancelTokens.Add(JunctionNode, CancelToken);
	const TArray<float> CustomPrimitiveData = MakeStripPrimitiveData(false, 0.0);

	DrapeSurfaceAsync(
		[Center, Arms = MoveTemp(Arms), Settings = StripSettings(*this)](const UGlobalCoordinates* Coordinates, RoadStrips::FSurfaceMesh& OutSurface)
		{
			OutSurface = RoadStrips::MakeJunctionSurface(Center, Coordinates, Arms, Settings);
			return OutSurface.Mesh.TriangleCount() > 0;
		},
		RelativeLocation,
		[JunctionNode, CancelToken, RelativeLocation, CustomPrimitiveData](ARoadsFromSplines& This, FDynamicMesh3&& Mesh)
		{
			if (CancelToken->load(std::memory_order_relaxed)) return;
			if (!This.RoadGraph.Nodes.IsValidIndex(JunctionNode) || !This.RoadGraph.IsJunctionNode(JunctionNode)) return;

			if (TObjectPtr<UDynamicMeshComponent>* Existing = This.JunctionFillMeshComponents.Find(JunctionNode); Existing && IsValid(*Existing))
				(*Existing)->DestroyComponent();

			UMaterialInterface* Material = IsValid(This.JunctionFillMaterial) ? This.JunctionFillMaterial.Get() : This.RoadMaterial.Get();
			UDynamicMeshComponent* Component = This.SpawnSurfaceComponent(RelativeLocation, FQuat::Identity, MoveTemp(Mesh), Material, CustomPrimitiveData);
			This.JunctionFillMeshComponents.Add(JunctionNode, Component);
			if (TSharedPtr<std::atomic<bool>, ESPMode::ThreadSafe>* CurrentToken = This.JunctionFillCancelTokens.Find(JunctionNode); CurrentToken && *CurrentToken == CancelToken)
				This.JunctionFillCancelTokens.Remove(JunctionNode);
			if (This.bPushBuildingsOnSpawn) This.PushOverlappingBuildings(Component);
		},
		CancelToken);
}

void ARoadsFromSplines::CancelPendingDrapes()
{
	DrapeQueue.CancelAll();
	for (TPair<int32, TSharedPtr<std::atomic<bool>, ESPMode::ThreadSafe>>& Pair : JunctionFillCancelTokens)
		if (Pair.Value) Pair.Value->store(true, std::memory_order_relaxed);
	JunctionFillCancelTokens.Empty();
	for (TPair<int32, FStripGroup>& Pair : StripGroups)
		if (Pair.Value.PendingCancel) Pair.Value.PendingCancel->store(true, std::memory_order_relaxed);
}

void ARoadsFromSplines::DrapeSurfaceAsync(TUniqueFunction<bool(const UGlobalCoordinates*, RoadStrips::FSurfaceMesh&)> MakeSurface, const FVector& RelativeLocation, TFunction<void(ARoadsFromSplines&, FDynamicMesh3&&)> Commit, TSharedPtr<std::atomic<bool>, ESPMode::ThreadSafe> CancelToken)
{
	if (IsEngineExitRequested() || !IsValid(GetWorld()) || GetWorld()->bIsTearingDown) return;

	TWeakObjectPtr<ARoadsFromSplines> WeakThis(this);
	DrapeQueue.Enqueue(
		RoadStrips::FSurfaceSampler{ GetWorld(), LandscapeSurfaceFilter, GlobalCoordinates },
		bConformToTerrainRidges,
		FTransform(RelativeLocation) * GetActorTransform(),
		MaxConcurrentDrapeTasks,
		MoveTemp(MakeSurface),
		[WeakThis, Commit = MoveTemp(Commit)](FDynamicMesh3&& Mesh)
		{
			ARoadsFromSplines* This = WeakThis.Get();
			if (IsValid(This) && IsValid(This->GetWorld()) && !This->GetWorld()->bIsTearingDown && Commit)
			{
				Commit(*This, MoveTemp(Mesh));
			}
		},
		MoveTemp(CancelToken));
}

TArray<float> ARoadsFromSplines::MakeStripPrimitiveData(bool bMarkings, double HalfWidth) const
{
	TArray<float> Data;
	auto Set = [&](int32 Index, float Value)
	{
		if (Index < 0) return;
		if (Data.Num() <= Index) Data.SetNumZeroed(Index + 1);
		Data[Index] = Value;
	};
	Set(MarkingsPrimitiveDataIndex, bMarkings ? 1.f : 0.f);
	Set(HalfWidthPrimitiveDataIndex, static_cast<float>(HalfWidth / 100.0));
	return Data;
}

UDynamicMeshComponent* ARoadsFromSplines::SpawnSurfaceComponent(const FVector& RelativeLocation, const FQuat& RelativeRotation, FDynamicMesh3&& Mesh, UMaterialInterface* Material, const TArray<float>& CustomPrimitiveData)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR(__FUNCTION__);

	UDynamicMeshComponent* Component = NewObject<ULCDynamicMeshComponent>(RootComponent);
	Component->SetMobility(EComponentMobility::Static);
	Component->AttachToComponent(RootComponent, FAttachmentTransformRules::KeepRelativeTransform);
	Component->CreationMethod = EComponentCreationMethod::Instance;
	Component->bUseAsyncCooking = true;
	Component->SetCollisionEnabled(bDisableCollision ? ECollisionEnabled::NoCollision : ECollisionEnabled::QueryAndPhysics);
	Component->SetCollisionProfileName(bDisableCollision ? TEXT("NoCollision") : TEXT("BlockAll"));
	Component->bEnableComplexCollision = true;
	Component->SetComplexAsSimpleCollisionEnabled(true, false);
	Component->SetTangentsType(EDynamicMeshComponentTangentsMode::AutoCalculated);
	Component->SetCastShadow(bCastShadow);
	Component->bAffectDistanceFieldLighting = bAffectDistanceFieldLighting;
	Component->bAffectDynamicIndirectLighting = false;
	Component->SetCanEverAffectNavigation(false);
	Component->bReceivesDecals = bRoadsReceiveDecals;
	Component->bRenderCustomDepth = bRoadsRenderCustomDepth;
	Component->CustomDepthStencilValue = FMath::Clamp(RoadsCustomDepthStencilValue, 0, 255);
	Component->SetRelativeLocationAndRotation(RelativeLocation, RelativeRotation);
	for (int32 Index = 0; Index < CustomPrimitiveData.Num(); Index++)
		Component->SetDefaultCustomPrimitiveDataFloat(Index, CustomPrimitiveData[Index]);
	if (IsValid(Material)) Component->SetMaterial(0, Material);

	const bool bHasTriangles = Mesh.TriangleCount() > 0;
	Component->bDeferCollisionUpdates = true;
	Component->RegisterComponent();
	AddInstanceComponent(Component);
	if (bHasTriangles) Component->SetMesh(MoveTemp(Mesh));
	Component->bDeferCollisionUpdates = false;
	if (bHasTriangles && !bDisableCollision) Component->UpdateCollision(false);
	return Component;
}

void ARoadsFromSplines::CreateMeshesForJunctions(const TArray<int32>& TouchedNodeIndices)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR(__FUNCTION__);

	for (int32 NodeIndex : TouchedNodeIndices)
	{
		if (!RoadGraph.Nodes.IsValidIndex(NodeIndex) || !RoadGraph.Nodes[NodeIndex].bValid) continue;

		const bool bIsJunction = RoadGraph.IsJunctionNode(NodeIndex);
		UE_LOG(LogBuildingsFromSplines, Verbose, TEXT("CreateMeshesForJunctions: Node %d IsJunction=%d Degree=%d"),
			NodeIndex, bIsJunction, RoadGraph.Nodes[NodeIndex].EdgeIndices.Num());

		if (!bIsJunction)
		{
			for (const int32 EdgeIndex : RoadGraph.GetValidEdges(NodeIndex))
			{
				if (IsEdgeOwnedByJunction(EdgeIndex))
				{
					UE_LOG(LogBuildingsFromSplines, Verbose, TEXT("  Node %d skip Edge %d (owned by junction)"), NodeIndex, EdgeIndex);
					continue;
				}
				FRoadEdgeSplineData* Data = EdgeSplineData.Find(EdgeIndex);
				if (Data && !Data->MeshComponent.IsValid() && !Data->bMeshSpawnPending)
				{
					UE_LOG(LogBuildingsFromSplines, Verbose, TEXT("  Node %d meshing plain Edge %d"), NodeIndex, EdgeIndex);
					CreateEdgeMesh(EdgeIndex);
				}
			}
			continue;
		}

		if (MeshMode == ERoadMeshMode::TerrainStrips)
		{
			CreateStripJunction(NodeIndex);
			continue;
		}

		if (!IsValid(IntersectionMesh))
		{
			UE_LOG(LogBuildingsFromSplines, Verbose, TEXT("  Node %d is a junction, IntersectionMesh unset -> leaving unmeshed"), NodeIndex);
			continue;
		}

		if (JunctionFillMode == ERoadJunctionFillMode::CurvyCorners)
		{
			CreateCurvyJunctionMeshes(NodeIndex);
		}
		else
		{
			CreateStraightJunctionMeshes(NodeIndex);
		}
	}
}

bool ARoadsFromSplines::OnGenerate(FName SpawnedActorsPathOverride, bool bIsUserInitiated)
{
	return GenerateRoads(bIsUserInitiated);
}

TArray<UObject*> ARoadsFromSplines::GetGeneratedObjects() const
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR(__FUNCTION__);
	TArray<UObject*> GeneratedObjects;
	for (auto &SplineMeshComponent: SplineMeshComponents)
		if (IsValid(SplineMeshComponent)) GeneratedObjects.Add(SplineMeshComponent);
	for (auto &CornerMeshComponent: CornerMeshComponents)
		if (IsValid(CornerMeshComponent)) GeneratedObjects.Add(CornerMeshComponent);

	for (auto &[i, DynamicMeshComponent] : JunctionFillMeshComponents)
		if (IsValid(DynamicMeshComponent)) GeneratedObjects.Add(DynamicMeshComponent);

	TArray<USplineMeshComponent*> OwnedSplineMeshes;
	GetComponents<USplineMeshComponent>(OwnedSplineMeshes);
	for (USplineMeshComponent* Component : OwnedSplineMeshes)
		if (IsValid(Component)) GeneratedObjects.AddUnique(Component);

	TArray<UDynamicMeshComponent*> OwnedDynamicMeshes;
	GetComponents<UDynamicMeshComponent>(OwnedDynamicMeshes);
	for (UDynamicMeshComponent* Component : OwnedDynamicMeshes)
		if (IsValid(Component)) GeneratedObjects.AddUnique(Component);

	return GeneratedObjects;
}

void ARoadsFromSplines::OnObjectsEvicted(const ILCGenerator* Source, const TSet<UObject*>& Objects)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR(__FUNCTION__);

	const TSet<TObjectPtr<USplineComponent>> Splines = ULCBlueprintLibrary::GetSplineComponents(Objects);
	if (Splines.IsEmpty()) return;
	for (USplineComponent* Spline : Splines) SplineToEdgeIndices.Remove(Spline);

	TArray<int32> EvictedEdges;
	for (const TPair<int32, FRoadEdgeSplineData>& Edge : EdgeSplineData)
	{
		if (Splines.Contains(Edge.Value.OriginalSplineComponent.Get())) EvictedEdges.Add(Edge.Key);
	}
	if (EvictedEdges.IsEmpty()) return;

	TSet<int32> TouchedNodes;
	for (int32 EdgeIndex : EvictedEdges)
	{
		if (RoadGraph.Edges.IsValidIndex(EdgeIndex))
		{
			TouchedNodes.Add(RoadGraph.Edges[EdgeIndex].StartNodeIndex);
			TouchedNodes.Add(RoadGraph.Edges[EdgeIndex].EndNodeIndex);
		}
		DestroyEdgeMesh(EdgeIndex, &TouchedNodes);
		EdgeSplineData.Remove(EdgeIndex);
		RoadGraph.DeleteEdge(EdgeIndex);
	}
	RebuildMeshesAtNodes(TouchedNodes.Array());
}

bool ARoadsFromSplines::Cleanup_Implementation(bool bSkipPrompt)
{
	ResetCancelIfIdle();
	TRACE_CPUPROFILER_EVENT_SCOPE_STR(__FUNCTION__);

	TWeakObjectPtr<ARoadsFromSplines> WeakThis(this);
	bool bDeleteFailed = false;

	bool bOk = Concurrency::RunOnGameThreadAndWait([&, WeakThis]() {
		if (!WeakThis.IsValid()) return false;

		WeakThis->Modify();

		if (!WeakThis->DeleteGeneratedObjects(bSkipPrompt))
		{
			bDeleteFailed = true;
			return false;
		}

		WeakThis->CancelPendingDrapes();
		WeakThis->SplineMeshComponents.Empty();
		WeakThis->CornerMeshComponents.Empty();
		WeakThis->RoadGraph.Reset();
		WeakThis->SplineToEdgeIndices.Empty();
		WeakThis->EdgeSplineData.Empty();
		WeakThis->StripGroups.Empty();
		WeakThis->MaxObservedRoadHalfWidth = 0.0;
		WeakThis->JunctionMeshComponents.Empty();
		WeakThis->JunctionFillMeshComponents.Empty();
		WeakThis->ClearPendingBuildingPushes();

		if (IsValid(WeakThis->GetWorld()))
			FlushPersistentDebugLines(WeakThis->GetWorld());

		return true;
	});

	if (!bOk && !bDeleteFailed)
		UE_LOG(LogBuildingsFromSplines, Warning, TEXT("Cleanup_Implementation: actor no longer valid before cleanup could run -- aborting"));

	return bOk;
}

void ARoadsFromSplines::Destroyed()
{
	Execute_Cleanup(this, true);
	Super::Destroyed();
}

void ARoadsFromSplines::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	CancelPendingDrapes();
	ClearPendingBuildingPushes();
	Super::EndPlay(EndPlayReason);
}

void ARoadsFromSplines::ClearRoads()
{
	Execute_Cleanup(this, false);
}

bool ARoadsFromSplines::GenerateRoads(bool bIsUserInitiated)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR(__FUNCTION__);

	if (MeshMode == ERoadMeshMode::SplineMeshes && IsValid(IntersectionMesh) && !IntersectionMesh->bAllowCPUAccess)
	{
		LCReporter::ShowError(FText::Format(
			LOCTEXT("IntersectionMeshNoCPUAccess", "Enable 'Allow CPU Access' on the intersection mesh '{0}': the junction fill needs its vertex data."),
			FText::FromString(IntersectionMesh->GetName())
		));
		return false;
	}

	TWeakObjectPtr<ARoadsFromSplines> WeakThis(this);

	if (bDeleteOldRoadsWhenCreatingRoads)
	{
		if (!Execute_Cleanup(this, !bIsUserInitiated)) return false;
	}

	TArray<TWeakObjectPtr<USplineComponent>> PendingSplines;
	if (!Concurrency::RunOnGameThreadAndWait([WeakThis, &PendingSplines, bIsUserInitiated]() {
		if (!WeakThis.IsValid() || !IsValid(WeakThis->GetWorld()) || WeakThis->GetWorld()->bIsTearingDown) return false;
		UWorld* LocalWorld = WeakThis->GetWorld();
		WeakThis->Modify();
		WeakThis->GlobalCoordinates = ALevelCoordinates::GetGlobalCoordinatesFor(WeakThis.Get(), false).Get();
		WeakThis->RoadGraph.JoinDistance = WeakThis->JoinDistance;
		WeakThis->RoadGraph.IntersectionClearRadius = (WeakThis->MeshMode == ERoadMeshMode::TerrainStrips) ? WeakThis->JoinDistance : WeakThis->IntersectionSize;
		for (USplineComponent* SplineComponent : ULCBlueprintLibrary::FindSplineComponents(LocalWorld, bIsUserInitiated, WeakThis->SplinesTag, WeakThis->SplineComponentsTag))
		{
			if (!WeakThis->SplineToEdgeIndices.Contains(SplineComponent)) PendingSplines.Emplace(SplineComponent);
		}
		if (WeakThis->MeshMode == ERoadMeshMode::TerrainStrips || WeakThis->bAdaptSplineMeshRollToLandscape)
		{
			FLCSurfaceFilter Filter = FLCSurfaceFilter::FromSelection(LocalWorld, WeakThis->LandscapeSelection);
			if (!Filter.IsValid()) return false;
			WeakThis->LandscapeSurfaceFilter = MakeShared<FLCSurfaceFilter>(MoveTemp(Filter));
			return true;
		}
		else
			return true;
	}))
	{
		return false;
	}

	struct FSplineBuildEntry
	{
		TWeakObjectPtr<USplineComponent> Spline;
		TArray<FVector> Points;
		TArray<FVector> Tangents;
		bool bClosedLoop = false;
	};

	TSharedRef<TArray<FSplineBuildEntry>, ESPMode::ThreadSafe> Entries = MakeShared<TArray<FSplineBuildEntry>, ESPMode::ThreadSafe>();
	Entries->Reserve(PendingSplines.Num());

	for (const TWeakObjectPtr<USplineComponent>& NewSpline : PendingSplines)
	{
		if (Concurrency::IsCancelRequested()) return false;
		TArray<FVector> Points;
		TArray<FVector> Tangents;
		bool bClosedLoop = false;
		{
			FGCScopeGuard GCGuard;
			USplineComponent* SplineComponent = NewSpline.Get();
			if (!IsValid(SplineComponent)) continue;
			bClosedLoop = SplineComponent->IsClosedLoop();
			if (bResampleSplines)
			{
				if (!BuildResampledPoints(SplineComponent, SplineMaxSpacing, Points, Tangents))
					continue;
			}
			else
			{
				const int32 NumPoints = SplineComponent->GetNumberOfSplinePoints();
				Points.Reserve(NumPoints);
				Tangents.Reserve(NumPoints);
				for (int32 i = 0; i < NumPoints; i++)
				{
					Points.Add(SplineComponent->GetLocationAtSplinePoint(i, ESplineCoordinateSpace::World));
					Tangents.Add(SplineComponent->GetTangentAtSplinePoint(i, ESplineCoordinateSpace::World));
				}
			}
		}

		if (Points.Num() < 2) continue;

		FSplineBuildEntry& Entry = Entries->AddDefaulted_GetRef();
		Entry.Spline = NewSpline;
		Entry.Points = MoveTemp(Points);
		Entry.Tangents = MoveTemp(Tangents);
		Entry.bClosedLoop = bClosedLoop;
	}

	struct FGenerateRoadsBatchState
	{
		TArray<int32> AllNewEdges;
		TSet<int32> AllTouchedNodes;
	};
	TSharedRef<FGenerateRoadsBatchState, ESPMode::ThreadSafe> BatchState = MakeShared<FGenerateRoadsBatchState, ESPMode::ThreadSafe>();

	if (!Entries->IsEmpty())
	{
		if (!Concurrency::RunManyOnGameThreadThrottledAndWait(Entries->Num(), [WeakThis, Entries, BatchState](int32 Index) {
			if (!WeakThis.IsValid() || !IsValid(WeakThis->GetWorld()) || WeakThis->GetWorld()->bIsTearingDown) return false;
			const FSplineBuildEntry& Entry = (*Entries)[Index];
			USplineComponent* SplineComponent = Entry.Spline.Get();
			if (!IsValid(SplineComponent) || !IsValid(SplineComponent->GetOwner()) || SplineComponent->GetOwner()->IsActorBeingDestroyed()) return true;
			WeakThis->BuildEdgesForSpline(SplineComponent, Entry.Points, Entry.Tangents, Entry.bClosedLoop, BatchState->AllNewEdges, BatchState->AllTouchedNodes);
			return true;
		}))
		{
			return false;
		}
	}

	if (!BatchState->AllTouchedNodes.IsEmpty() || !BatchState->AllNewEdges.IsEmpty())
	{
		if (Concurrency::IsCancelRequested()) return false;
		if (!Concurrency::RunOnGameThreadThrottledAndWait([WeakThis, BatchState]() {
			if (!WeakThis.IsValid() || !IsValid(WeakThis->GetWorld()) || WeakThis->GetWorld()->bIsTearingDown) return false;
			WeakThis->RebuildMeshesAtNodes(BatchState->AllTouchedNodes.Array());
			WeakThis->CreateMeshesForNewEdges(BatchState->AllNewEdges);
			return true;
		}))
		{
			return false;
		}
	}

	if (bShowDebugGraph) DebugDrawGraph();

	UE_LOG(LogBuildingsFromSplines, Log, TEXT("Road graph now has %d nodes and %d edges"), RoadGraph.Nodes.Num(), RoadGraph.Edges.Num());

	return true;
}

FVector ARoadsFromSplines::LocalUp(const FVector& World) const
{
	const UGlobalCoordinates* CurrentGlobalCoordinates = GlobalCoordinates.Get();
	if (!CurrentGlobalCoordinates)
	{
		CurrentGlobalCoordinates = ALevelCoordinates::GetGlobalCoordinatesFor(this, false);
	}
	if (!UGlobalCoordinates::IsSphere(CurrentGlobalCoordinates)) return FVector::UpVector;
	return GetActorTransform().InverseTransformVectorNoScale(UGlobalCoordinates::Up(CurrentGlobalCoordinates, World));
}

bool ARoadsFromSplines::EdgeTouchesJunction(int32 EdgeIndex) const
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR(__FUNCTION__);

	if (!RoadGraph.Edges.IsValidIndex(EdgeIndex)) return false;
	const FRoadEdge& Edge = RoadGraph.Edges[EdgeIndex];
	return RoadGraph.IsJunctionNode(Edge.StartNodeIndex) || RoadGraph.IsJunctionNode(Edge.EndNodeIndex);
}

void ARoadsFromSplines::CreateMeshesForNewEdges(const TArray<int32>& EdgeIndices)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR(__FUNCTION__);

	for (int32 EdgeIndex : EdgeIndices)
	{
		if (!RoadGraph.Edges.IsValidIndex(EdgeIndex) || !RoadGraph.Edges[EdgeIndex].bValid) continue;

		if (IsEdgeOwnedByJunction(EdgeIndex))
		{
			UE_LOG(LogBuildingsFromSplines, Verbose, TEXT("CreateMeshesForNewEdges: skip Edge %d (owned by junction)"), EdgeIndex);
			continue;
		}

		FRoadEdgeSplineData* Data = EdgeSplineData.Find(EdgeIndex);
		if (Data && (Data->MeshComponent.IsValid() || Data->bMeshSpawnPending))
		{
			UE_LOG(LogBuildingsFromSplines, Verbose, TEXT("CreateMeshesForNewEdges: Edge %d already meshed"), EdgeIndex);
			continue;
		}

		UE_LOG(LogBuildingsFromSplines, Verbose, TEXT("CreateMeshesForNewEdges: meshing Edge %d"), EdgeIndex);
		CreateEdgeMesh(EdgeIndex);
	}
}

USplineMeshComponent* ARoadsFromSplines::SpawnSplineMeshComponent(const FEdgeSplinePoints& Points, UStaticMesh* Mesh, const float DefaultMeshLength)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR(__FUNCTION__);

	if (!IsValid(RootComponent)) return nullptr;
	if (!IsValid(Mesh) || WidthScale == 0 || HeightScale == 0) return nullptr;

	USplineMeshComponent* MeshComponent = NewObject<USplineMeshComponent>(RootComponent);
	if (!IsValid(MeshComponent)) return nullptr;

	MeshComponent->AttachToComponent(RootComponent, FAttachmentTransformRules::KeepRelativeTransform);
	MeshComponent->SetStaticMesh(Mesh);
	MeshComponent->SetForwardAxis(RoadMeshAxis, false);
	const FVector Pivot = (Points.StartLocal + Points.EndLocal) * 0.5;
	MeshComponent->SetRelativeLocation(Pivot);
	if (UGlobalCoordinates::IsSphere(GlobalCoordinates.Get())) MeshComponent->SetSplineUpDir(LocalUp(GetActorTransform().TransformPosition(Pivot)), false);
	MeshComponent->SetStartAndEnd(Points.StartLocal - Pivot, Points.StartTangentLocal, Points.EndLocal - Pivot, Points.EndTangentLocal, false);
	ApplyLandscapeRoll(MeshComponent, Points);
	MeshComponent->SetStartScale(FVector2D(WidthScale, HeightScale), false);
	MeshComponent->SetEndScale(FVector2D(WidthScale, HeightScale), false);
	MeshComponent->SetCollisionProfileName(bDisableCollision ? TEXT("NoCollision") : TEXT("BlockAll"));
	MeshComponent->SetGenerateOverlapEvents(false);
	MeshComponent->SetCastShadow(bCastShadow);
	MeshComponent->bAffectDistanceFieldLighting = bAffectDistanceFieldLighting;
	MeshComponent->bReceivesDecals = bRoadsReceiveDecals;
	MeshComponent->bRenderCustomDepth = bRoadsRenderCustomDepth;
	MeshComponent->CustomDepthStencilValue = FMath::Clamp(RoadsCustomDepthStencilValue, 0, 255);
	MeshComponent->SetbNeverNeedsCookedCollisionData(bDisableCollision);
	UWorld* MeshWorld = GetWorld();
	if ((!bDisableCollision || (IsValid(MeshWorld) && !MeshWorld->IsGameWorld())) && IsValid(Mesh->GetBodySetup()))
	{
		MeshComponent->BodySetup = NewObject<UBodySetup>(MeshComponent);
	}

	const float Tiling = DefaultMeshLength > KINDA_SMALL_NUMBER
		? (Points.TilingLength != 0.0 ? Points.TilingLength : FVector::Dist(Points.StartLocal, Points.EndLocal)) / DefaultMeshLength
		: 0.0f;

	if (DefaultMeshLength > KINDA_SMALL_NUMBER && bUseCustomPrimitiveData)
	{
		if (UVTilingPrimitiveDataIndex >= 0) MeshComponent->SetDefaultCustomPrimitiveDataFloat(UVTilingPrimitiveDataIndex, Tiling);
		if (TilingOffsetPrimitiveDataIndex >= 0) MeshComponent->SetDefaultCustomPrimitiveDataFloat(TilingOffsetPrimitiveDataIndex, Points.TilingOffset);
	}

	MeshComponent->MarkRenderStateDirty();
	MeshComponent->CreationMethod = EComponentCreationMethod::Instance;
	MeshComponent->RegisterComponent();
	AddInstanceComponent(MeshComponent);
	
	if (DefaultMeshLength > KINDA_SMALL_NUMBER && !bUseCustomPrimitiveData)
	{
		if (UMaterialInstanceDynamic* DynMaterial = MeshComponent->CreateAndSetMaterialInstanceDynamic(0))
		{
			auto SetEverywhere = [&](FName ParamName, float Value)
			{
				if (ParamName.IsNone()) return;

				DynMaterial->SetScalarParameterValue(ParamName, Value);

				// Also set the param value inside material layers
				FMaterialLayersFunctions MaterialLayers;
				if (DynMaterial->GetMaterialLayers(MaterialLayers))
				{
					for (int32 LayerIndex = 0; LayerIndex < MaterialLayers.Layers.Num(); LayerIndex++)
					{
						DynMaterial->SetScalarParameterValueByInfo(
							FMaterialParameterInfo(ParamName, EMaterialParameterAssociation::LayerParameter, LayerIndex),
							Value);
					}
				}
			};

			SetEverywhere(UVTilingParameterName, Tiling);
			SetEverywhere(TilingOffsetParameterName, Points.TilingOffset);
		}
	}

	if (bPushBuildingsOnSpawn)
	{
		TWeakObjectPtr<ARoadsFromSplines> WeakThis(this);
		TWeakObjectPtr<USplineMeshComponent> WeakMesh(MeshComponent);
		Concurrency::RunOnGameThreadThrottled([WeakThis, WeakMesh]() {
			if (WeakThis.IsValid() && WeakMesh.IsValid())
				WeakThis->PushOverlappingBuildings(WeakMesh.Get());
		});
	}

	return MeshComponent;
}

UPrimitiveComponent* ARoadsFromSplines::DetachEdgeMesh(int32 EdgeIndex, TSet<int32>* OutOrphanedNodes)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR(__FUNCTION__);

	FRoadEdgeSplineData* Data = EdgeSplineData.Find(EdgeIndex);
	if (!Data) return nullptr;

	if (Data->StripGroupId != INDEX_NONE)
	{
		const int32 GroupId = Data->StripGroupId;
		FStripGroup Group;
		if (StripGroups.RemoveAndCopyValue(GroupId, Group))
		{
			if (Group.PendingCancel) Group.PendingCancel->store(true, std::memory_order_relaxed);
			for (const int32 SiblingEdge : Group.EdgeIndices)
			{
				if (FRoadEdgeSplineData* SiblingData = EdgeSplineData.Find(SiblingEdge))
				{
					SiblingData->StripGroupId = INDEX_NONE;
					SiblingData->MeshComponent.Reset();
					SiblingData->bMeshSpawnPending = false;
					SiblingData->MeshGeneration = ++MeshGenerationCounter;
				}
				if (OutOrphanedNodes && SiblingEdge != EdgeIndex && RoadGraph.Edges.IsValidIndex(SiblingEdge) && RoadGraph.Edges[SiblingEdge].bValid)
				{
					OutOrphanedNodes->Add(RoadGraph.Edges[SiblingEdge].StartNodeIndex);
					OutOrphanedNodes->Add(RoadGraph.Edges[SiblingEdge].EndNodeIndex);
				}
			}
			UDynamicMeshComponent* GroupMesh = Group.MeshComponent.Get();
			return IsValid(GroupMesh) ? GroupMesh : nullptr;
		}
		Data->StripGroupId = INDEX_NONE;
	}

	Data->MeshGeneration = ++MeshGenerationCounter;
	Data->bMeshSpawnPending = false;
	UPrimitiveComponent* Mesh = Data->MeshComponent.Get();
	Data->MeshComponent.Reset();
	if (!IsValid(Mesh)) return nullptr;

	SplineMeshComponents.Remove(Cast<USplineMeshComponent>(Mesh));
	return Mesh;
}

void ARoadsFromSplines::DestroyEdgeMesh(int32 EdgeIndex, TSet<int32>* OutOrphanedNodes)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR(__FUNCTION__);

	if (UPrimitiveComponent* Mesh = DetachEdgeMesh(EdgeIndex, OutOrphanedNodes))
	{
		TWeakObjectPtr<ARoadsFromSplines> WeakThis(this);
		TWeakObjectPtr<UPrimitiveComponent> WeakMesh(Mesh);
		Concurrency::RunOnGameThreadThrottled([WeakThis, WeakMesh]() {
			if (!WeakThis.IsValid() || !IsValid(WeakThis->GetWorld())) return;
			if (UPrimitiveComponent* Mesh = WeakMesh.Get()) Mesh->DestroyComponent();
		});
	}
}

bool ARoadsFromSplines::CreateSplineMeshForEdge(int32 EdgeIndex, float ZStagger)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR(__FUNCTION__);
	
	FRoadEdgeSplineData* Data = EdgeSplineData.Find(EdgeIndex);
	if (!Data || !IsValid(RoadMesh)) return false;
	if (!RoadGraph.Edges.IsValidIndex(EdgeIndex) || !RoadGraph.Edges[EdgeIndex].bValid) return false;

	const FRoadEdge& Edge = RoadGraph.Edges[EdgeIndex];
	const FVector StartWorld = RoadGraph.Nodes[Edge.StartNodeIndex].Location;
	const FVector EndWorld = RoadGraph.Nodes[Edge.EndNodeIndex].Location;
	const FVector StartTangent = Edge.StartTangentWorld;
	const FVector EndTangent = Edge.EndTangentWorld;

	const int32 CapturedStartNode = Edge.StartNodeIndex;
	const int32 CapturedEndNode = Edge.EndNodeIndex;
	
	UE_LOG(LogBuildingsFromSplines, Verbose, TEXT("CreateSplineMeshForEdge: From %s to %s"), *StartWorld.ToString(), *EndWorld.ToString());

	const FTransform& ActorTransform = GetActorTransform();

	const double EdgeLength = FVector::Dist(StartWorld, EndWorld);
	FVector StartTangentWorld = Data->BlendedStartTangent.Get(StartTangent);
	FVector EndTangentWorld   = Data->BlendedEndTangent.Get(EndTangent);
	StartTangentWorld = StartTangentWorld.GetSafeNormal() * EdgeLength;
	EndTangentWorld   = EndTangentWorld.GetSafeNormal()   * EdgeLength;

	FEdgeSplinePoints Points;
	Points.StartLocal = ActorTransform.InverseTransformPosition(StartWorld) + LocalUp(StartWorld) * ZStagger;
	Points.EndLocal   = ActorTransform.InverseTransformPosition(EndWorld) + LocalUp(EndWorld) * ZStagger;
	Points.StartTangentLocal = ActorTransform.InverseTransformVector(StartTangentWorld);
	Points.EndTangentLocal   = ActorTransform.InverseTransformVector(EndTangentWorld);

	double StartDistance, TilingLength;
	ComputeEdgeTiling(*Data, StartWorld, EndWorld, StartDistance, TilingLength);
	Points.TilingOffset = (DefaultRoadMeshLength > KINDA_SMALL_NUMBER) ? FMath::Fmod(StartDistance / DefaultRoadMeshLength, 1.0) : 0.0;
	Points.TilingLength = TilingLength;

	// claim synchronously so a second caller doesn't re-queue before this runs
	Data->bMeshSpawnPending = true; 
	const uint64 Generation = Data->MeshGeneration = ++MeshGenerationCounter;

	TWeakObjectPtr<ARoadsFromSplines> WeakThis(this);
	Concurrency::RunOnGameThreadThrottled([WeakThis, EdgeIndex, Generation, Points = MoveTemp(Points), CapturedStartNode, CapturedEndNode]() {
		if (!WeakThis.IsValid() || !IsValid(WeakThis->GetWorld())) return;

		FRoadEdgeSplineData* Data = WeakThis->EdgeSplineData.Find(EdgeIndex);
		if (!Data || Data->MeshGeneration != Generation) return;
		Data->bMeshSpawnPending = false;

		USplineMeshComponent* Mesh = WeakThis->SpawnSplineMeshComponent(Points, WeakThis->RoadMesh, WeakThis->DefaultRoadMeshLength);
		if (!IsValid(Mesh)) return;

		const bool bEdgeStillLive = WeakThis->RoadGraph.Edges.IsValidIndex(EdgeIndex) && WeakThis->RoadGraph.Edges[EdgeIndex].bValid;
		const bool bNowTouchesJunction = bEdgeStillLive && WeakThis->EdgeTouchesJunction(EdgeIndex);
		const bool bEndpointsMoved = bEdgeStillLive &&
			(WeakThis->RoadGraph.Edges[EdgeIndex].StartNodeIndex != CapturedStartNode ||
			 WeakThis->RoadGraph.Edges[EdgeIndex].EndNodeIndex   != CapturedEndNode);

		bool bTangentsChanged = false;
		if (Data && bEdgeStillLive && !bEndpointsMoved)
		{
			const FRoadEdge& CurEdge = WeakThis->RoadGraph.Edges[EdgeIndex];
			const double CurLength = FVector::Dist(
				WeakThis->RoadGraph.Nodes[CurEdge.StartNodeIndex].Location,
				WeakThis->RoadGraph.Nodes[CurEdge.EndNodeIndex].Location);
			const FVector CurStartTangentWorld = Data->BlendedStartTangent.Get(CurEdge.StartTangentWorld).GetSafeNormal() * CurLength;
			const FVector CurEndTangentWorld   = Data->BlendedEndTangent.Get(CurEdge.EndTangentWorld).GetSafeNormal() * CurLength;
			const FTransform& CurActorTransform = WeakThis->GetActorTransform();

			bTangentsChanged =
				!CurActorTransform.InverseTransformVector(CurStartTangentWorld).Equals(Points.StartTangentLocal, 0.1) ||
				!CurActorTransform.InverseTransformVector(CurEndTangentWorld).Equals(Points.EndTangentLocal, 0.1);

			if (bTangentsChanged)
			{
				UE_LOG(LogBuildingsFromSplines, Verbose, TEXT("CreateSplineMeshForEdge: Edge %d built with stale tangents (blend changed while spawn was queued), re-issuing"), EdgeIndex);
			}
		}

		const bool bStale = bEndpointsMoved || bTangentsChanged;

		if (!Data || !bEdgeStillLive || bNowTouchesJunction || bStale)
		{
			Mesh->DestroyComponent();
			if (Data && bEdgeStillLive && bStale && !bNowTouchesJunction)
				WeakThis->CreateSplineMeshForEdge(EdgeIndex, WeakThis->ZOffset);

			return;
		}

		if (UPrimitiveComponent* Existing = Data->MeshComponent.Get(); IsValid(Existing))
			Existing->DestroyComponent();
		Data->MeshComponent = Mesh;
		WeakThis->SplineMeshComponents.Add(Mesh);
		WeakThis->OnSplineMeshCreated(Data->OriginalSplineComponent.Get(), Mesh);
	});
	return true;
}

bool ARoadsFromSplines::CreateEdgeMesh(int32 EdgeIndex)
{
	return MeshMode == ERoadMeshMode::TerrainStrips ? CreateStripForEdge(EdgeIndex) : CreateSplineMeshForEdge(EdgeIndex, ZOffset);
}

void ARoadsFromSplines::ComputeEdgeTiling(const FRoadEdgeSplineData& Data, const FVector& StartWorld, const FVector& EndWorld, double& OutStartDistance, double& OutLength) const
{
	OutStartDistance = 0.0;
	OutLength = 0.0;
	USplineComponent* OrigSpline = Data.OriginalSplineComponent.Get();
	if (!IsValid(OrigSpline)) return;

	OutStartDistance = OrigSpline->GetDistanceAlongSplineAtSplineInputKey(OrigSpline->FindInputKeyClosestToWorldLocation(StartWorld));
	OutLength = OrigSpline->GetDistanceAlongSplineAtSplineInputKey(OrigSpline->FindInputKeyClosestToWorldLocation(EndWorld)) - OutStartDistance;
	if (OrigSpline->IsClosedLoop())
	{
		const double SplineLength = OrigSpline->GetSplineLength();
		OutLength = FMath::Fmod(OutLength + 1.5 * SplineLength, SplineLength) - 0.5 * SplineLength;
	}
}

const UOSMUserData* ARoadsFromSplines::GetEdgeOSMUserData(int32 EdgeIndex) const
{
	const FRoadEdgeSplineData* Data = EdgeSplineData.Find(EdgeIndex);
	USplineComponent* Spline = Data ? Data->OriginalSplineComponent.Get() : nullptr;
	return IsValid(Spline) ? UOSMUserData::Get(Spline) : nullptr;
}

RoadStrips::FTaperEnd ARoadsFromSplines::FindWidthChange(int32 NodeIndex, int32 FromEdge, double ReferenceHalfWidth) const
{
	RoadStrips::FTaperEnd Result;
	int32 Node = NodeIndex;
	int32 Edge = FromEdge;
	double Distance = 0.0;
	for (int32 Step = 0; Step < RoadGraph.Edges.Num(); Step++)
	{
		const TArray<int32, TInlineAllocator<4>> Edges = RoadGraph.GetValidEdges(Node);
		if (Edges.Num() != 2) break;
		const int32 NextEdge = Edges[0] == Edge ? Edges[1] : Edges[0];
		const double NextHalfWidth = GetRoadHalfWidth(GetEdgeOSMUserData(NextEdge));
		if (!FMath::IsNearlyEqual(ReferenceHalfWidth, NextHalfWidth, 1.0))
		{
			Result.Distance = Distance;
			Result.TargetHalfWidth = 0.5 * (ReferenceHalfWidth + NextHalfWidth);
			break;
		}
		if (Distance >= StripWidthTaperLength) break;
		const int32 NextNode = RoadGraph.GetOtherNode(NextEdge, Node);
		if (!RoadGraph.Nodes.IsValidIndex(NextNode) || !RoadGraph.Nodes[NextNode].bValid || NextNode == NodeIndex) break;
		Distance += FVector::Dist(RoadGraph.Nodes[Node].Location, RoadGraph.Nodes[NextNode].Location);
		if (Distance >= StripWidthTaperLength) break;
		Node = NextNode;
		Edge = NextEdge;
	}
	return Result;
}

double ARoadsFromSplines::GetNodeHalfWidth(int32 NodeIndex, double FallbackHalfWidth) const
{
	const TArray<int32, TInlineAllocator<4>> Edges = RoadGraph.GetValidEdges(NodeIndex);
	if (Edges.Num() != 2) return FallbackHalfWidth;
	const double HalfWidth = GetRoadHalfWidth(GetEdgeOSMUserData(Edges[0]));
	const double OtherHalfWidth = GetRoadHalfWidth(GetEdgeOSMUserData(Edges[1]));
	if (!FMath::IsNearlyEqual(HalfWidth, OtherHalfWidth, 1.0)) return 0.5 * (HalfWidth + OtherHalfWidth);
	const RoadStrips::FTaperEnd TaperA = FindWidthChange(NodeIndex, Edges[0], HalfWidth);
	const RoadStrips::FTaperEnd TaperB = FindWidthChange(NodeIndex, Edges[1], HalfWidth);
	return RoadStrips::EvaluateTaper(HalfWidth, TaperA, TaperB, 0.0, 0.0, StripWidthTaperLength);
}

int32 ARoadsFromSplines::FindChainEnd(int32 NodeIndex, int32 FromEdge, double& OutDistance, int32& OutEndEdge) const
{
	OutDistance = 0.0;
	OutEndEdge = FromEdge;
	int32 Node = NodeIndex;
	int32 Edge = FromEdge;
	for (int32 Step = 0; Step < RoadGraph.Edges.Num(); Step++)
	{
		const TArray<int32, TInlineAllocator<4>> Edges = RoadGraph.GetValidEdges(Node);
		if (Edges.Num() != 2)
		{
			OutEndEdge = Edge;
			return Node;
		}
		Edge = Edges[0] == Edge ? Edges[1] : Edges[0];
		const int32 Next = RoadGraph.GetOtherNode(Edge, Node);
		OutDistance += FVector::Dist(RoadGraph.Nodes[Node].Location, RoadGraph.Nodes[Next].Location);
		Node = Next;
		if (Node == NodeIndex) return INDEX_NONE;
	}
	return INDEX_NONE;
}

bool ARoadsFromSplines::CreateStripGroup(const TArray<FOrientedStripEdge>& ChunkEdges, double HalfWidth, bool bHasMarkings)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR(__FUNCTION__);

	if (ChunkEdges.IsEmpty()) return false;

	const FOrientedStripEdge& FirstEdge = ChunkEdges[0];
	const FRoadEdgeSplineData* FirstData = EdgeSplineData.Find(FirstEdge.EdgeIndex);
	if (!FirstData) return false;

	double StartChain = 0.0, EndChain = 0.0;
	int32 StartEndEdge = INDEX_NONE, EndEndEdge = INDEX_NONE;
	const int32 StartEnd = FindChainEnd(FirstEdge.StartNode, FirstEdge.EdgeIndex, StartChain, StartEndEdge);
	const int32 EndEnd = FindChainEnd(FirstEdge.EndNode, FirstEdge.EdgeIndex, EndChain, EndEndEdge);

	double CurrentV = 0.0;
	double VSign = 1.0;
	if (StartEnd == INDEX_NONE || EndEnd == INDEX_NONE)
	{
		double StartDistance = 0.0, TilingLength = 0.0;
		ComputeEdgeTiling(*FirstData, RoadGraph.Nodes[FirstEdge.StartNode].Location, RoadGraph.Nodes[FirstEdge.EndNode].Location, StartDistance, TilingLength);
		CurrentV = FMath::Fmod(StartDistance, 90000.0) / 100.0;
		VSign = (TilingLength < 0.0) ? -1.0 : 1.0;
	}
	else
	{
		const bool bForward = StartEnd != EndEnd ? StartEnd < EndEnd : StartEndEdge < EndEndEdge;
		CurrentV = FMath::Fmod(bForward ? StartChain : EndChain + FirstEdge.Length, 90000.0) / 100.0;
		VSign = bForward ? 1.0 : -1.0;
	}

	TArray<RoadStrips::FEdgeStrip> Strips;
	Strips.Reserve(ChunkEdges.Num());
	FBox ChunkBounds(ForceInit);

	for (const FOrientedStripEdge& OE : ChunkEdges)
	{
		const FRoadEdgeSplineData* Data = EdgeSplineData.Find(OE.EdgeIndex);
		if (!Data || !RoadGraph.Edges.IsValidIndex(OE.EdgeIndex) || !RoadGraph.Edges[OE.EdgeIndex].bValid) return false;

		RoadStrips::FEdgeStrip& Strip = Strips.AddDefaulted_GetRef();
		Strip.Curve = RoadStrips::BuildEdgeCurve(RoadGraph, OE.EdgeIndex, OE.StartNode, Data->BlendedStartTangent, Data->BlendedEndTangent);
		ChunkBounds += Strip.Curve.P0;
		ChunkBounds += Strip.Curve.P1;

		Strip.VStart = CurrentV;
		Strip.VLength = (VSign * OE.Length) / 100.0;
		CurrentV += Strip.VLength;

		Strip.HalfWidth = HalfWidth;
		Strip.StartTaper = FindWidthChange(OE.StartNode, OE.EdgeIndex, HalfWidth);
		Strip.EndTaper = FindWidthChange(OE.EndNode, OE.EdgeIndex, HalfWidth);
	}

	const TArray<float> CustomPrimitiveData = MakeStripPrimitiveData(bHasMarkings, HalfWidth);
	const FVector RelativeLocation = GetActorTransform().InverseTransformPosition(ChunkBounds.GetCenter());

	const int32 GroupId = ++NextStripGroupId;
	TSharedPtr<std::atomic<bool>, ESPMode::ThreadSafe> CancelToken = MakeShared<std::atomic<bool>, ESPMode::ThreadSafe>(false);

	FStripGroup& Group = StripGroups.Add(GroupId);
	Group.PendingCancel = CancelToken;
	Group.EdgeIndices.Reserve(ChunkEdges.Num());

	for (const FOrientedStripEdge& OE : ChunkEdges)
	{
		Group.EdgeIndices.Add(OE.EdgeIndex);
		if (FRoadEdgeSplineData* Data = EdgeSplineData.Find(OE.EdgeIndex))
		{
			Data->StripGroupId = GroupId;
			Data->bMeshSpawnPending = true;
		}
	}

	DrapeSurfaceAsync(
		[Strips = MoveTemp(Strips), Settings = StripSettings(*this)](const UGlobalCoordinates* Coordinates, RoadStrips::FSurfaceMesh& OutSurface)
		{
			OutSurface = RoadStrips::MakeEdgeStripChain(Strips, Coordinates, Settings);
			return OutSurface.Mesh.TriangleCount() > 0;
		},
		RelativeLocation,
		[GroupId, RelativeLocation, CustomPrimitiveData](ARoadsFromSplines& This, FDynamicMesh3&& Mesh)
		{
			FStripGroup* Group = This.StripGroups.Find(GroupId);
			if (!Group) return;
			Group->PendingCancel.Reset();

			bool bAllLive = !Group->EdgeIndices.IsEmpty();
			for (const int32 EdgeIdx : Group->EdgeIndices)
			{
				const FRoadEdgeSplineData* Data = This.EdgeSplineData.Find(EdgeIdx);
				if (!Data || Data->StripGroupId != GroupId || !This.RoadGraph.Edges.IsValidIndex(EdgeIdx) || !This.RoadGraph.Edges[EdgeIdx].bValid || This.IsEdgeOwnedByJunction(EdgeIdx))
				{
					bAllLive = false;
					break;
				}
			}

			if (!bAllLive)
			{
				const TArray<int32> Siblings = Group->EdgeIndices;
				for (const int32 EdgeIdx : Siblings)
				{
					if (FRoadEdgeSplineData* Data = This.EdgeSplineData.Find(EdgeIdx); Data && Data->StripGroupId == GroupId)
					{
						Data->StripGroupId = INDEX_NONE;
						Data->bMeshSpawnPending = false;
					}
				}
				This.StripGroups.Remove(GroupId);
				for (const int32 EdgeIdx : Siblings)
					This.CreateStripForEdge(EdgeIdx);
				return;
			}

			if (UDynamicMeshComponent* Existing = Group->MeshComponent.Get(); IsValid(Existing))
				Existing->DestroyComponent();

			UDynamicMeshComponent* Component = This.SpawnSurfaceComponent(RelativeLocation, FQuat::Identity, MoveTemp(Mesh), This.RoadMaterial, CustomPrimitiveData);
			Group->MeshComponent = Component;
			for (const int32 EdgeIdx : Group->EdgeIndices)
			{
				if (FRoadEdgeSplineData* Data = This.EdgeSplineData.Find(EdgeIdx))
				{
					Data->MeshComponent = Component;
					Data->bMeshSpawnPending = false;
				}
			}
			if (This.bPushBuildingsOnSpawn) This.PushOverlappingBuildings(Component);
		},
		CancelToken);
	return true;
}

bool ARoadsFromSplines::CreateStripForEdge(int32 EdgeIndex)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR(__FUNCTION__);

	FRoadEdgeSplineData* SeedData = EdgeSplineData.Find(EdgeIndex);
	if (!SeedData || !RoadGraph.Edges.IsValidIndex(EdgeIndex) || !RoadGraph.Edges[EdgeIndex].bValid || IsEdgeOwnedByJunction(EdgeIndex)) return false;
	if (SeedData->MeshComponent.IsValid() || SeedData->bMeshSpawnPending || SeedData->StripGroupId != INDEX_NONE) return false;

	const FRoadEdge& SeedEdge = RoadGraph.Edges[EdgeIndex];
	if (FVector::Dist(RoadGraph.Nodes[SeedEdge.StartNodeIndex].Location, RoadGraph.Nodes[SeedEdge.EndNodeIndex].Location) < KINDA_SMALL_NUMBER) return false;

	const UOSMUserData* SeedOSM = GetEdgeOSMUserData(EdgeIndex);
	const double SeedHalfWidth = GetRoadHalfWidth(SeedOSM);
	const bool bSeedMarkings = HasLaneMarkings(SeedOSM);

	auto CanMergeEdge = [&](int32 CandidateEdge) -> bool
	{
		if (!RoadGraph.Edges.IsValidIndex(CandidateEdge) || !RoadGraph.Edges[CandidateEdge].bValid) return false;
		if (IsEdgeOwnedByJunction(CandidateEdge)) return false;
		const FRoadEdgeSplineData* CandidateData = EdgeSplineData.Find(CandidateEdge);
		if (!CandidateData || CandidateData->MeshComponent.IsValid() || CandidateData->bMeshSpawnPending || CandidateData->StripGroupId != INDEX_NONE) return false;
		const FRoadEdge& Candidate = RoadGraph.Edges[CandidateEdge];
		if (FVector::Dist(RoadGraph.Nodes[Candidate.StartNodeIndex].Location, RoadGraph.Nodes[Candidate.EndNodeIndex].Location) < KINDA_SMALL_NUMBER) return false;
		const UOSMUserData* CandidateOSM = GetEdgeOSMUserData(CandidateEdge);
		if (HasLaneMarkings(CandidateOSM) != bSeedMarkings) return false;
		return FMath::IsNearlyEqual(GetRoadHalfWidth(CandidateOSM), SeedHalfWidth, 1.0);
	};

	auto EdgeTangentAtNode = [&](int32 EIdx, int32 NodeIdx, bool bOutgoing) -> FVector
	{
		const FRoadEdge& E = RoadGraph.Edges[EIdx];
		const FRoadEdgeSplineData* D = EdgeSplineData.Find(EIdx);
		const bool bIsStart = (E.StartNodeIndex == NodeIdx);
		const FVector Outgoing = bIsStart
			? (D ? D->BlendedStartTangent.Get(E.StartTangentWorld) : E.StartTangentWorld)
			: -(D ? D->BlendedEndTangent.Get(E.EndTangentWorld) : E.EndTangentWorld);
		return (bOutgoing ? Outgoing : -Outgoing).GetSafeNormal();
	};

	auto CanStepAcrossNode = [&](int32 NodeIdx, int32 FromEdge, int32& OutNextEdge) -> bool
	{
		const TArray<int32, TInlineAllocator<4>> ValidEdges = RoadGraph.GetValidEdges(NodeIdx);
		if (ValidEdges.Num() != 2) return false;
		const int32 NextEdge = (ValidEdges[0] == FromEdge) ? ValidEdges[1] : ValidEdges[0];
		if (!CanMergeEdge(NextEdge)) return false;
		const FVector DirIn = (RoadGraph.Nodes[NodeIdx].Location - RoadGraph.Nodes[RoadGraph.GetOtherNode(FromEdge, NodeIdx)].Location).GetSafeNormal();
		const FVector DirOut = (RoadGraph.Nodes[RoadGraph.GetOtherNode(NextEdge, NodeIdx)].Location - RoadGraph.Nodes[NodeIdx].Location).GetSafeNormal();
		if (FVector::DotProduct(DirIn, DirOut) < 0.7) return false;
		if (FVector::DotProduct(EdgeTangentAtNode(FromEdge, NodeIdx, false), EdgeTangentAtNode(NextEdge, NodeIdx, true)) < 0.99) return false;
		OutNextEdge = NextEdge;
		return true;
	};

	int32 FirstEdge = EdgeIndex;
	int32 FirstStartNode = SeedEdge.StartNodeIndex;
	if (StripMaxChunkLength > 0.0)
	{
		TSet<int32> BackVisited;
		BackVisited.Add(FirstEdge);
		int32 PrevEdge = INDEX_NONE;
		while (CanStepAcrossNode(FirstStartNode, FirstEdge, PrevEdge) && !BackVisited.Contains(PrevEdge))
		{
			BackVisited.Add(PrevEdge);
			FirstEdge = PrevEdge;
			FirstStartNode = RoadGraph.GetOtherNode(PrevEdge, FirstStartNode);
		}
	}

	TArray<FOrientedStripEdge> Run;
	TSet<int32> ForwardVisited;
	int32 CurEdge = FirstEdge;
	int32 CurStart = FirstStartNode;
	while (true)
	{
		ForwardVisited.Add(CurEdge);
		const int32 CurEnd = RoadGraph.GetOtherNode(CurEdge, CurStart);
		const double Length = FVector::Dist(RoadGraph.Nodes[CurStart].Location, RoadGraph.Nodes[CurEnd].Location);
		Run.Add({ CurEdge, CurStart, CurEnd, Length });
		if (StripMaxChunkLength <= 0.0) break;
		int32 NextEdge = INDEX_NONE;
		if (!CanStepAcrossNode(CurEnd, CurEdge, NextEdge) || ForwardVisited.Contains(NextEdge)) break;
		CurEdge = NextEdge;
		CurStart = CurEnd;
	}

	if (Run.Num() <= 1 || StripMaxChunkLength <= 0.0)
		return CreateStripGroup(Run, SeedHalfWidth, bSeedMarkings);

	double TotalLength = 0.0;
	for (const FOrientedStripEdge& OE : Run) TotalLength += OE.Length;
	const int32 NumChunks = FMath::Max(1, FMath::CeilToInt(TotalLength / StripMaxChunkLength));
	const double TargetLength = TotalLength / NumChunks;

	bool bCreatedAny = false;
	TArray<FOrientedStripEdge> Chunk;
	double ChunkLength = 0.0;
	for (const FOrientedStripEdge& OE : Run)
	{
		if (!Chunk.IsEmpty() && (ChunkLength + OE.Length > StripMaxChunkLength || (ChunkLength >= 0.5 * TargetLength && ChunkLength + OE.Length > TargetLength * 1.15)))
		{
			bCreatedAny |= CreateStripGroup(Chunk, SeedHalfWidth, bSeedMarkings);
			Chunk.Reset();
			ChunkLength = 0.0;
		}
		Chunk.Add(OE);
		ChunkLength += OE.Length;
	}
	if (!Chunk.IsEmpty()) bCreatedAny |= CreateStripGroup(Chunk, SeedHalfWidth, bSeedMarkings);
	return bCreatedAny;
}

bool ARoadsFromSplines::ComputeLandscapeRoll(const FVector& LocationWorld, const FVector& TangentWorld, float& OutRoll, const UStaticMesh* Mesh) const
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR(__FUNCTION__);

	UWorld* World = GetWorld();
	if (!IsValid(World) || !LandscapeSurfaceFilter.IsValid()) return false;

	const FVector Up = UGlobalCoordinates::Up(GlobalCoordinates.Get(), LocationWorld);
	const FVector Forward = (TangentWorld - FVector::DotProduct(TangentWorld, Up) * Up).GetSafeNormal();
	const FVector Right = FVector::CrossProduct(Up, Forward).GetSafeNormal();
	if (Right.IsNearlyZero()) return false;

	double HalfWidth = 350.0;
	const UStaticMesh* EffectiveMesh = IsValid(Mesh) ? Mesh : RoadMesh.Get();
	if (IsValid(EffectiveMesh))
	{
		const int32 WidthAxis = (RoadMeshAxis == ESplineMeshAxis::X) ? 1 : (RoadMeshAxis == ESplineMeshAxis::Y ? 2 : 0);
		const double MeshHalfWidth = EffectiveMesh->GetBoundingBox().GetExtent()[WidthAxis] * FMath::Abs(WidthScale);
		if (MeshHalfWidth > KINDA_SMALL_NUMBER) HalfWidth = FMath::Clamp(MeshHalfWidth, 100.0, 1000.0);
	}

	FVector HitLeft, HitRight;
	{
		TRACE_CPUPROFILER_EVENT_SCOPE_STR("ComputeLandscapeRoll::LineTrace");
		if (!LandscapeUtils::GetSurfaceLocation(World, *LandscapeSurfaceFilter, GlobalCoordinates.Get(), LocationWorld - Right * HalfWidth, HitLeft, false) ||
			!LandscapeUtils::GetSurfaceLocation(World, *LandscapeSurfaceFilter, GlobalCoordinates.Get(), LocationWorld + Right * HalfWidth, HitRight, false))
		{
			return false;
		}
	}

	const double DeltaH = FVector::DotProduct(HitRight - HitLeft, Up);
	const float MaxAngleRad = FMath::DegreesToRadians(AdaptSplineMeshMaxAngle);
	OutRoll = FMath::Clamp(static_cast<float>(AdaptSplineMeshRollAlpha * FMath::Atan2(-DeltaH, 2.0 * HalfWidth)), -MaxAngleRad, MaxAngleRad);
	return true;
}

void ARoadsFromSplines::ApplyLandscapeRoll(USplineMeshComponent* MeshComponent, const FEdgeSplinePoints& Points) const
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR(__FUNCTION__);

	if (!bAdaptSplineMeshRollToLandscape || !IsValid(MeshComponent)) return;

	const UStaticMesh* Mesh = MeshComponent->GetStaticMesh();
	const FTransform& ParentTransform = GetActorTransform();
	const FVector StartWorld = ParentTransform.TransformPosition(Points.StartLocal);
	const FVector EndWorld   = ParentTransform.TransformPosition(Points.EndLocal);
	const FVector StartTangentWorld = ParentTransform.TransformVector(Points.StartTangentLocal);
	const FVector EndTangentWorld   = ParentTransform.TransformVector(Points.EndTangentLocal);

	float StartRoll;
	if (ComputeLandscapeRoll(StartWorld, StartTangentWorld, StartRoll, Mesh))
		MeshComponent->SetStartRoll(StartRoll, false);

	float EndRoll;
	if (ComputeLandscapeRoll(EndWorld, EndTangentWorld, EndRoll, Mesh))
		MeshComponent->SetEndRoll(EndRoll, false);
}

bool ARoadsFromSplines::BuildResampledPoints(USplineComponent* Source, float MaxSpacing, TArray<FVector>& OutPoints, TArray<FVector>& OutTangents) const
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR(__FUNCTION__);

	if (!IsValid(Source)) return false;

	const bool bClosedLoop = Source->IsClosedLoop();
	const int32 NumPoints = Source->GetNumberOfSplinePoints();
	if (NumPoints < 2) return false;

	const int32 NumSegments = bClosedLoop ? NumPoints : NumPoints - 1;
	const float SplineLength = Source->GetSplineLength();

	OutPoints.Add(Source->GetLocationAtSplinePoint(0, ESplineCoordinateSpace::World));
	OutTangents.Add(Source->GetTangentAtSplinePoint(0, ESplineCoordinateSpace::World));

	for (int32 i = 0; i < NumSegments; i++)
	{
		const float DistStart = Source->GetDistanceAlongSplineAtSplinePoint(i);
		const float DistEnd = (i + 1 < NumPoints) ? Source->GetDistanceAlongSplineAtSplinePoint(i + 1) : SplineLength;

		const int32 NumSubSamples = FMath::Clamp(FMath::CeilToInt((DistEnd - DistStart) / MaxSpacing), 1, 64);

		for (int32 s = 1; s < NumSubSamples; s++)
		{
			const float Distance = FMath::Lerp(DistStart, DistEnd, (float)s / NumSubSamples);
			OutPoints.Add(Source->GetLocationAtDistanceAlongSpline(Distance, ESplineCoordinateSpace::World));
			OutTangents.Add(Source->GetTangentAtDistanceAlongSpline(Distance, ESplineCoordinateSpace::World));
		}

		const int32 NextPointIndex = (i + 1) % NumPoints;
		OutPoints.Add(Source->GetLocationAtSplinePoint(NextPointIndex, ESplineCoordinateSpace::World));
		OutTangents.Add(Source->GetTangentAtSplinePoint(NextPointIndex, ESplineCoordinateSpace::World));
	}

	return true;
}

bool ARoadsFromSplines::BuildEdgesForSpline(USplineComponent* OriginalSpline, const TArray<FVector>& Points, const TArray<FVector>& Tangents, bool bClosedLoop, TArray<int32>& OutNewEdgeIndices, TSet<int32>& OutTouchedNodeIndices)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR(__FUNCTION__);

	if (Points.Num() < 2) return false;

	TSet<int32> SplitSourceEdges;
	auto RemoveEdgeRecord = [&](int32 EdgeIndex) {
		TWeakObjectPtr<USplineComponent> OwnerSpline = OriginalSpline;
		if (const FRoadEdgeSplineData* Data = EdgeSplineData.Find(EdgeIndex))
		{
			if (Data->OriginalSplineComponent.IsValid()) OwnerSpline = Data->OriginalSplineComponent;
		}
		EdgeSplineData.Remove(EdgeIndex);
		if (TArray<int32>* Indices = SplineToEdgeIndices.Find(OwnerSpline))
			Indices->RemoveSwap(EdgeIndex);
	};

	auto OnEdgeSplit = [&](int32 NewEdgeIndex, int32 SourceEdgeIndex) {
		DestroyEdgeMesh(SourceEdgeIndex, &OutTouchedNodeIndices);
		SplitSourceEdges.Add(SourceEdgeIndex);
		if (NewEdgeIndex == INDEX_NONE) return;

		const FRoadEdgeSplineData* SourceData = EdgeSplineData.Find(SourceEdgeIndex);
		const TWeakObjectPtr<USplineComponent> SourceSpline = (SourceData && SourceData->OriginalSplineComponent.IsValid())
			? SourceData->OriginalSplineComponent
			: TWeakObjectPtr<USplineComponent>(OriginalSpline);
		EdgeSplineData.Add(NewEdgeIndex).OriginalSplineComponent = SourceSpline;
		SplineToEdgeIndices.FindOrAdd(SourceSpline).AddUnique(NewEdgeIndex);
		OutNewEdgeIndices.Add(NewEdgeIndex);
	};

	auto OnEdgeRemoved = [&](int32 RemovedEdgeIndex) {
		DestroyEdgeMesh(RemovedEdgeIndex, &OutTouchedNodeIndices);
		RemoveEdgeRecord(RemovedEdgeIndex);
	};

	TArray<int32> TouchedNodeIndices;
	TArray<int32> NewEdgeIndices = RoadGraph.AddNodedChain(Points, Tangents, bClosedLoop, TouchedNodeIndices, OnEdgeSplit, OnEdgeRemoved);
	for (const int32 SplitEdge : SplitSourceEdges) RemoveEdgeRecord(SplitEdge);

	OutTouchedNodeIndices.Append(TouchedNodeIndices);
	if (NewEdgeIndices.Num() == 0) return false;

	if (MeshMode == ERoadMeshMode::TerrainStrips)
		MaxObservedRoadHalfWidth = FMath::Max(MaxObservedRoadHalfWidth, GetRoadHalfWidth(IsValid(OriginalSpline) ? UOSMUserData::Get(OriginalSpline) : nullptr));

	for (int32 EdgeIndex : NewEdgeIndices)
	{
		if (!EdgeSplineData.Contains(EdgeIndex))
			EdgeSplineData.Add(EdgeIndex).OriginalSplineComponent = OriginalSpline;
	}

	SplineToEdgeIndices.FindOrAdd(OriginalSpline).Append(NewEdgeIndices);
	OutNewEdgeIndices.Append(NewEdgeIndices);

	return true;
}

void ARoadsFromSplines::DestroyJunctionMeshes(int32 JunctionNode)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR(__FUNCTION__);

	TArray<TWeakObjectPtr<USplineMeshComponent>>* Meshes = JunctionMeshComponents.Find(JunctionNode);
	UE_LOG(LogBuildingsFromSplines, Verbose, TEXT("DestroyJunctionMeshes: Junction %d destroying %d meshes"), JunctionNode, Meshes ? Meshes->Num() : 0);
	if (Meshes)
	{
		for (const TWeakObjectPtr<USplineMeshComponent>& WeakMesh : *Meshes)
		{
			USplineMeshComponent* Mesh = WeakMesh.Get();
			if (!IsValid(Mesh)) continue;
			CornerMeshComponents.Remove(Mesh);
			TWeakObjectPtr<ARoadsFromSplines> WeakThis(this);
			Concurrency::RunOnGameThreadThrottled([WeakThis, WeakMesh]() {
				if (!WeakThis.IsValid() || !IsValid(WeakThis->GetWorld())) return;
				if (USplineMeshComponent* MeshToDestroy = WeakMesh.Get(); IsValid(MeshToDestroy))
					MeshToDestroy->DestroyComponent();
			});
		}
		JunctionMeshComponents.Remove(JunctionNode);
	}

	if (TObjectPtr<UDynamicMeshComponent>* FillComponent = JunctionFillMeshComponents.Find(JunctionNode))
	{
		if (IsValid(*FillComponent))
		{
			TWeakObjectPtr<UDynamicMeshComponent> WeakFill(*FillComponent);
			Concurrency::RunOnGameThreadThrottled([WeakFill]() {
				if (WeakFill.IsValid()) WeakFill->DestroyComponent();
			});
		}
		JunctionFillMeshComponents.Remove(JunctionNode);
	}
	if (TSharedPtr<std::atomic<bool>, ESPMode::ThreadSafe> Token; JunctionFillCancelTokens.RemoveAndCopyValue(JunctionNode, Token) && Token)
		Token->store(true, std::memory_order_relaxed);
}

void ARoadsFromSplines::DestroyMeshesAtJunctionNodes(const TArray<int32>& TouchedNodeIndices, TSet<int32>* OutOrphanedNodes)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR(__FUNCTION__);
	
	for (int32 NodeIndex : TouchedNodeIndices)
	{
		DestroyJunctionMeshes(NodeIndex);

		if (!RoadGraph.Nodes.IsValidIndex(NodeIndex)) continue;
		for (int32 EdgeIndex : RoadGraph.Nodes[NodeIndex].EdgeIndices)
			DestroyEdgeMesh(EdgeIndex, OutOrphanedNodes);
	}
}

void ARoadsFromSplines::RebuildMeshesAtNodes(const TArray<int32>& NodeIndices)
{
	TSet<int32> Expanded(NodeIndices);
	if (MeshMode == ERoadMeshMode::TerrainStrips)
	{
		const double ArmReachBound = MaxStripArmReach() + 1.0;
		const double MaxBound = FMath::Max(StripWidthTaperLength, ArmReachBound);
		for (const int32 Seed : NodeIndices)
		{
			if (!RoadGraph.Nodes.IsValidIndex(Seed) || !RoadGraph.Nodes[Seed].bValid) continue;
			for (const int32 StartEdge : RoadGraph.GetValidEdges(Seed))
			{
				int32 Previous = Seed;
				int32 Edge = StartEdge;
				double Distance = 0.0;
				bool bCrossedMaxBound = false;
				double PostCrossDist = 0.0;
				for (int32 Step = 0; Step < RoadGraph.Edges.Num(); Step++)
				{
					const int32 Next = RoadGraph.GetOtherNode(Edge, Previous);
					if (!RoadGraph.Nodes.IsValidIndex(Next) || !RoadGraph.Nodes[Next].bValid) break;
					const double EdgeLen = FVector::Dist(RoadGraph.Nodes[Previous].Location, RoadGraph.Nodes[Next].Location);
					Distance += EdgeLen;
					const double PrevPostCross = PostCrossDist;
					if (bCrossedMaxBound) PostCrossDist += EdgeLen;
					const TArray<int32, TInlineAllocator<4>> NextEdges = RoadGraph.GetValidEdges(Next);
					if (NextEdges.Num() != 2)
					{
						if (RoadGraph.IsJunctionNode(Next) && (!bCrossedMaxBound || PrevPostCross <= ArmReachBound))
							Expanded.Add(Next);
						break;
					}
					if (!bCrossedMaxBound)
					{
						if (Distance > MaxBound)
						{
							bCrossedMaxBound = true;
							PostCrossDist = 0.0;
						}
						else
						{
							bool bAlreadyIn = false;
							Expanded.Add(Next, &bAlreadyIn);
							if (bAlreadyIn) break;
						}
					}
					else if (PostCrossDist > ArmReachBound)
					{
						break;
					}
					Edge = NextEdges[0] == Edge ? NextEdges[1] : NextEdges[0];
					Previous = Next;
				}
			}
		}
	}

	DestroyMeshesAtJunctionNodes(Expanded.Array(), &Expanded);

	const TArray<int32> NodesToRebuild = Expanded.Array();
	for (const int32 NodeIndex : NodesToRebuild) UpdateBlendedTangentsAtNode(NodeIndex);
	CreateMeshesForJunctions(NodesToRebuild);
}

void ARoadsFromSplines::DebugDrawGraph()
{
	UWorld* World = GetWorld();
	if (!IsValid(World)) return;

	TWeakObjectPtr<ARoadsFromSplines> WeakThis(this);
	Concurrency::RunOnGameThreadAndWait([&, WeakThis]() {
		if (!WeakThis.IsValid() || !IsValid(WeakThis->GetWorld())) return false;
		FlushPersistentDebugLines(World);

		for (const FRoadEdge& Edge : RoadGraph.Edges)
		{
			if (!Edge.bValid) continue;
			if (!RoadGraph.Nodes.IsValidIndex(Edge.StartNodeIndex) || !RoadGraph.Nodes.IsValidIndex(Edge.EndNodeIndex)) continue;

			DrawDebugLine(World,
				RoadGraph.Nodes[Edge.StartNodeIndex].Location,
				RoadGraph.Nodes[Edge.EndNodeIndex].Location,
				FColor::Cyan, false, 20, 0, 4);
		}

		for (const FRoadNode& Node : RoadGraph.Nodes)
		{
			if (!Node.bValid) continue;
			const int32 Degree = Node.EdgeIndices.Num();
			const float Size = 10.f + 10.f * Degree;
			FColor Color =
				  Degree <= 1 ? FColor::Cyan
				: Degree == 2 ? FColor::Green
				: Degree == 3 ? FColor::Yellow
				: Degree == 4 ? FColor::Orange
				: Degree == 5 ? FColor::Red
				: Degree == 6 ? FColor::Magenta
				: Degree == 7 ? FColor::Purple
				: FColor::Black;
			DrawDebugPoint(World, Node.Location, Size, Color, false, 20, 0);
		}
		return true;
	});
}

void ARoadsFromSplines::UpdateBlendedTangentsAtNode(int32 NodeIndex)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR(__FUNCTION__);

	if (!RoadGraph.Nodes.IsValidIndex(NodeIndex)) return;

	const TArray<int32, TInlineAllocator<4>> ValidEdges = RoadGraph.GetValidEdges(NodeIndex);

	if (ValidEdges.Num() != 2)
	{
		for (const int32 EdgeIndex : ValidEdges)
			if (FRoadEdgeSplineData* Data = EdgeSplineData.Find(EdgeIndex))
			{
				const FRoadEdge& Edge = RoadGraph.Edges[EdgeIndex];
				if (Edge.StartNodeIndex == NodeIndex) Data->BlendedStartTangent.Reset();
				if (Edge.EndNodeIndex == NodeIndex) Data->BlendedEndTangent.Reset();
			}
		return;
	}

	auto OutwardDir = [&](int32 EdgeIndex, bool& bIsStart) -> FVector
	{
		FRoadEdge& Edge = RoadGraph.Edges[EdgeIndex];
		bIsStart = (Edge.StartNodeIndex == NodeIndex);
		return bIsStart ? Edge.StartTangentWorld.GetSafeNormal() : -Edge.EndTangentWorld.GetSafeNormal();
	};

	const int32 EdgeA = ValidEdges[0];
	const int32 EdgeB = ValidEdges[1];
	bool bAIsStart, bBIsStart;
	const FVector OutA = OutwardDir(EdgeA, bAIsStart);
	const FVector OutB = OutwardDir(EdgeB, bBIsStart);

	const FVector Blended = (OutA - OutB).GetSafeNormal();
	if (Blended.IsNearlyZero()) return;

	FRoadEdge& A = RoadGraph.Edges[EdgeA];
	FRoadEdge& B = RoadGraph.Edges[EdgeB];

	if (FRoadEdgeSplineData* DataA = EdgeSplineData.Find(EdgeA))
	{
		if (bAIsStart) DataA->BlendedStartTangent = Blended * A.StartTangentWorld.Size();
		else DataA->BlendedEndTangent = -Blended * A.EndTangentWorld.Size();
	}
	if (FRoadEdgeSplineData* DataB = EdgeSplineData.Find(EdgeB))
	{
		if (bBIsStart) DataB->BlendedStartTangent = -Blended * B.StartTangentWorld.Size();
		else DataB->BlendedEndTangent = Blended * B.EndTangentWorld.Size();
	}
}

void ARoadsFromSplines::ClearPendingBuildingPushes()
{
	PendingBuildingPushes.Reset();
	if (UWorld* World = GetWorld())
	{
		World->GetTimerManager().ClearTimer(PendingBuildingPushTimer);
	}
}

void ARoadsFromSplines::DrainPendingBuildingPushes()
{
	UWorld* World = GetWorld();
	if (!IsValid(World) || World->bIsTearingDown)
	{
		ClearPendingBuildingPushes();
		return;
	}

	const double Now = FPlatformTime::Seconds();
	for (int32 i = PendingBuildingPushes.Num() - 1; i >= 0; --i)
	{
		UDynamicMeshComponent* Comp = PendingBuildingPushes[i].Component.Get();
		if (!IsValid(Comp) || !Comp->IsRegistered() || Now >= PendingBuildingPushes[i].Deadline)
		{
			PendingBuildingPushes.RemoveAtSwap(i);
			continue;
		}
		if (!Comp->BodyInstance.IsValidBodyInstance()) continue;

		PendingBuildingPushes.RemoveAtSwap(i);
		PushOverlappingBuildings(Comp);
	}

	if (PendingBuildingPushes.IsEmpty())
	{
		World->GetTimerManager().ClearTimer(PendingBuildingPushTimer);
	}
}

void ARoadsFromSplines::PushOverlappingBuildings(UPrimitiveComponent* MeshComponent)
{
	UWorld* World = IsValid(MeshComponent) ? MeshComponent->GetWorld() : nullptr;
	if (!IsValid(World) || World->bIsTearingDown) return;

	if (UDynamicMeshComponent* DynMesh = Cast<UDynamicMeshComponent>(MeshComponent);
		DynMesh && DynMesh->bUseAsyncCooking && DynMesh->IsCollisionEnabled() && DynMesh->GetMesh() && DynMesh->GetMesh()->TriangleCount() > 0 && World->IsGameWorld())
	{
		if (!DynMesh->BodyInstance.IsValidBodyInstance())
		{
			PendingBuildingPushes.Add({ DynMesh, FPlatformTime::Seconds() + 3.0 });
			if (!World->GetTimerManager().IsTimerActive(PendingBuildingPushTimer))
			{
				World->GetTimerManager().SetTimer(PendingBuildingPushTimer, this, &ARoadsFromSplines::DrainPendingBuildingPushes, 0.05f, true);
			}
			return;
		}
	}

	FComponentQueryParams QueryParams;
	QueryParams.AddIgnoredActor(this);

	TArray<FOverlapResult> Overlaps;
	MeshComponent->ComponentOverlapMulti(Overlaps, World, MeshComponent->GetComponentLocation(), MeshComponent->GetComponentQuat(), ECC_Visibility, QueryParams);

	TSet<ABuilding*> Buildings;
	for (const FOverlapResult& Overlap : Overlaps)
		if (ABuilding* Building = Cast<ABuilding>(Overlap.GetActor()))
			Buildings.Add(Building);

	for (ABuilding* Building : Buildings)
		Building->TryPushOutOfCollision();
}

#if WITH_EDITOR

AActor *ARoadsFromSplines::Duplicate(FName FromName, FName ToName)
{
	if (ARoadsFromSplines *NewRoadsFromSplines =
		Cast<ARoadsFromSplines>(GEditor->GetEditorSubsystem<UEditorActorSubsystem>()->DuplicateActor(this)))
	{
		NewRoadsFromSplines->SplinesTag = ULCBlueprintLibrary::ReplaceName(SplinesTag, FromName, ToName);
		NewRoadsFromSplines->SplineComponentsTag = ULCBlueprintLibrary::ReplaceName(SplineComponentsTag, FromName, ToName);

		return NewRoadsFromSplines;
	}
	else
	{
		LCReporter::ShowError(LOCTEXT("ARoadsFromSplines::DuplicateActor", "Failed to duplicate actor."));
		return nullptr;
	}
}

#endif
