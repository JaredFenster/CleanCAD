#include "cc/doc/Sheet.h"

#include "cc/doc/Assembly.h"
#include "cc/doc/Interference.h"
#include "cc/doc/Materials.h"
#include "cc/doc/Naming.h"
#include "cc/kernel/Mesh.h"
#include "cc/kernel/SoftRender.h"

#include <BRepAdaptor_Curve.hxx>
#include <BRepAlgoAPI_Cut.hxx>
#include <BRepBndLib.hxx>
#include <BRepGProp.hxx>
#include <GProp_GProps.hxx>
#include <BRepBuilderAPI_Copy.hxx>
#include <BRepLib.hxx>
#include <BRepPrimAPI_MakeBox.hxx>
#include <BRepTools_WireExplorer.hxx>
#include <BRep_Builder.hxx>
#include <BRep_Tool.hxx>
#include <Bnd_Box.hxx>
#include <BRepAdaptor_Surface.hxx>
#include <GCPnts_TangentialDeflection.hxx>
#include <GeomAbs_CurveType.hxx>
#include <HLRAlgo_Projector.hxx>
#include <HLRBRep_Algo.hxx>
#include <HLRBRep_HLRToShape.hxx>
#include <Standard_Failure.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Compound.hxx>
#include <TopoDS_Edge.hxx>
#include <TopoDS_Face.hxx>
#include <TopoDS_Wire.hxx>
#include <gp_Ax2.hxx>
#include <gp_Circ.hxx>
#include <gp_Pln.hxx>
#include <gp_Trsf.hxx>
#include <gp_Vec.hxx>

#include <miniz.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <unordered_map>

namespace cc::doc {

namespace {

constexpr double kPi = 3.14159265358979323846;
using Poly = std::vector<SheetPoint>;

struct Frame {
    gp_Vec r{1, 0, 0}, u{0, 0, 1}, v{0, -1, 0};   // right, up, towards the viewer
};

Frame frameFromView(gp_Vec view, gp_Vec up)
{
    Frame f;
    f.v = view.Normalized();
    gp_Vec right = up.Crossed(f.v);
    if (right.Magnitude() < 1e-9)
        right = gp_Vec(1, 0, 0).Crossed(f.v);
    f.r = right.Normalized();
    f.u = f.v.Crossed(f.r).Normalized();
    return f;
}

Frame namedFrame(const std::string& name)
{
    if (name == "front")
        return frameFromView({0, -1, 0}, {0, 0, 1});
    if (name == "back")
        return frameFromView({0, 1, 0}, {0, 0, 1});
    if (name == "right")
        return frameFromView({1, 0, 0}, {0, 0, 1});
    if (name == "left")
        return frameFromView({-1, 0, 0}, {0, 0, 1});
    if (name == "top")
        return frameFromView({0, 0, 1}, {0, 1, 0});
    if (name == "bottom")
        return frameFromView({0, 0, -1}, {0, -1, 0});
    if (name == "iso" || name == "home")
        return frameFromView({std::cos(30 * kPi / 180) * std::cos(-45 * kPi / 180), std::cos(30 * kPi / 180) * std::sin(-45 * kPi / 180), std::sin(30 * kPi / 180)}, {0, 0, 1});
    throw std::runtime_error("'direction': front, back, left, right, top, bottom, iso or {\"view\", \"up\"}");
}

gp_Vec vec3(const Json& j)
{
    return gp_Vec(j.at(0).get<double>(), j.at(1).get<double>(), j.at(2).get<double>());
}

double dotPoint(const gp_Pnt& p, const gp_Vec& v)
{
    return p.X() * v.X() + p.Y() * v.Y() + p.Z() * v.Z();
}

SheetPoint uvOf(const gp_Pnt& p, const Frame& f)
{
    return {dotPoint(p, f.r), dotPoint(p, f.u)};
}

// What HLR makes of a shape from one direction.
struct ViewLines {
    std::vector<Poly> visible, hidden, tangent, hatch, marks;
};

void edgesToPolys(const TopoDS_Shape& shape, double deflection, std::vector<Poly>& out)
{
    if (shape.IsNull())
        return;
    for (TopExp_Explorer ex(shape, TopAbs_EDGE); ex.More(); ex.Next()) {
        const TopoDS_Edge edge = TopoDS::Edge(ex.Current());
        try {
            BRepLib::BuildCurves3d(edge);
            BRepAdaptor_Curve curve(edge);
            Poly line;
            if (curve.GetType() == GeomAbs_Line) {
                const gp_Pnt a = curve.Value(curve.FirstParameter()), b = curve.Value(curve.LastParameter());
                line = {{a.X(), a.Y()}, {b.X(), b.Y()}};
            } else {
                GCPnts_TangentialDeflection pts(curve, 0.2, deflection);
                for (int i = 1; i <= pts.NbPoints(); ++i) {
                    const gp_Pnt p = pts.Value(i);
                    line.push_back({p.X(), p.Y()});
                }
            }
            if (line.size() >= 2)
                out.push_back(std::move(line));
        } catch (const Standard_Failure&) {
        }
    }
}

// Lines inside a closed outline (even-odd): the hatching of a cut face.
void hatchPolygon(const std::vector<Poly>& loops, double spacing, double angle, std::vector<Poly>& out)
{
    const double c = std::cos(angle), s = std::sin(angle);
    double lo = 1e300, hi = -1e300;
    for (const Poly& loop : loops)
        for (const SheetPoint& p : loop) {
            const double y = -s * p[0] + c * p[1];
            lo = std::min(lo, y);
            hi = std::max(hi, y);
        }
    if (hi <= lo || spacing <= 0)
        return;
    const int count = int((hi - lo) / spacing);
    if (count > 4000)
        return;
    for (double y = lo + spacing * 0.5; y < hi; y += spacing) {
        std::vector<double> crossings;
        for (const Poly& loop : loops)
            for (size_t i = 0; i < loop.size(); ++i) {
                const SheetPoint& a = loop[i];
                const SheetPoint& b = loop[(i + 1) % loop.size()];
                const double ya = -s * a[0] + c * a[1], yb = -s * b[0] + c * b[1];
                if ((ya <= y) == (yb <= y))
                    continue;
                const double t = (y - ya) / (yb - ya);
                crossings.push_back((c * a[0] + s * a[1]) * (1 - t) + (c * b[0] + s * b[1]) * t);
            }
        std::sort(crossings.begin(), crossings.end());
        for (size_t i = 0; i + 1 < crossings.size(); i += 2)
            out.push_back({{c * crossings[i] - s * y, s * crossings[i] + c * y}, {c * crossings[i + 1] - s * y, s * crossings[i + 1] + c * y}});
    }
}

struct LinesCache {
    struct Entry {
        std::vector<TopoDS_Shape> keep;   // so the addresses in the key stay theirs
        std::shared_ptr<const ViewLines> lines;
    };
    std::mutex mutex;
    std::map<std::string, Entry> entries;
    std::vector<std::string> order;
};

LinesCache& linesCache()
{
    static LinesCache cache;
    return cache;
}

// Lines of the shapes seen from a frame; if `section` is set, with what's on the viewer's side of that plane cut away, and the cut hatched.
std::shared_ptr<const ViewLines> viewLines(const std::vector<TopoDS_Shape>& shapes, const Frame& f, const gp_Pln* section, double sheetHatch, std::vector<std::string>& warnings)
{
    std::ostringstream key;
    key.precision(12);
    for (const TopoDS_Shape& s : shapes)
    {
        const gp_Trsf t = s.Location().Transformation();
        key << s.TShape().get() << ':';
        for (int row = 1; row <= 3; ++row)
            for (int col = 1; col <= 4; ++col)
                key << t.Value(row, col) << ' ';
        key << ',';
    }
    key << '|' << f.v.X() << ',' << f.v.Y() << ',' << f.v.Z() << '|' << f.r.X() << ',' << f.r.Y() << ',' << f.r.Z();
    if (section) {
        const gp_Pnt o = section->Location();
        const gp_Dir n = section->Axis().Direction();
        key << "|s" << o.X() << ',' << o.Y() << ',' << o.Z() << ',' << n.X() << ',' << n.Y() << ',' << n.Z() << ',' << sheetHatch;
    }
    const std::string text = key.str();
    auto& cache = linesCache();
    {
        std::lock_guard lock(cache.mutex);
        const auto it = cache.entries.find(text);
        if (it != cache.entries.end())
            return it->second.lines;
    }
    auto lines = std::make_shared<ViewLines>();
    Bnd_Box box;
    for (const TopoDS_Shape& s : shapes)
        BRepBndLib::Add(s, box);
    if (box.IsVoid())
        return lines;
    const double diag = std::sqrt(box.SquareExtent());
    const double deflection = std::max(diag * 2e-4, 1e-3);
    BRep_Builder builder;
    TopoDS_Compound all;
    builder.MakeCompound(all);
    const gp_Ax2 ax(gp_Pnt(0, 0, 0), gp_Dir(f.v), gp_Dir(f.r));
    const auto toFrame = [&](const gp_Pnt& p) { return SheetPoint{dotPoint(p, f.r), dotPoint(p, f.u)}; };
    int bodyIndex = 0;
    for (const TopoDS_Shape& shape : shapes) {
        TopoDS_Shape use = shape;
        if (section) {
            try {
                // A block on the viewer's side of the plane, big enough, taken away.
                const gp_Dir n = section->Axis().Direction();
                gp_Dir x = section->XAxis().Direction();
                const gp_Vec yv = gp_Vec(n).Crossed(gp_Vec(x));
                const double size = 2.5 * diag + 10;
                gp_Pnt centre((box.CornerMin().XYZ() + box.CornerMax().XYZ()) * 0.5);
                const double along = gp_Vec(section->Location(), centre).Dot(gp_Vec(n));
                centre.Translate(gp_Vec(n) * -along);
                const gp_Pnt corner = centre.Translated(gp_Vec(x) * (-size / 2) + yv * (-size / 2));
                BRepPrimAPI_MakeBox block(gp_Ax2(corner, n, x), size, size, size);
                BRepAlgoAPI_Cut cut(shape, block.Shape());
                cut.Build();
                if (!cut.IsDone()) {
                    warnings.push_back("a body couldn't be cut for the section");
                } else {
                    use = cut.Shape();
                }
            } catch (const Standard_Failure&) {
                warnings.push_back("a body couldn't be cut for the section");
            }
            // What's on the plane is the cut: hatched, each body its own way.
            for (TopExp_Explorer ex(use, TopAbs_FACE); ex.More(); ex.Next()) {
                const TopoDS_Face face = TopoDS::Face(ex.Current());
                BRepAdaptor_Surface surface(face);
                if (surface.GetType() != GeomAbs_Plane)
                    continue;
                const gp_Pln plane = surface.Plane();
                if (!plane.Axis().Direction().IsParallel(section->Axis().Direction(), 1e-6) || section->Distance(plane.Location()) > 1e-5)
                    continue;
                std::vector<Poly> loops;
                for (TopExp_Explorer wires(face, TopAbs_WIRE); wires.More(); wires.Next()) {
                    Poly loop;
                    for (BRepTools_WireExplorer we(TopoDS::Wire(wires.Current())); we.More(); we.Next()) {
                        BRepAdaptor_Curve curve(we.Current());
                        GCPnts_TangentialDeflection pts(curve, 0.2, deflection);
                        Poly piece;
                        for (int i = 1; i <= pts.NbPoints(); ++i)
                            piece.push_back(toFrame(pts.Value(i)));
                        if (we.Current().Orientation() == TopAbs_REVERSED)
                            std::reverse(piece.begin(), piece.end());
                        if (!piece.empty())
                            loop.insert(loop.end(), piece.begin(), piece.end() - 1);
                    }
                    if (loop.size() >= 3)
                        loops.push_back(std::move(loop));
                }
                hatchPolygon(loops, sheetHatch * (1 + 0.25 * (bodyIndex % 3)), (bodyIndex % 2 ? 135.0 : 45.0) * kPi / 180.0, lines->hatch);
            }
        }
        builder.Add(all, use);
        ++bodyIndex;
    }
    try {
        // Its own copy: the algorithm has the shape's faces to itself.
        const TopoDS_Shape copy = BRepBuilderAPI_Copy(all, true, false).Shape();
        Handle(HLRBRep_Algo) algo = new HLRBRep_Algo();
        algo->Add(copy);
        algo->Projector(HLRAlgo_Projector(ax));
        algo->Update();
        algo->Hide();
        HLRBRep_HLRToShape result(algo);
        edgesToPolys(result.VCompound(), deflection, lines->visible);
        edgesToPolys(result.OutLineVCompound(), deflection, lines->visible);
        edgesToPolys(result.HCompound(), deflection, lines->hidden);
        edgesToPolys(result.OutLineHCompound(), deflection, lines->hidden);
        edgesToPolys(result.Rg1LineVCompound(), deflection, lines->tangent);
    } catch (const Standard_Failure& e) {
        warnings.push_back(std::string("hidden lines failed: ") + (e.GetMessageString() ? e.GetMessageString() : "unknown"));
    }
    // A hidden line along a visible one is the visible one: seen from the front, a plate's back edge is behind its front edge.
    const auto liesOnVisible = [&](const SheetPoint& p) {
        for (const Poly& line : lines->visible)
            for (size_t i = 0; i + 1 < line.size(); ++i) {
                const double dx = line[i + 1][0] - line[i][0], dy = line[i + 1][1] - line[i][1];
                const double length = dx * dx + dy * dy;
                const double t = length > 0 ? std::clamp(((p[0] - line[i][0]) * dx + (p[1] - line[i][1]) * dy) / length, 0.0, 1.0) : 0.0;
                if (std::hypot(line[i][0] + dx * t - p[0], line[i][1] + dy * t - p[1]) < deflection)
                    return true;
            }
        return false;
    };
    if (lines->hidden.size() * lines->visible.size() < 2000000) {
        std::vector<Poly> kept;
        for (Poly& line : lines->hidden) {
            const SheetPoint mid{(line.front()[0] + line.back()[0]) / 2, (line.front()[1] + line.back()[1]) / 2};
            if (!(liesOnVisible(line.front()) && liesOnVisible(line.back()) && liesOnVisible(line[line.size() / 2]) && liesOnVisible(mid)))
                kept.push_back(std::move(line));
        }
        lines->hidden = std::move(kept);
    }
    // Round holes and bosses seen end on get centre marks.
    std::set<std::string> seen;
    for (TopExp_Explorer ex(all, TopAbs_EDGE); ex.More(); ex.Next()) {
        BRepAdaptor_Curve curve(TopoDS::Edge(ex.Current()));
        if (curve.GetType() != GeomAbs_Circle)
            continue;
        const gp_Circ circle = curve.Circle();
        if (!circle.Axis().Direction().IsParallel(gp_Dir(f.v), 1e-4))
            continue;
        const SheetPoint c = toFrame(circle.Location());
        char mark[96];
        std::snprintf(mark, sizeof mark, "%.3f,%.3f", c[0], c[1]);
        if (!seen.insert(mark).second)
            continue;
        const double r = circle.Radius() * 1.2;
        lines->marks.push_back({{c[0] - r, c[1]}, {c[0] + r, c[1]}});
        lines->marks.push_back({{c[0], c[1] - r}, {c[0], c[1] + r}});
    }
    std::lock_guard lock(cache.mutex);
    if (cache.entries.size() >= 256) {
        cache.entries.erase(cache.order.front());
        cache.order.erase(cache.order.begin());
    }
    cache.entries[text] = {shapes, lines};
    cache.order.push_back(text);
    return lines;
}

struct ViewResult {
    Json spec;
    Frame frame;
    std::vector<Poly> visible, hidden, tangent, hatch, marks;
    std::vector<Poly> threads, threadsHidden;   // cosmetic threads, drawn as the standards have them
    SheetPoint at{};
    double scale = 1;
    SheetPoint center{};   // the uv at `at`
    double lo[2] = {1e300, 1e300}, hi[2] = {-1e300, -1e300};
    bool ok = false;

