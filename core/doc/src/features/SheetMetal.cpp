// The Sheet Metal tab. Parts are solids of even thickness whose bends are round faces; each knows the rule it was made by
// (ModelState::sheets). Unfolding lays the surface flat, walking from a stationary face across its bends.
//
// sheet_rule {"thickness": <length>, "bend_radius": <length>, "k_factor": <number>}: what follows is made by this
// sheet_flange {"profiles": ...}: a flat plate from a sketch's regions, the rule's thickness, along the sketch's normal
//              {"edges": [...], "height": <length>, "angle"?: "90 deg", "flip"?, "datum"?: "tangent" | "inside" | "outside",
//               "radius"?: <length>, "extent"?: "full" | "symmetric" | "offsets" | "from_end", "width"?, "offset1"?,
//               "offset2"?, "other_end"?}: a wall on each straight edge, with a bend; adjoining edges leave their corner
//               open. extent: how much of the edge: all of it (the default); "width" centred on it; "offset1" in from its
//               first end and "offset2" from its last; "width" at "offset1" from its first end. other_end: measured from
//               the edge's other end
//               "profile"?: {"sketch", "select" | "at" | "regions"}: the wall's outline drawn in a sketch, instead of a
//               rectangle "height" tall (height, extent and the corner trims then don't apply): a sketch on the sheet's
//               plane has the wall folded down flat over the edge (its distance out from the edge its height from the
//               datum); a sketch parallel to the wall has it as it stands (projected onto it). What lies below the bend's
//               end is left out; the bend runs along the edge where the outline meets it (each stretch its own bend).
//               "to"?: <plane | face>: the wall up to it (Fusion's To Object; the middle of its end on it) instead of height.
//               "position"?: "adjacent" (the bend starts at the edge: the default) | "inside" (the wall's outside face
//               where the edge was: the outer virtual sharp on it, the sheet cut back) | "outside" (its inside face there).
//               "align_to"?: <plane | face parallel to the wall>, "align"?: "outside" | "inside": the bend moved along the
//               sheet till that face of the wall lies on it (cut back or carried on flat); not with position.
//               "relief"?: "none" (the default) | "rectangular", "relief_width"? (default T), "relief_depth"? (default R + T): where
//               a bend stops short of its edge's end, a notch that wide beside it, that far into the sheet past where the bend
//               starts (Fusion's bend relief), so the corner doesn't tear.
//               The record's details "walls": per edge {"body", "edge", "bend_start", "inner" / "outer" / "top": {"point",
//               "normal"}, "spans", "top_above_sheet": {"inside", "outside"}, "past_edge"? (square walls)}
// sheet_contour {"curves": [...], "width": <length>, "flip"?, "radius"?}: a chain of sketch lines thickened, its corners bent
// sheet_bend   {"face": <flat face>, "line": <sketch line on it>, "angle"?: "90 deg", "radius"?, "flip"? (the other way up),
//               "other_side"? (the other side moves), "at"?: "start" | "center" | "end" (where the line is in the bend's
//               flat length: the flat stays up to it (the default); a flat pattern's bend line, the bend's middle;
//               its end)}: bent along a line; the unfolded length stays
// sheet_unfold {"face"?: <the face that stays>, "bodies"?: [...]}: flat where it is
// sheet_refold {"bodies"?: [...]}: folded again, taking across what was cut in the flat parts
// sheet_flat_pattern {"face"?, "bodies"?}: a flat copy as a new body; the folded part stays

#include "Common.h"

#include "cc/kernel/Bounds.h"

#include "cc/doc/Definition.h"
#include "cc/doc/SheetMetal.h"

#include <BOPAlgo_Builder.hxx>
#include <BRepBndLib.hxx>
#include <Bnd_Box.hxx>
#include <ElSLib.hxx>
#include <BRepAdaptor_Curve.hxx>
#include <BRepAdaptor_Surface.hxx>
#include <BRepAlgoAPI_Common.hxx>
#include <BRepAlgoAPI_Cut.hxx>
#include <BRepAlgoAPI_Fuse.hxx>
#include <BRepAlgoAPI_Splitter.hxx>
#include <BRepBuilderAPI_MakeEdge.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepBuilderAPI_MakePolygon.hxx>
#include <BRepBuilderAPI_MakeWire.hxx>
#include <BRepBuilderAPI_Transform.hxx>
#include <BRepClass_FaceClassifier.hxx>
#include <BRepGProp.hxx>
#include <BRepLProp_SLProps.hxx>
#include <BRepPrimAPI_MakePrism.hxx>
#include <BRepPrimAPI_MakeRevol.hxx>
#include <BRepTools.hxx>
#include <BRepTools_WireExplorer.hxx>
#include <BRep_Tool.hxx>
#include <GC_MakeArcOfCircle.hxx>
#include <GCPnts_TangentialDeflection.hxx>
#include <GProp_GProps.hxx>
#include <Geom_Plane.hxx>
#include <ShapeFix_Face.hxx>
#include <ShapeUpgrade_UnifySameDomain.hxx>
#include <Standard_Failure.hxx>
#include <TopExp.hxx>
#include <TopExp_Explorer.hxx>
#include <TopTools_IndexedDataMapOfShapeListOfShape.hxx>
#include <TopTools_IndexedMapOfShape.hxx>
#include <TopTools_ListOfShape.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Compound.hxx>
#include <gp_Cylinder.hxx>
#include <gp_Pln.hxx>
#include <gp_Trsf.hxx>
#include <gp_Vec.hxx>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <functional>
#include <iomanip>
#include <set>
#include <sstream>

namespace cc::doc {

namespace {

constexpr double kPi = 3.14159265358979323846;

double areaOf(const TopoDS_Shape& s)
{
    GProp_GProps g;
    BRepGProp::SurfaceProperties(s, g);
    return g.Mass();
}

double volumeOf(const TopoDS_Shape& s)
{
    GProp_GProps g;
    BRepGProp::VolumeProperties(s, g);
    return g.Mass();
}

// A face's outward normal at a point on it.
gp_Dir normalAt(const TopoDS_Face& face, const gp_Pnt& p)
{
    BRepAdaptor_Surface s(face);
    if (s.GetType() == GeomAbs_Plane) {
        gp_Dir n = s.Plane().Axis().Direction();
        if (!s.Plane().Direct())
            n.Reverse();
        return face.Orientation() == TopAbs_REVERSED ? n.Reversed() : n;
    }
    if (s.GetType() == GeomAbs_Cylinder) {
        const gp_Cylinder c = s.Cylinder();
        const gp_Vec along(c.Axis().Direction());
        gp_Vec radial(c.Location(), p);
        radial -= along * radial.Dot(along);
        gp_Dir n(radial);
        if (!c.Direct())
            n.Reverse();
        return face.Orientation() == TopAbs_REVERSED ? n.Reversed() : n;
    }
    throw FeatureError("this part has a face that is neither flat nor a plain bend: it can't be unfolded");
}

struct Flattener {
    const TopoDS_Shape& shape;
    double thickness, k;
    // Where each visited face goes.
    struct Place {
        TopoDS_Face face;
        bool plane = true;
        gp_Trsf trsf;                                   // plane: to the flat
        // cylinder
        gp_Ax1 axis;
        gp_Dir radial0;
        double sign = 1, neutral = 0, v0 = 0, innerRadius = 0;
        gp_Pnt flatOrigin;
        gp_Dir flatAxis, flatAway;
    };
    std::vector<Place> places;
    TopTools_IndexedDataMapOfShapeListOfShape ancestors;

    double angleOn(const Place& c, const gp_Pnt& p) const
    {
        const gp_Vec along(c.axis.Direction());
        gp_Vec radial(c.axis.Location(), p);
        radial -= along * radial.Dot(along);
        const gp_Vec x(c.radial0), y = along.Crossed(x);
        double a = std::atan2(radial.Dot(y), radial.Dot(x)) * c.sign;
        if (a < -1e-6)
            a += 2 * kPi;
        return std::max(a, 0.0);
    }

    gp_Pnt flatOf(const Place& c, const gp_Pnt& p) const
    {
        if (c.plane)
            return p.Transformed(c.trsf);
        const gp_Vec along(c.axis.Direction());
        const double v = gp_Vec(c.axis.Location(), p).Dot(along) - c.v0;
        const double s = angleOn(c, p) * c.neutral;
        return c.flatOrigin.Translated(gp_Vec(c.flatAxis) * v + gp_Vec(c.flatAway) * s);
    }

    // The direction leaving `c` over edge point `q`, in the model (for a plane: away from its inside).
    gp_Dir awayFrom(const Place& c, const gp_Pnt& q, const gp_Dir& edgeDir) const
    {
        if (!c.plane) {
            const gp_Vec along(c.axis.Direction());
            gp_Vec radial(c.axis.Location(), q);
            radial -= along * radial.Dot(along);
            gp_Vec t = along.Crossed(radial) * c.sign;
            return gp_Dir(t);
        }
        const gp_Dir n = normalAt(c.face, q);
        const gp_Dir across = n.Crossed(edgeDir);
        // Which side of the edge the face lies on.
        BRepAdaptor_Surface s(c.face);
        const gp_Pln pl = s.Plane();
        for (const double step : {1e-3, 1e-2, 1e-4}) {
            const gp_Pnt t = q.Translated(gp_Vec(across) * step);
            double u, v;
            ElSLib::Parameters(pl, t, u, v);
            BRepClass_FaceClassifier cls(c.face, gp_Pnt2d(u, v), 1e-7);
            if (cls.State() == TopAbs_IN)
                return across.Reversed();
            const gp_Pnt t2 = q.Translated(gp_Vec(across) * -step);
            ElSLib::Parameters(pl, t2, u, v);
            BRepClass_FaceClassifier cls2(c.face, gp_Pnt2d(u, v), 1e-7);
            if (cls2.State() == TopAbs_IN)
                return across;
        }
        return across;
    }

    bool visited(const TopoDS_Face& f) const
    {
        return std::any_of(places.begin(), places.end(), [&](const Place& p) { return p.face.IsSame(f); });
    }

