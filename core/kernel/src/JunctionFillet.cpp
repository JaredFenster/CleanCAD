// Constant rounds at a closed pipe junction. The usual contour walk can stall where
// the rolling ball meets a previous round. BiTgte instead intersects offset supports.
// When a previous inside round has exactly the requested radius its offset collapses
// to a point: a spherical corner replaces the missing length of the rolling path.
#include "cc/kernel/Ops.h"

#include <BRepAdaptor_Curve.hxx>
#include <BRepAdaptor_Surface.hxx>
#include <BRepBuilderAPI_Copy.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepBuilderAPI_MakeSolid.hxx>
#include <BRepBuilderAPI_MakeWire.hxx>
#include <BRepBuilderAPI_Sewing.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepGProp.hxx>
#include <BRepLib.hxx>
#include <BRepTools_History.hxx>
#include <BRep_Builder.hxx>
#include <BRep_Tool.hxx>
#include <BiTgte_Blend.hxx>
#include <GC_MakeCircle.hxx>
#include <GProp_GProps.hxx>
#include <GeomAPI_ProjectPointOnSurf.hxx>
#include <Geom_Circle.hxx>
#include <Geom_SphericalSurface.hxx>
#include <ShapeFix_Edge.hxx>
#include <ShapeFix_Face.hxx>
#include <TopExp.hxx>
#include <TopExp_Explorer.hxx>
#include <TopTools_IndexedMapOfShape.hxx>
#include <TopTools_MapOfShape.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Shell.hxx>
#include <TopoDS_Solid.hxx>

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <numbers>
#include <vector>

