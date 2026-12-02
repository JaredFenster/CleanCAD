#pragma once

// Persistent naming (docs/phase4/NAMING.md): faces carry names made from the history of the
// operations that built them; edges and vertices are named by the faces around them. A stored
// reference is a name plus context plus a geometric signature, re-resolved every regeneration.

#include <BRepTools_History.hxx>
#include <TopTools_IndexedMapOfShape.hxx>
#include <TopoDS_Shape.hxx>

#include <nlohmann/json.hpp>

#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace cc::doc {

using Json = nlohmann::ordered_json;

// Names of faces, keyed by face (orientation ignored). A face may have several names (merged
// faces; the first is its primary name), and several faces may share one (pieces of a split face).
class FaceNames {
public:
    const std::vector<std::string>* find(const TopoDS_Shape& face) const;
    void add(const TopoDS_Shape& face, const std::string& name);
    void add(const TopoDS_Shape& face, const std::vector<std::string>& names);
    size_t size() const { return m_count; }
    // Every face named, with its names (no order): what a saved state writes (cc/doc/StateFile.h).
    template <class Fn>
    void forEach(Fn fn) const
    {
        for (const auto& [key, bucket] : m_map)
            for (const Entry& e : bucket)
                fn(e.face, e.names);
    }

private:
    struct Entry {
        TopoDS_Shape face;   // keeps the TShape alive
        std::vector<std::string> names;
    };
    std::unordered_map<const void*, std::vector<Entry>> m_map;
    size_t m_count = 0;
};
using FaceNamesPtr = std::shared_ptr<const FaceNames>;

// A shape with the names of its faces.
struct NamedShape {
    TopoDS_Shape shape;
    FaceNamesPtr names;
};

// The faces, edges and vertices of a shape in topology-index order (TopExp map order: the
// `topo` of a selection), with names and adjacency.
struct Topology {
    TopTools_IndexedMapOfShape faces, edges, vertices;
    std::vector<std::vector<std::string>> faceNames;   // per face; never empty
    std::vector<std::vector<int>> edgeFaces;           // per edge: its faces (0-based)
    std::vector<std::vector<int>> vertexFaces;         // per vertex: its faces
    std::vector<std::array<int, 2>> edgeVertices;      // per edge: its end vertices (-1: none)
    std::vector<std::vector<int>> faceNeighbors;       // per face: faces sharing an edge

    const std::string& primary(int face) const { return faceNames[size_t(face)].front(); }
    std::vector<std::string> edgeKey(int edge) const;     // sorted primary names of its faces
    std::vector<std::string> vertexKey(int vertex) const;
    std::string edgeKeyText(int edge) const;              // "A|B"
    std::string vertexKeyText(int vertex) const;
};
std::shared_ptr<const Topology> buildTopology(const NamedShape& s);

// "f12" of "f12:fillet(...)" as a number (for choosing the oldest name); large if none.
long featureNumber(const std::string& name);
// Shortens names over the length limit to a stable hash.
std::string compactName(const std::string& name);

// Names for `result` from the inputs' names through an operation's history:
// faces modified from an input face keep its names; faces generated from an input edge /
// vertex / face get "<fid>:<tag>(<its key>)"; `extra` (may be null) names others first.
// Faces still unnamed get "<fid>:face<k>".
FaceNamesPtr propagateNames(const TopoDS_Shape& result, const std::vector<NamedShape>& inputs,
                            const Handle(BRepTools_History)& history, const std::string& fid,
                            const std::string& tag, const FaceNames* extra = nullptr);
// Faces of `shape` without a name in `names` get "<fid>:face<k>" (a copy is returned).
FaceNamesPtr completeNames(const TopoDS_Shape& shape, const FaceNamesPtr& names, const std::string& fid);
// Every face of `copy` (a transformed copy of `original` made by `history`) gets
// "<prefix>/<name>" for each name of its original.
FaceNamesPtr prefixedNames(const TopoDS_Shape& copy, const NamedShape& original,
                           const Handle(BRepTools_History)& history, const std::string& prefix);

// ---- References

struct Body;
struct ModelState;

enum class RefKind { Face, Edge, Vertex };
const char* refKindName(RefKind k);

// The stored form of a reference to element `index` (0-based topology index) of a body.
Json makeReference(const Body& body, RefKind kind, int index);

// Is this JSON an input-form reference ({"body", "edge": 17} or a selection item) that the op
// must turn into a stored one?
bool isRawReference(const Json& j);
// Rewrites every raw reference inside `data` (recursively) to its stored form, against `state`.
// Throws std::runtime_error naming the reference when it doesn't exist.
bool bindReferences(Json& data, const ModelState& state);

struct Resolved {
    std::string body;          // body id ("" when lost)
    RefKind kind = RefKind::Face;
    std::vector<int> topo;     // topology indices in that body (several: pieces of a split edge)
    std::string how;           // name | context | geometry | ambiguous | lost
    std::string message;       // for warnings
    bool ok() const { return !topo.empty(); }
};
// `ref` is a stored reference ({"body", "face" | "edge" | "vertex": {...}}).
Resolved resolveReference(const ModelState& state, const Json& ref);
// The stored references in `data` that are found only by their shape, but exactly (the same kind of element, where it was, as
// big: what its names were has changed, as an inserted design's face numbers did), stored again by the names they have now, so
// they're found by name from here on (what else they held, an occurrence, a context, kept). True if any was.
bool rebindExactReferences(Json& data, const ModelState& state);

// Topology of a body as JSON for queries and the UI: faces and edges with names and geometry.
Json describeTopology(const Body& body);

} // namespace cc::doc
