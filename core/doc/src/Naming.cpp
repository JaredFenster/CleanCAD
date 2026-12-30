#include "cc/doc/Naming.h"

#include "cc/doc/Model.h"

#include <BRepAdaptor_Curve.hxx>
#include <BRepAdaptor_Surface.hxx>
#include <BRepBndLib.hxx>
#include <BRepGProp.hxx>
#include <BRep_Tool.hxx>
#include <Bnd_Box.hxx>
#include <GProp_GProps.hxx>
#include <TopExp.hxx>
#include <TopTools_IndexedDataMapOfShapeListOfShape.hxx>
#include <TopoDS.hxx>
#include <gp_Cone.hxx>
#include <gp_Cylinder.hxx>
#include <gp_Pln.hxx>
#include <gp_Sphere.hxx>
#include <gp_Torus.hxx>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <mutex>
#include <set>
#include <stdexcept>

namespace cc::doc {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr size_t kMaxName = 160;

const void* keyOf(const TopoDS_Shape& s) { return s.TShape().get(); }

} // namespace

// ---- FaceNames -------------------------------------------------------------------------

const std::vector<std::string>* FaceNames::find(const TopoDS_Shape& face) const
{
    auto it = m_map.find(keyOf(face));
    if (it == m_map.end())
        return nullptr;
    for (const Entry& e : it->second)
        if (e.face.IsSame(face))
            return &e.names;
    return nullptr;
}

void FaceNames::add(const TopoDS_Shape& face, const std::string& name)
{
    auto& bucket = m_map[keyOf(face)];
    for (Entry& e : bucket)
        if (e.face.IsSame(face)) {
            if (std::find(e.names.begin(), e.names.end(), name) == e.names.end()) {
                // Oldest feature first (the primary name), otherwise in the order given.
                auto at = std::find_if(e.names.begin(), e.names.end(), [&](const std::string& n) {
                    return featureNumber(n) > featureNumber(name);
                });
                e.names.insert(at, name);
            }
            return;
        }
    bucket.push_back({face, {name}});
    ++m_count;
}

void FaceNames::add(const TopoDS_Shape& face, const std::vector<std::string>& names)
{
    for (const auto& n : names)
        add(face, n);
}

// ---- Names -----------------------------------------------------------------------------

long featureNumber(const std::string& name)
{
    if (name.size() < 2 || name[0] != 'f' || !std::isdigit(static_cast<unsigned char>(name[1])))
        return 1L << 40;
    long n = 0;
    for (size_t i = 1; i < name.size() && std::isdigit(static_cast<unsigned char>(name[i])); ++i)
        n = n * 10 + (name[i] - '0');
    return n;
}

std::string compactName(const std::string& name)
{
    if (name.size() <= kMaxName)
        return name;
    uint64_t h = 0xcbf29ce484222325ULL;
    for (unsigned char c : name) {
        h ^= c;
        h *= 0x100000001b3ULL;
    }
    char buf[32];
    std::snprintf(buf, sizeof buf, "#%016llx", static_cast<unsigned long long>(h));
    const size_t colon = name.find(':');
    return (colon != std::string::npos && colon < 16 ? name.substr(0, colon + 1) : std::string()) + buf;
}

std::vector<std::string> Topology::edgeKey(int edge) const
{
    std::vector<std::string> k;
    for (int f : edgeFaces[size_t(edge)])
        k.push_back(primary(f));
    std::sort(k.begin(), k.end());
    return k;
}

std::vector<std::string> Topology::vertexKey(int vertex) const
{
    std::vector<std::string> k;
    for (int f : vertexFaces[size_t(vertex)])
        k.push_back(primary(f));
    std::sort(k.begin(), k.end());
    k.erase(std::unique(k.begin(), k.end()), k.end());
    return k;
}

static std::string joinKey(const std::vector<std::string>& k)
{
    std::string s;
    for (const auto& n : k)
        s += (s.empty() ? "" : "|") + n;
    return s;
}

std::string Topology::edgeKeyText(int edge) const { return joinKey(edgeKey(edge)); }
std::string Topology::vertexKeyText(int vertex) const { return joinKey(vertexKey(vertex)); }

