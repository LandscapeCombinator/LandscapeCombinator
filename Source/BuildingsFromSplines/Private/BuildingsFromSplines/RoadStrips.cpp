// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#include "BuildingsFromSplines/RoadStrips.h"
#include "BuildingsFromSplines/RoadGraph.h"

#include "Async/Async.h"
#include "ConcurrencyHelpers/Concurrency.h"
#include "Containers/Deque.h"
#include "Coordinates/GlobalCoordinates.h"
#include "Engine/HitResult.h"
#include "Engine/World.h"
#include "HAL/CriticalSection.h"
#include "LandscapeUtils/LandscapeUtils.h"
#include "CompGeom/Delaunay2.h"
#include "Curve/GeneralPolygon2.h"
#include "Curve/PolygonIntersectionUtils.h"
#include "DynamicMesh/DynamicMeshAttributeSet.h"
#include "DynamicMesh/MeshNormals.h"
#include "SegmentTypes.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "UObject/GarbageCollection.h"

namespace RoadStrips
{
	using UE::Geometry::EMeshResult;
	using UE::Geometry::FDelaunay2;
	using UE::Geometry::FDynamicMesh3;
	using UE::Geometry::FDynamicMeshColorOverlay;
	using UE::Geometry::FGeneralPolygon2d;
	using UE::Geometry::FIndex2i;
	using UE::Geometry::FIndex3i;
	using UE::Geometry::FMeshNormals;
	using UE::Geometry::FPolygon2d;

	namespace
	{
		FVector HorizontalDirection(const FVector& Direction, const FVector& Up)
		{
			return (Direction - FVector::DotProduct(Direction, Up) * Up).GetSafeNormal();
		}

		double Cross2D(const FVector2D& A, const FVector2D& B)
		{
			return FVector2D::CrossProduct(A, B);
		}

		int32 NumSteps(double Length, double Spacing)
		{
			return FMath::Max(1, FMath::CeilToInt(Length / FMath::Max(Spacing, 1.0)));
		}

		double WidthOffsetBias(double HalfWidth)
		{
			return 0.001 * HalfWidth;
		}

		double TaperWeight(double Distance, double TaperLength)
		{
			if (Distance < 0.0) return 0.0;
			if (Distance == 0.0) return 1.0;
			if (TaperLength <= 0.0 || Distance >= TaperLength) return 0.0;
			return 1.0 - FMath::SmoothStep(0.0, TaperLength, Distance);
		}

		using FHalfWidthAt = TFunctionRef<double(double T)>;
		using FUVAt = TFunctionRef<FVector2f(const FVector& Location, double T, double Across, double HalfWidth, bool bBevel)>;

		int32 AppendStrip(FSurfaceMesh& Surface, const FCurve& Curve, double TStart, double TEnd, const UGlobalCoordinates* Coordinates, const FSettings& Settings, FHalfWidthAt HalfWidthAt, FUVAt UVAt, int32 SharedFirstRow = INDEX_NONE, bool bLockStart = true, bool bLockEnd = true)
		{
			const int32 NumStations = NumSteps(FVector::Dist(Curve.P0, Curve.P1) * (TEnd - TStart), Settings.Spacing) + 1;
			const int32 NumAcross = FMath::Max(2, Settings.SamplesAcross);
			const int32 NumColumns = NumAcross + 2;
			const bool bReuseFirst = (SharedFirstRow != INDEX_NONE);
			const int32 First = Surface.Mesh.VertexCount();

			for (int32 Station = bReuseFirst ? 1 : 0; Station < NumStations; Station++)
			{
				const double T = FMath::Lerp(TStart, TEnd, static_cast<double>(Station) / (NumStations - 1));
				const FVector Center = Curve.Position(T);
				const FVector Right = Curve.RightAt(T, UGlobalCoordinates::Up(Coordinates, Center));
				const double HalfWidth = HalfWidthAt(T);

				for (int32 Column = 0; Column < NumColumns; Column++)
				{
					const bool bBevel = (Column == 0 || Column == NumColumns - 1);
					const double Across = bBevel
						? (Column == 0 ? -1.0 : 1.0) * (HalfWidth + Settings.BevelWidth)
						: FMath::Lerp(-HalfWidth, HalfWidth, static_cast<double>(Column - 1) / (NumAcross - 1));
					const FVector Location = Center + Right * Across;
					Surface.AddVertex(Location, bBevel ? -Settings.BevelDepth : Settings.Offset + WidthOffsetBias(HalfWidth), UVAt(Location, T, Across, HalfWidth, bBevel), !bBevel);
				}
			}

			auto RowStart = [&](int32 Station)
			{
				if (Station == 0 && bReuseFirst) return SharedFirstRow;
				return First + (bReuseFirst ? Station - 1 : Station) * NumColumns;
			};

			for (int32 Station = 0; Station + 1 < NumStations; Station++)
			{
				const int32 BaseA = RowStart(Station);
				const int32 BaseC = RowStart(Station + 1);
				for (int32 Column = 0; Column + 1 < NumColumns; Column++)
				{
					const int32 A = BaseA + Column;
					const int32 B = A + 1;
					const int32 C = BaseC + Column;
					const int32 D = C + 1;
					Surface.AddTriangle(A, B, D);
					Surface.AddTriangle(A, D, C);
				}
			}

			if (bLockStart)
			{
				const int32 StartRow = RowStart(0);
				for (int32 Column = 1; Column + 1 < NumColumns - 1; Column++)
					Surface.LockEdge(StartRow + Column, StartRow + Column + 1);
			}
			const int32 LastRow = RowStart(NumStations - 1);
			if (bLockEnd)
			{
				for (int32 Column = 1; Column + 1 < NumColumns - 1; Column++)
					Surface.LockEdge(LastRow + Column, LastRow + Column + 1);
			}
			return LastRow;
		}

		struct FCap
		{
			TArray<FVector2D> Samples;
			FVector2D Right = FVector2D::ZeroVector;
			double HalfWidth = 0.0;
		};

		struct FBoundaryPoint
		{
			FVector2D Position = FVector2D::ZeroVector;
			FVector2D Outward = FVector2D::ZeroVector;
			bool bBevelToNext = true;
		};

		FGeneralPolygon2d MakePiece(TArray<FVector2D> Points)
		{
			FPolygon2d Polygon(Points);
			if (Polygon.IsClockwise()) Polygon.Reverse();
			return FGeneralPolygon2d(Polygon);
		}

		void ComputeCornerTrims(double Gap, double HalfWidthI, double HalfWidthJ, double& OutTrimI, double& OutTrimJ)
		{
			OutTrimI = 0.0;
			OutTrimJ = 0.0;
			if (Gap >= 0.9 * UE_DOUBLE_PI) return;
			const double SinGap = FMath::Sin(Gap);
			const double CosGap = FMath::Cos(Gap);
			const double Fillet = 0.5 * FMath::Min(HalfWidthI, HalfWidthJ);
			OutTrimI = (SinGap > KINDA_SMALL_NUMBER ? FMath::Max(0.0, (HalfWidthJ + HalfWidthI * CosGap) / SinGap) : 0.0) + Fillet;
			OutTrimJ = (SinGap > KINDA_SMALL_NUMBER ? FMath::Max(0.0, (HalfWidthI + HalfWidthJ * CosGap) / SinGap) : 0.0) + Fillet;
		}

