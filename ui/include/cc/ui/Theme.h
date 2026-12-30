#pragma once
#include <QCursor>

// The look: one palette of tokens (docs/solidcraft/theme.md), light and dark. Everything that draws asks here for its colours
// and its widths, so a change of theme changes the whole app and nothing picks a colour of its own (tests/python/
// test_theme_sources.py holds every other source to that; tests/test_theme.cpp holds the tokens to their contrast).
//
// A theme is a mode (light or dark), a body colour (the default appearance of a body and the solids inside icons), an accent
// (the chrome's: the active tab, focus, primary buttons, check boxes, links) and a usage (where the icons' accent changes).
// The view's meanings never follow the body or the accent: the sketch's states (free blue, done near-black, construction orange,
// projected purple, fixed green, conflict red), X / Y / Z, the datums' amber and the selection's blue are the same in every theme.
// The icons are drawn in code (no image files, crisp at any scale), redrawn in the theme of the moment.

#include <QColor>
#include <QIcon>
#include <QString>
#include <QStringList>

namespace cc::ui::theme {

enum class Mode { Light, Dark };

struct Palette {
    // ---- Chrome ----
    QColor accent;        // lines in the accent: the active tab's underline, focus rings, checked marks (>= 3:1 on the toolbar)
    QColor accentFill;    // fills in the accent: primary buttons, a ticked box, a selected text's background
    QColor accentText;    // text in the accent: links, the active tab's label (>= 4.5:1 on the toolbar)
    QColor onAccent;      // text on accentFill (>= 4.5:1)
    QColor text, textDim, caption, disabled;   // text (>= 12:1), secondary (>= 6:1), captions (>= 4.5:1), disabled
    QColor appBar, toolbar, border, separator;
    QColor hover, hoverBorder, pressed, pressedBorder;
    QColor menu, menuSelected, menuBorder;
    QColor card, cardBorder;   // the floating panels (browser, palette, nav bar)
    QColor timeline;
    QColor field, fieldBorder; // line edits, check boxes
    QColor success, onSuccess, warning, danger;   // the one green, amber and red for status (danger is the only red)
    QColor shadow;        // under a sheet of paper, a popup
    QColor tooltipKey;    // a shortcut in a tooltip
    QColor agent, agentHighlight;

    // ---- The view ----
    QColor canvasTop, canvasBottom;
    QColor modelBody;     // a body in the view with no appearance of its own (the body colour's)
    QColor bodyEdge;      // a body's edges
    QColor selectFace, hoverFace, selectEdge, hoverEdge;   // the view's highlights (hoverEdge: reference geometry's hover)
    // SolidCraft's highlight look: selection blue, the hover neutral. An edge's core and its halo (rim), a whole body
    // selected, and the hover's black core in a grey halo (a hovered face is its own colour lightened). Fixed, not the accent.
    QColor selectRim, bodySelected, hoverCore, hoverHalo;
    QColor referenceHover, referenceSelect;
    QColor previewCut, previewCutEdge;   // red removal previews
    QColor windowBox, crossingBox;   // a box selection left to right / right to left
    QColor manipulator;   // an arrow, dial or handle to drag (fixed blue, not the accent)
    QColor hot;           // a manipulator under the mouse
    QColor orbitPivot, orbitPivotRim;   // the point an orbit turns about, while orbiting: a dot in a rim
    QColor gridMinor, gridMajor;     // with alpha: over whatever is under them
    QColor sectionCap;    // a section's cut face with no colour of its own
    QColor annotation;    // cc.view.annotate's default
    QColor labelText, labelChip;     // a label in the view (a measure's value, a note)
    QColor outOfDate;     // an occurrence whose file changed: its dot (its text: warning)
    QColor favorite;      // a favourite parameter's star
    // The ViewCube (Fusion's: near-white faces, mid-grey edges and labels, the same in both modes).
    QColor cubeTop, cubeBottom, cubeEdge, cubeBevel, cubeText, cubeGrip;

    // ---- Axes, origin, datums (one set, used everywhere) ----
    QColor axisX, axisY, axisZ;
    QColor datum, datumFill, datumPreview, datumPreviewFill;
    QColor originRing, originFill;
    QColor triadRim;      // the dark rim under a joint origin's or a dialog's triad

    // ---- Sketch ----
    QColor sketchFree, sketchDone, sketchFixed, sketchConstruction, sketchProjected, sketchConflict, sketchSelected;
    QColor sketchHalo;    // under every curve, point and mark (curve width + haloExtra)
    QColor pointFill;     // a free point's fill
    QColor guide;         // inference lines, control polygons
    QColor glyphInk, glyphChip, glyphBorder;   // a constraint mark on its chip
    QColor snap;          // where a click lands
    float profileAlpha, profileHoverAlpha;     // the free colour's wash over a closed profile

    // ---- Dimensions ----
    QColor dimText, dimLine, dimDriven, dimFx;
    QColor valueBorder;   // a value box's frame, not taking keys
    float dimChipAlpha;   // the canvas behind a value, at this alpha

    // ---- A drawing's sheet (paper: the same in both modes) ----
    QColor paper, paperInk, paperHidden, paperTangent, paperDim, paperHatch, paperPick, paperLabel, paperDesk, paperDeskText;

    // ---- Analysis bands, coolest to warmest (deviation, curvature) ----
    QColor bandCool3, bandCool2, bandCool1, bandOk, bandWarm1, bandWarm2, bandWarm3;

