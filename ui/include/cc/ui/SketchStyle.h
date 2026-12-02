#pragma once

// The sketch's look, Fusion's and SolidWorks' (docs/solidcraft/theme.md 4.4 and 6), every colour a token of the theme's
// (cc/ui/Theme.h): under-defined curves blue, fully defined near-black (near-white in dark), fixed green, construction orange
// and dashed, projected purple, conflicts red; a halo under every curve, point and mark so they read on any face; closed
// profiles a pale wash of the free blue; free points a ring on a fill, constrained ones a small filled dot, none where curves
// join; the sketch's X and Y in the axes' colours; dimensions in neutral ink; constraint marks as small badges on a chip.
// Used by the sketch editor and by sketches shown outside it.

#include "cc/sketch/Sketch.h"

#include <QColor>
#include <QImage>
#include <QVector3D>

#include <TopoDS_Face.hxx>

#include <array>
#include <vector>

namespace cc::ui::sketchstyle {

QColor freeCurve();          // not fully constrained
QColor constrainedCurve();   // fully constrained
QColor fixedCurve();         // fixed (Fix constraint)
QColor construction();
QColor projected();
QColor profileFill();
QColor profileHoverFill();
QColor pointRim();           // a free point: hollow circle
QColor pointFill();
QColor pointConstrained();   // a constrained point: filled dot
QColor dimText();
QColor dimLine();
QColor dimArrow();
QColor glyphIcon();          // a constraint mark's ink
QColor glyphChip();          // the chip under it, and its 1 px border
QColor glyphBorder();
QColor glyphHalo();          // = halo()
QColor halo();               // under every curve, point and mark: light on the light theme, dark on the dark
QColor axisX();
QColor axisY();
QColor originRing();

// Line widths (logical px): 2 on the light theme, 1.75 on the dark (where light lines bloom); construction 1.25.
float curveWidth();
float constructionWidth();
inline constexpr float kPointSize = 6.f;            // a free point's ring (logical px)
inline constexpr float kConstrainedPointSize = 5.f;

// A constraint's mark: white on transparent (tinted when drawn), kGlyphSize logical px square, drawn on a chip
// (glyphChip(), framed in glyphBorder()); `dpr` device pixels per logical one; `halo`: its strokes widened (a rim).
inline constexpr int kGlyphSize = 16;
QImage glyph(cc::sketch::ConstraintType type, double dpr, bool halo = false);

// A profile's triangles (world coordinates), meshed once per face.
const std::vector<std::array<QVector3D, 3>>& profileTriangles(const TopoDS_Face& face);

} // namespace cc::ui::sketchstyle
