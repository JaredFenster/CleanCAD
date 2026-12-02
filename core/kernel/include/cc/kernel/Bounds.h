#pragma once

// A shape's bounding box as tight as its geometry: OCCT's quick box goes by a B-spline face's poles and grows by every
// tolerance (a 13 mm capstan came out 13.088 tall, a 1.5 mm screw head 1.615). Here: each edge's curve exactly, and a
// face that can bulge past its edges (a B-spline, a torus, a sphere: not a plane, cylinder, cone or straight-ruled
// surface, whose extremes lie on their edges) where its quick box says it might, its furthest point found on the surface
// itself, inside the face. A mesh's faces go by their triangles. Cached per shape.

#include <TopoDS_Face.hxx>
#include <TopoDS_Shape.hxx>
#include <TopoDS_Wire.hxx>

#include <array>

namespace cc::kernel {

struct Box3 {
    bool empty = true;
    std::array<double, 3> lo{0, 0, 0}, hi{0, 0, 0};
};

Box3 tightBox(const TopoDS_Shape& shape);

// A face's outer wire: the one round all the others (the largest box; boxes alike, OCCT's pick). BRepTools::OuterWire
// keeps the face's first wire unless a later one's box in the face's parameters holds it: a hole listed first whose pcurves
// sit a period on (a periodic surface's, as booleans can leave them) comes back as the outer wire (tests/test_outer_wire.cpp).
// The sheet metal flattener met one in the Rear Bulkhead's flat pattern (a quarter of the part); every feature takes this one
// now (cc::doc::outerWireOf is it). Null for a face with no wire.
TopoDS_Wire outerWire(const TopoDS_Face& face);

} // namespace cc::kernel
