#pragma once

// Drawings: sheets of views of the model, with dimensions, notes and a title block. A sheet is data in the definition (ops drawing.add | set | rename | delete):
// nothing on it is geometry of its own, so it's worked out again from the model whenever that changes (hidden lines by OCCT's HLR, cached per view).
//
// A sheet's data:
//   {"size": "A3" | "A4" | ... | "ANSI B" | [w, h], "orientation": "landscape" | "portrait", "scale": null (chosen) | 0.5, "projection": "third" | "first",
//    "title": {"title", "number", "author", "date", "revision", "company", "material"},
//    "views": [
//      {"id", "type": "base", "direction": "front" | "back" | "left" | "right" | "top" | "bottom" | "iso" | {"view": [x, y, z], "up": [x, y, z]},
//       "at"?: [x, y] (its middle on the sheet, mm; omitted: placed for you), "scale"?, "bodies"?: [ids], "hidden"?: bool, "tangent"?: bool, "center_marks"?: bool},
//      {"id", "type": "projected", "parent", "side": "right" | "left" | "top" | "bottom", ...},
//      {"id", "type": "section", "parent", "line": [[u, v], [u, v]] (in the parent's view, model mm), "flip"?, "label", ...},
//      {"id", "type": "detail", "parent", "center": [u, v], "radius": r, "label", ...}],
//    "dimensions": [
//      {"view", "type": "linear", "a": anchor, "b": anchor, "orient"?: "aligned" | "horizontal" | "vertical", "offset"?: sheet mm, "through"?: [x, y] on the sheet, ...},
//      {"view", "type": "diameter" | "radius", "a": anchor (a circle's edge), "angle"?: degrees for the leader, ...},
//      {"view", "type": "angle", "a": anchor, "b": anchor, "vertex": anchor, ...}, or a, b two edges (lines) and no vertex: where they meet, on the side of
//       "through"?: [x, y] on the sheet (a click's; its distance the arc's radius), else towards their far ends,
//      {"view", "type": "overall", "orient": "horizontal" | "vertical", "offset"?: sheet mm, ...}]   // text?, decimals?, tolerance?
//    "notes": [{"text", "at": [x, y], "height"?: 3.5}],
//    "balloons": [{"view", "a": anchor, "at": [x, y], "text"?}],   // no text: the bill of materials' item number of what it points at
//    "bom": {"at"?: [x, y]}}
// An anchor: {"uv": [u, v]}, {"p": [x, y, z]} or {"ref": stored reference, "p"?: where it was, "end"?: 0 | 1}. A reference is looked up again each time, so a
// dimension follows the model; if it's lost, its "p" stands in and the sheet warns.

#include "cc/doc/Regen.h"

#include <array>
#include <filesystem>
#include <string>
#include <vector>

namespace cc::doc {

enum class SheetLayer { Visible, Hidden, Tangent, Center, Dimension, Hatch, Frame, Note };

using SheetPoint = std::array<double, 2>;

struct SheetStroke {
    SheetLayer layer = SheetLayer::Visible;
    bool closed = false, filled = false;
    std::vector<SheetPoint> points;
};

struct SheetText {
    SheetLayer layer = SheetLayer::Note;
    SheetPoint at{};
    double height = 3.5, angle = 0;   // mm; degrees
    int anchor = 0;                   // 0 left, 1 centre, 2 right (of the baseline)
    std::string text;                 // UTF-8
};

struct SheetGeometry {
    double width = 420, height = 297;   // mm
    std::vector<SheetStroke> strokes;
    std::vector<SheetText> texts;
    std::vector<std::string> warnings;
    Json views = Json::array();         // {"id", "bounds": [x0, y0, x1, y1], "scale", "r", "u", "v", "center": [u, v]}: what a view is, on the sheet
    Json dimensions = Json::array();    // {"index", "value", "text"}
    double scale = 1;                   // the sheet's
};

// Worked out from a result (any thread). Never throws for what's on a sheet: what can't be done is a warning.
SheetGeometry computeSheet(const RegenResult& r, const Json& sheet);
// Whether a sheet's data is well formed: throws std::runtime_error naming the field.
void validateSheet(const Json& sheet);

void writeSheetPdf(const std::filesystem::path& path, const SheetGeometry& g);
void writeSheetDxf(const std::filesystem::path& path, const SheetGeometry& g);
void writeSheetSvg(const std::filesystem::path& path, const SheetGeometry& g);
std::vector<uint8_t> sheetPng(const SheetGeometry& g, double pixelsPerMm = 3);

struct Body;
// Which way each face of a body comes out of a mould along a pull: {"cavity", "core", "either", "undercut"}: topology indices. "undercut": it can't, either way.
Json moldAnalysis(const Body& body, const std::array<double, 3>& pull);

// What a design is made of: [{"item", "name", "quantity", "kind": "body" | "component", "material", "volume", "mass", ...}].
Json billOfMaterials(const RegenResult& r);

} // namespace cc::doc
