#include "cc/doc/StateFile.h"

#include "cc/doc/Describe.h"
#include "cc/doc/Regen.h"
#include "cc/kernel/Mesh.h"

#include <BRep_Builder.hxx>
#include <BinTools.hxx>
#include <NCollection_Map.hxx>
#include <TopExp_Explorer.hxx>
#include <TopTools_ShapeMapHasher.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Compound.hxx>
#include <TopoDS_Iterator.hxx>
#include <gp_Trsf.hxx>

#include <spdlog/spdlog.h>

#include <chrono>
#include <cstdlib>
#include <map>
#include <sstream>
#include <stdexcept>

namespace cc::doc {

namespace {

constexpr int kStateVersion = 1;

// ---- Shapes: all in one compound, each by its place in it (what they share stays shared)

// Mesh bodies (faces holding triangles and no surface: an imported scan) in a second compound written with its triangles,
// after the first in the same bytes (the B-rep bodies' meshes aren't written: they're made again from the shapes). A mesh
// is numbered from kMeshBase. (Files before it: the one compound, nothing after it.)
constexpr int kMeshBase = 1 << 24;

class ShapesOut {
public:
    ShapesOut()
    {
        m_b.MakeCompound(m_all);
        m_b.MakeCompound(m_meshes);
    }
    int add(const TopoDS_Shape& s)
    {
        if (s.IsNull())
            return -1;
        if (cc::kernel::isMeshShape(s)) {
            m_b.Add(m_meshes, s);
            return kMeshBase + m_meshN++;
        }
        m_b.Add(m_all, s);
        return m_n++;
    }
    std::string bytes() const
    {
        std::ostringstream out(std::ios::binary);
        BinTools::Write(m_all, out, false, false, BinTools_FormatVersion_CURRENT);
        if (m_meshN > 0)
            BinTools::Write(m_meshes, out, true, true, BinTools_FormatVersion_CURRENT);
        return out.str();
    }

private:
    BRep_Builder m_b;
    TopoDS_Compound m_all, m_meshes;
    int m_n = 0, m_meshN = 0;
};

class ShapesIn {
public:
    explicit ShapesIn(const std::string& bytes)
    {
        std::istringstream in(bytes, std::ios::binary);
        TopoDS_Shape all;
        BinTools::Read(all, in);
        if (all.IsNull())
            throw std::runtime_error("the shapes don't read");
        for (TopoDS_Iterator it(all, false, false); it.More(); it.Next())
            m_shapes.push_back(it.Value());
        if (in.peek() != std::char_traits<char>::eof()) {
            TopoDS_Shape meshes;
            BinTools::Read(meshes, in);
            if (meshes.IsNull())
                throw std::runtime_error("the mesh bodies don't read");
            for (TopoDS_Iterator it(meshes, false, false); it.More(); it.Next())
                m_meshes.push_back(it.Value());
        }
    }
    TopoDS_Shape at(const Json& i) const
    {
        const int k = i.get<int>();
        if (k < 0)
            return {};
        if (k >= kMeshBase) {
            if (size_t(k - kMeshBase) >= m_meshes.size())
                throw std::runtime_error("a mesh body out of range");
            return m_meshes[size_t(k - kMeshBase)];
        }
        if (size_t(k) >= m_shapes.size())
            throw std::runtime_error("a shape out of range");
        return m_shapes[size_t(k)];
    }

private:
    std::vector<TopoDS_Shape> m_shapes, m_meshes;
};

// ---- Plain geometry

Json pnt(const gp_Pnt& p) { return Json::array({p.X(), p.Y(), p.Z()}); }
Json dir(const gp_Dir& d) { return Json::array({d.X(), d.Y(), d.Z()}); }
gp_Pnt pnt(const Json& j) { return gp_Pnt(j.at(0).get<double>(), j.at(1).get<double>(), j.at(2).get<double>()); }
gp_Dir dir(const Json& j) { return gp_Dir(j.at(0).get<double>(), j.at(1).get<double>(), j.at(2).get<double>()); }

Json ax3(const gp_Ax3& a)
{
    return {{"o", pnt(a.Location())}, {"z", dir(a.Direction())}, {"x", dir(a.XDirection())}, {"direct", a.Direct()}};
}
gp_Ax3 ax3(const Json& j)
{
    gp_Ax3 a(pnt(j.at("o")), dir(j.at("z")), dir(j.at("x")));
    if (!j.value("direct", true))
        a.YReverse();
    return a;
}
Json trsf(const gp_Trsf& t)
{
    Json out = Json::array();
    for (int r = 1; r <= 3; ++r)
        for (int c = 1; c <= 4; ++c)
            out.push_back(t.Value(r, c));
    return out;
}
gp_Trsf trsf(const Json& j)
{
    gp_Trsf t;
    std::vector<double> v;
    for (const Json& x : j)
        v.push_back(x.get<double>());
    if (v.size() != 12)
        throw std::runtime_error("a placement of the wrong size");
    t.SetValues(v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7], v[8], v[9], v[10], v[11]);
    return t;
}

// ---- Names (shared FaceNames written once)

class NamesOut {
public:
    explicit NamesOut(ShapesOut& shapes) : m_shapes(shapes) {}
    int add(const std::shared_ptr<const FaceNames>& n)
    {
        if (!n)
            return -1;
        const auto it = m_index.find(n.get());
        if (it != m_index.end())
            return it->second;
        Json list = Json::array();
        n->forEach([&](const TopoDS_Shape& face, const std::vector<std::string>& names) {
            list.push_back({{"s", m_shapes.add(face)}, {"n", names}});
        });
        m_all.push_back(std::move(list));
        return m_index[n.get()] = int(m_all.size()) - 1;
    }
    Json json() const { return m_all; }

private:
    ShapesOut& m_shapes;
    std::map<const FaceNames*, int> m_index;
    Json m_all = Json::array();
};

class NamesIn {
public:
    NamesIn(const Json& all, const ShapesIn& shapes)
    {
        for (const Json& list : all) {
            auto n = std::make_shared<FaceNames>();
            for (const Json& e : list)
                n->add(shapes.at(e.at("s")), e.at("n").get<std::vector<std::string>>());
            m_names.push_back(std::move(n));
        }
    }
    std::shared_ptr<const FaceNames> at(const Json& i) const
    {
        const int k = i.get<int>();
        if (k < 0)
            return nullptr;
        if (size_t(k) >= m_names.size())
            throw std::runtime_error("names out of range");
        return m_names[size_t(k)];
    }

private:
    std::vector<std::shared_ptr<const FaceNames>> m_names;
};

// ---- The solved sketch

Json sketchJson(const cc::sketch::Sketch& s)
{
    Json points = Json::array(), curves = Json::array(), cons = Json::array(), dims = Json::array();
    for (const auto& p : s.points)
        points.push_back({p.id, p.x, p.y, p.fixed});
    for (const auto& c : s.curves)
        curves.push_back({{"id", c.id}, {"t", int(c.type)}, {"a", c.a}, {"b", c.b}, {"c", c.center}, {"r", c.radius},
                          {"poles", c.poles}, {"h0", c.handle0}, {"h1", c.handle1}, {"apex", c.apex}, {"rho", c.rho},
                          {"cons", c.construction}, {"mid", c.centerline}, {"inf", c.infinite}, {"fr", c.fixedRadius},
                          {"proj", c.projected}, {"deg", c.degree}, {"knots", c.knots}, {"w", c.weights}});
    for (const auto& c : s.constraints)
        cons.push_back({{"id", c.id}, {"t", int(c.type)}, {"refs", c.refs}, {"flip", c.flip}, {"half", c.half}, {"v", c.value},
                        {"v2", c.value2}});
    for (const auto& d : s.dimensions)
        dims.push_back({{"id", d.id}, {"t", int(d.type)}, {"refs", d.refs}, {"o", int(d.orient)}, {"v", d.value}, {"driven", d.driven},
                        {"flip", d.flip}, {"dbl", d.doubled}, {"mid", d.midpoint}, {"edge", d.edge}, {"side", d.side},
                        {"hidden", d.hidden}, {"vertex", d.vertex}});
    Json aliases = Json::object();
    for (const auto& [k, v] : s.aliases)
        aliases[k] = v;
    return {{"points", points}, {"curves", curves}, {"constraints", cons}, {"dimensions", dims}, {"aliases", aliases}};
}

std::shared_ptr<const cc::sketch::Sketch> sketchFrom(const Json& j)
{
    namespace s = cc::sketch;
    auto sk = std::make_shared<s::Sketch>();
    sk->points.clear();   // (the origin and axes come back with the rest, as they were)
    sk->curves.clear();
    for (const Json& p : j.at("points"))
        sk->points.push_back({p.at(0).get<std::string>(), p.at(1).get<double>(), p.at(2).get<double>(), p.at(3).get<bool>()});
    for (const Json& c : j.at("curves")) {
        s::Curve k;
        k.id = c.at("id").get<std::string>();
        k.type = s::CurveType(c.at("t").get<int>());
        k.a = c.at("a").get<std::string>();
        k.b = c.at("b").get<std::string>();
        k.center = c.at("c").get<std::string>();
        k.radius = c.at("r").get<double>();
        k.poles = c.at("poles").get<std::vector<std::string>>();
        k.handle0 = c.at("h0").get<std::string>();
        k.handle1 = c.at("h1").get<std::string>();
        k.apex = c.at("apex").get<std::string>();
        k.rho = c.at("rho").get<double>();
        k.construction = c.at("cons").get<bool>();
        k.centerline = c.at("mid").get<bool>();
        k.infinite = c.at("inf").get<bool>();
        k.fixedRadius = c.at("fr").get<bool>();
        k.projected = c.at("proj").get<bool>();
        k.degree = c.at("deg").get<int>();
        k.knots = c.at("knots").get<std::vector<double>>();
        k.weights = c.at("w").get<std::vector<double>>();
        sk->curves.push_back(std::move(k));
    }
    for (const Json& c : j.at("constraints")) {
        s::Constraint k;
        k.id = c.at("id").get<std::string>();
        k.type = s::ConstraintType(c.at("t").get<int>());
        k.refs = c.at("refs").get<std::vector<std::string>>();
        k.flip = c.at("flip").get<int>();
        k.half = c.at("half").get<int>();
        k.value = c.at("v").get<double>();
        k.value2 = c.at("v2").get<double>();
        sk->constraints.push_back(std::move(k));
    }
    for (const Json& c : j.at("dimensions")) {
        s::Dimension k;
        k.id = c.at("id").get<std::string>();
        k.type = s::DimensionType(c.at("t").get<int>());
        k.refs = c.at("refs").get<std::vector<std::string>>();
        k.orient = s::Orientation(c.at("o").get<int>());
        k.value = c.at("v").get<double>();
        k.driven = c.at("driven").get<bool>();
        k.flip = c.at("flip").get<int>();
        k.doubled = c.at("dbl").get<bool>();
        k.midpoint = c.at("mid").get<bool>();
        k.edge = c.at("edge").get<int>();
        k.side = c.at("side").get<int>();
        k.hidden = c.at("hidden").get<bool>();
        k.vertex = c.at("vertex").get<std::string>();
        sk->dimensions.push_back(std::move(k));
    }
    for (const auto& [k, v] : j.at("aliases").items())
        sk->aliases[k] = v.get<std::string>();
    sk->reindex();
    return sk;
}

Json sketchGeometryJson(const SketchGeometry& g, ShapesOut& shapes, NamesOut& names)
{
    Json edges = Json::array(), cons = Json::array(), profiles = Json::array(), texts = Json::array();
    for (const auto& e : g.edges)
        edges.push_back(shapes.add(e));
    for (const auto& e : g.construction)
        cons.push_back(shapes.add(e));
    for (const auto& p : g.profiles)
        profiles.push_back({{"face", shapes.add(p.face)}, {"at", {p.sample.X(), p.sample.Y()}}, {"area", p.area}, {"depth", p.depth},
                            {"legacy", p.legacyDepth}, {"text", p.text}, {"tags", names.add(p.edgeTags)}});
    for (const auto& t : g.texts)
        texts.push_back({{"id", t.id}, {"anchor", t.anchor}, {"outlines", t.outlines}, {"lo", {t.lo[0], t.lo[1]}}, {"hi", {t.hi[0], t.hi[1]}}});
    Json implied = Json::object();
    for (const auto& [k, v] : g.impliedBy)
        implied[k] = v;
    Json j{{"feature", g.featureId}, {"frame", ax3(g.frame)}, {"edges", edges}, {"construction", cons},
           {"edge_curves", g.edgeCurves}, {"construction_curves", g.constructionCurves}, {"profiles", profiles}, {"texts", texts},
           {"ok", g.solvedOk}, {"dof", g.dof}, {"free_points", g.freePoints}, {"free_curves", g.freeCurves}, {"failed", g.failed},
           {"redundant", g.redundant}, {"implied_by", implied}};
    if (g.solved)
        j["solved"] = sketchJson(*g.solved);
    return j;
}

std::shared_ptr<const SketchGeometry> sketchGeometryFrom(const Json& j, const ShapesIn& shapes, const NamesIn& names)
{
    auto g = std::make_shared<SketchGeometry>();
    g->featureId = j.at("feature").get<std::string>();
    g->frame = ax3(j.at("frame"));
    for (const Json& e : j.at("edges"))
        g->edges.push_back(TopoDS::Edge(shapes.at(e)));
    for (const Json& e : j.at("construction"))
        g->construction.push_back(TopoDS::Edge(shapes.at(e)));
    g->edgeCurves = j.at("edge_curves").get<std::vector<std::string>>();
    g->constructionCurves = j.at("construction_curves").get<std::vector<std::string>>();
    for (const Json& p : j.at("profiles")) {
        Profile q;
        const TopoDS_Shape face = shapes.at(p.at("face"));
        if (!face.IsNull())
            q.face = TopoDS::Face(face);
        q.sample = gp_Pnt2d(p.at("at").at(0).get<double>(), p.at("at").at(1).get<double>());
        q.area = p.at("area").get<double>();
        q.depth = p.at("depth").get<int>();
        q.legacyDepth = p.at("legacy").get<int>();
        q.text = p.at("text").get<std::string>();
        q.edgeTags = names.at(p.at("tags"));
        g->profiles.push_back(std::move(q));
    }
    for (const Json& t : j.at("texts")) {
        SketchText x;
        x.id = t.at("id").get<std::string>();
        x.anchor = t.at("anchor").get<std::string>();
        x.outlines = t.at("outlines").get<std::vector<std::vector<std::array<double, 2>>>>();
        x.lo[0] = t.at("lo").at(0).get<double>();
        x.lo[1] = t.at("lo").at(1).get<double>();
        x.hi[0] = t.at("hi").at(0).get<double>();
        x.hi[1] = t.at("hi").at(1).get<double>();
        g->texts.push_back(std::move(x));
    }
    g->solvedOk = j.at("ok").get<bool>();
    g->dof = j.at("dof").get<int>();
    g->freePoints = j.at("free_points").get<std::vector<std::string>>();
    g->freeCurves = j.at("free_curves").get<std::vector<std::string>>();
    g->failed = j.at("failed").get<std::vector<std::string>>();
    g->redundant = j.at("redundant").get<std::vector<std::string>>();
    for (const auto& [k, v] : j.at("implied_by").items())
        g->impliedBy[k] = v.get<std::vector<std::string>>();
    if (j.contains("solved"))
        g->solved = sketchFrom(j.at("solved"));
    return g;
}

// ---- Records

Json recordJson(const FeatureRecord& r)
{
    return {{"status", int(r.status)}, {"messages", r.messages}, {"refs", r.refs}, {"ms", r.ms}, {"disregarded", r.disregarded},
            {"details", r.details}};
}
FeatureRecord recordFrom(const Json& j)
{
    FeatureRecord r;
    r.status = FeatureRecord::Status(j.at("status").get<int>());
    r.messages = j.at("messages").get<std::vector<std::string>>();
    r.refs = j.at("refs");
    r.ms = j.at("ms").get<double>();
    r.disregarded = j.at("disregarded").get<std::vector<std::string>>();
    r.details = j.at("details");
    r.cached = true;   // (built in an earlier session: nothing built now)
    return r;
}

} // namespace

