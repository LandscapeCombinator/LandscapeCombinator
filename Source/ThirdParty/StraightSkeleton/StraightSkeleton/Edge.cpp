#include "Edge.h"

Edge::Edge(spv2d begin, spv2d end)
{
	Begin = begin;
	End = end;
	Norm = std::make_shared<Vector2d>((*end - *begin).Normalized());
}

std::string Edge::ToString() const
{
	return std::string("Edge " + Begin->ToString() + " " + End->ToString());
}
