#include "cc/doc/Section.h"

#include "cc/doc/Assembly.h"
#include "cc/doc/Naming.h"
#include "cc/doc/Regen.h"

#include <cmath>
#include <cstdio>

#include <BRepAdaptor_Surface.hxx>
#include <GeomAbs_SurfaceType.hxx>
#include <TopoDS.hxx>
#include <gp_Pln.hxx>

namespace cc::doc {

std::optional<SectionPlane> sectionPlane(const ModelState& st, const Json& plane, double offset, bool flip)
{
    gp_Pnt at;
    gp_Dir normal;
    if (plane.is_string()) {
        const std::string name = plane.get<std::string>();
        gp_Ax3 frame;
        if (!standardPlane(name, frame)) {
            const auto it = st.planes.find(name);
            if (it == st.planes.end())
                return std::nullopt;
            frame = it->second.frame;
        }
        at = frame.Location();
        normal = frame.Direction();
    } else if (plane.is_object() && plane.contains("normal")) {
        const Json& p = plane.value("point", Json::array({0, 0, 0}));
        const Json& n = plane["normal"];
        if (!p.is_array() || p.size() != 3 || !n.is_array() || n.size() != 3)
            return std::nullopt;
        at = gp_Pnt(p[0].get<double>(), p[1].get<double>(), p[2].get<double>());
        const gp_Vec v(n[0].get<double>(), n[1].get<double>(), n[2].get<double>());
        if (v.Magnitude() < 1e-12)
            return std::nullopt;
        normal = gp_Dir(v);
    } else if (plane.is_object()) {
        const Resolved r = resolveReference(st, plane);
        const Body* b = r.body.empty() || r.topo.empty() || r.kind != RefKind::Face ? nullptr : st.body(r.body);
        if (!b)
            return std::nullopt;
        const auto topo = b->topology();
        if (r.topo.front() < 0 || r.topo.front() >= topo->faces.Extent())
            return std::nullopt;
        const TopoDS_Face face = TopoDS::Face(topo->faces.FindKey(r.topo.front() + 1));
        const BRepAdaptor_Surface s(face);
        if (s.GetType() != GeomAbs_Plane)
            return std::nullopt;
        const gp_Pln pln = s.Plane();
        at = pln.Location();
        normal = pln.Axis().Direction();
        if (face.Orientation() == TopAbs_REVERSED)
            normal.Reverse();
    } else {
        return std::nullopt;
    }
    at.Translate(gp_Vec(normal) * offset);
    if (flip)
        normal.Reverse();
    return SectionPlane{{at.X(), at.Y(), at.Z()}, {normal.X(), normal.Y(), normal.Z()}};
}

uint32_t zoneCell(const std::string& signs)
{
    uint32_t cell = 0;
    for (size_t i = 0; i < signs.size() && i < 32; ++i)
        if (signs[i] == '+')
            cell |= 1u << i;
    return cell;
}

std::string zoneSigns(uint32_t cell, size_t planes)
{
    std::string s(planes, '-');
    for (size_t i = 0; i < planes; ++i)
        if (cell & (1u << i))
            s[i] = '+';
    return s;
}

SectionCells SectionCells::planar(const SectionPlane& plane)
{
    return {{plane}, {1, 0}};
}

SectionCells SectionCells::zonal(std::vector<SectionPlane> planes, const std::vector<std::string>& removed)
{
    SectionCells c;
    if (planes.size() > cc::kernel::kMaxSlicePlanes)
        planes.resize(cc::kernel::kMaxSlicePlanes);
    c.kept.assign(size_t(1) << planes.size(), 1);
    for (const std::string& z : removed)
        if (z.size() == planes.size())
            c.kept[zoneCell(z)] = 0;
    c.planes = std::move(planes);
    return c;
}

namespace {

// Cut each physical plane once. Cutting a second time can slice the first cap's
// triangles at roundoff-sized height differences, drawing their edges as contours.
// Each analysis still addresses zones by its original plane order and orientation.
struct SectionPlaneMap {
    std::vector<size_t> bits;
    size_t reversed = 0;

