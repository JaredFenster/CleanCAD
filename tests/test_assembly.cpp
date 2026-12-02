// The assembly solver alone (no CAD): mechanisms with answers known in closed form.

#include "cc/assembly/Solver.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cmath>
#include <cstdio>

using namespace cc::assembly;
using Catch::Approx;

namespace {

constexpr double kPi = 3.14159265358979323846;

Xform at(double x, double y, double z = 0) { return Xform::translation(Vec3(x, y, z)); }

int addPart(Model& m, const std::string& id, const Xform& pose = Xform(), bool grounded = false)
{
    m.parts.push_back({id, pose, grounded});
    return int(m.parts.size()) - 1;
}

int addJoint(Model& m, JointType t, int a, int b, const Xform& fa = Xform(), const Xform& fb = Xform())
{
    Joint j;
    j.id = "j" + std::to_string(m.joints.size());
    j.type = t;
    j.a = a;
    j.b = b;
    j.frameA = fa;
    j.frameB = fb;
    m.joints.push_back(j);
    return int(m.joints.size()) - 1;
}

// A planar four-bar: ground pivots at (0, 0) and (d, 0); crank a, coupler b, rocker c, as links
// along their own x. Returned: {crank joint, rocker part, coupler part, crank part}.
struct FourBar {
    int crankJoint, rockerJoint, crank, coupler, rocker, closing;
};

FourBar addFourBar(Model& m, int ground, const Vec3& base, double a, double b, double c, double d, double crankAngle)
{
    // Starts assembled: the coupler and rocker angles from the geometry.
    const Vec3 A = base + Vec3(a * std::cos(crankAngle), a * std::sin(crankAngle), 0);
    const Vec3 D = base + Vec3(d, 0, 0);
    const double l = (D - A).norm();
    const double phi = std::atan2(D.y() - A.y(), D.x() - A.x());
    const double beta = std::acos((b * b + l * l - c * c) / (2 * b * l));
    const double couplerAngle = phi + beta;   // the open branch
    const Vec3 B = A + Vec3(b * std::cos(couplerAngle), b * std::sin(couplerAngle), 0);
    const double rockerAngle = std::atan2(B.y() - D.y(), B.x() - D.x());

    FourBar f;
    f.crank = addPart(m, "crank", at(base.x(), base.y(), base.z()) * Xform::rotation(Vec3::UnitZ(), crankAngle));
    f.coupler = addPart(m, "coupler", at(A.x(), A.y(), A.z()) * Xform::rotation(Vec3::UnitZ(), couplerAngle));
    f.rocker = addPart(m, "rocker", at(D.x(), D.y(), D.z()) * Xform::rotation(Vec3::UnitZ(), rockerAngle));
    f.crankJoint = addJoint(m, JointType::Revolute, ground, f.crank, at(base.x(), base.y(), base.z()));
    m.joints[size_t(f.crankJoint)].q[0] = crankAngle;
    const int ab = addJoint(m, JointType::Revolute, f.crank, f.coupler, at(a, 0));
    m.joints[size_t(ab)].q[0] = couplerAngle - crankAngle;
    f.rockerJoint = addJoint(m, JointType::Revolute, ground, f.rocker, at(D.x(), D.y(), D.z()));
    m.joints[size_t(f.rockerJoint)].q[0] = rockerAngle;
    f.closing = addJoint(m, JointType::Revolute, f.coupler, f.rocker, at(b, 0), at(c, 0));
    m.joints[size_t(f.closing)].q[0] = rockerAngle - couplerAngle;
    return f;
}

// The rocker's angle at a crank angle, in closed form (the same branch as above).
double rockerAngleAt(double a, double b, double c, double d, double crank)
{
    const Vec3 A(a * std::cos(crank), a * std::sin(crank), 0), D(d, 0, 0);
    const double l = (D - A).norm();
    const double phi = std::atan2(D.y() - A.y(), D.x() - A.x());
    const double beta = std::acos((b * b + l * l - c * c) / (2 * b * l));
    const Vec3 B = A + Vec3(b * std::cos(phi + beta), b * std::sin(phi + beta), 0);
    return std::atan2(B.y() - D.y(), B.x() - D.x());
}

} // namespace