std::shared_ptr<const Topology> buildTopology(const NamedShape& s)
{
    auto t = std::make_shared<Topology>();
    TopExp::MapShapes(s.shape, TopAbs_FACE, t->faces);
    TopExp::MapShapes(s.shape, TopAbs_EDGE, t->edges);
    TopExp::MapShapes(s.shape, TopAbs_VERTEX, t->vertices);
    t->faceNames.resize(size_t(t->faces.Extent()));
    for (int i = 1; i <= t->faces.Extent(); ++i) {
        const auto* n = s.names ? s.names->find(t->faces(i)) : nullptr;
        if (n && !n->empty())
            t->faceNames[size_t(i - 1)] = *n;
        else
            t->faceNames[size_t(i - 1)] = {"?face" + std::to_string(i - 1)};
    }
    TopTools_IndexedDataMapOfShapeListOfShape ef, vf;
    TopExp::MapShapesAndUniqueAncestors(s.shape, TopAbs_EDGE, TopAbs_FACE, ef);
    TopExp::MapShapesAndUniqueAncestors(s.shape, TopAbs_VERTEX, TopAbs_FACE, vf);
    t->edgeFaces.resize(size_t(t->edges.Extent()));
    t->edgeVertices.resize(size_t(t->edges.Extent()), {-1, -1});
    t->faceNeighbors.resize(size_t(t->faces.Extent()));
    for (int i = 1; i <= t->edges.Extent(); ++i) {
        const TopoDS_Edge e = TopoDS::Edge(t->edges(i));
        auto& fs = t->edgeFaces[size_t(i - 1)];
        if (const int k = ef.FindIndex(e); k > 0)
            for (const TopoDS_Shape& f : ef.FindFromIndex(k)) {
                const int fi = t->faces.FindIndex(f) - 1;
                if (fi >= 0) {
                    fs.push_back(fi);
                    if (BRep_Tool::IsClosed(e, TopoDS::Face(f)))
                        fs.push_back(fi);   // a seam: the same face on both sides
                }
            }
        TopoDS_Vertex v0, v1;
        TopExp::Vertices(e, v0, v1);
        t->edgeVertices[size_t(i - 1)] = {v0.IsNull() ? -1 : t->vertices.FindIndex(v0) - 1,
                                          v1.IsNull() ? -1 : t->vertices.FindIndex(v1) - 1};
        for (int a : fs)
            for (int b : fs)
                if (a != b) {
                    auto& na = t->faceNeighbors[size_t(a)];
                    if (std::find(na.begin(), na.end(), b) == na.end())
                        na.push_back(b);
                }
    }
    t->vertexFaces.resize(size_t(t->vertices.Extent()));
    for (int i = 1; i <= t->vertices.Extent(); ++i)
        if (const int k = vf.FindIndex(t->vertices(i)); k > 0)
            for (const TopoDS_Shape& f : vf.FindFromIndex(k)) {
                const int fi = t->faces.FindIndex(f) - 1;
                if (fi >= 0)
                    t->vertexFaces[size_t(i - 1)].push_back(fi);
            }
    return t;
}

FaceNamesPtr completeNames(const TopoDS_Shape& shape, const FaceNamesPtr& names, const std::string& fid)
{
    TopTools_IndexedMapOfShape faces;
    TopExp::MapShapes(shape, TopAbs_FACE, faces);
    auto out = std::make_shared<FaceNames>(names ? *names : FaceNames());
    for (int i = 1; i <= faces.Extent(); ++i)
        if (!out->find(faces(i)))
            out->add(faces(i), fid + ":face" + std::to_string(i - 1));
    return out;
}

FaceNamesPtr propagateNames(const TopoDS_Shape& result, const std::vector<NamedShape>& inputs,
                            const Handle(BRepTools_History)& history, const std::string& fid,
                            const std::string& tag, const FaceNames* extra)
{
    auto out = std::make_shared<FaceNames>();
    TopTools_IndexedMapOfShape resFaces;
    TopExp::MapShapes(result, TopAbs_FACE, resFaces);
    auto put = [&](const TopoDS_Shape& f, const std::vector<std::string>& names) {
        if (f.ShapeType() == TopAbs_FACE && resFaces.Contains(f))
            out->add(f, names);
    };
    if (extra)
        for (int i = 1; i <= resFaces.Extent(); ++i)
            if (const auto* n = extra->find(resFaces(i)))
                out->add(resFaces(i), *n);

    for (const NamedShape& in : inputs) {
        const auto topo = buildTopology(in);
        for (int i = 1; i <= topo->faces.Extent(); ++i) {
            const TopoDS_Shape& f = topo->faces(i);
            const auto& names = topo->faceNames[size_t(i - 1)];
            if (history.IsNull()) {
                put(f, names);
                continue;
            }
            const TopTools_ListOfShape& mods = history->Modified(f);
            if (mods.IsEmpty()) {
                if (!history->IsRemoved(f))
                    put(f, names);
            } else {
                for (const TopoDS_Shape& m : mods)
                    put(m, names);
            }
            for (const TopoDS_Shape& g : history->Generated(f))
                put(g, {compactName(fid + ":" + tag + "(" + names.front() + ")")});
        }
        if (history.IsNull())
            continue;
        for (int i = 1; i <= topo->edges.Extent(); ++i) {
            const TopTools_ListOfShape& gens = history->Generated(topo->edges(i));
            if (gens.IsEmpty())
                continue;
            const std::string n = compactName(fid + ":" + tag + "(" + topo->edgeKeyText(i - 1) + ")");
            for (const TopoDS_Shape& g : gens)
                put(g, {n});
        }
        for (int i = 1; i <= topo->vertices.Extent(); ++i) {
            const TopTools_ListOfShape& gens = history->Generated(topo->vertices(i));
            if (gens.IsEmpty())
                continue;
            const std::string n = compactName(fid + ":" + tag + "-corner(" + topo->vertexKeyText(i - 1) + ")");
            for (const TopoDS_Shape& g : gens)
                put(g, {n});
        }
    }
    return completeNames(result, out, fid);
}

