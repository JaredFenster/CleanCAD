#pragma once

// Components, occurrences and joints as the solver sees them (docs/phase6/SOLVER.md).
//
// Every occurrence of a component, at every level, is one *instance*, named by its path from the
// root ("o1/o4"; "" is the root itself). Each instance is one part of the solver. A body is built
// once, in its component's coordinates (the regeneration knows nothing of where it's placed);
// each instance of the component shows it at that instance's pose.
//
// Moving things never regenerates anything: `LiveAssembly` solves on the caller's thread and
// tells a listener which instances moved; committing what it reached is one op (assembly.pose),
// whose regeneration finds every feature in its cache.

#include "cc/assembly/Solver.h"
#include "cc/doc/Definition.h"
#include "cc/doc/Model.h"

#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

namespace cc::doc {

struct RegenResult;

struct AssemblyInstance {
    std::string path;        // "o1/o4"; "" = the root
    std::string occurrence;  // its last step ("o4"); "" = the root
    std::string component;   // "" = the root component
    int parent = -1;         // instance index
    int part = 0;            // solver part (the same index as the instance)
    bool grounded = false;
    bool visible = true;
};

// One joint of the solver: a joint feature, for one instance of the component that holds it.
struct AssemblyJoint {
    std::string feature;     // feature id
    std::string key;         // "<feature>" in the root, "<feature>@<path of the instance>" else
    std::string prefix;      // that instance's path
    std::string type;
    std::string name = {};   // the feature's name (what messages call it)
};

struct Assembly {
    std::vector<AssemblyInstance> instances;             // [0] is the root
    std::unordered_map<std::string, int> byPath;
    std::map<std::string, std::vector<int>> ofComponent; // component id ("" root) -> its instances
    cc::assembly::Model model;
    std::vector<AssemblyJoint> joints;                   // parallel to model.joints
    std::vector<std::string> linkFeatures;               // parallel to model.links
    // Solved, as the definition stands:
    std::vector<cc::assembly::Xform> poses;              // world, per instance
    std::vector<cc::assembly::JointState> states;        // per joint
    std::vector<std::array<double, cc::assembly::kMaxDof>> values;           // per joint
    int dofs = 0, loops = 0, blocks = 0, clusters = 0;
    // Per instance: how many values it still has free (grounding it takes that many from dofs); 0 fully constrained
    // (SolidWorks' fully defined), -1 not worked out (a large assembly).
    std::vector<int> freeDofs;
    // Per instance: no ground and no joint places it (Solver::isFreeRoot): it stands where it's put, so a named pose keeps its
    // placement; every other part's place follows from the joints' values, and a pose keeps only those.
    std::vector<char> freePlaced;
    double ms = 0;

