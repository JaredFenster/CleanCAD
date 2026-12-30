#pragma once

// What the viewport shows: objects (a mesh + a rigid transform + a colour), selection and
// pre-selection, and the CPU picking that drives them. No GPU code here: the Viewport draws a
// Scene, tests and scripts can pick in one without a window.

#include "cc/kernel/Mesh.h"
#include "cc/kernel/Pick.h"
#include "cc/render/Camera.h"

#include <QColor>
#include <QMatrix4x4>
#include <QPointF>
#include <QPolygonF>
#include <QRectF>
#include <QVector3D>
#include <TopoDS_Shape.hxx>

#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace cc::render {

// A face drawn as threaded though it's plain (render/shaders/thread.frag), in the mesh's coordinates.
struct FaceThread {
    uint32_t face = 0;          // index into mesh->faces
    uint32_t topo = 0;          // that face's topology index, for a mesh with fewer (cut away by a section)
    float origin[3] = {0, 0, 0};
    float direction[3] = {0, 0, 1};
    float pitch = 1, start = 0, end = 0;
    bool rightHanded = true, internal = false;
};

// Drawn after model highlights, with only the nearest surface visible. Feature tools
// follow the current theme even when the dialog stays open during a theme change.
enum class SceneOverlay { None, Highlight, Cut };

struct SceneObject {
    std::string id;                                     // a body id, or anything unique
    std::shared_ptr<const cc::kernel::MeshData> mesh;   // shared between instances of the same part
    QMatrix4x4 transform;                               // rigid (rotation + translation)
    QColor color{179, 184, 191};
    // Faces in colours of their own: index into mesh->faces.
    std::vector<std::pair<uint32_t, QColor>> faceColors;
    std::vector<FaceThread> threads;
    float opacity = 1.f;                                // < 1: drawn see-through, after the opaque objects
    bool visible = true;
    bool pickable = true;                               // false: drawn only (a feature's preview)
    bool occludes = false;                              // not pickable, but what's behind it can't be picked (a section's cap)
    SceneOverlay overlay = SceneOverlay::None;
    // Drawn in its place by another object (a feature's preview of it), this one unseen but still picked: its hovered and
    // selected faces and edges are drawn on that one's, which have the shape seen (and its own triangles, so nothing fights
    // over the same place). Per mesh face / edge: that object's mesh faces / edges it became (empty: gone).
    std::string shownBy;
    std::vector<std::vector<uint32_t>> facesShownBy, edgesShownBy;
    // The B-rep the mesh came from (optional): the view re-meshes it more finely when it is seen
    // close up. Instances share it (and so share the finer mesh).
    TopoDS_Shape shape;
};

enum class PickKind { None, Body, Face, Edge, Vertex };   // Vertex: index in the shape's vertex map

struct SelectionItem {
    std::string object;   // SceneObject::id
    PickKind kind = PickKind::None;
    int index = -1;       // face / edge index in the object's mesh (-1 for a body)
    bool operator==(const SelectionItem&) const = default;
};

struct PickResult {
    SelectionItem item;
    int objectIndex = -1;
    QVector3D point;      // world position of the hit
    float distance = 0;   // along the ray
    bool hit() const { return item.kind != PickKind::None; }
};

struct SelectionFilter {
    bool bodies = true;
    bool faces = true;
    bool edges = true;
    bool vertices = true;
};

// One thing under the cursor (Scene::pickAll, ViewWindow::pickList), SolidCraft's way: everything there is listed
// in a fixed order (handles, sketch points, construction points, sketch curves, vertices, edges, axes, then what the
// ray goes through by depth: profiles, faces, planes), each kind nearest first, and what a click takes is the first
// the context accepts (ViewWindow::candidateAt). So an edge within reach beats the face under it by coming first.
enum class HitKind { Handle, SketchPoint, Point, SketchCurve, Vertex, Edge, Axis, Profile, Face, Plane };

struct PickHit {
    HitKind kind = HitKind::Face;
    SelectionItem item;       // the model's (vertex, edge, face; a body when the context takes a face for its body)
    std::string ref;          // reference geometry's id (empty for the model's)
    int objectIndex = -1;     // the model's: its scene object
    QVector3D point;          // world: where on it the cursor is
    float depth = 0;          // along the ray through the cursor
    float pixels = 0;         // from the cursor (logical pixels); 0 for what the ray goes through
    bool hidden = false;      // the model stands in front of it there
    bool model() const { return ref.empty(); }
    bool sameTarget(const PickHit& o) const { return ref == o.ref && (!ref.empty() || item == o.item); }
};

// Per-kind reaches (logical pixels), SolidCraft's.
constexpr float kPickPointPx = 8.f, kPickCurvePx = 6.f, kPickVertexPx = 7.f, kPickEdgePx = 6.f, kPickAxisPx = 5.f;

// What a mesh's faces and edges are next to, found from the tessellation they share.
struct MeshAdjacency {
    std::vector<std::vector<uint32_t>> faceEdges;   // per mesh face, its boundary's mesh edges
    std::vector<std::vector<uint32_t>> edgeFaces;   // per mesh edge, the mesh faces either side
};

