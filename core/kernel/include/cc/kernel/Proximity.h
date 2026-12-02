#pragma once

// How near two things are, from their triangles and segments (d.interference's middle step, d.clearance). A body's faces as
// triangles (a mesh body's own, any other meshed), a curve's edges as segments, a polyline as given, each set in a bounding
// volume hierarchy in its own coordinates; two sets placed anywhere (each by its own transform) are compared by walking both
// hierarchies at once, so two bodies far apart cost a box test and two near each other the few triangles where they meet.
//
// What it can prove: the triangles stand within margin() of the faces they're made from (the mesh's chord error, three times
// over to be sure), so two bodies whose triangles are further apart than both margins have faces apart, and then one is
// either wholly inside the other (a point of it inside) or they share nothing. Nearer than that, only the exact geometry
// says (a boolean, BRepExtrema): proxNear gives the triangles where to look. Plain data; safe off the main thread (sets are
// immutable once made; ofShape's cache is locked).

#include <TopoDS_Shape.hxx>
#include <gp_Trsf.hxx>

#include <array>
#include <limits>
#include <memory>
#include <utility>
#include <vector>

namespace cc::kernel {

using Vec3d = std::array<double, 3>;

class ProxSet {
public:
    // A body's faces as triangles (a mesh body's own; any other's meshed on a copy to `deflection`, 0: a thousandth of its
    // size within 0.005 .. 0.1 mm), else its edges as segments (a wire, a sketch curve), else its vertices as points. The
    // last few hundred kept per shape (its TShape and placement).
    static std::shared_ptr<const ProxSet> ofShape(const TopoDS_Shape& shape, double deflection = 0);
    // Segments between consecutive points (closed: back to the first), a tube `radius` round them. Not kept.
    static std::shared_ptr<const ProxSet> ofPolyline(const std::vector<Vec3d>& points, double radius = 0, bool closed = false);
    ~ProxSet();
    ProxSet(const ProxSet&) = delete;
    ProxSet& operator=(const ProxSet&) = delete;

    bool closed() const;     // has an inside: a solid's faces, a closed mesh
    bool brep() const;       // stands for exact faces / edges (subShapes) to refine on
    bool mesh() const;       // a mesh body: its triangles are the thing itself
    bool triangles() const;  // faces (else segments / points)
    double margin() const;   // how far the primitives may be from what they stand for (0: a mesh, a polyline)
    double radius() const;   // a polyline's tube
    double deflection() const;
    size_t primitives() const;
    const TopoDS_Shape& shape() const;
    // The faces (triangles) or edges (segments) primitives come from, and which one primitive p is from (-1: none).
    const std::vector<TopoDS_Shape>& subShapes() const;
    int subShapeOf(int prim) const;
    // Closed sets: is p (its own coordinates) inside, by the nearest triangle's pseudo-normal (sure further than margin()
    // from the surface).
    bool inside(const Vec3d& p) const;
    Vec3d anyPoint() const;
    std::array<Vec3d, 2> box() const;   // lo, hi; its own coordinates
    double meshVolume() const;          // closed triangle sets: the volume the triangles enclose

    struct Impl;

private:
    ProxSet();
    std::unique_ptr<Impl> m;
    friend struct ProxAccess;
};

struct ProxResult {
    double distance = std::numeric_limits<double>::infinity();   // between the primitives (no radii taken off)
    Vec3d a{0, 0, 0}, b{0, 0, 0};                                // the nearest points, world
    int primA = -1, primB = -1;
    bool found() const { return primA >= 0; }
};

// The nearest primitives of A (placed by ta) and B (placed by tb). Nothing within `upTo`: not found. Stops at the first
// pair found within `stopAt`.
ProxResult proxClosest(const ProxSet& A, const gp_Trsf& ta, const ProxSet& B, const gp_Trsf& tb,
                       double upTo = std::numeric_limits<double>::infinity(), double stopAt = -1);

// Every pair of primitives (A's, B's) within `within` of each other, up to `cap` of them.
std::vector<std::pair<int, int>> proxNear(const ProxSet& A, const gp_Trsf& ta, const ProxSet& B, const gp_Trsf& tb, double within,
                                          size_t cap = 200000);

// The volume closed A and B share, from their triangles: x . n over A's surface inside B and B's inside A, triangles that
// cross the other's surface cut down to `resolution` mm. As good as the triangles (their deflection); NaN unless both closed.
double proxOverlapVolume(const ProxSet& A, const gp_Trsf& ta, const ProxSet& B, const gp_Trsf& tb, double resolution);

// How deep A's surface goes into closed B and B's into closed A (the deepest triangle corner either side), from the
// triangles: 0 when no corner is inside.
double proxPenetration(const ProxSet& A, const gp_Trsf& ta, const ProxSet& B, const gp_Trsf& tb);

} // namespace cc::kernel