    SheetPoint toSheet(const SheetPoint& p) const { return {at[0] + (p[0] - center[0]) * scale, at[1] + (p[1] - center[1]) * scale}; }
    void takeBounds()
    {
        for (const auto* set : {&visible, &hidden, &tangent})
            for (const Poly& line : *set)
                for (const SheetPoint& p : line) {
                    lo[0] = std::min(lo[0], p[0]);
                    lo[1] = std::min(lo[1], p[1]);
                    hi[0] = std::max(hi[0], p[0]);
                    hi[1] = std::max(hi[1], p[1]);
                }
    }
    bool hasBounds() const { return lo[0] <= hi[0]; }
    std::array<double, 4> sheetBounds() const
    {
        if (!hasBounds())
            return {at[0], at[1], at[0], at[1]};
        const SheetPoint a = toSheet({lo[0], lo[1]}), b = toSheet({hi[0], hi[1]});
        return {a[0], a[1], b[0], b[1]};
    }
};

void sheetSize(const Json& sheet, double& w, double& h)
{
    w = 420;
    h = 297;
    if (sheet.contains("size") && sheet["size"].is_array()) {
        w = sheet["size"].at(0).get<double>();
        h = sheet["size"].at(1).get<double>();
    } else {
        static const std::map<std::string, std::pair<double, double>> sizes = {
            {"A0", {1189, 841}}, {"A1", {841, 594}}, {"A2", {594, 420}}, {"A3", {420, 297}}, {"A4", {297, 210}},
            {"ANSI A", {279.4, 215.9}}, {"ANSI B", {431.8, 279.4}}, {"ANSI C", {558.8, 431.8}}, {"ANSI D", {863.6, 558.8}}, {"ANSI E", {1117.6, 863.6}},
            {"Letter", {279.4, 215.9}}, {"Tabloid", {431.8, 279.4}}};
        const std::string name = sheet.value("size", std::string("A3"));
        const auto it = sizes.find(name);
        if (it == sizes.end())
            throw std::runtime_error("'size': A0 to A4, ANSI A to E, Letter, Tabloid or [w, h] (got '" + name + "')");
        w = it->second.first;
        h = it->second.second;
    }
    if (sheet.value("orientation", std::string("landscape")) == "portrait")
        std::swap(w, h);
}

std::string numberText(double value, int decimals)
{
    char text[64];
    if (decimals >= 0) {
        std::snprintf(text, sizeof text, "%.*f", decimals, value);
        return text;
    }
    // The fewest that say it, to two places.
    std::snprintf(text, sizeof text, "%.2f", value);
    std::string s = text;
    if (s.find('.') != std::string::npos) {
        while (s.back() == '0')
            s.pop_back();
        if (s.back() == '.')
            s.pop_back();
    }
    return s;
}

std::string scaleText(double scale)
{
    if (scale <= 0)
        return "-";
    char text[64];
    if (scale >= 1)
        std::snprintf(text, sizeof text, "%g:1", scale);
    else
        std::snprintf(text, sizeof text, "1:%g", 1 / scale);
    return text;
}

class Builder {
public:
    Builder(const RegenResult& r, const Json& sheet) : m_r(r), m_sheet(sheet) { sheetSize(sheet, m_g.width, m_g.height); }

    SheetGeometry run()
    {
        m_g.scale = sheetScale();
        frameAndTitle();
        collectViews();
        for (auto& v : m_views)
            if (v.ok)
                drawView(v);
        int dimension = 0;
        for (const Json& d : m_sheet.value("dimensions", Json::array()))
            drawDimension(d, dimension++);
        for (const Json& n : m_sheet.value("notes", Json::array()))
            text(SheetLayer::Note, {n.at("at").at(0).get<double>(), n.at("at").at(1).get<double>()}, n.value("text", std::string()), n.value("height", 3.5), 0, 0);
        for (const Json& b : m_sheet.value("balloons", Json::array()))
            drawBalloon(b);
        if (m_sheet.contains("bom") && m_sheet["bom"].is_object())
            drawBom(m_sheet["bom"]);
        return std::move(m_g);
    }

private:
    const RegenResult& m_r;
    const Json& m_sheet;
    SheetGeometry m_g;
    std::vector<ViewResult> m_views;

    void stroke(SheetLayer layer, Poly points, bool closed = false, bool filled = false)
    {
        SheetStroke s;
        s.layer = layer;
        s.closed = closed;
        s.filled = filled;
        s.points = std::move(points);
        m_g.strokes.push_back(std::move(s));
    }

    void text(SheetLayer layer, SheetPoint at, std::string value, double height, int anchor, double angle = 0)
    {
        SheetText t;
        t.layer = layer;
        t.at = at;
        t.height = height;
        t.anchor = anchor;
        t.angle = angle;
        t.text = std::move(value);
        m_g.texts.push_back(std::move(t));
    }

