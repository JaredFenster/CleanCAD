// Features on faces (Fusion's direct edits).
//
// Offset face (press pull on faces)  {"faces": [<face ref>], "distance": <length>}
//     planar faces move along their normal (neighbours extend or trim); round faces offset (OCCT's offset, kept when
//     it's a valid solid whose volume moved about area x distance; else the slab each face sweeps, cut / added, warned).
//     Nothing left of the body is an error (as for every edit of a body's own faces), never a warning.
// Move face     {"faces": [<face ref>], "x", "y", "z": <length> | "axis": <axis>, "angle": <angle>}
//     planar faces: each goes to its moved plane, the body follows.
// Delete face   {"faces": [<face ref>]}       the gap heals by extending the neighbours
// Replace face  {"faces": [<face ref>], "target": <plane | planar face>}
// Draft         {"faces": [<face ref>], "plane": <plane> (fixed / neutral; pull = its normal),
//                "angle": <angle>, "flip": false}
// Split face    {"faces": [<face ref>], "tool": <plane | face | body>, "extend": true}
//
// A replaced or moved face keeps its names (references to it still find it); split pieces keep
// theirs and get "<f>:piece.pos" / "<f>:piece.neg" (which side of a planar tool).

#include "Common.h"
#include "cc/kernel/Bounds.h"

#include <BRepAlgoAPI_Cut.hxx>
#include <BRepAlgoAPI_Fuse.hxx>
#include <BRepBndLib.hxx>
#include <BRepPrimAPI_MakeBox.hxx>
#include <Bnd_Box.hxx>
#include <ShapeUpgrade_ShapeDivideAngle.hxx>
#include <ShapeUpgrade_UnifySameDomain.hxx>
#include <TopTools_ListOfShape.hxx>
#include <TopTools_IndexedDataMapOfShapeListOfShape.hxx>
#include <gp_Ax2.hxx>
#include <cmath>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <vector>

#include "cc/doc/Definition.h"

#include <BRepAdaptor_Curve.hxx>
#include <BRepAdaptor_Surface.hxx>
#include <BRepClass_FaceClassifier.hxx>
#include <GeomLProp_SLProps.hxx>
#include <TopTools_MapOfShape.hxx>
#include <BRepAlgoAPI_Defeaturing.hxx>
#include <BRepAlgoAPI_Section.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepFeat_SplitShape.hxx>
#include <BRepGProp.hxx>
#include <BRepAlgoAPI_Check.hxx>
#include <BRepOffsetAPI_DraftAngle.hxx>
#include <BRepOffset_MakeOffset.hxx>
#include <BRepBuilderAPI_MakeEdge.hxx>
#include <BRepBuilderAPI_MakeSolid.hxx>
#include <BRepBuilderAPI_MakeWire.hxx>
#include <BRepBuilderAPI_Sewing.hxx>
#include <BRepFill.hxx>
#include <BRepLib.hxx>
#include <BRepTools_WireExplorer.hxx>
#include <Geom2d_Curve.hxx>
#include <Geom_CylindricalSurface.hxx>
#include <Geom_OffsetSurface.hxx>
#include <Geom_RectangularTrimmedSurface.hxx>
#include <GeomConvert_ApproxSurface.hxx>
#include <Geom_BSplineSurface.hxx>
#include <Geom_BezierSurface.hxx>
#include <TopoDS_Shell.hxx>
#include <TopoDS_Wire.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <GeomAPI_ProjectPointOnSurf.hxx>
#include <Geom_Surface.hxx>
#include <Standard_Failure.hxx>
#include <BRepPrimAPI_MakeHalfSpace.hxx>
#include <BRepPrimAPI_MakePrism.hxx>
#include <BRepTools.hxx>
#include <BRep_Tool.hxx>
#include <GProp_GProps.hxx>
#include <TopExp.hxx>
#include <TopExp_Explorer.hxx>
#include <TopTools_ListOfShape.hxx>
#include <TopoDS.hxx>
#include <gp_Pln.hxx>
#include <gp_Trsf.hxx>

#include <cmath>
#include <map>

