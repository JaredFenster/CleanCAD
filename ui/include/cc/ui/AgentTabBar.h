#pragma once

#include <QElapsedTimer>
#include <QTabBar>
#include <QTimer>
#include <functional>

namespace cc::ui {

// Native tab layout/painting/dragging, with a purple shimmer only on agent-owned labels.
class AgentTabBar : public QTabBar {
public:
    explicit AgentTabBar(QWidget* parent = nullptr);
    void setAgentActive(int index, bool active);
    bool agentActive(int index) const;
    bool animating() const { return m_timer.isActive(); }
    qint64 animationFrames() const { return m_frames; }
    double phase() const;
    QColor agentColor() const;
    void setDocumentId(int index, const QString& id);
    void setDocumentDrag(std::function<void(const QString&, const QPoint&, int)> drag) { m_documentDrag = std::move(drag); }
    void cancelDocumentDrag();

protected:
    void initStyleOption(QStyleOptionTab* option, int index) const override;
    void tabInserted(int index) override;
    void tabRemoved(int index) override;
    void tabLayoutChange() override;
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;

private:
    void syncAnimation();
    QList<bool> m_agents;
    QList<QString> m_documents;
    std::function<void(const QString&, const QPoint&, int)> m_documentDrag;
    QString m_pressedDocument;
    QPoint m_pressPosition;
    bool m_detaching = false;
    QTimer m_timer;
    QElapsedTimer m_clock;
    qint64 m_frames = 0;
};

} // namespace cc::ui
