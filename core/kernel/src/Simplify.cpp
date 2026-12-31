#include "cc/kernel/Simplify.h"
#include "cc/kernel/SurfaceReduction.h"
#include "cc/kernel/Exchange.h"

#include "cc/kernel/Faults.h"
#include "cc/kernel/Mesh.h"
#include "cc/kernel/Pick.h"

#include <BRepAdaptor_Curve.hxx>
#include <BRepAlgoAPI_Cut.hxx>
#include <BRepAlgoAPI_Fuse.hxx>
#include <BRepClass3d_SolidClassifier.hxx>
#include <BRepPrimAPI_MakeCylinder.hxx>
#include <BRep_Tool.hxx>
#include <BRep_Builder.hxx>
#include <BRepLib.hxx>
#include <Geom_BSplineSurface.hxx>
#include <Geom_OffsetSurface.hxx>
#include <Geom_RectangularTrimmedSurface.hxx>
#include <ShapeUpgrade_UnifySameDomain.hxx>
#include <TopoDS_Edge.hxx>
#include <gp_Ax2.hxx>
#include <BRepAdaptor_Surface.hxx>
#include <Standard_Failure.hxx>
#include <BRepAlgoAPI_Defeaturing.hxx>
#include <BRepBndLib.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepGProp.hxx>
#include <BRepLProp_SLProps.hxx>
#include <BRepTools.hxx>
#include <Bnd_Box.hxx>
#include <GProp_GProps.hxx>
#include <TopExp.hxx>
#include <TopExp_Explorer.hxx>
#include <TopTools_IndexedDataMapOfShapeListOfShape.hxx>
#include <TopTools_IndexedMapOfShape.hxx>
#include <TopTools_ListOfShape.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Face.hxx>
#include <gp_Cylinder.hxx>
#include <gp_Sphere.hxx>
#include <gp_Torus.hxx>

#include <spdlog/spdlog.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <map>
#include <memory>
#include <set>