    int instanceOf(const std::string& path) const
    {
        auto it = byPath.find(path);
        return it == byPath.end() ? -1 : it->second;
    }
};
using AssemblyPtr = std::shared_ptr<const Assembly>;

// Builds and solves the assembly of a regenerated timeline; joint features' records get their
// status here (records has one per feature). Null when the design has no occurrences or joints.
AssemblyPtr buildAssembly(const Definition& def, const ParameterValues& values,
                          const std::vector<std::shared_ptr<const ModelState>>& states,
                          std::vector<FeatureRecord>& records);

// What the view shows: one per body per instance of its component.
struct PlacedBody {
    std::string object;      // "<body>" in the root, "<body>@<path>" else: the SceneObject id
    std::string body;
    std::string path;
    int part = 0;
};
std::vector<PlacedBody> placedBodies(const RegenResult& r);

// Placement of the component instance used for in-context feature editing. Root is identity.
// Keep sketch model coordinates local; apply this only when displaying/picking them in the view.
gp_Trsf componentPlacement(const Definition& def, const Assembly* current, const std::string& component);

// "<body>@<path>" split. Without an '@' path is empty.
void splitObjectId(const std::string& object, std::string& body, std::string& path);

// {"components": [...], "occurrences": [...], "joints": [...], "active", "dof", "loops", ...}
// with where everything is now (`poses`: the live ones; default: as solved in the regeneration).
Json describeAssembly(const Definition& def, const Assembly& a, const std::vector<cc::assembly::Xform>* poses = nullptr,
                      const std::vector<std::array<double, cc::assembly::kMaxDof>>* values = nullptr,
                      const std::vector<cc::assembly::JointState>* states = nullptr);

// Where everything stands, as a named pose keeps it (Definition's NamedPose): {"values": {joint key: [radians / mm, ...]}} for
// every moving joint and {"poses": {path: 12 numbers, in its parent}} for the instances no joint or ground places
// (Assembly::freePlaced), `pending` (LiveAssembly::pending(): moves not captured) over the solve.
Json assemblySnapshot(const Assembly& a, const Json& pending = Json::object());

// The names of a joint type's values, in q order ("rotation"; "rotation", "slide"; ...).
std::vector<std::string> jointValueNames(cc::assembly::JointType t);

// Transforms as ops take them: [12 numbers, row-major 3x4], or {x, y, z (mm), rx, ry, rz (deg,
// about X then Y then Z)} or {axis: [x, y, z], angle (deg), about: [x, y, z], x, y, z}.
// Throws FeatureError naming `field`.
cc::assembly::Xform parseTransform(const Json& j, const std::string& field);
Json transformJson(const cc::assembly::Xform& x);
std::array<double, 12> toTransform(const cc::assembly::Xform& x);
cc::assembly::Xform fromTransform(const Transform& t);

// Path as ids from ids or names ("Arm:1/o4"), relative to component `scope`: every step has to be
// an occurrence of what the step before it holds. Throws FeatureError naming `field`.
std::string normalizePath(const Definition& def, const std::string& scope, const std::string& path, const std::string& field);

// Readies a joint, rigid group or motion link's data as feature.add / feature.edit do: occurrence
// paths normalized and inferred from what was picked, as-built and rigid-group poses captured
// (from `current`, the assembly as it stands). Throws FeatureError naming the field.
void prepareAssemblyFeature(FeatureDef& f, const Definition& def, const ModelState& before, const Assembly* current);

// A reference picked in another component's occurrence stores how that occurrence sat relative to
// the feature's component ("context"); plane / axis / point inputs and projections use it, so
// geometry keeps its place without regenerating when something later moves (Fusion's captured
// position). Rewrites every such reference in `data`.
void captureContext(Json& data, const std::string& component, const Definition& def, const Assembly* current);

// But a sketch's projections of another occurrence's body follow it (Fusion's in-context projection): at each regeneration
// their "context" is where that occurrence stands in `current`, relative to the sketch's component. The sketch's data with
// them so, or nullopt if each already is (or none is placed; "follow": false in a projection keeps it as it sat).
// Plane / axis / point inputs and a sketch on another occurrence's face stay as they sat.
std::optional<Json> followProjections(const FeatureDef& sketch, const Definition& def, const Assembly* current);
// A standard part's cut (a Hole {"part": id} in another component than its part's, features/StandardParts.cpp) follows where
// the part's occurrence stands in `current`, relative to the hole's component: its data with "_placement" (12 numbers; none
// where it was made, at the identity), or nullopt if it already says so. A move, a drive or a captured drag rebuilds the hole.
std::optional<Json> followPartCut(const FeatureDef& hole, const Definition& def, const Assembly* current);
// One projection of a sketch in `component` so; true if it changed.
bool followProjection(Json& projection, const std::string& component, const Definition& def, const Assembly* current);
// The definition's instances placed as stored (no solve): null without occurrences.
AssemblyPtr storedPlacement(const Definition& def);

// Fusion's captured positions: Position features ("position", Capture Position) on the timeline, each holding where the
// occurrences it moved stood ({"poses": {path: [12], in its parent}}) and its joints' values ({"values": {key: [...]}}).
// The ones built (before the marker, not suppressed, in the active branch) lie over the stored placements in timeline
// order, the latest word on each path / key winning; rolled back, suppressed or deleted, the parts stand as before them.
struct CapturedPositions {
    std::map<std::string, Transform> poses;                    // path -> local transform
    std::map<std::string, std::vector<double>> values;         // joint key -> values
    bool empty() const { return poses.empty() && values.empty(); }
};
CapturedPositions capturedPositions(const Definition& def);
// The index of the built Position feature with the last word on `key` in `field` ("poses" | "values"), or -1.
int positionHolding(const Definition& def, const char* field, const std::string& key);
// The definition with its built Position features' placements written into the stored ones and every Position feature
// taken out (an assembly inserted flexible: its parts come in where it shows them).
void bakePositions(Definition& def);

// Occurrences gone, with what's on them (joints, rigid groups, their copies' timeline entries, components
// placed nowhere else).
void deleteOccurrences(Definition& d, const std::set<std::string>& ids);

// An op on components, occurrences or poses; false if `op` isn't one. Schema: AssemblyOps.cpp.
// `current` may be null (nothing placed yet); `before` gives the model at the timeline's end.
bool applyAssemblyOp(std::string_view op, Json& args, Definition& d, Json& result, std::string& label,
                     const Assembly* current, const ModelState* finalState);

// The op feature.add makes when data has op: "component": the feature builds into a new component
// with one occurrence, under the active one. Returns the component's id.
std::string addComponentFor(Definition& d, const std::string& name);

class ContactSet;
class BuildContext;

// Where an origin spec ({ref}, {body}, {point}, {geometry}, {frame}, {joint_origin}) stands, in the feature's component.
cc::assembly::Xform originFrameOf(BuildContext& ctx, const Json& origin, const std::string& field);
// An origin's "normal" (which of its frame's axes takes the snap's direction: the face normal, hole axis, edge direction):
// "z" (default) | "x" | "y". The frame turned so the axes go round cyclically, right-handed: "x": (x, y, z) <- (z, x, y),
// "y": (x, y, z) <- (y, z, x). (0, 1, 2: x, y, z.)
int normalAxisIndex(const std::string& normal);   // -1: not one of them
cc::assembly::Xform withNormalAxis(const cc::assembly::Xform& f, int axis);
// Where the snap's direction is in an origin's frame (its "normal", and a Joint Origin's own when it names one): 0, 1, 2.
int normalAxisOf(BuildContext& ctx, const Json& origin);
// The axis a flip turns about, the frame's normal axis being `axis`: the next one round (Z's: x, as ever; X's: y; Y's: z).
cc::assembly::Vec3 flipAxisOf(int axis);
class LiveAssembly;
// Where a Joint Origin stands in the world (as the live assembly has its occurrence just now, when it's given and is r's).
std::optional<cc::assembly::Xform> jointOriginWorld(const RegenResult& r, const std::string& id, const LiveAssembly* live = nullptr);
// Where a joint's pick would put its origin, in the world (the Joint dialog's triads): a pick as the dialog holds it
// ({"body": "<body>@<path>", "kind", "topo"}, {"geometry": ...} or {"joint_origin": id}), snapped. None if it can't be.
std::optional<cc::assembly::Xform> jointPickWorld(const RegenResult& r, const Json& pick, const std::string& snap = "center");
// (A pick may also be a whole <origin> holding picks: {"ref", "at"}, {"between"}, {"edges"}: bound and resolved as the
// joint will be.)

// Fusion's Ctrl-held snap points on a face (where a joint's place is picked): the face's centre, a round face's axis ends,
// each round edge's centre, each corner, each edge's middle (seams and repeats left out). Each is an <origin> as the
// dialog's field holds it (picks inside: {"ref": face, "snap"} or {"ref": face, "at": {"ref": edge / vertex, "snap"}}, so
// it's stored as persistent references and turned as the face is), with where it stands in the world.
struct JointSnap {
    std::string kind;     // center | axis_start | axis_end | circle_center | corner | midpoint
    Json origin;
    cc::assembly::Xform world;
};
std::vector<JointSnap> jointFaceSnaps(const RegenResult& r, const Json& facePick);

// The solver running live on the caller's thread, over one regeneration's assembly.
class LiveAssembly {
public:
    explicit LiveAssembly(AssemblyPtr assembly);
    // Starting where `from` stands (a copy of another live assembly's solver over the same assembly: its moves not captured).
    LiveAssembly(AssemblyPtr assembly, const cc::assembly::Solver& from);

