// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#include "SplineImporter/PCGOGRSurfaceSampler.h"
#include "SplineImporter/LogSplineImporter.h"
#include "SplineImporter/OGRArealIndex.h"

#include "Coordinates/LevelCoordinates.h"
#include "LandscapeUtils/LandscapeUtils.h"
#include "LCCommon/LCBlueprintLibrary.h"
#include "LCCommon/LCHoleProvider.h"

#include "PCGComponent.h"
#if !UE_VERSION_OLDER_THAN(5, 7, 0)
#include "PCGGraphExecutionStateInterface.h"
#endif
#include "Data/PCGPointData.h"
#include "Data/PCGSpatialData.h"
#include "Elements/PCGActorSelector.h"

#include "Components/SplineComponent.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "HAL/PlatformTime.h"
#include "UObject/GarbageCollection.h"
#include "GenericQuadTree.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(PCGOGRSurfaceSampler)

#define LOCTEXT_NAMESPACE "FSplineImporterModule"

FPCGElementPtr UPCGOGRSurfaceSamplerSettings::CreateElement() const
{
	return MakeShared<FPCGOGRSurfaceSamplerElement>();
}

#if !UE_VERSION_OLDER_THAN(5, 7, 0)

#if WITH_EDITOR
void UPCGOGRSurfaceSamplerSettings::GetStaticTrackedKeys(FPCGSelectionKeyToSettingsMap& OutKeysToSettings, TArray<TObjectPtr<const UPCGGraph>>& OutVisitedGraphs) const
{
	if (ExclusionRadiusCm <= 0.0 && FilledSplinesTags.IsEmpty()) return;
	if (ExclusionRadiusCm > 0.0)
	{
		for (const FName& Tag : SplinesTags) OutKeysToSettings.FindOrAdd(FPCGSelectionKey(Tag)).Emplace(this, false);
	}
	for (const FName& Tag : FilledSplinesTags)
	{
		if (ExclusionRadiusCm <= 0.0 || !SplinesTags.Contains(Tag))
		{
			OutKeysToSettings.FindOrAdd(FPCGSelectionKey(Tag)).Emplace(this, false);
		}
	}
}
#endif

namespace LCOGRSampler
{
	constexpr double Pi = 3.14159265358979323846;

	FORCEINLINE uint64 Mix64(uint64 X)
	{
		X += 0x9E3779B97F4A7C15ull;
		X = (X ^ (X >> 30)) * 0xBF58476D1CE4E5B9ull;
		X = (X ^ (X >> 27)) * 0x94D049BB133111EBull;
		return X ^ (X >> 31);
	}

	FORCEINLINE double Unit(uint64 X) { return double(X >> 11) * (1.0 / 9007199254740992.0); }

	FORCEINLINE uint64 HashCell(uint64 Salt, int64 Row, int64 Col) { return Mix64(Mix64(Salt ^ uint64(Row)) + uint64(Col)); }

	struct FSphereLattice
	{
		double RadiusCm = 637100000.0;
		double SpacingCm = 1000.0;
		double DLatRad = 0.0;
		double DLatDeg = 0.0;
		int64 MaxRow = 0;

		void Init(double InRadiusCm, double InSpacingCm)
		{
			RadiusCm = FMath::Max(InRadiusCm, 1.0);
			SpacingCm = FMath::Max(InSpacingCm, 1.0);
			DLatRad = SpacingCm / RadiusCm;
			DLatDeg = FMath::RadiansToDegrees(DLatRad);
			MaxRow = FMath::FloorToInt64(0.5 * Pi / DLatRad + 1e-9);
		}

		int64 NumInRow(int64 Row) const
		{
			const double Circumference = 2.0 * Pi * RadiusCm * FMath::Cos(double(Row) * DLatRad);
			return FMath::Max<int64>(1, FMath::RoundToInt64(Circumference / SpacingCm));
		}
	};

	static bool GetCap(const FVector& PlanetCenter, const FVector& Center, double Radius, FVector& OutDirection, double& OutAngle)
	{
		const FVector V = Center - PlanetCenter;
		const double D = V.Size();
		if (D <= Radius || D < 1e-6) return false;
		OutDirection = V / D;
		OutAngle = FMath::Asin(Radius / D);
		return true;
	}

	class FSplineExclusion
	{
	public:
		bool Init(
			const FVector& InPlanetCenter,
			double InBodyRadiusCm,
			const FVector& CellDirection,
			int32 NumCandidates,
			TFunctionRef<FVector(int32)> GetCandidateWorldPos,
			double InRadiusCm,
			TArray<FVector2D>& OutCandidates2D)
		{
			Reset();
			if (NumCandidates <= 0 || CellDirection.IsNearlyZero()) return false;

			PlanetCenter = InPlanetCenter;
			BodyRadiusCm = InBodyRadiusCm;
			Radius = FMath::Max(InRadiusCm, 0.0);
			RadiusSq = Radius * Radius;
			Up = CellDirection;
			const FVector Ref = FMath::Abs(Up.Z) < 0.9 ? FVector::UpVector : FVector::RightVector;
			Right = FVector::CrossProduct(Up, Ref).GetSafeNormal();
			Forward = FVector::CrossProduct(Up, Right);

			CandBounds2D = FBox2D(ForceInit);
			OutCandidates2D.Reset(NumCandidates);
			for (int32 i = 0; i < NumCandidates; ++i)
			{
				const FVector Radial = GetCandidateWorldPos(i) - PlanetCenter;
				const FVector2D Q(FVector::DotProduct(Radial, Right), FVector::DotProduct(Radial, Forward));
				OutCandidates2D.Add(Q);
				CandBounds2D += Q;
			}
			if (!CandBounds2D.bIsValid) return false;

			const FBox2D TreeBox = CandBounds2D.ExpandBy(1.0);
			SegmentTree = MakeUnique<TQuadTree<int32>>(TreeBox, static_cast<float>(FMath::Max(2.0 * Radius, 200.0)));
			return true;
		}

