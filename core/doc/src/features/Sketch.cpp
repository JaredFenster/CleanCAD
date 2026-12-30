// Sketch: points, curves, constraints and dimensions, solved by cc::sketch (the data format is
// described in SketchData.h). The build solves the sketch from its stored positions with the
// current parameter values, then makes edges from the solved geometry.
//
// Profiles are found as Fusion finds them: every curve splits the sketch plane, so crossing
// curves give separate regions. They nest as SolidCraft's do: every closed loop is a profile less
// the loops directly inside it, so a circle inside a rectangle gives two, the ring and the disc
// (a click takes the one it's in, the innermost). Each region's depth is how deep its group of
// curves (those that cross or touch) lies inside others: the ring 0, the disc 1, an island in the
// disc 2; the regions of two overlapping circles are all 0. "auto" takes the even depths.

#include "Common.h"
#include "cc/kernel/Bounds.h"
#include "SketchData.h"

#include "cc/sketch/Solver.h"

#include "cc/doc/Definition.h"

#include <BRepClass_FaceClassifier.hxx>
#include <BRepAlgoAPI_Splitter.hxx>
#include <BOPAlgo_BuilderFace.hxx>
#include <BRepBndLib.hxx>
#include <BRepBuilderAPI_MakeEdge.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepGProp.hxx>
#include <BRepMesh_IncrementalMesh.hxx>
#include <BRepTools.hxx>
#include <BRep_Tool.hxx>
#include <Bnd_Box.hxx>
#include <ElSLib.hxx>
#include <GC_MakeArcOfCircle.hxx>
#include <GProp_GProps.hxx>
#include <Geom_TrimmedCurve.hxx>
#include <Poly_Triangulation.hxx>
#include <TopExp.hxx>
#include <TopExp_Explorer.hxx>
#include <TopTools_IndexedDataMapOfShapeListOfShape.hxx>
#include <TopTools_IndexedMapOfShape.hxx>
#include <TopTools_ListOfShape.hxx>
#include <ShapeUpgrade_UnifySameDomain.hxx>
#include <BRepTools_History.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Wire.hxx>
#include <Geom_BSplineCurve.hxx>
#include <BRepAdaptor_Curve.hxx>
#include <Font_FontAspect.hxx>
#include <BRep_Builder.hxx>
#include <GCPnts_AbscissaPoint.hxx>
#include <TopoDS_Compound.hxx>
#include <cmath>
#include <vector>
#include <StdPrs_BRepFont.hxx>
#include <StdPrs_BRepTextBuilder.hxx>
#include <mutex>
#include <TColStd_Array1OfInteger.hxx>
#include <TColStd_Array1OfReal.hxx>
#include <TColgp_Array1OfPnt.hxx>
#include <gp_Circ.hxx>
#include <gp_Elips.hxx>
#include <gp_Pln.hxx>

#include <cmath>
#include <deque>
#include <limits>
#include <map>
#include <numeric>

