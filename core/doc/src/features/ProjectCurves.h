#pragma once

// Exact projection of B-rep geometry onto a sketch plane (docs/solidcraft/projection.md, 4.2-4.5), with no
// Document behind it: edges, faces' silhouettes and the clean pass, as tagged pieces in sketch coordinates.
//
// What comes out is exact where OCCT's geometry is: a line stays a line, a circle parallel to the plane a circle,
// a tilted circle or an ellipse an ellipse (or conic pieces of at most 90 degrees, for part of one), a B-spline the
// same B-spline (a parallel projection is affine, so it maps the poles and keeps the knots and weights). A curve seen
// edge on (its plane holds the projection direction) is the segment it covers, a line seen end on a point. A free-form
// curve that follows a line, circle or ellipse to within the fit tolerance becomes that (a fillet's rim stored as a
// B-spline). Silhouettes (where a face turns away: its normal across the projection direction) are analytic for
// cylinders, cones, spheres and tori, and OCCT's hidden-line outlines for the rest.

#include "SketchData.h"

#include <TopoDS_Edge.hxx>
#include <TopoDS_Face.hxx>
#include <TopoDS_Shape.hxx>
#include <gp_Pln.hxx>

#include <string>
#include <vector>

namespace cc::doc::features {

struct ProjectTolerance {
    double same = 1e-7;    // two points closer than this are one
    double snap = 1e-6;    // ends closer than this are brought together
    double fit = 1e-5;     // how far a curve may be from what it's replaced by, where it isn't exact
    double size = 100;     // the shape's size (its box's diagonal)
};
// From a shape's size D: same max(1e-7, 1e-9 D), snap max(1e-6, 1e-7 D) plus its largest edge tolerance, fit
// 1e-5 D within [1e-5, 1e-3].
ProjectTolerance projectTolerance(const TopoDS_Shape& shape);

// One edge (skipped if degenerate). keepPoint: an edge seen end on gives a point (else nothing).
void projectEdge(const TopoDS_Edge& edge, const gp_Pln& plane, const ProjectTolerance& tol, const std::string& tag,
                 std::vector<ProjectedCurve>& out, bool keepPoint);

// A face's silhouettes, trimmed to it: tags "<tag>:<n>". Faces whose surface has no analytic silhouette here
// (revolved, extruded, B-spline, offset surfaces, a torus at a slant) are left to projectOutlines.
void projectSilhouettes(const TopoDS_Face& face, const gp_Pln& plane, const ProjectTolerance& tol, const std::string& tag,
                        std::vector<ProjectedCurve>& out);
bool hasAnalyticSilhouette(const TopoDS_Face& face, const gp_Pln& plane);
// OCCT's hidden-line outlines (visible and hidden) of faces, in one run: tags "<tag>:<n>", n in geometric order.
void projectOutlines(const std::vector<TopoDS_Face>& faces, const gp_Pln& plane, const ProjectTolerance& tol,
                     const std::string& tag, std::vector<ProjectedCurve>& out);

// An edge lying in the plane already (a section), straight into sketch coordinates and classified.
void planarEdge(const TopoDS_Edge& edge, const gp_Pln& plane, const ProjectTolerance& tol, const std::string& tag,
                std::vector<ProjectedCurve>& out);

struct CleanOptions {
    bool keepPoints = false;   // points stay even where curves end (edges / vertices); else only lone ones
    bool merge = true;         // coincident curves are one, overlapping collinear lines and arcs of a circle united
    // Only the outline (the boundary of the shape's shadow on the plane): what's inside it goes.
    const TopoDS_Shape* outlineOf = nullptr;
    const gp_Pln* plane = nullptr;   // (with outlineOf)
};
// The clean pass (4.5): drops what has no length, merges coincident curves and overlapping collinear lines and arcs,
// keeps the outline if asked, turns elliptical arcs into conics, brings ends that nearly meet onto one point, and sorts
// by tag, then by geometry. Deterministic: the input's order doesn't matter. Tags are made unique ("#2", ...).
void cleanProjection(std::vector<ProjectedCurve>& pieces, const ProjectTolerance& tol, const CleanOptions& options);

// Points along a projected curve (for matching and tests), counter-clockwise for arcs.
std::vector<std::array<double, 2>> sampleProjected(const ProjectedCurve& c, int segments = 32);

} // namespace cc::doc::features
