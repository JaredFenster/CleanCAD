#include "cc/kernel/Ops.h"
#include "cc/kernel/Faults.h"

#include <BRepAdaptor_Curve.hxx>
#include <BRepAdaptor_Surface.hxx>
#include <BRepPrimAPI_MakeCylinder.hxx>
#include <BRepAlgoAPI_Splitter.hxx>
#include <BRepBuilderAPI_MakeEdge.hxx>
#include <Geom2d_Curve.hxx>
#include <Geom_CylindricalSurface.hxx>
#include <Geom_RectangularTrimmedSurface.hxx>
#include <ShapeBuild_ReShape.hxx>
#include <gp_Ax2d.hxx>
#include <gp_Cylinder.hxx>
#include <gp_Lin.hxx>
#include <gp_Trsf2d.hxx>
#include <TopoDS_Face.hxx>
#include <TopoDS_Wire.hxx>
#include <TopoDS_Edge.hxx>
#include <TopoDS_Vertex.hxx>
#include <cmath>
#include <algorithm>
#include <array>
#include <functional>
#include <map>
#include <BOPAlgo_GlueEnum.hxx>
#include <BRepAlgoAPI_Common.hxx>
#include <BRepAlgoAPI_Cut.hxx>
#include <BRepAlgoAPI_Fuse.hxx>
#include <BRepAlgoAPI_Splitter.hxx>
#include <BRepBndLib.hxx>
#include <BRepBuilderAPI_Copy.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepBuilderAPI_MakeSolid.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepCheck_ListOfStatus.hxx>
#include <BRepCheck_Result.hxx>
#include <BRepGProp.hxx>
#include <BRepLib.hxx>
#include <BRepTools.hxx>
#include <BRepPrimAPI_MakePrism.hxx>
#include <BRepPrimAPI_MakeBox.hxx>
#include <Geom_OffsetSurface.hxx>
#include <GProp_GProps.hxx>
#include <BRepFilletAPI_MakeChamfer.hxx>
#include <BRepFilletAPI_MakeFillet.hxx>
#include <BRepOffsetAPI_MakeOffsetShape.hxx>
#include <BRepOffset_MakeOffset.hxx>
#include <BRepOffsetAPI_MakeThickSolid.hxx>
#include <BRep_Builder.hxx>
#include <BRep_Tool.hxx>
#include <BinTools.hxx>
#include <ShapeFix_Shape.hxx>
#include <ShapeUpgrade_UnifySameDomain.hxx>
#include <ShapeUpgrade_ShapeDivideContinuity.hxx>
#include <Standard_Failure.hxx>
#include <TColgp_Array1OfPnt2d.hxx>
#include <TopExp.hxx>
#include <TopExp_Explorer.hxx>
#include <TopTools_IndexedDataMapOfShapeListOfShape.hxx>
#include <TopTools_IndexedMapOfShape.hxx>
#include <TopTools_ListOfShape.hxx>
#include <TopTools_MapOfShape.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Shell.hxx>
#include <TopoDS_Solid.hxx>

#include <cstdint>
#include <cstdio>
#include <chrono>
#include <cstdlib>
#include <spdlog/spdlog.h>
#include <cstring>
#include <sstream>

