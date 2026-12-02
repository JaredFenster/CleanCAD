#pragma once

// Features: immutable definitions (type + JSON data) plus a registry of feature types that
// know how to validate and build them.

#include "cc/doc/Model.h"
#include "cc/doc/Parameters.h"

#include <gp_Trsf.hxx>
#include <nlohmann/json.hpp>

#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace cc::doc {

using Json = nlohmann::ordered_json;

struct FeatureDef {
    std::string id;          // stable: "f<N>"
    std::string type;        // "sketch", "extrude", "plane", ...
    std::string name;        // display name, unique in the design ("Extrude1")
    std::string component;   // the component it builds into; empty: the root
    bool suppressed = false;
    std::string branch;      // a branch of the timeline it's in (Definition::branches); empty: the main one
    Json data;               // type-specific; dimensions hold model parameter names ("d3")
};
using FeaturePtr = std::shared_ptr<const FeatureDef>;

class FeatureError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
    FeatureError(const std::string& what, std::vector<std::string> ids) : std::runtime_error(what), related(std::move(ids)) {}
    std::vector<std::string> related;   // what it's about, by id (a sketch edit's conflicting constraints)
};

struct FeatureRecord {
    // OtherBranch: in a branch of the timeline the active configuration doesn't build (or on the main timeline past the
    // point its branch comes off).
    enum class Status { Ok, Warning, Error, Suppressed, RolledBack, OtherBranch };
    Status status = Status::Ok;
    std::vector<std::string> messages;
    // What its face / edge references resolved to: [{"field", "body", "kind", "topo": [...],
    // "how": name | context | geometry | ambiguous | lost}] (for highlighting and "reselect").
    Json refs = Json::array();
    double ms = 0;           // build time (0 when it came from the cache)
    bool cached = false;
    // Warnings the user disregarded (Definition::disregardedWarnings: by their text), taken out of messages; with none
    // left the status is Ok. Set after the build (the cache keeps them as built).
    std::vector<std::string> disregarded;
    // What it worked out that's worth knowing but isn't a warning (a loft's fit: its control points before and after, how
    // far it is from the exact loft): d.info()["timeline"][i]["details"].
    Json details = Json::object();
};
std::string_view statusName(FeatureRecord::Status s);

struct Definition;

// A stored reference's "context" (12 numbers: how its occurrence sat in the feature's component).
gp_Trsf contextTrsf(const Json& context);

// Tests only: CLEANCAD_TEST_BUILD_DELAY_MS=<n> makes each feature built (not an assembly feature) take n ms longer, a
// slow model without a big one (tests/app/busy_view_ui.py). Read each time.
void testBuildDelay(const FeatureDef& feature);

// What a feature's build() sees and changes.
class BuildContext {
public:
    BuildContext(const Definition& def, const ParameterValues& values, const FeatureDef& feature,
                 ModelState& state, FeatureRecord& record)
        : def(def), values(values), feature(feature), state(state), record(record) { testBuildDelay(feature); }

    const Definition& def;
    const ParameterValues& values;
    const FeatureDef& feature;
    ModelState& state;       // starts as a copy of the previous state
    FeatureRecord& record;

    // Evaluate a field holding an expression (or a plain number).
    double length(const Json& field) const;
    double angle(const Json& field) const;
    double number(const Json& field) const;

