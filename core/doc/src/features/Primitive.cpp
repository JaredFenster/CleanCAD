// Solids made whole, on a plane (Fusion's Create menu): Box, Cylinder, Sphere, Torus, Coil, Pipe; and three that
// work on what's there: Emboss, Align, Silhouette Split.
//
// Primitive {"kind": "box" | "cylinder" | "sphere" | "torus" | "coil" | "pipe", "plane": <plane> (default "XY"),
//            "center": [x, y] (on the plane; default its origin), "op": "new" | "join" | "cut" | "intersect",
//            box: "length", "width", "height"       cylinder: "diameter", "height"       sphere: "diameter"
//            torus: "diameter" (the ring's, centre to centre), "section" (the tube's)
//            coil: "diameter", "pitch" + "revolutions" | "height" (any two of the three), "section" (its size),
//                  "section_shape": "circular" | "square" | "triangle_external" | "triangle_internal",
//                  "section_position": "center" | "inside" | "outside", "left_handed"?, "taper"? (see coilShape),
//                  "exact"? (new coils: square / triangle without taper built face by face, screwedPolygon)
//            pipe: "path": [<curve>...], "diameter", "wall"? (hollow when given)}
// Emboss   {"profiles": <profiles>, "face": <face ref>, "depth": <length>, "mode": "emboss" | "deboss", "flip": false}
//            the profiles projected along their sketch's normal onto the face, raised or sunk following it
// Align    {"bodies": [<body>], "from": <face | edge | vertex | ...>, "to": <the same>, "flip": false, "copy": false}
//            planes made one (facing each other, or the same way with flip), axes made one, or points made one
// SilhouetteSplit {"bodies": [<body>], "direction": <dir>}
//            cut along the outline seen from that direction: each body becomes the parts each side of it

#include "Common.h"

#include "cc/kernel/Mesh.h"
#include "cc/kernel/MeshOps.h"
#include "cc/doc/Definition.h"

#include <Adaptor3d_CurveOnSurface.hxx>
#include <Approx_Curve3d.hxx>
#include <BRepAdaptor_Curve.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepGProp.hxx>
#include <BRepTopAdaptor_FClass2d.hxx>
#include <GProp_GProps.hxx>
#include <Geom2dAdaptor_Curve.hxx>
#include <GeomAdaptor_Surface.hxx>
#include <Geom_BSplineCurve.hxx>
#include <Geom_BSplineSurface.hxx>
#include <Geom_Line.hxx>
#include <ShapeFix_Shell.hxx>
#include <TColStd_Array1OfInteger.hxx>
#include <TColStd_Array1OfReal.hxx>
#include <TColgp_Array2OfPnt.hxx>
#include <TopoDS_Shell.hxx>
#include <TopoDS_Solid.hxx>
#include <optional>
#include <gp_Pnt2d.hxx>
#include <TopoDS_Compound.hxx>
#include <BRep_Builder.hxx>
#include <BRepClass_FaceClassifier.hxx>
#include <BRepClass3d_SolidClassifier.hxx>
#include <BRepAdaptor_Surface.hxx>
#include <BRepAlgoAPI_Common.hxx>
#include <BRepBndLib.hxx>
#include <Bnd_Box.hxx>
#include <BRepAlgoAPI_Cut.hxx>
#include <BRepAlgoAPI_Splitter.hxx>
#include <BRepBuilderAPI_MakeEdge.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepBuilderAPI_MakePolygon.hxx>
#include <BRepBuilderAPI_MakeWire.hxx>
#include <BRepBuilderAPI_Transform.hxx>
#include <BRepLib.hxx>
#include <BRepOffsetAPI_MakePipeShell.hxx>
#include <BRepOffsetAPI_MakeThickSolid.hxx>
#include <BRepPrimAPI_MakeBox.hxx>
#include <BRepPrimAPI_MakeCylinder.hxx>
#include <BRepPrimAPI_MakePrism.hxx>
#include <BRepPrimAPI_MakeSphere.hxx>
#include <BRepPrimAPI_MakeTorus.hxx>
#include <BRepTools.hxx>
#include <BRep_Tool.hxx>
#include <Geom2d_Line.hxx>
#include <Geom_ConicalSurface.hxx>
#include <Geom_CylindricalSurface.hxx>
#include <BRepTools_WireExplorer.hxx>
#include <TopExp.hxx>
#include <TopoDS_Vertex.hxx>
#include <Standard_Failure.hxx>
#include <TopExp_Explorer.hxx>
#include <TopTools_ListOfShape.hxx>
#include <TopoDS.hxx>
#include <gp_Ax2.hxx>
#include <gp_Circ.hxx>
#include <gp_Pln.hxx>

#include "cc/kernel/Mesh.h"

#include <array>
#include <cmath>
#include <map>
#include <set>