		void GetSortedArmDirections(const FRoadGraph& Graph, const UGlobalCoordinates* Coordinates, int32 JunctionNode, TArray<TPair<int32, FVector>>& OutArms)
		{
			OutArms.Reset();
			if (!Graph.Nodes.IsValidIndex(JunctionNode)) return;
			const FVector Center = Graph.Nodes[JunctionNode].Location;
			TArray<TPair<int32, FVector>> Arms;
			for (const int32 EdgeIndex : Graph.GetValidEdges(JunctionNode))
			{
				const int32 FarNode = Graph.GetOtherNode(EdgeIndex, JunctionNode);
				if (!Graph.Nodes.IsValidIndex(FarNode)) continue;
				Arms.Emplace(EdgeIndex, (Graph.Nodes[FarNode].Location - Center).GetSafeNormal());
			}
			const FQuat Alignment = UGlobalCoordinates::Alignment(Coordinates, Center);
			TArray<int32> Order;
			Order.Reserve(Arms.Num());
			for (int32 i = 0; i < Arms.Num(); i++) Order.Add(i);
			Order.Sort([&](int32 A, int32 B)
			{
				const FVector DirA = Alignment.UnrotateVector(Arms[A].Value);
				const FVector DirB = Alignment.UnrotateVector(Arms[B].Value);
				return FMath::Atan2(DirA.Y, DirA.X) < FMath::Atan2(DirB.Y, DirB.X);
			});
			OutArms.Reserve(Order.Num());
			for (const int32 Idx : Order) OutArms.Add(Arms[Idx]);
		}

		bool CanStepAlongArm(const FRoadGraph& Graph, int32 NodeIndex, int32 FromEdge, TFunctionRef<double(int32)> HalfWidthOf, int32& OutNextEdge)
		{
			const TArray<int32, TInlineAllocator<4>> ValidEdges = Graph.GetValidEdges(NodeIndex);
			if (ValidEdges.Num() != 2) return false;
			const int32 NextEdge = (ValidEdges[0] == FromEdge) ? ValidEdges[1] : ValidEdges[0];
			if (!FMath::IsNearlyEqual(HalfWidthOf(NextEdge), HalfWidthOf(FromEdge), 1.0)) return false;
			const int32 PrevNode = Graph.GetOtherNode(FromEdge, NodeIndex);
			const int32 NextNode = Graph.GetOtherNode(NextEdge, NodeIndex);
			if (!Graph.Nodes.IsValidIndex(PrevNode) || !Graph.Nodes.IsValidIndex(NextNode)) return false;
			const FVector DirIn = (Graph.Nodes[NodeIndex].Location - Graph.Nodes[PrevNode].Location).GetSafeNormal();
			const FVector DirOut = (Graph.Nodes[NextNode].Location - Graph.Nodes[NodeIndex].Location).GetSafeNormal();
			if (FVector::DotProduct(DirIn, DirOut) < 0.5) return false;
			OutNextEdge = NextEdge;
			return true;
		}

		void ComputeArmDesiredReaches(const FRoadGraph& Graph, const UGlobalCoordinates* Coordinates, int32 JunctionNode, const TArray<TPair<int32, FVector>>& SortedArms, double MinMaxReach, TFunctionRef<double(int32)> HalfWidthOf, TArray<double>& OutReaches)
		{
			OutReaches.Reset();
			const int32 NumArms = SortedArms.Num();
			if (NumArms < 2 || !Graph.Nodes.IsValidIndex(JunctionNode)) return;

			const FQuat Alignment = UGlobalCoordinates::Alignment(Coordinates, Graph.Nodes[JunctionNode].Location);
			TArray<FVector2D> Directions;
			TArray<double> HalfWidths;
			Directions.Reserve(NumArms);
			HalfWidths.Reserve(NumArms);
			double MaxHalfWidth = 0.0;
			for (int32 i = 0; i < NumArms; i++)
			{
				const FVector Local = Alignment.UnrotateVector(SortedArms[i].Value);
				Directions.Add(FVector2D(Local.X, Local.Y).GetSafeNormal());
				const double HW = HalfWidthOf(SortedArms[i].Key);
				HalfWidths.Add(HW);
				MaxHalfWidth = FMath::Max(MaxHalfWidth, HW);
			}

			auto GapBetween = [&](int32 A, int32 B)
			{
				return FMath::Fmod(FMath::Atan2(Cross2D(Directions[A], Directions[B]), FVector2D::DotProduct(Directions[A], Directions[B])) + UE_DOUBLE_TWO_PI, UE_DOUBLE_TWO_PI);
			};

			const double MaxAllowedReach = FMath::Max(MinMaxReach, 3.0 * MaxHalfWidth);
			OutReaches.SetNumZeroed(NumArms);
			for (int32 i = 0; i < NumArms; i++)
			{
				const int32 j = (i + 1) % NumArms;
				double TrimI = 0.0, TrimJ = 0.0;
				ComputeCornerTrims(GapBetween(i, j), HalfWidths[i], HalfWidths[j], TrimI, TrimJ);
				OutReaches[i] = FMath::Max(OutReaches[i], TrimI);
				OutReaches[j] = FMath::Max(OutReaches[j], TrimJ);
			}
			for (int32 i = 0; i < NumArms; i++)
				OutReaches[i] = FMath::Clamp(OutReaches[i], 0.0, MaxAllowedReach);
		}

		double ComputeArmDesiredReach(const FRoadGraph& Graph, const UGlobalCoordinates* Coordinates, int32 JunctionNode, int32 FirstEdgeIndex, double MinMaxReach, TFunctionRef<double(int32)> HalfWidthOf)
		{
			if (!Graph.Nodes.IsValidIndex(JunctionNode) || !Graph.IsJunctionNode(JunctionNode)) return 0.0;
			TArray<TPair<int32, FVector>> SortedArms;
			GetSortedArmDirections(Graph, Coordinates, JunctionNode, SortedArms);
			TArray<double> Reaches;
			ComputeArmDesiredReaches(Graph, Coordinates, JunctionNode, SortedArms, MinMaxReach, HalfWidthOf, Reaches);
			for (int32 i = 0; i < SortedArms.Num(); i++)
				if (SortedArms[i].Key == FirstEdgeIndex) return Reaches.IsValidIndex(i) ? Reaches[i] : 0.0;
			return 0.0;
		}