    void walk(const TopoDS_Face& first, const gp_Ax3& start)
    {
        (void)start;
        TopExp::MapShapesAndAncestors(shape, TopAbs_EDGE, TopAbs_FACE, ancestors);
        Place p0;
        p0.face = first;
        p0.plane = true;   // stays where it is
        places.push_back(p0);
        for (size_t at = 0; at < places.size(); ++at) {
            const Place current = places[at];
            for (TopExp_Explorer ex(current.face, TopAbs_EDGE); ex.More(); ex.Next()) {
                const TopoDS_Edge edge = TopoDS::Edge(ex.Current());
                if (BRep_Tool::Degenerated(edge) || !ancestors.Contains(edge))
                    continue;
                BRepAdaptor_Curve curve(edge);
                const double mid = 0.5 * (curve.FirstParameter() + curve.LastParameter());
                gp_Pnt q;
                gp_Vec tangent;
                curve.D1(mid, q, tangent);
                if (tangent.Magnitude() < 1e-12)
                    continue;
                const gp_Dir edgeDir(tangent);
                const gp_Dir nHere = normalAt(current.face, q);
                for (const TopoDS_Shape& other : ancestors.FindFromKey(edge)) {
                    const TopoDS_Face next = TopoDS::Face(other);
                    if (next.IsSame(current.face) || visited(next))
                        continue;
                    BRepAdaptor_Surface s(next);
                    if (s.GetType() != GeomAbs_Plane && s.GetType() != GeomAbs_Cylinder)
                        continue;
                    const gp_Dir nNext = normalAt(next, q);
                    if (nHere.Dot(nNext) < 1 - 1e-5)
                        continue;   // a corner: the part's side, not more of this surface
                    Place p;
                    p.face = next;
                    p.plane = s.GetType() == GeomAbs_Plane;
                    const gp_Dir away = awayFrom(current, q, edgeDir);
                    const gp_Pnt flatQ = flatOf(current, q);
                    gp_Dir flatAxis, flatAway;
                    if (current.plane) {
                        flatAxis = edgeDir.Transformed(current.trsf);
                        flatAway = away.Transformed(current.trsf);
                    } else {
                        const gp_Vec along(current.axis.Direction());
                        const double sign = along.Dot(gp_Vec(edgeDir)) >= 0 ? 1 : -1;
                        flatAxis = gp_Dir(gp_Vec(current.flatAxis) * sign);
                        flatAway = current.flatAway;
                    }
                    if (p.plane) {
                        if (current.plane) {
                            p.trsf = current.trsf;   // the same flat, a second face on it
                        } else {
                            const gp_Ax3 from(q, edgeDir.Crossed(away), edgeDir);
                            const gp_Ax3 to(flatQ, flatAxis.Crossed(flatAway), flatAxis);
                            p.trsf.SetDisplacement(from, to);
                        }
                    } else {
                        const gp_Cylinder cyl = s.Cylinder();
                        if (!current.plane && current.axis.IsCoaxial(cyl.Axis(), 1e-6, 1e-6)) {
                            // The same bend, in two faces (a seam).
                            p.axis = current.axis;
                            p.radial0 = current.radial0;
                            p.sign = current.sign;
                            p.neutral = current.neutral;
                            p.v0 = current.v0;
                            p.innerRadius = current.innerRadius;
                            p.flatOrigin = current.flatOrigin;
                            p.flatAxis = current.flatAxis;
                            p.flatAway = current.flatAway;
                        } else {
                            gp_Ax1 ax = cyl.Axis();
                            if (gp_Vec(ax.Direction()).Dot(gp_Vec(edgeDir)) < 0)
                                ax.Reverse();
                            p.axis = ax;
                            const gp_Vec along(ax.Direction());
                            gp_Vec radial(ax.Location(), q);
                            radial -= along * radial.Dot(along);
                            p.radial0 = gp_Dir(radial);
                            const gp_Vec cw = along.Crossed(gp_Vec(p.radial0));
                            p.sign = cw.Dot(gp_Vec(away)) >= 0 ? 1 : -1;
                            // This surface is the bend's outside if it faces away from the axis.
                            const bool outer = gp_Vec(nNext).Dot(radial) > 0;
                            const double r = cyl.Radius();
                            p.innerRadius = outer ? r - thickness : r;
                            if (p.innerRadius < -1e-6)
                                throw FeatureError("a bend is tighter than the sheet's thickness: this isn't sheet metal");
                            p.neutral = p.innerRadius + k * thickness;
                            p.v0 = gp_Vec(ax.Location(), q).Dot(along);
                            p.flatOrigin = flatQ;
                            p.flatAxis = flatAxis;
                            p.flatAway = flatAway;
                        }
                    }
                    places.push_back(p);
                }
            }
        }
    }