FaceNamesPtr prefixedNames(const TopoDS_Shape& copy, const NamedShape& original,
                           const Handle(BRepTools_History)& history, const std::string& prefix)
{
    auto out = std::make_shared<FaceNames>();
    TopTools_IndexedMapOfShape resFaces;
    TopExp::MapShapes(copy, TopAbs_FACE, resFaces);
    const auto topo = buildTopology(original);
    for (int i = 1; i <= topo->faces.Extent(); ++i) {
        std::vector<std::string> names;
        for (const auto& n : topo->faceNames[size_t(i - 1)])
            names.push_back(compactName(prefix + "/" + n));
        const TopTools_ListOfShape& mods = history->Modified(topo->faces(i));
        for (const TopoDS_Shape& m : mods)
            if (resFaces.Contains(m))
                out->add(m, names);
        if (mods.IsEmpty() && resFaces.Contains(topo->faces(i)))
            out->add(topo->faces(i), names);
    }
    return completeNames(copy, out, prefix.substr(0, prefix.find(':')));
}

// ---- Geometry signatures ---------------------------------------------------------------

namespace {

struct Sig {
    std::string type;
    gp_Pnt c;
    double size = 0;
    bool hasDir = false;
    gp_Dir dir;
    bool hasR = false;
    double r = 0;
    bool hasLoc = false;   // a point on the carrier (plane origin, axis point)
    gp_Pnt loc;
    // Planes: mirrored, a face on a left-handed plane (its outward normal the plane axis reversed: older builds stored that
    // axis as the normal); legacyNormal, a stored signature written before that was known (no "n" in it), its normal then
    // the axis as it was read, so a mirrored face is compared with the normal those builds gave it.
    bool mirrored = false, legacyNormal = false;
};

// Directions up to sign: the one with its first significant component positive.
gp_Dir canonical(gp_Dir d)
{
    const double c[3] = {d.X(), d.Y(), d.Z()};
    for (double v : c) {
        if (std::abs(v) > 1e-9) {
            if (v < 0)
                d.Reverse();
            break;
        }
    }
    return d;
}

const char* surfaceTypeName(GeomAbs_SurfaceType t)
{
    switch (t) {
    case GeomAbs_Plane: return "plane";
    case GeomAbs_Cylinder: return "cylinder";
    case GeomAbs_Cone: return "cone";
    case GeomAbs_Sphere: return "sphere";
    case GeomAbs_Torus: return "torus";
    case GeomAbs_BezierSurface: return "bezier";
    case GeomAbs_BSplineSurface: return "bspline";
    case GeomAbs_SurfaceOfRevolution: return "revolution";
    case GeomAbs_SurfaceOfExtrusion: return "extrusion";
    case GeomAbs_OffsetSurface: return "offset";
    default: return "other";
    }
}

const char* curveTypeName(GeomAbs_CurveType t)
{
    switch (t) {
    case GeomAbs_Line: return "line";
    case GeomAbs_Circle: return "circle";
    case GeomAbs_Ellipse: return "ellipse";
    case GeomAbs_Hyperbola: return "hyperbola";
    case GeomAbs_Parabola: return "parabola";
    case GeomAbs_BezierCurve: return "bezier";
    case GeomAbs_BSplineCurve: return "bspline";
    case GeomAbs_OffsetCurve: return "offset";
    default: return "other";
    }
}

Sig faceSig(const TopoDS_Face& f)
{
    Sig s;
    BRepAdaptor_Surface a(f, false);
    s.type = surfaceTypeName(a.GetType());
    GProp_GProps p;
    BRepGProp::SurfaceProperties(f, p);
    s.c = p.CentreOfMass();
    s.size = p.Mass();
    switch (a.GetType()) {
    case GeomAbs_Plane: {
        gp_Dir n = a.Plane().Axis().Direction();
        if (!a.Plane().Direct())   // (a mirrored face: its plane's frame left-handed, its normal the other way)
            n.Reverse();
        if (f.Orientation() == TopAbs_REVERSED)
            n.Reverse();
        s.hasDir = true;
        s.mirrored = !a.Plane().Direct();
        s.dir = n;   // a plane's side matters (top vs bottom)
        s.hasLoc = true;
        s.loc = a.Plane().Location();
        break;
    }
    case GeomAbs_Cylinder:
        s.hasDir = true;
        s.dir = canonical(a.Cylinder().Axis().Direction());
        s.hasR = true;
        s.r = a.Cylinder().Radius();
        s.hasLoc = true;
        s.loc = a.Cylinder().Location();
        break;
    case GeomAbs_Cone:
        s.hasDir = true;
        s.dir = canonical(a.Cone().Axis().Direction());
        s.hasR = true;
        s.r = a.Cone().RefRadius();
        s.hasLoc = true;
        s.loc = a.Cone().Location();
        break;
    case GeomAbs_Sphere:
        s.hasR = true;
        s.r = a.Sphere().Radius();
        s.hasLoc = true;
        s.loc = a.Sphere().Location();
        break;
    case GeomAbs_Torus:
        s.hasDir = true;
        s.dir = canonical(a.Torus().Axis().Direction());
        s.hasR = true;
        s.r = a.Torus().MinorRadius();
        s.hasLoc = true;
        s.loc = a.Torus().Location();
        break;
    default:
        break;
    }
    return s;
}

Sig edgeSig(const TopoDS_Edge& e)
{
    Sig s;
    if (BRep_Tool::Degenerated(e)) {
        s.type = "degenerate";
        s.c = BRep_Tool::Pnt(TopExp::FirstVertex(e));
        return s;
    }
    BRepAdaptor_Curve a(e);
    s.type = curveTypeName(a.GetType());
    GProp_GProps p;
    BRepGProp::LinearProperties(e, p);
    s.c = p.CentreOfMass();
    s.size = p.Mass();
    switch (a.GetType()) {
    case GeomAbs_Line:
        s.hasDir = true;
        s.dir = canonical(a.Line().Direction());
        s.hasLoc = true;
        s.loc = a.Line().Location();
        break;
    case GeomAbs_Circle:
        s.hasDir = true;
        s.dir = canonical(a.Circle().Axis().Direction());
        s.hasR = true;
        s.r = a.Circle().Radius();
        s.hasLoc = true;
        s.loc = a.Circle().Location();
        break;
    case GeomAbs_Ellipse:
        s.hasDir = true;
        s.dir = canonical(a.Ellipse().Axis().Direction());
        s.hasR = true;
        s.r = a.Ellipse().MajorRadius();
        break;
    default:
        break;
    }
    return s;
}

Sig vertexSig(const TopoDS_Vertex& v)
{
    Sig s;
    s.type = "point";
    s.c = BRep_Tool::Pnt(v);
    return s;
}

Sig sigOf(const Topology& t, RefKind kind, int i)
{
    switch (kind) {
    case RefKind::Face: return faceSig(TopoDS::Face(t.faces(i + 1)));
    case RefKind::Edge: return edgeSig(TopoDS::Edge(t.edges(i + 1)));
    case RefKind::Vertex: return vertexSig(TopoDS::Vertex(t.vertices(i + 1)));
    }
    return {};
}

Json pnt(const gp_Pnt& p) { return Json::array({p.X(), p.Y(), p.Z()}); }
Json dirJ(const gp_Dir& d) { return Json::array({d.X(), d.Y(), d.Z()}); }

Json sigJson(const Sig& s)
{
    Json j{{"type", s.type}, {"c", pnt(s.c)}, {"size", s.size}};
    if (s.hasDir)
        j["dir"] = dirJ(s.dir);
    if (s.type == "plane")
        j["n"] = 1;   // (the outward normal, a mirrored face's too: see Sig::legacyNormal)
    if (s.hasR)
        j["r"] = s.r;
    return j;
}

Sig sigFromJson(const Json& j)
{
    Sig s;
    if (!j.is_object())
        return s;
    s.type = j.value("type", "");
    if (j.contains("c") && j["c"].is_array() && j["c"].size() == 3)
        s.c = gp_Pnt(j["c"][0].get<double>(), j["c"][1].get<double>(), j["c"][2].get<double>());
    s.size = j.value("size", 0.0);
    if (j.contains("dir") && j["dir"].is_array() && j["dir"].size() == 3) {
        const gp_Vec v(j["dir"][0].get<double>(), j["dir"][1].get<double>(), j["dir"][2].get<double>());
        if (v.Magnitude() > 1e-12) {
            s.hasDir = true;
            s.dir = gp_Dir(v);
        }
    }
    s.legacyNormal = s.type == "plane" && !j.contains("n");
    if (j.contains("r")) {
        s.hasR = true;
        s.r = j["r"].get<double>();
    }
    return s;
}

// a: what's wanted (stored), b: what's there.
double angleBetween(const Sig& a, const Sig& b, bool signedDir)
{
    if (!a.hasDir || !b.hasDir)
        return 0;
    // (a stored signature from before mirrored faces' normals were turned out: the normal those builds gave such a face)
    const gp_Dir have = a.legacyNormal && b.mirrored ? b.dir.Reversed() : b.dir;
    double c = a.dir.Dot(have);
    if (!signedDir)
        c = std::abs(c);
    return std::acos(std::clamp(c, -1.0, 1.0));
}

// How far apart two signatures are (0 = the same), relative to the body's size.
double sigDistance(const Sig& want, const Sig& have, double scale)
{
    if (want.type != have.type)
        return 1e9;
    scale = std::max(scale, 1e-6);
    double d = want.c.Distance(have.c) / scale;
    d += angleBetween(want, have, want.type == "plane") / kPi;
    if (want.hasR && have.hasR)
        d += std::abs(want.r - have.r) / scale;
    const double sz = std::max(want.size, have.size);
    if (sz > 1e-12)
        d += 0.25 * std::abs(want.size - have.size) / sz;
    return d;
}

// Do two elements lie on the same carrier (plane, cylinder, line, circle)? Pieces of one
// split face or edge do.
bool sameCarrier(const Sig& a, const Sig& b)
{
    if (a.type != b.type || !a.hasLoc || !b.hasLoc || !a.hasDir || !b.hasDir)
        return false;
    const double tol = 1e-6 * std::max({1.0, a.c.Distance(gp_Pnt(0, 0, 0)), b.c.Distance(gp_Pnt(0, 0, 0))});
    if (std::abs(std::abs(a.dir.Dot(b.dir)) - 1) > 1e-9)
        return false;
    if (a.type == "plane") {
        if (a.dir.Dot(b.dir) < 0)
            return false;
        return std::abs(gp_Vec(a.loc, b.loc).Dot(gp_Vec(a.dir))) < tol;
    }
    if (a.hasR && std::abs(a.r - b.r) > tol)
        return false;
    if (a.type == "circle" || a.type == "sphere" || a.type == "torus")
        return a.loc.Distance(b.loc) < tol;
    // Lines, cylinders, cones: same axis line.
    const gp_Vec ab(a.loc, b.loc);
    return ab.Crossed(gp_Vec(a.dir)).Magnitude() < tol;
}

double bodyScale(const TopoDS_Shape& s)
{
    Bnd_Box box;
    BRepBndLib::Add(s, box, false);
    return box.IsVoid() ? 1.0 : std::max(1e-3, std::sqrt(box.SquareExtent()));
}

std::vector<std::string> strings(const Json& j)
{
    std::vector<std::string> out;
    if (j.is_array())
        for (const Json& v : j)
            if (v.is_string())
                out.push_back(v.get<std::string>());
    return out;
}

bool hasName(const std::vector<std::string>& names, const std::string& n)
{
    return std::find(names.begin(), names.end(), n) != names.end();
}

std::vector<std::string> contextOf(const Topology& t, RefKind kind, int i)
{
    std::set<std::string> ctx;
    switch (kind) {
    case RefKind::Face:
        for (int n : t.faceNeighbors[size_t(i)])
            ctx.insert(t.primary(n));
        break;
    case RefKind::Edge: {
        const auto& own = t.edgeFaces[size_t(i)];
        for (int v : t.edgeVertices[size_t(i)])
            if (v >= 0)
                for (int f : t.vertexFaces[size_t(v)])
                    if (std::find(own.begin(), own.end(), f) == own.end())
                        ctx.insert(t.primary(f));
        break;
    }
    case RefKind::Vertex:
        break;
    }
    return {ctx.begin(), ctx.end()};
}

// How many of the context names an element's neighbourhood has (any alias counts).
int contextScore(const Topology& t, RefKind kind, int i, const std::vector<std::string>& want)
{
    if (want.empty())
        return 0;
    std::set<std::string> have;
    auto addFace = [&](int f) {
        for (const auto& n : t.faceNames[size_t(f)])
            have.insert(n);
    };
    switch (kind) {
    case RefKind::Face:
        for (int n : t.faceNeighbors[size_t(i)])
            addFace(n);
        break;
    case RefKind::Edge:
        for (int v : t.edgeVertices[size_t(i)])
            if (v >= 0)
                for (int f : t.vertexFaces[size_t(v)])
                    addFace(f);
        break;
    case RefKind::Vertex:
        break;
    }
    int s = 0;
    for (const auto& n : want)
        s += have.count(n) ? 1 : 0;
    return s;
}

std::vector<std::vector<std::string>> nameLists(const Json& j)
{
    std::vector<std::vector<std::string>> out;
    if (j.is_array())
        for (const Json& v : j)
            out.push_back(strings(v));
    return out;
}

// Candidates in one body by name, each with how many of the wanted aliases it has.
std::vector<std::pair<int, int>> byName(const Topology& t, RefKind kind, const Json& e)
{
    std::vector<std::pair<int, int>> out;   // (index, alias score)
    if (kind == RefKind::Face) {
        const auto names = strings(e.value("names", Json::array()));
        if (names.empty())
            return out;
        for (int f = 0; f < int(t.faceNames.size()); ++f) {
            const auto& have = t.faceNames[size_t(f)];
            if (!hasName(have, names.front()))
                continue;
            int score = 0;
            for (const auto& n : names)
                score += hasName(have, n) ? 1 : 0;
            out.emplace_back(f, score);
        }
        return out;
    }
    const auto want = nameLists(e.value("faces", Json::array()));
    if (want.empty())
        return out;
    // Each wanted face (by its primary name) must be matched by a distinct face of the element.
    auto match = [&](const std::vector<int>& faces, int& score) {
        if (faces.size() != want.size() && !(kind == RefKind::Vertex && faces.size() >= want.size()))
            return false;
        std::vector<bool> used(faces.size(), false);
        score = 0;
        for (const auto& w : want) {
            if (w.empty())
                return false;
            int best = -1, bestScore = -1;
            for (size_t k = 0; k < faces.size(); ++k) {
                if (used[k] || !hasName(t.faceNames[size_t(faces[k])], w.front()))
                    continue;
                int s = 0;
                for (const auto& n : w)
                    s += hasName(t.faceNames[size_t(faces[k])], n) ? 1 : 0;
                if (s > bestScore) {
                    best = int(k);
                    bestScore = s;
                }
            }
            if (best < 0)
                return false;
            used[size_t(best)] = true;
            score += bestScore;
        }
        return true;
    };
    if (kind == RefKind::Edge) {
        for (int i = 0; i < int(t.edgeFaces.size()); ++i) {
            int score = 0;
            if (match(t.edgeFaces[size_t(i)], score))
                out.emplace_back(i, score);
        }
    } else {
        for (int i = 0; i < int(t.vertexFaces.size()); ++i) {
            int score = 0;
            if (match(t.vertexFaces[size_t(i)], score))
                out.emplace_back(i, score);
        }
    }
    return out;
}

int countOf(const Topology& t, RefKind kind)
{
    switch (kind) {
    case RefKind::Face: return t.faces.Extent();
    case RefKind::Edge: return t.edges.Extent();
    case RefKind::Vertex: return t.vertices.Extent();
    }
    return 0;
}

const Body* findBody(const ModelState& state, const std::string& ref)
{
    if (const Body* b = state.body(ref))
        return b;
    for (const auto& b : state.bodies)
        if (b->name == ref || b->defaultName() == ref)
            return b.get();
    return nullptr;
}

} // namespace