TEST_CASE("a locked joint fixes all its values through drive drag and pose goals", "[assembly][lock]")
{
    for (const JointType type : {JointType::Revolute, JointType::Slider, JointType::Cylindrical, JointType::PinSlot,
                                 JointType::Planar, JointType::Ball, JointType::Parallel, JointType::Angle, JointType::Tangent}) {
        Model m;
        const int g = addPart(m, "ground", Xform(), true), p = addPart(m, "part");
        const int j = addJoint(m, type, g, p);
        m.joints[size_t(j)].locked = true;
        std::vector<ValueGoal> goals;
        for (int k = 0; k < dofCount(type); ++k) {
            m.joints[size_t(j)].q[size_t(k)] = 0.2 * (k + 1);
            goals.push_back({j, k, 1.0});
        }
        Solver s(m);
        const Xform before = s.poses()[size_t(p)];
        REQUIRE(s.dofs() == 0);
        for (int k = 0; k < dofCount(type); ++k) {
            REQUIRE_FALSE(s.drive(j, k, 2.0).ok);
            REQUIRE(s.value(j, k) == m.joints[size_t(j)].q[size_t(k)]);
        }
        s.dragTo(p, Vec3(20, 0, 0), Vec3(50, 100, 70));
        REQUIRE(s.poses()[size_t(p)].near(before, 1e-10, 1e-10));
        REQUIRE(s.travel(goals).ok);
        REQUIRE(s.poses()[size_t(p)].near(before, 1e-10, 1e-10));
    }
}

TEST_CASE("a locked follower fixes its motion link master", "[assembly][lock]")
{
    Model m;
    const int g = addPart(m, "ground", Xform(), true), a = addPart(m, "a"), b = addPart(m, "b");
    const int ja = addJoint(m, JointType::Revolute, g, a), jb = addJoint(m, JointType::Revolute, g, b);
    m.joints[size_t(ja)].q[0] = 0.3;
    m.joints[size_t(jb)].q[0] = -0.6;
    m.joints[size_t(jb)].locked = true;
    m.links.push_back({"link", ja, 0, jb, 0, -2, 0});
    Solver s(m);
    REQUIRE(s.dofs() == 0);
    REQUIRE_FALSE(s.drive(ja, 0, 1.0).ok);
    REQUIRE(s.value(ja, 0) == Approx(0.3));
    REQUIRE(s.value(jb, 0) == Approx(-0.6));
    s.setValues({{ja, 0, 2.0}, {jb, 0, 3.0}});
    REQUIRE(s.value(ja, 0) == Approx(0.3));
    REQUIRE(s.value(jb, 0) == Approx(-0.6));
}

TEST_CASE("a loop stops at a locked joint without opening", "[assembly][lock]")
{
    Model m;
    const int g = addPart(m, "ground", Xform(), true);
    const FourBar f = addFourBar(m, g, Vec3::Zero(), 40, 120, 100, 130, 0.3);
    m.joints[size_t(f.rockerJoint)].locked = true;
    Solver s(m);
    const double fixed = s.value(f.rockerJoint, 0);
    REQUIRE(s.dofs() == 0);
    s.drive(f.crankJoint, 0, 0.8);
    REQUIRE(s.value(f.rockerJoint, 0) == fixed);
    REQUIRE(s.value(f.crankJoint, 0) == Approx(0.3).margin(1e-7));
    REQUIRE(s.jointState(f.closing).gap < 1e-6);
    s.dragTo(f.coupler, Vec3(120, 0, 0), Vec3(50, 150, 20));
    REQUIRE(s.value(f.rockerJoint, 0) == fixed);
    REQUIRE(s.jointState(f.closing).gap < 1e-6);
}

