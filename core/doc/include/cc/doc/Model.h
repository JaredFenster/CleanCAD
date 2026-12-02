#pragma once

// The model state after a feature: bodies, sketch geometry, datums. Immutable once built and
// shared between regenerations (a feature that didn't change reuses the state it built).

#include "cc/doc/Naming.h"
#include "cc/sketch/Sketch.h"

#include <TopoDS_Edge.hxx>
#include <TopoDS_Face.hxx>
#include <TopoDS_Shape.hxx>
#include <gp_Ax1.hxx>
#include <gp_Ax3.hxx>
#include <gp_Dir.hxx>
#include <gp_Pnt.hxx>
#include <gp_Pnt2d.hxx>
#include <gp_Trsf.hxx>

#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace cc::doc {

struct Body {
    Body() = default;
    Body(const Body& other);
    Body& operator=(const Body& other);
    Body(Body&&) = default;
    Body& operator=(Body&&) = default;
    // No inside: an open shell of faces (the Surface tab), not a mesh.
    bool isSurface() const;
    // Geometry-aware label; the stored BodyN name remains a legacy reference alias.
    std::string defaultName() const;
    std::string id;          // stable across regenerations: "<feature id>.b<k>"
    std::string name;        // default display name ("Body1"); renames live in the definition
    TopoDS_Shape shape;      // a solid
    std::string createdBy;   // feature id
    FaceNamesPtr names;      // persistent face names (docs/phase4/NAMING.md)
    std::string owner;       // the component it belongs to (its coordinates); empty: the root
    bool component = false;  // owner isn't the root (what the browser files under Components)
    // How it looked where it came from (an inserted / derived design, an imported file): "#rrggbb", and faces by
    // topology index. This design's own Appearance goes over them.
    std::string look;
    Json surface = Json::object();
    std::map<int, Json> faceSurfaces;
    Json decals = Json::array(); // embedded face attachments inherited from a linked part
    std::vector<std::pair<int, std::string>> faceLooks;

    // Faces / edges / vertices in topology-index order with names and adjacency (built once).
    std::shared_ptr<const Topology> topology() const;
    NamedShape named() const { return {shape, names}; }

private:
    // Lazy cache snapshots are copied under the same lock that publishes topology(). Public shape/data fields are immutable
    // after publication; the compiler-generated copy raced a first topology query on another thread.
    mutable std::shared_ptr<const Topology> m_topology;
    mutable TopoDS_Shape m_topologyOf;
    mutable FaceNamesPtr m_topologyNames;
};

struct Profile {
    TopoDS_Face face;        // planar region, in world coordinates
    gp_Pnt2d sample;         // a point inside it, in sketch coordinates
    double area = 0;
    // How deep it's nested (SolidCraft's rule): every closed loop is a profile less the loops
    // directly inside it, so the regions of one connected group of curves (crossing or touching)
    // are all at one level, and a group lying inside a region is one deeper. A circle inside a
    // rectangle: the ring 0, the disc 1; two overlapping circles: all three regions 0.
    int depth = 0;
    // As older versions had it (regions next to the outside 0, each region across a curve from
    // them one more): what a feature that never had its profiles fixed ("auto", in old files) took.
    int legacyDepth = 0;
    std::string text;        // a glyph of this sketch text (its id); empty: a region of curves
    // The sketch curve id of each edge of `face` (shared by a sketch's profiles), for naming.
    std::shared_ptr<const FaceNames> edgeTags;
};

// Sketch text as drawn: glyph outlines (sketch coordinates, relative to the anchor point, so a
// drag preview can move them with it).
struct SketchText {
    std::string id, anchor;
    std::vector<std::vector<std::array<double, 2>>> outlines;
    double lo[2] = {0, 0}, hi[2] = {0, 0};   // their box, relative to the anchor
};

struct SketchGeometry {
    std::string featureId;
    gp_Ax3 frame;                         // sketch plane: origin, normal, x direction
    std::vector<TopoDS_Edge> edges;       // non-construction curves, world coordinates
    std::vector<TopoDS_Edge> construction;
    std::vector<std::string> edgeCurves;  // the curve id of each entry of edges
    std::vector<std::string> constructionCurves;
    std::vector<Profile> profiles;
    std::vector<SketchText> texts;

    // The solved sketch (sketch coordinates) and what the solver said about it.
    std::shared_ptr<const cc::sketch::Sketch> solved;
    bool solvedOk = true;
    int dof = 0;
    std::vector<std::string> freePoints, freeCurves, failed, redundant;
    std::map<std::string, std::vector<std::string>> impliedBy;   // a redundant one: what it follows from
};

// The closed regions of a solved sketch's curves (not its text), as a sketch feature finds them:
// for showing a sketch while it's dragged, before it's regenerated.
std::vector<Profile> sketchProfiles(const cc::sketch::Sketch& sketch, const gp_Ax3& frame);

struct Datum {
    std::string id;
    gp_Ax3 frame;
};

// A construction axis (a line) or point.
struct DatumAxis {
    std::string id;
    gp_Ax1 axis;
};
struct DatumPoint {
    std::string id;
    gp_Pnt point;
};

