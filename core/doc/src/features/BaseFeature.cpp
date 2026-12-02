// Base features: geometry with no recipe, kept in the design as it is (Fusion's Create Base Feature, and what an
// imported file becomes). Its bodies are stored whole, so the design needs nothing else to rebuild them.
//
// BaseFeature {"bodies": [{"name": "...", "shape": <blob, kernel Exchange>, "color"?: "#rrggbb",
//                         "faces"?: [{"topo": <face index>, "color": "#rrggbb"}]}, ...],   (their looks: Body::look)
//              "source"?: <the file it came from, for the record>}
//
// A moved / scaled copy is a Move / Scale after it, as for any body.
//
// An inserted or derived design (external_design / derive, cc/doc/Project.h) may be mirrored: "mirror" (or a derive's
// "derive": {"mirror"}) is "XY" | "XZ" | "YZ" | {"plane": "XY" | "XZ" | "YZ", "offset"?: mm} | {"origin": [x, y, z], "normal":
// [x, y, z]} (in this design's coordinates: the component's). Its stored bodies are the source's as they are; the mirror is
// made when it's built (SolidWorks' Mirror Part, Fusion's mirrored derive), so an Update, which stores the source's bodies
// anew, keeps it mirrored and following the source. Each face keeps its names (a joint or feature on the mirrored copy finds
// its face again after the source changes), the solid right side out (the same volume, its normals outwards).

#include "Common.h"
#include "cc/doc/Appearance.h"

#include "cc/doc/Definition.h"
#include "cc/kernel/Exchange.h"
#include "cc/kernel/Mesh.h"
#include "cc/kernel/MeshOps.h"
#include "cc/doc/Naming.h"

#include <BRepBuilderAPI_Transform.hxx>
#include <BRep_Builder.hxx>
#include <BRep_Tool.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Compound.hxx>
#include <TopoDS_Iterator.hxx>
#include <TopoDS_Shell.hxx>
#include <TopoDS_Solid.hxx>
#include <TopExp.hxx>
#include <TopTools_IndexedMapOfShape.hxx>
#include <gp_Ax2.hxx>
#include <gp_GTrsf.hxx>
#include <gp_Trsf.hxx>

#include <optional>

#include <cstring>
#include <cstdlib>
#include <list>
#include <mutex>
#include <set>
#include <unordered_map>

