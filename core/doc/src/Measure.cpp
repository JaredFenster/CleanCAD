#include "cc/doc/Measure.h"

#include "cc/doc/Document.h"
#include "cc/doc/Naming.h"
#include "cc/kernel/Bounds.h"
#include "cc/sketch/Sketch.h"

#include <BRepAdaptor_Curve.hxx>
#include <BRepAdaptor_Surface.hxx>
#include <BRepBndLib.hxx>
#include <BRepBuilderAPI_MakeEdge.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepBuilderAPI_MakeVertex.hxx>
#include <BRepExtrema_DistShapeShape.hxx>
#include <BRepGProp.hxx>
#include <BRep_Tool.hxx>
#include <Bnd_Box.hxx>
#include <GProp_GProps.hxx>
#include <TopAbs_ShapeEnum.hxx>
#include <TopLoc_Location.hxx>
#include <TopoDS.hxx>
#include <gp_Circ.hxx>
#include <gp_Lin.hxx>
#include <gp_Pln.hxx>
#include <gp_Trsf.hxx>

#include <algorithm>
#include <cmath>
#include <numbers>
#include <optional>

namespace cc::doc {

namespace {

constexpr double kRefSize = 1e5;   // construction planes and axes have no end: this far, in mm

Json xyz(const gp_XYZ& p) { return Json::array({p.X(), p.Y(), p.Z()}); }
Json xyz(const gp_Pnt& p) { return xyz(p.XYZ()); }
Json xyz(const gp_Dir& d) { return xyz(d.XYZ()); }

TopoDS_Shape planeFace(const gp_Ax3& frame)
{
    return BRepBuilderAPI_MakeFace(gp_Pln(frame), -kRefSize, kRefSize, -kRefSize, kRefSize).Shape();
}

TopoDS_Shape axisEdge(const gp_Ax1& axis)
{
    const gp_Vec d(axis.Direction());
    return BRepBuilderAPI_MakeEdge(axis.Location().Translated(d * -kRefSize), axis.Location().Translated(d * kRefSize)).Shape();
}

TopoDS_Shape referenceShape(const ModelState& st, const std::string& id)
{
    const auto bad = [&]() -> OpError { return OpError("nothing to measure at '" + id + "'"); };
    if (id == "origin:O")
        return BRepBuilderAPI_MakeVertex(gp_Pnt(0, 0, 0)).Shape();
    if (id == "origin:X" || id == "origin:Y" || id == "origin:Z") {
        const gp_Dir d(id.back() == 'X' ? 1 : 0, id.back() == 'Y' ? 1 : 0, id.back() == 'Z' ? 1 : 0);
        return axisEdge(gp_Ax1(gp_Pnt(0, 0, 0), d));
    }
    if (id.rfind("origin:", 0) == 0) {
        gp_Ax3 frame;
        if (!standardPlane(id.substr(7), frame))
            throw bad();
        return planeFace(frame);
    }
    if (id.rfind("plane:", 0) == 0) {
        const auto it = st.planes.find(id.substr(6));
        if (it == st.planes.end())
            throw bad();
        return planeFace(it->second.frame);
    }
    if (id.rfind("axis:", 0) == 0) {
        const auto it = st.axes.find(id.substr(5));
        if (it == st.axes.end())
            throw bad();
        return axisEdge(it->second.axis);
    }
    if (id.rfind("point:", 0) == 0) {
        const auto it = st.points.find(id.substr(6));
        if (it == st.points.end())
            throw bad();
        return BRepBuilderAPI_MakeVertex(it->second.point).Shape();
    }
    if (id.rfind("sketch:", 0) == 0) {
        const size_t slash = id.find('/');
        if (slash == std::string::npos)
            throw bad();
        const auto it = st.sketches.find(id.substr(7, slash - 7));
        if (it == st.sketches.end())
            throw bad();
        const SketchGeometry& g = *it->second;
        const std::string what = id.substr(slash + 1);
        if (what.rfind("curve:", 0) == 0) {
            const std::string c = what.substr(6);
            for (size_t i = 0; i < g.edgeCurves.size() && i < g.edges.size(); ++i)
                if (g.edgeCurves[i] == c)
                    return g.edges[i];
            for (size_t i = 0; i < g.constructionCurves.size() && i < g.construction.size(); ++i)
                if (g.constructionCurves[i] == c)
                    return g.construction[i];
        } else if (what.rfind("point:", 0) == 0 && g.solved) {
            const std::string p = what.substr(6);
            for (const auto& q : g.solved->points)
                if (q.id == p) {
                    gp_Pnt w = g.frame.Location();
                    w.Translate(gp_Vec(g.frame.XDirection()) * q.x + gp_Vec(g.frame.YDirection()) * q.y);
                    return BRepBuilderAPI_MakeVertex(w).Shape();
                }
        }
    }
    throw bad();
}

TopoDS_Shape localShape(const ModelState& st, const Json& item);

// The item's shape, in the world.
TopoDS_Shape shapeOf(const ModelState& st, const Json& item)
{
    const TopoDS_Shape s = localShape(st, item);
    if (!item.is_object() || !item.contains("transform"))
        return s;
    const Json& m = item["transform"];
    if (!m.is_array() || m.size() != 12)
        throw OpError("'transform': 12 numbers, row by row");
    gp_Trsf t;
    t.SetValues(m[0].get<double>(), m[1].get<double>(), m[2].get<double>(), m[3].get<double>(), m[4].get<double>(),
                m[5].get<double>(), m[6].get<double>(), m[7].get<double>(), m[8].get<double>(), m[9].get<double>(),
                m[10].get<double>(), m[11].get<double>());
    return s.Moved(TopLoc_Location(t));
}

TopoDS_Shape localShape(const ModelState& st, const Json& item)
{
    if (!item.is_object())
        throw OpError("what to measure is {'body', 'kind', 'topo'} or {'reference'}");
    if (item.contains("reference"))
        return referenceShape(st, item["reference"].get<std::string>());
    const std::string id = item.value("body", "");
    const Body* b = st.body(id);
    if (!b)
        throw OpError("no body '" + id + "'");
    const std::string kind = item.value("kind", "body");
    if (kind == "body")
        return b->shape;
    if (!item.contains("topo") || !item["topo"].is_number_integer())
        throw OpError("'topo': which " + kind + " of '" + id + "'");
    const int i = item["topo"].get<int>();
    const auto topo = b->topology();
    const TopTools_IndexedMapOfShape* map = kind == "face" ? &topo->faces : kind == "edge" ? &topo->edges
                                          : kind == "vertex" ? &topo->vertices : nullptr;
    if (!map)
        throw OpError("'kind' is body, face, edge or vertex (got '" + kind + "')");
    if (i < 0 || i >= map->Extent())
        throw OpError("'" + id + "' has no " + kind + " " + std::to_string(i));
    return map->FindKey(i + 1);
}

// What a measure of the angle or the centres needs of a shape.
struct Frame {
    std::optional<gp_Dir> normal, axis, direction;   // a flat face's; a round thing's; a straight edge's
    std::optional<gp_Pnt> center;
    gp_Pnt through;   // a point of a straight edge
};

Frame frameOf(const TopoDS_Shape& s)
{
    Frame f;
    if (s.ShapeType() == TopAbs_FACE) {
        const BRepAdaptor_Surface a(TopoDS::Face(s));
        switch (a.GetType()) {
        case GeomAbs_Plane: {
            gp_Dir n = a.Plane().Axis().Direction();
            if (!a.Plane().Direct())   // (a mirrored face: its plane's frame left-handed, its normal the other way)
                n.Reverse();
            if (s.Orientation() == TopAbs_REVERSED)
                n.Reverse();
            f.normal = n;
            break;
        }
        case GeomAbs_Cylinder:
            f.axis = a.Cylinder().Axis().Direction();
            f.center = a.Cylinder().Location();
            break;
        case GeomAbs_Cone:
            f.axis = a.Cone().Axis().Direction();
            f.center = a.Cone().Location();
            break;
        case GeomAbs_Sphere:
            f.center = a.Sphere().Location();
            break;
        case GeomAbs_Torus:
            f.axis = a.Torus().Axis().Direction();
            f.center = a.Torus().Location();
            break;
        default:
            break;
        }
    } else if (s.ShapeType() == TopAbs_EDGE) {
        const TopoDS_Edge& e = TopoDS::Edge(s);
        if (BRep_Tool::Degenerated(e))
            return f;
        const BRepAdaptor_Curve a(e);
        if (a.GetType() == GeomAbs_Line) {
            f.direction = a.Line().Direction();
            f.through = a.Line().Location();
        } else if (a.GetType() == GeomAbs_Circle) {
            f.axis = a.Circle().Axis().Direction();
            f.center = a.Circle().Location();
        }
    } else if (s.ShapeType() == TopAbs_VERTEX) {
        f.center = BRep_Tool::Pnt(TopoDS::Vertex(s));
    }
    return f;
}

} // namespace

TopoDS_Shape measuredShape(const ModelState& state, const Json& item) { return shapeOf(state, item); }

Json measureItem(const ModelState& st, const Json& item)
{
    const TopoDS_Shape s = shapeOf(st, item);
    Json out = Json::object();
    if (s.ShapeType() == TopAbs_VERTEX) {
        out["kind"] = "vertex";
        out["type"] = "point";
        out["position"] = xyz(BRep_Tool::Pnt(TopoDS::Vertex(s)));
        return out;
    }
    const bool reference = item.contains("reference");
    if (s.ShapeType() == TopAbs_EDGE) {
        out["kind"] = "edge";
        const BRepAdaptor_Curve a(TopoDS::Edge(s));
        GProp_GProps g;
        BRepGProp::LinearProperties(s, g);
        if (!reference || item["reference"].get<std::string>().rfind("sketch:", 0) == 0)
            out["length"] = g.Mass();
        switch (a.GetType()) {
        case GeomAbs_Line:
            out["type"] = "line";
            out["direction"] = xyz(a.Line().Direction());
            break;
        case GeomAbs_Circle: {
            const bool whole = BRep_Tool::IsClosed(TopoDS::Edge(s));
            out["type"] = whole ? "circle" : "arc";
            out["radius"] = a.Circle().Radius();
            out["diameter"] = a.Circle().Radius() * 2;
            out["center"] = xyz(a.Circle().Location());
            out["axis"] = xyz(a.Circle().Axis().Direction());
            break;
        }
        default:
            out["type"] = "curve";
        }
        // Its ends and its middle (along it): where to put a point, a joint, a dimension.
        const double t0 = a.FirstParameter(), t1 = a.LastParameter();
        if (std::abs(t0) < 1e100 && std::abs(t1) < 1e100) {
            const bool rev = s.Orientation() == TopAbs_REVERSED;
            out["start"] = xyz(a.Value(rev ? t1 : t0));
            out["end"] = xyz(a.Value(rev ? t0 : t1));
            out["midpoint"] = xyz(a.Value((t0 + t1) / 2));
        }
        return out;
    }
    if (s.ShapeType() == TopAbs_FACE) {
        out["kind"] = "face";
        const BRepAdaptor_Surface a(TopoDS::Face(s));
        if (!reference) {
            GProp_GProps g;
            BRepGProp::SurfaceProperties(s, g);
            out["area"] = g.Mass();
            out["centroid"] = xyz(g.CentreOfMass());
        }
        const Frame f = frameOf(s);
        switch (a.GetType()) {
        case GeomAbs_Plane:
            out["type"] = "plane";
            out["normal"] = xyz(*f.normal);
            break;
        case GeomAbs_Cylinder:
            out["type"] = "cylinder";
            out["radius"] = a.Cylinder().Radius();
            out["diameter"] = a.Cylinder().Radius() * 2;
            out["axis"] = xyz(*f.axis);
            out["center"] = xyz(*f.center);
            break;
        case GeomAbs_Cone:
            out["type"] = "cone";
            out["axis"] = xyz(*f.axis);
            break;
        case GeomAbs_Sphere:
            out["type"] = "sphere";
            out["radius"] = a.Sphere().Radius();
            out["diameter"] = a.Sphere().Radius() * 2;
            out["center"] = xyz(*f.center);
            break;
        case GeomAbs_Torus:
            out["type"] = "torus";
            out["axis"] = xyz(*f.axis);
            out["center"] = xyz(*f.center);
            break;
        default:
            out["type"] = "surface";
        }
        return out;
    }
    // A body.
    out["kind"] = "body";
    out["type"] = "body";
    GProp_GProps volume, area;
    // (Adaptive, to 1e-7 relative: the plain Gauss rule is off by percents on long twisted B-spline faces, a helical
    // groove's.)
    BRepGProp::VolumeProperties(s, volume, 1e-7);
    BRepGProp::SurfaceProperties(s, area);
    out["volume"] = volume.Mass();
    out["area"] = area.Mass();
    out["centroid"] = xyz(volume.CentreOfMass());
    if (const cc::kernel::Box3 box = cc::kernel::tightBox(s); !box.empty)
        out["bbox"] = Json::array({Json::array({box.lo[0], box.lo[1], box.lo[2]}), Json::array({box.hi[0], box.hi[1], box.hi[2]})});
    return out;
}

Json measureBetween(const ModelState& st, const Json& a, const Json& b)
{
    const TopoDS_Shape sa = shapeOf(st, a), sb = shapeOf(st, b);
    BRepExtrema_DistShapeShape dist(sa, sb);
    if (!dist.IsDone() || dist.NbSolution() < 1)
        throw OpError("couldn't find the distance between them");
    const gp_Pnt pa = dist.PointOnShape1(1), pb = dist.PointOnShape2(1);
    Json out{{"distance", dist.Value()}, {"a", xyz(pa)}, {"b", xyz(pb)},
             {"dx", std::abs(pb.X() - pa.X())}, {"dy", std::abs(pb.Y() - pa.Y())}, {"dz", std::abs(pb.Z() - pa.Z())}};

    const Frame fa = frameOf(sa), fb = frameOf(sb);
    // The angle: a line's direction (an axis is one), or a plane's normal. Between a line and a
    // plane it's the line's from the plane, so 90 less than from its normal.
    const auto lineA = fa.direction ? fa.direction : fa.axis, lineB = fb.direction ? fb.direction : fb.axis;
    const auto dirA = lineA ? lineA : fa.normal, dirB = lineB ? lineB : fb.normal;
    if (dirA && dirB) {
        double deg = dirA->Angle(*dirB) * 180.0 / std::numbers::pi;
        if (deg > 90)
            deg = 180 - deg;
        if (bool(lineA) != bool(lineB))
            deg = 90 - deg;
        out["angle"] = deg;
    }
    // Between centres: round things', along what's square to their axes when those are parallel.
    if (fa.center && fb.center) {
        gp_Vec d(*fa.center, *fb.center);
        if (fa.axis && fb.axis && fa.axis->IsParallel(*fb.axis, 1e-6)) {
            const gp_Vec along(*fa.axis);
            d -= along * d.Dot(along);
        }
        out["center_distance"] = d.Magnitude();
    } else if (lineA && lineB && lineA->IsParallel(*lineB, 1e-6) && (fa.center || fb.center)) {
        // A round thing and a straight line along its axis (an edge, an origin axis).
        const gp_Lin line = fa.center ? gp_Lin(fb.through, *lineB) : gp_Lin(fa.through, *lineA);
        out["center_distance"] = line.Distance(fa.center ? *fa.center : *fb.center);
    }
    return out;
}

} // namespace cc::doc
