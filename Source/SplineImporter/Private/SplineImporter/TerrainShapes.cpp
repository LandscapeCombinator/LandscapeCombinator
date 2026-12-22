// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#include "SplineImporter/TerrainShapes.h"
#include "SplineImporter/LogSplineImporter.h"
#include "GDALInterface/GDALInterface.h"
#include "OSMUserData/OSMUserData.h"
#include "ConcurrencyHelpers/Concurrency.h"

namespace
{
	constexpr double MetersPerDegree = 111320;
}

void ATerrainShapes::GetTerrainShapes(const FBox2D& BoundsWGS84, TArray<FLCTerrainShape>& OutShapes)
{
	for (int32 Index = 0; Index < Shapes.Num(); Index++)
	{
		const FLCTerrainShape& Stored = Shapes[Index];
		if (Stored.Rings.IsEmpty()) continue;
		const FBox2D ShapeBounds = Stored.BoundsWGS84.bIsValid ? Stored.BoundsWGS84 : FBox2D(Stored.Rings[0].Points);
		if (!ShapeBounds.Intersect(BoundsWGS84)) continue;
		FLCTerrainShape& Shape = OutShapes.Add_GetRef(Stored);
		Shape.Source = this;
		Shape.SourceIndex = Index;
		Shape.SourceEpoch = CleanupEpoch;
		Shape.bInsideOnly = bAreas && bInsideOnly;
		Shape.Width = (bEndpointsOnly || Shape.bInsideOnly) ? 0 : FMath::Max(Shape.Width, Width);
		Shape.Falloff = Falloff;
		Shape.Smoothing = Smoothing;
		Shape.Offset = Offset;
		Shape.Blend = Blend;
		if (!bLearnHeights)
		{
			Shape.bHasLevel = false;
			Shape.CellSize = FVector2D::ZeroVector;
			Shape.CellHeights.Reset();
			for (FLCTerrainRing& Ring : Shape.Rings) Ring.Heights.Init(NAN, Ring.Points.Num());
		}
	}
}

void ATerrainShapes::LearnHeights(const FLCTerrainShape& Shape)
{
	if (!bLearnHeights || Shape.SourceEpoch != CleanupEpoch || !Shapes.IsValidIndex(Shape.SourceIndex)) return;

	FLCTerrainShape& Stored = Shapes[Shape.SourceIndex];
	bool bLearned = false;
	if (Shape.bHasLevel && !Stored.bHasLevel)
	{
		Stored.bHasLevel = true;
		Stored.Level = Shape.Level;
		bLearned = true;
	}
	if (Shape.CellSize.X > 0 && Shape.CellSize.Y > 0 && !Shape.CellHeights.IsEmpty())
	{
		if (Stored.CellSize.X <= 0 || Stored.CellSize.Y <= 0) Stored.CellSize = Shape.CellSize;
		if (Stored.CellSize == Shape.CellSize)
		{
			for (const TPair<FIntPoint, double>& Pair : Shape.CellHeights)
			{
				if (!Stored.CellHeights.Contains(Pair.Key))
				{
					Stored.CellHeights.Add(Pair.Key, Pair.Value);
					bLearned = true;
				}
			}
		}
	}
	for (int32 Ring = 0; Ring < FMath::Min(Stored.Rings.Num(), Shape.Rings.Num()); Ring++)
	{
		TArray<double>& Heights = Stored.Rings[Ring].Heights;
		const TArray<double>& NewHeights = Shape.Rings[Ring].Heights;
		for (int32 i = 0; i < FMath::Min(Heights.Num(), NewHeights.Num()); i++)
		{
			if (!FMath::IsNaN(Heights[i]) || FMath::IsNaN(NewHeights[i])) continue;
			Heights[i] = NewHeights[i];
			bLearned = true;
		}
	}
	if (bLearned)
	{
		Modify();
		Stored.Revision = FMath::Max(Stored.Revision, NextRevision) + 1;
		NextRevision = Stored.Revision;
	}
}

