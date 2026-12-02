#include "cc/assembly/Solver.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <deque>
#include <functional>
#include <limits>
#include <map>
#include <numeric>
#include <set>

namespace cc::assembly {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kPosTol = Solver::kLoopPosTol;   // mm: a loop counts as closed
constexpr double kRotTol = Solver::kLoopRotTol;   // rad
constexpr double kGapError = 1e-3;  // mm: past this a joint is reported as not holding
// solveLoops: a singular value under this much of the largest counts as none; what no value reaches of a loop's residual
// needn't vanish, only be within what a rigid tie is held to (buildClusters).
constexpr double kRank = 1e-4;
constexpr double kRedundantPos = kGapError;   // mm
constexpr double kRedundantRot = 1e-5;        // rad

struct Elem {
    int dof;    // -1: the joint's fixed middle step
    int axis;   // 0 x, 1 y, 2 z
    bool rot;
};
constexpr int kMaxElems = kMaxDof + 1;

int elements(JointType t, Elem* e)
{
    switch (t) {
    case JointType::Rigid: return 0;
    case JointType::Revolute: e[0] = {0, 2, true}; return 1;
    case JointType::Slider: e[0] = {0, 2, false}; return 1;
    case JointType::Cylindrical: e[0] = {0, 2, true}; e[1] = {1, 2, false}; return 2;
    case JointType::PinSlot: e[0] = {1, 0, false}; e[1] = {0, 2, true}; return 2;
    case JointType::Planar: e[0] = {1, 0, false}; e[1] = {2, 1, false}; e[2] = {0, 2, true}; return 3;
    case JointType::Ball: e[0] = {0, 2, true}; e[1] = {1, 1, true}; e[2] = {2, 0, true}; return 3;
    case JointType::Parallel: e[0] = {1, 0, false}; e[1] = {2, 1, false}; e[2] = {3, 2, false}; e[3] = {0, 2, true}; return 4;
    case JointType::Angle:
        e[0] = {1, 0, false}; e[1] = {2, 1, false}; e[2] = {3, 2, false}; e[3] = {0, 2, true}; e[4] = {-1, 0, false}; e[5] = {4, 2, true};
        return 6;
    case JointType::Tangent: e[0] = {1, 0, false}; e[1] = {2, 1, false}; e[2] = {0, 2, true}; e[3] = {-1, 0, false}; e[4] = {3, 2, true}; return 5;
    }
    return 0;
}

Xform elemXform(const Elem& e, double q)
{
    Xform x;
    if (e.rot) {
        const double c = std::cos(q), s = std::sin(q);
        const int a = (e.axis + 1) % 3, b = (e.axis + 2) % 3;
        x.r(a, a) = c;
        x.r(a, b) = -s;
        x.r(b, a) = s;
        x.r(b, b) = c;
    } else {
        x.p[e.axis] = q;
    }
    return x;
}

// One element's step: its motion by q, or the fixed middle (inverse: undone).
Xform stepOf(const Elem& e, const double* q, const Xform& middle, bool inverse)
{
    if (e.dof < 0)
        return inverse ? middle.inverse() : middle;
    return elemXform(e, inverse ? -q[e.dof] : q[e.dof]);
}

} // namespace

std::array<double, 12> Xform::toArray() const
{
    return {r(0, 0), r(0, 1), r(0, 2), p[0], r(1, 0), r(1, 1), r(1, 2), p[1], r(2, 0), r(2, 1), r(2, 2), p[2]};
}

Xform Xform::fromArray(const std::array<double, 12>& a)
{
    Xform x;
    x.r << a[0], a[1], a[2], a[4], a[5], a[6], a[8], a[9], a[10];
    x.p = Vec3(a[3], a[7], a[11]);
    return x;
}

Xform Xform::rotation(const Vec3& axis, double angle)
{
    Xform x;
    x.r = Eigen::AngleAxisd(angle, axis.normalized()).toRotationMatrix();
    return x;
}

bool Xform::near(const Xform& o, double pos, double rot) const
{
    return (p - o.p).norm() <= pos && rotationVector(r * o.r.transpose()).norm() <= rot;
}

Vec3 rotationVector(const Mat3& r)
{
    const Vec3 w(r(2, 1) - r(1, 2), r(0, 2) - r(2, 0), r(1, 0) - r(0, 1));
    const double s = 0.5 * w.norm();
    const double c = 0.5 * (r.trace() - 1.0);
    if (s < 1e-9 && c > 0)
        return 0.5 * w;   // tiny: first order
    const double angle = std::atan2(s, c);
    // (Small angles too: w is its axis times 2 sin. Only near pi is w too small to say the axis. Small angles between
    // 1e-9 and 1e-6 rad had gone to the branch below and come back about whichever axis the diagonal picked, x mostly:
    // a loop left 1.5e-8 rad off about z was told it was off about x, which no joint of it could fix.)
    if (s > 1e-6 || c > 0)
        return w * (angle / (2.0 * s));
    // Near pi: the axis from the symmetric part.
    Mat3 b = (r + Mat3::Identity()) * 0.5;
    int k = 0;
    b.diagonal().maxCoeff(&k);
    Vec3 axis = b.col(k).normalized();
    if (axis.dot(w) < 0)
        axis = -axis;
    return axis * angle;
}

int dofCount(JointType t)
{
    Elem e[kMaxElems];
    const int n = elements(t, e);
    return int(std::count_if(e, e + n, [](const Elem& x) { return x.dof >= 0; }));
}

bool dofIsAngle(JointType t, int dof)
{
    Elem e[kMaxElems];
    const int n = elements(t, e);
    for (int i = 0; i < n; ++i)
        if (e[i].dof == dof)
            return e[i].rot;
    return false;
}

const char* jointTypeName(JointType t)
{
    switch (t) {
    case JointType::Rigid: return "rigid";
    case JointType::Revolute: return "revolute";
    case JointType::Slider: return "slider";
    case JointType::Cylindrical: return "cylindrical";
    case JointType::PinSlot: return "pin_slot";
    case JointType::Planar: return "planar";
    case JointType::Ball: return "ball";
    case JointType::Parallel: return "parallel";
    case JointType::Angle: return "angle";
    case JointType::Tangent: return "tangent";
    }
    return "?";
}

std::optional<JointType> jointTypeFromName(const std::string& n)
{
    for (JointType t : {JointType::Rigid, JointType::Revolute, JointType::Slider, JointType::Cylindrical,
                        JointType::PinSlot, JointType::Planar, JointType::Ball, JointType::Parallel, JointType::Angle, JointType::Tangent})
        if (n == jointTypeName(t))
            return t;
    return std::nullopt;
}

Xform jointMotion(JointType t, const double* q, const Xform& middle)
{
    Elem e[kMaxElems];
    const int n = elements(t, e);
    Xform x;
    for (int i = 0; i < n; ++i)
        x = x * stepOf(e[i], q, middle, false);
    return x;
}

std::vector<DofAxis> jointAxes(JointType t, const Xform& placedFrameA, const double* q, const Xform& middle)
{
    Elem e[kMaxElems];
    const int n = elements(t, e);
    const Vec3 at = (placedFrameA * jointMotion(t, q, middle)).p;
    std::vector<DofAxis> out;
    Xform f = placedFrameA;
    for (int i = 0; i < n; ++i) {
        if (e[i].dof >= 0) {
            DofAxis d;
            d.dof = e[i].dof;
            d.angle = e[i].rot;
            d.axis = f.r.col(e[i].axis);
            d.u = f.r.col((e[i].axis + 1) % 3);
            d.v = f.r.col((e[i].axis + 2) % 3);
            d.at = at;
            // A rotation: centred where its axis passes nearest the joint's origin; a slide: where its value is 0.
            d.origin = d.angle ? f.p + d.axis * d.axis.dot(at - f.p) : f.p;
            out.push_back(d);
        }
        f = f * stepOf(e[i], q, middle, false);
    }
    std::sort(out.begin(), out.end(), [](const DofAxis& a, const DofAxis& b) { return a.dof < b.dof; });
    return out;
}

// ---- Building --------------------------------------------------------------------------