const char* refKindName(RefKind k)
{
    switch (k) {
    case RefKind::Face: return "face";
    case RefKind::Edge: return "edge";
    case RefKind::Vertex: return "vertex";
    }
    return "?";
}

// ---- References ------------------------------------------------------------------------

Json makeReference(const Body& body, RefKind kind, int index)
{
    const auto t = body.topology();
    if (index < 0 || index >= countOf(*t, kind))
        throw std::runtime_error(std::string("body ") + body.name + " has no " + refKindName(kind) + " " +
                                 std::to_string(index));
    Json e;
    if (kind == RefKind::Face) {
        e["names"] = t->faceNames[size_t(index)];
    } else {
        const auto& faces = kind == RefKind::Edge ? t->edgeFaces[size_t(index)] : t->vertexFaces[size_t(index)];
        std::vector<std::vector<std::string>> lists;
        for (int f : faces)
            lists.push_back(t->faceNames[size_t(f)]);
        if (kind == RefKind::Vertex) {   // distinct faces only
            std::sort(lists.begin(), lists.end());
            lists.erase(std::unique(lists.begin(), lists.end()), lists.end());
        }
        std::sort(lists.begin(), lists.end(), [](const auto& a, const auto& b) { return a.front() < b.front(); });
        e["faces"] = lists;
    }
    e["ctx"] = contextOf(*t, kind, index);
    e["sig"] = sigJson(sigOf(*t, kind, index));
    Json r{{"body", body.id}};
    r[refKindName(kind)] = std::move(e);
    return r;
}

