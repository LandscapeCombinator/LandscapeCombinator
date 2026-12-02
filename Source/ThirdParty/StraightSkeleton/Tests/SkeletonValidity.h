#pragma once
#include <cmath>
#include <cstdio>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>
#include "../StraightSkeleton/SkeletonBuilder.h"

namespace SkeletonValidity
{
	using Polygon = std::vector<Vector2d>;

	inline double Cross(const Vector2d& o, const Vector2d& a, const Vector2d& b)
	{
		return (a.X - o.X) * (b.Y - o.Y) - (a.Y - o.Y) * (b.X - o.X);
	}

	inline double Area(const Polygon& polygon)
	{
		double area = 0;
		for (size_t i = 0; i < polygon.size(); i++)
			area += Cross(Vector2d(0, 0), polygon[i], polygon[(i + 1) % polygon.size()]);
		return area / 2;
	}

	inline double SegmentDistance(const Vector2d& p, const Vector2d& a, const Vector2d& b)
	{
		const double dx = b.X - a.X;
		const double dy = b.Y - a.Y;
		const double lengthSquared = dx * dx + dy * dy;
		const double t = lengthSquared > 0 ? std::fmax(0, std::fmin(1, ((p.X - a.X) * dx + (p.Y - a.Y) * dy) / lengthSquared)) : 0;
		return std::hypot(p.X - a.X - t * dx, p.Y - a.Y - t * dy);
	}

	inline bool Inside(const std::vector<Polygon>& rings, const Vector2d& p, double tolerance)
	{
		bool inside = false;
		for (const Polygon& ring : rings)
			for (size_t i = 0, j = ring.size() - 1; i < ring.size(); j = i++)
			{
				if (SegmentDistance(p, ring[j], ring[i]) < tolerance)
					return true;
				if ((ring[i].Y > p.Y) != (ring[j].Y > p.Y) && p.X < (ring[j].X - ring[i].X) * (p.Y - ring[i].Y) / (ring[j].Y - ring[i].Y) + ring[i].X)
					inside = !inside;
			}
		return inside;
	}

	inline bool Crosses(const Vector2d& a, const Vector2d& b, const Vector2d& c, const Vector2d& d)
	{
		const double d1 = Cross(c, d, a);
		const double d2 = Cross(c, d, b);
		const double d3 = Cross(a, b, c);
		const double d4 = Cross(a, b, d);
		return ((d1 > 0 && d2 < 0) || (d1 < 0 && d2 > 0)) && ((d3 > 0 && d4 < 0) || (d3 < 0 && d4 > 0));
	}

	inline std::string Validate(const std::vector<Polygon>& rings, const Skeleton& skeleton)
	{
		double extent = 0;
		double area = std::fabs(Area(rings[0]));
		for (const Polygon& ring : rings)
			for (const Vector2d& p : ring)
				extent = std::fmax(extent, std::fmax(std::fabs(p.X), std::fabs(p.Y)));
		for (size_t hole = 1; hole < rings.size(); hole++)
			area -= std::fabs(Area(rings[hole]));
		const double tolerance = 1e-7 * extent;

		double faceArea = 0;
		for (const auto& result : *skeleton.Edges)
		{
			const Vector2d& begin = *result->edge->Begin;
			const Vector2d& end = *result->edge->End;
			const double length = std::hypot(end.X - begin.X, end.Y - begin.Y);
			Polygon face;
			for (const auto& point : *result->Polygon)
			{
				if (!Inside(rings, *point, tolerance))
					return "point outside the polygon";
				const auto height = skeleton.Distances->find(*point);
				if (height == skeleton.Distances->end())
					return "point without height";
				if (std::fabs(Cross(begin, end, *point) / length - height->second) > tolerance)
					return "face not planar";
				face.push_back(*point);
			}
			for (size_t i = 0; i < face.size(); i++)
				for (size_t j = i + 2; j < face.size(); j++)
					if (!(i == 0 && j == face.size() - 1) && Crosses(face[i], face[i + 1], face[j], face[(j + 1) % face.size()]))
						return "self-crossing face";
			const double signedArea = Area(face);
			if (signedArea < -tolerance * length)
				return "clockwise face";
			faceArea += signedArea;
		}
		if (std::fabs(faceArea - area) > 1e-9 * area + tolerance * tolerance)
			return "face areas do not sum to the polygon area";
		return "";
	}

	inline std::string Check(const Polygon& polygon, const std::vector<Polygon>& holes = {})
	{
		std::vector<Polygon> rings = { polygon };
		rings.insert(rings.end(), holes.begin(), holes.end());
		try
		{
			return Validate(rings, SkeletonBuilder::Build(polygon, holes));
		}
		catch (const std::exception& exception)
		{
			return std::string("exception: ") + exception.what();
		}
	}

	class Report
	{
	public:
		void Add(const Polygon& polygon, const std::vector<Polygon>& holes = {})
		{
			Count++;
			const std::string reason = Check(polygon, holes);
			if (reason.empty())
				return;
			Invalid++;
			Reasons[reason]++;
			if (Sample.empty() || polygon.size() < SampleSize)
			{
				SampleSize = polygon.size();
				Sample = std::to_string(polygon.size());
				char coordinate[64];
				for (const Vector2d& point : polygon)
				{
					std::snprintf(coordinate, sizeof(coordinate), " %.17g %.17g", point.X, point.Y);
					Sample += coordinate;
				}
			}
		}

		int Count = 0;
		int Invalid = 0;

		std::wstring Message() const
		{
			std::string message = std::to_string(Invalid) + " of " + std::to_string(Count) + " invalid";
			for (const auto& [reason, count] : Reasons)
				message += "; " + std::to_string(count) + " " + reason;
			if (!Sample.empty())
				message += "; smallest: " + Sample;
			return std::wstring(message.begin(), message.end());
		}

	private:
		std::map<std::string, int> Reasons;
		std::string Sample;
		size_t SampleSize = 0;
	};
}
