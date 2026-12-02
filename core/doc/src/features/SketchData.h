#pragma once

// The sketch feature's data <-> the solver's sketch.
//
//   {"plane": "XY" | <plane feature>,
//    "points": {"p1": [x, y], ...},                     solved positions, mm (numbers)
//    "curves": [
//      {"id": "c1", "type": "line",   "p0": "p1", "p1": "p2"},
//      {"id": "c2", "type": "circle", "center": "p3", "radius": 5.0},
//      {"id": "c3", "type": "arc",    "center": "p4", "start": "p5", "end": "p6"},   counter-clockwise
//      ... any curve may have "construction": true],
//    "constraints": [{"id": "k1", "type": "coincident", "refs": ["p2", "c3"], "flip": 1}, ...],
//    "dimensions": [{"id": "k2", "type": "distance", "refs": ["c1"], "value": "d1",
//                    "orient": "aligned" | "horizontal" | "vertical", "driven": false,
//                    "flip": 1, "at": [x, y]}, ...],                      "at": where its label sits
//    "nextId": 7}
//
// "O" is the origin, "X" and "Y" the axes. Dimension values are expressions (they become model
// parameters d1, d2, ... like every feature dimension).
//
// Curves written with inline coordinates instead of point ids (the Phase 1 form,
// {"type": "line", "p0": [x, y], ...} with expressions) still work: their points are fixed at
// the evaluated coordinates, and an "arc3" (p0, mid, p1) becomes an arc.

#include "cc/doc/Feature.h"
#include "cc/doc/Model.h"
#include "cc/sketch/Sketch.h"
#include "cc/sketch/Solver.h"

#include <TopoDS_Shape.hxx>
#include <gp_Ax3.hxx>

#include <array>

#include <functional>
#include <set>
#include <string>