    // Cosmetic threads, as drawings have them: seen side on, two thin lines along it (a bolt's at its minor diameter, a nut's dashed at its
    // major, solid in a section); seen end on, three quarters of a thin circle. At any other angle, nothing.
    void threadLines(ViewResult& v, const Json& spec, const gp_Pln* section, bool showHidden)
    {
        if (!m_r.finalState)
            return;
        const auto threads = threadFaces(*m_r.finalState);
        if (threads.empty())
            return;
        std::set<std::string> only;
        if (spec.contains("bodies") && spec["bodies"].is_array())
            for (const Json& b : spec["bodies"])
                only.insert(b.get<std::string>());
        const Frame& f = v.frame;
        const auto toFrame = [&](const gp_Pnt& p) { return SheetPoint{dotPoint(p, f.r), dotPoint(p, f.u)}; };
        // In a section, only what's left of the model: behind the plane, seen from the viewer.
        const auto kept = [&](const gp_Pnt& p) { return !section || gp_Vec(section->Location(), p).Dot(f.v) <= 1e-6; };
        for (const InterferenceItem& item : interferenceItems(m_r, nullptr)) {
            if (!only.empty() && !only.count(item.body))
                continue;
            const Body* body = m_r.finalState->body(item.body);
            if (!body)
                continue;
            const gp_Trsf place = item.shape.Location().Transformation() * body->shape.Location().Transformation().Inverted();
            for (const ThreadFace& raw : threads) {
                if (raw.body != item.body)
                    continue;
                const ThreadFace t = transformed(raw, place);
                const double nominal = raw.thread < m_r.finalState->threads.size() ? m_r.finalState->threads[raw.thread].diameter : 2 * raw.radius;
                const double r = drawnThreadRadius(t, nominal);
                const gp_Pnt o(t.origin[0], t.origin[1], t.origin[2]);
                const gp_Vec axis(t.direction[0], t.direction[1], t.direction[2]);
                const double along = std::abs(axis.Dot(f.v));
                auto& into = t.internal && !section ? v.threadsHidden : v.threads;
                if (t.internal && !section && !showHidden)
                    continue;
                if (along > 1 - 1e-6) {
                    // End on: the end nearer the viewer is the one seen.
                    const gp_Pnt a = o.Translated(axis * t.start), b = o.Translated(axis * t.end);
                    const gp_Pnt near = gp_Vec(a.XYZ()).Dot(f.v) > gp_Vec(b.XYZ()).Dot(f.v) ? a : b;
                    if (!kept(near))
                        continue;
                    const SheetPoint c = toFrame(near);
                    Poly arc;
                    for (int i = 0; i <= 54; ++i) {
                        const double angle = kPi / 2 + i * (1.5 * kPi) / 54;
                        arc.push_back({c[0] + r * std::cos(angle), c[1] + r * std::sin(angle)});
                    }
                    into.push_back(std::move(arc));
                } else if (along < 1e-6) {
                    const gp_Vec across = axis.Crossed(f.v).Normalized() * r;
                    for (const double side : {-1.0, 1.0}) {
                        const gp_Pnt a = o.Translated(axis * t.start + across * side), b = o.Translated(axis * t.end + across * side);
                        const gp_Pnt mid((a.XYZ() + b.XYZ()) / 2);
                        if (kept(mid))
                            into.push_back({toFrame(a), toFrame(b)});
                    }
                }
            }
        }
    }

    std::vector<TopoDS_Shape> shapesFor(const Json& view)
    {
        std::vector<TopoDS_Shape> out;
        std::set<std::string> only;
        if (view.contains("bodies") && view["bodies"].is_array())
            for (const Json& b : view["bodies"])
                only.insert(b.get<std::string>());
        bool meshes = false;
        for (const InterferenceItem& item : interferenceItems(m_r, nullptr)) {
            if (!only.empty() && !only.count(item.body))
                continue;
            if (cc::kernel::isMeshShape(item.shape)) {
                meshes = true;
                continue;
            }
            out.push_back(item.shape);
        }
        if (meshes)
            warnOnce("mesh bodies don't appear in drawing views");
        return out;
    }

    void warnOnce(const std::string& message)
    {
        if (std::find(m_g.warnings.begin(), m_g.warnings.end(), message) == m_g.warnings.end())
            m_g.warnings.push_back(message);
    }

    double sheetScale()
    {
        if (m_sheet.contains("scale") && m_sheet["scale"].is_number())
            return m_sheet["scale"].get<double>();
        Bnd_Box box;
        for (const InterferenceItem& item : interferenceItems(m_r, nullptr))
            if (!cc::kernel::isMeshShape(item.shape))
                BRepBndLib::Add(item.shape, box);
        if (box.IsVoid())
            return 1;
        const gp_XYZ size = box.CornerMax().XYZ() - box.CornerMin().XYZ();
        const double biggest = std::max({size.X(), size.Y(), size.Z(), 1e-6});
        const double room = std::min(m_g.width * 0.33, m_g.height * 0.42);
        // And the usual three views fit: front and right side by side in two thirds of the width, front and top one
        // above the other under the title block's height (a part as deep as it is wide doesn't run off the top).
        const double sx = std::max(size.X(), 1e-6), sy = std::max(size.Y(), 1e-6), sz = std::max(size.Z(), 1e-6);
        const auto threeViews = [&](double s) {
            return (sx + sy) * s + 18 <= m_g.width * 0.65 && (sz + sy) * s + 18 <= m_g.height - 20 - 40;
        };
        for (double s : {50.0, 20.0, 10.0, 5.0, 2.0, 1.0, 0.5, 0.2, 0.1, 0.05, 0.02, 0.01, 0.005, 0.002, 0.001})
            if (biggest * s <= room && threeViews(s))
                return s;
        return 0.0005;
    }

    void frameAndTitle()
    {
        const double m = 10, W = m_g.width, H = m_g.height;
        stroke(SheetLayer::Frame, {{m, m}, {W - m, m}, {W - m, H - m}, {m, H - m}}, true);
        const Json title = m_sheet.value("title", Json::object());
        const double bw = std::min(170.0, W - 2 * m), bh = 32, x = W - m - bw, y = m;
        stroke(SheetLayer::Frame, {{x, y}, {x + bw, y}, {x + bw, y + bh}, {x, y + bh}}, true);
        stroke(SheetLayer::Dimension, {{x, y + 16}, {x + bw, y + 16}});
        stroke(SheetLayer::Dimension, {{x, y + 8}, {x + bw, y + 8}});
        for (double c : {0.5, 0.75})
            stroke(SheetLayer::Dimension, {{x + bw * c, y}, {x + bw * c, y + 16}});
        const auto field = [&](const char* key, const std::string& fallback = {}) { return title.value(key, fallback); };
        const auto cell = [&](double cx, double cy, const char* label, const std::string& value, double height = 3) {
            text(SheetLayer::Note, {cx + 1.5, cy + 5.2}, label, 1.8, 0);
            text(SheetLayer::Note, {cx + 1.5, cy + 1.2}, value, height, 0);
        };
        const std::string name = m_r.definition ? m_r.definition->name : std::string();
        text(SheetLayer::Note, {x + 2, y + 21}, field("title", name), 5, 0);
        if (const std::string company = field("company"); !company.empty())
            text(SheetLayer::Note, {x + bw - 2, y + 21}, company, 3, 2);
        cell(x, y + 8, "DRAWN", field("author"));
        cell(x + bw * 0.5, y + 8, "DATE", field("date"));
        cell(x + bw * 0.75, y + 8, "REV", field("revision"));
        cell(x, y, "NUMBER", field("number"));
        cell(x + bw * 0.5, y, "SCALE", scaleText(m_g.scale));
        cell(x + bw * 0.75, y, "MATERIAL", field("material"));
    }

    ViewResult* find(const std::string& id)
    {
        for (ViewResult& v : m_views)
            if (v.spec.value("id", std::string()) == id)
                return &v;
        return nullptr;
    }

    void collectViews()
    {
        // In an order where parents come first, whatever order they're listed in.
        std::vector<Json> pending;
        for (const Json& v : m_sheet.value("views", Json::array()))
            pending.push_back(v);
        for (bool progress = true; progress && !pending.empty();) {
            progress = false;
            for (size_t i = 0; i < pending.size(); ++i) {
                const std::string parent = pending[i].value("parent", std::string());
                if (!parent.empty() && !find(parent))
                    continue;
                ViewResult result;
                result.spec = pending[i];
                try {
                    build(result);
                } catch (const std::exception& e) {
                    warnOnce("view " + pending[i].value("id", std::string("?")) + ": " + e.what());
                } catch (const Standard_Failure& e) {
                    warnOnce("view " + pending[i].value("id", std::string("?")) + ": " + (e.GetMessageString() ? e.GetMessageString() : "failed"));
                }
                m_views.push_back(std::move(result));
                keepOnSheet();   // as each comes, so a later view placed for you sees where the others ended up
                pending.erase(pending.begin() + long(i));
                progress = true;
                break;
            }
        }
        for (const Json& v : pending)
            warnOnce("view " + v.value("id", std::string("?")) + ": its parent '" + v.value("parent", std::string()) + "' isn't on the sheet");
        for (const ViewResult& v : m_views) {
            if (!v.ok)
                continue;
            const auto b = v.sheetBounds();
            m_g.views.push_back({{"id", v.spec.value("id", std::string())}, {"bounds", {b[0], b[1], b[2], b[3]}}, {"scale", v.scale},
                                 {"r", {v.frame.r.X(), v.frame.r.Y(), v.frame.r.Z()}}, {"u", {v.frame.u.X(), v.frame.u.Y(), v.frame.u.Z()}},
                                 {"v", {v.frame.v.X(), v.frame.v.Y(), v.frame.v.Z()}}, {"center", {v.center[0], v.center[1]}}, {"at", {v.at[0], v.at[1]}},
                                 {"lines", v.visible.size() + v.hidden.size() + v.tangent.size()}});
        }
    }

    void build(ViewResult& v)
    {
        const Json& spec = v.spec;
        const std::string type = spec.value("type", std::string("base"));
        ViewResult* parent = spec.contains("parent") ? find(spec["parent"].get<std::string>()) : nullptr;
        if (type != "base" && (!parent || !parent->ok))
            throw std::runtime_error("its parent isn't there");
        const bool first = m_sheet.value("projection", std::string("third")) == "first";
        const std::vector<TopoDS_Shape> shapes = shapesFor(spec);
        if (shapes.empty())
            throw std::runtime_error("there's nothing to draw");
        v.scale = spec.contains("scale") && spec["scale"].is_number() ? spec["scale"].get<double>() : parent ? parent->scale : m_g.scale;
        if (v.scale <= 0)
            throw std::runtime_error("'scale' must be above zero");
        std::shared_ptr<const ViewLines> lines;
        const gp_Pln* section = nullptr;
        gp_Pln plane;
        if (type == "base") {
            const Json& d = spec.contains("direction") ? spec["direction"] : Json("front");
            v.frame = d.is_string() ? namedFrame(d.get<std::string>()) : frameFromView(vec3(d.at("view")), d.contains("up") ? vec3(d["up"]) : gp_Vec(0, 0, 1));
        } else if (type == "projected") {
            const std::string side = spec.value("side", std::string("right"));
            const Frame& p = parent->frame;
            const double flip = first ? -1 : 1;
            if (side == "right")
                v.frame = frameFromView(p.r * flip, p.u);
            else if (side == "left")
                v.frame = frameFromView(p.r * -flip, p.u);
            else if (side == "top")
                v.frame = frameFromView(p.u * flip, p.v * -flip);
            else if (side == "bottom")
                v.frame = frameFromView(p.u * -flip, p.v * flip);
            else
                throw std::runtime_error("'side': right, left, top or bottom");
        } else if (type == "section") {
            const Json& line = spec.at("line");
            const gp_Vec a = parent->frame.r * line.at(0).at(0).get<double>() + parent->frame.u * line.at(0).at(1).get<double>();
            const gp_Vec b = parent->frame.r * line.at(1).at(0).get<double>() + parent->frame.u * line.at(1).at(1).get<double>();
            gp_Vec along = b - a;
            if (along.Magnitude() < 1e-9)
                throw std::runtime_error("a section line has two different ends");
            along.Normalize();
            gp_Vec n = along.Crossed(parent->frame.v);
            if (spec.value("flip", false))
                n = -n;
            const gp_Vec up = std::abs(n.Dot(parent->frame.u)) > 0.999 ? parent->frame.v * (n.Dot(parent->frame.u) > 0 ? -1.0 : 1.0) : parent->frame.u;
            v.frame = frameFromView(n, up);
            plane = gp_Pln(gp_Pnt(a.XYZ()), gp_Dir(n));
            section = &plane;
        } else if (type != "detail") {
            throw std::runtime_error("'type': base, projected, section or detail");
        }
        const double hatch = 2.5 / v.scale;
        if (type == "detail") {
            v.frame = parent->frame;
            const SheetPoint c{spec.at("center").at(0).get<double>(), spec.at("center").at(1).get<double>()};
            const double radius = spec.at("radius").get<double>();
            if (radius <= 0)
                throw std::runtime_error("'radius' must be above zero");
            if (!spec.contains("scale"))
                v.scale = parent->scale * 2;
            const auto crop = [&](const std::vector<Poly>& from, std::vector<Poly>& to) { cropToCircle(from, c, radius, to); };
            crop(parent->visible, v.visible);
            crop(parent->hidden, v.hidden);
            crop(parent->tangent, v.tangent);
            crop(parent->hatch, v.hatch);
            crop(parent->marks, v.marks);
            crop(parent->threads, v.threads);
            crop(parent->threadsHidden, v.threadsHidden);
            v.lo[0] = c[0] - radius;
            v.lo[1] = c[1] - radius;
            v.hi[0] = c[0] + radius;
            v.hi[1] = c[1] + radius;
        } else {
            lines = viewLines(shapes, v.frame, section, hatch, m_g.warnings);
            const bool iso = type == "base" && spec.contains("direction") && spec["direction"].is_string() && spec["direction"] == "iso";
            v.visible = lines->visible;
            if (spec.value("hidden", !iso && type != "section"))
                v.hidden = lines->hidden;
            if (spec.value("tangent", true))
                v.tangent = lines->tangent;
            v.hatch = lines->hatch;
            if (spec.value("center_marks", !iso && type != "section"))
                v.marks = lines->marks;
            if (!iso)
                threadLines(v, spec, section, spec.value("hidden", type != "section"));
            v.takeBounds();
        }
        if (!v.hasBounds())
            throw std::runtime_error("it has no lines");
        v.center = {(v.lo[0] + v.hi[0]) / 2, (v.lo[1] + v.hi[1]) / 2};
        place(v, parent);
        v.ok = true;
    }