bool isRawReference(const Json& j)
{
    if (!j.is_object() || !j.contains("body") || !j["body"].is_string())
        return false;
    for (const char* k : {"face", "edge", "vertex"})
        if (j.contains(k) && j[k].is_number_integer())
            return true;
    if (j.contains("kind") && j.contains("topo") && j["topo"].is_number_integer()) {
        const std::string kind = j["kind"].is_string() ? j["kind"].get<std::string>() : "";
        return kind == "face" || kind == "edge" || kind == "vertex";
    }
    return false;
}

bool bindReferences(Json& data, const ModelState& state)
{
    bool changed = false;
    if (isRawReference(data)) {
        // A body picked in an occurrence: "<body>@<path>", or the path beside it.
        std::string bodyRef = data["body"].get<std::string>();
        std::string occurrence = data.value("occurrence", std::string());
        if (const size_t at = bodyRef.find('@'); at != std::string::npos) {
            occurrence = bodyRef.substr(at + 1);
            bodyRef.resize(at);
        }
        const Body* b = findBody(state, bodyRef);
        if (!b)
            throw std::runtime_error("no body '" + bodyRef + "' here (before this feature)");
        RefKind kind = RefKind::Face;
        int index = -1;
        if (data.contains("kind") && data.contains("topo")) {
            const std::string k = data["kind"].get<std::string>();
            kind = k == "edge" ? RefKind::Edge : k == "vertex" ? RefKind::Vertex : RefKind::Face;
            index = data["topo"].get<int>();
        } else {
            for (RefKind k : {RefKind::Face, RefKind::Edge, RefKind::Vertex})
                if (data.contains(refKindName(k)) && data[refKindName(k)].is_number_integer()) {
                    kind = k;
                    index = data[refKindName(k)].get<int>();
                }
        }
        data = makeReference(*b, kind, index);
        if (!occurrence.empty())
            data["occurrence"] = occurrence;
        return true;
    }
    if (data.is_object()) {
        for (auto it = data.begin(); it != data.end(); ++it)
            changed = bindReferences(it.value(), state) || changed;
    } else if (data.is_array()) {
        for (Json& v : data)
            changed = bindReferences(v, state) || changed;
    }
    return changed;
}

