#pragma once

// Point queries against a body, many points at once (cc.Design.inside / distance / fit_placement): is each point in the solid,
// and where is the nearest point of its surface. Built once per shape: its triangles (with the face each is from) in a bounding
// volume hierarchy, which answers at once wherever a point is clearly away from the surface; near it the answer is exact, on
// the B-rep (BRepClass3d_SolidClassifier, BRepExtrema_DistShapeShape on the faces the triangles say could be nearest). A mesh
// body has only its triangles: those are the answer. Plain data in and out; safe off the main thread (one query at a time per
// object).

#include <TopoDS_Shape.hxx>

#include <array>
#include <memory>
#include <vector>

namespace cc::kernel {

class ShapeQuery {
public:
    // faces: the body's faces in its topology order (what face indices in the answers refer to). deflection: the triangles'
    // chord error (0: a thousandth of the shape's size).
    ShapeQuery(const TopoDS_Shape& shape, const std::vector<TopoDS_Shape>& faces, double deflection = 0);
    ~ShapeQuery();
    ShapeQuery(const ShapeQuery&) = delete;
    ShapeQuery& operator=(const ShapeQuery&) = delete;

    // Per point: 1 inside, 0 on the surface (within tol), -1 outside. Something with no inside (a surface, an open mesh):
    // 0 within tol of it, else -1.
    std::vector<signed char> classify(const std::vector<std::array<double, 3>>& points, double tol) const;

    struct Nearest {
        std::vector<double> points;      // x, y, z: the nearest point of the surface
        std::vector<double> distances;   // signed: negative inside a solid
        std::vector<int> faces;          // the face it's on (topology index; -1: none)
    };
    // exact=false: on the triangles only (within the deflection), much faster (fitting).
    Nearest nearest(const std::vector<std::array<double, 3>>& points, bool exact = true) const;

    // n points spread over the surface by area (on its triangles), the same for the same seed: x, y, z. normals: each one's
    // triangle's normal (out of a solid), x, y, z.
    std::vector<double> samples(int n, unsigned seed = 1, std::vector<double>* normals = nullptr) const;

    bool solid() const;          // has an inside
    double deflection() const;
    double size() const;         // its box's diagonal
    size_t triangles() const;

private:
    struct Impl;
    std::unique_ptr<Impl> m;
};

} // namespace cc::kernel
