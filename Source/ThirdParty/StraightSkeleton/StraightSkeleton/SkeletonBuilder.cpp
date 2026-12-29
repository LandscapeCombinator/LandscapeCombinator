#include "SkeletonBuilder.h"
#include <algorithm>
#include <cmath>
#include <functional>
#include <queue>
#include <stdexcept>
#include <unordered_map>

namespace StraightSkeletonDetail
{
	struct Point
	{
		double X = 0;
		double Y = 0;
	};

	Point operator+(Point a, Point b) { return { a.X + b.X, a.Y + b.Y }; }
	Point operator-(Point a, Point b) { return { a.X - b.X, a.Y - b.Y }; }
	Point operator*(Point a, double s) { return { a.X * s, a.Y * s }; }
	double Dot(Point a, Point b) { return a.X * b.X + a.Y * b.Y; }
	double Cross(Point a, Point b) { return a.X * b.Y - a.Y * b.X; }

	using Ring = std::vector<Point>;

	struct WavefrontEdge
	{
		Point Direction;
		Point Normal;
		int BeginNode;
		int EndNode;
	};

	struct Node
	{
		Point Position;
		double Height;
	};

	struct Trace
	{
		int From;
		int To;
		int PreviousEdge;
		int NextEdge;
	};

	struct Vertex
	{
		Point Origin;
		double Time;
		Point Velocity;
		bool Infinite;
		bool Reflex;
		bool Active;
		int PreviousEdge;
		int NextEdge;
		int Previous;
		int Next;
		int Node;

		Point At(double time) const { return Origin + Velocity * (time - Time); }
	};

	struct Event
	{
		double Time;
		int Start;
		int End;
		int Reflex;

		bool operator>(const Event& other) const { return Time > other.Time; }
	};

	using EventQueue = std::priority_queue<Event, std::vector<Event>, std::greater<Event>>;

	constexpr double RelativeEpsilon = 1e-9;
	constexpr double MinApproach = 1e-12;
	constexpr double MinVelocityDenominator = 1e-16;

	class Wavefront
	{
	public:
		Wavefront(const std::vector<Ring>& rings, double epsilon) : Epsilon(epsilon)
		{
			for (const Ring& ring : rings)
				AddRing(ring);
			const int initialVertices = static_cast<int>(Vertices.size());
			for (int vertex = 0; vertex < initialVertices; vertex++)
				Settle(vertex);
		}

		Skeleton Propagate()
		{
			const size_t maxSteps = 16 * Vertices.size() * Vertices.size() + 1024;
			for (size_t step = 0; DiscardInvalid(); step++)
			{
				if (step > maxSteps)
					throw std::runtime_error("Straight skeleton did not converge");
				const Event event = Events.top();
				Events.pop();
				if (event.Reflex < 0)
					ProcessEdgeEvent(event);
				else
					ProcessSplitEvent(event);
			}
			for (const Vertex& vertex : Vertices)
				if (vertex.Active)
					throw std::runtime_error("Straight skeleton wavefront did not collapse");
			return MakeSkeleton();
		}

	private:
		const double Epsilon;
		double Now = 0;
		std::vector<WavefrontEdge> Edges;
		std::vector<Vertex> Vertices;
		std::vector<Node> Nodes;
		std::vector<Trace> Traces;
		EventQueue Events;

		void AddRing(const Ring& ring)
		{
			const int count = static_cast<int>(ring.size());
			const int firstEdge = static_cast<int>(Edges.size());
			const int firstNode = static_cast<int>(Nodes.size());
			for (int i = 0; i < count; i++)
			{
				const Point delta = ring[(i + 1) % count] - ring[i];
				const Point direction = delta * (1 / std::hypot(delta.X, delta.Y));
				Edges.push_back({ direction, { -direction.Y, direction.X }, firstNode + i, firstNode + (i + 1) % count });
				Nodes.push_back({ ring[i], 0 });
			}
			const int firstVertex = static_cast<int>(Vertices.size());
			for (int i = 0; i < count; i++)
			{
				const int vertex = AddVertex(firstEdge + (i + count - 1) % count, firstEdge + i, ring[i], 0, firstNode + i);
				Vertices[vertex].Previous = firstVertex + (i + count - 1) % count;
				Vertices[vertex].Next = firstVertex + (i + 1) % count;
			}
		}