TEST_CASE("joint motions are what they say", "[assembly]")
{
    const double q[3] = {kPi / 2, 10, 20};
    {
        const Xform m = jointMotion(JointType::Revolute, q);
        REQUIRE((m.apply(Vec3(1, 0, 0)) - Vec3(0, 1, 0)).norm() < 1e-12);
    }
    {
        const Xform m = jointMotion(JointType::Slider, q + 1);
        REQUIRE((m.apply(Vec3(0, 0, 0)) - Vec3(0, 0, 10)).norm() < 1e-12);
    }
    {
        const Xform m = jointMotion(JointType::Cylindrical, q);
        REQUIRE((m.apply(Vec3(1, 0, 0)) - Vec3(0, 1, 10)).norm() < 1e-12);
    }
    {
        // The slot's direction stays where it is; the pin turns on it.
        const Xform m = jointMotion(JointType::PinSlot, q);
        REQUIRE((m.apply(Vec3(1, 0, 0)) - Vec3(10, 1, 0)).norm() < 1e-12);
    }
    {
        const Xform m = jointMotion(JointType::Planar, q);
        REQUIRE((m.apply(Vec3(1, 0, 0)) - Vec3(10, 21, 0)).norm() < 1e-12);
    }
    {
        const double b[3] = {0, 0, kPi / 2};
        const Xform m = jointMotion(JointType::Ball, b);   // roll about x
        REQUIRE((m.apply(Vec3(0, 1, 0)) - Vec3(0, 0, 1)).norm() < 1e-12);
    }
    REQUIRE(dofCount(JointType::Rigid) == 0);
    REQUIRE(dofCount(JointType::Ball) == 3);
}

TEST_CASE("a chain is placed by the graph pass alone", "[assembly]")
{
    Model m;
    const int g = addPart(m, "ground", Xform(), true);
    int prev = g;
    for (int i = 0; i < 3; ++i) {
        const int p = addPart(m, "link" + std::to_string(i));
        addJoint(m, JointType::Revolute, prev, p, i == 0 ? Xform() : at(100, 0));
        prev = p;
    }
    Solver s(m);
    REQUIRE(s.loopCount() == 0);
    REQUIRE(s.dofs() == 3);
    const StepResult r = s.drive(0, 0, kPi / 2);
    REQUIRE(r.ok);
    REQUIRE(r.iterations == 0);
    REQUIRE((s.poses()[3].p - Vec3(0, 200, 0)).norm() < 1e-9);
    s.clearChanged();
    s.drive(2, 0, kPi / 2);
    // Only what's below it moved.
    REQUIRE(s.changed() == std::vector<int>{3});
    REQUIRE((s.poses()[3].apply(Vec3(100, 0, 0)) - Vec3(-100, 200, 0)).norm() < 1e-9);
}

TEST_CASE("rigid joints merge parts into one cluster", "[assembly]")
{
    Model m;
    const int g = addPart(m, "ground", Xform(), true);
    const int a = addPart(m, "a"), b = addPart(m, "b"), c = addPart(m, "c");
    addJoint(m, JointType::Revolute, g, a);
    addJoint(m, JointType::Rigid, a, b, at(10, 0));
    addJoint(m, JointType::Rigid, b, c, at(0, 10));
    Solver s(m);
    REQUIRE(s.clusterCount() == 2);
    s.drive(0, 0, kPi);
    REQUIRE((s.poses()[size_t(c)].p - Vec3(-10, -10, 0)).norm() < 1e-9);
}

TEST_CASE("a rigid loop that disagrees is reported, the rest stands", "[assembly]")
{
    Model m;
    const int g = addPart(m, "ground", Xform(), true);
    const int a = addPart(m, "a");
    addJoint(m, JointType::Rigid, g, a, at(10, 0));
    const int bad = addJoint(m, JointType::Rigid, g, a, at(20, 0));
    Solver s(m);
    REQUIRE(s.jointState(0).ok);
    REQUIRE_FALSE(s.jointState(bad).ok);
    REQUIRE(s.jointState(bad).message.find("over-constrained") != std::string::npos);
}

TEST_CASE("a four-bar follows its closed form", "[assembly]")
{
    const double a = 40, b = 120, c = 100, d = 130;   // crank-rocker: a + longest <= sum of the others
    Model m;
    const int g = addPart(m, "ground", Xform(), true);
    const FourBar f = addFourBar(m, g, Vec3::Zero(), a, b, c, d, 0.3);
    Solver s(m);
    REQUIRE(s.loopCount() == 1);
    REQUIRE(s.blockCount() == 1);
    REQUIRE(s.dofs() == 1);   // one degree of freedom, though it's four joints

    for (int i = 0; i <= 72; ++i) {
        const double crank = 0.3 + 2 * kPi * i / 72.0;
        const StepResult r = s.drive(f.crankJoint, 0, crank);
        REQUIRE(r.ok);
        const double want = rockerAngleAt(a, b, c, d, crank);
        const Mat3 rot = s.poses()[size_t(f.rocker)].r;
        const double got = std::atan2(rot(1, 0), rot(0, 0));
        REQUIRE(std::abs(std::remainder(got - want, 2 * kPi)) < 1e-5);
        // Still closed.
        const Vec3 end1 = s.poses()[size_t(f.coupler)].apply(Vec3(b, 0, 0));
        const Vec3 end2 = s.poses()[size_t(f.rocker)].apply(Vec3(c, 0, 0));
        REQUIRE((end1 - end2).norm() < 1e-6);
    }
}