    const Assembly& assembly() const { return *m_assembly; }
    cc::assembly::Solver& solver() { return m_solver; }
    const cc::assembly::Solver& solver() const { return m_solver; }

    // Called after anything moved; changed() is what did. The listener calls clearChanged().
    using Listener = std::function<void(LiveAssembly&)>;
    void setListener(Listener l) { m_listener = std::move(l); }
    const std::vector<int>& changed() const { return m_solver.changed(); }   // instance indices
    void clearChanged() { m_solver.clearChanged(); }

    // A joint by feature id / name / key, among the design's; prefix picks the instance when its
    // component has several. Values: a number (the joint's first value), or {"rotation": v, ...},
    // numbers in degrees or mm. Returns {"ok", "limited", "values", "message", "iterations", "ms"}.
    Json drive(const Definition& def, const std::string& joint, const Json& values, const std::string& prefix = "");
    // Pulls the instance `path` at `grab` (world; default its origin) to `to` (world). A second
    // call with the same grab_local keeps hold of the same spot.
    Json drag(const std::string& path, const Json& to, const Json& grabWorld);
    // Puts a free instance's mechanism at this world pose (false: tied to ground).
    Json place(const std::string& path, const Json& transform);
    Json toRest();
    // The drag is over (the next one grabs afresh).
    void endDrag() { m_grabPart = -1; }
    // Everything back where a copy of solver() taken earlier had it (a jog given up with Esc); the listener is told.
    void restore(cc::assembly::Solver saved)
    {
        m_solver = std::move(saved);
        m_solver.markAllChanged();
        m_grabPart = -1;
        notifyMoved();
    }