		int AddNode(Point position, double height)
		{
			Nodes.push_back({ position, height });
			return static_cast<int>(Nodes.size()) - 1;
		}

		int AddVertex(int previousEdge, int nextEdge, Point origin, double time, int node)
		{
			const WavefrontEdge& previous = Edges[previousEdge];
			const WavefrontEdge& next = Edges[nextEdge];
			const Point normalSum = previous.Normal + next.Normal;
			const double denominator = Dot(normalSum, normalSum) / 2;
			const bool infinite = denominator < MinVelocityDenominator;
			const Point velocity = infinite ? Point() : normalSum * (1 / denominator);
			const bool reflex = Cross(previous.Direction, next.Direction) < 0;
			Vertices.push_back({ origin, time, velocity, infinite, reflex, true, previousEdge, nextEdge, -1, -1, node });
			return static_cast<int>(Vertices.size()) - 1;
		}

		void Link(int previous, int next)
		{
			Vertices[previous].Next = next;
			Vertices[next].Previous = previous;
		}

		void End(int vertex, int node)
		{
			Vertices[vertex].Active = false;
			Traces.push_back({ Vertices[vertex].Node, node, Vertices[vertex].PreviousEdge, Vertices[vertex].NextEdge });
		}

		bool IsValid(const Event& event) const
		{
			const Vertex& start = Vertices[event.Start];
			return start.Active && start.Next == event.End && Vertices[event.End].Active && (event.Reflex < 0 || Vertices[event.Reflex].Active);
		}

		bool DiscardInvalid()
		{
			while (!Events.empty() && !IsValid(Events.top()))
				Events.pop();
			return !Events.empty();
		}

		void ScheduleEdgeEvent(int start)
		{
			const Vertex& first = Vertices[start];
			const Vertex& second = Vertices[first.Next];
			const Point direction = Edges[first.NextEdge].Direction;
			const double closing = Dot(first.Velocity - second.Velocity, direction);
			const double length = Dot(second.At(Now) - first.At(Now), direction);
			if (length <= Epsilon)
				Events.push({ Now, start, first.Next, -1 });
			else if (closing > 0)
				Events.push({ Now + std::max(length, 0.0) / closing, start, first.Next, -1 });
		}

		void ScheduleSplitEvent(int reflex, int start)
		{
			const Vertex& vertex = Vertices[reflex];
			const Vertex& first = Vertices[start];
			const int end = first.Next;
			if (start == reflex || end == reflex || first.NextEdge == vertex.PreviousEdge || first.NextEdge == vertex.NextEdge)
				return;
			const WavefrontEdge& edge = Edges[first.NextEdge];
			const double approach = 1 - Dot(vertex.Velocity, edge.Normal);
			const double distance = Dot(vertex.At(Now) - first.At(Now), edge.Normal);
			if (approach <= MinApproach || distance < -Epsilon * approach)
				return;
			const double time = Now + std::max(distance, 0.0) / approach;
			const Point begin = first.At(time);
			const double along = Dot(vertex.At(time) - begin, edge.Direction);
			const double length = Dot(Vertices[end].At(time) - begin, edge.Direction);
			if (along >= -Epsilon && along <= length + Epsilon)
				Events.push({ time, start, end, reflex });
		}

		void ScheduleSegment(int start)
		{
			ScheduleEdgeEvent(start);
			for (int reflex = 0; reflex < static_cast<int>(Vertices.size()); reflex++)
				if (Vertices[reflex].Active && Vertices[reflex].Reflex)
					ScheduleSplitEvent(reflex, start);
		}

		void ScheduleEvents(int vertex)
		{
			ScheduleSegment(Vertices[vertex].Previous);
			ScheduleSegment(vertex);
			if (!Vertices[vertex].Reflex)
				return;
			for (int start = 0; start < static_cast<int>(Vertices.size()); start++)
				if (Vertices[start].Active)
					ScheduleSplitEvent(vertex, start);
		}

