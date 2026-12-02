#pragma once

// Laying a sheet metal part flat (features/SheetMetal.cpp). Works on any solid of even thickness whose bends are round
// faces, however it was made, so an imported part unfolds too.

#include "cc/doc/Model.h"

#include <TopoDS_Face.hxx>
#include <TopoDS_Shape.hxx>
#include <TopoDS_Wire.hxx>
#include <gp_Ax3.hxx>
#include <gp_Dir.hxx>
#include <gp_Pnt.hxx>
#include <gp_Trsf.hxx>

#include <string>
#include <vector>

namespace cc::doc {

struct FlatResult {
    TopoDS_Shape shape;
    double thickness = 0;
    gp_Dir normal;
    gp_Pnt origin;
    std::vector<SheetBend> bends;
    std::vector<TopoDS_Face> bendFaces;   // each bend's face on the part (as bends)
    struct Piece {
        TopoDS_Face flat;
        gp_Trsf trsf;
        bool plane = true;
        TopoDS_Face source;   // the face of the part it's laid flat from
    };
    std::vector<Piece> pieces;
};

// `face` stays where it is (null: the largest flat face). thickness 0: measured. k: where the neutral surface lies across
// the sheet, from the inside of a bend. Throws FeatureError saying what's wrong.
FlatResult flattenSheet(const TopoDS_Shape& shape, const TopoDS_Face& face, double thickness, double k);

// A face's outer wire: the one round all the others (the largest box). BRepTools::OuterWire and ShapeAnalysis::OuterWire go by
// how the wires run in the face's parameters, and on a reversed face handed back a hole.
TopoDS_Wire outerWireOf(const TopoDS_Face& face);
// A flat face's outline filled (its holes left out), facing the right way. Null if it isn't flat.
TopoDS_Face filledFace(const TopoDS_Face& face);

// A flat part as it's cut: seen from outside its largest flat side, what goes right through it (the two sides' outlines
// together: a countersink's through hole, not its rim), and the outlines on one side only (a countersink's or
// counterbore's rim: `up` on the side seen, `down` on the far one). Throws std::runtime_error.
struct FlatOutline {
    gp_Ax3 frame;                          // on the side seen, its z out of the part
    std::vector<TopoDS_Face> profile;      // in the frame's plane
    std::vector<TopoDS_Wire> up, down;
    double thickness = 0;
};
FlatOutline flatOutline(const TopoDS_Shape& flat);

// A flat part as a DXF, Fusion's layers: OUTER_PROFILES, INTERIOR_PROFILES, BEND (each bend's centre line) and BEND_EXTENT
// (where it starts and ends: half the allowance either side, from k and the part's thickness); and Inventor's
// FEATURE_PROFILES / FEATURE_PROFILES_DOWN for outlines on one side only. Arcs as ARCs. Throws std::runtime_error.
void writeFlatDxf(const std::string& path, const TopoDS_Shape& flat, const std::vector<SheetBend>& bends, double k);

// Design-for-manufacture checks on a sheet part, folded or flat (features/SheetCheck.cpp, whose header says the rules):
// limits {rule: [per T, per R, mm] | an expression in t and r | mm}; the findings, each saying the rule, the value, the limit and where. Throws
// FeatureError / std::runtime_error when the part won't lay flat.
Json checkSheet(const TopoDS_Shape& part, const SheetInfo& info, const Json& limits);

// Its rules: name, default limit (an expression in t, the thickness, and r, the bend radius), what it checks.
struct SheetCheckRule {
    const char* name;
    const char* fallback;
    const char* what;
};
const std::vector<SheetCheckRule>& sheetCheckRules();
// A limit typed as an expression in t and r ("2*t + r", "1.5 mm"). Throws std::runtime_error saying what's wrong.
double sheetCheckLimit(const std::string& text, double t, double r);
// What a design's check uses: the defaults, each sheet rule feature's "checks" over them (null / false: not checked).
struct Definition;
Json sheetCheckLimits(const Definition& def);

} // namespace cc::doc