    TopoDS_Face flatFace(const Place& p, const gp_Pln& plane) const
    {
        if (p.plane)
            return TopoDS::Face(BRepBuilderAPI_Transform(p.face, p.trsf, true).Shape());
        // A bend: its outline, point by point, laid flat.
        const auto wireOf = [&](const TopoDS_Wire& w) {
            std::vector<gp_Pnt> pts;
            for (BRepTools_WireExplorer ex(w, p.face); ex.More(); ex.Next()) {
                const TopoDS_Edge& e = ex.Current();
                BRepAdaptor_Curve c(e);
                std::vector<double> ts;
                if (c.GetType() == GeomAbs_Line) {
                    ts = {c.FirstParameter(), c.LastParameter()};
                } else {
                    const int n = 24;
                    for (int i = 0; i <= n; ++i)
                        ts.push_back(c.FirstParameter() + (c.LastParameter() - c.FirstParameter()) * i / n);
                }
                if (e.Orientation() == TopAbs_REVERSED)
                    std::reverse(ts.begin(), ts.end());
                for (double t : ts) {
                    const gp_Pnt f = flatOf(p, c.Value(t));
                    if (pts.empty() || pts.back().Distance(f) > 1e-7)
                        pts.push_back(f);
                }
            }
            if (pts.size() > 1 && pts.front().Distance(pts.back()) < 1e-7)
                pts.pop_back();
            BRepBuilderAPI_MakePolygon poly;
            for (const gp_Pnt& q : pts)
                poly.Add(q);
            poly.Close();
            if (!poly.IsDone())
                throw FeatureError("a bend's outline wouldn't lay flat");
            return poly.Wire();
        };
        const TopoDS_Wire outer = outerWireOf(p.face);
        BRepBuilderAPI_MakeFace mk(plane, wireOf(outer), true);
        for (TopExp_Explorer ex(p.face, TopAbs_WIRE); ex.More(); ex.Next()) {
            const TopoDS_Wire w = TopoDS::Wire(ex.Current());
            if (!w.IsSame(outer))
                mk.Add(TopoDS::Wire(wireOf(w).Reversed()));
        }
        if (!mk.IsDone())
            throw FeatureError("a bend's outline wouldn't lay flat");
        ShapeFix_Face fix(mk.Face());
        fix.FixOrientation();
        fix.Perform();
        return fix.Face();
    }
};

TopoDS_Face largestFlatFace(const TopoDS_Shape& shape)
{
    // The largest flat side of the part, counting the faces it's in pieces of (a slot or a cut across the base splits it)
    // as one, so a hole doesn't hand the stationary face to a flange; the largest piece of that side.
    struct Side {
        gp_Pnt at;
        gp_Dir n;
        double area = 0, bestArea = -1;
        TopoDS_Face best;
    };
    std::vector<Side> sides;
    TopTools_IndexedMapOfShape faces;
    TopExp::MapShapes(shape, TopAbs_FACE, faces);
    for (int i = 1; i <= faces.Extent(); ++i) {
        const TopoDS_Face f = TopoDS::Face(faces(i));
        BRepAdaptor_Surface s(f);
        if (s.GetType() != GeomAbs_Plane)
            continue;
        const gp_Pln pl = s.Plane();
        const gp_Dir n = normalAt(f, pl.Location());
        const double a = areaOf(f);
        Side* side = nullptr;
        for (Side& sd : sides)
            if (sd.n.Dot(n) > 1 - 1e-9 && std::abs(gp_Vec(sd.at, pl.Location()).Dot(gp_Vec(n))) < 1e-6)
                side = &sd;
        if (!side) {
            sides.push_back({pl.Location(), n});
            side = &sides.back();
        }
        side->area += a;
        if (a > side->bestArea) {
            side->bestArea = a;
            side->best = f;
        }
    }
    const Side* top = nullptr;
    for (const Side& sd : sides)
        if (!top || sd.area > top->area + 1e-9)
            top = &sd;
    return top ? top->best : TopoDS_Face();
}

// From a flat face: how far to the nearest flat face looking back at it.
double measuredThickness(const TopoDS_Shape& shape, const TopoDS_Face& face)
{
    BRepAdaptor_Surface s(face);
    const gp_Pln pl = s.Plane();
    const gp_Dir n = normalAt(face, pl.Location());
    double best = 1e300;
    for (TopExp_Explorer ex(shape, TopAbs_FACE); ex.More(); ex.Next()) {
        const TopoDS_Face f = TopoDS::Face(ex.Current());
        BRepAdaptor_Surface o(f);
        if (o.GetType() != GeomAbs_Plane)
            continue;
        const gp_Dir m = normalAt(f, o.Plane().Location());
        if (m.Dot(n) > -1 + 1e-6)
            continue;
        const double d = gp_Vec(pl.Location(), o.Plane().Location()).Dot(gp_Vec(n));
        if (d < -1e-9 && -d < best)
            best = -d;
    }
    if (best > 1e299)
        throw FeatureError("this part has no opposite faces: it isn't sheet metal");
    return best;
}

TopoDS_Shape fused(const std::vector<TopoDS_Shape>& pieces)
{
    if (pieces.empty())
        throw FeatureError("nothing to join");
    TopoDS_Shape out = pieces[0];
    for (size_t i = 1; i < pieces.size(); ++i) {
        BRepAlgoAPI_Fuse fuse(out, pieces[i]);
        fuse.SetFuzzyValue(1e-5);
        fuse.Build();
        if (!fuse.IsDone() || fuse.HasErrors())
            throw FeatureError("joining the pieces failed in the kernel");
        out = fuse.Shape();
    }
    ShapeUpgrade_UnifySameDomain unify(out, true, true, false);
    unify.Build();
    return unify.Shape();
}

// How many separate outlines the faces make together: faces that share an edge (once split against each other) are one.
// A sketch's regions all inside one outline, cut up by curves crossing it, are one.
size_t outlinesOf(const std::vector<TopoDS_Face>& faces)
{
    if (faces.size() < 2)
        return faces.size();
    BOPAlgo_Builder split;
    for (const TopoDS_Face& f : faces)
        split.AddArgument(f);
    split.SetFuzzyValue(1e-6);
    split.SetRunParallel(true);
    split.Perform();
    if (split.HasErrors())
        return faces.size();   // (can't tell: say nothing)
    std::vector<size_t> parent(faces.size());
    for (size_t i = 0; i < parent.size(); ++i)
        parent[i] = i;
    const std::function<size_t(size_t)> root = [&](size_t i) { return parent[i] == i ? i : parent[i] = root(parent[i]); };
    TopTools_IndexedMapOfShape edges;
    std::vector<size_t> owner;
    for (size_t i = 0; i < faces.size(); ++i) {
        TopTools_ListOfShape images = split.Modified(faces[i]);
        if (images.IsEmpty())
            images.Append(faces[i]);
        for (const TopoDS_Shape& img : images)
            for (TopExp_Explorer ex(img, TopAbs_EDGE); ex.More(); ex.Next()) {
                const int k = edges.Add(ex.Current());
                if (size_t(k) > owner.size())
                    owner.push_back(i);
                else
                    parent[root(i)] = root(owner[size_t(k) - 1]);
            }
    }
    std::set<size_t> roots;
    for (size_t i = 0; i < faces.size(); ++i)
        roots.insert(root(i));
    return roots.size();
}

// The part's material under a flat face, through the sheet (the face's outline filled: its holes are the part's to say),
// moved by `trsf`. Null if the kernel can't, or what comes out isn't about what the face made thick would be (the caller
// then makes the face thick instead).
TopoDS_Shape slabOf(const TopoDS_Shape& shape, const TopoDS_Face& face, double thickness, const gp_Trsf& trsf)
{
    try {
        const gp_Pln pl = BRepAdaptor_Surface(face).Plane();
        const gp_Dir n = normalAt(face, pl.Location());
        const TopoDS_Face filled = filledFace(face);
        if (filled.IsNull())
            return {};
        // A hair past both faces, so the part's own faces aren't on the slab's.
        const double e = 1e-4 * std::max(1.0, thickness);
        gp_Trsf lift;
        lift.SetTranslation(gp_Vec(n) * e);
        BRepPrimAPI_MakePrism prism(BRepBuilderAPI_Transform(filled, lift, true).Shape(), gp_Vec(n) * -(thickness + 2 * e));
        if (!prism.IsDone())
            return {};
        BRepAlgoAPI_Common common(shape, prism.Shape());
        common.SetFuzzyValue(1e-7);
        common.Build();
        if (!common.IsDone() || common.HasErrors())
            return {};
        const TopoDS_Shape material = common.Shape();
        // Between the face made thick less what its holes' rims could take off the other side, and the outline filled.
        const double v = volumeOf(material), whole = areaOf(filled) * thickness, plain = std::abs(areaOf(face)) * thickness;
        if (!(v <= whole * (1 + 1e-6)) || v < plain - 0.5 * (whole - plain) - 1e-6)
            return {};
        return BRepBuilderAPI_Transform(material, trsf, true).Shape();
    } catch (const Standard_Failure&) {
        return {};
    }
}

} // namespace

TopoDS_Face filledFace(const TopoDS_Face& face)
{
    const TopoDS_Wire outer = outerWireOf(face);
    if (outer.IsNull() || BRepAdaptor_Surface(face).GetType() != GeomAbs_Plane)
        return {};
    const gp_Pln pl = BRepAdaptor_Surface(face).Plane();
    for (const TopoDS_Wire& w : {outer, TopoDS::Wire(outer.Reversed())}) {
        BRepBuilderAPI_MakeFace mk(pl, w, true);
        if (mk.IsDone() && areaOf(mk.Face()) > 0)
            return mk.Face();
    }
    return {};
}

TopoDS_Wire outerWireOf(const TopoDS_Face& face)
{
    return cc::kernel::outerWire(face);
}

FlatResult flattenSheet(const TopoDS_Shape& shape, const TopoDS_Face& givenFace, double thickness, double k)
{
    const TopoDS_Face face = givenFace.IsNull() ? largestFlatFace(shape) : givenFace;
    if (face.IsNull() || BRepAdaptor_Surface(face).GetType() != GeomAbs_Plane)
        throw FeatureError("'face': a flat face stays where it is");
    if (thickness <= 0)
        thickness = measuredThickness(shape, face);
    Flattener walk{shape, thickness, k};
    const gp_Pln plane = BRepAdaptor_Surface(face).Plane();
    walk.walk(face, plane.Position());
    const gp_Dir n = normalAt(face, plane.Location());
    FlatResult out;
    out.thickness = thickness;
    out.normal = n;
    out.origin = plane.Location();
    std::vector<TopoDS_Shape> pieces;
    for (const auto& p : walk.places) {
        TopoDS_Face flat = walk.flatFace(p, plane);
        BRepPrimAPI_MakePrism prism(flat, gp_Vec(n) * -thickness);
        if (!prism.IsDone())
            throw FeatureError("laying the part flat failed in the kernel");
        // A flat stretch: the part itself through its thickness there, moved flat, so what isn't straight through
        // (a countersink, a counterbore, a pocket) comes across as it is; a bend: its face laid flat, made thick.
        TopoDS_Shape slab = p.plane ? slabOf(shape, p.face, thickness, p.trsf) : TopoDS_Shape();
        pieces.push_back(slab.IsNull() ? prism.Shape() : slab);
        FlatResult::Piece piece;
        piece.flat = flat;
        piece.trsf = p.trsf;
        piece.plane = p.plane;
        piece.source = p.face;
        out.pieces.push_back(std::move(piece));
        if (!p.plane) {
            double u0, u1, v0, v1;
            BRepTools::UVBounds(p.face, u0, u1, v0, v1);
            SheetBend bend;
            bend.angle = u1 - u0;
            bend.radius = p.innerRadius;
            // The middle of the flat bend zone, across its width.
            const double s = 0.5 * bend.angle * p.neutral;
            const gp_Vec along(p.axis.Direction());
            const gp_Pnt mid3d = BRepAdaptor_Surface(p.face).Value(u0, v0);
            const double v0abs = gp_Vec(p.axis.Location(), mid3d).Dot(along);
            const gp_Pnt mid3d1 = BRepAdaptor_Surface(p.face).Value(u0, v1);
            const double v1abs = gp_Vec(p.axis.Location(), mid3d1).Dot(along);
            const gp_Vec towards = gp_Vec(p.flatAway) * s;
            bend.a = p.flatOrigin.Translated(gp_Vec(p.flatAxis) * (v0abs - p.v0) + towards);
            bend.b = p.flatOrigin.Translated(gp_Vec(p.flatAxis) * (v1abs - p.v0) + towards);
            out.bends.push_back(bend);
            out.bendFaces.push_back(p.face);
        }
    }
    out.shape = fused(pieces);
    return out;
}

namespace {

// A wire's length and middle: enough to tell one hole's outline from another's.
std::pair<double, gp_Pnt> wireKey(const TopoDS_Wire& w)
{
    GProp_GProps g;
    BRepGProp::LinearProperties(w, g);
    return {g.Mass(), g.CentreOfMass()};
}

bool sameWire(const TopoDS_Wire& a, const TopoDS_Wire& b, double tol)
{
    const auto [la, ca] = wireKey(a);
    const auto [lb, cb] = wireKey(b);
    return std::abs(la - lb) < tol && ca.Distance(cb) < tol;
}

} // namespace

FlatOutline flatOutline(const TopoDS_Shape& flat)
{
    const TopoDS_Face face = largestFlatFace(flat);
    if (face.IsNull())
        throw std::runtime_error("the flat pattern has no flat face");
    const gp_Pln plane = BRepAdaptor_Surface(face).Plane();
    gp_Dir n = normalAt(face, plane.Location());
    FlatOutline out;
    out.thickness = measuredThickness(flat, face);
    // Seen from the side facing up (+Z; on edge, +Y, then +X: a plan view, as Fusion's of a flat pattern on the ground),
    // from outside, not mirrored.
    gp_Pnt origin = plane.Location();
    const double z = n.Z(), y = n.Y(), x = n.X();
    const double lead = std::abs(z) > 1e-6 ? z : std::abs(y) > 1e-6 ? y : x;
    if (lead < 0) {
        origin.Translate(gp_Vec(n) * -out.thickness);
        n.Reverse();
    }
    const gp_Dir xdir = std::abs(n.Z()) > 0.9 ? gp_Dir(1, 0, 0) : gp_Dir(gp_Vec(0, 0, 1).Crossed(gp_Vec(n)));
    out.frame = gp_Ax3(origin, n, gp_Dir(gp_Vec(xdir) - gp_Vec(n) * gp_Vec(xdir).Dot(gp_Vec(n))));
    // The two sides: the faces on the face's plane, and those on the far one (brought up onto it).
    std::vector<TopoDS_Face> near, far;
    for (TopExp_Explorer ex(flat, TopAbs_FACE); ex.More(); ex.Next()) {
        const TopoDS_Face f = TopoDS::Face(ex.Current());
        BRepAdaptor_Surface s(f);
        if (s.GetType() != GeomAbs_Plane)
            continue;
        const gp_Dir m = normalAt(f, s.Plane().Location());
        const double off = gp_Vec(origin, s.Plane().Location()).Dot(gp_Vec(n));
        if (m.Dot(n) > 1 - 1e-7 && std::abs(off) < 1e-6)
            near.push_back(f);
        else if (m.Dot(n) < -1 + 1e-7 && std::abs(off + out.thickness) < 1e-5) {
            gp_Trsf up;
            up.SetTranslation(gp_Vec(n) * out.thickness);
            far.push_back(TopoDS::Face(BRepBuilderAPI_Transform(f, up, true).Shape().Reversed()));   // (facing as the near side, so they merge)
        }
    }
    // What's cut right through: where either side has material (a countersink's rim is on one side only).
    std::vector<TopoDS_Shape> all(near.begin(), near.end());
    all.insert(all.end(), far.begin(), far.end());
    TopoDS_Shape joined = all.size() == 1 ? all[0] : TopoDS_Shape();
    if (all.size() > 1) {
        BRepAlgoAPI_Fuse fuse;
        TopTools_ListOfShape args, tools;
        args.Append(all[0]);
        for (size_t i = 1; i < all.size(); ++i)
            tools.Append(all[i]);
        fuse.SetArguments(args);
        fuse.SetTools(tools);
        fuse.SetFuzzyValue(1e-6);
        fuse.Build();
        if (fuse.IsDone() && !fuse.HasErrors()) {
            ShapeUpgrade_UnifySameDomain unify(fuse.Shape(), true, true, false);
            unify.Build();
            joined = unify.Shape();
        } else {
            joined = face;
        }
    }
    std::vector<TopoDS_Wire> through;
    for (TopExp_Explorer ex(joined, TopAbs_FACE); ex.More(); ex.Next()) {
        const TopoDS_Face f = TopoDS::Face(ex.Current());
        out.profile.push_back(f);
        const TopoDS_Wire outer = outerWireOf(f);
        for (TopExp_Explorer wx(f, TopAbs_WIRE); wx.More(); wx.Next())
            if (!wx.Current().IsSame(outer))
                through.push_back(TopoDS::Wire(wx.Current()));
    }
    // Outlines on one side only: a countersink's or counterbore's rim, a pocket's edge.
    const auto onlyHere = [&](const std::vector<TopoDS_Face>& faces, std::vector<TopoDS_Wire>& into) {
        for (const TopoDS_Face& f : faces) {
            const TopoDS_Wire outer = outerWireOf(f);
            for (TopExp_Explorer wx(f, TopAbs_WIRE); wx.More(); wx.Next()) {
                const TopoDS_Wire w = TopoDS::Wire(wx.Current());
                if (w.IsSame(outer))
                    continue;
                if (std::none_of(through.begin(), through.end(), [&](const TopoDS_Wire& t) { return sameWire(w, t, 1e-4); }))
                    into.push_back(w);
            }
        }
    };
    onlyHere(near, out.up);
    onlyHere(far, out.down);
    return out;
}

void writeFlatDxf(const std::string& path, const TopoDS_Shape& flat, const std::vector<SheetBend>& bends, double k)
{
    // As Fusion's flat pattern DXF: the outline (OUTER_PROFILES), what's cut through it (INTERIOR_PROFILES: a countersink's
    // through hole, not its rim), each bend's centre line (BEND) between the lines where it starts and ends (BEND_EXTENT);
    // and, where Fusion leaves them out, Inventor's: outlines on one side only (a countersink's or counterbore's rim) on
    // FEATURE_PROFILES (the side seen) and FEATURE_PROFILES_DOWN (the far side). Seen from outside the largest flat side.
    const FlatOutline fo = flatOutline(flat);
    const gp_Ax3& frame = fo.frame;
    const auto flatten = [&](const gp_Pnt& p) {
        const gp_Vec d(frame.Location(), p);
        return std::array<double, 2>{d.Dot(gp_Vec(frame.XDirection())), d.Dot(gp_Vec(frame.YDirection()))};
    };
    std::ostringstream out;
    out << std::setprecision(12);
    const auto line = [&](const char* layer, const std::array<double, 2>& a, const std::array<double, 2>& b) {
        out << "0\nLINE\n8\n" << layer << "\n10\n" << a[0] << "\n20\n" << a[1] << "\n30\n0\n11\n" << b[0] << "\n21\n" << b[1] << "\n31\n0\n";
    };
    const auto edge = [&](const char* layer, const TopoDS_Edge& e) {
        BRepAdaptor_Curve c(e);
        if (c.GetType() == GeomAbs_Line) {
            line(layer, flatten(c.Value(c.FirstParameter())), flatten(c.Value(c.LastParameter())));
            return;
        }
        if (c.GetType() == GeomAbs_Circle && std::abs(gp_Vec(c.Circle().Axis().Direction()).Dot(gp_Vec(frame.Direction()))) > 1 - 1e-9) {
            const gp_Circ circ = c.Circle();
            const auto centre = flatten(circ.Location());
            if (std::abs(c.LastParameter() - c.FirstParameter() - 2 * kPi) < 1e-6) {
                out << "0\nCIRCLE\n8\n" << layer << "\n10\n" << centre[0] << "\n20\n" << centre[1] << "\n30\n0\n40\n" << circ.Radius() << "\n";
                return;
            }
            const auto a = flatten(c.Value(c.FirstParameter())), m = flatten(c.Value(0.5 * (c.FirstParameter() + c.LastParameter()))),
                       b = flatten(c.Value(c.LastParameter()));
            const bool ccw = (m[0] - a[0]) * (b[1] - m[1]) - (m[1] - a[1]) * (b[0] - m[0]) > 0;
            const auto deg = [&](const std::array<double, 2>& p) { return std::atan2(p[1] - centre[1], p[0] - centre[0]) * 180 / kPi; };
            out << "0\nARC\n8\n" << layer << "\n10\n" << centre[0] << "\n20\n" << centre[1] << "\n30\n0\n40\n" << circ.Radius() << "\n50\n"
                << deg(ccw ? a : b) << "\n51\n" << deg(ccw ? b : a) << "\n";
            return;
        }
        const int n = 48;
        for (int i = 0; i < n; ++i) {
            const double t0 = c.FirstParameter() + (c.LastParameter() - c.FirstParameter()) * i / n;
            const double t1 = c.FirstParameter() + (c.LastParameter() - c.FirstParameter()) * (i + 1) / n;
            line(layer, flatten(c.Value(t0)), flatten(c.Value(t1)));
        }
    };
    const auto wire = [&](const char* layer, const TopoDS_Shape& w) {
        for (TopExp_Explorer ex(w, TopAbs_EDGE); ex.More(); ex.Next())
            edge(layer, TopoDS::Edge(ex.Current()));
    };
    const std::vector<std::pair<const char*, int>> layers = {{"OUTER_PROFILES", 7}, {"INTERIOR_PROFILES", 7}, {"BEND", 1},
                                                             {"BEND_EXTENT", 8}, {"FEATURE_PROFILES", 3}, {"FEATURE_PROFILES_DOWN", 4}};
    out << "0\nSECTION\n2\nHEADER\n9\n$INSUNITS\n70\n4\n0\nENDSEC\n";
    out << "0\nSECTION\n2\nTABLES\n0\nTABLE\n2\nLAYER\n70\n" << layers.size() << "\n";
    for (const auto& [name, colour] : layers)
        out << "0\nLAYER\n2\n" << name << "\n70\n0\n62\n" << colour << "\n6\nCONTINUOUS\n";
    out << "0\nENDTAB\n0\nENDSEC\n";
    out << "0\nSECTION\n2\nENTITIES\n";
    for (const TopoDS_Face& f : fo.profile) {
        const TopoDS_Wire outer = outerWireOf(f);
        for (TopExp_Explorer wx(f, TopAbs_WIRE); wx.More(); wx.Next())
            wire(wx.Current().IsSame(outer) ? "OUTER_PROFILES" : "INTERIOR_PROFILES", wx.Current());
    }
    for (const TopoDS_Wire& w : fo.up)
        wire("FEATURE_PROFILES", w);
    for (const TopoDS_Wire& w : fo.down)
        wire("FEATURE_PROFILES_DOWN", w);
    for (const SheetBend& b : bends) {
        const auto a = flatten(b.a), e = flatten(b.b);
        line("BEND", a, e);
        // Its flat length either side (the allowance: the neutral surface's arc).
        const double half = 0.5 * b.angle * (b.radius + k * fo.thickness);
        const double len = std::hypot(e[0] - a[0], e[1] - a[1]);
        if (len < 1e-9)
            continue;
        const double ux = -(e[1] - a[1]) / len * half, uy = (e[0] - a[0]) / len * half;
        for (const double sgn : {-1.0, 1.0})
            line("BEND_EXTENT", {a[0] + sgn * ux, a[1] + sgn * uy}, {e[0] + sgn * ux, e[1] + sgn * uy});
    }
    out << "0\nENDSEC\n0\nEOF\n";
    const std::string tmp = path + ".part";
    {
        std::ofstream f(tmp, std::ios::binary);
        f << out.str();
        if (!f)
            throw std::runtime_error("couldn't write " + path);
    }
    std::remove(path.c_str());
    if (std::rename(tmp.c_str(), path.c_str()) != 0)
        throw std::runtime_error("couldn't write " + path);
}

namespace features {

namespace {

SheetInfo infoFor(const BuildContext& ctx, const Body& b)
{
    const auto it = ctx.state.sheets.find(b.id);
    if (it != ctx.state.sheets.end())
        return it->second;
    SheetInfo s;
    s.thickness = 0;   // measured
    s.radius = ctx.state.sheetRule.radius;
    s.k = ctx.state.sheetRule.k;
    return s;
}

void remember(BuildContext& ctx, const std::string& id, SheetInfo info)
{
    ctx.state.sheets[id] = std::move(info);
}

SheetInfo fromRule(const BuildContext& ctx)
{
    SheetInfo s;
    s.thickness = ctx.state.sheetRule.thickness;
    s.radius = ctx.state.sheetRule.radius;
    s.k = ctx.state.sheetRule.k;
    return s;
}

// A face drawn in a plane: from `start`, each step a line or an arc through `mid` to `to`.
struct Outline {
    BRepBuilderAPI_MakeWire wire;
    gp_Pnt at;
    explicit Outline(const gp_Pnt& start) : at(start) {}
    void lineTo(const gp_Pnt& to)
    {
        if (at.Distance(to) < 1e-9)
            return;
        wire.Add(BRepBuilderAPI_MakeEdge(at, to).Edge());
        at = to;
    }
    void arcTo(const gp_Pnt& mid, const gp_Pnt& to)
    {
        if (at.Distance(to) < 1e-9)
            return;
        wire.Add(BRepBuilderAPI_MakeEdge(GC_MakeArcOfCircle(at, mid, to).Value()).Edge());
        at = to;
    }
    TopoDS_Face face()
    {
        if (!wire.IsDone())
            throw FeatureError("the profile wouldn't close");
        BRepBuilderAPI_MakeFace mk(wire.Wire(), true);
        if (!mk.IsDone())
            throw FeatureError("the profile isn't flat");
        return mk.Face();
    }
};

void buildRule(BuildContext& ctx)
{
    const Json& d = ctx.feature.data;
    SheetRule r = ctx.state.sheetRule;
    if (d.contains("thickness"))
        r.thickness = ctx.length(d["thickness"]);
    r.radius = d.contains("bend_radius") ? ctx.length(d["bend_radius"]) : r.thickness;
    if (d.contains("k_factor"))
        r.k = ctx.number(d["k_factor"]);
    if (r.thickness <= 0)
        throw FeatureError("'thickness' must be above zero");
    if (r.radius < 0)
        throw FeatureError("'bend_radius' can't be below zero");
    if (r.k < 0 || r.k > 1)
        throw FeatureError("'k_factor' must be from 0 to 1");
    ctx.state.sheetRule = r;
}

void buildPlate(BuildContext& ctx)
{
    const Json& d = ctx.feature.data;
    const SketchGeometry& sk = sketchFor(ctx, d["profiles"]);
    const auto profiles = chooseProfiles(ctx, sk, d["profiles"]);
    if (profiles.empty())
        throw FeatureError("'profiles': no closed profiles");
    const SheetInfo rule = fromRule(ctx);
    gp_Dir n = sk.frame.Direction();
    if (d.value("flip", false))
        n.Reverse();
    for (const Profile* p : profiles) {
        BRepPrimAPI_MakePrism prism(p->face, gp_Vec(n) * rule.thickness);
        if (!prism.IsDone())
            throw FeatureError("the plate failed in the kernel");
        const std::string id = ctx.addBody(prism.Shape());
        remember(ctx, id, rule);
    }
    // A plate a region: regions that touch (an outline cut up by curves crossing it: a DXF's holes landing across it)
    // make plates side by side, slivers nobody wants. Said, not silently made.
    if (profiles.size() > 1) {
        std::vector<TopoDS_Face> faces;
        for (const Profile* p : profiles)
            faces.push_back(p->face);
        const size_t outlines = outlinesOf(faces);
        if (outlines < profiles.size()) {
            std::ostringstream m;
            m << profiles.size() << " bodies from " << (outlines == 1 ? std::string("one outline") : std::to_string(outlines) + " outlines")
              << ": curves crossing it? (its regions touch, and each is a plate of its own: pick the regions you mean, or take "
                 "the crossing curves out)";
            ctx.warn(m.str());
        }
    }
}

// A wall on one straight edge of a sheet, worked out before it's built. In the plane square to the edge: x out of the sheet
// past the edge, y up the way it bends (the sheet is y in [-t, 0], y = 0 its face on the bend's inside); a along the edge
// from its first end. s: where the bend starts along x (0: at the edge, Fusion's Adjacent; below 0 the sheet is cut back
// to it, above 0 it's carried on flat to it).
struct WallFrame {
    gp_Pnt p0;
    gp_Dir axis, n, out, up;
    gp_Pnt base0;
    double length = 0, t = 0, r = 0, angle = kPi / 2, s = 0;

