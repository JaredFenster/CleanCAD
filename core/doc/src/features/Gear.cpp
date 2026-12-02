// Gears, made whole (Fusion's Spur Gear script, SolidWorks Toolbox's gears): involute spur, helical and internal gears.
//
// Gear {"teeth": <n>, "module": <length> (a helical gear's normal module), "width": <length>,
//       "pressure_angle"?: <angle> (20 deg; a helical gear's normal one), "helix_angle"?: <angle> (0: spur),
//       "kind"?: "spur" | "helical" | "internal", "profile_shift"?: x (in modules), "backlash"?: <length>,
//       "root_fillet"?: <length> (default 0.38 module, ISO 53's), "bore"?: <length>,
//       "rim"?: <length> (an internal gear's outside diameter; default its root diameter + 6 modules),
//       "plane"?: <plane> ("XY"), "center"?: [x, y], "rotation"?: <angle> (about its axis: tooth 0 on the plane's x, turned by it),
//       "left_handed"?: bool, "herringbone"?: bool (two halves of opposite hand), "op"?: new | join | cut | intersect | component,
//       "mesh_with"?: <a gear feature>, "mesh_angle"?: <angle>, "root"?: "fillet" | "trochoid", "tip_reduction"?: k (modules),
//       "tip_shortening"?: bool (with mesh_with: k worked out for the pair)}
//
// The flanks are involutes of the base circle: B-splines interpolating the true involute by its roll angle, within 1e-8 mm.
// Below the base circle (and over the first 0.05 rad of roll above it, where an involute's curvature runs to infinity and no
// contact ever reaches) a straight line carries the flank on, tangent to it, down to a round fillet tangent to it and to the
// root circle. An internal gear's fillets are at its root (outside), its tips sharp.
// Sizes (transverse: m_t = m / cos(beta), alpha_t = atan(tan(alpha) / cos(beta))): pitch d = z m_t, base d cos(alpha_t); tip
// d + 2 m (1 + x), root d - 2 m (1.25 - x) (internal: tip d - 2 m (1 + x), root d + 2 m (1.25 - x): its x thickens its teeth and
// moves its circles inwards, towards its tips, as an external gear's moves them out); the tooth's arc at the pitch circle
// pi m_t / 2 + 2 x m tan(alpha_t) - backlash / 2 (backlash: a pair's play at the pitch circle, half from each gear).
// A helical gear is the transverse profile screwed along its axis (swept along a helix with the section's frame held to the
// axis: a rigid screw motion, its volume area x width), a right-handed one turning anticlockwise as it rises; a herringbone's
// first half is mirrored onto its second.
// mesh_with: placed and turned to mesh with that gear (itself placed by its own mesh_with, if it has one), mesh_angle the
// direction from its centre to this one's, in its plane. Its module, pressure angle and helix angle are always the other's, its plane
// too unless given; the hand is its opposite (two external gears) or the same (with an internal gear) unless given. The centre
// distance is the working one for the two profile shifts (inv alpha_w = inv alpha_t +- 2 tan(alpha) (x1 + x2) / (z2 +- z1)); the
// turn puts a space of this gear where a tooth of the other is on the line of centres, turned as the other is turned (by the
// ratio). Both are taken to be in the same coordinates (one component, or components placed where they were made).
// root "trochoid" (an external gear): the root as a rack cuts it (generatedRoot): its tip round (root_fillet, 0.38 m) and
// flank sweep trochoids through the gear and the root is what's left; under 17 teeth (20 deg) the rack reaches past the
// interference point and the trochoids cut into the involute near the base circle (undercut), meeting it in a corner.
// Tip shortening (shifted pairs, ISO 21771): tip_reduction k takes the tip circle in by k m (internal: out); a mesh_with gear
// with tip_shortening works k out for its pair, k = (x1 + x2) - (a' - a) / m (internal: -(x1 + x2) - (a' - a) / m), so the tips
// keep the 0.25 m clearance; d.gear_pair gives the first gear the same k.
// Faces are named for what they are: "<fid>:gear/t<k>.<part><side>" (k the tooth (an internal gear's: the space), part tip |
// flank | base | fillet | root, side + | -; a herringbone's a | b half after), "<fid>:gear/bore", ".../start", ".../end",
// ".../rim": a joint on the bore stays on it as the teeth change.
// record.details["gear"]: {"pitch_diameter", "base_diameter", "tip_diameter", "root_diameter", "tooth_thickness" (transverse
// arc at the pitch circle), "module_transverse", "pressure_angle_transverse" (deg), "teeth", "rotation" (deg), "left_handed",
// "lead"?, "root_fillet" (as used), "center_distance"?, "center"?, "ratio"? (this gear's turn for the other's: -z1 / z2, + inside)}.

#include "Common.h"

#include "cc/doc/Definition.h"

#include <BRepAdaptor_Surface.hxx>
#include <BRepAlgoAPI_Cut.hxx>
#include <BRepAlgoAPI_Fuse.hxx>
#include <BRepBuilderAPI_MakeEdge.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepBuilderAPI_MakeWire.hxx>
#include <BRepBuilderAPI_Sewing.hxx>
#include <BRepBuilderAPI_Transform.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepGProp.hxx>
#include <BRepLib.hxx>
#include <BRepOffsetAPI_MakePipeShell.hxx>
#include <BRepPrimAPI_MakeCylinder.hxx>
#include <BRepPrimAPI_MakePrism.hxx>
#include <BRepTools.hxx>
#include <BRep_Builder.hxx>
#include <BRep_Tool.hxx>
#include <GCE2d_MakeArcOfCircle.hxx>
#include <GProp_GProps.hxx>
#include <Geom2dAPI_Interpolate.hxx>
#include <Geom2dAPI_ProjectPointOnCurve.hxx>
#include <Geom2d_BSplineCurve.hxx>
#include <Geom2d_Circle.hxx>
#include <Geom2d_Line.hxx>
#include <Geom2d_TrimmedCurve.hxx>
#include <Geom_Plane.hxx>
#include <ShapeFix_Shape.hxx>
#include <Standard_Failure.hxx>
#include <TColStd_HArray1OfReal.hxx>
#include <TColgp_HArray1OfPnt2d.hxx>
#include <TopExp.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Face.hxx>
#include <TopoDS_Shell.hxx>
#include <TopoDS_Solid.hxx>
#include <gp_Ax2d.hxx>
#include <gp_Circ.hxx>
#include <gp_Pln.hxx>

#include <cmath>
#include <functional>
#include <limits>
#include <map>