Resolved resolveReference(const ModelState& state, const Json& ref)
{
    Resolved out;
    if (!ref.is_object() || !ref.contains("body")) {
        out.how = "lost";
        out.message = "not a reference: " + ref.dump();
        return out;
    }
    const Json* e = nullptr;
    for (RefKind k : {RefKind::Face, RefKind::Edge, RefKind::Vertex})
        if (ref.contains(refKindName(k)) && ref[refKindName(k)].is_object()) {
            out.kind = k;
            e = &ref[refKindName(k)];
        }
    if (!e) {
        out.how = "lost";
        out.message = "a reference without a face, edge or vertex";
        return out;
    }
    const std::string hint = ref["body"].is_string() ? ref["body"].get<std::string>() : "";
    const Sig want = sigFromJson(e->value("sig", Json::object()));
    const auto ctx = strings(e->value("ctx", Json::array()));
    const char* kindName = refKindName(out.kind);

    // Bodies to search: the hint first.
    std::vector<const Body*> order;
    if (const Body* b = state.body(hint))
        order.push_back(b);
    for (const auto& b : state.bodies)
        if (b->id != hint)
            order.push_back(b.get());

    for (const Body* b : order) {
        const auto t = b->topology();
        auto cands = byName(*t, out.kind, *e);
        if (cands.empty())
            continue;
        out.body = b->id;
        const double scale = bodyScale(b->shape);
        if (cands.size() == 1) {
            out.topo = {cands[0].first};
            out.how = "name";
            return out;
        }
        // Several: group pieces of one carrier, score groups by aliases, context, then signature.
        struct Cand {
            int index, alias, context;
            Sig sig;
            double dist;
        };
        std::vector<Cand> cs;
        for (auto [i, alias] : cands) {
            Sig s = sigOf(*t, out.kind, i);
            cs.push_back({i, alias, contextScore(*t, out.kind, i, ctx), s, sigDistance(want, s, scale)});
        }
        struct Group {
            std::vector<int> members;
            int alias = 0, context = 0;
            double dist = 1e18;
        };
        std::vector<Group> groups;
        std::vector<bool> used(cs.size(), false);
        for (size_t i = 0; i < cs.size(); ++i) {
            if (used[i])
                continue;
            Group g;
            for (size_t j = i; j < cs.size(); ++j) {
                if (used[j] || (j != i && !(cs[j].alias == cs[i].alias && sameCarrier(cs[i].sig, cs[j].sig))))
                    continue;
                used[j] = true;
                g.members.push_back(cs[j].index);
                g.alias = std::max(g.alias, cs[j].alias);
                g.context = std::max(g.context, cs[j].context);
                g.dist = std::min(g.dist, cs[j].dist);
            }
            groups.push_back(std::move(g));
        }
        std::sort(groups.begin(), groups.end(), [](const Group& a, const Group& b) {
            if (a.alias != b.alias)
                return a.alias > b.alias;
            if (a.context != b.context)
                return a.context > b.context;
            return a.dist < b.dist;
        });
        out.topo = groups[0].members;
        std::sort(out.topo.begin(), out.topo.end());
        if (groups.size() == 1) {
            out.how = "name";
        } else if (groups[0].alias != groups[1].alias || groups[0].context != groups[1].context) {
            out.how = "context";
        } else if (out.kind == RefKind::Edge && e->contains("sig") &&
                   groups[0].dist <= 1e-7 && groups[1].dist > 1e-6) {
            // Two short edges on opposite sides of a seam can share both face names and
            // be much closer than 2% of the body size. Only one matches the pick exactly.
            out.how = "context";
        } else if (groups[1].dist - groups[0].dist > 0.02) {
            out.how = "context";   // told apart by where it is: still the named element
        } else {
            out.how = "ambiguous";
            out.message = std::string("the ") + kindName + " is ambiguous (" + std::to_string(cands.size()) +
                          " match its name): used the nearest";
        }
        return out;
    }

    // An edge gone (a chamfer or fillet on it, in the design it came from): the faces it was between are still there, and the
    // edge is the one of theirs where it was. Of the edges on those faces, of its type and direction, the one whose middle
    // (a circle's: where a joint snaps) is nearest; then the nearest in size. (Any edge anywhere could be nearer: one the
    // other side of a symmetric part, and the part flipped over.)
    if (out.kind == RefKind::Edge && e->contains("faces") && (*e)["faces"].is_array()) {
        std::set<std::string> named;
        std::vector<std::set<std::string>> groups;
        for (const Json& group : (*e)["faces"])
            if (group.is_array()) {
                groups.emplace_back();
                for (const Json& n : group)
                    if (n.is_string()) {
                        named.insert(n.get<std::string>());
                        groups.back().insert(n.get<std::string>());
                    }
            }
        double bestScore = 1e18;
        for (const Body* b : order) {
            const auto t = b->topology();
            // Only while every face it was between is still there (a face of them gone, a hole redrawn: its history changed,
            // and the nearest by shape says so).
            bool all = !groups.empty();
            for (const auto& g : groups) {
                bool here = false;
                for (size_t f = 0; f < t->faceNames.size() && !here; ++f)
                    for (const std::string& n : t->faceNames[f])
                        here = here || g.count(n);
                all = all && here;
            }
            if (!all)
                continue;
            const double scale = std::max(bodyScale(b->shape), 1e-6);
            for (int i = 0; i < t->edges.Extent(); ++i) {
                bool onNamed = false;
                for (const int f : t->edgeFaces[size_t(i)])
                    for (const std::string& n : t->faceNames[size_t(f)])
                        onNamed = onNamed || named.count(n);
                if (!onNamed)
                    continue;
                const Sig s = sigOf(*t, RefKind::Edge, i);
                if (s.type != want.type || angleBetween(want, s, false) > 2 * kPi / 180)
                    continue;
                const double moved = want.c.Distance(s.c) / scale;
                if (moved > 0.1)
                    continue;
                double score = 10 * moved;
                if (want.hasR && s.hasR)
                    score += std::abs(want.r - s.r) / scale;
                const double sz = std::max(want.size, s.size);
                if (sz > 1e-12)
                    score += 0.1 * std::abs(want.size - s.size) / sz;
                if (score < bestScore) {
                    bestScore = score;
                    out.body = b->id;
                    out.topo = {i};
                }
            }
        }
        if (!out.topo.empty()) {
            out.how = "context";   // (found by the faces it was on: no warning)
            return out;
        }
    }

    // No name matches: the nearest element of the same type, if it is close.
    double best = 1e18;
    for (const Body* b : order) {
        const auto t = b->topology();
        const double scale = bodyScale(b->shape);
        for (int i = 0; i < countOf(*t, out.kind); ++i) {
            const Sig s = sigOf(*t, out.kind, i);
            if (s.type != want.type)
                continue;
            if (want.c.Distance(s.c) > 0.1 * scale || angleBetween(want, s, want.type == "plane") > 10 * kPi / 180)
                continue;
            const double d = sigDistance(want, s, scale);
            if (d < best) {
                best = d;
                out.body = b->id;
                out.topo = {i};
            }
        }
    }
    if (!out.topo.empty()) {
        out.how = "geometry";
        out.message = std::string("a ") + kindName + " was found by its position (its history changed)";
        return out;
    }
    out.how = "lost";
    out.body.clear();
    out.message = std::string("a ") + kindName + " it used is gone";
    return out;
}

