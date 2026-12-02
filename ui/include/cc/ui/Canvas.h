#pragma once

// Things that float on the 3D canvas, as in Fusion: the ViewCube, the navigation bar, the
// sketch palette, the browser (Browser.h) and the prompt line. The canvas is a native window
// with its own swap chain, so these are native child windows on top of it; each paints the
// canvas's own gradient behind itself, so it sits on the canvas like Fusion's do.

#include "cc/render/Overlay.h"

#include <QCheckBox>
#include <QEnterEvent>
#include <QPointer>
#include <QPolygonF>
#include <QLabel>
#include <QTimer>
#include <QVector3D>
#include <QWidget>

#include <functional>
#include <map>
#include <set>
#include <vector>

class QAction;
class QMenu;
class QToolButton;
class QComboBox;
class QLineEdit;
class QSpinBox;
class QPushButton;
class QVBoxLayout;
class QScrollArea;
class QKeyEvent;

namespace cc::render {
class Viewport;
class ViewWindow;
}

namespace cc::ui {

class CanvasPanel : public QWidget {
    Q_OBJECT
public:
    // Dock: below Browser in Workbench, or at the right in Precision. Other overlays keep clear of both sidebars.
    enum class Anchor { TopLeft, TopRight, BottomCenter, BottomLeft, Right, BottomRight, Dock, Browser };
    CanvasPanel(cc::render::Viewport* canvas, Anchor anchor, QPoint margin, bool card = true);
    ~CanvasPanel() override;
    void reposition();
    static void refreshLayout(cc::render::Viewport* canvas);

protected:
    void paintEvent(QPaintEvent*) override;
    void showEvent(QShowEvent* e) override;
    void hideEvent(QHideEvent* e) override;
    // How wide the docked panels shown are: what the right-hand panels and the ViewCube keep clear of.
    static void updateDockInset(cc::render::Viewport* canvas, const CanvasPanel* going = nullptr);
    // The mouse on a panel isn't over the model: what it last hovered there isn't highlighted any more (it'd cover what the
    // panel just did to it, an appearance or a pick).
    void enterEvent(QEnterEvent*) override;
    bool eventFilter(QObject* o, QEvent* e) override;
    void paintBackground(QPainter& p);
    cc::render::Viewport* m_canvas;
    Anchor m_anchor;
    QPoint m_margin;
    bool m_card;
};

// Fusion's ViewCube, drawn by the view itself over the model (a HUD: see-through, no panel).
class ViewCube : public QObject, public cc::render::HudInput {
    Q_OBJECT
public:
    explicit ViewCube(cc::render::Viewport* canvas);
    ~ViewCube() override;
    void refresh();   // after a theme change

    bool hudContains(QPointF logical) const override;
    void hudPress(QMouseEvent* e) override;
    void hudMove(QMouseEvent* e) override;
    void hudRelease(QMouseEvent* e) override;
    void hudLeave() override;

protected:
    bool eventFilter(QObject* o, QEvent* e) override;

private:
    struct Hit {
        int face = -1;      // 0..5, -1 none
        int region = 4;     // 3 x 3 on the face: 4 the middle
        int arrow = -1;     // face-on: the arrow to a neighbouring face (0..3)
        bool home = false;
        bool grip = false;  // the resize grip, in the corner
    };
    Hit hitAt(QPointF local) const;
    void go(const Hit& h);
    double scale() const;        // the cube's edge length, logical pixels
    QPointF centre() const;
    int faceOn() const;          // the face looked at straight on, or -1
    QPolygonF arrowShape(int face, int k) const;
    void setCubeSize(int px);
    void redraw(bool request = true);
    void paint(QPainter& p);
    QRect placement() const;     // in the view, logical pixels