Solver::Solver(Model model)
    : m_model(std::move(model))
{
    const size_t np = m_model.parts.size(), nj = m_model.joints.size();
    m_poses.resize(np);
    for (size_t i = 0; i < np; ++i) {
        m_poses[i] = m_model.parts[i].pose;
        m_scale = std::max(m_scale, m_poses[i].p.norm());
    }
    m_jointStates.resize(nj);
    m_jointEdge.assign(nj, -1);
    m_jointClosure.assign(nj, -1);
    m_changedFlag.assign(np, 0);
    m_dofStart.resize(nj);
    int total = 0;
    for (size_t j = 0; j < nj; ++j) {
        const Joint& J = m_model.joints[j];
        m_dofStart[j] = total;
        total += dofCount(J.type);
        m_scale = std::max({m_scale, J.frameA.p.norm(), J.frameB.p.norm()});
    }
    m_q.assign(size_t(total), 0.0);
    m_dofJoint.resize(size_t(total));
    for (size_t j = 0; j < nj; ++j)
        for (int k = 0; k < dofCount(m_model.joints[j].type); ++k) {
            m_q[size_t(m_dofStart[j] + k)] = m_model.joints[j].q[size_t(k)];
            m_dofJoint[size_t(m_dofStart[j] + k)] = int(j);
        }

    buildClusters();
    buildTree();
    buildLinks();
    clampAll();

    // First everything from the values as they are, then the loops closed. A loop that can't
    // close is reported on its closing joint, and left out so that the rest still works.
    m_dirtyEdge.assign(m_edges.size(), 1);
    m_dirtyCluster.assign(m_clusters.size(), 1);
    updateDirty();
    for (;;) {
        buildBlocks();
        int failed = -1;
        for (size_t b = 0; b < m_blocks.size() && failed < 0; ++b) {
            int iters = 0;
            const std::vector<double> saved = m_q;
            if (!solveLoops(m_blocks[b].closures, m_blocks[b].edges, {}, nullptr, 0, 200, iters, nullptr)) {
                failed = int(b);
                // Its values back as they were given: a loop that can't close mustn't move the joints it tried with
                // (a red joint had left the one beside it at half its value).
                restoreValues(saved);
            }
        }
        if (failed < 0)
            break;
        // The block's last closure: a joint added after the rest already held.
        const int c = m_blocks[size_t(failed)].closures.back();
        Closure& cl = m_closures[size_t(c)];
        JointState& st = m_jointStates[size_t(cl.joint)];
        const Xform want = closureX(cl), have = m_clusters[size_t(cl.cb)].pose * cl.frameB;
        Eigen::Vector3d gap = want.p - have.p;
        st.ok = false;
        st.gap = gap.norm();
        st.message = "over-constrained: the joints around it can't hold it";
        // How far its two places stay apart, and how far turned: a stack of offsets that doesn't add up, a place at a
        // round face's middle where an end was meant, a hole's axis the other way up (flip) show here.
        const double tilt = std::acos(std::clamp(want.r.col(2).dot(have.r.col(2)), -1.0, 1.0)) * 180.0 / 3.14159265358979323846;
        char buf[200];
        if (st.gap > 1e-6) {
            std::snprintf(buf, sizeof buf, " (its two places stay %.4g mm apart, by %.4g, %.4g, %.4g)", st.gap, gap.x(), gap.y(), gap.z());
            st.message += buf;
        }
        if (tilt > 0.01) {
            std::snprintf(buf, sizeof buf, " (its two axes stay %.4g deg apart%s)", tilt, tilt > 179 ? ": one is the other way up, flip=True turns it" : "");
            st.message += buf;
        }
        cl.block = -2;   // out
    }
    m_dirtyEdge.assign(m_edges.size(), 1);
    updateDirty();
    computeMobility();
    refreshStates();
    clearChanged();
}

void Solver::buildClusters()
{
    const int np = int(m_model.parts.size());
    m_partCluster.assign(size_t(np), -1);
    struct Tie {
        int to;
        Xform rel;    // the other part in this part's frame
        int source;   // joint to report on
    };
    std::vector<std::vector<Tie>> ties(static_cast<size_t>(np));
    auto addTie = [&](int a, int b, const Xform& rel, int source) {
        ties[size_t(a)].push_back({b, rel, source});
        ties[size_t(b)].push_back({a, rel.inverse(), source});
    };
    for (const RigidLink& l : m_model.rigid)
        addTie(l.a, l.b, l.relative, l.source);
    for (size_t j = 0; j < m_model.joints.size(); ++j) {
        const Joint& J = m_model.joints[j];
        if (J.type == JointType::Rigid)
            addTie(J.a, J.b, J.frameA * J.frameB.inverse(), int(j));
    }

    std::vector<Xform> offset(static_cast<size_t>(np));
    auto spread = [&](int c, std::deque<int>& queue) {
        while (!queue.empty()) {
            const int p = queue.front();
            queue.pop_front();
            for (const Tie& t : ties[size_t(p)]) {
                const Xform there = offset[size_t(p)] * t.rel;
                if (m_partCluster[size_t(t.to)] < 0) {
                    m_partCluster[size_t(t.to)] = c;
                    offset[size_t(t.to)] = there;
                    queue.push_back(t.to);
                } else if (!there.near(offset[size_t(t.to)], kGapError, 1e-5) && t.source >= 0) {
                    JointState& st = m_jointStates[size_t(t.source)];
                    st.ok = false;
                    st.gap = (there.p - offset[size_t(t.to)].p).norm();
                    st.message = "over-constrained: rigid to something that's already fixed elsewhere";
                }
            }
        }
    };

    // The ground: every grounded part where it stands, and what's rigid to them.
    m_clusters.clear();
    m_clusters.emplace_back();
    {
        std::deque<int> queue;
        for (int p = 0; p < np; ++p)
            if (m_model.parts[size_t(p)].grounded) {
                m_partCluster[size_t(p)] = 0;
                offset[size_t(p)] = m_poses[size_t(p)];
                queue.push_back(p);
            }
        spread(0, queue);
    }
    for (int p = 0; p < np; ++p) {
        if (m_partCluster[size_t(p)] >= 0)
            continue;
        const int c = int(m_clusters.size());
        m_clusters.emplace_back();
        m_clusters.back().pose = m_poses[size_t(p)];
        m_partCluster[size_t(p)] = c;
        offset[size_t(p)] = Xform();
        std::deque<int> queue{p};
        spread(c, queue);
    }
    for (int p = 0; p < np; ++p) {
        Cluster& c = m_clusters[size_t(m_partCluster[size_t(p)])];
        c.parts.push_back(p);
        c.offsets.push_back(offset[size_t(p)]);
    }
}

void Solver::buildTree()
{
    const int nc = int(m_clusters.size());
    std::vector<std::vector<int>> at(static_cast<size_t>(nc));   // joints at each cluster
    auto frameIn = [&](int part, const Xform& frame) -> Xform {
        const Cluster& c = m_clusters[size_t(m_partCluster[size_t(part)])];
        const auto it = std::find(c.parts.begin(), c.parts.end(), part);
        return c.offsets[size_t(it - c.parts.begin())] * frame;
    };
    std::vector<char> looping(m_model.joints.size(), 0);
    for (size_t j = 0; j < m_model.joints.size(); ++j) {
        const Joint& J = m_model.joints[j];
        if (J.type == JointType::Rigid)
            continue;
        const int ca = m_partCluster[size_t(J.a)], cb = m_partCluster[size_t(J.b)];
        if (ca == cb) {
            looping[j] = 1;
            continue;
        }
        at[size_t(ca)].push_back(int(j));
        at[size_t(cb)].push_back(int(j));
    }
    std::vector<char> seen(static_cast<size_t>(nc), 0), used(m_model.joints.size(), 0);
    m_order.clear();
    auto grow = [&](int start) {
        seen[size_t(start)] = 1;
        m_clusters[size_t(start)].root = start;
        m_order.push_back(start);
        std::deque<int> queue{start};
        while (!queue.empty()) {
            const int c = queue.front();
            queue.pop_front();
            for (int j : at[size_t(c)]) {
                if (used[size_t(j)])
                    continue;
                const Joint& J = m_model.joints[size_t(j)];
                const int ca = m_partCluster[size_t(J.a)], cb = m_partCluster[size_t(J.b)];
                const int other = ca == c ? cb : ca;
                if (seen[size_t(other)])
                    continue;   // a loop: closed later
                used[size_t(j)] = 1;
                seen[size_t(other)] = 1;
                Edge e;
                e.joint = j;
                e.parent = c;
                e.child = other;
                e.reversed = ca == other;
                if (!e.reversed) {
                    e.nearFrame = frameIn(J.a, J.frameA);
                    e.farFrameInv = frameIn(J.b, J.frameB).inverse();
                } else {
                    e.nearFrame = frameIn(J.b, J.frameB);
                    e.farFrameInv = frameIn(J.a, J.frameA).inverse();
                }
                Cluster& oc = m_clusters[size_t(other)];
                oc.parent = c;
                oc.edge = int(m_edges.size());
                oc.root = m_clusters[size_t(start)].root;
                m_jointEdge[size_t(j)] = oc.edge;
                m_edges.push_back(e);
                m_order.push_back(other);
                queue.push_back(other);
            }
        }
    };
    grow(0);
    for (int c = 1; c < nc; ++c)
        if (!seen[size_t(c)])
            grow(c);

    // Whatever isn't a tree edge closes a loop.
    for (size_t j = 0; j < m_model.joints.size(); ++j) {
        const Joint& J = m_model.joints[j];
        if (J.type == JointType::Rigid || used[j])
            continue;
        Closure cl;
        cl.joint = int(j);
        cl.ca = m_partCluster[size_t(J.a)];
        cl.cb = m_partCluster[size_t(J.b)];
        cl.frameA = frameIn(J.a, J.frameA);
        cl.frameB = frameIn(J.b, J.frameB);
        m_jointClosure[j] = int(m_closures.size());
        m_jointStates[j].inLoop = true;
        m_closures.push_back(std::move(cl));
    }

    // The tree edges on each closure's way round (up from each end to where they meet).
    std::vector<int> depth(static_cast<size_t>(nc), 0);
    for (int c : m_order)
        if (m_clusters[size_t(c)].parent >= 0)
            depth[size_t(c)] = depth[size_t(m_clusters[size_t(c)].parent)] + 1;
    for (Closure& cl : m_closures) {
        int a = cl.ca, b = cl.cb;
        while (a != b) {
            if (depth[size_t(a)] >= depth[size_t(b)]) {
                cl.path.emplace_back(m_clusters[size_t(a)].edge, +1);
                a = m_clusters[size_t(a)].parent;
            } else {
                cl.path.emplace_back(m_clusters[size_t(b)].edge, -1);
                b = m_clusters[size_t(b)].parent;
            }
        }
    }
}