namespace cc::kernel {

namespace {

constexpr double kPi = 3.14159265358979323846;

int faceCount(const TopoDS_Shape& s)
{
    TopTools_IndexedMapOfShape m;
    TopExp::MapShapes(s, TopAbs_FACE, m);
    return m.Extent();
}

double volumeOf(const TopoDS_Shape& s)
{
    GProp_GProps p;
    BRepGProp::VolumeProperties(s, p);
    return std::abs(p.Mass());
}

bool isSolid(const TopoDS_Shape& s)
{
    if (s.IsNull() || isMeshShape(s))
        return false;
    TopExp_Explorer e(s, TopAbs_SOLID);
    return e.More();
}

// ---- Hidden bodies ---------------------------------------------------------------------------------------------------

std::vector<char> visibleBodies(const std::vector<TopoDS_Shape>& bodies)
{
    const size_t n = bodies.size();
    std::vector<char> seen(n, 1);
    if (n < 2)
        return seen;
    Bnd_Box all;
    for (const TopoDS_Shape& s : bodies)
        if (!s.IsNull())
            BRepBndLib::Add(s, all);
    if (all.IsVoid())
        return seen;
    const double diag = std::sqrt(all.SquareExtent());
    TessellationParams tp;
    tp.linearDeflection = std::max(diag / 400.0, 1e-3);
    tp.angularDeflection = 0.6;
    std::vector<MeshData> meshes(n);
    MeshData merged;
    std::vector<uint32_t> firstTriangle;   // per body, into merged
    for (size_t i = 0; i < n; ++i) {
        firstTriangle.push_back(uint32_t(merged.triangleCount()));
        if (bodies[i].IsNull())
            continue;
        try {
            catchingFaults([&] { meshes[i] = tessellateCopy(bodies[i], tp); });
        } catch (const Standard_Failure&) {
            continue;
        } catch (const std::exception&) {
            continue;
        }
        merged.append(meshes[i]);
    }
    if (merged.empty())
        return seen;
    merged.buildPickData();
    const auto ownerOf = [&](uint32_t triangle) {
        return size_t(std::upper_bound(firstTriangle.begin(), firstTriangle.end(), triangle) - firstTriangle.begin()) - 1;
    };
    std::vector<Vec3> dirs;
    for (int x = -1; x <= 1; ++x)
        for (int y = -1; y <= 1; ++y)
            for (int z = -1; z <= 1; ++z)
                if (x || y || z) {
                    Vec3 d{float(x), float(y), float(z)};
                    dirs.push_back(d * (1.0f / length(d)));
                }
    const float eps = float(std::max(diag * 1e-5, 1e-4));
    for (size_t i = 0; i < n; ++i) {
        const MeshData& m = meshes[i];
        if (m.vertices.empty())
            continue;   // (no triangles: kept)
        // Points spread over it: its vertices, every k-th (up to ~96), then its triangles' middles (a box has only corners).
        std::vector<std::pair<Vec3, Vec3>> samples;
        const size_t stride = std::max<size_t>(1, m.vertices.size() / 64);
        for (size_t v = 0; v < m.vertices.size(); v += stride) {
            const auto& p = m.vertices[v];
            samples.push_back({Vec3{p.px, p.py, p.pz}, Vec3{p.nx, p.ny, p.nz}});
        }
        const size_t tris = m.triangleCount();
        const size_t tstride = std::max<size_t>(1, tris / 32);
        for (size_t t = 0; t < tris; t += tstride) {
            const auto& a = m.vertices[m.indices[3 * t]];
            const auto& b = m.vertices[m.indices[3 * t + 1]];
            const auto& c = m.vertices[m.indices[3 * t + 2]];
            const Vec3 pa{a.px, a.py, a.pz}, pb{b.px, b.py, b.pz}, pc{c.px, c.py, c.pz};
            Vec3 nrm = cross(pb - pa, pc - pa);
            const float len = length(nrm);
            if (len <= 0)
                continue;
            samples.push_back({(pa + pb + pc) * (1.0f / 3.0f), nrm * (1.0f / len)});
        }
        bool visible = false;
        for (size_t s = 0; s < samples.size() && !visible; ++s) {
            const Vec3 p = samples[s].first, nrm = samples[s].second;
            for (const Vec3& d : dirs) {
                if (dot(d, nrm) <= 0.05f)
                    continue;   // (into itself: an outward ray from somewhere else says as much)
                Vec3 o = p + nrm * eps;
                bool blocked = false;
                for (int hop = 0; hop < 16; ++hop) {
                    const TriangleHit hit = raycast(merged, Ray{o, d});
                    if (!hit.hit())
                        break;
                    if (ownerOf(hit.triangle) != i) {
                        blocked = true;
                        break;
                    }
                    o = o + d * (hit.t + eps);   // through itself, on
                }
                if (!blocked) {
                    visible = true;
                    break;
                }
            }
        }
        seen[i] = visible ? 1 : 0;
    }
    return seen;
}

// ---- Small detail -----------------------------------------------------------------------------------------------------

enum class Why { None, Fillet, Hole, Thread, Small };

// A free-form face that winds round an axis as a thread's flank does: its normals, sampled over it, all square-ish to one
// axis (none along it by much) and turning through more than a half turn about it; and it's narrow across (its area small
// for how far it winds).
bool helical(const TopoDS_Face& face, const BRepAdaptor_Surface& s, double area)
{
    double u0, u1, v0, v1;
    BRepTools::UVBounds(face, u0, u1, v0, v1);
    std::vector<gp_Vec> normals;
    std::vector<gp_Pnt> points;
    BRepLProp_SLProps props(s, 1, 1e-7);
    const int k = 7;
    for (int i = 0; i < k; ++i)
        for (int j = 0; j < k; ++j) {
            props.SetParameters(u0 + (u1 - u0) * (i + 0.5) / k, v0 + (v1 - v0) * (j + 0.5) / k);
            if (!props.IsNormalDefined())
                continue;
            normals.emplace_back(props.Normal());
            points.push_back(props.Value());
        }
    if (normals.size() < 20)
        return false;
    // The axis: the direction the normals vary least along (the smallest eigenvector of their scatter), by power iteration on
    // (trace I - M), which turns it into the largest.
    double m[3][3] = {};
    for (const gp_Vec& v : normals) {
        const double c[3] = {v.X(), v.Y(), v.Z()};
        for (int a = 0; a < 3; ++a)
            for (int b = 0; b < 3; ++b)
                m[a][b] += c[a] * c[b];
    }
    const double tr = m[0][0] + m[1][1] + m[2][2];
    double w[3][3];
    for (int a = 0; a < 3; ++a)
        for (int b = 0; b < 3; ++b)
            w[a][b] = (a == b ? tr : 0) - m[a][b];
    gp_Vec axis(0.31, 0.57, 0.76);
    for (int it = 0; it < 60; ++it) {
        gp_Vec next(w[0][0] * axis.X() + w[0][1] * axis.Y() + w[0][2] * axis.Z(),
                    w[1][0] * axis.X() + w[1][1] * axis.Y() + w[1][2] * axis.Z(),
                    w[2][0] * axis.X() + w[2][1] * axis.Y() + w[2][2] * axis.Z());
        if (next.Magnitude() < 1e-12)
            return false;
        axis = next.Normalized();
    }
    // Its normals' turn about the axis: the angles of their parts square to it, how much of the circle they cover.
    gp_Vec ref = std::abs(axis.X()) < 0.9 ? gp_Vec(1, 0, 0) : gp_Vec(0, 1, 0);
    const gp_Vec e1 = (ref - axis * ref.Dot(axis)).Normalized();
    const gp_Vec e2 = axis.Crossed(e1);
    std::vector<double> angles;
    double along = 0;
    for (const gp_Vec& v : normals) {
        const gp_Vec sq = v - axis * v.Dot(axis);
        along = std::max(along, std::abs(v.Dot(axis)));
        if (sq.Magnitude() < 0.2)
            return false;   // facing along the axis: an end, not a flank
        angles.push_back(std::atan2(sq.Dot(e2), sq.Dot(e1)));
    }
    std::sort(angles.begin(), angles.end());
    double gap = angles.front() + 2 * kPi - angles.back();
    for (size_t i = 1; i < angles.size(); ++i)
        gap = std::max(gap, angles[i] - angles[i - 1]);
    const double covered = 2 * kPi - gap;
    if (covered < kPi)
        return false;
    // Narrow: a thread flank's width (pitch-sized) is small against how far round it goes; a turned free-form face (a dome,
    // a knob) is as wide as it is round. Its points' spread along the axis against their distance round.
    double lo = 1e100, hi = -1e100, rad = 0;
    gp_Vec c(0, 0, 0);
    for (const gp_Pnt& p : points)
        c += gp_Vec(p.XYZ());
    c /= double(points.size());
    for (const gp_Pnt& p : points) {
        const gp_Vec d = gp_Vec(p.XYZ()) - c;
        const double t = d.Dot(axis);
        lo = std::min(lo, t);
        hi = std::max(hi, t);
        rad = std::max(rad, (d - axis * t).Magnitude());
    }
    // A flank leans (a 60 degree thread's normals are a half along the axis); a wound side of a part (a free-form cylinder)
    // doesn't, and a dome's turn to face along it. Threads of bought parts are small (M1.6 to M12).
    double lean = 0;
    for (const gp_Vec& v : normals)
        lean += std::abs(v.Dot(axis));
    lean /= double(normals.size());
    (void)along;
    return rad > 0 && rad <= 12 && lean > 0.2 && lean < 0.95 && area < 2 * kPi * rad * (hi - lo + 1e-9);
}

Why classify(const TopoDS_Face& face, const SimplifyOptions& o)
{
    GProp_GProps gp;
    BRepGProp::SurfaceProperties(face, gp);
    const double area = std::abs(gp.Mass());
    BRepAdaptor_Surface s(face, false);
    double u0, u1, v0, v1;
    BRepTools::UVBounds(face, u0, u1, v0, v1);
    const bool wholeTurn = u1 - u0 > 2 * kPi - 1e-3;
    switch (s.GetType()) {
    case GeomAbs_Cylinder: {
        const gp_Cylinder c = s.Cylinder();
        const double r = c.Radius();
        if (wholeTurn) {
            // Concave (a hole): the face's normal points at the axis.
            BRepLProp_SLProps props(s, (u0 + u1) / 2, (v0 + v1) / 2, 1, 1e-7);
            if (o.holeMax > 0 && 2 * r <= o.holeMax + 1e-9 && props.IsNormalDefined()) {
                gp_Dir nrm = props.Normal();
                if (face.Orientation() == TopAbs_REVERSED)
                    nrm.Reverse();
                const gp_Pnt p = props.Value();
                const gp_Ax1 ax = c.Axis();
                const gp_Vec toAxis = gp_Vec(p, ax.Location()) - gp_Vec(ax.Direction()) * gp_Vec(p, ax.Location()).Dot(gp_Vec(ax.Direction()));
                if (toAxis.Magnitude() > 1e-9 && gp_Vec(nrm).Dot(toAxis) > 0)
                    return Why::Hole;
            }
            break;
        }
        if (o.filletMax > 0 && r <= o.filletMax + 1e-9)
            return Why::Fillet;
        break;
    }
    case GeomAbs_Torus:
        if (o.filletMax > 0 && s.Torus().MinorRadius() <= o.filletMax + 1e-9 && !(wholeTurn && v1 - v0 > 2 * kPi - 1e-3))
            return Why::Fillet;
        break;
    case GeomAbs_Sphere:
        if (o.filletMax > 0 && s.Sphere().Radius() <= o.filletMax + 1e-9 && !wholeTurn)
            return Why::Fillet;
        break;
    case GeomAbs_BSplineSurface:
    case GeomAbs_BezierSurface:
    case GeomAbs_SurfaceOfRevolution:
    case GeomAbs_SurfaceOfExtrusion:
    case GeomAbs_OffsetSurface:
    case GeomAbs_OtherSurface:
        if (o.threads && helical(face, s, area))
            return Why::Thread;
        break;
    default:
        break;
    }
    if (o.faceArea > 0 && area < o.faceArea)
        return Why::Small;
    return Why::None;
}

TopoDS_Shape oneSolid(const TopoDS_Shape& s)
{
    TopoDS_Shape found;
    int n = 0;
    for (TopExp_Explorer e(s, TopAbs_SOLID); e.More(); e.Next()) {
        found = e.Current();
        ++n;
    }
    return n == 1 ? found : TopoDS_Shape();
}

// ---- Modelled threads, filled ------------------------------------------------------------------------------------------
//
// A vendor screw's thread is dozens of narrow faces winding round one axis: cylinder strips at its crests (and roots), free-form
// flanks between them (an M2.5 screw: 49 strips, 26 B-spline flanks). Taken out face by face, defeaturing has nothing to extend
// over them; so the run is found as a whole and filled: an external thread's grooves up to its major diameter, an internal one's
// (a nut, an insert) down to its minor, by one fuse of the ring between the two radii over the run's length.

struct ThreadRun {
    gp_Ax1 axis;
    double rlo = 0, rhi = 0, z0 = 0, z1 = 0;
    bool internal = false;
    std::vector<int> faces;
};

struct FaceSamples {
    std::vector<gp_Pnt> pts;   // along its edges
    bool windingEdge = false;  // an edge that's neither a line nor a circle (a helix, as a thread's are)
};

FaceSamples samplesOf(const TopoDS_Face& face)
{
    FaceSamples out;
    for (TopExp_Explorer e(face, TopAbs_EDGE); e.More(); e.Next()) {
        const TopoDS_Edge edge = TopoDS::Edge(e.Current());
        if (BRep_Tool::Degenerated(edge))
            continue;
        BRepAdaptor_Curve c(edge);
        const GeomAbs_CurveType t = c.GetType();
        if (t != GeomAbs_Line && t != GeomAbs_Circle)
            out.windingEdge = true;
        const int n = t == GeomAbs_Line ? 1 : 24;
        for (int k = 0; k <= n; ++k)
            out.pts.push_back(c.Value(c.FirstParameter() + (c.LastParameter() - c.FirstParameter()) * k / n));
    }
    return out;
}

double radial(const gp_Pnt& p, const gp_Ax1& a)
{
    const gp_Vec v(a.Location(), p);
    return (v - gp_Vec(a.Direction()) * v.Dot(gp_Vec(a.Direction()))).Magnitude();
}
double along(const gp_Pnt& p, const gp_Ax1& a)
{
    return gp_Vec(a.Location(), p).Dot(gp_Vec(a.Direction()));
}

std::vector<ThreadRun> threadRuns(const TopoDS_Shape& solid, const TopTools_IndexedMapOfShape& faces,
                                  const TopTools_IndexedDataMapOfShapeListOfShape& edgeFaces)
{
    const int n = faces.Extent();
    std::vector<FaceSamples> samples(size_t(n) + 1);
    std::vector<char> sampled(size_t(n) + 1, 0);
    const auto samplesAt = [&](int i) -> const FaceSamples& {
        if (!sampled[size_t(i)]) {
            try {
                samples[size_t(i)] = samplesOf(TopoDS::Face(faces(i)));
            } catch (const Standard_Failure&) {
            }
            sampled[size_t(i)] = 1;
        }
        return samples[size_t(i)];
    };
    const auto areaOf = [](const TopoDS_Shape& f) {
        GProp_GProps g;
        BRepGProp::SurfaceProperties(f, g);
        return std::abs(g.Mass());
    };
    // Seeds: cylinder strips, narrow for how far along their axis they reach (a crest a turn after a turn), bounded by
    // winding edges. A plain round side of a part covers its whole length.
    struct Seed {
        int face;
        gp_Ax1 axis;
        double r;
    };
    std::vector<Seed> seeds;
    std::vector<char> plainCylinder(size_t(n) + 1, 0);
    for (int i = 1; i <= n; ++i) {
        BRepAdaptor_Surface s(TopoDS::Face(faces(i)), false);
        if (s.GetType() != GeomAbs_Cylinder)
            continue;
        const gp_Cylinder cy = s.Cylinder();
        const FaceSamples& fs = samplesAt(i);
        if (fs.pts.empty())
            continue;
        double lo = 1e300, hi = -1e300;
        for (const gp_Pnt& p : fs.pts) {
            lo = std::min(lo, along(p, cy.Axis()));
            hi = std::max(hi, along(p, cy.Axis()));
        }
        const double ratio = areaOf(faces(i)) / (2 * kPi * cy.Radius() * std::max(hi - lo, 1e-9));
        if (ratio > 0.9)
            plainCylinder[size_t(i)] = 1;
        else if (ratio < 0.7 && fs.windingEdge && cy.Radius() < 40)
            seeds.push_back({i, cy.Axis(), cy.Radius()});
    }
    // Seeds of one axis together.
    std::vector<std::vector<Seed>> groups;
    for (const Seed& s : seeds) {
        bool placed = false;
        for (auto& g : groups) {
            const gp_Ax1& a = g.front().axis;
            if (std::abs(gp_Vec(a.Direction()).Dot(gp_Vec(s.axis.Direction()))) > 0.9995 &&
                radial(s.axis.Location(), a) < 0.02 * s.r + 1e-3) {
                g.push_back(s);
                placed = true;
                break;
            }
        }
        if (!placed)
            groups.push_back({s});
    }
    std::vector<ThreadRun> runs;
    std::vector<char> taken(size_t(n) + 1, 0);
    BRepClass3d_SolidClassifier inside(solid);
    for (const auto& g : groups) {
        const gp_Ax1 axis = g.front().axis;
        double rsLo = 1e300, rsHi = 0;
        for (const Seed& s : g)
            rsLo = std::min(rsLo, s.r), rsHi = std::max(rsHi, s.r);
        // A thread is at most ~0.3 of its radius deep (M1.6 coarse: 0.21 mm on a 0.8 mm radius).
        const double bandLo = rsLo * 0.68, bandHi = rsHi * 1.32;
        ThreadRun run;
        run.axis = axis;
        std::vector<int> stack;
        for (const Seed& s : g)
            if (!taken[size_t(s.face)]) {
                taken[size_t(s.face)] = 1;
                stack.push_back(s.face);
            }
        while (!stack.empty()) {
            const int f = stack.back();
            stack.pop_back();
            run.faces.push_back(f);
            for (TopExp_Explorer e(faces(f), TopAbs_EDGE); e.More(); e.Next()) {
                const int ei = edgeFaces.FindIndex(e.Current());
                if (ei == 0)
                    continue;
                for (const TopoDS_Shape& nb : edgeFaces(ei)) {
                    const int ni = faces.FindIndex(nb);
                    if (ni <= 0 || taken[size_t(ni)] || plainCylinder[size_t(ni)])
                        continue;
                    BRepAdaptor_Surface su(TopoDS::Face(nb), false);
                    if (su.GetType() == GeomAbs_Plane)
                        continue;
                    const FaceSamples& fs = samplesAt(ni);
                    if (fs.pts.empty() || !fs.windingEdge)
                        continue;
                    bool within = true;
                    for (const gp_Pnt& p : fs.pts) {
                        const double r = radial(p, axis);
                        if (r < bandLo || r > bandHi) {
                            within = false;
                            break;
                        }
                    }
                    if (!within)
                        continue;
                    taken[size_t(ni)] = 1;
                    stack.push_back(ni);
                }
            }
        }
        run.rlo = 1e300, run.rhi = 0, run.z0 = 1e300, run.z1 = -1e300;
        for (int f : run.faces)
            for (const gp_Pnt& p : samplesAt(f).pts) {
                const double r = radial(p, axis), z = along(p, axis);
                run.rlo = std::min(run.rlo, r), run.rhi = std::max(run.rhi, r);
                run.z0 = std::min(run.z0, z), run.z1 = std::max(run.z1, z);
            }
        // A thread: several faces, deeper than nothing, longer than it is deep.
        const double depth = run.rhi - run.rlo;
        if (std::getenv("CLEANCAD_SIMPLIFY_DEBUG")) {
            std::map<int, int> types;
            for (int f : run.faces)
                ++types[int(BRepAdaptor_Surface(TopoDS::Face(faces(f)), false).GetType())];
            std::string kinds;
            for (const auto& [t, k] : types)
                kinds += " " + std::to_string(k) + "x" + std::to_string(t);
            std::fprintf(stderr, "thread seeds: %zu (r %.4f..%.4f), grown to %zu faces (by surface type:%s), r %.4f..%.4f, z %.4f..%.4f\n",
                         g.size(), rsLo, rsHi, run.faces.size(), kinds.c_str(), run.rlo, run.rhi, run.z0, run.z1);
        }
        if (run.faces.size() < 3 || depth < 1e-3 || run.z1 - run.z0 < 2 * depth)
            continue;
        // Solid on its axis (a screw's core): external; a hole there (a nut's): internal.
        inside.Perform(axis.Location().Translated(gp_Vec(axis.Direction()) * (0.5 * (run.z0 + run.z1))), 1e-7);
        run.internal = inside.State() != TopAbs_IN;
        runs.push_back(std::move(run));
    }
    return runs;
}

TopoDS_Shape ring(const gp_Ax1& axis, double r0, double r1, double z0, double z1)
{
    const gp_Vec cr = gp_Vec(axis.Direction()).Crossed(gp_Vec(0, 0, 1));
    const gp_Dir x = cr.Magnitude() > 1e-6 ? gp_Dir(cr) : gp_Dir(1, 0, 0);
    const gp_Ax2 at(axis.Location().Translated(gp_Vec(axis.Direction()) * z0), axis.Direction(), x);
    const TopoDS_Shape outer = BRepPrimAPI_MakeCylinder(at, r1, z1 - z0).Shape();
    if (r0 <= 1e-9)
        return outer;
    return BRepAlgoAPI_Cut(outer, BRepPrimAPI_MakeCylinder(at, r0, z1 - z0).Shape()).Shape();
}

// The body with each thread run filled; `report` counts the faces they had. Each run on its own: one that won't fill (a
// boolean that fails, isn't one valid solid, or adds more than its grooves can hold) stays as it was.
TopoDS_Shape fillThreads(const TopoDS_Shape& start, const SimplifyOptions& o, SimplifyReport& report,
                         const std::function<bool()>& late)
{
    TopoDS_Shape current = start;
    TopTools_IndexedMapOfShape faces;
    TopExp::MapShapes(current, TopAbs_FACE, faces);
    TopTools_IndexedDataMapOfShapeListOfShape edgeFaces;
    TopExp::MapShapesAndAncestors(current, TopAbs_EDGE, TopAbs_FACE, edgeFaces);
    std::vector<ThreadRun> runs;
    try {
        runs = threadRuns(current, faces, edgeFaces);
    } catch (const Standard_Failure&) {
        return start;
    }
    static const bool debug = std::getenv("CLEANCAD_SIMPLIFY_DEBUG") != nullptr;
    for (ThreadRun r : runs) {
        if (late())
            break;
        // Its ends onto the flat faces square to its axis they're within a hair of (a screw's head underside, its tip, a nut's
        // faces): read off the edges, they're a little off, and the ring's ends left faces of no area between it and them (an M2
        // screw's fill had two cylinder strips 0 high).
        {
            const double snap = std::max(0.05 * (r.rhi - r.rlo), 2e-3);
            double best0 = snap, best1 = snap, z0 = r.z0, z1 = r.z1;
            for (TopExp_Explorer fx(current, TopAbs_FACE); fx.More(); fx.Next()) {
                BRepAdaptor_Surface s(TopoDS::Face(fx.Current()), false);
                if (s.GetType() != GeomAbs_Plane || !s.Plane().Axis().Direction().IsParallel(r.axis.Direction(), 1e-6))
                    continue;
                const double z = along(s.Plane().Location(), r.axis);
                if (std::abs(z - r.z0) < best0)
                    best0 = std::abs(z - r.z0), z0 = z;
                if (std::abs(z - r.z1) < best1)
                    best1 = std::abs(z - r.z1), z1 = z;
            }
            r.z0 = z0;
            r.z1 = z1;
        }
        if (debug)
            std::fprintf(stderr, "thread run: %zu faces, r %.4f..%.4f, z %.4f..%.4f, %s\n", r.faces.size(), r.rlo, r.rhi, r.z0,
                         r.z1, r.internal ? "internal" : "external");
        const double depth = r.rhi - r.rlo;
        // External: the grooves filled to the crests (the major diameter), internal to the crests (the minor), the ring a hair
        // past every thread face both ways: its surfaces laid exactly on the crest strips, the fuse kept their helical edges
        // (a vendor M2's 49 faces came out 50) or gave an invalid solid (its M2.5). A hair: 2% of the depth, a micron at least.
        const double e = std::max(0.02 * depth, 1e-3);
        const double r0 = std::max(r.rlo - e, 0.0);
        const double r1 = r.rhi + e;
        std::string why;
        const auto boolean = [&](bool fuseIt, const TopoDS_Shape& a, const TopoDS_Shape& b, double fuzzy = 0) {
            TopoDS_Shape out;
            try {
                catchingFaults([&] {
                    std::unique_ptr<BRepAlgoAPI_BooleanOperation> op;
                    if (fuseIt)
                        op = std::make_unique<BRepAlgoAPI_Fuse>();
                    else
                        op = std::make_unique<BRepAlgoAPI_Cut>();
                    TopTools_ListOfShape args, tools;
                    args.Append(a);
                    tools.Append(b);
                    op->SetArguments(args);
                    op->SetTools(tools);
                    op->SetRunParallel(true);
                    if (fuzzy > 0)
                        op->SetFuzzyValue(fuzzy);
                    CancelProgress progress;
                    op->Build(progress.range());
                    if (!op->IsDone() || op->HasErrors() || cancelRequested()) {
                        why = "the boolean failed";
                        return;
                    }
                    ShapeUpgrade_UnifySameDomain u(op->Shape(), true, true, false);
                    u.Build();
                    out = oneSolid(u.Shape());
                    if (out.IsNull())
                        why = "not one solid";
                });
            } catch (const Standard_Failure& f) {
                why = std::string("kernel: ") + f.GetMessageString();
                out.Nullify();
            } catch (const std::exception& x) {
                why = x.what();
                out.Nullify();
            }
            if (!out.IsNull() && !BRepCheck_Analyzer(out).IsValid()) {
                why = "an invalid solid";
                out.Nullify();
            }
            if (debug && out.IsNull())
                std::fprintf(stderr, "  %s: %s\n", fuseIt ? "fill" : "trim", why.c_str());
            return out;
        };
        TopoDS_Shape result = boolean(true, current, ring(r.axis, r0, r1, r.z0, r.z1));
        double hair = e;
        if (result.IsNull() && !late()) {
            // (A boolean that trips on the faces it nearly touches can go through a little further off.)
            hair = 4 * e;
            result = boolean(true, current, ring(r.axis, std::max(r.rlo - hair, 0.0), r.rhi + hair, r.z0, r.z1));
        }
        if (result.IsNull() && !late()) {
            // (Or fuzzily, the faces within a hair taken as one: a vendor bracket's tapped hole whose ends run into a counterbore.)
            result = boolean(true, current, ring(r.axis, std::max(r.rlo - hair, 0.0), r.rhi + hair, r.z0, r.z1), 0.5 * hair);
        }
        // The hair taken back off: the crests (an external thread's) or the bore (an internal one's) exactly where they were,
        // so they run on into an unthreaded shank or bore of that size without a step. (Kept with the hair if that fails.)
        if (!result.IsNull()) {
            const TopoDS_Shape trimmed = r.internal ? boolean(false, result, ring(r.axis, 0, r.rlo, r.z0, r.z1))
                                                    : boolean(false, result, ring(r.axis, r.rhi, r.rhi + 2 * hair, r.z0, r.z1));
            if (!trimmed.IsNull())
                result = trimmed;
            else if (debug)
                std::fprintf(stderr, "  (the hair stays: trimming it failed)\n");
        }
        if (result.IsNull()) {
            if (debug)
                std::fprintf(stderr, "  fill failed (a boolean, or not one valid solid)\n");
            ++report.groupsFailed;
            continue;
        }
        // It only adds (filling grooves always does: not held to max_volume_change), no more than the ring it fused on (the
        // band between roots and crests: else the kernel's answer is wrong), and no more than thread_volume_max of the body
        // (a runaway: a run found on what isn't a thread).
        const double before = volumeOf(current), after = volumeOf(result);
        const double band = kPi * ((r.rhi + hair) * (r.rhi + hair) - std::pow(std::max(r.rlo - hair, 0.0), 2)) * (r.z1 - r.z0);
        if (debug)
            std::fprintf(stderr, "  volume %.4f -> %.4f (band %.4f), faces %d -> %d\n", before, after, band, faceCount(current),
                         faceCount(result));
        if (after < before * (1 - 1e-6) - 1e-9 || after - before > band * (1 + 1e-6) + 1e-9 || after - before > o.threadVolumeMax * before) {
            if (debug)
                std::fprintf(stderr, "  fill refused: it adds %.4f (%.1f %% of the body)\n", after - before, 100 * (after - before) / before);
            ++report.groupsFailed;
            continue;
        }
        report.removedThreads += int(r.faces.size());
        current = result;
    }
    return current;
}

} // namespace

static TopoDS_Shape simplifyBodyImpl(const TopoDS_Shape& body, const SimplifyOptions& o, SimplifyReport& report, bool fillRuns)
{
    if (!o.detail || !isSolid(body))
        return body;
    TopoDS_Shape start = oneSolid(body);
    if (start.IsNull())
        return body;   // (several solids in one body: left alone)
    const auto t0 = std::chrono::steady_clock::now();
    const auto late = [&] {
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() > o.seconds;
    };
    const CancelScope scope(late);
    // Modelled threads first, each run as a whole (defeaturing can't take them face by face); the rest from what's left.
    if (o.threads && fillRuns)
        start = fillThreads(start, o, report, late);
    // The candidates, in groups of faces that touch.
    TopTools_IndexedMapOfShape faces;
    TopExp::MapShapes(start, TopAbs_FACE, faces);
    std::vector<Why> why(size_t(faces.Extent()) + 1, Why::None);
    for (int i = 1; i <= faces.Extent(); ++i)
        try {
            why[size_t(i)] = classify(TopoDS::Face(faces(i)), o);
        } catch (const Standard_Failure&) {
        }
    TopTools_IndexedDataMapOfShapeListOfShape edgeFaces;
    TopExp::MapShapesAndAncestors(start, TopAbs_EDGE, TopAbs_FACE, edgeFaces);
    std::vector<int> group(why.size(), -1);
    std::vector<std::vector<int>> groups;
    for (int i = 1; i <= faces.Extent(); ++i) {
        if (why[size_t(i)] == Why::None || group[size_t(i)] >= 0)
            continue;
        const int g = int(groups.size());
        groups.emplace_back();
        std::vector<int> stack{i};
        group[size_t(i)] = g;
        while (!stack.empty()) {
            const int f = stack.back();
            stack.pop_back();
            groups[size_t(g)].push_back(f);
            for (TopExp_Explorer e(faces(f), TopAbs_EDGE); e.More(); e.Next()) {
                const int ei = edgeFaces.FindIndex(e.Current());
                if (ei == 0)
                    continue;
                for (const TopoDS_Shape& nb : edgeFaces(ei)) {
                    const int ni = faces.FindIndex(nb);
                    if (ni > 0 && why[size_t(ni)] != Why::None && group[size_t(ni)] < 0) {
                        group[size_t(ni)] = g;
                        stack.push_back(ni);
                    }
                }
            }
        }
    }
    if (groups.empty())
        return start;   // (its threads filled, if it had any)
    const double v0 = volumeOf(start);
    TopoDS_Shape current = start;
    // Where each original face is in `current` (a removal before may have modified it): its pieces; empty: gone.
    std::map<int, TopTools_ListOfShape> where;
    for (int i = 1; i <= faces.Extent(); ++i)
        if (why[size_t(i)] != Why::None)
            where[i].Append(faces(i));
    const auto attempt = [&](const std::vector<int>& gs) -> bool {
        if (late())
            return false;
        BRepAlgoAPI_Defeaturing df;
        df.SetShape(current);
        df.SetRunParallel(true);
        int added = 0;
        for (int g : gs)
            for (int f : groups[size_t(g)])
                for (const TopoDS_Shape& piece : where[f]) {
                    df.AddFaceToRemove(piece);
                    ++added;
                }
        if (!added)
            return true;
        TopoDS_Shape result;
        try {
            catchingFaults([&] {
                CancelProgress progress;
                df.Build(progress.range());
                if (df.IsDone() && !df.HasErrors())
                    result = oneSolid(df.Shape());
            });
        } catch (const Standard_Failure&) {
            return false;
        } catch (const std::exception&) {
            return false;
        }
        if (result.IsNull() || cancelRequested())
            return false;
        if (!BRepCheck_Analyzer(result).IsValid())
            return false;
        const double v = volumeOf(result);
        if (v0 > 0 && std::abs(v - v0) / v0 > o.maxVolumeChange)
            return false;
        // The faces still to go, where they are now.
        for (auto& [f, pieces] : where) {
            TopTools_ListOfShape now;
            for (const TopoDS_Shape& p : pieces) {
                if (df.IsDeleted(p))
                    continue;
                const TopTools_ListOfShape& mod = df.Modified(p);
                if (mod.IsEmpty())
                    now.Append(p);
                else
                    for (const TopoDS_Shape& m : mod)
                        now.Append(m);
            }
            pieces = now;
        }
        for (int g : gs)
            for (int f : groups[size_t(g)]) {
                switch (why[size_t(f)]) {
                case Why::Fillet: ++report.removedFillets; break;
                case Why::Hole: ++report.removedHoles; break;
                case Why::Thread: ++report.removedThreads; break;
                case Why::Small: ++report.removedSmall; break;
                default: break;
                }
                where[f].Clear();
            }
        current = result;
        return true;
    };
    // All at once; else halves, down to a group at a time.
    std::function<void(std::vector<int>)> split = [&](std::vector<int> gs) {
        if (gs.empty() || late())
            return;
        if (attempt(gs))
            return;
        if (gs.size() == 1) {
            ++report.groupsFailed;
            return;
        }
        const auto mid = gs.begin() + long(gs.size() / 2);
        split(std::vector<int>(gs.begin(), mid));
        split(std::vector<int>(mid, gs.end()));
    };
    std::vector<int> all(groups.size());
    for (size_t g = 0; g < groups.size(); ++g)
        all[g] = int(g);
    split(all);
    if (late())
        report.notes.push_back("a body ran out of time (" + std::to_string(int(o.seconds)) + " s): simplified as far as it got");
    return current;
}

TopoDS_Shape simplifyBody(const TopoDS_Shape& body, const SimplifyOptions& o, SimplifyReport& report)
{
    return simplifyBodyImpl(body, o, report, true);
}

static void fillAllThreads(std::vector<TopoDS_Shape>& bodies, const std::vector<char>& keep, const SimplifyOptions& o,
                           SimplifyReport& report, const std::chrono::steady_clock::time_point& t0)
{
    for (size_t i = 0; i < bodies.size(); ++i) {
        if (!keep[i] || !isSolid(bodies[i]))
            continue;
        if (std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() > o.totalSeconds) {
            report.notes.push_back("out of time (the threads' " + std::to_string(int(o.totalSeconds)) +
                                   " s): the bodies left keep their threads");
            return;
        }
        const TopoDS_Shape start = oneSolid(bodies[i]);
        if (start.IsNull())
            continue;
        const auto b0 = std::chrono::steady_clock::now();
        const auto late = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - b0).count() > o.seconds; };
        const CancelScope scope(late);
        const TopoDS_Shape filled = fillThreads(start, o, report, late);
        if (!filled.IsSame(start))
            bodies[i] = filled;
    }
}