    // Where a w x h view's centre can go with nothing under it (views placed so far, the title block, the parts list when
    // the sheet has one), searching rows from the top of the frame down and each row left to right; none: nullopt.
    std::optional<SheetPoint> freeSpot(double w, double h) const
    {
        const double frame = 10, margin = 12, W = m_g.width, H = m_g.height;
        std::vector<std::array<double, 4>> taken;
        for (const ViewResult& other : m_views)
            if (other.ok)
                taken.push_back(other.sheetBounds());
        taken.push_back({W - frame - std::min(170.0, W - 2 * frame), frame, W - frame, frame + 32});   // the title block
        if (m_sheet.contains("bom") && m_sheet["bom"].is_object() && !(m_sheet["bom"].contains("at") && m_sheet["bom"]["at"].is_array())) {
            const double rows = double(billOfMaterials(m_r).size() + 1);
            taken.push_back({W - frame - 152, H - frame - rows * 6.5, W - frame, H - frame});
        }
        const double x0 = frame + 5 + w / 2, x1 = W - frame - 5 - w / 2, y1 = H - frame - 5 - h / 2, y0 = frame + 5 + h / 2;
        // Nowhere clear (too big for what's left): where it covers least of the others.
        std::optional<SheetPoint> least;
        double leastArea = 1e300;
        for (double y = y1; y >= y0; y -= 5)
            for (double x = x0; x <= x1; x += 5) {
                double covered = 0;
                for (const auto& b : taken) {
                    const double ox = std::min(x + w / 2 + margin, b[2]) - std::max(x - w / 2 - margin, b[0]);
                    const double oy = std::min(y + h / 2 + margin, b[3]) - std::max(y - h / 2 - margin, b[1]);
                    if (ox > 0 && oy > 0)
                        covered += ox * oy;
                }
                if (covered <= 0)
                    return SheetPoint{x, y};
                if (covered < leastArea) {
                    leastArea = covered;
                    least = SheetPoint{x, y};
                }
            }
        return least;
    }

    // A base view placed for you with the views taken from it (projected in line, sections, details): if together
    // they run off the frame (a top view above a tall front), the group moves back on, all of it alike, so the
    // projections stay in line. Groups whose base view was placed by hand stay where they were put.
    void keepOnSheet()
    {
        const double frame = 10 + 5, W = m_g.width, H = m_g.height;
        const auto rootOf = [&](const ViewResult& v) {
            const ViewResult* r = &v;
            for (int guard = 0; guard < 64; ++guard) {
                const std::string parent = r->spec.value("parent", std::string());
                const ViewResult* p = parent.empty() ? nullptr : find(parent);
                if (!p)
                    break;
                r = p;
            }
            return r;
        };
        for (ViewResult& base : m_views) {
            if (!base.ok || base.spec.contains("parent") || (base.spec.contains("at") && base.spec["at"].is_array()))
                continue;
            std::array<double, 4> box{1e300, 1e300, -1e300, -1e300};
            std::vector<ViewResult*> group;
            bool byHand = false;   // a view of the group placed by hand (along its line, a section put somewhere)
            for (ViewResult& v : m_views)
                if (v.ok && rootOf(v) == &base) {
                    byHand = byHand || (v.spec.contains("at") && v.spec["at"].is_array());
                    group.push_back(&v);
                    const auto b = v.sheetBounds();
                    box = {std::min(box[0], b[0]), std::min(box[1], b[1]), std::max(box[2], b[2]), std::max(box[3], b[3])};
                }
            if (byHand)
                continue;
            const auto shift = [](double lo, double hi, double min, double max) {
                if (hi - lo > max - min)
                    return (min + max) / 2 - (lo + hi) / 2;
                return lo < min ? min - lo : hi > max ? max - hi : 0.0;
            };
            const double dx = shift(box[0], box[2], frame, W - frame), dy = shift(box[1], box[3], frame, H - frame);
            if (std::abs(dx) < 1e-9 && std::abs(dy) < 1e-9)
                continue;
            for (ViewResult* v : group)
                v->at = {v->at[0] + dx, v->at[1] + dy};
        }
    }

    void place(ViewResult& v, const ViewResult* parent)
    {
        const double w = (v.hi[0] - v.lo[0]) * v.scale, h = (v.hi[1] - v.lo[1]) * v.scale;
        const Json& spec = v.spec;
        const bool given = spec.contains("at") && spec["at"].is_array();
        const SheetPoint at = given ? SheetPoint{spec["at"].at(0).get<double>(), spec["at"].at(1).get<double>()} : SheetPoint{0, 0};
        const std::string type = spec.value("type", std::string("base"));
        const double gap = 18;
        if (type == "projected" && parent) {
            const std::string side = spec.value("side", std::string("right"));
            const double pw = (parent->hi[0] - parent->lo[0]) * parent->scale, ph = (parent->hi[1] - parent->lo[1]) * parent->scale;
            // Stays in line with its parent, as a projected view must; only the other way can be moved.
            if (side == "right" || side == "left") {
                const double sign = side == "right" ? 1 : -1;
                v.at = {given ? at[0] : parent->at[0] + sign * (pw / 2 + gap + w / 2), parent->at[1]};
            } else {
                const double sign = side == "top" ? 1 : -1;
                v.at = {parent->at[0], given ? at[1] : parent->at[1] + sign * (ph / 2 + gap + h / 2)};
            }
            return;
        }
        if (given) {
            v.at = at;
            return;
        }
        if (type == "base") {
            // The first in the upper left, with room below and beside it for its projections; another in the first free
            // place, reading the sheet from the top left, clear of the views, the title block and the parts list.
            const int nth = int(m_views.size());
            v.at = {std::max(15 + w / 2, m_g.width * 0.3), std::max(m_g.height * 0.62, 50 + h / 2)};
            if (nth > 0)
                if (const auto spot = freeSpot(w, h))
                    v.at = *spot;
            return;
        }
        if (parent) {
            const double pw = (parent->hi[0] - parent->lo[0]) * parent->scale;
            const double ph = (parent->hi[1] - parent->lo[1]) * parent->scale;
            if (type == "section")
                v.at = {parent->at[0] + pw / 2 + gap + w / 2, parent->at[1]};
            else
                v.at = {parent->at[0] + pw / 2 + gap + w / 2, parent->at[1] - ph / 2 - gap - h / 2};
            // Not on top of what's there: down the sheet, then over a column.
            const double margin = 12, floor = 12 + 32;
            for (int attempt = 0; attempt < 64; ++attempt) {
                const ViewResult* hit = nullptr;
                for (const ViewResult& other : m_views) {
                    if (!other.ok)
                        continue;
                    const auto b = other.sheetBounds();
                    if (v.at[0] + w / 2 + margin > b[0] && v.at[0] - w / 2 - margin < b[2] && v.at[1] + h / 2 + margin > b[1] && v.at[1] - h / 2 - margin < b[3]) {
                        hit = &other;
                        break;
                    }
                }
                if (!hit)
                    break;
                const auto b = hit->sheetBounds();
                const double below = b[1] - gap - h / 2;
                if (below - h / 2 >= floor) {
                    v.at[1] = below;
                } else {
                    v.at[0] = b[2] + gap + w / 2;
                    v.at[1] = std::max(parent->at[1], floor + h / 2);
                }
            }
        }
    }

    static void cropToCircle(const std::vector<Poly>& from, const SheetPoint& c, double r, std::vector<Poly>& to)
    {
        for (const Poly& line : from) {
            Poly run;
            for (size_t i = 0; i + 1 < line.size(); ++i) {
                const double ax = line[i][0] - c[0], ay = line[i][1] - c[1], dx = line[i + 1][0] - line[i][0], dy = line[i + 1][1] - line[i][1];
                const double A = dx * dx + dy * dy, B = 2 * (ax * dx + ay * dy), C = ax * ax + ay * ay - r * r;
                double t0 = 0, t1 = 1;
                bool inside;
                if (A < 1e-24) {
                    inside = C <= 0;
                } else {
                    const double disc = B * B - 4 * A * C;
                    if (disc <= 0) {
                        inside = false;
                    } else {
                        const double root = std::sqrt(disc);
                        t0 = std::max(0.0, (-B - root) / (2 * A));
                        t1 = std::min(1.0, (-B + root) / (2 * A));
                        inside = t0 < t1;
                    }
                }
                if (!inside) {
                    if (run.size() >= 2)
                        to.push_back(run);
                    run.clear();
                    continue;
                }
                const SheetPoint p0{line[i][0] + dx * t0, line[i][1] + dy * t0}, p1{line[i][0] + dx * t1, line[i][1] + dy * t1};
                if (run.empty())
                    run.push_back(p0);
                run.push_back(p1);
                if (t1 < 1) {
                    if (run.size() >= 2)
                        to.push_back(run);
                    run.clear();
                }
            }
            if (run.size() >= 2)
                to.push_back(run);
        }
    }