FLCTerrainRing ATerrainShapes::MakeRing(const TArray<OGRPoint>& Points) const
{
	FLCTerrainRing Ring;
	const double MaxLength = bAreas ? 0 : Smoothing / 4;
	for (const OGRPoint& Point : Points)
	{
		const FVector2D End(Point.getX(), Point.getY());
		if (MaxLength > 0 && !Ring.Points.IsEmpty())
		{
			const FVector2D Start = Ring.Points.Last();
			const FVector2D Scale(MetersPerDegree * FMath::Cos(FMath::DegreesToRadians(End.Y)), MetersPerDegree);
			const int32 Parts = FMath::CeilToInt32(((End - Start) * Scale).Size() / MaxLength);
			for (int32 Part = 1; Part < Parts; Part++) Ring.Points.Add(FMath::Lerp(Start, End, double(Part) / Parts));
		}
		Ring.Points.Add(End);
	}
	if (bAreas && Ring.Points.Num() > 1 && Ring.Points[0] == Ring.Points.Last()) Ring.Points.Pop();
	Ring.Heights.Init(NAN, Ring.Points.Num());
	return Ring;
}

FLCTerrainRing ATerrainShapes::MakePadRing(const OGRPoint& Center, double RadiusMeters) const
{
	FLCTerrainRing Ring;
	const double Lon = Center.getX();
	const double Lat = Center.getY();
	const double ScaleY = MetersPerDegree;
	const double ScaleX = FMath::Max(MetersPerDegree * FMath::Cos(FMath::DegreesToRadians(Lat)), 1.0);
	constexpr int32 PadSides = 8;
	for (int32 i = 0; i < PadSides; i++)
	{
		const double Angle = 2.0 * UE_DOUBLE_PI * i / PadSides;
		Ring.Points.Add(FVector2D(Lon + FMath::Cos(Angle) * RadiusMeters / ScaleX, Lat + FMath::Sin(Angle) * RadiusMeters / ScaleY));
	}
	Ring.Heights.Init(NAN, Ring.Points.Num());
	return Ring;
}

bool ATerrainShapes::OnGenerate(FName SpawnedActorsPathOverride, bool bIsUserInitiated)
{
	TWeakObjectPtr<ATerrainShapes> WeakThis(this);
	TSet<FString> LocalHandledFeatures;
	uint64 StartEpoch = 0;
	if (!Concurrency::RunOnGameThreadAndWait([WeakThis, &LocalHandledFeatures, &StartEpoch]() {
		if (!WeakThis.IsValid()) return false;
		LocalHandledFeatures = WeakThis->AlreadyHandledFeatures;
		StartEpoch = WeakThis->CleanupEpoch;
		return true;
	})) return false;

	GDALDataset* Dataset = LoadGDALDataset(bIsUserInitiated);
	if (!Dataset) return false;

	const bool bLocalFile = Source == EVectorSource::LocalFile;
	double CropBounds[4] = { 0, 0, 0, 0 };
	const bool bCrop = bLocalFile && GetLocalFileCropBounds(CropBounds);
	TArray<FPointList> PointLists = GDALInterface::GetPointLists(Dataset, LocalHandledFeatures, false, bLocalFile, bCrop ? CropBounds : nullptr, !bAreas, nullptr, bAreas);
	GDALClose(Dataset);

	TArray<FLCTerrainShape> NewShapes;
	FString LastPolygon;
	for (const FPointList& PointList : PointLists)
	{
		if (PointList.Points.IsEmpty()) continue;

		if (bEndpointsOnly && !bAreas)
		{
			const double Radius = FMath::Max(Width * 0.5, 1.0);
			auto AddPad = [&](const OGRPoint& Endpoint)
			{
				FLCTerrainShape& Pad = NewShapes.AddDefaulted_GetRef();
				Pad.Rings.Add(MakePadRing(Endpoint, Radius));
				Pad.BoundsWGS84 = FBox2D(Pad.Rings[0].Points);
				Pad.Fields = PointList.Fields;
				Pad.bArea = true;
			};
			AddPad(PointList.Points[0]);
			if (PointList.Points.Num() >= 2)
			{
				const OGRPoint& First = PointList.Points[0];
				const OGRPoint& Last = PointList.Points.Last();
				if (First.getX() != Last.getX() || First.getY() != Last.getY()) AddPad(Last);
			}
			continue;
		}

		const FString* Polygon = PointList.Fields.Find(UOSMUserData::PolygonField);
		const FString* Ring = PointList.Fields.Find(UOSMUserData::RingField);
		if (Ring && *Ring == UOSMUserData::RingInner)
		{
			if (Polygon && *Polygon == LastPolygon && !NewShapes.IsEmpty()) NewShapes.Last().Rings.Add(MakeRing(PointList.Points));
			continue;
		}

		FLCTerrainRing OuterRing = MakeRing(PointList.Points);
		if (OuterRing.Points.IsEmpty()) continue;
		FLCTerrainShape& Shape = NewShapes.AddDefaulted_GetRef();
		Shape.BoundsWGS84 = FBox2D(OuterRing.Points);
		Shape.Rings.Add(MoveTemp(OuterRing));
		Shape.Fields = PointList.Fields;
		Shape.bArea = bAreas;
		if (const FString* FeatureWidth = PointList.Fields.Find(TEXT("width")); FeatureWidth && !bAreas) Shape.Width = UOSMUserData::ParseMeters(*FeatureWidth).Get(0);
		if (const FString* Elevation = PointList.Fields.Find(TEXT("ele")); Elevation && bAreas && Smoothing <= 0)
		{
			const TOptional<double> Level = UOSMUserData::ParseMeters(*Elevation);
			Shape.bHasFallbackLevel = Level.IsSet();
			Shape.FallbackLevel = Level.Get(0);
		}
		LastPolygon = Polygon ? *Polygon : FString();
	}

	return Concurrency::RunOnGameThreadAndWait([WeakThis, StartEpoch, &LocalHandledFeatures, &NewShapes]() {
		if (!WeakThis.IsValid() || WeakThis->CleanupEpoch != StartEpoch) return false;
		WeakThis->Modify();
		WeakThis->AlreadyHandledFeatures.Append(LocalHandledFeatures);
		WeakThis->Shapes.Append(MoveTemp(NewShapes));
		UE_LOG(LogSplineImporter, Log, TEXT("%s: %d terrain shapes"), *WeakThis->GetActorNameOrLabel(), WeakThis->Shapes.Num());
		return true;
	});
}