namespace cc::doc::features {

namespace {

constexpr double kPi = 3.14159265358979323846;

double inv(double a)
{
    return std::tan(a) - a;
}

// The angle whose involute function is v (Newton).
double invInverse(double v)
{
    double a = std::cbrt(3 * v) * 0.95 + 1e-9;
    for (int i = 0; i < 80; ++i) {
        const double t = std::tan(a), f = t - a - v, df = t * t;
        if (df < 1e-300)
            break;
        const double step = f / df;
        a = std::max(1e-6, a - step);
        if (std::abs(step) < 1e-15)
            break;
    }
    return a;
}

const Json* present(const Json& d, const char* key)
{
    return d.contains(key) && !d[key].is_null() ? &d[key] : nullptr;
}

// What a gear is, all worked out (transverse sizes, mm and radians).
struct GearSpec {
    int z = 0;
    double mn = 0, alphaN = 0, beta = 0, x = 0, backlash = 0, rootFillet = 0, bore = 0, rim = 0, width = 0, rotation = 0;
    double tipReduction = 0;   // k (in modules): the tip circle taken in by k m, a shifted pair's tip clearance kept
    bool internal = false, left = false, herringbone = false, handGiven = false, trochoid = false;
    gp_Ax3 frame;   // its centre and axis; x where tooth 0 points before `rotation`
    double mt = 0, alphaT = 0, r = 0, rb = 0, ra = 0, rf = 0, thickness = 0;
    void derive()
    {
        mt = mn / std::cos(beta);
        alphaT = std::atan(std::tan(alphaN) / std::cos(beta));
        r = z * mt / 2;
        rb = r * std::cos(alphaT);
        if (internal) {
            ra = r - mn * (1 + x);
            rf = r + mn * (1.25 - x);
        } else {
            ra = r + mn * (1 + x);
            rf = r - mn * (1.25 - x);
        }
        thickness = kPi * mt / 2 + 2 * x * mn * std::tan(alphaT) - backlash / 2;
        if (tipReduction > 0)
            ra += (internal ? 1 : -1) * tipReduction * mn;
    }
};

gp_Ax3 planeFrame(BuildContext& ctx, const Json& planeRef, const Json* center)
{
    gp_Ax3 f = planeRef.is_null() ? gp_Ax3(gp::XOY()) : ctx.plane(planeRef, "plane");
    f = gp_Ax3(f.Location(), f.Direction(), f.XDirection());   // (right-handed: angles anticlockwise about its normal)
    if (center) {
        if (!center->is_array() || center->size() < 2)
            throw FeatureError("'center' must be [x, y] on the plane");
        f.SetLocation(f.Location().Translated(gp_Vec(f.XDirection()) * ctx.length((*center)[0]) +
                                              gp_Vec(f.YDirection()) * ctx.length((*center)[1])));
    }
    return f;
}

// A gear's own fields; `inherit` (the gear it meshes with) gives the module, pressure angle, helix angle and plane its own
// data doesn't.
GearSpec readOwn(BuildContext& ctx, const Json& d, const Json* inherit)
{
    GearSpec g;
    // (a gear meshing with another takes these three from it, whatever its own data says: they must be the same)
    const auto pick = [&](const char* key) -> const Json* { return inherit ? present(*inherit, key) : present(d, key); };
    const Json* teeth = present(d, "teeth");
    if (!teeth)
        throw FeatureError("'teeth': how many");
    const double zf = ctx.number(*teeth);
    g.z = int(std::lround(zf));
    if (std::abs(zf - g.z) > 1e-6 || g.z < 4)
        throw FeatureError("'teeth' must be a whole number, 4 or more");
    const Json* module = pick("module");
    if (!module)
        throw FeatureError("'module': the tooth size (pitch diameter / teeth)");
    g.mn = ctx.length(*module);
    if (!(g.mn > 1e-6))
        throw FeatureError("'module' must be above zero");
    g.alphaN = pick("pressure_angle") ? ctx.angle(*pick("pressure_angle")) : 20.0 * kPi / 180;
    if (!(g.alphaN > 5 * kPi / 180 && g.alphaN < 40 * kPi / 180))
        throw FeatureError("'pressure_angle' must be between 5 and 40 degrees");
    const double helix = pick("helix_angle") ? ctx.angle(*pick("helix_angle")) : 0.0;
    if (std::abs(helix) >= 60 * kPi / 180)
        throw FeatureError("'helix_angle' must be less than 60 degrees");
    g.beta = std::abs(helix);
    const std::string kind = stringOr(d, "kind", "spur");
    if (kind != "spur" && kind != "helical" && kind != "internal")
        throw FeatureError("'kind': spur, helical or internal (got '" + kind + "')");
    g.internal = kind == "internal";
    if (kind == "helical" && g.beta < 1e-9)
        throw FeatureError("a helical gear needs a 'helix_angle'");
    // The hand: left_handed, a negative helix angle of its own the other way about.
    g.handGiven = d.contains("left_handed") && d["left_handed"].is_boolean();
    const bool ownNegative = !inherit && present(d, "helix_angle") && helix < 0;
    g.left = (g.handGiven && d["left_handed"].get<bool>()) != ownNegative;
    if (ownNegative)
        g.handGiven = true;
    g.herringbone = present(d, "herringbone") && d["herringbone"].is_boolean() && d["herringbone"].get<bool>();
    if (g.herringbone && g.beta < 1e-9)
        throw FeatureError("a herringbone gear needs a 'helix_angle'");
    g.x = present(d, "profile_shift") ? ctx.number(d["profile_shift"]) : 0.0;
    if (std::abs(g.x) > 1.5)
        throw FeatureError("'profile_shift' must be within 1.5 either way");
    g.backlash = present(d, "backlash") ? ctx.length(d["backlash"]) : 0.0;
    if (g.backlash < 0 || g.backlash > g.mn)
        throw FeatureError("'backlash' must be between 0 and one module");
    g.width = ctx.length(required(d, "width"));
    if (!(g.width > 1e-6))
        throw FeatureError("'width' must be above zero");
    g.rootFillet = present(d, "root_fillet") ? ctx.length(d["root_fillet"]) : 0.38 * g.mn;
    if (g.rootFillet < 0)
        throw FeatureError("'root_fillet' can't be below zero");
    g.bore = present(d, "bore") ? ctx.length(d["bore"]) : 0.0;
    if (g.bore < 0)
        throw FeatureError("'bore' can't be below zero");
    g.rotation = present(d, "rotation") ? ctx.angle(d["rotation"]) : 0.0;
    g.tipReduction = present(d, "tip_reduction") ? ctx.number(d["tip_reduction"]) : 0.0;
    if (g.tipReduction < 0 || g.tipReduction > 1)
        throw FeatureError("'tip_reduction' must be between 0 and 1 module");
    {
        const std::string root = stringOr(d, "root", "fillet");
        if (root != "fillet" && root != "trochoid")
            throw FeatureError("'root': fillet or trochoid (got '" + root + "')");
        g.trochoid = root == "trochoid";
    }
    g.derive();
    g.rim = present(d, "rim") ? ctx.length(d["rim"]) : 2 * g.rf + 6 * g.mn;
    const Json* plane = present(d, "plane") ? present(d, "plane") : inherit ? present(*inherit, "plane") : nullptr;
    g.frame = planeFrame(ctx, plane ? *plane : Json(), present(d, "center"));
    return g;
}

// Where a gear stands and how it's turned: its own data, or placed by the gear it meshes with (recursively).
GearSpec placeGear(BuildContext& ctx, const std::string& fid, const Json& d, int depth, Json* details, bool warn)
{
    const Json* with = present(d, "mesh_with");
    if (!with || !with->is_string() || with->get<std::string>().empty())
        return readOwn(ctx, d, nullptr);
    if (depth > 64)
        throw FeatureError("'mesh_with': the gears are placed by each other round in a circle");
    const FeaturePtr of = ctx.def.feature(with->get<std::string>());
    if (!of || of->type != "gear")
        throw FeatureError("'mesh_with': no gear " + with->dump());
    if (of->id == fid)
        throw FeatureError("'mesh_with': a gear can't mesh with itself");
    const GearSpec mate = placeGear(ctx, of->id, of->data, depth + 1, nullptr, false);
    GearSpec g = readOwn(ctx, d, &of->data);
    g.frame = mate.frame;   // (its plane; the centre below)
    if (g.internal && mate.internal)
        throw FeatureError("two internal gears can't mesh");
    if (std::abs(g.mn - mate.mn) > 1e-9 || std::abs(g.alphaN - mate.alphaN) > 1e-12 || std::abs(g.beta - mate.beta) > 1e-12)
        throw FeatureError("'mesh_with': gears that mesh need the same module, pressure angle and helix angle");
    const bool internalPair = g.internal || mate.internal;
    if (!g.handGiven)
        g.left = internalPair ? mate.left : !mate.left;
    else if (warn && g.beta > 1e-9 && (g.left == mate.left) != internalPair)
        ctx.warn(internalPair ? "an internal gear and its pinion need the same hand: these won't mesh"
                              : "two external helical gears need opposite hands: these won't mesh");
    const double phi = present(d, "mesh_angle") ? ctx.angle(d["mesh_angle"]) : 0.0;
    double a = 0, gammaOther = 0, gammaThis = 0;
    if (!internalPair) {
        const double iw = inv(g.alphaT) + 2 * std::tan(g.alphaN) * (g.x + mate.x) / (g.z + mate.z);
        a = (g.r + mate.r) * std::cos(g.alphaT) / std::cos(invInverse(iw));
        gammaOther = phi;
        gammaThis = phi + kPi;
    } else {
        const GearSpec& ring = g.internal ? g : mate;
        const GearSpec& pinion = g.internal ? mate : g;
        if (ring.z <= pinion.z)
            throw FeatureError("an internal gear needs more teeth than the pinion inside it");
        const double iw = inv(g.alphaT) - 2 * std::tan(g.alphaN) * (pinion.x + ring.x) / (ring.z - pinion.z);
        if (iw <= 0)
            throw FeatureError("these profile shifts leave the pair no working pressure angle");
        a = (ring.r - pinion.r) * std::cos(g.alphaT) / std::cos(invInverse(iw));
        // The contact is on the far side of the pinion from the ring's centre.
        gammaOther = gammaThis = g.internal ? phi + kPi : phi;
    }
    const gp_Ax3& mf = mate.frame;
    g.frame.SetLocation(mf.Location().Translated(gp_Vec(mf.XDirection()) * (a * std::cos(phi)) + gp_Vec(mf.YDirection()) * (a * std::sin(phi))));
    // The other turned u from a tooth on the line of centres: this one turned u z_o / z the other way (the same way inside).
    const double u = mate.rotation - gammaOther, ratio = double(mate.z) / g.z;
    g.rotation = gammaThis + kPi / g.z + (internalPair ? u * ratio : -u * ratio) + g.rotation;
    // Tip shortening (ISO 21771): shifted, the pair's centres move apart by less than the shifts take the tips out, so the tips
    // come k m nearer the other's root; taken in by k (both gears: the other gets it as tip_reduction, d.gear_pair sees to it).
    if (present(d, "tip_shortening") && d["tip_shortening"].is_boolean() && d["tip_shortening"].get<bool>()) {
        const double k = internalPair ? -(g.x + mate.x) - (a - std::abs((g.internal ? g.r - mate.r : mate.r - g.r))) / g.mn
                                      : (g.x + mate.x) - (a - (g.r + mate.r)) / g.mn;
        g.tipReduction = std::max(0.0, k);
        g.derive();
    }
    if (details) {
        (*details)["center_distance"] = a;
        const gp_Pnt c = g.frame.Location();
        (*details)["center"] = Json::array({c.X(), c.Y(), c.Z()});
        (*details)["ratio"] = internalPair ? ratio : -ratio;
    }
    return g;
}

// ---- The profile

// A piece of the outline in the gear's plane (2D, the gear's centre at the origin).
struct Piece {
    Handle(Geom2d_Curve) curve;
    double u0 = 0, u1 = 0;
    std::string part;   // flank | base | fillet
};

// One lobe of an outline shaped as an external gear's (an external gear's tooth, or an internal gear's tooth space as the hole
// it leaves), centred on +x, between the circles rLo and rHi.
struct Lobe {
    int z = 0;
    double rb = 0, thetaB = 0, t0 = 0.05, rLo = 0, rHi = 0;
    double filletLo = 0, filletHi = 0;   // concave at rLo (an external gear's root) | convex at rHi (an internal gear's)
    // Generated root (an external gear's, root "trochoid"): cut by a rack rolling on the pitch circle r, its tip round rho on a
    // tooth e2 half wide at the rolling line (the gear's space), its tip wTip from that line (-the dedendum), alpha its angle.
    bool trochoid = false;
    double r = 0, alpha = 0, e2 = 0, wTip = 0, rho = 0;
    std::vector<std::string>* warnings = nullptr;