		void Reset()
		{
			Segments.Empty();
			SegmentTree.Reset();
			Polygons.Empty();
			PolygonIndex.Reset();
		}

		bool IsEmpty() const { return Segments.IsEmpty() && Polygons.IsEmpty() && (!PolygonIndex.IsValid() || PolygonIndex->IsEmpty()); }

		void AddSpline(
			const FInterpCurveVector& PositionCurve,
			const FTransform& Transform,
			TConstArrayView<TArray<FVector>> Holes,
			bool bClosedLoop,
			bool bExcludeBorder,
			bool bFillInterior,
			double CurveStepCm)
		{
			const TArray<FInterpCurvePoint<FVector>>& Points = PositionCurve.Points;
			const int32 N = Points.Num();
			const bool bWantBorder = bExcludeBorder && Radius > 0.0;
			if (N < 2 || (!bWantBorder && !bFillInterior)) return;

			auto ProjectRing = [&](int32 NumSpans, bool bCollect, auto&& GetSpan, TArray<FVector2D>& OutVerts) -> bool
			{
				if (bCollect) OutVerts.Reserve(NumSpans);
				bool bValid = bCollect;
				for (int32 i = 0; i < NumSpans; ++i)
				{
					FVector W0, W1;
					int32 Steps = 1;
					const auto Eval = GetSpan(i, W0, W1, Steps);
					FVector2D Prev;
					bool bHavePrev = false;
					for (int32 s = 0; s <= Steps; ++s)
					{
						const FVector W = (s == 0) ? W0 : ((s == Steps) ? W1 : Eval(s, Steps));
						FVector2D Curr;
						if (!ProjectTo2D(W, Curr))
						{
							bValid = false;
							bHavePrev = false;
							continue;
						}
						if (s > 0 && bWantBorder && bHavePrev) AddSegment(Prev, Curr);
						if (bValid && s < Steps) OutVerts.Add(Curr);
						Prev = Curr;
						bHavePrev = true;
					}
				}
				return bValid && OutVerts.Num() >= 3 && FBox2D(OutVerts).Intersect(CandBounds2D);
			};

			const double ScaleMax = Transform.GetScale3D().GetAbsMax();
			TArray<FVector2D> PolyVerts;
			const bool bAddPoly = ProjectRing(bClosedLoop ? N : (N - 1), bFillInterior, [&](int32 i, FVector& W0, FVector& W1, int32& Steps)
			{
				const int32 j = (i + 1 < N) ? (i + 1) : 0;
				W0 = Transform.TransformPosition(Points[i].OutVal);
				W1 = Transform.TransformPosition(Points[j].OutVal);
				const bool bLinear = Points[i].InterpMode == CIM_Linear;
				const float T0 = Points[i].InVal;
				const float T1 = (i + 1 < N) ? Points[j].InVal : (PositionCurve.bIsLooped ? (T0 + PositionCurve.LoopKeyOffset) : T0);
				const double Chord = FVector::Dist(W0, W1);
				const double TangentBound = bLinear ? 0.0 : 0.25 * (Points[i].LeaveTangent.Size() + Points[j].ArriveTangent.Size()) * ScaleMax;
				const double StepLen = bLinear ? 50000.0 : FMath::Max(CurveStepCm, 50.0);
				Steps = (!bLinear && T1 <= T0) ? 1 : FMath::Clamp(FMath::CeilToInt(FMath::Max(Chord, TangentBound * 2.0) / StepLen), 1, 64);
				return [&, W0, W1, bLinear, T0, T1](int32 s, int32 NumSteps)
				{
					return bLinear
						? FMath::Lerp(W0, W1, double(s) / double(NumSteps))
						: Transform.TransformPosition(PositionCurve.Eval(FMath::Lerp(T0, T1, float(s) / float(NumSteps)), FVector::ZeroVector));
				};
			}, PolyVerts);

			FOGRArealIndex::FPolygon2D Poly;
			if (bAddPoly) Poly.Outer = MoveTemp(PolyVerts);

			if ((bAddPoly || bWantBorder) && !Holes.IsEmpty())
			{
				for (const TArray<FVector>& Hole : Holes)
				{
					const int32 HoleN = Hole.Num();
					if (HoleN < 3) continue;
					TArray<FVector2D> HoleVerts;
					if (ProjectRing(HoleN, bAddPoly, [&](int32 i, FVector& W0, FVector& W1, int32& Steps)
					{
						W0 = Hole[i];
						W1 = Hole[(i + 1 < HoleN) ? (i + 1) : 0];
						Steps = FMath::Clamp(FMath::CeilToInt(FVector::Dist(W0, W1) / 50000.0), 1, 64);
						return [W0, W1](int32 s, int32 NumSteps) { return FMath::Lerp(W0, W1, double(s) / double(NumSteps)); };
					}, HoleVerts))
					{
						Poly.Holes.Add(MoveTemp(HoleVerts));
					}
				}
			}

			if (bAddPoly) Polygons.Add(MoveTemp(Poly));
		}

