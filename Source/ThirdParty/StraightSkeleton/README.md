# StraightSkeleton

Straight skeleton of a simple polygon with holes, in C++ with only the standard library.

This started as a C++ port of [Kendzi Straight Skeleton](https://github.com/kendzi/kendzi-math/tree/master/kendzi-straight-skeleton), based on its [C# port](https://github.com/reinterpretcat/csharp-libs/tree/master/straight_skeleton). `SkeletonBuilder` has since been rewritten; the API is unchanged except that `Edge` now only has `Begin`, `End` and `Norm`.

## Usage

```cpp
#include "StraightSkeleton/SkeletonBuilder.h"

Skeleton skeleton = SkeletonBuilder::Build(polygon, holes);
```

- `polygon` and each hole are lists of `Vector2d`, in any orientation.
- `skeleton.Edges` has one `EdgeResult` per input edge: the edge and its face, a counter-clockwise polygon that starts with the edge's two points.
- `skeleton.Distances` maps every face point to its height, the distance at which the wavefront reaches it.

## Algorithm

`SkeletonBuilder` simulates the shrinking wavefront:

- Every vertex moves along its bisector so that its two edges move inward at unit speed: velocity `2 (n1 + n2) / |n1 + n2|²` for the edge normals `n1`, `n2`.
- One priority queue holds the events, processed in strict time order:
  - edge event: an edge shrinks to zero length and its two vertices merge;
  - split event: a reflex vertex reaches an edge and splits the wavefront;
  - vertex event: a reflex vertex reaches a vertex. It is processed as a split at the end of the edge, only if the interior angles of the two vertices overlap.
- Two edges that become antiparallel and coincide vanish: their vertex has an infinite speed and merges with its nearer neighbour.
- Events made obsolete by an earlier event are discarded when they come out of the queue.
- Faces are assembled from the paths of the vertices.

## Limitations

- The input must be simple: no self-intersection, holes inside the polygon and disjoint. Other input is not supported.
- Tolerance: ε = 1e-9 × the largest absolute coordinate (at least 1e-9). Consecutive input points closer than ε are merged, and a polygon left with fewer than 3 points gives an empty skeleton. Wavefront edges shorter than ε are collapsed, and face points closer than ε are merged.
- Near-degenerate input can fail. When several events happen at the same point within ε, they are processed one pair at a time. In the tests, skylines (axis-aligned outlines, coordinates up to 1200) with every point moved at random by up to 1e-4, 1e-6 or 1e-7 give 19 invalid skeletons out of 9000. The same shapes moved by 10 down to 1e-3, by 1e-5, or by 1e-8 down to 1e-12 all pass. A failure is either an exception or, silently, an invalid skeleton: a non-planar face, a self-crossing face, or face areas that don't add up to the polygon's area.
- The straight skeleton is not continuous: moving the input by less than ε can change it, for example when edges are nearly collinear.
- A polygon that does not converge throws after 16 n² + 1024 events, n being its number of points.

## Tests

```sh
python run_tests.py
```

The script builds the solution (Release, x64) with the latest Visual Studio, which needs the C++ desktop workload and its native unit test framework. It then runs the tests with a 10 s timeout and prints the failed tests, the totals and the time.

- `SkeletonTest`, `SkeletonExtendedTest`, `SkeletonLevelEventsTest`, `LineLinear2dTests`, `Vector2dTests`: the original tests, comparing against expected points.
- `SkeletonValidityTest`: generated polygons. Each skeleton must have:
  - every point inside the polygon;
  - planar faces, i.e. every point's height equal to its distance to the face's edge;
  - simple counter-clockwise faces;
  - face areas that add up to the polygon's area.

  The polygons are stars, skylines, tilted and moved skylines, squares with holes, shapes with simultaneous events, and skylines with every point moved at random by 10 down to 1e-12 (`Jitter1e1` to `Jitter1em12`).
- `PolygonFileTest`: the same checks on every polygon of a text file, one polygon per line as `id count x1 y1 ... xn yn`: `python run_tests.py --polygons file.txt`. Without a file it passes and says so.

Current result: 73 of 76 pass in about 7 s. `Jitter1em4`, `Jitter1em6` and `Jitter1em7` fail, as described in the limitations.
