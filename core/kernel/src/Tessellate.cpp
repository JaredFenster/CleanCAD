#include "cc/kernel/Mesh.h"

#include <BRepAdaptor_Surface.hxx>
#include <BRepBndLib.hxx>
#include <BRepBuilderAPI_Copy.hxx>
#include <BRepLib_ToolTriangulatedShape.hxx>
#include <BRepLProp_SLProps.hxx>
#include <BRepAdaptor_Curve.hxx>
#include <BRepAdaptor_Surface.hxx>
#include <BRepGProp.hxx>
#include <BRepMesh_IncrementalMesh.hxx>
#include <BRep_Builder.hxx>
#include <BRep_Tool.hxx>
#include <GProp_GProps.hxx>
#include <Geom2d_Curve.hxx>
#include <TopExp_Explorer.hxx>
#include <TopTools_MapOfShape.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Compound.hxx>
#include <BRep_Tool.hxx>
#include <Bnd_Box.hxx>
#include <Poly_PolygonOnTriangulation.hxx>
#include <Poly_Polygon3D.hxx>
#include <Poly_Triangulation.hxx>
#include <TopExp.hxx>
#include <TopExp_Explorer.hxx>
#include <TopTools_IndexedDataMapOfShapeListOfShape.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Edge.hxx>
#include <TopoDS_Face.hxx>
#include <TopoDS_Shape.hxx>

#include <algorithm>
#include <utility>
#include <vector>
#include <array>
#include <cstring>
#include <cmath>
#include <unordered_map>
#include <limits>

