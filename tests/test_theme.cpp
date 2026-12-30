// The theme's tokens against each other (docs/solidcraft/theme.md 4 and 10): the WCAG 2.x contrast of every pair that has to read,
// in both modes, for every body colour and accent; and the view's meanings the same whatever the body and the accent.
// Text 4.5:1, lines and marks 3:1, a sketch line on its halo 4.5:1; the grid deliberately under 3:1 (a backdrop, not content).

#include "cc/ui/Theme.h"

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <string>
#include <vector>

using namespace cc::ui::theme;

namespace {

std::string name(const ThemeChoice& c)
{
    return c.profile.toStdString() + "/" + c.body.toStdString() + "/" + c.accent.toStdString();
}

// The canvas at its top and bottom.
QColor top(const Palette& p) { return p.canvasTop; }
QColor bottom(const Palette& p) { return p.canvasBottom; }

void atLeast(const ThemeChoice& c, const char* what, const QColor& fg, const QColor& bg, double ratio)
{
    INFO(name(c) << ": " << what << " " << fg.name().toStdString() << " on " << bg.name().toStdString() << " is "
                 << contrast(fg, bg) << ":1, wants " << ratio);
    CHECK(contrast(fg, bg) >= ratio);
}

std::vector<ThemeChoice> everyChoice()
{
    std::vector<ThemeChoice> all;
    for (const auto& preset : themePresets())
        for (const BodyColour& b : bodyColours())
            for (const AccentColour& a : accentColours()) {
                ThemeChoice c = presetChoice(preset.id);
                c.body = b.id;
                c.accent = a.id;
                all.push_back(c);
            }
    return all;
}

} // namespace

TEST_CASE("theme: WCAG luminance and contrast")
{
    CHECK(contrast(QColor(0, 0, 0), QColor(255, 255, 255)) > 20.99);
    CHECK(contrast(QColor(255, 255, 255), QColor(255, 255, 255)) == 1.0);
    // #767676 on white is the classic 4.54:1.
    CHECK(contrast(QColor(0x76, 0x76, 0x76), QColor(255, 255, 255)) > 4.5);
    CHECK(contrast(QColor(0x77, 0x77, 0x77), QColor(255, 255, 255)) < 4.5);
    const QColor moved = ensureContrast(QColor(0xF5, 0xB0, 0x41), QColor(0xF5, 0xF6, 0xF8), 4.5);
    CHECK(contrast(moved, QColor(0xF5, 0xF6, 0xF8)) >= 4.5);
}

TEST_CASE("theme: chrome text and the accent stand on what they're on")
{
    for (const ThemeChoice& c : everyChoice()) {
        const Palette p = paletteFor(c);
        const QColor card = over(p.card, p.toolbar);
        for (const auto& [what, bg] : {std::pair<const char*, QColor>{"toolbar", p.toolbar}, {"app bar", p.appBar}, {"panel", card},
                                       {"field", p.field}, {"menu", p.menu}, {"timeline", p.timeline}}) {
            atLeast(c, (std::string("text on the ") + what).c_str(), p.text, bg, 7.0);
            atLeast(c, (std::string("secondary text on the ") + what).c_str(), p.textDim, bg, 4.5);
            atLeast(c, (std::string("a caption on the ") + what).c_str(), p.caption, bg, 4.5);
        }
        for (const auto& [what, bg] : {std::pair<const char*, QColor>{"hover", p.hover}, {"pressed", p.pressed},
                                       {"menu selection", p.menuSelected}})
            atLeast(c, (std::string("text on the ") + what).c_str(), p.text, bg, 4.5);
        atLeast(c, "accent text on the toolbar", p.accentText, p.toolbar, 4.5);
        atLeast(c, "accent text on a panel", p.accentText, card, 4.5);
        atLeast(c, "the accent's lines on the toolbar", p.accent, p.toolbar, 3.0);
        atLeast(c, "text on the accent's fill", p.onAccent, p.accentFill, 4.5);
        atLeast(c, "Finish Sketch's text", p.onSuccess, p.success, 4.5);
        atLeast(c, "an error", p.danger, p.toolbar, 4.5);
        atLeast(c, "an error on a panel", p.danger, card, 4.5);
        atLeast(c, "a warning", p.warning, p.toolbar, 4.5);
    }
}

