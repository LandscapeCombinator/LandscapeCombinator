// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#include "BuildingsFromSplines/BuildingInterior.h"
#include "BuildingsFromSplines/Building.h"
#include "BuildingsFromSplines/LogBuildingsFromSplines.h"

#include "Components/StaticMeshComponent.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "GameFramework/PlayerController.h"
#include "Math/RandomStream.h"
#include "Misc/PackageName.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "TimerManager.h"
#include "UObject/ObjectKey.h"

using namespace UE::Geometry;

namespace
{
	constexpr double MinRoomSpanCm = 120.0;
	constexpr double MinObjectHalfExtentCm = 4.0;
	constexpr double MinObjectHeightCm = 4.0;
	constexpr double DefaultActorHalfExtentCm = 6.0;
	constexpr double DefaultActorHeightCm = 12.0;
	constexpr double ClearanceWidthFactor = 0.85;
	constexpr double WallInsetCm = 4.0;
	constexpr double WallMountInsetCm = 2.0;
	constexpr double WallTallProbeCm = 12.0;
	constexpr double WallClearanceZCm = 5.0;
	constexpr double WallCeilingMarginCm = 8.0;
	constexpr double RugLiftCm = 0.3;
	constexpr double WallEdgeExtraMarginCm = 16.0;
	constexpr double WallCornerMarginCm = 10.0;
	constexpr double WallStepPaddingCm = 25.0;
	constexpr double MinWallStepCm = 65.0;
	constexpr double WallInwardProbeCm = 10.0;
	constexpr double FloorMarginCm = 50.0;
	constexpr double FloorStepPaddingCm = 70.0;
	constexpr double MinFloorStepCm = 140.0;
	constexpr double FloorJitterCm = 20.0;
	constexpr int32 MaxFloorCandidates = 192;
	constexpr double CeilingMarginCm = 100.0;
	constexpr double CeilingStepPaddingCm = 150.0;
	constexpr double MinCeilingStepCm = 240.0;
	constexpr int32 MaxCeilingCandidates = 128;
	constexpr double AroundSlotPaddingCm = 18.0;
	constexpr double AroundEdgeMarginCm = 6.0;
	constexpr double OnObjectEdgeInsetCm = 3.0;
	constexpr double OnObjectOverlapPaddingCm = 2.0;
	constexpr double OnObjectYawJitterDeg = 10.0;
	constexpr int32 MaxOnObjectAttempts = 20;
	constexpr double OppositeWallMinDot = 0.6;

	TMap<FSoftObjectPath, TWeakObjectPtr<UObject>> ResolvedAssetCache;
#if !WITH_EDITOR
	TSet<FSoftObjectPath> MissingAssetCache;
	TMap<FObjectKey, FBox> ActorClassBoundsCache;
#endif

	FSoftObjectPath NormalizeAssetPath(const FSoftObjectPath& Path)
	{
		if (!Path.IsValid() || !Path.GetAssetFName().IsNone()) return Path;
		const FString Package = Path.GetLongPackageName();
		const FString AssetName = FPackageName::GetShortName(Package);
		if (AssetName.IsEmpty()) return Path;
		return FSoftObjectPath(FTopLevelAssetPath(FName(*Package), FName(*AssetName)));
	}

	UObject* ResolveSoftAsset(const FSoftObjectPath& RawPath, TFunctionRef<UObject*()> GetLoaded)
	{
		if (!RawPath.IsValid()) return nullptr;
#if !WITH_EDITOR
		if (MissingAssetCache.Contains(RawPath)) return nullptr;
#endif
		if (const TWeakObjectPtr<UObject>* CachedRaw = ResolvedAssetCache.Find(RawPath))
		{
			if (UObject* Valid = CachedRaw->Get()) return Valid;
			ResolvedAssetCache.Remove(RawPath);
		}
		if (UObject* Loaded = GetLoaded())
		{
			ResolvedAssetCache.Add(RawPath, Loaded);
			return Loaded;
		}

		const FSoftObjectPath Path = NormalizeAssetPath(RawPath);
		if (!Path.IsValid()) return nullptr;
		if (Path != RawPath)
		{
			if (const TWeakObjectPtr<UObject>* Cached = ResolvedAssetCache.Find(Path))
			{
				if (UObject* Valid = Cached->Get())
				{
					ResolvedAssetCache.Add(RawPath, Valid);
					return Valid;
				}
				ResolvedAssetCache.Remove(Path);
			}
#if !WITH_EDITOR
			if (MissingAssetCache.Contains(Path))
			{
				MissingAssetCache.Add(RawPath);
				return nullptr;
			}
#endif
		}

		const FString Package = Path.GetLongPackageName();
		UObject* Loaded = (Package.StartsWith(TEXT("/Script/")) || FPackageName::DoesPackageExist(Package)) ? Path.TryLoad() : nullptr;
		if (Loaded)
		{
			ResolvedAssetCache.Add(Path, Loaded);
			if (Path != RawPath) ResolvedAssetCache.Add(RawPath, Loaded);
		}
#if !WITH_EDITOR
		else
		{
			MissingAssetCache.Add(Path);
			if (Path != RawPath) MissingAssetCache.Add(RawPath);
		}
#endif
		return Loaded;
	}

	UStaticMesh* ResolveInteriorMesh(const TSoftObjectPtr<UStaticMesh>& SoftMesh)
	{
		if (SoftMesh.IsNull()) return nullptr;
		return Cast<UStaticMesh>(ResolveSoftAsset(SoftMesh.ToSoftObjectPath(), [&SoftMesh]() -> UObject* { return SoftMesh.Get(); }));
	}

	UClass* ResolveInteriorActorClass(const TSoftClassPtr<AActor>& SoftClass)
	{
		if (SoftClass.IsNull()) return nullptr;
		return Cast<UClass>(ResolveSoftAsset(SoftClass.ToSoftObjectPath(), [&SoftClass]() -> UObject* { return SoftClass.Get(); }));
	}

	FBox ComputePlacedBox(UStaticMesh* Mesh, UClass* ActorClass, const FRotator& RotationOffset, const FVector& Scale)
	{
		FBox RawBox(ForceInit);
		if (Mesh)
		{
			RawBox = Mesh->GetBoundingBox();
		}
		else if (ActorClass)
		{
#if !WITH_EDITOR
			const FObjectKey ClassKey(ActorClass);
			if (const FBox* CachedBox = ActorClassBoundsCache.Find(ClassKey))
			{
				RawBox = *CachedBox;
			}
			else
#endif
			{
				FBox CollidingBox(ForceInit);
				FBox VisibleBox(ForceInit);
				AActor::ForEachComponentOfActorClassDefault<UStaticMeshComponent>(ActorClass, [&CollidingBox, &VisibleBox](const UStaticMeshComponent* Comp)
				{
					if (!Comp->GetVisibleFlag() || Comp->bHiddenInGame) return true;
					if (const UStaticMesh* CompMesh = Comp->GetStaticMesh())
					{
						const FBox CompBox = CompMesh->GetBoundingBox().TransformBy(Comp->GetRelativeTransform());
						VisibleBox += CompBox;
						if (Comp->GetCollisionEnabled() != ECollisionEnabled::NoCollision) CollidingBox += CompBox;
					}
					return true;
				});
				RawBox = CollidingBox.IsValid ? CollidingBox : VisibleBox;
#if !WITH_EDITOR
				ActorClassBoundsCache.Add(ClassKey, RawBox);
#endif
			}
		}
		if (!RawBox.IsValid)
		{
			RawBox = FBox(FVector(-DefaultActorHalfExtentCm, -DefaultActorHalfExtentCm, 0.0), FVector(DefaultActorHalfExtentCm, DefaultActorHalfExtentCm, DefaultActorHeightCm));
		}

		return RawBox.TransformBy(FTransform(RotationOffset, FVector::ZeroVector, Scale));
	}

	bool OverlapsAnyPolygon(const FPolygon2d& Rect, const TArray<FPolygon2d>& Polygons)
	{
		for (const FPolygon2d& Other : Polygons)
		{
			if (Rect.Overlaps(Other)) return true;
		}
		return false;
	}

	FResolvedInteriorVariant MakeResolvedVariant(UStaticMesh* Mesh, UClass* ActorClass, const FRotator& RotationOffset, const FVector& Scale, double Weight = 1.0)
	{
		const FBox PlacedBox = ComputePlacedBox(Mesh, ActorClass, RotationOffset, Scale);
		FResolvedInteriorVariant Var;
		Var.Mesh = Mesh;
		Var.ActorClass = ActorClass;
		Var.RotationOffset = RotationOffset;
		Var.Scale = Scale;
		Var.Weight = Weight;
		Var.HalfX = FMath::Max((PlacedBox.Max.X - PlacedBox.Min.X) * 0.5, MinObjectHalfExtentCm);
		Var.HalfY = FMath::Max((PlacedBox.Max.Y - PlacedBox.Min.Y) * 0.5, MinObjectHalfExtentCm);
		Var.ObjHeight = FMath::Max(PlacedBox.Max.Z - PlacedBox.Min.Z, MinObjectHeightCm);
		Var.BoxCenterXY = FVector2D((PlacedBox.Max.X + PlacedBox.Min.X) * 0.5, (PlacedBox.Max.Y + PlacedBox.Min.Y) * 0.5);
		Var.BottomOffsetZ = -PlacedBox.Min.Z;
		Var.CeilingOffsetZ = -PlacedBox.Max.Z;
		return Var;
	}

	int32 PlacementPass(const FInteriorObject& Rule)
	{
		switch (Rule.Placement)
		{
			case EInteriorPlacement::AgainstWall:
			{
				if (!Rule.bOccupyFloor) return Rule.TargetTag.IsNone() ? 4 : 3;
				return Rule.TargetTag.IsNone() ? 0 : 1;
			}
			case EInteriorPlacement::OnFloor:
				return Rule.bOccupyFloor ? 0 : 3;
			case EInteriorPlacement::OnCeiling:
				return 0;
			case EInteriorPlacement::RelativeToObject:
				switch (Rule.Anchor)
				{
					case EInteriorAnchor::Around:
					case EInteriorAnchor::Front:
					case EInteriorAnchor::Left:
					case EInteriorAnchor::Right:
					case EInteriorAnchor::EitherSide:
						return 1;
					case EInteriorAnchor::Top:
					case EInteriorAnchor::Under:
					case EInteriorAnchor::Pivot:
						return 2;
					case EInteriorAnchor::Above:
						return 3;
				}
		}
		return 0;
	}

	struct FPlacedInterior
	{
		FName Tag = NAME_None;
		FVector2D Center = FVector2D::ZeroVector;
		FVector Pivot = FVector::ZeroVector;
		double YawDeg = 0.0;
		double HalfX = 0.0;
		double HalfY = 0.0;
		double TopZ = 0.0;
		double MaxStackTopZ = 0.0;
		FPolygon2d Footprint;
		FPolygon2d PaddedFootprint;
		bool bHasSideClearance = false;
		TArray<FPolygon2d> TopOccupied;
	};

	struct FWallCandidate
	{
		FVector2D WallPoint = FVector2D::ZeroVector;
		FVector2D EdgeDir = FVector2D::ZeroVector;
		FVector2D Inward = FVector2D::ZeroVector;
		double YawDeg = 0.0;
		double InsetCm = 0.0;
		double Score = 0.0;
		bool bIsPartition = false;
	};

	struct FFloorPlacementContext
	{
		const TArray<FVector2D>& ExteriorVerts;
		const FPolygon2d& InteriorPoly;
		const FAxisAlignedBox2d& PolyBounds;
		const FInteriorFloorInput& Floor;
		const TArray<FInteriorPartitionWall>* PartitionWalls = nullptr;
		double PartitionHalfThickness = 0.0;
		double BaseYawDeg = 0.0;
		double FloorAreaSqM = 0.0;
		int32 CellPlacedStart = 0;
		FRandomStream& Random;
		TArray<FPolygon2d>& FloorOccupied;
		TArray<FPolygon2d>& WallOccupied;
		TArray<FPolygon2d>& RugOccupied;
		TArray<FPolygon2d>& CeilingOccupied;
		TArray<FPlacedInterior>& Placed;
		TArray<FInteriorPlacement>& OutPlacements;