namespace cc::kernel {

void MeshData::append(const MeshData& other, float dx, float dy, float dz)
{
    const auto base = static_cast<uint32_t>(vertices.size());
    const auto indexBase = static_cast<uint32_t>(indices.size());
    const double nan = std::numeric_limits<double>::quiet_NaN();
    if (surfaceUV.size() != vertices.size()) surfaceUV.resize(vertices.size(), {nan, nan});
    if (other.surfaceUV.size() == other.vertices.size())
        surfaceUV.insert(surfaceUV.end(), other.surfaceUV.begin(), other.surfaceUV.end());
    else surfaceUV.resize(vertices.size() + other.vertices.size(), {nan, nan});
    vertices.reserve(vertices.size() + other.vertices.size());
    for (Vertex v : other.vertices) {
        v.px += dx; v.py += dy; v.pz += dz;
        vertices.push_back(v);
    }
    indices.reserve(indices.size() + other.indices.size());
    for (uint32_t i : other.indices)
        indices.push_back(base + i);
    for (FaceRange f : other.faces)
        faces.push_back({indexBase + f.firstIndex, f.indexCount, f.topoIndex});
    const auto segmentBase = static_cast<uint32_t>(edgeSegmentCount());
    for (EdgeRange e : other.edges)
        edges.push_back({segmentBase + e.firstSegment, e.segmentCount, e.topoIndex});
    pick.reset();   // the merged mesh needs its own
    const auto silBase = static_cast<uint32_t>(silhouetteCount());
    for (SilCluster c : other.silClusters) {
        c.center[0] += dx; c.center[1] += dy; c.center[2] += dz;
        c.first += silBase;
        silClusters.push_back(c);
    }
    buildSilhouetteGroups();
    for (size_t i = 0; i < other.silhouettes.size(); i += 12) {
        const float* r = &other.silhouettes[i];
        const float rec[12] = {r[0] + dx, r[1] + dy, r[2] + dz, r[3] + dx, r[4] + dy, r[5] + dz,
                               r[6], r[7], r[8], r[9], r[10], r[11]};
        silhouettes.insert(silhouettes.end(), rec, rec + 12);
    }
    deflection = std::max(deflection, other.deflection);
    edgeLines.reserve(edgeLines.size() + other.edgeLines.size());
    for (size_t i = 0; i < other.edgeLines.size(); i += 3) {
        edgeLines.push_back(other.edgeLines[i] + dx);
        edgeLines.push_back(other.edgeLines[i + 1] + dy);
        edgeLines.push_back(other.edgeLines[i + 2] + dz);
    }
}

void MeshData::computeBounds()
{
    if (vertices.empty()) {
        boundsMin = boundsMax = {0, 0, 0};
        return;
    }
    constexpr float inf = std::numeric_limits<float>::infinity();
    boundsMin = {inf, inf, inf};
    boundsMax = {-inf, -inf, -inf};
    for (const Vertex& v : vertices) {
        const float p[3] = {v.px, v.py, v.pz};
        for (int k = 0; k < 3; ++k) {
            boundsMin[k] = std::min(boundsMin[k], p[k]);
            boundsMax[k] = std::max(boundsMax[k], p[k]);
        }
    }
}

namespace {

void pushPoint(std::vector<float>& out, const gp_Pnt& p)
{
    out.push_back(static_cast<float>(p.X()));
    out.push_back(static_cast<float>(p.Y()));
    out.push_back(static_cast<float>(p.Z()));
}

// Appends a polyline as line-list segments.
void pushPolyline(std::vector<float>& out, const std::vector<gp_Pnt>& pts)
{
    for (size_t i = 1; i < pts.size(); ++i) {
        pushPoint(out, pts[i - 1]);
        pushPoint(out, pts[i]);
    }
}

void setCone(MeshData::SilCluster& c, float halfAngle)
{
    if (halfAngle >= 1.57079633f) {
        c.sinHalf = 1.f;
        c.cosHalf = -1.f;
    } else {
        c.sinHalf = std::sin(halfAngle);
        c.cosHalf = std::cos(halfAngle);
    }
}

// Spreads the low 16 bits of x to the even bits.
uint32_t spreadBits(uint32_t x)
{
    x &= 0xffff;
    x = (x | (x << 8)) & 0x00ff00ff;
    x = (x | (x << 4)) & 0x0f0f0f0f;
    x = (x | (x << 2)) & 0x33333333;
    x = (x | (x << 1)) & 0x55555555;
    return x;
}

// A direction's place on the octahedral map, as a Morton code: nearby normals, nearby codes.
uint32_t normalKey(float x, float y, float z)
{
    const float l1 = std::abs(x) + std::abs(y) + std::abs(z);
    if (l1 < 1e-20f)
        return 0;
    float u = x / l1, v = y / l1;
    if (z < 0) {
        const float pu = u, pv = v;
        u = (1.f - std::abs(pv)) * (pu >= 0 ? 1.f : -1.f);
        v = (1.f - std::abs(pu)) * (pv >= 0 ? 1.f : -1.f);
    }
    const auto q = [](float t) { return uint32_t(std::clamp((t * 0.5f + 0.5f) * 65535.f, 0.f, 65535.f)); };
    return spreadBits(q(u)) | (spreadBits(q(v)) << 1);
}

// Appends one face's silhouette candidates (12 floats each), sorted by normal and cut into
// clusters with a normal cone and a bounding sphere.
void appendSilhouetteClusters(MeshData& mesh, const std::vector<float>& recs)
{
    constexpr size_t kClusterSize = MeshData::kSilClusterMax;
    const float kCosSpread = std::cos(0.25f);   // normals within ~14 degrees of the cluster's first
    const size_t n = recs.size() / 12;
    if (n == 0)
        return;
    std::vector<std::pair<uint32_t, uint32_t>> order(n);   // (key, candidate)
    for (size_t i = 0; i < n; ++i) {
        const float* r = &recs[i * 12];
        order[i] = {normalKey(r[6] + r[9], r[7] + r[10], r[8] + r[11]), uint32_t(i)};
    }
    std::sort(order.begin(), order.end());

    const auto base = static_cast<uint32_t>(mesh.silhouetteCount());
    mesh.silhouettes.reserve(mesh.silhouettes.size() + recs.size());
    for (const auto& [key, i] : order)
        mesh.silhouettes.insert(mesh.silhouettes.end(), &recs[i * 12], &recs[i * 12] + 12);

    for (size_t first = 0, count = 0; first < n; first += count) {
        const float* r0 = &mesh.silhouettes[(base + first) * 12];
        // Grow while the normals stay near the seed's: tight cones cull well.
        float seed[3] = {r0[6] + r0[9], r0[7] + r0[10], r0[8] + r0[11]};
        const float sl = std::sqrt(seed[0] * seed[0] + seed[1] * seed[1] + seed[2] * seed[2]);
        for (float& x : seed)
            x = sl > 1e-12f ? x / sl : 0.f;
        count = 1;
        while (count < kClusterSize && first + count < n) {
            const float* r = r0 + count * 12;
            if (seed[0] * r[6] + seed[1] * r[7] + seed[2] * r[8] < kCosSpread ||
                seed[0] * r[9] + seed[1] * r[10] + seed[2] * r[11] < kCosSpread)
                break;
            ++count;
        }
        double ax = 0, ay = 0, az = 0;
        float lo[3] = {r0[0], r0[1], r0[2]}, hi[3] = {r0[0], r0[1], r0[2]};
        for (size_t k = 0; k < count; ++k) {
            const float* r = r0 + k * 12;
            ax += r[6] + r[9]; ay += r[7] + r[10]; az += r[8] + r[11];
            for (int e = 0; e < 2; ++e)
                for (int c = 0; c < 3; ++c) {
                    lo[c] = std::min(lo[c], r[e * 3 + c]);
                    hi[c] = std::max(hi[c], r[e * 3 + c]);
                }
        }
        MeshData::SilCluster cl{};
        cl.first = base + uint32_t(first);
        cl.count = uint32_t(count);
        for (int c = 0; c < 3; ++c)
            cl.center[c] = 0.5f * (lo[c] + hi[c]);
        const double len = std::sqrt(ax * ax + ay * ay + az * az);
        if (len < 1e-9) {
            cl.axis[2] = 1.f;
            setCone(cl, 4.f);   // normals all round: any view
        } else {
            cl.axis[0] = float(ax / len); cl.axis[1] = float(ay / len); cl.axis[2] = float(az / len);
            float minDot = 1.f;
            for (size_t k = 0; k < count; ++k)
                for (int e = 0; e < 2; ++e) {
                    const float* nn = r0 + k * 12 + 6 + e * 3;
                    minDot = std::min(minDot, cl.axis[0] * nn[0] + cl.axis[1] * nn[1] + cl.axis[2] * nn[2]);
                }
            setCone(cl, std::acos(std::clamp(minDot, -1.f, 1.f)) + 1e-3f);
        }
        float r2 = 0;
        for (size_t k = 0; k < count; ++k)
            for (int e = 0; e < 2; ++e) {
                const float* p = r0 + k * 12 + e * 3;
                const float dx = p[0] - cl.center[0], dy = p[1] - cl.center[1], dz = p[2] - cl.center[2];
                r2 = std::max(r2, dx * dx + dy * dy + dz * dz);
            }
        cl.radius = std::sqrt(r2) * 1.0001f + 1e-6f;
        mesh.silClusters.push_back(cl);
    }
}

} // namespace

void MeshData::buildSilhouetteGroups()
{
    // Clusters sorted by cone axis (across faces; each still names its own candidates), then
    // runs of 16 of them, each with a cone and a sphere that hold its clusters' cones and
    // spheres. Clusters for any view go last, together.
    constexpr size_t kGroupSize = 16;
    std::stable_sort(silClusters.begin(), silClusters.end(), [](const SilCluster& a, const SilCluster& b) {
        const bool anyA = a.cosHalf <= 0.f, anyB = b.cosHalf <= 0.f;
        if (anyA != anyB)
            return anyB;
        return normalKey(a.axis[0], a.axis[1], a.axis[2]) < normalKey(b.axis[0], b.axis[1], b.axis[2]);
    });
    silGroups.clear();
    for (size_t first = 0; first < silClusters.size(); first += kGroupSize) {
        const size_t count = std::min(kGroupSize, silClusters.size() - first);
        const SilCluster* cs = &silClusters[first];
        SilCluster g{};
        g.first = uint32_t(first);
        g.count = uint32_t(count);
        double ax = 0, ay = 0, az = 0;
        bool any = false;
        float lo[3], hi[3];
        for (int k = 0; k < 3; ++k) {
            lo[k] = cs[0].center[k] - cs[0].radius;
            hi[k] = cs[0].center[k] + cs[0].radius;
        }
        for (size_t i = 0; i < count; ++i) {
            const SilCluster& c = cs[i];
            any = any || c.cosHalf <= 0.f;
            ax += double(c.axis[0]) * c.count;
            ay += double(c.axis[1]) * c.count;
            az += double(c.axis[2]) * c.count;
            for (int k = 0; k < 3; ++k) {
                lo[k] = std::min(lo[k], c.center[k] - c.radius);
                hi[k] = std::max(hi[k], c.center[k] + c.radius);
            }
        }
        for (int k = 0; k < 3; ++k)
            g.center[k] = 0.5f * (lo[k] + hi[k]);
        float r = 0;
        for (size_t i = 0; i < count; ++i) {
            const SilCluster& c = cs[i];
            const float dx = c.center[0] - g.center[0], dy = c.center[1] - g.center[1], dz = c.center[2] - g.center[2];
            r = std::max(r, std::sqrt(dx * dx + dy * dy + dz * dz) + c.radius);
        }
        g.radius = r * 1.0001f + 1e-6f;
        const double len = std::sqrt(ax * ax + ay * ay + az * az);
        if (any || len < 1e-9) {
            g.axis[2] = 1.f;
            setCone(g, 4.f);
        } else {
            g.axis[0] = float(ax / len);
            g.axis[1] = float(ay / len);
            g.axis[2] = float(az / len);
            float half = 0;
            for (size_t i = 0; i < count; ++i) {
                const SilCluster& c = cs[i];
                const float d = g.axis[0] * c.axis[0] + g.axis[1] * c.axis[1] + g.axis[2] * c.axis[2];
                half = std::max(half, std::acos(std::clamp(d, -1.f, 1.f)) + std::atan2(c.sinHalf, c.cosHalf));
            }
            setCone(g, half + 1e-3f);
        }
        silGroups.push_back(g);
    }
}

namespace {

// The test below with the cone widened by a margin (given as its sine and cosine).
bool clusterVisible(const MeshData::SilCluster& c, const float eye[3], const float toEye[3], bool orthographic,
                    float sinM, float cosM)
{
    // Visible if some normal in the cone is perpendicular to some direction to the eye: with h the
    // cone's half angle and a the sphere's angular radius seen from the eye, the axis is within
    // h + a of perpendicular to the direction to the centre.
    if (c.cosHalf <= 0.f)
        return true;
    const float sinH = c.sinHalf * cosM + c.cosHalf * sinM;
    const float cosH = c.cosHalf * cosM - c.sinHalf * sinM;
    if (cosH <= 0.f)
        return true;
    float v[3] = {toEye[0], toEye[1], toEye[2]};
    float sinA = 0.f, cosA = 1.f, dist = 1.f;
    if (!orthographic) {
        for (int k = 0; k < 3; ++k)
            v[k] = eye[k] - c.center[k];
        const float d2 = v[0] * v[0] + v[1] * v[1] + v[2] * v[2];
        if (d2 <= c.radius * c.radius)
            return true;
        dist = std::sqrt(d2);
        sinA = c.radius / dist;
        cosA = std::sqrt(1.f - sinA * sinA);
    }
    if (cosH * cosA - sinH * sinA <= 0.f)   // h + a >= 90 degrees
        return true;
    const float sinSum = sinH * cosA + cosH * sinA;
    return std::abs(c.axis[0] * v[0] + c.axis[1] * v[1] + c.axis[2] * v[2]) <= sinSum * dist;
}

} // namespace

bool silhouetteClusterVisible(const MeshData::SilCluster& c, const float eye[3], const float toEye[3],
                              bool orthographic, float margin)
{
    return clusterVisible(c, eye, toEye, orthographic, std::sin(margin), std::cos(margin));
}

void visibleSilhouetteClusters(const MeshData& mesh, const float eye[3], const float toEye[3], bool orthographic,
                               std::vector<uint32_t>& out, float margin)
{
    out.clear();
    const float sinM = std::sin(margin), cosM = std::cos(margin);
    for (const auto& g : mesh.silGroups) {
        if (!clusterVisible(g, eye, toEye, orthographic, sinM, cosM))
            continue;
        for (uint32_t i = g.first; i < g.first + g.count; ++i)
            if (clusterVisible(mesh.silClusters[i], eye, toEye, orthographic, sinM, cosM))
                out.push_back(i);
    }
}


double autoDeflection(const TopoDS_Shape& shape, double relative)
{
    Bnd_Box box;
    BRepBndLib::Add(shape, box);
    if (box.IsVoid())
        return 0.1;
    double x0, y0, z0, x1, y1, z1;
    box.Get(x0, y0, z0, x1, y1, z1);
    const double diag = std::sqrt((x1 - x0) * (x1 - x0) + (y1 - y0) * (y1 - y0) + (z1 - z0) * (z1 - z0));
    return std::clamp(diag * relative, 0.001, 5.0);
}

void meshRibbonsFinely(const TopoDS_Shape& shape, double linDefl, const TessellationParams& params)
{
    BRep_Builder builder;
    TopoDS_Compound ribbons;
    builder.MakeCompound(ribbons);
    std::vector<std::pair<double, double>> widths;   // across, area
    double total = 0;
    TopTools_MapOfShape seen;
    for (TopExp_Explorer ex(shape, TopAbs_FACE); ex.More(); ex.Next()) {
        if (!seen.Add(ex.Current()))
            continue;
        const TopoDS_Face& face = TopoDS::Face(ex.Current());
        if (BRepAdaptor_Surface(face, false).GetType() == GeomAbs_Plane)
            continue;
        bool freeForm = false;
        for (TopExp_Explorer e(face, TopAbs_EDGE); e.More() && !freeForm; e.Next()) {
            const TopoDS_Edge& edge = TopoDS::Edge(e.Current());
            if (BRep_Tool::Degenerated(edge))
                continue;
            const GeomAbs_CurveType type = BRepAdaptor_Curve(edge).GetType();
            freeForm = type != GeomAbs_Line && type != GeomAbs_Circle && type != GeomAbs_Ellipse;
        }
        if (!freeForm)
            continue;
        GProp_GProps area, length;
        BRepGProp::SurfaceProperties(face, area, 1e-2);
        BRepGProp::LinearProperties(face, length);
        if (length.Mass() <= 0)
            continue;
        const double across = 2 * area.Mass() / length.Mass();
        if (across > 60 * linDefl)
            continue;
        builder.Add(ribbons, face);
        widths.emplace_back(across, std::max(0.0, area.Mass()));
        total += std::max(0.0, area.Mass());
    }
    if (widths.empty())
        return;
    std::sort(widths.begin(), widths.end());
    double thin = widths.back().first, acc = 0;
    for (const auto& [across, area] : widths) {
        acc += area;
        if (acc >= 0.1 * total) {
            thin = across;
            break;
        }
    }
    BRepMesh_IncrementalMesh(ribbons, std::min(linDefl, std::max(thin / 10, 5e-4)), false, std::min(params.angularDeflection, 0.1),
                             params.parallel);
}

// Hide a subdivision of one smooth free-form surface, not the tangent boundary
// of a fillet. Matching normals alone also hid every spline fillet's outline.
bool isJoinOfOneSurface(const TopoDS_Edge& edge, const TopoDS_Face& a, const TopoDS_Face& b)
{
    // A closed ring between distinct faces is a real selectable boundary,
    // even for coaxial patches with identical curvature. A face's own seam
    // has already been discarded by the caller.
    if (BRep_Tool::IsClosed(edge))
        return false;
    BRepAdaptor_Surface sa(a), sb(b);
    if (sa.GetType() != GeomAbs_BSplineSurface || sb.GetType() != GeomAbs_BSplineSurface)
        return false;
    double f0, f1, g0, g1;
    Handle(Geom2d_Curve) ca = BRep_Tool::CurveOnSurface(edge, a, f0, f1);
    Handle(Geom2d_Curve) cb = BRep_Tool::CurveOnSurface(edge, b, g0, g1);
    if (ca.IsNull() || cb.IsNull())
        return false;
    const auto local = [](const BRepAdaptor_Surface& s, const TopoDS_Face& face, const gp_Pnt2d& uv,
                          gp_Vec& n, std::array<double, 9>& curvature) {
        BRepLProp_SLProps props(s, uv.X(), uv.Y(), 2, 1e-9);
        if (!props.IsNormalDefined() || !props.IsCurvatureDefined())
            return false;
        const double sign = face.Orientation() == TopAbs_REVERSED ? -1 : 1;
        n = gp_Vec(props.Normal()) * sign;
        gp_Dir hi, lo;
        props.CurvatureDirections(hi, lo);
        // Compare the curvature tensor in world coordinates. Principal values
        // alone miss differently oriented bends; parameter derivatives depend
        // on how each face was parametrized (including mirrored faces).
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j)
                curvature[size_t(i * 3 + j)] = sign *
                    (props.MaxCurvature() * hi.Coord(i + 1) * hi.Coord(j + 1) +
                     props.MinCurvature() * lo.Coord(i + 1) * lo.Coord(j + 1));
        return true;
    };
    for (const double k : {0.2, 0.5, 0.8}) {
        gp_Vec na, nb;
        std::array<double, 9> ka{}, kb{};
        if (!local(sa, a, ca->Value(f0 + (f1 - f0) * k), na, ka) ||
            !local(sb, b, cb->Value(g0 + (g1 - g0) * k), nb, kb))
            return false;
        if (na.Dot(nb) < 1.0 - 1e-7)
            return false;
        double scale = 0, delta = 0;
        for (size_t j = 0; j < ka.size(); ++j) {
            scale = std::max({scale, std::abs(ka[j]), std::abs(kb[j])});
            delta = std::max(delta, std::abs(ka[j] - kb[j]));
        }
        if (delta > 1e-6 + 1e-3 * scale)
            return false;
    }
    return true;
}

