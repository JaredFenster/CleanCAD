#pragma once

// Helpers shared by feature implementations.

#include "cc/doc/Feature.h"
#include "cc/doc/Naming.h"
#include "cc/kernel/Ops.h"

#include <TopTools_DataMapOfShapeShape.hxx>
#include <TopoDS_Edge.hxx>
#include <TopoDS_Shape.hxx>
#include <TopoDS_Solid.hxx>
#include <TopoDS_Wire.hxx>
#include <gp_Ax2.hxx>
#include <gp_Ax3.hxx>

#include <optional>
#include <string>
#include <vector>

namespace cc::doc::features {

// Solids in a shape, largest volume first.
std::vector<TopoDS_Solid> solidsOf(const TopoDS_Shape& s);
// Merges coplanar / co-cylindrical faces and collinear edges left by booleans.
TopoDS_Shape unify(const TopoDS_Shape& s);
bool boxesTouch(const TopoDS_Shape& a, const TopoDS_Shape& b, double gap = 1e-4);
double volumeOf(const TopoDS_Shape& s);
double boxDiagonal(const std::vector<TopoDS_Shape>& shapes);

enum class BoolOp { Fuse, Cut, Common };
TopoDS_Shape boolean(BoolOp op, const TopoDS_Shape& a, const TopoDS_Shape& b);
TopoDS_Shape fuseAll(const std::vector<TopoDS_Shape>& shapes);

// Runs a kernel op (in the guard process when `guarded`) and names the result's faces from the
// inputs' names through its history; faces it generates are "<fid>:<tag>(<source>)".
NamedShape kernelOp(const cc::kernel::OpRequest& req, const std::vector<NamedShape>& inputs,
                    const std::string& fid, const std::string& tag, bool guarded);
// Booleans with names (object first, then the tools), unified afterwards.
NamedShape booleanNamed(BoolOp op, const NamedShape& object, const std::vector<NamedShape>& tools,
                        const std::string& fid);
NamedShape fuseAllNamed(const std::vector<NamedShape>& shapes, const std::string& fid);
// Whether booleans run in the guard (CLEANCAD_GUARD_BOOLEANS=1; fillet / chamfer / shell always do).
bool guardBooleans();
bool commonKnotSections(std::vector<TopoDS_Wire>& wires, double tol, Json* details = nullptr,
                        TopTools_DataMapOfShapeShape* origins = nullptr);

// Curves as one connected chain (sketch curves or edges). Throws FeatureError if they don't join.
TopoDS_Wire chainWire(BuildContext& ctx, const Json& refs, const std::string& field);

// Participant bodies of a feature: data["bodies"] (ids or names), default every body.
std::vector<const Body*> participants(const BuildContext& ctx, const Json& data, const char* key = "bodies");
// Replaces body `b` with the solids of `result`: the largest keeps the body, others become new bodies.
// No solids left: a cut / join may genuinely take it all (a warning, the body gone); with mustRemain (an edit of the
// body's own faces or edges: fillet, offset face, shell, draft, ...) that's a failure: FeatureError, the body as it was.
void replaceWithSolids(BuildContext& ctx, const Body& b, const NamedShape& result, const char* what, bool mustRemain = false);
// Offset Face's work (Face.cpp): the body with those faces (topology indices) moved dist along their outward normals.
NamedShape offsetFaces(BuildContext& ctx, const Body& body, const std::vector<int>& faces, double dist);
// Applies a tool solid to bodies the way an extrude does: new | join | cut | intersect.
// Records it as the feature's tool (for patterns and mirrors of features).
void applyTool(BuildContext& ctx, const NamedShape& tool, const std::string& op, const Json& data);
// Several tools joined or cut at once (a pattern's copies): one boolean a body, not one a tool. The same result as applying
// them one after another. Other ops, a tool touching no body or two: one at a time. data's "bodies" is taken as every body
// the component owns (a pattern's): those left for one at a time get them as they are by then.
void applyTools(BuildContext& ctx, const std::vector<NamedShape>& tools, const std::string& op, const Json& data);

// Profiles of a sketch: {"sketch", "select": "auto" | "all"} or {"sketch", "at": [[u, v], ...]}.
const SketchGeometry& sketchFor(const BuildContext& ctx, const Json& spec, const char* field = "profiles");
// "auto": the regions at even depth (outer ones and islands: a circle in a rectangle is a hole).
// `fixedWhenAdded`: the spec is a feature's "profiles", which adding it fixes into regions; one
// still "auto" is then from a file older than that and takes the old depths, as it did.
std::vector<const Profile*> chooseProfiles(const BuildContext& ctx, const SketchGeometry& sk, const Json& spec,
                                           bool fixedWhenAdded = true);

// A profile choice made concrete when the feature is added or edited: "select" (auto / all) and
// plain "at" points become the regions they pick in `state` (the model before the feature),
// {"sketch", "regions": [{"curves": [ids bounding it], "at": [u, v]} | {"text": id, "at"}, ...]}.
// A later sketch edit then keeps to those regions (each to the one now most like it), and
// profiles it adds aren't taken: as Fusion, new ones are picked by hand. Anything else (or a
// sketch not built in `state`) is returned as it is.
Json freezeProfiles(const Json& spec, const ModelState& state, const Definition& def);
// The sketch curve id of a profile's edge ("e<k>" if it has none).
std::string profileEdgeTag(const Profile& p, const TopoDS_Shape& edge, int k);
// An edge from a sketch curve ({"sketch", "curve"}) or an edge reference.
TopoDS_Edge edgeOf(BuildContext& ctx, const Json& ref, const std::string& field);
// The same, but all of a curve made of several edges (a Helix's: {"sketch": <helix>, "curve": "helix"}, half a turn an edge).
std::vector<TopoDS_Edge> edgesOf(BuildContext& ctx, const Json& ref, const std::string& field);

// A helix round `frame`'s Z, starting on its X axis at `radius` (frame's origin the bottom's centre), rising `pitch` a turn
// for `turns` turns; left-handed turns the other way. `taper` (radians): the radius shrinks by tan(taper) a unit of height
// as it rises (a helix on a cone; negative grows). Exact: each edge is a line on a cylindrical / conical surface (its
// pcurve), its 3D curve fitted within `tolerance`. Half a turn an edge (one long helix sweeps far slower than its pieces).
TopoDS_Wire helixWire(const gp_Ax3& frame, double radius, double pitch, double turns, bool leftHanded, double taper = 0,
                      double tolerance = 1e-5);
// A Helix feature's axis (frame) if `ref` is its curve ({"sketch": <helix feature>, "curve": "helix"}).
bool helixFrame(const BuildContext& ctx, const Json& ref, gp_Ax3& frame);

// A body reference by id or display name; nullptr if not found.
const Body* resolveBody(const BuildContext& ctx, const std::string& ref);
// A feature reference (id or name) to its id; empty if not found.
std::string resolveFeatureId(const Definition& def, const std::string& ref);
std::string resolveSketchId(const Definition& def, const std::string& ref);   // (a sketch first, by name)

// JSON helpers that throw FeatureError with the key in the message.
const Json& required(const Json& data, const char* key);
std::string stringOr(const Json& data, const char* key, const std::string& fallback);

// Registration
FeatureType makePlaneType();
FeatureType makeSketchType();
FeatureType makeProjectedCurveType();
FeatureType makeCurveType();
FeatureType makeEnclosureType();
FeatureType makeAdvancedSurfaceType();
FeatureType makeShapeToolsType();
FeatureType makeExtrudeType();
FeatureType makeFilletType();
FeatureType makeChamferType();
FeatureType makeAxisType();
FeatureType makePointType();
FeatureType makeHoleType();
FeatureType makeThreadType();
FeatureType makeRevolveType();
FeatureType makeSweepType();
FeatureType makeLoftType();
FeatureType makeShellType();
FeatureType makeCombineType();
FeatureType makeMirrorType();
FeatureType makePatternType();
FeatureType makeMoveType();
FeatureType makeScaleType();
FeatureType makeRemoveType();
FeatureType makeSplitBodyType();
FeatureType makeThickenType();
FeatureType makeBoundaryFillType();
FeatureType makeOffsetFaceType();
FeatureType makeMoveFaceType();
FeatureType makeDeleteFaceType();
FeatureType makeReplaceFaceType();
FeatureType makeDraftType();
FeatureType makeSplitFaceType();
FeatureType makeRibType();
FeatureType makeWebType();
FeatureType makeJointType();
FeatureType makeRigidGroupType();
FeatureType makeJointOriginType();
std::vector<FeatureType> makeMeshFeatureTypes();
std::vector<FeatureType> makeSurfaceFeatureTypes();
std::vector<FeatureType> makeSheetFeatureTypes();
std::vector<FeatureType> makeWeldmentFeatureTypes();
std::vector<FeatureType> makeExternalFeatureTypes();
std::vector<FeatureType> makePictureFeatureTypes();
FeatureType makeMotionLinkType();
FeatureType makeToComponentType();
FeatureType makeCopyComponentType();
FeatureType makePositionType();
FeatureType makeBaseFeatureType();
FeatureType makePrimitiveType();
FeatureType makeHelixType();
FeatureType makeTendonType();
FeatureType makeDeformationType();
FeatureType makeGearType();

// An inserted or derived design's "mirror" (BaseFeature.cpp): the plane, or nullopt for none. Throws FeatureError when it isn't one.
std::optional<gp_Ax2> mirrorPlaneOf(const Json& mirror);
FeatureType makeEmbossType();
FeatureType makeAlignType();
FeatureType makeSilhouetteSplitType();

} // namespace cc::doc::features