		FVector EmitPlacement(const FResolvedInteriorVariant& Var, const FVector2D& Center2D, double YawDeg, double OriginZ, bool bBlocksPawn = true) const
		{
			const double Rad = FMath::DegreesToRadians(YawDeg);
			const double C = FMath::Cos(Rad);
			const double S = FMath::Sin(Rad);
			const FVector2D ShiftedCenter = Center2D - FVector2D(Var.BoxCenterXY.X * C - Var.BoxCenterXY.Y * S, Var.BoxCenterXY.X * S + Var.BoxCenterXY.Y * C);
			const FVector Pivot(ShiftedCenter.X, ShiftedCenter.Y, OriginZ);
			const FQuat LocalRot = FRotator(0.0, YawDeg, 0.0).Quaternion() * Var.RotationOffset.Quaternion();
			OutPlacements.Add({ FTransform(LocalRot, Pivot, Var.Scale), Var.Mesh, Var.ActorClass, Var.Scale, bBlocksPawn });
			return Pivot;
		}

		bool TryPlaceFloor(const FInteriorObject& Rule, const FResolvedInteriorVariant& Var, const FVector2D& Center2D, double YawDeg, double SurfaceZ, bool bCheckClearance, int32 CompanionParentIdx = INDEX_NONE) const
		{
			const FPolygon2d Footprint = BuildingInterior::MakeOrientedRect(Center2D, YawDeg, Var.HalfX, Var.HalfY);
			if (!InteriorPoly.Contains(Footprint)) return false;
			if (OverlapsAnyPolygon(Footprint, Floor.Keepouts) || OverlapsAnyPolygon(Footprint, FloorOccupied)) return false;

			const double SideClear = FMath::Max(0.0, Rule.SideClearance);
			const FPolygon2d PaddedFootprint = SideClear > 0.0
				? BuildingInterior::MakeOrientedRect(Center2D, YawDeg, Var.HalfX, Var.HalfY + SideClear)
				: Footprint;
			for (int32 i = 0; i < Placed.Num(); i++)
			{
				if (i == CompanionParentIdx) continue;
				const FPlacedInterior& Existing = Placed[i];
				if (Existing.bHasSideClearance && Footprint.Overlaps(Existing.PaddedFootprint)) return false;
				if (SideClear > 0.0 && PaddedFootprint.Overlaps(Existing.Footprint)) return false;
			}

			if (bCheckClearance && Rule.FrontClearance > 0.0)
			{
				const double Rad = FMath::DegreesToRadians(YawDeg);
				const FVector2D Forward(FMath::Cos(Rad), FMath::Sin(Rad));
				const FVector2D ClearCenter = Center2D + Forward * (Var.HalfX + Rule.FrontClearance * 0.5);
				const FPolygon2d ClearRect = BuildingInterior::MakeOrientedRect(ClearCenter, YawDeg, Rule.FrontClearance * 0.5, Var.HalfY * ClearanceWidthFactor);
				if (!InteriorPoly.Contains(ClearCenter) || OverlapsAnyPolygon(ClearRect, Floor.Keepouts) || OverlapsAnyPolygon(ClearRect, FloorOccupied)) return false;
			}

			const FVector Pivot = EmitPlacement(Var, Center2D, YawDeg, SurfaceZ + Var.BottomOffsetZ);
			FloorOccupied.Add(Footprint);
			const double TopZ = SurfaceZ + Var.ObjHeight;
			Placed.Add({ Rule.Tag, Center2D, Pivot, YawDeg, Var.HalfX, Var.HalfY, TopZ, TopZ, Footprint, PaddedFootprint, SideClear > 0.0, {} });
			return true;
		}

		bool TryPlaceWallMounted(const FResolvedInteriorVariant& Var, const FVector2D& Center2D, double YawDeg, double MountBottomZ) const
		{
			if (Floor.bHasCeiling && MountBottomZ + Var.ObjHeight > Floor.CeilingZ - WallCeilingMarginCm) return false;

			const FPolygon2d Footprint = BuildingInterior::MakeOrientedRect(Center2D, YawDeg, Var.HalfX, Var.HalfY);
			if (!InteriorPoly.Contains(Footprint)) return false;
			if (OverlapsAnyPolygon(Footprint, Floor.Keepouts) || OverlapsAnyPolygon(Footprint, WallOccupied)) return false;

			const FPolygon2d TallCheckRect = BuildingInterior::MakeOrientedRect(Center2D, YawDeg, Var.HalfX + WallTallProbeCm, Var.HalfY);
			for (const FPlacedInterior& Existing : Placed)
			{
				if (Existing.MaxStackTopZ > MountBottomZ - WallClearanceZCm && TallCheckRect.Overlaps(Existing.Footprint))
				{
					return false;
				}
			}

			EmitPlacement(Var, Center2D, YawDeg, MountBottomZ + Var.BottomOffsetZ, false);
			WallOccupied.Add(Footprint);
			return true;
		}

		bool TryPlaceRug(const FResolvedInteriorVariant& Var, const FVector2D& Center2D, double YawDeg, double SurfaceZ) const
		{
			const FPolygon2d Footprint = BuildingInterior::MakeOrientedRect(Center2D, YawDeg, Var.HalfX, Var.HalfY);
			if (!InteriorPoly.Contains(Footprint)) return false;
			if (OverlapsAnyPolygon(Footprint, Floor.Keepouts) || OverlapsAnyPolygon(Footprint, RugOccupied)) return false;

			EmitPlacement(Var, Center2D, YawDeg, SurfaceZ + RugLiftCm + Var.BottomOffsetZ, false);
			RugOccupied.Add(Footprint);
			return true;
		}
	};

	template<typename ElementType>
	void ShuffleArray(TArray<ElementType>& Array, FRandomStream& Random)
	{
		for (int32 i = Array.Num() - 1; i > 0; i--) Array.Swap(i, Random.RandRange(0, i));
	}

	int32 PickWeightedVariant(const TArray<FResolvedInteriorVariant>& Variants, FRandomStream& Random)
	{
		if (Variants.Num() <= 1) return 0;
		const int32 Idx = ULCBlueprintLibrary::GetRandomIndex(Variants, &Random);
		return Variants.IsValidIndex(Idx) ? Idx : Random.RandRange(0, Variants.Num() - 1);
	}

	int32 PickVariantIndex(const FResolvedInteriorRule& Item, int32 FixedVarIdx, FRandomStream& Random)
	{
		return FixedVarIdx != INDEX_NONE ? FixedVarIdx : PickWeightedVariant(Item.Variants, Random);
	}

	int32 ComputeTargetCount(const FInteriorObject& Rule, int32 MinCount, int32 MaxCount, double FloorAreaSqM, FRandomStream& Random)
	{
		if (Rule.AreaPerInstanceSqM > 0.0)
		{
			return FMath::Clamp(FMath::RoundToInt(FloorAreaSqM / Rule.AreaPerInstanceSqM), MinCount, MaxCount);
		}
		return Random.RandRange(MinCount, MaxCount);
	}

	void PlaceAgainstWall(const FResolvedInteriorRule& Item, int32 MinCount, int32 MaxCount, FFloorPlacementContext& Ctx)
	{
		if (Ctx.Random.FRand() > Item.Rule.Chance) return;
		const int32 TargetCount = ComputeTargetCount(Item.Rule, MinCount, MaxCount, Ctx.FloorAreaSqM, Ctx.Random);
		if (TargetCount <= 0) return;

		const int32 FixedVarIdx = Item.Rule.bVaryPerInstance ? INDEX_NONE : PickWeightedVariant(Item.Variants, Ctx.Random);
		const bool bWallMounted = !Item.Rule.bOccupyFloor;
		const double BaseInsetCm = bWallMounted ? WallMountInsetCm : WallInsetCm;
		const double RefHalfX = FixedVarIdx != INDEX_NONE ? Item.Variants[FixedVarIdx].HalfX : Item.RefHalfX;
		const double RefHalfY = FixedVarIdx != INDEX_NONE ? Item.Variants[FixedVarIdx].HalfY : Item.RefHalfY;
		const double EdgeMinHalfY = FixedVarIdx != INDEX_NONE ? Item.Variants[FixedVarIdx].HalfY : Item.MinHalfY;

		const auto HitsWindow = [&](const FVector2D& WallPoint, double HalfY)
		{
			const double LimitSq = HalfY * HalfY;
			for (const FInteriorWindowSpan& Win : Ctx.Floor.Windows)
			{
				if (TSegment2<double>::FastDistanceSquared(Win.Start, Win.End, WallPoint) < LimitSq) return true;
			}
			return false;
		};

		const auto IsBackedByPartitionWall = [&](const FVector2D& WallPoint, const FVector2D& EdgeDir, double HalfY) -> bool
		{
			if (!Ctx.PartitionWalls) return false;
			const FVector2D P0 = WallPoint - EdgeDir * HalfY;
			const FVector2D P1 = WallPoint + EdgeDir * HalfY;
			for (const FInteriorPartitionWall& PW : *Ctx.PartitionWalls)
			{
				if (TSegment2<double>::FastDistanceSquared(PW.Start, PW.End, P0) < 16.0 &&
					TSegment2<double>::FastDistanceSquared(PW.Start, PW.End, P1) < 16.0)
				{
					return true;
				}
			}
			return false;
		};

		TArray<FWallCandidate> SolidCandidates;
		TArray<FWallCandidate> WindowCandidates;
		const int32 VertCount = Ctx.InteriorPoly.VertexCount();
		for (int32 e = 0; e < VertCount; e++)
		{
			const FVector2D A(Ctx.InteriorPoly[e]);
			const FVector2D B(Ctx.InteriorPoly[(e + 1) % VertCount]);
			const FVector2D Edge = B - A;
			const double EdgeLen = Edge.Size();
			if (EdgeLen < EdgeMinHalfY * 2.0 + WallEdgeExtraMarginCm) continue;

			const FVector2D Mid = (A + B) * 0.5;
			bool bIsExterior = false;
			for (int32 i = 0, n = Ctx.ExteriorVerts.Num(); i < n; i++)
			{
				if (TSegment2<double>::FastDistanceSquared(Ctx.ExteriorVerts[i], Ctx.ExteriorVerts[(i + 1) % n], Mid) < 16.0)
				{
					bIsExterior = true;
					break;
				}
			}
			const bool bIsPartition = !bIsExterior;
			if (bIsPartition && (!Ctx.PartitionWalls || Ctx.PartitionWalls->IsEmpty())) continue;
			const double EdgeInsetCm = BaseInsetCm + (bIsPartition ? Ctx.PartitionHalfThickness : 0.0);

			const FVector2D Dir = Edge / EdgeLen;
			FVector2D Inward(-Dir.Y, Dir.X);
			if (!Ctx.InteriorPoly.Contains(Mid + Inward * WallInwardProbeCm))
			{
				Inward = -Inward;
				if (!Ctx.InteriorPoly.Contains(Mid + Inward * WallInwardProbeCm)) continue;
			}
			const double YawDeg = FMath::RadiansToDegrees(FMath::Atan2(Inward.Y, Inward.X));
			const double Step = FMath::Max(RefHalfY * 2.0 + WallStepPaddingCm, MinWallStepCm);
			const double Margin = EdgeMinHalfY + WallCornerMarginCm;
			const double Span = EdgeLen - 2.0 * Margin;
			if (Span < 0.0) continue;
			const int32 NumSamples = Span < 5.0 ? 1 : FMath::Max(3, FMath::CeilToInt(Span / Step) + 1);
			for (int32 s = 0; s < NumSamples; s++)
			{
				const double D = NumSamples == 1 ? EdgeLen * 0.5 : Margin + Span * (static_cast<double>(s) / static_cast<double>(NumSamples - 1));
				const FVector2D WallPoint = A + Dir * D;
				if (bIsPartition && !IsBackedByPartitionWall(WallPoint, Dir, EdgeMinHalfY)) continue;
				const bool bHitsWindow = HitsWindow(WallPoint, EdgeMinHalfY);
				if (bHitsWindow && Item.Rule.bAvoidWindows) continue;
				(bHitsWindow ? WindowCandidates : SolidCandidates).Add({ WallPoint, Dir, Inward, YawDeg, EdgeInsetCm, 0.0, bIsPartition });
			}
		}

		TArray<const FPlacedInterior*> Targets;
		if (!Item.Rule.TargetTag.IsNone())
		{
			for (int32 p = Ctx.CellPlacedStart; p < Ctx.Placed.Num(); p++)
			{
				if (Ctx.Placed[p].Tag == Item.Rule.TargetTag) Targets.Add(&Ctx.Placed[p]);
			}
		}

		const auto OrderCandidates = [&](TArray<FWallCandidate>& List)
		{
			if (Targets.IsEmpty())
			{
				ShuffleArray(List, Ctx.Random);
				return;
			}
			for (FWallCandidate& Cand : List)
			{
				const FVector2D RefPos = Cand.WallPoint + Cand.Inward * (RefHalfX + Cand.InsetCm);
				double Best = BIG_NUMBER;
				for (const FPlacedInterior* Target : Targets)
				{
					const double TargetRad = FMath::DegreesToRadians(Target->YawDeg);
					const FVector2D TargetFwd(FMath::Cos(TargetRad), FMath::Sin(TargetRad));
					const FVector2D TargetRight(-TargetFwd.Y, TargetFwd.X);
					const FVector2D Delta = RefPos - Target->Center;
					const double FwdDist = FVector2D::DotProduct(Delta, TargetFwd);
					const double LatDist = FMath::Abs(FVector2D::DotProduct(Delta, TargetRight));
					const double OpposeDot = FVector2D::DotProduct(Cand.Inward, -TargetFwd);
					double Score = LatDist;
					if (Item.Rule.Distance > 0.0) Score += 0.35 * FMath::Abs(FwdDist - Item.Rule.Distance);
					if (OpposeDot < OppositeWallMinDot || FwdDist <= 0.0) Score += 10000.0 + (1.0 - OpposeDot) * 2000.0;
					Best = FMath::Min(Best, Score);
				}
				Cand.Score = Best;
			}
			List.Sort([](const FWallCandidate& L, const FWallCandidate& R)
			{
				return L.Score < R.Score;
			});
		};

		OrderCandidates(SolidCandidates);
		OrderCandidates(WindowCandidates);

		int32 PlacedCount = 0;
		const auto TryList = [&](const TArray<FWallCandidate>& List)
		{
			for (const FWallCandidate& Candidate : List)
			{
				const FResolvedInteriorVariant& Var = Item.Variants[PickVariantIndex(Item, FixedVarIdx, Ctx.Random)];
				if (Candidate.bIsPartition && !IsBackedByPartitionWall(Candidate.WallPoint, Candidate.EdgeDir, Var.HalfY)) continue;
				if (Item.Rule.bAvoidWindows && HitsWindow(Candidate.WallPoint, Var.HalfY)) continue;
				const FVector2D PlacedPos = Candidate.WallPoint + Candidate.Inward * (Var.HalfX + Candidate.InsetCm);
				const bool bPlaced = bWallMounted
					? Ctx.TryPlaceWallMounted(Var, PlacedPos, Candidate.YawDeg, Ctx.Floor.FloorTopZ + Item.Rule.HeightAboveFloor)
					: Ctx.TryPlaceFloor(Item.Rule, Var, PlacedPos, Candidate.YawDeg, Ctx.Floor.FloorTopZ + Item.Rule.HeightAboveFloor, true);
				if (bPlaced && ++PlacedCount >= TargetCount) return;
			}
		};
		TryList(SolidCandidates);
		if (PlacedCount < TargetCount && !Item.Rule.bAvoidWindows) TryList(WindowCandidates);
	}