    void drawPolys(const ViewResult& v, const std::vector<Poly>& lines, SheetLayer layer)
    {
        for (const Poly& line : lines) {
            Poly out;
            out.reserve(line.size());
            for (const SheetPoint& p : line)
                out.push_back(v.toSheet(p));
            stroke(layer, std::move(out));
        }
    }

    void circleOn(const SheetPoint& c, double r, SheetLayer layer)
    {
        Poly loop;
        for (int i = 0; i < 72; ++i)
            loop.push_back({c[0] + r * std::cos(i * 2 * kPi / 72), c[1] + r * std::sin(i * 2 * kPi / 72)});
        stroke(layer, std::move(loop), true);
    }

    void drawView(const ViewResult& v)
    {
        drawPolys(v, v.hatch, SheetLayer::Hatch);
        drawPolys(v, v.hidden, SheetLayer::Hidden);
        drawPolys(v, v.tangent, SheetLayer::Tangent);
        drawPolys(v, v.threadsHidden, SheetLayer::Hidden);
        drawPolys(v, v.threads, SheetLayer::Tangent);
        drawPolys(v, v.visible, SheetLayer::Visible);
        drawPolys(v, v.marks, SheetLayer::Center);
        const std::string type = v.spec.value("type", std::string("base"));
        const auto b = v.sheetBounds();
        if (type == "section") {
            const std::string label = v.spec.value("label", std::string("A"));
            text(SheetLayer::Note, {(b[0] + b[2]) / 2, b[1] - 8}, "SECTION " + label + "-" + label, 3.5, 1);
            if (const ViewResult* parent = parentOf(v)) {
                const Json& line = v.spec.at("line");
                const SheetPoint a = parent->toSheet({line[0][0].get<double>(), line[0][1].get<double>()});
                const SheetPoint c = parent->toSheet({line[1][0].get<double>(), line[1][1].get<double>()});
                stroke(SheetLayer::Center, {a, c});
                // Arrows the way it's looked at: against where the cut-away part was.
                const double nx = -v.frame.v.Dot(parent->frame.r), ny = -v.frame.v.Dot(parent->frame.u);
                for (const SheetPoint& e : {a, c}) {
                    const SheetPoint tip{e[0] + nx * 7, e[1] + ny * 7};
                    stroke(SheetLayer::Dimension, {e, tip});
                    arrowHead(tip, {nx, ny});
                    text(SheetLayer::Note, {e[0] + nx * 11, e[1] + ny * 11 - 1.75}, label, 3.5, 1);
                }
            }
        } else if (type == "detail") {
            const std::string label = v.spec.value("label", std::string("B"));
            const double r = v.spec.at("radius").get<double>();
            circleOn(v.at, r * v.scale, SheetLayer::Dimension);
            text(SheetLayer::Note, {v.at[0], b[1] - 8}, "DETAIL " + label + "  " + scaleText(v.scale), 3.5, 1);
            if (const ViewResult* parent = parentOf(v)) {
                const SheetPoint c{v.spec.at("center").at(0).get<double>(), v.spec.at("center").at(1).get<double>()};
                const SheetPoint at = parent->toSheet(c);
                circleOn(at, r * parent->scale, SheetLayer::Dimension);
                text(SheetLayer::Note, {at[0] + r * parent->scale * 0.75 + 1, at[1] + r * parent->scale * 0.75 + 1}, label, 3.5, 0);
            }
        } else if (v.spec.contains("scale") && v.spec["scale"].is_number() && std::abs(v.scale - m_g.scale) > 1e-9) {
            text(SheetLayer::Note, {(b[0] + b[2]) / 2, b[1] - 6}, "SCALE " + scaleText(v.scale), 2.5, 1);
        }
    }

    const ViewResult* parentOf(const ViewResult& v)
    {
        return v.spec.contains("parent") ? find(v.spec["parent"].get<std::string>()) : nullptr;
    }

    void arrowHead(const SheetPoint& tip, SheetPoint dir)
    {
        const double n = std::hypot(dir[0], dir[1]);
        if (n < 1e-9)
            return;
        dir = {dir[0] / n, dir[1] / n};
        const double L = 3, W = 0.7;
        stroke(SheetLayer::Dimension, {tip, {tip[0] - dir[0] * L - dir[1] * W, tip[1] - dir[1] * L + dir[0] * W}, {tip[0] - dir[0] * L + dir[1] * W, tip[1] - dir[1] * L - dir[0] * W}}, true, true);
    }

    // ---- Dimensions

    struct Anchor {
        bool ok = false;
        bool circle = false, line = false;
        SheetPoint a{}, b{}, center{};
        double radius = 0;
        std::string body;   // what it's on (a reference's)
    };

    Anchor anchorOf(const Json& j, const ViewResult& v)
    {
        Anchor out;
        if (j.contains("uv")) {
            out.a = {j["uv"].at(0).get<double>(), j["uv"].at(1).get<double>()};
            out.ok = true;
            return out;
        }
        const auto fallback = [&] {
            if (j.contains("p")) {
                out.a = uvOf(gp_Pnt(j["p"].at(0).get<double>(), j["p"].at(1).get<double>(), j["p"].at(2).get<double>()), v.frame);
                out.ok = true;
            }
        };
        if (!j.contains("ref") || !m_r.finalState) {
            fallback();
            return out;
        }
        const Resolved res = resolveReference(*m_r.finalState, j["ref"]);
        const Body* body = res.ok() ? m_r.finalState->body(res.body) : nullptr;
        if (!body) {
            warnOnce("a dimension's reference is lost: drawn where it was");
            fallback();
            return out;
        }
        out.body = body->id;
        // On an occurrence: where that occurrence puts it.
        gp_Trsf place;
        if (const std::string occ = j["ref"].value("occurrence", std::string()); !occ.empty() && m_r.assembly) {
            const int i = m_r.assembly->instanceOf(occ);
            if (i < 0) {
                warnOnce("a dimension is on an occurrence that isn't there: drawn where its component has it");
            } else {
                const cc::assembly::Xform& x = m_r.assembly->poses[size_t(i)];
                place.SetValues(x.r(0, 0), x.r(0, 1), x.r(0, 2), x.p[0], x.r(1, 0), x.r(1, 1), x.r(1, 2), x.p[1], x.r(2, 0), x.r(2, 1), x.r(2, 2), x.p[2]);
            }
        }
        const auto topo = body->topology();
        if (res.kind == RefKind::Vertex) {
            const gp_Pnt p = BRep_Tool::Pnt(TopoDS::Vertex(topo->vertices(res.topo.front() + 1))).Transformed(place);
            out.a = uvOf(p, v.frame);
            out.ok = true;
            return out;
        }
        if (res.kind == RefKind::Edge) {
            BRepAdaptor_Curve curve(TopoDS::Edge(topo->edges(res.topo.front() + 1)));
            if (curve.GetType() == GeomAbs_Circle) {
                const gp_Circ c = curve.Circle().Transformed(place);
                out.circle = true;
                out.center = uvOf(c.Location(), v.frame);
                out.a = out.center;
                out.radius = c.Radius();
                out.ok = true;
                return out;
            }
            const gp_Pnt p0 = curve.Value(curve.FirstParameter()).Transformed(place), p1 = curve.Value(curve.LastParameter()).Transformed(place);
            out.line = true;
            out.a = uvOf(p0, v.frame);
            out.b = uvOf(p1, v.frame);
            if (j.contains("end") && j["end"].is_number() && j["end"].get<int>() == 1)
                out.a = out.b;
            out.ok = true;
            return out;
        }
        fallback();
        return out;
    }

    std::string valueText(const Json& d, double value, const std::string& prefix = {})
    {
        if (d.contains("text") && d["text"].is_string())
            return d["text"].get<std::string>();
        std::string s = prefix + numberText(value, d.value("decimals", -1));
        if (d.contains("tolerance") && d["tolerance"].is_string())
            s += " " + d["tolerance"].get<std::string>();
        return s;
    }