// What a boolean feature added or removed (an extrude's prism, a hole's drill): mirrors and
// patterns of features apply copies of it.
struct FeatureTool {
    NamedShape shape;
    std::string op;          // join | cut | intersect | new | dressup
    std::vector<std::string> bodies;   // the bodies it applied to
    // op "dressup" (a fillet, a chamfer, a mirror or pattern: no tool of its own): each body it changed, before and after
    // (before null: a body it made). A pattern or mirror of it copies what it took away and what it added, and what it made.
    std::vector<std::pair<TopoDS_Shape, TopoDS_Shape>> changes;
};

// A cosmetic thread on a cylindrical face (drawn and reported; a modelled one is geometry).
struct CosmeticThread {
    std::string feature;
    Json face;               // stored reference
    std::string designation; // "M6x1"
    double diameter = 0, pitch = 0, length = 0;
    double offset = 0;       // from the end of the face it starts at
    bool fromEnd = false;    // that end: false the cylinder's start, true its far end
    bool internal = false, rightHanded = true;
};

// Where a cosmetic thread lies now, a piece per face it landed on: what the view draws (the body's coordinates).
struct ThreadFace {
    std::string body;
    int topo = 0;
    size_t thread = 0;                  // its index in ModelState::threads
    std::array<double, 3> origin{}, direction{};   // the axis, at the start of the face
    double radius = 0, pitch = 0, start = 0, end = 0;   // start, end: along the axis from origin
    bool internal = false, rightHanded = true;
};

// A picture in the model (features/Picture.cpp).
struct Picture {
    std::string feature;
    gp_Ax3 frame;                      // its middle; x along its width, y up it, z out of it
    double width = 0, height = 0, opacity = 1;
    bool isDecal = false;
    std::string body;                  // a decal's
    std::vector<int> faceTopo;
};

// Sheet metal (features/SheetMetal.cpp).
struct SheetRule {
    double thickness = 1, radius = 1, k = 0.44;
};
struct SheetBend {
    gp_Pnt a, b;             // its line in the flat, across the middle of the bend's flat zone
    double angle = 0, radius = 0;
};
struct SheetInfo {
    double thickness = 1, radius = 1, k = 0.44;
    bool flat = false, isPattern = false;
    TopoDS_Shape folded, unfolded;                                  // while unfolded
    std::vector<std::pair<TopoDS_Face, gp_Trsf>> flatPieces;        // each flat stretch, and how it got there
    gp_Dir flatNormal;
    std::vector<SheetBend> bends;
};

struct ModelState {
    std::vector<std::shared_ptr<const Body>> bodies;                   // in creation order
    std::map<std::string, std::shared_ptr<const SketchGeometry>> sketches;   // by feature id
    std::map<std::string, Datum> planes;                               // construction planes by feature id
    std::map<std::string, DatumAxis> axes;                             // construction axes
    std::map<std::string, DatumPoint> points;                          // construction points
    std::map<std::string, gp_Ax3> jointOrigins;                        // Joint Origin features
    std::map<std::string, Picture> pictures;                           // canvases and decals by feature id
    SheetRule sheetRule;                                               // the latest Sheet Metal Rule
    std::map<std::string, SheetInfo> sheets;                           // sheet metal bodies by id
    struct WeldMember {
        std::string profile;
        double length = 0;
    };
    std::map<std::string, WeldMember> weldMembers;                     // weldment members by body id: the cut list
    std::map<std::string, FeatureTool> tools;                          // by feature id
    std::vector<CosmeticThread> threads;
    int bodyCounter = 0;                                               // for default names Body1, Body2, ...
    uint64_t key = 0;                                                  // cache key of the regeneration step that built it

    const Body* body(const std::string& id) const;
    void replaceBody(const std::string& id, std::shared_ptr<const Body> b);   // nullptr removes
};

// Every cosmetic thread as it lands on the model now.
std::vector<ThreadFace> threadFaces(const ModelState& state);
// The same, moved by `t` (where an occurrence puts its body).
ThreadFace transformed(const ThreadFace& f, const gp_Trsf& t);
// The radius a drawing draws it at: a bolt's minor, a nut's major. (`nominal`: the size's major diameter.)
double drawnThreadRadius(const ThreadFace& f, double nominal);

// A hole's place on a flat face held at distances from straight edges (Hole's "references", SolidCraft's reference edges):
// `at` (where it was picked: which side of each edge it's on) moved in the face's plane (through `origin`, square to
// `normal`), square to each line (a point on it, its direction), until it's `distances[k]` from line k. False (`why` says
// why): two lines parallel, or one square to the plane.
bool holeReferencePlace(const gp_Pnt& at, const gp_Pnt& origin, const gp_Dir& normal,
                        const std::vector<std::pair<gp_Pnt, gp_Dir>>& lines, const std::vector<double>& distances, gp_Pnt& out,
                        std::string* why = nullptr);

// A spline fillet's radius at t (0..1) along its edge: the uniform clamped B-spline (degree min(3, n - 1)) on its control
// radii [radius, radii..., radius2] (Fillet's "kind": "spline"; five of them: a cubic of two spans).
double filletSplineRadius(const std::vector<double>& controls, double t);

// "XY" / "XZ" / "YZ" (Z-up world: XY is the ground, XZ the front, YZ the right side).
bool standardPlane(const std::string& name, gp_Ax3& out);

} // namespace cc::doc