TEST_CASE("a four-bar driven past what it can reach stops at the last good pose", "[assembly]")
{
    // A double-rocker's input can't go all the way round.
    const double a = 100, b = 60, c = 100, d = 130;
    Model m;
    const int g = addPart(m, "ground", Xform(), true);
    const FourBar f = addFourBar(m, g, Vec3::Zero(), a, b, c, d, 0.5);
    Solver s(m);
    const StepResult r = s.drive(f.crankJoint, 0, 0.5 + kPi);
    REQUIRE_FALSE(r.ok);
    REQUIRE(r.value < 0.5 + kPi);
    REQUIRE(s.value(f.crankJoint, 0) == Approx(r.value));
    const Vec3 end1 = s.poses()[size_t(f.coupler)].apply(Vec3(b, 0, 0));
    const Vec3 end2 = s.poses()[size_t(f.rocker)].apply(Vec3(c, 0, 0));
    REQUIRE((end1 - end2).norm() < 1e-6);
    // It says which loop, and how far off it stayed at the value asked for; it went as far as the loop goes.
    REQUIRE(r.loopJoint == f.closing);
    REQUIRE(r.gap > 1e-3);
    REQUIRE(s.loopJoints(f.closing).size() == 4);
    REQUIRE(s.jointState(f.closing).gap < Solver::kLoopPosTol);
    REQUIRE_FALSE(s.drive(f.crankJoint, 0, r.value + 1e-6).ok);
    REQUIRE(s.value(f.crankJoint, 0) == Approx(r.value).margin(1e-9));
}

TEST_CASE("a limit on a joint of a loop stops the drive there and says which", "[assembly]")
{
    const double a = 40, b = 120, c = 100, d = 130;
    Model m;
    const int g = addPart(m, "ground", Xform(), true);
    const FourBar f = addFourBar(m, g, Vec3::Zero(), a, b, c, d, 0.3);
    const double r0 = m.joints[size_t(f.rockerJoint)].q[0];
    m.joints[size_t(f.rockerJoint)].limits[0].min = r0 - 0.1;
    m.joints[size_t(f.rockerJoint)].limits[0].max = r0 + 0.1;
    Solver s(m);
    const StepResult r = s.drive(f.crankJoint, 0, 0.3 + kPi);
    REQUIRE(r.ok);
    REQUIRE(r.limited);
    REQUIRE(r.stopJoint == f.rockerJoint);
    REQUIRE(std::abs(std::abs(s.value(f.rockerJoint, 0) - r0) - 0.1) < 1e-9);
    REQUIRE(s.jointState(f.rockerJoint).atLimit[0]);
    REQUIRE(s.jointState(f.closing).gap < Solver::kLoopPosTol);
    REQUIRE(s.jointState(f.closing).angleGap < Solver::kLoopRotTol);
    // The crank where the rocker's closed form puts it at that limit.
    REQUIRE(std::abs(std::remainder(rockerAngleAt(a, b, c, d, s.value(f.crankJoint, 0)) - s.value(f.rockerJoint, 0), 2 * kPi)) < 1e-6);
    // A zero range holds it there: then the crank can't move at all (a 1-value loop), and says so.
    Model z = m;
    z.joints[size_t(f.rockerJoint)].limits[0].min = r0;
    z.joints[size_t(f.rockerJoint)].limits[0].max = r0;
    Solver sz(z);
    const StepResult rz = sz.drive(f.crankJoint, 0, 0.5);
    REQUIRE(rz.limited);
    REQUIRE(rz.stopJoint == f.rockerJoint);
    REQUIRE(sz.value(f.rockerJoint, 0) == Approx(r0).margin(1e-12));
    REQUIRE(sz.value(f.crankJoint, 0) == Approx(0.3).margin(1e-9));
}