    SectionPlaneMap(std::vector<SectionPlane>& unique, const std::vector<SectionPlane>& input)
    {
        for (const SectionPlane& p : input) {
            const gp_Dir normal(p.normal[0], p.normal[1], p.normal[2]);
            const gp_Pnt point(p.point[0], p.point[1], p.point[2]);
            size_t i = 0;
            for (; i < unique.size(); ++i) {
                const SectionPlane& q = unique[i];
                const gp_Dir axis(q.normal[0], q.normal[1], q.normal[2]);
                if (!normal.IsParallel(axis, 1e-12))
                    continue;
                const gp_Vec delta(point, gp_Pnt(q.point[0], q.point[1], q.point[2]));
                if (std::abs(delta.Dot(gp_Vec(axis))) > 1e-9)
                    continue;
                if (normal.Dot(axis) < 0)
                    reversed |= size_t(1) << bits.size();
                break;
            }
            if (i == unique.size())
                unique.push_back(p);
            bits.push_back(size_t(1) << i);
        }
    }

    size_t originalCell(size_t cell) const
    {
        size_t original = reversed;
        for (size_t i = 0; i < bits.size(); ++i)
            if (cell & bits[i])
                original ^= size_t(1) << i;
        return original;
    }
};

} // namespace

bool SectionCells::add(const SectionCells& other)
{
    if (other.empty())
        return true;
    std::vector<SectionPlane> unique;
    const SectionPlaneMap left(unique, planes);
    const SectionPlaneMap right(unique, other.planes);
    if (unique.size() > cc::kernel::kMaxSlicePlanes)
        return false;
    std::vector<char> both(size_t(1) << unique.size());
    for (size_t cell = 0; cell < both.size(); ++cell)
        both[cell] = (empty() || kept[left.originalCell(cell)]) && other.kept[right.originalCell(cell)];
    planes = std::move(unique);
    kept = std::move(both);
    return true;
}

std::vector<cc::kernel::SlicePlane> SectionCells::slicePlanes() const
{
    std::vector<cc::kernel::SlicePlane> out;
    for (const SectionPlane& p : planes)
        out.push_back({p.point, p.normal});
    return out;
}

std::string SectionCells::key() const
{
    std::string key;
    char text[256];
    for (const SectionPlane& p : planes) {
        std::snprintf(text, sizeof text, "%.6f,%.6f,%.6f,%.6f,%.6f,%.6f;", p.point[0], p.point[1], p.point[2], p.normal[0],
                      p.normal[1], p.normal[2]);
        key += text;
    }
    key += '|';
    for (char k : kept)
        key += k ? '1' : '0';
    return key;
}

std::optional<SectionCells> sectionCells(const ModelState& state, const SectionAnalysis& s)
{
    if (!s.zonal()) {
        const auto p = sectionPlane(state, s.plane, s.offset, s.flip);
        if (!p)
            return std::nullopt;
        return SectionCells::planar(*p);
    }
    std::vector<SectionPlane> planes;
    for (const SectionZonePlane& z : s.planes) {
        const auto p = sectionPlane(state, z.plane, z.offset, false);
        if (!p)
            return std::nullopt;
        planes.push_back(*p);
    }
    if (planes.empty())
        return std::nullopt;
    return SectionCells::zonal(std::move(planes), s.removed);
}

std::vector<SectionZone> sectionZones(const std::vector<SectionPlane>& planes, const std::vector<std::string>& removed,
                                      const std::vector<SectionMeshItem>& meshes)
{
    std::vector<SectionZone> out;
    if (planes.empty() || planes.size() > cc::kernel::kMaxSlicePlanes)
        return out;
    std::vector<SectionPlane> unique;
    const SectionPlaneMap mapping(unique, planes);
    const size_t cells = size_t(1) << planes.size();
    // Each cell's volume and moment (and, for what doesn't close, its surface's area and moment).
    std::vector<double> volume(cells, 0), area(cells, 0);
    std::vector<std::array<double, 3>> moment(cells, {0, 0, 0}), areaMoment(cells, {0, 0, 0});
    std::vector<char> seen(cells, 0);
    for (const SectionMeshItem& item : meshes) {
        if (!item.mesh || item.mesh->empty())
            continue;
        const auto& t = item.transform;
        // The planes in its coordinates: R^T (p - t), R^T n.
        std::vector<cc::kernel::SlicePlane> local;
        for (const SectionPlane& p : unique) {
            const double d[3] = {p.point[0] - t[3], p.point[1] - t[7], p.point[2] - t[11]};
            cc::kernel::SlicePlane q;
            for (int i = 0; i < 3; ++i) {
                q.point[size_t(i)] = t[size_t(i)] * d[0] + t[size_t(4 + i)] * d[1] + t[size_t(8 + i)] * d[2];
                q.normal[size_t(i)] = t[size_t(i)] * p.normal[0] + t[size_t(4 + i)] * p.normal[1] + t[size_t(8 + i)] * p.normal[2];
            }
            local.push_back(q);
        }
        const auto toWorld = [&t](const std::array<double, 3>& c) {
            return std::array<double, 3>{t[0] * c[0] + t[1] * c[1] + t[2] * c[2] + t[3], t[4] * c[0] + t[5] * c[1] + t[6] * c[2] + t[7],
                                         t[8] * c[0] + t[9] * c[1] + t[10] * c[2] + t[11]};
        };
        for (const cc::kernel::CellPiece& piece : cc::kernel::sliceCells(*item.mesh, local)) {
            std::array<double, 3> m{0, 0, 0}, mc{0, 0, 0};
            double v = cc::kernel::meshVolume(*piece.piece, &m);
            for (const auto& c : piece.caps) {
                const double vc = cc::kernel::meshVolume(*c.second, &mc);
                v += vc;
                for (int i = 0; i < 3; ++i)
                    m[size_t(i)] += mc[size_t(i)];
            }
            // Its surface: area and middle.
            double a = 0;
            std::array<double, 3> am{0, 0, 0};
            const auto& pm = *piece.piece;
            for (size_t k = 0; k + 2 < pm.indices.size(); k += 3) {
                const auto& p0 = pm.vertices[pm.indices[k]];
                const auto& p1 = pm.vertices[pm.indices[k + 1]];
                const auto& p2 = pm.vertices[pm.indices[k + 2]];
                const double ux = p1.px - p0.px, uy = p1.py - p0.py, uz = p1.pz - p0.pz;
                const double vx = p2.px - p0.px, vy = p2.py - p0.py, vz = p2.pz - p0.pz;
                const double cx = uy * vz - uz * vy, cy = uz * vx - ux * vz, cz = ux * vy - uy * vx;
                const double da = 0.5 * std::sqrt(cx * cx + cy * cy + cz * cz);
                a += da;
                am[0] += da * (double(p0.px) + p1.px + p2.px) / 3;
                am[1] += da * (double(p0.py) + p1.py + p2.py) / 3;
                am[2] += da * (double(p0.pz) + p1.pz + p2.pz) / 3;
            }
            if (a <= 0 && std::abs(v) <= 0)
                continue;
            const size_t cell = mapping.originalCell(piece.cell);
            seen[cell] = 1;
            if (v > 0) {
                const std::array<double, 3> c = toWorld({m[0] / v, m[1] / v, m[2] / v});
                volume[cell] += v;
                for (int i = 0; i < 3; ++i)
                    moment[cell][size_t(i)] += v * c[size_t(i)];
            }
            if (a > 0) {
                const std::array<double, 3> c = toWorld({am[0] / a, am[1] / a, am[2] / a});
                area[cell] += a;
                for (int i = 0; i < 3; ++i)
                    areaMoment[cell][size_t(i)] += a * c[size_t(i)];
            }
        }
    }
    std::vector<char> gone(cells, 0);
    for (const std::string& z : removed)
        if (z.size() == planes.size())
            gone[zoneCell(z)] = 1;
    for (size_t cell = 0; cell < cells; ++cell) {
        if (!seen[cell])
            continue;
        SectionZone z;
        z.signs = zoneSigns(uint32_t(cell), planes.size());
        z.volume = volume[cell];
        z.removed = gone[cell];
        if (volume[cell] > 0)
            z.at = {moment[cell][0] / volume[cell], moment[cell][1] / volume[cell], moment[cell][2] / volume[cell]};
        else if (area[cell] > 0)
            z.at = {areaMoment[cell][0] / area[cell], areaMoment[cell][1] / area[cell], areaMoment[cell][2] / area[cell]};
        out.push_back(std::move(z));
    }
    return out;
}

std::vector<SectionZone> sectionZones(const RegenResult& r, const SectionAnalysis& s, const LiveAssembly* live)
{
    if (!r.finalState || !s.zonal())
        return {};
    const auto cells = sectionCells(*r.finalState, s);
    if (!cells)
        return {};
    return sectionZones(cells->planes, s.removed, sectionMeshItems(r, live));
}

std::vector<SectionMeshItem> sectionMeshItems(const RegenResult& r, const LiveAssembly* live)
{
    std::vector<SectionMeshItem> items;
    for (const PlacedBody& p : placedBodies(r)) {
        const auto m = r.meshFor(p.body);
        if (!m)
            continue;
        SectionMeshItem item;
        item.mesh = m;
        if (!p.path.empty() && r.assembly) {
            const cc::assembly::Xform x = live ? live->pose(p.part) : r.assembly->poses[size_t(p.part)];
            item.transform = x.toArray();
        }
        items.push_back(std::move(item));
    }
    return items;
}

} // namespace cc::doc