		FResolvedJunctionArm ResolveSingleJunctionArm(const FRoadGraph& Graph, const UGlobalCoordinates* Coordinates, int32 JunctionNode, int32 FirstEdgeIndex, double DesiredReach, double MinMaxReach, TFunctionRef<double(int32)> HalfWidthOf)
		{
			FResolvedJunctionArm Result;
			if (!Graph.Edges.IsValidIndex(FirstEdgeIndex) || !Graph.Edges[FirstEdgeIndex].bValid) return Result;

			Result.HalfWidth = HalfWidthOf(FirstEdgeIndex);

			TArray<int32> ChainEdges;
			TArray<int32> ChainNodes;
			TArray<double> EdgeLengths;
			ChainNodes.Add(JunctionNode);

			int32 CurEdge = FirstEdgeIndex;
			int32 CurNode = JunctionNode;
			const int32 MaxArmEdges = Graph.Edges.Num();
			while (ChainEdges.Num() < MaxArmEdges)
			{
				const int32 NextNode = Graph.GetOtherNode(CurEdge, CurNode);
				if (!Graph.Nodes.IsValidIndex(NextNode) || !Graph.Nodes[NextNode].bValid || NextNode == CurNode) break;
				const double Len = FVector::Dist(Graph.Nodes[CurNode].Location, Graph.Nodes[NextNode].Location);
				ChainEdges.Add(CurEdge);
				ChainNodes.Add(NextNode);
				EdgeLengths.Add(Len);

				if (NextNode == JunctionNode) break;
				int32 NextEdge = INDEX_NONE;
				if (!CanStepAlongArm(Graph, NextNode, CurEdge, HalfWidthOf, NextEdge)) break;
				CurNode = NextNode;
				CurEdge = NextEdge;
			}

			const int32 K = ChainEdges.Num();
			if (K == 0) return Result;

			int32 Count1 = 1;
			double Accum1 = EdgeLengths[0];
			while (Count1 < K && Accum1 < DesiredReach)
			{
				Accum1 += EdgeLengths[Count1];
				Count1++;
			}

			const int32 EndNode = ChainNodes.Last();
			if (!Graph.IsJunctionNode(EndNode))
			{
				Result.EdgeIndices.Append(ChainEdges.GetData(), Count1);
				Result.NodeIndices.Append(ChainNodes.GetData(), Count1 + 1);
				Result.LastEdgeTEnd = 1.0;
				return Result;
			}

			const double FarDesiredReach = ComputeArmDesiredReach(Graph, Coordinates, EndNode, ChainEdges.Last(), MinMaxReach, HalfWidthOf);
			int32 Count2 = 1;
			double Accum2 = EdgeLengths.Last();
			while (Count2 < K && Accum2 < FarDesiredReach)
			{
				Accum2 += EdgeLengths[K - 1 - Count2];
				Count2++;
			}

			if (Count1 + Count2 <= K)
			{
				Result.EdgeIndices.Append(ChainEdges.GetData(), Count1);
				Result.NodeIndices.Append(ChainNodes.GetData(), Count1 + 1);
				Result.LastEdgeTEnd = 1.0;
				return Result;
			}

			const bool bCanonical = (JunctionNode != EndNode) ? (JunctionNode < EndNode) : (ChainEdges[0] < ChainEdges.Last());
			TArray<double> CanonLens;
			CanonLens.SetNumUninitialized(K);
			double CanonTotalLen = 0.0;
			for (int32 s = 0; s < K; s++)
			{
				const double Len = bCanonical ? EdgeLengths[s] : EdgeLengths[K - 1 - s];
				CanonLens[s] = Len;
				CanonTotalLen += Len;
			}

			const double CanonReachA = bCanonical ? DesiredReach : FarDesiredReach;
			const double CanonReachB = bCanonical ? FarDesiredReach : DesiredReach;
			const double ReachSum = CanonReachA + CanonReachB;
			const double Ratio = ReachSum > KINDA_SMALL_NUMBER ? FMath::Clamp(CanonReachA / ReachSum, 0.0, 1.0) : 0.5;

			int32 CanonCount = 1;
			double CanonLastTEnd = 1.0;
			if (K == 1)
			{
				CanonCount = 1;
				CanonLastTEnd = FMath::Clamp(Ratio, 0.25, 0.75);
			}
			else
			{
				const double SplitDist = CanonTotalLen * Ratio;
				int32 SplitIdx = K - 1;
				double Prefix = 0.0;
				for (int32 s = 0; s < K; s++)
				{
					if (SplitDist <= Prefix + CanonLens[s] || s + 1 == K)
					{
						SplitIdx = s;
						break;
					}
					Prefix += CanonLens[s];
				}

				const double Alpha = CanonLens[SplitIdx] > KINDA_SMALL_NUMBER
					? FMath::Clamp((SplitDist - Prefix) / CanonLens[SplitIdx], 0.0, 1.0)
					: 0.5;

				if (Alpha < 0.15 && SplitIdx > 0)
				{
					CanonCount = SplitIdx;
					CanonLastTEnd = 1.0;
				}
				else if (Alpha > 0.85 && SplitIdx + 1 < K)
				{
					CanonCount = SplitIdx + 1;
					CanonLastTEnd = 1.0;
				}
				else
				{
					CanonCount = SplitIdx + 1;
					CanonLastTEnd = FMath::Clamp(Alpha, 0.15, 0.85);
				}
			}

			int32 MyCount = CanonCount;
			double MyLastTEnd = CanonLastTEnd;
			if (!bCanonical)
			{
				if (CanonLastTEnd >= 1.0)
				{
					MyCount = K - CanonCount;
					MyLastTEnd = 1.0;
				}
				else
				{
					MyCount = K - CanonCount + 1;
					MyLastTEnd = 1.0 - CanonLastTEnd;
				}
			}

			Result.EdgeIndices.Append(ChainEdges.GetData(), MyCount);
			Result.NodeIndices.Append(ChainNodes.GetData(), MyCount + 1);
			Result.LastEdgeTEnd = MyLastTEnd;
			return Result;
		}
	}

	FVector FCurve::RightAt(double T, const FVector& Up) const
	{
		const FVector Right = FVector::CrossProduct(Up, HorizontalDirection(Derivative(T), Up)).GetSafeNormal();
		return Right.IsZero() ? FVector::CrossProduct(Up, HorizontalDirection(P1 - P0, Up)).GetSafeNormal() : Right;
	}

	FSurfaceMesh::FSurfaceMesh()
	{
		Mesh.EnableAttributes();
		Mesh.Attributes()->EnablePrimaryColors();
	}

	int32 FSurfaceMesh::AddVertex(const FVector& Location, double Offset, const FVector2f& UV, bool bRoad)
	{
		const int32 VertexID = Mesh.AppendVertex(Location);
		Mesh.Attributes()->PrimaryUV()->AppendElement(UV);
		Mesh.Attributes()->PrimaryColors()->AppendElement(FVector4f(bRoad ? 1.f : 0.f, bRoad ? 1.f : 0.f, bRoad ? 1.f : 0.f, 1.f));
		Offsets.Add(Offset);
		return VertexID;
	}

	void FSurfaceMesh::AddTriangle(int32 A, int32 B, int32 C)
	{
		const FIndex3i Tri(A, B, C);
		const int32 TriangleID = Mesh.AppendTriangle(Tri);
		if (TriangleID < 0) return;
		Mesh.Attributes()->PrimaryUV()->SetTriangle(TriangleID, Tri);
		Mesh.Attributes()->PrimaryColors()->SetTriangle(TriangleID, Tri);
	}

	void FSurfaceMesh::LockEdge(int32 A, int32 B)
	{
		const int32 EdgeID = Mesh.FindEdge(A, B);
		if (EdgeID != FDynamicMesh3::InvalidID) LockedEdges.Add(EdgeID);
	}

	bool FSurfaceMesh::Drape(const FSurfaceSampler& Sampler, bool bConformToTerrainRidges)
	{
		return Drape(Sampler, bConformToTerrainRidges, []() { return false; });
	}

	bool FSurfaceMesh::Drape(const FSurfaceSampler& Sampler, bool bConformToTerrainRidges, TFunctionRef<bool()> ShouldAbort)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE_STR("RoadStrips::Drape");

		if (IsEngineExitRequested() || ShouldAbort() || !Sampler.Filter.IsValid()) return false;

		const int32 VertexCount = Mesh.VertexCount();
		TArray<FVector> Surfaces;
		TArray<FVector> Normals;
		TArray<bool> Hits;
		if (bConformToTerrainRidges)
		{
			Surfaces.SetNum(VertexCount);
			Normals.SetNum(VertexCount);
			Hits.SetNum(VertexCount);
		}

		auto RunBatched = [&](int32 TotalCount, auto&& ProcessBatch) -> bool
		{
			constexpr int32 TraceBatchSize = 32;
			for (int32 BatchStart = 0; BatchStart < TotalCount; BatchStart += TraceBatchSize)
			{
				if (IsEngineExitRequested() || ShouldAbort()) return false;

				FGCScopeGuard GCGuard;
				UWorld* World = Sampler.World.Get();
				const UGlobalCoordinates* Coordinates = Sampler.Coordinates.Get();
				if (!IsValid(World) || World->bIsTearingDown || !Sampler.Filter.IsValid()) return false;

				const int32 BatchEnd = FMath::Min(BatchStart + TraceBatchSize, TotalCount);
				if (!ProcessBatch(World, Coordinates, BatchStart, BatchEnd)) return false;
			}
			return true;
		};