bool rebindExactReferences(Json& data, const ModelState& state)
{
    if (data.is_array()) {
        bool any = false;
        for (Json& v : data)
            any = rebindExactReferences(v, state) || any;
        return any;
    }
    if (!data.is_object())
        return false;
    const Json* e = nullptr;
    if (data.contains("body") && data["body"].is_string())
        for (RefKind k : {RefKind::Face, RefKind::Edge, RefKind::Vertex})
            if (data.contains(refKindName(k)) && data[refKindName(k)].is_object())
                e = &data[refKindName(k)];
    if (!e) {
        bool any = false;
        for (auto it = data.begin(); it != data.end(); ++it)
            any = rebindExactReferences(it.value(), state) || any;
        return any;
    }
    const Resolved r = resolveReference(state, data);
    if (r.how != "geometry" || r.topo.size() != 1)
        return false;
    const Body* b = state.body(r.body);
    if (!b || !e->contains("sig"))
        return false;
    const Sig want = sigFromJson((*e)["sig"]);
    const Sig got = sigOf(*b->topology(), r.kind, r.topo[0]);
    if (sigDistance(want, got, bodyScale(b->shape)) > 1e-6)
        return false;   // (near, not the same: left to say so)
    // Identical signatures on coincident geometry are ambiguous. Never make
    // the resolver's first candidate a permanent reference in that case.
    int matches = 0;
    const auto topology = b->topology();
    for (int i = 0; i < countOf(*topology, r.kind); ++i)
        if (sigDistance(want, sigOf(*topology, r.kind, i), bodyScale(b->shape)) <= 1e-6)
            ++matches;
    if (matches != 1)
        return false;
    Json made = makeReference(*b, r.kind, r.topo[0]);
    for (auto it = data.begin(); it != data.end(); ++it)
        if (!made.contains(it.key()) && it.key() != "face" && it.key() != "edge" && it.key() != "vertex")
            made[it.key()] = it.value();
    data = std::move(made);
    return true;
}