	void PlaceOnFloor(const FResolvedInteriorRule& Item, int32 MinCount, int32 MaxCount, FFloorPlacementContext& Ctx)
	{
		if (Ctx.Random.FRand() > Item.Rule.Chance) return;
		const int32 TargetCount = ComputeTargetCount(Item.Rule, MinCount, MaxCount, Ctx.FloorAreaSqM, Ctx.Random);
		if (TargetCount <= 0) return;

		const int32 FixedVarIdx = Item.Rule.bVaryPerInstance ? INDEX_NONE : PickWeightedVariant(Item.Variants, Ctx.Random);
		const double RefHalfX = FixedVarIdx != INDEX_NONE ? Item.Variants[FixedVarIdx].HalfX : Item.RefHalfX;
		const double RefHalfY = FixedVarIdx != INDEX_NONE ? Item.Variants[FixedVarIdx].HalfY : Item.RefHalfY;

		TArray<FVector2D> Candidates;
		const FVector2D Centroid(Ctx.PolyBounds.Center().X, Ctx.PolyBounds.Center().Y);
		if (Ctx.InteriorPoly.Contains(Centroid)) Candidates.Add(Centroid);
		const double MinX = Ctx.PolyBounds.Min.X + RefHalfX + FloorMarginCm;
		const double MaxX = Ctx.PolyBounds.Max.X - RefHalfX - FloorMarginCm;
		const double MinY = Ctx.PolyBounds.Min.Y + RefHalfY + FloorMarginCm;
		const double MaxY = Ctx.PolyBounds.Max.Y - RefHalfY - FloorMarginCm;
		double StepX = FMath::Max(RefHalfX * 2.0 + FloorStepPaddingCm, MinFloorStepCm);
		double StepY = FMath::Max(RefHalfY * 2.0 + FloorStepPaddingCm, MinFloorStepCm);
		if (MaxX >= MinX && MaxY >= MinY)
		{
			const double EstCount = (FMath::FloorToDouble((MaxX - MinX) / StepX) + 1.0) * (FMath::FloorToDouble((MaxY - MinY) / StepY) + 1.0);
			if (EstCount > MaxFloorCandidates)
			{
				const double Scale = FMath::Sqrt(EstCount / double(MaxFloorCandidates));
				StepX *= Scale;
				StepY *= Scale;
			}
			for (double X = MinX; X <= MaxX; X += StepX)
			{
				for (double Y = MinY; Y <= MaxY; Y += StepY)
				{
					const FVector2D Point(X + Ctx.Random.FRandRange(-FloorJitterCm, FloorJitterCm), Y + Ctx.Random.FRandRange(-FloorJitterCm, FloorJitterCm));
					if (Ctx.InteriorPoly.Contains(Point)) Candidates.Add(Point);
				}
			}
		}

		ShuffleArray(Candidates, Ctx.Random);
		int32 PlacedCount = 0;
		for (const FVector2D& Candidate : Candidates)
		{
			const FResolvedInteriorVariant& Var = Item.Variants[PickVariantIndex(Item, FixedVarIdx, Ctx.Random)];
			const double YawDeg = Ctx.BaseYawDeg + 90.0 * Ctx.Random.RandRange(0, 3);
			const bool bPlaced = Item.Rule.bOccupyFloor
				? Ctx.TryPlaceFloor(Item.Rule, Var, Candidate, YawDeg, Ctx.Floor.FloorTopZ, true)
				: Ctx.TryPlaceRug(Var, Candidate, YawDeg, Ctx.Floor.FloorTopZ);
			if (bPlaced && ++PlacedCount >= TargetCount) break;
		}
	}

	void PlaceOnCeiling(const FResolvedInteriorRule& Item, int32 MinCount, int32 MaxCount, FFloorPlacementContext& Ctx)
	{
		if (Ctx.Random.FRand() > Item.Rule.Chance) return;
		const int32 TargetCount = ComputeTargetCount(Item.Rule, MinCount, MaxCount, Ctx.FloorAreaSqM, Ctx.Random);
		if (TargetCount <= 0) return;

		const int32 FixedVarIdx = Item.Rule.bVaryPerInstance ? INDEX_NONE : PickWeightedVariant(Item.Variants, Ctx.Random);
		const double RefHalfX = FixedVarIdx != INDEX_NONE ? Item.Variants[FixedVarIdx].HalfX : Item.RefHalfX;
		const double RefHalfY = FixedVarIdx != INDEX_NONE ? Item.Variants[FixedVarIdx].HalfY : Item.RefHalfY;

		TArray<FVector2D> Candidates;
		const FVector2D Centroid(Ctx.PolyBounds.Center().X, Ctx.PolyBounds.Center().Y);
		if (Ctx.InteriorPoly.Contains(Centroid)) Candidates.Add(Centroid);
		const double MinX = Ctx.PolyBounds.Min.X + CeilingMarginCm;
		const double MaxX = Ctx.PolyBounds.Max.X - CeilingMarginCm;
		const double MinY = Ctx.PolyBounds.Min.Y + CeilingMarginCm;
		const double MaxY = Ctx.PolyBounds.Max.Y - CeilingMarginCm;
		double Step = FMath::Max(FMath::Max(RefHalfX, RefHalfY) * 2.0 + CeilingStepPaddingCm, MinCeilingStepCm);
		if (MaxX >= MinX && MaxY >= MinY)
		{
			const double EstCount = (FMath::FloorToDouble((MaxX - MinX) / Step) + 1.0) * (FMath::FloorToDouble((MaxY - MinY) / Step) + 1.0);
			if (EstCount > MaxCeilingCandidates) Step *= FMath::Sqrt(EstCount / double(MaxCeilingCandidates));
			for (double X = MinX; X <= MaxX; X += Step)
			{
				for (double Y = MinY; Y <= MaxY; Y += Step)
				{
					const FVector2D Point(X, Y);
					if (Ctx.InteriorPoly.Contains(Point)) Candidates.Add(Point);
				}
			}
		}

		ShuffleArray(Candidates, Ctx.Random);
		int32 PlacedCount = 0;
		for (const FVector2D& Candidate : Candidates)
		{
			const FResolvedInteriorVariant& Var = Item.Variants[PickVariantIndex(Item, FixedVarIdx, Ctx.Random)];
			const FPolygon2d Footprint = BuildingInterior::MakeOrientedRect(Candidate, Ctx.BaseYawDeg, Var.HalfX, Var.HalfY);
			if (!Ctx.InteriorPoly.Contains(Footprint) || OverlapsAnyPolygon(Footprint, Ctx.CeilingOccupied)) continue;
			Ctx.EmitPlacement(Var, Candidate, Ctx.BaseYawDeg, Ctx.Floor.CeilingZ + Var.CeilingOffsetZ, false);
			Ctx.CeilingOccupied.Add(Footprint);
			if (++PlacedCount >= TargetCount) break;
		}
	}

	template<typename FnType>
	void ForEachTargetParent(const FResolvedInteriorRule& Item, int32 MinCount, int32 MaxCount, int32 MaxBuildingTotal, FFloorPlacementContext& Ctx, FnType&& PlaceForParent)
	{
		const int32 FixedVarIdx = Item.Rule.bVaryPerInstance ? INDEX_NONE : PickWeightedVariant(Item.Variants, Ctx.Random);
		int32 TotalPlaced = 0;
		const int32 ExistingCount = Ctx.Placed.Num();
		for (int32 p = Ctx.CellPlacedStart; p < ExistingCount; p++)
		{
			if (MaxBuildingTotal > 0 && TotalPlaced >= MaxBuildingTotal) break;
			if (Ctx.Placed[p].Tag != Item.Rule.TargetTag) continue;
			if (Ctx.Random.FRand() > Item.Rule.Chance) continue;
			int32 TargetCount = Ctx.Random.RandRange(MinCount, MaxCount);
			if (MaxBuildingTotal > 0) TargetCount = FMath::Min(TargetCount, MaxBuildingTotal - TotalPlaced);
			if (TargetCount <= 0) continue;

			const double Rad = FMath::DegreesToRadians(Ctx.Placed[p].YawDeg);
			const FVector2D Fwd(FMath::Cos(Rad), FMath::Sin(Rad));
			const FVector2D Right(-Fwd.Y, Fwd.X);
			TotalPlaced += PlaceForParent(p, FixedVarIdx, TargetCount, Fwd, Right);
		}
	}