		int Collapse(int first, int second, Point position, double time)
		{
			const int node = AddNode(position, time);
			const int previous = Vertices[first].Previous;
			const int next = Vertices[second].Next;
			const int previousEdge = Vertices[first].PreviousEdge;
			const int nextEdge = Vertices[second].NextEdge;
			End(first, node);
			End(second, node);
			if (previousEdge == nextEdge)
			{
				Link(previous, next);
				return previous;
			}
			const int vertex = AddVertex(previousEdge, nextEdge, position, time, node);
			Link(previous, vertex);
			Link(vertex, next);
			return vertex;
		}

		void Settle(int vertex)
		{
			while (Vertices[vertex].Active)
			{
				const Vertex& current = Vertices[vertex];
				const int previous = current.Previous;
				const int next = current.Next;
				if (previous == next)
				{
					const int node = AddNode(current.At(Now), Now);
					End(vertex, node);
					End(next, node);
					return;
				}
				if (!current.Infinite)
				{
					ScheduleEvents(vertex);
					return;
				}
				const Point previousPosition = Vertices[previous].At(Now);
				const Point nextPosition = Vertices[next].At(Now);
				const double toPrevious = Dot(current.Origin - previousPosition, Edges[current.PreviousEdge].Direction);
				const double toNext = Dot(nextPosition - current.Origin, Edges[current.NextEdge].Direction);
				vertex = toPrevious <= toNext ? Collapse(previous, vertex, previousPosition, Now) : Collapse(vertex, next, nextPosition, Now);
			}
		}

		void ProcessEdgeEvent(const Event& event)
		{
			Now = std::max(Now, event.Time);
			const Vertex& first = Vertices[event.Start];
			const Vertex& second = Vertices[event.End];
			const Point position = Dot(first.Velocity, first.Velocity) <= Dot(second.Velocity, second.Velocity) ? first.At(event.Time) : second.At(event.Time);
			Settle(Collapse(event.Start, event.End, position, event.Time));
		}

		bool WedgesOverlap(int reflex, int vertex) const
		{
			const Vertex& other = Vertices[vertex];
			if (other.Reflex)
				return true;
			const Point gapBegin = Edges[Vertices[reflex].PreviousEdge].Direction * -1;
			const Point gapEnd = Edges[Vertices[reflex].NextEdge].Direction;
			const auto inGap = [&](Point direction) { return Cross(gapBegin, direction) > 0 && Cross(direction, gapEnd) > 0; };
			return !inGap(Edges[other.NextEdge].Direction) || !inGap(Edges[other.PreviousEdge].Direction * -1);
		}

		void ProcessSplitEvent(const Event& event)
		{
			Now = std::max(Now, event.Time);
			const Vertex reflex = Vertices[event.Reflex];
			const int edge = Vertices[event.Start].NextEdge;
			const Point position = reflex.At(event.Time);
			const Point direction = Edges[edge].Direction;
			const bool atStart = Dot(position - Vertices[event.Start].At(event.Time), direction) <= Epsilon;
			const bool atEnd = Dot(Vertices[event.End].At(event.Time) - position, direction) <= Epsilon;
			if ((atStart && !WedgesOverlap(event.Reflex, event.Start)) || (atEnd && !WedgesOverlap(event.Reflex, event.End)))
				return;
			const int node = AddNode(position, event.Time);
			End(event.Reflex, node);
			int first = AddVertex(reflex.PreviousEdge, edge, position, event.Time, node);
			int second = AddVertex(edge, reflex.NextEdge, position, event.Time, node);
			Link(reflex.Previous, first);
			Link(first, event.End);
			Link(event.Start, second);
			Link(second, reflex.Next);
			if (atEnd)
				first = Collapse(first, event.End, position, event.Time);
			if (atStart)
				second = Collapse(event.Start, second, position, event.Time);
			Settle(first);
			Settle(second);
		}