SimplifyReport simplifyBodies(std::vector<TopoDS_Shape>& bodies, std::vector<char>& keep, const SimplifyOptions& o)
{
    const auto t0 = std::chrono::steady_clock::now();
    SimplifyReport report;
    report.bodiesIn = int(bodies.size());
    keep.assign(bodies.size(), 1);
    for (const TopoDS_Shape& b : bodies)
        report.facesIn += b.IsNull() ? 0 : faceCount(b);
    if (o.hidden)
        keep = visibleBodies(bodies);
    const bool threadsFirst = o.detail && o.threads;
    if (threadsFirst)
        fillAllThreads(bodies, keep, o, report, std::chrono::steady_clock::now());
    const auto detailStart = std::chrono::steady_clock::now();
    for (size_t i = 0; i < bodies.size(); ++i) {
        if (!keep[i]) {
            ++report.hidden;
            continue;
        }
        const double spent = std::chrono::duration<double>(std::chrono::steady_clock::now() - detailStart).count();
        if (o.detail && spent > o.totalSeconds) {
            if (report.notes.empty() || report.notes.back().rfind("out of time (the detail", 0) != 0)
                report.notes.push_back("out of time (the detail's " + std::to_string(int(o.totalSeconds)) + " s): the bodies left keep their rounds and small faces");
        } else {
            bodies[i] = simplifyBodyImpl(bodies[i], o, report, !threadsFirst);
        }
        report.facesOut += faceCount(bodies[i]);
        ++report.bodiesOut;
    }
    report.ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    return report;
}