	void PlaceAroundObject(const FResolvedInteriorRule& Item, int32 MinCount, int32 MaxCount, int32 MaxBuildingTotal, FFloorPlacementContext& Ctx)
	{
		ForEachTargetParent(Item, MinCount, MaxCount, MaxBuildingTotal, Ctx, [&](int32 ParentIdx, int32 FixedVarIdx, int32 TargetCount, const FVector2D& Fwd, const FVector2D& Right)
		{
			const double RefHalfY = FixedVarIdx != INDEX_NONE ? Item.Variants[FixedVarIdx].HalfY : Item.RefHalfY;
			const FPlacedInterior Parent = Ctx.Placed[ParentIdx];

			struct FAroundSlot
			{
				FVector2D EdgePos = FVector2D::ZeroVector;
				FVector2D OutNormal = FVector2D::ZeroVector;
				double FaceYaw = 0.0;
			};

			const FVector& Offset = Item.Rule.RelativeOffset;
			TArray<FAroundSlot> Slots;
			const auto AddSide = [&](const FVector2D& OutNormal, const FVector2D& Tangent, double SideOutDist, double SideLen)
			{
				const double SlotStep = RefHalfY * 2.0 + AroundSlotPaddingCm;
				const int32 NumSlots = FMath::Max(1, FMath::FloorToInt((SideLen * 2.0) / SlotStep));
				const double FaceYaw = FMath::RadiansToDegrees(FMath::Atan2(-OutNormal.Y, -OutNormal.X));
				for (int32 s = 0; s < NumSlots; s++)
				{
					const double Frac = NumSlots == 1 ? 0.0 : (static_cast<double>(s) / (NumSlots - 1) - 0.5) * 2.0;
					const double Along = Frac * FMath::Max(0.0, SideLen - RefHalfY - AroundEdgeMarginCm) + Offset.Y;
					Slots.Add({ Parent.Center + OutNormal * (SideOutDist + Offset.X) + Tangent * Along, OutNormal, FaceYaw });
				}
			};

			AddSide(Fwd, Right, Parent.HalfX, Parent.HalfY);
			AddSide(-Fwd, Right, Parent.HalfX, Parent.HalfY);
			AddSide(Right, Fwd, Parent.HalfY, Parent.HalfX);
			AddSide(-Right, Fwd, Parent.HalfY, Parent.HalfX);

			ShuffleArray(Slots, Ctx.Random);
			int32 PlacedCount = 0;
			for (const FAroundSlot& Slot : Slots)
			{
				const FResolvedInteriorVariant& Var = Item.Variants[PickVariantIndex(Item, FixedVarIdx, Ctx.Random)];
				if (Ctx.TryPlaceFloor(Item.Rule, Var, Slot.EdgePos + Slot.OutNormal * Var.HalfX, Slot.FaceYaw, Ctx.Floor.FloorTopZ + Offset.Z, false, ParentIdx))
				{
					if (++PlacedCount >= TargetCount) break;
				}
			}
			return PlacedCount;
		});
	}

	void PlaceOnObject(const FResolvedInteriorRule& Item, int32 MinCount, int32 MaxCount, int32 MaxBuildingTotal, FFloorPlacementContext& Ctx)
	{
		const FVector& Offset = Item.Rule.RelativeOffset;
		ForEachTargetParent(Item, MinCount, MaxCount, MaxBuildingTotal, Ctx, [&](int32 ParentIdx, int32 FixedVarIdx, int32 TargetCount, const FVector2D& Fwd, const FVector2D& Right)
		{
			FPlacedInterior& Parent = Ctx.Placed[ParentIdx];
			int32 PlacedCount = 0;
			for (int32 Attempt = 0; Attempt < MaxOnObjectAttempts && PlacedCount < TargetCount; Attempt++)
			{
				const FResolvedInteriorVariant& Var = Item.Variants[PickVariantIndex(Item, FixedVarIdx, Ctx.Random)];
				if (Var.HalfX > Parent.HalfX || Var.HalfY > Parent.HalfY) continue;

				const double UsableX = FMath::Max(0.0, Parent.HalfX - Var.HalfX - OnObjectEdgeInsetCm);
				const double UsableY = FMath::Max(0.0, Parent.HalfY - Var.HalfY - OnObjectEdgeInsetCm);
				const double LocalX = ((Attempt == 0 && TargetCount == 1) ? 0.0 : Ctx.Random.FRandRange(-UsableX, UsableX)) + Offset.X;
				const double LocalY = ((Attempt == 0 && TargetCount == 1) ? 0.0 : Ctx.Random.FRandRange(-UsableY, UsableY)) + Offset.Y;
				const FVector2D World2D = Parent.Center + Fwd * LocalX + Right * LocalY;
				const double YawDeg = Parent.YawDeg + Ctx.Random.FRandRange(-OnObjectYawJitterDeg, OnObjectYawJitterDeg);
				const FPolygon2d TopRect = BuildingInterior::MakeOrientedRect(World2D, YawDeg, Var.HalfX + OnObjectOverlapPaddingCm, Var.HalfY + OnObjectOverlapPaddingCm);
				if (OverlapsAnyPolygon(TopRect, Parent.TopOccupied)) continue;

				const double BaseZ = Parent.TopZ + Offset.Z;
				Ctx.EmitPlacement(Var, World2D, YawDeg, BaseZ + Var.BottomOffsetZ, false);
				Parent.TopOccupied.Add(TopRect);
				Parent.MaxStackTopZ = FMath::Max(Parent.MaxStackTopZ, BaseZ + Var.ObjHeight);
				PlacedCount++;
			}
			return PlacedCount;
		});
	}

	void PlaceRelativeToObject(const FResolvedInteriorRule& Item, int32 MinCount, int32 MaxCount, int32 MaxBuildingTotal, FFloorPlacementContext& Ctx)
	{
		if (Item.Rule.Anchor == EInteriorAnchor::Around)
		{
			PlaceAroundObject(Item, MinCount, MaxCount, MaxBuildingTotal, Ctx);
			return;
		}
		if (Item.Rule.Anchor == EInteriorAnchor::Top)
		{
			PlaceOnObject(Item, MinCount, MaxCount, MaxBuildingTotal, Ctx);
			return;
		}

		static const double LateralOffsets[] = { 0.0, 35.0, -35.0, 70.0, -70.0 };
		const FVector& Offset = Item.Rule.RelativeOffset;
		ForEachTargetParent(Item, MinCount, MaxCount, MaxBuildingTotal, Ctx, [&](int32 ParentIdx, int32 FixedVarIdx, int32 TargetCount, const FVector2D& Fwd, const FVector2D& Right)
		{
			const FPlacedInterior Parent = Ctx.Placed[ParentIdx];
			switch (Item.Rule.Anchor)
			{
				case EInteriorAnchor::Pivot:
				{
					const FResolvedInteriorVariant& Var = Item.Variants[PickVariantIndex(Item, FixedVarIdx, Ctx.Random)];
					const FQuat ParentRot = FRotator(0.0, Parent.YawDeg, 0.0).Quaternion();
					const FVector ChildPivot = Parent.Pivot + ParentRot.RotateVector(Offset);
					const FQuat LocalRot = ParentRot * Var.RotationOffset.Quaternion();
					Ctx.OutPlacements.Add({ FTransform(LocalRot, ChildPivot, Var.Scale), Var.Mesh, Var.ActorClass, Var.Scale, Item.Rule.bOccupyFloor });
					return 1;
				}
				case EInteriorAnchor::Above:
				{
					const FResolvedInteriorVariant& Var = Item.Variants[PickVariantIndex(Item, FixedVarIdx, Ctx.Random)];
					const double BackAlign = Parent.HalfX - Var.HalfX;
					const FVector2D Pos = Parent.Center + Fwd * (-BackAlign + Offset.X) + Right * Offset.Y;
					return Ctx.TryPlaceWallMounted(Var, Pos, Parent.YawDeg, Parent.TopZ + Offset.Z) ? 1 : 0;
				}
				case EInteriorAnchor::Front:
				{
					const double FaceYaw = Parent.YawDeg + 180.0;
					int32 PlacedCount = 0;
					for (const double Lat : LateralOffsets)
					{
						const FResolvedInteriorVariant& Var = Item.Variants[PickVariantIndex(Item, FixedVarIdx, Ctx.Random)];
						const FVector2D Pos = Parent.Center + Fwd * (Parent.HalfX + Var.HalfX + Offset.X) + Right * (Lat + Offset.Y);
						if (Ctx.TryPlaceFloor(Item.Rule, Var, Pos, FaceYaw, Ctx.Floor.FloorTopZ + Offset.Z, false, ParentIdx))
						{
							if (++PlacedCount >= TargetCount) break;
						}
					}
					return PlacedCount;
				}
				case EInteriorAnchor::Left:
				case EInteriorAnchor::Right:
				case EInteriorAnchor::EitherSide:
				{
					TArray<double, TInlineAllocator<2>> Sides;
					if (Item.Rule.Anchor == EInteriorAnchor::Left) Sides.Add(-1.0);
					else if (Item.Rule.Anchor == EInteriorAnchor::Right) Sides.Add(1.0);
					else
					{
						Sides.Add(1.0);
						Sides.Add(-1.0);
						if (Ctx.Random.RandRange(0, 1) == 1) Swap(Sides[0], Sides[1]);
					}
					int32 PlacedCount = 0;
					for (const double Side : Sides)
					{
						const FResolvedInteriorVariant& Var = Item.Variants[PickVariantIndex(Item, FixedVarIdx, Ctx.Random)];
						const double BackAlign = Parent.HalfX - Var.HalfX;
						const FVector2D Pos = Parent.Center + Fwd * (-BackAlign + Offset.X) + Right * (Side * (Parent.HalfY + Var.HalfY + Offset.Y));
						if (Ctx.TryPlaceFloor(Item.Rule, Var, Pos, Parent.YawDeg, Ctx.Floor.FloorTopZ + Offset.Z, false, ParentIdx))
						{
							if (++PlacedCount >= TargetCount) break;
						}
					}
					return PlacedCount;
				}
				case EInteriorAnchor::Under:
				{
					TArray<int32> VarOrder;
					if (FixedVarIdx != INDEX_NONE)
					{
						VarOrder.Add(FixedVarIdx);
					}
					else
					{
						VarOrder.Reserve(Item.Variants.Num());
						const int32 First = PickWeightedVariant(Item.Variants, Ctx.Random);
						VarOrder.Add(First);
						for (int32 i = 0; i < Item.Variants.Num(); i++)
							if (i != First) VarOrder.Add(i);
						if (VarOrder.Num() > 2)
						{
							for (int32 i = VarOrder.Num() - 1; i > 1; i--) VarOrder.Swap(i, Ctx.Random.RandRange(1, i));
						}
					}
					const FVector2D Pos = Parent.Center + Fwd * Offset.X + Right * Offset.Y;
					const double Yaws[2] = { Parent.YawDeg, Parent.YawDeg + 90.0 };
					for (const int32 VarIdx : VarOrder)
					{
						const FResolvedInteriorVariant& Var = Item.Variants[VarIdx];
						for (const double Yaw : Yaws)
						{
							if (Ctx.TryPlaceRug(Var, Pos, Yaw, Ctx.Floor.FloorTopZ + Offset.Z)) return 1;
						}
					}
					return 0;
				}
				default:
					return 0;
			}
		});
	}
}

