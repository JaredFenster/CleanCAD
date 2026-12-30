#include "Common.h"

#include "cc/kernel/Mesh.h"
#include "cc/doc/Definition.h"

#include <BRepAlgoAPI_Common.hxx>
#include <BRep_Builder.hxx>
#include <TopoDS_Compound.hxx>
#include <BRepClass_FaceClassifier.hxx>
#include <ElSLib.hxx>
#include <BRepAdaptor_Curve.hxx>
#include <BRepBuilderAPI_MakeEdge.hxx>
#include <BRepBuilderAPI_MakeWire.hxx>
#include <BRep_Tool.hxx>
#include <BSplCLib.hxx>
#include <Geom_BSplineCurve.hxx>
#include <TColStd_Array1OfInteger.hxx>
#include <TColStd_Array1OfReal.hxx>
#include <TColgp_Array1OfPnt.hxx>
#include <math_Gauss.hxx>
#include <math_Matrix.hxx>
#include <math_Vector.hxx>
#include <BRepAdaptor_Surface.hxx>
#include <gp_Pln.hxx>
#include <BRepAlgoAPI_Cut.hxx>
#include <BRepAlgoAPI_Fuse.hxx>
#include <BRepBndLib.hxx>
#include <BRepGProp.hxx>
#include <Bnd_Box.hxx>
#include <BRepPrimAPI_MakeBox.hxx>
#include <GProp_GProps.hxx>
#include <ShapeUpgrade_UnifySameDomain.hxx>
#include <BRepTools_History.hxx>
#include <Standard_Failure.hxx>
#include <TopExp.hxx>
#include <TopExp_Explorer.hxx>
#include <TopTools_IndexedMapOfShape.hxx>
#include <TopTools_ListOfShape.hxx>
#include <BRepTools_WireExplorer.hxx>
#include <TopTools_DataMapOfShapeShape.hxx>
#include <memory>
#include <TopoDS.hxx>

#include <algorithm>
#include <cmath>
#include <chrono>
#include <cstdlib>
#include <spdlog/spdlog.h>

