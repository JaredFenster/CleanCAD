#pragma once

// Where bodies overlap (Inspect > Interference, d.interference) and how near they come (d.clearance). Nothing here changes
// the model. Runs anywhere: the dialog keeps it off the UI thread, and `cancel` stops it part-way.
//
// Interference, step by step:
//   1. Broad: each body's tight box (cc/kernel/Bounds.h, of its shape as built, carried to where it's placed); pairs whose
//      boxes don't meet are never looked at (boxes swept along their longest axis).
//   2. Skipped without a look: two bodies of one inserted / imported part (one occurrence of a bought servo: its screws in
//      its case are the vendor's), unless `withinParts`; pairs the design allows (allowed overlaps, below); surfaces.
//   3. Cached: a pair whose two shapes and relative placement are as at a check before has that check's answer at once.
//   4. Middle: their triangles (cc/kernel/Proximity.h). Further apart than both meshes' margins: their faces are apart, so
//      either one is inside the other (a point of it in the other: the overlap is all of it, its exact volume) or nothing.
//   5. Exact: the rest (bodies that touch or cross) by a boolean common, on copies, each pair on a thread of its own, a
//      kernel fault naming the pair. A mesh body never goes to a boolean (OCCT faulted on them): mesh pairs' overlap is
//      the volume their triangles share (approximate, method "mesh").
// Faces that only touch don't count, as Fusion's default.
//
// Allowed overlaps (Definition extras "allowed_overlaps", op design.extra; d.allow_overlap): [{"a": side, "b": side,
// "reason"}], a side {"kind": "body" | "occurrence" | "component", "id"} (a body id or "<body>@<path>"; an occurrence path,
// nested ones in it too; a component id, every instance of it). A pair with one side on each is allowed.

#include "cc/doc/Regen.h"

#include <TopoDS_Shape.hxx>
#include <gp_Trsf.hxx>

#include <array>
#include <atomic>
#include <functional>
#include <string>
#include <vector>

namespace cc::doc {

class LiveAssembly;

struct InterferenceItem {
    std::string object;   // the view's id: "<body>", or "<body>@<occurrence path>"; a polyline / curve: its name
    std::string body;
    std::string path;
    TopoDS_Shape shape;   // where it is in the world
    TopoDS_Shape local;   // as built (its component's coordinates): shape is local moved by `place`
    gp_Trsf place;
    // Bodies of one part (an inserted design's or an imported file's bodies in one occurrence) share it; "": its own.
    std::string group;
    // The components it's in: its body's own, then each occurrence's on the way up (for allowed overlaps).
    std::vector<std::string> components;
    enum class Kind { Solid, Mesh, Surface, Curve, Polyline } kind = Kind::Solid;
    // A polyline (d.clearance's): its points (world) and its tube's radius.
    std::vector<std::array<double, 3>> points;
    double radius = 0;
};

struct InterferenceHit {
    std::string a, b;     // objects, as above
    double volume = 0;    // mm^3 (method "mesh": from the triangles; NaN: an open mesh, no volume to say)
    TopoDS_Shape overlap; // (exact and contained only)
    std::string method;   // exact | contained | mesh
    bool cached = false;
    std::string allowed;  // allowed by the design: the reason ("" none given), else not set
    bool isAllowed = false;
};

struct InterferenceFailure {
    std::string a, b, error;
};

struct AllowedSide {
    std::string kind;   // body | occurrence | component
    std::string id;
};
struct AllowedOverlap {
    AllowedSide a, b;
    std::string reason;
};
std::vector<AllowedOverlap> allowedOverlaps(const Definition& def);
bool allowedMatch(const AllowedSide& side, const InterferenceItem& item);

struct InterferenceOptions {
    bool withinParts = false;    // check bodies of one part against each other too
    bool reportAllowed = false;  // check allowed pairs too, reported apart (InterferenceReport::allowed)
    bool changedOnly = false;    // only pairs with a body changed / moved since the last check under `scope`
    bool exact = true;           // false: B-rep pairs that cross by their triangles too (fast, approximate)
    int threads = 0;             // 0: the cores, up to 8
    double minVolume = 1e-6;     // mm^3: less is touching
    std::vector<AllowedOverlap> allowed;
    std::string scope;           // whose "last check" changedOnly means (a document)
    const std::atomic<bool>* cancel = nullptr;
    std::string label = "Checking interference";   // the progress board's card ("" none)
};

struct InterferenceStats {
    int bodies = 0, pairs = 0;   // pairs: boxes meet
    int samePart = 0, allowed = 0, surfaces = 0, unchanged = 0;
    int cached = 0, apart = 0, contained = 0, exact = 0, mesh = 0, failed = 0;
    int threads = 1;
    double seconds = 0;
};

struct InterferenceReport {
    std::vector<InterferenceHit> hits;       // the biggest first
    std::vector<InterferenceHit> allowed;    // reportAllowed: allowed pairs that do overlap
    std::vector<InterferenceFailure> failed; // pairs the kernel couldn't do (named), left out of hits
    InterferenceStats stats;
    bool cancelled = false;
};

// Every body as placed, each placement once; `live`: where what's being dragged is now.
std::vector<InterferenceItem> interferenceItems(const RegenResult& r, const LiveAssembly* live);

InterferenceReport checkInterference(const std::vector<InterferenceItem>& items, const InterferenceOptions& options);

// (As before: every pair, parts' own too, nothing allowed.)
std::vector<InterferenceHit> findInterference(const std::vector<InterferenceItem>& items, const std::atomic<bool>* cancel = nullptr);

// ---- Clearance -------------------------------------------------------------------------------------------------------
// How near things come: solids, surfaces, meshes, curves (edges, sketch curves: InterferenceItem::Kind::Curve with `local`
// the edges), polylines (tubes of `radius` round points). Same broad phase, skipping and cache as interference. Distances
// from the triangles / segments, then exact on the B-rep (BRepExtrema on the faces / edges where the triangles say the
// nearest is) when both sides have it and `exact`; method says which.
struct ClearanceOptions {
    double minGap = -1;          // >= 0: every pair nearer than this; < 0: the `closest` nearest pairs
    double penetrationStep = 0;  // mm: opt-in centreline sampling for tube/solid signed depth (0: surface gap only)
    int closest = 10;
    bool withinParts = false, reportAllowed = false, exact = true;
    std::vector<std::string> of;   // only pairs with one of these objects on a side (empty: every pair)
    int threads = 0;
    std::vector<AllowedOverlap> allowed;
    const std::atomic<bool>* cancel = nullptr;
    std::string label = "Checking clearance";
};

struct ClearanceRow {
    std::string a, b;
    double distance = 0;          // mm, less both tubes' radii; 0: touching or overlapping
    std::array<double, 3> pa{0, 0, 0}, pb{0, 0, 0};   // the nearest points (on a tube's centre line)
    std::string method;           // exact | mesh
    std::string contact;          // "" apart | touching | overlapping (overlapping: from the triangles)
    double depth = 0;             // overlapping: how deep (triangle corners), mm
    bool cached = false;
    bool isAllowed = false;
    std::string allowed;
};

struct ClearanceReport {
    std::vector<ClearanceRow> rows;      // nearest first
    std::vector<ClearanceRow> allowed;
    std::vector<InterferenceFailure> failed;
    InterferenceStats stats;
    bool cancelled = false;
};

ClearanceReport checkClearance(const std::vector<InterferenceItem>& items, const ClearanceOptions& options);

// Forget every cached pair (tests, timing).
void clearInterferenceCache();

} // namespace cc::doc