std::optional<StateText> writeState(const RegenResult& r)
{
    if (!r.definition || !r.finalState || r.geometryDeferred)
        return std::nullopt;
    const auto end = chainEnd(*r.definition);
    if (!end || end->key != r.finalState->key || end->index >= r.records.size()) {
        spdlog::info("the built state isn't kept in the file: {}", !end ? "nothing built"
                                                                        : "its final state isn't its last feature's");
        return std::nullopt;   // (nothing it could seed)
    }
    try {
        const auto t0 = std::chrono::steady_clock::now();
        const auto ms = [](std::chrono::steady_clock::time_point a) {
            return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - a).count();
        };
        ShapesOut shapes;
        NamesOut names(shapes);
        const ModelState& s = *r.finalState;
        Json bodies = Json::array();
        for (const auto& b : s.bodies) {
            if (!b)
                continue;
            Json looks = Json::array();
            for (const auto& [topo, look] : b->faceLooks)
                looks.push_back({topo, look});
            bodies.push_back({{"id", b->id}, {"name", b->name}, {"shape", shapes.add(b->shape)}, {"by", b->createdBy},
                              {"names", names.add(b->names)}, {"owner", b->owner}, {"component", b->component}, {"look", b->look},
                              {"face_looks", looks}, {"decals", b->decals}, {"surface", b->surface}, {"face_surfaces", b->faceSurfaces}, {"facts", shapeFactsJson(b->shape)}});
        }
        const double bodiesMs = ms(t0);
        Json sketches = Json::object();
        for (const auto& [id, g] : s.sketches)
            if (g)
                sketches[id] = sketchGeometryJson(*g, shapes, names);
        Json planes = Json::object(), axes = Json::object(), points = Json::object(), origins = Json::object();
        for (const auto& [id, d] : s.planes)
            planes[id] = {{"id", d.id}, {"frame", ax3(d.frame)}};
        for (const auto& [id, a] : s.axes)
            axes[id] = {{"id", a.id}, {"o", pnt(a.axis.Location())}, {"d", dir(a.axis.Direction())}};
        for (const auto& [id, p] : s.points)
            points[id] = {{"id", p.id}, {"p", pnt(p.point)}};
        for (const auto& [id, a] : s.jointOrigins)
            origins[id] = ax3(a);
        Json pictures = Json::object();
        for (const auto& [id, p] : s.pictures)
            pictures[id] = {{"feature", p.feature}, {"frame", ax3(p.frame)}, {"w", p.width}, {"h", p.height}, {"opacity", p.opacity},
                            {"decal", p.isDecal}, {"body", p.body}, {"faces", p.faceTopo}};
        Json sheets = Json::object();
        for (const auto& [id, si] : s.sheets) {
            Json pieces = Json::array(), bends = Json::array();
            for (const auto& [face, t] : si.flatPieces)
                pieces.push_back({{"face", shapes.add(face)}, {"t", trsf(t)}});
            for (const auto& b : si.bends)
                bends.push_back({{"a", pnt(b.a)}, {"b", pnt(b.b)}, {"angle", b.angle}, {"r", b.radius}});
            sheets[id] = {{"t", si.thickness}, {"r", si.radius}, {"k", si.k}, {"flat", si.flat}, {"pattern", si.isPattern},
                          {"folded", shapes.add(si.folded)}, {"unfolded", shapes.add(si.unfolded)}, {"pieces", pieces},
                          {"normal", dir(si.flatNormal)}, {"bends", bends}};
        }
        Json welds = Json::object();
        for (const auto& [id, w] : s.weldMembers)
            welds[id] = {{"profile", w.profile}, {"length", w.length}};
        Json tools = Json::object();
        for (const auto& [id, t] : s.tools) {
            Json changes = Json::array();
            for (const auto& [before, after] : t.changes)
                changes.push_back({shapes.add(before), shapes.add(after)});
            tools[id] = {{"shape", shapes.add(t.shape.shape)}, {"names", names.add(t.shape.names)}, {"op", t.op}, {"bodies", t.bodies},
                         {"changes", changes}};
        }
        Json threads = Json::array();
        for (const auto& t : s.threads)
            threads.push_back({{"feature", t.feature}, {"face", t.face}, {"designation", t.designation}, {"d", t.diameter}, {"p", t.pitch},
                               {"l", t.length}, {"offset", t.offset}, {"from_end", t.fromEnd}, {"internal", t.internal},
                               {"right", t.rightHanded}});
        Json records = Json::array();
        for (size_t i = 0; i <= end->index; ++i)
            records.push_back(recordJson(r.records[i]));
        Json j{{"version", kStateVersion}, {"midline_regions", true}, {"clean_profile_boundaries", true},
               {"keys", 2},   // (kStateKeys: Regen.cpp featureKey's kind)
               {"key", std::to_string(end->key)},
               {"index", end->index},
               {"bodies", bodies},
               {"sketches", sketches},
               {"planes", planes},
               {"axes", axes},
               {"points", points},
               {"joint_origins", origins},
               {"pictures", pictures},
               {"sheet_rule", {{"t", s.sheetRule.thickness}, {"r", s.sheetRule.radius}, {"k", s.sheetRule.k}}},
               {"sheets", sheets},
               {"welds", welds},
               {"tools", tools},
               {"threads", threads},
               {"body_counter", s.bodyCounter},
               {"names", names.json()},
               {"records", records}};
        const double jsonAt = ms(t0);
        StateText out{j.dump(), {}};
        const double dumpAt = ms(t0);
        out.shapes = shapes.bytes();
        if (std::getenv("CLEANCAD_TIMING"))
            spdlog::info("TIMING state: bodies {:.0f} ms, the rest {:.0f}, json {:.0f}, shapes {:.0f} ({} MB)", bodiesMs, jsonAt - bodiesMs,
                         dumpAt - jsonAt, ms(t0) - dumpAt, out.shapes.size() >> 20);
        return out;
    } catch (const std::exception& e) {
        spdlog::info("the built state isn't kept in the file: {}", e.what());
        return std::nullopt;
    }
}