TEST_CASE("theme: the view's lines, marks and dimensions read on the canvas")
{
    for (const ThemeChoice& c : everyChoice()) {
        const Palette p = paletteFor(c);
        for (const QColor& bg : {top(p), bottom(p)}) {
            const QColor halo = over(p.sketchHalo, bg);
            atLeast(c, "a free curve on its halo", p.sketchFree, halo, 4.5);
            atLeast(c, "a done curve on its halo", p.sketchDone, halo, 4.5);
            atLeast(c, "a conflict on its halo", p.sketchConflict, halo, 4.5);
            atLeast(c, "construction on its halo", p.sketchConstruction, halo, 3.0);
            atLeast(c, "projected on its halo", p.sketchProjected, halo, 3.0);
            atLeast(c, "fixed on its halo", p.sketchFixed, halo, 3.0);
            atLeast(c, "the selection on its halo", p.sketchSelected, halo, 3.0);
            for (const auto& [what, fg] : {std::pair<const char*, QColor>{"a free curve", p.sketchFree}, {"a done curve", p.sketchDone},
                                           {"construction", p.sketchConstruction}, {"projected", p.sketchProjected},
                                           {"a conflict", p.sketchConflict}, {"the selection", p.sketchSelected},
                                           {"X", p.axisX}, {"Y", p.axisY}, {"Z", p.axisZ}, {"a datum", p.datum},
                                           {"a dimension's line", p.dimLine}, {"a driven dimension", p.dimDriven}})
                atLeast(c, (std::string(what) + " on the canvas").c_str(), fg, bg, 3.0);
            // A value on its knockout (the canvas at 88% over the canvas: the canvas).
            const QColor chip = over(withAlpha(bg, p.dimChipAlpha), bg);
            atLeast(c, "a dimension's value on its chip", p.dimText, chip, 4.5);
            atLeast(c, "a constraint mark on its chip", p.glyphInk, over(p.glyphChip, bg), 4.5);
            atLeast(c, "the origin's ring on its fill", p.originRing, p.originFill, 4.5);
            atLeast(c, "the origin's ring on the canvas", p.originRing, bg, 3.0);
            // The grid is a backdrop: under 3:1 even for its major lines.
            INFO(name(c) << ": the grid's major lines");
            CHECK(contrast(over(p.gridMajor, bg), bg) < 3.0);
        }
        // A value box's text on the box.
        atLeast(c, "a value box's text", p.text, p.field, 7.0);
    }
}

TEST_CASE("theme: the view's meanings never follow the body or the accent")
{
    for (const auto& preset : themePresets()) {
        ThemeChoice ref = presetChoice(preset.id);
        const Palette r = paletteFor(ref);
        for (const ThemeChoice& c : everyChoice()) {
            if (c.profile != ref.profile)
                continue;
            const Palette p = paletteFor(c);
            INFO(name(c));
            CHECK(p.sketchFree == r.sketchFree);
            CHECK(p.sketchDone == r.sketchDone);
            CHECK(p.sketchFixed == r.sketchFixed);
            CHECK(p.sketchConstruction == r.sketchConstruction);
            CHECK(p.sketchProjected == r.sketchProjected);
            CHECK(p.sketchConflict == r.sketchConflict);
            CHECK(p.sketchSelected == r.sketchSelected);
            CHECK(p.axisX == r.axisX);
            CHECK(p.axisY == r.axisY);
            CHECK(p.axisZ == r.axisZ);
            CHECK(p.datum == r.datum);
            CHECK(p.selectFace == r.selectFace);
            CHECK(p.selectEdge == r.selectEdge);
            CHECK(p.dimText == r.dimText);
            CHECK(p.canvasTop == r.canvasTop);
            CHECK(p.canvasBottom == r.canvasBottom);
            CHECK(p.manipulator == r.manipulator);
            CHECK(p.previewCut == r.previewCut);
            CHECK(p.previewCutEdge == r.previewCutEdge);
        }
    }
}

TEST_CASE("theme: free and selected sketch geometry, construction and conflict are told apart")
{
    for (Mode m : {Mode::Light, Mode::Dark}) {
        ThemeChoice c;
        c.mode = m;
        const Palette p = paletteFor(c);
        // Free blue and selected cyan: apart in hue (the selection is also wider and glows).
        CHECK(std::abs(p.sketchFree.hsvHue() - p.sketchSelected.hsvHue()) >= 15);
        // Construction orange and conflict red: apart in hue (and construction is always dashed).
        CHECK(std::abs(p.sketchConstruction.hsvHue() - p.sketchConflict.hsvHue()) >= 15);
        // Done and free: apart in lightness (black / white against blue).
        CHECK(contrast(p.sketchDone, p.sketchFree) >= 1.8);
    }
}

TEST_CASE("theme: complete neutral presets have distinct surfaces and stable mode pairs")
{
    CHECK(themePresets().size() == 4);
    const auto before = currentTheme();
    for (const auto& preset : themePresets()) {
        auto c = presetChoice(preset.id);
        CHECK(c.body == "steel"); CHECK(c.accent == "blue"); CHECK(c.usage == "cad");
        CHECK(c.profile == preset.id); CHECK(c.mode == preset.mode);
        for (const auto& other : themePresets()) {
            if (other.id == preset.id) continue;
            CHECK(paletteFor(c).canvasTop != paletteFor(presetChoice(other.id)).canvasTop);
            CHECK(paletteFor(c).card != paletteFor(presetChoice(other.id)).card);
        }
        c.mode = c.mode == Mode::Light ? Mode::Dark : Mode::Light;
        setTheme(c);
        auto paired = currentTheme();
        CHECK(paired.profile != preset.id);
        paired.mode = preset.mode;
        setTheme(paired);
        CHECK(currentTheme() == presetChoice(preset.id));
    }
    setTheme(before);
}