void Solver::buildLinks()
{
    const size_t n = m_q.size();
    m_master.resize(n);
    std::iota(m_master.begin(), m_master.end(), 0);
    m_ratio.assign(n, 1.0);
    m_offset.assign(n, 0.0);
    m_linkErrors.assign(m_model.links.size(), "");
    for (size_t li = 0; li < m_model.links.size(); ++li) {
        const MotionLink& l = m_model.links[li];
        std::string& err = m_linkErrors[li];
        const auto valid = [&](int joint, int dof) {
            return joint >= 0 && joint < int(m_model.joints.size()) && dof >= 0 &&
                   dof < dofCount(m_model.joints[size_t(joint)].type);
        };
        if (!valid(l.jointA, l.dofA) || !valid(l.jointB, l.dofB)) {
            err = "that joint has no such value to link";
            continue;
        }
        if (std::abs(l.ratio) < 1e-12) {
            err = "'ratio' can't be zero";
            continue;
        }
        const int a = m_dofStart[size_t(l.jointA)] + l.dofA, b = m_dofStart[size_t(l.jointB)] + l.dofB;
        const int ma = m_master[size_t(a)], mb = m_master[size_t(b)];
        if (ma == mb) {
            err = "the two values already follow each other";
            continue;
        }
        if (mb != b) {
            err = "that joint already follows another";
            continue;
        }
        // b = r a + o, a = ra m + oa: b = (r ra) m + (r oa + o). What followed b comes along.
        const double r = l.ratio * m_ratio[size_t(a)], o = l.ratio * m_offset[size_t(a)] + l.offset;
        for (size_t d = 0; d < n; ++d)
            if (m_master[d] == b) {
                const double rd = m_ratio[d], od = m_offset[d];
                m_master[d] = ma;
                m_ratio[d] = rd * r;
                m_offset[d] = rd * o + od;
            }
    }
    m_slaves.assign(n, {});
    for (size_t d = 0; d < n; ++d)
        m_slaves[size_t(m_master[d])].push_back(int(d));

    // Locking a follower holds its master too. Keep the locked value itself, rather than clamping it to a changed limit.
    m_fixed.assign(n, 0);
    for (size_t d = 0; d < n; ++d)
        if (m_model.joints[size_t(m_dofJoint[d])].locked) {
            const int m = m_master[d];
            const double value = (m_q[d] - m_offset[d]) / m_ratio[d];
            for (int s : m_slaves[size_t(m)])
                m_q[size_t(s)] = m_ratio[size_t(s)] * value + m_offset[size_t(s)];
            m_fixed[size_t(m)] = 1;
        }

    // Limits, in each master's own terms.
    constexpr double inf = std::numeric_limits<double>::infinity();
    m_min.assign(n, -inf);
    m_max.assign(n, inf);
    for (size_t d = 0; d < n; ++d) {
        const int j = m_dofJoint[d], k = int(d) - m_dofStart[size_t(j)];
        const Limit& lim = m_model.joints[size_t(j)].limits[size_t(k)];
        double lo = lim.min ? (*lim.min - m_offset[d]) / m_ratio[d] : (m_ratio[d] > 0 ? -inf : inf);
        double hi = lim.max ? (*lim.max - m_offset[d]) / m_ratio[d] : (m_ratio[d] > 0 ? inf : -inf);
        if (m_ratio[d] < 0)
            std::swap(lo, hi);
        const int m = m_master[d];
        m_min[size_t(m)] = std::max(m_min[size_t(m)], lo);
        m_max[size_t(m)] = std::min(m_max[size_t(m)], hi);
    }
}

void Solver::clampAll()
{
    for (size_t m = 0; m < m_q.size(); ++m) {
        if (m_master[m] != int(m) || m_fixed[m])
            continue;
        const double v = std::clamp(m_q[m], std::min(m_min[m], m_max[m]), m_max[m]);
        for (int s : m_slaves[m])
            m_q[size_t(s)] = m_ratio[size_t(s)] * v + m_offset[size_t(s)];
    }
}

void Solver::buildBlocks()
{
    // Loops sharing a joint solve together.
    const int nc = int(m_closures.size());
    std::vector<int> group(static_cast<size_t>(nc));
    std::iota(group.begin(), group.end(), 0);
    std::function<int(int)> find = [&](int x) { return group[size_t(x)] == x ? x : group[size_t(x)] = find(group[size_t(x)]); };
    std::map<int, int> byEdge;
    for (int c = 0; c < nc; ++c) {
        if (m_closures[size_t(c)].block == -2)
            continue;
        for (const auto& [edge, side] : m_closures[size_t(c)].path) {
            (void)side;
            auto [it, fresh] = byEdge.emplace(edge, c);
            if (!fresh)
                group[size_t(find(c))] = find(it->second);
        }
    }
    std::vector<int> orderOf(m_clusters.size(), 0);
    for (size_t i = 0; i < m_order.size(); ++i)
        orderOf[size_t(m_order[i])] = int(i);

    m_blocks.clear();
    m_dofBlock.assign(m_q.size(), -1);
    std::map<int, int> blockOf;
    for (int c = 0; c < nc; ++c) {
        Closure& cl = m_closures[size_t(c)];
        if (cl.block == -2)
            continue;
        const int g = find(c);
        auto [it, fresh] = blockOf.emplace(g, int(m_blocks.size()));
        if (fresh)
            m_blocks.emplace_back();
        cl.block = it->second;
        Block& b = m_blocks[size_t(it->second)];
        b.closures.push_back(c);
        for (const auto& [edge, side] : cl.path) {
            (void)side;
            b.edges.push_back(edge);
        }
    }
    for (size_t bi = 0; bi < m_blocks.size(); ++bi) {
        Block& b = m_blocks[bi];
        std::sort(b.edges.begin(), b.edges.end(), [&](int x, int y) {
            return orderOf[size_t(m_edges[size_t(x)].child)] < orderOf[size_t(m_edges[size_t(y)].child)];
        });
        b.edges.erase(std::unique(b.edges.begin(), b.edges.end()), b.edges.end());
        auto addDofs = [&](int joint) {
            const int n = dofCount(m_model.joints[size_t(joint)].type);
            for (int k = 0; k < n; ++k) {
                const int d = m_dofStart[size_t(joint)] + k;
                b.dofs.push_back(d);
                m_dofBlock[size_t(d)] = int(bi);
            }
        };
        for (int e : b.edges)
            addDofs(m_edges[size_t(e)].joint);
        for (int c : b.closures)
            addDofs(m_closures[size_t(c)].joint);
    }
    // Blocks nearest the ground first: one further out rides on them.
    std::vector<int> sequence(m_blocks.size());
    std::iota(sequence.begin(), sequence.end(), 0);
    auto rootOrder = [&](const Block& b) {
        return b.edges.empty() ? 0 : orderOf[size_t(m_edges[size_t(b.edges.front())].child)];
    };
    std::sort(sequence.begin(), sequence.end(), [&](int x, int y) { return rootOrder(m_blocks[size_t(x)]) < rootOrder(m_blocks[size_t(y)]); });
    std::vector<Block> sorted;
    sorted.reserve(m_blocks.size());
    std::vector<int> newIndex(m_blocks.size());
    for (size_t i = 0; i < sequence.size(); ++i) {
        newIndex[size_t(sequence[i])] = int(i);
        sorted.push_back(std::move(m_blocks[size_t(sequence[i])]));
    }
    m_blocks = std::move(sorted);
    for (Closure& cl : m_closures)
        if (cl.block >= 0)
            cl.block = newIndex[size_t(cl.block)];
    for (int& b : m_dofBlock)
        if (b >= 0)
            b = newIndex[size_t(b)];
}

// ---- Poses -----------------------------------------------------------------------------

void Solver::updateCluster(int c)
{
    Cluster& cl = m_clusters[size_t(c)];
    const Edge& e = m_edges[size_t(cl.edge)];
    const Joint& J = m_model.joints[size_t(e.joint)];
    const double* q = m_q.data() + m_dofStart[size_t(e.joint)];
    const Xform motion = jointMotion(J.type, q, J.middle);
    cl.pose = m_clusters[size_t(e.parent)].pose * e.nearFrame * (e.reversed ? motion.inverse() : motion) * e.farFrameInv;
}

void Solver::updateDirty()
{
    for (int c : m_order) {
        Cluster& cl = m_clusters[size_t(c)];
        bool dirty = m_dirtyCluster[size_t(c)] != 0;
        if (cl.edge >= 0 && (m_dirtyEdge[size_t(cl.edge)] || m_dirtyCluster[size_t(cl.parent)])) {
            updateCluster(c);
            dirty = true;
        }
        if (!dirty)
            continue;
        m_dirtyCluster[size_t(c)] = 1;
        for (size_t i = 0; i < cl.parts.size(); ++i) {
            const int p = cl.parts[i];
            m_poses[size_t(p)] = cl.pose * cl.offsets[i];
            if (!m_changedFlag[size_t(p)]) {
                m_changedFlag[size_t(p)] = 1;
                m_changed.push_back(p);
            }
        }
    }
    std::fill(m_dirtyEdge.begin(), m_dirtyEdge.end(), 0);
    std::fill(m_dirtyCluster.begin(), m_dirtyCluster.end(), 0);
}

void Solver::markAllChanged()
{
    for (size_t p = 0; p < m_poses.size(); ++p)
        if (!m_changedFlag[p]) {
            m_changedFlag[p] = 1;
            m_changed.push_back(int(p));
        }
}

void Solver::clearChanged()
{
    for (int p : m_changed)
        m_changedFlag[size_t(p)] = 0;
    m_changed.clear();
}

