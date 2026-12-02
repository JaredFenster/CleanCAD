#pragma once

// Fusion's marking menu: right-click in the view for eight commands around the cursor and a list
// of what suits the selection below them. Two ways to use it, as Fusion's:
//   - a flick: press the right button, move towards a command, let go. The view keeps the mouse
//     through that press, so it passes the moves on (track, released);
//   - a click: press and let go on the spot, and the menu stays, to move to and click (or a click
//     elsewhere, Esc or a second right-click to leave).
// Its rows are the commands' own actions, so a key or a disabled state shows as anywhere else.

#include <QWidget>

#include <array>
#include <vector>

class QAction;

namespace cc::ui {

class MarkingMenu : public QWidget {
    Q_OBJECT
public:
    // around[0] is at the top, going clockwise; nullptr leaves a place empty.
    MarkingMenu(QWidget* parent, const std::array<QAction*, 8>& around, const std::vector<QAction*>& list);

    void open(const QPoint& globalCenter);
    void track(const QPoint& global);      // the button still down: a move, passed on by the view
    void released(const QPoint& global);   // it came up: the command it points at runs, or the menu stays

protected:
    void paintEvent(QPaintEvent*) override;
    void mouseMoveEvent(QMouseEvent*) override;
    void mousePressEvent(QMouseEvent*) override;
    void mouseReleaseEvent(QMouseEvent*) override;
    void keyPressEvent(QKeyEvent*) override;
    bool event(QEvent*) override;

private:
    struct Row {
        QAction* action = nullptr;
        QRect rect;
    };
    void layOut();
    void setHot(int row);
    int rowAt(const QPoint& local) const;   // by direction round the middle; the list's by its rows
    void finish(QAction* run);
    QString describe() const;               // what's on it, for tests (property "testText")

    std::array<Row, 8> m_around;
    std::vector<Row> m_list;
    QRect m_listBox;
    QPoint m_center;       // the middle (local)
    QPoint m_pressedAt;    // where the press that opened it was (local): a flick is from there,
                           // though the screen's edge may have moved the menu off it
    int m_hot = -1;        // 0-7 around, 8+ in the list
    bool m_held = false;   // the press that opened it is still down
    bool m_closing = false;
};

} // namespace cc::ui