bool isMeshShape(const TopoDS_Shape& shape)
{
    bool any = false;
    for (TopExp_Explorer ex(shape, TopAbs_FACE); ex.More(); ex.Next()) {
        const TopoDS_Face& face = TopoDS::Face(ex.Current());
        TopLoc_Location loc;
        if (!BRep_Tool::Surface(face, loc).IsNull())
            return false;
        any = true;
    }
    return any;
}

namespace {

// A mesh's triangles as they are, each corner's normal the average of the triangles round it that turn by less
// than a crease: a scan or a sphere shades smooth, and a CAD part's STL keeps its corners.
void tessellateMeshShape(const TopoDS_Shape& shape, MeshData& mesh)
{
    constexpr float kCrease = 0.82f;   // cos(35 degrees)
    uint32_t faceIndex = 0;
    for (TopExp_Explorer ex(shape, TopAbs_FACE); ex.More(); ex.Next(), ++faceIndex) {
        const TopoDS_Face& face = TopoDS::Face(ex.Current());
        TopLoc_Location loc;
        const Handle(Poly_Triangulation) tri = BRep_Tool::Triangulation(face, loc);
        if (tri.IsNull() || tri->NbTriangles() == 0)
            continue;
        const gp_Trsf trsf = loc.Transformation();
        std::vector<gp_Pnt> nodes(size_t(tri->NbNodes()));
        for (int i = 1; i <= tri->NbNodes(); ++i)
            nodes[size_t(i - 1)] = tri->Node(i).Transformed(trsf);
        const int nt = tri->NbTriangles();
        std::vector<std::array<int, 3>> tris(static_cast<size_t>(nt));
        std::vector<std::array<float, 3>> normals(static_cast<size_t>(nt));
        std::vector<std::vector<int>> around(nodes.size());
        for (int t = 0; t < nt; ++t) {
            int a, b, c;
            tri->Triangle(t + 1).Get(a, b, c);
            tris[size_t(t)] = {a - 1, b - 1, c - 1};
            const gp_Vec n = gp_Vec(nodes[size_t(a - 1)], nodes[size_t(b - 1)]).Crossed(gp_Vec(nodes[size_t(a - 1)], nodes[size_t(c - 1)]));
            const double m = n.Magnitude();
            normals[size_t(t)] = m > 1e-30 ? std::array<float, 3>{float(n.X() / m), float(n.Y() / m), float(n.Z() / m)} : std::array<float, 3>{0, 0, 1};
            for (int k : tris[size_t(t)])
                around[size_t(k)].push_back(t);
        }
        const auto firstIndex = static_cast<uint32_t>(mesh.indices.size());
        mesh.vertices.reserve(mesh.vertices.size() + size_t(nt) * 3);
        mesh.indices.reserve(mesh.indices.size() + size_t(nt) * 3);
        for (int t = 0; t < nt; ++t) {
            const auto& own = normals[size_t(t)];
            for (int k : tris[size_t(t)]) {
                float nx = 0, ny = 0, nz = 0;
                for (int other : around[size_t(k)]) {
                    const auto& o = normals[size_t(other)];
                    if (own[0] * o[0] + own[1] * o[1] + own[2] * o[2] >= kCrease) {
                        nx += o[0];
                        ny += o[1];
                        nz += o[2];
                    }
                }
                const float l = std::sqrt(nx * nx + ny * ny + nz * nz);
                if (l > 1e-6f) {
                    nx /= l;
                    ny /= l;
                    nz /= l;
                } else {
                    nx = own[0];
                    ny = own[1];
                    nz = own[2];
                }
                const gp_Pnt& p = nodes[size_t(k)];
                mesh.indices.push_back(static_cast<uint32_t>(mesh.vertices.size()));
                mesh.vertices.push_back({float(p.X()), float(p.Y()), float(p.Z()), nx, ny, nz});
            }
        }
        mesh.faces.push_back({firstIndex, static_cast<uint32_t>(mesh.indices.size()) - firstIndex, faceIndex});
    }
}

} // namespace