    // ---- Icons (ui/src/Icons.cpp) ----
    QColor iconInk, iconUi, iconSketch;   // icon strokes: general line art, app-bar, sketch curves
    QColor iconDim;       // an icon's secondary lines
    QColor bodyHi, bodyMid, bodyLo;       // a solid's three faces: top, left, right (P1, P2, P3; the body colour's)
    QColor iconOutline;   // the dark outline round a solid's faces and along its creases (theme.md 9.2's iconInk)
    QColor iconGuide;     // construction dashes, references
    QColor iconDanger;    // delete, clear (= danger)
    QColor iconFinish;    // Finish Sketch's check
    // Family ramps (pale face, mid face, strong face / strokes): solid blue, construct amber, surface teal, mesh ochre.
    QColor iconA1, iconA2, iconA3;
    QColor iconConstruct1, iconConstruct2, iconConstruct3;
    QColor iconSurface1, iconSurface2, iconSurface3;
    QColor iconMesh1, iconMesh2, iconMesh3;

    // Older names, kept for the code that uses them.
    QColor construction, projected;   // = sketchConstruction, sketchProjected

    // ---- Widths and sizes (logical px) ----
    float curveWidth, constructionWidth, selectedWidth, hoverWidth, glowWidth, haloExtra;
    float dimLineWidth, arrowLength, arrowHalf, extensionGap, extensionOver;
    int dimFontPx;
};

// One of the theme's named colours. `dark` and `light` are its values on each toolbar.
struct BodyColour {
    QString id, name;
    QColor inkDark, dimDark, hiDark, midDark, loDark;
    QColor inkLight, dimLight, hiLight, midLight, loLight;
};
struct AccentColour {
    QString id, name;
    QColor dark, light;
};
struct ThemeChoice {
    Mode mode = Mode::Light;
    QString body = QStringLiteral("steel");
    QString accent = QStringLiteral("blue");
    QString usage = QStringLiteral("cad");   // cad | one | kind | does: where the icons' accent changes
    QString profile = QStringLiteral("studio");   // complete neutral workspace palette
    bool operator==(const ThemeChoice&) const = default;
};
struct ThemePreset {
    QString name, about, body, accent, usage;
    QString id;
    Mode mode;
};
const QList<BodyColour>& bodyColours();
const QList<AccentColour>& accentColours();
const QList<ThemePreset>& themePresets();
ThemeChoice presetChoice(const QString& id);   // unknown id: current choice

// Presentation only: changing these never edits a design or starts regeneration.
struct InterfaceOptions {
    int iconSize = 24;
    bool labels = true;
    bool propertiesLeft = true;
    bool cursorBadges = true;
    bool operator==(const InterfaceOptions&) const = default;
};
const InterfaceOptions& interfaceOptions();
void setInterfaceOptions(InterfaceOptions options);   // validates and persists

void setTheme(const ThemeChoice& choice);   // unknown names keep what they had
const ThemeChoice& currentTheme();
ThemeChoice savedTheme();                   // from the settings; what the app starts in
void saveTheme();

void setMode(Mode m);
Mode mode();
inline bool dark() { return mode() == Mode::Dark; }
const Palette& pal();
inline const Palette& tokens() { return pal(); }
// The palette a choice gives, without choosing it (the contrast test goes through every one).
Palette paletteFor(const ThemeChoice& choice);

// The accent an icon of this name is drawn in, under the theme's usage.
QColor iconAccent(const QString& iconName);
// Its ramp (pale face, mid face, strong face and strokes), under the theme's usage.
struct Ramp {
    QColor a1, a2, a3;
};
Ramp iconRamp(const QString& iconName);
// a + (b - a) * t, alpha included.
QColor mixed(const QColor& a, const QColor& b, double t);
// `c` at alpha `a` (0..1).
QColor withAlpha(QColor c, double a);
// `top` (with its alpha) laid over the opaque `under`.
QColor over(const QColor& top, const QColor& under);
// WCAG 2.x: relative luminance, and the contrast ratio of two opaque colours (1..21).
double luminance(const QColor& c);
double contrast(const QColor& a, const QColor& b);
QColor inkOn(const QColor& bg);
// `c` moved towards black or white (whichever gains) until it stands `ratio` against `bg`.
QColor ensureContrast(const QColor& c, const QColor& bg, double ratio);

// The canvas background, as the renderer draws it: t = 0 at its top, 1 at its bottom.
QColor canvasAt(double t);

QString styleSheet();
QIcon icon(const QString& name);                 // a drawn icon; an empty one for unknown names
bool hasIcon(const QString& name);
QCursor cursor(const QString& hint, qreal dpr = 1);
QStringList iconNames();                         // every drawn icon, sorted

// A mask's ink: white coverage on transparent, tinted when it's drawn (constraint marks, the text atlas).
inline const QColor kCoverage{255, 255, 255};
inline const QColor kFinish{43, 125, 58};        // Finish Sketch (= success, light)
// Markup is saved into screenshots. Change Review colours denote geometry state.
inline const QColor kMarkupRed{222, 86, 63}, kMarkupBlue{52, 134, 216}, kMarkupYellow{228, 186, 59};
inline const QColor kReviewUnchanged{145, 151, 158}, kReviewRemoved{214, 92, 92}, kReviewAdded{67, 176, 133};
// Fixed analysis colours: the legend must match the tendon's physical shortening/lengthening ramp.
inline const QColor kTendonShorter{44, 116, 216};
inline const QColor kTendonLonger{220, 66, 50};

} // namespace cc::ui::theme
