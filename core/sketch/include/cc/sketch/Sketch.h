#pragma once

// A 2D sketch for the constraint solver: points, curves, geometric constraints and dimensions,
// in millimetres and radians, in sketch coordinates. Pure math: no OCCT, no document. The
// document turns its JSON into one of these, solves it, and writes the positions back.
//
// Curves refer to points by id, so two curves that share a point id are joined (a polyline's
// corners). Coincident constraints join points as well; the solver merges them.

#include <array>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace cc::sketch {

// Always present, never stored: the origin and the two axes (construction lines through it).
inline constexpr const char* kOrigin = "O";
inline constexpr const char* kAxisX = "X";
inline constexpr const char* kAxisY = "Y";

struct Point {
    std::string id;
    double x = 0, y = 0;
    bool fixed = false;      // a constant: the origin, projected geometry, or fixed by the user
};

enum class CurveType {
    Line,
    Circle,
    Arc,
    Ellipse,     // center, a: the end of the major axis (any direction), radius: the minor radius
    Spline,      // control points (poles), clamped cubic (lower with fewer poles); a, b: its ends
    FitSpline,   // through its fit points (poles); handle0 / handle1: optional end tangent handles
    Conic,       // a, b: ends; apex: where the end tangents meet; rho (0..1): 0.5 is a parabola
};

struct Curve {
    std::string id;
    CurveType type = CurveType::Line;
    std::string a, b;        // line: its ends; arc: start and end, counter-clockwise from a to b;
                             // spline, fit spline, conic: first and last point; ellipse: a only
    std::string center;      // circle, arc, ellipse
    double radius = 0;       // circle: the radius; ellipse: the minor radius (solver variables)
    std::vector<std::string> poles;   // spline: control points; fit spline: fit points (a..b)
    std::string handle0, handle1;     // fit spline: tangent handles (start: towards handle0;
                                      // end: from handle1 to the end), or empty
    std::string apex;                 // conic
    double rho = 0.5;                 // conic
    bool construction = false;
    bool centerline = false;  // a midline (Fusion's centerline): construction, drawn dash-dot
    bool infinite = false;    // a line drawn on past its points both ways (SolidWorks' infinite line): construction
    bool fixedRadius = false;
    bool projected = false;  // from a body (fixed; drawn in its own colour)
    // Spline: its own B-spline (a projected one, exact): degree, knots 0..1 with multiplicities (poles + degree + 1),
    // weights (empty: polynomial). No knots: clamped uniform, cubic or lower (what's drawn).
    int degree = 0;
    std::vector<double> knots, weights;
};

enum class ConstraintType {
    Coincident,     // point-point, or point on a line / circle / arc
    Horizontal,     // a line, or two points
    Vertical,
    Parallel,
    Perpendicular,
    Tangent,        // line-circle/arc, circle/arc-circle/arc
    Equal,          // line lengths, or radii
    Concentric,     // circles/arcs (or a point and a circle/arc)
    Midpoint,       // point, line
    Collinear,      // line, line
    Symmetric,      // a, b, line: points, circles/arcs, or lines
    Fix,            // points or curves
    Curvature,      // two curves sharing an end, at least one a spline or conic: G2 (and G1)
    Rotated,        // center, p, q: q is p turned about center by `value` (radians); patterns
    Translated,     // p, q (, line): q = p + value along the line (x axis) + value2 across it
    Pierce,         // one point at value/value2, resolved from a spatial curve by the document
    EqualLength,    // equal finite curve length, including unlike curve types
};

struct Constraint {
    // (Symmetric points only, "half": one of its two equations (a mirrored arc's end, which the
    // arc already holds at its radius): 1 the pair square across the line, 2 its middle on it.)
    std::string id;
    ConstraintType type = ConstraintType::Coincident;
    std::vector<std::string> refs;
    // Which of the possible solutions it means, set from the geometry when the constraint is
    // first solved and then kept (tangent: which side; symmetric lines: which ends pair up).
    int flip = 0;
    int half = 0;
    double value = 0, value2 = 0;   // Rotated: the angle; Translated: along, across (mm)
};

enum class DimensionType { Distance, Radius, Diameter, Angle, MajorRadius, MinorRadius, Rho, PathLength };
enum class Orientation { Aligned, Horizontal, Vertical };

