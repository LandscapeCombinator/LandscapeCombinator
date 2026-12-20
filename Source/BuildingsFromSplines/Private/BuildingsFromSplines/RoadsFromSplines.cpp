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
#include "UObject/GarbageCollection.h"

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
}

ARoadsFromSplines::ARoadsFromSplines()
{
	PrimaryActorTick.bCanEverTick = false;

	EmptySceneComponent = CreateDefaultSubobject<USceneComponent>(TEXT("EmptySceneComponent"));
	EmptySceneComponent->SetMobility(EComponentMobility::Static);
	RootComponent = EmptySceneComponent;

	ULCBlueprintLibrary::AddActorTag(this, "can-push-buildings");
}

void ARoadsFromSplines::CreateStraightJunctionMeshes(int32 JunctionNode)
{
	if (!IsValid(IntersectionMesh)) return;
	if (!RoadGraph.Nodes.IsValidIndex(JunctionNode) || !RoadGraph.IsJunctionNode(JunctionNode)) return;

	const FVector Center = RoadGraph.Nodes[JunctionNode].Location;
	const FTransform& ActorTransform = GetActorTransform();

	TArray<int32> ValidEdgeIndices;
	for (int32 EdgeIndex : RoadGraph.Nodes[JunctionNode].EdgeIndices)
		if (RoadGraph.Edges.IsValidIndex(EdgeIndex) && RoadGraph.Edges[EdgeIndex].bValid)
			ValidEdgeIndices.Add(EdgeIndex);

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

	if (!JunctionFillMeshComponents.Contains(JunctionNode))
	{
		UDynamicMeshComponent* FillComponent = NewObject<ULCDynamicMeshComponent>(RootComponent);
		FillComponent->SetMobility(EComponentMobility::Static);
		FillComponent->AttachToComponent(RootComponent, FAttachmentTransformRules::KeepRelativeTransform);
		FillComponent->CreationMethod = EComponentCreationMethod::Instance;
		FillComponent->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
		FillComponent->SetCollisionProfileName(bDisableCollision ? TEXT("NoCollision") : TEXT("BlockAll"));
		FillComponent->bEnableComplexCollision = true;
		FillComponent->SetComplexAsSimpleCollisionEnabled(true);
		FillComponent->SetTangentsType(EDynamicMeshComponentTangentsMode::AutoCalculated);
		FillComponent->SetCastShadow(bCastShadow);
		FillComponent->bAffectDistanceFieldLighting = bAffectDistanceFieldLighting;
		FillComponent->bReceivesDecals = bRoadsReceiveDecals;
		FillComponent->SetRelativeLocationAndRotation(Pivot, Frame);
		FillComponent->RegisterComponent();
		AddInstanceComponent(FillComponent);
		JunctionFillMeshComponents.Add(JunctionNode, FillComponent);
	}

	UDynamicMeshComponent* FillComponent = JunctionFillMeshComponents[JunctionNode];
	if (!FillComponent->GetRelativeLocation().Equals(Pivot) || !FillComponent->GetRelativeTransform().GetRotation().Equals(Frame))
	{
		if (GetWorld()->IsGameWorld()) FillComponent->SetMobility(EComponentMobility::Movable);
		FillComponent->SetRelativeLocationAndRotation(Pivot, Frame);
	}

	TSharedPtr<TStrongObjectPtr<UDynamicMesh>, ESPMode::ThreadSafe> ScratchMesh(
		new TStrongObjectPtr<UDynamicMesh>(NewObject<UDynamicMesh>()),
		[](TStrongObjectPtr<UDynamicMesh>* Ptr) { Concurrency::RunOnGameThread([Ptr]() { delete Ptr; }); }
	);
	const uint32 ThisGeneration = ++JunctionFillGeneration.FindOrAdd(JunctionNode);
	const double FillHeight = JunctionFillHeight;
	const double UVScale = DefaultRoadMeshLength * FillJunctionUVScale;

	TWeakObjectPtr<ARoadsFromSplines> WeakThis(this);
	TWeakObjectPtr<UDynamicMeshComponent> WeakFill(FillComponent);

	Concurrency::RunAsync([WeakThis, WeakFill, ScratchMesh, JunctionNode, ThisGeneration, Boundary2D = MoveTemp(Boundary2D), Heights = MoveTemp(Heights), MinZ, FillHeight, UVScale]()
	{
		TRACE_CPUPROFILER_EVENT_SCOPE_STR("ARoadsFromSplines::FillJunctionInterior::Async");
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

		Concurrency::RunOnGameThreadThrottled([WeakThis, WeakFill, ScratchMesh, JunctionNode, ThisGeneration]()
		{
			TRACE_CPUPROFILER_EVENT_SCOPE_STR("ARoadsFromSplines::FillJunctionInterior::Commit");

			ARoadsFromSplines* StrongThis = WeakThis.Get();
			UDynamicMeshComponent* Fill = WeakFill.Get();
			if (!IsValid(StrongThis) || !IsValid(Fill) || !IsValid(StrongThis->GetWorld()) || !ScratchMesh->IsValid()) return;

			const uint32* CurrentGeneration = StrongThis->JunctionFillGeneration.Find(JunctionNode);
			if (!CurrentGeneration || *CurrentGeneration != ThisGeneration) return;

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
			for (int32 EdgeIndex : RoadGraph.Nodes[NodeIndex].EdgeIndices)
			{
				if (EdgeTouchesJunction(EdgeIndex))
				{
					UE_LOG(LogBuildingsFromSplines, Verbose, TEXT("  Node %d skip Edge %d (other end is a junction)"), NodeIndex, EdgeIndex);
					continue;
				}
				FRoadEdgeSplineData* Data = EdgeSplineData.Find(EdgeIndex);
				if (Data && !IsValid(Data->MeshComponent) && !Data->bMeshSpawnPending)
				{
					UE_LOG(LogBuildingsFromSplines, Verbose, TEXT("  Node %d meshing plain Edge %d"), NodeIndex, EdgeIndex);
					CreateSplineMeshForEdge(EdgeIndex, ZOffset);
				}
			}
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
		GeneratedObjects.Add(DynamicMeshComponent);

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
		DestroyEdgeMesh(EdgeIndex);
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

		WeakThis->SplineMeshComponents.Empty();
		WeakThis->CornerMeshComponents.Empty();
		WeakThis->RoadGraph.Reset();
		WeakThis->SplineToEdgeIndices.Empty();
		WeakThis->EdgeSplineData.Empty();
		WeakThis->JunctionMeshComponents.Empty();
		WeakThis->JunctionFillMeshComponents.Empty();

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

void ARoadsFromSplines::ClearRoads()
{
	Execute_Cleanup(this, false);
}

bool ARoadsFromSplines::GenerateRoads(bool bIsUserInitiated)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR(__FUNCTION__);

	if (IsValid(IntersectionMesh) && !IntersectionMesh->bAllowCPUAccess)
	{
		LCReporter::ShowError(FText::Format(
			LOCTEXT("IntersectionMeshNoCPUAccess", "Enable 'Allow CPU Access' on the intersection mesh '{0}': the junction fill needs its vertex data."),
			FText::FromString(IntersectionMesh->GetName())
		));
		return false;
	}

	TWeakObjectPtr<ARoadsFromSplines> WeakThis(this);

	UWorld* World = GetWorld();
	TArray<TWeakObjectPtr<USplineComponent>> NewSplines;

	if (bDeleteOldRoadsWhenCreatingRoads)
	{
		if (!Execute_Cleanup(this, !bIsUserInitiated)) return false;
	}

	if (!Concurrency::RunOnGameThreadAndWait([&, WeakThis]() {
		if (!WeakThis.IsValid() || !IsValid(WeakThis->GetWorld())) return false;
		WeakThis->Modify();
		for (USplineComponent* SplineComponent : ULCBlueprintLibrary::FindSplineComponents(World, bIsUserInitiated, SplinesTag, SplineComponentsTag))
		{
			if (!SplineToEdgeIndices.Contains(SplineComponent)) NewSplines.Emplace(SplineComponent);
		}
		if (bAdaptSplineMeshRollToLandscape)
		{
			FLCSurfaceFilter Filter = FLCSurfaceFilter::FromSelection(World, LandscapeSelection);
			if (!Filter.IsValid()) return false;
			LandscapeSurfaceFilter = MakeShared<FLCSurfaceFilter>(MoveTemp(Filter));
			return true;
		}
		else
			return true;
	}))
	{
		return false;
	}

	GlobalCoordinates = ALevelCoordinates::GetGlobalCoordinatesFor(this, false).Get();

	RoadGraph.JoinDistance = JoinDistance;
	RoadGraph.IntersectionClearRadius = IntersectionSize;

	for (const TWeakObjectPtr<USplineComponent>& NewSpline : NewSplines)
	{
		if (Concurrency::IsCancelRequested()) return false;
		TArray<FVector> Points;
		TArray<FVector> Tangents;
		bool bClosedLoop = false;
		USplineComponent* SplineComponent = nullptr;
		{
			FGCScopeGuard GCGuard;
			SplineComponent = NewSpline.Get();
			if (!IsValid(SplineComponent)) continue;
			bClosedLoop = SplineComponent->IsClosedLoop();
			if (bResampleSplines)
			{
				if (!BuildResampledPoints(SplineComponent, SplineMaxSpacing, Points, Tangents)) continue;
			}
			else
			{
				const int32 NumPoints = SplineComponent->GetNumberOfSplinePoints();
				for (int32 i = 0; i < NumPoints; i++)
				{
					Points.Add(SplineComponent->GetLocationAtSplinePoint(i, ESplineCoordinateSpace::World));
					Tangents.Add(SplineComponent->GetTangentAtSplinePoint(i, ESplineCoordinateSpace::World));
				}
			}
		}

		if (!Concurrency::RunOnGameThreadAndWait([&, WeakThis]() {
			if (!WeakThis.IsValid() || !IsValid(WeakThis->GetWorld())) return false;
			if (!IsValid(SplineComponent)) return true;
			TArray<int32> NewEdgeIndices;
			if (BuildEdgesForSpline(SplineComponent, Points, Tangents, bClosedLoop, NewEdgeIndices))
				CreateMeshesForNewEdges(NewEdgeIndices);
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

		if (EdgeTouchesJunction(EdgeIndex))
		{
			UE_LOG(LogBuildingsFromSplines, Verbose, TEXT("CreateMeshesForNewEdges: skip Edge %d (touches junction)"), EdgeIndex);
			continue;
		}

		FRoadEdgeSplineData* Data = EdgeSplineData.Find(EdgeIndex);
		if (Data && (IsValid(Data->MeshComponent) || Data->bMeshSpawnPending))
		{
			UE_LOG(LogBuildingsFromSplines, Verbose, TEXT("CreateMeshesForNewEdges: Edge %d already meshed"), EdgeIndex);
			continue;
		}

		UE_LOG(LogBuildingsFromSplines, Verbose, TEXT("CreateMeshesForNewEdges: meshing Edge %d"), EdgeIndex);
		CreateSplineMeshForEdge(EdgeIndex, ZOffset);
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

USplineMeshComponent* ARoadsFromSplines::DetachEdgeMesh(int32 EdgeIndex)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR(__FUNCTION__);

	FRoadEdgeSplineData* Data = EdgeSplineData.Find(EdgeIndex);
	if (!Data || !IsValid(Data->MeshComponent)) return nullptr;

	USplineMeshComponent* Mesh = Data->MeshComponent;
	Data->MeshComponent = nullptr;

	SplineMeshComponents.Remove(Mesh);
	return Mesh;
}

void ARoadsFromSplines::DestroyEdgeMesh(int32 EdgeIndex)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR(__FUNCTION__);

	if (USplineMeshComponent* Mesh = DetachEdgeMesh(EdgeIndex))
	{
		TWeakObjectPtr<ARoadsFromSplines> WeakThis(this);
		Concurrency::RunOnGameThreadThrottled([WeakThis, Mesh]() {
			if (!WeakThis.IsValid() || !IsValid(WeakThis->GetWorld())) return;
			if (!IsValid(Mesh)) return;
			Mesh->DestroyComponent();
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

	if (USplineComponent* OrigSpline = Data->OriginalSplineComponent.Get())
	{
		const float Key = OrigSpline->FindInputKeyClosestToWorldLocation(StartWorld);
		const float DistAlong = OrigSpline->GetDistanceAlongSplineAtSplineInputKey(Key);
		Points.TilingOffset = (DefaultRoadMeshLength > KINDA_SMALL_NUMBER) ? FMath::Fmod(DistAlong / DefaultRoadMeshLength, 1.0) : 0.0;
		const float EndKey = OrigSpline->FindInputKeyClosestToWorldLocation(EndWorld);
		double EndDistAlong = OrigSpline->GetDistanceAlongSplineAtSplineInputKey(EndKey);
		Points.TilingLength = EndDistAlong - DistAlong;
		if (OrigSpline->IsClosedLoop())
		{
			const double SplineLength = OrigSpline->GetSplineLength();
			Points.TilingLength = FMath::Fmod(Points.TilingLength + 1.5 * SplineLength, SplineLength) - 0.5 * SplineLength;
		}
	}

	// claim synchronously so a second caller doesn't re-queue before this runs
	Data->bMeshSpawnPending = true; 

	TWeakObjectPtr<ARoadsFromSplines> WeakThis(this);
	Concurrency::RunOnGameThreadThrottled([WeakThis, EdgeIndex, Points = MoveTemp(Points), CapturedStartNode, CapturedEndNode]() {
		if (!WeakThis.IsValid() || !IsValid(WeakThis->GetWorld())) return;

		FRoadEdgeSplineData* Data = WeakThis->EdgeSplineData.Find(EdgeIndex);
		if (Data) Data->bMeshSpawnPending = false;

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

		Data->MeshComponent = Mesh;
		WeakThis->SplineMeshComponents.Add(Mesh);
		WeakThis->OnSplineMeshCreated(Data->OriginalSplineComponent.Get(), Mesh);
	});
	return true;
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

bool ARoadsFromSplines::BuildEdgesForSpline(USplineComponent* OriginalSpline, const TArray<FVector>& Points, const TArray<FVector>& Tangents, bool bClosedLoop, TArray<int32>& OutNewEdgeIndices)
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
		DestroyEdgeMesh(SourceEdgeIndex);
		SplitSourceEdges.Add(SourceEdgeIndex);
		if (NewEdgeIndex == INDEX_NONE) return;

		const FRoadEdgeSplineData* SourceData = EdgeSplineData.Find(SourceEdgeIndex);
		const TWeakObjectPtr<USplineComponent> SourceSpline = (SourceData && SourceData->OriginalSplineComponent.IsValid())
			? SourceData->OriginalSplineComponent
			: TWeakObjectPtr<USplineComponent>(OriginalSpline);
		EdgeSplineData.Add(NewEdgeIndex).OriginalSplineComponent = SourceSpline;
		SplineToEdgeIndices.FindOrAdd(SourceSpline).AddUnique(NewEdgeIndex);
	};

	auto OnEdgeRemoved = [&](int32 RemovedEdgeIndex) {
		DestroyEdgeMesh(RemovedEdgeIndex);
		RemoveEdgeRecord(RemovedEdgeIndex);
	};

	TArray<int32> TouchedNodeIndices;
	TArray<int32> NewEdgeIndices = RoadGraph.AddNodedChain(Points, Tangents, bClosedLoop, TouchedNodeIndices, OnEdgeSplit, OnEdgeRemoved);
	for (const int32 SplitEdge : SplitSourceEdges) RemoveEdgeRecord(SplitEdge);

	if (NewEdgeIndices.Num() == 0) return false;

	for (int32 EdgeIndex : NewEdgeIndices)
	{
		if (!EdgeSplineData.Contains(EdgeIndex))
			EdgeSplineData.Add(EdgeIndex).OriginalSplineComponent = OriginalSpline;
	}

	RebuildMeshesAtNodes(TouchedNodeIndices);
	SplineToEdgeIndices.FindOrAdd(OriginalSpline).Append(NewEdgeIndices);
	OutNewEdgeIndices.Append(NewEdgeIndices);

	return true;
}

void ARoadsFromSplines::DestroyJunctionMeshes(int32 JunctionNode)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR(__FUNCTION__);

	TArray<TObjectPtr<USplineMeshComponent>>* Meshes = JunctionMeshComponents.Find(JunctionNode);
	UE_LOG(LogBuildingsFromSplines, Verbose, TEXT("DestroyJunctionMeshes: Junction %d destroying %d meshes"), JunctionNode, Meshes ? Meshes->Num() : 0);
	if (Meshes)
	{
		for (USplineMeshComponent* Mesh : *Meshes)
		{
			if (!IsValid(Mesh)) continue;
			CornerMeshComponents.Remove(Mesh);
			TWeakObjectPtr<ARoadsFromSplines> WeakThis(this);
			Concurrency::RunOnGameThreadThrottled([WeakThis, Mesh]() {
				if (!WeakThis.IsValid() || !IsValid(WeakThis->GetWorld())) return;
				if (!IsValid(Mesh)) return;
				Mesh->DestroyComponent();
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
}

void ARoadsFromSplines::DestroyMeshesAtJunctionNodes(const TArray<int32>& TouchedNodeIndices)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR(__FUNCTION__);
	
	for (int32 NodeIndex : TouchedNodeIndices)
	{
		DestroyJunctionMeshes(NodeIndex);

		if (!RoadGraph.Nodes.IsValidIndex(NodeIndex)) continue;
		for (int32 EdgeIndex : RoadGraph.Nodes[NodeIndex].EdgeIndices)
			DestroyEdgeMesh(EdgeIndex);
	}
}

void ARoadsFromSplines::RebuildMeshesAtNodes(const TArray<int32>& NodeIndices)
{
	for (int32 NodeIndex : NodeIndices) UpdateBlendedTangentsAtNode(NodeIndex);
	DestroyMeshesAtJunctionNodes(NodeIndices);
	CreateMeshesForJunctions(NodeIndices);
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

	TArray<int32> ValidEdges;
	for (int32 EdgeIndex : RoadGraph.Nodes[NodeIndex].EdgeIndices)
		if (RoadGraph.Edges.IsValidIndex(EdgeIndex) && RoadGraph.Edges[EdgeIndex].bValid)
			ValidEdges.Add(EdgeIndex);

	if (ValidEdges.Num() != 2)
	{
		for (int32 EdgeIndex : ValidEdges)
			if (FRoadEdgeSplineData* Data = EdgeSplineData.Find(EdgeIndex))
			{
				Data->BlendedStartTangent.Reset();
				Data->BlendedEndTangent.Reset();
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

void ARoadsFromSplines::PushOverlappingBuildings(UPrimitiveComponent* MeshComponent) const
{
	UWorld* World = IsValid(MeshComponent) ? MeshComponent->GetWorld() : nullptr;
	if (!IsValid(World)) return;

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