TEST_CASE("limits hold on drive and on drag", "[assembly]")
{
    Model m;
    const int g = addPart(m, "ground", Xform(), true);
    const int a = addPart(m, "a");
    const int j = addJoint(m, JointType::Revolute, g, a);
    m.joints[size_t(j)].limits[0].min = -0.5;
    m.joints[size_t(j)].limits[0].max = 1.0;
    m.joints[size_t(j)].limits[0].rest = 0.25;
    Solver s(m);
    StepResult r = s.drive(j, 0, 2.0);
    REQUIRE(r.limited);
    REQUIRE(r.value == Approx(1.0));
    REQUIRE(s.jointState(j).atLimit[0]);
    r = s.drive(j, 0, 0.1);
    REQUIRE_FALSE(r.limited);
    REQUIRE_FALSE(s.jointState(j).atLimit[0]);
    s.toRest();
    REQUIRE(s.value(j, 0) == Approx(0.25));

    // Dragged round past the limit: as far as it goes, no further.
    for (int i = 0; i < 20; ++i)
        r = s.dragTo(a, Vec3(100, 0, 0), Vec3(-100, 0, 0));
    REQUIRE(r.limited);
    REQUIRE(s.value(j, 0) >= -0.5 - 1e-9);
    REQUIRE(s.value(j, 0) <= 1.0 + 1e-9);
    REQUIRE((std::abs(s.value(j, 0) - 1.0) < 1e-6 || std::abs(s.value(j, 0) + 0.5) < 1e-6));
}

TEST_CASE("drag: a chain reaches the point, a free part just goes there", "[assembly]")
{
    Model m;
    const int g = addPart(m, "ground", Xform(), true);
    const int a = addPart(m, "a"), b = addPart(m, "b");
    addJoint(m, JointType::Revolute, g, a);
    addJoint(m, JointType::Revolute, a, b, at(100, 0));
    const int freePart = addPart(m, "free", at(0, 0, 50));
    const int freeChild = addPart(m, "child", at(10, 0, 50));
    addJoint(m, JointType::Revolute, freePart, freeChild, at(10, 0));
    Solver s(m);

    const Vec3 target(60, 90, 0);
    StepResult r;
    for (int i = 0; i < 10; ++i)
        r = s.dragTo(b, Vec3(100, 0, 0), target);
    REQUIRE(r.ok);
    REQUIRE((s.poses()[size_t(b)].apply(Vec3(100, 0, 0)) - target).norm() < 1e-3);

    r = s.dragTo(freeChild, Vec3::Zero(), Vec3(100, 100, 100));
    REQUIRE(r.ok);
    REQUIRE((s.poses()[size_t(freeChild)].p - Vec3(100, 100, 100)).norm() < 1e-9);
    REQUIRE((s.poses()[size_t(freePart)].p - Vec3(90, 100, 100)).norm() < 1e-9);   // came along

    REQUIRE_FALSE(s.dragTo(g, Vec3::Zero(), Vec3(1, 1, 1)).ok);   // grounded
    REQUIRE(s.isFixed(g));
    REQUIRE(s.isTiedToGround(a));
    REQUIRE_FALSE(s.isTiedToGround(freePart));
}

TEST_CASE("drag in a loop keeps it closed", "[assembly]")
{
    const double a = 40, b = 120, c = 100, d = 130;
    Model m;
    const int g = addPart(m, "ground", Xform(), true);
    const FourBar f = addFourBar(m, g, Vec3::Zero(), a, b, c, d, 0.3);
    Solver s(m);
    // Pull the rocker's tip around on its arc.
    const Vec3 tip = s.poses()[size_t(f.rocker)].apply(Vec3(c, 0, 0));
    for (int i = 1; i <= 30; ++i) {
        const Vec3 target = tip + Vec3(-0.5 * i, -0.5 * i, 0);
        const StepResult r = s.dragTo(f.rocker, Vec3(c, 0, 0), target);
        REQUIRE(r.ok);
        const Vec3 end1 = s.poses()[size_t(f.coupler)].apply(Vec3(b, 0, 0));
        const Vec3 end2 = s.poses()[size_t(f.rocker)].apply(Vec3(c, 0, 0));
        REQUIRE((end1 - end2).norm() < 1e-6);
    }
    REQUIRE((s.poses()[size_t(f.rocker)].apply(Vec3(c, 0, 0)) - tip).norm() > 5.0);
}