    gp_Pnt at(double a, double x, double y) const { return base0.Translated(gp_Vec(axis) * a + gp_Vec(out) * x + gp_Vec(up) * y); }
    gp_Vec w() const { return gp_Vec(out) * std::cos(angle) + gp_Vec(up) * std::sin(angle); }   // up the wall
    gp_Vec m() const { return gp_Vec(out) * std::sin(angle) - gp_Vec(up) * std::cos(angle); }   // across it, inside to outside
    gp_Pnt onCircle(double a, double radius, double phi) const { return at(a, s + radius * std::sin(phi), r - radius * std::cos(phi)); }
    gp_Pnt innerEnd(double a) const { return onCircle(a, r, angle); }   // where the straight wall starts, its inside face
    gp_Pnt outerEnd(double a) const { return onCircle(a, r + t, angle); }
    double along(const gp_Pnt& q) const { return gp_Vec(base0, q).Dot(gp_Vec(axis)); }
    // How far up the wall (from where it starts) a height measured from `datum` begins: the virtual sharps' setback.
    double sharpOffset(const std::string& datum) const
    {
        if (datum == "inside")
            return r * std::tan(angle / 2);
        if (datum == "outside")
            return (r + t) * std::tan(angle / 2);
        return 0;
    }
};

WallFrame wallFrame(const TopoDS_Shape& shape, const TopoDS_Edge& edge, const SheetInfo& info, double angle, bool flip)
{
    BRepAdaptor_Curve curve(edge);
    if (curve.GetType() != GeomAbs_Line)
        throw FeatureError("'edges': a flange goes on a straight edge");
    WallFrame f;
    f.p0 = curve.Value(curve.FirstParameter());
    const gp_Pnt p1 = curve.Value(curve.LastParameter());
    const gp_Vec along(f.p0, p1);
    f.length = along.Magnitude();
    if (f.length < 1e-9)
        throw FeatureError("'edges': an edge of no length");
    f.axis = gp_Dir(along);
    // The edge's two faces: the sheet's flat side, and its thin end.
    TopTools_IndexedDataMapOfShapeListOfShape map;
    TopExp::MapShapesAndAncestors(shape, TopAbs_EDGE, TopAbs_FACE, map);
    if (!map.Contains(edge) || map.FindFromKey(edge).Extent() != 2)
        throw FeatureError("'edges': a flange goes on an edge between two faces");
    const gp_Pnt mid = curve.Value(0.5 * (curve.FirstParameter() + curve.LastParameter()));
    TopoDS_Face a = TopoDS::Face(map.FindFromKey(edge).First()), b = TopoDS::Face(map.FindFromKey(edge).Last());
    if (BRepAdaptor_Surface(a).GetType() != GeomAbs_Plane || BRepAdaptor_Surface(b).GetType() != GeomAbs_Plane)
        throw FeatureError("'edges': a flange goes on an edge between flat faces");
    if (areaOf(a) < areaOf(b))
        std::swap(a, b);
    f.n = normalAt(a, mid);
    f.out = normalAt(b, mid);
    if (std::abs(gp_Vec(f.n).Dot(gp_Vec(f.out))) > 1e-6)
        throw FeatureError("'edges': a flange goes on a square edge");
    // The end's width across the sheet is the thickness.
    f.t = info.thickness > 0 ? info.thickness : areaOf(b) / f.length;
    f.r = info.radius;
    f.angle = angle;
    f.up = flip ? f.n.Reversed() : f.n;
    const gp_Pnt base = flip ? mid.Translated(gp_Vec(f.n) * -f.t) : mid;
    f.base0 = base.Translated(gp_Vec(f.axis) * -(f.length / 2));
    return f;
}

// The bend from a0 to a1 along the edge, with `straight` of wall past it (0: the bend alone), as a solid to join on.
TopoDS_Shape bendPiece(const WallFrame& f, double a0, double a1, double straight)
{
    const double half = f.angle / 2, sx = std::min(0.0, f.s);
    Outline o(f.at(a0, sx, -f.t));
    o.lineTo(f.at(a0, f.s, -f.t));
    o.arcTo(f.onCircle(a0, f.r + f.t, half), f.outerEnd(a0));
    const gp_Vec wall = f.w() * straight;
    o.lineTo(f.outerEnd(a0).Translated(wall));
    o.lineTo(f.innerEnd(a0).Translated(wall));
    o.lineTo(f.innerEnd(a0));
    if (f.r > 1e-9)
        o.arcTo(f.onCircle(a0, f.r, half), f.at(a0, f.s, 0));
    else
        o.lineTo(f.at(a0, f.s, 0));
    o.lineTo(f.at(a0, sx, 0));
    o.lineTo(f.at(a0, sx, -f.t));
    BRepPrimAPI_MakePrism prism(o.face(), gp_Vec(f.axis) * (a1 - a0));
    if (!prism.IsDone())
        throw FeatureError("the flange failed in the kernel");
    return prism.Shape();
}

// What of the sheet a bend starting before the edge (s < 0) takes the place of, from a0 to a1.
TopoDS_Shape baseCut(const WallFrame& f, double a0, double a1)
{
    const double e = 1e-3 * std::max(1.0, f.t);
    Outline o(f.at(a0, f.s, -f.t - e));
    o.lineTo(f.at(a0, e, -f.t - e));
    o.lineTo(f.at(a0, e, e));
    o.lineTo(f.at(a0, f.s, e));
    o.lineTo(f.at(a0, f.s, -f.t - e));
    BRepPrimAPI_MakePrism prism(o.face(), gp_Vec(f.axis) * (a1 - a0));
    if (!prism.IsDone())
        throw FeatureError("the flange failed in the kernel");
    return prism.Shape();
}

// A bend relief from a0 to a1 along the edge: the sheet cut away from `depth` before where the bend starts out past the edge.
TopoDS_Shape reliefCut(const WallFrame& f, double a0, double a1, double depth)
{
    const double e = 1e-3 * std::max(1.0, f.t);
    const double x0 = std::min(f.s, 0.0) - depth, x1 = std::max(f.s, 0.0) + e;
    Outline o(f.at(a0, x0, -f.t - e));
    o.lineTo(f.at(a0, x1, -f.t - e));
    o.lineTo(f.at(a0, x1, e));
    o.lineTo(f.at(a0, x0, e));
    o.lineTo(f.at(a0, x0, -f.t - e));
    BRepPrimAPI_MakePrism prism(o.face(), gp_Vec(f.axis) * (a1 - a0));
    if (!prism.IsDone())
        throw FeatureError("the bend relief failed in the kernel");
    return prism.Shape();
}

// A wall drawn from a sketch's regions (Fusion's flange from a profile, SolidWorks' Edit Flange Profile, Inventor's contour
// on the wall). A sketch on the sheet's plane: the wall drawn folded down flat over the edge, its distance out from the edge
// its height from the datum. A sketch parallel to the wall: drawn on the wall as it stands, projected onto it. Either way
// what lies below the bend's end is left out, and the bend runs along the edge where the outline meets it.
struct ProfileWall {
    std::vector<std::pair<double, double>> spans;   // along the edge, where walls meet the bend
    std::vector<TopoDS_Shape> walls;
    double top = 0;                                 // the highest point, up the wall from where it starts
};

ProfileWall profileWall(const WallFrame& f, const std::vector<TopoDS_Face>& faces, const gp_Dir& sketchNormal, double startUp)
{
    const gp_Vec w = f.w().Normalized(), m = f.m().Normalized();
    const bool flat = std::abs(gp_Vec(sketchNormal).Dot(gp_Vec(f.n))) > 1 - 1e-6;
    const bool onWall = !flat && std::abs(gp_Vec(sketchNormal).Dot(m)) > 1 - 1e-6;
    if (!flat && !onWall)
        throw FeatureError("'profile': draw the wall in a sketch on the sheet's plane (folded down flat over the edge) or on a plane "
                           "parallel to the wall");
    const gp_Pnt start = f.innerEnd(0);   // h = 0, a = 0
    ProfileWall out;
    Bnd_Box all;
    for (const TopoDS_Face& face : faces)
        BRepBndLib::Add(face, all);
    BRepBndLib::Add(BRepBuilderAPI_MakeEdge(f.p0, f.p0.Translated(gp_Vec(f.axis) * f.length)).Edge(), all);
    const double big = std::sqrt(all.SquareExtent()) * 4 + f.length + 100;
    // Above where the wall starts.
    const TopoDS_Face floor = BRepBuilderAPI_MakeFace(gp_Pln(gp_Ax3(start, gp_Dir(w), f.axis)), -big, big, -big, big).Face();
    const TopoDS_Shape above = BRepPrimAPI_MakePrism(floor, w * big).Shape();
    std::vector<std::pair<double, double>> spans;
    std::vector<TopoDS_Shape> slabs;
    for (const TopoDS_Face& face : faces) {
        BRepAdaptor_Surface fs(face);
        const gp_Pnt on = fs.Value(0.5 * (fs.FirstUParameter() + fs.LastUParameter()), 0.5 * (fs.FirstVParameter() + fs.LastVParameter()));
        gp_Trsf place;
        if (flat) {
            // Onto the edge's plane, then turned up about it: a point d out from the edge lands d - startUp up the wall.
            gp_Trsf down;
            down.SetTranslation(gp_Vec(f.n) * -gp_Vec(f.p0, on).Dot(gp_Vec(f.n)));
            const gp_Vec z1 = gp_Vec(f.axis).Crossed(gp_Vec(f.out)), z2 = gp_Vec(f.axis).Crossed(w);
            const gp_Ax3 from(f.p0, gp_Dir(z1), f.axis), to(start.Translated(w * -startUp), gp_Dir(z2), f.axis);
            gp_Trsf turn;
            turn.SetDisplacement(from, to);
            place = turn * down;
        } else {
            place.SetTranslation(m * -gp_Vec(start, on).Dot(m));
        }
        const TopoDS_Shape moved = BRepBuilderAPI_Transform(face, place, true).Shape();
        BRepPrimAPI_MakePrism thick(moved, m * f.t);
        if (!thick.IsDone())
            throw FeatureError("'profile': the wall failed in the kernel");
        slabs.push_back(thick.Shape());
    }
    {
        // The regions together (a lobe crossing the leg is three regions, one wall), then what's above the bend's end.
        BRepAlgoAPI_Common clip(fuseAll(slabs), above);
        clip.SetFuzzyValue(1e-7);
        clip.Build();
        if (!clip.IsDone() || clip.HasErrors())
            throw FeatureError("'profile': the wall failed in the kernel");
        for (TopExp_Explorer ex(clip.Shape(), TopAbs_SOLID); ex.More(); ex.Next()) {
            const TopoDS_Shape solid = ex.Current();
            // Its foot: faces on the floor, looking down it.
            double lo = 1e300, hi = -1e300;
            for (TopExp_Explorer fx(solid, TopAbs_FACE); fx.More(); fx.Next()) {
                const TopoDS_Face g = TopoDS::Face(fx.Current());
                BRepAdaptor_Surface gs(g);
                if (gs.GetType() != GeomAbs_Plane)
                    continue;
                const gp_Pln pl = gs.Plane();
                if (std::abs(gp_Vec(pl.Axis().Direction()).Dot(w)) < 1 - 1e-6 || std::abs(gp_Vec(start, pl.Location()).Dot(w)) > 1e-5)
                    continue;
                for (TopExp_Explorer vx(g, TopAbs_VERTEX); vx.More(); vx.Next()) {
                    const double a = f.along(BRep_Tool::Pnt(TopoDS::Vertex(vx.Current())));
                    lo = std::min(lo, a);
                    hi = std::max(hi, a);
                }
            }
            const double tol = 1e-5 * std::max(1.0, f.length);
            if (hi - lo < 1e-6 || hi < -tol || lo > f.length + tol)
                continue;   // not standing on this edge (another edge's wall in the same sketch, or the sheet itself)
            if (lo < -tol || hi > f.length + tol) {
                std::ostringstream msg;
                msg << std::fixed << std::setprecision(3) << "'profile': the wall runs past the edge's end (its foot is " << lo << " to " << hi
                    << " mm along an edge " << f.length << " mm long)";
                throw FeatureError(msg.str());
            }
            spans.emplace_back(std::max(lo, 0.0), std::min(hi, f.length));
            out.walls.push_back(solid);
            for (TopExp_Explorer vx(solid, TopAbs_VERTEX); vx.More(); vx.Next())
                out.top = std::max(out.top, gp_Vec(start, BRep_Tool::Pnt(TopoDS::Vertex(vx.Current()))).Dot(w));
        }
    }
    if (out.walls.empty())
        throw FeatureError(flat ? "'profile': no region of the sketch reaches the edge past the bend (draw the wall out from the edge, "
                                  "its foot on the edge line)"
                                : "'profile': no region of the sketch reaches down to the bend");
    std::sort(spans.begin(), spans.end());
    for (const auto& sp : spans) {
        if (!out.spans.empty() && sp.first <= out.spans.back().second + 1e-6)
            out.spans.back().second = std::max(out.spans.back().second, sp.second);
        else
            out.spans.push_back(sp);
    }
    return out;
}

Json pointJson(const gp_Pnt& p)
{
    return Json::array({p.X(), p.Y(), p.Z()});
}

Json dirJson(const gp_Vec& v)
{
    const gp_Dir d(v);
    return Json::array({d.X(), d.Y(), d.Z()});
}

void buildWalls(BuildContext& ctx)
{
    const Json& d = ctx.feature.data;
    const auto given = [&](const char* key) { return d.contains(key) && !d[key].is_null(); };
    const bool hasProfile = given("profile"), hasTo = given("to"), hasAlign = given("align_to");
    double height = 0;
    if (!hasProfile && !hasTo) {
        height = ctx.length(required(d, "height"));
        if (height <= 0)
            throw FeatureError("'height' must be above zero");
    }
    const double angle = d.contains("angle") ? ctx.angle(d["angle"]) : kPi / 2;
    if (angle <= 1e-3 || angle >= kPi)
        throw FeatureError("'angle' must be between 0 and 180 degrees");
    const bool flip = d.value("flip", false);
    const std::string datum = stringOr(d, "datum", "tangent");
    if (datum != "tangent" && datum != "inside" && datum != "outside")
        throw FeatureError("'datum' must be tangent, inside or outside");
    // Where the wall stands against the edge (Fusion's Bend Position, SolidWorks' Flange Position): "adjacent", the bend
    // starting at the edge (the sheet carried on by it); "inside", the wall's outside face where the edge was (the outer
    // virtual sharp on it: the sheet cut back); "outside", its inside face there (the inner virtual sharp on it).
    const std::string position = stringOr(d, "position", "adjacent");
    if (position != "adjacent" && position != "inside" && position != "outside")
        throw FeatureError("'position' must be adjacent, inside or outside");
    if (hasAlign && position != "adjacent")
        throw FeatureError("'align_to': give a position or a face to align to, not both");
    const std::string align = stringOr(d, "align", "outside");
    if (align != "inside" && align != "outside")
        throw FeatureError("'align' must be inside or outside (which face of the wall lands on 'align_to')");
    // How much of each edge the wall covers (Fusion's / Inventor's width extents), from its first end (other_end: its
    // last): the whole edge, a width centred on it, two offsets in from its ends, or a width at an offset from one end.
    const std::string extent = stringOr(d, "extent", "full");
    if (extent != "full" && extent != "symmetric" && extent != "offsets" && extent != "from_end")
        throw FeatureError("'extent' must be full, symmetric, offsets or from_end");
    if (hasProfile && extent != "full")
        throw FeatureError("'extent': a wall from a profile is as wide as its outline");
    const auto lengthOr = [&](const char* key, double fallback) { return given(key) ? ctx.length(d[key]) : fallback; };
    const double width = extent == "symmetric" || extent == "from_end" ? ctx.length(required(d, "width")) : 0;
    const double offset1 = lengthOr("offset1", 0), offset2 = lengthOr("offset2", 0);
    if ((extent == "symmetric" || extent == "from_end") && width <= 0)
        throw FeatureError("'width' must be above zero");
    if (offset1 < 0 || offset2 < 0)
        throw FeatureError(std::string(offset1 < 0 ? "'offset1'" : "'offset2'") + " can't be below zero");
    const bool otherEnd = d.value("other_end", false);
    // Bend relief (Fusion's, from its rule): a rectangular notch beside each end of a bend that stops short of its edge's end.
    const std::string relief = stringOr(d, "relief", "none");
    if (relief != "none" && relief != "rectangular")
        throw FeatureError("'relief' must be none or rectangular");
    // The part of an edge `length` long the wall covers: how far in from its first end and from its last.
    const auto span = [&](double length, double& in0, double& in1) {
        double a = 0, b = length;   // from the chosen end
        if (extent == "symmetric") {
            a = (length - width) / 2;
            b = (length + width) / 2;
        } else if (extent == "offsets") {
            a = offset1;
            b = length - offset2;
        } else if (extent == "from_end") {
            a = offset1;
            b = offset1 + width;
        }
        const double tol = 1e-6 * std::max(1.0, length);
        if (a < -tol || b > length + tol) {
            std::ostringstream m;
            m << std::setprecision(4) << "'" << (extent == "symmetric" ? "width" : extent == "offsets" ? "offset1" : "width")
              << "': the flange runs past the edge's end (the edge is " << length << " mm)";
            throw FeatureError(m.str());
        }
        if (b - a < 1e-6)
            throw FeatureError("'offset1': the offsets leave nothing of the edge");
        in0 = std::max(a, 0.0);
        in1 = std::max(length - b, 0.0);
        if (otherEnd)
            std::swap(in0, in1);
    };
    gp_Ax3 toPlane, alignPlane;
    if (hasTo)
        toPlane = ctx.plane(d["to"], "to");
    if (hasAlign)
        alignPlane = ctx.plane(d["align_to"], "align_to");
    std::vector<TopoDS_Face> profileFaces;
    gp_Dir sketchNormal;
    if (hasProfile) {
        const SketchGeometry& sk = sketchFor(ctx, d["profile"], "profile");
        for (const Profile* p : chooseProfiles(ctx, sk, d["profile"], false))
            profileFaces.push_back(p->face);
        if (profileFaces.empty())
            throw FeatureError("'profile': no closed profiles");
        sketchNormal = sk.frame.Direction();
    }
    struct Item {
        Body body;
        std::vector<std::pair<TopoDS_Edge, int>> edges;
    };
    std::map<std::string, Item> byBody;
    for (const auto& h : ctx.resolve(required(d, "edges"), "edges"))
        for (int e : h.topo) {
            auto it = byBody.find(h.body->id);
            if (it == byBody.end())
                it = byBody.emplace(h.body->id, Item{*h.body, {}}).first;
            it->second.edges.emplace_back(TopoDS::Edge(h.body->topology()->edges(e + 1)), e);
        }
    Json walls = Json::array();
    for (auto& [id, item] : byBody) {
        SheetInfo info = infoFor(ctx, item.body);
        if (d.contains("radius"))
            info.radius = ctx.length(d["radius"]);
        if (info.radius < 0)
            throw FeatureError("'radius' can't be below zero");
        std::vector<TopoDS_Shape> pieces, cuts;
        double t = info.thickness;
        // Edges meeting at a corner each stop short, or their walls would run into each other.
        for (const auto& [e, topo] : item.edges) {
            SheetInfo here = info;
            here.thickness = t;
            WallFrame f = wallFrame(item.body.shape, e, here, angle, flip);
            t = f.t;
            if (position == "inside")
                f.s = -(f.r + f.t) * std::tan(angle / 2);
            else if (position == "outside")
                f.s = -f.r * std::tan(angle / 2);
            if (hasAlign) {
                // The face asked for on the plane: the bend moved along the sheet till it's there.
                const gp_Vec nrm(alignPlane.Direction()), m = f.m().Normalized();
                if (std::abs(nrm.Dot(m)) < 1 - 1e-6)
                    throw FeatureError("'align_to': it isn't parallel to the wall (the wall's faces can't land on it)");
                const double across = gp_Vec(f.out).Dot(nrm);
                if (std::abs(across) < 1e-6)
                    throw FeatureError("'align_to': moving the bend along the sheet can't bring the wall onto it");
                f.s = 0;
                const gp_Pnt face = align == "inside" ? f.innerEnd(0) : f.outerEnd(0);
                f.s = gp_Vec(face, alignPlane.Location()).Dot(nrm) / across;
            }
            const double startUp = f.sharpOffset(datum);
            std::vector<std::pair<double, double>> spans;
            double top = 0;
            if (hasProfile) {
                ProfileWall pw = profileWall(f, profileFaces, sketchNormal, startUp);
                spans = pw.spans;
                for (const auto& [a0, a1] : spans)
                    pieces.push_back(bendPiece(f, a0, a1, 0));
                for (const TopoDS_Shape& s : pw.walls)
                    pieces.push_back(s);
                top = pw.top;
            } else {
                TopoDS_Vertex v0, v1;
                TopExp::Vertices(e, v0, v1, false);
                const bool firstIsV0 = BRep_Tool::Pnt(v0).Distance(f.p0) < 1e-6;
                const auto shared = [&, &e = e](const TopoDS_Vertex& v) {
                    for (const auto& [o, ot] : item.edges) {
                        if (o.IsSame(e))
                            continue;
                        TopoDS_Vertex a, b;
                        TopExp::Vertices(o, a, b, false);
                        if (a.IsSame(v) || b.IsSame(v))
                            return true;
                    }
                    return false;
                };
                const double trim = f.r + f.t * 1.1;
                double in0 = 0, in1 = 0;
                span(f.length, in0, in1);
                const double trim0 = std::max(in0, shared(firstIsV0 ? v0 : v1) ? trim : 0.0);
                const double trim1 = std::max(in1, shared(firstIsV0 ? v1 : v0) ? trim : 0.0);
                if (f.length - trim0 - trim1 < 1e-6)
                    throw FeatureError("'edges': no room for a flange between its neighbours");
                double straight = height - startUp;
                if (hasTo) {
                    // Up to the plane: where the middle of the wall's end meets it.
                    const double am = 0.5 * (trim0 + f.length - trim1);
                    const gp_Pnt c((f.innerEnd(am).XYZ() + f.outerEnd(am).XYZ()) / 2);
                    const gp_Vec nrm(toPlane.Direction()), w = f.w().Normalized();
                    if (std::abs(nrm.Dot(w)) < 1e-6)
                        throw FeatureError("'to': the plane runs along the wall, which never reaches it");
                    straight = gp_Vec(c, toPlane.Location()).Dot(nrm) / nrm.Dot(w);
                    if (std::abs(nrm.Dot(w)) < 1 - 1e-6)
                        ctx.warn("'to': the plane isn't square to the wall: the middle of the wall's end is on it");
                }
                if (straight < -1e-9)
                    throw FeatureError(hasTo ? "'to': the plane is below where the wall starts (the bend alone goes past it)"
                                             : "'height' is less than the bend takes");
                straight = std::max(straight, 0.0);
                spans = {{trim0, f.length - trim1}};
                pieces.push_back(bendPiece(f, trim0, f.length - trim1, straight));
                top = straight;
            }
            if (f.s < -1e-9)
                for (const auto& [a0, a1] : spans)
                    cuts.push_back(baseCut(f, a0, a1));
            if (relief != "none") {
                // Where a bend ends short of its edge's end, a notch into the sheet beside it, so it doesn't tear there.
                const double rw = given("relief_width") ? ctx.length(d["relief_width"]) : f.t;
                const double rd = given("relief_depth") ? ctx.length(d["relief_depth"]) : f.r + f.t;
                if (rw <= 0 || rd <= 0)
                    throw FeatureError(std::string(rw <= 0 ? "'relief_width'" : "'relief_depth'") + " must be above zero");
                const double tol = 1e-6 * std::max(1.0, f.length);
                for (const auto& [a0, a1] : spans) {
                    if (a0 > tol)
                        cuts.push_back(reliefCut(f, std::max(0.0, a0 - rw), a0, rd));
                    if (a1 < f.length - tol)
                        cuts.push_back(reliefCut(f, a1, std::min(f.length, a1 + rw), rd));
                }
            }
            // Where its faces land, to check against what it should sit on: at the middle of the first span, where the wall starts.
            const double am = 0.5 * (spans.front().first + spans.front().second);
            const gp_Vec w = f.w().Normalized(), m = f.m().Normalized();
            const gp_Pnt inner = f.innerEnd(am), outer = f.outerEnd(am);
            const gp_Pnt topAt((inner.XYZ() + outer.XYZ()) / 2 + w.XYZ() * top);
            Json wall{{"body", id},
                      {"edge", topo},
                      {"bend_start", f.s},
                      {"inner", {{"point", pointJson(inner)}, {"normal", dirJson(-m)}}},
                      {"outer", {{"point", pointJson(outer)}, {"normal", dirJson(m)}}},
                      {"top", {{"point", pointJson(topAt)}, {"normal", dirJson(w)}}},
                      {"spans", spans},
                      {"top_above_sheet", {{"inside", gp_Vec(f.at(am, 0, 0), topAt).Dot(gp_Vec(f.up))},
                                           {"outside", gp_Vec(f.at(am, 0, -f.t), topAt).Dot(gp_Vec(f.up))}}}};
            if (std::abs(std::cos(angle)) < 1e-9)   // square: how far past the edge each face is
                wall["past_edge"] = {{"inner", gp_Vec(f.at(am, 0, 0), inner).Dot(gp_Vec(f.out))},
                                     {"outer", gp_Vec(f.at(am, 0, 0), outer).Dot(gp_Vec(f.out))}};
            walls.push_back(std::move(wall));
        }
        info.thickness = t;
        TopoDS_Shape base = item.body.shape;
        for (const TopoDS_Shape& c : cuts) {
            BRepAlgoAPI_Cut cut(base, c);
            cut.SetFuzzyValue(1e-6);
            cut.Build();
            if (!cut.IsDone() || cut.HasErrors())
                throw FeatureError("cutting the sheet back for the bend failed in the kernel");
            base = cut.Shape();
        }
        pieces.insert(pieces.begin(), base);
        TopoDS_Shape result = fused(pieces);
        if (solidsOf(result).size() > 1)
            ctx.warn("the walls don't join the sheet as one solid (" + std::to_string(solidsOf(result).size()) + " pieces)");
        ctx.setBody(item.body, {result, nullptr});
        remember(ctx, id, info);
    }
    ctx.record.details["walls"] = std::move(walls);
}

void buildFlange(BuildContext& ctx)
{
    const Json& d = ctx.feature.data;
    try {
        if (d.contains("profiles") && !d["profiles"].is_null())
            buildPlate(ctx);
        else
            buildWalls(ctx);
    } catch (const Standard_Failure& e) {
        throw FeatureError(std::string("the flange failed in the kernel: ") + e.GetMessageString());
    }
}

void buildContour(BuildContext& ctx)
{
    const Json& d = ctx.feature.data;
    const SheetInfo info = [&] {
        SheetInfo s = fromRule(ctx);
        if (d.contains("radius"))
            s.radius = ctx.length(d["radius"]);
        return s;
    }();
    const double width = ctx.length(required(d, "width"));
    if (width <= 0)
        throw FeatureError("'width' must be above zero");
    const TopoDS_Wire chain = chainWire(ctx, required(d, "curves"), "curves");
    std::vector<gp_Pnt> pts;
    for (BRepTools_WireExplorer ex(chain); ex.More(); ex.Next()) {
        BRepAdaptor_Curve c(ex.Current());
        if (c.GetType() != GeomAbs_Line)
            throw FeatureError("'curves': a contour flange takes straight lines (its corners become the bends)");
        const bool rev = ex.Current().Orientation() == TopAbs_REVERSED;
        const gp_Pnt a = c.Value(rev ? c.LastParameter() : c.FirstParameter()), b = c.Value(rev ? c.FirstParameter() : c.LastParameter());
        if (pts.empty())
            pts.push_back(a);
        pts.push_back(b);
    }
    if (pts.size() < 2)
        throw FeatureError("'curves': at least one line");
    if (pts.front().Distance(pts.back()) < 1e-7)
        throw FeatureError("'curves': a contour flange is open: it needs a gap to unfold");
    // The plane it lies in.
    gp_Dir normal;
    {
        const Json& curves = d["curves"];
        const Json& first = curves.is_array() ? curves[0] : curves;
        const FeaturePtr f = first.contains("sketch") ? ctx.def.sketchFeature(first["sketch"].get<std::string>()) : nullptr;
        const auto it = f ? ctx.state.sketches.find(f->id) : ctx.state.sketches.end();
        if (it == ctx.state.sketches.end() || !it->second)
            throw FeatureError("'curves': sketch lines");
        normal = it->second->frame.Direction();
    }
    const double t = info.thickness, r = info.radius;
    // Which side of the line the sheet lies on.
    const double side = d.value("flip", false) ? -1 : 1;
    const auto left = [&](const gp_Vec& dir) { return gp_Vec(normal).Crossed(dir).Normalized() * side; };
    struct Corner {
        gp_Pnt a0, a1, amid, b0, b1, bmid;   // the two arcs: along the line, and on the far side
        bool bent = false;
    };
    std::vector<gp_Vec> dirs;
    for (size_t i = 0; i + 1 < pts.size(); ++i)
        dirs.push_back(gp_Vec(pts[i], pts[i + 1]).Normalized());
    std::vector<Corner> corners(pts.size());
    std::vector<double> usedStart(pts.size(), 0), usedEnd(pts.size(), 0);
    for (size_t i = 1; i + 1 < pts.size(); ++i) {
        const gp_Vec d0 = dirs[i - 1], d1 = dirs[i];
        const double turnCross = gp_Vec(normal).Dot(d0.Crossed(d1)) * side;
        const double dotv = std::clamp(d0.Dot(d1), -1.0, 1.0);
        const double delta = std::acos(dotv);
        if (delta < 1e-6)
            continue;
        if (delta > kPi - 1e-3)
            throw FeatureError("'curves': a corner folds back on itself");
        const bool towards = turnCross > 0;   // towards the sheet's side: this line is the outside
        const double rRef = towards ? r + t : r, rFar = towards ? r : r + t;
        const double setback = rRef * std::tan(delta / 2);
        Corner c;
        c.bent = true;
        const gp_Vec m0 = left(d0), m1 = left(d1);
        c.a0 = pts[i].Translated(d0 * -setback);
        c.a1 = pts[i].Translated(d1 * setback);
        const gp_Vec toCentre = (towards ? m0 : m0 * -1) * rRef;
        const gp_Pnt centre = c.a0.Translated(toCentre);
        const gp_Vec bisect = (gp_Vec(centre, c.a0).Normalized() + gp_Vec(centre, c.a1).Normalized()).Normalized();
        c.amid = centre.Translated(bisect * rRef);
        c.b0 = c.a0.Translated(m0 * t);
        c.b1 = c.a1.Translated(m1 * t);
        c.bmid = centre.Translated(bisect * rFar);
        corners[i] = c;
        usedEnd[i - 1] += setback;
        usedStart[i] += setback;
    }
    for (size_t i = 0; i + 1 < pts.size(); ++i)
        if (usedStart[i] + usedEnd[i] > pts[i].Distance(pts[i + 1]) + 1e-9)
            throw FeatureError("'curves': a line is too short for the bends at its ends");
    Outline o(pts.front());
    for (size_t i = 1; i + 1 < pts.size(); ++i) {
        if (corners[i].bent) {
            o.lineTo(corners[i].a0);
            o.arcTo(corners[i].amid, corners[i].a1);
        } else {
            o.lineTo(pts[i]);
        }
    }
    o.lineTo(pts.back());
    o.lineTo(pts.back().Translated(left(dirs.back()) * t));
    for (size_t i = pts.size() - 2; i >= 1; --i) {
        if (corners[i].bent) {
            o.lineTo(corners[i].b1);
            o.arcTo(corners[i].bmid, corners[i].b0);
        } else {
            o.lineTo(pts[i].Translated(left(dirs[i]) * t));
        }
    }
    o.lineTo(pts.front().Translated(left(dirs.front()) * t));
    o.lineTo(pts.front());
    BRepPrimAPI_MakePrism prism(o.face(), gp_Vec(normal) * width);
    if (!prism.IsDone())
        throw FeatureError("the contour flange failed in the kernel");
    const std::string id = ctx.addBody(prism.Shape());
    remember(ctx, id, info);
}

void buildBend(BuildContext& ctx)
{
    const Json& d = ctx.feature.data;
    const auto hits = ctx.resolve(required(d, "face"), "face");
    if (hits.empty() || hits[0].topo.empty())
        throw FeatureError("'face': the flat face the line is on");
    const Body body = *hits[0].body;
    const TopoDS_Face face = TopoDS::Face(body.topology()->faces(hits[0].topo[0] + 1));
    if (BRepAdaptor_Surface(face).GetType() != GeomAbs_Plane)
        throw FeatureError("'face': a flat face");
    SheetInfo info = infoFor(ctx, body);
    if (info.thickness <= 0)
        info.thickness = measuredThickness(body.shape, face);
    if (d.contains("radius"))
        info.radius = ctx.length(d["radius"]);
    const double t = info.thickness, r = info.radius;
    const double angle = d.contains("angle") ? ctx.angle(d["angle"]) : kPi / 2;
    if (angle <= 1e-3 || angle >= kPi)
        throw FeatureError("'angle' must be between 0 and 180 degrees");
    const TopoDS_Wire lineWire = chainWire(ctx, required(d, "line"), "line");
    TopExp_Explorer lineEdge(lineWire, TopAbs_EDGE);
    BRepAdaptor_Curve line(TopoDS::Edge(lineEdge.Current()));
    if (line.GetType() != GeomAbs_Line)
        throw FeatureError("'line': a straight line");
    const gp_Pnt l0 = line.Value(line.FirstParameter());
    gp_Dir axisDir = line.Line().Direction();
    const gp_Pln pl = BRepAdaptor_Surface(face).Plane();
    const gp_Dir n = normalAt(face, pl.Location());
    if (std::abs(gp_Vec(n).Dot(gp_Vec(axisDir))) > 1e-6)
        throw FeatureError("'line': it must lie along the face");
    const double offPlane = gp_Vec(pl.Location(), l0).Dot(gp_Vec(n));
    gp_Pnt onFace = l0.Translated(gp_Vec(n) * -offPlane);
    // Which way it bends and which part moves.
    const bool flip = d.value("flip", false);
    gp_Dir out = n.Crossed(axisDir);
    const gp_Dir up = flip ? n.Reversed() : n;
    const double neutral = r + info.k * t;
    const double allowance = neutral * angle;
    // Where the line is in the bend's flat length: its start (the flat stays up to the line), its centre (a flat
    // pattern's BEND line, Fusion's: BEND_EXTENT lines half the allowance either side) or its end.
    const std::string at = stringOr(d, "at", "start");
    if (at != "start" && at != "center" && at != "end")
        throw FeatureError("'at' must be start, center or end");
    const double back = at == "center" ? allowance / 2 : at == "end" ? allowance : 0;
    // Cut across the sheet at the line, and again where the bend's flat length ends.
    Bnd_Box box;
    BRepBndLib::Add(body.shape, box);
    const double size = std::sqrt(box.SquareExtent()) * 3 + 10;
    TopoDS_Face cutter = BRepBuilderAPI_MakeFace(gp_Pln(onFace, out), -size, size, -size, size).Face();
    const auto splitBy = [](const TopoDS_Shape& what, const TopoDS_Face& tool) {
        BRepAlgoAPI_Splitter split;
        TopTools_ListOfShape args, tools;
        args.Append(what);
        tools.Append(tool);
        split.SetArguments(args);
        split.SetTools(tools);
        split.Build();
        if (!split.IsDone() || split.HasErrors())
            throw FeatureError("the bend failed in the kernel");
        return split.Shape();
    };
    std::vector<TopoDS_Shape> keep, moving;
    const auto ahead = [&](const TopoDS_Shape& piece, const gp_Pnt& planeAt) {
        GProp_GProps g;
        BRepGProp::VolumeProperties(piece, g);
        return gp_Vec(planeAt, g.CentreOfMass()).Dot(gp_Vec(out)) > 0;
    };
    for (TopExp_Explorer ex(splitBy(body.shape, cutter), TopAbs_SOLID); ex.More(); ex.Next())
        (ahead(ex.Current(), onFace) ? moving : keep).push_back(ex.Current());
    if (moving.empty() || keep.empty())
        throw FeatureError("'line': the line doesn't divide the part");
    // The smaller part moves, whichever way the line was drawn; other_side, the larger.
    double vMoving = 0, vKeep = 0;
    for (const TopoDS_Shape& s : moving)
        vMoving += volumeOf(s);
    for (const TopoDS_Shape& s : keep)
        vKeep += volumeOf(s);
    if ((vMoving > vKeep) != d.value("other_side", false)) {
        out.Reverse();
        std::swap(moving, keep);
    }
    // The line in the bend's middle or at its end: the bend starts that much before it, on the side that stays.
    if (back > 1e-12) {
        onFace.Translate(gp_Vec(out) * -back);
        cutter = BRepBuilderAPI_MakeFace(gp_Pln(onFace, out), -size, size, -size, size).Face();
        moving.clear();
        keep.clear();
        for (TopExp_Explorer ex(splitBy(body.shape, cutter), TopAbs_SOLID); ex.More(); ex.Next())
            (ahead(ex.Current(), onFace) ? moving : keep).push_back(ex.Current());
        if (moving.empty() || keep.empty())
            throw FeatureError("'at': the bend would start past the part's edge (the line is too near it)");
    }
    // y = 0 is the sheet's surface on the side it bends towards.
    const gp_Pnt base = flip ? onFace.Translated(gp_Vec(n) * -t) : onFace;
    const gp_Pnt centre = base.Translated(gp_Vec(up) * r);
    // The section at the line: what the bend is the revolve of.
    TopoDS_Face section;
    double sectionArea = -1;
    for (const TopoDS_Shape& s : keep)
        for (TopExp_Explorer ex(s, TopAbs_FACE); ex.More(); ex.Next()) {
            const TopoDS_Face f = TopoDS::Face(ex.Current());
            BRepAdaptor_Surface fs(f);
            if (fs.GetType() != GeomAbs_Plane)
                continue;
            GProp_GProps g;
            BRepGProp::SurfaceProperties(f, g);
            if (std::abs(gp_Vec(onFace, g.CentreOfMass()).Dot(gp_Vec(out))) < 1e-6 && std::abs(gp_Vec(fs.Plane().Axis().Direction()).Dot(gp_Vec(out))) > 0.999 &&
                g.Mass() > sectionArea) {
                sectionArea = g.Mass();
                section = f;
            }
        }
    if (section.IsNull())
        throw FeatureError("the bend failed: no section at the line");
    // Rotation about the bend's axis that takes `out` towards `up`.
    gp_Ax1 axis(centre, axisDir);
    if (gp_Vec(axisDir).Crossed(gp_Vec(out)).Dot(gp_Vec(up)) < 0)
        axis.Reverse();
    gp_Trsf turn;
    turn.SetRotation(axis, angle);
    BRepPrimAPI_MakeRevol sweep(section, axis, angle, true);
    if (!sweep.IsDone())
        throw FeatureError("the bend failed in the kernel");
    // Past the bend's flat length, brought back to the line, turned with it.
    gp_Trsf backToLine;
    backToLine.SetTranslation(gp_Vec(out) * -allowance);
    const gp_Trsf place = turn * backToLine;
    std::vector<TopoDS_Shape> pieces = keep;
    pieces.push_back(sweep.Shape());
    const TopoDS_Face cutter2 = BRepBuilderAPI_MakeFace(gp_Pln(onFace.Translated(gp_Vec(out) * allowance), out), -size, size, -size, size).Face();
    const gp_Pnt second = onFace.Translated(gp_Vec(out) * allowance);
    int beyond = 0;
    for (const TopoDS_Shape& m : moving)
        for (TopExp_Explorer ex(splitBy(m, cutter2), TopAbs_SOLID); ex.More(); ex.Next())
            if (ahead(ex.Current(), second)) {
                pieces.push_back(BRepBuilderAPI_Transform(ex.Current(), place, true).Shape());
                ++beyond;
            }
    if (!beyond)
        ctx.warn("the bend takes all that's beyond the line: nothing is left past it");
    ctx.setBody(body, {fused(pieces), nullptr});
    remember(ctx, body.id, info);
}

const TopoDS_Face faceOr(BuildContext& ctx, const Json& d, const Body** body)
{
    TopoDS_Face face;
    if (d.contains("face") && !d["face"].is_null()) {
        const auto hits = ctx.resolve(d["face"], "face");
        if (hits.empty() || hits[0].topo.empty())
            throw FeatureError("'face': the face that stays where it is");
        *body = hits[0].body;
        face = TopoDS::Face(hits[0].body->topology()->faces(hits[0].topo[0] + 1));
    }
    return face;
}

std::vector<Body> flatTargets(BuildContext& ctx, const Json& d, const Body* picked)
{
    std::vector<Body> out;
    if (picked) {
        out.push_back(*picked);
        return out;
    }
    if (d.contains("bodies") && !d["bodies"].is_null()) {
        for (const Body* b : participants(ctx, d))
            out.push_back(*b);
        return out;
    }
    for (const auto& b : ctx.state.bodies)
        if (b && ctx.owns(*b) && ctx.state.sheets.count(b->id))
            out.push_back(*b);
    if (out.empty())
        throw FeatureError("there's no sheet metal part here");
    return out;
}

void buildUnfold(BuildContext& ctx)
{
    const Json& d = ctx.feature.data;
    const Body* picked = nullptr;
    const TopoDS_Face face = faceOr(ctx, d, &picked);
    for (const Body& b : flatTargets(ctx, d, picked)) {
        SheetInfo info = infoFor(ctx, b);
        if (info.flat)
            throw FeatureError(b.name + " is unfolded already: Refold it first");
        const FlatResult flat = flattenSheet(b.shape, face, info.thickness, info.k);
        info.thickness = flat.thickness;
        info.flat = true;
        info.folded = b.shape;
        info.unfolded = flat.shape;
        info.bends = flat.bends;
        info.flatPieces.clear();
        for (const auto& p : flat.pieces)
            if (p.plane)
                info.flatPieces.push_back({p.flat, p.trsf});
        info.flatNormal = flat.normal;
        ctx.setBody(b, {flat.shape, nullptr});
        remember(ctx, b.id, std::move(info));
    }
}

void buildRefold(BuildContext& ctx)
{
    const Json& d = ctx.feature.data;
    bool any = false;
    std::vector<Body> targets;
    if (d.contains("bodies") && !d["bodies"].is_null())
        for (const Body* b : participants(ctx, d))
            targets.push_back(*b);
    else
        for (const auto& b : ctx.state.bodies)
            if (b && ctx.owns(*b) && ctx.state.sheets.count(b->id) && ctx.state.sheets[b->id].flat)
                targets.push_back(*b);
    for (const Body& b : targets) {
        const auto it = ctx.state.sheets.find(b.id);
        if (it == ctx.state.sheets.end() || !it->second.flat) {
            ctx.warn(b.name + " isn't unfolded");
            continue;
        }
        SheetInfo info = it->second;
        TopoDS_Shape result = info.folded;
        // What's gone from the flat since: taken from the folded part, where it's on a flat stretch.
        BRepAlgoAPI_Cut gone(info.unfolded, b.shape);
        if (gone.IsDone() && !gone.HasErrors() && volumeOf(gone.Shape()) > 1e-6) {
            const double total = volumeOf(gone.Shape());
            double taken = 0;
            for (const auto& [flat, trsf] : info.flatPieces) {
                BRepPrimAPI_MakePrism zone(flat, gp_Vec(info.flatNormal) * -info.thickness);
                BRepAlgoAPI_Common part(gone.Shape(), zone.Shape());
                if (!part.IsDone() || part.HasErrors())
                    continue;
                const double v = volumeOf(part.Shape());
                if (v < 1e-9)
                    continue;
                taken += v;
                const TopoDS_Shape moved = BRepBuilderAPI_Transform(part.Shape(), trsf.Inverted(), true).Shape();
                BRepAlgoAPI_Cut cut(result, moved);
                cut.SetFuzzyValue(1e-6);
                cut.Build();
                if (cut.IsDone() && !cut.HasErrors())
                    result = cut.Shape();
            }
            if (taken < total * 0.999)
                ctx.warn(b.name + ": what was cut across a bend isn't carried over");
        }
        info.flat = false;
        info.folded = {};
        info.unfolded = {};
        info.flatPieces.clear();
        info.bends.clear();
        ctx.setBody(b, {result, nullptr});
        remember(ctx, b.id, std::move(info));
        any = true;
    }
    if (!any)
        throw FeatureError("nothing here is unfolded");
}

void buildFlatPattern(BuildContext& ctx)
{
    const Json& d = ctx.feature.data;
    const Body* picked = nullptr;
    const TopoDS_Face face = faceOr(ctx, d, &picked);
    for (const Body& b : flatTargets(ctx, d, picked)) {
        const SheetInfo info = infoFor(ctx, b);
        const FlatResult flat = flattenSheet(b.shape, face, info.thickness, info.k);
        const std::string id = ctx.addBody(flat.shape);
        SheetInfo made = info;
        made.thickness = flat.thickness;
        made.isPattern = true;
        made.bends = flat.bends;
        remember(ctx, id, std::move(made));
    }
}

FeatureType sheetType(const char* type, const char* prefix, void (*build)(BuildContext&), std::vector<DimensionField> dims)
{
    FeatureType t;
    t.type = type;
    t.namePrefix = prefix;
    t.dimensions = dims;
    t.build = [build](BuildContext& ctx) {
        try {
            build(ctx);
        } catch (const Standard_Failure& e) {
            throw FeatureError(std::string("it failed in the kernel: ") + e.GetMessageString());
        }
    };
    t.validate = [type = std::string(type)](const Json& d, const Definition&) {
        if (!d.is_object())
            throw FeatureError(type + " data must be an object");
    };
    t.expressions = [dims](Json& d, const FeatureType::ExprVisitor& visit) {
        for (const auto& dim : dims)
            if (d.contains(dim.key) && !d[dim.key].is_null())
                visit(d[dim.key], dim.unit);
    };
    t.references = [](const Json& d) {
        std::vector<std::string> ids;
        const std::function<void(const Json&)> walk = [&](const Json& j) {
            if (j.is_object()) {
                if (j.contains("sketch") && j["sketch"].is_string())
                    ids.push_back(j["sketch"].get<std::string>());
            } else if (j.is_array()) {
                for (const Json& x : j)
                    walk(x);
            }
        };
        for (const char* key : {"profiles", "profile", "curves", "line"})
            if (d.contains(key))
                walk(d[key]);
        return ids;
    };
    return t;
}

} // namespace

std::vector<FeatureType> makeSheetFeatureTypes()
{
    std::vector<FeatureType> out;
    out.push_back(sheetType("sheet_rule", "Sheet Metal Rule", buildRule,
                            {{"thickness", UnitKind::Length}, {"bend_radius", UnitKind::Length}, {"k_factor", UnitKind::Unitless}}));
    out.push_back(sheetType("sheet_flange", "Flange", buildFlange,
                            {{"height", UnitKind::Length}, {"angle", UnitKind::Angle}, {"radius", UnitKind::Length}, {"width", UnitKind::Length},
                             {"offset1", UnitKind::Length}, {"offset2", UnitKind::Length}, {"relief_width", UnitKind::Length},
                             {"relief_depth", UnitKind::Length}}));
    out.push_back(sheetType("sheet_contour", "Contour Flange", buildContour, {{"width", UnitKind::Length}, {"radius", UnitKind::Length}}));
    out.push_back(sheetType("sheet_bend", "Bend", buildBend, {{"angle", UnitKind::Angle}, {"radius", UnitKind::Length}}));
    out.push_back(sheetType("sheet_unfold", "Unfold", buildUnfold, {}));
    out.push_back(sheetType("sheet_refold", "Refold", buildRefold, {}));
    out.push_back(sheetType("sheet_flat_pattern", "Flat Pattern", buildFlatPattern, {}));
    return out;
}

} // namespace features

} // namespace cc::doc