void Solver::setMaster(int master, double value)
{
    if (m_fixed[size_t(master)])
        return;
    for (int s : m_slaves[size_t(master)]) {
        m_q[size_t(s)] = m_ratio[size_t(s)] * value + m_offset[size_t(s)];
        const int e = m_jointEdge[size_t(m_dofJoint[size_t(s)])];
        if (e >= 0)
            m_dirtyEdge[size_t(e)] = 1;
    }
}

// ---- Numerics --------------------------------------------------------------------------

void Solver::twistsOfEdge(const Edge& e, std::vector<Twist>& out) const
{
    const Joint& J = m_model.joints[size_t(e.joint)];
    const double* q = m_q.data() + m_dofStart[size_t(e.joint)];
    Elem el[kMaxElems];
    const int n = elements(J.type, el);
    Xform g = m_clusters[size_t(e.parent)].pose * e.nearFrame;
    if (!e.reversed) {
        for (int i = 0; i < n; ++i) {
            if (el[i].dof >= 0)
                out.push_back({m_dofStart[size_t(e.joint)] + el[i].dof, g.r.col(el[i].axis), g.p, el[i].rot, 1.0});
            g = g * stepOf(el[i], q, J.middle, false);
        }
    } else {
        for (int i = n - 1; i >= 0; --i) {
            if (el[i].dof >= 0)
                out.push_back({m_dofStart[size_t(e.joint)] + el[i].dof, g.r.col(el[i].axis), g.p, el[i].rot, -1.0});
            g = g * stepOf(el[i], q, J.middle, true);
        }
    }
}

void Solver::twistsOfClosure(const Closure& c, std::vector<Twist>& out) const
{
    const Joint& J = m_model.joints[size_t(c.joint)];
    const double* q = m_q.data() + m_dofStart[size_t(c.joint)];
    Elem el[kMaxElems];
    const int n = elements(J.type, el);
    Xform g = m_clusters[size_t(c.ca)].pose * c.frameA;
    for (int i = 0; i < n; ++i) {
        if (el[i].dof >= 0)
            out.push_back({m_dofStart[size_t(c.joint)] + el[i].dof, g.r.col(el[i].axis), g.p, el[i].rot, 1.0});
        g = g * stepOf(el[i], q, J.middle, false);
    }
}

Xform Solver::closureX(const Closure& c) const
{
    const Joint& J = m_model.joints[size_t(c.joint)];
    return m_clusters[size_t(c.ca)].pose * c.frameA * jointMotion(J.type, m_q.data() + m_dofStart[size_t(c.joint)], J.middle);
}

double Solver::residualNorm(const std::vector<int>& closures) const
{
    double worst = 0;
    for (int ci : closures) {
        const Closure& c = m_closures[size_t(ci)];
        const Xform x = closureX(c), y = m_clusters[size_t(c.cb)].pose * c.frameB;
        worst = std::max(worst, (x.p - y.p).norm() / kPosTol);
        worst = std::max(worst, rotationVector(x.r * y.r.transpose()).norm() / kRotTol);
    }
    return worst;   // <= 1: closed
}

bool Solver::solveLoops(const std::vector<int>& closures, const std::vector<int>& edges,
                        const std::vector<int>& locked, const Target* target, double targetWeight,
                        int maxIterations, int& iterations, bool* limited)
{
    // The values to solve for: the masters of everything on the way round, except what's locked.
    std::vector<int> vars;
    std::map<int, int> varOf;
    auto addDof = [&](int d) {
        const int m = m_master[size_t(d)];
        if (m_fixed[size_t(m)] || std::find(locked.begin(), locked.end(), m) != locked.end() || varOf.count(m))
            return;
        varOf[m] = int(vars.size());
        vars.push_back(m);
    };
    auto addJoint = [&](int j) {
        for (int k = 0; k < dofCount(m_model.joints[size_t(j)].type); ++k)
            addDof(m_dofStart[size_t(j)] + k);
    };
    for (int e : edges)
        addJoint(m_edges[size_t(e)].joint);
    for (int c : closures)
        addJoint(m_closures[size_t(c)].joint);
    // The locked masters on the way round too (a driven crank, a value an earlier block settled): not solved for, but what
    // they could reach is no redundancy (see closedEnough), so the Jacobian has their columns after the others'.
    std::vector<int> held;
    std::map<int, int> heldOf;
    auto addHeld = [&](int j) {
        for (int k = 0; k < dofCount(m_model.joints[size_t(j)].type); ++k) {
            const int m = m_master[size_t(m_dofStart[size_t(j)] + k)];
            if (varOf.count(m) || heldOf.count(m))
                continue;
            heldOf[m] = int(held.size());
            held.push_back(m);
        }
    };
    for (int e : edges)
        addHeld(m_edges[size_t(e)].joint);
    for (int c : closures)
        addHeld(m_closures[size_t(c)].joint);

    const int n = int(vars.size());
    const int nh = int(held.size());
    const int rows = int(closures.size()) * 6 + (target ? 3 : 0);
    auto fk = [&] {
        for (int e : edges)
            updateCluster(m_edges[size_t(e)].child);
    };
    fk();
    if (!target && residualNorm(closures) <= 1.0)
        return true;
    if (n == 0)
        return !target ? residualNorm(closures) <= 1.0 : true;

    Eigen::VectorXd r(rows), rNew(rows), x(n), step(n);
    Eigen::MatrixXd J(rows, n), Jheld(rows, nh);
    std::vector<double> scale(static_cast<size_t>(n + nh));
    for (int i = 0; i < n + nh; ++i) {
        const int m = i < n ? vars[size_t(i)] : held[size_t(i - n)];
        const int j = m_dofJoint[size_t(m)];
        scale[size_t(i)] = dofIsAngle(m_model.joints[size_t(j)].type, m - m_dofStart[size_t(j)]) ? 1.0 : m_scale;
    }
    const double L = m_scale;
    auto residual = [&](Eigen::VectorXd& out) {
        int row = 0;
        for (int ci : closures) {
            const Closure& c = m_closures[size_t(ci)];
            const Xform xf = closureX(c), y = m_clusters[size_t(c.cb)].pose * c.frameB;
            out.segment<3>(row) = (xf.p - y.p) / L;
            out.segment<3>(row + 3) = rotationVector(xf.r * y.r.transpose());
            row += 6;
        }
        if (target) {
            const Vec3 p = m_clusters[size_t(target->cluster)].pose.apply(target->local);
            out.segment<3>(row) = (p - target->world) / L * targetWeight;
        }
        return out.squaredNorm();
    };
    auto current = [&](int i) {
        const int m = vars[size_t(i)];
        return (m_q[size_t(m)] - m_offset[size_t(m)]) / m_ratio[size_t(m)];
    };
    std::vector<Twist> twists;
    std::map<int, std::vector<Twist>> edgeTwists;
    auto jacobian = [&] {
        J.setZero();
        Jheld.setZero();
        edgeTwists.clear();
        auto addTwist = [&](const Twist& t, int row, const Vec3& point, double side, double weight, bool withRotation) {
            const int m = m_master[size_t(t.dof)];
            Eigen::MatrixXd* into = &J;
            int col = -1, sc = -1;
            if (auto it = varOf.find(m); it != varOf.end()) {
                col = sc = it->second;
            } else if (auto h = heldOf.find(m); h != heldOf.end()) {
                into = &Jheld;
                col = h->second;
                sc = n + col;
            } else {
                return;
            }
            const double k = side * t.sign * m_ratio[size_t(t.dof)] * scale[size_t(sc)];
            if (t.rotation) {
                into->block<3, 1>(row, col) += k * t.axis.cross(point - t.origin) / L * weight;
                if (withRotation)
                    into->block<3, 1>(row + 3, col) += k * t.axis;
            } else {
                into->block<3, 1>(row, col) += k * t.axis / L * weight;
            }
        };
        auto twistsFor = [&](int e) -> const std::vector<Twist>& {
            auto it = edgeTwists.find(e);
            if (it != edgeTwists.end())
                return it->second;
            std::vector<Twist> v;
            twistsOfEdge(m_edges[size_t(e)], v);
            return edgeTwists.emplace(e, std::move(v)).first->second;
        };
        int row = 0;
        for (int ci : closures) {
            const Closure& c = m_closures[size_t(ci)];
            const Vec3 px = closureX(c).p, py = (m_clusters[size_t(c.cb)].pose * c.frameB).p;
            for (const auto& [e, side] : c.path)
                for (const Twist& t : twistsFor(e))
                    addTwist(t, row, side > 0 ? px : py, double(side), 1.0, true);
            twists.clear();
            twistsOfClosure(c, twists);
            for (const Twist& t : twists)
                addTwist(t, row, px, 1.0, 1.0, true);
            row += 6;
        }
        if (target) {
            const Vec3 p = m_clusters[size_t(target->cluster)].pose.apply(target->local);
            for (int e : target->path)
                for (const Twist& t : twistsFor(e))
                    addTwist(t, row, p, 1.0, targetWeight, false);
        }
    };

    std::vector<char> frozen(static_cast<size_t>(n));
    constexpr double inf = std::numeric_limits<double>::infinity();
    const auto lowOf = [&](int m) { return m_ignoreLimits ? -inf : std::min(m_min[size_t(m)], m_max[size_t(m)]); };
    const auto highOf = [&](int m) { return m_ignoreLimits ? inf : m_max[size_t(m)]; };
    double f = residual(r);
    double lambda = target ? 1e-3 : 1e-6;
    bool hitLimit = false;
    const double reachTol = 1e-5 / L * targetWeight;
    // Loops whose constraints are redundant (a planar linkage: every revolute's axis parallel, so a loop's rotations out of
    // the plane and its slides along the axes are held three times over) are rank deficient. Exactly parallel, what's left
    // of the residual is in what the values can reach and closes to kPosTol / kRotTol. A hair off parallel (a STEP's
    // rounding, a pin's axis picked off a face 1e-7 rad out) the loop is strictly a spatial one that can't move at all: a
    // drive of 5 deg came back "can't close" with the closing joint 1e-7 mm out, and mobility 0. So the residual is split,
    // by the Jacobian's singular vectors (singular values under kRank of the largest count as none: no value reaches that
    // way but by moving far): the part the values reach is closed as before; the part none reaches needn't vanish, only be
    // within what a rigid tie is held to (kRedundantPos, kRedundantRot). And the steps leave those directions alone, as a
    // pseudo-inverse truncated there, so a mechanism held only by them isn't dragged along its motion to make them up.
    const int loopRows = int(closures.size()) * 6;
    auto closedEnough = [&]() -> bool {
        if (residualNorm(closures) <= 1.0)
            return true;
        if (loopRows == 0)
            return true;
        const Eigen::VectorXd rl = r.head(loopRows);
        Eigen::VectorXd reach = Eigen::VectorXd::Zero(loopRows);
        if (n + nh > 0) {
            // With the held values' columns: a residual only they (or the values together with them) could take up is the
            // mechanism at the end of its travel, not a redundant constraint (a double rocker driven to its dead point: the
            // coupler and rocker in line, the pin's in-plane gap out of reach of the free values but not of the crank), and
            // has to close as any. Only what none of the loop's values reaches is redundancy.
            Eigen::MatrixXd Jl(loopRows, n + nh);
            Jl.leftCols(n) = J.topRows(loopRows);
            Jl.rightCols(nh) = Jheld.topRows(loopRows);
            Eigen::BDCSVD<Eigen::MatrixXd, Eigen::ComputeThinU> svd(Jl);
            const Eigen::VectorXd& s = svd.singularValues();
            int k = 0;
            while (k < s.size() && s[k] > kRank * s[0])
                ++k;
            const Eigen::MatrixXd Uk = svd.matrixU().leftCols(k);
            reach = Uk * (Uk.transpose() * rl);
        }
        const Eigen::VectorXd rest = rl - reach;
        for (int row = 0; row < loopRows; row += 6) {
            if (reach.segment<3>(row).norm() * L > kPosTol || reach.segment<3>(row + 3).norm() > kRotTol)
                return false;
            if (rest.segment<3>(row).norm() * L > kRedundantPos || rest.segment<3>(row + 3).norm() > kRedundantRot)
                return false;
        }
        return true;
    };
    int it = 0;
    for (; it < maxIterations; ++it) {
        if (!target ? residualNorm(closures) <= 1.0 : (r.norm() < reachTol))
            break;
        jacobian();
        if (!target && closedEnough())
            break;
        for (int i = 0; i < n; ++i)
            x[i] = current(i);
        std::fill(frozen.begin(), frozen.end(), 0);
        bool improved = false;
        // The Jacobian's SVD, again only when what's frozen changes (not for each damping tried).
        Eigen::BDCSVD<Eigen::MatrixXd, Eigen::ComputeThinU | Eigen::ComputeThinV> svd;
        std::vector<char> svdFrozen;
        for (int tries = 0; tries < 12 && !improved; ++tries) {
            // Damped Gauss-Newton (V diag(s / (s^2 + lambda)) U^T: the same step as the damped normal equations): the step
            // is (nearly) the smallest change of the values that does it, so what's free to stay put does. Directions with
            // a singular value under kRank of the largest are left out (see above).
            for (int round = 0; round < 3; ++round) {
                if (svdFrozen != frozen) {
                    Eigen::MatrixXd Ja = J;
                    for (int i = 0; i < n; ++i)
                        if (frozen[size_t(i)])
                            Ja.col(i).setZero();
                    svd.compute(Ja);
                    svdFrozen = frozen;
                }
                {
                    const Eigen::VectorXd& s = svd.singularValues();
                    const double cut = s.size() > 0 ? kRank * s[0] : 0.0;
                    Eigen::VectorXd ur = svd.matrixU().transpose() * r;
                    for (Eigen::Index i = 0; i < s.size(); ++i)
                        ur[i] = s[i] > cut ? ur[i] * s[i] / (s[i] * s[i] + lambda) : 0.0;
                    step = -(svd.matrixV() * ur);
                }
                bool newlyFrozen = false;
                for (int i = 0; i < n; ++i) {
                    if (frozen[size_t(i)])
                        continue;
                    const int m = vars[size_t(i)];
                    const double v = x[i] + step[i] * scale[size_t(i)];
                    if ((v < lowOf(m) - 1e-12 && x[i] <= lowOf(m) + 1e-12) || (v > highOf(m) + 1e-12 && x[i] >= highOf(m) - 1e-12)) {
                        frozen[size_t(i)] = 1;
                        newlyFrozen = true;
                        hitLimit = true;
                    }
                }
                if (!newlyFrozen)
                    break;
            }
            // Not more than a fraction of a turn (or of the model's size) at a go: the problem
            // is only locally what its Jacobian says.
            const double biggest = step.lpNorm<Eigen::Infinity>();
            if (biggest > 0.5)
                step *= 0.5 / biggest;
            for (int i = 0; i < n; ++i) {
                const int m = vars[size_t(i)];
                const double v = x[i] + step[i] * scale[size_t(i)];
                const double c = std::clamp(v, lowOf(m), highOf(m));
                if (c != v)
                    hitLimit = true;
                setMaster(m, c);
            }
            fk();
            const double fNew = residual(rNew);
            if (fNew < f) {
                f = fNew;
                r = rNew;
                lambda = std::max(lambda * 0.3, 1e-12);
                improved = true;
            } else {
                for (int i = 0; i < n; ++i)
                    setMaster(vars[size_t(i)], x[i]);
                fk();
                lambda *= 8;
            }
        }
        if (!improved)
            break;
    }
    iterations += it;
    if (limited && hitLimit)
        *limited = true;
    if (closures.empty() || residualNorm(closures) <= 1.0)
        return true;
    jacobian();   // (where it ended)
    return closedEnough();
}

