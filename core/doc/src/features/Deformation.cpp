#include "Common.h"
#include "cc/doc/Deformation.h"
#include "cc/kernel/Exchange.h"

#include <Eigen/Geometry>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>

namespace cc::doc {
namespace {
using V = Eigen::Vector3d;
constexpr double pi = 3.14159265358979323846;
double number(const Json& j)
{
    if (!j.is_number() || !std::isfinite(j.get<double>())) throw FeatureError("deformation values must be finite numbers (mm or degrees)");
    return j.get<double>();
}
double positive(const Json& j)
{
    const double n = number(j);
    if (n <= 0 || n > 1e9) throw FeatureError("deformation dimensions must be positive and at most 1e9 mm");
    return n;
}
V vector(const Json& j)
{
    if (!j.is_array() || j.size() != 3) throw FeatureError("deformation point or vector needs three numbers");
    const V v{number(j[0]), number(j[1]), number(j[2])};
    if (v.cwiseAbs().maxCoeff() > 1e9) throw FeatureError("deformation coordinates must be within 1e9 mm");
    return v;
}
Json json(const V& v) { return {v.x(), v.y(), v.z()}; }
V unit(const V& v)
{
    if (!v.allFinite() || !std::isfinite(v.norm()) || v.norm() < 1e-9) throw FeatureError("deformation has coincident points or a zero tangent");
    return v.normalized();
}
int bounded(const Json& recipe, const char* key, int fallback, int low, int high)
{
    const double n = number(recipe.value(key, Json(fallback)));
    if (n < low || n > high || n != std::floor(n))
        throw FeatureError(std::string(key) + " must be an integer from " + std::to_string(low) + " to " + std::to_string(high));
    return int(n);
}

// Uniform, perfectly flexible inextensible cable in a uniform gravity direction.
// Solve one scalar equation, then sample by arc length (bounded work; no kernel/solver calls).
Json catenary(const V& start, const V& end, double rest, const V& down, int samples,
              bool includeStart, std::vector<V>& points)
{
    const V delta = end - start, up = -down;
    const double chord = delta.norm(), vertical = delta.dot(up);
    const V horizontal = delta - up * vertical;
    const double h = horizontal.norm(), tolerance = std::max(1e-7, rest * 1e-9);
    unit(delta);
    std::string state = "slack";
    if (rest < chord - tolerance) state = "overstretched";
    else if (rest <= chord + tolerance) state = "taut";
    else if (h <= tolerance) state = "vertical_slack";
    const bool valid = state == "slack" || state == "taut";
    if (state != "slack") {
        for (int i = includeStart ? 0 : 1; i <= samples; ++i)
            points.push_back(start + delta * (double(i) / samples));
    } else {
        const double horizontalLength = std::sqrt((rest - vertical) * (rest + vertical));
        const double ratio = horizontalLength / h;
        double lo = 0, hi = 1;
        while (std::sinh(hi) / hi < ratio && hi < 512) hi *= 2;
        for (int i = 0; i < 64; ++i) {
            const double mid = (lo + hi) * .5;
            if (std::sinh(mid) / mid < ratio) lo = mid; else hi = mid;
        }
        const double u = (lo + hi) * .5, a = h / (2*u);
        const double q = std::asinh(vertical / horizontalLength), k0 = std::sinh(q-u);
        const double initial = std::asinh(k0), initialHypot = std::hypot(1., k0);
        const V along = horizontal / h;
        for (int i = includeStart ? 0 : 1; i <= samples; ++i) {
            const double s = rest * double(i) / samples, k = k0 + s/a;
            const double x = a * (std::asinh(k) - initial);
            // Rationalized cosh difference avoids cancellation near taut/unequal-height endpoints.
            const double z = s * (k + k0) / (std::hypot(1., k) + initialHypot);
            points.push_back(i == 0 ? start : i == samples ? end : V(start + along*x + up*z));
        }
    }
    return {{"state",state},{"valid",valid},{"rest_length_mm",rest},{"chord_mm",chord},
            {"analytic_length_mm",state == "slack" ? rest : chord},
            {"slack_mm",std::max(0.,rest-chord)},{"extension_mm",std::max(0.,chord-rest)}};
}

Json springPhysics(const Json& recipe, double span, double turns, double wire, const V& axis)
{
    const bool law = recipe.contains("stiffness") || recipe.contains("force_curve");
    if (!law && !recipe.contains("rest_length") && !recipe.contains("preload")) return Json::object();
    if (!recipe.contains("rest_length")) throw FeatureError("spring force calculations need rest_length in mm");
    const double rest = positive(recipe["rest_length"]), compression = rest - span;
    if (recipe.contains("stiffness") && recipe.contains("force_curve"))
        throw FeatureError("choose spring stiffness or force_curve, not both");
    if (recipe.contains("preload") && !recipe.contains("stiffness"))
        throw FeatureError("spring preload requires stiffness; force_curve already specifies total force");
    Json force = nullptr;
    std::string state = law ? "valid" : "no_force_law";
    if (recipe.contains("stiffness")) {
        const double stiffness = number(recipe["stiffness"]);
        if (stiffness < 0 || stiffness > 1e9) throw FeatureError("spring stiffness must be 0 to 1e9 N/mm");
        force = number(recipe.value("preload", Json(0))) + stiffness * compression;
    } else if (recipe.contains("force_curve")) {
        const auto& curve = recipe["force_curve"];
        if (!curve.is_array() || curve.size() < 2 || curve.size() > 256)
            throw FeatureError("spring force_curve needs 2 to 256 [compression_mm, force_N] pairs");
        double previous = -std::numeric_limits<double>::infinity();
        for (const auto& pair : curve) {
            if (!pair.is_array() || pair.size() != 2) throw FeatureError("force_curve entries are [compression_mm, force_N]");
            const double x = number(pair[0]); number(pair[1]);
            if (x <= previous) throw FeatureError("force_curve compression values must increase strictly");
            previous = x;
        }
        if (compression < number(curve.front()[0]) || compression > number(curve.back()[0])) state = "outside_force_curve";
        else for (size_t i = 1; i < curve.size(); ++i) {
            const double x0 = number(curve[i-1][0]), x1 = number(curve[i][0]);
            if (compression <= x1) {
                const double t = (compression-x0)/(x1-x0);
                force = number(curve[i-1][1])*(1-t) + number(curve[i][1])*t;
                break;
            }
        }
    }
    if (span < wire*turns - 1e-7) { state = "coil_bind"; force = nullptr; }
    Json result = {{"model", "axial_spring"}, {"state",state},{"valid",state == "valid" || state == "no_force_law"},
                   {"rest_length_mm",rest},{"compression_mm",compression},{"force_N",force},
                   {"force_on_start_N",nullptr},{"force_on_end_N",nullptr}};
    if (force.is_number()) {
        result["force_on_start_N"] = json(-axis * force.get<double>());
        result["force_on_end_N"] = json(axis * force.get<double>());
    }
    return result;
}
double driven(const Json& spec, const Assembly* a, const LiveAssembly* live, bool provisional)
{
    if (spec.is_number()) return number(spec);
    const std::string key = spec.at("joint").get<std::string>();
    int joint = -1;
    if (a) for (size_t i = 0; i < a->joints.size(); ++i) {
        const auto& j = a->joints[i];
        if (j.key == key || j.feature == key || j.name == key) {
            if (joint >= 0) throw FeatureError("ambiguous deformation joint: " + key + "; use its instance key");
            joint = int(i);
        }
    }
    double value;
    if (joint < 0) {
        if (!provisional || !spec.contains("initial")) throw FeatureError("missing deformation joint: " + key);
        value = number(spec.at("initial"));
    } else {
        const auto type = a->model.joints[size_t(joint)].type;
        const auto names = jointValueNames(type);
        const std::string name = spec.value("value", names.empty() ? std::string() : names[0]);
        const auto found = std::find(names.begin(), names.end(), name);
        if (found == names.end()) throw FeatureError("deformation joint has no value: " + name);
        const int dof = int(found - names.begin());
        value = live ? live->solver().value(joint, dof) : a->values[size_t(joint)][size_t(dof)];
        if (cc::assembly::dofIsAngle(type, dof)) value *= 180.0 / pi;
    }
    double out = value * number(spec.value("scale", Json(1))) + number(spec.value("offset", Json(0)));
    if (spec.contains("min")) out = std::max(out, number(spec["min"]));
    if (spec.contains("max")) out = std::min(out, number(spec["max"]));
    if (spec.contains("min") && spec.contains("max") && number(spec["min"]) > number(spec["max"]))
        throw FeatureError("deformation driver min exceeds max");
    return number(out);
}
}

Json placedDeformation(const Json& recipe, const Assembly* assembly, const LiveAssembly* live, bool provisional)
{
    Json out = recipe;
    if (out.value("version", 1) != 1) throw FeatureError("unsupported deformation recipe version");
    const auto kind = out.at("kind").get<std::string>();
    if (kind != "spring" && kind != "cable") throw FeatureError("deformation kind must be spring or cable");
    auto& anchors = out.at("anchors");
    if (!anchors.is_array() || anchors.size() < 2 || anchors.size() > 128 || (kind == "spring" && anchors.size() != 2))
        throw FeatureError("spring needs two anchors; cable needs 2 to 128");
    if (kind == "spring" && !anchors[0].contains("up")) {
        // Transport a reference frame instead of projecting world X: projection
        // flips half a turn when a horizontal spring passes through the X axis.
        anchors[0]["up"] = {1,0,0};
        anchors[0]["frame_axis"] = {0,0,1};
    }
    for (auto& anchor : anchors) {
        V p = vector(anchor.at("point"));
        if (anchor.contains("drive")) p += vector(anchor.at("direction")) * driven(anchor["drive"], assembly, live, provisional);
        if (anchor.contains("occurrence")) {
            const auto path = anchor["occurrence"].get<std::string>();
            const int part = assembly ? assembly->instanceOf(path) : -1;
            if (part < 0) throw FeatureError("missing deformation attachment occurrence: " + path);
            const auto& x = live ? live->pose(part) : assembly->poses[size_t(part)];
            p = x.apply(p);
            for (const char* field : {"tangent", "up", "frame_axis"})
                if (anchor.contains(field)) anchor[field] = json(x.r * vector(anchor[field]));
            anchor.erase("occurrence");
        }
        anchor["point"] = json(p);
        anchor.erase("drive"); anchor.erase("direction");
    }
    if (out.contains("drivers")) {
        for (const auto& [key, spec] : out["drivers"].items()) {
            if (kind != "spring" || (key != "length" && key != "radius" && key != "turns" && key != "phase"))
                throw FeatureError("spring drivers support length, radius, turns and phase; cable drivers belong to anchors");
            out[key] = driven(spec, assembly, live, provisional);
        }
        out.erase("drivers");
    }
    return out;
}

std::optional<Json> followDeformation(const FeatureDef& f, const Assembly* assembly, bool provisional)
{
    if (f.type != "deformation") return std::nullopt;
    Json data = f.data;
    try { data["world_recipe"] = placedDeformation(data.at("recipe"), assembly, nullptr, provisional); }
    catch (const std::exception& e) { data["attachment_error"] = e.what(); }
    return data;
}

DeformationSample sampleDeformation(const Json& recipe)
{
    const auto started = std::chrono::steady_clock::now();
    const std::string kind = recipe.at("kind").get<std::string>();
    const auto& anchors = recipe.at("anchors");
    const int sides = bounded(recipe, "sides", 12, 6, 32);
    const int samples = bounded(recipe, "samples", kind == "spring" ? 256 : 24, 4, 4096);
    const double radius = positive(recipe.at("diameter")) * .5;
    std::vector<V> points;
    Json warnings = Json::array();
    Json physics = Json::object(), analyticLength = nullptr;
    double span = 0;
    if (kind == "spring") {
        if (recipe.contains("segment_lengths") || recipe.contains("gravity"))
            throw FeatureError("segment_lengths and gravity apply to cables");
        const V start = vector(anchors.at(0).at("point")), end = vector(anchors.at(1).at("point"));
        const V z = unit(end - start);
        span = recipe.contains("length") ? positive(recipe["length"]) : (end - start).norm();
        const double coil = positive(recipe.at("radius")), turns = positive(recipe.at("turns"));
        if (turns > 128) throw FeatureError("spring turns must not exceed 128");
        if (coil <= radius) throw FeatureError("spring coil radius must exceed half its wire diameter");
        physics = springPhysics(recipe, span, turns, radius*2, z);
        analyticLength = std::hypot(2*pi*coil*turns, span);
        if (!physics.empty() && !physics.value("valid", false))
            warnings.push_back("Spring force unavailable: " + physics.at("state").get<std::string>() + ". No contact or force feedback is applied.");
        V x = vector(anchors[0].value("up", Json::array({1, 0, 0})));
        if (anchors[0].contains("frame_axis"))
            x = Eigen::Quaterniond::FromTwoVectors(unit(vector(anchors[0]["frame_axis"])), z) * x;
        x -= z * x.dot(z);
        x = x.norm() < 1e-9 ? V(z.unitOrthogonal()) : unit(x);
        const V y = z.cross(x);
        const double phase = number(recipe.value("phase", Json(0))) * pi / 180;
        const double handed = recipe.value("clockwise", false) ? -1 : 1;
        if (span / turns < 2 * radius) warnings.push_back("Coils overlap: pitch is below wire diameter; no contact or force solve is applied.");
        if (samples < turns * 16) warnings.push_back("Low spring sampling: increase samples to at least 16 per turn.");
        points.reserve(size_t(samples + 1));
        for (int i = 0; i <= samples; ++i) {
            const double t = double(i) / samples, angle = phase + handed * 2 * pi * turns * t;
            points.push_back(start + z * (span * t) + coil * (x * std::cos(angle) + y * std::sin(angle)));
        }
    } else if (kind == "cable") {
        for (const char* key : {"stiffness", "preload", "force_curve"})
            if (recipe.contains(key)) throw FeatureError(std::string(key) + " applies to springs");
        std::vector<V> knots, handles;
        for (const auto& a : anchors) knots.push_back(vector(a.at("point")));
        if (knots.size() < 2 || knots.size() > 128 || (knots.size()-1) * size_t(samples) > 8192)
            throw FeatureError("cable sampling exceeds 8192 intervals or has an invalid anchor count");
        const bool constantLength = recipe.contains("rest_length") || recipe.contains("segment_lengths");
        if (recipe.contains("gravity") && !constantLength) throw FeatureError("gravity needs rest_length or segment_lengths");
        if (constantLength) {
            if (recipe.contains("rest_length") && (knots.size() != 2 || recipe.contains("segment_lengths")))
                throw FeatureError("rest_length requires exactly two cable anchors; use segment_lengths for fixed guide spans");
            const Json lengths = recipe.contains("segment_lengths") ? recipe["segment_lengths"] : Json::array({recipe["rest_length"]});
            if (!lengths.is_array() || lengths.size() != knots.size()-1)
                throw FeatureError("segment_lengths must contain one length per cable span");
            for (const auto& anchor : anchors)
                if (anchor.contains("tangent")) throw FeatureError("fixed-length cable spans follow gravity; tangent handles apply to cubic cables");
            const V down = unit(vector(recipe.value("gravity", Json::array({0,0,-1}))));
            physics = {{"model","fixed_length_cable"},{"valid",true},{"segments",Json::array()}};
            double rest = 0, actual = 0, slack = 0, extension = 0;
            points.reserve((knots.size()-1)*size_t(samples)+1);
            for (size_t k = 0; k+1 < knots.size(); ++k) {
                auto segment = catenary(knots[k],knots[k+1],positive(lengths[k]),down,samples,k==0,points);
                rest += segment["rest_length_mm"].get<double>(); actual += segment["analytic_length_mm"].get<double>();
                slack += segment["slack_mm"].get<double>(); extension += segment["extension_mm"].get<double>();
                if (!segment["valid"].get<bool>()) {
                    physics["valid"] = false;
                    warnings.push_back("Cable span " + std::to_string(k+1) + ": " + segment["state"].get<std::string>() +
                                       "; showing its straight endpoint envelope. Add length or a lateral guide.");
                }
                physics["segments"].push_back(std::move(segment));
            }
            physics["rest_length_mm"] = rest; physics["slack_mm"] = slack; physics["extension_mm"] = extension;
            analyticLength = actual;
            span = (knots.back()-knots.front()).norm();
        } else {
        for (size_t i = 0; i < knots.size(); ++i) {
            const V before = i ? V(knots[i] - knots[i-1]) : V(knots[1] - knots[0]);
            const V after = i+1 < knots.size() ? V(knots[i+1] - knots[i]) : before;
            unit(before); unit(after); // Refuse coincident controls, including endpoints.
            if (anchors[i].contains("tangent")) {
                const V h = vector(anchors[i]["tangent"]);
                unit(h); handles.push_back(h);
            } else {
                const V tangent = before.normalized() + after.normalized();
                handles.push_back(unit(tangent) * (std::min(before.norm(), after.norm()) / 3));
            }
        }
        span = (knots.back() - knots.front()).norm();
        points.reserve((knots.size()-1) * size_t(samples) + 1);
        for (size_t k = 0; k+1 < knots.size(); ++k) {
            const V a = knots[k], b = a + handles[k], d = knots[k+1], c = d - handles[k+1];
            for (int i = k ? 1 : 0; i <= samples; ++i) {
                const double t = double(i)/samples, u = 1-t;
                points.push_back(u*u*u*a + 3*u*u*t*b + 3*u*t*t*c + t*t*t*d);
            }
        }
        }
    } else throw FeatureError("unknown deformation kind");

    auto mesh = std::make_shared<cc::kernel::MeshData>();
    mesh->vertices.reserve(points.size() * size_t(sides) + 2 * size_t(sides+1));
    mesh->indices.reserve((points.size()-1) * size_t(sides) * 6 + size_t(sides) * 6);
    V x = V::Zero(), previous = V::Zero();
    double length = 0, minimumBend = std::numeric_limits<double>::infinity();
    for (size_t i = 0; i < points.size(); ++i) {
        const V t = unit(points[std::min(i+1, points.size()-1)] - points[i ? i-1 : 0]);
        if (!i) x = t.unitOrthogonal();
        else {
            // Parallel transport keeps the cross-section stable through bends and inflections.
            x = Eigen::Quaterniond::FromTwoVectors(previous, t) * x;
            length += (points[i] - points[i-1]).norm();
        }
        x = unit(x - t*x.dot(t));
        previous = t;
        const V y = t.cross(x);
        for (int k = 0; k < sides; ++k) {
            const double angle = 2*pi*k/sides;
            const V n = x*std::cos(angle) + y*std::sin(angle), p = points[i] + radius*n;
            mesh->vertices.push_back({float(p.x()), float(p.y()), float(p.z()), float(n.x()), float(n.y()), float(n.z())});
            if (i) {
                const uint32_t a = uint32_t((i-1)*sides+k), b = uint32_t((i-1)*sides+(k+1)%sides);
                const uint32_t c = uint32_t(i*sides+k), d = uint32_t(i*sides+(k+1)%sides);
                mesh->indices.insert(mesh->indices.end(), {a,b,c,b,d,c});
            }
        }
        if (i && i+1 < points.size()) {
            const V a = points[i]-points[i-1], b = points[i+1]-points[i];
            const double cross = a.cross(b).norm();
            if (cross > 1e-12) minimumBend = std::min(minimumBend, a.norm()*b.norm()*(a+b).norm()/(2*cross));
        }
    }
    // Separate cap normals, welded by position when written as a mesh body/STL.
    for (int end = 0; end < 2; ++end) {
        const size_t ring = end ? points.size()-1 : 0;
        const V n = end ? unit(points.back()-points[points.size()-2]) : unit(points[0]-points[1]);
        const V p = points[ring];
        const uint32_t center = uint32_t(mesh->vertices.size());
        mesh->vertices.push_back({float(p.x()),float(p.y()),float(p.z()),float(n.x()),float(n.y()),float(n.z())});
        for (int k = 0; k < sides; ++k) {
            auto v = mesh->vertices[ring*size_t(sides)+size_t(k)];
            v.nx=float(n.x()); v.ny=float(n.y()); v.nz=float(n.z()); mesh->vertices.push_back(v);
        }
        for (int k = 0; k < sides; ++k) {
            const uint32_t a=center+1+uint32_t(k), b=center+1+uint32_t((k+1)%sides);
            if (end) mesh->indices.insert(mesh->indices.end(), {center,a,b});
            else mesh->indices.insert(mesh->indices.end(), {center,b,a});
        }
    }
    mesh->faces.push_back({0,uint32_t(mesh->indices.size()),0});
    mesh->computeBounds();
    mesh->deflection = radius * (1-std::cos(pi/sides));
    if (minimumBend <= radius) warnings.push_back("Bend radius is below tube radius; the envelope may self-intersect.");
    DeformationSample out;
    out.mesh = mesh;
    out.centerline.reserve(points.size());
    for (const V& p : points) out.centerline.push_back({p.x(),p.y(),p.z()});
    out.info = {{"kind",kind},{"length_mm",length},{"span_mm",span},{"diameter_mm",2*radius},
                {"analytic_length_mm",analyticLength},
                {"minimum_bend_radius_mm",std::isfinite(minimumBend) ? Json(minimumBend) : Json(nullptr)},
                {"bounds_min_mm",mesh->boundsMin},{"bounds_max_mm",mesh->boundsMax},
                {"triangles",mesh->triangleCount()},{"vertices",mesh->vertices.size()}, {"warnings",warnings},
                {"sample_ms",std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-started).count()}};
    if (!physics.empty()) out.info["physics"] = std::move(physics);
    return out;
}