    // The "+" flank, by q: q >= 0 the involute at roll t0 + q; q < 0 the straight line on from its start, inwards, -q long.
    // n: its normal into the space beside the lobe.
    void at(double q, gp_Pnt2d& p, gp_Vec2d& n) const
    {
        const double t = q >= 0 ? t0 + q : t0;
        const double phi = thetaB - t;
        p = gp_Pnt2d(rb * (std::cos(phi) - t * std::sin(phi)), rb * (std::sin(phi) + t * std::cos(phi)));
        n = gp_Vec2d(-std::sin(phi), std::cos(phi));
        if (q < 0)
            p.Translate(gp_Vec2d(std::cos(phi), std::sin(phi)) * q);
    }
    double radius(double q) const
    {
        gp_Pnt2d p;
        gp_Vec2d n;
        at(q, p, n);
        return p.XY().Modulus();
    }
    double qHi() const { return std::sqrt(std::max(0.0, (rHi / rb) * (rHi / rb) - 1)) - t0; }
    double qMin() const { return -radius(0); }
    static double solve(const std::function<double(double)>& f, double a, double b)
    {
        double fa = f(a);
        for (int i = 0; i < 200 && std::abs(b - a) > 1e-15 * std::max(1.0, std::abs(b)); ++i) {
            const double m = (a + b) / 2, fm = f(m);
            if ((fm < 0) == (fa < 0)) {
                a = m;
                fa = fm;
            } else {
                b = m;
            }
        }
        return (a + b) / 2;
    }
    double qAtRadius(double rr) const
    {
        const double lo = qMin(), hi = qHi() + 1;
        if (radius(lo) > rr || radius(hi) < rr)
            throw FeatureError("the teeth don't reach the gear's circles (too few teeth for this profile shift?)");
        return solve([&](double q) { return radius(q) - rr; }, lo, hi);
    }

