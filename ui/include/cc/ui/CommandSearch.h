#pragma once

// The S key, as Fusion's: a box at the cursor, type part of a command's name and Enter runs it.
// Only what can run now is offered (no sketch tools outside a sketch, nothing still to come), the
// commands used last come first, and a name matches by its start, its words' starts, its initials
// ("cp": Change Parameters), its letters in order, or the words another CAD program uses ("round":
// Fillet).

#include <QElapsedTimer>
#include <QFrame>

#include <vector>

class QAction;
class QLineEdit;
class QListWidget;
class QListWidgetItem;

namespace cc::ui {

class CommandSearch : public QFrame {
    Q_OBJECT
public:
    struct Entry {
        QAction* action = nullptr;
        QString where;          // "Solid > Modify": where it is on the toolbar
        bool sketch = false;    // a sketch command, first while a sketch is edited
    };

    explicit CommandSearch(QWidget* parent);

    // Opens it at `at` (global), offering these.
    void open(std::vector<Entry> entries, bool sketchMode, const QPoint& at);

protected:
    bool eventFilter(QObject* o, QEvent* e) override;

private:
    void applyStyle();
    void refill();
    void moveCurrent(int by);
    void runCurrent();
    void runItem(QListWidgetItem* item);
    void fitHeight();
    QListWidgetItem* addRow(const Entry& e);

    QLineEdit* m_field = nullptr;
    QElapsedTimer m_keyMoved;
    QListWidget* m_list = nullptr;
    std::vector<Entry> m_entries;
    bool m_sketchMode = false;
};

} // namespace cc::ui