TopoDS_Shape deformationShape(const cc::kernel::MeshData& mesh)
{
    std::vector<std::array<double,3>> vertices;
    std::vector<std::array<int,3>> triangles;
    vertices.reserve(mesh.vertices.size()); triangles.reserve(mesh.indices.size()/3);
    for (const auto& v : mesh.vertices) vertices.push_back({v.px,v.py,v.pz});
    for (size_t i=0; i<mesh.indices.size(); i+=3) triangles.push_back({int(mesh.indices[i]),int(mesh.indices[i+1]),int(mesh.indices[i+2])});
    return cc::kernel::meshShape(vertices,triangles);
}

namespace features {
FeatureType makeDeformationType()
{
    FeatureType t;
    t.type="deformation"; t.namePrefix="Deformation"; t.standalone=true;
    t.validate=[](const Json& data, const Definition&) {
        if (!data.contains("recipe")) throw FeatureError("deformation needs a recipe");
        // Local anchors may coincide while belonging to different, separated occurrences.
        // Only the placed recipe can validate that geometry.
        auto recipe=data.at("recipe");
        bool attached=false;
        for (auto& a : recipe.at("anchors")) {
            vector(a.at("point"));
            attached = attached || a.contains("occurrence");
            a.erase("occurrence");
        }
        const auto placed=placedDeformation(recipe,nullptr,nullptr,true);
        positive(placed.at("diameter"));
        bounded(placed,"sides",12,6,32); bounded(placed,"samples",24,4,4096);
        if (!attached) sampleDeformation(placed);
    };
    t.build=[](BuildContext& ctx) {
        if (ctx.feature.data.contains("attachment_error")) throw FeatureError(ctx.feature.data["attachment_error"].get<std::string>());
        const auto world=ctx.feature.data.contains("world_recipe") ? ctx.feature.data["world_recipe"]
            : placedDeformation(ctx.feature.data.at("recipe"),nullptr);
        const auto sample=sampleDeformation(world);
        const auto id=ctx.addBody(deformationShape(*sample.mesh));
        auto b=std::make_shared<Body>(*ctx.state.body(id));
        b->name=ctx.feature.name; b->look=world.value("color",std::string("#8393a2"));
        ctx.state.replaceBody(id,b);
        ctx.record.details=sample.info;
        for (const auto& warning : sample.info["warnings"]) ctx.warn(warning.get<std::string>());
    };
    return t;
}
}
} // namespace cc::doc