TEST_CASE("motion links: gears and a rack", "[assembly]")
{
    Model m;
    const int g = addPart(m, "ground", Xform(), true);
    const int g1 = addPart(m, "gear1"), g2 = addPart(m, "gear2"), rack = addPart(m, "rack");
    const int j1 = addJoint(m, JointType::Revolute, g, g1);
    const int j2 = addJoint(m, JointType::Revolute, g, g2, at(100, 0));
    const int j3 = addJoint(m, JointType::Slider, g, rack, at(0, 50) * Xform::rotation(Vec3::UnitY(), kPi / 2));
    m.joints[size_t(j2)].limits[0].max = 1.0;   // reached through the first gear's value
    m.links.push_back({"l1", j1, 0, j2, 0, -0.5, 0});
    m.links.push_back({"l2", j1, 0, j3, 0, 10, 2});
    Solver s(m);
    REQUIRE(s.linkErrors()[0].empty());
    REQUIRE(s.dofs() == 1);

    StepResult r = s.drive(j1, 0, -1.0);
    REQUIRE(r.ok);
    REQUIRE(s.value(j2, 0) == Approx(0.5));
    REQUIRE(s.value(j3, 0) == Approx(-8.0));

    // Driving the follower moves the driver.
    r = s.drive(j2, 0, 0.75);
    REQUIRE(s.value(j1, 0) == Approx(-1.5));
    REQUIRE(s.value(j3, 0) == Approx(-13.0));

    // The follower's limit bounds the driver.
    r = s.drive(j1, 0, -10.0);
    REQUIRE(r.limited);
    REQUIRE(s.value(j2, 0) == Approx(1.0));
    REQUIRE(s.value(j1, 0) == Approx(-2.0));
}

TEST_CASE("motion links that can't be", "[assembly]")
{
    Model m;
    const int g = addPart(m, "ground", Xform(), true);
    const int a = addPart(m, "a"), b = addPart(m, "b");
    const int j1 = addJoint(m, JointType::Revolute, g, a), j2 = addJoint(m, JointType::Revolute, g, b);
    m.links.push_back({"ok", j1, 0, j2, 0, 2, 0});
    m.links.push_back({"cycle", j2, 0, j1, 0, 2, 0});
    m.links.push_back({"zero", j1, 0, j2, 0, 0, 0});
    m.links.push_back({"nosuch", j1, 4, j2, 0, 1, 0});
    Solver s(m);
    REQUIRE(s.linkErrors()[0].empty());
    REQUIRE_FALSE(s.linkErrors()[1].empty());
    REQUIRE_FALSE(s.linkErrors()[2].empty());
    REQUIRE_FALSE(s.linkErrors()[3].empty());
}

TEST_CASE("a motion link into a loop drives the loop", "[assembly]")
{
    const double a = 40, b = 120, c = 100, d = 130;
    Model m;
    const int g = addPart(m, "ground", Xform(), true);
    const int shaft = addPart(m, "shaft", at(0, 0, 100));
    const int js = addJoint(m, JointType::Revolute, g, shaft, at(0, 0, 100));
    m.joints[size_t(js)].q[0] = 0.3;
    const FourBar f = addFourBar(m, g, Vec3::Zero(), a, b, c, d, 0.3);
    m.links.push_back({"l", js, 0, f.crankJoint, 0, 1, 0});
    Solver s(m);
    const StepResult r = s.drive(js, 0, 1.3);
    REQUIRE(r.ok);
    REQUIRE(r.iterations > 0);
    REQUIRE(s.value(f.crankJoint, 0) == Approx(1.3));
    const double want = rockerAngleAt(a, b, c, d, 1.3);
    const Mat3 rot = s.poses()[size_t(f.rocker)].r;
    REQUIRE(std::abs(std::remainder(std::atan2(rot(1, 0), rot(0, 0)) - want, 2 * kPi)) < 1e-5);
}

