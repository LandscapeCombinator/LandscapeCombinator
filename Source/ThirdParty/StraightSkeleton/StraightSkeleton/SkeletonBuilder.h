#pragma once
#include <vector>
#include "Skeleton.h"
#include "Vector2d.h"

class STRAIGHTSKELETON_API SkeletonBuilder
{
public:
	static Skeleton Build(const std::vector<Vector2d>& polygon);
	static Skeleton Build(const std::vector<Vector2d>& polygon, const std::vector<std::vector<Vector2d>>& holes);
};