namespace cc::doc::features {

std::optional<gp_Ax2> mirrorPlaneOf(const Json& m)
{
    if (m.is_null() || (m.is_boolean() && !m.get<bool>()))
        return std::nullopt;
    const auto named = [](const std::string& p) -> gp_Dir {
        if (p == "XY")
            return gp::DZ();
        if (p == "XZ")
            return gp::DY();
        if (p == "YZ")
            return gp::DX();
        throw FeatureError("'mirror': XY, XZ or YZ, or {\"origin\", \"normal\"} (got '" + p + "')");
    };
    const auto triple = [](const Json& j, const char* what) {
        if (!j.is_array() || j.size() != 3 || !j[0].is_number() || !j[1].is_number() || !j[2].is_number())
            throw FeatureError(std::string("'mirror': its ") + what + " is three numbers");
        return gp_XYZ(j[0].get<double>(), j[1].get<double>(), j[2].get<double>());
    };
    if (m.is_string())
        return gp_Ax2(gp::Origin(), named(m.get<std::string>()));
    if (m.is_object() && m.contains("plane") && m["plane"].is_string()) {
        const gp_Dir n = named(m["plane"].get<std::string>());
        const double off = m.contains("offset") && m["offset"].is_number() ? m["offset"].get<double>() : 0.0;
        return gp_Ax2(gp_Pnt(gp_XYZ(n.XYZ()) * off), n);
    }
    if (m.is_object() && m.contains("normal")) {
        const gp_XYZ n = triple(m["normal"], "normal");
        if (n.Modulus() < 1e-12)
            throw FeatureError("'mirror': its normal has no length");
        const gp_XYZ o = m.contains("origin") ? triple(m["origin"], "origin") : gp_XYZ(0, 0, 0);
        return gp_Ax2(gp_Pnt(o), gp_Dir(n));
    }
    throw FeatureError("'mirror': XY, XZ or YZ, {\"plane\", \"offset\"} or {\"origin\", \"normal\"}");
}

namespace {


struct BlobKey {
    uint64_t a = 0, b = 0;
    size_t n = 0;
    bool operator==(const BlobKey& o) const { return a == o.a && b == o.b && n == o.n; }
};
struct BlobKeyHash {
    size_t operator()(const BlobKey& k) const { return size_t(k.a ^ (k.b * 0x9E3779B97F4A7C15ULL) ^ k.n); }
};

inline uint64_t mix64(uint64_t x)
{
    x ^= x >> 33;
    x *= 0xff51afd7ed558ccdULL;
    x ^= x >> 33;
    x *= 0xc4ceb9fe1a85ec53ULL;
    x ^= x >> 33;
    return x;
}

// Two independent 64-bit lanes over 8-byte words (several GB/s: a sub-assembly's blobs are tens of MB).
BlobKey blobKey(const std::string& s)
{
    uint64_t a = 0x243F6A8885A308D3ULL ^ s.size(), b = 0x13198A2E03707344ULL + s.size();
    const char* p = s.data();
    const size_t n = s.size();
    size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        uint64_t w;
        std::memcpy(&w, p + i, 8);
        a = (a ^ (w * 0x87c37b91114253d5ULL));
        a = ((a << 31) | (a >> 33)) * 0x4cf5ad432745937fULL;
        b = (b + w) * 0x9E3779B97F4A7C15ULL;
        b ^= b >> 29;
    }
    uint64_t tail = 0;
    if (i < n)
        std::memcpy(&tail, p + i, n - i);
    a = mix64(a ^ tail);
    b = mix64(b + (tail * 0xD6E8FEB86659FD93ULL));
    return {a, b, n};
}

struct BlobShapes {
    std::mutex mutex;
    std::list<BlobKey> lru;   // most recent first
    std::unordered_map<BlobKey, std::pair<TopoDS_Shape, std::list<BlobKey>::iterator>, BlobKeyHash> shapes;
    size_t bytes = 0;   // the blobs' sizes held (a proxy for the shapes' memory)
};
BlobShapes& blobShapes()
{
    static BlobShapes s;
    return s;
}
constexpr size_t kBlobShapesBytes = size_t(768) << 20;

TopoDS_Shape storedShape(const std::string& blob)
{
    const BlobKey key = blobKey(blob);
    BlobShapes& c = blobShapes();
    {
        std::lock_guard lock(c.mutex);
        if (const auto it = c.shapes.find(key); it != c.shapes.end()) {
            c.lru.splice(c.lru.begin(), c.lru, it->second.second);
            return it->second.first;
        }
    }
    TopoDS_Shape shape = cc::kernel::shapeFromBlob(blob);
    std::lock_guard lock(c.mutex);
    if (c.shapes.count(key))
        return c.shapes[key].first;   // (read beside this one meanwhile: the first one's kept)
    c.lru.push_front(key);
    c.shapes.emplace(key, std::make_pair(shape, c.lru.begin()));
    c.bytes += blob.size();
    while (c.bytes > kBlobShapesBytes && c.lru.size() > 1) {
        const BlobKey old = c.lru.back();
        c.lru.pop_back();
        c.shapes.erase(old);
        c.bytes -= std::min(c.bytes, old.n);
    }
    return shape;
}

// The shape with every face turned over, rebuilt shell by shell (the same faces, the other way out): a mirrored solid comes out
// inside out, and turning the whole shape (its own orientation) leaves each face's normal as it was where faces are read.
TopoDS_Shape facesTurned(const TopoDS_Shape& s)
{
    BRep_Builder b;
    const auto shellTurned = [&](const TopoDS_Shape& shell) {
        TopoDS_Shell out;
        b.MakeShell(out);
        for (TopExp_Explorer f(shell, TopAbs_FACE); f.More(); f.Next())
            b.Add(out, f.Current().Reversed());
        out.Closed(BRep_Tool::IsClosed(shell));
        return out;
    };
    TopoDS_Compound all;
    b.MakeCompound(all);
    bool any = false;
    for (TopExp_Explorer so(s, TopAbs_SOLID); so.More(); so.Next()) {
        TopoDS_Solid solid;
        b.MakeSolid(solid);
        for (TopExp_Explorer sh(so.Current(), TopAbs_SHELL); sh.More(); sh.Next())
            b.Add(solid, shellTurned(sh.Current()));
        b.Add(all, solid);
        any = true;
    }
    for (TopExp_Explorer sh(s, TopAbs_SHELL, TopAbs_SOLID); sh.More(); sh.Next()) {
        b.Add(all, shellTurned(sh.Current()));
        any = true;
    }
    for (TopExp_Explorer f(s, TopAbs_FACE, TopAbs_SHELL); f.More(); f.Next()) {
        b.Add(all, f.Current().Reversed());
        any = true;
    }
    if (!any)
        return s;
    int n = 0;
    for (TopoDS_Iterator c(all); c.More(); c.Next())
        ++n;
    return n == 1 ? TopoDS_Iterator(all).Value() : TopoDS_Shape(all);
}

// A feature's mirror, if it has one (its own, or a derive's options).
std::optional<gp_Ax2> mirrorOf(const Json& d)
{
    if (d.contains("mirror"))
        return mirrorPlaneOf(d["mirror"]);
    if (d.contains("derive") && d["derive"].is_object() && d["derive"].contains("mirror"))
        return mirrorPlaneOf(d["derive"]["mirror"]);
    return std::nullopt;
}

void validateBase(const Json& d, const Definition&)
{
    if (!d.contains("bodies") || !d["bodies"].is_array() || d["bodies"].empty())
        throw FeatureError("'bodies' must be a list of stored bodies");
    for (const Json& b : d["bodies"])
        if (!b.is_object() || !b.contains("shape") || !b["shape"].is_string())
            throw FeatureError("'bodies': each needs a stored 'shape'");
}

void buildBase(BuildContext& ctx)
{
    std::set<const void*> used;   // (two bodies of one feature never share a shape: each its own faces)
    const bool linear = std::getenv("CLEANCAD_TEST_LINEAR_NEW_BODIES") != nullptr;
    const std::optional<gp_Ax2> mirror = mirrorOf(ctx.feature.data);
    for (const Json& b : ctx.feature.data["bodies"]) {
        TopoDS_Shape shape;
        try {
            shape = storedShape(b["shape"].get_ref<const std::string&>());
            if (!used.insert(shape.TShape().get()).second)
                shape = cc::kernel::shapeFromBlob(b["shape"].get<std::string>());
        } catch (const cc::kernel::ExchangeError& e) {
            throw FeatureError(e.what());
        }
        TopTools_IndexedMapOfShape faces;
        TopExp::MapShapes(shape, TopAbs_FACE, faces);
        // Mirrored: each face's image (its names and looks go with it). A mirror turns a solid inside out: the transform
        // turns every face back (BRepTools_TrsfModification on a negative transform), checked by the volume.
        std::vector<TopoDS_Shape> image;
        std::vector<int> imageIndex;   // original face index (1-based) -> the mirrored shape's
        if (mirror) {
            gp_Trsf t;
            t.SetMirror(*mirror);
            if (cc::kernel::isMeshShape(shape)) {
                shape = cc::kernel::transformMeshShape(shape, gp_GTrsf(t));
            } else {
                BRepBuilderAPI_Transform tr(shape, t, true);
                if (!tr.IsDone())
                    throw FeatureError("the mirror couldn't be made");
                for (int i = 1; i <= faces.Extent(); ++i)
                    image.push_back(tr.ModifiedShape(faces(i)));
                shape = tr.Shape();
                if (volumeOf(shape) < 0)
                    shape = facesTurned(shape);
                TopTools_IndexedMapOfShape after;
                TopExp::MapShapes(shape, TopAbs_FACE, after);
                for (const TopoDS_Shape& f : image)
                    imageIndex.push_back(after.FindIndex(f));
                faces = after;
            }
        }
        const auto faceAt = [&](int i) -> TopoDS_Shape {   // (original index, 1-based)
            if (!image.empty())
                return image[size_t(i - 1)];
            return faces(i);
        };
        // Its faces named as in the design it came from (an inserted design's: under this feature's id), so a mate on one finds
        // it again when that design changes; faces without names there (an imported file's) are named by their place.
        FaceNamesPtr names;
        if (b.contains("face_names") && b["face_names"].is_array()) {
            const Json& given = b["face_names"];
            if (int(given.size()) == faces.Extent()) {
                auto n = std::make_shared<FaceNames>();
                for (int i = 1; i <= faces.Extent(); ++i) {
                    std::vector<std::string> list;
                    for (const Json& s : given[size_t(i - 1)])
                        if (s.is_string())
                            list.push_back(ctx.feature.id + "/" + s.get<std::string>());
                    if (!list.empty())
                        n->add(faceAt(i), list);
                }
                names = std::move(n);
            }
        }
        const std::string id = ctx.addBody(shape, names);
        // How it looked in its file (an inserted design's appearances): kept with it, under this design's own.
        const bool faceLooks = b.contains("faces") && b["faces"].is_array();
        if ((b.contains("color") && b["color"].is_string()) || faceLooks || b.contains("surface") || b.contains("decals"))
            if (const Body* made = linear ? ctx.state.body(id) : ctx.state.bodies.back().get()) {
                auto look = std::make_shared<Body>(*made);
                look->look = b.value("color", std::string());
                look->surface = b.value("surface", Json::object());
                look->decals = b.value("decals", Json::array());
                if (mirror && !look->decals.empty()) {
                    gp_Trsf t; t.SetMirror(*mirror); transformDecals(look->decals, t);
                    for (auto& decal : look->decals) for (auto& face : decal["faces"]) {
                        const int topo = face.get<int>();
                        if (!imageIndex.empty() && topo >= 0 && size_t(topo) < imageIndex.size()) face = imageIndex[size_t(topo)] - 1;
                    }
                }
                if (b.contains("face_surfaces")) for (const auto& [face, surface] : b["face_surfaces"].items()) {
                    int topo = std::stoi(face);
                    if (!imageIndex.empty() && topo >= 0 && size_t(topo) < imageIndex.size()) topo = imageIndex[size_t(topo)] - 1;
                    look->faceSurfaces[topo] = surface;
                }
                if (faceLooks)
                    for (const Json& fc : b["faces"])
                        if (fc.is_object() && fc.contains("topo") && fc["topo"].is_number_integer() && fc.contains("color") && fc["color"].is_string()) {
                            int topo = fc["topo"].get<int>();
                            if (!imageIndex.empty() && topo >= 0 && size_t(topo) < imageIndex.size())
                                topo = imageIndex[size_t(topo)] - 1;
                            look->faceLooks.emplace_back(topo, fc["color"].get<std::string>());
                        }
                if (linear)
                    ctx.state.replaceBody(id, std::move(look));
                else
                    ctx.state.bodies.back() = std::move(look);
            }
    }
}

} // namespace

