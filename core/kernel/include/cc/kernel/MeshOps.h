#pragma once

// What the Mesh tab does to triangles. A TriMesh is a welded triangle list; a mesh body's shape is made from one and read
// back into one (cc/kernel/Exchange.h's meshShape, Mesh.h's isMeshShape). All of it is plain data and safe off the main
// thread. Failures throw ExchangeError with a reason that can be shown.

#include <TopoDS_Shape.hxx>
#include <gp_GTrsf.hxx>

#include <array>
#include <vector>

namespace cc::kernel {

struct TriMesh {
    std::vector<std::array<double, 3>> points;
    std::vector<std::array<int, 3>> tris;     // counter-clockwise seen from outside
};

// A mesh body's triangles, welded; any other body's, meshed to `deflection` (chord error in mm; 0: a thousandth of its
// size) and `angle` (radians) on a copy.
TriMesh meshOf(const TopoDS_Shape& shape, double deflection = 0, double angle = 0.35);
// As a mesh body. `groups` (one per triangle): each group becomes a face of its own, picked and coloured as one.
TopoDS_Shape meshShapeOf(const TriMesh& mesh, const std::vector<int>* groups = nullptr);

// The same mesh body moved, scaled or mirrored (OCCT's transforms leave triangles alone). Its faces stay separate.
TopoDS_Shape transformMeshShape(const TopoDS_Shape& shape, const gp_GTrsf& transform);

// Merges points within a millionth of the size and drops triangles left with no area.
void weldMesh(TriMesh& mesh);

struct MeshReport {
    int points = 0, triangles = 0;
    int boundaryEdges = 0;      // used by one triangle
    int nonManifoldEdges = 0;   // used by more than two
    int components = 0;
    int holes = 0;              // boundary loops
    bool closed = false;        // no boundary and nothing non-manifold
    bool consistent = true;     // neighbouring triangles agree which way is out
    double area = 0, volume = 0;
    // What a repair did.
    int degenerate = 0, duplicates = 0, flipped = 0, filled = 0, removedComponents = 0;
};
MeshReport inspectMesh(const TriMesh& mesh);

struct RepairOptions {
    bool fillHoles = true;
    bool orient = true;             // consistent winding, each closed piece turned outwards
    int removeSmall = 0;            // drop pieces with fewer triangles than this
};
MeshReport repairMesh(TriMesh& mesh, const RepairOptions& options);

// Quadric edge collapse to about `targetTriangles`, keeping sharp edges and open boundaries in place as long as it can.
void reduceMesh(TriMesh& mesh, int targetTriangles);

// Even triangles of about `edgeLength` (mm; 0: the mean edge now): split, collapse, flip, relax, projected back onto the
// mesh it started as. Edges turning by more than `featureAngle` (radians) stay where they are.
void remeshMesh(TriMesh& mesh, double edgeLength, int iterations = 5, double featureAngle = 0.61);

// Regions joined across edges that turn by less than `angle` (radians): one number per triangle, from 0.
std::vector<int> faceGroupsOf(const TriMesh& mesh, double angle);

// The two sides of a plane, each closed with a flat cap if `cap`; [0] the side the normal points to. Either may be empty.
std::array<TriMesh, 2> planeCutMesh(const TriMesh& mesh, const std::array<double, 3>& point, const std::array<double, 3>& normal, bool cap);

// ---- Reading a scan (py/cleancad/scan.py)

struct MeshPlane {
    std::array<double, 3> origin, normal;   // normal: out of the solid
    double area = 0, rms = 0;
};
// Flat regions: neighbours within `angle` (radians), each fitted. Largest first.
std::vector<MeshPlane> meshPlanes(const TriMesh& mesh, double angle);
// The scan's scatter about its own surface, as a standard deviation at each of a sample of points: the rms left by a quadric through
// three rings of neighbours, so a curved surface's bend isn't read as scatter. Points on sharp edges say nothing, and are skipped; a
// mesh that's all edges (a CAD part meshed coarsely) is judged by its flat regions.
std::vector<float> meshNoise(const TriMesh& mesh, int samples = 20000);
struct SectionLoops {
    std::vector<std::vector<std::array<double, 2>>> loops;   // in the frame's (u, v)
    std::vector<char> closed;
};
// Where a plane cuts it. x, y: the plane's axes (unit, square); origin on the plane.
SectionLoops meshSection(const TriMesh& mesh, const std::array<double, 3>& origin, const std::array<double, 3>& x, const std::array<double, 3>& y);
// Points spread by area over `from`, and each one's signed distance to `to` (positive: on the outside of `to`).
struct SampledDistances {
    std::vector<float> points;     // x, y, z
    std::vector<float> distances;
};
SampledDistances sampleDistances(const TriMesh& from, const TriMesh& to, int samples, unsigned seed = 1);
// Each point's signed distance to a mesh (positive: outside it).
std::vector<float> distancesTo(const TriMesh& to, const std::vector<std::array<double, 3>>& points);
// For each point, the nearest point on a mesh, its triangle and the signed distance (positive: outside, by the angle-weighted
// pseudo-normal where the nearest point is a corner or an edge, so the sign holds round edges). py/cleancad/scan_review.py.
struct ClosestPoints {
    std::vector<double> points;     // x, y, z
    std::vector<int> tris;          // -1: the mesh has none
    std::vector<double> distances;
};
ClosestPoints closestPoints(const TriMesh& to, const std::vector<std::array<double, 3>>& points);
// A body's triangles with the face each comes from: faceOf[t] is the index of its face in `faces` (a body's topology order),
// welded across faces. A mesh body's own triangles, else meshed on a copy as meshOf does.
TriMesh meshOfFaces(const TopoDS_Shape& shape, const std::vector<TopoDS_Shape>& faces, std::vector<int>& faceOf, double deflection = 0,
                    double angle = 0.35);
// Rms of the distance from each point, mirrored in x[axis] = at, to the mesh.
double mirrorError(const TriMesh& mesh, int axis, double at, int samples = 20000);

// The triangles of a mesh inside a box (lo, hi) and/or of one of its faces (topo index; -1: any).
TriMesh meshRegion(const TopoDS_Shape& shape, const std::array<std::array<double, 3>, 2>* box, int face);
// A smooth bicubic B-spline surface through a region, a height field over its best plane, by least squares: the net grows until
// the fit reaches the scan's own scatter (grid: that many control points a side instead). smooth: how hard the net is held fair.
// extend: how far past the region, as a fraction of its size. Refuses in words if it folds over that plane.
TopoDS_Shape heightFieldSurface(const TriMesh& region, int grid, double smooth, double extend = 0);

// A real solid (or an open shell if the mesh isn't closed): a flat face per triangle. `prismatic`: coplanar neighbours
// merged into one face. Refuses more than `limit` triangles, as a body of that many faces is no use to anyone.
TopoDS_Shape convertMesh(const TriMesh& mesh, bool prismatic, int limit = 100000);

} // namespace cc::kernel
