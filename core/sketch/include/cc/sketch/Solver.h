#pragma once

// The constraint solver. Every constraint and driving dimension becomes one or more equations
// in the free coordinates (point x/y, circle radii); points joined by coincident or concentric
// constraints share their variables. The system splits into independent parts, each solved by
// Newton's method with minimum-norm steps: geometry moves as little as the constraints need,
// which is what keeps an under-constrained sketch where you drew it.
//
// Dragging adds the dragged points' targets as a second, weaker task: the constraints always
// hold, and the dragged points get as close to the cursor as they allow.
//
// After solving, the Jacobian tells what is left: the degrees of freedom, which points and
// curves can still move (blue in the UI; the rest are black), and which constraints add nothing
// (redundant: none of their equations adds to what the others already fix). A redundant one that
// holds is harmless (the document keeps it, drawn dimmed); one that doesn't hold conflicts.

#include "cc/sketch/Sketch.h"

#include <map>
#include <string>
#include <vector>

namespace cc::sketch {

struct DragTarget {
    std::string point;   // a point; or a circle: its rim through (x, y), its centre where it is
    double x = 0, y = 0;
};

struct SolveOptions {
    int maxIterations = 60;
    double tolerance = 1e-9;     // on every residual (mm, or radians)
    std::vector<DragTarget> drag;
    bool analyze = true;         // degrees of freedom, free geometry, redundancy
    // Constraints / dimensions to weigh last when deciding which of several equivalent ones is
    // redundant: the ones just added, so they are the ones reported.
    std::vector<std::string> checkLast;
    // Dimension values the sketch doesn't have yet (an edit, a parameter changed), SolidCraft's way:
    // tried at once from where the sketch is; if that fails or turns the sketch over (see
    // SolveResult::flipped), stepped there from the values it measures now (a step that fails is
    // halved, one that works doubled), so it keeps its shape and stays on its branch. Not for drags.
    bool continuation = false;
    // Group drag uses one translation for all target points. Selected circle
    // and ellipse radii can also be held constant for just this solve.
    bool translateTogether = false;
    std::vector<std::string> fixedRadii;
};

struct SolveResult {
    bool ok = false;                         // every constraint and dimension holds
    int iterations = 0;
    double maxResidual = 0;
    int dof = 0;                             // degrees of freedom left
    std::vector<std::string> failed;         // constraints / dimensions that don't hold
    std::vector<std::string> redundant;      // constraints / dimensions that add nothing
    // For a redundant one: the constraints and dimensions (before it in the checking order) it
    // follows from, as far as the equations say (empty: from fixed geometry, or not worked out).
    std::map<std::string, std::vector<std::string>> impliedBy;
    std::vector<std::string> freePoints;     // points that can still move
    std::vector<std::string> freeCurves;     // curves not fully constrained
    std::string error;                       // a constraint that makes no sense (bad refs)
    double ms = 0;
    // With continuation: how it went, for whoever refuses such edits (SolidCraft's checks). The
    // result turns the sketch over where no way there kept it the right way round: a corner's
    // sense, a triangle's, a point's side of a line it's dimensioned from, a horizontal / vertical
    // distance's direction (`flippedAt`: the corner points, triangles' points or dimensions).
    bool flipped = false;
    std::vector<std::string> flippedAt;
    int steps = 0;                           // continuation steps taken (0: at once)
    double moved = 0;                        // how far the farthest point went (mm)
    double extent = 0;                       // the sketch's size before: its diagonal and its largest dimension
    std::vector<std::string> collapsed;      // curves shrunk to nothing (from over 1e-3 mm to under 1e-5)
};

// Solves in place: positions, radii and branch flips are updated (also when it fails: the
// result is then the closest it got). Driven dimensions get their measured values.
SolveResult solve(Sketch& sketch, const SolveOptions& options = {});

// Compare two poses of the same sketch, including a section scale used to seed an edit.
bool changesTangent(const Sketch& from, const Sketch& to);

// The signs that say which way round a sketch is (SolidCraft's orientation keeping): each
// line-line corner's turn, each triangle of lines and point-to-point distances, a point's side of
// a line it's dimensioned from, a horizontal / vertical distance's direction. A sign only where
// it's clear (above 1e-3 of the sketch's size). `skipCorners`: corners between these curves' pairs
// (an angle being changed may turn them on purpose). Keyed by what they're about.
std::map<std::string, int> orientation(const Sketch& sketch,
                                       const std::vector<std::pair<std::string, std::string>>& skipCorners = {});

} // namespace cc::sketch
