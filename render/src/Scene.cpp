#include "cc/render/Scene.h"
#include "cc/render/Overlay.h"

#include <BRepAdaptor_Curve.hxx>
#include <BRep_Tool.hxx>
#include <Standard_Failure.hxx>
#include <TopExp.hxx>
#include <TopTools_IndexedMapOfShape.hxx>
#include <TopoDS.hxx>

#include <algorithm>
#include <cmath>
#include <array>
#include <limits>
#include <unordered_map>

namespace cc::render {

using cc::kernel::Aabb;
using cc::kernel::MeshData;
using cc::kernel::Ray;
using cc::kernel::Vec3;

namespace {

Vec3 v3(const QVector3D& v) { return {v.x(), v.y(), v.z()}; }
QVector3D q3(const Vec3& v) { return {v.x, v.y, v.z}; }

struct Pt {
    float x = 0, y = 0;
    bool ok = false;   // false: behind the camera
};

bool inside(const QRectF& r, const Pt& p)
{
    return p.ok && p.x >= r.left() && p.x <= r.right() && p.y >= r.top() && p.y <= r.bottom();
}

// Liang-Barsky: does the segment a-b touch the rectangle?
bool segmentTouches(const QRectF& r, const Pt& a, const Pt& b)
{
    if (!a.ok || !b.ok)
        return false;
    float t0 = 0.f, t1 = 1.f;
    const float dx = b.x - a.x, dy = b.y - a.y;
    const float p[4] = {-dx, dx, -dy, dy};
    const float q[4] = {a.x - float(r.left()), float(r.right()) - a.x, a.y - float(r.top()), float(r.bottom()) - a.y};
    for (int i = 0; i < 4; ++i) {
        if (p[i] == 0.f) {
            if (q[i] < 0.f)
                return false;
            continue;
        }
        const float t = q[i] / p[i];
        if (p[i] < 0.f)
            t0 = std::max(t0, t);
        else
            t1 = std::min(t1, t);
        if (t0 > t1)
            return false;
    }
    return true;
}

bool pointInTriangle(float px, float py, const Pt& a, const Pt& b, const Pt& c)
{
    const float d1 = (px - b.x) * (a.y - b.y) - (a.x - b.x) * (py - b.y);
    const float d2 = (px - c.x) * (b.y - c.y) - (b.x - c.x) * (py - c.y);
    const float d3 = (px - a.x) * (c.y - a.y) - (c.x - a.x) * (py - a.y);
    const bool neg = d1 < 0 || d2 < 0 || d3 < 0;
    const bool pos = d1 > 0 || d2 > 0 || d3 > 0;
    return !(neg && pos);
}

bool triangleTouches(const QRectF& r, const Pt& a, const Pt& b, const Pt& c)
{
    if (!a.ok || !b.ok || !c.ok)
        return false;
    if (inside(r, a) || inside(r, b) || inside(r, c))
        return true;
    if (segmentTouches(r, a, b) || segmentTouches(r, b, c) || segmentTouches(r, c, a))
        return true;
    // A projected edge-on (or repeated-vertex) triangle has no interior.
    if ((b.x - a.x) * (c.y - a.y) == (b.y - a.y) * (c.x - a.x))
        return false;
    // The rectangle entirely inside the triangle.
    return pointInTriangle(float(r.center().x()), float(r.center().y()), a, b, c);
}

// Ray against an axis-aligned box grown by `grow`.
bool rayTouchesBox(const Aabb& box, const Vec3& o, const Vec3& d, float grow)
{
    if (box.empty())
        return false;
    Aabb b = box;
    b.lo = b.lo - Vec3{grow, grow, grow};
    b.hi = b.hi + Vec3{grow, grow, grow};
    const Vec3 inv{1.f / d.x, 1.f / d.y, 1.f / d.z};
    float t;
    return b.intersect(o, inv, std::numeric_limits<float>::infinity(), t);
}

} // namespace

bool SelectionBox::segment(QPointF a, QPointF b) const
{
    if (!crossing)
        return rect.contains(a) && rect.contains(b);
    return segmentTouches(rect, {float(a.x()), float(a.y()), true}, {float(b.x()), float(b.y()), true});
}

bool SelectionBox::triangle(QPointF a, QPointF b, QPointF c) const
{
    if (!crossing)
        return rect.contains(a) && rect.contains(b) && rect.contains(c);
    return triangleTouches(rect, {float(a.x()), float(a.y()), true}, {float(b.x()), float(b.y()), true},
                           {float(c.x()), float(c.y()), true});
}

void Scene::setObjects(std::vector<SceneObject> objects)
{
    m_objects = std::move(objects);
    m_vertices.clear();   // made again for the shapes there now, as they're picked
    m_worldBoxes.assign(m_objects.size(), Aabb{});
    m_baseMeshes.resize(m_objects.size());
    for (size_t i = 0; i < m_objects.size(); ++i) {
        m_baseMeshes[i] = m_objects[i].mesh;
        updateWorldBox(i);
    }
    // Selection that no longer exists goes.
    std::erase_if(selection, [&](const SelectionItem& s) { return indexOf(s.object) < 0; });
    if (hover && indexOf(hover->object) < 0)
        hover.reset();
    ++m_version;
    ++m_listVersion;
    ++m_contentVersion;
}

int Scene::indexOf(const std::string& id) const
{
    for (size_t i = 0; i < m_objects.size(); ++i)
        if (m_objects[i].id == id)
            return int(i);
    return -1;
}

void Scene::setTransform(size_t index, const QMatrix4x4& transform)
{
    m_objects[index].transform = transform;
    updateWorldBox(index);
    ++m_version;
}

void Scene::stretchTool(size_t index, const QMatrix4x4& transform, bool removal)
{
    // Dragging through the sketch plane can switch operations before the next
    // preview arrives. Change the hidden pass together with the visible one.
    m_objects[index].overlay = removal ? SceneOverlay::Cut : SceneOverlay::None;
    setTransform(index, transform);
}

void Scene::setAppearance(size_t index, const QColor& color, float opacity)
{
    m_objects[index].color = color;
    m_objects[index].opacity = opacity;
    ++m_version;
    // A deformed mesh is already drawn individually. Its changing result colour
    // must not regroup all of a large assembly's static GPU batches every frame.
    if (!m_objects[index].shape.IsNull() || m_objects[index].mesh == m_baseMeshes[index]) ++m_contentVersion;
}

void Scene::setMesh(size_t index, std::shared_ptr<const MeshData> mesh)
{
    // (Not a content change: a close-up's finer mesh had the view regroup its batches and send them again, the bodies of
    // those it hadn't sent yet unseen meanwhile, each time one came in while orbiting close.)
    m_objects[index].mesh = std::move(mesh);
    updateWorldBox(index);
    ++m_version;
}

void Scene::updateWorldBox(size_t i)
{
    const SceneObject& o = m_objects[i];
    Aabb box;
    if (o.mesh && !o.mesh->empty()) {
        const auto& lo = o.mesh->boundsMin;
        const auto& hi = o.mesh->boundsMax;
        for (int c = 0; c < 8; ++c) {
            const QVector3D p(c & 1 ? hi[0] : lo[0], c & 2 ? hi[1] : lo[1], c & 4 ? hi[2] : lo[2]);
            box.add(v3(o.transform.map(p)));
        }
    }
    m_worldBoxes[i] = box;
}

void Scene::setDeformedMesh(size_t index, std::shared_ptr<const MeshData> mesh)
{
    m_objects[index].shape.Nullify();
    setMesh(index, std::move(mesh));
}

Aabb Scene::bounds() const
{
    Aabb b;
    for (size_t i = 0; i < m_objects.size(); ++i)
        if (m_objects[i].visible)
            b.add(m_worldBoxes[i]);
    return b;
}

void Scene::toggle(const SelectionItem& item)
{
    auto it = std::find(selection.begin(), selection.end(), item);
    if (it != selection.end())
        selection.erase(it);
    else
        selection.push_back(item);
}

const std::vector<QVector3D>& Scene::vertices(size_t objectIndex) const
{
    static const std::vector<QVector3D> none;
    if (objectIndex >= m_objects.size() || m_objects[objectIndex].shape.IsNull())
        return none;
    const TopoDS_Shape& shape = m_objects[objectIndex].shape;
    const size_t key = std::hash<TopoDS_Shape>{}(shape);
    auto it = m_vertices.find(key);
    if (it == m_vertices.end()) {
        TopTools_IndexedMapOfShape map;
        TopExp::MapShapes(shape, TopAbs_VERTEX, map);
        std::vector<QVector3D> pts;
        pts.reserve(size_t(map.Extent()));
        for (int i = 1; i <= map.Extent(); ++i) {
            const gp_Pnt p = BRep_Tool::Pnt(TopoDS::Vertex(map(i)));
            pts.emplace_back(float(p.X()), float(p.Y()), float(p.Z()));
        }
        it = m_vertices.emplace(key, std::move(pts)).first;
    }
    return it->second;
}

// ---- Picking ---------------------------------------------------------------------------

float Scene::pickSlack(size_t i) const
{
    // A facet lies at most a chord tolerance inside its surface, and that tolerance is a fraction of the body's size, so a
    // slack taken from the body is the same whatever the camera does (SolidCraft's pick_slack: one from the camera reached
    // through a small part in a large assembly, further with every step of zoom out). Four times the coarsest chord.
    const Aabb& wb = m_worldBoxes[i];
    const float diag = wb.empty() ? 100.f : cc::kernel::length(wb.hi - wb.lo);
    const auto& mesh = m_objects[i].mesh;
    const float chord = std::max(mesh ? float(mesh->deflection) : 0.f, 0.0015f * diag);
    return 4.f * std::max(chord, 1e-4f);
}

bool Scene::seen(const Camera& camera, const QVector3D& world, float slack) const
{
    QPointF px;
    if (!camera.project(world, px))
        return false;
    QVector3D qo, qd;
    camera.rayAt(px, qo, qd);
    const float t = QVector3D::dotProduct(world - qo, qd);
    const float limit = t - slack;
    if (limit <= 0)
        return true;
    for (size_t i = 0; i < m_objects.size(); ++i) {
        const SceneObject& obj = m_objects[i];
        if (!obj.visible || (!obj.pickable && !obj.occludes) || !obj.mesh || !obj.mesh->pick)
            continue;
        if (!rayTouchesBox(m_worldBoxes[i], v3(qo), v3(qd), 0.f))
            continue;
        const QMatrix4x4 inv = obj.transform.inverted();
        const Ray local{v3(inv.map(qo)), v3(inv.mapVector(qd).normalized())};
        if (cc::kernel::raycast(*obj.mesh, local, limit).hit())
            return false;
    }
    return true;
}

float Scene::frontDepth(const Camera& camera, QPointF pixel) const
{
    QVector3D qo, qd;
    camera.rayAt(pixel, qo, qd);
    float front = std::numeric_limits<float>::infinity();
    for (size_t i = 0; i < m_objects.size(); ++i) {
        const SceneObject& obj = m_objects[i];
        if (!obj.visible || (!obj.pickable && !obj.occludes) || !obj.mesh || !obj.mesh->pick)
            continue;
        if (!rayTouchesBox(m_worldBoxes[i], v3(qo), v3(qd), 0.f))
            continue;
        const QMatrix4x4 inv = obj.transform.inverted();
        const Ray local{v3(inv.map(qo)), v3(inv.mapVector(qd).normalized())};
        const auto tri = cc::kernel::raycast(*obj.mesh, local, front);
        if (tri.hit())
            front = std::min(front, tri.t);
    }
    return front;
}

std::vector<PickHit> Scene::pickAll(const Camera& camera, QPointF pixel, float pixelRatio, float* frontOut) const
{
    std::vector<PickHit> out;
    QVector3D qo, qd;
    camera.rayAt(pixel, qo, qd);
    const Vec3 o = v3(qo), d = v3(qd);
    const auto [perPixel, perPixelPerDepth] = camera.worldPerPixel();
    const float dpr = std::max(pixelRatio, 1e-3f);
    // World per logical pixel at a depth.
    auto unit = [&](float t) { return (perPixel + perPixelPerDepth * std::max(t, 0.f)) * dpr; };

    // Faces: each body's nearest along the ray; what can't be picked but hides (a section's cap) only hides.
    float occluded = std::numeric_limits<float>::infinity();
    for (size_t i = 0; i < m_objects.size(); ++i) {
        const SceneObject& obj = m_objects[i];
        if (!obj.visible || !obj.occludes || !obj.mesh || !obj.mesh->pick)
            continue;
        const QMatrix4x4 inv = obj.transform.inverted();
        const Ray local{v3(inv.map(qo)), v3(inv.mapVector(qd).normalized())};
        const auto tri = cc::kernel::raycast(*obj.mesh, local, occluded);
        if (tri.hit())
            occluded = std::min(occluded, tri.t);
    }
    std::vector<PickHit> faces;
    const float reach = std::max(kPickVertexPx, kPickEdgePx);
    std::vector<size_t> near;   // objects whose box (grown by the reach) the ray passes
    for (size_t i = 0; i < m_objects.size(); ++i) {
        const SceneObject& obj = m_objects[i];
        if (!obj.visible || !obj.pickable || !obj.mesh || !obj.mesh->pick)
            continue;
        const Aabb& wb = m_worldBoxes[i];
        const float far = cc::kernel::length(wb.hi - wb.lo) + cc::kernel::length(wb.centre() - o);
        if (!rayTouchesBox(wb, o, d, reach * unit(far)))
            continue;
        near.push_back(i);
        const QMatrix4x4 inv = obj.transform.inverted();
        const Ray local{v3(inv.map(qo)), v3(inv.mapVector(qd).normalized())};
        const auto tri = cc::kernel::raycast(*obj.mesh, local);
        if (!tri.hit())
            continue;
        const int face = obj.mesh->faceOfTriangle(tri.triangle);
        PickHit h;
        h.kind = HitKind::Face;
        h.item = face >= 0 ? SelectionItem{obj.id, PickKind::Face, face} : SelectionItem{obj.id, PickKind::Body, -1};
        h.objectIndex = int(i);
        h.depth = tri.t;
        h.point = qo + qd * tri.t;
        faces.push_back(std::move(h));
    }
    std::sort(faces.begin(), faces.end(), [](const PickHit& a, const PickHit& b) { return a.depth < b.depth; });
    const float front = std::min(occluded, faces.empty() ? std::numeric_limits<float>::infinity() : faces.front().depth);
    for (size_t k = 0; k < faces.size(); ++k)
        faces[k].hidden = k > 0 || faces[k].depth > occluded;
    if (frontOut)
        *frontOut = front;

    // Vertices (B-rep corners) within reach.
    std::vector<PickHit> verts;
    for (size_t i : near) {
        const SceneObject& obj = m_objects[i];
        const auto& vs = vertices(i);
        const float slack = pickSlack(i);
        for (size_t v = 0; v < vs.size(); ++v) {
            const QVector3D wp = obj.transform.map(vs[v]);
            const QVector3D w = wp - qo;
            const float t = QVector3D::dotProduct(w, qd);
            if (t <= 0)
                continue;
            const float px = (w - qd * t).length() / unit(t);
            if (px > kPickVertexPx)
                continue;
            PickHit h;
            h.kind = HitKind::Vertex;
            h.item = {obj.id, PickKind::Vertex, int(v)};
            h.objectIndex = int(i);
            h.point = wp;
            h.depth = t;
            h.pixels = px;
            h.hidden = !seen(camera, wp, slack);
            verts.push_back(std::move(h));
        }
    }
    std::stable_sort(verts.begin(), verts.end(), [](const PickHit& a, const PickHit& b) {
        return a.hidden != b.hidden ? !a.hidden : a.pixels < b.pixels;
    });

    // Edges within reach: each once, at its segment nearest the cursor, judged seen where the cursor is on it.
    std::vector<PickHit> edges;
    std::vector<cc::kernel::SegmentHit> segs;
    for (size_t i : near) {
        const SceneObject& obj = m_objects[i];
        const QMatrix4x4 inv = obj.transform.inverted();
        const Ray local{v3(inv.map(qo)), v3(inv.mapVector(qd).normalized())};
        segs.clear();
        cc::kernel::segmentsNear(*obj.mesh, local, kPickEdgePx * perPixel * dpr, kPickEdgePx * perPixelPerDepth * dpr, segs);
        std::unordered_map<int, std::pair<float, cc::kernel::SegmentHit>> best;   // edge -> (pixels, segment)
        for (const auto& sh : segs) {
            const int e = obj.mesh->edgeOfSegment(sh.segment);
            if (e < 0)
                continue;
            const float px = sh.distance / unit(sh.t);
            auto it = best.find(e);
            if (it == best.end() || px < it->second.first)
                best[e] = {px, sh};
        }
        const float slack = pickSlack(i);
        for (const auto& [e, b] : best) {
            const float* sp = &obj.mesh->edgeLines[size_t(b.second.segment) * 6];
            float t = 0, sAlong = 0;
            cc::kernel::raySegmentDistance(local, Vec3{sp[0], sp[1], sp[2]}, Vec3{sp[3], sp[4], sp[5]}, t, sAlong);
            const QVector3D lp(sp[0] + (sp[3] - sp[0]) * sAlong, sp[1] + (sp[4] - sp[1]) * sAlong, sp[2] + (sp[5] - sp[2]) * sAlong);
            PickHit h;
            h.kind = HitKind::Edge;
            h.item = {obj.id, PickKind::Edge, e};
            h.objectIndex = int(i);
            h.point = obj.transform.map(lp);
            h.depth = b.second.t;
            h.pixels = b.first;
            h.hidden = !seen(camera, h.point, slack);
            edges.push_back(std::move(h));
        }
    }
    std::stable_sort(edges.begin(), edges.end(), [](const PickHit& a, const PickHit& b) {
        return a.hidden != b.hidden ? !a.hidden : a.pixels != b.pixels ? a.pixels < b.pixels : a.depth < b.depth;
    });

    out.reserve(verts.size() + edges.size() + faces.size());
    for (auto* group : {&verts, &edges, &faces})
        for (PickHit& h : *group)
            out.push_back(std::move(h));
    return out;
}

PickResult Scene::pick(const Camera& camera, QPointF pixel, float tolerancePx, const SelectionFilter& filter) const
{
    PickResult result;
    for (const PickHit& h : pickAll(camera, pixel, tolerancePx / 5.f)) {
        if (h.hidden)
            continue;
        if (h.kind == HitKind::Vertex && !filter.vertices)
            continue;
        if (h.kind == HitKind::Edge && !filter.edges)
            continue;
        if (h.kind == HitKind::Face) {
            if (!filter.faces && !filter.bodies)
                continue;
            result.item = filter.faces && h.item.kind == PickKind::Face ? h.item : SelectionItem{h.item.object, PickKind::Body, -1};
        } else {
            result.item = h.item;
        }
        result.objectIndex = h.objectIndex;
        result.point = h.point;
        result.distance = h.depth;
        return result;
    }
    return result;
}

const MeshAdjacency& Scene::adjacency(size_t objectIndex) const
{
    static const MeshAdjacency none;
    if (objectIndex >= m_objects.size() || !m_objects[objectIndex].mesh)
        return none;
    const auto& mesh = m_objects[objectIndex].mesh;
    auto it = m_adjacency.find(mesh.get());
    if (it != m_adjacency.end() && it->second.first == mesh)
        return it->second.second;
    if (m_adjacency.size() > 256)
        m_adjacency.clear();
    const MeshData& m = *mesh;
    MeshAdjacency adj;
    adj.faceEdges.resize(m.faces.size());
    adj.edgeFaces.resize(m.edges.size());
    // The tessellation shares an edge's points with the faces either side: a face holds an edge if it has its points.
    const float diag = std::max(1e-6f, std::hypot(m.boundsMax[0] - m.boundsMin[0], m.boundsMax[1] - m.boundsMin[1], m.boundsMax[2] - m.boundsMin[2]));
    const float q = diag * 1e-6f;
    auto key = [q](float x, float y, float z) {
        const auto r = [q](float v) { return uint64_t(int64_t(std::llround(v / q)) & 0x1fffff); };
        return (r(x) << 42) | (r(y) << 21) | r(z);
    };
    std::unordered_map<uint64_t, std::vector<uint32_t>> facesAt;
    for (size_t f = 0; f < m.faces.size(); ++f) {
        const auto& fr = m.faces[f];
        for (uint32_t j = fr.firstIndex; j < fr.firstIndex + fr.indexCount; ++j) {
            const auto& v = m.vertices[m.indices[j]];
            auto& list = facesAt[key(v.px, v.py, v.pz)];
            if (std::find(list.begin(), list.end(), uint32_t(f)) == list.end())
                list.push_back(uint32_t(f));
        }
    }
    for (size_t e = 0; e < m.edges.size(); ++e) {
        const auto& er = m.edges[e];
        std::unordered_map<uint32_t, int> count;
        int points = 0;
        for (uint32_t s = er.firstSegment; s < er.firstSegment + er.segmentCount; ++s)
            for (int end = 0; end < 2; ++end) {
                if (end == 0 && s != er.firstSegment)
                    continue;   // (a segment's start is the one before's end)
                const float* p = &m.edgeLines[size_t(s) * 6 + size_t(end) * 3];
                ++points;
                if (auto at = facesAt.find(key(p[0], p[1], p[2])); at != facesAt.end())
                    for (uint32_t f : at->second)
                        ++count[f];
            }
        int most = 0;
        for (const auto& [f, c] : count)
            most = std::max(most, c);
        // Every point of the edge on the face; or, where the edge's points aren't the face's own, as many as any has.
        const int need = most == points ? points : std::max(1, most);
        for (const auto& [f, c] : count)
            if (c >= need) {
                adj.edgeFaces[e].push_back(f);
                adj.faceEdges[f].push_back(uint32_t(e));
            }
    }
    for (auto& fe : adj.faceEdges)
        std::sort(fe.begin(), fe.end());
    auto& slot = m_adjacency[mesh.get()];
    slot = {mesh, std::move(adj)};
    return slot.second;
}

std::vector<int> Scene::tangentChain(size_t objectIndex, int edge, double degrees) const
{
    std::vector<int> chain;
    if (objectIndex >= m_objects.size() || !m_objects[objectIndex].mesh)
        return chain;
    const MeshData& m = *m_objects[objectIndex].mesh;
    if (edge < 0 || size_t(edge) >= m.edges.size())
        return chain;
    chain.push_back(edge);
    // Each edge's ends and its directions there, leaving through them: from the B-rep when there is one (a polyline's
    // end segment is a chord, off the tangent by up to half its angle), else from the polyline.
    struct End {
        gp_Pnt p;
        gp_Dir out;   // leaving the edge through this end
    };
    std::vector<std::array<End, 2>> ends(m.edges.size());
    std::vector<bool> known(m.edges.size(), false);
    const TopoDS_Shape& shape = m_objects[objectIndex].shape;
    TopTools_IndexedMapOfShape map;
    if (!shape.IsNull())
        TopExp::MapShapes(shape, TopAbs_EDGE, map);
    for (size_t e = 0; e < m.edges.size(); ++e) {
        const auto& er = m.edges[e];
        try {
            const int topo = int(er.topoIndex) + 1;
            if (topo >= 1 && topo <= map.Extent()) {
                const TopoDS_Edge te = TopoDS::Edge(map(topo));
                BRepAdaptor_Curve cu(te);
                gp_Pnt p0, p1;
                gp_Vec d0, d1;
                cu.D1(cu.FirstParameter(), p0, d0);
                cu.D1(cu.LastParameter(), p1, d1);
                if (d0.Magnitude() > 1e-12 && d1.Magnitude() > 1e-12) {
                    ends[e] = {End{p0, gp_Dir(d0.Reversed())}, End{p1, gp_Dir(d1)}};
                    known[e] = true;
                    continue;
                }
            }
        } catch (const Standard_Failure&) {
        }
        if (!er.segmentCount)
            continue;
        const float* a = &m.edgeLines[size_t(er.firstSegment) * 6];
        const float* b = &m.edgeLines[size_t(er.firstSegment + er.segmentCount - 1) * 6];
        const gp_Vec v0(a[3] - a[0], a[4] - a[1], a[5] - a[2]), v1(b[3] - b[0], b[4] - b[1], b[5] - b[2]);
        if (v0.Magnitude() < 1e-12 || v1.Magnitude() < 1e-12)
            continue;
        ends[e] = {End{gp_Pnt(a[0], a[1], a[2]), gp_Dir(v0.Reversed())}, End{gp_Pnt(b[3], b[4], b[5]), gp_Dir(v1)}};
        known[e] = true;
    }
    const double size = std::hypot(m.boundsMax[0] - m.boundsMin[0], m.boundsMax[1] - m.boundsMin[1], m.boundsMax[2] - m.boundsMin[2]);
    const double tol = std::max(1e-5, 1e-5 * size);
    const double cosMax = std::cos(degrees * M_PI / 180.0);
    std::vector<bool> taken(m.edges.size(), false);
    taken[size_t(edge)] = true;
    std::vector<int> todo{edge};
    while (!todo.empty()) {
        const int e = todo.back();
        todo.pop_back();
        if (!known[size_t(e)])
            continue;
        for (const End& at : ends[size_t(e)])
            for (size_t f = 0; f < m.edges.size(); ++f) {
                if (taken[f] || !known[f])
                    continue;
                for (const End& there : ends[f]) {
                    // Joined here, and going on the way this one leaves (the other leaves backwards through it).
                    if (at.p.Distance(there.p) > tol)
                        continue;
                    if (-at.out.Dot(there.out) >= cosMax) {
                        taken[f] = true;
                        chain.push_back(int(f));
                        todo.push_back(int(f));
                        break;
                    }
                }
            }
    }
    return chain;
}

// ---- Window / crossing selection -------------------------------------------------------

std::vector<SelectionItem> Scene::boxSelect(const Camera& camera, const QRectF& rectIn, bool crossing,
                                            const SelectionFilter& filter) const
{
    std::vector<SelectionItem> out;
    const QRectF rect = rectIn.normalized();
    const QMatrix4x4 vp = camera.viewProjection(1.f);
    const float w = float(std::max(1, camera.viewport().width()));
    const float h = float(std::max(1, camera.viewport().height()));
    const PickKind kind = filter.bodies ? PickKind::Body : filter.faces ? PickKind::Face : filter.edges ? PickKind::Edge :
                          filter.vertices ? PickKind::Vertex : PickKind::None;
    if (kind == PickKind::None)
        return out;

    auto project = [&](const QMatrix4x4& mvp, float x, float y, float z) {
        const QVector4D c = mvp * QVector4D(x, y, z, 1.f);
        Pt p;
        if (c.w() > 1e-6f) {
            p.x = (c.x() / c.w() * 0.5f + 0.5f) * w;
            p.y = (0.5f - c.y() / c.w() * 0.5f) * h;
            p.ok = true;
        }
        return p;
    };

    std::vector<Pt> pts;
    for (size_t i = 0; i < m_objects.size(); ++i) {
        const SceneObject& obj = m_objects[i];
        if (!obj.visible || !obj.pickable || !obj.mesh || obj.mesh->empty())
            continue;
        const MeshData& m = *obj.mesh;
        const QMatrix4x4 mvp = vp * obj.transform;

        // Quick tests on the projected bounding box.
        bool allCornersIn = true, anyBehind = false;
        float minx = 1e30f, miny = 1e30f, maxx = -1e30f, maxy = -1e30f;
        for (int c = 0; c < 8; ++c) {
            const Pt p = project(mvp, c & 1 ? m.boundsMax[0] : m.boundsMin[0], c & 2 ? m.boundsMax[1] : m.boundsMin[1],
                                 c & 4 ? m.boundsMax[2] : m.boundsMin[2]);
            if (!p.ok) {
                anyBehind = true;
                allCornersIn = false;
                continue;
            }
            allCornersIn = allCornersIn && inside(rect, p);
            minx = std::min(minx, p.x); maxx = std::max(maxx, p.x);
            miny = std::min(miny, p.y); maxy = std::max(maxy, p.y);
        }
        if (!anyBehind && (maxx < rect.left() || minx > rect.right() || maxy < rect.top() || miny > rect.bottom()))
            continue;   // nowhere near
        if (kind == PickKind::Body && allCornersIn) {
            out.push_back({obj.id, PickKind::Body, -1});
            continue;
        }

        if (kind == PickKind::Vertex) {
            const auto& corners = vertices(i);
            for (size_t v = 0; v < corners.size(); ++v) {
                const auto& p = corners[v];
                if (inside(rect, project(mvp, p.x(), p.y(), p.z())))
                    out.push_back({obj.id, PickKind::Vertex, int(v)});
            }
            continue;
        }
        if (kind == PickKind::Edge) {
            for (size_t e = 0; e < m.edges.size(); ++e) {
                const auto& er = m.edges[e];
                bool all = true, any = false;
                for (uint32_t s = er.firstSegment; s < er.firstSegment + er.segmentCount; ++s) {
                    const float* p = &m.edgeLines[size_t(s) * 6];
                    const Pt a = project(mvp, p[0], p[1], p[2]), b = project(mvp, p[3], p[4], p[5]);
                    all = all && inside(rect, a) && inside(rect, b);
                    any = any || segmentTouches(rect, a, b);
                }
                if (er.segmentCount && (crossing ? any : all))
                    out.push_back({obj.id, PickKind::Edge, int(e)});
            }
            continue;
        }

        pts.resize(m.vertices.size());
        for (size_t v = 0; v < m.vertices.size(); ++v)
            pts[v] = project(mvp, m.vertices[v].px, m.vertices[v].py, m.vertices[v].pz);

        auto faceTest = [&](uint32_t first, uint32_t count) {
            if (!count)
                return false;
            if (!crossing) {
                for (uint32_t j = first; j < first + count; ++j)
                    if (!inside(rect, pts[m.indices[j]]))
                        return false;
                return true;
            }
            for (uint32_t j = first; j < first + count; j += 3)
                if (triangleTouches(rect, pts[m.indices[j]], pts[m.indices[j + 1]], pts[m.indices[j + 2]]))
                    return true;
            return false;
        };

        if (kind == PickKind::Body) {
            if (faceTest(0, uint32_t(m.indices.size())))
                out.push_back({obj.id, PickKind::Body, -1});
        } else {
            for (size_t f = 0; f < m.faces.size(); ++f)
                if (faceTest(m.faces[f].firstIndex, m.faces[f].indexCount))
                    out.push_back({obj.id, PickKind::Face, int(f)});
        }
    }
    return out;
}

std::vector<SelectionItem> Scene::lassoSelect(const Camera& camera, const QPolygonF& outline, const SelectionFilter& filter) const
{
    std::vector<SelectionItem> out;
    if (outline.size() < 3)
        return out;
    const QMatrix4x4 vp = camera.viewProjection(1.f);
    const float w = float(std::max(1, camera.viewport().width()));
    const float h = float(std::max(1, camera.viewport().height()));
    auto project = [&](const QMatrix4x4& mvp, float x, float y, float z) {
        const QVector4D c = mvp * QVector4D(x, y, z, 1.f);
        Pt p;
        if (c.w() > 1e-6f) {
            p.x = (c.x() / c.w() * 0.5f + 0.5f) * w;
            p.y = (0.5f - c.y() / c.w() * 0.5f) * h;
            p.ok = true;
        }
        return p;
    };
    // Few enough sides to test against every triangle of what the box found.
    QPolygonF ring;
    const int step = std::max(1, int(outline.size()) / 48);
    for (int i = 0; i < outline.size(); i += step)
        ring.push_back(outline[i]);
    const auto in = [&](const Pt& p) { return p.ok && outline.containsPoint(QPointF(p.x, p.y), Qt::OddEvenFill); };
    const auto crosses = [&](const Pt& a, const Pt& b) {
        if (!a.ok || !b.ok)
            return false;
        const auto side = [](double ax, double ay, double bx, double by, double px, double py) {
            return (bx - ax) * (py - ay) - (by - ay) * (px - ax);
        };
        for (int i = 0; i < ring.size(); ++i) {
            const QPointF c = ring[i], d = ring[(i + 1) % ring.size()];
            if (side(a.x, a.y, b.x, b.y, c.x(), c.y()) * side(a.x, a.y, b.x, b.y, d.x(), d.y()) < 0 &&
                side(c.x(), c.y(), d.x(), d.y(), a.x, a.y) * side(c.x(), c.y(), d.x(), d.y(), b.x, b.y) < 0)
                return true;
        }
        return false;
    };
    for (SelectionItem& item : boxSelect(camera, outline.boundingRect(), true, filter)) {
        const int oi = indexOf(item.object);
        if (oi < 0)
            continue;
        const SceneObject& obj = m_objects[size_t(oi)];
        const MeshData& m = *obj.mesh;
        const QMatrix4x4 mvp = vp * obj.transform;
        bool hit = false;
        if (item.kind == PickKind::Edge) {
            const auto& er = m.edges[size_t(item.index)];
            for (uint32_t s = er.firstSegment; !hit && s < er.firstSegment + er.segmentCount; ++s) {
                const float* p = &m.edgeLines[size_t(s) * 6];
                const Pt a = project(mvp, p[0], p[1], p[2]), b = project(mvp, p[3], p[4], p[5]);
                hit = in(a) || in(b) || crosses(a, b);
            }
        } else {
            uint32_t first = 0, count = uint32_t(m.indices.size());
            if (item.kind == PickKind::Face) {
                first = m.faces[size_t(item.index)].firstIndex;
                count = m.faces[size_t(item.index)].indexCount;
            }
            const auto at = [&](uint32_t j) {
                const auto& v = m.vertices[m.indices[j]];
                return project(mvp, v.px, v.py, v.pz);
            };
            for (uint32_t j = first; !hit && j + 2 < first + count; j += 3) {
                const Pt a = at(j), b = at(j + 1), c = at(j + 2);
                // A corner inside the outline, an edge across it, or the outline inside the triangle.
                hit = in(a) || in(b) || in(c) || crosses(a, b) || crosses(b, c) || crosses(c, a) ||
                      (a.ok && b.ok && c.ok && pointInTriangle(float(ring[0].x()), float(ring[0].y()), a, b, c));
            }
        }
        if (hit)
            out.push_back(std::move(item));
    }
    return out;
}

} // namespace cc::render
