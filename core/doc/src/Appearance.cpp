#include "cc/doc/Appearance.h"
#include "cc/doc/Model.h"
#include "cc/doc/Regen.h"
#include "cc/kernel/SoftRender.h"

#include <BRepAdaptor_Surface.hxx>
#include <BRepAdaptor_Curve.hxx>
#include <BRepGProp.hxx>
#include <BRepTools.hxx>
#include <BRep_Tool.hxx>
#include <GProp_GProps.hxx>
#include <ShapeAnalysis_Surface.hxx>
#include <TopoDS.hxx>
#include <TopExp_Explorer.hxx>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <stdexcept>
#include <unordered_map>

namespace cc::doc {
namespace {
constexpr double pi = 3.14159265358979323846;
void require(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
double number(const Json& j, const char* key, double fallback, double lo, double hi)
{
    if (!j.contains(key)) return fallback;
    require(j[key].is_number(), "appearance values must be numbers");
    const double n = j[key].get<double>();
    require(std::isfinite(n) && n >= lo && n <= hi, "appearance value outside its allowed range");
    return n;
}

struct Chart {
    TopoDS_Face face;
    Handle(Geom_Surface) surface;
    std::unique_ptr<ShapeAnalysis_Surface> analysis;
    double u0 = 0, u1 = 1, v0 = 0, v1 = 1, su = 1, sv = 1, period = 0, vPeriod = 0;
    gp_Pnt origin;
    gp_Vec du, dv;
    mutable std::unordered_map<uint32_t, gp_Pnt2d> projected;
    explicit Chart(const Body& body, int topo) {
        const auto topology = body.topology();
        require(topo >= 0 && topo < topology->faces.Extent(), "appearance face no longer exists");
        face = TopoDS::Face(topology->faces(topo + 1));
        surface = BRep_Tool::Surface(face);
        require(!surface.IsNull(), "UV skins require B-rep faces; convert this mesh to surfaces first");
        BRepTools::UVBounds(face, u0, u1, v0, v1);
        require(std::isfinite(u0) && std::isfinite(u1) && std::isfinite(v0) && std::isfinite(v1) && u1 > u0 && v1 > v0,
                "cannot map an unbounded or degenerate face");
        analysis = std::make_unique<ShapeAnalysis_Surface>(surface);
        surface->D1((u0 + u1) * .5, (v0 + v1) * .5, origin, du, dv);
        su = std::max(du.Magnitude(), 1e-9); sv = std::max(dv.Magnitude(), 1e-9);
        if (surface->IsUPeriodic()) period = surface->UPeriod();
        if (surface->IsVPeriodic()) vPeriod = surface->VPeriod();
    }
    std::array<gp_Pnt2d, 3> triangle(const cc::kernel::MeshData& mesh, uint32_t first) const {
        std::array<gp_Pnt2d, 3> uv;
        for (int k = 0; k < 3; ++k) {
            const auto index = mesh.indices[first + k];
            if (mesh.surfaceUV.size() == mesh.vertices.size() &&
                std::isfinite(mesh.surfaceUV[index][0]) && std::isfinite(mesh.surfaceUV[index][1])) {
                uv[k] = gp_Pnt2d(mesh.surfaceUV[index][0], mesh.surfaceUV[index][1]);
            } else {
                // Legacy cached meshes have no UVs. Project each distinct node
                // once, not once for every incident triangle corner.
                auto [it, fresh] = projected.try_emplace(index);
                if (fresh) {
                    const auto& p = mesh.vertices[index];
                    it->second = analysis->ValueOfUV(gp_Pnt(p.px, p.py, p.pz), 1e-5);
                }
                uv[k] = it->second;
            }
        }
        const auto unwrap = [&](int axis, double first, double last, double cycle) {
            if (cycle <= 0) return;
            for (auto& p : uv) p.SetCoord(axis, p.Coord(axis) + std::round(((first + last) * .5 - p.Coord(axis)) / cycle) * cycle);
            const double lo = std::min({uv[0].Coord(axis), uv[1].Coord(axis), uv[2].Coord(axis)});
            const double hi = std::max({uv[0].Coord(axis), uv[1].Coord(axis), uv[2].Coord(axis)});
            if (hi - lo > cycle * .5) {
                for (auto& p : uv) if (p.Coord(axis) < hi - cycle * .5) p.SetCoord(axis, p.Coord(axis) + cycle);
                const double mid = (uv[0].Coord(axis) + uv[1].Coord(axis) + uv[2].Coord(axis)) / 3;
                if (mid > last + 1e-6) for (auto& p : uv) p.SetCoord(axis, p.Coord(axis) - cycle);
            }
        };
        unwrap(1, u0, u1, period);
        unwrap(2, v0, v1, vPeriod);
        return uv;
    }
};

void push(SurfaceTriangles& out, const cc::kernel::MeshData::Vertex& p, double u, double v)
{
    out.vertices.insert(out.vertices.end(), {p.px, p.py, p.pz, float(u), float(v)});
    out.normals.insert(out.normals.end(), {p.nx, p.ny, p.nz});
}
void write(const std::filesystem::path& path, const char* bytes, size_t size)
{
    std::ofstream file(path, std::ios::binary);
    if (!file || !file.write(bytes, std::streamsize(size))) throw std::runtime_error("cannot write " + path.string());
}
void png(const std::filesystem::path& path, const cc::kernel::RenderedImage& image)
{
    const auto bytes = cc::kernel::encodePng(image);
    write(path, reinterpret_cast<const char*>(bytes.data()), bytes.size());
}
} // namespace

Json decalFrame(const gp_Ax3& a)
{
    return {{"o", {a.Location().X(), a.Location().Y(), a.Location().Z()}},
            {"z", {a.Direction().X(), a.Direction().Y(), a.Direction().Z()}},
            {"x", {a.XDirection().X(), a.XDirection().Y(), a.XDirection().Z()}}, {"direct", a.Direct()}};
}
gp_Ax3 decalFrame(const Json& j)
{
    const auto& o = j.at("o"); const auto& z = j.at("z"); const auto& x = j.at("x");
    gp_Ax3 a(gp_Pnt(o[0], o[1], o[2]), gp_Dir(z[0], z[1], z[2]), gp_Dir(x[0], x[1], x[2]));
    if (!j.value("direct", true)) a.YReverse();
    return a;
}
void transformDecals(Json& decals, const gp_Trsf& transform)
{
    if (transform.Form() == gp_Identity) return;
    for (auto& decal : decals) decal["frame"] = decalFrame(decalFrame(decal.at("frame")).Transformed(transform));
}

Json validateSurface(const Json& j)
{
    require(j.is_object(), "surface must be an object");
    for (const auto& [key, value] : j.items())
        require(key == "roughness" || key == "metallic" || key == "texture" || key == "pattern" || key == "scale" || key == "rotation" || key == "skin",
                "unknown appearance surface property");
    number(j, "roughness", .45, 0, 1); number(j, "metallic", 0, 0, 1);
    number(j, "rotation", 0, -360000, 360000);
    if (j.contains("scale")) {
        require(j["scale"].is_array() && j["scale"].size() == 2, "texture scale must be [width, height] in mm");
        for (const Json& s : j["scale"])
            require(s.is_number() && std::isfinite(s.get<double>()) && s.get<double>() > 0 && s.get<double>() <= 1e9,
                    "texture scale must be finite and above zero");
    }
    if (j.contains("pattern")) require(j["pattern"] == "carbon_fiber" || j["pattern"] == "", "unknown texture pattern");
    if (j.contains("texture")) {
        const auto& t = j["texture"];
        require(t.is_object() && t.contains("image") && t["image"].is_string() && !t["image"].get_ref<const std::string&>().empty()
                && t["image"].get_ref<const std::string&>().size() <= 64 * 1024 * 1024, "texture needs an embedded image (maximum 48 MB)");
        require(t.contains("size") && t["size"].is_array() && t["size"].size() == 2, "texture needs its pixel size");
        for (const auto& s : t["size"]) require(s.is_number_integer() && s.get<int>() > 0 && s.get<int>() <= 8192, "texture dimensions must be 1..8192 pixels");
    }
    if (j.contains("skin")) require(j.contains("texture") && j["skin"].is_object(), "a skin needs its atlas and texture image");
    return j;
}

Appearance bodyAppearance(const Definition& def, const Body& body)
{
    Appearance out{body.look, {}, body.surface};
    if (const auto m = def.bodyMaterial.find(body.id); m != def.bodyMaterial.end())
        if (const auto* mat = findMaterial(def, m->second)) out = {mat->color, mat->name, mat->surface};
    if (const auto a = def.bodyAppearance.find(body.id); a != def.bodyAppearance.end()) out = a->second;
    return out;
}

std::string skinSignature(const Body& body)
{
    // Geometry-derived, stable across serialization and changes of tessellation.
    std::ostringstream values;
    values << std::fixed << std::setprecision(5);
    const auto topology = body.topology();
    values << topology->faces.Extent() << ':';
    for (int i = 0; i < topology->faces.Extent(); ++i) {
        Chart c(body, i);
        GProp_GProps props; BRepGProp::SurfaceProperties(c.face, props);
        values << props.Mass() << ':';
        for (TopExp_Explorer edges(c.face, TopAbs_EDGE); edges.More(); edges.Next()) {
            if (BRep_Tool::Degenerated(TopoDS::Edge(edges.Current()))) continue;
            BRepAdaptor_Curve curve(TopoDS::Edge(edges.Current()));
            for (double f : {0., .25, .5, .75, 1.}) {
                const auto p = curve.Value(curve.FirstParameter() + f * (curve.LastParameter() - curve.FirstParameter()));
                for (double n : {p.X(), p.Y(), p.Z()}) values << (std::abs(n) < .000005 ? 0.0 : n) << ',';
            }
        }
        for (double u : {c.u0, (c.u0 + c.u1) * .5, c.u1})
            for (double v : {c.v0, (c.v0 + c.v1) * .5, c.v1}) {
                const gp_Pnt p = c.surface->Value(u, v);
                for (double n : {p.X(), p.Y(), p.Z()}) values << (std::abs(n) < .000005 ? 0.0 : n) << ',';
            }
    }
    uint64_t hash = 14695981039346656037ull;
    for (unsigned char c : values.str()) { hash ^= c; hash *= 1099511628211ull; }
    std::ostringstream out; out << std::hex << hash;
    return out.str();
}

void validateSkin(const Body& body, const Json& atlas)
{
    require(atlas.is_object() && atlas.value("format", "") == "cleancad-skin/1", "not a CleanCAD skin atlas");
    require(atlas.value("signature", "") == skinSignature(body), "skin geometry changed: export a new skin template");
    const int count = body.topology()->faces.Extent();
    require(atlas.contains("charts") && atlas["charts"].is_array() && int(atlas["charts"].size()) == count, "skin atlas has missing faces");
    std::vector<bool> seen(size_t(count), false);
    for (const auto& c : atlas["charts"]) {
        require(c.is_object() && c.contains("face") && c["face"].is_number_integer(), "invalid skin face");
        int f = c["face"].get<int>();
        require(f >= 0 && f < count && !seen[size_t(f)], "invalid or duplicate skin face"); seen[size_t(f)] = true;
        require(c.contains("rect") && c["rect"].is_array() && c["rect"].size() == 4, "invalid skin chart rectangle");
        for (const auto& n : c["rect"]) require(n.is_number() && std::isfinite(n.get<double>()) && n.get<double>() >= 0 && n.get<double>() <= 1, "invalid skin chart coordinates");
        require(c["rect"][2].get<double>() > 0 && c["rect"][3].get<double>() > 0 && c["rect"][0].get<double>() + c["rect"][2].get<double>() <= 1.000001 &&
                c["rect"][1].get<double>() + c["rect"][3].get<double>() <= 1.000001, "skin chart falls outside the image");
    }
}

SurfaceTriangles appearanceTriangles(const Body& body, const cc::kernel::MeshData& mesh, int face, const Json& surface)
{
    SurfaceTriangles out;
    if (!surface.contains("texture") && !surface.contains("pattern") && !surface.contains("skin")) {
        for (const auto& f : mesh.faces) if (int(f.topoIndex) == face)
            for (uint32_t i = f.firstIndex; i < f.firstIndex + f.indexCount; ++i) push(out, mesh.vertices[mesh.indices[i]], .5, .5);
        return out;
    }
    Chart chart(body, face);
    const Json* island = nullptr;
    if (surface.contains("skin")) for (const auto& c : surface["skin"].at("charts")) if (c.at("face") == face) { island = &c; break; }
    const double sx = surface.value("scale", Json::array({10.0, 10.0}))[0].get<double>();
    const double sy = surface.value("scale", Json::array({10.0, 10.0}))[1].get<double>();
    double angle = surface.value("rotation", 0.0) * pi / 180, cs = std::cos(angle), sn = std::sin(angle);
    for (const auto& f : mesh.faces) if (int(f.topoIndex) == face)
        for (uint32_t i = f.firstIndex; i + 2 < f.firstIndex + f.indexCount; i += 3) {
            const auto uv = chart.triangle(mesh, i);
            for (int k = 0; k < 3; ++k) {
                double u = uv[k].X() - chart.u0, v = uv[k].Y() - chart.v0;
                if (island) {
                    const auto& rect = island->at("rect");
                    u = rect[0].get<double>() + std::clamp(u / (chart.u1 - chart.u0), 0.0, 1.0) * rect[2].get<double>();
                    v = rect[1].get<double>() + (1 - std::clamp(v / (chart.v1 - chart.v0), 0.0, 1.0)) * rect[3].get<double>();
                } else {
                    u *= chart.su; v *= chart.sv;
                    double x = cs * u + sn * v, y = -sn * u + cs * v;
                    u = x / sx; v = -y / sy;
                }
                push(out, mesh.vertices[mesh.indices[i + k]], u, v);
            }
        }
    return out;
}

SurfaceTriangles decalTriangles(const Body& body, const cc::kernel::MeshData& mesh, int face,
                               const gp_Ax3& frame, double width, double height, const std::string& mapping)
{
    Chart c(body, face);
    SurfaceTriangles out;
    BRepAdaptor_Surface adaptor(c.face);
    const bool wrap = mapping != "planar" && adaptor.GetType() != GeomAbs_Plane;
    gp_Vec x(frame.XDirection()), y(frame.YDirection());
    const gp_Vec shift(c.origin, frame.Location());
    const double centerU = (c.u0 + c.u1) * .5 + shift.Dot(c.du) / (c.su * c.su);
    const double centerV = (c.v0 + c.v1) * .5 + shift.Dot(c.dv) / (c.sv * c.sv);
    for (const auto& f : mesh.faces) if (int(f.topoIndex) == face)
        for (uint32_t i = f.firstIndex; i + 2 < f.firstIndex + f.indexCount; i += 3) {
            // Planar decals only need XYZ projection; no inverse surface solve.
            auto uv = wrap ? c.triangle(mesh, i) : std::array<gp_Pnt2d, 3>{};
            if (wrap && c.period > 0) {
                double mid = (uv[0].X() + uv[1].X() + uv[2].X()) / 3;
                double shiftU = std::round((centerU - mid) / c.period) * c.period;
                for (auto& p : uv) p.SetX(p.X() + shiftU);
            }
            if (wrap && c.vPeriod > 0) {
                double mid = (uv[0].Y() + uv[1].Y() + uv[2].Y()) / 3;
                double shiftV = std::round((centerV - mid) / c.vPeriod) * c.vPeriod;
                for (auto& p : uv) p.SetY(p.Y() + shiftV);
            }
            for (int k = 0; k < 3; ++k) {
                const auto& p = mesh.vertices[mesh.indices[i + k]];
                gp_Vec delta(frame.Location(), gp_Pnt(p.px, p.py, p.pz));
                if (wrap) delta = c.du * (uv[k].X() - (c.u0 + c.u1) * .5) + c.dv * (uv[k].Y() - (c.v0 + c.v1) * .5) - shift;
                push(out, p, .5 + delta.Dot(x) / width, .5 - delta.Dot(y) / height);
            }
        }
    return out;
}

Json exportSkin(const RegenResult& r, const std::string& id, const std::string& path, int resolution)
{
    require(resolution >= 64 && resolution <= 8192, "skin resolution must be 64..8192 pixels");
    const Body* body = r.finalState ? r.finalState->body(id) : nullptr;
    require(body != nullptr, "no body to export");
    const auto found = r.meshes.find(body->id);
    // Headless designs deliberately skip display tessellation. Export owns a
    // private copy so it also works without ever showing or reserving a tab.
    const auto meshOwner = found != r.meshes.end() && found->second ? found->second
        : std::make_shared<const cc::kernel::MeshData>(cc::kernel::tessellateCopy(body->shape, {}));
    const auto& mesh = *meshOwner;
    const int count = body->topology()->faces.Extent();
    require(count > 0 && count <= 4096, "skin export supports 1..4096 faces per body");
    const int columns = int(std::ceil(std::sqrt(double(count))));
    const int rows = (count + columns - 1) / columns;
    require(resolution / std::max(rows, columns) >= 12, "increase skin resolution for this many faces");
    const double cellW = 1.0 / columns, cellH = 1.0 / rows, pad = 3.0 / resolution;
    Json atlas{{"format", "cleancad-skin/1"}, {"body", body->id}, {"name", body->name}, {"signature", skinSignature(*body)},
               {"resolution", resolution}, {"charts", Json::array()}, {"origin", "top-left"}};
    for (int i = 0; i < count; ++i) {
        Chart c(*body, i);
        const double w = (c.u1 - c.u0) * c.su, h = (c.v1 - c.v0) * c.sv;
        const double scale = std::min((cellW - 2 * pad) / w, (cellH - 2 * pad) / h);
        atlas["charts"].push_back({{"face", i}, {"label", "Face " + std::to_string(i + 1)},
                                  {"rect", {i % columns * cellW + (cellW - w * scale) / 2,
                                            i / columns * cellH + (cellH - h * scale) / 2, w * scale, h * scale}},
                                  {"uv_bounds", {c.u0, c.u1, c.v0, c.v1}}});
    }
    cc::kernel::RenderedImage paint, wire;
    paint.width = wire.width = resolution; paint.height = wire.height = resolution;
    paint.rgba.assign(size_t(resolution) * resolution * 4, 255);
    wire.rgba.assign(paint.rgba.size(), 0);
    const auto line = [&](double ax, double ay, double bx, double by) {
        const int steps = std::max(1, int(std::ceil(std::max(std::abs(bx - ax), std::abs(by - ay)))));
        for (int i = 0; i <= steps; ++i) {
            int x = int(std::round(ax + (bx - ax) * i / steps)), y = int(std::round(ay + (by - ay) * i / steps));
            if (x >= 0 && x < resolution && y >= 0 && y < resolution) {
                auto* p = &wire.rgba[(size_t(y) * resolution + x) * 4]; p[0] = p[1] = p[2] = 64; p[3] = 180;
            }
        }
    };
    std::ostringstream obj; obj << "# CleanCAD skin, mm, OBJ V origin bottom-left\n" << std::setprecision(9);
    size_t vertex = 1;
    for (int f = 0; f < count; ++f) {
        const auto triangles = appearanceTriangles(*body, mesh, f, {{"skin", atlas}});
        const auto& v = triangles.vertices;
        obj << "g Face_" << f + 1 << '\n';
        for (size_t i = 0; i + 14 < v.size(); i += 15) {
            for (int k = 0; k < 3; ++k) {
                size_t at = i + k * 5;
                obj << "v " << v[at] << ' ' << v[at+1] << ' ' << v[at+2] << '\n';
                obj << "vt " << v[at+3] << ' ' << 1 - v[at+4] << '\n';
                size_t next = i + ((k + 1) % 3) * 5;
                line(v[at+3] * (resolution-1), v[at+4] * (resolution-1), v[next+3] * (resolution-1), v[next+4] * (resolution-1));
            }
            obj << "f " << vertex << '/' << vertex << ' ' << vertex+1 << '/' << vertex+1 << ' ' << vertex+2 << '/' << vertex+2 << '\n'; vertex += 3;
        }
        const auto& rect = atlas["charts"][f]["rect"];
        cc::kernel::drawLabel(wire, rect[0].get<double>() * resolution + 3, rect[1].get<double>() * resolution + 10,
                              "Face " + std::to_string(f + 1), 1);
    }
    std::filesystem::path base = std::filesystem::u8path(path);
    base.replace_extension();
    const auto paintPath = base.string() + ".png", wirePath = base.string() + ".wire.png", atlasPath = base.string() + ".skin.json", objPath = base.string() + ".obj";
    png(paintPath, paint); png(wirePath, wire);
    const std::string metadata = atlas.dump(2), model = obj.str();
    write(atlasPath, metadata.data(), metadata.size()); write(objPath, model.data(), model.size());
    return {{"image", paintPath}, {"wire", wirePath}, {"atlas", atlasPath}, {"obj", objPath}, {"faces", count}, {"resolution", resolution}};
}
} // namespace cc::doc