class Scene {
public:
    void setObjects(std::vector<SceneObject> objects);
    const std::vector<SceneObject>& objects() const { return m_objects; }
    int indexOf(const std::string& id) const;
    // Moves objects without touching their meshes (assemblies, animation): no re-tessellation,
    // no GPU upload but the transforms.
    void setTransform(size_t index, const QMatrix4x4& transform);
    void stretchTool(size_t index, const QMatrix4x4& transform, bool removal);
    // Swaps an object's mesh for another of the same shape (a finer one for close-ups). Not a content change: the view's
    // batches keep the mesh the object came with (baseMesh) and draw a swapped one on its own.
    void setMesh(size_t index, std::shared_ptr<const cc::kernel::MeshData> mesh);
    // A deforming body's live display, not a refinement of its old B-rep.
    void setDeformedMesh(size_t index, std::shared_ptr<const cc::kernel::MeshData> mesh);
    // The mesh the object came with in the last setObjects (before any close-up swap).
    const std::shared_ptr<const cc::kernel::MeshData>& baseMesh(size_t index) const { return m_baseMeshes[index]; }
    void setAppearance(size_t index, const QColor& color, float opacity);
    uint64_t version() const { return m_version; }   // bumps on any change the GPU must see
    // Bumps when the list of objects is replaced (indices kept by callers go stale then; moving
    // objects doesn't touch it).
    uint64_t listVersion() const { return m_listVersion; }
    // Bumps on the list or a colour (not a move, nor a close-up's finer mesh): what the view's batches are made from.
    uint64_t contentVersion() const { return m_contentVersion; }

    // World bounds of everything visible (empty box if nothing).
    cc::kernel::Aabb bounds() const;
    const cc::kernel::Aabb& worldBox(size_t index) const { return m_worldBoxes[index]; }

    // The model under a pixel (device pixels), in pickAll's order: the first the filter takes that isn't hidden (an edge
    // within reach wins over the face it bounds, as in Fusion). `tolerancePx` is 5 times the device pixel ratio (the reaches,
    // per kind, scale with it).
    PickResult pick(const Camera& camera, QPointF pixel, float tolerancePx, const SelectionFilter& filter) const;
    // Everything of the model under a pixel (device pixels; `pixelRatio` device pixels a logical one): vertices within
    // kPickVertexPx, then edges within kPickEdgePx (each edge once, nearest first, seen ones before hidden ones), then each
    // body's nearest face along the ray (the nearest first; the rest hidden). Hidden: something is in front of it by more
    // than its body's mesh tolerance (4 x its coarsest chord error: it doesn't grow as the view zooms out). `front` gets
    // the nearest face's depth (what can't be picked but hides, a section's cap, included).
    std::vector<PickHit> pickAll(const Camera& camera, QPointF pixel, float pixelRatio, float* front = nullptr) const;
    // Only that depth: how far along the pixel's ray the nearest face is (what pickAll's `front` gets, without the
    // vertices and edges); infinity if the ray meets nothing. What zooming and panning go by (the point under the cursor).
    float frontDepth(const Camera& camera, QPointF pixel) const;
    // Whether a world point can be seen: nothing pickable (or occluding) stands in front of it by more than `slack`.
    bool seen(const Camera& camera, const QVector3D& world, float slack) const;
    // How far behind the model's surface a point of this object may lie and still count as on it.
    float pickSlack(size_t objectIndex) const;
    // A mesh's adjacency (made on first use, kept per mesh).
    const MeshAdjacency& adjacency(size_t objectIndex) const;
    // The edges joined to `edge` end to end where they meet within `degrees` of tangent (its tangent chain), itself first.
    std::vector<int> tangentChain(size_t objectIndex, int edge, double degrees = 2.0) const;
    // Window (crossing = false: entirely inside) or crossing (touching) selection, Fusion style.
    std::vector<SelectionItem> boxSelect(const Camera& camera, const QRectF& rect, bool crossing,
                                         const SelectionFilter& filter) const;
    // Freeform: what the closed outline touches (device pixels).
    std::vector<SelectionItem> lassoSelect(const Camera& camera, const QPolygonF& outline, const SelectionFilter& filter) const;

    // Selection state, drawn by the viewport.
    std::vector<SelectionItem> selection;
    std::optional<SelectionItem> hover;
    void toggle(const SelectionItem& item);

    // A body's B-rep vertices (TopExp::MapShapes order, as persistent references count them),
    // in its own coordinates; empty without a shape. Made on first use, kept per shape.
    const std::vector<QVector3D>& vertices(size_t objectIndex) const;

private:
    void updateWorldBox(size_t index);
    mutable std::unordered_map<size_t, std::vector<QVector3D>> m_vertices;   // by shape hash
    mutable std::unordered_map<const cc::kernel::MeshData*, std::pair<std::shared_ptr<const cc::kernel::MeshData>, MeshAdjacency>> m_adjacency;

    std::vector<SceneObject> m_objects;
    std::vector<cc::kernel::Aabb> m_worldBoxes;
    std::vector<std::shared_ptr<const cc::kernel::MeshData>> m_baseMeshes;
    uint64_t m_version = 0;
    uint64_t m_listVersion = 0;
    uint64_t m_contentVersion = 0;
};

} // namespace cc::render