FPolygon2d BuildingInterior::MakeOrientedRect(const FVector2D& Center, double YawDeg, double HalfX, double HalfY)
{
	const double Rad = FMath::DegreesToRadians(YawDeg);
	const FVector2D Forward(FMath::Cos(Rad), FMath::Sin(Rad));
	const FVector2D Right(-Forward.Y, Forward.X);
	return FPolygon2d({
		Center - Forward * HalfX - Right * HalfY,
		Center + Forward * HalfX - Right * HalfY,
		Center + Forward * HalfX + Right * HalfY,
		Center - Forward * HalfX + Right * HalfY,
	});
}

void BuildingInterior::ResolveInteriorRules(const TArray<FInteriorObject>& Rules, TArray<FResolvedInteriorRule>& OutRules, TArray<TObjectPtr<UObject>>& OutReferencedAssets)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("ResolveInteriorRules");
	check(IsInGameThread());
	OutRules.Reset();
	OutReferencedAssets.Reset();

	TArray<int32> SortedIndices;
	SortedIndices.Reserve(Rules.Num());
	for (int32 i = 0; i < Rules.Num(); i++) SortedIndices.Add(i);
	SortedIndices.StableSort([&Rules](int32 A, int32 B)
	{
		return PlacementPass(Rules[A]) < PlacementPass(Rules[B]);
	});

	TSet<UObject*> ReferencedSet;
	OutRules.Reserve(Rules.Num());

	for (const int32 Index : SortedIndices)
	{
		const FInteriorObject& Rule = Rules[Index];
		if (Rule.MaxCount <= 0 || Rule.Chance <= 0.f) continue;

		FResolvedInteriorRule Resolved;
		Resolved.Rule = Rule;

		for (const FInteriorMeshVariant& VariantSpec : Rule.Meshes)
		{
			if (VariantSpec.Weight <= 0.0) continue;
			UStaticMesh* VarMesh = ResolveInteriorMesh(VariantSpec.Mesh);
			if (!VarMesh) continue;
			ReferencedSet.Add(VarMesh);
			Resolved.Variants.Add(MakeResolvedVariant(VarMesh, nullptr, VariantSpec.RotationOffset, VariantSpec.Scale, VariantSpec.Weight));
		}

		if (Resolved.Variants.IsEmpty())
		{
			if (UClass* PrimaryActorClass = ResolveInteriorActorClass(Rule.ActorClass))
			{
				ReferencedSet.Add(PrimaryActorClass);
				Resolved.Variants.Add(MakeResolvedVariant(nullptr, PrimaryActorClass, Rule.RotationOffset, Rule.Scale, 1.0));
			}
		}

		if (Resolved.Variants.IsEmpty()) continue;

		Resolved.RefHalfX = Resolved.Variants[0].HalfX;
		Resolved.RefHalfY = Resolved.Variants[0].HalfY;
		Resolved.MinHalfY = Resolved.Variants[0].HalfY;
		for (int32 i = 1; i < Resolved.Variants.Num(); i++)
		{
			Resolved.MinHalfY = FMath::Min(Resolved.MinHalfY, Resolved.Variants[i].HalfY);
		}
		OutRules.Add(MoveTemp(Resolved));
	}

	OutReferencedAssets.Reserve(ReferencedSet.Num());
	for (UObject* Asset : ReferencedSet)
	{
		OutReferencedAssets.Add(Asset);
	}

}

namespace
{
	struct FRoomSlot
	{
		int32 RoomIndex = 0;
		double MinA = 10.0, MaxA = 0.0, TargetA = 10.0;
		double DoorWidth = BuildingInterior::InteriorDoorWidthCm, DoorHeight = BuildingInterior::InteriorDoorHeightCm;
		float DoorProbability = 1.f;
	};
	struct FChordCut { FVector2D A = FVector2D::ZeroVector, B = FVector2D::ZeroVector; TArray<FVector2D> PolyA, PolyB; double AreaA = 0.0, AreaB = 0.0; };

	bool BetterDoorCandidate(float ProbA, double WidthA, float ProbB, double WidthB)
	{
		if (!FMath::IsNearlyEqual(ProbA, ProbB, 1e-4f)) return ProbA > ProbB;
		return WidthA < WidthB;
	}

	void FacadeOBB(const TArray<FVector2D>& Verts, FVector2D& OutLongAxis, FVector2D& OutShortAxis, double& OutLongSpan, double& OutShortSpan)
	{
		FVector2D BestU(1.0, 0.0);
		double BestArea = BIG_NUMBER, BestSpanU = 0.0, BestSpanV = 0.0;
		const auto EvalAxis = [&](FVector2D U)
		{
			if (!U.Normalize()) return;
			const FVector2D V(-U.Y, U.X);
			double MinU = BIG_NUMBER, MaxU = -BIG_NUMBER, MinV = BIG_NUMBER, MaxV = -BIG_NUMBER;
			for (const FVector2D& P : Verts)
			{
				const double PU = FVector2D::DotProduct(P, U), PV = FVector2D::DotProduct(P, V);
				MinU = FMath::Min(MinU, PU); MaxU = FMath::Max(MaxU, PU);
				MinV = FMath::Min(MinV, PV); MaxV = FMath::Max(MaxV, PV);
			}
			if (const double Area = (MaxU - MinU) * (MaxV - MinV); Area < BestArea)
			{
				BestArea = Area; BestU = U; BestSpanU = MaxU - MinU; BestSpanV = MaxV - MinV;
			}
		};
		for (int32 i = 0, N = Verts.Num(); i < N; i++)
			if (const FVector2D Edge = Verts[(i + 1) % N] - Verts[i]; Edge.SizeSquared() >= 100.0) EvalAxis(Edge);
		if (BestArea >= BIG_NUMBER) EvalAxis(FVector2D(1.0, 0.0));

		const FVector2D BestV(-BestU.Y, BestU.X);
		OutLongAxis = BestSpanU >= BestSpanV ? BestU : BestV;
		OutShortAxis = BestSpanU >= BestSpanV ? BestV : -BestU;
		OutLongSpan = FMath::Max(BestSpanU, BestSpanV);
		OutShortSpan = FMath::Min(BestSpanU, BestSpanV);
	}

	void SingleChordCuts(const TArray<FVector2D>& Poly, const FVector2D& Axis, double Offset, TArray<FChordCut>& OutCuts)
	{
		OutCuts.Reset();
		const int32 N = Poly.Num();
		if (N < 3) return;

		struct FHit { int32 Edge; FVector2D Pt; double Proj; };
		const FVector2D LineDir(-Axis.Y, Axis.X);
		TArray<FHit> Hits;
		for (int32 i = 0; i < N; i++)
		{
			const FVector2D &P0 = Poly[i], &P1 = Poly[(i + 1) % N];
			const double S0 = FVector2D::DotProduct(P0, Axis) - Offset, S1 = FVector2D::DotProduct(P1, Axis) - Offset;
			if ((S0 < 0.0) != (S1 < 0.0))
			{
				const FVector2D Pt = P0 + (P1 - P0) * FMath::Clamp(S0 / (S0 - S1), 0.0, 1.0);
				Hits.Add({ i, Pt, FVector2D::DotProduct(Pt, LineDir) });
			}
		}
		if (Hits.Num() < 2 || (Hits.Num() % 2) != 0) return;
		Hits.Sort([](const FHit& L, const FHit& R) { return L.Proj < R.Proj; });

		const FPolygon2d Src(Poly);
		const double SrcArea = FMath::Abs(Src.Area());
		const auto SliceLoop = [&](const FVector2D& P0, int32 E0, int32 E1, const FVector2D& P1, TArray<FVector2D>& Out)
		{
			Out.Add(P0);
			for (int32 k = (E0 + 1) % N; ; k = (k + 1) % N)
			{
				if (FVector2D::DistSquared(Out.Last(), Poly[k]) >= 0.25) Out.Add(Poly[k]);
				if (k == E1) break;
			}
			if (FVector2D::DistSquared(Out.Last(), P1) >= 0.25 && FVector2D::DistSquared(Out[0], P1) >= 0.25) Out.Add(P1);
		};

		for (int32 h = 0; h + 1 < Hits.Num(); h += 2)
		{
			const FHit &H0 = Hits[h], &H1 = Hits[h + 1];
			if (H0.Edge == H1.Edge || FVector2D::DistSquared(H0.Pt, H1.Pt) < 1600.0 || !Src.Contains((H0.Pt + H1.Pt) * 0.5)) continue;

			FChordCut Cut{ H0.Pt, H1.Pt };
			SliceLoop(H0.Pt, H0.Edge, H1.Edge, H1.Pt, Cut.PolyA);
			SliceLoop(H1.Pt, H1.Edge, H0.Edge, H0.Pt, Cut.PolyB);
			if (Cut.PolyA.Num() < 3 || Cut.PolyB.Num() < 3) continue;

			const FPolygon2d PA(Cut.PolyA), PB(Cut.PolyB);
			if (PA.IsClockwise() || PB.IsClockwise()) continue;
			Cut.AreaA = PA.SignedArea();
			Cut.AreaB = PB.SignedArea();
			if (Cut.AreaA < 15000.0 || Cut.AreaB < 15000.0) continue;
			if (!FMath::IsNearlyEqual(Cut.AreaA + Cut.AreaB, SrcArea, FMath::Max(100.0, SrcArea * 0.01))) continue;

			FVector2D LA, SA, LB, SB;
			double LongA = 0.0, ShortA = 0.0, LongB = 0.0, ShortB = 0.0;
			FacadeOBB(Cut.PolyA, LA, SA, LongA, ShortA);
			FacadeOBB(Cut.PolyB, LB, SB, LongB, ShortB);
			if (ShortA >= MinRoomSpanCm && ShortB >= MinRoomSpanCm) OutCuts.Add(MoveTemp(Cut));
		}
	}

	FPolygon2d MakeDoorKeepout(const FVector2D& A, const FVector2D& B, double DoorDist, double DoorWidth)
	{
		const FVector2D Dir = (B - A).GetSafeNormal();
		return BuildingInterior::MakeOrientedRect(A + Dir * DoorDist, FMath::RadiansToDegrees(FMath::Atan2(Dir.Y, Dir.X)) + 90.0, 85.0, FMath::Max(50.0, DoorWidth) * 0.5 + 20.0);
	}

	double SegmentDistSq(const FVector2D& A, const FVector2D& B, const FVector2D& C, const FVector2D& D)
	{
		if (TSegment2<double>(A, B).Intersects(TSegment2<double>(C, D))) return 0.0;
		return FMath::Min(
			FMath::Min(TSegment2<double>::FastDistanceSquared(C, D, A), TSegment2<double>::FastDistanceSquared(C, D, B)),
			FMath::Min(TSegment2<double>::FastDistanceSquared(A, B, C), TSegment2<double>::FastDistanceSquared(A, B, D))
		);
	}

	bool FindDoorOnWall(
		const FVector2D& A, const FVector2D& B, double WallThick, double DoorWidth,
		const TArray<FInteriorWindowSpan>& Windows, const TArray<FPolygon2d>& Keepouts,
		double& OutDoorDist, FPolygon2d& OutDoorRect)
	{
		const FVector2D Edge = B - A;
		const double ClampedDoorW = FMath::Max(50.0, DoorWidth);
		const double Len = Edge.Size(), Margin = ClampedDoorW * 0.5 + WallThick * 0.5 + 10.0;
		if (Len < Margin * 2.0) return false;

		const double WinClearSq = FMath::Square(WallThick * 0.5 + 4.0);
		for (const FInteriorWindowSpan& Win : Windows)
		{
			if (SegmentDistSq(A, B, Win.Start, Win.End) < WinClearSq) return false;
		}

		const FVector2D Dir = Edge / Len;
		const double WallYaw = FMath::RadiansToDegrees(FMath::Atan2(Dir.Y, Dir.X));
		if (OverlapsAnyPolygon(BuildingInterior::MakeOrientedRect((A + B) * 0.5, WallYaw, FMath::Max(1.0, Len * 0.5 - 2.0), WallThick * 0.5), Keepouts)) return false;

		for (const double Frac : { 0.5, 0.35, 0.65, 0.25, 0.75 })
		{
			const double D = FMath::Lerp(Margin, Len - Margin, Frac);
			const FPolygon2d Rect = MakeDoorKeepout(A, B, D, ClampedDoorW);
			if (!OverlapsAnyPolygon(Rect, Keepouts)) { OutDoorDist = D; OutDoorRect = Rect; return true; }
		}
		return false;
	}