// ---- Describe --------------------------------------------------------------------------

Json describeTopology(const Body& body)
{
    const auto t = body.topology();
    Json faces = Json::array(), edges = Json::array();
    for (int i = 0; i < t->faces.Extent(); ++i) {
        Json j = sigJson(faceSig(TopoDS::Face(t->faces(i + 1))));
        j["topo"] = i;
        j["names"] = t->faceNames[size_t(i)];
        faces.push_back(std::move(j));
    }
    for (int i = 0; i < t->edges.Extent(); ++i) {
        const TopoDS_Edge e = TopoDS::Edge(t->edges(i + 1));
        Json j = sigJson(edgeSig(e));
        j["topo"] = i;
        j["faces"] = t->edgeFaces[size_t(i)];
        j["key"] = t->edgeKeyText(i);
        const auto& fs = t->edgeFaces[size_t(i)];
        if (fs.size() == 2 && fs[0] == fs[1])
            j["seam"] = true;
        const auto& vs = t->edgeVertices[size_t(i)];
        Json ends = Json::array();
        for (int v : vs)
            if (v >= 0)
                ends.push_back(pnt(BRep_Tool::Pnt(TopoDS::Vertex(t->vertices(v + 1)))));
        j["ends"] = ends;
        edges.push_back(std::move(j));
    }
    return {{"body", body.id}, {"faces", faces}, {"edges", edges}};
}

} // namespace cc::doc
