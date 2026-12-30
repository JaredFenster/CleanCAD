#pragma once

// Things drawn over the model, always on top: an active sketch's curves, points, dimension
// labels and constraint glyphs, tool previews. World positions, projected every frame (they
// are few), so sizes stay in pixels whatever the zoom.

#include <QColor>
#include <QImage>
#include <QMouseEvent>
#include <QPointF>
#include <QRectF>
#include <QString>
#include <QVector3D>

#include <string>
#include <vector>
#include <memory>

namespace cc::kernel { struct MeshData; }

class QKeyEvent;

namespace cc::render {

struct OverlayLine {
    QVector3D a, b;
    QColor color;
    float width = 1.5f;      // logical pixels
    bool dashed = false;
    std::string id;          // reference geometry: what hovering / picking it names
    // > 0: a knockout, drawn in the canvas's own colour where it is (at this alpha) instead of `color`: a halo that matches
    // the background whatever its gradient (the origin's axes).
    float knockout = 0;
    bool through = false;    // reference geometry: drawn over the model, not hidden by it
};

struct OverlayPoint {
    QVector3D p;
    QColor color;
    float size = 6.f;        // logical pixels (a square, or a circle's diameter)
    bool filled = true;
    bool round = false;      // a circle (Fusion's sketch points)
    QColor outline = Qt::transparent;   // a rim, when not transparent
    std::string id;
    float outlineWidth = 1.1f;          // the rim's width (logical px)
    bool through = false;               // reference geometry: drawn over the model, not hidden by it
    bool padlock = false;                // a locked joint: a fixed-size lock instead of the point
};

// A filled triangle (arrowheads, profile shading), under the overlay's lines.
struct OverlayTriangle {
    QVector3D a, b, c;
    QColor color;
};

struct OverlayText {
    QVector3D at;            // the label's centre, before the offset
    QString text;
    QColor color;
    QColor background = Qt::transparent;   // transparent: none
    QPointF offset;          // logical pixels
    int pointSize = 9;
    // Drawn instead of the text when set: white with alpha coverage (an icon: constraint
    // badges), at its own device pixel ratio; tinted with `color`.
    QImage mask;
    QColor frame = Qt::transparent;   // a 1 px border round the background
    bool underline = false;     // a line under it (a radius dimension's shoulder)
    float angle = 0;            // radians, turned on screen (y down) about its centre
    float pad = 2;              // the background past the text: this across, half of it up and down
    float padY = -1;            // up and down, when not half of `pad`
    // > 0: the background is the canvas's own colour where the text is, at this alpha (a dimension's value: a knockout
    // that breaks the lines under it and matches the background, not a box).
    float knockout = 0;
    int pixelSize = 0;          // the font's size in logical px, when set (else pointSize)
    bool bold = false;
    // The knockout tinted with this colour, by its alpha (a selected dimension's value: its chip 12% of the selection).
    QColor knockoutTint = Qt::transparent;
    // The first `toneChars` characters in `toneColor` instead (a parameter-driven value's "fx:", in the secondary ink).
    int toneChars = 0;
    QColor toneColor = Qt::transparent;
    // Stacking (theme.md 7, SolidCraft's #44): a value whose box would land on another stacked value's steps along this
    // direction (logical px, screen; its dimension line or leader) a row at a time, either way, till it's clear. Zero: not
    // stacked. Pinned: it never moves (one being dragged) but the others keep off it. Moved, a line in `stackLine` runs from
    // where it was to where it is (its dimension line, drawn on out to it).
    QPointF stackDir;
    bool stackPinned = false;
    QColor stackLine = Qt::transparent;
    // For text printed on a plane, the world displacements per logical
    // pixel, measured from at. Zero vectors keep ordinary screen lettering.
    QVector3D planeRight, planeDown;
};

struct Overlay {
    std::vector<OverlayTriangle> triangles;
    std::vector<OverlayLine> lines;
    std::vector<OverlayPoint> points;
    std::vector<OverlayText> texts;
    bool editingSketch = false;
    bool empty() const { return !editingSketch && triangles.empty() && lines.empty() && points.empty() && texts.empty(); }
};

// Reference geometry in the model's space (visible sketches, the origin, construction planes
// and axes): drawn after the model and hidden behind it (depth-tested, not written), line widths
// and point sizes in pixels.
struct ReferenceQuad {
    QVector3D p[4];
    QColor fill;
    std::string id;
    bool through = false;    // drawn over the model, not hidden by it
};
struct Reference {
    std::vector<OverlayLine> lines;
    std::vector<OverlayPoint> points;
    std::vector<ReferenceQuad> quads;
    // Labels by it (the origin's axis names while one is being picked): drawn with the overlay, over the model.
    std::vector<OverlayText> texts;
    bool empty() const { return lines.empty() && points.empty() && quads.empty(); }
};

struct ModelImageGeometry {
    std::vector<float> vertices, normals;
};

struct ModelImage {
    std::string id;
    QImage image;
    qint64 imageKey = 0;                // the same key: the same picture
    std::vector<float> vertices;        // triangles: x, y, z, u, v
    float opacity = 1;
    std::string object;                // attachment: follows its live transform and visibility
    std::vector<float> normals;        // optional, 3 floats per vertex; empty is an unlit canvas
    float roughness = .45f, metallic = 0;
    bool repeat = false, surface = false;
    int layer = 0;                     // finishes first, decals in timeline order
    // Prepared off-thread and shared across unchanged image updates. Tool images
    // can continue filling the ordinary vectors above.
    std::shared_ptr<const ModelImageGeometry> geometry;
    std::shared_ptr<const cc::kernel::MeshData> sourceMesh;
    const std::vector<float>& vertexData() const { return geometry ? geometry->vertices : vertices; }
    const std::vector<float>& normalData() const { return geometry ? geometry->normals : normals; }
};

// A window encloses geometry, a crossing also takes anything it touches.
struct SelectionBox {
    QRectF rect;  // normalized, in logical screen pixels
    bool crossing;
    Qt::KeyboardModifiers modifiers;