    void drawDimension(const Json& d, int index)
    {
        ViewResult* v = find(d.value("view", std::string()));
        if (!v || !v->ok) {
            warnOnce("a dimension is on a view that isn't there");
            return;
        }
        const std::string type = d.value("type", std::string("linear"));
        const double offset = d.value("offset", 10.0);
        double value = 0;
        std::string shown;
        if (type == "overall") {
            const std::string orient = d.value("orient", std::string("horizontal"));
            const SheetPoint a{v->lo[0], v->lo[1]};
            const SheetPoint b = orient == "horizontal" ? SheetPoint{v->hi[0], v->lo[1]} : SheetPoint{v->lo[0], v->hi[1]};
            value = orient == "horizontal" ? v->hi[0] - v->lo[0] : v->hi[1] - v->lo[1];
            shown = valueText(d, value);
            // Below it and to its left: where they're usually looked for.
            linear(v->toSheet(a), v->toSheet(b), orient, orient == "horizontal" ? -std::abs(offset) : std::abs(offset), shown, nullptr);
        } else if (type == "linear") {
            const Anchor a = anchorOf(d.at("a"), *v);
            if (!a.ok) {
                warnOnce("a dimension has no anchor");
                return;
            }
            SheetPoint p = a.a, q = a.b;
            if (d.contains("b")) {
                const Anchor b = anchorOf(d["b"], *v);
                if (!b.ok) {
                    warnOnce("a dimension has no second anchor");
                    return;
                }
                q = b.a;
            } else if (!a.line) {
                warnOnce("a linear dimension needs two points, or an edge");
                return;
            }
            const std::string orient = d.value("orient", std::string("aligned"));
            value = orient == "horizontal" ? std::abs(q[0] - p[0]) : orient == "vertical" ? std::abs(q[1] - p[1]) : std::hypot(q[0] - p[0], q[1] - p[1]);
            shown = valueText(d, value);
            SheetPoint through{};
            const bool placed = d.contains("through") && d["through"].is_array();
            if (placed)
                through = {d["through"].at(0).get<double>(), d["through"].at(1).get<double>()};
            linear(v->toSheet(p), v->toSheet(q), orient, offset, shown, placed ? &through : nullptr);
        } else if (type == "diameter" || type == "radius") {
            const Anchor a = anchorOf(d.at("a"), *v);
            if (!a.ok || !a.circle) {
                warnOnce("a " + type + " dimension needs a circular edge");
                return;
            }
            value = type == "diameter" ? a.radius * 2 : a.radius;
            shown = valueText(d, value, type == "diameter" ? "\xC3\x98" : "R");
            const double angle = d.value("angle", 45.0) * kPi / 180;
            const SheetPoint c = v->toSheet(a.center);
            const double r = a.radius * v->scale;
            const SheetPoint edge{c[0] + r * std::cos(angle), c[1] + r * std::sin(angle)};
            const SheetPoint out{edge[0] + std::cos(angle) * 8, edge[1] + std::sin(angle) * 8};
            stroke(SheetLayer::Dimension, {type == "diameter" ? SheetPoint{c[0] - r * std::cos(angle), c[1] - r * std::sin(angle)} : c, out});
            arrowHead(edge, {-std::cos(angle), -std::sin(angle)});
            if (type == "diameter")
                arrowHead({c[0] - r * std::cos(angle), c[1] - r * std::sin(angle)}, {std::cos(angle), std::sin(angle)});
            const bool right = std::cos(angle) >= 0;
            const double textW = double(shown.size()) * 1.9;
            const SheetPoint shoulder{out[0] + (right ? textW : -textW), out[1]};
            stroke(SheetLayer::Dimension, {out, shoulder});
            text(SheetLayer::Dimension, {(out[0] + shoulder[0]) / 2, out[1] + 1}, shown, 3.5, 1);
        } else if (type == "angle") {
            Anchor a = anchorOf(d.at("a"), *v), b = anchorOf(d.at("b"), *v);
            Anchor o;
            double r = std::max(offset, 5.0);
            if (d.contains("vertex")) {
                o = anchorOf(d["vertex"], *v);
            } else if (a.ok && b.ok && a.line && b.line) {
                // Two lines: the angle where they meet (in the view), on the side "through" is (a click's), else towards their far ends.
                const double dax = a.b[0] - a.a[0], day = a.b[1] - a.a[1], dbx = b.b[0] - b.a[0], dby = b.b[1] - b.a[1];
                const double la = std::hypot(dax, day), lb = std::hypot(dbx, dby), cross = dax * dby - day * dbx;
                if (la < 1e-9 || lb < 1e-9 || std::abs(cross) < 1e-9 * la * lb) {
                    warnOnce("an angle dimension's lines are parallel in the view");
                    return;
                }
                const double t = ((b.a[0] - a.a[0]) * dby - (b.a[1] - a.a[1]) * dbx) / cross;
                const SheetPoint x{a.a[0] + dax * t, a.a[1] + day * t};
                SheetPoint ua{dax / la, day / la}, ub{dbx / lb, dby / lb};
                const auto farther = [&](SheetPoint u, const Anchor& l) {
                    const double s0 = (l.a[0] - x[0]) * u[0] + (l.a[1] - x[1]) * u[1], s1 = (l.b[0] - x[0]) * u[0] + (l.b[1] - x[1]) * u[1];
                    return std::abs(s0) > std::abs(s1) ? (s0 < 0 ? SheetPoint{-u[0], -u[1]} : u) : (s1 < 0 ? SheetPoint{-u[0], -u[1]} : u);
                };
                if (d.contains("through") && d["through"].is_array()) {
                    const SheetPoint xs = v->toSheet(x), th{d["through"].at(0).get<double>(), d["through"].at(1).get<double>()};
                    const auto toward = [&](SheetPoint u) {
                        const SheetPoint e = v->toSheet({x[0] + u[0], x[1] + u[1]});
                        const double dot = (th[0] - xs[0]) * (e[0] - xs[0]) + (th[1] - xs[1]) * (e[1] - xs[1]);
                        return dot < 0 ? SheetPoint{-u[0], -u[1]} : u;
                    };
                    ua = toward(ua);
                    ub = toward(ub);
                    r = std::max(std::hypot(th[0] - xs[0], th[1] - xs[1]), 5.0);
                } else {
                    ua = farther(ua, a);
                    ub = farther(ub, b);
                }
                o.ok = true;
                o.a = x;
                a.a = {x[0] + ua[0], x[1] + ua[1]};
                b.a = {x[0] + ub[0], x[1] + ub[1]};
            }
            if (!a.ok || !b.ok || !o.ok) {
                warnOnce("an angle dimension needs two lines, or two points and its vertex");
                return;
            }
            const double a0 = std::atan2(a.a[1] - o.a[1], a.a[0] - o.a[0]);
            double a1 = std::atan2(b.a[1] - o.a[1], b.a[0] - o.a[0]);
            if (a1 < a0)
                a1 += 2 * kPi;
            bool flipped = false;
            double from = a0, sweep = a1 - a0;
            if (sweep > kPi) {
                from = a1;
                sweep = 2 * kPi - sweep;
                flipped = true;
            }
            (void)flipped;
            value = sweep * 180 / kPi;
            shown = valueText(d, value) + "\xC2\xB0";
            const SheetPoint c = v->toSheet(o.a);
            Poly arc;
            for (int i = 0; i <= 40; ++i) {
                const double t = from + sweep * i / 40;
                arc.push_back({c[0] + r * std::cos(t), c[1] + r * std::sin(t)});
            }
            stroke(SheetLayer::Dimension, arc);
            arrowHead(arc.front(), {std::sin(from), -std::cos(from)});
            arrowHead(arc.back(), {-std::sin(from + sweep), std::cos(from + sweep)});
            const double mid = from + sweep / 2;
            text(SheetLayer::Dimension, {c[0] + (r + 4.5) * std::cos(mid), c[1] + (r + 4.5) * std::sin(mid) - 1.5}, shown, 3.5, 1);   // (clear of the arc and its arrows)
        } else {
            warnOnce("a dimension of type '" + type + "'");
            return;
        }
        m_g.dimensions.push_back({{"index", index}, {"value", value}, {"text", shown}, {"type", type}});
    }

    void linear(const SheetPoint& p, const SheetPoint& q, const std::string& orient, double offset, const std::string& shown, const SheetPoint* through)
    {
        // The direction measured, and the side the line stands off to.
        SheetPoint dir{q[0] - p[0], q[1] - p[1]};
        if (orient == "horizontal")
            dir = {q[0] >= p[0] ? 1.0 : -1.0, 0};
        else if (orient == "vertical")
            dir = {0, q[1] >= p[1] ? 1.0 : -1.0};
        const double n = std::hypot(dir[0], dir[1]);
        if (n < 1e-9)
            return;
        dir = {dir[0] / n, dir[1] / n};
        // Standing off to the left of the direction: a positive offset goes that way.
        const SheetPoint side{-dir[1], dir[0]};
        const double dp = p[0] * side[0] + p[1] * side[1], dq = q[0] * side[0] + q[1] * side[1];
        double level = (offset >= 0 ? std::max(dp, dq) : std::min(dp, dq)) + offset;
        if (through) {
            // Placed by hand: its line goes through there.
            level = (*through)[0] * side[0] + (*through)[1] * side[1];
            offset = level >= std::max(dp, dq) ? 1 : -1;
        }
        const SheetPoint a{p[0] + side[0] * (level - dp), p[1] + side[1] * (level - dp)};
        const SheetPoint b{q[0] + side[0] * (level - dq), q[1] + side[1] * (level - dq)};
        const double sign = offset >= 0 ? 1 : -1;
        const auto extend = [&](const SheetPoint& from, const SheetPoint& to) {
            if (std::hypot(to[0] - from[0], to[1] - from[1]) < 1e-6)
                return;
            stroke(SheetLayer::Dimension, {{from[0] + side[0] * sign * 1, from[1] + side[1] * sign * 1}, {to[0] + side[0] * sign * 1.5, to[1] + side[1] * sign * 1.5}});
        };
        extend(p, a);
        extend(q, b);
        stroke(SheetLayer::Dimension, {a, b});
        const double length = (b[0] - a[0]) * dir[0] + (b[1] - a[1]) * dir[1];
        const double facing = length >= 0 ? 1 : -1;
        arrowHead(a, {-dir[0] * facing, -dir[1] * facing});
        arrowHead(b, {dir[0] * facing, dir[1] * facing});
        // The text on the line's upper side, reading from below or from the right.
        double angle = std::atan2(dir[1], dir[0]) * 180 / kPi;
        if (angle > 90.01 || angle < -89.99)
            angle += 180;
        const double a2 = angle * kPi / 180;
        const SheetPoint above{-std::sin(a2) * 1.2, std::cos(a2) * 1.2};
        text(SheetLayer::Dimension, {(a[0] + b[0]) / 2 + above[0], (a[1] + b[1]) / 2 + above[1]}, shown, 3.5, 1, angle);
    }

    void drawBalloon(const Json& b)
    {
        ViewResult* v = find(b.value("view", std::string()));
        if (!v || !v->ok || !b.contains("a"))
            return;
        const Anchor a = anchorOf(b["a"], *v);
        if (!a.ok)
            return;
        const SheetPoint from = v->toSheet(a.circle ? a.center : a.a);
        const SheetPoint at{b.at("at").at(0).get<double>(), b.at("at").at(1).get<double>()};
        const double r = 4.5, dist = std::hypot(at[0] - from[0], at[1] - from[1]);
        if (dist > r) {
            const SheetPoint end{at[0] + (from[0] - at[0]) / dist * r, at[1] + (from[1] - at[1]) / dist * r};
            stroke(SheetLayer::Dimension, {from, end});
        }
        circleOn(at, r, SheetLayer::Dimension);
        // No text of its own: the item number of what it points at, as the bill of materials has it.
        std::string label = b.value("text", std::string());
        if (label.empty() && !a.body.empty())
            for (const Json& row : billOfMaterials(m_r))
                for (const Json& id : row.value("bodies", Json::array()))
                    if (id.is_string() && id.get<std::string>() == a.body)
                        label = std::to_string(row.value("item", 0));
        text(SheetLayer::Dimension, {at[0], at[1] - 1.5}, label.empty() ? std::string("?") : label, 3.5, 1);
    }