namespace {

// Evaluate both surfaces in the original basis. With positive weights, subtract
// the new point Q from the original point and use sum(B_i v_i (q_i - Q)) = 0.
// The result is a convex combination (original weights w_i) of
// (p_i - q_i) + (1 - v_i/w_i)(q_i - Q). Bound the second distance by the
// diagonal of the new pole box. This covers the entire trimmed surface.
double displacementBound(const Handle(Geom_BSplineSurface)& original, const Handle(Geom_BSplineSurface)& reduced)
{
    const auto restored = Handle(Geom_BSplineSurface)::DownCast(reduced->Copy());
    restored->InsertUKnots(original->UKnots(), original->UMultiplicities(), 0, false);
    restored->InsertVKnots(original->VKnots(), original->VMultiplicities(), 0, false);
    if (restored->NbUKnots() != original->NbUKnots() || restored->NbVKnots() != original->NbVKnots())
        return 1;
    for (int i = 1; i <= original->NbUKnots(); ++i)
        if (restored->UKnot(i) != original->UKnot(i) || restored->UMultiplicity(i) != original->UMultiplicity(i))
            return 1;
    for (int i = 1; i <= original->NbVKnots(); ++i)
        if (restored->VKnot(i) != original->VKnot(i) || restored->VMultiplicity(i) != original->VMultiplicity(i))
            return 1;
    Bnd_Box box;
    for (int i = 1; i <= restored->NbUPoles(); ++i)
        for (int j = 1; j <= restored->NbVPoles(); ++j)
            box.Add(restored->Pole(i, j));
    const double diameter = std::sqrt(box.SquareExtent());
    double bound = 0;
    for (int i = 1; i <= original->NbUPoles(); ++i)
        for (int j = 1; j <= original->NbVPoles(); ++j) {
            const double w = original->Weight(i, j), v = restored->Weight(i, j);
            if (!(w > 0) || !(v > 0)) return 1;
            const double d = original->Pole(i, j).Distance(restored->Pole(i, j)) + std::abs(1 - v / w) * diameter;
            if (!std::isfinite(d)) return 1;
            bound = std::max(bound, d);
        }
    return bound;
}

} // namespace