MeshData tessellate(const TopoDS_Shape& shape, const TessellationParams& params)
{
    MeshData mesh;
    if (shape.IsNull())
        return mesh;

    const double linDefl = params.linearDeflection > 0
        ? params.linearDeflection
        : autoDeflection(shape, params.relativeDeflection);
    mesh.deflection = linDefl;
    if (isMeshShape(shape)) {
        tessellateMeshShape(shape, mesh);
        mesh.computeBounds();
        return mesh;
    }
    meshRibbonsFinely(shape, linDefl, params);
    BRepMesh_IncrementalMesh mesher(shape, linDefl, false, params.angularDeflection, params.parallel);

    // Faces -> triangles with surface normals.
    uint32_t faceIndex = 0;
    for (TopExp_Explorer ex(shape, TopAbs_FACE); ex.More(); ex.Next(), ++faceIndex) {
        const TopoDS_Face& face = TopoDS::Face(ex.Current());
        TopLoc_Location loc;
        Handle(Poly_Triangulation) tri = BRep_Tool::Triangulation(face, loc);
        if (tri.IsNull() || tri->NbTriangles() == 0)
            continue;
        if (!tri->HasNormals())
            BRepLib_ToolTriangulatedShape::ComputeNormals(face, tri);

        const gp_Trsf trsf = loc.Transformation();
        const bool identity = loc.IsIdentity();
        const bool reversed = face.Orientation() == TopAbs_REVERSED;
        const auto base = static_cast<uint32_t>(mesh.vertices.size());

        for (int i = 1; i <= tri->NbNodes(); ++i) {
            gp_Pnt p = tri->Node(i);
            gp_Dir n = tri->Normal(i);
            if (!identity) {
                p.Transform(trsf);
                n.Transform(trsf);
            }
            if (reversed)
                n.Reverse();
            mesh.vertices.push_back({static_cast<float>(p.X()), static_cast<float>(p.Y()), static_cast<float>(p.Z()),
                                     static_cast<float>(n.X()), static_cast<float>(n.Y()), static_cast<float>(n.Z())});
            const double nan = std::numeric_limits<double>::quiet_NaN();
            const gp_Pnt2d uv = tri->HasUVNodes() ? tri->UVNode(i) : gp_Pnt2d(nan, nan);
            mesh.surfaceUV.push_back({uv.X(), uv.Y()});
        }

        const auto firstIndex = static_cast<uint32_t>(mesh.indices.size());
        for (int i = 1; i <= tri->NbTriangles(); ++i) {
            int a, b, c;
            tri->Triangle(i).Get(a, b, c);
            if (reversed)
                std::swap(b, c);
            mesh.indices.push_back(base + static_cast<uint32_t>(a - 1));
            mesh.indices.push_back(base + static_cast<uint32_t>(b - 1));
            mesh.indices.push_back(base + static_cast<uint32_t>(c - 1));
        }
        mesh.faces.push_back({firstIndex, static_cast<uint32_t>(mesh.indices.size()) - firstIndex, faceIndex});

        // Silhouette candidates: on curved faces, every triangle edge shared by two triangles,
        // with both triangles' (outward) normals.
        if (BRepAdaptor_Surface(face, false).GetType() != GeomAbs_Plane) {
            std::vector<float> faceSil;
            const uint32_t nTri = (static_cast<uint32_t>(mesh.indices.size()) - firstIndex) / 3;
            auto P = [&](uint32_t vi) {
                const auto& v = mesh.vertices[vi];
                return gp_Pnt(v.px, v.py, v.pz);
            };
            std::vector<gp_Vec> triNormal(nTri);
            for (uint32_t t = 0; t < nTri; ++t) {
                const uint32_t* ix = &mesh.indices[firstIndex + t * 3];
                triNormal[t] = gp_Vec(P(ix[0]), P(ix[1])).Crossed(gp_Vec(P(ix[0]), P(ix[2])));
            }
            std::unordered_map<uint64_t, uint32_t> firstTri;   // undirected edge -> first triangle
            firstTri.reserve(nTri * 2);
            for (uint32_t t = 0; t < nTri; ++t) {
                const uint32_t* ix = &mesh.indices[firstIndex + t * 3];
                for (int k = 0; k < 3; ++k) {
                    const uint32_t i0 = ix[k], i1 = ix[(k + 1) % 3];
                    const uint64_t key = (uint64_t(std::min(i0, i1)) << 32) | std::max(i0, i1);
                    auto [it, fresh] = firstTri.emplace(key, t);
                    if (fresh)
                        continue;
                    const gp_Vec n0 = triNormal[it->second], n1 = triNormal[t];
                    if (n0.Magnitude() < 1e-20 || n1.Magnitude() < 1e-20)
                        continue;
                    const auto& a = mesh.vertices[i0];
                    const auto& b = mesh.vertices[i1];
                    const gp_Dir d0(n0), d1(n1);
                    // Coplanar neighbours (the diagonal of a flat quad, as on cylinders and
                    // extrusions) can't turn away from each other: never a silhouette.
                    if (d0.Dot(d1) > 1.0 - 1e-7)
                        continue;
                    const float rec[12] = {a.px, a.py, a.pz, b.px, b.py, b.pz,
                                           float(d0.X()), float(d0.Y()), float(d0.Z()),
                                           float(d1.X()), float(d1.Y()), float(d1.Z())};
                    faceSil.insert(faceSil.end(), rec, rec + 12);
                }
            }
            appendSilhouetteClusters(mesh, faceSil);
        }
    }

    // Edges -> polylines, taken from the face triangulation so they sit exactly on the mesh.
    TopTools_IndexedDataMapOfShapeListOfShape edgeFaces;
    TopExp::MapShapesAndAncestors(shape, TopAbs_EDGE, TopAbs_FACE, edgeFaces);
    std::vector<gp_Pnt> pts;
    for (int i = 1; i <= edgeFaces.Extent(); ++i) {
        const TopoDS_Edge& edge = TopoDS::Edge(edgeFaces.FindKey(i));
        if (BRep_Tool::Degenerated(edge))
            continue;
        const TopTools_ListOfShape& faces = edgeFaces.FindFromIndex(i);
        if (faces.IsEmpty()) {
            continue;
        }
        // Seam edges (a cylinder's closing line) are not drawn, as in Fusion.
        const TopoDS_Face& face = TopoDS::Face(faces.First());
        if (faces.Extent() == 1 && BRep_Tool::IsClosed(edge, face))
            continue;
        if (faces.Extent() == 2 && faces.First().IsSame(faces.Last()))
            continue;
        // Nor where one free-form surface only hands over to the next (a modelled thread's flank, a turn at a time): nothing there to see.
        if (faces.Extent() == 2 && isJoinOfOneSurface(edge, TopoDS::Face(faces.First()), TopoDS::Face(faces.Last())))
            continue;

        pts.clear();
        TopLoc_Location loc;
        Handle(Poly_Triangulation) tri = BRep_Tool::Triangulation(face, loc);
        if (!tri.IsNull()) {
            Handle(Poly_PolygonOnTriangulation) poly = BRep_Tool::PolygonOnTriangulation(edge, tri, loc);
            if (!poly.IsNull()) {
                const gp_Trsf trsf = loc.Transformation();
                for (int k = 1; k <= poly->NbNodes(); ++k) {
                    gp_Pnt p = tri->Node(poly->Node(k));
                    p.Transform(trsf);
                    pts.push_back(p);
                }
            }
        }
        if (pts.empty()) {
            TopLoc_Location loc3d;
            Handle(Poly_Polygon3D) poly3d = BRep_Tool::Polygon3D(edge, loc3d);
            if (!poly3d.IsNull()) {
                const gp_Trsf trsf = loc3d.Transformation();
                for (int k = 1; k <= poly3d->NbNodes(); ++k)
                    pts.push_back(poly3d->Nodes().Value(k).Transformed(trsf));
            }
        }
        if (pts.size() >= 2) {
            const auto first = static_cast<uint32_t>(mesh.edgeSegmentCount());
            pushPolyline(mesh.edgeLines, pts);
            mesh.edges.push_back({first, static_cast<uint32_t>(pts.size() - 1), static_cast<uint32_t>(i - 1)});
        }
    }

    mesh.computeBounds();
    mesh.buildSilhouetteGroups();
    return mesh;
}