std::optional<SavedState> readState(const std::string& json, const std::string& bytes)
{
    try {
        const Json j = Json::parse(json);
        if (j.value("version", 0) != kStateVersion)
            return std::nullopt;
        // Old caches kept a closed region whole across midlines. Rebuild
        // just the documents affected by that change from their definition.
        if (!j.value("midline_regions", false))
            for (const auto& sketch : j.at("sketches"))
                if (sketch.contains("solved"))
                    for (const auto& curve : sketch.at("solved").at("curves"))
                        if (curve.value("mid", false))
                            return std::nullopt;
        const ShapesIn shapes(bytes);
        const NamesIn names(j.at("names"), shapes);
        auto s = std::make_shared<ModelState>();
        for (const Json& b : j.at("bodies")) {
            auto body = std::make_shared<Body>();
            body->id = b.at("id").get<std::string>();
            body->name = b.at("name").get<std::string>();
            body->shape = shapes.at(b.at("shape"));
            body->createdBy = b.at("by").get<std::string>();
            body->names = names.at(b.at("names"));
            body->owner = b.at("owner").get<std::string>();
            body->component = b.at("component").get<bool>();
            body->look = b.at("look").get<std::string>();
            body->surface = b.value("surface", Json::object());
            body->decals = b.value("decals", Json::array());
            if (b.contains("face_surfaces")) body->faceSurfaces = b["face_surfaces"].get<std::map<int, Json>>();
            for (const Json& l : b.at("face_looks"))
                body->faceLooks.emplace_back(l.at(0).get<int>(), l.at(1).get<std::string>());
            if (b.contains("facts"))
                seedShapeFacts(body->shape, b["facts"]);   // (describe's numbers, not worked out again)
            s->bodies.push_back(std::move(body));
        }
        for (const auto& [id, g] : j.at("sketches").items())
            s->sketches[id] = sketchGeometryFrom(g, shapes, names);
        // Old planar profiles could traverse an internal cut in both
        // directions. Rebuild affected designs, retaining other saved caches.
        if (!j.value("clean_profile_boundaries", false)) {
            for (const auto& [id, sketch] : s->sketches)
                for (const auto& profile : sketch->profiles) {
                    NCollection_Map<TopoDS_Shape, TopTools_ShapeMapHasher> seen;
                    for (TopExp_Explorer ex(profile.face, TopAbs_EDGE); ex.More(); ex.Next()) {
                        const auto& e = ex.Current();
                        if (e.Orientation() == TopAbs_INTERNAL || e.Orientation() == TopAbs_EXTERNAL || !seen.Add(e))
                            return std::nullopt;
                    }
                }
        }
        for (const auto& [id, d] : j.at("planes").items())
            s->planes[id] = Datum{d.at("id").get<std::string>(), ax3(d.at("frame"))};
        for (const auto& [id, a] : j.at("axes").items())
            s->axes[id] = DatumAxis{a.at("id").get<std::string>(), gp_Ax1(pnt(a.at("o")), dir(a.at("d")))};
        for (const auto& [id, p] : j.at("points").items())
            s->points[id] = DatumPoint{p.at("id").get<std::string>(), pnt(p.at("p"))};
        for (const auto& [id, a] : j.at("joint_origins").items())
            s->jointOrigins[id] = ax3(a);
        for (const auto& [id, p] : j.at("pictures").items()) {
            Picture q;
            q.feature = p.at("feature").get<std::string>();
            q.frame = ax3(p.at("frame"));
            q.width = p.at("w").get<double>();
            q.height = p.at("h").get<double>();
            q.opacity = p.at("opacity").get<double>();
            q.isDecal = p.at("decal").get<bool>();
            q.body = p.at("body").get<std::string>();
            q.faceTopo = p.at("faces").get<std::vector<int>>();
            s->pictures[id] = std::move(q);
        }
        const Json& rule = j.at("sheet_rule");
        s->sheetRule = SheetRule{rule.at("t").get<double>(), rule.at("r").get<double>(), rule.at("k").get<double>()};
        for (const auto& [id, si] : j.at("sheets").items()) {
            SheetInfo x;
            x.thickness = si.at("t").get<double>();
            x.radius = si.at("r").get<double>();
            x.k = si.at("k").get<double>();
            x.flat = si.at("flat").get<bool>();
            x.isPattern = si.at("pattern").get<bool>();
            x.folded = shapes.at(si.at("folded"));
            x.unfolded = shapes.at(si.at("unfolded"));
            for (const Json& p : si.at("pieces"))
                x.flatPieces.emplace_back(TopoDS::Face(shapes.at(p.at("face"))), trsf(p.at("t")));
            x.flatNormal = dir(si.at("normal"));
            for (const Json& b : si.at("bends"))
                x.bends.push_back({pnt(b.at("a")), pnt(b.at("b")), b.at("angle").get<double>(), b.at("r").get<double>()});
            s->sheets[id] = std::move(x);
        }
        for (const auto& [id, w] : j.at("welds").items())
            s->weldMembers[id] = {w.at("profile").get<std::string>(), w.at("length").get<double>()};
        for (const auto& [id, t] : j.at("tools").items()) {
            FeatureTool x;
            x.shape = {shapes.at(t.at("shape")), names.at(t.at("names"))};
            x.op = t.at("op").get<std::string>();
            x.bodies = t.at("bodies").get<std::vector<std::string>>();
            for (const Json& c : t.at("changes"))
                x.changes.emplace_back(shapes.at(c.at(0)), shapes.at(c.at(1)));
            s->tools[id] = std::move(x);
        }
        for (const Json& t : j.at("threads")) {
            CosmeticThread x;
            x.feature = t.at("feature").get<std::string>();
            x.face = t.at("face");
            x.designation = t.at("designation").get<std::string>();
            x.diameter = t.at("d").get<double>();
            x.pitch = t.at("p").get<double>();
            x.length = t.at("l").get<double>();
            x.offset = t.at("offset").get<double>();
            x.fromEnd = t.at("from_end").get<bool>();
            x.internal = t.at("internal").get<bool>();
            x.rightHanded = t.at("right").get<bool>();
            s->threads.push_back(std::move(x));
        }
        s->bodyCounter = j.at("body_counter").get<int>();
        SavedState out;
        out.key = std::stoull(j.at("key").get<std::string>());
        out.legacyKey = j.value("keys", 1) < 2;
        s->key = out.key;
        for (const Json& r : j.at("records"))
            out.records.push_back(recordFrom(r));
        if (out.records.size() != j.at("index").get<size_t>() + 1)
            return std::nullopt;
        out.state = std::move(s);
        return out;
    } catch (const std::exception& e) {
        spdlog::info("the built state in the file isn't read ({}): built as before", e.what());
        return std::nullopt;
    }
}

} // namespace cc::doc