TEST_CASE("an over-constrained loop is reported on its joint", "[assembly]")
{
    Model m;
    const int g = addPart(m, "ground", Xform(), true);
    const int a = addPart(m, "a");
    addJoint(m, JointType::Revolute, g, a);                // about the origin...
    const int bad = addJoint(m, JointType::Revolute, g, a, at(50, 0), at(0, 0));   // ...and about a point 50 away
    Solver s(m);
    REQUIRE_FALSE(s.jointState(bad).ok);
    REQUIRE(s.jointState(bad).message.find("over-constrained") != std::string::npos);
    // The rest still works: it goes there, but the loop through it isn't held, and the drive says so.
    const StepResult r = s.drive(0, 0, 1.0);
    REQUIRE(s.value(0, 0) == Approx(1.0));
    REQUIRE_FALSE(r.ok);
    REQUIRE(r.loopJoint == bad);
    REQUIRE(r.gap == Approx(50).margin(1e-6));
}

TEST_CASE("every joint type closes a loop", "[assembly]")
{
    // A slider-crank closed through a ball; a crank's tip on a part free in the plane (Planar,
    // Cylindrical); a scotch yoke (PinSlot): the tip in a slot across the slide. In each the part
    // must land where the mechanism says.
    const Xform slideX = Xform::rotation(Vec3::UnitY(), kPi / 2);
    const double angle = 0.3;
    for (JointType t : {JointType::Ball, JointType::Planar, JointType::PinSlot, JointType::Cylindrical}) {
        CAPTURE(jointTypeName(t));
        Model m;
        const int g = addPart(m, "ground", Xform(), true);
        const int crank = addPart(m, "crank");
        const int moving = addPart(m, "moving", at(100, 0));
        const int jc = addJoint(m, JointType::Revolute, g, crank);
        const double rod = 200, a = 100;
        if (t == JointType::Ball) {
            const int r = addPart(m, "rod", at(100, 0));
            addJoint(m, JointType::Revolute, crank, r, at(a, 0));
            addJoint(m, JointType::Slider, g, moving, slideX, slideX);
            m.joints.back().q[0] = a + rod;
            m.parts[size_t(moving)].pose = at(a + rod, 0);
            addJoint(m, t, r, moving, at(rod, 0));
        } else if (t == JointType::Cylindrical) {
            addJoint(m, JointType::Planar, g, moving);
            m.joints.back().q[1] = 100;
            addJoint(m, t, crank, moving, at(100, 0));
        } else {
            addJoint(m, JointType::Slider, g, moving, slideX, slideX);
            m.joints.back().q[0] = 100;
            if (t == JointType::PinSlot)
                addJoint(m, t, moving, crank, Xform::rotation(Vec3::UnitZ(), kPi / 2), at(100, 0));   // the slot runs along y
            else
                addJoint(m, t, crank, moving, at(100, 0));
        }
        Solver s(m);
        REQUIRE(s.loopCount() == 1);
        const StepResult r = s.drive(jc, 0, angle);
        REQUIRE(r.ok);
        REQUIRE(s.value(jc, 0) == Approx(angle));
        const Vec3 tip = s.poses()[size_t(crank)].apply(Vec3(100, 0, 0));
        REQUIRE(tip.y() == Approx(100 * std::sin(angle)));
        if (t == JointType::Ball) {
            const double want = a * std::cos(angle) + std::sqrt(rod * rod - std::pow(a * std::sin(angle), 2));
            REQUIRE(s.poses()[size_t(moving)].p.x() == Approx(want).margin(1e-3));
        } else if (t != JointType::Planar) {   // (a planar closure lets it slide under the tip)
            // The yoke keeps to y = 0 and the free part follows; both land at the tip's x.
            REQUIRE(s.poses()[size_t(moving)].p.x() == Approx(tip.x()).margin(1e-3));
        }
        if (t == JointType::PinSlot)
            REQUIRE(std::abs(s.poses()[size_t(moving)].p.y()) < 1e-6);
    }
}