		Skeleton MakeSkeleton() const
		{
			std::vector<std::unordered_map<int, int>> faceNext(Edges.size());
			for (const Trace& trace : Traces)
			{
				if (!faceNext[trace.PreviousEdge].emplace(trace.From, trace.To).second || !faceNext[trace.NextEdge].emplace(trace.To, trace.From).second)
					throw std::runtime_error("Straight skeleton face is not a simple chain");
			}

			std::vector<std::shared_ptr<Vector2d>> points(Nodes.size());
			auto distances = std::make_shared<std::map<Vector2d, double>>();
			for (size_t node = 0; node < Nodes.size(); node++)
			{
				points[node] = std::make_shared<Vector2d>(Nodes[node].Position.X, Nodes[node].Position.Y);
				(*distances)[*points[node]] = Nodes[node].Height;
			}

			auto edges = std::make_shared<std::vector<std::shared_ptr<EdgeResult>>>();
			for (size_t edge = 0; edge < Edges.size(); edge++)
			{
				std::vector<int> face = { Edges[edge].BeginNode, Edges[edge].EndNode };
				for (int node = Edges[edge].EndNode; face.size() <= Nodes.size();)
				{
					const auto next = faceNext[edge].find(node);
					if (next == faceNext[edge].end())
						throw std::runtime_error("Straight skeleton face is not closed");
					node = next->second;
					if (node == Edges[edge].BeginNode)
						break;
					face.push_back(node);
				}
				if (face.size() > Nodes.size())
					throw std::runtime_error("Straight skeleton face is not closed");

				auto polygon = std::make_shared<std::vector<std::shared_ptr<Vector2d>>>();
				for (int node : face)
				{
					const Point position = Nodes[node].Position;
					if (!polygon->empty())
					{
						const Vector2d& last = *polygon->back();
						if (std::hypot(last.X - position.X, last.Y - position.Y) <= Epsilon)
							continue;
					}
					polygon->push_back(points[node]);
				}
				while (polygon->size() > 2 && std::hypot(polygon->back()->X - polygon->front()->X, polygon->back()->Y - polygon->front()->Y) <= Epsilon)
					polygon->pop_back();
				edges->push_back(std::make_shared<EdgeResult>(std::make_shared<Edge>(points[Edges[edge].BeginNode], points[Edges[edge].EndNode]), polygon));
			}
			return Skeleton(edges, distances);
		}
	};

	double SignedArea(const Ring& ring)
	{
		double area = 0;
		for (size_t i = 0; i < ring.size(); i++)
			area += Cross(ring[i], ring[(i + 1) % ring.size()]);
		return area / 2;
	}

	Ring MakeRing(const std::vector<Vector2d>& points, bool counterClockwise, double epsilon)
	{
		Ring ring;
		for (const Vector2d& point : points)
		{
			const Point position = { point.X, point.Y };
			if (ring.empty() || std::hypot(position.X - ring.back().X, position.Y - ring.back().Y) > epsilon)
				ring.push_back(position);
		}
		while (ring.size() > 1 && std::hypot(ring.back().X - ring.front().X, ring.back().Y - ring.front().Y) <= epsilon)
			ring.pop_back();
		if (ring.size() < 3)
			return {};
		if ((SignedArea(ring) > 0) != counterClockwise)
			std::reverse(ring.begin(), ring.end());
		return ring;
	}
}

Skeleton SkeletonBuilder::Build(const std::vector<Vector2d>& polygon)
{
	return Build(polygon, {});
}

Skeleton SkeletonBuilder::Build(const std::vector<Vector2d>& polygon, const std::vector<std::vector<Vector2d>>& holes)
{
	using namespace StraightSkeletonDetail;
	double extent = 0;
	for (const Vector2d& point : polygon)
		extent = std::max({ extent, std::fabs(point.X), std::fabs(point.Y) });
	const double epsilon = RelativeEpsilon * std::max(extent, 1.0);

	std::vector<Ring> rings = { MakeRing(polygon, true, epsilon) };
	if (rings[0].empty())
		return Skeleton(std::make_shared<std::vector<std::shared_ptr<EdgeResult>>>(), std::make_shared<std::map<Vector2d, double>>());
	for (const std::vector<Vector2d>& hole : holes)
	{
		Ring ring = MakeRing(hole, false, epsilon);
		if (!ring.empty())
			rings.push_back(std::move(ring));
	}
	return Wavefront(rings, epsilon).Propagate();
}