		void FinalizeGrid()
		{
			if (!Polygons.IsEmpty()) PolygonIndex = FOGRArealIndex::Create(Polygons);
			Polygons.Empty();
		}

		bool IsExcluded(const FVector2D& Q) const
		{
			if (!Segments.IsEmpty() && SegmentTree.IsValid())
			{
				TArray<int32, TInlineAllocator<32>> CandidateSegs;
				SegmentTree->GetElements(FBox2D(Q, Q), CandidateSegs);
				for (int32 SegId : CandidateSegs)
				{
					const FSegment2D& Seg = Segments[SegId];
					if (FVector2D::DistSquared(Q, FMath::ClosestPointOnSegment2D(Q, Seg.A, Seg.B)) <= RadiusSq) return true;
				}
			}
			return PolygonIndex.IsValid() && PolygonIndex->Contains(Q.X, Q.Y);
		}

	private:
		struct FSegment2D { FVector2D A; FVector2D B; };

		bool ProjectTo2D(const FVector& WorldPos, FVector2D& Out2D) const
		{
			const FVector Radial = WorldPos - PlanetCenter;
			const double RadialSq = Radial.SizeSquared();
			if (RadialSq < 1.0 || FVector::DotProduct(Radial, Up) <= 0.0) return false;
			const double Scale = BodyRadiusCm / FMath::Sqrt(RadialSq);
			Out2D.X = FVector::DotProduct(Radial, Right) * Scale;
			Out2D.Y = FVector::DotProduct(Radial, Forward) * Scale;
			return true;
		}

		void AddSegment(const FVector2D& A, const FVector2D& B)
		{
			const FBox2D TreeBox = SegmentTree->GetTreeBox();
			FBox2D SegBox(A.ComponentMin(B) - FVector2D(Radius), A.ComponentMax(B) + FVector2D(Radius));
			if (!SegBox.Intersect(TreeBox)) return;
			SegBox.Min = SegBox.Min.ComponentMax(TreeBox.Min);
			SegBox.Max = SegBox.Max.ComponentMin(TreeBox.Max);
			const int32 SegId = Segments.Add({ A, B });
			SegmentTree->Insert(SegId, SegBox);
		}

		FVector PlanetCenter = FVector::ZeroVector;
		FVector Up = FVector::UpVector;
		FVector Right = FVector::RightVector;
		FVector Forward = FVector::ForwardVector;
		double BodyRadiusCm = 637100000.0;
		double Radius = 0.0;
		double RadiusSq = 0.0;
		FBox2D CandBounds2D = FBox2D(ForceInit);
		TArray<FSegment2D> Segments;
		TUniquePtr<TQuadTree<int32>> SegmentTree;
		TArray<FOGRArealIndex::FPolygon2D> Polygons;
		TSharedPtr<const FOGRArealIndex> PolygonIndex;
	};
}

struct FOGRSurfaceSamplerState
{
	enum class EStage : uint8 { Enumerate, Prepare, Exclude, Trace, Done };
	enum class EExcludePhase : uint8 { Init, IndexSplines, FilterCandidates };

	struct FCandidate
	{
		double LonDeg;
		double LatDeg;
		int32 Seed;
	};

	struct FNearbySpline
	{
		FInterpCurveVector Position;
		FTransform Transform;
		TArray<TArray<FVector>> Holes;
		bool bClosedLoop = false;
		bool bExcludeBorder = false;
		bool bFillInterior = false;
	};

	EStage Stage = EStage::Enumerate;
	EExcludePhase ExcludePhase = EExcludePhase::Init;

	TWeakObjectPtr<UWorld> World;
	TWeakObjectPtr<UGlobalCoordinates> Coordinates;
	UPCGPointData* OutData = nullptr;

	FBox CellBox = FBox(ForceInit);
	double MinAltitudeCm = 0.0;
	double MaxAltitudeCm = 0.0;
	bool bFilterSlope = false;
	double MinSlopeCos = -1.0;
	double SlopeEmbedRadiusCm = 0.0;
	double Jitter = 0.0;
	uint64 SeedSalt = 0;
	double TimeSliceSeconds = 0.004;
	LCOGRSampler::FSphereLattice Lattice;

	double LatMin = 0.0, LatMax = 0.0, LonMin = 0.0, LonMax = 0.0;
	bool bAllLongitudes = false;
	int64 Row = 0;
	int64 RowHi = -1;
	bool bRowReady = false;
	int64 RowCount = 1;
	double RowDLonDeg = 360.0;
	int64 Col = 0;
	int64 ColHi = -1;

	bool bInsideGeometry = false;
	TWeakObjectPtr<AOGRGeometry> GeometryActor;
	TSharedPtr<const FOGRArealIndex> AreaIndex;
	TArray<FNearbySpline> NearbySplines;
	LCOGRSampler::FSplineExclusion ExclusionIndex;
	TArray<FVector2D> CandidatePositions2D;
	double ExcludeCurveStepCm = 200.0;
	int32 NextExcludeSpline = 0;
	int32 NextExcludeCandidate = 0;
	int32 WriteCandidateIndex = 0;

	FLCSurfaceFilter SurfaceFilter;
	TArray<FCandidate> Candidates;
	int32 NextCandidate = 0;
};

namespace
{
	using EStage = FOGRSurfaceSamplerState::EStage;