namespace cc::doc::features {

std::array<double, 4> textExtent(const std::string& text, const std::string& fontName, bool bold, bool italic, double height)
{
    static std::mutex cacheLock;
    static std::map<std::string, std::array<double, 4>> cache;
    const std::string key = text + '\x1f' + fontName + '\x1f' + (bold ? "b" : "") + (italic ? "i" : "") + '\x1f' + std::to_string(height);
    {
        std::lock_guard<std::mutex> lock(cacheLock);
        if (auto it = cache.find(key); it != cache.end())
            return it->second;
    }
    const Font_FontAspect aspect = bold && italic ? Font_FontAspect_BoldItalic
                                 : bold           ? Font_FontAspect_Bold
                                 : italic         ? Font_FontAspect_Italic
                                                  : Font_FontAspect_Regular;
    TopoDS_Shape shape;
    {
        static std::mutex fonts;   // (the font manager is shared: as buildText's)
        std::lock_guard<std::mutex> lock(fonts);
        StdPrs_BRepFont font;
        if (!font.FindAndInit(TCollection_AsciiString(fontName.c_str()), aspect, height, Font_StrictLevel_Any))
            throw FeatureError("no font '" + fontName + "'");
        StdPrs_BRepTextBuilder builder;
        shape = builder.Perform(font, NCollection_String(text.c_str()), gp_Ax3(gp::Origin(), gp::DZ(), gp::DX()), Graphic3d_HTA_LEFT,
                                Graphic3d_VTA_BOTTOM);
    }
    std::array<double, 4> e{0, 0, height, height};
    if (!shape.IsNull()) {
        Bnd_Box b;
        BRepBndLib::Add(shape, b);
        if (!b.IsVoid()) {
            double x0, y0, z0, x1, y1, z1;
            b.Get(x0, y0, z0, x1, y1, z1);
            const double gap = b.GetGap();
            e = {x0 + gap, y0 + gap, x1 - gap, y1 - gap};
        }
    }
    std::lock_guard<std::mutex> lock(cacheLock);
    cache[key] = e;
    return e;
}


namespace {

constexpr double kTol = 1e-7;

struct Frame {
    gp_Ax3 ax;
    gp_Pnt at(double u, double v) const
    {
        return ax.Location().Translated(gp_Vec(ax.XDirection()) * u + gp_Vec(ax.YDirection()) * v);
    }
};

// An edge for a solved curve, or a null edge (with a reason) when it has collapsed.
TopoDS_Edge makeEdge(const cc::sketch::Sketch& sk, const cc::sketch::Curve& c, const Frame& fr, std::string& why)
{
    namespace s = cc::sketch;
    auto P = [&](const std::string& id) {
        const s::Point* p = sk.point(id);
        return fr.at(p->x, p->y);
    };
    switch (c.type) {
    case s::CurveType::Line: {
        const gp_Pnt a = P(c.a), b = P(c.b);
        if (a.Distance(b) < kTol) {
            why = "line " + c.id + " has zero length";
            return {};
        }
        return BRepBuilderAPI_MakeEdge(a, b).Edge();
    }
    case s::CurveType::Circle: {
        if (c.radius <= kTol) {
            why = "circle " + c.id + " has no radius";
            return {};
        }
        return BRepBuilderAPI_MakeEdge(gp_Circ(gp_Ax2(P(c.center), fr.ax.Direction(), fr.ax.XDirection()), c.radius)).Edge();
    }
    case s::CurveType::Arc: {
        const s::ArcShape a = s::arcShape(sk, c);
        if (a.r <= kTol) {
            why = "arc " + c.id + " has no radius";
            return {};
        }
        const gp_Circ circ(gp_Ax2(P(c.center), fr.ax.Direction(), fr.ax.XDirection()), a.r);
        Handle(Geom_TrimmedCurve) arc = GC_MakeArcOfCircle(circ, a.start, a.end, true).Value();
        return BRepBuilderAPI_MakeEdge(arc).Edge();
    }
    case s::CurveType::Ellipse: {
        const s::EllipseShape e = s::ellipseShape(sk, c);
        if (e.major <= kTol || e.minor <= kTol) {
            why = "ellipse " + c.id + " has no size";
            return {};
        }
        // OCCT wants major >= minor: if not, the axes swap.
        double angle = e.angle, R = e.major, r = e.minor;
        if (r > R) {
            std::swap(R, r);
            angle += 3.14159265358979323846 / 2;
        }
        const gp_Vec xd = gp_Vec(fr.ax.XDirection()) * std::cos(angle) + gp_Vec(fr.ax.YDirection()) * std::sin(angle);
        return BRepBuilderAPI_MakeEdge(gp_Elips(gp_Ax2(P(c.center), fr.ax.Direction(), gp_Dir(xd)), R, r)).Edge();
    }
    case s::CurveType::Spline:
    case s::CurveType::FitSpline:
    case s::CurveType::Conic: {
        s::BSpline2 b;
        try {
            b = s::splineShape(sk, c);
        } catch (const std::exception& ex) {
            why = ex.what();
            return {};
        }
        TColgp_Array1OfPnt poles(1, int(b.poles.size()));
        for (size_t i = 0; i < b.poles.size(); ++i)
            poles.SetValue(int(i) + 1, fr.at(b.poles[i][0], b.poles[i][1]));
        // Knots as distinct values with multiplicities.
        std::vector<double> uk;
        std::vector<int> mk;
        for (double k : b.knots) {
            if (!uk.empty() && std::abs(k - uk.back()) < 1e-12)
                ++mk.back();
            else {
                uk.push_back(k);
                mk.push_back(1);
            }
        }
        TColStd_Array1OfReal knots(1, int(uk.size()));
        TColStd_Array1OfInteger mults(1, int(mk.size()));
        for (size_t i = 0; i < uk.size(); ++i) {
            knots.SetValue(int(i) + 1, uk[i]);
            mults.SetValue(int(i) + 1, mk[i]);
        }
        try {
            Handle(Geom_BSplineCurve) curve;
            if (b.weights.empty()) {
                curve = new Geom_BSplineCurve(poles, knots, mults, b.degree);
            } else {
                TColStd_Array1OfReal w(1, int(b.weights.size()));
                for (size_t i = 0; i < b.weights.size(); ++i)
                    w.SetValue(int(i) + 1, b.weights[i]);
                curve = new Geom_BSplineCurve(poles, w, knots, mults, b.degree);
            }
            return BRepBuilderAPI_MakeEdge(curve).Edge();
        } catch (const Standard_Failure& ex) {
            why = "spline " + c.id + ": " + ex.what();
            return {};
        }
    }
    }
    return {};
}

// A splitter can walk a dangling line twice in the *outer* wire, including
// a bridge from the perimeter to a hole. Sweeping such a wire creates a
// zero-thickness wall. Only edges separating two distinct cells bound a
// planar region. Keep the splitter edges themselves for persistent naming.
TopoDS_Face rebuildBoundary(const TopoDS_Face& f, const TopTools_IndexedDataMapOfShapeListOfShape& edgeFaces,
                            double area)
{
    TopTools_ListOfShape boundary;
    for (TopExp_Explorer ex(f, TopAbs_EDGE); ex.More(); ex.Next())
        if (edgeFaces.FindFromKey(ex.Current()).Extent() >= 2)
            boundary.Append(ex.Current());
    BOPAlgo_BuilderFace builder;
    builder.SetFace(f);
    builder.SetShapes(boundary);
    builder.SetAvoidInternalShapes(true);
    builder.Perform();
    if (builder.HasErrors() || builder.Areas().Extent() != 1)
        throw FeatureError("couldn't close the sketch boundary after removing dangling curves");
    const TopoDS_Face result = TopoDS::Face(builder.Areas().First());
    GProp_GProps props;
    BRepGProp::SurfaceProperties(result, props);
    if (std::abs(props.Mass() - area) > std::max(1e-8, 1e-8 * area))
        throw FeatureError("removing a dangling sketch curve changed the region's area");
    return result;
}

TopoDS_Face cleanFace(const TopoDS_Face& f, const gp_Pln& pln)
{
    const TopoDS_Wire outer = cc::kernel::outerWire(f);
    BRepBuilderAPI_MakeFace mk(pln, outer, true);
    for (TopExp_Explorer ex(f, TopAbs_WIRE); ex.More(); ex.Next()) {
        const TopoDS_Wire w = TopoDS::Wire(ex.Current());
        if (w.IsSame(outer) || w.Orientation() == TopAbs_INTERNAL || w.Orientation() == TopAbs_EXTERNAL)
            continue;
        mk.Add(w);
    }
    if (!mk.IsDone())
        return f;
    return mk.Face();
}

// A region's outline with a curve's pieces joined again where nothing of this outline but those two pieces meets: a line
// ending on a curve from outside the region (or a dangling one inside it) split that curve there, and an extrude made two
// faces of one (an edge down the wall where the line touched). Pieces of different curves stay apart (their faces are named
// after their curves), even in line. The joined edge carries the curve's tag.
TopoDS_Face joinSplitPieces(const TopoDS_Face& f, FaceNames& tags)
{
    auto tagOf = [&](const TopoDS_Shape& e) -> std::string {
        const auto* t = tags.find(e);
        return t && t->size() == 1 ? t->front() : std::string();
    };
    TopTools_IndexedDataMapOfShapeListOfShape vertexEdges;
    TopExp::MapShapesAndUniqueAncestors(f, TopAbs_VERTEX, TopAbs_EDGE, vertexEdges);
    bool any = false;
    ShapeUpgrade_UnifySameDomain unify(f, true, false, false);   // edges only
    for (int i = 1; i <= vertexEdges.Extent(); ++i) {
        const TopTools_ListOfShape& es = vertexEdges(i);
        const bool join = es.Extent() == 2 && !tagOf(es.First()).empty() && tagOf(es.First()) == tagOf(es.Last()) &&
                          !es.First().IsSame(es.Last());
        if (join)
            any = true;
        else
            unify.KeepShape(vertexEdges.FindKey(i));
    }
    if (!any)
        return f;
    try {
        unify.Build();
        TopoDS_Face out;
        for (TopExp_Explorer ex(unify.Shape(), TopAbs_FACE); ex.More(); ex.Next()) {
            if (!out.IsNull())
                return f;   // (one face in, one out, or it's left as it was)
            out = TopoDS::Face(ex.Current());
        }
        if (out.IsNull())
            return f;
        const Handle(BRepTools_History) h = unify.History();
        for (TopExp_Explorer ex(f, TopAbs_EDGE); ex.More(); ex.Next()) {
            const std::string t = tagOf(ex.Current());
            if (t.empty() || h.IsNull())
                continue;
            for (const TopoDS_Shape& m : h->Modified(ex.Current()))
                if (tagOf(m).empty())
                    tags.add(m, t);
        }
        return out;
    } catch (const Standard_Failure&) {
        return f;
    }
}

gp_Pnt2d samplePoint(const TopoDS_Face& face, const gp_Pln& pln)
{
    // Centroid of the largest triangle of a coarse mesh: always inside the region. The deflection
    // follows the region's size (a fixed one would mesh a huge region for ever).
    Bnd_Box box;
    BRepBndLib::Add(face, box);
    const double size = box.IsVoid() ? 1.0 : std::sqrt(box.SquareExtent());
    BRepMesh_IncrementalMesh(face, std::max(0.05, size * 1e-3), false, 0.5, false);
    TopLoc_Location loc;
    Handle(Poly_Triangulation) tri = BRep_Tool::Triangulation(face, loc);
    gp_Pnt best;
    double bestArea = -1;
    if (!tri.IsNull()) {
        for (int i = 1; i <= tri->NbTriangles(); ++i) {
            int a, b, c;
            tri->Triangle(i).Get(a, b, c);
            const gp_Pnt pa = tri->Node(a), pb = tri->Node(b), pc = tri->Node(c);
            const double area = gp_Vec(pa, pb).Crossed(gp_Vec(pa, pc)).Magnitude();
            if (area > bestArea) {
                bestArea = area;
                best = gp_Pnt((pa.XYZ() + pb.XYZ() + pc.XYZ()) / 3.0).Transformed(loc.Transformation());
            }
        }
    }
    double u = 0, v = 0;
    if (bestArea >= 0)
        ElSLib::Parameters(pln, best, u, v);
    return {u, v};
}

std::vector<Profile> findProfiles(const std::vector<TopoDS_Edge>& edges, const std::vector<std::string>& curveIds,
                                  const gp_Ax3& frame)
{
    std::vector<Profile> profiles;
    if (edges.empty())
        return profiles;
    const gp_Pln pln(frame);

    // A face much larger than the sketch: the region touching its border is "outside".
    Bnd_Box box;
    for (const auto& e : edges)
        BRepBndLib::Add(e, box);
    double x0, y0, z0, x1, y1, z1;
    box.Get(x0, y0, z0, x1, y1, z1);
    const gp_Pnt centre((x0 + x1) / 2, (y0 + y1) / 2, (z0 + z1) / 2);
    const double size = std::max(std::sqrt(box.SquareExtent()), 1.0);
    double cu, cv;
    ElSLib::Parameters(pln, centre, cu, cv);
    const double H = 1.5 * size + 1.0;
    const TopoDS_Face big = BRepBuilderAPI_MakeFace(pln, cu - H, cu + H, cv - H, cv + H).Face();

    BRepAlgoAPI_Splitter splitter;
    TopTools_ListOfShape args, tools;
    args.Append(big);
    for (const auto& e : edges)
        tools.Append(e);
    splitter.SetArguments(args);
    splitter.SetTools(tools);
    // Ends drawn onto a curve sit on it only as nearly as the solver puts them: within this they
    // touch (as the trim tool takes them), so the region closes.
    splitter.SetFuzzyValue(1e-5);
    splitter.Build();
    if (!splitter.IsDone() || splitter.HasErrors())
        throw FeatureError("couldn't split the sketch into regions");
    const TopoDS_Shape result = splitter.Shape();

    // Each piece of a curve (crossing curves split it) is tagged with the curve's id: the sweeps
    // name their side faces after it (persistent naming).
    auto tags = std::make_shared<FaceNames>();
    for (size_t i = 0; i < edges.size() && i < curveIds.size(); ++i) {
        const TopTools_ListOfShape& pieces = splitter.Modified(edges[i]);
        if (pieces.IsEmpty())
            tags->add(edges[i], curveIds[i]);
        for (const TopoDS_Shape& piece : pieces)
            tags->add(piece, curveIds[i]);
    }

    std::vector<TopoDS_Face> faces;
    std::vector<double> areas;
    TopTools_IndexedMapOfShape faceMap;
    for (TopExp_Explorer ex(result, TopAbs_FACE); ex.More(); ex.Next()) {
        const TopoDS_Face f = TopoDS::Face(ex.Current());
        if (faceMap.Contains(f))
            continue;
        faceMap.Add(f);
        faces.push_back(f);
        GProp_GProps p;
        BRepGProp::SurfaceProperties(f, p);
        areas.push_back(p.Mass());
    }
    if (faces.size() < 2)
        return profiles;   // nothing closed
    size_t outside = 0;
    for (size_t i = 1; i < faces.size(); ++i)
        if (areas[i] > areas[outside])
            outside = i;

    // Region adjacency through shared edges; breadth-first depth from the outside.
    TopTools_IndexedDataMapOfShapeListOfShape edgeFaces;
    TopExp::MapShapesAndUniqueAncestors(result, TopAbs_EDGE, TopAbs_FACE, edgeFaces);
    std::vector<std::vector<size_t>> adj(faces.size());
    std::vector<bool> hasSlit(faces.size(), false);
    for (int i = 1; i <= edgeFaces.Extent(); ++i) {
        std::vector<size_t> touching;
        for (const TopoDS_Shape& s : edgeFaces.FindFromIndex(i)) {
            const int idx = faceMap.FindIndex(s);
            if (idx > 0 && std::find(touching.begin(), touching.end(), size_t(idx - 1)) == touching.end())
                touching.push_back(size_t(idx - 1));
        }
        if (touching.size() == 1)
            hasSlit[touching.front()] = true;
        for (size_t a : touching)
            for (size_t b : touching)
                if (a != b)
                    adj[a].push_back(b);
    }
    // The old depth: one more across every curve from the outside.
    std::vector<int> legacy(faces.size(), -2);
    {
        std::deque<size_t> queue{outside};
        legacy[outside] = -1;
        while (!queue.empty()) {
            const size_t f = queue.front();
            queue.pop_front();
            for (size_t n : adj[f])
                if (legacy[n] == -2) {
                    legacy[n] = legacy[f] + 1;
                    queue.push_back(n);
                }
        }
    }
    // SolidCraft's nesting: curves that cross or touch are one group (their pieces share
    // vertices), each region belongs to the group of its outer boundary, and going from a region
    // to its neighbour costs a level only when they're of different groups (one lies in the
    // other's hole); within a group, regions are side by side.
    TopTools_IndexedMapOfShape edgeMap, vertexMap;
    TopExp::MapShapes(result, TopAbs_EDGE, edgeMap);
    TopExp::MapShapes(result, TopAbs_VERTEX, vertexMap);
    std::vector<int> group(size_t(edgeMap.Extent() + vertexMap.Extent()));
    std::iota(group.begin(), group.end(), 0);
    auto root = [&](int i) {
        while (group[size_t(i)] != i)
            i = group[size_t(i)] = group[size_t(group[size_t(i)])];
        return i;
    };
    for (int e = 1; e <= edgeMap.Extent(); ++e)
        for (TopExp_Explorer vx(edgeMap(e), TopAbs_VERTEX); vx.More(); vx.Next())
            if (const int v = vertexMap.FindIndex(vx.Current()); v > 0) {
                const int a = root(e - 1), b = root(edgeMap.Extent() + v - 1);
                if (a != b)
                    group[size_t(a)] = b;
            }
    std::vector<int> faceGroup(faces.size(), -1);
    for (size_t i = 0; i < faces.size(); ++i) {
        const TopoDS_Wire outer = cc::kernel::outerWire(faces[i]);
        for (TopExp_Explorer ex(outer, TopAbs_EDGE); ex.More() && faceGroup[i] < 0; ex.Next())
            if (const int e = edgeMap.FindIndex(ex.Current()); e > 0)
                faceGroup[i] = root(e - 1);
    }
    std::vector<int> depth(faces.size(), std::numeric_limits<int>::max());
    {
        std::deque<size_t> queue{outside};   // 0-1 breadth first: a level's neighbours to the front
        depth[outside] = -1;
        while (!queue.empty()) {
            const size_t f = queue.front();
            queue.pop_front();
            for (size_t n : adj[f]) {
                const bool same = f != outside && faceGroup[n] >= 0 && faceGroup[n] == faceGroup[f];
                const int d = depth[f] + (same ? 0 : 1);
                if (d < depth[n]) {
                    depth[n] = d;
                    if (same)
                        queue.push_front(n);
                    else
                        queue.push_back(n);
                }
            }
        }
    }

    for (size_t i = 0; i < faces.size(); ++i) {
        if (i == outside)
            continue;
        Profile p;
        const TopoDS_Face region = hasSlit[i] ? rebuildBoundary(faces[i], edgeFaces, areas[i]) : cleanFace(faces[i], pln);
        p.face = joinSplitPieces(region, *tags);
        p.area = areas[i];
        p.depth = depth[i] < 0 || depth[i] == std::numeric_limits<int>::max() ? 0 : depth[i];
        p.legacyDepth = legacy[i] < 0 ? 0 : legacy[i];
        p.sample = samplePoint(p.face, pln);
        p.edgeTags = tags;
        profiles.push_back(std::move(p));
    }
    return profiles;
}

// Midlines participate in the same planar split as ordinary edges. Keep them
// in the construction list for display and axis picks, outside the sweep path.
std::vector<Profile> findProfilesWithMidlines(const std::vector<TopoDS_Edge>& edges, const std::vector<std::string>& curveIds,
                                              const std::vector<TopoDS_Edge>& midlines, const std::vector<std::string>& midlineIds,
                                              const gp_Ax3& frame)
{
    if (midlines.empty() || edges.empty())
        return findProfiles(edges, curveIds, frame);
    std::vector<TopoDS_Edge> all = edges;
    std::vector<std::string> ids = curveIds;
    all.insert(all.end(), midlines.begin(), midlines.end());
    ids.insert(ids.end(), midlineIds.begin(), midlineIds.end());
    return findProfiles(all, ids, frame);
}

// Sketch text: glyph faces (profiles) and their outlines for drawing. The font comes from the
// system by name (Font_StrictLevel_Any: a close one if it's missing); height is the font size.
void buildText(const Json& tx, const cc::sketch::Sketch& sk, const BuildContext& ctx, const gp_Ax3& frame,
               std::vector<Profile>& profiles, std::vector<SketchText>& texts)
{
    const std::string id = stringOr(tx, "id", "");
    const std::string str = stringOr(tx, "text", "");
    const std::string at = stringOr(tx, "at", "");
    const cc::sketch::Point* anchor = sk.point(at);
    if (!anchor)
        throw FeatureError("text " + id + ": no point '" + at + "'");
    const double h = ctx.length(required(tx, "height"));
    if (!(h > 0))
        throw FeatureError("text " + id + ": the height must be above 0");
    const double angle = tx.contains("angle") ? ctx.angle(tx["angle"]) : 0.0;
    const std::string fontName = stringOr(tx, "font", "Arial");
    const bool bold = tx.value("bold", false), italic = tx.value("italic", false);
    const Font_FontAspect aspect = bold && italic ? Font_FontAspect_BoldItalic
                                 : bold           ? Font_FontAspect_Bold
                                 : italic         ? Font_FontAspect_Italic
                                                  : Font_FontAspect_Regular;
    SketchText out;
    out.id = id;
    out.anchor = at;
    if (str.empty()) {
        texts.push_back(out);
        return;
    }
    const gp_Pln pln(frame);
    const gp_Pnt origin = ElSLib::Value(anchor->x, anchor->y, pln);
    gp_Dir x = frame.XDirection();
    x.Rotate(gp_Ax1(origin, frame.Direction()), angle);
    const gp_Ax3 pen(origin, frame.Direction(), x);
    TopoDS_Shape shape;
    {
        static std::mutex fonts;   // the font manager is shared
        std::lock_guard<std::mutex> lock(fonts);
        StdPrs_BRepFont font;
        if (!font.FindAndInit(TCollection_AsciiString(fontName.c_str()), aspect, h, Font_StrictLevel_Any))
            throw FeatureError("text " + id + ": no font '" + fontName + "' (and no other)");
        StdPrs_BRepTextBuilder builder;
        if (tx.contains("path")) {
            // Letter by letter along a curve, from the point nearest its anchor, each square to the curve there. "flip": the other way along it, so on its other side.
            const std::string pathId = stringOr(tx, "path", "");
            const cc::sketch::Curve* curve = sk.curve(pathId);
            if (!curve)
                throw FeatureError("text " + id + ": no curve '" + pathId + "' to follow");
            Frame fr{frame};
            std::string why;
            const TopoDS_Edge edge = makeEdge(sk, *curve, fr, why);
            if (edge.IsNull())
                throw FeatureError("text " + id + ": its curve won't do: " + why);
            BRepAdaptor_Curve along(edge);
            const double total = GCPnts_AbscissaPoint::Length(along);
            const bool flip = tx.value("flip", false);
            const bool closed = along.IsClosed();
            double start = 0, bestDistance = 1e300;
            for (int i = 0; i <= 400; ++i) {
                const double s = total * i / 400;
                const gp_Pnt p = along.Value(GCPnts_AbscissaPoint(along, s, along.FirstParameter()).Parameter());
                const double dist = p.Distance(origin);
                if (dist < bestDistance) {
                    bestDistance = dist;
                    start = s;
                }
            }
            BRep_Builder compounder;
            TopoDS_Compound letters;
            compounder.MakeCompound(letters);
            // Each character's bytes, and its code for the spacing.
            std::vector<Standard_Utf32Char> codes;
            std::vector<std::string> letterText;
            for (size_t at = 0; at < str.size();) {
                const unsigned char c0 = static_cast<unsigned char>(str[at]);
                const size_t n = c0 >= 0xF0 ? 4 : c0 >= 0xE0 ? 3 : c0 >= 0xC0 ? 2 : 1;
                uint32_t code = n == 1 ? c0 : c0 & (0xFF >> (n + 1));
                for (size_t k = 1; k < n && at + k < str.size(); ++k)
                    code = (code << 6) | (static_cast<unsigned char>(str[at + k]) & 0x3F);
                codes.push_back(Standard_Utf32Char(code));
                letterText.push_back(str.substr(at, n));
                at += n;
            }
            double s = start;
            for (size_t i = 0; i < codes.size(); ++i) {
                const double advance = font.AdvanceX(codes[i], i + 1 < codes.size() ? codes[i + 1] : Standard_Utf32Char(0));
                double place = s;
                if (closed) {
                    place = std::fmod(place, total);
                    if (place < 0)
                        place += total;
                } else if (place < 0 || place > total) {
                    throw FeatureError("text " + id + ": it's longer than the curve it follows");
                }
                gp_Pnt p;
                gp_Vec tangent;
                along.D1(GCPnts_AbscissaPoint(along, place, along.FirstParameter()).Parameter(), p, tangent);
                if (tangent.Magnitude() < 1e-12)
                    continue;
                gp_Dir dir(tangent);
                if (flip)
                    dir.Reverse();
                const gp_Ax3 letterPen(p, frame.Direction(), dir);
                const TopoDS_Shape glyph = builder.Perform(font, NCollection_String(letterText[i].c_str()), letterPen, Graphic3d_HTA_LEFT, Graphic3d_VTA_BOTTOM);
                if (!glyph.IsNull())
                    compounder.Add(letters, glyph);
                s += flip ? -advance : advance;
            }
            shape = letters;
        } else {
            shape = builder.Perform(font, NCollection_String(str.c_str()), pen, Graphic3d_HTA_LEFT, Graphic3d_VTA_BOTTOM);
        }
    }
    bool first = true;
    auto grow = [&](double u, double v) {
        if (first) {
            out.lo[0] = out.hi[0] = u;
            out.lo[1] = out.hi[1] = v;
            first = false;
        }
        out.lo[0] = std::min(out.lo[0], u);
        out.lo[1] = std::min(out.lo[1], v);
        out.hi[0] = std::max(out.hi[0], u);
        out.hi[1] = std::max(out.hi[1], v);
    };
    auto tags = std::make_shared<FaceNames>();
    int glyphEdge = 0;
    for (TopExp_Explorer ex(shape, TopAbs_FACE); ex.More(); ex.Next())
        for (TopExp_Explorer ee(ex.Current(), TopAbs_EDGE); ee.More(); ee.Next())
            if (!tags->find(ee.Current()))
                tags->add(ee.Current(), id + "#" + std::to_string(glyphEdge++));
    for (TopExp_Explorer ex(shape, TopAbs_FACE); ex.More(); ex.Next()) {
        const TopoDS_Face f = TopoDS::Face(ex.Current());
        Profile p;
        p.face = f;
        p.edgeTags = tags;
        GProp_GProps props;
        BRepGProp::SurfaceProperties(f, props);
        p.area = std::abs(props.Mass());
        p.depth = 0;
        p.sample = samplePoint(f, pln);
        p.text = id;
        profiles.push_back(std::move(p));
        for (TopExp_Explorer ee(f, TopAbs_EDGE); ee.More(); ee.Next()) {
            const BRepAdaptor_Curve c(TopoDS::Edge(ee.Current()));
            const int n = c.GetType() == GeomAbs_Line ? 1 : 12;
            std::vector<std::array<double, 2>> poly;
            for (int i = 0; i <= n; ++i) {
                const double t = c.FirstParameter() + (c.LastParameter() - c.FirstParameter()) * i / n;
                double u, v;
                ElSLib::Parameters(pln, c.Value(t), u, v);
                poly.push_back({u - anchor->x, v - anchor->y});
                grow(u - anchor->x, v - anchor->y);
            }
            out.outlines.push_back(std::move(poly));
        }
    }
    texts.push_back(std::move(out));
}

} // namespace

FeatureType makeSketchType()
{
    FeatureType t;
    t.type = "sketch";
    t.namePrefix = "Sketch";
    t.validate = [](const Json& data, const Definition&) {
        if (!data.is_object())
            throw FeatureError("sketch data must be an object");
        const Json& pl = required(data, "plane");
        if (!pl.is_string() && !pl.is_object())
            throw FeatureError("'plane' must be a plane name or a planar face");
        for (const char* key : {"curves", "constraints", "dimensions", "patterns", "projections", "texts"})
            if (data.contains(key) && !data[key].is_array())
                throw FeatureError(std::string("'") + key + "' must be a list");
        if (data.contains("points") && !data["points"].is_object())
            throw FeatureError("'points' must map ids to [x, y]");
        for (const Json& c : data.value("curves", Json::array()))
            if (!c.is_object() || !c.contains("type"))
                throw FeatureError("every curve needs a 'type'");
        for (const Json& tx : data.value("texts", Json::array())) {
            if (!tx.is_object() || !tx.contains("id") || !tx["id"].is_string())
                throw FeatureError("every text needs an 'id'");
            if (!tx.contains("text") || !tx["text"].is_string())
                throw FeatureError("text " + tx["id"].get<std::string>() + " needs its 'text'");
            if (!tx.contains("at") || !tx["at"].is_string())
                throw FeatureError("text " + tx["id"].get<std::string>() + " needs a point 'at'");
            if (!tx.contains("height"))
                throw FeatureError("text " + tx["id"].get<std::string>() + " needs a 'height'");
        }
        // Structure (ids, references, types) without values: expressions may not resolve yet.
        parseSketch(data, [](const Json&, UnitKind) { return 1.0; }, true);
    };
    t.references = [](const Json& data) {
        std::vector<std::string> refs;
        const std::string p = data.contains("plane") && data["plane"].is_string() ? data["plane"].get<std::string>() : "";
        if (p != "XY" && p != "XZ" && p != "YZ" && !p.empty())
            refs.push_back(p);
        for (const Json& projection : data.value("projections", Json::array()))
            if (projection.contains("sketch") && projection["sketch"].is_string())
                refs.push_back(projection["sketch"].get<std::string>());
        for (const Json& k : data.value("constraints", Json::array()))
            if (k.value("type", "") == "pierce" && k.contains("source"))
                for (const char* key : {"sketch", "axis"})
                    if (k["source"].contains(key) && k["source"][key].is_string()) {
                        const auto id = k["source"][key].get<std::string>();
                        if (id != "X" && id != "Y" && id != "Z")
                            refs.push_back(id);
                    }
        return refs;
    };
    t.expressions = [](Json& data, const FeatureType::ExprVisitor& visit) {
        if (data.contains("curves"))
            for (Json& c : data["curves"]) {
                for (const char* key : {"p0", "p1", "center", "start", "end", "mid", "p"})
                    if (c.contains(key) && c[key].is_array())
                        for (Json& v : c[key])
                            visit(v, UnitKind::Length);
                if (c.contains("radius") && c["radius"].is_string())
                    visit(c["radius"], UnitKind::Length);
                if (c.contains("minor") && c["minor"].is_string())
                    visit(c["minor"], UnitKind::Length);
                if (c.contains("rho") && c["rho"].is_string())
                    visit(c["rho"], UnitKind::Unitless);
            }
        if (data.contains("constraints"))
            for (Json& k : data["constraints"]) {
                const UnitKind u = k.value("type", "") == "rotated" ? UnitKind::Angle : UnitKind::Length;
                for (const char* key : {"value", "value2"})
                    if (k.contains(key))
                        visit(k[key], u);
            }
        if (data.contains("patterns"))
            for (Json& pat : data["patterns"]) {
                if (pat.contains("angle"))
                    visit(pat["angle"], UnitKind::Angle);
                if (pat.contains("spacing") && pat["spacing"].is_array())
                    for (Json& v : pat["spacing"])
                        visit(v, UnitKind::Length);
            }
        if (data.contains("dimensions"))
            for (Json& d : data["dimensions"])
                if (d.contains("value") && !d.value("driven", false))
                    visit(d["value"], dimensionUnit(d));
        if (data.contains("texts"))
            for (Json& tx : data["texts"]) {
                if (tx.contains("height"))
                    visit(tx["height"], UnitKind::Length);
                if (tx.contains("angle"))
                    visit(tx["angle"], UnitKind::Angle);
            }
    };
    t.dimensionSlots = [](Json& data, const FeatureType::DimSlotVisitor& visit) {
        if (data.contains("dimensions"))
            for (Json& d : data["dimensions"])
                if (d.contains("value") && !d.value("driven", false) && d.contains("id"))
                    visit("dim:" + d["id"].get<std::string>(), d["value"], dimensionUnit(d));
        // A pattern's angle and spacings are parameters too (one for all its copies).
        if (data.contains("patterns"))
            for (Json& pat : data["patterns"]) {
                const std::string id = pat.value("id", "");
                if (pat.contains("angle"))
                    visit("pat:" + id + ".angle", pat["angle"], UnitKind::Angle);
                if (pat.contains("spacing") && pat["spacing"].is_array())
                    for (size_t i = 0; i < pat["spacing"].size(); ++i)
                        visit("pat:" + id + ".spacing" + std::to_string(i), pat["spacing"][i], UnitKind::Length);
            }
        // A text's height too.
        if (data.contains("texts"))
            for (Json& tx : data["texts"])
                if (tx.contains("height") && tx.contains("id"))
                    visit("text:" + tx["id"].get<std::string>() + ".height", tx["height"], UnitKind::Length);
    };
    t.build = [](BuildContext& ctx) {
        namespace s = cc::sketch;
        const Json& d = ctx.feature.data;
        auto g = std::make_shared<SketchGeometry>();
        g->featureId = ctx.feature.id;
        g->frame = ctx.plane(required(d, "plane"));
        if (d.value("origin", "") == "model") {
            // The model's origin, projected onto the plane: the sketch's (its axes as they are).
            const gp_Vec n(g->frame.Direction());
            const gp_Pnt o(0, 0, 0);
            g->frame.SetLocation(o.Translated(-n * gp_Vec(g->frame.Location(), o).Dot(n)));
        }
        const Frame fr{g->frame};

        // Projections see the bodies of the features before this sketch.
        const Projector project = [&](const Json& pj) { return projectOntoSketch(ctx.state, pj, g->frame); };
        std::vector<std::string> skipped;
        auto sk = std::make_shared<s::Sketch>(parseSketch(
            d,
            [&](const Json& field, UnitKind unit) {
                return unit == UnitKind::Angle ? ctx.angle(field)
                     : unit == UnitKind::Unitless ? ctx.number(field) : ctx.length(field);
            },
            false, &project, &skipped));
        if (!skipped.empty()) {
            std::string list;
            for (const auto& id : skipped)
                list += (list.empty() ? "" : ", ") + id;
            ctx.warn("projected geometry changed; " + std::to_string(skipped.size()) + (skipped.size() == 1 ? " constraint" : " constraints") +
                     " on it left out (" + list + ")");
        }
        // (A parameter changed since the sketch was stored: its new values reached step by step if need be, so
        // the sketch keeps its shape and branch, SolidCraft's.)
        s::SolveOptions solveOpt;
        solveOpt.continuation = true;
        const s::SolveResult res = s::solve(*sk, solveOpt);
        if (!res.error.empty())
            throw FeatureError(res.error);
        g->solvedOk = res.ok;
        g->dof = res.dof;
        g->freePoints = res.freePoints;
        g->freeCurves = res.freeCurves;
        g->failed = res.failed;
        g->redundant = res.redundant;
        g->impliedBy = res.impliedBy;
        if (!res.ok) {
            std::string list;
            for (const auto& id : res.failed)
                list += (list.empty() ? "" : ", ") + id;
            ctx.warn("the constraints can't all be met (" + list + ")");
        }
        std::vector<TopoDS_Edge> midlines;
        std::vector<std::string> midlineIds;
        // How far an infinite line is drawn: the sketch's extent, several times over (at least a metre each way).
        double reach = 1000;
        for (const s::Point& p : sk->points)
            reach = std::max(reach, 4 * std::hypot(p.x, p.y));
        for (const s::Curve& c : sk->curves) {
            if (sk->isBuiltin(c.id))
                continue;
            std::string why;
            TopoDS_Edge e = makeEdge(*sk, c, fr, why);
            if (c.infinite && !e.IsNull())
                if (const s::Point *a = sk->point(c.a), *b = sk->point(c.b); a && b) {
                    const double dx = b->x - a->x, dy = b->y - a->y, l = std::hypot(dx, dy);
                    if (l > 1e-9) {
                        const double mx = (a->x + b->x) / 2, my = (a->y + b->y) / 2, ux = dx / l, uy = dy / l;
                        const gp_Pnt p0 = fr.at(mx - ux * reach, my - uy * reach), p1 = fr.at(mx + ux * reach, my + uy * reach);
                        e = BRepBuilderAPI_MakeEdge(p0, p1);
                    }
                }
            if (e.IsNull()) {
                // A collapsed curve (a line of no length, a circle of no radius): warned and left
                // out of the profiles. (Failing the sketch would leave it with nothing solved to
                // edit: no trim, no drawing, until the curve is found and deleted by hand.)
                ctx.warn(why + " (left out)");
                continue;
            }
            if (c.construction) {
                g->construction.push_back(e);
                g->constructionCurves.push_back(c.id);
                if (c.centerline) {
                    midlines.push_back(e);
                    midlineIds.push_back(c.id);
                }
            } else {
                g->edges.push_back(e);
                g->edgeCurves.push_back(c.id);
            }
        }
        g->solved = sk;
        g->profiles = findProfilesWithMidlines(g->edges, g->edgeCurves, midlines, midlineIds, g->frame);
        for (const Json& tx : d.value("texts", Json::array()))
            buildText(tx, *sk, ctx, g->frame, g->profiles, g->texts);
        ctx.state.sketches[ctx.feature.id] = g;
    };
    return t;
}

} // namespace cc::doc::features

namespace cc::doc {

std::vector<Profile> sketchProfiles(const cc::sketch::Sketch& sk, const gp_Ax3& frame)
{
    const features::Frame fr{frame};
    std::vector<TopoDS_Edge> edges, midlines;
    std::vector<std::string> ids, midlineIds;
    for (const cc::sketch::Curve& c : sk.curves) {
        if (sk.isBuiltin(c.id) || (c.construction && !c.centerline))
            continue;
        std::string why;
        TopoDS_Edge e = features::makeEdge(sk, c, fr, why);
        if (e.IsNull())
            continue;
        (c.centerline ? midlines : edges).push_back(e);
        (c.centerline ? midlineIds : ids).push_back(c.id);
    }
    return features::findProfilesWithMidlines(edges, ids, midlines, midlineIds, frame);
}

} // namespace cc::doc