bool ATerrainShapes::Cleanup_Implementation(bool bSkipPrompt)
{
	ResetCancelIfIdle();
	TWeakObjectPtr<ATerrainShapes> WeakThis(this);
	return Concurrency::RunOnGameThreadAndWait([WeakThis, bSkipPrompt]() {
		if (!WeakThis.IsValid() || !WeakThis->DeleteGeneratedObjects_GameThread(bSkipPrompt)) return false;
		for (const FLCTerrainShape& Shape : WeakThis->Shapes) WeakThis->NextRevision = FMath::Max(WeakThis->NextRevision, Shape.Revision);
		WeakThis->CleanupEpoch++;
		WeakThis->Shapes.Empty();
		WeakThis->AlreadyHandledFeatures.Empty();
		return true;
	});
}

#if WITH_EDITOR

void ATerrainShapes::PostEditChangeProperty(FPropertyChangedEvent& Event)
{
	if (Event.Property)
	{
		const FName PropName = Event.Property->GetFName();
		if (PropName == GET_MEMBER_NAME_CHECKED(ATerrainShapes, bAreas)) SetOverpassShortQuery();
		else if ((PropName == GET_MEMBER_NAME_CHECKED(ATerrainShapes, bLearnHeights) && !bLearnHeights)
			|| PropName == GET_MEMBER_NAME_CHECKED(ATerrainShapes, Smoothing))
		{
			for (FLCTerrainShape& Shape : Shapes)
			{
				NextRevision = FMath::Max(NextRevision, Shape.Revision);
				Shape.Revision = 0;
				Shape.bHasLevel = false;
				Shape.CellSize = FVector2D::ZeroVector;
				Shape.CellHeights.Reset();
				for (FLCTerrainRing& Ring : Shape.Rings) Ring.Heights.Init(NAN, Ring.Points.Num());
			}
		}
	}
	Super::PostEditChangeProperty(Event);
}

#endif