MeshData tessellateCopy(const TopoDS_Shape& shape, const TessellationParams& params)
{
    // A deep copy shares nothing the mesher writes to (each copied face gets its own triangulation).
    BRepBuilderAPI_Copy copy(shape, true, false);
    return tessellate(copy.Shape(), params);
}

// ---- Binary form -----------------------------------------------------------------------

namespace {

constexpr uint32_t kMeshMagic = 0x4d434343;   // "CCCM"
constexpr uint32_t kMeshVersion = 7;   // 7: native surface UVs; v6 caches remain readable

template <typename T>
void put(std::vector<char>& out, const T& v)
{
    const char* p = reinterpret_cast<const char*>(&v);
    out.insert(out.end(), p, p + sizeof(T));
}

template <typename T>
void putVec(std::vector<char>& out, const std::vector<T>& v)
{
    put<uint64_t>(out, v.size());
    const char* p = reinterpret_cast<const char*>(v.data());
    out.insert(out.end(), p, p + v.size() * sizeof(T));
}

struct Reader {
    const char* p;
    const char* end;
    template <typename T>
    bool get(T& v)
    {
        if (size_t(end - p) < sizeof(T))
            return false;
        std::memcpy(&v, p, sizeof(T));
        p += sizeof(T);
        return true;
    }
    template <typename T>
    bool getVec(std::vector<T>& v)
    {
        uint64_t n;
        if (!get(n) || n > uint64_t(end - p) / sizeof(T))
            return false;
        v.resize(size_t(n));
        std::memcpy(v.data(), p, size_t(n) * sizeof(T));
        p += size_t(n) * sizeof(T);
        return true;
    }
};

} // namespace