	bool IsInsideHalfOpen(const FBox& Box, const FVector& P)
	{
		return P.X >= Box.Min.X && P.X < Box.Max.X
			&& P.Y >= Box.Min.Y && P.Y < Box.Max.Y
			&& P.Z >= Box.Min.Z && P.Z < Box.Max.Z;
	}

	struct FExclusionArea
	{
		double Radius = 0.0;
		double Step = 200.0;
		double MarginAngle = 0.0;
		FVector CellDirection = FVector::ZeroVector;
		double CellAngle = 0.0;
		bool bHasCap = false;

		bool Init(const UGlobalCoordinates& G, const UPCGOGRSurfaceSamplerSettings& Settings, const FOGRSurfaceSamplerState& S)
		{
			Radius = Settings.ExclusionRadiusCm;
			if (Radius <= 0.0 && Settings.FilledSplinesTags.IsEmpty()) return false;
			Step = FMath::Clamp(Radius > 0.0 ? Radius * 0.5 : 200.0, 50.0, 500.0);
			MarginAngle = (Radius + Step) / G.BodyRadiusCm;
			bHasCap = LCOGRSampler::GetCap(G.SphereCenter(), S.CellBox.GetCenter(), S.CellBox.GetExtent().Size(), CellDirection, CellAngle);
			if (!bHasCap)
			{
				CellDirection = (S.CellBox.GetCenter() - G.SphereCenter()).GetSafeNormal();
				if (CellDirection.IsNearlyZero())
				{
					CellDirection = (G.ToWorld((S.LonMin + S.LonMax) * 0.5, (S.LatMin + S.LatMax) * 0.5, 0.0) - G.SphereCenter()).GetSafeNormal();
				}
			}
			return !CellDirection.IsNearlyZero();
		}
	};

	void CollectNearbySplines(UWorld* World, const UGlobalCoordinates& G, const UPCGOGRSurfaceSamplerSettings* Settings, FOGRSurfaceSamplerState& S)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE_STR("OGRSurfaceSampler::CollectNearbySplines");

		FExclusionArea Area;
		if (!Area.Init(G, *Settings, S)) return;

		const bool bHasBorderFilter = !Settings->SplinesTags.IsEmpty();
		const bool bHasFillFilter = !Settings->FilledSplinesTags.IsEmpty();
		const bool bBorderAll = Area.Radius > 0.0 && !bHasBorderFilter;
		const FVector PlanetCenter = G.SphereCenter();

		auto AddActorSplines = [&](AActor* Actor, bool bMatchesBorder, bool bMatchesFill)
		{
			if (!IsValid(Actor) || (!bMatchesBorder && !bMatchesFill)) return;
			const ILCHoleProvider* HoleProvider = Cast<ILCHoleProvider>(Actor);
			bool bAddedHoles = false;
			Actor->ForEachComponent<USplineComponent>(false, [&](USplineComponent* Spline)
			{
				if (!IsValid(Spline) || Spline->GetNumberOfSplinePoints() < 2) return;
				if (!Settings->SplineComponentsTag.IsNone() && !Spline->ComponentHasTag(Settings->SplineComponentsTag)) return;

				const bool bClosedLoop = Spline->IsClosedLoop();
				const bool bFillInterior = bMatchesFill && bClosedLoop;
				if (!bMatchesBorder && !bFillInterior) return;

				FVector BoundsDirection;
				double BoundsAngle;
				if (Area.bHasCap && LCOGRSampler::GetCap(PlanetCenter, Spline->Bounds.Origin, Spline->Bounds.SphereRadius, BoundsDirection, BoundsAngle))
				{
					const double Between = FMath::Acos(FMath::Clamp(FVector::DotProduct(Area.CellDirection, BoundsDirection), -1.0, 1.0));
					if (Between > Area.CellAngle + BoundsAngle + Area.MarginAngle) return;
				}

				FOGRSurfaceSamplerState::FNearbySpline& Entry = S.NearbySplines.AddDefaulted_GetRef();
				Entry.Position = Spline->GetSplineCurves().Position;
				Entry.Transform = Spline->GetComponentTransform();
				Entry.bClosedLoop = bClosedLoop;
				Entry.bExcludeBorder = bMatchesBorder;
				Entry.bFillInterior = bFillInterior;
				if (bClosedLoop && HoleProvider && !bAddedHoles)
				{
					HoleProvider->GetHoleRingsWorld(Entry.Holes);
					bAddedHoles = true;
				}
			});
		};

		TSet<AActor*> FillActors;
		if (bHasFillFilter)
		{
			for (const FName& Tag : Settings->FilledSplinesTags)
			{
				if (!Tag.IsNone()) FillActors.Append(ULCBlueprintLibrary::FindActors(World, Tag));
			}
		}

		if (bBorderAll)
		{
			for (TActorIterator<AActor> ActorIt(World); ActorIt; ++ActorIt)
			{
				AddActorSplines(*ActorIt, true, FillActors.Contains(*ActorIt));
			}
			return;
		}

