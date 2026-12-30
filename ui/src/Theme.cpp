#include "cc/ui/Theme.h"
#include "ViewportColours.h"

#include <QDir>
#include <QFile>
#include <QPolygonF>
#include <QImage>
#include <QPainter>
#include <QSet>
#include <QSettings>

#include <algorithm>
#include <cmath>

namespace cc::ui::theme {

const QColor cream{0xf2, 0xe5, 0xcb};

QColor originPlaneColour()
{
    return tokens().canvasTop.lightness() < 128 ? QColor(99, 182, 252) : QColor(34, 116, 200);
}

// The tokens' values are theme.md's (docs/solidcraft/theme.md 4), measured against each other with the WCAG formula:
// tests/test_theme.cpp holds them to it for every mode, body and accent.

namespace {

QColor rgb(int hex, int alpha = 255)
{
    return QColor((hex >> 16) & 0xff, (hex >> 8) & 0xff, hex & 0xff, alpha);
}
int alphaOf(double a) { return std::clamp(int(std::lround(a * 255)), 0, 255); }

// The body colours: a body with no appearance of its own, and the solids inside icons (top, left, right faces).
const QList<BodyColour> kBodies{
    {"steel", "Steel", rgb(0xDCE3EA), rgb(0x8D96A5), rgb(0xBCC6CE), rgb(0x8999A6), rgb(0x606F7C),
     rgb(0x343A42), rgb(0x7D8694), rgb(0xE4E7EA), rgb(0xB9C0C7), rgb(0x909BA4)},
    {"graphite", "Graphite", rgb(0xE4E8EE), rgb(0x8D96A5), rgb(0x9AA3B1), rgb(0x6B7380), rgb(0x4B525E),
     rgb(0x22262D), rgb(0x6F7886), rgb(0x8F98A6), rgb(0x5F6774), rgb(0x3F4652)},
    {"stone", "Warm stone", rgb(0xECE7DE), rgb(0x9C958A), rgb(0xDCD5C8), rgb(0xA69E8F), rgb(0x6E675B),
     rgb(0x33302A), rgb(0x857E72), rgb(0xDDD7CB), rgb(0xB6AE9F), rgb(0x878071)},
    {"slate", "Slate blue", rgb(0xE2E9F2), rgb(0x8B9AB0), rgb(0xBDD0E8), rgb(0x7F9EC5), rgb(0x4F6E94),
     rgb(0x27303D), rgb(0x74849A), rgb(0xC6D6EB), rgb(0x8EA9CC), rgb(0x5A7AA0)},
    {"brass", "Brass", rgb(0xF0E7D4), rgb(0xA59A82), rgb(0xEFD593), rgb(0xC49D52), rgb(0x84652E),
     rgb(0x3A3220), rgb(0x8A7D60), rgb(0xEFD894), rgb(0xCDA857), rgb(0x917032)},
    {"copper", "Copper", rgb(0xF2E4DA), rgb(0xA8958A), rgb(0xF2BD9D), rgb(0xCA7C53), rgb(0x864B2E),
     rgb(0x3B2A21), rgb(0x8C7468), rgb(0xF2C0A2), rgb(0xD2895C), rgb(0x985631)},
    {"teal", "Teal", rgb(0xDFF0EE), rgb(0x86A5A1), rgb(0x9FE0D6), rgb(0x52AEA2), rgb(0x2E746B),
     rgb(0x1F3532), rgb(0x688A85), rgb(0xAAE3DA), rgb(0x5FB7AB), rgb(0x357E74)},
    {"sage", "Sage", rgb(0xE8EDE1), rgb(0x94A088), rgb(0xC8D9B4), rgb(0x90AA76), rgb(0x5E774A),
     rgb(0x2C3326), rgb(0x7A866D), rgb(0xCDDCBA), rgb(0x9AB280), rgb(0x688252)},
};
// The accents (the chrome's; the icons' too, under the usage). Light values for the light toolbar, dark for the dark one;
// what's drawn is moved as far as it needs to stand against the toolbar (paletteFor).
const QList<AccentColour> kAccents{
    {"blue", "Blue", rgb(0x75BDFF), rgb(0x066DC5)},
    {"teal", "Teal", rgb(0x2CC4B8), rgb(0x0E8A82)},
    {"green", "Green", rgb(0x4FC97A), rgb(0x1E8A4A)},
    {"citron", "Citron", rgb(0xCDD64A), rgb(0x8A910F)},
    {"amber", "Amber", rgb(0xFFBC55), rgb(0xB46A07)},
    {"orange", "Orange", rgb(0xFF8A3D), rgb(0xC85A0C)},
    {"coral", "Coral", rgb(0xFF6B5E), rgb(0xCC3A2E)},
    {"magenta", "Magenta", rgb(0xF06BB4), rgb(0xB82D7C)},
    {"violet", "Violet", rgb(0xA78BFA), rgb(0x6D4FD8)},
};
const QList<ThemePreset> kPresets{
    {"Studio", "White ribbon and a pale blue-grey canvas", "steel", "blue", "cad", "studio", Mode::Light},
    {"Drafting", "Warm white surfaces with a paper-like canvas", "steel", "blue", "cad", "drafting", Mode::Light},
    {"Graphite", "Cool charcoal panels and a slate canvas", "steel", "blue", "cad", "graphite", Mode::Dark},
    {"Carbon", "Deep neutral surfaces with clear separation", "steel", "blue", "cad", "carbon", Mode::Dark},
};

QString profileForMode(const QString& id, Mode mode)
{
    const bool alternate = id == QLatin1String("drafting") || id == QLatin1String("carbon");
    return mode == Mode::Dark ? (alternate ? QStringLiteral("carbon") : QStringLiteral("graphite"))
                              : (alternate ? QStringLiteral("drafting") : QStringLiteral("studio"));
}

void workspaceSurfaces(Palette& p, const ThemeChoice& c)
{
    const QString id = profileForMode(c.profile, c.mode);
    if (id == QLatin1String("studio")) {
        p.appBar = rgb(0xE2EAF3); p.toolbar = rgb(0xFFFFFF); p.card = rgb(0xF6F9FC);
        p.timeline = rgb(0xF5F8FC); p.field = p.menu = rgb(0xFFFFFF);
        p.border = p.cardBorder = p.menuBorder = rgb(0xC4D0DD); p.separator = rgb(0xD9E2EC);
        p.fieldBorder = rgb(0xB2C1D1); p.canvasTop = rgb(0xD8E3EF); p.canvasBottom = rgb(0xFAFCFE);
    } else if (id == QLatin1String("drafting")) {
        p.appBar = rgb(0xE3E1DC); p.toolbar = rgb(0xF5F4F0); p.card = rgb(0xFAF9F5);
        p.timeline = rgb(0xECEAE4); p.field = p.menu = rgb(0xFFFFFC);
        p.border = p.cardBorder = p.menuBorder = rgb(0xCCCAC2); p.separator = rgb(0xE0DED6);
        p.fieldBorder = rgb(0xB9B8AE); p.canvasTop = rgb(0xEEECE5); p.canvasBottom = rgb(0xFAF9F4);
    } else if (id == QLatin1String("graphite")) {
        p.appBar = rgb(0x1C232D); p.toolbar = rgb(0x2B3440); p.card = rgb(0x252D38);
        p.timeline = rgb(0x222A34); p.field = rgb(0x19212B); p.menu = rgb(0x2B3440);
        p.border = p.cardBorder = p.menuBorder = rgb(0x465362); p.separator = rgb(0x414D5C);
        p.fieldBorder = rgb(0x526275); p.canvasTop = rgb(0x394654); p.canvasBottom = rgb(0x202730);
    } else {
        p.appBar = rgb(0x17191C); p.toolbar = rgb(0x202327); p.card = rgb(0x24272B);
        p.timeline = rgb(0x191C20); p.field = rgb(0x171A1E); p.menu = rgb(0x24272B);
        p.border = p.cardBorder = p.menuBorder = rgb(0x3E444B); p.separator = rgb(0x333940);
        p.fieldBorder = rgb(0x525C67); p.canvasTop = rgb(0x292D33); p.canvasBottom = rgb(0x191D22);
    }
    p.gridMinor = withAlpha(c.mode == Mode::Dark ? rgb(0xFFFFFF) : rgb(0x303840), 0.035);
    p.gridMajor = withAlpha(c.mode == Mode::Dark ? rgb(0xFFFFFF) : rgb(0x303840), 0.09);
    p.labelChip = withAlpha(p.field, 0.94);
    // Preserve meaning colours while ensuring every neutral surface reads at small CAD text sizes.
    for (const QColor& bg : {p.toolbar, p.appBar, p.card, p.field, p.menu, p.timeline}) {
        p.text = ensureContrast(p.text, bg, 7.0);
        p.textDim = ensureContrast(p.textDim, bg, 4.5);
        p.caption = ensureContrast(p.caption, bg, 4.5);
        p.danger = ensureContrast(p.danger, bg, 4.5);
        p.warning = ensureContrast(p.warning, bg, 4.5);
    }
}

const BodyColour* bodyById(const QString& id)
{
    for (const BodyColour& b : kBodies)
        if (b.id == id)
            return &b;
    return nullptr;
}
const AccentColour* accentById(const QString& id)
{
    for (const AccentColour& a : kAccents)
        if (a.id == id)
            return &a;
    return nullptr;
}

ThemeChoice g_choice;

// The neutral palette of a mode: chrome, the view, the sketch, dimensions, paper. Nothing here follows the body or the accent.
Palette base(bool dk)
{
    Palette p;
    if (!dk) {
        p.appBar = rgb(0xE9EBEE);
        p.toolbar = rgb(0xF5F6F8);
        p.card = rgb(0xFAFBFC);
        p.cardBorder = rgb(0xD4D8DE);
        p.timeline = rgb(0xEEF0F3);
        p.border = rgb(0xD4D8DE);
        p.separator = rgb(0xE3E6EA);
        p.field = rgb(0xFFFFFF);
        p.fieldBorder = rgb(0xBFC5CD);
        p.menu = rgb(0xFFFFFF);
        p.menuBorder = rgb(0xD4D8DE);
        p.text = rgb(0x1D2228);
        p.textDim = rgb(0x4B535D);
        p.caption = rgb(0x5F6771);
        p.disabled = rgb(0x9AA1AA);
        p.success = rgb(0x2B7D3A);
        p.onSuccess = rgb(0xFFFFFF);
        p.warning = rgb(0x9A6200);
        p.danger = rgb(0xC92A2A);
        p.shadow = rgb(0x000000, 50);
        p.tooltipKey = rgb(0x6A727C);

        p.canvasTop = rgb(0xE8ECF1);
        p.canvasBottom = rgb(0xFBFCFD);
        p.bodyEdge = rgb(0x293443);
        p.windowBox = rgb(0x0B6BCB);
        p.crossingBox = rgb(0x2B7D3A);
        p.manipulator = rgb(0x0B6BCB);
        p.hot = rgb(0xE08A00);
        p.orbitPivot = rgb(0x22A03A);
        p.orbitPivotRim = rgb(0xFFFFFF);
        p.gridMinor = QColor(20, 40, 70, alphaOf(0.07));
        p.gridMajor = QColor(20, 40, 70, alphaOf(0.16));
        p.sectionCap = rgb(0xE08A3A);
        p.labelText = rgb(0x1D2228);
        p.labelChip = rgb(0xFFFFFF, alphaOf(0.92));

        p.axisX = rgb(0xD93A32);
        p.axisY = rgb(0x23873A);
        p.axisZ = rgb(0x2F6BD8);
        p.datum = rgb(0xB06400);
        p.datumFill = rgb(0xF2A93B, alphaOf(0.10));
        p.datumPreview = rgb(0xD97A00);
        p.datumPreviewFill = rgb(0xF2A93B, alphaOf(0.24));
        p.originRing = rgb(0x3A414A);
        p.originFill = rgb(0xFFFFFF);

        p.sketchFree = rgb(0x1A5FD1);
        p.sketchDone = rgb(0x14181D);
        p.sketchFixed = rgb(0x22863A);
        p.sketchConstruction = rgb(0xB85A00);
        p.sketchProjected = rgb(0x9B36C2);
        p.sketchSelected = rgb(0x0284C7);
        p.sketchHalo = rgb(0xFFFFFF, alphaOf(0.85));
        p.pointFill = rgb(0xFFFFFF);
        p.guide = rgb(0x6F879C);
        p.glyphInk = rgb(0x5B636D);
        p.glyphChip = rgb(0xFFFFFF, alphaOf(0.90));
        p.glyphBorder = rgb(0xC9CED5);
        p.profileAlpha = 0.08f;
        p.profileHoverAlpha = 0.18f;

        p.dimText = rgb(0x1D2228);
        p.dimLine = rgb(0x5B636D);
        p.dimDriven = rgb(0x6E7680);
        p.valueBorder = rgb(0x8A939E);

        p.paperDesk = rgb(0xC4C8D0);
        p.paperDeskText = rgb(0x3C3F46);
        p.iconInk = rgb(0x2E3A48);
        p.iconOutline = rgb(0x2E3A48);
        p.iconGuide = rgb(0x6F879C);
        p.iconA1 = rgb(0xB8E2FF);
        p.iconA2 = rgb(0x459EE7);
        p.iconA3 = rgb(0x1764A7);
        p.iconConstruct1 = rgb(0xF6D9A8);
        p.iconConstruct2 = rgb(0xE39B2E);
        p.iconConstruct3 = rgb(0xB06400);
        p.iconSurface1 = rgb(0xBDE7E2);
        p.iconSurface2 = rgb(0x2FA597);
        p.iconSurface3 = rgb(0x0E7C72);
        p.iconMesh1 = rgb(0xF0DFA0);
        p.iconMesh2 = rgb(0xC9A21A);
        p.iconMesh3 = rgb(0x8A6D00);
        p.curveWidth = 2.0f;
    } else {
        p.appBar = rgb(0x1E2126);
        p.toolbar = rgb(0x2B2F36);
        p.card = rgb(0x24282E, alphaOf(0.96));
        p.cardBorder = rgb(0x3C424B);
        p.timeline = rgb(0x272B31);
        p.border = rgb(0x3C424B);
        p.separator = rgb(0x343941);
        p.field = rgb(0x1C1F24);
        p.fieldBorder = rgb(0x4A515B);
        p.menu = rgb(0x2B2F36);
        p.menuBorder = rgb(0x464C56);
        p.text = rgb(0xE7EAEE);
        p.textDim = rgb(0xB4BBC4);
        p.caption = rgb(0x9DA5AF);
        p.disabled = rgb(0x636A73);
        p.success = rgb(0x2B7D3A);
        p.onSuccess = rgb(0xFFFFFF);
        p.warning = rgb(0xE8B04A);
        p.danger = rgb(0xFF6B5E);
        p.shadow = rgb(0x000000, 90);
        p.tooltipKey = rgb(0x9199A3);

        p.canvasTop = rgb(0x3B414C);
        p.canvasBottom = rgb(0x2A2F37);
        p.bodyEdge = rgb(0x0E1013);
        p.windowBox = rgb(0x3D8EF0);
        p.crossingBox = rgb(0x3FA552);
        p.manipulator = rgb(0x3D8EF0);
        p.hot = rgb(0xFFB547);
        p.orbitPivot = rgb(0x4CC764);
        p.orbitPivotRim = rgb(0x14181D);
        p.gridMinor = QColor(255, 255, 255, alphaOf(0.06));
        p.gridMajor = QColor(255, 255, 255, alphaOf(0.13));
        p.sectionCap = rgb(0xE2924A);
        p.labelText = rgb(0xE7EAEE);
        p.labelChip = rgb(0x24282E, alphaOf(0.92));

        p.axisX = rgb(0xF0625A);
        p.axisY = rgb(0x56C26A);
        p.axisZ = rgb(0x5B8FF2);
        p.datum = rgb(0xF0A847);
        p.datumFill = rgb(0xF0A847, alphaOf(0.14));
        p.datumPreview = rgb(0xFFB547);
        p.datumPreviewFill = rgb(0xF0A847, alphaOf(0.28));
        p.originRing = rgb(0xD6DBE1);
        p.originFill = rgb(0x2A2F37);

        p.sketchFree = rgb(0x5EA3FF);
        p.sketchDone = rgb(0xF2F4F7);
        p.sketchFixed = rgb(0x62C772);
        p.sketchConstruction = rgb(0xFF9F43);
        p.sketchProjected = rgb(0xD486F0);
        p.sketchSelected = rgb(0x38D0FF);
        p.sketchHalo = rgb(0x1E2228, alphaOf(0.75));
        p.pointFill = rgb(0x1E2228);
        p.guide = rgb(0x8093A4);
        p.glyphInk = rgb(0xB4BBC4);
        p.glyphChip = rgb(0x2B2F36, alphaOf(0.90));
        p.glyphBorder = rgb(0x4A515B);
        p.profileAlpha = 0.14f;
        p.profileHoverAlpha = 0.24f;

        p.dimText = rgb(0xE7EAEE);
        p.dimLine = rgb(0xA3ACB7);
        p.dimDriven = rgb(0x8D95A0);
        p.valueBorder = rgb(0x6A727C);

        p.paperDesk = rgb(0x34363C);
        p.paperDeskText = rgb(0xDCDCE1);
        p.iconInk = rgb(0xDCE3EA);
        p.iconOutline = rgb(0x14171B);
        p.iconGuide = rgb(0x8093A4);
        p.iconA1 = rgb(0xB6E1FF);
        p.iconA2 = rgb(0x61B1F4);
        p.iconA3 = rgb(0x2D7CBF);
        p.iconConstruct1 = rgb(0xC99A5A);
        p.iconConstruct2 = rgb(0xE39B2E);
        p.iconConstruct3 = rgb(0xF0A847);
        p.iconSurface1 = rgb(0x5FB3A9);
        p.iconSurface2 = rgb(0x2FA597);
        p.iconSurface3 = rgb(0x2CC4B8);
        p.iconMesh1 = rgb(0xB59A45);
        p.iconMesh2 = rgb(0xC9A21A);
        p.iconMesh3 = rgb(0xD9B83A);
        p.curveWidth = 1.75f;
    }
    p.sketchConflict = p.danger;
    p.snap = p.sketchSelected;
    p.dimFx = p.textDim;
    p.dimChipAlpha = 0.88f;
    p.annotation = p.danger;
    p.triadRim = rgb(0x14181D, alphaOf(0.6));
    p.construction = p.sketchConstruction;
    p.projected = p.sketchProjected;
    p.iconUi = p.iconInk;
    p.iconDanger = p.danger;
    p.iconFinish = p.success;
    p.agent = dk ? rgb(0xBF9AF3) : rgb(0x753BAE);
    p.agentHighlight = dk ? rgb(0xF2DDFF) : rgb(0xAF70DF);

    // The selection and the hover (round 1's, SolidCraft's): the same blues in both modes, never the accent.
    p.selectFace = rgb(0x4C7FCB);
    p.selectEdge = rgb(0x007FFF);
    p.selectRim = rgb(0x7FBFFF);
    p.bodySelected = rgb(0x6EAAEB);
    p.hoverCore = rgb(0x000000);
    p.hoverHalo = rgb(0xCBCBCB);
    p.hoverEdge = p.selectEdge;
    p.hoverFace = rgb(0x7FBFFF);
    p.referenceHover = rgb(0x4B81FD);
    p.referenceSelect = p.selectEdge;
    p.previewCut = rgb(0xFF3636, alphaOf(0.48));
    p.previewCutEdge = dk ? rgb(0xFF7668) : rgb(0xDC2325);

    // Paper is paper in either mode.
    p.paper = rgb(0xFFFFFF);
    p.paperInk = rgb(0x141418);
    p.paperHidden = rgb(0x5F6269);   // hidden and centre lines
    p.paperTangent = rgb(0xAAACB2);
    p.paperDim = rgb(0x232832);
    p.paperHatch = rgb(0x787A80);
    p.paperPick = rgb(0x286EDC);
    p.paperLabel = rgb(0x5A5A64);

    p.outOfDate = rgb(0xE89818);
    p.favorite = dk ? rgb(0xF0B030) : rgb(0xD08A00);
    p.cubeTop = rgb(0xF8F8F9);
    p.cubeBottom = rgb(0xE2E3E6);
    p.cubeEdge = rgb(0x92959B);
    p.cubeBevel = rgb(0xBABCC1, 170);
    p.cubeText = rgb(0x62666C);
    p.cubeGrip = rgb(0xC8CCD2);

    p.bandCool3 = rgb(0x1F4FB0);
    p.bandCool2 = rgb(0x2F86D9);
    p.bandCool1 = rgb(0x56C0E8);
    p.bandOk = rgb(0x49B35B);
    p.bandWarm1 = rgb(0xF2D23C);
    p.bandWarm2 = rgb(0xF0933A);
    p.bandWarm3 = rgb(0xD8342C);

    p.constructionWidth = 1.25f;
    p.selectedWidth = 3.0f;
    p.hoverWidth = 2.75f;
    p.glowWidth = 7.0f;
    p.haloExtra = 3.0f;
    p.dimLineWidth = 1.0f;
    p.arrowLength = 8.0f;
    p.arrowHalf = 2.5f;
    p.extensionGap = 3.0f;
    p.extensionOver = 4.0f;
    p.dimFontPx = 13;
    return p;
}

} // namespace

// Choose whichever ink stands out more clearly on the fill.
QColor inkOn(const QColor& bg)
{
    const QColor white(255, 255, 255), ink = rgb(0x14181D);
    return contrast(white, bg) >= contrast(ink, bg) ? white : ink;
}

QColor mixed(const QColor& a, const QColor& b, double t)
{
    auto m = [&](int x, int y) { return std::clamp(int(std::lround(x + (y - x) * t)), 0, 255); };
    return QColor(m(a.red(), b.red()), m(a.green(), b.green()), m(a.blue(), b.blue()), m(a.alpha(), b.alpha()));
}

QColor withAlpha(QColor c, double a)
{
    c.setAlphaF(float(std::clamp(a, 0.0, 1.0)));
    return c;
}

QColor over(const QColor& top, const QColor& under)
{
    const double a = top.alphaF();
    auto m = [&](int t, int u) { return std::clamp(int(std::lround(t * a + u * (1 - a))), 0, 255); };
    return QColor(m(top.red(), under.red()), m(top.green(), under.green()), m(top.blue(), under.blue()));
}

double luminance(const QColor& c)
{
    auto lin = [](double v) { return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4); };
    return 0.2126 * lin(c.redF()) + 0.7152 * lin(c.greenF()) + 0.0722 * lin(c.blueF());
}