    struct Corner {
        double q = 0;   // where the flank leaves the corner
        gp_Pnt2d onFlank, onCircle, mid;
        bool round = false;
        double angle = 0;    // onCircle's polar angle
        double fillet = 0;   // its radius as used
    };
    // The corner at rHi (hi: a convex fillet, centred inside the lobe) or rLo (a concave one, centred in the space). `limit`:
    // the polar angle onCircle mustn't pass (the lobe's middle at rHi, the space's at rLo).
    Corner corner(bool hi, double fillet, double limit) const
    {
        Corner c;
        const double rr = hi ? rHi : rLo;
        const double qCross = qAtRadius(rr);
        const auto sharp = [&] {
            c = Corner();
            c.q = qCross;
            gp_Vec2d n;
            at(c.q, c.onFlank, n);
            c.onCircle = c.mid = c.onFlank;
            c.angle = std::atan2(c.onFlank.Y(), c.onFlank.X());
        };
        if (fillet <= 1e-9) {
            sharp();
            return c;
        }
        const auto tryFillet = [&](double rho, Corner& out) {
            const double s = hi ? -1.0 : 1.0, want = hi ? rr - rho : rr + rho;
            const auto g = [&](double q) {
                gp_Pnt2d p;
                gp_Vec2d n;
                at(q, p, n);
                return (p.XY() + n.XY() * (s * rho)).Modulus() - want;
            };
            const double a = qCross, b = hi ? qAtRadius(rLo) : qHi();
            if ((g(a) < 0) == (g(b) < 0))
                return false;
            out.q = solve(g, std::min(a, b), std::max(a, b));
            gp_Vec2d n;
            at(out.q, out.onFlank, n);
            const gp_XY centre = out.onFlank.XY() + n.XY() * (s * rho);
            out.onCircle = gp_Pnt2d(centre * (rr / centre.Modulus()));
            out.angle = std::atan2(out.onCircle.Y(), out.onCircle.X());
            const gp_XY m = (out.onFlank.XY() - centre) + (out.onCircle.XY() - centre);
            if (m.Modulus() < 1e-12)
                return false;
            out.mid = gp_Pnt2d(centre + m.Normalized() * rho);
            out.round = true;
            out.fillet = rho;
            return hi ? out.angle > limit : out.angle < limit;
        };
        if (tryFillet(fillet, c))
            return c;
        // Too big for the room: the largest that fits (said), a hair under it so a root arc stays between two.
        double lo = 0, top = fillet;
        bool found = false;
        for (int i = 0; i < 60; ++i) {
            const double m = (lo + top) / 2;
            Corner t;
            if (tryFillet(m, t)) {
                lo = m;
                found = true;
            } else {
                top = m;
            }
        }
        if (!found || lo < 1e-6 || !tryFillet(lo * 0.999, c)) {
            sharp();
            if (warnings)
                warnings->push_back("the root fillet doesn't fit between the teeth: the root is left sharp");
            return c;
        }
        if (warnings) {
            char buf[200];
            std::snprintf(buf, sizeof buf, "the root fillet was made %.4g mm, the most that fits between the teeth (%.4g asked for)",
                          c.fillet, fillet);
            warnings->push_back(buf);
        }
        return c;
    }
};

// The involute from roll ta to tb, a B-spline interpolating it (by roll) within 1e-8 mm.
Handle(Geom2d_BSplineCurve) involuteCurve(const Lobe& L, double ta, double tb)
{
    const auto P = [&](double t) {
        const double phi = L.thetaB - t;
        return gp_Pnt2d(L.rb * (std::cos(phi) - t * std::sin(phi)), L.rb * (std::sin(phi) + t * std::cos(phi)));
    };
    const auto D = [&](double t) {
        const double phi = L.thetaB - t;
        return gp_Vec2d(L.rb * t * std::cos(phi), L.rb * t * std::sin(phi));
    };
    const double tol = 1e-8 * std::max(1.0, L.rHi);
    Handle(Geom2d_BSplineCurve) best;
    for (int n = 6; n <= 1536; n *= 2) {
        Handle(TColgp_HArray1OfPnt2d) pts = new TColgp_HArray1OfPnt2d(1, n + 1);
        Handle(TColStd_HArray1OfReal) par = new TColStd_HArray1OfReal(1, n + 1);
        for (int i = 0; i <= n; ++i) {
            const double t = ta + (tb - ta) * i / n;
            pts->SetValue(i + 1, P(t));
            par->SetValue(i + 1, t);
        }
        Geom2dAPI_Interpolate ip(pts, par, false, 1e-12);
        ip.Load(D(ta), D(tb), Standard_False);   // (the derivatives as they are, by roll: not rescaled)
        ip.Perform();
        if (!ip.IsDone())
            continue;
        best = ip.Curve();
        double worst = 0;
        for (int i = 0; i < n; ++i)
            for (const double f : {0.25, 0.5, 0.75}) {
                const double t = ta + (tb - ta) * (i + f) / n;
                worst = std::max(worst, best->Value(t).Distance(P(t)));
            }
        if (worst < tol)
            break;
    }
    if (best.IsNull())
        throw FeatureError("the involute couldn't be fitted");
    return best;
}

Handle(Geom2d_Curve) arc3(const gp_Pnt2d& a, const gp_Pnt2d& m, const gp_Pnt2d& b)
{
    GCE2d_MakeArcOfCircle mk(a, m, b);
    if (!mk.IsDone())
        throw FeatureError("a fillet of the gear's profile couldn't be made");
    return Handle(Geom2d_Curve)(mk.Value());
}

Handle(Geom2d_Curve) circleArc(double radius, double a0, double a1)
{
    Handle(Geom2d_Circle) c = new Geom2d_Circle(gp_Ax2d(gp_Pnt2d(0, 0), gp_Dir2d(1, 0)), radius);
    return new Geom2d_TrimmedCurve(c, a0, a1);
}

// A lobe's "+" half from rLo up to rHi, and the angles at which the rLo and rHi circles take over.
struct Half {
    std::vector<Piece> pieces;
    double angleLo = 0, angleHi = 0, fillet = 0;
    Json root;   // a generated root's facts: {"join_radius", "undercut", "fit", "tool_tip_radius", "points"}
};

// A hobbed gear's root, as the rack cuts it (root "trochoid"): the rack rolls on the pitch circle; each point of its tooth (the
// tip round, then the flank up to the gear's tip) sweeps a trochoid through the gear, and the root is what's left: at each
// radius the least angle any of them reaches, or the involute's where the flank generates it (from the radius the flank's
// last point makes, r_b and up when the rack reaches past the interference point: undercut, the trochoids then cutting into
// the involute and meeting it in a corner). The points sampled finely (600 on the round, 1500 on the flank: the envelope
// between them within ~1e-6 mm), the root's boundary taken at 81 radii from the root circle (closer near it) to where the
// involute takes over, and a B-spline through them. In the lobe's frame: "+" flank, the space at pi / z.
Handle(Geom2d_Curve) generatedRoot(const Lobe& L, double& angleLo, double& tJoin, Json& info)
{
    const double r = L.r, a = L.alpha, ta = std::tan(a), ca = std::cos(a), sa = std::sin(a), rb = L.rb;
    double rho = L.rho;
    const double rhoMax = (L.e2 + L.wTip * ta) / (1 / ca - ta);
    if (rhoMax <= 1e-9)
        throw FeatureError("the rack that cuts this gear would be pointed at its tip: less profile shift or backlash, or a fillet root");
    if (rho > rhoMax * 0.999) {
        if (L.warnings) {
            char buf[200];
            std::snprintf(buf, sizeof buf, "the cutter's tip round was made %.4g mm, the most its tooth has room for (%.4g asked for)",
                          rhoMax * 0.999, rho);
            L.warnings->push_back(buf);
        }
        rho = rhoMax * 0.999;
    }
    const double wc = L.wTip + rho, uc = L.e2 + wc * ta - rho / ca, wT = wc - rho * sa;
    std::vector<std::pair<double, double>> tool;   // (u, w)
    const int nRound = 600, nFlank = 1500;
    for (int i = 0; i <= nRound; ++i) {
        const double b = (kPi / 2 - a) * i / nRound;
        tool.emplace_back(uc + rho * std::sin(b), wc - rho * std::cos(b));
    }
    const double wTop = L.rHi - r;
    for (int i = 1; i <= nFlank; ++i) {
        const double w = wT + (wTop - wT) * i / nFlank;
        tool.emplace_back(L.e2 + w * ta, w);
    }
    const double delta = kPi / L.z - kPi / 2;
    const auto toolMin = [&](double rr) {
        double best = std::numeric_limits<double>::infinity();
        for (const auto& [u, w] : tool) {
            const double base = r + w;
            if (rr < base - 1e-12)
                continue;
            const double s = std::sqrt(std::max(0.0, rr * rr - base * base));
            for (const double X : {s, -s}) {
                const double phi = (u - X) / r;
                best = std::min(best, std::atan2(base, X) - phi + delta);
            }
        }
        return best;
    };
    const double v = r * sa + wT / sa;   // where the flank's last point meets the line of action (negative: past the interference point)
    const bool undercut = v < 0;
    const double rInvStart = undercut ? rb : std::hypot(rb, v);
    const auto thetaInv = [&](double rr) { return L.thetaB - inv(std::acos(std::min(1.0, rb / rr))); };
    const auto boundary = [&](double rr) {
        double t = toolMin(rr);
        if (rr >= rInvStart)
            t = std::min(t, thetaInv(rr));
        return t;
    };
    const double rStart = rb * std::sqrt(1 + L.t0 * L.t0);
    double rJ = std::max(rInvStart, rStart);
    if (undercut) {
        // The highest radius where a trochoid still cuts into the involute.
        const int n = 400;
        double lastCut = -1;
        for (int i = 0; i <= n; ++i) {
            const double rr = rb + (L.rHi - rb) * i / n;
            if (toolMin(rr) < thetaInv(rr) - 1e-10)
                lastCut = rr;
        }
        if (lastCut > 0) {
            double lo = lastCut, hi = std::min(L.rHi, lastCut + (L.rHi - rb) / n);
            for (int i = 0; i < 60; ++i) {
                const double m = (lo + hi) / 2;
                (toolMin(m) < thetaInv(m) - 1e-10 ? lo : hi) = m;
            }
            rJ = std::max(hi, rStart);
        }
    }
    if (rJ >= L.rHi - 1e-6)
        throw FeatureError("the teeth are undercut right up to their tips: more teeth or a positive profile shift");
    const int N = 80;
    Handle(TColgp_HArray1OfPnt2d) pts = new TColgp_HArray1OfPnt2d(1, N + 1);
    angleLo = kPi / 2 - uc / r + delta;
    for (int k = 0; k <= N; ++k) {
        const double rr = L.rLo + (rJ - L.rLo) * double(k) * k / (double(N) * N);
        const double t = k == 0 ? angleLo : k == N ? thetaInv(rJ) : boundary(rr);
        pts->SetValue(k + 1, gp_Pnt2d(rr * std::cos(t), rr * std::sin(t)));
    }
    Geom2dAPI_Interpolate ip(pts, false, 1e-12);
    ip.Perform();
    if (!ip.IsDone())
        throw FeatureError("the generated root couldn't be fitted");
    Handle(Geom2d_BSplineCurve) c = ip.Curve();
    // How far the curve strays from the boundary between the points it passes through.
    double worst = 0;
    for (int k = 0; k < N; ++k) {
        const double f = (k + 0.5) / N, rr = L.rLo + (rJ - L.rLo) * f * f, t = boundary(rr);
        Geom2dAPI_ProjectPointOnCurve pr(gp_Pnt2d(rr * std::cos(t), rr * std::sin(t)), c);
        if (pr.NbPoints() > 0)
            worst = std::max(worst, pr.LowerDistance());
    }
    tJoin = std::sqrt(std::max(0.0, (rJ / rb) * (rJ / rb) - 1));
    info = {{"join_radius", rJ}, {"undercut", undercut}, {"fit", worst}, {"tool_tip_radius", rho}, {"involute_from", rInvStart}};
    return c;
}

Half lobeHalf(const Lobe& L)
{
    const double pitch = 2 * kPi / L.z;
    Half h;
    if (L.trochoid) {
        const Lobe::Corner hi = L.corner(true, 0.0, 0.0);
        double angleLo = 0, tJoin = 0;
        Handle(Geom2d_Curve) root = generatedRoot(L, angleLo, tJoin, h.root);
        h.angleLo = angleLo;
        h.angleHi = hi.angle;
        h.fillet = h.root.value("tool_tip_radius", 0.0);
        if (h.angleHi <= 1e-9)
            throw FeatureError("the teeth are pointed: their flanks meet inside the tip circle (a smaller profile shift?)");
        if (h.angleLo >= pitch / 2 - 1e-12)
            throw FeatureError("the teeth run into each other at the root (more teeth, or a larger profile shift?)");
        const double tb = L.t0 + hi.q;
        if (tb <= tJoin + 1e-9)
            throw FeatureError("the teeth are undercut right up to their tips: more teeth or a positive profile shift");
        h.pieces.push_back({root, root->FirstParameter(), root->LastParameter(), "fillet"});
        h.pieces.push_back({involuteCurve(L, tJoin, tb), tJoin, tb, "flank"});
        return h;
    }
    const Lobe::Corner lo = L.corner(false, L.filletLo, pitch / 2);
    const Lobe::Corner hi = L.corner(true, L.filletHi, 0.0);
    h.fillet = std::max(lo.fillet, hi.fillet);
    if (hi.q <= lo.q + 1e-12)
        throw FeatureError("the teeth come to a point before their tips: fewer teeth, a smaller profile shift or less backlash");
    h.angleLo = lo.angle;
    h.angleHi = hi.angle;
    if (h.angleHi <= 1e-9)
        throw FeatureError("the teeth are pointed: their flanks meet inside the tip circle (a smaller profile shift?)");
    if (h.angleLo >= pitch / 2 - 1e-12)
        throw FeatureError("the teeth run into each other at the root (more teeth, or a larger profile shift?)");
    if (lo.round)
        h.pieces.push_back({arc3(lo.onCircle, lo.mid, lo.onFlank), 0, 0, "fillet"});
    if (lo.q < -1e-12) {
        gp_Pnt2d a, b;
        gp_Vec2d n;
        L.at(lo.q, a, n);
        L.at(std::min(hi.q, 0.0), b, n);
        if (a.Distance(b) > 1e-9)
            h.pieces.push_back({new Geom2d_Line(a, gp_Dir2d(gp_Vec2d(a, b))), 0, a.Distance(b), "base"});
    }
    if (hi.q > 1e-12) {
        const double ta = L.t0 + std::max(0.0, lo.q), tb = L.t0 + hi.q;
        h.pieces.push_back({involuteCurve(L, ta, tb), ta, tb, "flank"});
    }
    if (hi.round)
        h.pieces.push_back({arc3(hi.onFlank, hi.mid, hi.onCircle), 0, 0, "fillet"});
    for (Piece& p : h.pieces)
        if (p.u0 == 0 && p.u1 == 0) {   // (the arcs: trimmed curves, their own range)
            p.u0 = p.curve->FirstParameter();
            p.u1 = p.curve->LastParameter();
        }
    return h;
}

// Edges joined in the order given, each turned to follow on from the last.
TopoDS_Wire chainEdges(const std::vector<TopoDS_Edge>& edges)
{
    BRepBuilderAPI_MakeWire mw;
    gp_Pnt last;
    bool first = true;
    for (TopoDS_Edge e : edges) {
        TopoDS_Vertex v0, v1;
        TopExp::Vertices(e, v0, v1, true);
        if (!first && BRep_Tool::Pnt(v1).Distance(last) < BRep_Tool::Pnt(v0).Distance(last))
            e.Reverse();
        TopExp::Vertices(e, v0, v1, true);
        last = BRep_Tool::Pnt(v1);
        first = false;
        mw.Add(e);
        if (!mw.IsDone())
            throw FeatureError("the gear's outline doesn't join up");
    }
    return mw.Wire();
}

// The closed outline: z lobes round the origin, lobe k centred at angle rotation + k pitch, anticlockwise. Each edge lies on
// the gear's plane (its pcurve exact, its 3D curve made from it).
TopoDS_Wire outlineWire(const Lobe& L, const Half& h, double rotation, const Handle(Geom_Plane)& plane)
{
    const double pitch = 2 * kPi / L.z;
    std::vector<TopoDS_Edge> edges;
    const auto edge = [&](const Handle(Geom2d_Curve)& c, double u0, double u1, double turn, bool mirror) {
        Handle(Geom2d_Curve) cc = Handle(Geom2d_Curve)::DownCast(c->Copy());
        if (mirror)
            cc->Mirror(gp_Ax2d(gp_Pnt2d(0, 0), gp_Dir2d(1, 0)));
        if (std::abs(turn) > 0)
            cc->Rotate(gp_Pnt2d(0, 0), turn);
        TopoDS_Edge e = BRepBuilderAPI_MakeEdge(cc, plane, u0, u1).Edge();
        BRepLib::BuildCurves3d(e);
        edges.push_back(e);
    };
    for (int k = 0; k < L.z; ++k) {
        const double turn = rotation + k * pitch;
        for (const Piece& p : h.pieces)   // the "-" side, rLo up to rHi: the "+" mirrored
            edge(p.curve, p.u0, p.u1, turn, true);
        edge(circleArc(L.rHi, -h.angleHi, h.angleHi), -h.angleHi, h.angleHi, turn, false);
        for (auto it = h.pieces.rbegin(); it != h.pieces.rend(); ++it)   // the "+" side, rHi down to rLo
            edge(it->curve, it->u0, it->u1, turn, false);
        edge(circleArc(L.rLo, h.angleLo, pitch - h.angleLo), h.angleLo, pitch - h.angleLo, turn, false);
    }
    return chainEdges(edges);
}

double volume(const TopoDS_Shape& s)
{
    GProp_GProps p;
    BRepGProp::VolumeProperties(s, p, 1e-9);
    return p.Mass();
}

// The loop swept `width` up the axis as a screw (`lead` a turn; anticlockwise rising unless left).
TopoDS_Shape screwSweep(const TopoDS_Wire& loop, const gp_Ax3& f, double radius, double lead, double width, bool left)
{
    const TopoDS_Wire spine = helixWire(f, radius, lead, width / lead, left, 0, 1e-7);
    BRepOffsetAPI_MakePipeShell pipe(spine);
    pipe.SetMode(gp_Dir(f.Direction()));   // (the frame held to the axis: every point keeps its distance from it, a screw motion)
    pipe.SetTolerance(1e-6, 1e-6, 1e-3);
    pipe.Add(loop, false, false);
    pipe.SetTransitionMode(BRepBuilderAPI_RoundCorner);
    pipe.Build();
    if (!pipe.IsDone() || !pipe.MakeSolid())
        throw FeatureError("the helical gear couldn't be swept");
    TopoDS_Shape s = pipe.Shape();
    if (volume(s) < 0)
        s.Reverse();
    return s;
}

TopoDS_Shape cutWith(const TopoDS_Shape& a, const TopoDS_Shape& b, const char* what)
{
    BRepAlgoAPI_Cut c(a, b);
    if (!c.IsDone() || c.HasErrors())
        throw FeatureError(std::string("the gear's ") + what + " couldn't be cut");
    return c.Shape();
}

// A solid from the outline (and a second loop, a hole in it, for a spur gear's bore or an internal gear's teeth): straight up
// (spur) or screwed (helical); a herringbone's half mirrored onto its other half.
TopoDS_Shape gearSolid(const GearSpec& g, const TopoDS_Wire& outer, const TopoDS_Wire* hole)
{
    const gp_Ax3& f = g.frame;
    const double lead = g.beta > 1e-9 ? 2 * kPi * g.r / std::tan(g.beta) : 0;
    const double w = g.herringbone ? g.width / 2 : g.width;
    TopoDS_Shape s;
    if (lead > 0) {
        s = screwSweep(outer, f, g.r, lead, w, g.left);
    } else {
        BRepBuilderAPI_MakeFace mf(gp_Pln(f), outer, true);
        if (hole)
            mf.Add(TopoDS::Wire(hole->Reversed()));
        if (!mf.IsDone())
            throw FeatureError("the gear's face couldn't be made");
        s = BRepPrimAPI_MakePrism(mf.Face(), gp_Vec(f.Direction()) * w).Shape();
        if (volume(s) < 0)
            s.Reverse();
    }
    if (g.herringbone) {
        gp_Trsf m;
        m.SetMirror(gp_Ax2(f.Location().Translated(gp_Vec(f.Direction()) * w), f.Direction()));
        const TopoDS_Shape other = BRepBuilderAPI_Transform(s, m, true).Shape();
        // The halves share the mid-plane profile exactly: sewn there (both caps left out), not fused (a glued boolean of two
        // helical halves took 17 s, the sewing a fraction of it). The boolean if the sewing doesn't make the solid it must.
        {
            const gp_Vec Z(f.Direction());
            BRepBuilderAPI_Sewing sew(1e-6);
            for (const TopoDS_Shape* half : {static_cast<const TopoDS_Shape*>(&s), &other})
                for (TopExp_Explorer ex(*half, TopAbs_FACE); ex.More(); ex.Next()) {
                    const TopoDS_Face face = TopoDS::Face(ex.Current());
                    BRepAdaptor_Surface su(face, false);
                    if (su.GetType() == GeomAbs_Plane && std::abs(gp_Vec(su.Plane().Axis().Direction()).Dot(Z)) > 1 - 1e-9 &&
                        std::abs(gp_Vec(f.Location(), su.Plane().Location()).Dot(Z) - w) < 1e-7)
                        continue;
                    sew.Add(face);
                }
            sew.Perform();
            TopoDS_Shell shell;
            int shells = 0;
            for (TopExp_Explorer ex(sew.SewedShape(), TopAbs_SHELL); ex.More(); ex.Next(), ++shells)
                shell = TopoDS::Shell(ex.Current());
            if (shells == 1 && BRep_Tool::IsClosed(shell)) {
                BRep_Builder b;
                TopoDS_Solid solid;
                b.MakeSolid(solid);
                b.Add(solid, shell);
                BRepLib::OrientClosedSolid(solid);
                const double want = 2 * std::abs(volume(s));
                if (BRepCheck_Analyzer(solid).IsValid() && std::abs(volume(solid) - want) < 1e-7 * want)
                    return solid;
            }
        }
        BRepAlgoAPI_Fuse fuse(s, other);
        fuse.SetGlue(BOPAlgo_GlueShift);
        fuse.Build();
        if (!fuse.IsDone() || fuse.HasErrors())
            throw FeatureError("the herringbone's halves couldn't be joined");
        const auto solids = solidsOf(fuse.Shape());
        if (solids.size() != 1)
            throw FeatureError("the herringbone's halves didn't join into one solid");
        s = unify(solids.front());
    }
    return s;
}

// Names for the faces by what they are: the profile piece each lies on, its twist taken off.
FaceNamesPtr nameFaces(const TopoDS_Shape& s, const GearSpec& g, const Lobe& L, const Half& h, double lobeRotation, const std::string& fid)
{
    auto names = std::make_shared<FaceNames>();
    const gp_Ax3& f = g.frame;
    const gp_Pnt O = f.Location();
    const gp_Vec X(f.XDirection()), Y(f.YDirection()), Z(f.Direction());
    const double kappa = g.beta > 1e-9 ? std::tan(g.beta) / g.r * (g.left ? -1 : 1) : 0;
    const double pitch = 2 * kPi / g.z;
    std::vector<std::vector<gp_Pnt2d>> samples;
    for (const Piece& p : h.pieces) {
        std::vector<gp_Pnt2d> pts;
        for (int i = 0; i <= 12; ++i)
            pts.push_back(p.curve->Value(p.u0 + (p.u1 - p.u0) * i / 12));
        samples.push_back(std::move(pts));
    }
    // (an internal gear's outline runs round its spaces: its hi circle is its root, its lo circle its tips)
    const std::string hiName = g.internal ? "root" : "tip", loName = g.internal ? "tip" : "root";
    std::map<std::string, int> seen;
    for (TopExp_Explorer ex(s, TopAbs_FACE); ex.More(); ex.Next()) {
        const TopoDS_Face face = TopoDS::Face(ex.Current());
        BRepAdaptor_Surface su(face);
        double u0, u1, v0, v1;
        BRepTools::UVBounds(face, u0, u1, v0, v1);
        const gp_Vec rel(O, su.Value((u0 + u1) / 2, (v0 + v1) / 2));
        const double zz = rel.Dot(Z), rr = std::hypot(rel.Dot(X), rel.Dot(Y));
        std::string name;
        if (su.GetType() == GeomAbs_Plane && std::abs(gp_Vec(su.Plane().Axis().Direction()).Dot(Z)) > 1 - 1e-6)
            name = zz < g.width / 2 ? "start" : "end";
        else if (su.GetType() == GeomAbs_Cylinder && g.bore > 0 && std::abs(su.Cylinder().Radius() - g.bore / 2) < 1e-6)
            name = "bore";
        else if (su.GetType() == GeomAbs_Cylinder && g.internal && std::abs(su.Cylinder().Radius() - g.rim / 2) < 1e-6)
            name = "rim";
        if (name.empty()) {
            const double zeff = g.herringbone ? std::min(zz, g.width - zz) : zz;
            const double theta = std::atan2(rel.Dot(Y), rel.Dot(X)) - kappa * zeff - lobeRotation;
            const int k = int(std::floor((theta + pitch / 2) / pitch));
            const double local = std::remainder(theta - k * pitch, 2 * kPi);
            const int lobe = ((k % g.z) + g.z) % g.z;
            const gp_Pnt2d q(rr * std::cos(std::abs(local)), rr * std::sin(std::abs(local)));
            if (std::abs(rr - L.rHi) < 1e-5 * std::max(1.0, L.rHi) && std::abs(local) <= h.angleHi + 1e-9) {
                name = "t" + std::to_string(lobe) + "." + hiName;
            } else if (std::abs(rr - L.rLo) < 1e-5 * std::max(1.0, L.rLo) && std::abs(local) >= h.angleLo - 1e-9) {
                name = "t" + std::to_string(local >= 0 ? lobe : (lobe + g.z - 1) % g.z) + "." + loName;
            } else {
                size_t best = 0;
                double bestD = std::numeric_limits<double>::max();
                for (size_t i = 0; i < samples.size(); ++i)
                    for (const gp_Pnt2d& sp : samples[i])
                        if (const double dd = sp.Distance(q); dd < bestD) {
                            bestD = dd;
                            best = i;
                        }
                name = "t" + std::to_string(lobe) + "." + (samples.empty() ? std::string("side") : h.pieces[best].part) +
                       (local >= 0 ? "+" : "-");
            }
            if (g.herringbone)
                name += zz < g.width / 2 ? "a" : "b";
        }
        std::string full = fid + ":gear/" + name;
        if (const int n = seen[full]++; n > 0)
            full += "#" + std::to_string(n);
        names->add(face, full);
    }
    return names;
}

void buildGear(BuildContext& ctx)
{
    const Json& d = ctx.feature.data;
    Json details = Json::object();
    const GearSpec g = placeGear(ctx, ctx.feature.id, d, 0, &details, true);
    if (g.ra <= 0 || g.rf <= 0)
        throw FeatureError("the gear's circles come to its axis: more teeth or a smaller module");
    std::vector<std::string> warnings;
    Lobe L;
    L.z = g.z;
    L.rb = g.rb;
    L.warnings = &warnings;
    // An external gear's lobes are its teeth; an internal gear's outline runs round its tooth spaces (each an external tooth).
    double halfAtPitch = 0;
    if (!g.internal) {
        halfAtPitch = g.thickness / (2 * g.r);
        L.rLo = g.rf;
        L.rHi = g.ra;
        L.filletLo = g.rootFillet;
        if (g.trochoid) {   // (cut by a rack: its tip round the root fillet's radius, its tip at the root circle)
            L.trochoid = true;
            L.r = g.r;
            L.alpha = g.alphaT;
            L.e2 = (kPi * g.mt - g.thickness) / 2;
            L.wTip = -(g.r - g.rf);
            L.rho = g.rootFillet;
        }
        if (g.bore > 0 && g.bore / 2 >= g.rf - 1e-6)
            throw FeatureError("'bore' must be smaller than the root diameter");
    } else {
        halfAtPitch = (kPi * g.mt - g.thickness) / (2 * g.r);
        L.rLo = g.ra;
        L.rHi = g.rf;
        L.filletHi = g.rootFillet;
        if (g.trochoid)
            warnings.push_back("an internal gear is cut by a pinion cutter, not a rack: its root is a fillet");
        if (g.rim <= 2 * g.rf + 1e-6)
            throw FeatureError("'rim' must be larger than the internal gear's root diameter");
    }
    if (g.thickness <= 0 || halfAtPitch <= 0)
        throw FeatureError("no tooth left: the backlash takes it all");
    L.thetaB = halfAtPitch + inv(g.alphaT);
    // The involute from 0.05 rad of roll at least (its curvature is infinite at the base circle), the line on below.
    L.t0 = 0.05;
    if (L.rHi <= g.rb * std::sqrt(1 + L.t0 * L.t0))
        throw FeatureError("the teeth are all below the base circle: a larger pressure angle or more teeth");
    // (an internal gear's tooth 0 on x: the spaces its outline runs round between)
    const double lobeRotation = g.internal ? g.rotation + kPi / g.z : g.rotation;
    TopoDS_Shape solid;
    Half half;
    try {
        const gp_Ax3& f = g.frame;
        Handle(Geom_Plane) plane = new Geom_Plane(f);
        half = lobeHalf(L);
        const TopoDS_Wire loop = outlineWire(L, half, lobeRotation, plane);
        const gp_Ax2 ax(f.Location(), f.Direction(), f.XDirection());
        const bool helical = g.beta > 1e-9;
        if (!g.internal) {
            TopoDS_Wire bore;
            if (g.bore > 0)
                bore = BRepBuilderAPI_MakeWire(BRepBuilderAPI_MakeEdge(gp_Circ(ax, g.bore / 2)).Edge()).Wire();
            solid = gearSolid(g, loop, g.bore > 0 && !helical ? &bore : nullptr);
            if (g.bore > 0 && helical) {
                const gp_Ax2 below(f.Location().Translated(gp_Vec(f.Direction()) * -1.0), f.Direction(), f.XDirection());
                solid = cutWith(solid, BRepPrimAPI_MakeCylinder(below, g.bore / 2, g.width + 2).Shape(), "bore");
            }
        } else {
            const TopoDS_Wire rim = BRepBuilderAPI_MakeWire(BRepBuilderAPI_MakeEdge(gp_Circ(ax, g.rim / 2)).Edge()).Wire();
            if (!helical) {
                solid = gearSolid(g, rim, &loop);
            } else {
                const TopoDS_Shape spaces = gearSolid(g, loop, nullptr);
                solid = cutWith(BRepPrimAPI_MakeCylinder(ax, g.rim / 2, g.width).Shape(), spaces, "teeth");
            }
        }
        const auto solids = solidsOf(solid);
        if (solids.size() != 1)
            throw FeatureError("the gear didn't come out one solid");
        solid = solids.front();
        if (!BRepCheck_Analyzer(solid).IsValid()) {
            ShapeFix_Shape fix(solid);
            fix.Perform();
            solid = fix.Shape();
            if (!BRepCheck_Analyzer(solid).IsValid())
                throw FeatureError("the gear came out invalid in the kernel");
        }
    } catch (const Standard_Failure& e) {
        throw FeatureError(std::string("the gear failed in the kernel: ") + (e.GetMessageString() ? e.GetMessageString() : "no reason given"));
    }
    for (const std::string& w : warnings)
        ctx.warn(w);
    details["pitch_diameter"] = 2 * g.r;
    details["base_diameter"] = 2 * g.rb;
    details["tip_diameter"] = 2 * g.ra;
    details["root_diameter"] = 2 * g.rf;
    details["tooth_thickness"] = g.thickness;
    details["module_transverse"] = g.mt;
    details["pressure_angle_transverse"] = g.alphaT * 180 / kPi;
    details["teeth"] = g.z;
    details["rotation"] = g.rotation * 180 / kPi;
    details["left_handed"] = g.left;
    if (g.beta > 1e-9)
        details["lead"] = 2 * kPi * g.r / std::tan(g.beta);
    details["involute_start_roll"] = L.t0;
    details["root_fillet"] = half.fillet;
    details["tip_reduction"] = g.tipReduction;
    if (!half.root.is_null())
        details["root"] = half.root;
    for (const Piece& p : half.pieces)
        if (p.part == "flank")
            if (Handle(Geom2d_BSplineCurve) bs = Handle(Geom2d_BSplineCurve)::DownCast(p.curve); !bs.IsNull())
                details["flank_poles"] = bs->NbPoles();
    ctx.record.details["gear"] = details;
    applyTool(ctx, {solid, nameFaces(solid, g, L, half, lobeRotation, ctx.feature.id)}, stringOr(d, "op", "new"), d);
}

std::vector<std::string> gearRefs(const Json& d)
{
    std::vector<std::string> out;
    if (d.contains("plane") && d["plane"].is_string()) {
        const std::string p = d["plane"].get<std::string>();
        if (p != "XY" && p != "XZ" && p != "YZ")
            out.push_back(p);
    }
    if (d.contains("mesh_with") && d["mesh_with"].is_string() && !d["mesh_with"].get<std::string>().empty())
        out.push_back(d["mesh_with"].get<std::string>());
    return out;
}

} // namespace

FeatureType makeGearType()
{
    FeatureType t;
    t.type = "gear";
    t.namePrefix = "Gear";
    t.dimensions = {{"teeth", UnitKind::Unitless},       {"module", UnitKind::Length},      {"width", UnitKind::Length},
                    {"pressure_angle", UnitKind::Angle}, {"helix_angle", UnitKind::Angle},  {"profile_shift", UnitKind::Unitless},
                    {"backlash", UnitKind::Length},      {"root_fillet", UnitKind::Length}, {"bore", UnitKind::Length},
                    {"rim", UnitKind::Length},           {"rotation", UnitKind::Angle},     {"mesh_angle", UnitKind::Angle},
                    {"tip_reduction", UnitKind::Unitless}};
    t.build = buildGear;
    t.validate = [](const Json& d, const Definition&) {
        if (!d.is_object())
            throw FeatureError("gear data must be an object");
        for (const char* k : {"teeth", "width"})
            if (!d.contains(k))
                throw FeatureError(std::string("missing '") + k + "'");
        if (!d.contains("module") && !d.contains("mesh_with"))
            throw FeatureError("missing 'module'");
    };
    t.references = gearRefs;
    const auto dims = t.dimensions;
    t.expressions = [dims](Json& d, const FeatureType::ExprVisitor& visit) {
        for (const auto& dim : dims)
            if (d.contains(dim.key) && !d[dim.key].is_null())
                visit(d[dim.key], dim.unit);
        if (d.contains("center") && d["center"].is_array())
            for (Json& v : d["center"])
                visit(v, UnitKind::Length);
    };
    return t;
}

} // namespace cc::doc::features