bool Solver::settle(std::vector<int> changedMasters, std::vector<int> locked, int& iterations)
{
    std::set<int> queue;
    for (int m : changedMasters)
        for (int s : m_slaves[size_t(m)])
            if (m_dofBlock[size_t(s)] >= 0)
                queue.insert(m_dofBlock[size_t(s)]);
    for (int round = 0; !queue.empty() && round < 8; ++round) {
        std::set<int> next;
        for (int bi : queue) {
            const Block& b = m_blocks[size_t(bi)];
            std::vector<double> before(b.dofs.size());
            for (size_t i = 0; i < b.dofs.size(); ++i)
                before[i] = m_q[size_t(b.dofs[i])];
            if (!solveLoops(b.closures, b.edges, locked, nullptr, 0, 40, iterations, nullptr))
                return false;
            for (int e : b.edges)
                m_dirtyEdge[size_t(e)] = 1;
            // What it moved may follow into other blocks through motion links.
            for (size_t i = 0; i < b.dofs.size(); ++i) {
                const int d = b.dofs[i];
                if (std::abs(m_q[size_t(d)] - before[i]) < 1e-12)
                    continue;
                const int m = m_master[size_t(d)];
                if (m_slaves[size_t(m)].size() < 2 || std::find(locked.begin(), locked.end(), m) != locked.end())
                    continue;
                locked.push_back(m);
                for (int s : m_slaves[size_t(m)])
                    if (m_dofBlock[size_t(s)] >= 0 && m_dofBlock[size_t(s)] != bi)
                        next.insert(m_dofBlock[size_t(s)]);
            }
        }
        queue = std::move(next);
    }
    return true;
}

// ---- Steps -----------------------------------------------------------------------------

