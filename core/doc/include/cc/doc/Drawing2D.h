#pragma once

// 2D drawings and sketches: DXF and SVG in as sketch curves (the sketch.edit op's "add"), and a sketch's curves out.
// Lines, arcs and circles stay what they are; a Bezier is a control-point spline; what a sketch has no curve for (an
// elliptical arc, a NURBS with other knots) comes in as a spline through points on it.

#include "cc/doc/Feature.h"
#include "cc/doc/Model.h"

#include <array>
#include <filesystem>
#include <string>
#include <vector>

namespace cc::doc {

struct DrawingCurve {
    enum class Kind { Line, Arc, Circle, Ellipse, Bezier, Through };
    Kind kind = Kind::Line;
    // Line: the ends. Arc: start and end, counter-clockwise about `center`. Bezier: four control points.
    // Through: points on it. Ellipse: `center`, and points[0] the end of its major axis.
    std::vector<std::array<double, 2>> points;
    std::array<double, 2> center{};
    double radius = 0;   // Circle; Ellipse: its minor radius
    std::string layer;   // DXF: the entity's layer (a block's entities on "0": the INSERT's); SVG: none
    bool construction = false;
};

// Reads a file, in millimetres where it says its units. Throws cc::kernel::ExchangeError.
// DXF: what's drawn in an entity's own coordinate system (its OCS: extrusion direction 210 / 220 / 230, the
// arbitrary-axis algorithm; CIRCLE, ARC, LWPOLYLINE, 2D POLYLINE, INSERT) comes in where it lies seen from +Z: Fusion's
// flat patterns write most holes with (0, 0, -1), x mirrored and arcs running the other way.
std::vector<DrawingCurve> readDrawing(const std::filesystem::path& path);

// Which curves to keep, by layer (DXF layer names match ignoring case): `only` (empty: all) less `skip`; those on
// `construction` come in as construction (a flat pattern's bend lines, which then split no profile). Throws
// ExchangeError if nothing is left, naming the layers there are.
std::vector<DrawingCurve> filterLayers(std::vector<DrawingCurve> curves, const std::vector<std::string>& only,
                                       const std::vector<std::string>& skip, const std::vector<std::string>& construction);

// The layers the curves are on, each once, in the order first met.
std::vector<std::string> drawingLayers(const std::vector<DrawingCurve>& curves);

// The curves as a sketch.edit "add" (their ends joined where they meet), scaled about the origin and moved. Each curve
// keeps its layer (curve data "layer") and construction.
Json drawingAdd(const std::vector<DrawingCurve>& curves, double scale = 1.0, const std::array<double, 2>& at = {0, 0});

// A sketch's curves (not its construction ones), by the path's extension: .dxf or .svg. Throws ExchangeError.
void writeDrawing(const std::filesystem::path& path, const SketchGeometry& sketch);

} // namespace cc::doc
