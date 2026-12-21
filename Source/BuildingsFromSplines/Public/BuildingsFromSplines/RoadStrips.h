// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "UObject/WeakObjectPtr.h"
#include "UObject/WeakObjectPtrTemplates.h"
#include "DynamicMesh/DynamicMesh3.h"
#include <atomic>

class UWorld;
class UGlobalCoordinates;
struct FLCSurfaceFilter;
struct FRoadGraph;

namespace RoadStrips
{
	struct FSettings
	{
		double Spacing = 0.0;
		int32 SamplesAcross = 0;
		double Offset = 0.0;
		double BevelWidth = 0.0;
		double BevelDepth = 0.0;
		double WidthTaperLength = 0.0;
	};

	struct FTaperEnd
	{
		double Distance = -1.0;
		double TargetHalfWidth = 0.0;
	};

	struct FCurve
	{
		FVector P0 = FVector::ZeroVector;
		FVector T0 = FVector::ZeroVector;
		FVector P1 = FVector::ZeroVector;
		FVector T1 = FVector::ZeroVector;

		FVector Position(double T) const { return FMath::CubicInterp(P0, T0, P1, T1, T); }
		FVector Derivative(double T) const { return FMath::CubicInterpDerivative(P0, T0, P1, T1, T); }
		FVector RightAt(double T, const FVector& Up) const;
	};

	struct FSurfaceSampler
	{
		TWeakObjectPtr<UWorld> World;
		TSharedPtr<FLCSurfaceFilter> Filter;
		TWeakObjectPtr<UGlobalCoordinates> Coordinates;
	};

	struct FSurfaceMesh
	{
		UE::Geometry::FDynamicMesh3 Mesh;
		TArray<double> Offsets;
		TSet<int32> LockedEdges;

		FSurfaceMesh();
		int32 AddVertex(const FVector& Location, double Offset, const FVector2f& UV, bool bRoad);
		void AddTriangle(int32 A, int32 B, int32 C);
		void LockEdge(int32 A, int32 B);
		bool Drape(const FSurfaceSampler& Sampler, bool bConformToTerrainRidges = false);
		bool Drape(const FSurfaceSampler& Sampler, bool bConformToTerrainRidges, TFunctionRef<bool()> ShouldAbort);
		UE::Geometry::FDynamicMesh3 Build(const FTransform& ComponentTransform);
	};

	struct FEdgeStrip
	{
		FCurve Curve;
		double HalfWidth = 0.0;
		FTaperEnd StartTaper;
		FTaperEnd EndTaper;
		double VStart = 0.0;
		double VLength = 0.0;
	};

	struct FJunctionArm
	{
		TArray<FCurve> Curves;
		double TEnd = 1.0;
		double HalfWidth = 0.0;
		FTaperEnd EndTaper;
	};

	struct FResolvedJunctionArm
	{
		TArray<int32> EdgeIndices;
		TArray<int32> NodeIndices;
		double LastEdgeTEnd = 1.0;
		double HalfWidth = 0.0;
	};

	FCurve BuildEdgeCurve(const FRoadGraph& Graph, int32 EdgeIndex, int32 FromNode, const TOptional<FVector>& BlendedStart, const TOptional<FVector>& BlendedEnd);

	TArray<FResolvedJunctionArm> ResolveJunctionArms(const FRoadGraph& Graph, const UGlobalCoordinates* Coordinates, int32 JunctionNode, double MinMaxReach, TFunctionRef<double(int32 EdgeIndex)> HalfWidthOf);

	bool IsEdgeOwnedByJunction(const FRoadGraph& Graph, const UGlobalCoordinates* Coordinates, int32 EdgeIndex, double MinMaxReach, double MaxWalkDist, TFunctionRef<double(int32 EdgeIndex)> HalfWidthOf);

	double EvaluateTaper(double HalfWidth, const FTaperEnd& Start, const FTaperEnd& End, double DistanceFromStart, double DistanceFromEnd, double TaperLength);

	const TMap<FName, double>& DefaultHighwayWidths();

	const TArray<FName>& DefaultHighwaysWithMarkings();

	FSurfaceMesh MakeEdgeStripChain(const TArray<FEdgeStrip>& Strips, const UGlobalCoordinates* Coordinates, const FSettings& Settings);

	FSurfaceMesh MakeJunctionSurface(const FVector& Center, const UGlobalCoordinates* Coordinates, const TArray<FJunctionArm>& Arms, const FSettings& Settings);

	class FDrapeQueue
	{
	public:
		FDrapeQueue();
		~FDrapeQueue();

		void Enqueue(
			const FSurfaceSampler& Sampler,
			bool bConformToTerrainRidges,
			const FTransform& ComponentTransform,
			int32 MaxConcurrentTasks,
			TUniqueFunction<bool(const UGlobalCoordinates*, FSurfaceMesh&)> MakeSurface,
			TFunction<void(UE::Geometry::FDynamicMesh3&&)> Commit,
			TSharedPtr<std::atomic<bool>, ESPMode::ThreadSafe> CancelToken = nullptr);
		void CancelAll();

	private:
		struct FState;
		TSharedPtr<FState, ESPMode::ThreadSafe> State;
	};
}