	int32 SquarifiedSplit(TArrayView<const FRoomSlot> Rooms, double ShortSpanCm)
	{
		const double W2 = FMath::Square(FMath::Max(1.2, ShortSpanCm / 100.0));
		double RowSum = 0.0, MinR = BIG_NUMBER, MaxR = 0.0, BestWorst = BIG_NUMBER;
		int32 BestK = 1;
		for (int32 k = 0; k < Rooms.Num() - 1; k++)
		{
			const double A = FMath::Max(0.5, Rooms[k].TargetA);
			RowSum += A; MinR = FMath::Min(MinR, A); MaxR = FMath::Max(MaxR, A);
			const double S2 = RowSum * RowSum, Worst = FMath::Max((W2 * MaxR) / S2, S2 / (W2 * MinR));
			if (Worst <= BestWorst) { BestWorst = Worst; BestK = k + 1; }
			else break;
		}
		return BestK;
	}

	int32 PickPrimaryRoomIndex(TArrayView<const FRoomSlot> Rooms)
	{
		int32 BestIdx = Rooms[0].RoomIndex;
		double BestMax = -1.0;
		for (const FRoomSlot& R : Rooms)
		{
			if (R.MaxA <= 0.0) return R.RoomIndex;
			if (R.MaxA > BestMax) { BestMax = R.MaxA; BestIdx = R.RoomIndex; }
		}
		return BestIdx;
	}

	void Subdivide(
		const TArray<FVector2D>& Poly, TArrayView<const FRoomSlot> Rooms, double WallThick,
		const TArray<FInteriorWindowSpan>& Windows, TArray<FPolygon2d>& Keepouts, FFloorSubdivision& OutSub)
	{
		if (Rooms.IsEmpty() || Poly.Num() < 3) return;
		if (Rooms.Num() == 1) { OutSub.Cells.Add({ Poly, Rooms[0].RoomIndex }); return; }

		FVector2D LongAx, ShortAx;
		double LongSpan = 0.0, ShortSpan = 0.0;
		FacadeOBB(Poly, LongAx, ShortAx, LongSpan, ShortSpan);
		if (LongSpan < 220.0 || ShortSpan < MinRoomSpanCm) { OutSub.Cells.Add({ Poly, PickPrimaryRoomIndex(Rooms) }); return; }

		double TotalSum = 0.0;
		for (const FRoomSlot& R : Rooms) TotalSum += R.TargetA;

		const auto TrySplit = [&](int32 SplitCount) -> bool
		{
			double LeftSum = 0.0;
			for (int32 i = 0; i < SplitCount; i++) LeftSum += Rooms[i].TargetA;
			const double TargetFrac = TotalSum > 0.0 ? (LeftSum / TotalSum) : 0.5;

			double MaxPairW = 0.0, MinPairW = BIG_NUMBER, RepDoorH = 0.0;
			for (const FRoomSlot& L : Rooms.Left(SplitCount))
			{
				for (const FRoomSlot& R : Rooms.RightChop(SplitCount))
				{
					const FRoomSlot& Win = BetterDoorCandidate(L.DoorProbability, L.DoorWidth, R.DoorProbability, R.DoorWidth) ? L : R;
					MaxPairW = FMath::Max(MaxPairW, Win.DoorWidth);
					MinPairW = FMath::Min(MinPairW, Win.DoorWidth);
					RepDoorH = FMath::Max(RepDoorH, Win.DoorHeight);
				}
			}
			if (MaxPairW <= 0.0) MaxPairW = MinPairW = BuildingInterior::InteriorDoorWidthCm;
			if (RepDoorH <= 0.0) RepDoorH = BuildingInterior::InteriorDoorHeightCm;

			bool bFound = false, bBestSwap = false;
			double BestScore = BIG_NUMBER, BestDoorDist = 0.0, BestDoorWidth = MaxPairW;
			FChordCut BestCut;
			FPolygon2d BestDoorRect;

			const auto SearchAxis = [&](const FVector2D& Ax, double AxisPenalty)
			{
				double MinP = BIG_NUMBER, MaxP = -BIG_NUMBER;
				for (const FVector2D& V : Poly) { const double P = FVector2D::DotProduct(V, Ax); MinP = FMath::Min(MinP, P); MaxP = FMath::Max(MaxP, P); }
				const double Span = MaxP - MinP;
				if (Span < 220.0) return;

				const double MinFrac = FMath::Clamp(MinRoomSpanCm / Span, 0.06, 0.45);
				const double F0 = FMath::Clamp(TargetFrac, MinFrac, 1.0 - MinFrac), F1 = 1.0 - F0;
				TArray<FChordCut> Cuts;
				for (const double RawF : { F0, F1, F0 - 0.07, F0 + 0.07, F1 - 0.07, F1 + 0.07, F0 - 0.14, F0 + 0.14, 0.5 })
				{
					if (RawF < MinFrac || RawF > 1.0 - MinFrac) continue;
					SingleChordCuts(Poly, Ax, MinP + Span * RawF, Cuts);
					for (FChordCut& Cut : Cuts)
					{
						const double TotA = Cut.AreaA + Cut.AreaB;
						const bool bSwap = FMath::Abs(Cut.AreaB / TotA - TargetFrac) < FMath::Abs(Cut.AreaA / TotA - TargetFrac);
						const double FracErr = FMath::Abs((bSwap ? Cut.AreaB : Cut.AreaA) / TotA - TargetFrac);
						if (FracErr > 0.30) continue;
						double DoorDist = 0.0, UsedDoorW = MaxPairW;
						FPolygon2d DoorRect;
						if (!FindDoorOnWall(Cut.A, Cut.B, WallThick, MaxPairW, Windows, Keepouts, DoorDist, DoorRect))
						{
							if (MinPairW >= MaxPairW - 0.5 || !FindDoorOnWall(Cut.A, Cut.B, WallThick, MinPairW, Windows, Keepouts, DoorDist, DoorRect)) continue;
							UsedDoorW = MinPairW;
						}

						const double Score = FracErr + AxisPenalty + ((Cut.B - Cut.A).Size() / FMath::Max(LongSpan, 1.0)) * 0.05;
						if (Score < BestScore)
						{
							BestScore = Score; BestCut = MoveTemp(Cut); bBestSwap = bSwap;
							BestDoorDist = DoorDist; BestDoorWidth = UsedDoorW; BestDoorRect = MoveTemp(DoorRect); bFound = true;
						}
					}
				}
			};

			SearchAxis(LongAx, 0.0);
			if (!bFound || BestScore > 0.18) SearchAxis(ShortAx, 0.08);
			if (!bFound) return false;

			OutSub.Walls.Add({ BestCut.A, BestCut.B, BestDoorDist, BestDoorWidth, RepDoorH });
			Keepouts.Add(BestDoorRect);
			Subdivide(bBestSwap ? BestCut.PolyB : BestCut.PolyA, Rooms.Left(SplitCount), WallThick, Windows, Keepouts, OutSub);
			Subdivide(bBestSwap ? BestCut.PolyA : BestCut.PolyB, Rooms.RightChop(SplitCount), WallThick, Windows, Keepouts, OutSub);
			return true;
		};

		const int32 Split = SquarifiedSplit(Rooms, ShortSpan);
		if (!TrySplit(Split) && !(Split > 1 && TrySplit(1))) OutSub.Cells.Add({ Poly, PickPrimaryRoomIndex(Rooms) });
	}

}