StepResult Solver::drive(int joint, int dof, double value)
{
    StepResult res;
    if (joint < 0 || joint >= int(m_model.joints.size()) || dof < 0 ||
        dof >= dofCount(m_model.joints[size_t(joint)].type)) {
        res.ok = false;
        res.message = "that joint has no such value";
        return res;
    }
    const int d = m_dofStart[size_t(joint)] + dof;
    const int m = m_master[size_t(d)];
    if (m_fixed[size_t(m)]) {
        res.ok = false;
        res.value = m_q[size_t(d)];
        res.message = "joint is locked: unlock it to move it";
        for (int s : m_slaves[size_t(m)])
            if (m_model.joints[size_t(m_dofJoint[size_t(s)])].locked) {
                res.stopJoint = m_dofJoint[size_t(s)];
                break;
            }
        return res;
    }
    const double r = m_ratio[size_t(d)], o = m_offset[size_t(d)];
    double goal = (value - o) / r;
    const double lo = std::min(m_min[size_t(m)], m_max[size_t(m)]), hi = m_max[size_t(m)];
    if (goal < lo || goal > hi) {
        res.limited = true;
        res.message = "stopped at its limit";
        goal = std::clamp(goal, lo, hi);
    }
    if (res.limited) {
        int k = -1;
        res.stopJoint = limitingJoint(m, goal >= hi, &k);
        res.stopDof = k;
    }
    const double start = (m_q[size_t(m)] - m_offset[size_t(m)]) / m_ratio[size_t(m)];

    bool loops = false;
    for (int s : m_slaves[size_t(m)])
        loops = loops || m_dofBlock[size_t(s)] >= 0;
    if (!loops) {
        setMaster(m, goal);
    } else {
        // In small steps: the loops follow the same branch all the way, as a real mechanism does.
        const int mj = m_dofJoint[size_t(m)];
        const bool angle = dofIsAngle(m_model.joints[size_t(mj)].type, m - m_dofStart[size_t(mj)]);
        const double unit = angle ? 0.15 : m_scale * 0.05;
        const int steps = std::clamp(int(std::ceil(std::abs(goal - start) / unit)), 1, 200);
        double reached = start;
        // The loops a value of this drive is in (to say which one couldn't follow).
        std::vector<int> closures;
        for (int s : m_slaves[size_t(m)])
            if (const int b = m_dofBlock[size_t(s)]; b >= 0)
                for (int c : m_blocks[size_t(b)].closures)
                    if (std::find(closures.begin(), closures.end(), c) == closures.end())
                        closures.push_back(c);
        // A step: there from the last good pose, every loop closed (settle), or everything back as it was.
        auto stepTo = [&](double v) {
            const std::vector<double> saved = m_q;
            setMaster(m, v);
            if (settle({m}, {m}, res.iterations))
                return true;
            restoreValues(saved);
            return false;
        };
        for (int i = 1; i <= steps; ++i) {
            const double v = start + (goal - start) * double(i) / steps;
            if (stepTo(v)) {
                reached = v;
                continue;
            }
            // It can't go there. A limit in the way, or the loop out of reach? The same step without limits says which:
            // what then goes past a limit is what stopped it; if even that can't close, the loop can't get there at all.
            {
                const std::vector<double> saved = m_q;
                m_ignoreLimits = true;
                setMaster(m, v);
                const bool unlimited = settle({m}, {m}, res.iterations);
                m_ignoreLimits = false;
                double worst = 0;
                if (unlimited) {
                    for (size_t x = 0; x < m_q.size(); ++x) {
                        const int dm = m_master[x];
                        if (dm != int(x) || dm == m)
                            continue;
                        const double val = (m_q[x] - m_offset[x]) / m_ratio[x];
                        const double over = std::max(std::min(m_min[x], m_max[x]) - val, val - m_max[x]);
                        if (over > 1e-12 && over > worst) {
                            worst = over;
                            int k = -1;
                            res.stopJoint = limitingJoint(dm, val > m_max[x], &k);
                            res.stopDof = k;
                        }
                    }
                }
                if (worst > 0) {
                    res.limited = true;
                } else {
                    // The nearest it came, for the message.
                    res.loopJoint = m_closures[size_t(worstClosure(closures, res.gap, res.angleGap))].joint;
                    res.ok = false;
                }
                restoreValues(saved);
            }
            // As far as it goes, by halves between the last good pose and the step that failed.
            double low = reached, high = v;
            for (int k = 0; k < 48 && std::abs(high - low) > 1e-12 * std::max(1.0, unit); ++k) {
                const double mid = 0.5 * (low + high);
                (stepTo(mid) ? low : high) = mid;
            }
            reached = low;
            break;
        }
        goal = reached;
        if (!res.ok) {
            char buf[160];
            std::snprintf(buf, sizeof buf, "the loop it's in can't close past here (%.4g mm apart at the value asked for)", res.gap);
            res.message = buf;
        } else if (res.limited) {
            res.message = "stopped where a joint in its loop reaches its limit";
        }
    }
    updateDirty();
    refreshStates();
    // A loop through it that was left out (over-constrained from the start) isn't held at all: not ok.
    if (res.ok)
        for (const Closure& c : m_closures) {
            if (c.block != -2)
                continue;
            bool through = false;
            for (int s : m_slaves[size_t(m)]) {
                const int sj = m_dofJoint[size_t(s)];
                through = through || sj == c.joint;
                for (const auto& [e, side] : c.path) {
                    (void)side;
                    through = through || m_edges[size_t(e)].joint == sj;
                }
            }
            if (!through)
                continue;
            res.ok = false;
            res.loopJoint = c.joint;
            res.gap = m_jointStates[size_t(c.joint)].gap;
            res.angleGap = m_jointStates[size_t(c.joint)].angleGap;
            res.message = "the loop it's in is left out (over-constrained), so it isn't held";
            break;
        }
    res.value = r * goal + o;
    return res;
}

void Solver::restoreValues(const std::vector<double>& q)
{
    std::vector<char> touched(m_blocks.size(), 0);
    for (size_t d = 0; d < q.size(); ++d)
        if (m_q[d] != q[d]) {
            if (m_dofBlock[d] >= 0)
                touched[size_t(m_dofBlock[d])] = 1;
            const int e = m_jointEdge[size_t(m_dofJoint[d])];
            if (e >= 0)
                m_dirtyEdge[size_t(e)] = 1;
        }
    m_q = q;
    for (size_t b = 0; b < m_blocks.size(); ++b)
        if (touched[b])
            for (int e : m_blocks[b].edges) {
                updateCluster(m_edges[size_t(e)].child);
                m_dirtyEdge[size_t(e)] = 1;
            }
}

int Solver::worstClosure(const std::vector<int>& closures, double& gap, double& angleGap) const
{
    int worst = closures.empty() ? -1 : closures.front();
    double score = -1;
    gap = angleGap = 0;
    for (int ci : closures) {
        const Closure& c = m_closures[size_t(ci)];
        const Xform x = closureX(c), y = m_clusters[size_t(c.cb)].pose * c.frameB;
        const double p = (x.p - y.p).norm(), a = rotationVector(x.r * y.r.transpose()).norm();
        const double s = p / kPosTol + a / kRotTol;
        if (s > score) {
            score = s;
            worst = ci;
            gap = p;
            angleGap = a;
        }
    }
    return worst;
}

int Solver::limitingJoint(int master, bool atMax, int* dof) const
{
    // The follower whose own limit, in the master's terms, is the bound on that side.
    const double bound = atMax ? m_max[size_t(master)] : std::min(m_min[size_t(master)], m_max[size_t(master)]);
    int best = m_dofJoint[size_t(master)];
    int bestDof = master - m_dofStart[size_t(best)];
    double nearest = std::numeric_limits<double>::infinity();
    for (int s : m_slaves[size_t(master)]) {
        const int j = m_dofJoint[size_t(s)], k = s - m_dofStart[size_t(j)];
        const Limit& lim = m_model.joints[size_t(j)].limits[size_t(k)];
        for (const auto& v : {lim.min, lim.max}) {
            if (!v)
                continue;
            const double inMaster = (*v - m_offset[size_t(s)]) / m_ratio[size_t(s)];
            if (std::abs(inMaster - bound) < nearest) {
                nearest = std::abs(inMaster - bound);
                best = j;
                bestDof = k;
            }
        }
    }
    if (dof)
        *dof = bestDof;
    return best;
}

std::vector<int> Solver::loopJoints(int closingJoint) const
{
    std::vector<int> out;
    if (closingJoint < 0 || closingJoint >= int(m_jointClosure.size()) || m_jointClosure[size_t(closingJoint)] < 0)
        return out;
    const Closure& c = m_closures[size_t(m_jointClosure[size_t(closingJoint)])];
    out.push_back(c.joint);
    // Up from a's side, then down to b's: the way round in order.
    std::vector<int> down;
    for (const auto& [e, side] : c.path)
        (side > 0 ? out : down).push_back(m_edges[size_t(e)].joint);
    out.insert(out.end(), down.rbegin(), down.rend());
    return out;
}

// ---- Several values at once (a named pose) ----------------------------------------------

