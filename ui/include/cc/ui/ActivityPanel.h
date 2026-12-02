#pragma once

// The Python worker activity panel: what agents are doing in this app, and where they ask the user
// something. A dock beside the view, shown by its command or when a question comes.
//   - a feed of entries (who ran what, how long, its output and its error), and notes;
//   - a question from an agent (cc.app.ask): typed, one of some choices, or picked in the view. The
//     entry waits for the answer, the app stays live;
//   - picks: what the user has set aside for an agent to read (cc.app.picks).
// Events come as JSON from Python (cleancad/_activity.py), the same whichever way an entry got here.

#include "cc/doc/Document.h"

#include <QDockWidget>

#include <functional>
#include <map>
#include <string>

class QFrame;
class QHBoxLayout;
class QLabel;
class QLineEdit;
class QPushButton;
class QTreeWidget;
class QTreeWidgetItem;

namespace cc::ui {

class ActivityPanel : public QDockWidget {
    Q_OBJECT
public:
    explicit ActivityPanel(QWidget* parent);

    // {"event": "entry", "key", "client", "title", "source"}, {"event": "output", "key", "text"},
    // {"event": "end", "key", "ok", "error"?, "ms"}, {"event": "note", "text", "client"?},
    // {"event": "ask", "id", "message", "pick"?, "choices"?, "default"?, "count"?}, {"event": "cancel", "id"}
    void handle(const cc::doc::Json& event);
    // The question's answer once there is one ({"answer": text or null, "cancelled": bool}), else null.
    cc::doc::Json answer(int id);

    // What's selected in the view, as cc.app.selection gives it (for picks).
    void setSelectionReader(std::function<cc::doc::Json()> f) { m_readSelection = std::move(f); }
    const cc::doc::Json& picks() const { return m_picks; }
    void clearPicks();
    void selectionChanged();
    void themeChanged();

signals:
    // A question that wants a pick: the view's filter ("face", "edge", "vertex", "body", "any"; empty
    // when it's over).
    void pickWanted(const QString& kind);

private:
    void applyStyle();
    void addEntry(const cc::doc::Json& e);
    void answerWith(const cc::doc::Json& answer);
    void closeQuestion();
    void updatePicks();
    void trim();

    QTreeWidget* m_feed = nullptr;
    QFrame* m_question = nullptr;
    QLabel* m_message = nullptr;
    QLineEdit* m_answer = nullptr;
    QWidget* m_choices = nullptr;
    QHBoxLayout* m_choiceRow = nullptr;
    QPushButton* m_ok = nullptr;
    QPushButton* m_cancel = nullptr;
    QLabel* m_picksLabel = nullptr;
    QPushButton* m_addPick = nullptr;
    QPushButton* m_clearPicks = nullptr;

    std::map<std::string, QTreeWidgetItem*> m_entries;
    std::function<cc::doc::Json()> m_readSelection;
    cc::doc::Json m_picks = cc::doc::Json::array();
    std::map<int, cc::doc::Json> m_answers;
    int m_asking = -1;        // the question shown (-1: none)
    QString m_askingPick;
    int m_askingCount = 0;
};

} // namespace cc::ui