		if (!RunBatched(VertexCount, [&](UWorld* World, const UGlobalCoordinates* Coordinates, int32 BatchStart, int32 BatchEnd) -> bool
		{
			for (int32 i = BatchStart; i < BatchEnd; i++)
			{
				if (IsEngineExitRequested() || World->bIsTearingDown || ShouldAbort()) return false;
				const FVector Location = Mesh.GetVertex(i);
				FVector Surface;
				FHitResult Hit;
				const bool bHit = LandscapeUtils::GetSurfaceLocation(World, *Sampler.Filter, Coordinates, Location, Surface, false, bConformToTerrainRidges ? &Hit : nullptr);
				if (!bHit) Surface = Location;
				Mesh.SetVertex(i, Surface + UGlobalCoordinates::Up(Coordinates, Surface) * Offsets[i]);
				if (bConformToTerrainRidges)
				{
					Surfaces[i] = Surface;
					Normals[i] = bHit ? Hit.ImpactNormal.GetSafeNormal() : FVector::ZeroVector;
					Hits[i] = bHit;
				}
			}
			return true;
		}))
		{
			return false;
		}

		if (!bConformToTerrainRidges) return true;

		const FDynamicMeshColorOverlay* Colors = Mesh.Attributes()->PrimaryColors();
		const int32 InitialEdgeMax = Mesh.MaxEdgeID();
		return RunBatched(InitialEdgeMax, [&](UWorld* World, const UGlobalCoordinates* Coordinates, int32 BatchStart, int32 BatchEnd) -> bool
		{
			for (int32 EdgeID = BatchStart; EdgeID < BatchEnd; EdgeID++)
			{
				if (IsEngineExitRequested() || World->bIsTearingDown || ShouldAbort()) return false;
				if (!Mesh.IsEdge(EdgeID) || LockedEdges.Contains(EdgeID)) continue;
				const FIndex2i EdgeV = Mesh.GetEdgeV(EdgeID);
				if (EdgeV.A >= VertexCount || EdgeV.B >= VertexCount) continue;
				if (!Hits[EdgeV.A] || !Hits[EdgeV.B]) continue;
				if (Colors->GetElement(EdgeV.A).X <= 0.5f || Colors->GetElement(EdgeV.B).X <= 0.5f) continue;

				const FVector D = Surfaces[EdgeV.B] - Surfaces[EdgeV.A];
				const double Threshold = FMath::Max(0.5, 0.5 * FMath::Min(Offsets[EdgeV.A], Offsets[EdgeV.B]));
				const FVector Up = UGlobalCoordinates::Up(Coordinates, 0.5 * (Surfaces[EdgeV.A] + Surfaces[EdgeV.B]));
				const double UpDotA = FVector::DotProduct(Normals[EdgeV.A], Up);
				const double UpDotB = FVector::DotProduct(Normals[EdgeV.B], Up);
				if (UpDotA <= 0.1 || UpDotB <= 0.1) continue;

				const double SlopeA = -FVector::DotProduct(Normals[EdgeV.A], D) / UpDotA;
				const double SlopeB = FVector::DotProduct(Normals[EdgeV.B], D) / UpDotB;
				if (SlopeA <= 0.0 || SlopeB <= 0.0 || (SlopeA * SlopeB) / (SlopeA + SlopeB) <= Threshold) continue;

				const double Alpha = FMath::Clamp(SlopeB / (SlopeA + SlopeB), 0.2, 0.8);
				const FVector Query = FMath::Lerp(Surfaces[EdgeV.A], Surfaces[EdgeV.B], Alpha);
				FVector HitSurface;
				if (!LandscapeUtils::GetSurfaceLocation(World, *Sampler.Filter, Coordinates, Query, HitSurface, false)) continue;
				if (FVector::DotProduct(HitSurface - Query, UGlobalCoordinates::Up(Coordinates, Query)) <= Threshold) continue;

				FDynamicMesh3::FEdgeSplitInfo SplitInfo;
				if (Mesh.SplitEdge(EdgeID, SplitInfo, Alpha) == EMeshResult::Ok)
				{
					const double Offset = FMath::Lerp(Offsets[EdgeV.A], Offsets[EdgeV.B], Alpha);
					Mesh.SetVertex(SplitInfo.NewVertex, HitSurface + UGlobalCoordinates::Up(Coordinates, HitSurface) * Offset);
				}
			}
			return true;
		});
	}

	FDynamicMesh3 FSurfaceMesh::Build(const FTransform& ComponentTransform)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE_STR("RoadStrips::Build");

		for (const int32 VertexID : Mesh.VertexIndicesItr())
			Mesh.SetVertex(VertexID, ComponentTransform.InverseTransformPosition(Mesh.GetVertex(VertexID)));
		FMeshNormals::InitializeOverlayToPerVertexNormals(Mesh.Attributes()->PrimaryNormals(), false);
		return MoveTemp(Mesh);
	}

	const TMap<FName, double>& DefaultHighwayWidths()
	{
		static const TMap<FName, double> Widths = {
			{ TEXT("motorway"), 1300.0 }, { TEXT("trunk"), 1300.0 },
			{ TEXT("motorway_link"), 800.0 }, { TEXT("trunk_link"), 800.0 }, { TEXT("primary_link"), 800.0 },
			{ TEXT("primary"), 1040.0 },
			{ TEXT("secondary"), 840.0 }, { TEXT("secondary_link"), 840.0 },
			{ TEXT("tertiary"), 720.0 }, { TEXT("tertiary_link"), 720.0 },
			{ TEXT("residential"), 620.0 }, { TEXT("unclassified"), 620.0 },
			{ TEXT("living_street"), 500.0 },
			{ TEXT("service"), 440.0 },
			{ TEXT("pedestrian"), 340.0 },
			{ TEXT("track"), 300.0 },
			{ TEXT("cycleway"), 240.0 },
			{ TEXT("footway"), 230.0 }, { TEXT("path"), 230.0 }, { TEXT("bridleway"), 230.0 }, { TEXT("steps"), 230.0 }
		};
		return Widths;
	}

	const TArray<FName>& DefaultHighwaysWithMarkings()
	{
		static const TArray<FName> Highways = {
			TEXT("motorway"), TEXT("motorway_link"), TEXT("trunk"), TEXT("trunk_link"), TEXT("primary"), TEXT("primary_link"),
			TEXT("secondary"), TEXT("secondary_link"), TEXT("tertiary"), TEXT("tertiary_link")
		};
		return Highways;
	}

	FCurve BuildEdgeCurve(const FRoadGraph& Graph, int32 EdgeIndex, int32 FromNode, const TOptional<FVector>& BlendedStart, const TOptional<FVector>& BlendedEnd)
	{
		FCurve Curve;
		if (!Graph.Edges.IsValidIndex(EdgeIndex)) return Curve;
		const FRoadEdge& Edge = Graph.Edges[EdgeIndex];
		const bool bForward = (Edge.StartNodeIndex == FromNode);
		const int32 ToNode = bForward ? Edge.EndNodeIndex : Edge.StartNodeIndex;
		if (!Graph.Nodes.IsValidIndex(FromNode) || !Graph.Nodes.IsValidIndex(ToNode)) return Curve;
		const FVector StartTangent = BlendedStart.Get(Edge.StartTangentWorld);
		const FVector EndTangent = BlendedEnd.Get(Edge.EndTangentWorld);

		Curve.P0 = Graph.Nodes[FromNode].Location;
		Curve.P1 = Graph.Nodes[ToNode].Location;
		const double Length = FVector::Dist(Curve.P0, Curve.P1);
		Curve.T0 = (bForward ? StartTangent : -EndTangent).GetSafeNormal() * Length;
		Curve.T1 = (bForward ? EndTangent : -StartTangent).GetSafeNormal() * Length;
		return Curve;
	}

	TArray<FResolvedJunctionArm> ResolveJunctionArms(const FRoadGraph& Graph, const UGlobalCoordinates* Coordinates, int32 JunctionNode, double MinMaxReach, TFunctionRef<double(int32 EdgeIndex)> HalfWidthOf)
	{
		TArray<FResolvedJunctionArm> Arms;
		if (!Graph.Nodes.IsValidIndex(JunctionNode) || !Graph.IsJunctionNode(JunctionNode)) return Arms;

		TArray<TPair<int32, FVector>> SortedArms;
		GetSortedArmDirections(Graph, Coordinates, JunctionNode, SortedArms);
		TArray<double> Reaches;
		ComputeArmDesiredReaches(Graph, Coordinates, JunctionNode, SortedArms, MinMaxReach, HalfWidthOf, Reaches);
		Arms.Reserve(SortedArms.Num());
		for (int32 i = 0; i < SortedArms.Num(); i++)
		{
			const double DesiredReach = Reaches.IsValidIndex(i) ? Reaches[i] : 0.0;
			FResolvedJunctionArm Arm = ResolveSingleJunctionArm(Graph, Coordinates, JunctionNode, SortedArms[i].Key, DesiredReach, MinMaxReach, HalfWidthOf);
			if (!Arm.EdgeIndices.IsEmpty()) Arms.Add(MoveTemp(Arm));
		}
		return Arms;
	}

	bool IsEdgeOwnedByJunction(const FRoadGraph& Graph, const UGlobalCoordinates* Coordinates, int32 EdgeIndex, double MinMaxReach, double MaxWalkDist, TFunctionRef<double(int32 EdgeIndex)> HalfWidthOf)
	{
		if (!Graph.Edges.IsValidIndex(EdgeIndex) || !Graph.Edges[EdgeIndex].bValid) return false;
		const FRoadEdge& Edge = Graph.Edges[EdgeIndex];
		if (Graph.IsJunctionNode(Edge.StartNodeIndex) || Graph.IsJunctionNode(Edge.EndNodeIndex)) return true;

		auto IsClaimedFromSide = [&](int32 StartNode) -> bool
		{
			int32 CurNode = StartNode;
			int32 CurEdge = EdgeIndex;
			double WalkDist = 0.0;
			const int32 MaxArmEdges = Graph.Edges.Num();
			for (int32 Step = 0; Step < MaxArmEdges && WalkDist <= MaxWalkDist; Step++)
			{
				int32 NextEdge = INDEX_NONE;
				if (!CanStepAlongArm(Graph, CurNode, CurEdge, HalfWidthOf, NextEdge)) return false;
				const int32 NextNode = Graph.GetOtherNode(NextEdge, CurNode);
				if (!Graph.Nodes.IsValidIndex(NextNode) || !Graph.Nodes[NextNode].bValid) return false;
				WalkDist += FVector::Dist(Graph.Nodes[CurNode].Location, Graph.Nodes[NextNode].Location);
				if (Graph.IsJunctionNode(NextNode))
				{
					const double DesiredReach = ComputeArmDesiredReach(Graph, Coordinates, NextNode, NextEdge, MinMaxReach, HalfWidthOf);
					const FResolvedJunctionArm Arm = ResolveSingleJunctionArm(Graph, Coordinates, NextNode, NextEdge, DesiredReach, MinMaxReach, HalfWidthOf);
					return Arm.EdgeIndices.Contains(EdgeIndex);
				}
				if (NextNode == StartNode) return false;
				CurNode = NextNode;
				CurEdge = NextEdge;
			}
			return false;
		};

		return IsClaimedFromSide(Edge.StartNodeIndex) || IsClaimedFromSide(Edge.EndNodeIndex);
	}

	double EvaluateTaper(double HalfWidth, const FTaperEnd& Start, const FTaperEnd& End, double DistanceFromStart, double DistanceFromEnd, double TaperLength)
	{
		const double A = Start.Distance >= 0.0 ? TaperWeight(Start.Distance + DistanceFromStart, TaperLength) : 0.0;
		const double B = End.Distance >= 0.0 ? TaperWeight(End.Distance + DistanceFromEnd, TaperLength) : 0.0;
		if (A <= 0.0 && B <= 0.0) return HalfWidth;
		if (B <= 0.0) return FMath::Lerp(HalfWidth, Start.TargetHalfWidth, A);
		if (A <= 0.0) return FMath::Lerp(HalfWidth, End.TargetHalfWidth, B);
		const double Denom = 1.0 - A * B;
		if (Denom <= KINDA_SMALL_NUMBER) return 0.5 * (Start.TargetHalfWidth + End.TargetHalfWidth);
		return (A * (1.0 - B) * Start.TargetHalfWidth + B * (1.0 - A) * End.TargetHalfWidth + (1.0 - A) * (1.0 - B) * HalfWidth) / Denom;
	}

	FSurfaceMesh MakeEdgeStripChain(const TArray<FEdgeStrip>& Strips, const UGlobalCoordinates* Coordinates, const FSettings& Settings)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE_STR("RoadStrips::MakeEdgeStripChain");

		FSurfaceMesh Surface;
		const int32 NumColumns = FMath::Max(2, Settings.SamplesAcross) + 2;
		int32 EstimatedStations = 1;
		for (const FEdgeStrip& Strip : Strips)
		{
			const double EdgeLength = FVector::Dist(Strip.Curve.P0, Strip.Curve.P1);
			if (EdgeLength >= KINDA_SMALL_NUMBER) EstimatedStations += NumSteps(EdgeLength, Settings.Spacing);
		}
		Surface.Offsets.Reserve(EstimatedStations * NumColumns);
		int32 SharedRow = INDEX_NONE;
		for (int32 Index = 0; Index < Strips.Num(); Index++)
		{
			const FEdgeStrip& Strip = Strips[Index];
			const double EdgeLength = FVector::Dist(Strip.Curve.P0, Strip.Curve.P1);
			if (EdgeLength < KINDA_SMALL_NUMBER) continue;
			auto HalfWidthAt = [&](double T)
			{
				return EvaluateTaper(Strip.HalfWidth, Strip.StartTaper, Strip.EndTaper, T * EdgeLength, (1.0 - T) * EdgeLength, Settings.WidthTaperLength);
			};
			auto UVAt = [&](const FVector&, double T, double Across, double HalfWidth, bool bBevel)
			{
				const double U = bBevel ? FMath::Sign(Across) * (Strip.HalfWidth + Settings.BevelWidth) : Across * Strip.HalfWidth / FMath::Max(HalfWidth, 1.0);
				return FVector2f(static_cast<float>(U / 100.0), static_cast<float>(Strip.VStart + T * Strip.VLength));
			};
			SharedRow = AppendStrip(Surface, Strip.Curve, 0.0, 1.0, Coordinates, Settings, HalfWidthAt, UVAt, SharedRow, SharedRow == INDEX_NONE, Index + 1 == Strips.Num());
		}
		return Surface;
	}

	FSurfaceMesh MakeJunctionSurface(const FVector& Center, const UGlobalCoordinates* Coordinates, const TArray<FJunctionArm>& Arms, const FSettings& Settings)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE_STR("RoadStrips::MakeJunctionSurface");

		FSurfaceMesh Surface;
		const FQuat Alignment = UGlobalCoordinates::Alignment(Coordinates, Center);
		auto To2D = [&](const FVector& Vector) { const FVector Local = Alignment.UnrotateVector(Vector); return FVector2D(Local.X, Local.Y); };

		struct FArmPath
		{
			const FJunctionArm* Arm = nullptr;
			TArray<double> ChordLengths;
			TArray<double> EffectiveLengths;
			TArray<double> StartDistances;
			double TotalLength = 0.0;
		};

		TArray<FArmPath> Paths;
		Paths.Reserve(Arms.Num());
		double MaxHalfWidth = 0.0;
		for (const FJunctionArm& Arm : Arms)
		{
			if (Arm.Curves.IsEmpty()) continue;
			FArmPath Path;
			Path.Arm = &Arm;
			Path.ChordLengths.Reserve(Arm.Curves.Num());
			Path.EffectiveLengths.Reserve(Arm.Curves.Num());
			Path.StartDistances.Reserve(Arm.Curves.Num());
			for (int32 Seg = 0; Seg < Arm.Curves.Num(); Seg++)
			{
				const double Chord = FVector::Dist(Arm.Curves[Seg].P0, Arm.Curves[Seg].P1);
				const double SegTEnd = (Seg + 1 == Arm.Curves.Num()) ? Arm.TEnd : 1.0;
				const double Eff = Chord * SegTEnd;
				Path.StartDistances.Add(Path.TotalLength);
				Path.ChordLengths.Add(Chord);
				Path.EffectiveLengths.Add(Eff);
				Path.TotalLength += Eff;
			}
			if (Path.TotalLength < KINDA_SMALL_NUMBER) continue;
			MaxHalfWidth = FMath::Max(MaxHalfWidth, Arm.HalfWidth);
			Paths.Add(MoveTemp(Path));
		}

		const int32 NumArms = Paths.Num();
		if (NumArms < 2) return Surface;

		auto SampleSeg = [&](const FArmPath& Path, int32 Seg, double LocalT, FVector& OutPos, FVector& OutDeriv, FVector2D& OutRight)
		{
			const FCurve& Curve = Path.Arm->Curves[Seg];
			OutPos = Curve.Position(LocalT);
			OutDeriv = Curve.Derivative(LocalT);
			OutRight = To2D(Curve.RightAt(LocalT, UGlobalCoordinates::Up(Coordinates, OutPos))).GetSafeNormal();
		};
		auto LocateOnPath = [&](const FArmPath& Path, double S, int32& OutSeg, double& OutLocalT)
		{
			const double ClampedS = FMath::Clamp(S, 0.0, Path.TotalLength);
			int32 Seg = Path.Arm->Curves.Num() - 1;
			for (int32 k = 0; k + 1 < Path.Arm->Curves.Num(); k++)
			{
				if (ClampedS <= Path.StartDistances[k] + Path.EffectiveLengths[k])
				{
					Seg = k;
					break;
				}
			}
			const double SegTEnd = (Seg + 1 == Path.Arm->Curves.Num()) ? Path.Arm->TEnd : 1.0;
			OutSeg = Seg;
			OutLocalT = Path.ChordLengths[Seg] > KINDA_SMALL_NUMBER
				? FMath::Clamp((ClampedS - Path.StartDistances[Seg]) / Path.ChordLengths[Seg], 0.0, SegTEnd)
				: 0.0;
		};
		auto PositionAtS = [&](const FArmPath& Path, double S)
		{
			int32 Seg = 0;
			double LocalT = 0.0;
			LocateOnPath(Path, S, Seg, LocalT);
			return Path.Arm->Curves[Seg].Position(LocalT);
		};
		auto SampleAtS = [&](const FArmPath& Path, double S, FVector& OutPos, FVector& OutDeriv, FVector2D& OutRight)
		{
			int32 Seg = 0;
			double LocalT = 0.0;
			LocateOnPath(Path, S, Seg, LocalT);
			SampleSeg(Path, Seg, LocalT, OutPos, OutDeriv, OutRight);
		};
		auto HalfWidthAtS = [&](const FArmPath& Path, double S)
		{
			return EvaluateTaper(Path.Arm->HalfWidth, FTaperEnd{}, Path.Arm->EndTaper, 0.0, FMath::Max(0.0, Path.TotalLength - S), Settings.WidthTaperLength);
		};
		auto EdgePointAtS = [&](const FArmPath& Path, double S, double Side)
		{
			FVector Pos, Deriv;
			FVector2D Right;
			SampleAtS(Path, S, Pos, Deriv, Right);
			return To2D(Pos - Center) + Right * Side * HalfWidthAtS(Path, S);
		};
		const double Tolerance = 1.0;
		const double Spacing = FMath::Max(Settings.Spacing, 1.0);
		const int32 NumAcross = FMath::Max(2, Settings.SamplesAcross);

		TArray<FGeneralPolygon2d> Pieces;
		TArray<FCap> Caps;
		TArray<FVector2D> Directions;
		for (const FArmPath& Path : Paths)
		{
			Directions.Add(To2D(Path.Arm->Curves[0].P1 - Path.Arm->Curves[0].P0).GetSafeNormal());
		}

		for (int32 i = 0; i < NumArms; i++)
		{
			const FArmPath& Path = Paths[i];
			FCap& Cap = Caps.AddDefaulted_GetRef();
			FVector CapPos, CapDeriv;
			SampleAtS(Path, Path.TotalLength, CapPos, CapDeriv, Cap.Right);
			const FVector2D CapCenter = To2D(CapPos - Center);
			const double CapHalfWidth = HalfWidthAtS(Path, Path.TotalLength);
			Cap.HalfWidth = CapHalfWidth;
			for (int32 Across = 0; Across < NumAcross; Across++)
				Cap.Samples.Add(CapCenter + Cap.Right * FMath::Lerp(-CapHalfWidth, CapHalfWidth, static_cast<double>(Across) / (NumAcross - 1)));

			TArray<double> StationDistances;
			for (int32 Seg = 0; Seg < Path.Arm->Curves.Num(); Seg++)
			{
				if (Path.EffectiveLengths[Seg] < KINDA_SMALL_NUMBER) continue;
				const int32 Steps = NumSteps(Path.EffectiveLengths[Seg], Spacing);
				for (int32 Step = 0; Step < Steps; Step++)
					StationDistances.Add(Path.StartDistances[Seg] + Path.EffectiveLengths[Seg] * Step / Steps);
			}

			TArray<FVector2D> Piece;
			Piece.Reserve(StationDistances.Num() * 2 + Cap.Samples.Num());
			for (int32 k = 0; k < StationDistances.Num(); k++) Piece.Add(EdgePointAtS(Path, StationDistances[k], -1.0));
			Piece.Append(Cap.Samples);
			for (int32 k = StationDistances.Num() - 1; k >= 0; k--) Piece.Add(EdgePointAtS(Path, StationDistances[k], 1.0));
			Pieces.Add(MakePiece(MoveTemp(Piece)));
		}

		auto FindTrimDistance = [&](const FArmPath& Path, double TrimDistance)
		{
			constexpr int32 TrimSteps = 64;
			for (int32 Step = 1; Step <= TrimSteps; Step++)
			{
				const double S = Path.TotalLength * Step / TrimSteps;
				if (FVector::Dist(PositionAtS(Path, S), Center) >= TrimDistance) return S;
			}
			return Path.TotalLength;
		};

		for (int32 i = 0; i < NumArms; i++)
		{
			const int32 j = (i + 1) % NumArms;
			const double Gap = FMath::Fmod(FMath::Atan2(Cross2D(Directions[i], Directions[j]), FVector2D::DotProduct(Directions[i], Directions[j])) + UE_DOUBLE_TWO_PI, UE_DOUBLE_TWO_PI);
			if (Gap >= 0.9 * UE_DOUBLE_PI)
			{
				Pieces.Add(MakePiece({ FVector2D::ZeroVector, EdgePointAtS(Paths[i], 0.0, 1.0), EdgePointAtS(Paths[j], 0.0, -1.0) }));
				continue;
			}

			double TrimI = 0.0, TrimJ = 0.0;
			ComputeCornerTrims(Gap, Paths[i].Arm->HalfWidth, Paths[j].Arm->HalfWidth, TrimI, TrimJ);
			const double SI = FindTrimDistance(Paths[i], TrimI);
			const double SJ = FindTrimDistance(Paths[j], TrimJ);

			const FVector2D A = EdgePointAtS(Paths[i], SI, 1.0);
			const FVector2D B = EdgePointAtS(Paths[j], SJ, -1.0);
			if (Cross2D(A, B) <= KINDA_SMALL_NUMBER) continue;

			FVector PosA, DerivA, PosB, DerivB;
			FVector2D RightA, RightB;
			SampleAtS(Paths[i], SI, PosA, DerivA, RightA);
			SampleAtS(Paths[j], SJ, PosB, DerivB, RightB);

			TArray<FVector2D> Piece = { FVector2D::ZeroVector, A };
			const FVector2D DirectionA = To2D(DerivA).GetSafeNormal();
			const FVector2D DirectionB = To2D(DerivB).GetSafeNormal();
			const double Denominator = Cross2D(DirectionA, DirectionB);
			const double S = FMath::Abs(Denominator) > KINDA_SMALL_NUMBER ? Cross2D(B - A, DirectionB) / Denominator : 0.0;
			const double U = FMath::Abs(Denominator) > KINDA_SMALL_NUMBER ? Cross2D(B - A, DirectionA) / Denominator : 0.0;
			const double MaxReach = 2.0 * FMath::Max(A.Size(), B.Size());
			if (S < 0.0 && U < 0.0 && -S <= MaxReach && -U <= MaxReach)
			{
				const FVector2D Control = A + DirectionA * S;
				const int32 Segments = FMath::Max(2, NumSteps((A - Control).Size() + (B - Control).Size(), Spacing));
				for (int32 Segment = 1; Segment < Segments; Segment++)
				{
					const double T = static_cast<double>(Segment) / Segments;
					Piece.Add(FMath::Square(1.0 - T) * A + 2.0 * T * (1.0 - T) * Control + FMath::Square(T) * B);
				}
			}
			else
			{
				const double Chord = FVector2D::Distance(A, B);
				const double Handle = FMath::Min(0.45 * Chord, 0.5 * FMath::Min(A.Size(), B.Size()));
				const FVector2D ControlA = A - DirectionA * Handle;
				const FVector2D ControlB = B - DirectionB * Handle;
				const int32 Segments = FMath::Max(2, NumSteps(Chord + Handle, Spacing));
				for (int32 Segment = 1; Segment < Segments; Segment++)
				{
					const double T = static_cast<double>(Segment) / Segments;
					const double Inv = 1.0 - T;
					Piece.Add(Inv * Inv * Inv * A + 3.0 * Inv * Inv * T * ControlA + 3.0 * Inv * T * T * ControlB + T * T * T * B);
				}
			}
			Piece.Add(B);
			Pieces.Add(MakePiece(MoveTemp(Piece)));
		}

		TArray<FGeneralPolygon2d> Union;
		if (!UE::Geometry::PolygonsUnion(Pieces, Union, false)) return Surface;

		auto FindCap = [&](const FVector2D& A, const FVector2D& B) -> const FCap*
		{
			for (const FCap& Cap : Caps)
			{
				const UE::Geometry::FSegment2d Line(Cap.Samples[0], Cap.Samples.Last());
				if (Line.DistanceSquared(A) < FMath::Square(Tolerance) && Line.DistanceSquared(B) < FMath::Square(Tolerance)) return &Cap;
			}
			return nullptr;
		};
		auto CornerOutward = [&](const FVector2D& Point)
		{
			for (const FCap& Cap : Caps)
			{
				if (FVector2D::DistSquared(Point, Cap.Samples[0]) < FMath::Square(Tolerance)) return -Cap.Right;
				if (FVector2D::DistSquared(Point, Cap.Samples.Last()) < FMath::Square(Tolerance)) return Cap.Right;
			}
			return FVector2D::ZeroVector;
		};
		auto OffsetAt = [&](const FVector2D& Point)
		{
			const double ToleranceSq = FMath::Square(Tolerance);
			const double CenterDistSq = Point.SizeSquared();
			double WeightSum = CenterDistSq >= ToleranceSq ? 1.0 / CenterDistSq : 0.0;
			double WeightedWidth = MaxHalfWidth * WeightSum;
			for (const FCap& Cap : Caps)
			{
				const double DistSq = UE::Geometry::FSegment2d(Cap.Samples[0], Cap.Samples.Last()).DistanceSquared(Point);
				if (DistSq < ToleranceSq) return Settings.Offset + WidthOffsetBias(Cap.HalfWidth);
				const double Weight = 1.0 / DistSq;
				WeightSum += Weight;
				WeightedWidth += Cap.HalfWidth * Weight;
			}
			return Settings.Offset + WidthOffsetBias(CenterDistSq < ToleranceSq ? MaxHalfWidth : WeightedWidth / WeightSum);
		};
		auto AddVertex = [&](const FVector2D& Point, double Offset, bool bRoad)
		{
			return Surface.AddVertex(Center + Alignment.RotateVector(FVector(Point.X, Point.Y, 0.0)), Offset, FVector2f(Point / 100.0), bRoad);
		};
		auto AddTriangle = [&](int32 A, int32 B, int32 C)
		{
			const bool bClockwise = Cross2D(To2D(Surface.Mesh.GetVertex(B) - Surface.Mesh.GetVertex(A)), To2D(Surface.Mesh.GetVertex(C) - Surface.Mesh.GetVertex(A))) <= 0.0;
			if (bClockwise) Surface.AddTriangle(A, B, C);
			else Surface.AddTriangle(A, C, B);
		};

		for (const FGeneralPolygon2d& Region : Union)
		{
			const double OutwardSign = Region.OuterIsClockwise() ? -1.0 : 1.0;
			TArray<FPolygon2d> Loops = { Region.GetOuter() };
			Loops.Append(Region.GetHoles());

			TArray<TArray<FBoundaryPoint>> Boundaries;
			for (const FPolygon2d& Loop : Loops)
			{
				const TArray<FVector2D>& Vertices = Loop.GetVertices();
				TArray<FBoundaryPoint>& Boundary = Boundaries.AddDefaulted_GetRef();
				for (int32 k = 0; k < Vertices.Num(); k++)
				{
					const FVector2D A = Vertices[k];
					const FVector2D B = Vertices[(k + 1) % Vertices.Num()];
					const FCap* Cap = FindCap(A, B);
					Boundary.Add({ A, CornerOutward(A), Cap == nullptr });
					if (Cap)
					{
						const FVector2D Direction = B - A;
						const double LengthSquared = FMath::Max(Direction.SizeSquared(), UE_DOUBLE_KINDA_SMALL_NUMBER);
						TArray<FVector2D> Inner;
						for (const FVector2D& Sample : Cap->Samples)
						{
							const double Alpha = FVector2D::DotProduct(Sample - A, Direction) / LengthSquared;
							if (Alpha * FMath::Sqrt(LengthSquared) > Tolerance && (1.0 - Alpha) * FMath::Sqrt(LengthSquared) > Tolerance) Inner.Add(Sample);
						}
						Inner.Sort([&](const FVector2D& P, const FVector2D& Q) { return FVector2D::DotProduct(P - A, Direction) < FVector2D::DotProduct(Q - A, Direction); });
						for (const FVector2D& Sample : Inner) Boundary.Add({ Sample, FVector2D::ZeroVector, false });
						continue;
					}
					const int32 Steps = NumSteps((B - A).Size(), Spacing);
					for (int32 Step = 1; Step < Steps; Step++) Boundary.Add({ FMath::Lerp(A, B, static_cast<double>(Step) / Steps) });
				}
			}

			TArray<FVector2D> Points;
			TArray<FIndex2i> Edges;
			TArray<FPolygon2d> RefinedLoops;
			for (const TArray<FBoundaryPoint>& Boundary : Boundaries)
			{
				const int32 First = Points.Num();
				FPolygon2d& Refined = RefinedLoops.AddDefaulted_GetRef();
				for (int32 k = 0; k < Boundary.Num(); k++)
				{
					Points.Add(Boundary[k].Position);
					Refined.AppendVertex(Boundary[k].Position);
					Edges.Add(FIndex2i(First + k, First + (k + 1) % Boundary.Num()));
				}
			}

			const double GridSpacing = FMath::Max(50.0, FMath::Min(Spacing, 2.0 * MaxHalfWidth / (NumAcross - 1)));
			const UE::Geometry::FAxisAlignedBox2d Bounds = RefinedLoops[0].Bounds();
			for (double X = Bounds.Min.X + GridSpacing * 0.5; X < Bounds.Max.X; X += GridSpacing)
				for (double Y = Bounds.Min.Y + GridSpacing * 0.5; Y < Bounds.Max.Y; Y += GridSpacing)
				{
					const FVector2D Point(X, Y);
					if (!Region.Contains(Point)) continue;
					bool bFarFromBoundary = true;
					for (const FPolygon2d& Loop : RefinedLoops) bFarFromBoundary &= Loop.DistanceSquared(Point) > FMath::Square(0.3 * GridSpacing);
					if (bFarFromBoundary) Points.Add(Point);
				}

			FDelaunay2 Delaunay;
			TArray<FIndex3i> Triangles;
			const FDelaunay2::EFillMode FillMode = Region.OuterIsClockwise() ? FDelaunay2::EFillMode::NegativeWinding : FDelaunay2::EFillMode::PositiveWinding;
			if (Delaunay.Triangulate(Points, Edges)) Triangles = Delaunay.GetFilledTriangles(Edges, FillMode);
			else Delaunay.GetFilledTrianglesGeneralizedWinding(Triangles, Points, Edges, FillMode);

			const int32 First = Surface.Mesh.VertexCount();
			for (const FVector2D& Point : Points) AddVertex(Point, OffsetAt(Point), true);
			for (const FIndex3i& Triangle : Triangles) AddTriangle(First + Triangle.A, First + Triangle.B, First + Triangle.C);

			int32 LoopStart = First;
			for (const TArray<FBoundaryPoint>& Boundary : Boundaries)
			{
				const int32 Count = Boundary.Num();
				for (int32 k = 0; k < Count; k++)
					if (!Boundary[k].bBevelToNext) Surface.LockEdge(LoopStart + k, LoopStart + (k + 1) % Count);
				LoopStart += Count;
			}

			if (Settings.BevelWidth <= 0.0) continue;

			LoopStart = First;
			for (const TArray<FBoundaryPoint>& Boundary : Boundaries)
			{
				const int32 Count = Boundary.Num();
				TArray<int32> Outer;
				Outer.Init(INDEX_NONE, Count);
				auto OuterIndex = [&](int32 k)
				{
					if (Outer[k] == INDEX_NONE)
					{
						FVector2D Outward = Boundary[k].Outward;
						if (Outward.IsNearlyZero())
						{
							const FVector2D Tangent = (Boundary[(k + 1) % Count].Position - Boundary[(k + Count - 1) % Count].Position).GetSafeNormal();
							Outward = OutwardSign * FVector2D(Tangent.Y, -Tangent.X);
						}
						Outer[k] = AddVertex(Boundary[k].Position + Outward * Settings.BevelWidth, -Settings.BevelDepth, false);
					}
					return Outer[k];
				};
				for (int32 k = 0; k < Count; k++)
				{
					if (!Boundary[k].bBevelToNext) continue;
					const int32 Next = (k + 1) % Count;
					const int32 OuterK = OuterIndex(k);
					const int32 OuterNext = OuterIndex(Next);
					AddTriangle(LoopStart + k, OuterK, OuterNext);
					AddTriangle(LoopStart + k, OuterNext, LoopStart + Next);
				}
				LoopStart += Count;
			}
		}
		return Surface;
	}

	struct FDrapeQueue::FState
	{
		struct FJob
		{
			FSurfaceSampler Sampler;
			bool bConform = false;
			FTransform ComponentTransform;
			TUniqueFunction<bool(const UGlobalCoordinates*, FSurfaceMesh&)> MakeSurface;
			TFunction<void(FDynamicMesh3&&)> Commit;
			TSharedPtr<std::atomic<bool>, ESPMode::ThreadSafe> CancelToken;
			uint64 QueueGeneration = 0;
		};

		FCriticalSection Mutex;
		TDeque<FJob> PendingJobs;
		int32 ActiveWorkers = 0;
		std::atomic<uint64> CancelGeneration{ 0 };
	};

	FDrapeQueue::FDrapeQueue() : State(MakeShared<FState, ESPMode::ThreadSafe>()) {}
	FDrapeQueue::~FDrapeQueue() = default;

	void FDrapeQueue::CancelAll()
	{
		if (!State) return;
		State->CancelGeneration.fetch_add(1, std::memory_order_release);
		FScopeLock Lock(&State->Mutex);
		State->PendingJobs.Empty();
	}

	void FDrapeQueue::Enqueue(
		const FSurfaceSampler& Sampler,
		bool bConformToTerrainRidges,
		const FTransform& ComponentTransform,
		int32 MaxConcurrentTasks,
		TUniqueFunction<bool(const UGlobalCoordinates*, FSurfaceMesh&)> MakeSurface,
		TFunction<void(FDynamicMesh3&&)> Commit,
		TSharedPtr<std::atomic<bool>, ESPMode::ThreadSafe> CancelToken)
	{
		if (IsEngineExitRequested()) return;
		if (!State) State = MakeShared<FState, ESPMode::ThreadSafe>();

		const int32 MaxWorkers = FMath::Max(1, MaxConcurrentTasks);
		bool bSpawnWorker = false;
		{
			FScopeLock Lock(&State->Mutex);
			State->PendingJobs.PushLast(FState::FJob{
				Sampler, bConformToTerrainRidges, ComponentTransform,
				MoveTemp(MakeSurface), MoveTemp(Commit), MoveTemp(CancelToken),
				State->CancelGeneration.load(std::memory_order_acquire)
			});
			if (State->ActiveWorkers < MaxWorkers)
			{
				State->ActiveWorkers++;
				bSpawnWorker = true;
			}
		}
		if (!bSpawnWorker) return;

		Async(EAsyncExecution::ThreadPool, [QueueState = State]()
		{
			while (true)
			{
				FState::FJob Job;
				{
					FScopeLock Lock(&QueueState->Mutex);
					if (IsEngineExitRequested() || QueueState->PendingJobs.IsEmpty())
					{
						QueueState->PendingJobs.Empty();
						QueueState->ActiveWorkers--;
						return;
					}
					Job = MoveTemp(QueueState->PendingJobs.First());
					QueueState->PendingJobs.PopFirst();
				}

				auto ShouldAbort = [&]()
				{
					return IsEngineExitRequested()
						|| QueueState->CancelGeneration.load(std::memory_order_acquire) != Job.QueueGeneration
						|| (Job.CancelToken && Job.CancelToken->load(std::memory_order_relaxed));
				};
				if (ShouldAbort()) continue;

				TRACE_CPUPROFILER_EVENT_SCOPE_STR("RoadStrips::DrapeAsync");
				FSurfaceMesh Surface;
				{
					FGCScopeGuard GCGuard;
					UWorld* World = Job.Sampler.World.Get();
					if (!IsValid(World) || World->bIsTearingDown || !Job.MakeSurface(Job.Sampler.Coordinates.Get(), Surface)) continue;
				}
				if (!Surface.Drape(Job.Sampler, Job.bConform, ShouldAbort) || ShouldAbort()) continue;

				TSharedRef<FDynamicMesh3> Mesh = MakeShared<FDynamicMesh3>(Surface.Build(Job.ComponentTransform));
				if (ShouldAbort()) continue;

				Concurrency::RunOnGameThreadThrottled([QueueState, QueueGen = Job.QueueGeneration, CancelToken = Job.CancelToken, Mesh, Commit = MoveTemp(Job.Commit)]()
				{
					TRACE_CPUPROFILER_EVENT_SCOPE_STR("RoadStrips::DrapeAsync::Commit");
					if (IsEngineExitRequested() || QueueState->CancelGeneration.load(std::memory_order_acquire) != QueueGen) return;
					if (CancelToken && CancelToken->load(std::memory_order_relaxed)) return;
					if (Commit) Commit(MoveTemp(*Mesh));
				});
			}
		});
	}
}