namespace cc::doc::features {

using FieldEval = std::function<double(const Json& field, UnitKind unit)>;

// Projected geometry, in sketch coordinates: a piece of a body's edge, silhouette or section (or a stored curve).
struct ProjectedCurve {
    // line | circle | arc | ellipse | conic | bspline | point; fit_spline (stored curves of older files: through its
    // points); earc (an elliptical arc, only inside the clean pass: it leaves as an ellipse or conics)
    std::string kind;
    std::vector<std::array<double, 2>> points;   // line, arc, conic: the ends (arc: counter-clockwise); bspline: its poles;
                                                 // fit_spline: through; point: points[0]
    std::array<double, 2> center{};              // circle, arc, ellipse, earc
    double radius = 0;                           // circle, arc; ellipse, earc: the minor radius
    std::array<double, 2> major{};               // ellipse, earc: the end of the major axis
    std::array<double, 2> apex{};                // conic: where its end tangents meet
    double rho = 0.5;                            // conic (0..1; 0.5 a parabola)
    int degree = 3;                              // bspline
    std::vector<double> knots;                   // bspline: 0..1, with multiplicities (poles + degree + 1 of them)
    std::vector<double> weights;                 // bspline: empty when polynomial
    double t0 = 0, t1 = 0;                       // earc: its range, counter-clockwise from the major axis
    bool construction = false;   // (stored curves: an assembly sketch's construction lines)
    // Where it came from, for ids that stay: "e:<edge key>" (an edge, by its faces' names), "s:<face>:<n>" (a
    // silhouette), "x:<face>" (a section), "r<i>.<n>" (the i-th picked edge), "v<i>.<n>" (a picked vertex), "h:<n>"
    // (a hidden-line outline).
    std::string tag;
    int k = -1;   // its id: "<projection>.<k>" (-1: its place in the list)
    // More names for its points: "<projection>.<k>.<first>" also means "<projection>.<k>.<second>" (an older
    // file's fit spline, matched to what it is now: its last point is this one's end).
    std::vector<std::pair<std::string, std::string>> aliases;
};
// Stored curves (a projection's "curves": an assembly's reference sketch, taken into a part) <-> JSON:
//   {"kind", "points": [[u, v], ...], "center": [u, v], "radius", "construction"}, numbers rounded to 1e-9 mm;
//   ellipse: "center", "major" (the major axis' end), "radius" (minor); conic: "points" (ends), "apex", "rho";
//   bspline: "points" (poles), "degree", "knots", "weights" (absent: polynomial).
Json projectedCurveJson(const ProjectedCurve& c);
ProjectedCurve projectedCurveFrom(const Json& j);
// A solved sketch's curves (and lone points), in its own coordinates, as stored curves: exactly (lines, circles, arcs,
// ellipses and conics as they are; splines as B-splines with their own knots).
std::vector<ProjectedCurve> sketchCurvesOf(const SketchGeometry& g);
// Resolves a projection entry to curves:
//   {"id", "body", "edges": [<edge ref> | index, ...], "face": <face ref> | index, "vertices": [<vertex ref> | index, ...],
//    "intersect": bool, "whole": bool, "outline": bool, "made": [...]}
//   (a vertex: a fixed point of the sketch, "<id>.<k>", no curve)
//   {"id", "curves": [<stored curve>, ...], "locked": true}   (an assembly's sketch, taken in: no body; locked: can't be removed)
//   Either form may have "construction": true (its curves made as construction: Project's / Intersect's Construction).
//   "linked": false on a new entry (Projection Link off): sketch.edit projects it once, there and then, and stores what it
//   gave as "curves" (each with its "k"), its body and picks dropped: plain fixed geometry that no longer follows the body.
// What each gives (docs/solidcraft/projection.md 4.4): edges, those edges exactly (one seen end on, a point); face, its
// boundary without seams, and its silhouettes; whole, every real edge of the body (seams and the splits of one surface
// left out) and every face's silhouettes, once; outline, only the boundary of the body's shadow on the plane;
// intersect, where the body cuts the plane. Overlaps are merged and ends that nearly meet are made one.
// Edges and faces are persistent references (bindProjections makes them from indices; plain
// indices, the Phase 3 form, are still read), found again in `state` (the model before the sketch).
// Each curve's k is kept from the entry's "made" (what the last edit of the sketch gave: by source, else by where it
// was), so a constraint on one stays on it when the model before the sketch changes. Without "made" (a sketch from
// before), k is matched to what the old projector gave (legacyProjectOntoSketch). Results are cached.
using Projector = std::function<std::vector<ProjectedCurve>(const Json& projection)>;
// A Pierce relation resolves one finite curve's isolated crossings (or an infinite datum axis).
// The initial crossing is nearest `near`; `pierce_parameter` preserves its parameter branch.
struct PiercePoint {
    std::array<double, 2> point;
    double parameter = 0;
};
PiercePoint piercePoint(const ModelState& state, const Json& source, const gp_Ax3& frame);
bool hasSketchReferences(const Json& data);
std::vector<ProjectedCurve> projectOntoSketch(const ModelState& state, const Json& projection, const gp_Ax3& frame);
// "made" for a projection entry from what it gives now: [{"k", "tag", "kind", "at": [[u, v], ...], "r"?}, ...].
Json madeOf(const std::vector<ProjectedCurve>& curves);
// The projector before the rewrite (lines, circles parallel to the plane, else 25-point fit splines; ids by list
// position), frozen: older sketches' ids are matched against what it gives. Never changed.
std::vector<ProjectedCurve> legacyProjectOntoSketch(const ModelState& state, const Json& projection, const gp_Ax3& frame);
// Cache counters (for tests): projections worked out, and found ready.
struct ProjectionCacheStats {
    long misses = 0, hits = 0;
};
ProjectionCacheStats projectionCacheStats();
// Turns the indices in projection entries into persistent references against `state`.
void bindProjections(Json& projections, const ModelState& state);

// structureOnly: check ids, references and types without trusting the values (validation,
// before the expressions can be evaluated).
// Projections need `project` (the bodies before the sketch); without it they are left out.
// Constraints and dimensions on projected geometry that isn't there now (the model changed under it) are left out, not
// an error: their ids go in `skipped` (they stay in the data, and hold again when it's back).
cc::sketch::Sketch parseSketch(const Json& data, const FieldEval& eval, bool structureOnly = false,
                               const Projector* project = nullptr,
                               std::vector<std::string>* skipped = nullptr);   // throws FeatureError

// A straight text's extent, from its anchor along its baseline (x) and up (y), unrotated, mm: [x0, y0, x1, y1]. (Its
// box: four corner points held at these from the anchor, turned by its angle: Fusion's construction box round it, to
// dimension, "box_points".) Cached by text, font, style and height.
std::array<double, 4> textExtent(const std::string& text, const std::string& font, bool bold, bool italic, double height);

// Positions, radii and branch choices from a solved sketch, back into the data.
void storeSolution(Json& data, const cc::sketch::Sketch& sketch);

// Every id the data uses (points, curves, constraints, dimensions).
std::set<std::string> sketchIds(const Json& data);

UnitKind dimensionUnit(const Json& dim);

// ---- Editing (the sketch.edit op) ----
//
//   {"add": {"points": {"$a": [x, y]}, "curves": [...], "constraints": [...], "dimensions": [...]},
//    "remove": [ids],              cascades: a point's curves, a curve's lone points, and the
//                                  constraints and dimensions that refer to any of them
//    "move": {"p3": [x, y]},       new start positions (the solve then moves what it must)
//    "patch": {"c2": {"construction": true}, "k4": {"driven": true}},
//    "values": {"k4": "12 mm"},    dimension values
//    "drag": [{"point": "p3", "to": [x, y]}],
//    "redundant": "driven" | "error"}     what to do with an added dimension the sketch already
//                                  determines: a driven (reference) dimension (the default), or refuse it
//
// What an added constraint or dimension comes to (SolidCraft's policy): one that adds nothing but
// holds (redundant: "parallel" on a rectangle's sides) is kept, and the result names what it
// follows from; one that can't hold with the rest (a conflict) refuses the edit, naming the
// constraints and dimensions it conflicts with (FeatureError::related). An added constraint with
// "infer": true (what a drawing tool's snaps and shape suggest) is dropped instead, quietly, if it
// is redundant or conflicts: one at a time, the latest first, until the rest hold.
//
// Added items without an id, or with a "$name" id, get fresh ids ("p7", "c8", "k9"), and
// "$name" references among the added items are rewritten; `ids` maps each "$name" to its id.
struct SketchEdit {
    Json data;                        // the new data (dimension values not yet bound)
    Json ids = Json::object();        // "$name" -> id
    std::vector<std::string> added;   // ids of the added constraints and dimensions
    std::vector<std::string> inferred;   // ... of those, the constraints added with "infer"
    Json made = Json::array();        // per "make" tool: the points, curves, dimensions it added
    // Dimensions whose parameter should be the first's ("linked" offsets): (dimension, source).
    std::vector<std::pair<std::string, std::string>> linked;
    // Dimensions a scale changed: (dimension, factor); their parameters are scaled after binding.
    std::vector<std::pair<std::string, double>> scaled;
};
//    "make": [{"type": "slot", "center0": [x, y] | id, "center1": ..., "width": expr}, ...]
//        tools that add several things: slot, polygon (center, vertex, sides, inscribed),
//        tangent_arc (from: curve, to: [x, y] | id, at?: end point), fillet (point, radius),
//        trim (curve, at: [x, y]), mirror (items, line), offset (items, distance),
//        break (curve, at), transform (items, move: [dx, dy], rotate: radians, scale: factor,
//        center: [x, y] | id, copy: bool)
SketchEdit applySketchEdit(const Json& data, const Json& args);   // throws FeatureError
// A sketch's projected curves as data ({"points", "curves"}): what the make tools (trim,
// extend, break) cut against and meet, though they aren't the sketch's to change. Added to the
// data for a make ("_context" curves) and taken out after.
Json projectedContext(const cc::sketch::Sketch& solved);
void addContext(Json& d, const Json& context);
void dropContext(Json& d, const Json& context);
void applySketchMakes(Json& d, const Json& makes, const std::function<std::string(const char*)>& fresh,
                      SketchEdit& out);

struct SketchSolveReport {
    cc::sketch::SolveResult result;
    std::vector<std::string> madeDriven;   // added dimensions turned into reference dimensions
    std::vector<std::string> redundant;    // added constraints kept though they add nothing
    std::vector<std::string> dropped;      // inferred constraints left out (redundant or in conflict)
};
// Solves the data in place (positions, radii, flips). Throws FeatureError (its `related` the
// conflicting ids) when the edit adds a constraint or dimension that conflicts with the sketch,
// or makes it unsolvable where it wasn't (`before`: what failed before the edit). `inferred`: the
// added constraints to drop rather than refuse the edit for (they're taken out of `data`).
//
// SolidCraft's way of keeping the sketch as it is (not for drags): new dimension values are
// reached by continuation (cc::sketch::SolveOptions::continuation), and the edit is refused, the
// sketch left as it was, if it would throw points far away (over 1000 times the sketch's size) or
// shrink a curve to nothing; and with `valueEdit` (dimension values changed) if it would turn the
// sketch over (a corner, a triangle, a side: "the new values would flip the sketch over").
SketchSolveReport solveSketchEdit(Json& data, const FieldEval& eval, const std::vector<std::string>& added,
                                  const std::vector<cc::sketch::DragTarget>& drag, bool redundantToDriven,
                                  const std::set<std::string>& before, const Projector* project = nullptr,
                                  const std::vector<std::string>& inferred = {}, bool valueEdit = false);

} // namespace cc::doc::features