namespace cc::doc::features {

namespace {

constexpr double kPi = 3.14159265358979323846;

gp_Ax3 framed(BuildContext& ctx, const Json& d)
{
    gp_Ax3 f = d.contains("plane") ? ctx.plane(d["plane"], "plane") : gp_Ax3(gp::XOY());
    if (d.contains("center")) {
        const Json& c = d["center"];
        if (!c.is_array() || c.size() < 2)
            throw FeatureError("'center' must be [x, y] on the plane");
        f.SetLocation(f.Location().Translated(gp_Vec(f.XDirection()) * ctx.length(c[0]) + gp_Vec(f.YDirection()) * ctx.length(c[1])));
    }
    return f;
}

double positive(BuildContext& ctx, const Json& d, const char* key)
{
    const double v = ctx.length(required(d, key));
    if (!(v > 1e-9))
        throw FeatureError(std::string("'") + key + "' must be above zero");
    return v;
}

// A helix's pitch and turns from any two of "pitch", "revolutions" and "height" (Fusion's coil types).
void helixSize(BuildContext& ctx, const Json& d, double& pitch, double& turns)
{
    const bool hp = d.contains("pitch") && !d["pitch"].is_null(), hr = d.contains("revolutions") && !d["revolutions"].is_null(),
               hh = d.contains("height") && !d["height"].is_null();
    if (hp && hr) {
        pitch = positive(ctx, d, "pitch");
        turns = ctx.number(d["revolutions"]);
    } else if (hp && hh) {
        pitch = positive(ctx, d, "pitch");
        turns = positive(ctx, d, "height") / pitch;
    } else if (hr && hh) {
        turns = ctx.number(d["revolutions"]);
        if (!(turns > 0))
            throw FeatureError("'revolutions' must be above zero");
        pitch = positive(ctx, d, "height") / turns;
    } else {
        throw FeatureError("'pitch' and 'revolutions', or 'height' with either of them");
    }
    if (!(turns > 0))
        throw FeatureError("'revolutions' must be above zero");
}

double taperOf(BuildContext& ctx, const Json& d)
{
    const double taper = d.contains("taper") && !d["taper"].is_null() ? ctx.angle(d["taper"]) : 0.0;
    if (std::abs(taper) >= 89.0 * kPi / 180)
        throw FeatureError("'taper' must be less than 89 degrees either way");
    return taper;
}

// A polygon in the plane through the axis (each corner (rho, h): its radius off r, its height) screwed round the axis
// `turns` times (pitch a turn), built face by face rather than swept, as Fusion's comes out: a side at one radius is the
// true cylinder (its groove's bottom), in pieces of half a turn (a face on a periodic surface wider than its period breaks
// booleans: Ops.cpp's wideFaces); every other side ruled B-spline faces between two copies of one approximated helix
// (scaled out and lifted: the same knots, so each ruling is the section's own line), within 1e-8 of the true screw.
// The ruled sides a half turn a face: wholeWalls (one face the whole length, Fusion's) builds and booleans take it, but
// the plain Gauss volume (d.bodies', the knife fillet's checks) comes out 1e-3 off on a face six turns long.
// Null if it doesn't make a valid solid of the volume it must have (the sweep is then used).
TopoDS_Shape screwedPolygon(const gp_Ax3& f, double r, double pitch, double turns, bool left,
                            const std::vector<std::pair<double, double>>& pts, bool wholeWalls = false)
{
    try {
        const size_t n = pts.size();
        const double sense = left ? -1.0 : 1.0;
        const double L1 = std::hypot(2 * kPi, pitch), T = L1 * turns;
        const gp_Dir2d dir(sense * 2 * kPi, pitch);   // (a unit step along it: t, the helix's length on the cylinder)
        const auto theta = [&](double t) { return sense * 2 * kPi * t / L1; };
        const auto height = [&](double t) { return pitch * t / L1; };
        // Stations: every half turn, the last where it ends.
        std::vector<double> ts;
        for (int k = 0; k * L1 / 2 < T - 1e-9 * L1; ++k)
            ts.push_back(k * L1 / 2);
        ts.push_back(T);
        const size_t N = ts.size() - 1;

        // The helix at radius r, its length on the cylinder its parameter, to 1e-8 of r.
        Handle(Geom_CylindricalSurface) refCyl = new Geom_CylindricalSurface(f, r);
        Handle(Geom2d_Line) line = new Geom2d_Line(gp_Pnt2d(0, 0), dir);
        Handle(Adaptor3d_CurveOnSurface) onCyl =
            new Adaptor3d_CurveOnSurface(new Geom2dAdaptor_Curve(line, 0, T), new GeomAdaptor_Surface(refCyl));
        Approx_Curve3d approx(onCyl, 1e-8 * std::max(1.0, r), GeomAbs_C2, 4000, 9);
        if (!approx.IsDone() || !approx.HasResult())
            return {};
        const Handle(Geom_BSplineCurve) ref = approx.Curve();
        const gp_Pnt O = f.Location();
        const gp_Vec X(f.XDirection()), Y(f.YDirection()), Z(f.Direction());
        // Each corner's helix: the reference's poles scaled out from the axis and lifted (exact for a B-spline).
        std::vector<Handle(Geom_BSplineCurve)> helix(n);
        for (size_t j = 0; j < n; ++j) {
            const double s = (r + pts[j].first) / r, h = pts[j].second;
            Handle(Geom_BSplineCurve) c = Handle(Geom_BSplineCurve)::DownCast(ref->Copy());
            for (int i = 1; i <= c->NbPoles(); ++i) {
                const gp_Vec p(O, c->Pole(i));
                c->SetPole(i, O.Translated(X * (p.Dot(X) * s) + Y * (p.Dot(Y) * s) + Z * (p.Dot(Z) + h)));
            }
            helix[j] = c;
        }
        const double tol = 1e-6;
        BRep_Builder B;
        // Corners: where each corner's helix is at each station (on its curve, so the edges end on them).
        std::vector<std::vector<TopoDS_Vertex>> V(n, std::vector<TopoDS_Vertex>(N + 1));
        for (size_t j = 0; j < n; ++j)
            for (size_t k = 0; k <= N; ++k)
                B.MakeVertex(V[j][k], helix[j]->Value(ts[k]), tol);
        // Along each corner's helix, a half turn an edge.
        std::vector<std::vector<TopoDS_Edge>> E(n, std::vector<TopoDS_Edge>(N));
        for (size_t j = 0; j < n; ++j)
            for (size_t k = 0; k < N; ++k) {
                E[j][k] = BRepBuilderAPI_MakeEdge(Handle(Geom_Curve)(helix[j]), V[j][k], V[j][k + 1], ts[k], ts[k + 1]).Edge();
                B.UpdateEdge(E[j][k], tol);
            }
        // Across, from corner j to j + 1 at station k (made as wanted).
        std::map<std::pair<size_t, size_t>, TopoDS_Edge> across;
        const auto acrossEdge = [&](size_t j, size_t k) {
            auto it = across.find({j, k});
            if (it != across.end())
                return it->second;
            const size_t j2 = (j + 1) % n;
            const gp_Pnt a = BRep_Tool::Pnt(V[j][k]), b = BRep_Tool::Pnt(V[j2][k]);
            Handle(Geom_Line) l = new Geom_Line(a, gp_Dir(gp_Vec(a, b)));
            TopoDS_Edge e = BRepBuilderAPI_MakeEdge(Handle(Geom_Curve)(l), V[j][k], V[j2][k], 0, a.Distance(b)).Edge();
            B.UpdateEdge(e, tol);
            across[{j, k}] = e;
            return e;
        };
        // A face from its loop (each edge with its pcurve on the surface already), the loop turned if it went round the
        // wrong way for the surface.
        std::vector<TopoDS_Face> faces;
        const auto addFace = [&](const Handle(Geom_Surface)& surf, const std::vector<TopoDS_Edge>& loop) {
            TopoDS_Wire w;
            B.MakeWire(w);
            for (const TopoDS_Edge& e : loop)
                B.Add(w, e);
            w.Closed(true);
            TopoDS_Face face;
            B.MakeFace(face, surf, tol);
            B.Add(face, w);
            BRepTopAdaptor_FClass2d cls(face, 1e-9);
            if (cls.PerformInfinitePoint() == TopAbs_IN) {
                B.MakeFace(face, surf, tol);
                B.Add(face, w.Reversed());
            }
            faces.push_back(face);
        };
        for (size_t j = 0; j < n; ++j) {
            const size_t j2 = (j + 1) % n;
            const double ra = r + pts[j].first, ha = pts[j].second, rb = r + pts[j2].first, hb = pts[j2].second;
            const double len = std::hypot(rb - ra, hb - ha);
            if (std::abs(rb - ra) < 1e-12) {
                // On the cylinder: half a turn a face, each on its own surface, its pcurves within a turn of 0.
                for (size_t k = 0; k < N; ++k) {
                    Handle(Geom_CylindricalSurface) cyl = new Geom_CylindricalSurface(f, ra);
                    const double m = 2 * kPi * std::floor(std::min(theta(ts[k]), theta(ts[k + 1])) / (2 * kPi) + 1e-9);
                    B.UpdateEdge(E[j][k], new Geom2d_Line(gp_Pnt2d(-m, ha), dir), cyl, TopLoc_Location(), tol);
                    B.UpdateEdge(E[j2][k], new Geom2d_Line(gp_Pnt2d(-m, hb), dir), cyl, TopLoc_Location(), tol);
                    const gp_Dir2d up(0, hb > ha ? 1 : -1);
                    const TopoDS_Edge a0 = acrossEdge(j, k), a1 = acrossEdge(j, k + 1);
                    B.UpdateEdge(a0, new Geom2d_Line(gp_Pnt2d(theta(ts[k]) - m, ha + height(ts[k])), up), cyl, TopLoc_Location(), tol);
                    B.UpdateEdge(a1, new Geom2d_Line(gp_Pnt2d(theta(ts[k + 1]) - m, ha + height(ts[k + 1])), up), cyl, TopLoc_Location(), tol);
                    addFace(cyl, {E[j][k], a1, TopoDS::Edge(E[j2][k].Reversed()), TopoDS::Edge(a0.Reversed())});
                }
                continue;
            }
            // Ruled between the two corners' helices: u the helices' parameter, v along the section's side.
            const Handle(Geom_BSplineCurve)& ca = helix[j];
            const Handle(Geom_BSplineCurve)& cb = helix[j2];
            TColgp_Array2OfPnt poles(1, ca->NbPoles(), 1, 2);
            for (int i = 1; i <= ca->NbPoles(); ++i) {
                poles(i, 1) = ca->Pole(i);
                poles(i, 2) = cb->Pole(i);
            }
            TColStd_Array1OfReal uk(1, ca->NbKnots()), vk(1, 2);
            TColStd_Array1OfInteger um(1, ca->NbKnots()), vm(1, 2);
            ca->Knots(uk);
            ca->Multiplicities(um);
            vk(1) = 0;
            vk(2) = len;
            vm(1) = vm(2) = 2;
            Handle(Geom_BSplineSurface) wall = new Geom_BSplineSurface(poles, uk, vk, um, vm, ca->Degree(), 1);
            const auto pcurves = [&](const Handle(Geom_Surface)& s, size_t k0, size_t k1) {
                for (size_t k = k0; k < k1; ++k) {
                    B.UpdateEdge(E[j][k], new Geom2d_Line(gp_Pnt2d(0, 0), gp_Dir2d(1, 0)), s, TopLoc_Location(), tol);
                    B.UpdateEdge(E[j2][k], new Geom2d_Line(gp_Pnt2d(0, len), gp_Dir2d(1, 0)), s, TopLoc_Location(), tol);
                }
                for (size_t k : {k0, k1})
                    B.UpdateEdge(acrossEdge(j, k), new Geom2d_Line(gp_Pnt2d(ts[k], 0), gp_Dir2d(0, 1)), s, TopLoc_Location(), tol);
                std::vector<TopoDS_Edge> loop;
                for (size_t k = k0; k < k1; ++k)
                    loop.push_back(E[j][k]);
                loop.push_back(acrossEdge(j, k1));
                for (size_t k = k1; k-- > k0;)
                    loop.push_back(TopoDS::Edge(E[j2][k].Reversed()));
                loop.push_back(TopoDS::Edge(acrossEdge(j, k0).Reversed()));
                addFace(s, loop);
            };
            if (wholeWalls) {
                pcurves(wall, 0, N);
            } else {
                for (size_t k = 0; k < N; ++k) {
                    Handle(Geom_BSplineSurface) piece = Handle(Geom_BSplineSurface)::DownCast(wall->Copy());
                    piece->Segment(ts[k], ts[k + 1], 0, len);
                    pcurves(piece, k, k + 1);
                }
            }
        }
        // The ends: flat, the section where it starts and stops.
        for (const size_t k : {size_t(0), N}) {
            std::vector<TopoDS_Edge> loop;
            for (size_t j = 0; j < n; ++j)
                loop.push_back(acrossEdge(j, k));
            BRepBuilderAPI_MakeWire mw;
            for (const TopoDS_Edge& e : loop)
                mw.Add(e);
            if (!mw.IsDone())
                return {};
            const gp_Pnt a = BRep_Tool::Pnt(V[0][k]), b = BRep_Tool::Pnt(V[1][k]), c = BRep_Tool::Pnt(V[2][k]);
            const gp_Vec nrm = gp_Vec(a, b).Crossed(gp_Vec(a, c));
            BRepBuilderAPI_MakeFace mf(gp_Pln(a, gp_Dir(nrm)), mw.Wire(), true);
            if (!mf.IsDone())
                return {};
            TopTools_ListOfShape onPlane;
            for (TopExp_Explorer ex(mf.Face(), TopAbs_EDGE); ex.More(); ex.Next())
                onPlane.Append(ex.Current());
            BRepLib::BuildPCurveForEdgesOnPlane(onPlane, mf.Face());
            faces.push_back(mf.Face());
        }
        TopoDS_Shell shell;
        B.MakeShell(shell);
        for (const TopoDS_Face& face : faces)
            B.Add(shell, face);
        BRepLib::SameParameter(shell, tol);
        ShapeFix_Shell fix(shell);
        fix.FixFaceOrientation(shell);
        shell = fix.Shell();
        shell.Closed(true);
        TopoDS_Solid solid;
        B.MakeSolid(solid);
        B.Add(solid, shell);
        BRepLib::OrientClosedSolid(solid);
        if (!BRepCheck_Analyzer(solid).IsValid())
            return {};
        // Its volume is known: the section's area times the path its centroid takes round the axis (the moment of the
        // section about the axis, times the angle).
        double moment = 0;
        for (size_t j = 0; j < n; ++j) {
            const auto& [r0, h0] = pts[j];
            const auto& [r1, h1] = pts[(j + 1) % n];
            moment += ((r + r0) * h1 - (r + r1) * h0) * ((r + r0) + (r + r1)) / 6;
        }
        const double want = std::abs(moment) * 2 * kPi * turns;
        GProp_GProps vp;
        BRepGProp::VolumeProperties(solid, vp, 1e-9);
        if (std::abs(vp.Mass() - want) > 1e-6 * want)
            return {};
        return solid;
    } catch (const Standard_Failure&) {
        return {};
    }
}

// Coil sections (Fusion's): "circular" (a round bar, square to the helix), "square", "triangle_external" (its point outwards)
// and "triangle_internal" (inwards), these three in the plane through the axis (as a thread's), `section` across: the
// square's side, the triangle's (equilateral: its base along the axis). "section_position": "center" (on the diameter),
// "inside" (its outer edge on it) or "outside" (its inner edge on it).
TopoDS_Shape coilShape(BuildContext& ctx, const Json& d, const gp_Ax3& f0)
{
    const gp_Ax3 f(f0.Location(), f0.Direction(), f0.XDirection());   // (right-handed, as the helix is made)
    const double dia = positive(ctx, d, "diameter"), section = positive(ctx, d, "section");
    double pitch = 0, turns = 0;
    helixSize(ctx, d, pitch, turns);
    const double taper = taperOf(ctx, d);
    const std::string shape = stringOr(d, "section_shape", "circular"), position = stringOr(d, "section_position", "center");
    if (shape != "circular" && shape != "square" && shape != "triangle_external" && shape != "triangle_internal")
        throw FeatureError("'section_shape': circular, square, triangle_external or triangle_internal (got '" + shape + "')");
    if (position != "center" && position != "inside" && position != "outside")
        throw FeatureError("'section_position': center, inside or outside (got '" + position + "')");
    if (section >= pitch)
        throw FeatureError("the section is thicker than the pitch: its turns would run into each other");
    // Its reach across (from the axis outwards), and its middle's offset from the diameter.
    const double across = shape == "circular" || shape == "square" ? section : section * std::sqrt(3.0) / 2;
    const double rho0 = position == "inside" ? -across / 2 : position == "outside" ? across / 2 : 0.0;
    const double r = dia / 2;
    if (r + rho0 - across / 2 <= 1e-9)
        throw FeatureError("the section is thicker than the coil's diameter");
    const double height = pitch * turns;
    if (r + rho0 - across / 2 - height * std::tan(taper) <= 1e-9)
        throw FeatureError("the taper brings the coil to its axis before its top");
    const bool left = d.value("left_handed", false);
    if (shape == "circular") {
        const double rc = r + rho0;
        const TopoDS_Wire spine = helixWire(f, rc, pitch, turns, left, taper);
        const gp_Pnt start = f.Location().Translated(gp_Vec(f.XDirection()) * rc);
        gp_Vec tangent = gp_Vec(f.YDirection()) * (left ? -2 * kPi * rc : 2 * kPi * rc) + gp_Vec(f.Direction()) * pitch;
        if (std::abs(taper) > 0)
            tangent += gp_Vec(f.XDirection()) * (-pitch * std::tan(taper));
        tangent.Normalize();
        const TopoDS_Edge circle = BRepBuilderAPI_MakeEdge(gp_Circ(gp_Ax2(start, gp_Dir(tangent), f.XDirection()), section / 2)).Edge();
        const TopoDS_Wire profile = BRepBuilderAPI_MakeWire(circle).Wire();
        BRepOffsetAPI_MakePipeShell pipe(spine);
        pipe.SetMode(gp_Dir(f.Direction()));   // (the section stays square to the axis: the helix doesn't twist it)
        pipe.Add(profile);
        pipe.SetTransitionMode(BRepBuilderAPI_RoundCorner);
        pipe.Build();
        pipe.MakeSolid();
        if (!pipe.IsDone())
            throw FeatureError("the coil couldn't be swept");
        return pipe.Shape();
    }
    // A polygon in the plane through the axis and the helix's start, (out from the diameter, up the axis).
    const double s = section, t = across;
    std::vector<std::pair<double, double>> pts;
    if (shape == "square")
        pts = {{rho0 - s / 2, -s / 2}, {rho0 + s / 2, -s / 2}, {rho0 + s / 2, s / 2}, {rho0 - s / 2, s / 2}};
    else if (shape == "triangle_external")
        pts = {{rho0 - t / 2, -s / 2}, {rho0 + t / 2, 0}, {rho0 - t / 2, s / 2}};
    else
        pts = {{rho0 + t / 2, -s / 2}, {rho0 + t / 2, s / 2}, {rho0 - t / 2, 0}};
    // ("exact", set for coils made since: built face by face. One made before keeps the sweep's faces, which what follows
    // it refers to.)
    if (std::abs(taper) < 1e-12 && d.value("exact", false)) {
        const TopoDS_Shape exact = screwedPolygon(f, r, pitch, turns, left, pts);
        if (!exact.IsNull())
            return exact;
    }
    BRepBuilderAPI_MakePolygon poly;
    for (const auto& [rho, h] : pts)
        poly.Add(f.Location().Translated(gp_Vec(f.XDirection()) * (r + rho) + gp_Vec(f.Direction()) * h));
    poly.Close();
    const TopoDS_Wire spine = helixWire(f, r, pitch, turns, left, taper, 1e-7);
    BRepOffsetAPI_MakePipeShell pipe(spine);
    pipe.SetMode(gp_Dir(f.Direction()));   // (a screw motion about the axis: the section stays in a plane through it)
    pipe.SetTolerance(1e-6, 1e-6, 1e-3);   // (its flat faces' edges within a micron of the true screw)
    TopoDS_Vertex v0, v1;
    TopExp::Vertices(spine, v0, v1);
    pipe.Add(poly.Wire(), v0, false, false);
    pipe.SetTransitionMode(BRepBuilderAPI_RoundCorner);
    pipe.Build();
    if (!pipe.IsDone() || !pipe.MakeSolid())
        throw FeatureError("the coil couldn't be swept");
    return pipe.Shape();
}

// ---- Helix: an exact helical curve, a path to sweep along.
//
// Helix {"plane": <plane> (default "XY"), "center": [x, y] | "axis": <axis> (instead: about it, from its point),
//        "diameter", "pitch" + "revolutions" | "height" (any two of the three), "left_handed"?, "taper"? (an angle: the
//        radius shrinks going up; negative grows), "start_angle"? (where it starts round the axis, from the plane's x)}
// Its curve, {"sketch": <helix>, "curve": "helix"}, is a sketch curve wherever one is taken (a sweep's path, a pipe's,
// a pattern's): half a turn an edge, exact on its cylinder or cone (3D curves fitted within 1e-7 mm). A sweep along it
// keeps the profile turned with the helix about its axis (Sweep.cpp).
void buildHelix(BuildContext& ctx)
{
    const Json& d = ctx.feature.data;
    gp_Ax3 f;
    if (d.contains("axis") && !d["axis"].is_null()) {
        const gp_Ax1 ax = ctx.axis(d["axis"], "axis");
        // x: square to the axis, towards the world's X (else Y).
        gp_Vec x(1, 0, 0);
        x -= gp_Vec(ax.Direction()) * x.Dot(gp_Vec(ax.Direction()));
        if (x.Magnitude() < 1e-6) {
            x = gp_Vec(0, 1, 0);
            x -= gp_Vec(ax.Direction()) * x.Dot(gp_Vec(ax.Direction()));
        }
        f = gp_Ax3(ax.Location(), ax.Direction(), gp_Dir(x));
    } else {
        f = framed(ctx, d);
        f = gp_Ax3(f.Location(), f.Direction(), f.XDirection());
    }
    if (d.contains("start_angle") && !d["start_angle"].is_null())
        f.Rotate(gp_Ax1(f.Location(), f.Direction()), ctx.angle(d["start_angle"]));
    const double dia = positive(ctx, d, "diameter");
    double pitch = 0, turns = 0;
    helixSize(ctx, d, pitch, turns);
    const double taper = taperOf(ctx, d);
    if (dia / 2 - pitch * turns * std::tan(taper) <= 1e-9)
        throw FeatureError("the taper brings the helix to its axis before its top");
    TopoDS_Wire w;
    try {
        w = helixWire(f, dia / 2, pitch, turns, d.value("left_handed", false), taper, 1e-7);
    } catch (const Standard_Failure& e) {
        throw FeatureError(std::string("the helix failed in the kernel: ") + (e.GetMessageString() ? e.GetMessageString() : "no reason given"));
    }
    auto g = std::make_shared<SketchGeometry>();
    g->featureId = ctx.feature.id;
    g->frame = f;
    for (BRepTools_WireExplorer ex(w); ex.More(); ex.Next()) {
        g->edges.push_back(ex.Current());
        g->edgeCurves.push_back("helix");
    }
    ctx.state.sketches[ctx.feature.id] = g;
}

TopoDS_Shape pipeShape(BuildContext& ctx, const Json& d)
{
    const double dia = positive(ctx, d, "diameter");
    const double wall = d.contains("wall") ? ctx.length(d["wall"]) : 0.0;
    if (wall < 0 || wall * 2 >= dia)
        throw FeatureError("the wall is thicker than half the pipe's diameter");
    BRepBuilderAPI_MakeWire mw;
    const Json& path = required(d, "path");
    if (!path.is_array() || path.empty())
        throw FeatureError("'path': the curves it follows");
    for (const Json& r : path)
        for (const TopoDS_Edge& e : edgesOf(ctx, r, "path"))
            mw.Add(e);
    if (!mw.IsDone())
        throw FeatureError("the path's curves don't join end to end");
    const TopoDS_Wire spine = mw.Wire();
    // The section at the path's start, square to it.
    BRepAdaptor_Curve first(TopoDS::Edge(TopExp_Explorer(spine, TopAbs_EDGE).Current()));
    gp_Pnt at;
    gp_Vec along;
    first.D1(first.FirstParameter(), at, along);
    if (TopExp_Explorer(spine, TopAbs_EDGE).Current().Orientation() == TopAbs_REVERSED) {
        first.D1(first.LastParameter(), at, along);
        along.Reverse();
    }
    auto sweepCircle = [&](double diameter) {
        const TopoDS_Edge c = BRepBuilderAPI_MakeEdge(gp_Circ(gp_Ax2(at, gp_Dir(along)), diameter / 2)).Edge();
        BRepOffsetAPI_MakePipeShell pipe(spine);
        pipe.Add(BRepBuilderAPI_MakeWire(c).Wire());
        pipe.SetTransitionMode(BRepBuilderAPI_RoundCorner);
        pipe.Build();
        pipe.MakeSolid();
        if (!pipe.IsDone())
            throw FeatureError("the pipe couldn't be swept along that path");
        return pipe.Shape();
    };
    TopoDS_Shape outer = sweepCircle(dia);
    if (wall > 1e-9)
        outer = boolean(BoolOp::Cut, outer, sweepCircle(dia - 2 * wall));
    return outer;
}

void buildPrimitive(BuildContext& ctx)
{
    const Json& d = ctx.feature.data;
    const std::string kind = required(d, "kind").get<std::string>();
    TopoDS_Shape s;
    try {
        if (kind == "pipe") {
            s = pipeShape(ctx, d);
        } else {
            const gp_Ax3 f = framed(ctx, d);
            const gp_Ax2 ax(f.Location(), f.Direction(), f.XDirection());
            if (kind == "box") {
                const double l = positive(ctx, d, "length"), w = positive(ctx, d, "width"), h = positive(ctx, d, "height");
                const gp_Pnt corner = f.Location().Translated(gp_Vec(f.XDirection()) * (-l / 2) + gp_Vec(f.YDirection()) * (-w / 2));
                s = BRepPrimAPI_MakeBox(gp_Ax2(corner, f.Direction(), f.XDirection()), l, w, h).Shape();
            } else if (kind == "cylinder") {
                s = BRepPrimAPI_MakeCylinder(ax, positive(ctx, d, "diameter") / 2, positive(ctx, d, "height")).Shape();
            } else if (kind == "sphere") {
                s = BRepPrimAPI_MakeSphere(ax, positive(ctx, d, "diameter") / 2).Shape();
            } else if (kind == "torus") {
                const double ring = positive(ctx, d, "diameter"), section = positive(ctx, d, "section");
                if (section >= ring)
                    throw FeatureError("the section is as thick as the ring: there'd be no hole");
                s = BRepPrimAPI_MakeTorus(ax, ring / 2, section / 2).Shape();
            } else if (kind == "coil") {
                s = coilShape(ctx, d, f);
            } else {
                throw FeatureError("'kind': box, cylinder, sphere, torus, coil or pipe (got '" + kind + "')");
            }
        }
    } catch (const Standard_Failure& e) {
        throw FeatureError(std::string("the ") + kind + " failed in the kernel: " + (e.GetMessageString() ? e.GetMessageString() : "no reason given"));
    }
    applyTool(ctx, {s, nullptr}, stringOr(d, "op", "new"), d);
}

// ---- Emboss

void buildEmboss(BuildContext& ctx)
{
    const Json& d = ctx.feature.data;
    const double depth = ctx.length(required(d, "depth"));
    if (!(depth > 1e-9))
        throw FeatureError("'depth' must be above zero");
    const bool sink = stringOr(d, "mode", "emboss") == "deboss";
    const SketchGeometry& sk = sketchFor(ctx, required(d, "profiles"));
    const std::vector<const Profile*> profiles = chooseProfiles(ctx, sk, required(d, "profiles"));
    if (profiles.empty())
        throw FeatureError("'profiles': nothing picked");
    const auto hits = ctx.resolve(required(d, "face"), "face");
    if (hits.empty() || hits[0].topo.empty())
        throw FeatureError("'face': the face to emboss on");
    const Body& body = *hits[0].body;
    const TopoDS_Shape face = body.topology()->faces(hits[0].topo[0] + 1);
    // A slab of the face's own shape, then only what the profiles' prism covers of it. Which way a face thickens
    // depends on how it runs, so it's tried and looked at: raised means clear of the body, sunk means in it. (A slab
    // can also come out inside-out, which to a boolean is everything except the slab.)
    // Which side a slab is on: a point inside the face stepped a little off it either way; the step inside the slab, tested
    // against the body, says in or out (a boolean of slab and body costs ~100 ms on a big part; it's the fallback).
    const TopoDS_Face& tf = TopoDS::Face(face);
    std::optional<std::pair<gp_Pnt, gp_Vec>> probe;
    {
        BRepAdaptor_Surface su(tf);
        const double u0 = su.FirstUParameter(), u1 = su.LastUParameter(), v0 = su.FirstVParameter(), v1 = su.LastVParameter();
        const double tol = BRep_Tool::Tolerance(tf);
        for (int i = 0; i < 9 && !probe && std::isfinite(u1 - u0) && std::isfinite(v1 - v0); ++i)
            for (int j = 0; j < 9 && !probe; ++j) {
                const double fu = i == 0 ? 0.5 : (i - 0.5) / 8, fv = j == 0 ? 0.5 : (j - 0.5) / 8;   // the middle, then a grid
                const gp_Pnt2d uv(u0 + fu * (u1 - u0), v0 + fv * (v1 - v0));
                BRepClass_FaceClassifier fc(tf, uv, tol);
                if (fc.State() != TopAbs_IN)
                    continue;
                gp_Pnt p;
                gp_Vec du, dv;
                su.D1(uv.X(), uv.Y(), p, du, dv);
                const gp_Vec n = du.Crossed(dv);
                if (n.Magnitude() > 1e-12)
                    probe = std::make_pair(p, n.Normalized());
            }
    }
    auto inside = [](const TopoDS_Shape& s, const gp_Pnt& p) { return BRepClass3d_SolidClassifier(s, p, 1e-7).State() == TopAbs_IN; };
    TopoDS_Shape slab;
    for (const double sign : {1.0, -1.0}) {
        BRepOffsetAPI_MakeThickSolid thick;
        thick.MakeThickSolidBySimple(face, sign * depth);
        if (!thick.IsDone())
            continue;
        TopoDS_Shape s = thick.Shape();
        if (volumeOf(s) < 0)
            s.Reverse();
        std::optional<bool> quick;
        if (probe) {
            const double step = std::max(depth * 0.05, 1e-5);   // (a thin wall's far side isn't reached)
            const gp_Pnt a = probe->first.Translated(probe->second * step), b = probe->first.Translated(probe->second * -step);
            const bool ia = inside(s, a), ib = inside(s, b);
            if (ia != ib)
                quick = inside(body.shape, ia ? a : b);
        }
        bool inBody;
        if (quick) {
            inBody = *quick;
        } else {
            BRepAlgoAPI_Common overlap(s, body.shape);
            const double shared = overlap.IsDone() && !overlap.HasErrors() ? std::abs(volumeOf(overlap.Shape())) : 0;
            inBody = shared > std::abs(volumeOf(s)) * 0.5;
        }
        if (inBody == sink) {
            slab = s;
            break;
        }
    }
    if (slab.IsNull())
        throw FeatureError("the face can't be thickened that far (too deep for its curvature?)");
    Bnd_Box box;
    BRepBndLib::Add(body.shape, box);
    const double reach = std::sqrt(box.SquareExtent()) * 2 + depth * 4;
    // Out from the sketch along its normal (a round face would otherwise be marked front and back alike); if nothing's
    // that way, the other. flip asks for the other first. The profiles' prisms (regions apart: they don't overlap) as one
    // compound, met with the slab once.
    const double first = d.value("flip", false) ? -1.0 : 1.0;
    std::vector<TopoDS_Shape> cut;
    for (const double side : {first, -first}) {
        const gp_Vec along = gp_Vec(sk.frame.Direction()) * (side * reach);
        BRep_Builder bb;
        TopoDS_Compound prisms;
        bb.MakeCompound(prisms);
        for (const Profile* p : profiles)
            bb.Add(prisms, BRepPrimAPI_MakePrism(p->face, along).Shape());
        BRepAlgoAPI_Common common(slab, prisms);
        if (!common.IsDone() || common.HasErrors())
            throw FeatureError("the emboss failed in the kernel");
        for (const TopoDS_Solid& piece : solidsOf(common.Shape()))
            cut.push_back(piece);
        if (!cut.empty())
            break;
    }
    if (cut.empty())
        throw FeatureError("the profiles don't reach the face along the sketch's normal");
    const NamedShape tool{fuseAll(cut), nullptr};
    Json opts = d;
    opts["bodies"] = Json::array({body.id});
    applyTool(ctx, tool, sink ? "cut" : "join", opts);
}

// ---- Align

// A reference as a plane, an axis or a point, whichever it is.
struct Aligned {
    enum Kind { Plane, Axis, Point } kind = Point;
    gp_Ax3 plane;
    gp_Ax1 axis;
    gp_Pnt point;
};
Aligned alignOf(BuildContext& ctx, const Json& r, const std::string& field)
{
    Aligned a;
    try {
        a.plane = ctx.plane(r, field);
        a.kind = Aligned::Plane;
        return a;
    } catch (const FeatureError&) {
    }
    try {
        a.axis = ctx.axis(r, field);
        a.kind = Aligned::Axis;
        return a;
    } catch (const FeatureError&) {
    }
    a.point = ctx.point(r, field);
    a.kind = Aligned::Point;
    return a;
}

// The turn taking one direction to another.
gp_Trsf turnBetween(const gp_Dir& from, const gp_Dir& to, const gp_Pnt& about)
{
    gp_Trsf t;
    const double angle = from.Angle(to);
    if (angle < 1e-12)
        return t;
    gp_Dir axis;
    if (std::abs(angle - kPi) < 1e-9) {
        // Opposite: any axis across them will do.
        axis = std::abs(from.X()) < 0.9 ? gp_Dir(gp_Vec(from).Crossed(gp_Vec(1, 0, 0))) : gp_Dir(gp_Vec(from).Crossed(gp_Vec(0, 1, 0)));
    } else {
        axis = gp_Dir(gp_Vec(from).Crossed(gp_Vec(to)));
    }
    t.SetRotation(gp_Ax1(about, axis), angle);
    return t;
}

void buildAlign(BuildContext& ctx)
{
    const Json& d = ctx.feature.data;
    const Aligned from = alignOf(ctx, required(d, "from"), "from");
    const Aligned to = alignOf(ctx, required(d, "to"), "to");
    if (from.kind != to.kind)
        throw FeatureError("'from' and 'to' must be the same kind of thing: two faces, two axes or two points");
    const bool flip = d.value("flip", false);
    gp_Trsf t;
    if (from.kind == Aligned::Plane) {
        // Planar faces meet face to face unless flipped (Fusion's).
        const gp_Dir target = flip ? to.plane.Direction() : to.plane.Direction().Reversed();
        const gp_Pnt o = from.plane.Location();
        const gp_Trsf turn = turnBetween(from.plane.Direction(), target, o);
        const gp_Pnt there = to.plane.Location();
        // Slide along the target's normal only as far as needed? No: centre on centre, as picking the faces asks.
        gp_Trsf slide;
        slide.SetTranslation(gp_Vec(o, there));
        t = slide * turn;
    } else if (from.kind == Aligned::Axis) {
        const gp_Dir target = flip ? to.axis.Direction().Reversed() : to.axis.Direction();
        const gp_Pnt o = from.axis.Location();
        const gp_Trsf turn = turnBetween(from.axis.Direction(), target, o);
        // The nearest place on the target axis, so a body doesn't jump along it.
        const gp_Vec v(to.axis.Location(), o);
        const gp_Pnt on = to.axis.Location().Translated(gp_Vec(to.axis.Direction()) * v.Dot(gp_Vec(to.axis.Direction())));
        gp_Trsf slide;
        slide.SetTranslation(gp_Vec(o, on));
        t = slide * turn;
    } else {
        t.SetTranslation(gp_Vec(from.point, to.point));
    }
    const bool copy = d.value("copy", false);
    std::vector<Body> bodies;
    for (const Body* b : participants(ctx, d))
        bodies.push_back(*b);
    for (const Body& b : bodies) {
        const TopoDS_Shape movedShape = cc::kernel::isMeshShape(b.shape) ? cc::kernel::transformMeshShape(b.shape, gp_GTrsf(t))
                                                                         : BRepBuilderAPI_Transform(b.shape, t, true).Shape();
        if (copy)
            ctx.addBody(movedShape);
        else
            ctx.setBody(b, {movedShape, nullptr});
    }
}

// ---- Silhouette split

// The points of a body's outline seen along `dir`. Across a curved face, where the surface's own normal (the mesh's,
// which are exact at its vertices) turns edge-on, found between the vertices rather than at them, so a coarse mesh
// doesn't make a sphere's equator zigzag. At a sharp edge, where the faces either side of it face opposite ways.
std::vector<gp_Pnt> outlinePoints(const TopoDS_Shape& shape, const gp_Dir& dir)
{
    cc::kernel::TessellationParams params;
    params.parallel = true;
    const cc::kernel::MeshData m = cc::kernel::tessellateCopy(shape, params);
    std::vector<gp_Pnt> out;
    const gp_Vec d(dir);
    auto along = [&](uint32_t i) {
        const auto& v = m.vertices[i];
        return v.nx * d.X() + v.ny * d.Y() + v.nz * d.Z();
    };
    auto position = [&](uint32_t i) {
        const auto& v = m.vertices[i];
        return gp_Pnt(v.px, v.py, v.pz);
    };
    constexpr double kEdgeOn = 1e-6;
    const size_t nt = m.indices.size() / 3;
    for (size_t t = 0; t < nt; ++t)
        for (int k = 0; k < 3; ++k) {
            const uint32_t a = m.indices[t * 3 + size_t(k)], b = m.indices[t * 3 + size_t((k + 1) % 3)];
            const double fa = along(a), fb = along(b);
            if ((fa > kEdgeOn && fb < -kEdgeOn) || (fa < -kEdgeOn && fb > kEdgeOn)) {
                const double s = fa / (fa - fb);
                const gp_Pnt pa = position(a), pb = position(b);
                out.emplace_back(pa.X() + (pb.X() - pa.X()) * s, pa.Y() + (pb.Y() - pa.Y()) * s, pa.Z() + (pb.Z() - pa.Z()) * s);
            }
        }
    // Sharp edges: triangles of different faces, sharing an edge, facing opposite ways.
    std::map<std::array<float, 3>, int> ids;
    std::vector<int> vid(m.vertices.size());
    std::vector<gp_Pnt> pts;
    for (size_t i = 0; i < m.vertices.size(); ++i) {
        const auto& v = m.vertices[i];
        const std::array<float, 3> key{v.px, v.py, v.pz};
        const auto [it, fresh] = ids.emplace(key, int(pts.size()));
        if (fresh)
            pts.emplace_back(v.px, v.py, v.pz);
        vid[i] = it->second;
    }
    std::map<std::pair<int, int>, std::vector<std::pair<int, double>>> edges;   // welded edge -> (face, facing)
    for (size_t f = 0; f < m.faces.size(); ++f) {
        const auto& range = m.faces[f];
        for (uint32_t t = 0; t + 2 < range.indexCount; t += 3) {
            const uint32_t i0 = m.indices[range.firstIndex + t], i1 = m.indices[range.firstIndex + t + 1], i2 = m.indices[range.firstIndex + t + 2];
            const double facing = (along(i0) + along(i1) + along(i2)) / 3;
            const int a = vid[i0], b = vid[i1], c = vid[i2];
            for (const auto& e : {std::make_pair(a, b), std::make_pair(b, c), std::make_pair(c, a)})
                if (e.first != e.second)
                    edges[{std::min(e.first, e.second), std::max(e.first, e.second)}].push_back({int(f), facing});
        }
    }
    for (const auto& [e, sides] : edges)
        if (sides.size() == 2 && sides[0].first != sides[1].first && sides[0].second * sides[1].second < -1e-12) {
            out.push_back(pts[size_t(e.first)]);
            out.push_back(pts[size_t(e.second)]);
        }
    return out;
}

// The flat plane its outline lies in, seen along `dir`. A round body's is exact (a sphere's equator, a cylinder's
// two sides); a shape whose outline isn't flat gets the plane nearest it, and is told so. The tool is that plane, not
// the outline swept along `dir`: a sweep is tangent to the body all round, which no boolean can cut along.
void buildSilhouetteSplit(BuildContext& ctx)
{
    const Json& d = ctx.feature.data;
    const gp_Dir dir = ctx.direction(required(d, "direction"), "direction");
    std::vector<Body> bodies;
    for (const Body* b : participants(ctx, d))
        bodies.push_back(*b);
    for (const Body& b : bodies) {
        const std::vector<gp_Pnt> pts = outlinePoints(b.shape, dir);
        if (pts.size() < 3) {
            ctx.warn("there's no outline to cut along from that direction");
            continue;
        }
        gp_XYZ sum(0, 0, 0);
        for (const gp_Pnt& p : pts)
            sum += p.XYZ();
        const gp_Pnt centre(sum / double(pts.size()));
        // Square to `dir` when the outline is, which is the usual thing: how far its points stray from that plane.
        double stray = 0;
        for (const gp_Pnt& p : pts)
            stray = std::max(stray, std::abs(gp_Vec(centre, p).Dot(gp_Vec(dir))));
        Bnd_Box box;
        BRepBndLib::Add(b.shape, box);
        const double size = std::sqrt(box.SquareExtent());
        if (stray > size * 0.02)
            ctx.warn("this outline isn't flat: the cut is the flat plane nearest it");
        const TopoDS_Face tool = BRepBuilderAPI_MakeFace(gp_Pln(centre, dir), -size * 2, size * 2, -size * 2, size * 2).Face();
        TopTools_ListOfShape args, tools;
        args.Append(b.shape);
        tools.Append(tool);
        BRepAlgoAPI_Splitter split;
        split.SetArguments(args);
        split.SetTools(tools);
        split.Build();
        if (!split.IsDone() || split.HasErrors())
            throw FeatureError("the silhouette split failed in the kernel");
        if (solidsOf(split.Shape()).size() < 2) {
            ctx.warn("the outline didn't divide the body");
            continue;
        }
        replaceWithSolids(ctx, b, {split.Shape(), nullptr}, "silhouette split", true);
    }
}

std::vector<std::string> featureIds(const Json& d)
{
    std::vector<std::string> out;
    if (d.contains("plane") && d["plane"].is_string()) {
        const std::string p = d["plane"].get<std::string>();
        if (p != "XY" && p != "XZ" && p != "YZ")
            out.push_back(p);
    }
    if (d.contains("profiles") && d["profiles"].contains("sketch"))
        out.push_back(d["profiles"]["sketch"].get<std::string>());
    if (d.contains("path") && d["path"].is_array())
        for (const Json& p : d["path"])
            if (p.is_object() && p.contains("sketch"))
                out.push_back(p["sketch"].get<std::string>());
    if (d.contains("axis") && d["axis"].is_string()) {
        const std::string a = d["axis"].get<std::string>();
        if (a != "X" && a != "Y" && a != "Z")
            out.push_back(a);
    } else if (d.contains("axis") && d["axis"].is_object() && d["axis"].contains("sketch") && d["axis"]["sketch"].is_string()) {
        out.push_back(d["axis"]["sketch"].get<std::string>());
    }
    return out;
}

FeatureType typed(const char* type, const char* prefix, void (*build)(BuildContext&), std::vector<DimensionField> dims, std::vector<std::string> needed)
{
    FeatureType t;
    t.type = type;
    t.namePrefix = prefix;
    t.dimensions = std::move(dims);
    t.build = build;
    t.validate = [needed, type = std::string(type)](const Json& d, const Definition&) {
        if (!d.is_object())
            throw FeatureError(type + " data must be an object");
        for (const auto& k : needed)
            if (!d.contains(k))
                throw FeatureError("missing '" + k + "'");
    };
    t.references = featureIds;
    const auto dimsCopy = t.dimensions;
    t.expressions = [dimsCopy](Json& d, const FeatureType::ExprVisitor& visit) {
        for (const auto& dim : dimsCopy)
            if (d.contains(dim.key) && !d[dim.key].is_null())
                visit(d[dim.key], dim.unit);
        if (d.contains("center") && d["center"].is_array())
            for (Json& v : d["center"])
                visit(v, UnitKind::Length);
    };
    return t;
}

} // namespace

TopoDS_Wire helixWire(const gp_Ax3& frame, double radius, double pitch, double turns, bool leftHanded, double taper, double tolerance)
{
    const gp_Ax3 f(frame.Location(), frame.Direction(), frame.XDirection());
    // (u is an angle on the surface: a turn is 2 pi of it and one pitch of height; on a cone, v runs along its side.)
    Handle(Geom_Surface) surface;
    gp_Vec2d step;
    if (std::abs(taper) < 1e-12) {
        surface = new Geom_CylindricalSurface(f, radius);
        step = gp_Vec2d(leftHanded ? -2 * kPi : 2 * kPi, pitch);
    } else {
        surface = new Geom_ConicalSurface(f, -taper, radius);
        step = gp_Vec2d(leftHanded ? -2 * kPi : 2 * kPi, pitch / std::cos(taper));
    }
    const double perTurn = step.Magnitude(), length2d = perTurn * turns;
    Handle(Geom2d_Line) line = new Geom2d_Line(gp_Pnt2d(0, 0), gp_Dir2d(step));
    // Half a turn an edge: one long helix swept slows down far faster than its length (10 turns took 5 s, 3 a fifth of one): the
    // sweep fits a surface to the whole spine. Pieces keep it in step with the turns (10 in 1.4 s, 20 in 2.7).
    BRepBuilderAPI_MakeWire wire;
    for (double from = 0; from < length2d - 1e-9;) {
        const double to = std::min(length2d, from + perTurn / 2);
        TopoDS_Edge piece = BRepBuilderAPI_MakeEdge(line, surface, from, to).Edge();
        if (tolerance < 1e-5)
            BRepLib::BuildCurves3d(piece, tolerance, GeomAbs_C2, 14, 64);
        else
            BRepLib::BuildCurves3d(piece);
        wire.Add(piece);
        from = to;
    }
    if (!wire.IsDone())
        throw FeatureError("the helix couldn't be made");
    return wire.Wire();
}

FeatureType makeHelixType()
{
    FeatureType t = typed("helix", "Helix", buildHelix,
                          {{"diameter", UnitKind::Length}, {"pitch", UnitKind::Length}, {"revolutions", UnitKind::Unitless},
                           {"height", UnitKind::Length}, {"taper", UnitKind::Angle}, {"start_angle", UnitKind::Angle}},
                          {"diameter"});
    return t;
}

FeatureType makePrimitiveType()
{
    return typed("primitive", "Primitive", buildPrimitive,
                 {{"length", UnitKind::Length}, {"width", UnitKind::Length}, {"height", UnitKind::Length}, {"diameter", UnitKind::Length},
                  {"section", UnitKind::Length}, {"pitch", UnitKind::Length}, {"revolutions", UnitKind::Unitless}, {"wall", UnitKind::Length},
                  {"taper", UnitKind::Angle}},
                 {"kind"});
}
FeatureType makeEmbossType()
{
    return typed("emboss", "Emboss", buildEmboss, {{"depth", UnitKind::Length}}, {"profiles", "face", "depth"});
}
FeatureType makeAlignType()
{
    return typed("align", "Align", buildAlign, {}, {"bodies", "from", "to"});
}
FeatureType makeSilhouetteSplitType()
{
    return typed("silhouette_split", "Silhouette Split", buildSilhouetteSplit, {}, {"direction"});
}

} // namespace cc::doc::features