    void warn(std::string message);
    // Adds a body built by this feature; returns its id. Faces without a name in `names` get
    // weak ones ("<feature>:face<k>").
    std::string addBody(TopoDS_Shape solid, FaceNamesPtr names = nullptr);
    // Is it in the component this feature builds into?
    bool owns(const Body& b) const;
    // Gives an existing body a new shape (and names). Throws for a body of another component.
    void setBody(const Body& b, const NamedShape& s);
    // Geometric inputs (docs: AGENTS.md "References"). Any of:
    //   "XY" | "XZ" | "YZ" (planes), "X" | "Y" | "Z" (axes), "O" (the origin),
    //   a construction plane / axis / point feature (id or name),
    //   {"sketch": <sketch>, "curve": <id>} (a line: an axis; a circle / arc: its axis) or
    //   {"sketch": <sketch>, "point": <id>},
    //   a stored face / edge / vertex reference (a planar face: its plane; a cylinder, cone or
    //   circle: its axis; a line: its axis; a vertex: a point).
    // `field` names the data key in errors.
    gp_Ax3 plane(const Json& ref, const std::string& field = "plane");
    gp_Ax1 axis(const Json& ref, const std::string& field = "axis");
    gp_Pnt point(const Json& ref, const std::string& field = "point");
    // A direction: an axis-like reference, or a plane's normal.
    gp_Dir direction(const Json& ref, const std::string& field = "direction");

    // Resolves stored face / edge / vertex references (one, or a list): each hit is a body
    // and topology indices in it. Weak resolutions warn; lost ones warn and are skipped. Throws
    // FeatureError when `field` had references and every one is lost.
    struct Hit {
        const Body* body = nullptr;
        RefKind kind = RefKind::Face;
        std::vector<int> topo;
        int source = 0;   // index of the reference in the list
    };
    std::vector<Hit> resolve(const Json& refs, const std::string& field);

    // Most features need real surfaces, and a mesh has none. Does this one take meshes? Those that move them, name
    // them or are the Mesh tab's do.
    bool meshWelcome() const;
    // Throws, saying what to do, when `b` is a mesh and this feature can't take one.
    void refuseMesh(const Body& b, const std::string& field) const;
    // The same for surfaces and what needs a solid.
    bool surfaceWelcome() const;
    void refuseSurface(const Body& b, const std::string& field) const;

private:
    int m_bodiesAdded = 0;
};

struct DimensionField {
    std::string key;         // top-level data key ("distance")
    UnitKind unit;
};

struct FeatureType {
    std::string type;
    std::string namePrefix;                       // "Extrude" -> Extrude1, Extrude2, ...
    std::vector<DimensionField> dimensions;       // fields that become model parameters
    // Throws FeatureError for data that can never build (wrong types, missing fields).
    std::function<void(const Json& data, const Definition& def)> validate;
    std::function<void(BuildContext& ctx)> build;
    // Nothing to build: it acts on the assembly, after the timeline (joints, rigid groups, motion
    // links). Editing one rebuilds no geometry, and it leaves the regeneration's cache keys alone.
    bool assemblyOnly = false;
    // Its result doesn't depend on the model before it (stored bodies: an import, an inserted or derived design): when only
    // what's before it changed (a part deleted, inserted or updated earlier in an assembly's timeline), what it made is put on
    // the new model as it was, not built again (Regen.cpp; RegenResult::carried counts them).
    bool standalone = false;
    // Feature ids this feature's data refers to (a sketch, a plane): they must come earlier.
    std::function<std::vector<std::string>(const Json& data)> references;
    // Visits every field of `data` that holds an expression (dimension fields included), with
    // the unit it is evaluated in. Used for renames, validation and cache keys, so enum strings
    // ("join", "all") are never mistaken for parameter names.
    using ExprVisitor = std::function<void(Json& field, UnitKind unit)>;
    std::function<void(Json& data, const ExprVisitor& visit)> expressions;
    // Dimension fields beyond the top-level `dimensions` (a sketch's dimensions), each under a
    // key that stays the same across edits ("dim:k3"), so a dimension keeps its parameter.
    using DimSlotVisitor = std::function<void(const std::string& slot, Json& field, UnitKind unit)>;
    std::function<void(Json& data, const DimSlotVisitor& visit)> dimensionSlots;
};

// Calls visit on every expression field of a feature (on a const copy for reading).
void forEachExpression(const FeatureDef& f, const std::function<void(const std::string& text, UnitKind unit)>& visit);

const FeatureType* findFeatureType(std::string_view type);
std::vector<std::string> featureTypeNames();

} // namespace cc::doc