TopoDS_Shape storedShapeIfRead(const std::string& blob)
{
    const BlobKey key = blobKey(blob);
    BlobShapes& c = blobShapes();
    std::lock_guard lock(c.mutex);
    const auto it = c.shapes.find(key);
    return it == c.shapes.end() ? TopoDS_Shape() : it->second.first;
}

void noteStoredShape(const std::string& blob, const TopoDS_Shape& shape, bool overwrite)
{
    const BlobKey key = blobKey(blob);
    BlobShapes& c = blobShapes();
    std::lock_guard lock(c.mutex);
    // (Read before by another design: the kept state's shape wins, so this design's next build of it has the very shapes its
    // file's built.json was written from, and saving it again writes their blobs as they were. Not a design no window shows
    // (a file an Update opens): the shown design's shapes stay, with their meshes.)
    if (const auto it = c.shapes.find(key); it != c.shapes.end()) {
        if (!overwrite)
            return;
        it->second.first = shape;
        c.lru.splice(c.lru.begin(), c.lru, it->second.second);
        return;
    }
    c.lru.push_front(key);
    c.shapes.emplace(key, std::make_pair(shape, c.lru.begin()));
    c.bytes += blob.size();
    while (c.bytes > kBlobShapesBytes && c.lru.size() > 1) {
        const BlobKey old = c.lru.back();
        c.lru.pop_back();
        c.shapes.erase(old);
        c.bytes -= std::min(c.bytes, old.n);
    }
}

std::vector<FeatureType> makeExternalFeatureTypes()
{
    std::vector<FeatureType> out;
    for (const auto& [type, prefix] : {std::pair{"external_design", "Design"}, std::pair{"derive", "Derive"}}) {
        FeatureType t;
        t.type = type;
        t.namePrefix = prefix;
        t.validate = [](const Json& d, const Definition&) {
            if (!d.contains("bodies") || !d["bodies"].is_array())
                throw FeatureError("'bodies' must be a list of stored bodies");
        };
        t.build = buildBase;
        t.standalone = true;
        out.push_back(std::move(t));
    }
    return out;
}

FeatureType makeBaseFeatureType()
{
    FeatureType t;
    t.type = "base_feature";
    t.namePrefix = "Base Feature";
    t.validate = validateBase;
    t.build = buildBase;
    t.standalone = true;
    return t;
}

} // namespace cc::doc::features