    void drawBom(const Json& spec)
    {
        const Json rows = billOfMaterials(m_r);
        const double widths[] = {12, 70, 12, 36, 22};
        const double total = 152, rowH = 6.5;
        const double m = 10;
        SheetPoint at{m_g.width - m - total, m_g.height - m};
        if (spec.contains("at") && spec["at"].is_array())
            at = {spec["at"].at(0).get<double>(), spec["at"].at(1).get<double>()};
        const auto row = [&](double y, const std::vector<std::string>& cells, SheetLayer layer) {
            double x = at[0];
            stroke(layer, {{at[0], y - rowH}, {at[0] + total, y - rowH}});
            for (size_t i = 0; i < cells.size(); ++i) {
                text(SheetLayer::Note, {x + 1.5, y - rowH + 1.8}, cells[i], 3, 0);
                x += widths[i];
            }
        };
        double y = at[1];
        stroke(SheetLayer::Frame, {{at[0], y}, {at[0] + total, y}});
        row(y, {"ITEM", "PART", "QTY", "MATERIAL", "MASS g"}, SheetLayer::Frame);
        y -= rowH;
        for (const Json& r : rows) {
            char mass[32];
            // No material, no mass to give: a dash, as the Parts List has it.
            const std::string material = r.value("material", std::string());
            if (material.empty() || r.value("mass", 0.0) <= 0)
                std::snprintf(mass, sizeof mass, "-");
            else
                std::snprintf(mass, sizeof mass, "%.1f", r.value("mass", 0.0));
            row(y, {std::to_string(r.value("item", 0)), r.value("name", std::string()), std::to_string(r.value("quantity", 1)), material.empty() ? std::string("-") : material, mass}, SheetLayer::Dimension);
            y -= rowH;
        }
        double x = at[0];
        for (double width : widths) {
            stroke(SheetLayer::Dimension, {{x, at[1]}, {x, y}});
            x += width;
        }
        stroke(SheetLayer::Dimension, {{x, at[1]}, {x, y}});
    }
};

} // namespace

SheetGeometry computeSheet(const RegenResult& r, const Json& sheet)
{
    Builder b(r, sheet);
    return b.run();
}

void validateSheet(const Json& sheet)
{
    if (!sheet.is_object())
        throw std::runtime_error("a drawing's data is an object");
    double w, h;
    sheetSize(sheet, w, h);
    if (w <= 0 || h <= 0)
        throw std::runtime_error("'size' must be above zero");
    if (sheet.contains("scale") && !sheet["scale"].is_null() && (!sheet["scale"].is_number() || sheet["scale"].get<double>() <= 0))
        throw std::runtime_error("'scale' must be a number above zero, or null to be chosen");
    if (sheet.value("projection", std::string("third")) != "third" && sheet.value("projection", std::string("third")) != "first")
        throw std::runtime_error("'projection': third or first");
    std::set<std::string> ids;
    for (const Json& v : sheet.value("views", Json::array())) {
        const std::string id = v.value("id", std::string());
        if (id.empty() || !ids.insert(id).second)
            throw std::runtime_error("every view has an id of its own");
        const std::string type = v.value("type", std::string("base"));
        if (type != "base" && type != "projected" && type != "section" && type != "detail")
            throw std::runtime_error("view " + id + ": 'type': base, projected, section or detail");
        if (type != "base" && !v.contains("parent"))
            throw std::runtime_error("view " + id + ": 'parent'");
        if (type == "base" && v.contains("direction") && v["direction"].is_string())
            namedFrame(v["direction"].get<std::string>());
        if (type == "section" && (!v.contains("line") || !v["line"].is_array() || v["line"].size() != 2))
            throw std::runtime_error("view " + id + ": 'line': two points");
        if (type == "detail" && (!v.contains("center") || !v.contains("radius")))
            throw std::runtime_error("view " + id + ": 'center' and 'radius'");
    }
    for (const Json& d : sheet.value("dimensions", Json::array())) {
        if (!d.contains("view") || !ids.count(d["view"].get<std::string>()))
            throw std::runtime_error("a dimension's 'view' must be on the sheet");
        const std::string type = d.value("type", std::string("linear"));
        if (type != "linear" && type != "overall" && type != "diameter" && type != "radius" && type != "angle")
            throw std::runtime_error("a dimension's 'type': linear, overall, diameter, radius or angle");
    }
}

// ---- Writing them out

namespace {

struct LayerStyle {
    const char* name;
    double width;     // mm
    double dash[4];   // mm; 0: solid
    int aci;          // AutoCAD colour
    const char* linetype;
    double grey;      // 0 black
};

const LayerStyle& styleOf(SheetLayer layer)
{
    static const LayerStyle styles[] = {
        {"VISIBLE", 0.35, {0, 0, 0, 0}, 7, "CONTINUOUS", 0},
        {"HIDDEN", 0.18, {2, 1, 0, 0}, 8, "DASHED", 0.25},
        {"TANGENT", 0.13, {0, 0, 0, 0}, 9, "CONTINUOUS", 0.65},
        {"CENTER", 0.18, {6, 1, 1, 1}, 1, "CENTER", 0.25},
        {"DIMENSION", 0.18, {0, 0, 0, 0}, 3, "CONTINUOUS", 0},
        {"HATCH", 0.13, {0, 0, 0, 0}, 9, "CONTINUOUS", 0.35},
        {"FRAME", 0.5, {0, 0, 0, 0}, 7, "CONTINUOUS", 0},
        {"NOTE", 0.18, {0, 0, 0, 0}, 7, "CONTINUOUS", 0}};
    return styles[int(layer)];
}

// UTF-8 to Windows-1252, which PDF's base fonts speak: what it hasn't, a question mark.
std::string toWinAnsi(const std::string& s)
{
    std::string out;
    for (size_t i = 0; i < s.size();) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        unsigned code = c;
        size_t n = 1;
        if (c >= 0xF0) {
            code = 0x110000;
            n = 4;
        } else if (c >= 0xE0 && i + 2 < s.size()) {
            code = ((c & 0x0Fu) << 12) | ((static_cast<unsigned char>(s[i + 1]) & 0x3Fu) << 6) | (static_cast<unsigned char>(s[i + 2]) & 0x3Fu);
            n = 3;
        } else if (c >= 0xC0 && i + 1 < s.size()) {
            code = ((c & 0x1Fu) << 6) | (static_cast<unsigned char>(s[i + 1]) & 0x3Fu);
            n = 2;
        }
        out.push_back(code < 256 ? char(code) : '?');
        i += n;
    }
    return out;
}

// Roughly as wide as Helvetica sets it, to centre on: em fractions.
double textWidth(const std::string& latin, double height)
{
    double em = 0;
    for (char ch : latin) {
        const unsigned char c = static_cast<unsigned char>(ch);
        if (c == ' ' || c == '.' || c == ',' || c == ':' || c == 'i' || c == 'l' || c == 'I' || c == 'j' || c == 't' || c == 'f' || c == '-')
            em += 0.29;
        else if (c == 'm' || c == 'w' || c == 'M' || c == 'W')
            em += 0.82;
        else if (c >= 'A' && c <= 'Z')
            em += 0.68;
        else
            em += 0.556;
    }
    return em * height;
}

std::string pdfEscape(const std::string& s)
{
    std::string out;
    for (char c : s) {
        if (c == '(' || c == ')' || c == '\\')
            out.push_back('\\');
        out.push_back(c);
    }
    return out;
}

} // namespace

void writeSheetPdf(const std::filesystem::path& path, const SheetGeometry& g)
{
    const double k = 72.0 / 25.4;   // points a mm
    std::ostringstream content;
    content.setf(std::ios::fixed);
    content.precision(3);
    content << "1 J 1 j\n";
    int lastLayer = -1;
    for (const SheetStroke& s : g.strokes) {
        if (s.points.empty())
            continue;
        const LayerStyle& style = styleOf(s.layer);
        if (int(s.layer) != lastLayer) {
            lastLayer = int(s.layer);
            content << style.width * k << " w " << style.grey << " G " << style.grey << " g [";
            for (double d : style.dash)
                if (d > 0)
                    content << d * k << ' ';
            content << "] 0 d\n";
        }
        content << s.points[0][0] * k << ' ' << s.points[0][1] * k << " m\n";
        for (size_t i = 1; i < s.points.size(); ++i)
            content << s.points[i][0] * k << ' ' << s.points[i][1] * k << " l\n";
        if (s.filled)
            content << "h f\n";
        else if (s.closed)
            content << "h S\n";
        else
            content << "S\n";
    }
    content << "0 g\n";
    for (const SheetText& t : g.texts) {
        if (t.text.empty())
            continue;
        const std::string latin = toWinAnsi(t.text);
        const double size = t.height * 1.4 * k;   // a capital's height, roughly
        const double width = textWidth(latin, t.height * 1.4);
        const double a = t.angle * kPi / 180, c = std::cos(a), sn = std::sin(a);
        const double shift = t.anchor == 1 ? width / 2 : t.anchor == 2 ? width : 0;
        const double x = (t.at[0] - c * shift) * k, y = (t.at[1] - sn * shift) * k;
        content << "BT /F1 " << size << " Tf " << c << ' ' << sn << ' ' << -sn << ' ' << c << ' ' << x << ' ' << y << " Tm (" << pdfEscape(latin) << ") Tj ET\n";
    }
    const std::string raw = content.str();
    mz_ulong packedSize = mz_compressBound(mz_ulong(raw.size()));
    std::string packed(packedSize, '\0');
    if (mz_compress(reinterpret_cast<unsigned char*>(packed.data()), &packedSize, reinterpret_cast<const unsigned char*>(raw.data()), mz_ulong(raw.size())) != MZ_OK)
        throw std::runtime_error("the drawing wouldn't compress");
    packed.resize(packedSize);

    std::ostringstream file(std::ios::binary);
    file << "%PDF-1.4\n%\xE2\xE3\xCF\xD3\n";
    std::vector<std::streamoff> offsets;
    const auto object = [&](const std::string& body) {
        offsets.push_back(file.tellp());
        file << offsets.size() << " 0 obj\n" << body << "\nendobj\n";
    };
    object("<< /Type /Catalog /Pages 2 0 R >>");
    object("<< /Type /Pages /Kids [3 0 R] /Count 1 >>");
    std::ostringstream page;
    page.setf(std::ios::fixed);
    page.precision(2);
    page << "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 " << g.width * k << ' ' << g.height * k << "] /Resources << /Font << /F1 4 0 R >> >> /Contents 5 0 R >>";
    object(page.str());
    object("<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica /Encoding /WinAnsiEncoding >>");
    offsets.push_back(file.tellp());
    file << offsets.size() << " 0 obj\n<< /Length " << packed.size() << " /Filter /FlateDecode >>\nstream\n";
    file.write(packed.data(), std::streamsize(packed.size()));
    file << "\nendstream\nendobj\n";
    const std::streamoff xref = file.tellp();
    file << "xref\n0 " << offsets.size() + 1 << "\n0000000000 65535 f \n";
    for (std::streamoff o : offsets) {
        char line[32];
        std::snprintf(line, sizeof line, "%010lld 00000 n \n", static_cast<long long>(o));
        file << line;
    }
    file << "trailer\n<< /Size " << offsets.size() + 1 << " /Root 1 0 R >>\nstartxref\n" << xref << "\n%%EOF\n";
    std::ofstream out(path, std::ios::binary);
    if (!out)
        throw std::runtime_error("can't write " + path.string());
    const std::string bytes = file.str();
    out.write(bytes.data(), std::streamsize(bytes.size()));
}