    cc::render::Viewport* m_canvas;
    QPointer<cc::render::ViewWindow> m_view;
    QRect m_rect;
    QVector3D m_lastForward, m_lastUp;
    Hit m_hover;
    QPointF m_press, m_last;
    bool m_dragged = false, m_pressed = false, m_resizing = false, m_inside = false;
    int m_size = 150, m_pressSize = 150;
};

class NavBar : public CanvasPanel {
    Q_OBJECT
public:
    NavBar(cc::render::Viewport* canvas, QMenu* display, QAction* layoutGrid, QAction* snapGrid);
signals:
    void lookAt();
    void hint(const QString& message);
};

class SketchPalette : public CanvasPanel {
    Q_OBJECT
public:
    explicit SketchPalette(cc::render::Viewport* canvas);
    void setValues(bool points, bool dimensions, bool constraints, bool projected, bool profiles, bool grid, bool snap);
    // The Linetype buttons' commands: their keys in the tooltips, and a right-click changes them.
    void setLinetypeActions(QAction* construction, QAction* midline);
signals:
    void construction();
    void centerline();
    void lookAt();
    void displayChanged(bool points, bool dimensions, bool constraints, bool projected, bool profiles, bool grid,
                        bool snap);
    void finish();

private:
    QCheckBox *m_points, *m_dims, *m_cons, *m_proj, *m_prof, *m_grid, *m_snap;
    QToolButton* m_lineType = nullptr;
    QToolButton* m_midType = nullptr;
};

// A command's dialog on the canvas, as Fusion's (Mirror, Circular / Rectangular Pattern): on
// the right, beside the sketch palette. Selection fields fill from clicks in the view (the one
// framed blue takes them; click a field to make it that one), values and options below, OK /
// Cancel. Enter is OK, Esc is Cancel.
class CommandPanel : public CanvasPanel {
    Q_OBJECT
public:
    CommandPanel(cc::render::Viewport* canvas, const QString& title);
    // A selection field, its index. compact (SolidCraft's chip, Extrude's; the other tools to follow): one line, "N selected"
    // (a single pick's name; empty "Select"), an x that clears it ("command:<label>:clear", cleared(field)) and an arrow that
    // folds out its picks ("command:<label>:list"), a row each (addList's), scrolled past six and a half; else SolidWorks'
    // selection box, its picks always listed.
    int addSelection(const QString& label, bool compact = false);
    void setSelection(int field, const QString& text, bool filled);
    void setSelectionOpen(int field, bool open);   // (compact) its picks folded out, or in
    bool selectionOpen(int field) const;
    // What a field holds, a row each under it with an x that takes it out (SolidWorks' selection boxes):
    // itemRemoved(field, index). "command:remove_<label>_<i>".
    void setSelectionItems(int field, const QStringList& items);
    void setActive(int field);
    int active() const { return m_active; }
    // Tab: the next shown selection field takes the clicks (back: the one before); false if
    // there's no other.
    bool nextSelection(bool back);
    QLineEdit* addValue(const QString& label, const QString& text);
    QSpinBox* addCount(const QString& label, int value, int lo, int hi);
    QCheckBox* addCheck(const QString& label, bool on);
    QPushButton* addToggle(const QString& label, const QString& text, bool on);   // checkable
    QPushButton* addButtonRow(const QString& label, const QString& text);         // a plain button
    QComboBox* addChoice(const QString& label, const QStringList& items);
    // The same as buttons in a grid, one pressed (SolidWorks' mate types): the combo (hidden) holds the choice, as
    // addChoice's; each button is "command:<label>:<item>".
    QComboBox* addChoiceButtons(const QString& label, const QStringList& items, int columns);
    void setRowVisible(QWidget* control, bool shown);             // a row by its control
    void setFieldVisible(int field, bool shown);
    void addButtons();                                            // OK / Cancel, last
    QWidget* addList();   // a full-width box under the rows so far (a selection's picks)
    // Full-width rich text (Measure's results): hidden while empty, its text can be selected.
    QLabel* addReadout();
    void setReadout(QLabel* readout, const QString& html);
    QPushButton* addCloseButton();                                // Close (a check at the top), instead of OK / Cancel
    // A row of a selection box (a pick's name and an x, "command:remove_..."), added to `list`: the x, to connect.
    static QToolButton* addItemRow(QWidget* list, const QString& text, const QString& removeName);
    void applyStyle();   // the theme's colours (again, after a theme change)
    // The rows from here on go in a framed group of their own, titled (the PropertyManager's group boxes).
    void beginGroup(const QString& title);
    // A line of explanation, dim and wrapped, full width.
    QLabel* addNote(const QString& text);
    // A row of widgets side by side, full width (made by the caller, parented to it: each stretches as its policy says).
    QWidget* addWidgets(const QList<QWidget*>& widgets);
    void showRow(QWidget* row, bool shown);   // a row addWidgets made: shown or hidden (laid out again on a change)
    // The group rows go into now is the main one (where the readouts go after addButtons); the first, if still empty, goes.
    void makeMainGroup();
    // A plain button in the panel's style ("pmButton").
    QPushButton* makeButton(const QString& text);
    QSize sizeHint() const override;
    // The rows added from here on go in a section folded under its title (Fusion's): open or
    // shut as it was left (settings "dialog/<key>").
    void beginSection(const QString& title, const QString& key);
    void setSectionOpen(bool open);
    bool sectionOpen() const;
    // F flips (SolidWorks' Reverse Direction): while the panel is shown, F with no modifiers, wherever the focus is in its
    // window but in a text field, goes to flip before the shortcuts (F is Fillet's). flip(false): is there a flip shown to
    // turn; flip(true): turn it (and say so). armed: a text field that isn't being typed in yet (a value box's value shown
    // selected, the next key would replace it), where F flips too.
    void setFlipKey(std::function<bool(bool apply)> flip, std::function<bool(QWidget*)> armed = {});
    // Keys of the dialog's own (no modifiers), wherever the focus is in the window but a field being typed in (`armed`: one
    // that only shows its value selected counts as not), and arrows not where they step a list or dropdown. fn(key, false):
    // would it take it; fn(key, true): do it. F is one of them (setFlipKey).
    void setPanelKeys(std::function<bool(int key, bool apply)> fn, std::function<bool(QWidget*)> armed = {});
    // The same for keys pressed with Ctrl alone, asked only of this (a joint's X / Y / Z while Ctrl holds a face's snap points:
    // before the shortcuts, Ctrl+Z's undo among them). Only while it takes the key; otherwise Ctrl+<key> goes on as ever.
    void setCtrlPanelKeys(std::function<bool(int key, bool apply)> fn) { m_ctrlKeys = std::move(fn); }
    // Tab / Shift+Tab: the dialog's next / previous pick field, wherever the focus is in its window (the view, the panel, a
    // value box by the arrow, the browser, the timeline: not only the widgets the dialog made), but a text field of another
    // panel or a popup's. fn(back): taken (false: Tab goes on as Qt's). skip: a receiver whose Tab is its own.
    void setTabKey(std::function<bool(bool back)> fn, std::function<bool(QObject*)> skip = {});

signals:
    void activated(int field);
    void changed();
    void accepted();
    void cancelled();
    void itemRemoved(int field, int index);
    void cleared(int field);   // (compact) its x: everything out

protected:
    void keyPressEvent(QKeyEvent* e) override;

private:
    QWidget* addRow(const QString& label, QWidget* control);
    QWidget* addGroup(const QString& title);   // a framed box (a group of the PropertyManager's); its layout's the target
    void relayout();
    bool eventFilter(QObject* o, QEvent* e) override;
    QLabel* m_title = nullptr;
    QLabel* m_icon = nullptr;
    QPushButton* m_ok = nullptr;
    QPushButton* m_cancel = nullptr;
    QScrollArea* m_scroll = nullptr;
    QVBoxLayout* m_groups = nullptr;   // the groups, in the scroll area
    QWidget* m_pendingBox = nullptr;   // the selection box just added: addList() goes in it
    std::map<int, QWidget*> m_boxOf;   // a selection field's box
    QVBoxLayout* m_rows;
    QVBoxLayout* m_target = nullptr;   // where rows go (m_rows, or the section's)
    QWidget* m_section = nullptr;
    class QToolButton* m_sectionHead = nullptr;
    QString m_sectionKey, m_sectionTitle;
    std::vector<QPushButton*> m_fields;
    std::vector<QString> m_fieldLabels;
    std::map<int, QWidget*> m_itemLists;      // a field's rows (made the first time it's given items)
    std::map<int, QStringList> m_itemsShown;
    std::map<QWidget*, QWidget*> m_rowOf;
    int m_active = -1;
    std::function<bool(int key, bool apply)> m_ctrlKeys;   // setCtrlPanelKeys
    struct Compact {
        class QToolButton* list = nullptr;    // the fold-out arrow
        class QToolButton* clear = nullptr;   // the x
        class QScrollArea* rows = nullptr;    // the picks, folded out
        bool open = false, filled = false;
    };
    std::map<int, Compact> m_compact;
    void updateCompact(int field);
};

// The progress board (bottom right of the view): what's being worked out in the background (cc::doc::ProgressTask: a
// rebuild, a dialog's preview), each with how far it's got, and what went wrong, flagged red until it's put right or
// dismissed. Shown only while there's something to say; the view goes on moving meanwhile. "progress:board" (widget_text:
// its rows, one a line), "progress:dismiss_<i>".
class ProgressBoard : public CanvasPanel {
    Q_OBJECT
public:
    explicit ProgressBoard(cc::render::Viewport* canvas);
    // A failure, by a key (a feature's id: flagged again only if it's new; put right, unflag it) and its text.
    // warning: an amber mark and a Disregard button ("progress:disregard_<i>": disregardClicked) beside its x.
    void flag(const QString& key, const QString& text, bool warning = false);
    void unflag(const QString& key);
    QStringList flagged() const;
    void refresh();   // (a timer calls it while it's shown)

signals:
    void flagClicked(const QString& key);
    void disregardClicked(const QString& key);
    void dismissed(const QString& key);   // (its x)

protected:
    bool eventFilter(QObject* o, QEvent* e) override;

private:
    QTimer* m_timer;
    class QLabel* m_text;   // "progress:rows": what it says, a row a line (hidden; for scripts)
    class QVBoxLayout* m_rows;
    std::vector<std::pair<QString, QString>> m_flags;   // key, text (newest last)
    std::set<QString> m_warnings;                       // the flags that are warnings
    QString m_shown;   // what the cards are made of now (to make them again only on a change)
    std::vector<class QLabel*> m_clocks, m_notes;   // each card's clock and notes (null: none), set in place each tick
};

// Fusion's selection readout, bottom right: what one or two picks measure (a face's area, an edge's length, the distance
// between two points or two parallel planes, an angle). "measure:quick" (widget_text: its text).
class QuickMeasure : public CanvasPanel {
    Q_OBJECT
public:
    explicit QuickMeasure(cc::render::Viewport* canvas);
    void setText(const QString& text);   // empty: hidden

private:
    QLabel* m_label;
};

class PromptLine : public CanvasPanel {
    Q_OBJECT
public:
    explicit PromptLine(cc::render::Viewport* canvas);
    void show(const QString& message, int ms);

private:
    QLabel* m_label;
    QTimer m_hide;
};

} // namespace cc::ui
