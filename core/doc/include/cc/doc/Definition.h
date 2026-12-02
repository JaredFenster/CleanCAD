#pragma once

// A design's definition: everything the user made, nothing computed. Small, copyable, and
// shared between undo steps (features are immutable and shared by pointer).

#include "cc/doc/Materials.h"
#include "cc/doc/Feature.h"
#include "cc/doc/Parameters.h"

#include <array>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace cc::doc {

inline constexpr const char* kFormat = "cleancad/1";

// A folder of the browser's (Fusion's): bodies, sketches or components grouped by the user.
struct BrowserFolder {
    std::string id;       // "folder<n>"
    std::string name;
    std::string kind;     // bodies | sketches | components
    std::string parent;   // a folder of the same kind; empty: directly under the kind's own folder
};

// How a body or face looks (Modify > Appearance): a colour and the name it was chosen by. A
// face's follows it, by a persistent reference; a body's its id. op appearance.set:
//   {"bodies"?: [id], "faces"?: [face reference], "color": "#rrggbb" | null (back to the default), "name"?: text}
struct Appearance {
    std::string color;    // "#rrggbb"
    std::string name;
    Json surface = Json::object();
};
struct FaceAppearance {
    Json face;            // a stored reference
    Appearance look;
};

// A plane the model is seen cut by (cc/doc/Section.h): the browser's Analysis folder.
struct SectionZonePlane {
    Json plane;           // as SectionAnalysis::plane
    double offset = 0;    // mm, along its normal
};
struct SectionAnalysis {
    std::string id;       // "section<n>"
    std::string name;
    Json plane;           // "XY" | a construction plane's id | a stored face reference (zonal: its first plane's)
    double offset = 0;    // mm, along the plane's normal
    bool flip = false;    // keeps the side the normal points to, instead of the other (planar)
    std::string method = "planar";            // "planar" | "zonal" (SolidWorks' Section Method)
    std::vector<SectionZonePlane> planes;     // zonal: the planes that divide the model into zones
    std::vector<std::string> removed;         // zonal: the zones taken away, a sign a plane ('+': its normal's side)
    bool zonal() const { return method == "zonal"; }
};

// A rigid transform as stored: row-major 3x4 (r00 r01 r02 x  r10 r11 r12 y  r20 r21 r22 z), mm.
using Transform = std::array<double, 12>;
inline constexpr Transform kIdentityTransform{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};

// A component: bodies, sketches and construction live in it through their features' `component`.
// "" (the root) is every design's own and isn't listed.
struct Component {
    std::string id;       // "c<n>"
    std::string name;
};

// A component placed once, inside another (`parent`; "" = the root).
struct Occurrence {
    std::string id;       // "o<n>"
    std::string name;     // "Arm:1"
    std::string component;
    std::string parent;
    Transform transform = kIdentityTransform;   // in the parent's coordinates
    bool grounded = false;   // top level: fixed in the world; nested: fixed to its parent (Fusion's Ground to Parent)
};

// SolidWorks' configuration: one design, several sets of values. Every configuration has the same columns, so they make a table (a design
// table, written out). What's active is the model's own parameters and suppression; a change to a column while active goes into its cell.
struct Configuration {
    std::string name, description;
    std::map<std::string, std::string> params;   // parameter name -> expression
    std::map<std::string, bool> suppressed;      // feature id -> suppressed
    std::string branch;                          // the timeline branch it builds (Branch::id); empty: the main timeline
};

// A branch of the timeline (configurations that differ by what they add, not only by what they suppress): it comes off the
// main timeline after one of its features and has features of its own. A configuration on it builds the main timeline up
// to that point, then the branch's features; nothing before the point is copied. Features added while it's active go in
// it. ops branch.create {name, after?, configuration?}, branch.rename {branch, name}, branch.delete {branch}.
struct Branch {
    std::string id;      // "b<n>"
    std::string name;
    std::string after;   // the main feature it comes off after (id); empty: the start
};

// A view saved with the design, where the camera was.
struct NamedView {
    std::string name;
    std::array<double, 3> target{0, 0, 0};
    double yaw = -45, pitch = 30, distance = 100;
};

// A pose of an assembly kept by name ("closed", "open 90"): where every occurrence stands in its parent (paths, 12 numbers
// row-major) and every joint's values (by joint key, radians / mm). Switching to one (op pose.activate) only places things:
// nothing is rebuilt. ops pose.save {name, poses?, values?} (none given: as the assembly stands now, moves not captured
// included), pose.activate {name}, pose.rename {name, to}, pose.delete {name}.
struct NamedPose {
    std::string name;
    Json poses = Json::object();
    Json values = Json::object();
};

// Features together on the timeline (SolidWorks' tree folder, Fusion's timeline group): next to each other, in order.
struct TimelineGroup {
    std::string id, name;
    std::vector<std::string> features;
    bool collapsed = false;
};

// A drawing: a sheet of views of the model. Its data's schema is in cc/doc/Sheet.h.
struct DrawingSheet {
    std::string id, name;
    Json data;
};

// A design's file: a part (.ccd) can do anything, assemblies included; an assembly (.cca) only assembles: it places other
// designs, joins them and moves them, and models nothing of its own (Document.cpp: assemblyRefusal).
inline const char* designExtension(bool assembly) { return assembly ? ".cca" : ".ccd"; }
inline bool isDesignExtension(const std::string& ext) { return ext == ".ccd" || ext == ".cca"; }

