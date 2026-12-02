#include "cc/ui/AgentTabBar.h"
#include "cc/ui/Theme.h"

#include <QApplication>
#include <QHideEvent>
#include <QLinearGradient>
#include <QPainter>
#include <QProxyStyle>
#include <QShowEvent>
#include <QMouseEvent>
#include <QKeyEvent>
#include <QStyleFactory>
#include <QStyleOptionTab>

namespace cc::ui {
namespace {

// Only the temporary style option carries this marker. The stylesheet changes foreground colours but preserves
// LinkVisited, so the native label renderer can identify an agent label without changing global theme rules.
const QColor agentMarker(137, 42, 193, 1);

class AgentTabStyle : public QProxyStyle {
public:
    explicit AgentTabStyle(AgentTabBar* bar)
        : QProxyStyle(QStyleFactory::create(QApplication::style()->name())), m_bar(bar)
    {
        setParent(bar);
    }

    void drawItemText(QPainter* painter, const QRect& rect, int alignment, const QPalette& palette,
                      bool enabled, const QString& text, QPalette::ColorRole role) const override
    {
        if (palette.color(QPalette::LinkVisited) != agentMarker) {
            QProxyStyle::drawItemText(painter, rect, alignment, palette, enabled, text, role);
            return;
        }
        // A narrow soft highlight crosses the glyphs, with time outside either edge between passes. No blur,
        // offscreen images or viewport updates: just the native text rectangle and its existing font/elision.
        const double width = qMax(36.0, rect.width() * .35);
        const double center = rect.left() - width + m_bar->phase() * (rect.width() + 2 * width);
        QLinearGradient gradient(center - width, rect.top(), center + width, rect.top());
        const QColor base = m_bar->agentColor();
        gradient.setColorAt(0, base);
        gradient.setColorAt(.28, base);
        gradient.setColorAt(.5, theme::dark() ? QColor("#f2ddff") : QColor("#af70df"));
        gradient.setColorAt(.72, base);
        gradient.setColorAt(1, base);
        painter->save();
        painter->setPen(QPen(QBrush(gradient), 0));
        painter->drawText(rect, alignment, text);
        painter->restore();
    }

private:
    AgentTabBar* m_bar;
};

} // namespace

AgentTabBar::AgentTabBar(QWidget* parent) : QTabBar(parent)
{
    setStyle(new AgentTabStyle(this));
    installEventFilter(this);
    m_timer.setInterval(33); // 30 fps, shared by every agent tab.
    m_clock.start();
    connect(this, &QTabBar::tabMoved, this, [this](int from, int to) { m_agents.move(from, to); m_documents.move(from, to); });
    connect(&m_timer, &QTimer::timeout, this, [this] {
        syncAnimation();
        if (!m_timer.isActive())
            return;
        ++m_frames;
        for (int i = 0; i < count(); ++i)
            if (agentActive(i) && tabRect(i).intersects(rect()))
                update(tabRect(i));
    });
}

bool AgentTabBar::agentActive(int index) const
{
    return index >= 0 && index < m_agents.size() && m_agents[index];
}

void AgentTabBar::setAgentActive(int index, bool active)
{
    if (index < 0 || index >= m_agents.size() || m_agents[index] == active)
        return;
    m_agents[index] = active;
    update(tabRect(index));
    syncAnimation();
}

QColor AgentTabBar::agentColor() const
{
    return theme::dark() ? QColor("#bf9af3") : QColor("#753bae");
}

double AgentTabBar::phase() const
{
    return (m_clock.elapsed() % 2600) / 2600.0;
}

void AgentTabBar::initStyleOption(QStyleOptionTab* option, int index) const
{
    QTabBar::initStyleOption(option, index);
    if (agentActive(index))
        option->palette.setColor(QPalette::LinkVisited, agentMarker);
}

void AgentTabBar::syncAnimation()
{
    bool active = false;
    if (isVisible() && !window()->isMinimized())
        for (int i = 0; i < count(); ++i)
            active = active || (agentActive(i) && tabRect(i).intersects(rect()));
    if (active && !m_timer.isActive())
        m_timer.start();
    else if (!active)
        m_timer.stop();
}

void AgentTabBar::tabInserted(int index)
{
    m_agents.insert(index, false);
    m_documents.insert(index, {});
    QTabBar::tabInserted(index);
}

void AgentTabBar::tabRemoved(int index)
{
    m_agents.removeAt(index);
    m_documents.removeAt(index);
    QTabBar::tabRemoved(index);
    syncAnimation();
}

void AgentTabBar::tabLayoutChange()
{
    QTabBar::tabLayoutChange();
    syncAnimation();
}

void AgentTabBar::showEvent(QShowEvent* event)
{
    QTabBar::showEvent(event);
    window()->installEventFilter(this);
    syncAnimation();
}

void AgentTabBar::hideEvent(QHideEvent* event)
{
    cancelDocumentDrag();
    m_timer.stop();
    QTabBar::hideEvent(event);
}

bool AgentTabBar::eventFilter(QObject* watched, QEvent* event)
{
    if (m_detaching && event->type() == QEvent::KeyPress && static_cast<QKeyEvent*>(event)->key() == Qt::Key_Escape) {
        cancelDocumentDrag();
        return true;
    }
    // Scrolling tabs only schedules a paint, without a layout change. Resume when an agent tab comes back into view.
    if (watched == this && event->type() == QEvent::Paint && !m_timer.isActive())
        syncAnimation();
    if (watched == window() && event->type() == QEvent::WindowStateChange)
        syncAnimation();
    return QTabBar::eventFilter(watched, event);
}

void AgentTabBar::setDocumentId(int index, const QString& id)
{
    if (index >= 0 && index < m_documents.size()) m_documents[index] = id;
}

void AgentTabBar::mousePressEvent(QMouseEvent* e)
{
    if (e->button() == Qt::LeftButton) {
        const int i = tabAt(e->position().toPoint());
        m_pressedDocument = i >= 0 ? m_documents.value(i) : QString();
        m_pressPosition = e->globalPosition().toPoint();
    }
    QTabBar::mousePressEvent(e);
}

void AgentTabBar::mouseMoveEvent(QMouseEvent* e)
{
    const QPoint global = e->globalPosition().toPoint();
    if (!m_detaching && m_documentDrag && !m_pressedDocument.isEmpty() && (e->buttons() & Qt::LeftButton) &&
        (global - m_pressPosition).manhattanLength() >= QApplication::startDragDistance() &&
        !rect().adjusted(-16, -12, 16, 12).contains(e->position().toPoint())) {
        // Finish QTabBar's internal reorder first. The stable document id survives any tabMoved signals.
        QMouseEvent release(QEvent::MouseButtonRelease, e->position(), e->globalPosition(),
                            Qt::LeftButton, Qt::NoButton, e->modifiers());
        QTabBar::mouseReleaseEvent(&release);
        m_detaching = true;
        grabMouse(Qt::ClosedHandCursor);
        qApp->installEventFilter(this);
        m_documentDrag(m_pressedDocument, global, 0);
    }
    if (m_detaching) {
        m_documentDrag(m_pressedDocument, global, 1);
        e->accept();
        return;
    }
    QTabBar::mouseMoveEvent(e);
}

void AgentTabBar::mouseReleaseEvent(QMouseEvent* e)
{
    if (m_detaching && e->button() == Qt::LeftButton) {
        m_detaching = false;
        releaseMouse();
        qApp->removeEventFilter(this);
        const QString id = std::exchange(m_pressedDocument, {});
        m_documentDrag(id, e->globalPosition().toPoint(), 2);
        e->accept();
        return;
    }
    m_pressedDocument.clear();
    QTabBar::mouseReleaseEvent(e);
}

void AgentTabBar::cancelDocumentDrag()
{
    if (!m_detaching) return;
    m_detaching = false;
    releaseMouse();
    qApp->removeEventFilter(this);
    if (m_documentDrag) m_documentDrag(m_pressedDocument, {}, 3);
    m_pressedDocument.clear();
}

} // namespace cc::ui