    SelectionBox(QPointF start, QPointF end, Qt::KeyboardModifiers mods)
        : rect(QRectF(start, end).normalized()), crossing(end.x() < start.x()), modifiers(mods) {}
    bool segment(QPointF a, QPointF b) const;
    bool triangle(QPointF a, QPointF b, QPointF c) const;
};

// Takes the view's left button, hover and keys (a sketch tool); the middle button and the wheel
// keep navigating. Positions are in logical pixels. Return true when handled.
class ViewInputHandler {
public:
    virtual ~ViewInputHandler() = default;
    virtual bool mousePress(QMouseEvent*) { return false; }
    virtual bool mouseMove(QMouseEvent*) { return false; }
    virtual bool mouseRelease(QMouseEvent*) { return false; }
    virtual bool mouseDoubleClick(QMouseEvent*) { return false; }
    virtual bool keyPress(QKeyEvent*) { return false; }
    virtual bool keyRelease(QKeyEvent*) { return false; }
    // True: this key is the handler's (a value being typed), not a shortcut's.
    virtual bool wantsKey(QKeyEvent*) { return false; }
    // The view moved under the cursor (a pan, orbit or zoom by the mouse): where it is now
    // (logical px), for what follows the cursor (a tool's mark, a line being drawn).
    virtual void cursorMoved(QPointF) {}
    // Lightweight visual hint; must not query geometry or change the document.
    virtual QString cursorHint() const { return {}; }
    // Holding still on something brings up Select Other while this handler has the view (its picks come from the list,
    // through the view's pick context): true when it takes picks so (a dialog), false while it drags.
    virtual bool allowsSelectOther() { return false; }
    // The press it was given won't be followed by its release (Select Other took over): forget it.
    virtual void cancelPress() {}
    // Opt in only for pending picks. Manipulators and drawing drags keep the mouse.
    virtual bool canBoxSelect() { return false; }
    virtual void selectBox(const SelectionBox&) {}
};

// What the user does with reference geometry (ids as given to its lines, points and quads):
// hovering and selection are the view's; a press may start a drag the handler carries out.
class ReferenceInput {
public:
    virtual ~ReferenceInput() = default;
    // Pressed on `id` at `world` (on it): true to drag it (moves and the release come here).
    virtual bool referencePress(const std::string& id, const QVector3D& world, QMouseEvent*) { return false; }
    virtual void referenceDrag(QMouseEvent*) {}
    virtual void referenceRelease(QMouseEvent*) {}
    virtual void referenceHoverChanged(const std::string& id) {}   // "" when none
    virtual void referenceSelectionChanged() {}
};

// A HUD element drawn over everything by the view (the ViewCube): it gets the mouse events that
// fall inside it (logical pixels, the view's coordinates) instead of the model.
class HudInput {
public:
    virtual ~HudInput() = default;
    virtual bool hudContains(QPointF logical) const = 0;
    virtual void hudPress(QMouseEvent*) {}
    virtual void hudMove(QMouseEvent*) {}
    virtual void hudRelease(QMouseEvent*) {}
    virtual void hudLeave() {}
    // A double-click inside it (true: taken).
    virtual bool hudDoubleClick(QMouseEvent*) { return false; }
    // A key while it holds the mouse (a drag: Esc gives it up). True: taken.
    virtual bool hudKey(QKeyEvent*) { return false; }
};

} // namespace cc::render