double contrast(const QColor& a, const QColor& b)
{
    const double la = luminance(a), lb = luminance(b);
    return (std::max(la, lb) + 0.05) / (std::min(la, lb) + 0.05);
}

QColor ensureContrast(const QColor& c, const QColor& bg, double ratio)
{
    if (contrast(c, bg) >= ratio)
        return c;
    const QColor black(0, 0, 0, c.alpha()), white(255, 255, 255, c.alpha());
    const QColor toward = luminance(bg) > 0.18 ? black : white;
    for (int i = 1; i <= 100; ++i) {
        const QColor m = mixed(c, toward, i / 100.0);
        if (contrast(m, bg) >= ratio)
            return m;
    }
    return toward;
}

const QList<BodyColour>& bodyColours() { return kBodies; }
const QList<AccentColour>& accentColours() { return kAccents; }
const QList<ThemePreset>& themePresets() { return kPresets; }

ThemeChoice presetChoice(const QString& id)
{
    for (const auto& preset : kPresets)
        if (preset.id == id)
            return {preset.mode, preset.body, preset.accent, preset.usage, preset.id};
    return g_choice;
}

Palette paletteFor(const ThemeChoice& c)
{
    const bool dk = c.mode == Mode::Dark;
    Palette p = base(dk);
    workspaceSurfaces(p, c);
    const BodyColour* body = bodyById(c.body);
    if (!body)
        body = &kBodies.front();
    const AccentColour* acc = accentById(c.accent);
    if (!acc)
        acc = &kAccents.front();

    // The accent: its lines stand 3:1 on the toolbar, its text 4.5:1 on the toolbar and the panels, and what's written on a
    // fill of it 4.5:1 (white, darkening the fill a little if it must; else near-black on it).
    const QColor a = dk ? acc->dark : acc->light;
    p.accent = ensureContrast(ensureContrast(a, p.toolbar, 3.0), p.card, 3.0);
    p.accentText = ensureContrast(ensureContrast(a, p.toolbar, 4.5), over(p.card, p.toolbar), 4.5);
    p.accentFill = a;
    p.onAccent = QColor(255, 255, 255);
    if (contrast(p.onAccent, a) < 4.5) {
        QColor darker = a;
        for (int i = 1; i <= 30 && contrast(p.onAccent, darker) < 4.5; ++i)
            darker = mixed(a, QColor(0, 0, 0), i / 100.0);
        if (contrast(p.onAccent, darker) >= 4.5)
            p.accentFill = darker;
        else
            p.onAccent = inkOn(a);
    }
    p.hover = mixed(p.toolbar, a, dk ? 0.14 : 0.07);
    p.hoverBorder = p.hover;
    p.pressed = mixed(p.toolbar, a, dk ? 0.30 : 0.15);
    p.pressedBorder = mixed(p.toolbar, a, dk ? 0.45 : 0.30);
    p.menuSelected = mixed(p.menu, a, dk ? 0.28 : 0.11);

    // The body colour: bodies with no appearance and the solids in icons. The window stays neutral whatever it is.
    p.bodyHi = dk ? body->hiDark : body->hiLight;
    p.bodyMid = dk ? body->midDark : body->midLight;
    p.bodyLo = dk ? body->loDark : body->loLight;
    if (body->id == QLatin1String("steel"))
        p.modelBody = dk ? rgb(0xA5B2C0) : rgb(0xB5C0CC);
    else
        p.modelBody = mixed(p.bodyHi, p.bodyMid, 0.45);
    const BodyColour& neutral = kBodies.front();
    p.iconDim = dk ? neutral.dimDark : neutral.dimLight;
    p.iconSketch = a;
    if (acc->id != QLatin1String("blue")) {
        // The solid family's ramp in the accent's hue (the blue one is theme.md's own).
        p.iconA2 = a;
        p.iconA1 = mixed(a, QColor(255, 255, 255), dk ? 0.25 : 0.68);
        p.iconA3 = mixed(a, QColor(0, 0, 0), dk ? 0.18 : 0.25);
    }
    return p;
}

