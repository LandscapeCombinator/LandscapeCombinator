// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Containers/BitArray.h"
#include "LandscapeCombinator/LandscapeFoliageGrid.h"
#include "LandscapeCombinator/LandscapeFoliageStreamer.h"
#include "Templates/Atomic.h"

class FOGRArealIndex;

struct FLCFoliageLayerWorkerSpec
{
	int32 LayerIndex = INDEX_NONE;
	TArray<int32> MeshSlotIndices;
	TArray<float> CumulativeWeights;
	float TotalWeight = 0.f;
	float EffectiveSpacingCm = 200.f;
	float ScaleMin = 0.85f;
	float ScaleMax = 1.35f;
	float NoiseClusterFrequency = 0.f;
	float NoiseClusterThreshold = 0.f;
	float SpeciesClusterStrength = 0.f;
	int32 SeedOffset = 0;
	int32 MaxSamplesPerCell = 8192;

	int32 PickWeightedSlot(FRandomStream& Rng) const;
};

struct FLCFoliageCandidate
{
	FVector SampleBase = FVector::ZeroVector;
	FVector FrameUp = FVector::UpVector;
	float YawRad = 0.f;
	float FadeRoll = 0.f;
	FVector Scale = FVector::OneVector;
	int32 LayerIndex = INDEX_NONE;
	int32 MeshSlotIndex = INDEX_NONE;
};

struct FLCFoliageCompletedBatch
{
	uint64 Epoch = 0;
	FLCFoliageCellKey Key;
	FVector Center = FVector::ZeroVector;
	FVector2D CenterLonLat = FVector2D::ZeroVector;
	bool bHasLonLat = false;
	TBitArray<> BuiltLayerFlags;
	TArray<FLCFoliageCandidate> Candidates;
};

struct FLCFoliageAsyncMailbox
{
	TAtomic<uint64> Epoch{ 1 };
	TAtomic<int32> InFlightCount{ 0 };
	FCriticalSection Mutex;
	TArray<FLCFoliageCompletedBatch> Completed;
};

namespace LCFoliageSampling
{
	bool BuildLayerWorkerSpec(const FLCFoliageLayer& Layer, int32 LayerIdx, const TArray<int32>& LayerSlots, float InvSqrtDensity, int32 MaxSamplesPerLayerPerCell, FLCFoliageLayerWorkerSpec& OutSpec);
	void BuildCandidatesOnWorker(const TSharedPtr<FLCFoliageAsyncMailbox, ESPMode::ThreadSafe>& Mailbox, uint64 JobEpoch, const FLCFoliageCellKey& CellKey, const FLCFoliageCellFrame& Frame, const TBitArray<>& RequestedLayers, bool bHasIncludeFilters, const TArray<TSharedPtr<const FOGRArealIndex>>& IncludeIndices, const TArray<TSharedPtr<const FOGRArealIndex>>& ExcludeIndices, const TSharedPtr<FLCFoliageCandidateFilter, ESPMode::ThreadSafe>& CandidateFilter, const TArray<FLCFoliageLayerWorkerSpec>& WorkerSpecs);
	bool PassesAltitudeRule(const FLCFoliageLayer& Layer, float AltitudeM, float FadeRoll);
	FQuat MakeAlignedYawQuat(const FVector& UpAxis, float YawRadians);
}