namespace cc::kernel {
namespace {

constexpr double sewTol = 1e-4;

// If the blend consumed both ends of a previous fillet, the four remaining
// contact points delimit a rectangle in its surface parameters. Keep the
// underlying surface. Reject other trims instead of fitting an arbitrary face.
TopoDS_Face trimmedRound(const TopoDS_Face& face, const TopTools_IndexedMapOfShape& contacts)
{
    const auto surface = BRep_Tool::Surface(face);
    TopTools_IndexedMapOfShape vertices;
    TopExp::MapShapes(face, TopAbs_VERTEX, vertices);
    std::vector<gp_Pnt> corners;
    double u0 = 1e100, u1 = -1e100, v0 = 1e100, v1 = -1e100;
    for (const auto& v : vertices) {
        if (!contacts.Contains(v))
            continue;
        corners.push_back(BRep_Tool::Pnt(TopoDS::Vertex(v)));
        GeomAPI_ProjectPointOnSurf projection(corners.back(), surface);
        if (!projection.NbPoints() || projection.LowerDistance() > sewTol)
            return {};
        double u, w;
        projection.LowerDistanceParameters(u, w);
        u0 = std::min(u0, u);
        u1 = std::max(u1, u);
        v0 = std::min(v0, w);
        v1 = std::max(v1, w);
    }
    if (corners.size() != 4 || u1 <= u0 || v1 <= v0)
        return {};
    for (double u : {u0, u1})
        for (double v : {v0, v1}) {
            const auto pt = surface->Value(u, v);
            auto it = std::find_if(corners.begin(), corners.end(), [&](const auto& p) { return pt.Distance(p) <= sewTol; });
            if (it == corners.end())
                return {};
            corners.erase(it);
        }
    BRepBuilderAPI_MakeFace make(surface, u0, u1, v0, v1, Precision::Confusion());
    if (!make.IsDone())
        return {};
    auto result = make.Face();
    result.Orientation(face.Orientation());
    return result;
}

// Three points on a ball give two possible centres. The existing curved
// boundaries must all lie on the chosen sphere, including between the vertices.
TopoDS_Face sphericalCorner(const std::array<TopoDS_Edge, 3>& edges, double radius)
{
    TopTools_IndexedMapOfShape vertices;
    BRepBuilderAPI_MakeWire wire;
    for (const auto& e : edges) {
        TopExp::MapShapes(e, TopAbs_VERTEX, vertices);
        wire.Add(e);
    }
    if (vertices.Extent() != 3 || !wire.IsDone() || !BRep_Tool::IsClosed(wire.Wire()))
        return {};
    const auto point = [&](int i) { return BRep_Tool::Pnt(TopoDS::Vertex(vertices(i))); };
    GC_MakeCircle through(point(1), point(2), point(3));
    if (!through.IsDone())
        return {};
    const auto& circle = through.Value();
    const double a = circle->Radius();
    if (!(a < radius))
        return {};
    const gp_Vec axis(circle->Axis().Direction());
    gp_Pnt centre;
    double best = sewTol;
    for (const double sign : {1., -1.}) {
        const gp_Pnt candidate = circle->Location().Translated(axis * (sign * std::sqrt(radius * radius - a * a)));
        double error = 0;
        for (const auto& e : edges) {
            BRepAdaptor_Curve c(e);
            for (int i = 0; i <= 16; ++i) {
                const double t = c.FirstParameter() + (c.LastParameter() - c.FirstParameter()) * i / 16;
                error = std::max(error, std::abs(c.Value(t).Distance(candidate) - radius));
            }
        }
        if (error < best) {
            best = error;
            centre = candidate;
        }
    }
    if (best >= sewTol)
        return {};
    // Put the sphere's seam and poles outside the small triangle.
    const gp_Dir away(gp_Vec(circle->Location(), centre));
    const auto z = away.Crossed(gp_Dir(gp_Vec(point(1), point(2))));
    Handle(Geom_SphericalSurface) sphere = new Geom_SphericalSurface(gp_Ax3(centre, z, away), radius);
    BRep_Builder builder;
    TopoDS_Face cap;
    builder.MakeFace(cap, sphere, Precision::Confusion());
    builder.Add(cap, wire.Wire());
    ShapeFix_Edge fix;
    for (const auto& edge : edges) {
        fix.FixAddPCurve(edge, cap, false, 1e-6);
        fix.FixSameParameter(edge, 1e-6);
    }
    ShapeFix_Face orient(cap);
    orient.SetPrecision(1e-5);
    orient.SetMaxTolerance(sewTol);
    orient.Perform();
    cap = orient.Face();
    cap.Orientation(TopAbs_REVERSED);
    GProp_GProps area;
    BRepGProp::SurfaceProperties(cap, area);
    if (!(area.Mass() > 0 && area.Mass() < 2 * std::numbers::pi * radius * radius) || !BRepCheck_Analyzer(cap).IsValid())
        return {};
    return cap;
}

// The boundary shared with the rest of the solid remains intact. The only
// additional open boundaries we accept are triangles between equal-radius rounds.
TopoDS_Shape closeCorners(BRepBuilderAPI_Sewing& sewn, const TopTools_IndexedMapOfShape& original, double radius)
{
    BRepBuilderAPI_Sewing finish(sewTol);
    finish.Add(sewn.SewedShape());
    TopTools_MapOfShape used;
    for (int i = 1; i <= sewn.NbFreeEdges(); ++i) {
        const auto& first = sewn.FreeEdge(i);
        if (original.Contains(first) || !used.Add(first))
            continue;
        std::array<TopoDS_Edge, 3> loop;
        loop[0] = first;
        auto next = TopExp::LastVertex(first);
        for (int k = 1; k < 3; ++k) {
            for (int j = 1; j <= sewn.NbFreeEdges(); ++j) {
                const auto& edge = sewn.FreeEdge(j);
                if (original.Contains(edge) || used.Contains(edge))
                    continue;
                const auto u = TopExp::FirstVertex(edge), v = TopExp::LastVertex(edge);
                if (next.IsSame(u) || next.IsSame(v)) {
                    loop[k] = edge;
                    used.Add(edge);
                    next = next.IsSame(u) ? v : u;
                    break;
                }
            }
            if (loop[k].IsNull())
                return {};
        }
        if (!next.IsSame(TopExp::FirstVertex(first)))
            return {};
        auto cap = sphericalCorner(loop, radius);
        if (cap.IsNull())
            return {};
        finish.Add(cap);
    }
    if (used.IsEmpty())
        return sewn.SewedShape();
    finish.Perform();
    if (finish.NbMultipleEdges() || finish.NbDeletedFaces())
        return {};
    for (int i = 1; i <= finish.NbFreeEdges(); ++i)
        if (!original.Contains(finish.FreeEdge(i)))
            return {};
    return finish.SewedShape();
}

// Keep the original face names and give each new patch the name of its nearest
// generating edge. Doing this after sewing also accounts for repaired trim edges.
void recordHistory(const TopoDS_Shape& result, const TopTools_IndexedMapOfShape& original,
                   const std::vector<TopoDS_Edge>& contour, const std::map<const Geom_Surface*, int>& owners,
                   OpResult& out)
{
    Handle(BRepTools_History) history = new BRepTools_History();
    for (TopExp_Explorer it(result, TopAbs_FACE); it.More(); it.Next()) {
        const auto& f = TopoDS::Face(it.Current());
        TopLoc_Location loc;
        auto owner = owners.find(BRep_Tool::Surface(f, loc).get());
        if (owner != owners.end()) {
            history->AddModified(original(owner->second), f);
            continue;
        }
        GProp_GProps props;
        BRepGProp::SurfaceProperties(f, props);
        const auto p = props.CentreOfMass();
        const TopoDS_Edge* source = &contour.front();
        double distance = 1e100;
        for (const auto& e : contour) {
            BRepAdaptor_Curve c(e);
            for (int i = 0; i <= 8; ++i) {
                const double t = c.FirstParameter() + (c.LastParameter() - c.FirstParameter()) * i / 8;
                const double d = p.SquareDistance(c.Value(t));
                if (d < distance) {
                    source = &e;
                    distance = d;
                }
            }
        }
        history->AddGenerated(*source, f);
    }
    out.shape = result;
    out.history = history;
}

} // namespace

bool junctionFillet(const TopoDS_Shape& shape, const std::vector<TopoDS_Edge>& contour, double radius, OpResult& out)
{
    try {
        // Only a single closed tangent chain around an external cylinder. No
        // partial results for unrelated picks, open contours or multiple solids.
        TopTools_IndexedMapOfShape shells, original;
        TopExp::MapShapes(shape, TopAbs_SHELL, shells);
        if (shells.Extent() != 1 || contour.size() < 3 || contour.size() > 64 || !(radius > sewTol))
            return false;
        TopExp::MapShapes(shape, TopAbs_FACE, original);
        bool cylinder = false;
        for (const auto& f : original) {
            const BRepAdaptor_Surface surface(TopoDS::Face(f));
            if (surface.GetType() != GeomAbs_Cylinder || (f.Orientation() == TopAbs_FORWARD) != surface.Cylinder().Direct())
                continue;
            TopTools_IndexedMapOfShape rim;
            TopExp::MapShapes(f, TopAbs_EDGE, rim);
            if (std::all_of(contour.begin(), contour.end(), [&](const auto& e) { return rim.Contains(e); })) {
                cylinder = true;
                break;
            }
        }
        if (!cylinder)
            return false;

        // BiTgte can rebuild p-curves in place. Keep even a failed attempt isolated.
        BRepBuilderAPI_Copy copy(shape);
        const auto work = copy.Shape();
        TopTools_IndexedMapOfShape oldEdges;
        TopExp::MapShapes(work, TopAbs_EDGE, oldEdges);
        std::map<const Geom_Surface*, int> owners;
        for (int i = 1; i <= original.Extent(); ++i) {
            const auto f = TopoDS::Face(copy.ModifiedShape(original(i)));
            TopLoc_Location loc;
            if (!owners.emplace(BRep_Tool::Surface(f, loc).get(), i).second)
                return false;
        }
        BiTgte_Blend blend(work, radius, sewTol, false);
        TopTools_MapOfShape oldContour;
        for (const auto& e : contour) {
            const auto edge = TopoDS::Edge(copy.ModifiedShape(e));
            oldContour.Add(edge);
            blend.SetEdge(edge);
        }
        blend.Perform(true);
        if (!blend.IsDone() || blend.NbSurfaces() == 0 || blend.Shape().IsNull())
            return false;

        TopTools_IndexedMapOfShape contacts, borders;
        std::map<int, TopoDS_Face> supports;
        BRepBuilderAPI_Sewing sew(sewTol);
        int patches = 0;
        for (TopExp_Explorer it(blend.Shape(), TopAbs_FACE); it.More(); it.Next()) {
            const auto& f = TopoDS::Face(it.Current());
            TopLoc_Location loc;
            auto owner = owners.find(BRep_Tool::Surface(f, loc).get());
            if (owner == owners.end()) {
                TopExp::MapShapes(f, TopAbs_VERTEX, contacts);
                TopExp::MapShapes(f, TopAbs_EDGE, borders);
                sew.Add(f);
                ++patches;
            } else if (!supports.emplace(owner->second, f).second) {
                return false;
            }
        }
        if (patches != blend.NbSurfaces() || supports.size() != size_t(original.Extent()))
            return false;

        // Sew locally. Sewing the whole solid can collapse short seams on the
        // inside of a shelled pipe, even though the cut never touches them.
        std::vector<TopoDS_Face> kept;
        for (const auto& [index, face] : supports) {
            auto old = TopoDS::Face(copy.ModifiedShape(original(index)));
            old.Orientation(original(index).Orientation());
            bool shared = false;
            for (TopExp_Explorer e(face, TopAbs_EDGE); e.More() && !shared; e.Next())
                shared = borders.Contains(e.Current());
            if (shared) {
                sew.Add(face);
            } else {
                bool onContour = false;
                for (TopExp_Explorer e(old, TopAbs_EDGE); e.More() && !onContour; e.Next())
                    onContour = oldContour.Contains(e.Current());
                if (onContour) {
                    const auto trim = trimmedRound(face, contacts);
                    if (trim.IsNull())
                        return false;
                    sew.Add(trim);
                } else {
                    kept.push_back(old);
                }
            }
        }
        sew.Perform();
        if (sew.NbMultipleEdges() || sew.NbDeletedFaces())
            return false;
        const auto local = closeCorners(sew, oldEdges, radius);
        if (local.IsNull())
            return false;
        TopoDS_Shell shell;
        BRep_Builder builder;
        builder.MakeShell(shell);
        for (TopExp_Explorer it(local, TopAbs_FACE); it.More(); it.Next())
            builder.Add(shell, it.Current());
        for (const auto& f : kept)
            builder.Add(shell, f);
        if (!BRep_Tool::IsClosed(shell))
            return false;
        shell.Closed(true);
        auto result = BRepBuilderAPI_MakeSolid(shell).Solid();
        if (!BRepLib::OrientClosedSolid(result) || !BRepCheck_Analyzer(result).IsValid())
            return false;
        GProp_GProps before, after;
        BRepGProp::VolumeProperties(shape, before);
        BRepGProp::VolumeProperties(result, after);
        if (!(after.Mass() > before.Mass()))
            return false;
        recordHistory(result, original, contour, owners, out);
        return true;
    } catch (const Standard_Failure&) {
        return false;
    }
}

} // namespace cc::kernel