namespace cc::kernel {

bool junctionFillet(const TopoDS_Shape&, const std::vector<TopoDS_Edge>&, double, OpResult&);   // JunctionFillet.cpp
bool knifeFillet(const TopoDS_Shape& shape, const TopoDS_Edge& E, double r, OpResult& out);   // KnifeFillet.cpp

using nlohmann::json;

namespace {

TopTools_ListOfShape listOf(const std::vector<TopoDS_Shape>& v, size_t from = 0, size_t to = size_t(-1))
{
    TopTools_ListOfShape l;
    for (size_t i = from; i < v.size() && i < to; ++i)
        l.Append(v[i]);
    return l;
}

const TopoDS_Shape& sub(const TopTools_IndexedMapOfShape& m, const json& index, const char* what)
{
    if (!index.is_number_integer())
        throw KernelError(std::string("bad ") + what + " index " + index.dump());
    const int i = index.get<int>();
    if (i < 0 || i >= m.Extent())
        throw KernelError(std::string("no ") + what + " " + std::to_string(i));
    return m(i + 1);
}

void checkValid(const TopoDS_Shape& s, const char* what)
{
    if (s.IsNull())
        throw KernelError(std::string(what) + " gave nothing");
    BRepCheck_Analyzer a(s);
    if (!a.IsValid())
        throw KernelError(std::string(what) + " gave an invalid solid");
}

// What BRepCheck finds wrong (CLEANCAD_KERNEL_DEBUG=1: to stderr), for diagnosing a refusal.
void reportInvalid(const TopoDS_Shape& s, const char* what)
{
    if (!std::getenv("CLEANCAD_KERNEL_DEBUG"))
        return;
    BRepCheck_Analyzer a(s);
    for (TopAbs_ShapeEnum k : {TopAbs_VERTEX, TopAbs_EDGE, TopAbs_WIRE, TopAbs_FACE, TopAbs_SHELL, TopAbs_SOLID}) {
        TopTools_IndexedMapOfShape m;
        TopExp::MapShapes(s, k, m);
        for (int i = 1; i <= m.Extent(); ++i) {
            const Handle(BRepCheck_Result)& r = a.Result(m(i));
            if (r.IsNull())
                continue;
            for (BRepCheck_ListIteratorOfListOfStatus it(r->Status()); it.More(); it.Next())
                if (it.Value() != BRepCheck_NoError)
                    std::fprintf(stderr, "%s: invalid %d #%d status %d\n", what, int(k), i, int(it.Value()));
            for (r->InitContextIterator(); r->MoreShapeInContext(); r->NextShapeInContext())
                for (BRepCheck_ListIteratorOfListOfStatus it(r->StatusOnShape()); it.More(); it.Next())
                    if (it.Value() != BRepCheck_NoError)
                        std::fprintf(stderr, "%s: invalid %d #%d in context %d status %d\n", what, int(k), i, int(r->ContextualShape().ShapeType()), int(it.Value()));
        }
    }
}

// A fillet's or chamfer's result BRepCheck refuses (OCCT leaves a wire on a face open by a tolerance, a
// rim edge's ends not quite met), repaired by ShapeFix when that's all it is: valid after, a solid still, its
// volume within a fraction of a percent of the unrepaired one. The repair's renames are merged into history.
static double dressUpVolume(const TopoDS_Shape& s)
{
    GProp_GProps p;
    BRepGProp::VolumeProperties(s, p);
    return p.Mass();
}

bool repairDressUp(OpResult& r, const char* what)
{
    try {
        reportInvalid(r.shape, what);
        Handle(ShapeFix_Shape) fix = new ShapeFix_Shape(r.shape);
        fix->SetPrecision(1e-7);
        fix->SetMaxTolerance(1e-3);
        fix->Perform();
        const TopoDS_Shape fixed = fix->Shape();
        if (fixed.IsNull() || !BRepCheck_Analyzer(fixed).IsValid())
            return false;
        const double v0 = std::abs(dressUpVolume(r.shape)), v1 = std::abs(dressUpVolume(fixed));
        if (v1 <= 0 || std::abs(v1 - v0) > 1e-3 * std::max(1.0, v0))
            return false;
        r.shape = fixed;
        if (r.history && !fix->Context().IsNull())
            r.history->Merge(fix->Context()->History());
        return true;
    } catch (const Standard_Failure&) {
        return false;
    }
}

// One edge's round as asked: a law along it, two end radii, or one.
static void addFilletEdge(BRepFilletAPI_MakeFillet& mk, const TopoDS_Edge& E, const json& e)
{
    if (e.contains("law")) {
        const json& law = e["law"];
        double f, l;
        BRep_Tool::Range(E, f, l);
        TColgp_Array1OfPnt2d ur(1, int(law.size()));
        int k = 1;
        for (const json& p : law)
            ur.SetValue(k++, gp_Pnt2d(f + (l - f) * p.at(0).get<double>(), p.at(1).get<double>()));
        mk.Add(ur, E);
    } else if (e.contains("r1")) {
        mk.Add(e["r1"].get<double>(), e["r2"].get<double>(), E);
    } else {
        mk.Add(e.at("r").get<double>(), E);
    }
}

using FilletEdges = std::vector<std::pair<TopoDS_Edge, const json*>>;

// One try at a fillet. mode 0: OCCT's defaults; 1: polynomial blend surfaces (ChFi3d_Polynomial) in place of the
// rational ones; 2: looser approximation (a thin wedge's blend is long and nearly flat, its walk along the edge stops
// short at the defaults). False when OCCT can't, or gives what isn't valid and can't be repaired.
static bool filletTry(const TopoDS_Shape& shape, const FilletEdges& list, int mode, OpResult& out,
                      const TopoDS_Edge* alternate = nullptr)
{
    try {
        BRepFilletAPI_MakeFillet mk(shape, mode == 1 ? ChFi3d_Polynomial : ChFi3d_Rational);
        if (mode == 2)
            mk.SetParams(1e-2, 1e-6, 1e-5, 1e-4, 1e-5, 1e-4);
        if (alternate) {
            addFilletEdge(mk, *alternate, *list.front().second);
            const int contour = mk.Contour(*alternate);
            for (const auto& [edge, data] : list)
                if (!contour || mk.Contour(edge) != contour)
                    return false;
        } else {
            for (const auto& [edge, data] : list)
                addFilletEdge(mk, edge, *data);
        }
        mk.Build();
        if (!mk.IsDone() || mk.Shape().IsNull())
            return false;
        OpResult r;
        r.shape = mk.Shape();
        TopTools_ListOfShape args;
        args.Append(shape);
        r.history = new BRepTools_History(args, mk);
        if (!BRepCheck_Analyzer(r.shape).IsValid() && !repairDressUp(r, "fillet"))
            return false;
        out = r;
        return true;
    } catch (const Standard_Failure&) {
        return false;
    }
}

// The blend builder can fail at one starting edge but follow the same
// tangent chain successfully from another. Only constant rounds are invariant
// to the starting parameter. Retain a failed closed contour for the junction
// builder only when it covers every pick at the same radius.
static bool retryContour(const TopoDS_Shape& shape, const FilletEdges& list, OpResult& out,
                         std::vector<TopoDS_Edge>* closedContour = nullptr)
{
    if (list.empty() || !list[0].second->contains("r"))
        return false;
    for (const auto& [edge, data] : list)
        if (!data->contains("r") || data->at("r") != list[0].second->at("r"))
            return false;
    try {
        BRepFilletAPI_MakeFillet chain(shape);
        const auto& edge = list.front().first;
        chain.Add(edge);
        const int id = chain.Contour(edge);
        if (!id)
            return false;
        for (const auto& [picked, data] : list)
            if (chain.Contour(picked) != id)
                return false;
        int tried = 0;
        for (int i = 1; i <= chain.NbEdges(id) && tried < 3; ++i) {
            const auto& seed = chain.Edge(id, i);
            if (seed.IsSame(edge))
                continue;
            ++tried;
            if (filletTry(shape, list, 0, out, &seed))
                return true;
        }
        if (closedContour && chain.Closed(id)) {
            std::vector<TopoDS_Edge> contour;
            for (int i = 1; i <= chain.NbEdges(id); ++i)
                contour.push_back(chain.Edge(id, i));
            closedContour->swap(contour);
        }
    } catch (const Standard_Failure&) {
    }
    return false;
}

static bool roundSplitCylinder(const TopoDS_Shape& shape, const TopoDS_Shape& tool, bool onBoss,
                               const FilletEdges& list, OpResult& out)
{
    try {
        TopTools_ListOfShape args, tools;
        args.Append(shape);
        tools.Append(tool);
        BRepAlgoAPI_Splitter split;
        split.SetArguments(args);
        split.SetTools(tools);
        split.SetNonDestructive(true);
        split.Build();
        if (!split.IsDone())
            return false;
        TopTools_IndexedMapOfShape solids;
        TopExp::MapShapes(split.Shape(), TopAbs_SOLID, solids);
        if (solids.Extent() != (onBoss ? 1 : 2))
            return false;
        for (int i = 1; i <= solids.Extent(); ++i) {
            TopTools_IndexedMapOfShape current;
            TopExp::MapShapes(solids(i), TopAbs_EDGE, current);
            FilletEdges now;
            for (const auto& [edge, data] : list) {
                const auto before = now.size();
                if (current.Contains(edge))
                    now.push_back({edge, data});
                else
                    for (const auto& image : split.Modified(edge))
                        if (image.ShapeType() == TopAbs_EDGE && current.Contains(image))
                            now.push_back({TopoDS::Edge(image), data});
                if (before == now.size()) {
                    now.clear();
                    break;
                }
            }
            OpResult result;
            if (now.empty() || (!filletTry(solids(i), now, 0, result) && !retryContour(solids(i), now, result)))
                continue;
            Handle(BRepTools_History) history = new BRepTools_History(args, split);
            history->Merge(result.history);
            if (!onBoss) {
                BRepAlgoAPI_Fuse fuse(result.shape, solids(3 - i));
                if (!fuse.IsDone())
                    continue;
                history->Merge(fuse.History());
                result.shape = fuse.Shape();
            }
            const double before = dressUpVolume(result.shape);
            result.shape = unifyFaces(result.shape, history);
            TopTools_IndexedMapOfShape joined;
            TopExp::MapShapes(result.shape, TopAbs_SOLID, joined);
            if (joined.Extent() != 1 || !BRepCheck_Analyzer(result.shape).IsValid() ||
                std::abs(dressUpVolume(result.shape) - before) > 1e-6 * std::max(1., std::abs(before)))
                continue;
            result.history = history;
            out = result;
            return true;
        }
    } catch (const Standard_Failure&) {
    }
    return false;
}

// Work around an interrupted seam on a cylindrical boss. When a tangent
// contour runs into that seam OCCT can return a "valid" solid with the
// entire boss missing. Split off the actual material of the boss, round the
// web, then reunite the two. For an edge on the boss itself a second
// generator suffices to keep the periodic wire closed.
static bool splitCylinderTry(const TopoDS_Shape& shape, const FilletEdges& list, OpResult& out, bool& protectBoss,
                             bool awayFromSeam = false)
{
    if (list.empty() || std::any_of(list.begin(), list.end(), [](const auto& p) { return !p.second->contains("r"); }))
        return false;
    try {
        for (TopExp_Explorer fx(shape, TopAbs_FACE); fx.More(); fx.Next()) {
            const auto& face = TopoDS::Face(fx.Current());
            if (BRepAdaptor_Surface(face, false).GetType() != GeomAbs_Cylinder)
                continue;
            TopTools_MapOfShape seams;
            for (TopExp_Explorer x(face, TopAbs_EDGE); x.More(); x.Next())
                if (BRep_Tool::IsClosed(TopoDS::Edge(x.Current()), face))
                    seams.Add(x.Current());
            if (!awayFromSeam && seams.Extent() < 2)
                continue;
            TopTools_IndexedMapOfShape rim, ends;
            TopExp::MapShapes(face, TopAbs_EDGE, rim);
            const bool onBoss = std::any_of(list.begin(), list.end(), [&](const auto& p) { return rim.Contains(p.first); });
            BRepAdaptor_Surface surface(face);
            const double lo = surface.FirstVParameter(), hi = surface.LastVParameter();
            if (onBoss) {
                if (awayFromSeam)
                    continue;
                const double u = (surface.FirstUParameter() + surface.LastUParameter()) / 2;
                const auto tool = BRepBuilderAPI_MakeEdge(surface.Value(u, lo), surface.Value(u, hi)).Edge();
                if (roundSplitCylinder(shape, tool, true, list, out))
                    return true;
                continue;
            }

            if (awayFromSeam) {
                // The other side of the web can end on a short generator
                // instead of the seam. Only retry after normal rounds fail.
                if ((face.Orientation() == TopAbs_FORWARD) != surface.Cylinder().Direct())
                    continue;
                for (const auto& edge : rim) {
                    const auto& e = TopoDS::Edge(edge);
                    if (seams.Contains(e) || BRep_Tool::Degenerated(e))
                        continue;
                    const BRepAdaptor_Curve line(e);
                    if (line.GetType() == GeomAbs_Line && line.LastParameter() - line.FirstParameter() < hi - lo - Precision::Confusion())
                        TopExp::MapShapes(e, TopAbs_VERTEX, ends);
                }
            } else {
                for (const auto& seam : seams)
                    TopExp::MapShapes(seam, TopAbs_VERTEX, ends);
            }
            if (ends.IsEmpty())
                continue;
            BRepFilletAPI_MakeFillet chain(shape);
            bool meetsBoss = false;
            for (const auto& [edge, data] : list) {
                chain.Add(edge);
                const int id = chain.Contour(edge);
                if (id && (ends.Contains(chain.FirstVertex(id)) || ends.Contains(chain.LastVertex(id)))) {
                    meetsBoss = true;
                    break;
                }
            }
            if (!meetsBoss)
                continue;
            if (!awayFromSeam)
                protectBoss = true;   // an unprotected round here may erase the boss
            const auto cyl = surface.Cylinder();
            const auto axis = cyl.Axis();
            const auto start = axis.Location().Translated(gp_Vec(axis.Direction()) * (lo - 1));
            // Match the boss seam first. An arbitrary seam can split the
            // previous round and leave crossed wires when rejoining. If the
            // new round itself ends on the seam, try the two sides of the
            // cylinder away from that contact, then the original default.
            const auto& frame = cyl.Position();
            for (const auto& x : {frame.XDirection(), frame.YDirection(), frame.YDirection().Reversed(),
                                  gp_Ax2(start, axis.Direction()).XDirection()}) {
                const gp_Ax2 placement(start, axis.Direction(), x);
                const auto tool = BRepPrimAPI_MakeCylinder(placement, cyl.Radius(), hi - lo + 2).Shape();
                if (roundSplitCylinder(shape, tool, false, list, out))
                    return true;
            }
        }
    } catch (const Standard_Failure&) {
    }
    return false;
}

// Fillets try harder before giving up (a thin knife edge trips OCCT's defaults where the round fits): the edges
// together with the default, polynomial and looser settings, then (plain radii) one edge at a time on the result of
// the last. "quick": true (Fillet.cpp's probes for what would fit) makes one try only.
OpResult fillet(const OpRequest& req)
{
    const TopoDS_Shape& shape = req.shapes.at(0);
    TopTools_IndexedMapOfShape edges;
    TopExp::MapShapes(shape, TopAbs_EDGE, edges);
    FilletEdges list;
    bool laws = false;
    for (const json& e : req.params.at("edges")) {
        list.push_back({TopoDS::Edge(sub(edges, e.at("index"), "edge")), &e});
        laws = laws || e.contains("law");
    }
    const bool quick = req.params.value("quick", false);
    OpResult r;
    bool protectBoss = false;
    if (!quick && !laws && splitCylinderTry(shape, list, r, protectBoss))
        return r;
    std::vector<TopoDS_Edge> closedContour;
    for (int mode = 0; !protectBoss && mode < 3; ++mode) {
        if (filletTry(shape, list, mode, r))
            return r;
        if (quick)
            break;
        if (mode == 0 && retryContour(shape, list, r, &closedContour))
            return r;
    }
    const bool chord = req.params.value("chord", false);
    if (!quick && !laws && !protectBoss && closedContour.empty() && splitCylinderTry(shape, list, r, protectBoss, true))
        return r;
    if (!chord && !closedContour.empty() &&
        junctionFillet(shape, closedContour, list.front().second->at("r").get<double>(), r))
        return r;

    // A plain round on a knife edge OCCT can't make (the ball rolls back far along a curving wedge, past the faces at the
    // edge's ends): built by construction, as Fusion's comes out (KnifeFillet.cpp).
    auto knife = [&](const TopoDS_Shape& on, const TopoDS_Edge& E, const json& e, OpResult& step) {
        return !chord && e.contains("r") && !e.contains("r1") && !e.contains("law") && knifeFillet(on, E, e["r"].get<double>(), step);
    };
    if (!quick && !protectBoss && list.size() == 1 && knife(shape, list[0].first, *list[0].second, r))
        return r;
    if (!quick && list.size() > 1 && !laws) {
        TopoDS_Shape cur = shape;
        Handle(BRepTools_History) h;
        bool ok = true;
        for (const auto& [E, e] : list) {
            FilletEdges now;
            // OCCT can report an untouched edge as removed when a neighbouring
            // face was rebuilt. Trust membership in the current solid first,
            // and use its oriented edge just as a fresh pick would.
            TopTools_IndexedMapOfShape current;
            TopExp::MapShapes(cur, TopAbs_EDGE, current);
            if (const int i = current.FindIndex(E)) {
                now.push_back({TopoDS::Edge(current(i)), e});
            } else if (!h.IsNull()) {
                for (const TopoDS_Shape& m : h->Modified(E))
                    if (const int i = current.FindIndex(m))
                        now.push_back({TopoDS::Edge(current(i)), e});
            }
            OpResult step;
            bool protectStep = false;
            bool done = splitCylinderTry(cur, now, step, protectStep);
            for (int mode = 0; mode < 3 && !protectStep && !done && !now.empty(); ++mode)
                done = filletTry(cur, now, mode, step);
            if (!done && !protectStep)
                done = splitCylinderTry(cur, now, step, protectStep, true);
            if (!done && !protectStep && now.size() == 1)
                done = retryContour(cur, now, step) || knife(cur, now[0].first, *now[0].second, step);
            if (!done) {
                ok = false;
                break;
            }
            if (h.IsNull()) {
                h = step.history;
            } else {
                h->Merge(step.history);
            }
            cur = step.shape;
        }
        if (ok) {
            r.shape = cur;
            r.history = h;
            return r;
        }
    }
    throw KernelError("the fillet can't be built (a radius too large for its faces, or edges meeting badly)");
}

// Offset Face's analytic try (BRepOffset_MakeOffset, Skin, the faces at "distance", the rest at 0), in the guard: on a
// helical groove's exact faces OCCT's intersection pass ran for many minutes, which in the app would freeze it.
// params {"faces": [face index], "distance": mm, "intersection": bool}.
OpResult offsetFaces(const OpRequest& req)
{
    const TopoDS_Shape& shape = req.shapes.at(0);
    TopTools_IndexedMapOfShape faces;
    TopExp::MapShapes(shape, TopAbs_FACE, faces);
    BRepOffset_MakeOffset mo;
    mo.Initialize(shape, 0.0, 1e-5, BRepOffset_Skin, req.params.value("intersection", false), false, GeomAbs_Intersection);
    const double dist = req.params.at("distance").get<double>();
    for (const json& i : req.params.at("faces"))
        mo.SetOffsetOnFace(TopoDS::Face(sub(faces, i, "face")), dist);
    mo.MakeOffsetShape();
    if (!mo.IsDone() || mo.Shape().IsNull())
        throw KernelError("the offset failed in the kernel");
    OpResult r;
    r.shape = mo.Shape();
    r.history = new BRepTools_History(listOf(req.shapes, 0, 1), mo);
    return r;
}

OpResult chamfer(const OpRequest& req)
{
    const TopoDS_Shape& shape = req.shapes.at(0);
    TopTools_IndexedMapOfShape edges, faces;
    TopExp::MapShapes(shape, TopAbs_EDGE, edges);
    TopExp::MapShapes(shape, TopAbs_FACE, faces);
    TopTools_IndexedDataMapOfShapeListOfShape ef;
    TopExp::MapShapesAndUniqueAncestors(shape, TopAbs_EDGE, TopAbs_FACE, ef);
    BRepFilletAPI_MakeChamfer mk(shape);
    for (const json& e : req.params.at("edges")) {
        const TopoDS_Edge E = TopoDS::Edge(sub(edges, e.at("index"), "edge"));
        const double d = e.at("d").get<double>();
        TopoDS_Face F;
        if (e.contains("face")) {
            F = TopoDS::Face(sub(faces, e["face"], "face"));
        } else if (ef.Contains(E) && !ef.FindFromKey(E).IsEmpty()) {
            F = TopoDS::Face(ef.FindFromKey(E).First());
        }
        if (e.contains("angle")) {
            mk.AddDA(d, e["angle"].get<double>(), E, F);
        } else if (e.contains("d2")) {
            mk.Add(d, e["d2"].get<double>(), E, F);
        } else {
            mk.Add(d, E);
        }
    }
    mk.Build();
    if (!mk.IsDone())
        throw KernelError("the chamfer can't be built (a distance too large for its faces?)");
    OpResult r;
    r.shape = mk.Shape();
    if (r.shape.IsNull())
        throw KernelError("the chamfer gave nothing");
    r.history = new BRepTools_History(listOf(req.shapes, 0, 1), mk);
    if (!BRepCheck_Analyzer(r.shape).IsValid() && !repairDressUp(r, "chamfer"))
        throw KernelError("the chamfer gave an invalid solid");
    return r;
}

// Faces an offset made from input faces become "generated" when the input face stays too (a
// shell's inner faces), so they get names of their own.
Handle(BRepTools_History) offsetHistory(const TopoDS_Shape& input, const TopoDS_Shape& result,
                                        BRepBuilderAPI_MakeShape& mk, const TopTools_ListOfShape& removed)
{
    Handle(BRepTools_History) h = new BRepTools_History();
    TopTools_IndexedMapOfShape inFaces, inEdges, resFaces;
    TopExp::MapShapes(input, TopAbs_FACE, inFaces);
    TopExp::MapShapes(input, TopAbs_EDGE, inEdges);
    TopExp::MapShapes(result, TopAbs_FACE, resFaces);
    for (int i = 1; i <= inFaces.Extent(); ++i) {
        const TopoDS_Shape& f = inFaces(i);
        bool isRemoved = false;
        for (const TopoDS_Shape& x : removed)
            isRemoved = isRemoved || x.IsSame(f);
        const bool kept = resFaces.Contains(f);
        for (const TopoDS_Shape& m : mk.Modified(f)) {
            if (m.IsSame(f) || !resFaces.Contains(m))
                continue;
            if (kept || isRemoved)
                h->AddGenerated(f, m);
            else
                h->AddModified(f, m);
        }
        for (const TopoDS_Shape& g : mk.Generated(f))
            if (resFaces.Contains(g) && !g.IsSame(f))
                h->AddGenerated(f, g);
        if (!kept && h->Modified(f).IsEmpty() && (isRemoved || mk.IsDeleted(f)))
            h->Remove(f);
    }
    for (int i = 1; i <= inEdges.Extent(); ++i)
        for (const TopoDS_Shape& g : mk.Generated(inEdges(i)))
            if (g.ShapeType() == TopAbs_FACE && resFaces.Contains(g))
                h->AddGenerated(inEdges(i), g);
    return h;
}

namespace {

double volumeOf(const TopoDS_Shape& s)
{
    GProp_GProps p;
    BRepGProp::VolumeProperties(s, p);
    return p.Mass();
}

std::string offsetFailure(BRepOffset_Error error)
{
    switch (error) {
    case BRepOffset_C0Geometry:
        return "Shell cannot offset a face with an internal spline continuity break";
    case BRepOffset_BadNormalsOnGeometry:
        return "Shell cannot offset a face with an undefined surface normal";
    case BRepOffset_NotConnectedShell:
        return "Shell needs a connected closed solid";
    case BRepOffset_MixedConnectivity:
        return "Shell cannot offset a join that changes between tangent and sharp along its edge";
    default:
        return "the shell can't be built (the offset surfaces could not be joined; try a smaller thickness)";
    }
}

struct ShellOpening {
    gp_Pln end;
    TopTools_IndexedMapOfShape caps;
};

// Re-trim the wall support, not an extrusion of the cap outline. Offset spline
// surfaces retain the original fillet's parameter domain, although the closed
// offset trims the face short of the opening. BRepLib::ExtendFace does not handle
// Geom_OffsetSurface; use its existing support without approximating that surface.
TopoDS_Face shellWallSupport(const TopoDS_Face& face, const std::array<bool, 4>& expand, double length)
{
    const auto surface = BRep_Tool::Surface(face);
    if (surface->IsKind(STANDARD_TYPE(Geom_OffsetSurface))) {
        double a, b, c, d;
        surface->Bounds(a, b, c, d);
        if (Precision::IsInfinite(a) || Precision::IsInfinite(b) ||
            Precision::IsInfinite(c) || Precision::IsInfinite(d))
            throw KernelError("Shell cannot extend this offset wall to the opening plane");
        auto result = BRepBuilderAPI_MakeFace(surface, a, b, c, d, BRep_Tool::Tolerance(face)).Face();
        result.Orientation(face.Orientation());
        return result;
    }
    // ExtendFace may modify bounded geometry. Never give it a surface shared
    // with the original or the closed offset.
    BRepBuilderAPI_Copy copy(face, true, false);
    TopoDS_Face result;
    BRepLib::ExtendFace(TopoDS::Face(copy.Shape()), length, expand[0], expand[1], expand[2], expand[3], result);
    return result;
}

TopoDS_Shape shellCommon(const TopoDS_Shape& a, const TopoDS_Shape& b)
{
    BRepAlgoAPI_Common common;
    common.SetArguments(listOf({a}));
    common.SetTools(listOf({b}));
    common.SetNonDestructive(true);
    common.SetFuzzyValue(1e-5);
    common.Build();
    if (!common.IsDone() || common.HasErrors())
        throw KernelError("Shell could not intersect the offset walls at an opening");
    return common.Shape();
}

// Partition only the thin band between the offset cap and the selected opening
// plane. The cells incident to the cap are the continuing cavity. Their sides
// come from the actual wall surfaces; the box merely bounds the intersection.
TopTools_ListOfShape shellOpeningCells(const TopoDS_Shape& big, const TopoDS_Shape& small,
                                      const std::vector<ShellOpening>& openings, double thickness,
                                      std::vector<std::pair<TopoDS_Shape, TopoDS_Shape>>& wallImages)
{
    TopTools_ListOfShape cells;
    TopTools_IndexedMapOfShape faces, allCaps;
    TopExp::MapShapes(small, TopAbs_FACE, faces);
    for (const auto& opening : openings)
        for (int i = 1; i <= opening.caps.Extent(); ++i)
            allCaps.Add(opening.caps(i));
    TopTools_IndexedDataMapOfShapeListOfShape neighbours;
    TopExp::MapShapesAndAncestors(small, TopAbs_EDGE, TopAbs_FACE, neighbours);
    Bnd_Box bounds;
    BRepBndLib::Add(big, bounds);
    const auto lo = bounds.CornerMin(), hi = bounds.CornerMax();
    const gp_Pnt centre((lo.XYZ() + hi.XYZ()) * .5);
    const double radius = lo.Distance(hi) + thickness;
    BRep_Builder builder;
    for (const auto& opening : openings) {
        const gp_Dir normal = opening.end.Axis().Direction();
        std::map<int, std::array<bool, 4>> expansions;
        std::vector<std::pair<TopoDS_Shape, TopoDS_Shape>> tangentRims;
        TopoDS_Compound seed;
        builder.MakeCompound(seed);
        for (int i = 1; i <= opening.caps.Extent(); ++i) {
            builder.Add(seed, opening.caps(i));
            for (TopExp_Explorer e(opening.caps(i), TopAbs_EDGE); e.More(); e.Next())
                for (const auto& f : neighbours.FindFromKey(e.Current())) {
                    if (allCaps.Contains(f))
                        continue;
                    const auto face = TopoDS::Face(f);
                    double a, b, u0, u1, v0, v1;
                    auto curve = BRep_Tool::CurveOnSurface(TopoDS::Edge(e.Current()), face, a, b);
                    if (curve.IsNull())
                        throw KernelError("Shell lost an offset wall's boundary curve");
                    const auto uv = curve->Value((a + b) * .5);
                    gp_Pnt p;
                    gp_Vec du, dv;
                    BRep_Tool::Surface(face)->D1(uv.X(), uv.Y(), p, du, dv);
                    const auto wallNormal = du.Crossed(dv);
                    if (wallNormal.SquareMagnitude() > 1e-20 &&
                        std::abs(gp_Dir(wallNormal).Dot(normal)) > 1 - 1e-8) {
                        // At a tangent cap/fillet join the wall support turns
                        // away from the opening plane. Close that wall's end
                        // along its normal, joining its two boundary curves.
                        // This is a rim face, not a prism through the cap.
                        tangentRims.emplace_back(f, BRepPrimAPI_MakePrism(e.Current(), gp_Vec(normal) * thickness).Shape());
                        continue;
                    }
                    BRepTools::UVBounds(face, u0, u1, v0, v1);
                    const double u = du.Dot(gp_Vec(normal)) * (u1 - u0);
                    const double v = dv.Dot(gp_Vec(normal)) * (v1 - v0);
                    auto& expand = expansions[faces.FindIndex(face)];
                    if (std::abs(u) > .1 * std::abs(v)) expand[u > 0 ? 1 : 0] = true;
                    if (std::abs(v) > .1 * std::abs(u)) expand[v > 0 ? 3 : 2] = true;
                }
        }
        const gp_Vec n(normal), x(opening.end.XAxis().Direction()), y(opening.end.YAxis().Direction());
        const gp_Pnt projected = centre.Translated(-n * gp_Vec(opening.end.Location(), centre).Dot(n));
        const gp_Pnt origin = projected.Translated(-n * thickness - (x + y) * radius);
        const auto band = BRepPrimAPI_MakeBox(gp_Ax2(origin, normal, opening.end.XAxis().Direction()),
                                             2 * radius, 2 * radius, thickness).Shape();
        const auto domain = shellCommon(big, band);
        TopTools_ListOfShape tools;
        std::vector<std::pair<TopoDS_Shape, TopoDS_Shape>> clipped;
        for (const auto& [source, rim] : tangentRims)
            for (TopExp_Explorer f(rim, TopAbs_FACE); f.More(); f.Next()) {
                tools.Append(f.Current());
                clipped.emplace_back(source, f.Current());
            }
        for (int i = 1; i <= faces.Extent(); ++i) {
            if (allCaps.Contains(faces(i)))
                continue;
            auto face = TopoDS::Face(faces(i));
            if (const auto found = expansions.find(i); found != expansions.end())
                face = shellWallSupport(face, found->second, thickness * 2);
            const auto local = shellCommon(face, band);
            for (TopExp_Explorer f(local, TopAbs_FACE); f.More(); f.Next()) {
                tools.Append(f.Current());
                clipped.emplace_back(faces(i), f.Current());
            }
        }
        BRepAlgoAPI_Splitter split;
        split.SetArguments(listOf({domain}));
        split.SetTools(tools);
        split.SetNonDestructive(true);
        split.SetFuzzyValue(1e-5);
        split.Build();
        if (!split.IsDone() || split.HasErrors())
            throw KernelError("Shell could not join the offset walls at an opening");
        double covered = 0;
        TopTools_IndexedMapOfShape cellFaces;
        for (TopExp_Explorer s(split.Shape(), TopAbs_SOLID); s.More(); s.Next()) {
            GProp_GProps overlap;
            BRepGProp::SurfaceProperties(shellCommon(s.Current(), seed), overlap);
            if (overlap.Mass() <= 1e-7)
                continue;
            bool reachesOpening = false;
            for (TopExp_Explorer f(s.Current(), TopAbs_FACE); f.More(); f.Next()) {
                BRepAdaptor_Surface surface(TopoDS::Face(f.Current()));
                if (surface.GetType() != GeomAbs_Plane ||
                    std::abs(surface.Plane().Axis().Direction().Dot(normal)) < 1 - 1e-8 ||
                    opening.end.Distance(surface.Plane().Location()) > 1e-5)
                    continue;
                GProp_GProps area;
                BRepGProp::SurfaceProperties(f.Current(), area);
                reachesOpening = reachesOpening || area.Mass() > 1e-7;
            }
            if (!reachesOpening)
                throw KernelError("Shell's offset walls do not reach the selected opening plane");
            covered += overlap.Mass();
            checkValid(s.Current(), "shell opening");
            cells.Append(s.Current());
            TopExp::MapShapes(s.Current(), TopAbs_FACE, cellFaces);
        }
        GProp_GProps seedArea;
        BRepGProp::SurfaceProperties(seed, seedArea);
        if (std::abs(covered - seedArea.Mass()) > 1e-5 * std::max(1., seedArea.Mass()))
            throw KernelError("Shell could not continue the whole opening through its offset walls");
        for (const auto& [source, clip] : clipped) {
            if (cellFaces.Contains(clip)) wallImages.emplace_back(source, clip);
            for (const auto& image : split.Modified(clip))
                if (cellFaces.Contains(image)) wallImages.emplace_back(source, image);
        }
    }
    return cells;
}

// Build the closed offset cavity, then open it at the selected planes using
// continued wall surfaces. Straight prisms of offset caps change tapered wall
// thickness at the rims and must not be used as the opening's boundary.
OpResult shellByCut(const TopoDS_Shape& shape, const TopTools_ListOfShape& remove, double t, GeomAbs_JoinType join,
                    bool intersect)
{
    BRepOffsetAPI_MakeOffsetShape off;
    off.PerformByJoin(shape, -t, 1e-4, BRepOffset_Skin, intersect, false, join);
    if (!off.IsDone())
        throw KernelError(offsetFailure(off.MakeOffset().Error()));
    // IsDone also accepts partial/open offsets. Never cut with one, or silently
    // choose the last component of an offset that splits into several shells.
    TopoDS_Shell sh;
    for (TopExp_Explorer ex(off.Shape(), TopAbs_SHELL); ex.More(); ex.Next()) {
        if (!sh.IsNull())
            throw KernelError("the shell's offset split into multiple shells");
        sh = TopoDS::Shell(ex.Current());
    }
    if (sh.IsNull())
        throw KernelError("the shell gave no offset surface");
    TopoDS_Solid offsetSolid = BRepBuilderAPI_MakeSolid(sh).Solid();
    if (!BRepLib::OrientClosedSolid(offsetSolid))
        throw KernelError("the shell's offset is not closed");
    checkValid(offsetSolid, "the shell's offset");
    const bool inside = t > 0;
    const TopoDS_Shape big = inside ? shape : TopoDS_Shape(offsetSolid);
    const TopoDS_Shape small = inside ? TopoDS_Shape(offsetSolid) : shape;
    TopTools_IndexedMapOfShape offsetFaces;
    TopExp::MapShapes(offsetSolid, TopAbs_FACE, offsetFaces);
    std::vector<ShellOpening> openingGroups;
    for (const TopoDS_Shape& f : remove) {
        const TopoDS_Face face = TopoDS::Face(f);
        BRepAdaptor_Surface su(face);
        if (su.GetType() != GeomAbs_Plane)
            throw KernelError("the shell can't open a curved face that meets its neighbours tangentially");
        gp_Dir n = su.Plane().Axis().Direction();
        if (!su.Plane().Direct())   // (a mirrored face: its plane's frame left-handed, its normal the other way)
            n.Reverse();
        if (face.Orientation() == TopAbs_REVERSED)
            n.Reverse();
        // The opening's outline: the face on the inner surface (inside: its offset).
        TopTools_IndexedMapOfShape openings;
        if (inside) {
            for (const TopoDS_Shape& g : off.Generated(face))
                if (offsetFaces.Contains(g))
                    openings.Add(g);
            for (const TopoDS_Shape& g : off.Modified(face))
                if (offsetFaces.Contains(g))
                    openings.Add(g);
            if (openings.IsEmpty())
                throw KernelError("the shell lost a removed face's offset");
        } else {
            openings.Add(face);
        }
        const gp_Pnt end = su.Plane().Location().Translated(gp_Vec(n) * (inside ? 0 : -t));
        auto group = std::find_if(openingGroups.begin(), openingGroups.end(), [&](const ShellOpening& g) {
            return g.end.Axis().Direction().Dot(n) > 1 - 1e-10 && g.end.Distance(end) < 1e-7;
        });
        if (group == openingGroups.end()) {
            openingGroups.push_back({gp_Pln(end, n), {}});
            group = std::prev(openingGroups.end());
        }
        for (int i = 1; i <= openings.Extent(); ++i)
            group->caps.Add(openings(i));
    }
    std::vector<std::pair<TopoDS_Shape, TopoDS_Shape>> wallImages;
    const auto tools = shellOpeningCells(big, small, openingGroups, std::abs(t), wallImages);
    // Keep each boolean's input geometry intact: these surfaces are shared
    // with both the offset and the intersection cells.
    BRepAlgoAPI_Cut hollow;
    hollow.SetArguments(listOf({big}));
    hollow.SetTools(listOf({small}));
    hollow.SetNonDestructive(true);
    hollow.Build();
    if (!hollow.IsDone() || hollow.HasErrors())
        throw KernelError("Shell could not build the closed offset cavity");
    BRepAlgoAPI_Cut cut;
    TopTools_ListOfShape args;
    args.Append(hollow.Shape());
    cut.SetArguments(args);
    cut.SetTools(tools);
    cut.SetNonDestructive(true);
    cut.Build();
    if (!cut.IsDone() || cut.HasErrors())
        throw KernelError("the shell can't be built (its opening failed)");
    OpResult r;
    r.shape = cut.Shape();
    checkValid(r.shape, "the shell");
    TopTools_IndexedMapOfShape solids;
    TopExp::MapShapes(r.shape, TopAbs_SOLID, solids);
    if (solids.Extent() != 1)
        throw KernelError("Shell's openings do not form one connected solid");
    if (std::abs(volumeOf(r.shape)) < 1e-9)
        throw KernelError("the shell left nothing (too thick?)");
    // Names: each original face to what it became, and to its offset's piece.
    TopTools_IndexedMapOfShape inFaces, resFaces;
    TopExp::MapShapes(shape, TopAbs_FACE, inFaces);
    TopExp::MapShapes(r.shape, TopAbs_FACE, resFaces);
    Handle(BRepTools_History) h = new BRepTools_History();
    auto images = [&](const TopoDS_Shape& s) {
        TopTools_ListOfShape out;
        auto append = [&](const TopoDS_Shape& image) {
            for (const auto& m : cut.Modified(image))
                if (resFaces.Contains(m)) out.Append(m);
            if (resFaces.Contains(image)) out.Append(image);
        };
        append(s);
        for (const auto& m : hollow.Modified(s)) append(m);
        for (const auto& [source, image] : wallImages)
            if (source.IsSame(s)) append(image);
        return out;
    };
    for (int i = 1; i <= inFaces.Extent(); ++i) {
        const TopoDS_Shape& f = inFaces(i);
        bool any = false;
        for (const TopoDS_Shape& m : images(f))
            if (!m.IsSame(f) && resFaces.Contains(m)) {
                h->AddModified(f, m);
                any = true;
            } else if (m.IsSame(f)) {
                any = true;
            }
        for (const TopoDS_Shape& g : off.Generated(f))
            for (const TopoDS_Shape& m : images(g))
                if (resFaces.Contains(m))
                    h->AddGenerated(f, m);
        for (const TopoDS_Shape& g : off.Modified(f))
            for (const TopoDS_Shape& m : images(g))
                if (resFaces.Contains(m))
                    h->AddGenerated(f, m);
        if (!any && h->Modified(f).IsEmpty())
            h->Remove(f);
    }
    r.history = h;
    return r;
}

} // namespace

OpResult shellPrepared(const OpRequest& req)
{
    const TopoDS_Shape& shape = req.shapes.at(0);
    TopTools_IndexedMapOfShape faces;
    TopExp::MapShapes(shape, TopAbs_FACE, faces);
    TopTools_ListOfShape remove;
    for (const json& f : req.params.value("faces", json::array()))
        remove.Append(sub(faces, f, "face"));
    const double t = req.params.at("thickness").get<double>();
    const GeomAbs_JoinType join = req.params.value("join", "arc") == "intersection" ? GeomAbs_Intersection : GeomAbs_Arc;
    OpResult r;
    if (remove.IsEmpty()) {
        // A hollow body: the offset surface becomes an inner shell (a void).
        BRepOffsetAPI_MakeOffsetShape mk;
        mk.PerformByJoin(shape, -t, 1e-4, BRepOffset_Skin, false, false, join);
        if (!mk.IsDone())
            throw KernelError(offsetFailure(mk.MakeOffset().Error()));
        TopoDS_Shell inner;
        for (TopExp_Explorer ex(mk.Shape(), TopAbs_SHELL); ex.More(); ex.Next())
            inner = TopoDS::Shell(ex.Current());
        if (inner.IsNull())
            throw KernelError("the shell gave no inner surface");
        TopoDS_Shell outer;
        for (TopExp_Explorer ex(shape, TopAbs_SHELL); ex.More(); ex.Next())
            outer = TopoDS::Shell(ex.Current());
        BRepBuilderAPI_MakeSolid ms;
        if (t > 0) {
            ms.Add(outer);
            ms.Add(TopoDS::Shell(inner.Reversed()));
        } else {
            ms.Add(TopoDS::Shell(inner));
            ms.Add(TopoDS::Shell(outer.Reversed()));
        }
        r.shape = ms.Solid();
        checkValid(r.shape, "the shell");
        r.history = offsetHistory(shape, r.shape, mk, {});
        return r;
    }
    // OCCT's thick solid, its plain way first; then computing where the offset faces meet
    // (its "intersection" mode), which copes with a small face the offset swallows (a 1 mm
    // chamfer on a hole's rim, shelled 2 mm: the plain way gives an invalid solid there).
    std::string firstError;
    for (const bool intersect : {false, true}) {
        BRepOffsetAPI_MakeThickSolid mk;
        bool done = false;
        try {
            mk.MakeThickSolidByJoin(shape, remove, -t, 1e-4, BRepOffset_Skin, intersect, false, join, intersect);
            mk.Build();
            done = mk.IsDone();
        } catch (const Standard_Failure&) {
        }
        // OCCT gives the body back unchanged (and says it's done) when a removed face is tangent to
        // its neighbours (a filleted rim): then the shell is made another way.
        if (!done)
            continue;
        const double v0 = volumeOf(shape), v1 = std::abs(volumeOf(mk.Shape()));
        if (!(v1 > 1e-9 && std::abs(v0 - v1) > 1e-7 * std::max(1.0, v0)))
            continue;
        try {
            checkValid(mk.Shape(), "the shell");
        } catch (const KernelError& e) {
            if (firstError.empty())
                firstError = e.what();
            continue;
        }
        r.shape = mk.Shape();
        r.history = offsetHistory(shape, r.shape, mk, remove);
        return r;
    }
    // The boolean fallback needs the same intersection retry as the thick-solid
    // path. A plain offset can report success after dropping the filleted walls
    // and caps of a multi-opening body; the intersection pass trims them together.
    for (const bool intersect : {false, true}) {
        try {
            return shellByCut(shape, remove, t, join, intersect);
        } catch (const KernelError& e) {
            if (firstError.empty())
                firstError = e.what();
        } catch (const Standard_Failure&) {
        }
    }
    throw KernelError(firstError.empty() ? offsetFailure(BRepOffset_UnknownError) : firstError);
}

OpResult shell(const OpRequest& req)
{
    const TopoDS_Shape& original = req.shapes.at(0);
    TopTools_IndexedMapOfShape originalFaces;
    TopExp::MapShapes(original, TopAbs_FACE, originalFaces);
    bool needsSplit = false;
    for (int i = 1; i <= originalFaces.Extent(); ++i)
        needsSplit = needsSplit || BRep_Tool::Surface(TopoDS::Face(originalFaces(i)))->Continuity() == GeomAbs_C0;
    if (!needsSplit)
        return shellPrepared(req);

    // A valid stitched solid can contain a spline face with an internal C0
    // knot. OCCT rejects the entire offset before inspecting the requested
    // wall thickness. Split only at those knots, without smoothing the shape,
    // so each resulting face has the continuity the offset algorithm needs.
    ShapeUpgrade_ShapeDivideContinuity split(original);
    split.SetSurfaceCriterion(GeomAbs_C1);
    split.SetBoundaryCriterion(GeomAbs_C1);
    split.SetSurfaceSegmentMode(true);
    split.SetTolerance(1e-7);
    split.Perform();
    const TopoDS_Shape prepared = split.Result();
    if (prepared.IsNull())
        throw KernelError("Shell could not split the spline faces at their continuity breaks");
    reportInvalid(prepared, "shell preparation");
    // BRepGProp's numerical integration changes with the face partition, even
    // for an exact split of the same spline. Use this only as a coarse guard;
    // the divider's 1e-7 geometric tolerance controls the actual modification.
    GProp_GProps before, after;
    BRepGProp::VolumePropertiesGK(original, before, 1e-7, false, true);
    BRepGProp::VolumePropertiesGK(prepared, after, 1e-7, false, true);
    if (!BRepCheck_Analyzer(prepared).IsValid() ||
        std::abs(after.Mass() - before.Mass()) > 1e-4 * std::max(1.0, std::abs(before.Mass())))
        throw KernelError("Shell could not split the spline faces at their continuity breaks without changing the solid");

    const auto context = split.GetContext();
    OpRequest next = req;
    next.shapes[0] = prepared;
    next.params["faces"] = json::array();
    TopTools_IndexedMapOfShape preparedFaces;
    TopExp::MapShapes(prepared, TopAbs_FACE, preparedFaces);
    for (const auto& index : req.params.value("faces", json::array())) {
        const auto image = context->Apply(sub(originalFaces, index, "face"));
        TopTools_IndexedMapOfShape pieces;
        TopExp::MapShapes(image, TopAbs_FACE, pieces);
        if (pieces.IsEmpty())
            throw KernelError("Shell lost the selected opening while splitting a spline face");
        for (int i = 1; i <= pieces.Extent(); ++i) {
            const int mapped = preparedFaces.FindIndex(pieces(i));
            if (!mapped)
                throw KernelError("Shell could not map the selected opening to the prepared solid");
            next.params["faces"].push_back(mapped - 1);
        }
    }
    OpResult result;
    try {
        result = shellPrepared(next);
    } catch (const KernelError& e) {
        throw KernelError(std::string("Shell split the internal spline joins, but could not build a valid wall: ") + e.what());
    } catch (const Standard_Failure&) {
        throw KernelError("Shell split the internal spline joins, but could not join the offset faces. "
                          "Try a smaller thickness or rebuild the loft faces with smoother joins");
    }
    Handle(BRepTools_History) history = new BRepTools_History();
    for (const auto kind : {TopAbs_FACE, TopAbs_EDGE, TopAbs_VERTEX}) {
        TopTools_IndexedMapOfShape inputs;
        TopExp::MapShapes(original, kind, inputs);
        for (int i = 1; i <= inputs.Extent(); ++i) {
            const auto image = context->Apply(inputs(i));
            if (image.IsSame(inputs(i)))
                continue;
            TopTools_IndexedMapOfShape pieces;
            TopExp::MapShapes(image, kind, pieces);
            if (pieces.IsEmpty())
                history->Remove(inputs(i));
            for (int j = 1; j <= pieces.Extent(); ++j)
                history->AddModified(inputs(i), pieces(j));
        }
    }
    history->Merge(result.history);
    result.history = history;
    return result;
}

int faceCount(const TopoDS_Shape& s)
{
    TopTools_IndexedMapOfShape faces;
    TopExp::MapShapes(s, TopAbs_FACE, faces);
    return faces.Extent();
}

// The cylinder a face lies on, in world coordinates (its own surface if it has no location); null if it isn't on one.
Handle(Geom_CylindricalSurface) cylinderOf(const TopoDS_Face& f)
{
    TopLoc_Location loc;
    Handle(Geom_Surface) s = BRep_Tool::Surface(f, loc);
    if (auto t = Handle(Geom_RectangularTrimmedSurface)::DownCast(s))
        s = t->BasisSurface();
    Handle(Geom_CylindricalSurface) c = Handle(Geom_CylindricalSurface)::DownCast(s);
    if (!c.IsNull() && !loc.IsIdentity())
        c = Handle(Geom_CylindricalSurface)::DownCast(c->Transformed(loc.Transformation()));
    return c;
}

bool sameCylinder(const gp_Cylinder& a, const gp_Cylinder& b)
{
    const double tol = 1e-7 * std::max(1.0, a.Radius());
    return std::abs(a.Radius() - b.Radius()) < tol && a.Axis().Direction().IsParallel(b.Axis().Direction(), 1e-9) &&
           gp_Lin(a.Axis()).Distance(b.Location()) < tol;
}

// A face moved onto `target` (the same cylinder, perhaps parameterised another way): its edges' curves in the new parameters,
// mapped exactly (a turn, a shift, mirrored in u and / or v). Null if it can't be.
TopoDS_Face rehosted(const TopoDS_Face& face, const Handle(Geom_CylindricalSurface)& target)
{
    const Handle(Geom_CylindricalSurface) own = cylinderOf(face);
    if (own.IsNull())
        return {};
    TopLoc_Location loc;
    BRep_Tool::Surface(face, loc);
    if (!loc.IsIdentity())
        return {};   // (its edges' curves are on the located surface: left as it is)
    const gp_Ax3 a = own->Position(), b = target->Position();
    const double sv = a.Direction().Dot(b.Direction()) > 0 ? 1.0 : -1.0;
    const gp_Dir za = a.Direct() ? a.Direction() : a.Direction().Reversed();
    const gp_Dir zb = b.Direct() ? b.Direction() : b.Direction().Reversed();
    const double su = za.Dot(zb) > 0 ? 1.0 : -1.0;
    const double theta = std::atan2(gp_Vec(a.XDirection()).Dot(gp_Vec(b.YDirection())), gp_Vec(a.XDirection()).Dot(gp_Vec(b.XDirection())));
    const double dv = gp_Vec(b.Location(), a.Location()).Dot(gp_Vec(b.Direction()));
    gp_Trsf2d flip;
    if (su < 0 && sv < 0)
        flip.SetMirror(gp_Pnt2d(0, 0));
    else if (su < 0)
        flip.SetMirror(gp_Ax2d(gp_Pnt2d(0, 0), gp_Dir2d(0, 1)));
    else if (sv < 0)
        flip.SetMirror(gp_Ax2d(gp_Pnt2d(0, 0), gp_Dir2d(1, 0)));
    gp_Trsf2d shift;
    shift.SetTranslation(gp_Vec2d(theta, dv));
    const gp_Trsf2d map = shift.Multiplied(flip);
    const bool normalFlips = su * sv < 0;

    const TopoDS_Face fwd = TopoDS::Face(face.Oriented(TopAbs_FORWARD));
    BRep_Builder bb;
    TopoDS_Face out;
    bb.MakeFace(out, target, BRep_Tool::Tolerance(fwd));
    for (TopExp_Explorer w(fwd, TopAbs_WIRE); w.More(); w.Next()) {
        const TopoDS_Wire wire = TopoDS::Wire(w.Current());
        for (TopExp_Explorer e(wire, TopAbs_EDGE); e.More(); e.Next()) {
            const TopoDS_Edge edge = TopoDS::Edge(e.Current());
            double f0, l0;
            const double tol = BRep_Tool::Tolerance(edge);
            if (BRep_Tool::IsClosed(edge, fwd)) {
                const TopoDS_Edge ef = TopoDS::Edge(edge.Oriented(TopAbs_FORWARD)), er = TopoDS::Edge(edge.Oriented(TopAbs_REVERSED));
                Handle(Geom2d_Curve) c1 = BRep_Tool::CurveOnSurface(ef, fwd, f0, l0), c2 = BRep_Tool::CurveOnSurface(er, fwd, f0, l0);
                if (c1.IsNull() || c2.IsNull())
                    return {};
                c1 = Handle(Geom2d_Curve)::DownCast(c1->Transformed(map));
                c2 = Handle(Geom2d_Curve)::DownCast(c2->Transformed(map));
                // A parameter plane mirrored once swaps which side of the seam is which.
                if (su * sv < 0)
                    std::swap(c1, c2);
                bb.UpdateEdge(ef, c1, c2, out, tol);
            } else {
                Handle(Geom2d_Curve) c = BRep_Tool::CurveOnSurface(edge, fwd, f0, l0);
                if (c.IsNull())
                    return {};
                bb.UpdateEdge(edge, Handle(Geom2d_Curve)::DownCast(c->Transformed(map)), out, tol);
            }
            bb.Range(edge, out, f0, l0);
        }
        // Mirrored once, the parameter plane turns its loops the other way round: so do they, to bound the same side.
        bb.Add(out, su * sv < 0 ? TopoDS::Wire(wire.Reversed()) : wire);
    }
    TopAbs_Orientation o = face.Orientation();
    if (normalFlips)
        o = TopAbs::Reverse(o);
    out.Orientation(o);
    return out;
}

// Faces adjacent on one cylinder that UnifySameDomain left apart: all of each such group moved onto one surface. Null if none.
// A face on a periodic surface whose parameters span more than its period.
bool isWideFace(const TopoDS_Face& f)
{
    const Handle(Geom_Surface) g = BRep_Tool::Surface(f);
    if (g.IsNull())
        return false;
    double u0, u1, v0, v1;
    BRepTools::UVBounds(f, u0, u1, v0, v1);
    return (g->IsUPeriodic() && u1 - u0 > g->UPeriod() + 1e-6) || (g->IsVPeriodic() && v1 - v0 > g->VPeriod() + 1e-6);
}

int wideFaces(const TopoDS_Shape& s)
{
    int n = 0;
    for (TopExp_Explorer ex(s, TopAbs_FACE); ex.More(); ex.Next())
        n += isWideFace(TopoDS::Face(ex.Current()));
    return n;
}

TopoDS_Shape onSharedSurfaces(const TopoDS_Shape& s, const Handle(BRepTools_History)& history)
{
    TopTools_IndexedDataMapOfShapeListOfShape edgeFaces;
    TopExp::MapShapesAndAncestors(s, TopAbs_EDGE, TopAbs_FACE, edgeFaces);
    TopTools_IndexedMapOfShape faces;
    TopExp::MapShapes(s, TopAbs_FACE, faces);
    std::vector<int> parent(size_t(faces.Extent()) + 1);
    for (size_t i = 0; i < parent.size(); ++i)
        parent[i] = int(i);
    std::function<int(int)> root = [&](int i) { return parent[size_t(i)] == i ? i : parent[size_t(i)] = root(parent[size_t(i)]); };
    std::vector<Handle(Geom_CylindricalSurface)> cyl(parent.size());
    for (int i = 1; i <= faces.Extent(); ++i)
        cyl[size_t(i)] = cylinderOf(TopoDS::Face(faces(i)));
    bool any = false;
    for (int i = 1; i <= edgeFaces.Extent(); ++i) {
        std::vector<int> touching;
        for (const TopoDS_Shape& f : edgeFaces(i)) {
            const int k = faces.FindIndex(f);
            if (k > 0 && std::find(touching.begin(), touching.end(), k) == touching.end())
                touching.push_back(k);
        }
        if (touching.size() != 2)
            continue;
        const auto& ca = cyl[size_t(touching[0])];
        const auto& cb = cyl[size_t(touching[1])];
        if (ca.IsNull() || cb.IsNull() || ca == cb || !sameCylinder(ca->Cylinder(), cb->Cylinder()))
            continue;
        parent[size_t(root(touching[1]))] = root(touching[0]);
        any = true;
    }
    if (!any)
        return {};
    std::map<int, std::vector<int>> groups;
    for (int i = 1; i <= faces.Extent(); ++i)
        groups[root(i)].push_back(i);
    Handle(ShapeBuild_ReShape) reshape = new ShapeBuild_ReShape();
    int moved = 0;
    for (const auto& [r, members] : groups) {
        if (members.size() < 2 || cyl[size_t(r)].IsNull())
            continue;
        const Handle(Geom_CylindricalSurface) target = Handle(Geom_CylindricalSurface)::DownCast(cyl[size_t(r)]->Copy());
        for (int k : members) {
            const TopoDS_Face f = TopoDS::Face(faces(k));
            const TopoDS_Face g = rehosted(f, target);
            if (g.IsNull())
                return {};
            reshape->Replace(f, g);
            ++moved;
        }
    }
    if (!moved)
        return {};
    const TopoDS_Shape out = reshape->Apply(s);
    if (history)
        history->Merge(reshape->History());
    return out;
}

OpResult boolean(const OpRequest& req)
{
    if (req.shapes.size() < 2)
        throw KernelError("a boolean needs an object and tools");
    const std::string kind = req.params.value("kind", "fuse");
    std::unique_ptr<BRepAlgoAPI_BooleanOperation> alg;
    if (kind == "fuse")
        alg = std::make_unique<BRepAlgoAPI_Fuse>();
    else if (kind == "cut")
        alg = std::make_unique<BRepAlgoAPI_Cut>();
    else if (kind == "common")
        alg = std::make_unique<BRepAlgoAPI_Common>();
    else
        throw KernelError("boolean kind must be fuse, cut or common");
    alg->SetArguments(listOf(req.shapes, 0, 1));
    alg->SetTools(listOf(req.shapes, 1));
    alg->SetRunParallel(true);
    alg->SetNonDestructive(true);   // (its inputs are earlier states' bodies)
    if (req.params.value("glue", false))
        alg->SetGlue(BOPAlgo_GlueShift);   // (touching only, faces partly coinciding: a slab laid on a face)
    if (req.params.contains("fuzzy"))
        alg->SetFuzzyValue(req.params["fuzzy"].get<double>());   // (faces that coincide only to a tolerance: B-spline walls)
    static const bool timing = std::getenv("CLEANCAD_TIMING") != nullptr;
    const auto t0 = std::chrono::steady_clock::now();
    CancelProgress progress;
    alg->Build(progress.range());
    if (cancelRequested())
        throw Cancelled();
    if (!alg->IsDone() || alg->HasErrors())
        throw KernelError("the " + std::string(kind == "fuse" ? "join" : kind == "cut" ? "cut" : "intersect") +
                          " failed in the kernel");
    const auto t1 = std::chrono::steady_clock::now();
    OpResult r;
    r.shape = alg->Shape();
    r.history = new BRepTools_History();
    r.history->Merge(alg->History());
    const auto t2 = std::chrono::steady_clock::now();
    if (req.params.value("unify", true))
        r.shape = unifyFaces(r.shape, r.history);
    if (timing) {
        const auto ms = [](auto a, auto b) { return std::chrono::duration<double, std::milli>(b - a).count(); };
        spdlog::info("TIMING boolean {}: build {:.0f} ms, history {:.0f} ms, unify {:.0f} ms ({} shapes)", kind, ms(t0, t1),
                     ms(t1, t2), ms(t2, std::chrono::steady_clock::now()), req.shapes.size());
    }
    return r;
}

} // namespace

TopoDS_Shape unifyFaces(const TopoDS_Shape& shape, const Handle(BRepTools_History)& history)
{
    auto passes = [](TopoDS_Shape s, const Handle(BRepTools_History)& h) {
        for (int pass = 0; pass < 4; ++pass) {
            const int before = faceCount(s);
            ShapeUpgrade_UnifySameDomain u(s, true, true, false);
            // Faces and edges a solver's or a mirror's last digits apart (a revolve's axis 2e-12 off
            // vertical) are one: OCCT's default angle, 1e-12, kept them apart, and a cylinder whose
            // seam stayed in two pieces then wouldn't fillet ("the fillet gave an invalid solid").
            u.SetAngularTolerance(1e-9);
            u.Build();
            TopoDS_Shape r = u.Shape();
            Handle(BRepTools_History) uh = u.History();
            // Two faces of one cylinder whose seams stand at different angles (a hole's bore and an extrude's wall going on
            // below it, a quarter turn apart) merge into one wider than a turn, its outline a staircase across the seam:
            // BRepCheck passes it, but a boolean with a face lying on it (a revolve cut opening the bore's end) came out
            // empty. Again then, the edges between the faces that made it kept: those stay apart, the rest merge.
            if (wideFaces(r) > wideFaces(s)) {
                TopTools_MapOfShape sources;
                for (TopExp_Explorer ex(s, TopAbs_FACE); ex.More(); ex.Next()) {
                    const TopTools_ListOfShape& m = uh->Modified(ex.Current());
                    for (const TopoDS_Shape& img : m)
                        if (img.ShapeType() == TopAbs_FACE && isWideFace(TopoDS::Face(img)))
                            sources.Add(ex.Current());
                }
                TopTools_IndexedDataMapOfShapeListOfShape ef;
                TopExp::MapShapesAndUniqueAncestors(s, TopAbs_EDGE, TopAbs_FACE, ef);
                ShapeUpgrade_UnifySameDomain again(s, true, true, false);
                again.SetAngularTolerance(1e-9);
                for (int i = 1; i <= ef.Extent(); ++i) {
                    const TopTools_ListOfShape& fs = ef(i);
                    if (fs.Size() != 2 || fs.First().IsSame(fs.Last()))
                        continue;
                    if (sources.Contains(fs.First()) && sources.Contains(fs.Last()))
                        again.KeepShape(ef.FindKey(i));
                }
                again.Build();
                if (wideFaces(again.Shape()) > wideFaces(s))
                    break;   // (not even so: as it was)
                r = again.Shape();
                uh = again.History();
            }
            s = r;
            if (h)
                h->Merge(uh);
            if (faceCount(s) >= before)
                break;
        }
        return s;
    };
    TopoDS_Shape s = passes(shape, history);
    // What it left apart on one cylinder: on one surface, and merged after all. Checked, else as it was.
    try {
        Handle(BRepTools_History) h = new BRepTools_History();
        const TopoDS_Shape moved = onSharedSurfaces(s, h);
        if (moved.IsNull())
            return s;
        const TopoDS_Shape merged = passes(moved, h);
        const double v0 = volumeOf(s), v1 = volumeOf(merged);
        if (faceCount(merged) >= faceCount(s) || !BRepCheck_Analyzer(merged).IsValid() || std::abs(v1 - v0) > 1e-7 * std::max(1.0, std::abs(v0)))
            return s;
        // Two faces whose seams stand at different angles (a hole's bore and an extrude's going on below it, a quarter turn
        // apart) merge into one wider than a turn, its outline a staircase across the seam: BRepCheck passes it, but a
        // boolean with a face lying on it (a revolve cut opening the bore's end) came out empty. Kept apart then.
        if (wideFaces(merged) > wideFaces(s))
            return s;
        if (history)
            history->Merge(h);
        return merged;
    } catch (const Standard_Failure&) {
        return s;
    }
}

// Set by guardMain: only the guard may run "crash".
static bool g_inGuard = false;
void markGuardProcess() { g_inGuard = true; }

OpResult runOp(const OpRequest& req)
{
    try {
        if (req.shapes.empty() || req.shapes[0].IsNull())
            throw KernelError(req.op + ": no shape");
        if (req.op == "fillet")
            return fillet(req);
        if (req.op == "chamfer")
            return chamfer(req);
        if (req.op == "offset_faces")
            return offsetFaces(req);
        if (req.op == "shell")
            return shell(req);
        if (req.op == "boolean")
            return boolean(req);
        if (req.op == "crash") {
            if (!g_inGuard)
                throw KernelError("crash: only in the guard process");
            volatile int* p = nullptr;
            *p = 1;   // a real access violation, like an OCCT crash
        }
        throw KernelError("unknown kernel op '" + req.op + "'");
    } catch (const Standard_Failure& e) {
        const std::string what = *e.what() ? e.what() : e.ExceptionType();
        // OCCT's words for edges that are smooth joins (a face picked whose edges all meet
        // their neighbours tangentially: a rounded rim): said as what it means.
        if (what.find("no suitable edges") != std::string::npos)
            throw KernelError(std::string("nothing to ") + (req.op == "chamfer" ? "chamfer" : "round") +
                              ": the edges picked join their faces smoothly (tangent), so there's no corner there. "
                              "Pick sharp edges");
        throw KernelError(req.op + ": kernel: " + what);
    } catch (const json::exception& e) {
        throw KernelError(req.op + ": bad parameters: " + e.what());
    }
}

// ---- Serialization ---------------------------------------------------------------------

namespace {

void putU64(std::string& out, uint64_t v)
{
    char b[8];
    std::memcpy(b, &v, 8);
    out.append(b, 8);
}

uint64_t getU64(const std::string& in, size_t& at)
{
    if (at + 8 > in.size())
        throw KernelError("guard: truncated message");
    uint64_t v;
    std::memcpy(&v, in.data() + at, 8);
    at += 8;
    return v;
}

void putBlob(std::string& out, const std::string& blob)
{
    putU64(out, blob.size());
    out += blob;
}

std::string getBlob(const std::string& in, size_t& at)
{
    const uint64_t n = getU64(in, at);
    if (at + n > in.size())
        throw KernelError("guard: truncated message");
    std::string s = in.substr(at, n);
    at += n;
    return s;
}

std::string shapeBytes(const TopoDS_Shape& s)
{
    std::ostringstream os(std::ios::binary);
    BinTools::Write(s, os, false, false, BinTools_FormatVersion_CURRENT);
    return os.str();
}

TopoDS_Shape shapeFrom(const std::string& bytes)
{
    std::istringstream is(bytes, std::ios::binary);
    TopoDS_Shape s;
    BinTools::Read(s, is);
    return s;
}

constexpr TopAbs_ShapeEnum kKinds[3] = {TopAbs_VERTEX, TopAbs_EDGE, TopAbs_FACE};

int kindIndex(TopAbs_ShapeEnum t)
{
    for (int k = 0; k < 3; ++k)
        if (kKinds[k] == t)
            return k;
    return -1;
}

} // namespace

std::string encodeRequest(const OpRequest& req)
{
    std::string out;
    putBlob(out, json{{"op", req.op}, {"params", req.params}}.dump());
    putU64(out, req.shapes.size());
    for (const auto& s : req.shapes)
        putBlob(out, shapeBytes(s));
    return out;
}

OpRequest decodeRequest(const std::string& bytes)
{
    size_t at = 0;
    const json head = json::parse(getBlob(bytes, at));
    OpRequest req;
    req.op = head.at("op").get<std::string>();
    req.params = head.value("params", json::object());
    const uint64_t n = getU64(bytes, at);
    for (uint64_t i = 0; i < n; ++i)
        req.shapes.push_back(shapeFrom(getBlob(bytes, at)));
    return req;
}

std::string encodeResult(const OpRequest& req, const OpResult& res, const std::string& error)
{
    json head{{"ok", error.empty()}, {"error", error}, {"warnings", res.warnings}};
    json hist = json::array();
    if (error.empty() && !res.history.IsNull()) {
        TopTools_IndexedMapOfShape out[3];
        for (int k = 0; k < 3; ++k)
            TopExp::MapShapes(res.shape, kKinds[k], out[k]);
        for (size_t i = 0; i < req.shapes.size(); ++i)
            for (int k = 0; k < 3; ++k) {
                TopTools_IndexedMapOfShape in;
                TopExp::MapShapes(req.shapes[i], kKinds[k], in);
                for (int j = 1; j <= in.Extent(); ++j) {
                    const TopoDS_Shape& s = in(j);
                    if (res.history->IsRemoved(s))
                        hist.push_back({"r", i, k, j - 1});
                    else if (res.history->Modified(s).IsEmpty())
                        if (const int same = out[k].FindIndex(s); same > 0)   // unchanged: a copy on the other side
                            hist.push_back({"s", i, k, j - 1, k, same - 1});
                    for (int rel = 0; rel < 2; ++rel) {
                        const TopTools_ListOfShape& l = rel == 0 ? res.history->Modified(s) : res.history->Generated(s);
                        for (const TopoDS_Shape& m : l) {
                            const int mk = kindIndex(m.ShapeType());
                            const int mi = mk < 0 ? 0 : out[mk].FindIndex(m);
                            if (mi > 0)
                                hist.push_back({rel == 0 ? "m" : "g", i, k, j - 1, mk, mi - 1});
                        }
                    }
                }
            }
    }
    head["history"] = std::move(hist);
    std::string out;
    putBlob(out, head.dump());
    putBlob(out, error.empty() ? shapeBytes(res.shape) : std::string());
    return out;
}

OpResult decodeResult(const OpRequest& req, const std::string& bytes)
{
    size_t at = 0;
    const json head = json::parse(getBlob(bytes, at));
    if (!head.value("ok", false))
        throw KernelError(head.value("error", std::string("the guard failed")));
    OpResult r;
    r.shape = shapeFrom(getBlob(bytes, at));
    r.warnings = head.value("warnings", std::vector<std::string>());
    r.history = new BRepTools_History();
    TopTools_IndexedMapOfShape out[3];
    for (int k = 0; k < 3; ++k)
        TopExp::MapShapes(r.shape, kKinds[k], out[k]);
    std::vector<std::array<TopTools_IndexedMapOfShape, 3>> in(req.shapes.size());
    for (size_t i = 0; i < req.shapes.size(); ++i)
        for (int k = 0; k < 3; ++k)
            TopExp::MapShapes(req.shapes[i], kKinds[k], in[i][size_t(k)]);
    for (const json& e : head.at("history")) {
        const std::string rel = e.at(0).get<std::string>();
        const size_t i = e.at(1).get<size_t>();
        const int k = e.at(2).get<int>(), j = e.at(3).get<int>();
        if (i >= in.size() || k < 0 || k > 2 || j < 0 || j >= in[i][size_t(k)].Extent())
            continue;
        const TopoDS_Shape& s = in[i][size_t(k)](j + 1);
        if (rel == "r") {
            r.history->Remove(s);
            continue;
        }
        const int mk = e.at(4).get<int>(), mi = e.at(5).get<int>();
        if (mk < 0 || mk > 2 || mi < 0 || mi >= out[mk].Extent())
            continue;
        if (rel == "m" || rel == "s")
            r.history->AddModified(s, out[mk](mi + 1));
        else
            r.history->AddGenerated(s, out[mk](mi + 1));
    }
    return r;
}

} // namespace cc::kernel
