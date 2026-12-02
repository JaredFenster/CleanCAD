// Timeline features of the assembly (Fusion's: joints are on the timeline). They build no geometry
// (assemblyOnly, except to_component): cc::doc::buildAssembly reads them after the timeline. So
// adding or editing one never rebuilds a feature, and a rolled-back or suppressed one is left out.
//
// joint:
//   {"type": "rigid" | "revolute" | "slider" | "cylindrical" | "pin_slot" | "planar" | "ball",
//    "a": <side>, "b": <side>,        // b is placed on a (Fusion's first selection moves): T_b = T_a Fa motion Fb^-1
//    "as_built": false,               // true: nothing moves; one "origin" (below), on "a" or "b"
//    "origin": <origin>, "on": "a" | "b", "relative": [12],   // as_built ("relative": T_a^-1 T_b, filled in by the op)
//    "axis": "z" | "x" | "y" | [x, y, z],   // the motion axis, in the joint origin's frame (default z)
//    "slide": "x" | "y" | [x, y, z],        // pin_slot: the slot's direction; planar: its first direction
//    "offset": [x, y, z] | <length>,  // of b's origin from a's, in a's frame (a length: along z)
//    "angle": <angle>,                // about z, the same way
//    "flip": false,                   // b's normal the other way round: a half-turn about the axis after b's normal axis
//                                     // (Z's about x, as ever, so x stays; X's about y; Y's about z)
//    "mate": false,                   // true (the Joint dialog's, Fusion's): the picks meet face to face, out of the
//                                     // material each side (a flat face's outward normal, an edge's flat neighbour's),
//                                     // b turned over if need be; flip turns it the other way. false: b's z on a's
//    "limits": {<value name>: {"min": <expr>, "max": <expr>, "rest": <expr>}},
//    "values": {<value name>: <expr>}}   // where it starts (a later drive replaces it; default: rest, or 0)
//   <side>:   {"occurrence": <path, relative to the joint's component; "" = the component's own bodies>,
//              "origin": <origin>}    // an occurrence left out is found from what the origin refers to
//   <origin>: {"ref": <face / edge / vertex reference>,
//                 "snap": "center" (default: a face's centre, a circle's centre, a line's middle)
//                       | "start" | "end" | "middle"}   // a line's or arc's ends, a cylinder's axis ends
//           | {"ref": <face>, "at": <origin>}           // on a face, at another place (Fusion's Ctrl-held snap points: a
//                                                     // corner {"ref": <vertex>}, an edge's middle {"ref": <edge>, "snap":
//                                                     // "middle"}, a circle's centre), turned as the face is
//           | {"between": [<flat face>, <flat face>], "at": <origin>}   // Fusion's Between Two Faces: `at` (default the
//                                                     // first face's centre) taken square onto the plane midway between
//                                                     // them (at an angle: the plane halving it)
//           | {"edges": [<edge>, <edge>]}             // Fusion's Two Edge Intersection: where their lines meet (skew:
//                                                     // midway along the closest approach), z square to both, x along the first
//           | {"body": <body>, "snap": "center"}        // its centre of volume
//           | {"point": [x, y, z], "z": [x, y, z], "x": [x, y, z]}   // literal, in the component's coordinates
//           | {"geometry": <geometric reference>}       // "XY", "Z", "O", a construction feature, a sketch's point
//           | {"frame": [12]}
//   z of an origin: a planar face's outward normal, a cylinder's or circle's axis, a line's direction.
//   Any origin may say which of its frame's axes takes that direction, its "normal": "z" (default) | "x" | "y". The frame is
//   turned a third of a turn about its (1, 1, 1), so the axes go round cyclically and stay right-handed: "x": x' = z,
//   y' = x, z' = y; "y": x' = y, y' = z, z' = x. All the joint does follows the turned frame: b's frame lines up with a's axis
//   for axis, and the motion's axis ("axis", default z), the offset and the angle are in it (a hole's centre with normal "x":
//   a revolute turns about a line across the hole). A {"joint_origin"} keeps its own normal; one given beside it turns further.
//   Value names, in order: revolute rotation; slider slide; cylindrical rotation, slide; pin_slot rotation,
//   slide; planar rotation, slide1, slide2; ball yaw, pitch, roll.
//   SolidWorks' mates (d.mate), placed from where the parts stand rather than b snapped onto a: parallel (two flat faces' normals in line:
//   rotation, slide1, slide2, slide3; flip unset: facing or not as they are), angle ("tilt": between the normals; rotation, slide1, slide2,
//   slide3, rotation2), tangent (a flat face a and a round one b, "radius": its radius; rotation, slide1, slide2, rotation2; the side they
//   are on, flip: the other).
//
// rigid_group: {"occurrences": [<path>, ...], "relative": {<path>: [12]}}   // captured by the op
//
// motion_link: {"a": <joint>, "b": <joint>, "a_value": <name>, "b_value": <name>,   // default: the first of each
//               "ratio": <expr: b per a, in rad and mm> | "a_amount": <expr>, "b_amount": <expr>,   // 360 deg : 10 mm
//               "offset": <expr>,   // q_b = ratio * q_a + offset
//               "a_in": <path>, "b_in": <path>}   // a joint of a sub-assembly: the occurrence (from this
//                                                 // component) whose instance of the joint is meant
//
// to_component: {"items": [{"body": <id>, "component": <id>}]}   // made by component.from_bodies
//
// copy_component: {"occurrence": <id>, "source": <id>}   // made by occurrence.copy: the copy is there only while
//                                                        // this is active (expandInstances); deleted, the copy goes
//
// position: {"poses": {<path>: [12], in its parent}, "values": {<joint key>: [radians / mm, ...]}}   // Capture Position
//                                                        // (Fusion's Position): over the stored placements while it's
//                                                        // built (cc::doc::capturedPositions); the latest word wins