static SurfaceReduction reduceSurfacePolesAt(const std::string& blob, double limit, bool& retry)
{
    // Decode privately. Updating these surfaces in place retains the original UV
    // coordinates, trim curves, edge geometry, face order, names and appearances.
    const auto shape = shapeFromBlob(blob);
    if (isMeshShape(shape)) return {};
    SurfaceReduction out;
    TopTools_IndexedMapOfShape faces, edges;
    TopExp::MapShapes(shape, TopAbs_FACE, faces);
    TopExp::MapShapes(shape, TopAbs_EDGE, edges);
    std::vector<double> allowances(edges.Extent() + 1);
    std::map<const Geom_Surface*, double> bounds;
    for (int i = 1; i <= faces.Extent(); ++i) {
        const auto& face = TopoDS::Face(faces(i));
        TopLoc_Location location;
        const auto& surface = BRep_Tool::Surface(face, location);
        if (surface.IsNull()) continue;
        // A wrapper could reference a surface changed elsewhere in this body.
        if (surface->IsKind(STANDARD_TYPE(Geom_OffsetSurface)) ||
            surface->IsKind(STANDARD_TYPE(Geom_RectangularTrimmedSurface))) return {};
        const auto b = Handle(Geom_BSplineSurface)::DownCast(surface);
        if (b.IsNull() || b->IsUPeriodic() || b->IsVPeriodic()) continue;
        auto [it, first] = bounds.try_emplace(b.get(), 0.);
        if (first) {
            if (std::min(b->NbUPoles(), b->NbVPoles()) < 4 || b->NbUPoles() > 100000 / b->NbVPoles()) continue;
            const int before = b->NbUPoles() * b->NbVPoles();
            if (before < 100) continue;
            const auto original = Handle(Geom_BSplineSurface)::DownCast(b->Copy());
            // Remove the most redundant knots first. The kernel tolerance is
            // local to one removal. Check the cumulative bound independently.
            for (double tol : {1e-7, 1e-5, 0.0003, 0.001, 0.003}) {
                if (tol > limit) break;
                for (int j = b->NbUKnots() - 1; j >= 2; --j)
                    for (int m = b->UMultiplicity(j) - 1; m >= 0; --m)
                        if (!b->RemoveUKnot(j, m, tol)) break;
                for (int j = b->NbVKnots() - 1; j >= 2; --j)
                    for (int m = b->VMultiplicity(j) - 1; m >= 0; --m)
                        if (!b->RemoveVKnot(j, m, tol)) break;
            }
            const int after = b->NbUPoles() * b->NbVPoles();
            if (after == before) continue;
            it->second = displacementBound(original, b);
            if (it->second > 0.002) {
                retry = true;
                return {};
            }
            out.maxDeviation = std::max(out.maxDeviation, it->second);
            ++out.surfaces;
            out.before += before;
            out.after += after;
        }
        if (it->second > 0)
            for (TopExp_Explorer ex(face, TopAbs_EDGE); ex.More(); ex.Next()) {
                auto& allowance = allowances[edges.FindIndex(ex.Current())];
                allowance = std::max(allowance, it->second);
            }
    }
    if (!out.surfaces) return {};
    // The 3D edges are unchanged. Allow for the bounded movement of their
    // pcurves on either side of the seam, once per edge, then propagate to vertices.
    BRep_Builder builder;
    for (int i = 1; i <= edges.Extent(); ++i)
        if (allowances[i] > 0) {
            const auto& edge = TopoDS::Edge(edges(i));
            builder.UpdateEdge(edge, BRep_Tool::Tolerance(edge) + allowances[i] + 1e-10);
        }
    BRepLib::UpdateTolerances(shape);
    BRepTools::Clean(shape);
    if (!BRepCheck_Analyzer(shape).IsValid()) {
        retry = true;
        return {};
    }
    out.blob = shapeToBlob(shape);
    return out;
}

SurfaceReduction reduceSurfacePoles(const std::string& blob)
{
    // Each attempt restarts from the untouched bytes. A rejected fit cannot
    // accumulate displacement or leave some faces of the body edited.
    for (double limit : {0.003, 0.001, 0.0003}) {
        bool retry = false;
        auto result = reduceSurfacePolesAt(blob, limit, retry);
        if (!retry) return result;
    }
    return {};
}

} // namespace cc::kernel