namespace cc::doc::features {

namespace {

double sizeOfAll(const BuildContext& ctx)
{
    std::vector<TopoDS_Shape> all;
    for (const auto& b : ctx.state.bodies)
        all.push_back(b->shape);
    return 2 * boxDiagonal(all) + 100;
}

struct FaceJob {
    std::string body;
    std::vector<int> faces;
};

// The referenced faces grouped by body.
std::vector<FaceJob> facesByBody(BuildContext& ctx, const Json& d)
{
    std::map<std::string, std::vector<int>> m;
    std::vector<std::string> order;
    for (const auto& h : ctx.resolve(required(d, "faces"), "faces")) {
        if (h.kind != RefKind::Face)
            throw FeatureError("'faces' must be faces");
        if (!m.count(h.body->id))
            order.push_back(h.body->id);
        for (int f : h.topo)
            m[h.body->id].push_back(f);
    }
    std::vector<FaceJob> out;
    for (const auto& id : order)
        out.push_back({id, m[id]});
    return out;
}

bool planeOf(const TopoDS_Face& f, gp_Pln& pl, gp_Dir& outward)
{
    BRepAdaptor_Surface a(f, false);
    if (a.GetType() != GeomAbs_Plane)
        return false;
    pl = a.Plane();
    outward = pl.Axis().Direction();
    if (f.Orientation() == TopAbs_REVERSED)
        outward.Reverse();
    return true;
}

// Moves a planar face of `body` onto plane `target`: material between the face and the plane
// is added (the plane is outside) or removed (inside). The new face keeps the old one's names.
NamedShape faceToPlane(BuildContext& ctx, const NamedShape& body, const TopoDS_Face& f, const gp_Pln& target)
{
    gp_Pln pl;
    gp_Dir n;
    if (!planeOf(f, pl, n))
        throw FeatureError("'faces': only planar faces can go to a plane");
    const double L = sizeOfAll(ctx);
    const std::string fid = ctx.feature.id;
    const auto* fnames = body.names ? body.names->find(f) : nullptr;
    std::vector<std::string> keep = fnames ? *fnames : std::vector<std::string>{fid + ":face"};

    gp_Dir nt = target.Axis().Direction();
    if (nt.Dot(n) < 0)
        nt.Reverse();
    if (std::abs(nt.Dot(n)) < 1e-6)
        throw FeatureError("'target' is perpendicular to the face");
    const gp_Pln tp(target.Location(), nt);
    const TopoDS_Face big = BRepBuilderAPI_MakeFace(tp, -L, L, -L, L).Face();
    auto bigNames = std::make_shared<FaceNames>();
    bigNames->add(big, keep);
    const gp_Pnt inPt = target.Location().Translated(gp_Vec(nt) * -1.0), outPt = target.Location().Translated(gp_Vec(nt) * 1.0);
    const TopoDS_Shape hsIn = BRepPrimAPI_MakeHalfSpace(big, inPt).Solid();
    const TopoDS_Shape hsOut = BRepPrimAPI_MakeHalfSpace(big, outPt).Solid();
    auto hsInNames = std::make_shared<FaceNames>(), hsOutNames = std::make_shared<FaceNames>();
    for (TopExp_Explorer ex(hsIn, TopAbs_FACE); ex.More(); ex.Next())
        hsInNames->add(ex.Current(), keep);
    for (TopExp_Explorer ex(hsOut, TopAbs_FACE); ex.More(); ex.Next())
        hsOutNames->add(ex.Current(), keep);

    auto prism = [&](const gp_Vec& v) {
        BRepPrimAPI_MakePrism mk(f, v, true);
        auto nm = std::make_shared<FaceNames>();
        for (TopExp_Explorer ex(mk.Shape(), TopAbs_FACE); ex.More(); ex.Next())
            nm->add(ex.Current(), fid + ":move");
        return NamedShape{mk.Shape(), nm};
    };
    NamedShape out = body;
    const NamedShape fill = booleanNamed(BoolOp::Common, prism(gp_Vec(n) * L), {{hsIn, hsInNames}}, fid);
    if (!solidsOf(fill.shape).empty())
        out = booleanNamed(BoolOp::Fuse, out, {fill}, fid);
    const NamedShape cut = booleanNamed(BoolOp::Common, prism(gp_Vec(n) * -L), {{hsOut, hsOutNames}}, fid);
    if (!solidsOf(cut.shape).empty())
        out = booleanNamed(BoolOp::Cut, out, {cut}, fid);
    return out;
}

Handle(BRepTools_History) historyOf(const TopoDS_Shape& input, BRepBuilderAPI_MakeShape& mk)
{
    TopTools_ListOfShape args;
    args.Append(input);
    return new BRepTools_History(args, mk);
}

// (Adaptive: the plain Gauss rule is off by several percent on a helical strip's B-spline faces.)
double solidVolume(const TopoDS_Shape& s)
{
    GProp_GProps p;
    BRepGProp::VolumeProperties(s, p, 1e-6);
    return p.Mass();
}

// The slab face f sweeps going s along its surface's normal: f, its copy on the offset surface (each edge's pcurve on
// it), and between each edge and its copy the ruled face, which is the normals' sweep there (edge and copy share
// their parameter). Null for a face with a seam or a degenerate edge.
TopoDS_Shape normalSlab(const TopoDS_Face& face, double s)
{
    const TopoDS_Face f = TopoDS::Face(face.Oriented(TopAbs_FORWARD));
    const Handle(Geom_Surface) surf = BRep_Tool::Surface(f);
    Handle(Geom_Surface) os = new Geom_OffsetSurface(surf, s);
    // (A B-spline's offset approximated as a B-spline, to 1e-6: booleans and volume integration on a face of an offset
    // surface of a helical groove's bottom went wrong.)
    if (surf->IsKind(STANDARD_TYPE(Geom_BSplineSurface)) || surf->IsKind(STANDARD_TYPE(Geom_BezierSurface))) {
        GeomConvert_ApproxSurface approx(os, 1e-6, GeomAbs_C1, GeomAbs_C1, 24, 24, 200, 0);
        if (approx.HasResult())
            os = approx.Surface();
    } else if (const Handle(Geom_CylindricalSurface) cyl = Handle(Geom_CylindricalSurface)::DownCast(
                   surf->IsKind(STANDARD_TYPE(Geom_RectangularTrimmedSurface))
                       ? Handle(Geom_RectangularTrimmedSurface)::DownCast(surf)->BasisSurface() : surf);
               !cyl.IsNull()) {
        // A cylinder's is the cylinder of the radius moved along its normal (out, on a right-handed one), the same
        // parameters: an exact coil's groove bottom stays a true cylinder.
        const double R = cyl->Radius() + (cyl->Position().Direct() ? s : -s);
        if (R > 1e-9)
            os = new Geom_CylindricalSurface(cyl->Position(), R);
    }
    BRepBuilderAPI_Sewing sew(1e-5);
    sew.Add(f);
    std::vector<TopoDS_Wire> wires;
    const TopoDS_Wire outer = cc::kernel::outerWire(f);
    for (TopExp_Explorer wx(f, TopAbs_WIRE); wx.More(); wx.Next()) {
        const TopoDS_Wire w = TopoDS::Wire(wx.Current());
        BRepBuilderAPI_MakeWire mw;
        for (BRepTools_WireExplorer we(w, f); we.More(); we.Next()) {
            const TopoDS_Edge e = we.Current();
            if (BRep_Tool::Degenerated(e) || BRep_Tool::IsClosed(e, f))
                return {};
            double a, b;
            const Handle(Geom2d_Curve) pc = BRep_Tool::CurveOnSurface(e, f, a, b);
            if (pc.IsNull())
                return {};
            TopoDS_Edge e2 = BRepBuilderAPI_MakeEdge(pc, os, a, b).Edge();
            BRepLib::BuildCurves3d(e2);
            {
                // As loose as the edge it copies (a boolean's leaves its pcurves' ends a few microns apart; the copies'
                // own default tolerance wouldn't join them up).
                TopoDS_Vertex o0, o1, c0, c1;
                TopExp::Vertices(e, o0, o1);
                TopExp::Vertices(e2, c0, c1);
                double t = BRep_Tool::Tolerance(e);
                if (!o0.IsNull())
                    t = std::max(t, BRep_Tool::Tolerance(o0));
                if (!o1.IsNull())
                    t = std::max(t, BRep_Tool::Tolerance(o1));
                BRep_Builder bb;
                bb.UpdateEdge(e2, std::max(BRep_Tool::Tolerance(e2), BRep_Tool::Tolerance(e)));
                if (!c0.IsNull())
                    bb.UpdateVertex(c0, std::max(BRep_Tool::Tolerance(c0), 2 * t));
                if (!c1.IsNull())
                    bb.UpdateVertex(c1, std::max(BRep_Tool::Tolerance(c1), 2 * t));
            }
            const TopoDS_Edge ef = TopoDS::Edge(e.Oriented(TopAbs_FORWARD));
            sew.Add(BRepFill::Face(ef, e2));
            e2.Orientation(e.Orientation());
            mw.Add(e2);
            if (!mw.IsDone())
                return {};
        }
        if (w.IsSame(outer))
            wires.insert(wires.begin(), mw.Wire());
        else
            wires.push_back(mw.Wire());
    }
    if (wires.empty())
        return {};
    BRepBuilderAPI_MakeFace mf(os, wires[0], true);
    for (size_t i = 1; i < wires.size(); ++i)
        mf.Add(wires[i]);
    if (!mf.IsDone())
        return {};
    sew.Add(mf.Face());
    sew.Perform();
    TopoDS_Shell shell;
    for (TopExp_Explorer ex(sew.SewedShape(), TopAbs_SHELL); ex.More() && shell.IsNull(); ex.Next())
        shell = TopoDS::Shell(ex.Current());
    if (shell.IsNull() || !BRep_Tool::IsClosed(shell))
        return {};
    BRepBuilderAPI_MakeSolid ms(shell);
    if (!ms.IsDone())
        return {};
    TopoDS_Shape solid = ms.Solid();
    if (solidVolume(solid) < 0)
        solid.Reverse();
    return solid;
}

// How far the faces next to the offset faces (not offset themselves) stray from the slab's sides, which go square to the
// offset faces: points stepped back from each shared edge along the normal (whichever way the neighbour reaches) measured
// off the neighbour's surface, scaled to the whole distance. 0 when every neighbour runs straight that way (a helical
// groove's walls, radial lines, on its bottom and crest; a flat end): then the slab is what the offset would have made.
// -1: not known (a neighbour reaching neither way). The capstan's knife-edge round, a tube along one radius, swept along
// the radii through its edge's points instead of along its axis: 0.011 mm over the 0.325 its groove's bottom goes in.
double neighbourStray(const TopoDS_Shape& shape, const std::vector<TopoDS_Face>& faces, double dist)
{
    try {
        TopTools_IndexedDataMapOfShapeListOfShape ef;
        TopExp::MapShapesAndUniqueAncestors(shape, TopAbs_EDGE, TopAbs_FACE, ef);
        TopTools_MapOfShape offset;
        for (const TopoDS_Face& f : faces)
            offset.Add(f);
        double worst = 0;
        for (const TopoDS_Face& f : faces) {
            const Handle(Geom_Surface) fs = BRep_Tool::Surface(f);
            for (TopExp_Explorer ex(f, TopAbs_EDGE); ex.More(); ex.Next()) {
                const TopoDS_Edge& e = TopoDS::Edge(ex.Current());
                if (BRep_Tool::Degenerated(e) || !ef.Contains(e))
                    continue;
                for (const TopoDS_Shape& g : ef.FindFromKey(e)) {
                    if (offset.Contains(g))
                        continue;
                    const TopoDS_Face nb = TopoDS::Face(g);
                    const Handle(Geom_Surface) ns = BRep_Tool::Surface(nb);
                    BRepAdaptor_Curve ec(e);
                    for (int k = 1; k <= 5; ++k) {
                        const gp_Pnt P = ec.Value(ec.FirstParameter() + (ec.LastParameter() - ec.FirstParameter()) * k / 6);
                        GeomAPI_ProjectPointOnSurf pf(P, fs);
                        if (pf.NbPoints() == 0)
                            return -1;
                        double u, v;
                        pf.LowerDistanceParameters(u, v);
                        GeomLProp_SLProps pr(fs, u, v, 1, 1e-9);
                        if (!pr.IsNormalDefined())
                            return -1;
                        gp_Vec n(pr.Normal());
                        if (f.Orientation() == TopAbs_REVERSED)
                            n.Reverse();
                        // Either way along the normal, whichever the neighbour reaches (a groove's wall goes back from its
                        // bottom; a flat end may go on past it); the straighter.
                        double best = -1;
                        for (const double way : {-1.0, 1.0}) {
                            double off = 0;
                            bool reached = true;
                            for (const double step : {0.25, 0.5}) {
                                GeomAPI_ProjectPointOnSurf pn(P.Translated(n * (way * dist * step)), ns);
                                double a = 0, b = 0;
                                if (pn.NbPoints() > 0)
                                    pn.LowerDistanceParameters(a, b);
                                reached = reached && pn.NbPoints() > 0 &&
                                          BRepClass_FaceClassifier(nb, gp_Pnt2d(a, b), 1e-6).State() != TopAbs_OUT;
                                if (reached)
                                    off = std::max(off, pn.LowerDistance() / step);
                            }
                            if (reached && (best < 0 || off < best))
                                best = off;
                        }
                        if (best < 0)
                            return -1;
                        worst = std::max(worst, best);
                    }
                }
            }
        }
        return worst;
    } catch (const Standard_Failure&) {
        return -1;
    }
}

// The slabs the faces sweep going dist along their outward normals (each face thickened: its sides square to it),
// one solid. The far face of each keeps the face's names (references to the face find the moved one); the sides are
// "<f>:offset_side".
NamedShape offsetSlabs(BuildContext& ctx, const Body& body, const std::vector<TopoDS_Face>& faces, double dist)
{
    const NamedShape bn = body.named();
    std::vector<NamedShape> slabs;
    for (const TopoDS_Face& f : faces) {
        const auto* fnames = bn.names ? bn.names->find(f) : nullptr;
        const std::vector<std::string> keep = fnames ? *fnames : std::vector<std::string>{ctx.feature.id + ":face"};
        const Handle(Geom_Surface) surf = BRep_Tool::Surface(f);
        TopoDS_Shape slab;
        // Along the face's outward normal: its surface's normal, the other way when the body holds it reversed.
        const double s = f.Orientation() == TopAbs_REVERSED ? -dist : dist;
        try {
            const TopoDS_Shape one = normalSlab(f, s);
            if (!one.IsNull() && !solidsOf(one).empty() && BRepCheck_Analyzer(one).IsValid())
                slab = one;
        } catch (const Standard_Failure&) {
        }
        // A face closed round on itself (a cylinder's band with its seam: a drum's crest between a helical groove's turns)
        // has no slab of its own: cut into pieces of at most a quarter turn (its seam among the cuts), a slab each, joined.
        if (slab.IsNull()) {
            try {
                ShapeUpgrade_ShapeDivideAngle divide(M_PI / 2, f);
                divide.Perform();
                std::vector<TopoDS_Shape> parts;
                bool all = true;
                for (TopExp_Explorer ex(divide.Result(), TopAbs_FACE); ex.More() && all; ex.Next()) {
                    TopoDS_Face piece = TopoDS::Face(ex.Current());
                    const double sp = piece.Orientation() == TopAbs_REVERSED ? -dist : dist;
                    const TopoDS_Shape one = normalSlab(piece, sp);
                    all = !one.IsNull() && !solidsOf(one).empty() && BRepCheck_Analyzer(one).IsValid();
                    if (all)
                        parts.push_back(one);
                }
                if (all && parts.size() > 1) {
                    const TopoDS_Shape joined = fuseAll(parts);
                    if (!joined.IsNull() && solidsOf(joined).size() == 1 && BRepCheck_Analyzer(joined).IsValid())
                        slab = solidsOf(joined).front();
                }
            } catch (const Standard_Failure&) {
            }
        }
        if (slab.IsNull())
            throw FeatureError("the faces can't be offset that far: the kernel's offset failed, and the slab they sweep "
                               "can't be made either (too far for their curvature?)");
        if (std::abs(solidVolume(slab)) < 1e-12)
            throw FeatureError("the faces can't be offset: the slab they sweep is empty");
        if (solidVolume(slab) < 0)
            slab.Reverse();
        // Its faces: the far one (all of it |dist| off the face's surface) is the moved face, the near one the face
        // itself; the rest sides.
        auto names = std::make_shared<FaceNames>();
        for (TopExp_Explorer ex(slab, TopAbs_FACE); ex.More(); ex.Next()) {
            const TopoDS_Face sf = TopoDS::Face(ex.Current());
            double a0, a1, b0, b1;
            BRepTools::UVBounds(sf, a0, a1, b0, b1);
            const gp_Pnt c = BRep_Tool::Surface(sf)->Value(0.5 * (a0 + a1), 0.5 * (b0 + b1));
            GeomAPI_ProjectPointOnSurf proj(c, surf);
            const double off = proj.NbPoints() ? proj.LowerDistance() : 0.5 * std::abs(dist);
            if (off > 0.75 * std::abs(dist) || off < 0.25 * std::abs(dist))
                names->add(sf, keep);
            else
                names->add(sf, ctx.feature.id + ":offset_side");
        }
        slabs.push_back({slab, names});
    }
    return fuseAllNamed(slabs, ctx.feature.id);
}

void buildOffsetFace(BuildContext& ctx)
{
    const Json& d = ctx.feature.data;
    const double dist = ctx.length(required(d, "distance"));
    for (const auto& job : facesByBody(ctx, d)) {
        const Body body = *ctx.state.body(job.body);
        replaceWithSolids(ctx, body, offsetFaces(ctx, body, job.faces, dist), "offset face", true);
    }
}

} // namespace

NamedShape offsetFaces(BuildContext& ctx, const Body& body, const std::vector<int>& faceIndices, double dist)
{
    {
        const auto t = body.topology();
        bool allPlanar = true;
        for (int fi : faceIndices) {
            gp_Pln pl;
            gp_Dir n;
            allPlanar = allPlanar && planeOf(TopoDS::Face(t->faces(fi + 1)), pl, n);
        }
        if (allPlanar) {
            // Face by face (each by its own outward normal); faces are found again by name.
            std::vector<std::vector<std::string>> names;
            for (int fi : faceIndices)
                names.push_back(t->faceNames[size_t(fi)]);
            NamedShape cur = body.named();
            for (const auto& nm : names) {
                const auto ct = buildTopology(cur);
                int at = -1;
                for (int i = 0; i < int(ct->faceNames.size()) && at < 0; ++i)
                    if (ct->faceNames[size_t(i)] == nm)
                        at = i;
                if (at < 0)
                    throw FeatureError("'faces': a face was consumed by moving another");
                const TopoDS_Face f = TopoDS::Face(ct->faces(at + 1));
                gp_Pln pl;
                gp_Dir n;
                planeOf(f, pl, n);
                cur = faceToPlane(ctx, cur, f, gp_Pln(pl.Location().Translated(gp_Vec(n) * dist), n));
            }
            return cur;
        }
        std::vector<TopoDS_Face> faces;
        double area = 0;
        for (int fi : faceIndices) {
            faces.push_back(TopoDS::Face(t->faces(fi + 1)));
            GProp_GProps p;
            BRepGProp::SurfaceProperties(faces.back(), p);
            area += p.Mass();
        }
        const double v0 = solidVolume(body.shape);
        // What the faces moving should do to the volume, to first order: their area times the distance. A result
        // that's no solid, isn't valid, or moved the volume the wrong way or far off that is OCCT tripping (a face
        // between B-spline walls, a helical groove's bottom, gave an empty shell), not an offset.
        auto plausible = [&](const TopoDS_Shape& r) {
            if (r.IsNull() || solidsOf(r).size() != solidsOf(body.shape).size() || !BRepCheck_Analyzer(r).IsValid())
                return false;
            const double dv = solidVolume(r) - v0, want = area * dist;
            return dv * want > 0 && std::abs(dv) > 0.5 * std::abs(want) && std::abs(dv) < 2 * std::abs(want) + 1e-9;
        };
        // OCCT's offset, in the guard and on a short leash (on a helical groove's exact faces its intersection pass ran
        // for many minutes).
        // Next to free-form faces (a helical groove's B-spline walls) it nearly always fails, after its whole leash both
        // times (20 s a rebuild): there, a short one, so the slab below comes in seconds.
        bool freeform = false;
        {
            TopTools_IndexedDataMapOfShapeListOfShape edgeFaces;
            TopExp::MapShapesAndAncestors(body.shape, TopAbs_EDGE, TopAbs_FACE, edgeFaces);
            for (const TopoDS_Face& f : faces)
                for (TopExp_Explorer ex(f, TopAbs_EDGE); ex.More() && !freeform; ex.Next()) {
                    const int i = edgeFaces.FindIndex(ex.Current());
                    if (i == 0)
                        continue;
                    for (TopTools_ListIteratorOfListOfShape it(edgeFaces(i)); it.More() && !freeform; it.Next()) {
                        const GeomAbs_SurfaceType st = BRepAdaptor_Surface(TopoDS::Face(it.Value()), false).GetType();
                        freeform = st == GeomAbs_BSplineSurface || st == GeomAbs_BezierSurface || st == GeomAbs_OffsetSurface ||
                                   st == GeomAbs_OtherSurface;
                    }
                }
        }
        const double leash = freeform ? 3 : 10;
        for (const bool intersection : {true, false}) {
            cc::kernel::OpRequest req;
            req.op = "offset_faces";
            req.shapes = {body.shape};
            req.params = {{"faces", faceIndices}, {"distance", dist}, {"intersection", intersection}};
            cc::kernel::OpResult res;
            try {
                res = cc::kernel::runGuarded(req, leash);
            } catch (const std::exception&) {
                continue;
            }
            if (!plausible(res.shape))
                continue;
            const TopoDS_Shape r = res.shape;
            return {r, propagateNames(r, {body.named()}, res.history, ctx.feature.id, "offset")};
        }
        // Failing that, the slab each face sweeps going the distance along its normal (the face thickened, its sides
        // square to it): cut from the body going in, added going out. The faces next to it are carried on square to
        // the offset face, not along their own surfaces (the same where they already stand square to it, as a
        // helical groove's walls stand on its bottom).
        const NamedShape slabs = offsetSlabs(ctx, body, faces, dist);
        NamedShape r = booleanNamed(dist < 0 ? BoolOp::Cut : BoolOp::Fuse, body.named(), {slabs}, ctx.feature.id);
        // What the slab should do is known exactly: its own volume taken off going in, added going out (area x distance
        // only to first order, and the area of a face wound helically round a drum, its seam inside it, came out six
        // times too big).
        const double slabVolume = std::abs(solidVolume(slabs.shape));
        auto slabDone = [&](const TopoDS_Shape& res) {
            if (res.IsNull() || solidsOf(res).size() != solidsOf(body.shape).size() || !BRepCheck_Analyzer(res).IsValid())
                return false;
            const double dv = solidVolume(res) - v0;
            return std::abs(dv - (dist < 0 ? -slabVolume : slabVolume)) < 1e-3 * slabVolume + 1e-7;
        };
        // The slab's sides lie on the walls next to the face, which are B-splines of their own: the boolean may leave
        // slivers between them. Again, with those taken as touching.
        // (Going out, the slab only touches the body: glued, its base on the face and its sides partly on the walls.)
        for (const double fuzzy : {0.0, 1e-5, 1e-4}) {
            if (slabDone(r.shape))
                break;
            if (fuzzy == 0 && dist < 0)
                continue;
            cc::kernel::OpRequest req;
            req.op = "boolean";
            req.params = {{"kind", dist < 0 ? "cut" : "fuse"}, {"unify", true}};
            if (fuzzy > 0)
                req.params["fuzzy"] = fuzzy;
            if (dist > 0)
                req.params["glue"] = true;
            req.shapes = {body.shape, slabs.shape};
            try {
                r = kernelOp(req, {body.named(), slabs}, ctx.feature.id, "bool", guardBooleans());
            } catch (const FeatureError&) {
            }
        }
        if (!slabDone(r.shape))
            throw FeatureError("the faces can't be offset that far: the kernel's offset failed, and so did cutting / adding the slab "
                               "they sweep (too far for their curvature or the faces next to them?)");
        // Carried on square to the offset faces is carried on along their own surfaces where those run straight that way
        // (a helical groove's walls, radial lines, on its bottom and crest; a flat end): then it's what the offset would
        // have made, and nothing is said (a hundredth of the distance off at most); else how far off.
        const double stray = neighbourStray(body.shape, faces, dist);
        if (stray < 0 || stray > 1e-2 * std::abs(dist) + 1e-7) {
            char off[96] = "";
            if (stray > 0)
                std::snprintf(off, sizeof off, " (%.2g mm off them at most)", stray);
            ctx.warn(std::string("the kernel's offset failed here, so the faces were moved as the slab they sweep: the faces next to them "
                                 "are carried on square to the offset faces, not along their own surfaces") + off);
        }
        return r;
    }
}

namespace {

void buildMoveFace(BuildContext& ctx)
{
    const Json& d = ctx.feature.data;
    gp_Trsf tr;
    if (d.contains("axis")) {
        tr.SetRotation(ctx.axis(d["axis"], "axis"), d.contains("angle") ? ctx.angle(d["angle"]) : 0.0);
    } else {
        auto L = [&](const char* k) { return d.contains(k) ? ctx.length(d[k]) : 0.0; };
        tr.SetTranslation(gp_Vec(L("x"), L("y"), L("z")));
    }
    for (const auto& job : facesByBody(ctx, d)) {
        const Body body = *ctx.state.body(job.body);
        const auto t = body.topology();
        std::vector<std::vector<std::string>> names;
        for (int fi : job.faces)
            names.push_back(t->faceNames[size_t(fi)]);
        NamedShape cur = body.named();
        for (const auto& nm : names) {
            const auto ct = buildTopology(cur);
            int at = -1;
            for (int i = 0; i < int(ct->faceNames.size()) && at < 0; ++i)
                if (ct->faceNames[size_t(i)] == nm)
                    at = i;
            if (at < 0)
                throw FeatureError("'faces': a face was consumed by moving another");
            const TopoDS_Face f = TopoDS::Face(ct->faces(at + 1));
            gp_Pln pl;
            gp_Dir n;
            if (!planeOf(f, pl, n))
                throw FeatureError("'faces': move face takes planar faces (round ones: offset face)");
            cur = faceToPlane(ctx, cur, f, pl.Transformed(tr));
        }
        replaceWithSolids(ctx, body, cur, "move face", true);
    }
}

void buildDeleteFace(BuildContext& ctx)
{
    const Json& d = ctx.feature.data;
    for (const auto& job : facesByBody(ctx, d)) {
        const Body body = *ctx.state.body(job.body);
        const auto t = body.topology();
        BRepAlgoAPI_Defeaturing df;
        df.SetShape(body.shape);
        for (int fi : job.faces)
            df.AddFaceToRemove(t->faces(fi + 1));
        df.SetRunParallel(true);
        df.Build();
        if (!df.IsDone() || df.HasErrors())
            throw FeatureError("the faces can't be removed: the neighbours can't close the gap");
        const TopoDS_Shape r = df.Shape();
        replaceWithSolids(ctx, body, {r, propagateNames(r, {body.named()}, historyOf(body.shape, df), ctx.feature.id, "heal")},
                          "delete face", true);
    }
}

void buildReplaceFace(BuildContext& ctx)
{
    const Json& d = ctx.feature.data;
    gp_Pln target(ctx.plane(required(d, "target"), "target"));
    for (const auto& job : facesByBody(ctx, d)) {
        const Body body = *ctx.state.body(job.body);
        const auto t = body.topology();
        std::vector<std::vector<std::string>> names;
        for (int fi : job.faces)
            names.push_back(t->faceNames[size_t(fi)]);
        NamedShape cur = body.named();
        for (const auto& nm : names) {
            const auto ct = buildTopology(cur);
            int at = -1;
            for (int i = 0; i < int(ct->faceNames.size()) && at < 0; ++i)
                if (ct->faceNames[size_t(i)] == nm)
                    at = i;
            if (at < 0)
                continue;
            cur = faceToPlane(ctx, cur, TopoDS::Face(ct->faces(at + 1)), target);
        }
        replaceWithSolids(ctx, body, cur, "replace face", true);
    }
}

void buildDraft(BuildContext& ctx)
{
    const Json& d = ctx.feature.data;
    const gp_Ax3 pl = ctx.plane(required(d, "plane"), "plane");
    gp_Dir pull = pl.Direction();
    if (d.value("flip", false))
        pull.Reverse();
    const double angle = ctx.angle(required(d, "angle"));
    for (const auto& job : facesByBody(ctx, d)) {
        const Body body = *ctx.state.body(job.body);
        const auto t = body.topology();
        if (d.value("symmetric", false)) {
            // Each side of the plane drafted away from it: the body cut in two, each half's pieces drafted with its own pull, and joined. The join is the parting line.
            Bnd_Box box;
            BRepBndLib::Add(body.shape, box);
            const double reach = std::sqrt(box.SquareExtent()) * 3 + 10;
            const gp_Pln plane(pl);
            const auto half = [&](const gp_Dir& keepSide) {
                const gp_Dir off = keepSide.Reversed();
                const gp_Ax2 ax(plane.Location(), off);
                const gp_Pnt corner = plane.Location().Translated(gp_Vec(ax.XDirection()) * -reach + gp_Vec(ax.YDirection()) * -reach);
                const TopoDS_Shape block = BRepPrimAPI_MakeBox(gp_Ax2(corner, off, ax.XDirection()), 2 * reach, 2 * reach, reach).Shape();
                BRepAlgoAPI_Cut cut(body.shape, block);
                cut.Build();
                if (!cut.IsDone())
                    throw FeatureError("the body wouldn't split at the plane");
                BRepOffsetAPI_DraftAngle draft(cut.Shape());
                int added = 0;
                for (int fi : job.faces) {
                    const TopoDS_Shape original = t->faces(fi + 1);
                    const TopTools_ListOfShape& pieces = cut.Modified(original);
                    std::vector<TopoDS_Shape> list;
                    if (pieces.IsEmpty()) {
                        if (!cut.IsDeleted(original))
                            list.push_back(original);
                    } else {
                        for (const TopoDS_Shape& s : pieces)
                            list.push_back(s);
                    }
                    for (const TopoDS_Shape& piece : list) {
                        draft.Add(TopoDS::Face(piece), keepSide, angle, plane, true);
                        if (!draft.AddDone())
                            throw FeatureError("'faces': face " + std::to_string(fi) + " can't take that draft (is it along the pull?)");
                        ++added;
                    }
                }
                draft.Build();
                if (!draft.IsDone())
                    throw FeatureError("the draft failed in the kernel");
                return added ? draft.Shape() : cut.Shape();
            };
            const TopoDS_Shape up = half(pull), down = half(pull.Reversed());
            BRepAlgoAPI_Fuse fuse(up, down);
            fuse.SetToFillHistory(false);
            fuse.Build();
            if (!fuse.IsDone())
                throw FeatureError("the two sides wouldn't join");
            ShapeUpgrade_UnifySameDomain unify(fuse.Shape(), true, true, false);
            unify.Build();
            const TopoDS_Shape r = unify.Shape();
            BRepAlgoAPI_Check check(r, false, true);
            if (!check.IsValid())
                throw FeatureError("the draft makes the body pass through itself: use a smaller angle");
            replaceWithSolids(ctx, body, {r, completeNames(r, nullptr, ctx.feature.id)}, "draft", true);
            continue;
        }
        BRepOffsetAPI_DraftAngle draft(body.shape);
        for (int fi : job.faces) {
            draft.Add(TopoDS::Face(t->faces(fi + 1)), pull, angle, gp_Pln(pl), true);
            if (!draft.AddDone())
                throw FeatureError("'faces': face " + std::to_string(fi) + " can't take that draft (is it along the pull direction?)");
        }
        draft.Build();
        if (!draft.IsDone())
            throw FeatureError("the draft failed in the kernel");
        const TopoDS_Shape r = draft.Shape();
        // Too far, a drafted face passes through another (a cup's inner wall out through the
        // outer one): OCCT gives that body without a word. A body crossing itself is refused.
        {
            BRepAlgoAPI_Check check(r, false, true);
            if (!check.IsValid())
                throw FeatureError("the draft makes the body pass through itself (a drafted face crosses another): "
                                   "use a smaller angle");
        }
        replaceWithSolids(ctx, body, {r, propagateNames(r, {body.named()}, historyOf(body.shape, draft), ctx.feature.id, "draft")},
                          "draft", true);
    }
}

void buildSplitFace(BuildContext& ctx)
{
    const Json& d = ctx.feature.data;
    // The tool: a plane (as a big face), a face (its surface), or a body.
    TopoDS_Shape tool;
    gp_Pln toolPlane;
    bool planarTool = false;
    const Json& tref = required(d, "tool");
    const double L = sizeOfAll(ctx);
    if (tref.is_string() && !resolveBody(ctx, tref.get<std::string>())) {
        toolPlane = gp_Pln(ctx.plane(tref, "tool"));
        tool = BRepBuilderAPI_MakeFace(toolPlane, -L, L, -L, L).Face();
        planarTool = true;
    } else if (tref.is_string()) {
        tool = resolveBody(ctx, tref.get<std::string>())->shape;
    } else {
        const auto hits = ctx.resolve(tref, "tool");
        const TopoDS_Face f = TopoDS::Face(hits.at(0).body->topology()->faces(hits[0].topo.at(0) + 1));
        gp_Dir n;
        if (planeOf(f, toolPlane, n)) {
            tool = BRepBuilderAPI_MakeFace(toolPlane, -L, L, -L, L).Face();
            planarTool = true;
        } else {
            tool = f;
        }
    }
    for (const auto& job : facesByBody(ctx, d)) {
        const Body body = *ctx.state.body(job.body);
        const auto t = body.topology();
        BRepFeat_SplitShape split(body.shape);
        int added = 0;
        for (int fi : job.faces) {
            const TopoDS_Face f = TopoDS::Face(t->faces(fi + 1));
            BRepAlgoAPI_Section sec(f, tool, false);
            sec.ComputePCurveOn1(true);
            sec.Approximation(true);
            sec.Build();
            if (!sec.IsDone())
                continue;
            for (TopExp_Explorer ex(sec.Shape(), TopAbs_EDGE); ex.More(); ex.Next()) {
                split.Add(TopoDS::Edge(ex.Current()), f);
                ++added;
            }
        }
        if (added == 0) {
            ctx.warn("the tool doesn't cross the faces");
            continue;
        }
        split.Build();
        if (!split.IsDone())
            throw FeatureError("the split failed in the kernel");
        const TopoDS_Shape r = split.Shape();
        auto names = std::make_shared<FaceNames>(*propagateNames(r, {body.named()}, historyOf(body.shape, split), ctx.feature.id, "split"));
        if (planarTool)
            for (int fi : job.faces)
                for (const TopoDS_Shape& piece : split.Modified(t->faces(fi + 1))) {
                    GProp_GProps p;
                    BRepGProp::SurfaceProperties(piece, p);
                    const double side = gp_Vec(toolPlane.Location(), p.CentreOfMass()).Dot(gp_Vec(toolPlane.Axis().Direction()));
                    names->add(piece, ctx.feature.id + ":piece." + (side >= 0 ? "pos" : "neg"));
                }
        replaceWithSolids(ctx, body, {r, names}, "split face", true);
    }
}

FeatureType faceType(const char* type, const char* prefix, void (*build)(BuildContext&), std::vector<DimensionField> dims,
                     std::vector<std::string> needs)
{
    FeatureType t;
    t.type = type;
    t.namePrefix = prefix;
    t.dimensions = std::move(dims);
    t.validate = [needs, type = std::string(type)](const Json& d, const Definition&) {
        if (!d.is_object())
            throw FeatureError(type + " data must be an object");
        if (!d.contains("faces"))
            throw FeatureError("'faces': give the faces");
        for (const auto& k : needs)
            if (!d.contains(k))
                throw FeatureError("missing '" + k + "'");
    };
    t.references = [](const Json& d) {
        std::vector<std::string> refs;
        for (const char* k : {"plane", "target", "axis"})
            if (d.contains(k) && d[k].is_string()) {
                const std::string s = d[k].get<std::string>();
                if (s != "XY" && s != "XZ" && s != "YZ" && s != "X" && s != "Y" && s != "Z")
                    refs.push_back(s);
            }
        return refs;
    };
    const auto dimsCopy = t.dimensions;
    t.expressions = [dimsCopy](Json& d, const FeatureType::ExprVisitor& visit) {
        for (const auto& dim : dimsCopy)
            if (d.contains(dim.key))
                visit(d[dim.key], dim.unit);
    };
    t.build = build;
    return t;
}

} // namespace

FeatureType makeOffsetFaceType()
{
    return faceType("offset_face", "Offset Face", buildOffsetFace, {{"distance", UnitKind::Length}}, {"distance"});
}
FeatureType makeMoveFaceType()
{
    return faceType("move_face", "Move Face", buildMoveFace,
                    {{"x", UnitKind::Length}, {"y", UnitKind::Length}, {"z", UnitKind::Length}, {"angle", UnitKind::Angle}}, {});
}
FeatureType makeDeleteFaceType() { return faceType("delete_face", "Delete Face", buildDeleteFace, {}, {}); }
FeatureType makeReplaceFaceType() { return faceType("replace_face", "Replace Face", buildReplaceFace, {}, {"target"}); }
FeatureType makeDraftType()
{
    return faceType("draft", "Draft", buildDraft, {{"angle", UnitKind::Angle}}, {"plane", "angle"});
}
FeatureType makeSplitFaceType() { return faceType("split_face", "Split Face", buildSplitFace, {}, {"tool"}); }

} // namespace cc::doc::features