void writeSheetDxf(const std::filesystem::path& path, const SheetGeometry& g)
{
    std::ofstream out(path);
    if (!out)
        throw std::runtime_error("can't write " + path.string());
    out.setf(std::ios::fixed);
    out.precision(4);
    const auto pair = [&](int code, const auto& value) { out << code << '\n' << value << '\n'; };
    pair(0, "SECTION");
    pair(2, "HEADER");
    pair(9, "$ACADVER");
    pair(1, "AC1009");
    pair(9, "$INSUNITS");
    pair(70, 4);
    pair(0, "ENDSEC");
    pair(0, "SECTION");
    pair(2, "TABLES");
    pair(0, "TABLE");
    pair(2, "LTYPE");
    pair(70, 3);
    const auto ltype = [&](const char* name, const char* description, std::vector<double> pattern) {
        pair(0, "LTYPE");
        pair(2, name);
        pair(70, 0);
        pair(3, description);
        pair(72, 65);
        pair(73, int(pattern.size()));
        double total = 0;
        for (double d : pattern)
            total += std::abs(d);
        pair(40, total);
        for (double d : pattern)
            pair(49, d);
    };
    ltype("CONTINUOUS", "Solid", {});
    ltype("DASHED", "Dashed", {2.0, -1.0});
    ltype("CENTER", "Center", {6.0, -1.0, 1.0, -1.0});
    pair(0, "ENDTAB");
    pair(0, "TABLE");
    pair(2, "LAYER");
    pair(70, 8);
    for (int i = 0; i < 8; ++i) {
        const LayerStyle& s = styleOf(SheetLayer(i));
        pair(0, "LAYER");
        pair(2, s.name);
        pair(70, 0);
        pair(62, s.aci);
        pair(6, s.linetype);
    }
    pair(0, "ENDTAB");
    pair(0, "ENDSEC");
    pair(0, "SECTION");
    pair(2, "ENTITIES");
    const auto line = [&](const char* layer, const SheetPoint& a, const SheetPoint& b) {
        pair(0, "LINE");
        pair(8, layer);
        pair(10, a[0]);
        pair(20, a[1]);
        pair(30, 0.0);
        pair(11, b[0]);
        pair(21, b[1]);
        pair(31, 0.0);
    };
    for (const SheetStroke& s : g.strokes) {
        const char* layer = styleOf(s.layer).name;
        for (size_t i = 0; i + 1 < s.points.size(); ++i)
            line(layer, s.points[i], s.points[i + 1]);
        if ((s.closed || s.filled) && s.points.size() > 2)
            line(layer, s.points.back(), s.points.front());
    }
    for (const SheetText& t : g.texts) {
        if (t.text.empty())
            continue;
        std::string text = toWinAnsi(t.text);
        // (Its own way of saying a diameter sign.)
        std::string written;
        for (char c : text)
            if (static_cast<unsigned char>(c) == 0xD8)
                written += "%%c";
            else if (static_cast<unsigned char>(c) == 0xB0)
                written += "%%d";
            else if (static_cast<unsigned char>(c) == 0xB1)
                written += "%%p";
            else
                written.push_back(c);
        pair(0, "TEXT");
        pair(8, styleOf(t.layer).name);
        pair(10, t.at[0]);
        pair(20, t.at[1]);
        pair(30, 0.0);
        pair(40, t.height);
        pair(1, written);
        if (t.angle != 0)
            pair(50, t.angle);
        if (t.anchor != 0) {
            pair(72, t.anchor);
            pair(11, t.at[0]);
            pair(21, t.at[1]);
            pair(31, 0.0);
        }
    }
    pair(0, "ENDSEC");
    pair(0, "EOF");
}

void writeSheetSvg(const std::filesystem::path& path, const SheetGeometry& g)
{
    std::ofstream out(path);
    if (!out)
        throw std::runtime_error("can't write " + path.string());
    out.setf(std::ios::fixed);
    out.precision(3);
    out << "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"" << g.width << "mm\" height=\"" << g.height << "mm\" viewBox=\"0 0 " << g.width << ' ' << g.height << "\">\n";
    out << "<rect width=\"100%\" height=\"100%\" fill=\"white\"/>\n";
    const auto y = [&](double v) { return g.height - v; };
    for (const SheetStroke& s : g.strokes) {
        if (s.points.empty())
            continue;
        const LayerStyle& style = styleOf(s.layer);
        const int level = int(style.grey * 255);
        out << "<path d=\"M";
        for (size_t i = 0; i < s.points.size(); ++i)
            out << (i ? " L" : "") << s.points[i][0] << ' ' << y(s.points[i][1]);
        if (s.closed || s.filled)
            out << " Z";
        out << "\" stroke=\"rgb(" << level << ',' << level << ',' << level << ")\" stroke-width=\"" << style.width << "\" fill=\"" << (s.filled ? "black" : "none") << "\" stroke-linecap=\"round\"";
        if (style.dash[0] > 0) {
            out << " stroke-dasharray=\"";
            for (double d : style.dash)
                if (d > 0)
                    out << d << ' ';
            out << '"';
        }
        out << "/>\n";
    }
    for (const SheetText& t : g.texts) {
        if (t.text.empty())
            continue;
        std::string escaped;
        for (char c : t.text) {
            if (c == '&')
                escaped += "&amp;";
            else if (c == '<')
                escaped += "&lt;";
            else if (c == '>')
                escaped += "&gt;";
            else
                escaped.push_back(c);
        }
        out << "<text x=\"" << t.at[0] << "\" y=\"" << y(t.at[1]) << "\" font-family=\"Helvetica, Arial, sans-serif\" font-size=\"" << t.height * 1.4 << "\" text-anchor=\""
            << (t.anchor == 1 ? "middle" : t.anchor == 2 ? "end" : "start") << '"';
        if (t.angle != 0)
            out << " transform=\"rotate(" << -t.angle << ' ' << t.at[0] << ' ' << y(t.at[1]) << ")\"";
        out << '>' << escaped << "</text>\n";
    }
    out << "</svg>\n";
}

std::vector<uint8_t> sheetPng(const SheetGeometry& g, double pixelsPerMm)
{
    cc::kernel::RenderedImage image;
    image.width = int(std::ceil(g.width * pixelsPerMm));
    image.height = int(std::ceil(g.height * pixelsPerMm));
    if (image.width < 1 || image.height < 1 || image.width > 12000 || image.height > 12000)
        throw std::runtime_error("that picture would be too big");
    image.rgba.assign(size_t(image.width) * size_t(image.height) * 4, 255);
    const auto dot = [&](int x, int y, int level) {
        if (x < 0 || y < 0 || x >= image.width || y >= image.height)
            return;
        uint8_t* to = &image.rgba[(size_t(y) * size_t(image.width) + size_t(x)) * 4];
        for (int k = 0; k < 3; ++k)
            to[k] = uint8_t(std::min<int>(to[k], level));
    };
    const auto px = [&](const SheetPoint& p) { return SheetPoint{p[0] * pixelsPerMm, (g.height - p[1]) * pixelsPerMm}; };
    for (const SheetStroke& s : g.strokes) {
        if (s.points.size() < 2)
            continue;
        const LayerStyle& style = styleOf(s.layer);
        const int level = int(style.grey * 255);
        const int thick = std::max(1, int(std::lround(style.width * pixelsPerMm)));
        const double dashOn = style.dash[0] * pixelsPerMm, dashOff = style.dash[1] * pixelsPerMm;
        double travelled = 0;
        const size_t count = s.points.size() - 1 + (s.closed || s.filled ? 1 : 0);
        for (size_t i = 0; i < count; ++i) {
            const SheetPoint a = px(s.points[i]), b = px(s.points[(i + 1) % s.points.size()]);
            const double length = std::hypot(b[0] - a[0], b[1] - a[1]);
            const int steps = std::max(1, int(std::ceil(length)));
            for (int k = 0; k <= steps; ++k) {
                const double t = double(k) / steps;
                if (dashOn > 0 && std::fmod(travelled + length * t, dashOn + dashOff) > dashOn)
                    continue;
                const int x = int(a[0] + (b[0] - a[0]) * t), y = int(a[1] + (b[1] - a[1]) * t);
                for (int dy = 0; dy < thick; ++dy)
                    for (int dx = 0; dx < thick; ++dx)
                        dot(x + dx - thick / 2, y + dy - thick / 2, level);
            }
            travelled += length;
        }
        if (s.filled) {
            double lo = 1e300, hi = -1e300;
            std::vector<SheetPoint> pts;
            for (const SheetPoint& p : s.points) {
                pts.push_back(px(p));
                lo = std::min(lo, pts.back()[1]);
                hi = std::max(hi, pts.back()[1]);
            }
            for (int y = int(lo); y <= int(hi); ++y) {
                std::vector<double> xs;
                for (size_t i = 0; i < pts.size(); ++i) {
                    const SheetPoint& a = pts[i];
                    const SheetPoint& b = pts[(i + 1) % pts.size()];
                    if ((a[1] <= y) != (b[1] <= y))
                        xs.push_back(a[0] + (y - a[1]) / (b[1] - a[1]) * (b[0] - a[0]));
                }
                std::sort(xs.begin(), xs.end());
                for (size_t i = 0; i + 1 < xs.size(); i += 2)
                    for (int x = int(xs[i]); x <= int(xs[i + 1]); ++x)
                        dot(x, y, level);
            }
        }
    }
    for (const SheetText& t : g.texts) {
        if (t.text.empty())
            continue;
        const SheetPoint at = px(t.at);
        const int zoom = std::max(1, int(std::lround(t.height * pixelsPerMm / 7.0)));
        cc::kernel::drawLabel(image, at[0], at[1], toWinAnsi(t.text), zoom, t.anchor, t.angle);
    }
    return cc::kernel::encodePng(image);
}

Json billOfMaterials(const RegenResult& r)
{
    Json rows = Json::array();
    if (!r.finalState || !r.definition)
        return rows;
    const Definition& def = *r.definition;
    struct Row {
        std::string name, material, kind;
        int quantity = 1;
        double volume = 0, mass = 0, length = 0;
        std::vector<std::string> bodies;
    };
    std::map<std::string, Row> byComponent;
    std::vector<std::string> order;
    std::vector<Row> loose;
    const auto density = [&](const std::string& body, std::string& material) {
        const auto it = def.bodyMaterial.find(body);
        if (it == def.bodyMaterial.end())
            return 0.0;
        material = it->second;
        const Material* m = findMaterial(def, it->second);
        return m ? m->density : 0.0;
    };
    for (const auto& b : r.finalState->bodies) {
        if (cc::kernel::isMeshShape(b->shape))
            continue;
        // One of it, however many are placed.
        GProp_GProps props;
        BRepGProp::VolumeProperties(b->shape, props);
        const double volume = std::abs(props.Mass());
        std::string material;
        const double rho = density(b->id, material);
        const double grams = volume * rho / 1000.0;
        if (b->owner.empty()) {
            Row row;
            row.name = r.bodyName(b->id);
            row.kind = "body";
            row.material = material;
            row.volume = volume;
            row.mass = grams;
            row.bodies.push_back(b->id);
            loose.push_back(row);
            continue;
        }
        Row& row = byComponent[b->owner];
        if (row.name.empty()) {
            const Component* c = def.component(b->owner);
            row.name = c ? c->name : b->owner;
            row.kind = "component";
            order.push_back(b->owner);
            int count = 0;
            if (r.assembly) {
                const auto it = r.assembly->ofComponent.find(b->owner);
                if (it != r.assembly->ofComponent.end())
                    count = int(it->second.size());
            }
            row.quantity = std::max(count, 1);
        }
        row.volume += volume;
        row.mass += grams;
        row.bodies.push_back(b->id);
        if (row.material.empty())
            row.material = material;
        else if (!material.empty() && material != row.material)
            row.material = "(various)";
    }
    int item = 0;
    const auto add = [&](const Row& row) {
        Json j{{"item", ++item}, {"name", row.name}, {"quantity", row.quantity}, {"kind", row.kind}, {"material", row.material}, {"volume", row.volume}, {"mass", row.mass},
               {"total_mass", row.mass * row.quantity}, {"bodies", row.bodies}};
        rows.push_back(std::move(j));
    };
    for (const std::string& id : order)
        add(byComponent[id]);
    for (const Row& row : loose)
        add(row);
    return rows;
}

} // namespace cc::doc