TEST_CASE("place moves a free mechanism whole, and not a grounded one", "[assembly]")
{
    Model m;
    const int g = addPart(m, "ground", Xform(), true);
    const int tied = addPart(m, "tied");
    addJoint(m, JointType::Revolute, g, tied);
    const int p = addPart(m, "p", at(0, 0, 10)), q = addPart(m, "q", at(0, 0, 10));
    addJoint(m, JointType::Slider, p, q);
    Solver s(m);
    REQUIRE_FALSE(s.place(tied, at(1, 1)));
    REQUIRE(s.place(q, at(5, 5, 5)));
    REQUIRE((s.poses()[size_t(q)].p - Vec3(5, 5, 5)).norm() < 1e-9);
    REQUIRE((s.poses()[size_t(p)].p - Vec3(5, 5, 5)).norm() < 1e-9);
}

TEST_CASE("solve time for a big mechanism", "[assembly][benchmark]")
{
    // 120 four-bars on a line shaft (360 moving parts, 120 loops), driven through motion links,
    // with 240 rollers on revolutes, 240 bolts rigid on the frame, and an 8-joint arm with a
    // fork of fingers. Well over 300 parts.
    const double a = 40, b = 120, c = 100, d = 130;
    Model m;
    const int g = addPart(m, "ground", Xform(), true);
    const int shaft = addPart(m, "shaft");
    const int js = addJoint(m, JointType::Revolute, g, shaft);
    m.joints[size_t(js)].q[0] = 0.3;
    for (int k = 0; k < 120; ++k) {
        const FourBar f = addFourBar(m, g, Vec3(0, 200.0 * k, 0), a, b, c, d, 0.3);
        m.links.push_back({"l", js, 0, f.crankJoint, 0, 1, 0});
    }
    for (int k = 0; k < 240; ++k) {
        const int r = addPart(m, "roller");
        const int jr = addJoint(m, JointType::Revolute, g, r, at(k * 10.0, -100));
        m.links.push_back({"r", js, 0, jr, 0, 3, 0});
    }
    for (int k = 0; k < 240; ++k) {
        const int bolt = addPart(m, "bolt");
        addJoint(m, JointType::Rigid, g, bolt, at(k * 10.0, -200));
    }
    int prev = g, arm = -1, firstArm = -1;
    for (int k = 0; k < 8; ++k) {
        const int p = addPart(m, "arm");
        arm = addJoint(m, JointType::Revolute, prev, p, k ? at(100, 0) : at(0, 0, 500));
        m.joints[size_t(arm)].limits[0].min = -3;
        m.joints[size_t(arm)].limits[0].max = 3;
        if (k == 0)
            firstArm = arm;
        prev = p;
    }
    const int tip = prev;

    auto build0 = std::chrono::steady_clock::now();
    Solver s(m);
    const double buildMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - build0).count();
    REQUIRE(s.model().parts.size() > 800);
    REQUIRE(s.loopCount() == 120);

    auto timed = [](auto&& fn, int n) {
        double worst = 0, total = 0;
        for (int i = 0; i < n; ++i) {
            const auto t0 = std::chrono::steady_clock::now();
            fn(i);
            const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            total += ms;
            worst = std::max(worst, ms);
        }
        return std::pair<double, double>(total / n, worst);
    };
    // One frame of the line shaft: everything follows, 120 loops solved.
    const auto [meanAll, worstAll] = timed([&](int i) { REQUIRE(s.drive(js, 0, 0.3 + i * 0.02).ok); }, 300);
    // One frame on the arm's first joint: only the arm moves.
    const auto [meanArm, worstArm] = timed([&](int i) { REQUIRE(s.drive(firstArm, 0, std::sin(i * 0.02)).ok); }, 300);
    // One drag step on the arm's tip.
    Vec3 target = s.poses()[size_t(tip)].apply(Vec3(100, 0, 0));
    const auto [meanDrag, worstDrag] = timed([&](int) {
        target += Vec3(0.5, 0.2, -0.3);
        s.dragTo(tip, Vec3(100, 0, 0), target);
    }, 300);
    std::printf("assembly bench: %zu parts, %d loops: build %.2f ms; all-driven frame %.3f ms (worst %.3f); "
                "arm frame %.4f ms (worst %.3f); drag step %.3f ms (worst %.3f)\n",
                s.model().parts.size(), s.loopCount(), buildMs, meanAll, worstAll, meanArm, worstArm, meanDrag, worstDrag);
    // Budgets: far under a 16 ms frame, with room for the machine being busy.
    REQUIRE(meanAll < 8.0);
    REQUIRE(meanArm < 1.0);
    REQUIRE(meanDrag < 8.0);
}
