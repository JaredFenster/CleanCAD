#pragma once

// Inspect tools over the model: the surface analyses (zebra, draft, curvature, accessibility, minimum radius, drawn by
// the view's mesh shader), the curvature comb on edges, Center of Mass, and Physical Material.

#include "cc/ui/ViewTools.h"

#include <QStringList>
#include <QVector3D>

class QCheckBox;

namespace cc::ui {

// One analysis: a dialog with its value and, where it has one, the direction it looks along (a choice, or a click on a
// flat face). Nothing in the design changes. "Keep Showing" leaves it on after the dialog closes; opening it again and
// unticking takes it off. Widgets: "analysis:value", "analysis:direction", "analysis:keep", "analysis:close".
class AnalysisTool : public ViewTool {
    Q_OBJECT
public:
    enum Mode { Zebra = 1, Draft = 2, Curvature = 3, Accessibility = 4, MinimumRadius = 5 };
    AnalysisTool(ToolHost host, Mode mode);
    ~AnalysisTool() override;

    bool mousePress(QMouseEvent*) override;
    bool mouseMove(QMouseEvent*) override;
    bool mouseRelease(QMouseEvent*) override;
    bool keyPress(QKeyEvent*) override;
    void cursorMoved(QPointF) override;

private:
    void apply();
    Mode m_mode;
    CommandPanel* m_panel = nullptr;
    QLineEdit* m_value = nullptr;
    QComboBox* m_direction = nullptr;
    QCheckBox* m_keep = nullptr;
    QVector3D m_picked;
    cc::render::SelectionFilter m_filterBefore;
    bool m_pressed = false;
    QPointF m_pressAt;
};
template <int M>
class AnalysisToolOf : public AnalysisTool {
public:
    explicit AnalysisToolOf(ToolHost host) : AnalysisTool(std::move(host), Mode(M)) {}
};

// Curvature Comb: click edges (or a sketch's curves); teeth stand off each, as long as it's curved.
class CurvatureCombTool : public ViewTool {
    Q_OBJECT
public:
    explicit CurvatureCombTool(ToolHost host);
    ~CurvatureCombTool() override;
    void modelChanged() override;

    bool canBoxSelect() override { return m_pressed; }
    void cancelPress() override { m_pressed = false; }
    void selectBox(const cc::render::SelectionBox& box) override;
    bool mousePress(QMouseEvent*) override;
    bool mouseMove(QMouseEvent*) override;
    bool mouseRelease(QMouseEvent*) override;
    bool keyPress(QKeyEvent*) override;
    void cursorMoved(QPointF) override;

private:
    void rebuild();
    CommandPanel* m_panel = nullptr;
    QLineEdit* m_scale = nullptr;
    QLabel* m_readout = nullptr;
    int m_field = -1;
    std::vector<cc::render::SelectionItem> m_picks;
    cc::render::SelectionFilter m_filterBefore;
    bool m_pressed = false;
    QPointF m_pressAt;
};

// Center of Mass: the mass, volume, centre and inertia of what's clicked (none: everything), and the point drawn.
class MassTool : public ViewTool {
    Q_OBJECT
public:
    explicit MassTool(ToolHost host);
    ~MassTool() override;
    void modelChanged() override;

    bool canBoxSelect() override { return m_pressed; }
    void cancelPress() override { m_pressed = false; }
    void selectBox(const cc::render::SelectionBox& box) override;
    bool mousePress(QMouseEvent*) override;
    bool mouseMove(QMouseEvent*) override;
    bool mouseRelease(QMouseEvent*) override;
    bool keyPress(QKeyEvent*) override;
    void cursorMoved(QPointF) override;

private:
    void update();
    CommandPanel* m_panel = nullptr;
    QLabel* m_readout = nullptr;
    int m_field = -1;
    std::vector<cc::render::SelectionItem> m_picks;
    cc::render::SelectionFilter m_filterBefore;
    bool m_pressed = false;
    QPointF m_pressAt;
};

// Physical Material: click bodies, click a material; or make one of your own. "material:list" (a row by its number),
// "material:apply", "material:clear", "material:new_name", "material:new_density", "material:new_color", "material:new_add",
// "material:new_remove", "material:status" (what the picked bodies are), "material:message" (a refusal, or what was done).
class MaterialTool : public ViewTool {
    Q_OBJECT
public:
    explicit MaterialTool(ToolHost host);
    ~MaterialTool() override;
    void modelChanged() override;

    bool canBoxSelect() override { return m_pressed; }
    void cancelPress() override { m_pressed = false; }
    void selectBox(const cc::render::SelectionBox& box) override;
    bool mousePress(QMouseEvent*) override;
    bool mouseMove(QMouseEvent*) override;
    bool mouseRelease(QMouseEvent*) override;
    bool keyPress(QKeyEvent*) override;
    void cursorMoved(QPointF) override;

private:
    void fill();
    void updatePicks();
    void apply(bool clear);
    std::vector<std::string> pickedBodies() const;
    CommandPanel* m_panel = nullptr;
    QListWidget* m_list = nullptr;
    QLineEdit* m_name = nullptr;
    QLineEdit* m_density = nullptr;
    QLineEdit* m_color = nullptr;
    QLabel* m_status = nullptr;
    QLabel* m_message = nullptr;
    int m_field = -1;
    std::vector<cc::render::SelectionItem> m_picks;
    cc::render::SelectionFilter m_filterBefore;
    bool m_pressed = false;
    QPointF m_pressAt;
};

// Select > Selection Sets: what's selected, kept under a name. The view selects as ever while it's open; a set's faces
// and edges are persistent references, so they follow the model. "sets:list", "sets:name", "sets:save", "sets:select",
// "sets:delete", "sets:message".
class SelectionSetsTool : public ViewTool {
    Q_OBJECT
public:
    explicit SelectionSetsTool(ToolHost host);
    ~SelectionSetsTool() override;
    void modelChanged() override;

private:
    void fill();
    void save();
    void recall();
    void remove();
    CommandPanel* m_panel = nullptr;
    QListWidget* m_list = nullptr;
    QLineEdit* m_name = nullptr;
    QLabel* m_message = nullptr;
};

// Inspect > Sheet Metal Check (and the Sheet Metal tab's Inspect): d.sheet_check on every sheet part here (flat patterns left out),
// by the design's rules (the sheet rule's checks over the defaults: cc::doc::sheetCheckLimits). A row a finding, worst first; a
// row clicked selects its faces and edges in the view. Nothing in the design changes. Widgets "sheetcheck:list",
// "sheetcheck:status", "sheetcheck:rules", "sheetcheck:close"; ui_state()["view_tool"]: {"tool": "sheet_check", "findings": [{"rule",
// "message", "body", "faces", "edges", "severity"}], "row", "parts", "busy"} (the check runs off the window's thread).
class SheetCheckTool : public ViewTool {
    Q_OBJECT
public:
    explicit SheetCheckTool(ToolHost host);
    ~SheetCheckTool() override;
    void modelChanged() override;
    cc::doc::Json inspect() const override;

private:
    void compute();   // off the window's thread; finish() fills the list
    void finish(unsigned run, cc::doc::Json found, QStringList problems, int parts, cc::doc::Json limits);
    void showRow(int row);
    uint64_t m_generation = 0;
    unsigned m_run = 0;
    bool m_busy = false;
    CommandPanel* m_panel = nullptr;
    QListWidget* m_list = nullptr;
    QLabel* m_status = nullptr;
    QLabel* m_rules = nullptr;
    cc::doc::Json m_findings = cc::doc::Json::array();
    int m_parts = 0;
};

} // namespace cc::ui
