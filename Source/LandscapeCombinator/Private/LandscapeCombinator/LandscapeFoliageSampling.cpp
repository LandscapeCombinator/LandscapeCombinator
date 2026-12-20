// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#include "LandscapeCombinator/LandscapeFoliageSampling.h"

#include "Misc/ScopeExit.h"
#include "Misc/ScopeLock.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "SplineImporter/OGRArealIndex.h"

namespace
{
	constexpr float MinEffectiveSpacingCm = 5.f;
	constexpr int32 MaxReserveHintPerLayer = 4096;
}

int32 FLCFoliageLayerWorkerSpec::PickWeightedSlot(FRandomStream& Rng) const
{
	if (MeshSlotIndices.Num() <= 1 || TotalWeight <= 0.f)
	{
		return MeshSlotIndices.IsEmpty() ? INDEX_NONE : MeshSlotIndices[0];
	}
	const float Pick = Rng.GetFraction() * TotalWeight;
	for (int32 Index = 0; Index < CumulativeWeights.Num(); ++Index)
	{
		if (Pick <= CumulativeWeights[Index])
		{
			return MeshSlotIndices[Index];
		}
	}
	return MeshSlotIndices.Last();
}

bool LCFoliageSampling::BuildLayerWorkerSpec(const FLCFoliageLayer& Layer, int32 LayerIdx, const TArray<int32>& LayerSlots, float InvSqrtDensity, int32 MaxSamplesPerLayerPerCell, FLCFoliageLayerWorkerSpec& OutSpec)
{
	if (LayerSlots.IsEmpty()) return false;

	OutSpec.LayerIndex = LayerIdx;
	OutSpec.EffectiveSpacingCm = FMath::Max(MinEffectiveSpacingCm, Layer.CellSize * InvSqrtDensity);
	OutSpec.ScaleMin = FMath::Min(Layer.ScaleMin, Layer.ScaleMax);
	OutSpec.ScaleMax = FMath::Max(Layer.ScaleMin, Layer.ScaleMax);
	OutSpec.NoiseClusterFrequency = Layer.NoiseClusterFrequency;
	OutSpec.NoiseClusterThreshold = Layer.NoiseClusterThreshold;
	OutSpec.SpeciesClusterStrength = Layer.SpeciesClusterStrength;
	OutSpec.SeedOffset = Layer.SeedOffset;
	OutSpec.MaxSamplesPerCell = FMath::Max(64, MaxSamplesPerLayerPerCell);

	int32 ValidEntryIdx = 0;
	float RunningWeight = 0.f;
	for (const FLCFoliageMeshEntry& Entry : Layer.Meshes)
	{
		if (!Entry.Mesh || Entry.Weight <= 0.f) continue;
		if (!LayerSlots.IsValidIndex(ValidEntryIdx)) break;
		OutSpec.MeshSlotIndices.Add(LayerSlots[ValidEntryIdx]);
		RunningWeight += Entry.Weight;
		OutSpec.CumulativeWeights.Add(RunningWeight);
		++ValidEntryIdx;
	}
	OutSpec.TotalWeight = RunningWeight;
	return !OutSpec.MeshSlotIndices.IsEmpty();
}

