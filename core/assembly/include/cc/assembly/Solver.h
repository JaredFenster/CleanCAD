#pragma once

// The assembly solver: rigid parts, joints between them, what follows when one moves. No CAD in
// here (docs/phase6/SOLVER.md): cc::doc turns occurrences and joints into a Model.
//
//   parts joined rigidly                 -> one cluster (a rigid joint is no variable at all)
//   joints among clusters, from ground   -> a spanning tree: each joint places the next cluster
//                                           directly from its values (the graph pass)
//   joints left over (they close loops)  -> blocks: the loops sharing joints, each solved
//                                           numerically over its own joints' values only
//
// A joint places part b on part a:  T_b = T_a * frameA * motion(q) * frameB^-1
// A change touches the clusters below what changed and the blocks holding what changed, so one
// joint in a 1000-part mechanism costs what its own branch costs. Everything is on the caller's
// thread; a Solver is cheap enough to build per regeneration.

#include <Eigen/Dense>

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace cc::assembly {

using Vec3 = Eigen::Vector3d;
using Mat3 = Eigen::Matrix3d;

// A rigid transform: x' = r x + p (millimetres).
struct Xform {
    Mat3 r = Mat3::Identity();
    Vec3 p = Vec3::Zero();

    Xform operator*(const Xform& o) const { return {r * o.r, r * o.p + p}; }
    Vec3 apply(const Vec3& x) const { return r * x + p; }
    Xform inverse() const
    {
        const Mat3 rt = r.transpose();
        return {rt, -(rt * p)};
    }
    // Row-major 3x4: r00 r01 r02 px  r10 r11 r12 py  r20 r21 r22 pz.
    std::array<double, 12> toArray() const;
    static Xform fromArray(const std::array<double, 12>& a);
    static Xform translation(const Vec3& v) { return {Mat3::Identity(), v}; }
    static Xform rotation(const Vec3& axis, double angle);
    // Same transform within a tolerance (mm, and radians-ish for the rotation).
    bool near(const Xform& o, double pos = 1e-6, double rot = 1e-7) const;
};

// Rotation vector of a rotation matrix (its log), robust near 0 and pi.
Vec3 rotationVector(const Mat3& r);

// Each type's degrees of freedom, in the order q holds them:
//   rigid:        none
//   revolute:     q0 rotation about z
//   slider:       q0 along z
//   cylindrical:  q0 rotation about z, q1 along z
//   pin_slot:     q0 rotation about z (the pin), q1 along x (the slot)
//   planar:       q0 rotation about z (the normal), q1 along x, q2 along y
//   ball:         q0 about z, q1 about y, q2 about x (yaw, pitch, roll)
// SolidWorks' mates that no Fusion joint is:
//   parallel:     q0 rotation about z (the normals), q1, q2, q3 along x, y, z
//   angle:        q0 rotation about z, q1, q2, q3 along x, y, z, then the joint's `middle` (a tilt about x), q4 rotation about the tilted z
//   tangent:      q0 rotation about z (the plane's normal), q1, q2 along x, y, then `middle` (out the radius, the axis laid in the plane),
//                 q3 rotation about that axis
enum class JointType { Rigid, Revolute, Slider, Cylindrical, PinSlot, Planar, Ball, Parallel, Angle, Tangent };
constexpr int kMaxDof = 5;
int dofCount(JointType t);
bool dofIsAngle(JointType t, int dof);
const char* jointTypeName(JointType t);
std::optional<JointType> jointTypeFromName(const std::string& name);
Xform jointMotion(JointType t, const double* q, const Xform& middle = Xform());

// Each value of a joint as it stands, in the world (the view's jog handles): `frameA` already placed (T_a * frameA), q its
// values. A rotation turns about `axis` through `origin` (the point on its axis nearest the joint's origin now), its zero
// along `u` and 90 degrees along `v`; a slide runs along `axis`, its value 0 at `origin`. `at`: where the joint's origin is
// now (part b's frame), the same for every value.
struct DofAxis {
    int dof = 0;
    bool angle = false;
    Vec3 origin = Vec3::Zero(), axis = Vec3::UnitZ(), u = Vec3::UnitX(), v = Vec3::UnitY(), at = Vec3::Zero();
};
std::vector<DofAxis> jointAxes(JointType t, const Xform& placedFrameA, const double* q, const Xform& middle = Xform());

struct Limit {
    std::optional<double> min, max, rest;   // radians or mm
};

struct Part {
    std::string id;
    Xform pose;             // where it is now: world
    bool grounded = false;  // never moves (all grounded parts are one fixed thing)
};

// Part b rides part a: T_b = T_a * relative. (A sub-assembly's parts on it, rigid groups.)
struct RigidLink {
    int a = -1, b = -1;
    Xform relative;
    int source = -1;        // reported against joints[source] when it can't hold (-1: nothing to report)
};

struct Joint {
    std::string id;
    JointType type = JointType::Rigid;
    int a = -1, b = -1;
    Xform frameA, frameB;   // the joint's frame in each part's coordinates
    std::array<Limit, kMaxDof> limits;
    std::array<double, kMaxDof> q{};
    Xform middle;           // angle, tangent: the fixed step in the middle of the motion
    bool locked = false;    // all values fixed at q, including when closing a loop or following a motion link
};

// q[jointB][dofB] = ratio * q[jointA][dofA] + offset
struct MotionLink {
    std::string id;
    int jointA = -1, dofA = 0, jointB = -1, dofB = 0;
    double ratio = 1, offset = 0;
};

struct Model {
    std::vector<Part> parts;
    std::vector<RigidLink> rigid;
    std::vector<Joint> joints;
    std::vector<MotionLink> links;
};

struct JointState {
    bool ok = true;              // false: it can't hold (over-constrained); message says why
    std::string message;
    double gap = 0;              // a joint closing a loop: how far its two places are apart now (mm; 0 on a tree joint)
    double angleGap = 0;         // ... and how far its two frames are turned from where the joint holds them (rad)
    bool inLoop = false;
    std::array<bool, kMaxDof> atLimit{};
};

// One value to set (Solver::setValues, travel): joint, which of its values, in radians or mm.
struct ValueGoal {
    int joint = -1, dof = 0;
    double value = 0;
    double lead = 0;   // how far it goes in all (a pose's whole way, in drive's steps): which values lead in a loop (setValues)
};

struct StepResult {
    bool ok = true;              // false: it couldn't go there: everything stayed at the last good pose
    bool limited = false;        // a limit stopped it
    double value = 0;            // drive: the value it reached
    std::string message;
    int iterations = 0;          // numeric iterations this took (0: the graph pass alone)
    // Why it stopped short, for the caller to say by name:
    int stopJoint = -1, stopDof = -1;   // the joint (and value) whose limit stopped it (limited)
    int loopJoint = -1;          // not ok: the joint closing the loop that couldn't follow (Solver::loopJoints names the rest)
    double gap = 0;              // ... how far apart its two places stay at the value asked for (mm; the nearest it came)
    double angleGap = 0;         // ... and turned (rad)
};

class Solver {
public:
    explicit Solver(Model model);

    const Model& model() const { return m_model; }
    const std::vector<Xform>& poses() const { return m_poses; }
    // Parts moved since the last clearChanged() (each once): what the view has to update.
    const std::vector<int>& changed() const { return m_changed; }
    void clearChanged();
    // Every part counted as moved (a solver put back as it was: the view has to show all of it again).
    void markAllChanged();

    double value(int joint, int dof) const { return m_q[size_t(m_dofStart[size_t(joint)] + dof)]; }
    const JointState& jointState(int joint) const { return m_jointStates[size_t(joint)]; }
    const std::vector<std::string>& linkErrors() const { return m_linkErrors; }   // per link: "" fine

    // Sets a joint's value; everything that depends on it follows. Past a limit it goes to the
    // limit (limited). In a loop that can't reach it, it stops at the furthest it could reach.
    StepResult drive(int joint, int dof, double value);
    // Pulls the part at `grabLocal` (part coordinates) towards `target` (world) as far as joints
    // and limits let it. A part not tied to ground moves as a whole with what's jointed to it
    // (translation only).
    StepResult dragTo(int part, const Vec3& grabLocal, const Vec3& target);
    // Several values at once (a named pose): each master on no loop set to its goal; in a loop its mobility's worth of the
    // values given lead, as when they're driven: held at their goals, the others closing the loop from where they were (the
    // inputs first, joints on the ground, then by `lead`, else by how far each goes now). Taken if it closes on its branch
    // (nothing else jumps more than three of their steps); else the loop's values started at their goals and closed the
    // smallest change of them away (where the goals already close it, exactly there). Limits kept. Not ok: a loop can't
    // close there, everything as it was. A master given twice takes the first word.
    StepResult setValues(const std::vector<ValueGoal>& goals);
    // From where each value is to its goal, all together, in steps no longer than drive's (0.15 rad, 5 % of the model), each
    // solved from the last (setValues), so every loop stays closed on its branch all the way, as the mechanism would move.
    // A step it can't take: as far as it goes (by halves), not ok, `value` the fraction of the way it got (1: all of it).
    StepResult travel(const std::vector<ValueGoal>& goals);
    double scale() const { return m_scale; }   // the model's size (mm): what drive's 5 % steps are of
    // Puts a part's whole free mechanism where this part lands at `pose`; false if it's tied to
    // ground (nothing free to move).
    bool place(int part, const Xform& pose);
    // Every value that has a rest goes to it.
    StepResult toRest();

    // ---- Structure, for reports and tests
    int clusterCount() const { return int(m_clusters.size()); }
    int loopCount() const { return int(m_closures.size()); }
    int blockCount() const { return int(m_blocks.size()); }
    int dofs() const { return m_mobility; }   // the mechanism's free values (mobility)
    bool isFixed(int part) const { return m_partCluster[size_t(part)] == 0; }   // grounded, or rigid to what is
    bool isTiedToGround(int part) const;
    int clusterOf(int part) const { return m_partCluster[size_t(part)]; }
    // No ground and no joint places it: it heads a mechanism of its own (alone, or with what's jointed to it), standing where
    // it's put (place). What a named pose keeps a placement for.
    bool isFreeRoot(int part) const
    {
        const int c = m_partCluster[size_t(part)];
        return c != 0 && m_clusters[size_t(c)].parent < 0;
    }
    // The joints round the loop a joint closes, the closing one first (empty: it closes none).
    std::vector<int> loopJoints(int closingJoint) const;

    // Loops count as closed within these (mm, rad): what every loop joint holds to after a drive, drag or motion. (What no
    // value of a loop can reach, its constraints being redundant, a planar linkage's axes a hair off parallel, is held to
    // a rigid tie's 1e-3 mm, 1e-5 rad instead: Solver.cpp solveLoops.)
    static constexpr double kLoopPosTol = 1e-7;
    static constexpr double kLoopRotTol = 1e-8;

private:
    struct Cluster {
        std::vector<int> parts;
        std::vector<Xform> offsets;      // each part in the cluster's frame
        Xform pose;
        int parent = -1;
        int edge = -1;                   // joint placing it (its index in m_edges)
        int root = -1;
    };
    struct Edge {                        // a joint in the spanning tree
        int joint = -1;
        int child = -1, parent = -1;
        bool reversed = false;           // the joint's a is the child
        Xform nearFrame, farFrameInv;    // in the parent's / child's cluster frame
    };
    struct Closure {                     // a joint closing a loop
        int joint = -1;
        int ca = -1, cb = -1;
        Xform frameA, frameB;            // in the clusters' frames
        std::vector<std::pair<int, int>> path;   // tree edges on the way: (edge, +1 a side / -1 b side)
        int block = -1;
    };
    struct Block {
        std::vector<int> closures;
        std::vector<int> edges;          // in tree order
        std::vector<int> dofs;           // every value in it
        int mobility = 0;
    };
    struct Twist {                       // what one value does, in the world
        int dof;
        Vec3 axis;                       // direction
        Vec3 origin;                     // a point on it (rotation)
        bool rotation;
        double sign;
    };
    struct Target {
        int cluster = -1;
        Vec3 local = Vec3::Zero();
        Vec3 world = Vec3::Zero();
        std::vector<int> path;           // tree edges from the ground to it
    };

    void buildClusters();
    void buildTree();
    void buildLinks();
    void buildBlocks();
    void updateCluster(int c);
    void updateDirty();
    void setMaster(int master, double value);
    void twistsOfEdge(const Edge& e, std::vector<Twist>& out) const;
    void twistsOfClosure(const Closure& c, std::vector<Twist>& out) const;
    Xform closureX(const Closure& c) const;
    double residualNorm(const std::vector<int>& closures) const;
    bool solveLoops(const std::vector<int>& closures, const std::vector<int>& edges,
                    const std::vector<int>& locked, const Target* target, double targetWeight,
                    int maxIterations, int& iterations, bool* limited);
    bool settle(std::vector<int> changedMasters, std::vector<int> locked, int& iterations);
    // Values back as they were (`q`), with the clusters of every block whose values that changes.
    void restoreValues(const std::vector<double>& q);
    // The closure (of these) furthest from closed, and its gap (mm, rad).
    int worstClosure(const std::vector<int>& closures, double& gap, double& angleGap) const;
    // The joint whose own limit is `master`'s bound on that side (a follower's may be).
    int limitingJoint(int master, bool atMax, int* dof) const;
    void refreshStates();
    void computeMobility();
    void clampAll();

    Model m_model;
    std::vector<Xform> m_poses;
    std::vector<int> m_partCluster;
    std::vector<Cluster> m_clusters;       // [0] is the ground
    std::vector<Edge> m_edges;
    std::vector<Closure> m_closures;
    std::vector<Block> m_blocks;
    std::vector<int> m_order;              // clusters, parents first
    std::vector<int> m_dofStart;           // per joint: its first value in m_q
    std::vector<double> m_q;
    std::vector<int> m_dofJoint;
    std::vector<int> m_master;             // per value: the value it follows (itself if free)
    std::vector<char> m_fixed;             // per master: at least one of its joint values is locked
    std::vector<double> m_ratio, m_offset;
    std::vector<std::vector<int>> m_slaves;   // per master: the values following it (itself too)
    std::vector<double> m_min, m_max;      // per master, in its own terms
    std::vector<int> m_jointEdge, m_jointClosure;   // per joint: index or -1
    std::vector<int> m_dofBlock;           // per value: its block or -1
    std::vector<JointState> m_jointStates;
    std::vector<std::string> m_linkErrors;
    std::vector<char> m_dirtyEdge, m_dirtyCluster, m_changedFlag;
    std::vector<int> m_changed;
    double m_scale = 100;
    int m_mobility = 0;
    bool m_ignoreLimits = false;           // solveLoops: limits left out (to tell a limit from a loop out of reach)
};

} // namespace cc::assembly