void BuildingInterior::SubdivideFloors(
	const TArray<FVector2D>& InteriorVerts,
	const TArray<FInteriorFloorInput>& Floors,
	double WallThickness,
	int32 Seed,
	TArray<FFloorSubdivision>& Out
)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("SubdivideFloors");
	Out.Reset();
	if (InteriorVerts.Num() < 3 || Floors.IsEmpty()) return;

	TArray<FVector2D> RootPoly;
	RootPoly.Reserve(InteriorVerts.Num());
	for (const FVector2D& V : InteriorVerts)
		if (RootPoly.IsEmpty() || FVector2D::DistSquared(RootPoly.Last(), V) >= 0.25) RootPoly.Add(V);
	if (RootPoly.Num() >= 2 && FVector2D::DistSquared(RootPoly[0], RootPoly.Last()) < 0.25) RootPoly.Pop();
	if (RootPoly.Num() < 3) return;

	const FPolygon2d Poly2D(RootPoly);
	if (Poly2D.IsClockwise()) return;
	const double FloorAreaSqM = FMath::Abs(Poly2D.Area()) / 10000.0;
	if (FloorAreaSqM < 2.0) return;

	FRandomStream Random(Seed);
	const int32 NumFloors = Floors.Num();
	const double EffectiveWallThick = FMath::Max(2.0, WallThickness);
	const double HalfWallThick = EffectiveWallThick * 0.5;
	Out.SetNum(NumFloors);

	for (int32 f = 0; f < NumFloors; f++)
	{
		const FInteriorFloorInput& Floor = Floors[f];
		const TArray<FPreparedRoomRequirement>& Rooms = Floor.Rooms;
		TArray<int32> Active;
		for (int32 r = 0; r < Rooms.Num(); r++)
		{
			const FPreparedRoomRequirement& Req = Rooms[r];
			if (Req.MaxCount == 0 || Req.MinArea <= 0.0) continue;
			Active.Add(r);
		}
		if (Active.IsEmpty()) continue;

		TArray<int32> Counts;
		Counts.Init(0, Active.Num());
		double UsedMin = 0.0;
		for (int32 a = 0; a < Active.Num(); a++)
		{
			const FPreparedRoomRequirement& Req = Rooms[Active[a]];
			for (int32 c = 0; c < Req.MinCount; c++)
				if (UsedMin + Req.MinArea <= FloorAreaSqM || UsedMin == 0.0) { Counts[a]++; UsedMin += Req.MinArea; }
		}

		while (true)
		{
			TArray<int32> Eligible;
			double TotalWeight = 0.0;
			for (int32 a = 0; a < Active.Num(); a++)
			{
				const FPreparedRoomRequirement& Req = Rooms[Active[a]];
				if (Req.Weight <= 0.0 || (Req.MaxCount >= 0 && Counts[a] >= Req.MaxCount)) continue;
				if (UsedMin + Req.MinArea > FloorAreaSqM && UsedMin > 0.0) continue;
				Eligible.Add(a);
				TotalWeight += Req.Weight;
			}
			if (Eligible.IsEmpty() || TotalWeight <= 0.0) break;

			double Roll = Random.FRand() * TotalWeight;
			int32 Chosen = Eligible.Last();
			for (const int32 a : Eligible)
			{
				Roll -= Rooms[Active[a]].Weight;
				if (Roll <= 0.0) { Chosen = a; break; }
			}
			Counts[Chosen]++;
			UsedMin += Rooms[Active[Chosen]].MinArea;
			if (UsedMin >= FloorAreaSqM) break;
		}

		TArray<FRoomSlot> Slots;
		TMap<int32, const FPreparedRoomRequirement*> PresetToReq;
		for (int32 a = 0; a < Active.Num(); a++)
		{
			const FPreparedRoomRequirement& Req = Rooms[Active[a]];
			const int32 PresetIdx = Req.PresetIndex != INDEX_NONE ? Req.PresetIndex : Active[a];
			if (const FPreparedRoomRequirement* Existing = PresetToReq.FindRef(PresetIdx))
			{
				if (BetterDoorCandidate(Req.DoorProbability, Req.DoorWidth, Existing->DoorProbability, Existing->DoorWidth))
				{
					PresetToReq.Add(PresetIdx, &Req);
				}
			}
			else
			{
				PresetToReq.Add(PresetIdx, &Req);
			}
			for (int32 c = 0; c < Counts[a]; c++)
			{
				Slots.Add({ PresetIdx, Req.MinArea, Req.MaxArea, Req.MinArea, Req.DoorWidth, Req.DoorHeight, Req.DoorProbability });
			}
		}
		if (Slots.IsEmpty()) continue;

		double Leftover = FMath::Max(0.0, FloorAreaSqM - UsedMin);
		for (int32 Iter = 0; Iter < 4 && Leftover > 0.01; Iter++)
		{
			double FlexWeight = 0.0;
			for (const FRoomSlot& S : Slots)
				if (S.MaxA <= 0.0 || S.TargetA < S.MaxA - 0.01) FlexWeight += S.MinA;
			if (FlexWeight <= 0.0) break;

			double Consumed = 0.0;
			for (FRoomSlot& S : Slots)
			{
				if (S.MaxA > 0.0 && S.TargetA >= S.MaxA - 0.01) continue;
				double Add = Leftover * (S.MinA / FlexWeight);
				if (S.MaxA > 0.0 && S.TargetA + Add > S.MaxA) Add = S.MaxA - S.TargetA;
				S.TargetA += Add;
				Consumed += Add;
			}
			Leftover -= Consumed;
			if (Consumed <= 0.01) break;
		}
		if (Leftover > 0.01)
		{
			double CurSum = 0.0;
			for (const FRoomSlot& S : Slots) CurSum += S.TargetA;
			if (CurSum > 0.0)
				for (FRoomSlot& S : Slots) S.TargetA *= (FloorAreaSqM / CurSum);
		}

		ShuffleArray(Slots, Random);
		Slots.StableSort([](const FRoomSlot& L, const FRoomSlot& R) { return L.TargetA > R.TargetA + 0.05; });

		TArray<FPolygon2d> Keepouts = Floor.Keepouts;
		Subdivide(RootPoly, Slots, EffectiveWallThick, Floor.Windows, Keepouts, Out[f]);
		if (Out[f].Walls.IsEmpty() || Out[f].Cells.Num() < 2) continue;

		TArray<FPolygon2d> CellPolys;
		CellPolys.Reserve(Out[f].Cells.Num());
		for (const FSubdividedRoomCell& Cell : Out[f].Cells) CellPolys.Emplace(Cell.Polygon);

		const auto FindCellAt = [&](const FVector2D& Pt) -> int32
		{
			for (int32 c = 0; c < CellPolys.Num(); c++)
			{
				if (CellPolys[c].Contains(Pt)) return Out[f].Cells[c].RoomIndex;
			}
			return INDEX_NONE;
		};

		for (FInteriorPartitionWall& W : Out[f].Walls)
		{
			if (W.DoorDist < 0.0) continue;
			const double Len = FVector2D::Distance(W.Start, W.End);
			if (Len <= 2.0) continue;
			const FVector2D Dir = (W.End - W.Start) / Len;
			const FVector2D Normal(-Dir.Y, Dir.X);
			const FVector2D DoorCenter = W.Start + Dir * W.DoorDist;
			const int32 RPos = FindCellAt(DoorCenter + Normal * 2.0);
			const int32 RNeg = FindCellAt(DoorCenter - Normal * 2.0);
			const FPreparedRoomRequirement* ReqPos = RPos != INDEX_NONE ? PresetToReq.FindRef(RPos) : nullptr;
			const FPreparedRoomRequirement* ReqNeg = RNeg != INDEX_NONE ? PresetToReq.FindRef(RNeg) : nullptr;
			bool bPosWins = true;
			const FPreparedRoomRequirement* Win = ReqPos;
			if (ReqPos && ReqNeg)
			{
				bPosWins = !BetterDoorCandidate(ReqNeg->DoorProbability, ReqNeg->DoorWidth, ReqPos->DoorProbability, ReqPos->DoorWidth);
				Win = bPosWins ? ReqPos : ReqNeg;
			}
			else if (ReqNeg)
			{
				bPosWins = false;
				Win = ReqNeg;
			}
			if (!Win) continue;

			W.DoorWidth = FMath::Clamp(FMath::Min(Win->DoorWidth, W.DoorWidth), 50.0, FMath::Max(50.0, Len - EffectiveWallThick - 16.0));
			W.DoorHeight = FMath::Max(100.0, Win->DoorHeight);
			W.DoorPresetIndex = Win->PresetIndex;
			const float Prob = FMath::Clamp(Win->DoorProbability, 0.f, 1.f);
			W.bSpawnDoor = Prob > 0.f && Random.FRand() <= Prob;
			W.bHasDoorAttachments = W.bSpawnDoor && Win->bHasDoorAttachments;
			if (!bPosWins)
			{
				Swap(W.Start, W.End);
				W.DoorDist = Len - W.DoorDist;
			}
		}

		TMap<FIntPoint, float> PairChance;
		for (const int32 r : Active)
		{
			const FPreparedRoomRequirement& Req = Rooms[r];
			const int32 A = Req.PresetIndex != INDEX_NONE ? Req.PresetIndex : r;
			for (const int32 B : Req.NoWallPresetIndices)
			{
				if (B == INDEX_NONE) continue;
				const FIntPoint Key(FMath::Min(A, B), FMath::Max(A, B));
				float& Chance = PairChance.FindOrAdd(Key, 0.f);
				Chance = FMath::Max(Chance, FMath::Clamp(Req.NoWallChance, 0.f, 1.f));
			}
		}
		if (PairChance.IsEmpty()) continue;

		TSet<FIntPoint> OpenPairs;
		for (const TPair<FIntPoint, float>& Pair : PairChance)
		{
			if (Pair.Value > 0.f && Random.FRand() <= Pair.Value) OpenPairs.Add(Pair.Key);
		}
		if (OpenPairs.IsEmpty()) continue;

		TArray<FInteriorPartitionWall> KeptWalls;
		KeptWalls.Reserve(Out[f].Walls.Num());
		for (const FInteriorPartitionWall& W : Out[f].Walls)
		{
			const double Len = FVector2D::Distance(W.Start, W.End);
			if (Len <= 2.0) continue;
			const FVector2D Dir = (W.End - W.Start) / Len;
			const FVector2D Normal(-Dir.Y, Dir.X);

			TArray<double> Splits = { 0.0, Len };
			for (const FSubdividedRoomCell& Cell : Out[f].Cells)
			{
				for (const FVector2D& V : Cell.Polygon)
				{
					if (FMath::Abs(FVector2D::DotProduct(V - W.Start, Normal)) >= 1.5) continue;
					const double T = FVector2D::DotProduct(V - W.Start, Dir);
					if (T > 1.0 && T < Len - 1.0) Splits.Add(T);
				}
			}
			Splits.Sort();
			TArray<double> UniqueSplits;
			UniqueSplits.Reserve(Splits.Num());
			for (const double T : Splits)
			{
				if (UniqueSplits.IsEmpty() || T - UniqueSplits.Last() > 1.0) UniqueSplits.Add(T);
			}
			if (UniqueSplits.Last() < Len - 1.0) UniqueSplits.Add(Len);
			else UniqueSplits.Last() = Len;

			struct FWallSpan { double S0; double S1; bool bOpen; };
			TArray<FWallSpan> Spans;
			for (int32 k = 0; k + 1 < UniqueSplits.Num(); k++)
			{
				const double S0 = UniqueSplits[k];
				const double S1 = UniqueSplits[k + 1];
				const FVector2D Mid = W.Start + Dir * ((S0 + S1) * 0.5);
				const int32 RPos = FindCellAt(Mid + Normal * 2.0);
				const int32 RNeg = FindCellAt(Mid - Normal * 2.0);
				const bool bOpen = RPos != INDEX_NONE && RNeg != INDEX_NONE &&
					OpenPairs.Contains(FIntPoint(FMath::Min(RPos, RNeg), FMath::Max(RPos, RNeg)));
				if (!Spans.IsEmpty() && Spans.Last().bOpen == bOpen) Spans.Last().S1 = S1;
				else Spans.Add({ S0, S1, bOpen });
			}

			bool bDroppedAny = false;
			for (FWallSpan& Span : Spans)
			{
				if (Span.bOpen && Span.S1 - Span.S0 >= InteriorDoorWidthCm) bDroppedAny = true;
				else Span.bOpen = false;
			}
			if (!bDroppedAny)
			{
				KeptWalls.Add(W);
				continue;
			}

			TArray<FWallSpan> Closed;
			for (const FWallSpan& Span : Spans)
			{
				if (Span.bOpen) continue;
				if (!Closed.IsEmpty() && FMath::IsNearlyEqual(Closed.Last().S1, Span.S0, 1.0)) Closed.Last().S1 = Span.S1;
				else Closed.Add(Span);
			}
			const double DoorMargin = W.DoorWidth * 0.5 + HalfWallThick + 2.0;
			for (const FWallSpan& Span : Closed)
			{
				const double S0 = Span.S0 > 1.0 ? FMath::Max(0.0, Span.S0 - HalfWallThick) : 0.0;
				const double S1 = Span.S1 < Len - 1.0 ? FMath::Min(Len, Span.S1 + HalfWallThick) : Len;
				const double KeptDoor = (W.DoorDist >= 0.0 && W.DoorDist - Span.S0 > DoorMargin && Span.S1 - W.DoorDist > DoorMargin)
					? (W.DoorDist - S0)
					: -1.0;
				if (S1 - S0 > 2.0)
				{
					KeptWalls.Add({
						W.Start + Dir * S0,
						W.Start + Dir * S1,
						KeptDoor,
						W.DoorWidth,
						W.DoorHeight,
						KeptDoor >= 0.0 ? W.DoorPresetIndex : INDEX_NONE,
						KeptDoor >= 0.0 && W.bSpawnDoor,
						KeptDoor >= 0.0 && W.bHasDoorAttachments
					});
				}
			}
		}
		Out[f].Walls = MoveTemp(KeptWalls);
	}
}