struct Definition {
    std::string uuid;
    std::string name = "Untitled";
    std::string kind = "part";                    // "part" | "assembly": fixed when the design is made
    bool isAssembly() const { return kind == "assembly"; }
    ParameterTable params;
    std::vector<FeaturePtr> features;
    // Timeline marker: features [0, rollback) are active. -1 = at the end (all active).
    int rollback = -1;
    int featureCounter = 0;
    std::map<std::string, int> typeCounters;      // per name prefix, for Extrude1, Extrude2, ...
    std::map<std::string, std::string> bodyNames; // body id -> user name
    std::map<std::string, double> bodyOpacity;    // body id -> 0..1 (absent = opaque)
    std::vector<BrowserFolder> folders;           // in creation order
    std::map<std::string, std::string> folderOf;  // "body:<id>" / "sketch:<id>" -> folder id
    int folderCounter = 0;
    std::map<std::string, Appearance> bodyAppearance;   // body id ->
    std::map<std::string, std::string> bodyMaterial;    // body id -> material name (cc/doc/Materials.h)
    std::vector<Material> customMaterials;
    bool contactEnabled = false;                        // cc/doc/Contact.h
    std::vector<std::string> contactOccurrences;        // empty: all of them
    struct SelectionSet {
        std::string name;
        Json items;                                     // body ids and stored references
    };
    std::vector<SelectionSet> selectionSets;
    std::vector<NamedView> namedViews;
    std::vector<NamedPose> namedPoses;
    std::vector<TimelineGroup> timelineGroups;
    int groupCounter = 0;
    std::vector<DrawingSheet> drawings;
    int drawingCounter = 0;
    std::vector<Configuration> configurations;
    std::string activeConfiguration;
    const Configuration* configuration(std::string_view name) const;
    std::vector<Branch> branches;
    int branchCounter = 0;
    const Branch* branch(std::string_view idOrName) const;
    std::string activeBranch() const;   // the active configuration's (id); empty: the main timeline
    // Which features the active configuration's timeline has (by index into features): the main timeline, or the main one
    // up to its branch's point and then the branch's own.
    std::vector<char> branchMask() const;
    std::vector<FaceAppearance> faceAppearance;
    std::vector<SectionAnalysis> sections;
    int sectionCounter = 0;
    // How big construction planes / axes are drawn, as the user sized them by their handles:
    // feature id -> [u0, u1, v0, v1] in the plane's frame, or [t0, t1] along the axis (mm).
    std::map<std::string, std::vector<double>> datumExtents;
    // Warnings the user disregarded (the timeline's Disregard Warning): feature id -> their texts. A warning of another
    // text still shows; errors can't be disregarded. Op feature.disregard_warning {feature, disregard: true | false}.
    std::map<std::string, std::vector<std::string>> disregardedWarnings;
    // What tools keep with the design that is no feature's: key -> any JSON (cc.scan's plan and measured elements, ...).
    // Saved, undoable, nothing rebuilt. Op design.extra {key, value} (value null: removed).
    Json extras = Json::object();
    const BrowserFolder* folder(std::string_view idOrName) const;

    // ---- Components and assemblies (older designs have none: one root holding everything)
    std::vector<Component> components;
    std::vector<Occurrence> occurrences;
    std::string activeComponent;                  // new features build into it; "" = the root
    int componentCounter = 0, occurrenceCounter = 0;
    // Where each instance is when it differs from its occurrence's own transform: nested paths
    // ("o1/o4"), because each instance of a sub-assembly moves on its own. In the parent's coordinates.
    std::map<std::string, Transform> instancePoses;
    // The values joints are at, by joint key (see Assembly.h), in radians and mm.
    std::map<std::string, std::vector<double>> jointValues;
    const Component* component(std::string_view idOrName) const;
    const Occurrence* occurrence(std::string_view idOrName) const;

    int activeCount() const { return rollback < 0 ? int(features.size()) : rollback; }
    // By id, else by name. A sketch and another feature may share a name (each kind's names are unique): feature() /
    // indexOf() take the other feature then, sketchFeature() (wherever a sketch is wanted) the sketch.
    std::optional<size_t> indexOf(std::string_view idOrName) const;
    std::optional<size_t> indexOf(std::string_view idOrName, bool sketch) const;
    FeaturePtr feature(std::string_view idOrName) const;
    FeaturePtr sketchFeature(std::string_view idOrName) const;
    // A feature of that kind (a sketch or not) with that name, other than `except` (an id).
    const FeatureDef* sameName(std::string_view name, bool sketch, std::string_view except = {}) const;
    std::string uniqueFeatureName(const std::string& prefix);   // reserves the counter

    Json toJson(bool featureData = true) const;   // false: metadata only (no stored shapes/sketch data), never a save format
    static Definition fromJson(const Json& j);   // throws std::runtime_error on bad input
};

using DefinitionPtr = std::shared_ptr<const Definition>;

// The same feature row used by Definition::toJson. Metadata includes data_keys instead of the potentially huge data.
Json featureJson(const FeatureDef& feature, bool data = true);

std::string newUuid();

} // namespace cc::doc