std::vector<char> serialize(const MeshData& m)
{
    std::vector<char> out;
    out.reserve(64 + m.vertices.size() * sizeof(MeshData::Vertex) + m.indices.size() * 4 +
                (m.edgeLines.size() + m.silhouettes.size()) * 4);
    put(out, kMeshMagic);
    put(out, kMeshVersion);
    put(out, m.deflection);
    put(out, m.boundsMin);
    put(out, m.boundsMax);
    putVec(out, m.vertices);
    putVec(out, m.indices);
    putVec(out, m.faces);
    putVec(out, m.edgeLines);
    putVec(out, m.edges);
    putVec(out, m.silhouettes);
    putVec(out, m.silClusters);
    putVec(out, m.surfaceUV);
    return out;
}

bool deserialize(const char* data, size_t size, MeshData& m)
{
    Reader r{data, data + size};
    uint32_t magic = 0, version = 0;
    if (!r.get(magic) || magic != kMeshMagic || !r.get(version) || (version != 6 && version != kMeshVersion))
        return false;
    MeshData out;
    if (!r.get(out.deflection) || !r.get(out.boundsMin) || !r.get(out.boundsMax) || !r.getVec(out.vertices) ||
        !r.getVec(out.indices) || !r.getVec(out.faces) || !r.getVec(out.edgeLines) || !r.getVec(out.edges) ||
        !r.getVec(out.silhouettes) || !r.getVec(out.silClusters))
        return false;
    if (version >= 7 && (!r.getVec(out.surfaceUV) || (!out.surfaceUV.empty() && out.surfaceUV.size() != out.vertices.size())))
        return false;
    for (const auto& c : out.silClusters)
        if (uint64_t(c.first) + c.count > out.silhouetteCount())
            return false;
    out.buildSilhouetteGroups();
    for (uint32_t i : out.indices)
        if (i >= out.vertices.size())
            return false;
    m = std::move(out);
    return true;
}

} // namespace cc::kernel