void BuildingInterior::BuildInteriorPlacements(const TArray<FVector2D>& InteriorVerts, const FInteriorPlanInput& Input, TArray<FInteriorPlacement>& OutPlacements)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("BuildInteriorPlacements");
	OutPlacements.Reset();
	if (InteriorVerts.Num() < 3 || !Input.HasAnyRules() || Input.Floors.IsEmpty()) return;

	FRandomStream Random(Input.RandomSeed);
	TMap<FName, int32> BuildingTagCounts;
	TMap<const FResolvedInteriorRule*, int32> BuildingRuleCounts;

	FName PreferredStyle = NAME_None;
	for (const TArray<FResolvedInteriorRule>& Group : Input.RoomRules)
	{
		if (!PreferredStyle.IsNone()) break;
		TArray<FName> Styles;
		for (const FResolvedInteriorRule& Item : Group)
			if (!Item.Rule.Style.IsNone()) Styles.AddUnique(Item.Rule.Style);
		if (!Styles.IsEmpty()) PreferredStyle = Styles[Random.RandRange(0, Styles.Num() - 1)];
	}

	const double PartHalfThick = FMath::Max(0.0, Input.PartitionHalfThickness);

	for (int32 f = 0; f < Input.Floors.Num(); f++)
	{
		if (!Input.Subdivisions.IsValidIndex(f) || Input.Subdivisions[f].Cells.IsEmpty()) continue;
		const FFloorSubdivision& Sub = Input.Subdivisions[f];

		FInteriorFloorInput CellFloor = Input.Floors[f];
		TArray<FPolygon2d> WallBoxes;
		WallBoxes.Reserve(Sub.Walls.Num());
		for (const FInteriorPartitionWall& W : Sub.Walls)
		{
			const FVector2D Edge = W.End - W.Start;
			const double Len = Edge.Size();
			if (Len < 2.0) continue;
			const double Yaw = FMath::RadiansToDegrees(FMath::Atan2(Edge.Y, Edge.X));
			WallBoxes.Add(MakeOrientedRect((W.Start + W.End) * 0.5, Yaw, FMath::Max(1.0, Len * 0.5 - 1.0), PartHalfThick));
			if (W.DoorDist >= 0.0) CellFloor.Keepouts.Add(MakeDoorKeepout(W.Start, W.End, W.DoorDist, W.DoorWidth));
		}

		TArray<FPolygon2d> FloorOccupied = WallBoxes;
		TArray<FPlacedInterior> FloorPlaced;

		for (const FSubdividedRoomCell& Cell : Sub.Cells)
		{
			if (Cell.Polygon.Num() < 3 || !Input.RoomRules.IsValidIndex(Cell.RoomIndex)) continue;
			const TArray<FResolvedInteriorRule>& Group = Input.RoomRules[Cell.RoomIndex];
			if (Group.IsEmpty()) continue;

			const FPolygon2d Poly(Cell.Polygon);
			const FAxisAlignedBox2d PolyBounds = Poly.Bounds();
			if (PolyBounds.Width() < MinRoomSpanCm || PolyBounds.Height() < MinRoomSpanCm) continue;

			FVector2D LongAxis, ShortAxis;
			double LongSpan = 0.0, ShortSpan = 0.0;
			FacadeOBB(Cell.Polygon, LongAxis, ShortAxis, LongSpan, ShortSpan);
			if (ShortSpan < MinRoomSpanCm) continue;

			TArray<FName> Styles;
			for (const FResolvedInteriorRule& Item : Group)
				if (!Item.Rule.Style.IsNone()) Styles.AddUnique(Item.Rule.Style);
			const FName Style = Styles.IsEmpty() ? NAME_None
				: ((!PreferredStyle.IsNone() && Styles.Contains(PreferredStyle)) ? PreferredStyle : Styles[Random.RandRange(0, Styles.Num() - 1)]);

			TArray<const FResolvedInteriorRule*> ActiveRules;
			ActiveRules.Reserve(Group.Num());
			TArray<FName> FloorStyles;
			for (const FResolvedInteriorRule& Item : Group)
			{
				if (!Item.Rule.Style.IsNone() && Item.Rule.Style != Style) continue;
				ActiveRules.Add(&Item);
				if (!Item.Rule.FloorStyle.IsNone()) FloorStyles.AddUnique(Item.Rule.FloorStyle);
			}
			if (ActiveRules.IsEmpty()) continue;
			const FName ChosenFloorStyle = FloorStyles.IsEmpty() ? NAME_None : FloorStyles[Random.RandRange(0, FloorStyles.Num() - 1)];

			const double BaseYawDeg = FMath::RadiansToDegrees(FMath::Atan2(LongAxis.Y, LongAxis.X));
			const double AreaSqM = FMath::Abs(Poly.Area()) / 10000.0;
			const int32 CellPlacedStart = FloorPlaced.Num();
			TArray<FPolygon2d> WallOccupied, RugOccupied, CeilingOccupied;
			FFloorPlacementContext Ctx{
				InteriorVerts, Poly, PolyBounds, CellFloor, Sub.Walls.IsEmpty() ? nullptr : &Sub.Walls, PartHalfThick,
				BaseYawDeg, AreaSqM, CellPlacedStart, Random, FloorOccupied, WallOccupied, RugOccupied, CeilingOccupied, FloorPlaced, OutPlacements
			};

			for (const FResolvedInteriorRule* ItemPtr : ActiveRules)
			{
				const FResolvedInteriorRule& Item = *ItemPtr;
				if (Item.Variants.IsEmpty()) continue;
				if (!Item.Rule.FloorStyle.IsNone() && Item.Rule.FloorStyle != ChosenFloorStyle) continue;
				int32 MinC = FMath::Max(0, Item.Rule.MinCount);
				int32 MaxC = FMath::Max(MinC, Item.Rule.MaxCount);
				int32 BuildingRemaining = 0;
				if (Item.Rule.MaxCountPerBuilding > 0)
				{
					const int32 Used = !Item.Rule.Tag.IsNone() ? BuildingTagCounts.FindRef(Item.Rule.Tag) : BuildingRuleCounts.FindRef(ItemPtr);
					BuildingRemaining = Item.Rule.MaxCountPerBuilding - Used;
					if (BuildingRemaining <= 0) continue;
					MaxC = FMath::Min(MaxC, BuildingRemaining);
					MinC = FMath::Min(MinC, MaxC);
				}

				const int32 PlacementsBefore = OutPlacements.Num();
				switch (Item.Rule.Placement)
				{
					case EInteriorPlacement::AgainstWall: PlaceAgainstWall(Item, MinC, MaxC, Ctx); break;
					case EInteriorPlacement::OnFloor: PlaceOnFloor(Item, MinC, MaxC, Ctx); break;
					case EInteriorPlacement::OnCeiling: if (CellFloor.bHasCeiling) PlaceOnCeiling(Item, MinC, MaxC, Ctx); break;
					case EInteriorPlacement::RelativeToObject: PlaceRelativeToObject(Item, MinC, MaxC, BuildingRemaining, Ctx); break;
				}
				const int32 Added = OutPlacements.Num() - PlacementsBefore;
				if (Added > 0)
				{
					if (!Item.Rule.Tag.IsNone()) BuildingTagCounts.FindOrAdd(Item.Rule.Tag) += Added;
					BuildingRuleCounts.FindOrAdd(ItemPtr) += Added;
				}
			}
		}
	}
}

namespace
{
	constexpr float InteriorStreamingIntervalSeconds = 0.25f;
	constexpr int32 MaxConcurrentInteriorMaterializations = 2;
	constexpr int32 MaxInteriorDespawnsPerTick = 2;

	bool GetInteriorViewLocation(const UWorld* World, FVector& OutLocation)
	{
		if (!World) return false;
		for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
		{
			if (const APlayerController* PC = It->Get(); IsValid(PC))
			{
				FRotator UnusedRotation;
				PC->GetPlayerViewPoint(OutLocation, UnusedRotation);
				return true;
			}
		}
		return false;
	}
}

bool UBuildingInteriorSubsystem::ShouldCreateSubsystem(UObject* Outer) const
{
	const UWorld* World = Cast<UWorld>(Outer);
	return Super::ShouldCreateSubsystem(Outer) && World && World->IsGameWorld();
}

void UBuildingInteriorSubsystem::Deinitialize()
{
	StopStreaming();
	Super::Deinitialize();
}

void UBuildingInteriorSubsystem::StopStreaming()
{
	if (UWorld* World = GetWorld())
	{
		World->GetTimerManager().ClearTimer(StreamingTimer);
	}
	TrackedBuildings.Reset();
}

void UBuildingInteriorSubsystem::RegisterBuilding(ABuilding* Building)
{
	UWorld* World = GetWorld();
	if (!IsValid(World) || !World->IsGameWorld() || World->bIsTearingDown) return;
	if (!IsValid(Building) || Building->IsActorBeingDestroyed()) return;
	if (Building->GetInteriorState() == EBuildingInteriorState::None || Building->GetInteriorSpawnDistance() <= 0 || Building->IsInteriorLocked()) return;

	const int32 SpawnDist = Building->GetInteriorSpawnDistance();
	const int32 DespawnDist = Building->GetInteriorDespawnDistance();
	const int32 EffectiveDespawnDist = DespawnDist > 0 ? FMath::Max(DespawnDist, SpawnDist) : 0;
	TrackedBuildings.Add(Building, {
		Building->GetActorLocation(),
		Building->GetInteriorBounds(),
		FMath::Square(static_cast<double>(SpawnDist)),
		EffectiveDespawnDist > 0 ? FMath::Square(static_cast<double>(EffectiveDespawnDist)) : 0.0
	});

	FTimerManager& Timers = World->GetTimerManager();
	if (!Timers.IsTimerActive(StreamingTimer))
	{
		Timers.SetTimer(StreamingTimer, this, &UBuildingInteriorSubsystem::UpdateStreaming, InteriorStreamingIntervalSeconds, true);
	}
}

void UBuildingInteriorSubsystem::UpdateStreaming()
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("UpdateInteriorStreaming");
	UWorld* World = GetWorld();
	if (!IsValid(World) || World->bIsTearingDown || TrackedBuildings.IsEmpty())
	{
		StopStreaming();
		return;
	}

	FVector ViewLocation;
	if (!GetInteriorViewLocation(World, ViewLocation)) return;

	int32 ActiveMaterializing = 0;
	TArray<TPair<double, ABuilding*>> ToMaterialize;
	TArray<TPair<double, ABuilding*>> ToDespawn;

	for (auto It = TrackedBuildings.CreateIterator(); It; ++It)
	{
		ABuilding* Building = It.Key().Get();
		if (!IsValid(Building) || Building->IsActorBeingDestroyed())
		{
			It.RemoveCurrent();
			continue;
		}

		const EBuildingInteriorState State = Building->GetInteriorState();
		if (State == EBuildingInteriorState::None || (State == EBuildingInteriorState::Materialized && Building->IsInteriorLocked()))
		{
			It.RemoveCurrent();
			continue;
		}

		FTrackedBuilding& Entry = It.Value();
		const FVector CurrentLoc = Building->GetActorLocation();
		if (!CurrentLoc.Equals(Entry.CachedActorLocation, 1.0))
		{
			Entry.CachedActorLocation = CurrentLoc;
			Entry.Bounds = Building->GetInteriorBounds();
		}

		const double DistSq = Entry.Bounds.ComputeSquaredDistanceToPoint(ViewLocation);
		if (State == EBuildingInteriorState::Deferred)
		{
			if (DistSq <= Entry.SpawnDistSq)
			{
				ToMaterialize.Emplace(DistSq, Building);
			}
		}
		else
		{
			if (State == EBuildingInteriorState::Materializing) ActiveMaterializing++;
			if (Entry.DespawnDistSq > 0.0 && !Building->IsInteriorLocked() && DistSq > Entry.DespawnDistSq)
			{
				ToDespawn.Emplace(DistSq, Building);
			}
		}
	}

	if (!ToDespawn.IsEmpty())
	{
		ToDespawn.Sort([](const TPair<double, ABuilding*>& A, const TPair<double, ABuilding*>& B) { return A.Key > B.Key; });
		int32 DespawnedCount = 0;
		for (const TPair<double, ABuilding*>& Entry : ToDespawn)
		{
			if (DespawnedCount >= MaxInteriorDespawnsPerTick) break;
			const bool bWasMaterializing = Entry.Value->GetInteriorState() == EBuildingInteriorState::Materializing;
			if (Entry.Value->DespawnInteriors())
			{
				DespawnedCount++;
				if (bWasMaterializing && ActiveMaterializing > 0) ActiveMaterializing--;
			}
		}
	}

	if (!ToMaterialize.IsEmpty() && ActiveMaterializing < MaxConcurrentInteriorMaterializations)
	{
		ToMaterialize.Sort([](const TPair<double, ABuilding*>& A, const TPair<double, ABuilding*>& B) { return A.Key < B.Key; });
		for (const TPair<double, ABuilding*>& Entry : ToMaterialize)
		{
			if (ActiveMaterializing >= MaxConcurrentInteriorMaterializations) break;
			if (Entry.Value->RequestMaterializeInteriors(false))
			{
				ActiveMaterializing++;
			}
		}
	}

	if (TrackedBuildings.IsEmpty())
	{
		StopStreaming();
	}
}

void UInteriorPreset::CollectInteriorObjects(TArray<FInteriorObject>& Out) const
{
	Out.Reserve(Out.Num() + InteriorObjects.Num());
	for (FInteriorObject Obj : InteriorObjects)
	{
		if (Obj.Style.IsNone() && !DefaultStyle.IsNone()) Obj.Style = DefaultStyle;
		if (Obj.FloorStyle.IsNone() && !DefaultFloorStyle.IsNone()) Obj.FloorStyle = DefaultFloorStyle;
		Out.Add(MoveTemp(Obj));
	}
}
