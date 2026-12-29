// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#include "StraightSkeletonFunctionLibrary.h"
// #include "../ThirdParty/StraightSkeleton/StraightSkeleton/Vector2d.h"
#include "../ThirdParty/StraightSkeleton/StraightSkeleton/SkeletonBuilder.h"
// #include "StraightSkeletonBuilder.h"
#include <vector>
#include <map>

bool UStraightSkeletonFunctionLibrary::ComputeStraightSkeleton(const TArray<FVector2D>& Polygon, FStraightSkeleton& OutSkeleton)
{
	std::vector<Vector2d> RawPolygon;
	for (const FVector2D& V : Polygon)
		RawPolygon.emplace_back(V.X, V.Y);

	try {
		Skeleton Skel = SkeletonBuilder::Build(RawPolygon);

		if (!Skel.Edges || !Skel.Distances) return false;

		FStraightSkeleton LocalResult;
		for (auto& ER : *(Skel.Edges))
		{
			if (!ER || !ER->edge || !ER->edge->Begin || !ER->edge->End || !ER->Polygon) return false;

			FSkeletonEdgeResult EdgeResult;
			EdgeResult.Begin = FVector2D(ER->edge->Begin->X, ER->edge->Begin->Y);
			EdgeResult.End = FVector2D(ER->edge->End->X, ER->edge->End->Y);

			for (auto& P : *(ER->Polygon))
			{
				if (!P) return false;
				EdgeResult.Polygon.Add(FVector2D(P->X, P->Y));
			}

			LocalResult.Edges.Add(MoveTemp(EdgeResult));
		}

		for (auto& Pair : *(Skel.Distances))
			LocalResult.Distances.Add(FVector2D(Pair.first.X, Pair.first.Y), static_cast<float>(Pair.second));

		FBox2D Box(Polygon);
		Box = Box.ExpandBy(1e-3 * Box.GetSize().Size() + 1);
		auto CheckInside = [&](const FVector2D& P)
		{
			if (Box.IsInside(P)) return true;
			UE_LOG(LogTemp, Warning, TEXT("StraightSkeleton produced the vertex %s outside of the polygon bounds. Polygon: %s"),
				*P.ToString(), *FString::JoinBy(Polygon, TEXT(","), [](const FVector2D& V) { return V.ToString(); }));
			return false;
		};
		for (const FSkeletonEdgeResult& EdgeResult : LocalResult.Edges)
			for (const FVector2D& P : EdgeResult.Polygon)
				if (!CheckInside(P)) return false;
		for (const auto& Pair : LocalResult.Distances)
			if (!CheckInside(Pair.Key)) return false;

		OutSkeleton = MoveTemp(LocalResult);
		return true;
	}
	catch (...) {
		UE_LOG(LogTemp, Warning, TEXT("StraightSkeleton library threw an exception on Polygon"));
		for (auto &P: Polygon)
		{
			UE_LOG(LogTemp, Warning, TEXT("%s"), *P.ToString());
		}
		return false;
	}
}