void LCFoliageSampling::BuildCandidatesOnWorker(const TSharedPtr<FLCFoliageAsyncMailbox, ESPMode::ThreadSafe>& Mailbox, uint64 JobEpoch, const FLCFoliageCellKey& CellKey, const FLCFoliageCellFrame& Frame, const TBitArray<>& RequestedLayers, bool bHasIncludeFilters, const TArray<TSharedPtr<const FOGRArealIndex>>& IncludeIndices, const TArray<TSharedPtr<const FOGRArealIndex>>& ExcludeIndices, const TSharedPtr<FLCFoliageCandidateFilter, ESPMode::ThreadSafe>& CandidateFilter, const TArray<FLCFoliageLayerWorkerSpec>& WorkerSpecs)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(LandscapeFoliageStreamer_WorkerBuildCandidates);

	ON_SCOPE_EXIT
	{
		Mailbox->InFlightCount.DecrementExchange();
	};

	if (Mailbox->Epoch.Load() != JobEpoch) return;

	FLCFoliageCompletedBatch Batch;
	Batch.Epoch = JobEpoch;
	Batch.Key = CellKey;
	Batch.Center = Frame.Center;
	Batch.CenterLonLat = Frame.CenterLonLat;
	Batch.bHasLonLat = Frame.bHasLonLat;
	Batch.BuiltLayerFlags = RequestedLayers;

	const double WidthEast = 2.0 * Frame.HalfExtentEast;
	const double WidthNorth = 2.0 * Frame.HalfExtentNorth;

	for (const FLCFoliageLayerWorkerSpec& Spec : WorkerSpecs)
	{
		if (Mailbox->Epoch.Load() != JobEpoch) return;

		const double LayerOffsetX = 17.3 * (Spec.LayerIndex + 1) + 0.13 * Spec.SeedOffset;
		const double LayerOffsetY = 31.7 * (Spec.LayerIndex + 1) + 0.29 * Spec.SeedOffset;
		const double LayerOffsetZ = 53.1 * (Spec.LayerIndex + 1);
		const FVector ClusterOffset(LayerOffsetX, LayerOffsetY, LayerOffsetZ);

		float PatchStrength = 1.f;
		double ClusterWavelengthCm = 0.0;
		if (Spec.NoiseClusterFrequency > KINDA_SMALL_NUMBER)
		{
			ClusterWavelengthCm = 100.0 / static_cast<double>(Spec.NoiseClusterFrequency);
			const double CellSpanCm = FMath::Max(WidthEast, WidthNorth);
			if (ClusterWavelengthCm >= 4.0 * CellSpanCm)
			{
				const float CellNoise = LCFoliageGrid::SampleSurfaceNoise(Frame, Frame.Center, ClusterWavelengthCm, ClusterOffset);
				const double HalfDiagCm = FMath::Sqrt(Frame.HalfExtentEast * Frame.HalfExtentEast + Frame.HalfExtentNorth * Frame.HalfExtentNorth);
				const float MaxNoiseSwing = static_cast<float>(2.5 * HalfDiagCm / ClusterWavelengthCm);
				if (CellNoise + MaxNoiseSwing < Spec.NoiseClusterThreshold)
				{
					continue;
				}
				const float Denom = FMath::Max(1.f - Spec.NoiseClusterThreshold, 0.05f);
				PatchStrength = 0.35f + 0.65f * FMath::Clamp((CellNoise - Spec.NoiseClusterThreshold) / Denom, 0.f, 1.f);
			}
		}

		const double RawExpected = (WidthEast / static_cast<double>(Spec.EffectiveSpacingCm))
			* (WidthNorth / static_cast<double>(Spec.EffectiveSpacingCm))
			* static_cast<double>(PatchStrength);
		const double ExpectedCount = FMath::Clamp(RawExpected, 0.0, static_cast<double>(Spec.MaxSamplesPerCell));
		if (ExpectedCount <= KINDA_SMALL_NUMBER) continue;

		const int32 GridSide = FMath::Max(1, FMath::CeilToInt(FMath::Sqrt(ExpectedCount)));
		const double InvGrid = 1.0 / static_cast<double>(GridSide);
		const float AcceptProbability = FMath::Clamp(static_cast<float>(ExpectedCount / static_cast<double>(GridSide * GridSide)), 0.f, 1.f);
		Batch.Candidates.Reserve(Batch.Candidates.Num() + FMath::Min(FMath::CeilToInt(ExpectedCount), MaxReserveHintPerLayer));

		int32 PrimarySlotIdx = Spec.MeshSlotIndices[0];
		if (Spec.SpeciesClusterStrength > KINDA_SMALL_NUMBER && Spec.MeshSlotIndices.Num() > 1)
		{
			const double SpeciesWavelengthCm = ClusterWavelengthCm > 0.0 ? (ClusterWavelengthCm * 0.65) : 1800.0;
			const float SpeciesNoise = 0.5f + 0.5f * LCFoliageGrid::SampleSurfaceNoise(Frame, Frame.Center, SpeciesWavelengthCm, ClusterOffset + FVector(91.1, 63.4, 14.8));
			const int32 PrimaryIdx = FMath::Clamp(FMath::FloorToInt(SpeciesNoise * Spec.MeshSlotIndices.Num()), 0, Spec.MeshSlotIndices.Num() - 1);
			PrimarySlotIdx = Spec.MeshSlotIndices[PrimaryIdx];
		}

		FRandomStream Rng(LCFoliageGrid::MakeLayerCellSeed(CellKey, Spec.LayerIndex, Spec.SeedOffset));

		for (int32 Row = 0; Row < GridSide; ++Row)
		{
			if (Mailbox->Epoch.Load() != JobEpoch) return;

			for (int32 Col = 0; Col < GridSide; ++Col)
			{
				if (Rng.GetFraction() > AcceptProbability)
				{
					continue;
				}

				const double U = (static_cast<double>(Col) + Rng.GetFraction()) * InvGrid;
				const double V = (static_cast<double>(Row) + Rng.GetFraction()) * InvGrid;
				const double SignedEast = U * 2.0 - 1.0;
				const double SignedNorth = V * 2.0 - 1.0;
				const FVector SampleBase = Frame.Center
					+ Frame.East * (SignedEast * Frame.HalfExtentEast)
					+ Frame.North * (SignedNorth * Frame.HalfExtentNorth);

				if (ClusterWavelengthCm > 0.0)
				{
					const float LocalNoise = LCFoliageGrid::SampleSurfaceNoise(Frame, SampleBase, ClusterWavelengthCm, ClusterOffset);
					if (LocalNoise < Spec.NoiseClusterThreshold)
					{
						continue;
					}
				}

				if (!LCFoliageGrid::PassesOGRFilters(Frame, SignedEast, SignedNorth, bHasIncludeFilters, IncludeIndices, ExcludeIndices))
				{
					continue;
				}

				if (CandidateFilter.IsValid() && (*CandidateFilter) && !(*CandidateFilter)(SampleBase, Frame.Up))
				{
					continue;
				}

				const float YawRad = Rng.FRandRange(0.f, UE_TWO_PI);
				const float FadeRoll = Rng.GetFraction();
				const float ScaleXY = Rng.FRandRange(Spec.ScaleMin, Spec.ScaleMax);
				const float ScaleZ = FMath::Clamp(ScaleXY * Rng.FRandRange(0.90f, 1.10f), Spec.ScaleMin, Spec.ScaleMax);
				const int32 ChosenSlot = (Spec.SpeciesClusterStrength > KINDA_SMALL_NUMBER && Rng.GetFraction() < Spec.SpeciesClusterStrength)
					? PrimarySlotIdx
					: Spec.PickWeightedSlot(Rng);
				if (ChosenSlot == INDEX_NONE) continue;

				FLCFoliageCandidate& Point = Batch.Candidates.AddDefaulted_GetRef();
				Point.SampleBase = SampleBase;
				Point.FrameUp = Frame.Up;
				Point.YawRad = YawRad;
				Point.FadeRoll = FadeRoll;
				Point.Scale = FVector(ScaleXY, ScaleXY, ScaleZ);
				Point.LayerIndex = Spec.LayerIndex;
				Point.MeshSlotIndex = ChosenSlot;
			}
		}
	}

	if (Mailbox->Epoch.Load() != JobEpoch) return;

	FScopeLock Lock(&Mailbox->Mutex);
	if (Mailbox->Epoch.Load() == JobEpoch)
	{
		Mailbox->Completed.Add(MoveTemp(Batch));
	}
}

bool LCFoliageSampling::PassesAltitudeRule(const FLCFoliageLayer& Layer, float AltitudeM, float FadeRoll)
{
	if (!Layer.bClampAltitude) return true;
	if (AltitudeM < Layer.MinAltitudeM || AltitudeM > Layer.MaxAltitudeM)
	{
		return false;
	}
	if (AltitudeM > Layer.MaxAltitudeFadeStartM && Layer.MaxAltitudeM > Layer.MaxAltitudeFadeStartM)
	{
		const float FadeAlpha = (AltitudeM - Layer.MaxAltitudeFadeStartM) / (Layer.MaxAltitudeM - Layer.MaxAltitudeFadeStartM);
		if (FadeRoll < FadeAlpha)
		{
			return false;
		}
	}
	return true;
}

FQuat LCFoliageSampling::MakeAlignedYawQuat(const FVector& UpAxis, float YawRadians)
{
	const FQuat Align = FQuat::FindBetweenNormals(FVector::UpVector, UpAxis);
	const FQuat Spin(UpAxis, YawRadians);
	return Spin * Align;
}