StepResult Solver::setValues(const std::vector<ValueGoal>& goals)
{
    StepResult res;
    const std::vector<double> saved = m_q;
    std::vector<char> given(m_q.size(), 0);
    std::vector<int> masters;
    std::vector<double> goalOf(m_q.size(), 0.0), wasAt(m_q.size(), 0.0), leadOf(m_q.size(), 0.0);
    for (const ValueGoal& g : goals) {
        if (g.joint < 0 || g.joint >= int(m_model.joints.size()) || g.dof < 0 || g.dof >= dofCount(m_model.joints[size_t(g.joint)].type))
            continue;
        const int d = m_dofStart[size_t(g.joint)] + g.dof;
        const int m = m_master[size_t(d)];
        if (m_fixed[size_t(m)] || given[size_t(m)])
            continue;   // (a master's first word: its own value, or the first follower's given)
        given[size_t(m)] = 1;
        double v = (g.value - m_offset[size_t(d)]) / m_ratio[size_t(d)];
        const double lo = std::min(m_min[size_t(m)], m_max[size_t(m)]), hi = m_max[size_t(m)];
        if (v < lo - 1e-12 || v > hi + 1e-12) {
            res.limited = true;
            if (res.stopJoint < 0) {
                int k = -1;
                res.stopJoint = limitingJoint(m, v > hi, &k);
                res.stopDof = k;
            }
            v = std::clamp(v, lo, hi);
        }
        wasAt[size_t(m)] = (m_q[size_t(m)] - m_offset[size_t(m)]) / m_ratio[size_t(m)];
        goalOf[size_t(m)] = v;
        leadOf[size_t(m)] = g.lead;
        setMaster(m, v);
        masters.push_back(m);
    }
    // The blocks any of them is in, nearest the ground first (m_blocks is in that order): each closed from there, the
    // smallest change of its values that does it; a value an earlier block settled stays as it left it.
    std::vector<char> touched(m_blocks.size(), 0);
    for (int m : masters)
        for (int s : m_slaves[size_t(m)])
            if (m_dofBlock[size_t(s)] >= 0)
                touched[size_t(m_dofBlock[size_t(s)])] = 1;
    std::vector<int> locked;
    for (size_t b = 0; b < m_blocks.size(); ++b) {
        if (!touched[b])
            continue;
        const Block& bl = m_blocks[b];
        bool limited = false;
        // The block's mobility's worth of its values held where they're asked for, the rest closing the loops after them, as
        // when those are driven: a four-bar going to a pose turns its crank straight there, the rocker following (all of them
        // corrected the least instead, the crank wandered off its way 0.4 deg). Which: the inputs first, a joint on the ground
        // (a crank, a servo on what's latched to the ground; a coupler's joint can turn further than the crank, 207 deg to its
        // 170, and held it threw the crank onto the other branch), then by how far each goes on the whole way (`lead`: a
        // rocker going back and forth is a long way from its goal now and then, and held it pulled the crank back), else by
        // how far each goes now (drive's steps). Taken only if
        // none of the others moves more than three of the held ones' steps from where it was (on its branch they follow
        // along; a jump to the other branch moves them far at once: not their goals, which on the way needn't be where the
        // linkage takes them, a coupler's goal going the shorter way round while the linkage turns it the longer); else, or
        // if it can't close, none is held.
        auto unitOf = [&](int m) {
            const int mj = m_dofJoint[size_t(m)];
            return dofIsAngle(m_model.joints[size_t(mj)].type, m - m_dofStart[size_t(mj)]) ? 0.15 : m_scale * 0.05;
        };
        auto onGround = [&](int m) {
            const Joint& J = m_model.joints[size_t(m_dofJoint[size_t(m)])];
            return (J.a >= 0 && m_partCluster[size_t(J.a)] == 0) || (J.b >= 0 && m_partCluster[size_t(J.b)] == 0);
        };
        struct Candidate {
            bool ground;
            double lead, steps;
            int master;
        };
        std::vector<Candidate> furthest;
        std::vector<int> mine;
        for (int dof : bl.dofs) {
            const int m = m_master[size_t(dof)];
            if (!given[size_t(m)] || std::find(locked.begin(), locked.end(), m) != locked.end() ||
                std::find(mine.begin(), mine.end(), m) != mine.end())
                continue;
            mine.push_back(m);
            const double steps = std::abs(goalOf[size_t(m)] - wasAt[size_t(m)]) / unitOf(m);
            if (steps > 1e-12)
                furthest.push_back({onGround(m), leadOf[size_t(m)], steps, m});
        }
        std::stable_sort(furthest.begin(), furthest.end(), [](const Candidate& x, const Candidate& y) {
            return x.ground != y.ground ? x.ground : x.lead != y.lead ? x.lead > y.lead : x.steps > y.steps;
        });
        std::vector<int> holding = locked;
        double heldSteps = 0;
        for (size_t k = 0; k < furthest.size() && int(k) < bl.mobility; ++k) {
            holding.push_back(furthest[k].master);
            heldSteps = std::max(heldSteps, furthest[k].steps);
        }
        const std::vector<double> before = m_q;
        // At a saved destination all given values may close together, including
        // a value that did not move. Keep them all then. Interpolated values on
        // the way need not close, so only then fall back to independent drivers.
        std::vector<int> exact = locked;
        exact.insert(exact.end(), mine.begin(), mine.end());
        bool closed = solveLoops(bl.closures, bl.edges, exact, nullptr, 0, 80, res.iterations, &limited);
        if (!closed) {
            restoreValues(before);
            limited = false;
        }
        // As a drive: the held ones at their goals, the others closing the loops from where they were (started at their
        // goals they're as likely to close it on the other branch: a coupler's goal can be 20 deg off its way).
        if (!closed && holding.size() > locked.size())
            for (int dof : bl.dofs) {
                const int m = m_master[size_t(dof)];
                if (std::find(holding.begin(), holding.end(), m) == holding.end())
                    setMaster(m, (saved[size_t(m)] - m_offset[size_t(m)]) / m_ratio[size_t(m)]);
            }
        const bool exactClosed = closed;
        if (!closed)
            closed = holding.size() > locked.size() && solveLoops(bl.closures, bl.edges, holding, nullptr, 0, 80, res.iterations, &limited);
        if (closed && !exactClosed)
            for (int dof : bl.dofs) {
                const int m = m_master[size_t(dof)];
                if (std::find(holding.begin(), holding.end(), m) == holding.end() &&
                    std::abs((m_q[size_t(m)] - saved[size_t(m)]) / m_ratio[size_t(m)]) / unitOf(m) > 3 * std::max(1.0, heldSteps))
                    closed = false;
            }
        if (!closed && holding.size() > locked.size()) {
            restoreValues(before);
            limited = false;
        }
        if (!closed && !solveLoops(bl.closures, bl.edges, locked, nullptr, 0, 80, res.iterations, &limited)) {
            res.ok = false;
            res.loopJoint = m_closures[size_t(worstClosure(bl.closures, res.gap, res.angleGap))].joint;
            restoreValues(saved);
            break;
        }
        res.limited = res.limited || limited;
        for (int e : bl.edges)
            m_dirtyEdge[size_t(e)] = 1;
        for (int d : bl.dofs)
            if (std::find(locked.begin(), locked.end(), m_master[size_t(d)]) == locked.end())
                locked.push_back(m_master[size_t(d)]);
    }
    updateDirty();
    refreshStates();
    if (!res.ok) {
        char buf[160];
        std::snprintf(buf, sizeof buf, "the loop it's in can't close there (%.4g mm apart)", res.gap);
        res.message = buf;
    } else if (res.limited) {
        res.message = "a limit stopped it";
    }
    return res;
}

StepResult Solver::travel(const std::vector<ValueGoal>& goals)
{
    // From where each value is to its goal, all together, in steps no longer than drive's (0.15 rad, 5 % of the model): each
    // step solved from the last, so a loop stays on its branch all the way, as the mechanism would move.
    std::vector<ValueGoal> from;
    double longest = 0;
    for (const ValueGoal& g : goals) {
        if (g.joint < 0 || g.joint >= int(m_model.joints.size()) || g.dof < 0 || g.dof >= dofCount(m_model.joints[size_t(g.joint)].type))
            continue;
        ValueGoal f = g;
        f.value = value(g.joint, g.dof);
        from.push_back(f);
        const double unit = dofIsAngle(m_model.joints[size_t(g.joint)].type, g.dof) ? 0.15 : m_scale * 0.05;
        longest = std::max(longest, std::abs(g.value - f.value) / unit);
    }
    std::vector<ValueGoal> to;
    for (const ValueGoal& g : goals)
        if (g.joint >= 0 && g.joint < int(m_model.joints.size()) && g.dof >= 0 && g.dof < dofCount(m_model.joints[size_t(g.joint)].type))
            to.push_back(g);
    // Which lead: what the caller says (a pose's whole way), else how far each goes from here.
    const bool given = std::any_of(to.begin(), to.end(), [](const ValueGoal& g) { return g.lead > 0; });
    for (size_t i = 0; i < to.size() && !given; ++i) {
        const double unit = dofIsAngle(m_model.joints[size_t(to[i].joint)].type, to[i].dof) ? 0.15 : m_scale * 0.05;
        to[i].lead = std::abs(to[i].value - from[i].value) / unit;
    }
    auto at = [&](double t) {
        std::vector<ValueGoal> v = to;
        for (size_t i = 0; i < v.size(); ++i)
            v[i].value = from[i].value + (to[i].value - from[i].value) * t;
        return v;
    };
    const int steps = std::clamp(int(std::ceil(longest)), 1, 400);
    StepResult res;
    double reached = 0;
    for (int i = 1; i <= steps; ++i) {
        const double t = double(i) / steps;
        StepResult r = setValues(at(t));
        res.iterations += r.iterations;
        if (r.ok) {
            reached = t;
            if (r.limited && !res.limited) {
                res.limited = true;
                res.stopJoint = r.stopJoint;
                res.stopDof = r.stopDof;
                res.message = r.message;
            }
            continue;
        }
        res.ok = false;
        res.loopJoint = r.loopJoint;
        res.gap = r.gap;
        res.angleGap = r.angleGap;
        res.message = r.message;
        // As far as it goes, by halves from the last step it took.
        double low = reached, high = t;
        for (int k = 0; k < 40 && high - low > 1e-9; ++k) {
            const double mid = 0.5 * (low + high);
            StepResult m = setValues(at(mid));
            res.iterations += m.iterations;
            (m.ok ? low : high) = mid;
        }
        reached = low;
        break;
    }
    res.value = reached;
    return res;
}

bool Solver::isTiedToGround(int part) const
{
    return m_clusters[size_t(m_partCluster[size_t(part)])].root == 0;
}