namespace {

Palette g_pal = paletteFor(g_choice);

// Where an icon's accent changes, when it isn't one colour.
enum class Kind { Sketch, Constraint, Create, Modify, Construct, Inspect, Other };
enum class Does { Add, Remove, Change, Draw, Hold, Look, Other };
Kind kindOf(const QString& n)
{
    static const QSet<QString> sketch{"line", "line-mid", "rect", "rect-center", "rect3", "circle", "circle2", "circle3",
        "circle-tangent", "arc3", "arc-center", "arc-tangent", "polygon", "ellipse", "slot", "spline", "spline-cv", "conic",
        "point", "text", "mirror2d", "pattern2d-circ", "pattern2d-rect", "project", "intersect", "dimension", "path-length", "fillet2d",
        "chamfer2d", "trim", "extend", "break", "offset2d", "move2d", "copy2d", "rotate2d", "scale2d", "construction", "midline", "sketch"};
    static const QSet<QString> create{"extrude", "revolve", "sweep", "loft", "rib", "web", "emboss", "hole", "thread", "box",
        "cylinder", "sphere", "torus", "coil", "spur-gear", "helix", "projected_curve", "pipe", "pattern-rect", "pattern-circ", "pattern-path", "mirror", "thicken",
        "boundary-fill", "base-feature", "patch", "flange", "contour-flange", "curve", "equation_curve", "intersection_curve",
        "face_curves", "spline_on_surface", "offset_on_surface", "composite_curve", "curve_through_xyz", "curve_through_points",
        "boundary_surface", "ruled_surface", "surface_advanced",
        "fill_pattern", "variable_pattern", "sketch_pattern", "table_pattern", "mounting_boss", "snap_hook", "lip_groove", "enclosure", "vent"};
    static const QSet<QString> modify{"presspull", "fillet", "chamfer", "shell", "draft", "scale", "combine", "offset-face",
        "replace-face", "split-face", "split-body", "silhouette-split", "move", "align", "delete", "surface-trim", "surface-untrim",
        "surface-extend", "stitch", "bend", "unfold", "refold", "surface_flatten", "flex", "freeform", "dome", "indent", "shape_tools"};
    static const QSet<QString> construct{"plane", "plane-offset", "plane-angle", "plane-tangent", "plane-mid", "plane-2edges",
        "plane-3points", "plane-path", "axis", "axis-point", "axis-2planes", "axis-2points", "axis-edge", "point3d", "point-2edges",
        "point-3planes", "point-center", "point-path", "joint", "joint-lock", "joint-unlock", "joint-asbuilt", "joint-origin", "rigid-group", "drive-joints",
        "motion-link", "contact-sets", "motion-study", "capture-position", "revert-position", "component"};
    static const QSet<QString> inspect{"measure", "interference", "curvature-comb", "zebra", "draft-analysis", "curvature-map",
        "accessibility", "min-radius", "deviation", "weld-member", "weld-gusset", "weld-cap", "mold-tool", "mold-undercut", "drawing", "drawing-base", "drawing-projected", "drawing-section", "drawing-detail", "drawing-dimension", "drawing-overall", "drawing-note", "drawing-bom", "drawing-title", "drawing-pdf", "section", "center-of-mass", "component-colors", "appearance", "physical-material",
        "manage-materials", "params", "compute"};
    if (n.startsWith(QLatin1String("c-")))
        return Kind::Constraint;
    if (sketch.contains(n))
        return Kind::Sketch;
    if (create.contains(n))
        return Kind::Create;
    if (modify.contains(n))
        return Kind::Modify;
    if (construct.contains(n))
        return Kind::Construct;
    if (inspect.contains(n))
        return Kind::Inspect;
    return Kind::Other;
}
Does doesOf(const QString& n)
{
    static const QSet<QString> adds{"extrude", "revolve", "sweep", "loft", "rib", "web", "emboss", "box", "cylinder", "sphere",
        "torus", "coil", "spur-gear", "pipe", "pattern-rect", "pattern-circ", "pattern-path", "mirror", "thicken", "boundary-fill", "patch", "flange", "contour-flange"};
    static const QSet<QString> removes{"hole", "thread", "shell", "trim", "break", "split-body", "split-face", "silhouette-split",
        "delete", "surface-trim"};
    static const QSet<QString> changes{"fillet", "chamfer", "draft", "presspull", "combine", "move", "scale", "align", "offset-face",
        "replace-face", "surface-untrim", "surface-extend", "stitch", "bend", "unfold", "refold"};
    if (adds.contains(n))
        return Does::Add;
    if (removes.contains(n))
        return Does::Remove;
    if (changes.contains(n))
        return Does::Change;
    switch (kindOf(n)) {
    case Kind::Sketch: return Does::Draw;
    case Kind::Constraint: return Does::Hold;
    case Kind::Construct: case Kind::Inspect: return Does::Look;
    default: return Does::Other;
    }
}

QString hex(const QColor& c) { return c.name(QColor::HexRgb); }
QString rgba(const QColor& c)
{
    return QStringLiteral("rgba(%1, %2, %3, %4)").arg(c.red()).arg(c.green()).arg(c.blue()).arg(c.alpha());
}

// Small control marks, drawn once per ink (stylesheets take images by path).
QString controlMark(const QString& name, const QColor& ink, const QPolygonF& points)
{
    const QString path = QDir::temp().filePath(QStringLiteral("cleancad-%1-%2.png").arg(name, ink.name().mid(1)));
    if (QFile::exists(path))
        return path;
    QImage img(26, 26, QImage::Format_ARGB32);
    img.fill(Qt::transparent);
    QPainter p(&img);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QPen(ink, 3.2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.drawPolyline(points);
    p.end();
    img.save(path);
    return path;
}

} // namespace

void setTheme(const ThemeChoice& choice)
{
    if (bodyById(choice.body))
        g_choice.body = choice.body;
    if (accentById(choice.accent))
        g_choice.accent = choice.accent;
    if (choice.usage == QLatin1String("cad") || choice.usage == QLatin1String("one") || choice.usage == QLatin1String("kind") || choice.usage == QLatin1String("does"))
        g_choice.usage = choice.usage;
    g_choice.mode = choice.mode;
    g_choice.profile = profileForMode(choice.profile, choice.mode);
    g_pal = paletteFor(g_choice);
    if (const auto part = partColourOverride(g_choice.body); part.isValid())
        g_pal.modelBody = part;
}
const ThemeChoice& currentTheme() { return g_choice; }

namespace {
InterfaceOptions& interfaceStorage()
{
    static InterfaceOptions options = [] {
        QSettings s;
        InterfaceOptions o;
        const int size = s.value("ui/toolbarIconSize", 24).toInt();
        o.iconSize = size == 20 || size == 28 || size == 32 ? size : 24;
        o.labels = s.value("ui/toolbarLabels", true).toBool();
        o.propertiesLeft = s.value("ui/propertiesLeft", true).toBool();
        o.cursorBadges = s.value("ui/cursorBadges", true).toBool();
        return o;
    }();
    return options;
}
}

const InterfaceOptions& interfaceOptions() { return interfaceStorage(); }

void setInterfaceOptions(InterfaceOptions options)
{
    if (options.iconSize != 20 && options.iconSize != 24 && options.iconSize != 28 && options.iconSize != 32)
        options.iconSize = 24;
    interfaceStorage() = options;
    QSettings s;
    s.setValue("ui/toolbarIconSize", options.iconSize);
    s.setValue("ui/toolbarLabels", options.labels);
    s.setValue("ui/propertiesLeft", options.propertiesLeft);
    s.setValue("ui/cursorBadges", options.cursorBadges);
}

ThemeChoice savedTheme()
{
    QSettings s;
    ThemeChoice c;
    c.mode = s.value("ui/theme", "light").toString() == QLatin1String("dark") ? Mode::Dark : Mode::Light;
    c.body = s.value("ui/themeBody", c.body).toString();
    c.accent = s.value("ui/themeAccent", c.accent).toString();
    c.usage = s.value("ui/themeUsage", c.usage).toString();
    c.profile = profileForMode(s.value("ui/themeProfile", c.profile).toString(), c.mode);
    if (!s.contains("ui/themeProfile"))
        return presetChoice(c.profile);   // migrate the old colour-combination picker to a complete neutral theme
    return c;
}
void saveTheme()
{
    QSettings s;
    s.setValue("ui/theme", dark() ? "dark" : "light");
    s.setValue("ui/themeBody", g_choice.body);
    s.setValue("ui/themeAccent", g_choice.accent);
    s.setValue("ui/themeUsage", g_choice.usage);
    s.setValue("ui/themeProfile", g_choice.profile);
}

void setMode(Mode m)
{
    ThemeChoice c = g_choice;
    c.mode = m;
    setTheme(c);
}
Mode mode() { return g_choice.mode; }
const Palette& pal() { return g_pal; }

QColor iconAccent(const QString& name)
{
    const bool dk = dark();
    auto named = [&](const char* id) {
        const AccentColour* a = accentById(QString::fromLatin1(id));
        return dk ? a->dark : a->light;
    };
    if (g_choice.usage == QLatin1String("cad")) {
        // Neutral metal plus a restrained operation cue, consistent with the compact CAD toolbar.
        static const QSet<QString> worked{"fillet", "chamfer", "shell", "draft", "thicken", "offset-face", "offset-surface"};
        return worked.contains(name) || kindOf(name) == Kind::Construct ? named("amber") : named("blue");
    } else if (g_choice.usage == QLatin1String("kind")) {
        switch (kindOf(name)) {
        case Kind::Sketch: return named("blue");
        case Kind::Constraint: return named("green");
        case Kind::Create: return named("amber");
        case Kind::Modify: return named("coral");
        case Kind::Construct: return named("teal");
        case Kind::Inspect: return named("violet");
        case Kind::Other: break;
        }
    } else if (g_choice.usage == QLatin1String("does")) {
        switch (doesOf(name)) {
        case Does::Add: return named("amber");
        case Does::Remove: return named("coral");
        case Does::Change: return named("violet");
        case Does::Draw: return named("blue");
        case Does::Hold: return named("green");
        case Does::Look: return named("teal");
        case Does::Other: break;
        }
    }
    return dk ? accentById(g_choice.accent)->dark : accentById(g_choice.accent)->light;
}

Ramp iconRamp(const QString& name)
{
    const QColor a = iconAccent(name);
    const AccentColour* blue = accentById(QStringLiteral("blue"));
    if (a == (dark() ? blue->dark : blue->light)) {
        const Palette b = base(dark());   // theme.md's own blue ramp
        return {b.iconA1, b.iconA2, b.iconA3};
    }
    return {mixed(a, QColor(255, 255, 255), dark() ? 0.25 : 0.68), a, mixed(a, QColor(0, 0, 0), dark() ? 0.18 : 0.25)};
}

QColor canvasAt(double t)
{
    t = std::clamp(t, 0.0, 1.0);
    const QColor a = pal().canvasTop, b = pal().canvasBottom;
    auto mix = [&](int x, int y) { return int(std::lround(x + (y - x) * t)); };
    return QColor(mix(a.red(), b.red()), mix(a.green(), b.green()), mix(a.blue(), b.blue()));
}

QString styleSheet()
{
    const Palette& p = pal();
    // Type: the UI at 12 px, captions 11, never below 10 (theme.md 8.1).
    QString s = QStringLiteral(R"(
QWidget { font-family: "Segoe UI", "Noto Sans", "DejaVu Sans", sans-serif; font-size: 12px; color: @text; }
QMainWindow, QMainWindow > QWidget { background: @toolbar; }
QToolTip { background: @menu; color: @text; border: 1px solid @menuBorder; padding: 4px 6px; }
QMenu { background: @menu; border: 1px solid @menuBorder; padding: 4px 0; }
QMenu::item { padding: 5px 28px 5px 30px; color: @text; }
QMenu::item:selected { background: @menuSelected; }
QMenu::item:disabled { color: @disabled; }
QMenu::separator { height: 1px; background: @separator; margin: 4px 8px; }
QMenu::icon { padding-left: 8px; }
QMenu#ribbonMenu, QMenu[ribbonMenu="true"] { background: @menu; border: 1px solid @menuBorder; border-radius: 0; padding: 2px 0 3px 0; icon-size: 22px; }
QMenu#ribbonMenu::item, QMenu[ribbonMenu="true"]::item { padding: 6px 36px 6px 14px; border: none; border-radius: 0; }
QMenu#ribbonMenu::item:selected, QMenu[ribbonMenu="true"]::item:selected { background: @menuSelected; }
QMenu#ribbonMenu::icon, QMenu[ribbonMenu="true"]::icon { padding-left: 8px; }
QMenu#ribbonMenu::separator, QMenu[ribbonMenu="true"]::separator { height: 1px; background: @separator; margin: 3px 0; }
QMenu#ribbonMenu::right-arrow, QMenu[ribbonMenu="true"]::right-arrow { width: 8px; height: 8px; margin-right: 8px; }
QToolButton { border: 1px solid transparent; border-radius: 4px; background: transparent; color: @text; }
QToolButton:hover { background: @hover; border-color: @hover; }
QToolButton:pressed, QToolButton:checked { background: @pressed; border-color: @pressedBorder; }
QToolButton:disabled { color: @disabled; }
QToolButton::menu-indicator { image: none; width: 0; }
QScrollBar:vertical { background: transparent; width: 10px; }
QScrollBar::handle:vertical { background: @fieldBorder; border-radius: 4px; min-height: 24px; margin: 2px; }
QScrollBar:horizontal { background: transparent; height: 8px; }
QScrollBar::handle:horizontal { background: @fieldBorder; border-radius: 3px; min-width: 24px; margin: 1px; }
QScrollBar::add-line, QScrollBar::sub-line { height: 0; width: 0; }
QScrollBar::add-page, QScrollBar::sub-page { background: none; }
QCheckBox { spacing: 6px; }
QCheckBox::indicator { width: 13px; height: 13px; border: 1px solid @fieldBorder; border-radius: 3px; background: @field; }
QCheckBox::indicator:hover { border-color: @accent; }
QCheckBox::indicator:checked { background: @accentFill; border-color: @accentFill; image: url(@CHECK); }
QCheckBox::indicator:disabled { border-color: @separator; background: @toolbar; }
QCheckBox::indicator:checked:disabled { background: @pressed; border-color: @pressed; }
QLineEdit { background: @field; color: @text; border: 1px solid @fieldBorder; border-radius: 3px; padding: 2px 4px;
            selection-background-color: @selectionBg; selection-color: @text; }
QLineEdit:focus { border-color: @accent; }
QTreeWidget { background: transparent; border: none; outline: none; color: @text; }
QTreeWidget::item { height: 22px; }
QTreeWidget::item:hover { background: @hover; }
QTreeWidget::item:selected { background: @menuSelected; color: @text; }
QLabel { background: transparent; }
QDialog { background: @toolbar; }
QScrollArea { background: transparent; }
QScrollArea > QWidget > QWidget { background: transparent; }
QTabWidget::pane { border: 1px solid @border; background: @toolbar; top: -1px; }
QTabBar::tab { background: @appBar; color: @caption; border: 1px solid @border; padding: 6px 16px; margin-right: -1px; }
QTabBar::tab:selected { background: @toolbar; color: @text; font-weight: 600; border-bottom-color: @toolbar; }
QTabBar::tab:hover:!selected { color: @accentText; }
QPushButton { background: @field; color: @text; border: 1px solid @fieldBorder; border-radius: 3px; padding: 4px 12px; }
QPushButton:hover { border-color: @accent; }
QPushButton:pressed, QPushButton:checked { background: @pressed; border-color: @pressedBorder; }
QPushButton:disabled { color: @disabled; }
QPushButton:default { border-color: @accent; }
QComboBox { background: @field; color: @text; border: 1px solid @fieldBorder; border-radius: 3px; padding: 2px 6px; }
QComboBox:focus { border-color: @accent; }
QComboBox::drop-down { width: 18px; border: none; background: transparent; }
QComboBox::down-arrow { image: url(@CHEVRON); width: 13px; height: 13px; }
QComboBox QAbstractItemView { background: @menu; color: @text; border: 1px solid @menuBorder; selection-background-color: @menuSelected; selection-color: @text; outline: none; }
QHeaderView::section { background: @appBar; color: @caption; border: none; border-right: 1px solid @border; border-bottom: 1px solid @border; padding: 3px 6px; }
QTableView, QListWidget, QListView, QTreeView { background: @field; color: @text; border: 1px solid @border; alternate-background-color: @toolbar; selection-background-color: @menuSelected; selection-color: @text; outline: none; }
QTreeWidget { background: transparent; border: none; }
QPlainTextEdit, QTextEdit { background: @field; color: @text; border: 1px solid @fieldBorder; selection-background-color: @selectionBg; selection-color: @text; }
QDockWidget { color: @text; }
QDockWidget::title { background: @appBar; padding: 4px 8px; }
QRadioButton { spacing: 6px; }
QProgressBar { background: @field; border: 1px solid @fieldBorder; border-radius: 3px; text-align: center; color: @text; }
QProgressBar::chunk { background: @accentFill; }

#appBar { background: @appBar; border-bottom: 1px solid @border; }
QTabBar#docTabs { background: transparent; border: none; }
QTabBar#docTabs::tab { background: @appBar; color: @caption; border: 1px solid @border; border-bottom: none; border-top-left-radius: 4px;
                       border-top-right-radius: 4px; padding: 6px 6px 6px 10px; margin-right: 2px; min-width: 130px; max-width: 230px; }
QTabBar#docTabs::tab:selected { background: @toolbar; color: @text; font-weight: 600; border-top: 2px solid @accent; padding-top: 5px; }
QTabBar#docTabs::tab:hover:!selected { color: @text; }
QTabBar#docTabs QToolButton { background: @appBar; border: none; }
QToolButton[split="true"] { padding-right: 12px; }
QToolButton[split="true"]::menu-button { width: 12px; border: none; background: transparent; }
QToolButton[split="true"]::menu-button:hover { background: @border; border-radius: 3px; }
QTabBar#docTabs QToolButton[tabClose="true"] { background: transparent; border-radius: 3px; }
QTabBar#docTabs QToolButton[tabClose="true"]:hover { background: @border; }
cc--ui--ProjectPanel { background: @toolbar; border: 1px solid @border; border-radius: 6px; }
cc--ui--ProjectPanel QLabel { color: @text; background: transparent; }
QToolButton#userBadge { background: @fieldBorder; color: @text; border: none; border-radius: 12px; font-weight: 600; font-size: 11px; }
QToolButton#userBadge:hover { background: @accentFill; color: @onAccent; }

#ribbon { background: @toolbar; border-bottom: 1px solid @border; }
#ribbonTabs { background: @card; border-bottom: 1px solid @separator; }
QToolButton#ribbonTab { border: none; border-bottom: 3px solid transparent; border-radius: 0; padding: 2px 12px 1px 12px;
                        font-size: 12px; font-weight: 600; letter-spacing: 0.3px; color: @textDim; }
QToolButton#ribbonTab:hover { color: @text; background: @hover; }
QToolButton#ribbonTab:checked { color: @accentText; border-bottom: 3px solid @accent; background: @toolbar; }
QToolButton#ribbonTabContext { border: none; border-top: 2px solid @accent; border-bottom: 2px solid @accent; border-radius: 0;
                               padding: 1px 11px 2px 11px; font-size: 11px; font-weight: 700; letter-spacing: 0.4px; color: @accentText;
                               background: transparent; }
