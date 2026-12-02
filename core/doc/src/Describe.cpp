#include "cc/kernel/Bounds.h"
#include "cc/kernel/Mesh.h"
#include "cc/doc/Describe.h"
#include "cc/doc/Appearance.h"

#include <list>
#include <cstdlib>
#include <map>
#include <memory>
#include <mutex>
#include <unordered_map>

#include <BRepAdaptor_Curve.hxx>
#include <BRepBndLib.hxx>
#include <TopoDS.hxx>
#include <TopExp_Explorer.hxx>
#include <BRep_Tool.hxx>
#include <BRepAdaptor_Surface.hxx>
#include <BRepGProp.hxx>
#include <Bnd_Box.hxx>
#include <GProp_GProps.hxx>
#include <GCPnts_AbscissaPoint.hxx>
#include <TopExp.hxx>
#include <TopTools_IndexedMapOfShape.hxx>

namespace cc::doc {

namespace {
// What a body is drawn in, if not the theme's: its appearance, else its material's.
Json displayColor(const RegenResult& r, const std::string& id)
{
    if (!r.definition)
        return Json();
    if (const auto a = r.definition->bodyAppearance.find(id); a != r.definition->bodyAppearance.end())
        return a->second.color;
    if (const auto m = r.definition->bodyMaterial.find(id); m != r.definition->bodyMaterial.end())
        if (const Material* mat = findMaterial(*r.definition, m->second))
            return mat->color;
    if (r.finalState)
        if (const Body* b = r.finalState->body(id); b && !b->look.empty())
            return b->look;   // an inserted design's: as it looked in its file
    return Json();
}
} // namespace


namespace {

Json point(const gp_Pnt& p) { return Json::array({p.X(), p.Y(), p.Z()}); }
Json dir(const gp_Dir& d) { return Json::array({d.X(), d.Y(), d.Z()}); }

size_t count(const TopoDS_Shape& s, TopAbs_ShapeEnum kind)
{
    TopTools_IndexedMapOfShape m;
    TopExp::MapShapes(s, kind, m);
    return size_t(m.Extent());
}

// What describe() says of a body's shape (its volume, area, tight box and counts), kept by the shape itself: a shape is never
// changed once built (a feature makes a new one), so an untouched body's numbers are never worked out twice. On a 207-feature
// part each describe() spent ~4 s on them, and every s.points / d.info() / feature summary is a describe().
struct ShapeFacts {
    double volume = 0, area = 0;
    cc::kernel::Box3 box;
    size_t solids = 0, faces = 0, edges = 0;
};

std::mutex g_factsMutex;
// The shape is held with its numbers, so its TShape can't be freed and its address taken by another while it's here.
std::list<TopoDS_Shape> g_factsOrder;   // least recently used first
struct FactsEntry {
    std::shared_ptr<const ShapeFacts> facts;
    std::list<TopoDS_Shape>::iterator age;
};
std::unordered_map<TopoDS_Shape, FactsEntry> g_facts;

void touchFacts(const FactsEntry& entry)
{
    if (!std::getenv("CLEANCAD_TEST_FIFO_FACTS"))
        g_factsOrder.splice(g_factsOrder.end(), g_factsOrder, entry.age);
}

void cacheFacts(const TopoDS_Shape& s, std::shared_ptr<const ShapeFacts> f)
{
    std::lock_guard lock(g_factsMutex);
    if (auto it = g_facts.find(s); it != g_facts.end()) {
        touchFacts(it->second);
    } else {
        g_factsOrder.push_back(s);
        g_facts.emplace(s, FactsEntry{std::move(f), std::prev(g_factsOrder.end())});
        while (g_factsOrder.size() > 40000) {
            g_facts.erase(g_factsOrder.front());
            g_factsOrder.pop_front();
        }
    }
}

std::shared_ptr<const ShapeFacts> shapeFacts(const TopoDS_Shape& s)
{
    {
        std::lock_guard lock(g_factsMutex);
        if (auto it = g_facts.find(s); it != g_facts.end()) {
            touchFacts(it->second);
            return it->second.facts;
        }
    }
    auto f = std::make_shared<ShapeFacts>();
    GProp_GProps vp, sp;
    BRepGProp::VolumeProperties(s, vp);
    BRepGProp::SurfaceProperties(s, sp);
    f->volume = vp.Mass();
    f->area = sp.Mass();
    // Tight (cc/kernel/Bounds.h): the quick box goes by a spline face's poles and grows by every tolerance.
    f->box = cc::kernel::tightBox(s);
    f->solids = count(s, TopAbs_SOLID);
    f->faces = count(s, TopAbs_FACE);
    f->edges = count(s, TopAbs_EDGE);
    cacheFacts(s, f);
    return f;
}

} // namespace

Json shapeFactsJson(const TopoDS_Shape& shape)
{
    const auto f = shapeFacts(shape);
    Json j{{"volume", f->volume}, {"area", f->area}, {"solids", f->solids}, {"faces", f->faces}, {"edges", f->edges}};
    if (!f->box.empty)
        j["box"] = {f->box.lo, f->box.hi};
    return j;
}

namespace {
void cacheFacts(const TopoDS_Shape& s, std::shared_ptr<const ShapeFacts> f);
} // namespace

void seedShapeFacts(const TopoDS_Shape& shape, const Json& j)
{
    auto f = std::make_shared<ShapeFacts>();
    f->volume = j.at("volume").get<double>();
    f->area = j.at("area").get<double>();
    f->solids = j.at("solids").get<size_t>();
    f->faces = j.at("faces").get<size_t>();
    f->edges = j.at("edges").get<size_t>();
    if (j.contains("box")) {
        f->box.empty = false;
        f->box.lo = j["box"].at(0).get<std::array<double, 3>>();
        f->box.hi = j["box"].at(1).get<std::array<double, 3>>();
    }
    cacheFacts(shape, std::move(f));
}

namespace {

std::string featureName(const RegenResult& r, const std::string& id)
{
    if (r.definition)
        if (FeaturePtr f = r.definition->feature(id))
            return f->name;
    return id;
}

Json describeSketch(const RegenResult& r, const std::string& id, const SketchGeometry& g, Json profiles)
{
    namespace sk = cc::sketch;
    Json j{{"id", id}, {"name", featureName(r, id)}, {"profiles", std::move(profiles)},
           {"solved", g.solvedOk}, {"dof", g.dof}, {"fully_constrained", g.solvedOk && g.dof == 0},
           {"free_points", g.freePoints}, {"free_curves", g.freeCurves}, {"failed", g.failed},
           {"redundant", g.redundant}, {"implied_by", g.impliedBy}};
    // Where its (u, v) are in the world: on a face the axes are the face's own, so say them.
    j["frame"] = Json{{"origin", point(g.frame.Location())}, {"x", dir(g.frame.XDirection())},
                      {"y", dir(g.frame.YDirection())}, {"normal", dir(g.frame.Direction())}};
    Json points = Json::object(), curves = Json::array(), dims = Json::array();
    Json data = Json::object();
    if (r.definition)
        if (FeaturePtr f = r.definition->feature(id))
            data = f->data;
    // The layer a curve came in on (a DXF's: Drawing2D's drawingAdd), by id.
    std::map<std::string, std::string> layers;
    for (const Json& c : data.value("curves", Json::array()))
        if (c.is_object() && c.contains("layer") && c["layer"].is_string())
            layers[c.value("id", std::string())] = c["layer"].get<std::string>();
    if (g.solved) {
        const sk::Sketch& s = *g.solved;
        for (const sk::Point& p : s.points)
            if (!s.isBuiltin(p.id))
                points[p.id] = Json::array({p.x, p.y});
        for (const sk::Curve& c : s.curves) {
            if (s.isBuiltin(c.id))
                continue;
            Json cj{{"id", c.id}, {"construction", c.construction}};
            if (c.projected)
                cj["projected"] = true;
            switch (c.type) {
            case sk::CurveType::Line:
                cj["type"] = "line";
                cj["p0"] = c.a;
                cj["p1"] = c.b;
                break;
            case sk::CurveType::Circle:
                cj["type"] = "circle";
                cj["center"] = c.center;
                cj["radius"] = c.radius;
                break;
            case sk::CurveType::Arc:
                cj["type"] = "arc";
                cj["center"] = c.center;
                cj["start"] = c.a;
                cj["end"] = c.b;
                cj["radius"] = sk::arcShape(s, c).r;
                break;
            case sk::CurveType::Ellipse: {
                const sk::EllipseShape e = sk::ellipseShape(s, c);
                cj["type"] = "ellipse";
                cj["center"] = c.center;
                cj["major"] = c.a;
                cj["major_radius"] = e.major;
                cj["minor_radius"] = e.minor;
                break;
            }
            case sk::CurveType::Spline:
            case sk::CurveType::FitSpline:
                cj["type"] = c.type == sk::CurveType::Spline ? "spline" : "fit_spline";
                cj["points"] = c.poles;
                if (!c.handle0.empty())
                    cj["handle0"] = c.handle0;
                if (!c.handle1.empty())
                    cj["handle1"] = c.handle1;
                if (c.degree > 0 && !c.knots.empty()) {   // its own B-spline (a projected one)
                    cj["degree"] = c.degree;
                    cj["knots"] = c.knots;
                    if (!c.weights.empty())
                        cj["weights"] = c.weights;
                }
                break;
            case sk::CurveType::Conic:
                cj["type"] = "conic";
                cj["start"] = c.a;
                cj["end"] = c.b;
                cj["apex"] = c.apex;
                cj["rho"] = c.rho;
                break;
            }
            if (const auto l = layers.find(c.id); l != layers.end())
                cj["layer"] = l->second;
            curves.push_back(std::move(cj));
        }
        // Other names of points (projected corners: each curve's own name for its end).
        if (!s.aliases.empty()) {
            Json aliases = Json::object();
            for (const auto& [a, b] : std::map<std::string, std::string>(s.aliases.begin(), s.aliases.end()))
                aliases[a] = b;
            j["aliases"] = std::move(aliases);
        }
        // Dimensions: measured values, and the parameter each driving one is.
        for (const sk::Dimension& d : s.dimensions) {
            Json dj{{"id", d.id}, {"type", sk::dimensionTypeName(d.type)}, {"refs", d.refs},
                    {"driven", d.driven}};
            try {
                dj["value"] = sk::measure(s, d);
            } catch (const std::exception&) {
                dj["value"] = nullptr;
            }
            for (const Json& dd : data.value("dimensions", Json::array()))
                if (dd.value("id", "") == d.id && dd.contains("value"))
                    dj["param"] = dd["value"];
            dims.push_back(std::move(dj));
        }
    }
    j["points"] = std::move(points);
    j["curves"] = std::move(curves);
    j["dimensions"] = std::move(dims);
    Json texts = Json::array();
    for (const SketchText& t : g.texts) {
        const sk::Point* a = g.solved ? g.solved->point(t.anchor) : nullptr;
        const double ax = a ? a->x : 0, ay = a ? a->y : 0;
        texts.push_back({{"id", t.id}, {"at", t.anchor},
                         {"box", Json::array({ax + t.lo[0], ay + t.lo[1], ax + t.hi[0], ay + t.hi[1]})}});
    }
    j["texts"] = std::move(texts);
    return j;
}

} // namespace

Json describeParameters(const Definition& def, const ParameterValues& values)
{
    Json params = Json::array();
    for (const Parameter& p : def.params.all()) {
        Json pj{{"name", p.name}, {"expression", p.expression}, {"unit", unitKindName(p.unit)},
                {"comment", p.comment}, {"user", p.user}, {"owner", p.owner}};
        const auto it = values.find(p.name);
        if (it != values.end() && it->second.ok()) {
            pj["value"] = it->second.value;
            pj["text"] = formatValue(it->second.value, p.unit);
        } else {
            pj["value"] = nullptr;
            pj["error"] = it != values.end() ? it->second.error : "not evaluated";
        }
        params.push_back(std::move(pj));
    }
    return params;
}

Json describeTimeline(const RegenResult& r)
{
    Json tl = Json::array();
    if (r.definition) {
        for (size_t i = 0; i < r.definition->features.size() && i < r.records.size(); ++i) {
            const FeatureDef& f = *r.definition->features[i];
            const FeatureRecord& rec = r.records[i];
            tl.push_back({{"id", f.id}, {"name", f.name}, {"type", f.type},
                          {"status", statusName(rec.status)}, {"messages", rec.messages},
                          {"ms", rec.ms}, {"cached", rec.cached}, {"suppressed", f.suppressed},
                          {"refs", rec.refs}});
            if (!rec.disregarded.empty())
                tl.back()["disregarded"] = rec.disregarded;   // (warnings the user set aside: status ok without them)
            if (!rec.details.empty())
                tl.back()["details"] = rec.details;
        }
    }
    return tl;
}

Json describe(const RegenResult& r)
{
    Json j;
    j["generation"] = r.generation;
    j["ms"] = r.ms;
    j["built"] = r.built;
    j["carried"] = r.carried;
    j["errors"] = r.errorCount();
    j["timeline"] = describeTimeline(r);

    j["parameters"] = r.definition ? describeParameters(*r.definition, r.values) : Json::array();

    Json bodies = Json::array();
    Json sketches = Json::array(), helices = Json::array(), projected = Json::array();
    Json planes = Json::array();
    if (r.finalState) {
        for (const auto& b : r.finalState->bodies) {
            const std::shared_ptr<const ShapeFacts> facts = shapeFacts(b->shape);
            const cc::kernel::Box3& box = facts->box;
            Json bbox = nullptr;
            if (!box.empty)
                bbox = Json::array({Json::array({box.lo[0], box.lo[1], box.lo[2]}), Json::array({box.hi[0], box.hi[1], box.hi[2]})});
            bodies.push_back({{"id", b->id}, {"name", r.bodyName(b->id)},
                              {"aliases", r.bodyName(b->id) != b->name &&
                                              (!r.definition || !r.definition->bodyNames.count(b->id))
                                          ? Json::array({b->name}) : Json::array()},
                              {"createdBy", featureName(r, b->createdBy)},
                              {"volume", b->isSurface() ? 0.0 : facts->volume}, {"area", facts->area}, {"bbox", bbox},
                              {"kind", b->isSurface() ? "surface" : cc::kernel::isMeshShape(b->shape) ? "mesh" : "solid"},
                              {"solids", facts->solids},
                              {"faces", facts->faces},
                              {"edges", facts->edges},
                              {"component", b->component}, {"owner", b->owner},
                              {"opacity", r.definition && r.definition->bodyOpacity.count(b->id)
                                              ? r.definition->bodyOpacity.at(b->id) : 1.0},
                              {"material", r.definition && r.definition->bodyMaterial.count(b->id) ? Json(r.definition->bodyMaterial.at(b->id)) : Json()},
                              {"display_color", displayColor(r, b->id)},
                              {"surface", r.definition ? bodyAppearance(*r.definition, *b).surface : Json::object()},
                              {"color", r.definition && r.definition->bodyAppearance.count(b->id)
                                            ? Json(r.definition->bodyAppearance.at(b->id).color) : Json()},
                              {"appearance", r.definition && r.definition->bodyAppearance.count(b->id)
                                                 ? Json(r.definition->bodyAppearance.at(b->id).name) : Json()}});
        }
        for (const auto& [id, g] : r.finalState->sketches) {
            if (const auto f = r.definition ? r.definition->feature(id) : nullptr; f && (f->type == "projected_curve" || f->type == "curve")) {
                Json curves = Json::array();
                double total = 0;
                for (size_t k = 0; k < g->edges.size(); ++k) {
                    const auto& cid = g->edgeCurves[k];
                    if (curves.empty() || curves.back()["id"] != cid)
                        curves.push_back({{"id", cid}, {"ref", {{"sketch", id}, {"curve", cid}}},
                                          {"length", 0.0}, {"points", Json::array()}});
                    BRepAdaptor_Curve c(g->edges[k]);
                    const double length = GCPnts_AbscissaPoint::Length(c, 1e-8);
                    total += length;
                    curves.back()["length"] = curves.back()["length"].get<double>() + length;
                    for (int i = 0; i <= 32; ++i) {
                        const double fraction = g->edges[k].Orientation() == TopAbs_REVERSED ? 1.0 - i / 32.0 : i / 32.0;
                        curves.back()["points"].push_back(point(c.Value(c.FirstParameter() + (c.LastParameter() - c.FirstParameter()) * fraction)));
                    }
                }
                projected.push_back({{"id", id}, {"name", f->name}, {"length", total}, {"curves", curves}, {"edges", g->edges.size()}});
                continue;
            }
            if (const FeaturePtr hf = r.definition ? r.definition->feature(id) : nullptr; hf && hf->type == "helix") {
                // A Helix's curve: its axis, length and points along it (16 a half turn, each piece's ends included).
                Json pts = Json::array();
                double length = 0;
                for (size_t k = 0; k < g->edges.size(); ++k) {
                    BRepAdaptor_Curve c(g->edges[k]);
                    length += GCPnts_AbscissaPoint::Length(c, 1e-8);
                    for (int i = k == 0 ? 0 : 1; i <= 16; ++i)
                        pts.push_back(point(c.Value(c.FirstParameter() + (c.LastParameter() - c.FirstParameter()) * i / 16)));
                }
                helices.push_back({{"id", id}, {"name", featureName(r, id)}, {"origin", point(g->frame.Location())},
                                   {"axis", dir(g->frame.Direction())}, {"x", dir(g->frame.XDirection())}, {"length", length},
                                   {"edges", g->edges.size()}, {"curve", {{"sketch", id}, {"curve", "helix"}}}, {"points", pts}});
                continue;
            }
            Json profs = Json::array();
            for (const Profile& p : g->profiles) {
                Json pj{{"at", Json::array({p.sample.X(), p.sample.Y()})}, {"area", p.area}, {"depth", p.depth}};
                pj["world"] = point(g->frame.Location().Translated(gp_Vec(g->frame.XDirection()) * p.sample.X() +
                                                                    gp_Vec(g->frame.YDirection()) * p.sample.Y()));
                if (!p.text.empty())
                    pj["text"] = p.text;
                profs.push_back(std::move(pj));
            }
            sketches.push_back(describeSketch(r, id, *g, std::move(profs)));
        }
        for (const auto& [id, d] : r.finalState->planes)
            planes.push_back({{"id", id}, {"name", featureName(r, id)},
                              {"origin", point(d.frame.Location())}, {"normal", dir(d.frame.Direction())}});
    }
    Json axes = Json::array(), points = Json::array(), threads = Json::array();
    if (r.finalState) {
        for (const auto& [id, a] : r.finalState->axes)
            axes.push_back({{"id", id}, {"name", featureName(r, id)}, {"origin", point(a.axis.Location())},
                            {"direction", dir(a.axis.Direction())}});
        for (const auto& [id, p] : r.finalState->points)
            points.push_back({{"id", id}, {"name", featureName(r, id)}, {"point", point(p.point)}});
        for (const auto& t : r.finalState->threads)
            threads.push_back({{"feature", featureName(r, t.feature)}, {"face", t.face}, {"designation", t.designation},
                               {"diameter", t.diameter}, {"pitch", t.pitch}, {"length", t.length}, {"offset", t.offset},
                               {"from_end", t.fromEnd}, {"internal", t.internal}, {"right_handed", t.rightHanded},
                               {"drawn", Json::array()}});
        for (const auto& f : threadFaces(*r.finalState))
            threads[f.thread]["drawn"].push_back({{"body", f.body}, {"topo", f.topo}, {"origin", f.origin}, {"direction", f.direction},
                                                  {"radius", f.radius}, {"start", f.start}, {"end", f.end}});
    }
    j["bodies"] = std::move(bodies);
    j["sketches"] = std::move(sketches);
    j["helices"] = std::move(helices);
    j["curve_features"] = projected;
    Json projectedOnly = Json::array();
    for (const auto& c : projected)
        if (r.definition->feature(c["id"].get<std::string>())->type == "projected_curve") projectedOnly.push_back(c);
    j["projected_curves"] = std::move(projectedOnly);
    j["planes"] = std::move(planes);
    j["axes"] = std::move(axes);
    j["points"] = std::move(points);
    j["threads"] = std::move(threads);
    if (r.assembly && r.definition)
        j["assembly"] = describeAssembly(*r.definition, *r.assembly);
    return j;
}

std::shared_ptr<const std::string> describeText(const RegenResult& r)
{
    std::lock_guard lock(r.describedMutex);
    if (!r.described)
        r.described = std::make_shared<const std::string>(describe(r).dump());
    return r.described;
}

} // namespace cc::doc
