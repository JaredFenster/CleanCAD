#include "cc/kernel/Mesh.h"
#include <TopExp_Explorer.hxx>
#include "cc/doc/Model.h"

#include <algorithm>
#include <mutex>

namespace cc::doc {

namespace {
std::mutex g_topologyMutex;
}

Body::Body(const Body& other)
{
    *this = other;
}

Body& Body::operator=(const Body& other)
{
    if (this == &other)
        return *this;
    id = other.id;
    name = other.name;
    shape = other.shape;
    createdBy = other.createdBy;
    names = other.names;
    owner = other.owner;
    component = other.component;
    look = other.look;
    surface = other.surface;
    faceSurfaces = other.faceSurfaces;
    decals = other.decals;
    faceLooks = other.faceLooks;
    std::lock_guard lock(g_topologyMutex);
    m_topology = other.m_topology;
    m_topologyOf = other.m_topologyOf;
    m_topologyNames = other.m_topologyNames;
    return *this;
}

bool Body::isSurface() const
{
    if (shape.IsNull() || cc::kernel::isMeshShape(shape))
        return false;
    return !TopExp_Explorer(shape, TopAbs_SOLID).More();
}

std::string Body::defaultName() const
{
    if (isSurface() && name.rfind("Body", 0) == 0 && name.size() > 4 &&
        std::all_of(name.begin() + 4, name.end(), [](char c) { return c >= '0' && c <= '9'; }))
        return "Surface" + name.substr(4);
    return name;
}

std::shared_ptr<const Topology> Body::topology() const
{
    std::lock_guard lock(g_topologyMutex);
    if (!m_topology || !m_topologyOf.IsEqual(shape) || m_topologyNames != names) {
        m_topology = buildTopology({shape, names});
        m_topologyOf = shape;
        m_topologyNames = names;
    }
    return m_topology;
}

const Body* ModelState::body(const std::string& id) const
{
    // A scene object's id is "<body>@<occurrence path>": the same body.
    const size_t at = id.find('@');
    const std::string_view want = at == std::string::npos ? std::string_view(id) : std::string_view(id).substr(0, at);
    for (const auto& b : bodies)
        if (b->id == want)
            return b.get();
    return nullptr;
}

void ModelState::replaceBody(const std::string& id, std::shared_ptr<const Body> b)
{
    auto it = std::find_if(bodies.begin(), bodies.end(), [&](const auto& x) { return x->id == id; });
    if (it == bodies.end()) {
        if (b)
            bodies.push_back(std::move(b));
        return;
    }
    if (b)
        *it = std::move(b);
    else
        bodies.erase(it);
}

bool standardPlane(const std::string& name, gp_Ax3& out)
{
    // gp_Ax3(origin, normal, x direction); y = normal x x.
    if (name == "XY") {
        out = gp_Ax3(gp_Pnt(0, 0, 0), gp_Dir(0, 0, 1), gp_Dir(1, 0, 0));   // y = +Y
        return true;
    }
    if (name == "XZ") {
        out = gp_Ax3(gp_Pnt(0, 0, 0), gp_Dir(0, -1, 0), gp_Dir(1, 0, 0));  // y = +Z (front view)
        return true;
    }
    if (name == "YZ") {
        out = gp_Ax3(gp_Pnt(0, 0, 0), gp_Dir(1, 0, 0), gp_Dir(0, 1, 0));   // y = +Z (right view)
        return true;
    }
    return false;
}

} // namespace cc::doc