    // Moves not yet captured (Fusion's pending positions) come in steps, each one Undo takes back while they're
    // pending: markStep() just before a move starts. A drag's new grab, place, toRest and a motion mark their own;
    // a drive's caller marks it (a jog's drag once, not each of its drives).
    void markStep();
    bool undoStep();   // back to before the latest step that moved anything; false: none did
    bool samePosition(const LiveAssembly& other) const;
    void revert();     // everything back as the regeneration solved it (the steps forgotten)
    // The same assembly from a newer regeneration (an op that changed nothing placed: a named view saved, a colour): the
    // moves not captured kept, over it. False (nothing changed) if its parts or joints aren't the same ones.
    bool rebase(AssemblyPtr same);

    // {"poses": {path: [12]}, "values": {key: [q...]}}: everything that differs from the
    // regeneration's, for assembly.pose; empty when nothing changed.
    Json pending() const;
    // {"occurrences", "joints", ...} with the live poses.
    Json describe(const Definition& def) const;

    // A motion study (see the header of AssemblyOps.cpp): runs it to the end and reports what the
    // solver did per frame, without drawing.
    Json motion(const Definition& def, const Json& spec, bool notify = false);

    // Parts of `paths` (empty: all) stop at each other from here on (cc/doc/Contact.h).
    void enableContact(const RegenResult& r, const std::vector<std::string>& paths);
    bool contactEnabled() const { return m_contact != nullptr; }

    // Live pose of an instance.
    const cc::assembly::Xform& pose(int instance) const { return m_solver.poses()[size_t(instance)]; }

    // One step of a motion by time: for a window playing it frame by frame.
    struct MotionDrive {
        int joint = -1, dof = 0;
        std::vector<std::pair<double, double>> track;   // (seconds, value in solver units), ascending
    };
    struct MotionPlan {
        std::vector<MotionDrive> drives;
        double duration = 1;
        bool pingPong = false, loop = false;
    };
    MotionPlan planMotion(const Definition& def, const Json& spec) const;
    cc::assembly::StepResult stepMotion(const MotionPlan& plan, double t);   // t: seconds since the start

    // A named pose (Definition's NamedPose) reached through the joints, as the mechanism would move there: every joint's values
    // from where they stand to the pose's, together, in small steps, each solved (Solver::travel: closed loops held at every
    // step, limits kept; a step that can't be taken stops it there, not ok). Only the parts no joint or ground places
    // (Assembly::freePlaced) are carried to the pose's placements; what a pose saved before kept for jointed parts is left to
    // their joints. An unlimited angle goes the shorter way round.
    struct PosePlan {
        std::vector<cc::assembly::ValueGoal> from, to;   // per value; `from` taken when it's first stepped
        struct Free {
            int part = -1;
            cc::assembly::Xform from, to;               // world / in its parent
        };
        std::vector<Free> free;
        Json missing = Json::array();                  // the pose's joint keys and paths no longer here
        bool started = false;
        double at = 0;                                 // how far along it stands now
    };
    PosePlan planPose(const NamedPose& pose) const;
    // s: the fraction of the way (0..1; 1 the pose itself). The listener isn't told (notifyMoved). `value`: the fraction reached.
    cc::assembly::StepResult stepPose(PosePlan& plan, double s);
    // All the way at once: {"ok", "limited", "message"?, "missing", "iterations", "ms"}; the listener told.
    Json goToPose(const NamedPose& pose);
    // The way there, without moving anything here (on a copy): `frames` steps along it, each {"at" (fraction), "ok", "limited",
    // "gap" (mm), "angle_gap" (deg): the worst loop joint's then, "values": {joint key: [deg | mm]}, "poses"?: {path: [12],
    // world} for the `sample` paths}.
    Json posePath(const NamedPose& pose, int frames, const std::vector<std::string>& sample = {}) const;
    void notifyMoved();

private:
    int findJoint(const Definition& def, const std::string& joint, const std::string& prefix) const;
    // Runs a step; if it made parts cross, puts everything back as it was and says so. A long step is taken in shorter
    // ones first, by the caller, so a part can't jump clean through another.
    template <class Step>
    cc::assembly::StepResult guarded(Step step);

    AssemblyPtr m_assembly;
    cc::assembly::Solver m_solver;
    std::shared_ptr<ContactSet> m_contact;
    bool m_contactHit = false;                 // did the last guarded step get taken back?
    Listener m_listener;
    std::vector<cc::assembly::Solver> m_steps;   // as it was before each pending move (markStep)
    int m_grabPart = -1;
    cc::assembly::Vec3 m_grabLocal = cc::assembly::Vec3::Zero();
};

} // namespace cc::doc
