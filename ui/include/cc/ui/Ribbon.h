#pragma once

// Fusion's toolbar: tabs (SOLID, SURFACE, ... and contextual ones like SKETCH), and per tab,
// groups of big icons with a caption that drops down every command of the group ("CREATE ▾").
// Right-click a command (in a dropdown or on the bar) to pin it to the bar or take it off, or to
// change its keyboard shortcut; drag the bar's icons to reorder them, or into another group of the
// tab. All of it is remembered.

#include <QAction>
#include <QList>
#include <QString>
#include <QWidget>

class QHBoxLayout;
class QMenu;
class QStackedWidget;
class QToolButton;

namespace cc::ui {

class RibbonGroup : public QWidget {
    Q_OBJECT
public:
    RibbonGroup(const QString& key, const QString& caption, QWidget* parent = nullptr);
    void addBig(QAction* a);                 // on the bar by default (and in the dropdown)
    void addMenu(QAction* a);                // only in the dropdown (until pinned)
    QMenu* addSubmenu(const QString& title, const QString& icon = {});   // a fly-out in the dropdown
    void addSeparator();                     // a line between kinds of commands in the dropdown
    void addSmall(const QList<QAction*>& actions, int rows = 2);   // a grid of small icons
    void finish();                           // after the last command: shows the pinned ones
    QMenu* menu() const { return m_menu; }
    const QString& key() const { return m_key; }
    void setFinishStyle();                   // FINISH SKETCH: one big green button
    void refreshStyle();

    bool isPinned(QAction* a) const;
    void setPinned(QAction* a, bool pinned);
    void removeCommand(QAction* a);
    // Pins `a` at `index` of the bar (moving it if it is there already).
    void placePinned(QAction* a, int index);

protected:
    bool eventFilter(QObject* o, QEvent* e) override;
    void dragEnterEvent(QDragEnterEvent* e) override;
    void dragMoveEvent(QDragMoveEvent* e) override;
    void dragLeaveEvent(QDragLeaveEvent* e) override;
    void dropEvent(QDropEvent* e) override;

private:
    void rebuild();
    void popupMenu();
    void contextFor(QAction* a, const QPoint& globalPos);
    QString settingsKey() const;
    void savePins();
    int dropIndex(const QPoint& pos) const;   // where in the bar a drop at pos goes

    QWidget* m_dropMark = nullptr;          // the line where a dragged icon would go
    QPoint m_pressAt;
    QAction* m_pressAction = nullptr;

    QString m_key;                           // "solid/create": where the pins are remembered
    QHBoxLayout* m_icons;
    QHBoxLayout* m_bigRow;
    QToolButton* m_caption;
    QMenu* m_menu;
    QList<QAction*> m_all;                   // every command, in dropdown order
    QList<QAction*> m_defaults;              // on the bar unless the user changed it
    QList<QAction*> m_pinned;
};

class RibbonTab : public QWidget {
    Q_OBJECT
public:
    RibbonTab(const QString& key, QWidget* parent = nullptr);
    RibbonGroup* addGroup(const QString& caption);
    void finish();                           // after the last group

private:
    QString m_key;
    QHBoxLayout* m_layout;
    QList<RibbonGroup*> m_groups;
};

class Ribbon : public QWidget {
    Q_OBJECT
public:
    explicit Ribbon(QWidget* parent = nullptr);

    RibbonTab* addTab(const QString& name, bool contextual = false, int position = -1);   // position: among the tabs (-1: last)
    void setCurrent(RibbonTab* tab);
    RibbonTab* current() const;
    // A contextual tab (SKETCH) shows only while its mode is on; showing it makes it current.
    void setContextual(RibbonTab* tab, bool shown);
    // A tab this kind of document hasn't (an assembly's: no Solid, Surface, ...; a part's: no Assemble). Hidden, it's never current.
    void setTabShown(RibbonTab* tab, bool shown);
    bool tabShown(RibbonTab* tab) const;
    QStringList shownTabs() const;           // the tab row's names as shown, left to right
    QString currentName() const;
    void refreshStyle();

private:
    struct Tab {
        RibbonTab* page;
        QToolButton* button;
        bool contextual;
        bool hidden = false;
    };
    RibbonTab* firstShown() const;
    QList<Tab> m_tabs;
    QHBoxLayout* m_tabRow;
    QStackedWidget* m_pages;
    RibbonTab* m_beforeContext = nullptr;
};

// Keyboard shortcuts the user set (Fusion's "Change Keyboard Shortcut"), by command id (the
// action's objectName); applied to every action of that id.
namespace shortcuts {
void restore(QWidget* window);                            // after the commands exist
bool edit(QAction* a, QWidget* parent);                   // asks for one; true if changed
} // namespace shortcuts

} // namespace cc::ui