QToolButton#ribbonCaption { border: none; font-size: 11px; font-weight: 600; color: @textDim; padding: 1px 5px; }
QToolButton#ribbonCaption:hover { color: @accentText; background: @hover; }
QToolButton#ribbonCaptionFinish { border: none; font-size: 10px; font-weight: 700; color: @successText; padding: 0 4px; }
QToolButton#workspace { border: none; border-radius: 0; font-size: 12px; font-weight: 700; color: @text; padding-left: 8px; }
QToolButton#workspace:hover { background: @hover; }
QFrame#ribbonSeparator { color: @separator; background: @separator; border: none; margin: 8px 0 6px 0; }
QScrollArea#ribbonScroll QScrollBar:horizontal { height: 5px; }
QScrollArea#ribbonScroll QScrollBar::handle:horizontal { background: @border; border-radius: 2px; margin: 1px; }
QScrollArea#ribbonScroll QScrollBar::handle:horizontal:hover { background: @accent; }

#timeline { background: @timeline; border-top: 1px solid @border; }
#timeline QScrollArea, #timeline QScrollArea > QWidget > QWidget { background: transparent; }
#panelTitle { font-size: 12px; font-weight: 600; color: @text; }
#browserHeader { background: @toolbar; border-bottom: 1px solid @separator; }
#panelSection { font-weight: 600; color: @text; margin-top: 4px; }
#navSeparator { background: @separator; }
QPushButton#finishButton { background: @success; color: @onSuccess; border: none; border-radius: 3px; padding: 6px; font-weight: 600; }
QPushButton#finishButton:hover { background: @successHover; }
)");
    const std::pair<const char*, QString> vars[] = {
        {"@CHECK", controlMark("check", p.onAccent, {{6, 13.5}, {11, 18.5}, {20, 8}})},
        {"@CHEVRON", controlMark("chevron", p.textDim, {{6, 10}, {13, 17}, {20, 10}})},
        {"@textDim", hex(p.textDim)}, {"@text", hex(p.text)}, {"@caption", hex(p.caption)}, {"@disabled", hex(p.disabled)},
        {"@appBar", hex(p.appBar)}, {"@toolbar", hex(p.toolbar)}, {"@border", hex(p.border)},
        {"@separator", hex(p.separator)}, {"@hoverBorder", hex(p.hoverBorder)}, {"@hover", hex(p.hover)},
        {"@pressedBorder", hex(p.pressedBorder)}, {"@pressed", hex(p.pressed)},
        {"@menuSelected", hex(p.menuSelected)}, {"@menuBorder", hex(p.menuBorder)}, {"@menu", hex(p.menu)},
        {"@timeline", hex(p.timeline)}, {"@fieldBorder", hex(p.fieldBorder)}, {"@field", hex(p.field)},
        {"@accentFill", hex(p.accentFill)}, {"@accentText", hex(p.accentText)}, {"@accent", hex(p.accent)},
        {"@onAccent", hex(p.onAccent)}, {"@card", rgba(p.card)},
        {"@selectionBg", rgba(withAlpha(p.accentFill, 0.30))},
        {"@successText", hex(dark() ? ensureContrast(p.success, p.toolbar, 4.5) : p.success)},
        {"@successHover", hex(mixed(p.success, QColor(0, 0, 0), 0.12))}, {"@success", hex(p.success)},
        {"@onSuccess", hex(p.onSuccess)},
    };
    for (const auto& [k, v] : vars)
        s.replace(QString::fromLatin1(k), v);
    return s;
}

} // namespace cc::ui::theme
