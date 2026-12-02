#pragma once

// The drawing workspace: a sheet (cc/doc/Sheet.h) on the screen in place of the 3D view, with its own contextual ribbon tab. Everything it does is an op on the
// document (drawing.add | set | rename | delete), so it's undoable and a script sees the same sheet. The sheet is worked out off the UI thread and kept on screen until
// the new one is ready.
//
// Widgets: "drawing:canvas" (its widget_text is JSON: {"k", "ox", "oy", "sheet", "tool", "selected", "busy", "views", "warnings"}; a sheet point is at canvas (ox + k x, oy - k y)),
// "drawing:sheets", "drawing:add_sheet", "drawing:delete_sheet", "drawing:message", and each tool's fields ("drawing:direction", "drawing:scale", "drawing:note_text",
// "drawing:title:<field>", "drawing:size", "drawing:orientation", "drawing:sheet_scale", "drawing:projection").

#include "cc/doc/Document.h"
#include "cc/doc/Sheet.h"

#include <QPointF>
#include <QPoint>
#include <QWidget>

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QListWidgetItem;
class QPainter;
class QVBoxLayout;

namespace cc::ui {

class DrawingPanel : public QWidget {
    Q_OBJECT
public:
    enum class Tool { None, Base, Projected, Section, Detail, Dimension, Note, Balloon, Title, Settings };

    struct Host {
        std::function<std::shared_ptr<cc::doc::Document>()> document;
        std::function<cc::doc::RegenResultPtr()> last;
        std::function<QString(bool save, const QString& title, const QString& filter, const QString& suggested)> askFile;
        std::function<void(const QString&)> status;
        std::function<void()> close;
    };

    explicit DrawingPanel(Host host, QWidget* parent = nullptr);
    ~DrawingPanel() override;

    // Which sheet (its id or name; empty: the first, or a new one if there are none).
    void open(const std::string& sheet);
    const std::string& sheetId() const { return m_sheet; }
    void modelChanged();
    void setTool(Tool tool);
    void overallDimensions();
    void toggleBom();
    void exportSheet(const QString& extension);
    void fit();

protected:
    bool eventFilter(QObject* watched, QEvent* e) override;
    void keyPressEvent(QKeyEvent* e) override;
    void resizeEvent(QResizeEvent* e) override;

private:
    struct Entity {
        bool ok = false;
        cc::doc::Json anchor;
        std::string kind;      // vertex | line | circle | other
        cc::doc::SheetPoint at{};   // on the sheet
        cc::doc::SheetPoint dir{};  // a line's, in the view
    };

    cc::doc::Json data() const;
    void write(cc::doc::Json data, const QString& label);
    void requestCompute();
    void computed(std::shared_ptr<cc::doc::SheetGeometry> g, unsigned run);
    void paint(QPainter& p);
    void updateSheets();
    void updateFields();
    void updateTestText();
    void say(const QString& message);
    void addView(cc::doc::Json spec, const QPointF& at, bool place);
    const cc::doc::Json* viewAt(const QPointF& sheet) const;
    const cc::doc::Json* viewById(const std::string& id) const;
    cc::doc::SheetPoint toUv(const cc::doc::Json& view, const QPointF& sheet) const;
    QPointF toSheet(const QPointF& canvas) const;
    QPointF toCanvas(double x, double y) const;
    Entity pick(const cc::doc::Json& view, const QPointF& sheet) const;
    void pressed(const QPointF& canvas, Qt::MouseButton button, Qt::KeyboardModifiers mods);
    void released(const QPointF& canvas, Qt::MouseButton button);
    void moved(const QPointF& canvas, Qt::MouseButtons buttons);
    void placeDimension(const QPointF& sheet, Qt::KeyboardModifiers mods);
    QString prompt() const;

    Host m_host;
    QWidget* m_canvas = nullptr;
    QListWidget* m_sheets = nullptr;
    QWidget* m_side = nullptr;
    QVBoxLayout* m_sideLayout = nullptr;
    QLabel* m_message = nullptr;
    std::map<std::string, QWidget*> m_fields;
    std::string m_sheet;
    Tool m_tool = Tool::None;
    std::shared_ptr<cc::doc::SheetGeometry> m_geometry;
    uint64_t m_computedGeneration = 0;
    unsigned m_run = 0;
    bool m_computing = false, m_dirty = false;
    double m_k = 2, m_ox = 0, m_oy = 0;
    bool m_fitted = false;
    bool m_filling = false;
    std::string m_selected;
    QPointF m_mouse, m_pressAt;
    bool m_panning = false, m_dragging = false, m_pressedLeft = false;
    QPointF m_panFrom, m_dragOffset;
    // What a tool has so far.
    std::string m_parent;
    std::optional<QPointF> m_first;      // on the sheet
    std::optional<Entity> m_dimA, m_dimB;
    std::string m_dimView;
};

} // namespace cc::ui