#include "cc/doc/Assembly.h"
#include <gp_Ax3.hxx>
#include <gp_Dir.hxx>
#include <gp_Pnt.hxx>
#include "Common.h"

#include <algorithm>

#include "cc/doc/Assembly.h"
#include "cc/doc/Definition.h"

namespace cc::doc::features {

namespace {

UnitKind unitOfValue(const std::string& name)
{
    return name == "slide" || name == "slide1" || name == "slide2" || name == "slide3" ? UnitKind::Length : UnitKind::Angle;
}

void visitPoint(Json& p, const FeatureType::ExprVisitor& visit)
{
    if (p.is_array())
        for (Json& v : p)
            if (v.is_string() || v.is_number())
                visit(v, UnitKind::Length);
}

void visitOrigin(Json& side, const FeatureType::ExprVisitor& visit)
{
    if (!side.is_object() || !side.contains("origin") || !side["origin"].is_object())
        return;
    Json& o = side["origin"];
    if (o.contains("point"))
        visitPoint(o["point"], visit);
}

void checkSide(const Json& d, const char* key)
{
    if (!d.contains(key) || !d[key].is_object())
        throw FeatureError("'" + std::string(key) + "' must be an object: {occurrence, origin}");
}

} // namespace

FeatureType makeJointType()
{
    FeatureType t;
    t.type = "joint";
    t.namePrefix = "Joint";
    t.assemblyOnly = true;
    t.validate = [](const Json& d, const Definition&) {
        const std::string type = d.value("type", std::string());
        const auto jt = cc::assembly::jointTypeFromName(type);
        if (!jt)
            throw FeatureError("'type' must be rigid, revolute, slider, cylindrical, pin_slot, planar, ball, parallel, angle or tangent (got '" +
                               type + "')");
        checkSide(d, "a");
        checkSide(d, "b");
        const bool asBuilt = d.value("as_built", false);
        if (asBuilt) {
            if (!d.contains("origin") || !d["origin"].is_object())
                throw FeatureError("'origin': an as-built joint needs one (a face, edge, point, ...)");
        } else {
            for (const char* side : {"a", "b"})
                if (!d[side].contains("origin") || !d[side]["origin"].is_object())
                    throw FeatureError("'" + std::string(side) + "': needs an 'origin' (a face, edge, point, ...)");
        }
        const auto names = jointValueNames(*jt);
        for (const char* key : {"limits", "values"}) {
            if (!d.contains(key))
                continue;
            if (!d[key].is_object())
                throw FeatureError("'" + std::string(key) + "' must be an object by value name");
            for (auto it = d[key].begin(); it != d[key].end(); ++it) {
                if (std::find(names.begin(), names.end(), it.key()) == names.end())
                    throw FeatureError("'" + std::string(key) + "': a " + type + " joint has no '" + it.key() + "'");
                const Json& l = it.value();
                if (std::string(key) == "limits" && !(l.is_object() || (l.is_array() && l.size() >= 1 && l.size() <= 3)))
                    throw FeatureError("'limits." + it.key() + "': {\"min\", \"max\", \"rest\"} or [min, max, rest]");
            }
        }
        if (d.contains("flip") && !d["flip"].is_boolean())
            throw FeatureError("'flip' must be true or false");
        if (d.contains("mate") && !d["mate"].is_boolean())
            throw FeatureError("'mate' must be true or false");
    };
    t.expressions = [](Json& d, const FeatureType::ExprVisitor& visit) {
        if (d.contains("offset")) {
            if (d["offset"].is_array())
                visitPoint(d["offset"], visit);
            else
                visit(d["offset"], UnitKind::Length);
        }
        if (d.contains("angle"))
            visit(d["angle"], UnitKind::Angle);
        if (d.contains("tilt"))
            visit(d["tilt"], UnitKind::Angle);
        if (d.contains("radius"))
            visit(d["radius"], UnitKind::Length);
        if (d.contains("limits") && d["limits"].is_object())
            for (auto it = d["limits"].begin(); it != d["limits"].end(); ++it) {
                for (const char* k : {"min", "max", "rest"})
                    if (it.value().is_object() && it.value().contains(k) && !it.value()[k].is_null())
                        visit(it.value()[k], unitOfValue(it.key()));
                if (it.value().is_array())   // [min, max, rest]
                    for (Json& v : it.value())
                        if (!v.is_null())
                            visit(v, unitOfValue(it.key()));
            }
        if (d.contains("values") && d["values"].is_object())
            for (auto it = d["values"].begin(); it != d["values"].end(); ++it)
                visit(it.value(), unitOfValue(it.key()));
        for (const char* side : {"a", "b"})
            if (d.contains(side))
                visitOrigin(d[side], visit);
        visitOrigin(d, visit);
    };
    t.build = [](BuildContext&) {};
    return t;
}

FeatureType makeJointOriginType()
{
    // A named place on a part for joints to use (Fusion's Joint Origin):
    // {"origin": <origin>, "offset": [x, y, z], "angle": <angle about its z>, "flip": false}
    // (the origin's "normal" turns its frame first; flip then turns its normal axis the other way, as a joint's flip does)
    FeatureType t;
    t.type = "joint_origin";
    t.namePrefix = "Joint Origin";
    t.validate = [](const Json& d, const Definition&) {
        if (!d.is_object() || !d.contains("origin") || !d["origin"].is_object())
            throw FeatureError("'origin': a face, edge, vertex or point");
    };
    t.expressions = [](Json& d, const FeatureType::ExprVisitor& visit) {
        if (d.contains("offset") && d["offset"].is_array())
            for (Json& v : d["offset"])
                visit(v, UnitKind::Length);
        if (d.contains("angle"))
            visit(d["angle"], UnitKind::Angle);
    };
    t.build = [](BuildContext& ctx) {
        const Json& d = ctx.feature.data;
        cc::assembly::Xform frame = originFrameOf(ctx, d.at("origin"), "origin");
        if (d.contains("offset")) {
            const Json& o = d["offset"];
            if (!o.is_array() || o.size() != 3)
                throw FeatureError("'offset' must be [x, y, z]");
            cc::assembly::Xform shift;
            shift.p = cc::assembly::Vec3(ctx.length(o[0]), ctx.length(o[1]), ctx.length(o[2]));
            frame = frame * shift;
        }
        if (d.contains("angle")) {
            cc::assembly::Xform turn;
            turn.r = Eigen::AngleAxisd(ctx.angle(d["angle"]), cc::assembly::Vec3::UnitZ()).toRotationMatrix();
            frame = frame * turn;
        }
        if (d.value("flip", false))
            frame = frame * cc::assembly::Xform::rotation(flipAxisOf(normalAxisOf(ctx, d.at("origin"))), 3.14159265358979323846);
        gp_Ax3 ax(gp_Pnt(frame.p.x(), frame.p.y(), frame.p.z()), gp_Dir(frame.r(0, 2), frame.r(1, 2), frame.r(2, 2)),
                  gp_Dir(frame.r(0, 0), frame.r(1, 0), frame.r(2, 0)));
        ctx.state.jointOrigins[ctx.feature.id] = ax;
    };
    return t;
}

FeatureType makeRigidGroupType()
{
    FeatureType t;
    t.type = "rigid_group";
    t.namePrefix = "RigidGroup";
    t.assemblyOnly = true;
    t.validate = [](const Json& d, const Definition&) {
        if (!d.contains("occurrences") || !d["occurrences"].is_array() || d["occurrences"].size() < 2)
            throw FeatureError("'occurrences': a rigid group needs two or more");
    };
    t.build = [](BuildContext&) {};
    return t;
}

FeatureType makeMotionLinkType()
{
    FeatureType t;
    t.type = "motion_link";
    t.namePrefix = "MotionLink";
    t.assemblyOnly = true;
    t.validate = [](const Json& d, const Definition&) {
        for (const char* k : {"a", "b"})
            if (!d.contains(k) || !d[k].is_string())
                throw FeatureError("'" + std::string(k) + "' must be a joint");
        const bool amounts = d.contains("a_amount") || d.contains("b_amount");
        if (amounts && !(d.contains("a_amount") && d.contains("b_amount")))
            throw FeatureError("'a_amount' and 'b_amount' go together");
        if (!amounts && !d.contains("ratio"))
            throw FeatureError("'ratio': how far b goes per a (or 'a_amount' and 'b_amount')");
    };
    t.expressions = [](Json& d, const FeatureType::ExprVisitor& visit) {
        const std::string av = d.value("a_value", "rotation"), bv = d.value("b_value", "rotation");
        if (d.contains("ratio"))
            visit(d["ratio"], UnitKind::Unitless);
        if (d.contains("a_amount"))
            visit(d["a_amount"], unitOfValue(av));
        if (d.contains("b_amount"))
            visit(d["b_amount"], unitOfValue(bv));
        if (d.contains("offset"))
            visit(d["offset"], unitOfValue(bv));
    };
    t.references = [](const Json& d) {
        std::vector<std::string> out;
        for (const char* k : {"a", "b"})
            if (d.contains(k) && d[k].is_string())
                out.push_back(d[k].get<std::string>());
        return out;
    };
    t.build = [](BuildContext&) {};
    return t;
}

FeatureType makeCopyComponentType()
{
    FeatureType t;
    t.type = "copy_component";
    t.namePrefix = "CopyComponent";
    t.assemblyOnly = true;
    t.validate = [](const Json& d, const Definition& def) {
        const std::string o = d.value("occurrence", std::string());
        if (o.empty() || std::none_of(def.occurrences.begin(), def.occurrences.end(), [&](const Occurrence& x) { return x.id == o; }))
            throw FeatureError("'occurrence': no occurrence '" + o + "' (a copy is made by occurrence.copy)");
    };
    t.build = [](BuildContext&) {};
    return t;
}

FeatureType makePositionType()
{
    // Fusion's captured Position: where the occurrences it moved stood, and its joints' values, when it was captured
    // (Document::capturePosition). Built, it lies over the stored placements (cc::doc::capturedPositions); rolled back,
    // suppressed or deleted, the parts stand as before it. Nothing is rebuilt either way: placement only.
    FeatureType t;
    t.type = "position";
    t.namePrefix = "Position";
    t.assemblyOnly = true;
    t.validate = [](const Json& d, const Definition&) {
        if (!d.is_object())
            throw FeatureError("a position is {poses: {path: [12]}, values: {joint key: [...]}}");
        if (d.contains("poses")) {
            if (!d["poses"].is_object())
                throw FeatureError("'poses' must be an object: {occurrence path: transform}");
            for (auto it = d["poses"].begin(); it != d["poses"].end(); ++it)
                parseTransform(it.value(), "poses." + it.key());
        }
        if (d.contains("values")) {
            if (!d["values"].is_object())
                throw FeatureError("'values' must be an object: {joint key: [values]}");
            for (auto it = d["values"].begin(); it != d["values"].end(); ++it) {
                if (!it.value().is_array())
                    throw FeatureError("'values." + it.key() + "' must be a list of numbers (radians / mm)");
                for (const Json& v : it.value())
                    if (!v.is_number())
                        throw FeatureError("'values." + it.key() + "' must be a list of numbers (radians / mm)");
            }
        }
    };
    t.build = [](BuildContext&) {};
    return t;
}

FeatureType makeToComponentType()
{
    FeatureType t;
    t.type = "to_component";
    t.namePrefix = "ComponentFromBody";
    t.validate = [](const Json& d, const Definition&) {
        if (!d.contains("items") || !d["items"].is_array())
            throw FeatureError("'items' must list {body, component}");
    };
    t.build = [](BuildContext& ctx) {
        for (const Json& item : ctx.feature.data.at("items")) {
            const std::string id = item.value("body", std::string());
            const Body* b = ctx.state.body(id);
            if (!b) {
                ctx.warn("'items': no body '" + id + "' here");
                continue;
            }
            auto moved = std::make_shared<Body>(*b);
            moved->owner = item.value("component", std::string());
            moved->component = !moved->owner.empty();
            ctx.state.replaceBody(id, std::move(moved));
        }
    };
    return t;
}

} // namespace cc::doc::features