struct Dimension {
    std::string id;
    DimensionType type = DimensionType::Distance;
    // Distance: a line (its length), two points, a point and a line, or two parallel lines.
    // Radius / Diameter: a circle or arc. Angle: two lines, or a line and a spline / conic (its
    // tangent at the end nearer the line). Rho: a conic (sets its rho; not a solver equation).
    std::vector<std::string> refs;
    Orientation orient = Orientation::Aligned;
    double value = 0;        // mm or radians; a driven dimension gets the measured value
    bool driven = false;     // reference only: measures, never constrains
    int flip = 0;            // sign branch, set like Constraint::flip
    // A distance across a midline (Fusion's diameter dimension to a centerline): the value is
    // twice the distance measured.
    bool doubled = false;
    // A distance with a line among two references: to the line's midpoint (then aligned,
    // horizontal or vertical like two points), not across the line.
    bool midpoint = false;
    // A distance with a circle / arc among its references: 0 as before (two circles: between
    // their radii), 1 from its centre, 2 from its tangent edge.
    int edge = 0;
    // Tangent (edge 2): which way it measures, fixed by the geometry when first solved (as flip):
    // 1 the centre distance less the radii; -1 the radii less it (the other end within the
    // radius: a line across the arc, a point inside its reach); -2 two circles one inside the
    // other, the gap between them (the bigger radius less the distance and the smaller one).
    // 2 measures to the far side, adding the radius of each circle or arc.
    static constexpr int OutsideSpan = 2;
    int side = 0;
    // Not drawn: an offset's dimensions after its first, which hold the same parameter (Fusion
    // shows one offset dimension).
    bool hidden = false;
    // An angle from a line to the sketch's X or Y axis (the other ref "X" / "Y"): drawn at this point (an end of the
    // line; SolidWorks' magic angle), from the axis' direction through it, instead of where the line crosses the axis.
    // Only how it's drawn: the value is the same either way.
    std::string vertex;
};

class Sketch {
public:
    Sketch();   // with the origin and the axes

    std::vector<Point> points;
    std::vector<Curve> curves;
    std::vector<Constraint> constraints;
    std::vector<Dimension> dimensions;

    Point* point(const std::string& id);
    const Point* point(const std::string& id) const;
    Curve* curve(const std::string& id);
    const Curve* curve(const std::string& id) const;
    bool isBuiltin(const std::string& id) const;   // origin, axes and their points

    // More names for points: an alias's id finds the point it names (projected corners shared by two curves, each
    // curve's own name for its end still meaning it). Not in `points`; point() looks here after.
    std::unordered_map<std::string, std::string> aliases;

    // Call after adding or removing points or curves.
    void reindex();

private:
    std::unordered_map<std::string, size_t> m_points, m_curves;
};

// The current value of a dimension (driven or not), from the positions.
double measure(const Sketch& sketch, const Dimension& dim);
// Analytic lines/circles/arcs; adaptive quadrature of exact spline/ellipse derivatives.
double curveLength(const Sketch& sketch, const Curve& curve);

// Arc angles (radians, counter-clockwise from +x) and radius, from its points.
struct ArcShape {
    double cx, cy, r, start, end;   // end > start
};
ArcShape arcShape(const Sketch& sketch, const Curve& arc);

// Ellipse axes: centre, major radius and direction (radians), minor radius.
struct EllipseShape {
    double cx, cy, major, minor, angle;
};
EllipseShape ellipseShape(const Sketch& sketch, const Curve& ellipse);

// A spline, fit spline or conic as a (rational) B-spline in sketch coordinates, parameter 0..1.
struct BSpline2 {
    int degree = 3;
    std::vector<double> knots;                 // poles + degree + 1 of them
    std::vector<std::array<double, 2>> poles;
    std::vector<double> weights;               // empty: polynomial
    std::array<double, 2> at(double t) const;
};
BSpline2 splineShape(const Sketch& sketch, const Curve& curve);
// Clamped uniform knots for n poles of a degree.
std::vector<double> clampedKnots(int poles, int degree);
// Global cubic interpolation through points (chord-length parameters), optionally with end
// derivatives (in mm per unit of the 0..1 parameter).
BSpline2 interpolate(const std::vector<std::array<double, 2>>& points, const std::array<double, 2>* d0 = nullptr,
                     const std::array<double, 2>* d1 = nullptr);

// Points along any curve, for drawing and picking (more for long or curved ones).
std::vector<std::array<double, 2>> sampleCurve(const Sketch& sketch, const Curve& curve, int segments = 64);

// The two end points of a curve that has ends (none for circles and ellipses).
std::vector<std::string> curveEnds(const Curve& c);

// For angles: which end of a spline / fit spline / conic is meant against another curve (0 the
// start, 1 the end: the one nearer the other curve's ends), and the direction there, pointing
// into the curve. A line's direction is from a to b (end ignored).
int angleEnd(const Sketch& sketch, const Curve& curve, const Curve& other);
std::array<double, 2> angleDirection(const Sketch& sketch, const Curve& curve, int end);

std::optional<ConstraintType> constraintTypeFromName(const std::string& name);
const char* constraintTypeName(ConstraintType t);
// Canonical identity of a geometric relation. Empty for relations whose
// meaning also depends on values or an external source.
std::vector<std::string> relationKey(ConstraintType type, std::vector<std::string> refs, int half = 0);
std::optional<DimensionType> dimensionTypeFromName(const std::string& name);
const char* dimensionTypeName(DimensionType t);

} // namespace cc::sketch