namespace cc::doc::features {

double volumeOf(const TopoDS_Shape& s)
{
    GProp_GProps p;
    BRepGProp::VolumeProperties(s, p);
    return p.Mass();
}

std::vector<TopoDS_Solid> solidsOf(const TopoDS_Shape& s)
{
    std::vector<std::pair<double, TopoDS_Solid>> v;
    for (TopExp_Explorer ex(s, TopAbs_SOLID); ex.More(); ex.Next()) {
        const TopoDS_Solid solid = TopoDS::Solid(ex.Current());
        const double vol = std::abs(volumeOf(solid));
        if (vol > 1e-9)
            v.emplace_back(vol, solid);
    }
    std::stable_sort(v.begin(), v.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    std::vector<TopoDS_Solid> out;
    for (auto& [vol, solid] : v)
        out.push_back(solid);
    return out;
}

TopoDS_Shape unify(const TopoDS_Shape& s)
{
    return cc::kernel::unifyFaces(s);   // (until nothing more merges, cylinders OCCT leaves apart included)
}

bool boxesTouch(const TopoDS_Shape& a, const TopoDS_Shape& b, double gap)
{
    Bnd_Box ba, bb;
    BRepBndLib::Add(a, ba);
    BRepBndLib::Add(b, bb);
    ba.Enlarge(gap);
    return !ba.IsOut(bb);
}

double boxDiagonal(const std::vector<TopoDS_Shape>& shapes)
{
    Bnd_Box box;
    for (const auto& s : shapes)
        BRepBndLib::Add(s, box);
    if (box.IsVoid())
        return 0;
    return std::sqrt(box.SquareExtent());
}

TopoDS_Shape boolean(BoolOp op, const TopoDS_Shape& a, const TopoDS_Shape& b)
{
    TopoDS_Shape out;
    auto finish = [&](BRepAlgoAPI_BooleanOperation& alg, const char* name) {
        alg.SetRunParallel(true);
        alg.SetNonDestructive(true);   // (the inputs are earlier states' bodies and the feature's tool)
        alg.Build();
        if (!alg.IsDone() || alg.HasErrors())
            throw FeatureError(std::string(name) + " failed in the kernel");
        out = alg.Shape();
    };
    switch (op) {
    case BoolOp::Fuse: { BRepAlgoAPI_Fuse alg; TopTools_ListOfShape x, y; x.Append(a); y.Append(b); alg.SetArguments(x); alg.SetTools(y); finish(alg, "join"); break; }
    case BoolOp::Cut: { BRepAlgoAPI_Cut alg; TopTools_ListOfShape x, y; x.Append(a); y.Append(b); alg.SetArguments(x); alg.SetTools(y); finish(alg, "cut"); break; }
    case BoolOp::Common: { BRepAlgoAPI_Common alg; TopTools_ListOfShape x, y; x.Append(a); y.Append(b); alg.SetArguments(x); alg.SetTools(y); finish(alg, "intersect"); break; }
    }
    return unify(out);
}

TopoDS_Shape fuseAll(const std::vector<TopoDS_Shape>& shapes)
{
    if (shapes.empty())
        return {};
    if (shapes.size() == 1)
        return shapes[0];
    BRepAlgoAPI_Fuse alg;
    TopTools_ListOfShape args, tools;
    args.Append(shapes[0]);
    for (size_t i = 1; i < shapes.size(); ++i)
        tools.Append(shapes[i]);
    alg.SetArguments(args);
    alg.SetTools(tools);
    alg.SetRunParallel(true);
    alg.SetNonDestructive(true);
    alg.Build();
    if (!alg.IsDone() || alg.HasErrors())
        throw FeatureError("combining profiles failed in the kernel");
    return unify(alg.Shape());
}

bool guardBooleans()
{
    static const bool on = [] {
        const char* v = std::getenv("CLEANCAD_GUARD_BOOLEANS");
        return v && std::string(v) == "1";
    }();
    return on;
}

NamedShape kernelOp(const cc::kernel::OpRequest& req, const std::vector<NamedShape>& inputs,
                    const std::string& fid, const std::string& tag, bool guarded)
{
    cc::kernel::OpResult r;
    try {
        r = guarded ? cc::kernel::runGuarded(req) : cc::kernel::runOp(req);
    } catch (const cc::kernel::KernelError& e) {
        throw FeatureError(e.what());
    }
    static const bool timing = std::getenv("CLEANCAD_TIMING") != nullptr;
    const auto t0 = std::chrono::steady_clock::now();
    NamedShape out{r.shape, propagateNames(r.shape, inputs, r.history, fid, tag)};
    if (timing)
        spdlog::info("TIMING {} {} names: {:.0f} ms", fid, tag,
                     std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
    return out;
}

namespace {

double boxVolume(const TopoDS_Shape& s, Bnd_Box* out = nullptr)
{
    Bnd_Box b;
    BRepBndLib::Add(s, b);
    if (out)
        *out = b;
    if (b.IsVoid())
        return 0;
    double x0, y0, z0, x1, y1, z1;
    b.Get(x0, y0, z0, x1, y1, z1);
    return (x1 - x0) * (y1 - y0) * (z1 - z0);
}

NamedShape plainBoolean(BoolOp op, const NamedShape& object, const std::vector<NamedShape>& tools, const std::string& fid)
{
    cc::kernel::OpRequest req;
    req.op = "boolean";
    req.params = {{"kind", op == BoolOp::Fuse ? "fuse" : op == BoolOp::Cut ? "cut" : "common"}, {"unify", true}};
    req.shapes.push_back(object.shape);
    std::vector<NamedShape> inputs{object};
    for (const auto& t : tools) {
        req.shapes.push_back(t.shape);
        inputs.push_back(t);
    }
    return kernelOp(req, inputs, fid, "bool", guardBooleans());
}

} // namespace

NamedShape booleanNamed(BoolOp op, const NamedShape& object, const std::vector<NamedShape>& tools,
                        const std::string& fid)
{
    static const bool local = !std::getenv("CLEANCAD_LOCAL_INTERSECT") || std::string(std::getenv("CLEANCAD_LOCAL_INTERSECT")) != "0";
    if (local && op == BoolOp::Common && tools.size() == 1) {
        Bnd_Box small;
        const double vs = boxVolume(object.shape, &small), vb = boxVolume(tools[0].shape);
        if (vs > 0 && vb > 20 * vs) {
            small.Enlarge(std::max(0.5, 0.02 * std::sqrt(small.SquareExtent())));
            double x0, y0, z0, x1, y1, z1;
            small.Get(x0, y0, z0, x1, y1, z1);
            const TopoDS_Shape box = BRepPrimAPI_MakeBox(gp_Pnt(x0, y0, z0), gp_Pnt(x1, y1, z1)).Shape();
            try {
                const NamedShape piece = plainBoolean(BoolOp::Common, tools[0], {{box, std::make_shared<FaceNames>()}}, fid);
                if (!piece.shape.IsNull() && !solidsOf(piece.shape).empty())
                    return plainBoolean(BoolOp::Common, object, {piece}, fid);
            } catch (const FeatureError&) {
                // (as it was, below)
            }
        }
    }
    return plainBoolean(op, object, tools, fid);
}

bool commonKnotSections(std::vector<TopoDS_Wire>& wires, double tol, Json* details, TopTools_DataMapOfShapeShape* origins)
{
    // The pieces refitted: each one edge, run the way its wire goes.
    struct Piece {
        BRepAdaptor_Curve c;
        double f, l;
        bool reversed;
        gp_Pnt p0, p1;   // where its ends are held
        gp_Vec t0, t1;   // its end tangents (d/ds), held too unless `plain`
        double param(double s) const { return reversed ? l - s * (l - f) : f + s * (l - f); }
        gp_Pnt at(double s) const { return c.Value(param(s)); }
        gp_Vec d(double s) const
        {
            gp_Pnt p;
            gp_Vec v;
            c.D1(param(s), p, v);
            return v * ((reversed ? -1.0 : 1.0) * (l - f));
        }
    };
    struct Slot {
        TopoDS_Edge edge;   // as it is in the wire (its orientation)
        int piece = -1;     // refitted: its piece
    };
    // `plain`: every section one open edge (a surface loft through curves): all of them refitted, ends held where the curves
    // end. Else (closed sections, several edges: a solid loft's profiles) only the free-form edges, lines and arcs kept
    // exact; ends held on the edges' vertices and their end tangents held, so a closed one's seam and the joins with the
    // edges beside it stay as smooth as they were.
    bool plain = true;
    for (const TopoDS_Wire& w : wires) {
        int n = 0;
        for (TopExp_Explorer ex(w, TopAbs_EDGE); ex.More(); ex.Next())
            if (!BRep_Tool::Degenerated(TopoDS::Edge(ex.Current())))
                ++n;
        if (n != 1)
            plain = false;
        else
            for (TopExp_Explorer ex(w, TopAbs_EDGE); ex.More(); ex.Next())
                if (!BRep_Tool::Degenerated(TopoDS::Edge(ex.Current())) &&
                    (BRep_Tool::IsClosed(TopoDS::Edge(ex.Current())) ||
                     BRepAdaptor_Curve(TopoDS::Edge(ex.Current())).IsClosed()))
                    plain = false;
    }
    std::vector<std::vector<Slot>> sections;
    std::vector<Piece> pieces;
    int most = 4;
    for (const TopoDS_Wire& w : wires) {
        std::vector<Slot> slots;
        for (BRepTools_WireExplorer ex(w); ex.More(); ex.Next()) {
            const TopoDS_Edge& e = ex.Current();
            if (BRep_Tool::Degenerated(e))
                continue;
            Slot slot{e, -1};
            BRepAdaptor_Curve c(e);
            const GeomAbs_CurveType type = c.GetType();
            const bool freeForm = type == GeomAbs_BSplineCurve || type == GeomAbs_BezierCurve ||
                                  type == GeomAbs_OffsetCurve || type == GeomAbs_OtherCurve;
            if (plain || freeForm) {
                if (type == GeomAbs_BSplineCurve)
                    most = std::max(most, c.NbPoles());
                Piece p{c, c.FirstParameter(), c.LastParameter(), e.Orientation() == TopAbs_REVERSED, {}, {}, {}, {}};
                if (plain) {
                    p.p0 = p.at(0);
                    p.p1 = p.at(1);
                } else {
                    TopoDS_Vertex v0, v1;
                    TopExp::Vertices(e, v0, v1, true);   // in the wire's direction
                    if (v0.IsNull() || v1.IsNull())
                        return false;
                    p.p0 = BRep_Tool::Pnt(v0);
                    p.p1 = BRep_Tool::Pnt(v1);
                    p.t0 = p.d(0);
                    p.t1 = p.d(1);
                }
                slot.piece = int(pieces.size());
                pieces.push_back(p);
            }
            slots.push_back(slot);
        }
        if (slots.empty())
            return false;
        sections.push_back(std::move(slots));
    }
    if (sections.size() < 2 || pieces.size() < 2) {
        spdlog::info("loft sections on one knot vector: nothing to do ({} free-form edges)", pieces.size());
        return false;
    }
    constexpr int degree = 3;
    // Every piece fitted on these knots (flat: n + degree + 1 of them on 0..1): least squares through samples along each
    // one's own parameter, its ends (and, not plain, the poles next to them, from the end tangents) held; done if none
    // strays more than tol. `worst`: how far the furthest did.
    double worst = 0;
    std::vector<Handle(Geom_BSplineCurve)> fitted;
    const auto attempt = [&](const TColStd_Array1OfReal& flat, int n) {
        worst = 0;
        fitted.clear();
        const int held = plain ? 1 : 2;   // poles held at each end
        if (n < 2 * held)
            return false;
        const int m = 4 * n + 12;   // samples a piece
        // The basis at each sample, once (the same parameters for every piece).
        math_Matrix A(1, m, 1, n, 0.0);
        for (int j = 1; j <= m; ++j) {
            const double u = double(j - 1) / double(m - 1);
            math_Matrix basis(1, 1, 1, degree + 1);
            int first = 0;
            BSplCLib::EvalBsplineBasis(0, degree + 1, flat, u, first, basis);
            for (int k = 1; k <= degree + 1; ++k)
                if (first + k - 1 >= 1 && first + k - 1 <= n)
                    A(j, first + k - 1) = basis(1, k);
        }
        const int inner = n - 2 * held;
        std::unique_ptr<math_Gauss> solver;
        if (inner > 0) {
            math_Matrix N(1, inner, 1, inner, 0.0);
            for (int r = 1; r <= inner; ++r)
                for (int c = 1; c <= inner; ++c) {
                    double sum = 0;
                    for (int j = 1; j <= m; ++j)
                        sum += A(j, r + held) * A(j, c + held);
                    N(r, c) = sum;
                }
            solver = std::make_unique<math_Gauss>(N);
            if (!solver->IsDone())
                return false;
        }
        TColStd_Array1OfReal knots(1, flat.Length());
        TColStd_Array1OfInteger mults(1, flat.Length());
        const int distinct = BSplCLib::KnotsLength(flat);
        knots.Resize(1, distinct, false);
        mults.Resize(1, distinct, false);
        BSplCLib::Knots(flat, knots, mults);
        for (const Piece& s : pieces) {
            TColgp_Array1OfPnt poles(1, n);
            poles(1) = s.p0;
            poles(n) = s.p1;
            if (held == 2) {
                // A clamped cubic's end tangent is degree / (knot span) times its first leg.
                poles(2) = s.p0.Translated(s.t0 * (flat(degree + 2) / degree));
                poles(n - 1) = s.p1.Translated(s.t1 * (-(1.0 - flat(n)) / degree));
            }
            for (int axis = 0; axis < 3 && inner > 0; ++axis) {
                math_Vector rhs(1, inner, 0.0);
                for (int j = 1; j <= m; ++j) {
                    double v = s.at(double(j - 1) / double(m - 1)).Coord(axis + 1);
                    for (int h = 1; h <= held; ++h)
                        v -= A(j, h) * poles(h).Coord(axis + 1) + A(j, n + 1 - h) * poles(n + 1 - h).Coord(axis + 1);
                    for (int r = 1; r <= inner; ++r)
                        rhs(r) += A(j, r + held) * v;
                }
                math_Vector x(1, inner);
                solver->Solve(rhs, x);
                for (int r = 1; r <= inner; ++r) {
                    gp_Pnt q = poles(r + held);
                    q.SetCoord(axis + 1, x(r));
                    poles(r + held) = q;
                }
            }
            Handle(Geom_BSplineCurve) b = new Geom_BSplineCurve(poles, knots, mults, degree);
            // How far it strays, between the samples too.
            for (int j = 0; j <= 8 * n; ++j) {
                const double u = double(j) / double(8 * n);
                worst = std::max(worst, b->Value(u).Distance(s.at(u)));
            }
            if (worst > tol)
                return false;
            fitted.push_back(b);
        }
        return true;
    };
    const auto done = [&](int n) {
        std::vector<TopoDS_Wire> out;
        TopTools_DataMapOfShapeShape made;
        for (const auto& slots : sections) {
            if (plain) {
                const TopoDS_Edge e = BRepBuilderAPI_MakeEdge(fitted[size_t(slots[0].piece)]).Edge();
                made.Bind(e, slots[0].edge);
                out.push_back(BRepBuilderAPI_MakeWire(e).Wire());
                continue;
            }
            BRepBuilderAPI_MakeWire mk;
            for (const Slot& slot : slots) {
                if (slot.piece < 0) {
                    mk.Add(slot.edge);
                } else {
                    TopoDS_Vertex v0, v1;
                    TopExp::Vertices(slot.edge, v0, v1, true);
                    // The vertices taken forward (the new curve runs the way the wire does).
                    BRepBuilderAPI_MakeEdge me(fitted[size_t(slot.piece)], TopoDS::Vertex(v0.Oriented(TopAbs_FORWARD)),
                                               TopoDS::Vertex(v1.Oriented(TopAbs_REVERSED)));
                    if (!me.IsDone()) {
                        spdlog::info("loft sections on one knot vector: no (an edge couldn't be made on its vertices)");
                        return false;
                    }
                    made.Bind(me.Edge(), slot.edge);
                    mk.Add(me.Edge());
                }
                if (!mk.IsDone()) {
                    spdlog::info("loft sections on one knot vector: no (a section's edges didn't join again)");
                    return false;
                }
            }
            out.push_back(mk.Wire());
        }
        wires = std::move(out);
        if (origins)
            for (TopTools_DataMapIteratorOfDataMapOfShapeShape it(made); it.More(); it.Next())
                origins->Bind(it.Key(), it.Value());
        if (details)
            *details = {{"control_points", n}, {"worst", worst}, {"edges", int(pieces.size())}};
        return true;
    };
    // First the pieces' own knots averaged, when they're alike (cubics of one count: scan sections of one number of
    // points, spaced alike): as many control points as each has, within a hair of where it was.
    {
        bool alike = true;
        int count = 0;
        std::vector<double> sum;
        for (const Piece& s : pieces) {
            if (s.c.GetType() != GeomAbs_BSplineCurve || s.c.Degree() != degree || s.c.IsRational() || s.c.IsPeriodic()) {
                alike = false;
                break;
            }
            const Handle(Geom_BSplineCurve) b = s.c.BSpline();
            if (count && b->NbPoles() != count) {
                alike = false;
                break;
            }
            count = b->NbPoles();
            const TColStd_Array1OfReal& k = b->KnotSequence();
            const double k0 = k(k.Lower()), k1 = k(k.Upper());
            if (sum.empty())
                sum.assign(size_t(k.Length()), 0.0);
            for (int i = k.Lower(); i <= k.Upper(); ++i) {
                double u = (k(i) - k0) / (k1 - k0);
                if (s.reversed)
                    u = 1 - (k(k.Upper() - (i - k.Lower())) - k0) / (k1 - k0);
                sum[size_t(i - k.Lower())] += u;
            }
        }
        if (alike && count >= degree + 1 && int(sum.size()) == count + degree + 1) {
            TColStd_Array1OfReal flat(1, count + degree + 1);
            for (int i = 1; i <= count + degree + 1; ++i)
                flat(i) = sum[size_t(i - 1)] / double(pieces.size());
            for (int i = 1; i <= degree + 1; ++i) {
                flat(i) = 0;
                flat(count + i) = 1;
            }
            if (attempt(flat, count))
                return done(count);
        }
    }
    // Else uniform knots, from a few control points up: they need more than a section's own where its points are spaced
    // unevenly, so up to four times the most any section has (merged, they'd be the sum), 256 at most.
    const int cap = std::min(256, std::max(4 * most, 32));
    for (int n = std::max(degree + 1, std::min(8, most)); n <= cap; n = std::max(n + 1, int(n * 1.3))) {
        TColStd_Array1OfReal flat(1, n + degree + 1);
        for (int i = 1; i <= n + degree + 1; ++i)
            flat(i) = std::clamp(double(i - degree - 1) / double(n - degree), 0.0, 1.0);
        if (attempt(flat, n))
            return done(n);
        if (n * 13 / 10 > cap)
            spdlog::info("loft sections on one knot vector: no ({} control points leave them {:.4f} mm off)", n, worst);
    }
    return false;
}

NamedShape fuseAllNamed(const std::vector<NamedShape>& shapes, const std::string& fid)
{
    if (shapes.empty())
        return {};
    if (shapes.size() == 1)
        return shapes[0];
    return booleanNamed(BoolOp::Fuse, shapes[0], std::vector<NamedShape>(shapes.begin() + 1, shapes.end()), fid);
}

std::vector<const Body*> participants(const BuildContext& ctx, const Json& d, const char* key)
{
    std::vector<const Body*> out;
    if (d.contains(key) && !d[key].is_null()) {
        for (const Json& ref : d[key]) {
            const Body* b = ref.is_string() ? resolveBody(ctx, ref.get<std::string>()) : nullptr;
            if (!b)
                throw FeatureError("'" + std::string(key) + "': no body " + ref.dump());
            if (!ctx.owns(*b))
                throw FeatureError("'" + std::string(key) + "': " + ref.dump() +
                                   " is in another component: activate that component to change it");
            ctx.refuseMesh(*b, key);
            ctx.refuseSurface(*b, key);
            out.push_back(b);
        }
        return out;
    }
    // (Unasked, a feature that needs a solid just goes round the meshes and surfaces.)
    for (const auto& b : ctx.state.bodies)
        if (ctx.owns(*b) && (ctx.meshWelcome() || !cc::kernel::isMeshShape(b->shape)) && (ctx.surfaceWelcome() || !b->isSurface()))
            out.push_back(b.get());
    return out;
}

void replaceWithSolids(BuildContext& ctx, const Body& b, const NamedShape& result, const char* what, bool mustRemain)
{
    const auto solids = solidsOf(result.shape);
    const std::string name = ctx.def.bodyNames.count(b.id) ? ctx.def.bodyNames.at(b.id) : b.name;
    if (solids.empty() && mustRemain)
        throw FeatureError(std::string("the ") + what + " can't be made on " + name +
                           ": the kernel's result has no solid left (the body is kept as it was)");
    if (solids.empty()) {
        ctx.warn(std::string(what) + " removed " + name + " entirely");
        ctx.state.replaceBody(b.id, nullptr);
        return;
    }
    const Body copy = b;
    ctx.setBody(copy, {solids[0], result.names});
    for (size_t i = 1; i < solids.size(); ++i)
        ctx.addBody(solids[i], result.names);
}

// A cut takes away at most its tool's volume: a result smaller than that (empty, or a broken solid of no volume) is the
// kernel failing, not the cut (several tools: their volumes together, overlapping or not). Then an error, the body kept as it was (the capstan's bore opened at its end by a 26 mm³
// ring came back empty from a face OCCT couldn't follow, and was "removed entirely").
static void checkCut(BuildContext& ctx, const Body& b, double vt, const TopoDS_Shape& result)
{
    const double vb = std::abs(volumeOf(b.shape));
    double vr = 0;
    for (const auto& s : solidsOf(result))
        vr += std::abs(volumeOf(s));
    // (2% of the body spare: the quick volume integration is off by percents on long twisted B-spline faces, a helical
    // groove's; what this catches is a result that's empty or nearly.)
    if (vr > vb + std::max(1e-6, 1e-5 * vb))
        throw FeatureError("The cut would add material. The original body was kept.");
    if (vr >= vb - vt - 0.02 * vb - 1e-6)
        return;
    const std::string name = ctx.def.bodyNames.count(b.id) ? ctx.def.bodyNames.at(b.id) : b.name;
    char nums[160];
    std::snprintf(nums, sizeof nums, "%.4g mm³ left of %.4g, where a tool of %.4g can take at most that much", vr, vb, vt);
    throw FeatureError("the cut can't be made on " + name + ": the kernel's result is wrong (" + nums +
                       "); the body is kept as it was");
}

static int faceCountOf(const TopoDS_Shape& s)
{
    TopTools_IndexedMapOfShape m;
    TopExp::MapShapes(s, TopAbs_FACE, m);
    return m.Extent();
}

void applyTool(BuildContext& ctx, const NamedShape& toolIn, const std::string& op, const Json& d)
{
    // An inside-out solid (a sweep can give one) is turned right side out.
    NamedShape tool = toolIn;
    if (volumeOf(tool.shape) < 0)
        tool.shape.Reverse();
    // A new body's coplanar faces made one (a profile with other profiles touching its edge: its side split where each
    // touched, lines across a flat face); each merged face keeps every name it had, for what refers to them. (A join's or
    // a cut's result is unified by its boolean.)
    // (Only when two of its flat faces lie in one plane: the merge is costly on curved bodies, a coil's helix, and there's
    // nothing for it to do there.)
    auto coplanarPair = [](const TopoDS_Shape& s) {
        std::vector<gp_Pln> planes;
        for (TopExp_Explorer ex(s, TopAbs_FACE); ex.More(); ex.Next()) {
            BRepAdaptor_Surface su(TopoDS::Face(ex.Current()), false);
            if (su.GetType() != GeomAbs_Plane)
                continue;
            const gp_Pln p = su.Plane();
            for (const gp_Pln& q : planes)
                if (p.Axis().Direction().IsParallel(q.Axis().Direction(), 1e-9) && q.Distance(p.Location()) < 1e-7)
                    return true;
            planes.push_back(p);
        }
        return false;
    };
    if ((op == "new" || op == "component") && coplanarPair(tool.shape)) {
        try {
            Handle(BRepTools_History) h = new BRepTools_History();
            const TopoDS_Shape merged = cc::kernel::unifyFaces(tool.shape, h);
            if (!merged.IsNull() && faceCountOf(merged) < faceCountOf(tool.shape))
                tool = {merged, propagateNames(merged, {tool}, h, ctx.feature.id, "unify")};
        } catch (const Standard_Failure&) {
        }
    }
    FeatureTool rec{tool, op, {}};
    if (op == "new" || op == "component") {
        for (const auto& s : solidsOf(tool.shape)) {
            const std::string id = ctx.addBody(s, tool.names);
            if (op == "component") {
                auto b = std::make_shared<Body>(*ctx.state.body(id));
                b->component = true;
                ctx.state.replaceBody(id, b);
            }
            rec.bodies.push_back(id);
        }
        ctx.state.tools[ctx.feature.id] = rec;
        return;
    }
    const auto targets = participants(ctx, d);
    std::vector<const Body*> touched;
    for (const Body* b : targets)
        if (boxesTouch(b->shape, tool.shape))
            touched.push_back(b);
    for (const Body* b : touched)
        rec.bodies.push_back(b->id);
    // A blind/through cut can cross several separated walls of a single
    // solid. Split its footprint at the material boundaries. Keep the full
    // tool for feature history and patterns, and never draw a bridge of
    // preview material across the air between spans.
    std::map<std::string, std::vector<NamedShape>> spans;
    auto mayCrossGap = [](const TopoDS_Shape& shape) {
        // A circular bore, for example, can split a cut even on a
        // four-face tube. Only skip the probe on a simple flat block.
        if (faceCountOf(shape) > 6)
            return true;
        for (TopExp_Explorer it(shape, TopAbs_FACE); it.More(); it.Next())
            if (BRepAdaptor_Surface(TopoDS::Face(it.Current()), false).GetType() != GeomAbs_Plane)
                return true;
        return false;
    };
    if (op == "cut" && ctx.feature.type == "extrude" &&
        (touched.size() > 1 || (!touched.empty() && mayCrossGap(touched.front()->shape)))) {
        size_t count = 0;
        try {
            for (const Body* b : touched) {
                const auto overlap = booleanNamed(BoolOp::Common, b->named(), {tool}, ctx.feature.id);
                for (const auto& solid : solidsOf(overlap.shape)) {
                    spans[b->id].push_back({solid, overlap.names});
                    ++count;
                }
            }
        } catch (const Standard_Failure&) {
            spans.clear();
            count = 0;
        } catch (const FeatureError&) {
            spans.clear();
            count = 0;
        }
        if (count > 1 && d.value("_preview_tool_only", false)) {
            BRep_Builder builder;
            TopoDS_Compound clipped;
            builder.MakeCompound(clipped);
            for (const auto& [id, pieces] : spans)
                for (const auto& piece : pieces)
                    builder.Add(clipped, piece.shape);
            rec.shape = {clipped, std::make_shared<FaceNames>()};
        }
    }
    ctx.state.tools[ctx.feature.id] = rec;
    // A dialog's live preview of a join / cut / intersect (data "_preview_tool_only", never committed): the tool alone, the
    // bodies as they are; the boolean runs once, when it's added (SolidCraft's). With nothing it touches, as it would be
    // added: a join's a new body (said: the dialogs turn their operation to New Body on it), a cut's nothing (said).
    if (d.value("_preview_tool_only", false) && (op == "join" || op == "cut" || op == "intersect") && !touched.empty())
        return;

    if (op == "join") {
        if (touched.empty()) {
            ctx.warn("nothing to join with: made a new body");
            for (const auto& s : solidsOf(tool.shape))
                ctx.addBody(s, tool.names);
            return;
        }
        std::vector<NamedShape> others;
        for (size_t i = 1; i < touched.size(); ++i)
            others.push_back(touched[i]->named());
        others.push_back(tool);
        const NamedShape acc = booleanNamed(BoolOp::Fuse, touched[0]->named(), others, ctx.feature.id);
        const Body first = *touched[0];
        for (size_t i = 1; i < touched.size(); ++i)
            ctx.state.replaceBody(touched[i]->id, nullptr);
        replaceWithSolids(ctx, first, acc, "join");
        return;
    }
    if (op != "cut" && op != "intersect")
        throw FeatureError("'op' must be new, join, cut or intersect");
    if (touched.empty()) {
        ctx.warn(op + " doesn't touch any body");
        return;
    }
    std::vector<Body> copies;
    for (const Body* b : touched)
        copies.push_back(*b);
    for (const Body& b : copies) {
        NamedShape r = booleanNamed(op == "cut" ? BoolOp::Cut : BoolOp::Common, b.named(), {tool}, ctx.feature.id);
        if (op == "cut") {
            if (auto it = spans.find(b.id); it != spans.end() && it->second.size() > 1) {
                double removed = 0;
                for (const auto& span : it->second)
                    removed += std::abs(volumeOf(span.shape));
                const double expected = std::abs(volumeOf(b.shape)) - removed;
                auto consistent = [&] {
                    double actual = 0;
                    for (const auto& solid : solidsOf(r.shape))
                        actual += std::abs(volumeOf(solid));
                    return std::abs(expected - actual) < std::max(1e-6, removed * 1e-4);
                };
                if (!consistent()) {
                    r = booleanNamed(BoolOp::Cut, b.named(), it->second, ctx.feature.id);
                    if (!consistent())
                        throw FeatureError("The cut failed across separate walls. The original body was kept.");
                }
            }
            checkCut(ctx, b, std::abs(volumeOf(tool.shape)), r.shape);
        }
        replaceWithSolids(ctx, b, r, op.c_str());
    }
}

void applyTools(BuildContext& ctx, const std::vector<NamedShape>& toolsIn, const std::string& op, const Json& d)
{
    if (toolsIn.size() < 2 || (op != "cut" && op != "join") || d.value("_preview_tool_only", false)) {
        for (const auto& t : toolsIn)
            applyTool(ctx, t, op, d);
        return;
    }
    std::vector<NamedShape> tools = toolsIn;
    for (auto& t : tools)
        if (volumeOf(t.shape) < 0)
            t.shape.Reverse();
    const auto targets = participants(ctx, d);
    // Each body with the tools that touch it; a join's tool that touches another tool reaching a body goes with it (one at
    // a time it would touch the grown body). Tools touching no body: one at a time, as before.
    std::vector<int> owner(tools.size(), -1);
    for (size_t i = 0; i < tools.size(); ++i)
        for (size_t b = 0; b < targets.size() && owner[i] < 0; ++b)
            if (boxesTouch(targets[b]->shape, tools[i].shape))
                owner[i] = int(b);
    if (op == "join")
        for (bool grew = true; grew;) {
            grew = false;
            for (size_t i = 0; i < tools.size(); ++i)
                if (owner[i] < 0)
                    for (size_t j = 0; j < tools.size(); ++j)
                        if (owner[j] >= 0 && boxesTouch(tools[j].shape, tools[i].shape)) {
                            owner[i] = owner[j];
                            grew = true;
                            break;
                        }
        }
    // A tool touching two bodies (a join would merge them; a cut through both): one at a time keeps that exact.
    std::vector<size_t> alone;
    for (size_t i = 0; i < tools.size(); ++i) {
        if (owner[i] < 0) {
            alone.push_back(i);
            continue;
        }
        int touching = 0;
        for (const Body* b : targets)
            touching += boxesTouch(b->shape, tools[i].shape);
        if (touching > 1) {
            alone.push_back(i);
            owner[i] = -1;
        }
    }
    std::vector<Body> bodies;
    for (const Body* b : targets)
        bodies.push_back(*b);
    FeatureTool rec{tools.back(), op, {}};
    for (size_t b = 0; b < bodies.size(); ++b) {
        std::vector<NamedShape> mine;
        for (size_t i = 0; i < tools.size(); ++i)
            if (owner[i] == int(b))
                mine.push_back(tools[i]);
        if (mine.empty())
            continue;
        rec.bodies.push_back(bodies[b].id);
        const NamedShape r = booleanNamed(op == "cut" ? BoolOp::Cut : BoolOp::Fuse, bodies[b].named(), mine, ctx.feature.id);
        if (op == "cut") {
            double vt = 0;
            for (const auto& t : mine)
                vt += std::abs(volumeOf(t.shape));
            checkCut(ctx, bodies[b], vt, r.shape);
        }
        replaceWithSolids(ctx, bodies[b], r, op.c_str());
    }
    ctx.state.tools[ctx.feature.id] = rec;
    for (size_t i : alone) {
        Json now = d;
        if (now.contains("bodies")) {   // the bodies as they are now (a cut may have split one or taken it away)
            now["bodies"] = Json::array();
            for (const auto& b : ctx.state.bodies)
                if (ctx.owns(*b))
                    now["bodies"].push_back(b->id);
        }
        applyTool(ctx, tools[i], op, now);
    }
}

namespace {

// The sketch curves a profile's edges come from.
std::set<std::string> profileCurves(const Profile& p)
{
    std::set<std::string> ids;
    for (TopExp_Explorer ex(p.face, TopAbs_EDGE); ex.More(); ex.Next())
        if (const auto* tag = p.edgeTags ? p.edgeTags->find(ex.Current()) : nullptr)
            if (!tag->empty())
                ids.insert(tag->front());
    return ids;
}

Json regionOf(const Profile& p, double u, double v)
{
    Json r = {{"at", Json::array({u, v})}};
    if (!p.text.empty()) {
        r["text"] = p.text;
    } else {
        Json curves = Json::array();
        for (const std::string& id : profileCurves(p))
            curves.push_back(id);
        r["curves"] = curves;
    }
    return r;
}

bool profileHolds(const Profile& p, const gp_Ax3& frame, double u, double v)
{
    const gp_Pnt q = ElSLib::Value(u, v, gp_Pln(frame));
    BRepClass_FaceClassifier cls(p.face, q, 1e-6);
    return cls.State() == TopAbs_IN;
}

// The profile holding a point: a text's letter first (letters lie over the regions of curves round them, which they
// don't split), else the region of curves.
const Profile* profileAt(const SketchGeometry& sk, double u, double v)
{
    for (const bool letters : {true, false})
        for (const Profile& pr : sk.profiles)
            if (pr.text.empty() != letters && profileHolds(pr, sk.frame, u, v))
                return &pr;
    return nullptr;
}

} // namespace

Json freezeProfiles(const Json& spec, const ModelState& state, const Definition& def)
{
    if (!spec.is_object() || !spec.contains("sketch") || !spec["sketch"].is_string() || spec.contains("regions"))
        return spec;
    auto it = state.sketches.find(resolveSketchId(def, spec["sketch"].get<std::string>()));
    if (it == state.sketches.end() || !it->second)
        return spec;
    const SketchGeometry& sk = *it->second;
    Json regions = Json::array();
    if (spec.contains("at")) {
        const Json& at = spec["at"];
        if (!at.is_array() || at.empty())
            return spec;
        // A plain number (or one written as text, "20"); anything else is an expression.
        auto plain = [](const Json& j, double& out) {
            if (j.is_number()) {
                out = j.get<double>();
                return true;
            }
            if (!j.is_string())
                return false;
            const std::string t = j.get<std::string>();
            char* end = nullptr;
            out = std::strtod(t.c_str(), &end);
            while (end && (*end == ' ' || *end == 'm'))   // "20", "20 mm"
                ++end;
            return end && end != t.c_str() && *end == 0;
        };
        for (const Json& p : at) {
            double u = 0, v = 0;
            if (!p.is_array() || p.size() != 2 || !plain(p[0], u) || !plain(p[1], v))
                return spec;   // expressions: kept as they are
            const Profile* hit = profileAt(sk, u, v);
            if (!hit)
                return spec;   // the feature reports it
            regions.push_back(regionOf(*hit, u, v));
        }
    } else {
        const std::string select = stringOr(spec, "select", "auto");
        if (select != "auto" && select != "all")
            return spec;
        bool curveRegions = false;
        for (const Profile& pr : sk.profiles)
            curveRegions = curveRegions || pr.text.empty();
        for (const Profile& pr : sk.profiles)
            if (select == "all" || (pr.text.empty() ? pr.depth % 2 == 0 : !curveRegions))
                regions.push_back(regionOf(pr, pr.sample.X(), pr.sample.Y()));
    }
    if (regions.empty())
        return spec;
    Json out = spec;
    out.erase("select");
    out.erase("at");
    out["regions"] = regions;
    return out;
}

std::vector<const Profile*> chooseProfiles(const BuildContext& ctx, const SketchGeometry& sk, const Json& spec,
                                           bool fixedWhenAdded)
{
    std::vector<const Profile*> out;
    if (spec.contains("regions")) {
        // Regions chosen when the feature was made: each to the profile now most like it (the
        // most curves in common; then the one holding its point; then the nearest), each once.
        const Json& regions = spec["regions"];
        if (!regions.is_array() || regions.empty())
            throw FeatureError("'profiles': 'regions' must be a list");
        std::vector<std::set<std::string>> curvesOf;
        for (const Profile& pr : sk.profiles)
            curvesOf.push_back(profileCurves(pr));
        int lost = 0;
        for (const Json& r : regions) {
            if (!r.is_object())
                throw FeatureError("'profiles': each region is {\"curves\" | \"text\", \"at\"}");
            std::set<std::string> want;
            for (const Json& c : r.value("curves", Json::array()))
                if (c.is_string())
                    want.insert(c.get<std::string>());
            const std::string text = r.value("text", std::string());
            const bool hasAt = r.contains("at") && r["at"].is_array() && r["at"].size() == 2;
            const double au = hasAt ? ctx.length(r["at"][0]) : 0, av = hasAt ? ctx.length(r["at"][1]) : 0;
            const Profile* best = nullptr;
            double bestScore = -1, bestDist = 1e300;
            bool bestIn = false;
            for (size_t i = 0; i < sk.profiles.size(); ++i) {
                const Profile& pr = sk.profiles[i];
                if (std::find(out.begin(), out.end(), &pr) != out.end())
                    continue;
                double score = 0;
                if (!text.empty()) {
                    if (pr.text != text)
                        continue;
                    score = 1;
                } else {
                    if (!pr.text.empty())
                        continue;
                    size_t common = 0;
                    for (const std::string& c : curvesOf[i])
                        common += want.count(c);
                    if (common == 0)
                        continue;
                    score = double(common) / double(want.size() + curvesOf[i].size() - common);
                }
                const bool in = hasAt && profileHolds(pr, sk.frame, au, av);
                const double dist = hasAt ? std::hypot(pr.sample.X() - au, pr.sample.Y() - av) : 0;
                const bool better = score > bestScore + 1e-9 ||
                                    (std::abs(score - bestScore) <= 1e-9 && ((in && !bestIn) || (in == bestIn && dist < bestDist)));
                if (better) {
                    best = &pr;
                    bestScore = score;
                    bestIn = in;
                    bestDist = dist;
                }
            }
            if (best)
                out.push_back(best);
            else
                ++lost;
        }
        if (lost > 0 && !out.empty())
            const_cast<BuildContext&>(ctx).warn("'profiles': " + std::to_string(lost) +
                                                " of the chosen profiles are gone from the sketch");
        return out;
    }
    if (spec.contains("at")) {
        const Json& at = spec["at"];
        if (!at.is_array() || at.empty())
            throw FeatureError("'profiles': 'at' must be a list of [u, v] points");
        for (const Json& p : at) {
            if (!p.is_array() || p.size() != 2)
                throw FeatureError("'profiles': 'at' points must be [u, v]");
            const Profile* hit = profileAt(sk, ctx.length(p[0]), ctx.length(p[1]));
            if (!hit)
                throw FeatureError("'profiles': no closed profile at (" + p[0].dump() + ", " + p[1].dump() + ")");
            if (std::find(out.begin(), out.end(), hit) == out.end())
                out.push_back(hit);
        }
        return out;
    }
    const std::string select = stringOr(spec, "select", "auto");
    if (select != "auto" && select != "all")
        throw FeatureError("'profiles': 'select' must be 'auto' or 'all'");
    bool curveRegions = false;
    for (const Profile& pr : sk.profiles)
        curveRegions = curveRegions || pr.text.empty();
    // (A feature's "auto" is fixed into regions when it's added: one still "auto" here is from a
    // file older than that, and takes what it took then, the old depths.)
    for (const Profile& pr : sk.profiles)
        if (select == "all" || (pr.text.empty() ? (fixedWhenAdded ? pr.legacyDepth : pr.depth) % 2 == 0 : !curveRegions))
            out.push_back(&pr);
    return out;
}

const SketchGeometry& sketchFor(const BuildContext& ctx, const Json& spec, const char* field)
{
    if (!spec.is_object() || !spec.contains("sketch") || !spec["sketch"].is_string())
        throw FeatureError(std::string("'") + field + "' must be {\"sketch\": ..., \"select\" | \"at\": ...}");
    const std::string sketchRef = spec["sketch"].get<std::string>();
    auto it = ctx.state.sketches.find(resolveSketchId(ctx.def, sketchRef));
    if (it == ctx.state.sketches.end())
        throw FeatureError(std::string("'") + field + "': sketch '" + sketchRef +
                           "' is not built (missing, suppressed, failed or later in the timeline)");
    return *it->second;
}

std::string profileEdgeTag(const Profile& p, const TopoDS_Shape& edge, int k)
{
    const auto* tag = p.edgeTags ? p.edgeTags->find(edge) : nullptr;
    return tag ? tag->front() : "e" + std::to_string(k);
}

const Body* resolveBody(const BuildContext& ctx, const std::string& ref)
{
    if (const Body* b = ctx.state.body(ref))
        return b;
    for (const auto& [id, name] : ctx.def.bodyNames)
        if (name == ref)
            if (const Body* b = ctx.state.body(id))
                return b;
    for (const auto& b : ctx.state.bodies)
        if ((b->name == ref || b->defaultName() == ref) && !ctx.def.bodyNames.count(b->id))
            return b.get();
    return nullptr;
}

std::string resolveFeatureId(const Definition& def, const std::string& ref)
{
    FeaturePtr f = def.feature(ref);
    return f ? f->id : std::string();
}

std::string resolveSketchId(const Definition& def, const std::string& ref)
{
    FeaturePtr f = def.sketchFeature(ref);
    return f ? f->id : std::string();
}

const Json& required(const Json& data, const char* key)
{
    auto it = data.find(key);
    if (it == data.end() || it->is_null())
        throw FeatureError(std::string("missing '") + key + "'");
    return *it;
}

std::string stringOr(const Json& data, const char* key, const std::string& fallback)
{
    auto it = data.find(key);
    if (it == data.end() || it->is_null())
        return fallback;
    if (!it->is_string())
        throw FeatureError(std::string("'") + key + "' must be a string");
    return it->get<std::string>();
}

} // namespace cc::doc::features

namespace cc::doc {

const FeatureType* findFeatureType(std::string_view type)
{
    static const std::vector<FeatureType> types = [] {
        std::vector<FeatureType> all = {
        features::makePlaneType(),
        features::makeSketchType(),
        features::makeExtrudeType(),
        features::makeFilletType(),
        features::makeChamferType(),
        features::makeAxisType(),
        features::makePointType(),
        features::makeHoleType(),
        features::makeThreadType(),
        features::makeRevolveType(),
        features::makeSweepType(),
        features::makeLoftType(),
        features::makeShellType(),
        features::makeCombineType(),
        features::makeMirrorType(),
        features::makePatternType(),
        features::makeMoveType(),
        features::makeScaleType(),
        features::makeRemoveType(),
        features::makeSplitBodyType(),
        features::makeThickenType(),
        features::makeBoundaryFillType(),
        features::makeOffsetFaceType(),
        features::makeMoveFaceType(),
        features::makeDeleteFaceType(),
        features::makeReplaceFaceType(),
        features::makeDraftType(),
        features::makeSplitFaceType(),
        features::makeRibType(),
        features::makeWebType(),
        features::makeJointType(),
        features::makeRigidGroupType(),
        features::makeJointOriginType(),
        features::makeMotionLinkType(),
        features::makeToComponentType(),
        features::makeCopyComponentType(),
        features::makePositionType(),
        features::makeBaseFeatureType(),
        features::makePrimitiveType(),
        features::makeHelixType(),
        features::makeProjectedCurveType(),
        features::makeCurveType(),
        features::makeEnclosureType(),
        features::makeAdvancedSurfaceType(),
        features::makeShapeToolsType(),
        features::makeTendonType(),
        features::makeDeformationType(),
        features::makeGearType(),
        features::makeEmbossType(),
        features::makeAlignType(),
        features::makeSilhouetteSplitType(),
        };
        for (FeatureType& t : features::makeMeshFeatureTypes())
            all.push_back(std::move(t));
        for (FeatureType& t : features::makeSurfaceFeatureTypes())
            all.push_back(std::move(t));
        for (FeatureType& t : features::makeSheetFeatureTypes())
            all.push_back(std::move(t));
        for (FeatureType& t : features::makeWeldmentFeatureTypes())
            all.push_back(std::move(t));
        for (FeatureType& t : features::makeExternalFeatureTypes())
            all.push_back(std::move(t));
        for (FeatureType& t : features::makePictureFeatureTypes())
            all.push_back(std::move(t));
        return all;
    }();
    for (const FeatureType& t : types)
        if (t.type == type)
            return &t;
    return nullptr;
}

std::vector<std::string> featureTypeNames()
{
    std::vector<std::string> names;
    for (const char* t : {"plane", "axis", "point", "sketch", "extrude", "fillet", "chamfer", "hole", "thread",
                          "revolve", "sweep", "loft", "shell", "combine", "mirror", "pattern", "move", "scale",
                          "remove", "split_body", "thicken", "boundary_fill", "offset_face", "move_face", "delete_face",
                          "replace_face", "draft", "split_face", "rib", "web", "joint", "joint_origin", "rigid_group", "motion_link", "to_component", "copy_component", "position", "base_feature", "primitive", "helix", "gear", "emboss", "align", "silhouette_split",
                          "mesh_tessellate", "mesh_repair", "mesh_reduce", "mesh_remesh", "mesh_face_groups", "mesh_plane_cut", "mesh_convert",
                          "surface", "surface_trim", "surface_untrim", "surface_extend", "surface_stitch", "surface_unstitch",
                          "canvas", "decal", "standard_part", "external_design", "derive", "sheet_rule", "sheet_flange", "sheet_contour", "sheet_bend", "sheet_unfold", "sheet_refold", "sheet_flat_pattern", "structural_member", "weld_gusset", "weld_end_cap", "mold_tool", "tendon", "deformation", "projected_curve", "curve", "enclosure", "surface_advanced", "shape_tools"})
        if (findFeatureType(t))
            names.push_back(t);
    return names;
}

} // namespace cc::doc