		TSet<AActor*> BorderActors;
		if (Area.Radius > 0.0)
		{
			for (const FName& Tag : Settings->SplinesTags)
			{
				if (!Tag.IsNone()) BorderActors.Append(ULCBlueprintLibrary::FindActors(World, Tag));
			}
		}
		for (AActor* Actor : BorderActors)
		{
			AddActorSplines(Actor, true, FillActors.Contains(Actor));
		}
		for (AActor* Actor : FillActors)
		{
			if (!BorderActors.Contains(Actor)) AddActorSplines(Actor, false, true);
		}
	}

	bool StepRemoveCandidatesNearSplines(const UPCGOGRSurfaceSamplerSettings* Settings, FOGRSurfaceSamplerState& S, double Deadline)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE_STR("OGRSurfaceSampler::RemoveCandidatesNearSplines");

		auto FinishExclude = [&S]()
		{
			S.NearbySplines.Empty();
			S.CandidatePositions2D.Empty();
			S.ExclusionIndex.Reset();
			return true;
		};

		if (S.ExcludePhase == FOGRSurfaceSamplerState::EExcludePhase::Init)
		{
			bool bInitialized = false;
			{
				FGCScopeGuard GCGuard;
				const UGlobalCoordinates* G = S.Coordinates.Get();
				FExclusionArea Area;
				if (G && !S.NearbySplines.IsEmpty() && !S.Candidates.IsEmpty() && Area.Init(*G, *Settings, S))
				{
					bInitialized = S.ExclusionIndex.Init(
						G->SphereCenter(),
						G->BodyRadiusCm,
						Area.CellDirection,
						S.Candidates.Num(),
						[G, &S](int32 Index)
						{
							return G->ToWorld(S.Candidates[Index].LonDeg, S.Candidates[Index].LatDeg, 0.0);
						},
						Area.Radius,
						S.CandidatePositions2D);
					S.ExcludeCurveStepCm = Area.Step;
				}
			}

			if (!bInitialized)
			{
				return FinishExclude();
			}

			S.NextExcludeSpline = 0;
			S.NextExcludeCandidate = 0;
			S.WriteCandidateIndex = 0;
			S.ExcludePhase = FOGRSurfaceSamplerState::EExcludePhase::IndexSplines;
		}

		if (S.ExcludePhase == FOGRSurfaceSamplerState::EExcludePhase::IndexSplines)
		{
			int32 Processed = 0;
			while (S.NextExcludeSpline < S.NearbySplines.Num())
			{
				const FOGRSurfaceSamplerState::FNearbySpline& Spline = S.NearbySplines[S.NextExcludeSpline++];
				S.ExclusionIndex.AddSpline(Spline.Position, Spline.Transform, Spline.Holes, Spline.bClosedLoop, Spline.bExcludeBorder, Spline.bFillInterior, S.ExcludeCurveStepCm);
				if ((++Processed & 15) == 0 && FPlatformTime::Seconds() > Deadline) return false;
			}

			S.NearbySplines.Empty();
			if (S.ExclusionIndex.IsEmpty())
			{
				return FinishExclude();
			}

			S.ExclusionIndex.FinalizeGrid();
			S.ExcludePhase = FOGRSurfaceSamplerState::EExcludePhase::FilterCandidates;
			if (FPlatformTime::Seconds() > Deadline) return false;
		}

		if (S.ExcludePhase == FOGRSurfaceSamplerState::EExcludePhase::FilterCandidates)
		{
			int32 Processed = 0;
			while (S.NextExcludeCandidate < S.Candidates.Num())
			{
				const int32 Idx = S.NextExcludeCandidate++;
				if (!S.ExclusionIndex.IsExcluded(S.CandidatePositions2D[Idx]))
				{
					if (S.WriteCandidateIndex != Idx) S.Candidates[S.WriteCandidateIndex] = S.Candidates[Idx];
					++S.WriteCandidateIndex;
				}
				if ((++Processed & 255) == 0 && FPlatformTime::Seconds() > Deadline) return false;
			}
#if UE_VERSION_OLDER_THAN(5, 4, 0)
			S.Candidates.SetNum(S.WriteCandidateIndex, false);
#else
			S.Candidates.SetNum(S.WriteCandidateIndex, EAllowShrinking::No);
#endif
		}

		return FinishExclude();
	}

	bool InitializeState(FPCGOGRSurfaceSamplerContext* Context, const UPCGOGRSurfaceSamplerSettings* Settings, FOGRSurfaceSamplerState& S)
	{
		using namespace LCOGRSampler;

		if (!Context->ExecutionSource.IsValid())
		{
			PCGE_LOG_C(Error, GraphAndLog, Context, LOCTEXT("NoExecutionSource", "Unable to get the PCG execution source."));
			return false;
		}
		const IPCGGraphExecutionState& ExecState = Context->ExecutionSource->GetExecutionState();

		UWorld* World = ExecState.GetWorld();
		if (!IsValid(World))
		{
			PCGE_LOG_C(Error, GraphAndLog, Context, LOCTEXT("NoWorld", "Unable to get the world."));
			return false;
		}

		UGlobalCoordinates* G = IsValid(Settings->GeometryActor)
			? ALevelCoordinates::GetGlobalCoordinatesFor(Settings->GeometryActor, false)
			: ALevelCoordinates::GetGlobalCoordinates(World, false);
		if (!IsValid(G))
		{
			PCGE_LOG_C(Error, GraphAndLog, Context, LOCTEXT("NoGlobalCoordinates", "Unable to find the LevelCoordinates of this level."));
			return false;
		}
		if (!G->IsSphere())
		{
			PCGE_LOG_C(Error, GraphAndLog, Context, LOCTEXT("NotSphere", "OGR Surface Sampler requires the Sphere body model in LevelCoordinates."));
			return false;
		}

		if (ExecState.IsLocalSource() && ExecState.Use2DGrid())
		{
			PCGE_LOG_C(Error, GraphAndLog, Context, LOCTEXT("Grid2D", "OGR Surface Sampler needs 3D cells: disable '2D Grid' in the graph settings."));
			return false;
		}

		const UPCGSpatialData* SelfData = Cast<UPCGSpatialData>(ExecState.GetSelfData());
		if (!SelfData)
		{
			PCGE_LOG_C(Error, GraphAndLog, Context, LOCTEXT("NoSelfData", "Unable to get the bounds of the generated cell."));
			return false;
		}
		S.CellBox = SelfData->GetBounds();
		if (!S.CellBox.IsValid)
		{
			PCGE_LOG_C(Error, GraphAndLog, Context, LOCTEXT("InvalidBounds", "The generated cell has invalid bounds."));
			return false;
		}

		if (!(Settings->SpacingCm >= 1.0))
		{
			PCGE_LOG_C(Error, GraphAndLog, Context, LOCTEXT("BadSpacing", "SpacingCm must be at least 1."));
			return false;
		}

		S.bInsideGeometry = IsValid(Settings->GeometryActor);
		S.GeometryActor = Settings->GeometryActor;
		S.World = World;
		S.Coordinates = G;
		S.Jitter = FMath::Clamp(Settings->Jitter, 0.0, 1.0);
		S.SeedSalt = Mix64(uint64(uint32(Settings->GlobalSeed)) + 0x5851F42D4C957F2Dull);
		S.TimeSliceSeconds = FMath::Max(Settings->TimeSliceMs, 0.5) * 0.001;
		S.MinAltitudeCm = Settings->MinAltitudeCm;
		S.MaxAltitudeCm = FMath::Max(Settings->MaxAltitudeCm, S.MinAltitudeCm + 1.0);
		const double ClampedMaxSlope = FMath::Clamp(Settings->MaxSlopeDeg, 0.0, 90.0);
		S.bFilterSlope = ClampedMaxSlope < 90.0 - 1e-4;
		S.MinSlopeCos = S.bFilterSlope ? FMath::Cos(FMath::DegreesToRadians(ClampedMaxSlope)) : -1.0;
		S.SlopeEmbedRadiusCm = FMath::Max(Settings->SlopeEmbedRadiusCm, 0.0);

		UPCGPointData* OutData = NewObject<UPCGPointData>();
		S.OutData = OutData;
		FPCGTaggedData& Output = Context->OutputData.TaggedData.Emplace_GetRef();
		Output.Data = OutData;

		const double R = G->BodyRadiusCm;
		const FVector PlanetCenter = G->SphereCenter();
		const FVector& Min = S.CellBox.Min;
		const FVector& Max = S.CellBox.Max;
		const double MinDistance = FMath::Sqrt(S.CellBox.ComputeSquaredDistanceToPoint(PlanetCenter));
		const FVector FarCorner(
			FMath::Abs(PlanetCenter.X - Min.X) > FMath::Abs(PlanetCenter.X - Max.X) ? Min.X : Max.X,
			FMath::Abs(PlanetCenter.Y - Min.Y) > FMath::Abs(PlanetCenter.Y - Max.Y) ? Min.Y : Max.Y,
			FMath::Abs(PlanetCenter.Z - Min.Z) > FMath::Abs(PlanetCenter.Z - Max.Z) ? Min.Z : Max.Z
		);
		const double MaxDistance = FVector::Dist(PlanetCenter, FarCorner);
		if (R + S.MaxAltitudeCm < MinDistance || R + S.MinAltitudeCm > MaxDistance)
		{
			S.Stage = EStage::Done;
			return true;
		}

		if (!G->GetSphereFootprint(S.CellBox, S.LatMin, S.LatMax, S.LonMin, S.LonMax))
		{
			PCGE_LOG_C(Error, GraphAndLog, Context, LOCTEXT("CellTooBig", "The generated cell contains the planet center. Use a partitioned graph with '2D Grid' disabled and a smaller grid size."));
			return false;
		}

		S.Lattice.Init(R, Settings->SpacingCm);
		S.bAllLongitudes = (S.LonMax - S.LonMin) >= 360.0 - 1e-9;
		S.Row = FMath::Max(-S.Lattice.MaxRow, FMath::FloorToInt64(S.LatMin / S.Lattice.DLatDeg) - 1);
		S.RowHi = FMath::Min(S.Lattice.MaxRow, FMath::CeilToInt64(S.LatMax / S.Lattice.DLatDeg) + 1);

		const double LatExtentRad = FMath::DegreesToRadians(S.LatMax - S.LatMin);
		const double LonExtentRad = FMath::DegreesToRadians(FMath::Min(S.LonMax - S.LonMin, 360.0));
		const double ClosestToEquator = (S.LatMin <= 0.0 && S.LatMax >= 0.0) ? 0.0 : FMath::Min(FMath::Abs(S.LatMin), FMath::Abs(S.LatMax));
		const double Estimate =
			(LatExtentRad * R / Settings->SpacingCm) *
			(LonExtentRad * FMath::Cos(FMath::DegreesToRadians(ClosestToEquator)) * R / Settings->SpacingCm);
		if (Estimate > double(Settings->MaxCandidatesPerCell))
		{
			PCGE_LOG_C(Error, GraphAndLog, Context,
				FText::Format(
					LOCTEXT("TooManyCandidates", "About {0} lattice points for one cell. Increase SpacingCm or use smaller cells (limit: MaxCandidatesPerCell)."),
					FText::AsNumber(int64(Estimate))
				)
			);
			return false;
		}

		return true;
	}

	bool PrepareTrace(FPCGOGRSurfaceSamplerContext* Context, const UPCGOGRSurfaceSamplerSettings* Settings, FOGRSurfaceSamplerState& S)
	{
		UWorld* World = S.World.Get();
		const UGlobalCoordinates* G = S.Coordinates.Get();
		if (!World || !G) return false;

		S.SurfaceFilter = FLCSurfaceFilter::FromSelection(World, Settings->SurfaceSelection);
		if (!S.SurfaceFilter.IsValid())
		{
			PCGE_LOG_C(Error, GraphAndLog, Context, LOCTEXT("NoSurface", "Unable to get the surface actors. Please check the Surface Selection."));
			return false;
		}

		CollectNearbySplines(World, *G, Settings, S);
		return true;
	}

	bool LoadAreaIndex(FPCGOGRSurfaceSamplerContext* Context, FOGRSurfaceSamplerState& S)
	{
		if (!S.bInsideGeometry || S.AreaIndex.IsValid()) return true;

		FString ActorName;
		{
			FGCScopeGuard GCGuard;
			const AOGRGeometry* GeometryActor = S.GeometryActor.Get();
			if (IsValid(GeometryActor)) S.AreaIndex = GeometryActor->GetArealIndex();
			if (S.AreaIndex.IsValid()) return true;
			ActorName = GetNameSafe(GeometryActor);
		}

		PCGE_LOG_C(Warning, GraphAndLog, Context,
			FText::Format(
				LOCTEXT("NoGeometryData", "Unable to get OGR Geometry. Please make sure the OGRGeometry actor {0} is initialized"),
				FText::FromString(ActorName)
			)
		);
		return false;
	}

	void ProcessCandidate(FOGRSurfaceSamplerState& S, const UGlobalCoordinates& G, int64 Row, int64 UnwrappedCol)
	{
		using namespace LCOGRSampler;

		const int64 N = S.RowCount;
		const int64 Col = ((UnwrappedCol % N) + N) % N;

		const uint64 H = HashCell(S.SeedSalt, Row, Col);
		const double JLat = Unit(H) - 0.5;
		const double JLon = Unit(Mix64(H)) - 0.5;

		const double LatDeg = FMath::Clamp((double(Row) + JLat * S.Jitter) * S.Lattice.DLatDeg, -90.0, 90.0);
		double LonDeg = -180.0 + (double(Col) + 0.5 + JLon * S.Jitter) * S.RowDLonDeg;
		if (LonDeg >= 180.0) LonDeg -= 360.0;

		const FVector A = G.ToWorld(LonDeg, LatDeg, S.MinAltitudeCm);
		const FVector B = G.ToWorld(LonDeg, LatDeg, S.MaxAltitudeCm);
		if (!FMath::LineBoxIntersection(S.CellBox, A, B, B - A)) return;

		if (S.AreaIndex.IsValid() && !S.AreaIndex->ContainsLonLat(LonDeg, LatDeg)) return;

		S.Candidates.Add({ LonDeg, LatDeg, int32(H & 0x7FFFFFFFull) });
	}

	bool EnumerateCandidates(FOGRSurfaceSamplerState& S, double Deadline)
	{
		FGCScopeGuard GCGuard;
		const UGlobalCoordinates* G = S.Coordinates.Get();
		if (!G)
		{
			S.Candidates.Reset();
			return true;
		}

		int32 Counter = 0;
		while (S.Row <= S.RowHi)
		{
			if (!S.bRowReady)
			{
				S.RowCount = S.Lattice.NumInRow(S.Row);
				S.RowDLonDeg = 360.0 / double(S.RowCount);
				if (S.bAllLongitudes)
				{
					S.Col = 0;
					S.ColHi = S.RowCount - 1;
				}
				else
				{
					S.Col = FMath::FloorToInt64((S.LonMin + 180.0) / S.RowDLonDeg) - 1;
					S.ColHi = FMath::CeilToInt64((S.LonMax + 180.0) / S.RowDLonDeg) + 1;
					if (S.ColHi - S.Col + 1 >= S.RowCount)
					{
						S.Col = 0;
						S.ColHi = S.RowCount - 1;
					}
				}
				S.bRowReady = true;
			}

			while (S.Col <= S.ColHi)
			{
				ProcessCandidate(S, *G, S.Row, S.Col++);
				if ((++Counter & 127) == 0 && FPlatformTime::Seconds() > Deadline) return false;
			}

			++S.Row;
			S.bRowReady = false;
		}
		return true;
	}

	bool TraceCandidates(FOGRSurfaceSamplerState& S, double Deadline)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE_STR("OGRSurfaceSampler::TraceCandidates");

		UWorld* World = S.World.Get();
		const UGlobalCoordinates* G = S.Coordinates.Get();
		if (!World || !G || !S.OutData)
		{
			S.NextCandidate = S.Candidates.Num();
			return true;
		}

		TArray<FPCGPoint>& Points = S.OutData->GetMutablePoints();

		const bool bNeedsHitNormal = S.bFilterSlope || S.SlopeEmbedRadiusCm > 0.0;
		while (S.NextCandidate < S.Candidates.Num())
		{
			const FOGRSurfaceSamplerState::FCandidate& Candidate = S.Candidates[S.NextCandidate++];

			const FVector Start = G->ToWorld(Candidate.LonDeg, Candidate.LatDeg, 0.0);
			FVector Hit;
			FHitResult HitResult;
			if (LandscapeUtils::GetSurfaceLocation(World, S.SurfaceFilter, G, Start, Hit, false, bNeedsHitNormal ? &HitResult : nullptr) && IsInsideHalfOpen(S.CellBox, Hit))
			{
				FVector Placement = Hit;
				if (bNeedsHitNormal)
				{
					const FVector LocalUp = UGlobalCoordinates::Up(G, Hit);
					const double CosSlope = FVector::DotProduct(HitResult.ImpactNormal, LocalUp);
					if (S.bFilterSlope && CosSlope < S.MinSlopeCos)
					{
						if (FPlatformTime::Seconds() > Deadline) return S.NextCandidate >= S.Candidates.Num();
						continue;
					}
					if (S.SlopeEmbedRadiusCm > 0.0)
					{
						const double SafeCos = FMath::Clamp(CosSlope, 0.15, 1.0);
						const double TanSlope = FMath::Sqrt(FMath::Max(0.0, 1.0 - SafeCos * SafeCos)) / SafeCos;
						const double EmbedCm = FMath::Min(S.SlopeEmbedRadiusCm * TanSlope, S.SlopeEmbedRadiusCm * 2.0);
						Placement -= LocalUp * EmbedCm;
					}
				}

				FPCGPoint& Point = Points.Emplace_GetRef(FTransform(G->Alignment(Hit), Placement), 1.0f, Candidate.Seed);
				Point.BoundsMin = FVector(-50.0);
				Point.BoundsMax = FVector(50.0);
				Point.Steepness = 1.0f;
			}

			if (FPlatformTime::Seconds() > Deadline) return S.NextCandidate >= S.Candidates.Num();
		}
		return true;
	}
}