StepResult Solver::dragTo(int part, const Vec3& grabLocal, const Vec3& target)
{
    StepResult res;
    if (part < 0 || part >= int(m_model.parts.size())) {
        res.ok = false;
        res.message = "no such part";
        return res;
    }
    const int ci = m_partCluster[size_t(part)];
    if (ci == 0) {
        res.ok = false;
        res.message = "it's grounded";
        return res;
    }
    const Cluster& c = m_clusters[size_t(ci)];
    if (c.root != 0) {
        // Not tied to anything fixed: the whole free mechanism goes along.
        const Vec3 now = m_poses[size_t(part)].apply(grabLocal);
        m_clusters[size_t(c.root)].pose.p += target - now;
        m_dirtyCluster[size_t(c.root)] = 1;
        updateDirty();
        refreshStates();
        return res;
    }

    // The joints from the ground to it, with the loops they're in; nothing else takes part.
    Target t;
    t.cluster = ci;
    const auto pi = std::find(c.parts.begin(), c.parts.end(), part);
    t.local = c.offsets[size_t(pi - c.parts.begin())].apply(grabLocal);
    t.world = target;
    std::vector<int> edges, closures;
    std::set<int> blocks;
    for (int x = ci; m_clusters[size_t(x)].edge >= 0; x = m_clusters[size_t(x)].parent) {
        const int e = m_clusters[size_t(x)].edge;
        t.path.push_back(e);
        edges.push_back(e);
        const int j = m_edges[size_t(e)].joint;
        for (int k = 0; k < dofCount(m_model.joints[size_t(j)].type); ++k) {
            const int b = m_dofBlock[size_t(m_dofStart[size_t(j)] + k)];
            if (b >= 0)
                blocks.insert(b);
        }
    }
    for (int b : blocks) {
        const Block& bl = m_blocks[size_t(b)];
        edges.insert(edges.end(), bl.edges.begin(), bl.edges.end());
        closures.insert(closures.end(), bl.closures.begin(), bl.closures.end());
    }
    std::vector<int> orderOf(m_clusters.size(), 0);
    for (size_t i = 0; i < m_order.size(); ++i)
        orderOf[size_t(m_order[i])] = int(i);
    std::sort(edges.begin(), edges.end(), [&](int x, int y) {
        return orderOf[size_t(m_edges[size_t(x)].child)] < orderOf[size_t(m_edges[size_t(y)].child)];
    });
    edges.erase(std::unique(edges.begin(), edges.end()), edges.end());

    const std::vector<double> saved = m_q;
    bool limited = false;
    solveLoops(closures, edges, {}, &t, closures.empty() ? 1.0 : 0.25, 8, res.iterations, &limited);
    bool ok = closures.empty();
    if (!ok)
        ok = solveLoops(closures, edges, {}, nullptr, 0, 25, res.iterations, nullptr);
    std::vector<int> movedMasters;
    if (ok) {
        for (int e : edges) {
            const int j = m_edges[size_t(e)].joint;
            for (int k = 0; k < dofCount(m_model.joints[size_t(j)].type); ++k) {
                const int d = m_dofStart[size_t(j)] + k;
                if (m_q[size_t(d)] != saved[size_t(d)])
                    movedMasters.push_back(m_master[size_t(d)]);
            }
        }
        std::sort(movedMasters.begin(), movedMasters.end());
        movedMasters.erase(std::unique(movedMasters.begin(), movedMasters.end()), movedMasters.end());
        // Followers elsewhere (motion links) and the loops they're in.
        std::vector<int> elsewhere;
        for (int m : movedMasters)
            if (m_slaves[size_t(m)].size() > 1)
                elsewhere.push_back(m);
        if (!elsewhere.empty())
            ok = settle(elsewhere, movedMasters, res.iterations);
    }
    if (!ok) {
        if (!closures.empty())
            res.loopJoint = m_closures[size_t(worstClosure(closures, res.gap, res.angleGap))].joint;
        restoreValues(saved);
        for (int e : edges)
            updateCluster(m_edges[size_t(e)].child);
        res.ok = false;
        char buf[160];
        std::snprintf(buf, sizeof buf, "the loop it's in can't go there (%.4g mm apart)", res.gap);
        res.message = buf;
    }
    for (int e : edges)
        m_dirtyEdge[size_t(e)] = 1;
    updateDirty();
    refreshStates();
    res.limited = limited;
    if (limited) {
        // Which joint holds it (the first on its way from the ground, or in its loops, that's at a limit).
        std::vector<int> joints;
        for (int e : edges)
            joints.push_back(m_edges[size_t(e)].joint);
        for (int ci : closures)
            joints.push_back(m_closures[size_t(ci)].joint);
        for (int j : joints) {
            const JointState& st = m_jointStates[size_t(j)];
            for (int k = 0; k < dofCount(m_model.joints[size_t(j)].type) && res.stopJoint < 0; ++k)
                if (st.atLimit[size_t(k)]) {
                    res.stopJoint = j;
                    res.stopDof = k;
                }
        }
        if (res.ok)
            res.message = "a limit stopped it";
    }
    return res;
}

bool Solver::place(int part, const Xform& pose)
{
    if (part < 0 || part >= int(m_model.parts.size()))
        return false;
    const int ci = m_partCluster[size_t(part)];
    const Cluster& c = m_clusters[size_t(ci)];
    if (c.root == 0)
        return false;
    // Where the whole free mechanism has to be for this part to land there.
    Cluster& root = m_clusters[size_t(c.root)];
    const Xform move = pose * m_poses[size_t(part)].inverse();
    root.pose = move * root.pose;
    m_dirtyCluster[size_t(c.root)] = 1;
    updateDirty();
    refreshStates();
    return true;
}

StepResult Solver::toRest()
{
    std::vector<ValueGoal> goals;
    for (size_t j = 0; j < m_model.joints.size(); ++j)
        for (int k = 0; k < dofCount(m_model.joints[j].type); ++k)
            if (const auto& rest = m_model.joints[j].limits[size_t(k)].rest)
                goals.push_back({int(j), k, *rest});
    StepResult result = travel(goals);
    double previous = std::numeric_limits<double>::infinity();
    for (int pass = 0; pass < 32; ++pass) {
        double error = 0;
        for (const auto& g : goals)
            error = std::max(error, std::abs(value(g.joint, g.dof) - g.value));
        if (error < 1e-8) {
            result.ok = true;
            result.limited = false;
            result.message.clear();
            return result;
        }
        if (error >= previous - 1e-12)
            break;
        previous = error;
        const StepResult step = travel(goals);
        result.iterations += step.iterations;
        result.limited = result.limited || step.limited;
    }
    result.ok = false;
    result.message = "the joint rests cannot all be reached together";
    return result;
}

// ---- Reports ---------------------------------------------------------------------------

void Solver::refreshStates()
{
    for (size_t j = 0; j < m_model.joints.size(); ++j) {
        const Joint& J = m_model.joints[j];
        JointState& st = m_jointStates[j];
        for (int k = 0; k < dofCount(J.type); ++k) {
            const int d = m_dofStart[j] + k;
            const int m = m_master[size_t(d)];
            const double v = (m_q[size_t(d)] - m_offset[size_t(d)]) / m_ratio[size_t(d)];
            st.atLimit[size_t(k)] = v <= m_min[size_t(m)] + 1e-9 || v >= m_max[size_t(m)] - 1e-9;
            st.inLoop = st.inLoop || m_dofBlock[size_t(d)] >= 0;
        }
    }
    // How far each loop's closing joint is from holding, as things stand (the tree's joints hold by construction).
    for (const Closure& c : m_closures) {
        JointState& st = m_jointStates[size_t(c.joint)];
        const Xform x = closureX(c), y = m_clusters[size_t(c.cb)].pose * c.frameB;
        st.gap = (x.p - y.p).norm();
        st.angleGap = rotationVector(x.r * y.r.transpose()).norm();
    }
}

void Solver::computeMobility()
{
    std::set<int> free;
    for (size_t e = 0; e < m_edges.size(); ++e) {
        const int j = m_edges[e].joint;
        for (int k = 0; k < dofCount(m_model.joints[size_t(j)].type); ++k) {
            const int d = m_dofStart[size_t(j)] + k;
            if (m_dofBlock[size_t(d)] < 0 && !m_fixed[size_t(m_master[size_t(d)])])
                free.insert(m_master[size_t(d)]);
        }
    }
    m_mobility = int(free.size());
    for (Block& b : m_blocks) {
        std::map<int, int> varOf;
        for (int d : b.dofs) {
            const int m = m_master[size_t(d)];
            if (!m_fixed[size_t(m)] && !free.count(m))
                varOf.emplace(m, int(varOf.size()));
        }
        const int n = int(varOf.size()), rows = int(b.closures.size()) * 6;
        if (n == 0)
            continue;
        Eigen::MatrixXd J = Eigen::MatrixXd::Zero(rows, n);
        std::vector<Twist> twists;
        int row = 0;
        for (int ci : b.closures) {
            const Closure& c = m_closures[size_t(ci)];
            const Vec3 px = closureX(c).p;
            auto add = [&](const Twist& t, double side) {
                auto it = varOf.find(m_master[size_t(t.dof)]);
                if (it == varOf.end())
                    return;
                const double k = side * t.sign * m_ratio[size_t(t.dof)];
                if (t.rotation) {
                    J.block<3, 1>(row, it->second) += k * t.axis.cross(px - t.origin) / m_scale;
                    J.block<3, 1>(row + 3, it->second) += k * t.axis;
                } else {
                    J.block<3, 1>(row, it->second) += k * t.axis;
                }
            };
            for (const auto& [e, side] : c.path) {
                twists.clear();
                twistsOfEdge(m_edges[size_t(e)], twists);
                for (const Twist& t : twists)
                    add(t, double(side));
            }
            twists.clear();
            twistsOfClosure(c, twists);
            for (const Twist& t : twists)
                add(t, 1.0);
            row += 6;
        }
        Eigen::ColPivHouseholderQR<Eigen::MatrixXd> qr(J);
        qr.setThreshold(kRank);   // (as solveLoops counts what the values reach)
        b.mobility = std::max(0, n - int(qr.rank()));
        m_mobility += b.mobility;
    }
}

} // namespace cc::assembly