#endif // !UE_VERSION_OLDER_THAN(5, 7, 0)

bool FPCGOGRSurfaceSamplerElement::CanExecuteOnlyOnMainThread(FPCGContext* Context) const
{
#if UE_VERSION_OLDER_THAN(5, 7, 0)
	return true;
#else
	const FOGRSurfaceSamplerState* State = Context ? static_cast<const FPCGOGRSurfaceSamplerContext*>(Context)->State.Get() : nullptr;
	return !State || State->Stage == EStage::Prepare;
#endif
}

bool FPCGOGRSurfaceSamplerElement::ExecuteInternal(FPCGContext* InContext) const
{
#if UE_VERSION_OLDER_THAN(5, 7, 0)
	PCGE_LOG_C(Error, GraphAndLog, InContext, LOCTEXT("UnsupportedVersion", "The OGR Surface Sampler node requires Unreal Engine 5.7 or newer."));
	return true;
#else
	TRACE_CPUPROFILER_EVENT_SCOPE(FPCGOGRSurfaceSamplerElement::ExecuteInternal);

	FPCGOGRSurfaceSamplerContext* Context = static_cast<FPCGOGRSurfaceSamplerContext*>(InContext);
	const UPCGOGRSurfaceSamplerSettings* Settings = Context->GetInputSettings<UPCGOGRSurfaceSamplerSettings>();
	check(Settings);

	if (!Context->State.IsValid())
	{
		Context->State = MakeShared<FOGRSurfaceSamplerState>();
		if (!InitializeState(Context, Settings, *Context->State)) return true;
		return Context->State->Stage == EStage::Done;
	}

	FOGRSurfaceSamplerState& S = *Context->State;
	const double Deadline = FPlatformTime::Seconds() + S.TimeSliceSeconds;

	if (S.Stage == EStage::Enumerate)
	{
		if (!LoadAreaIndex(Context, S)) return true;
		if (!EnumerateCandidates(S, Deadline)) return false;
		S.Stage = S.Candidates.IsEmpty() ? EStage::Done : EStage::Prepare;
		return S.Stage == EStage::Done;
	}

	if (S.Stage == EStage::Prepare)
	{
		if (!PrepareTrace(Context, Settings, S)) return true;
		S.Stage = S.NearbySplines.IsEmpty() ? EStage::Trace : EStage::Exclude;
		return false;
	}

	if (S.Stage == EStage::Exclude)
	{
		if (!StepRemoveCandidatesNearSplines(Settings, S, Deadline)) return false;
		if (S.Candidates.IsEmpty())
		{
			S.Stage = EStage::Done;
			return true;
		}
		S.Stage = EStage::Trace;
		if (FPlatformTime::Seconds() > Deadline) return false;
	}

	if (S.Stage == EStage::Trace)
	{
		FGCScopeGuard GCGuard;
		if (!TraceCandidates(S, Deadline)) return false;
		S.Stage = EStage::Done;

		const int32 NumPoints = S.OutData ? S.OutData->GetPoints().Num() : 0;
		PCGE_LOG_C(Verbose, LogOnly, Context, FText::Format(
			LOCTEXT("GenerateReport", "Generated {0} points out of {1} candidate lattice points"),
			NumPoints, S.Candidates.Num()
		));
		UE_LOG(LogSplineImporter, Verbose, TEXT("OGR Surface Sampler: %d points out of %d candidates"), NumPoints, S.Candidates.Num());
	}

	return true;
#endif
}

#undef LOCTEXT_NAMESPACE
