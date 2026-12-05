#include "cc/render/Viewport.h"

#include <QGridLayout>
#include <QApplication>
#include <QMouseEvent>
#include <QWheelEvent>
#include <QPainter>
#include <QResizeEvent>
#include <QStyleHints>

namespace cc::render {

Viewport::Viewport(GraphicsApi api, QWidget* parent)
    : QWidget(parent)
{
    m_window = new ViewWindow(api);
    m_container = QWidget::createWindowContainer(m_window, this);   // takes ownership of the window
    m_container->setFocusPolicy(Qt::StrongFocus);
    m_container->setMinimumSize(64, 64);
    m_windows[0] = m_window;
    m_containers[0] = m_container;
    m_container->setObjectName("viewpane:0");
    m_container->installEventFilter(this);
    m_window->installEventFilter(this);
    m_layout = new QGridLayout(this);
    m_layout->setContentsMargins(0, 0, 0, 0);
    m_layout->setSpacing(2);
    m_layout->addWidget(m_container, 0, 0);
    setFocusProxy(m_container);

    connect(m_window, &ViewWindow::statsChanged, this, &Viewport::statsChanged);
    connect(m_window, &ViewWindow::benchmarkFinished, this, &Viewport::benchmarkFinished);
    connect(m_window, &ViewWindow::firstFrameRendered, this, &Viewport::firstFrameRendered);
    connect(m_window, &ViewWindow::selectionChanged, this, &Viewport::selectionChanged);
    connect(m_window, &ViewWindow::hoverChanged, this, &Viewport::hoverChanged);
    connect(m_window, &ViewWindow::statsChanged, this, [this] { refreshPanes(); });
    connect(m_window, &ViewWindow::imagesChanged, this, [this] { refreshPanes(); });
}

void Viewport::setMultipleViews(bool on)
{
    if (on == m_multiple)
        return;
    m_activationClick.invalidate();
    m_captureSource = nullptr;
    m_doubleForwarded = false;
    m_window->resetPicking(true);
    m_multiple = on;
    if (on && !m_windows[1]) {
        const char* views[] = {"iso", "top", "front", "right"};
        for (int i = 1; i < 4; ++i) {
            auto* window = new ViewWindow(m_window->api(), nullptr, m_window->sharedScene());
            connect(window, &ViewWindow::capturePreparing, this, [this, window] {
                emit m_window->capturePreparing();
                window->mirrorPresentation(*m_window);
            });
            auto* container = QWidget::createWindowContainer(window, this);
            container->setMinimumSize(64, 64);
            container->setFocusPolicy(Qt::StrongFocus);
            window->installEventFilter(this);
            container->installEventFilter(this);
            m_windows[i] = window;
            m_containers[i] = container;
            window->camera() = m_window->camera();
            window->setView(QString::fromLatin1(views[i]));
            window->finishFlight();
        }
    }
    if (!on)
        m_slots = {0, 1, 2, 3};
    arrange();
    if (on) {
        refreshPanes();
        for (int i = 1; i < 4; ++i)
            m_windows[i]->fitAll(false);
    }
    emit viewLayoutChanged();
}

int Viewport::activePane() const
{
    return int(std::find(m_slots.begin(), m_slots.end(), 0) - m_slots.begin());
}

ViewWindow* Viewport::pane(int slot) const
{
    return slot >= 0 && slot < (m_multiple ? 4 : 1) ? m_windows[m_slots[slot]] : nullptr;
}

QRect Viewport::paneRect(int slot) const
{
    return pane(slot) ? m_containers[m_slots[slot]]->geometry() : QRect();
}

void Viewport::arrange()
{
    for (auto* container : m_containers)
        if (container)
            m_layout->removeWidget(container);
    for (int slot = 0; slot < 4; ++slot) {
        auto* container = m_containers[m_slots[slot]];
        if (!container)
            continue;
        container->setObjectName("viewpane:" + QString::number(slot));
        container->setVisible(m_multiple || slot == 0);
        if (m_multiple || slot == 0)
            m_layout->addWidget(container, slot / 2, slot % 2);
    }
    for (int i = 0; i < 2; ++i) {
        m_layout->setRowStretch(i, m_multiple || i == 0 ? 1 : 0);
        m_layout->setColumnStretch(i, m_multiple || i == 0 ? 1 : 0);
    }
    m_layout->activate();
    for (auto* window : m_windows)
        if (window) {
            window->camera().setViewport(window->size() * window->devicePixelRatio());
            window->sceneChanged();
        }
    emit activeViewChanged();
    emit m_window->cameraChanged();
}

void Viewport::activatePane(int slot)
{
    m_activationClick.invalidate();
    if (!m_multiple || slot < 0 || slot >= 4 || m_slots[slot] == 0)
        return;
    auto* other = pane(slot);
    m_window->stopFlight();
    other->stopFlight();
    std::swap(m_window->camera(), other->camera());
    std::swap(m_slots[slot], m_slots[activePane()]);
    // The editing window stays the same object: existing dialogs, sketch tools, HUDs and signal connections follow it.
    m_window->resetPicking(true);
    arrange();
    m_container->setFocus();
    m_window->requestActivate();
}

void Viewport::refreshPanes()
{
    if (m_multiple)
        for (int i = 1; i < 4; ++i)
            m_windows[i]->mirrorPresentation(*m_window);
}

void Viewport::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    m_layout->activate();
    emit activeViewChanged();
}

bool Viewport::eventFilter(QObject* object, QEvent* event)
{
    if (m_forwarding)
        return false;
    int index = -1;
    for (int i = 0; i < 4; ++i)
        if (object == m_windows[i] || object == m_containers[i])
            index = i;
    if (index < 0)
        return QWidget::eventFilter(object, event);
    const auto type = event->type();
    const bool press = type == QEvent::MouseButtonPress || type == QEvent::MouseButtonDblClick;
    const bool mouse = press || type == QEvent::MouseMove || type == QEvent::MouseButtonRelease;
    bool activated = false;
    if (index != 0 && (press || type == QEvent::Wheel)) {
        // Qt can retain the original native receiver for a whole gesture. It may have moved since the first press:
        // route by the pointer's global location, not by the old receiver's new pane.
        const auto* point = static_cast<QSinglePointEvent*>(event);
        const QPoint here = mapFromGlobal(point->globalPosition().toPoint());
        int slot = int(std::find(m_slots.begin(), m_slots.end(), index) - m_slots.begin());
        for (int i = 0; i < (m_multiple ? 4 : 1); ++i)
            if (paneRect(i).contains(here)) {
                slot = i;
                break;
            }
        activated = slot != activePane();
        if (activated)
            activatePane(slot);
        if (press)
            m_captureSource = object;
    }
    if (mouse && (index == 0 || object == m_captureSource)) {
        auto* e = static_cast<QMouseEvent*>(event);
        const QPointF local = m_window->mapFromGlobal(e->globalPosition());
        QEvent::Type forwardedType = type;
        if (type == QEvent::MouseButtonDblClick && m_doubleForwarded)
            return true;
        if (!activated && type == QEvent::MouseButtonPress && m_activationClick.isValid() &&
            m_activationClick.elapsed() <= QGuiApplication::styleHints()->mouseDoubleClickInterval() &&
            (local - m_activationPoint).manhattanLength() <= ViewWindow::kCycleSlopPx &&
            e->button() == m_activationButton && e->modifiers() == m_activationModifiers &&
            m_window->inputHandler() == m_activationHandler) {
            // A native double-click may be split into presses because the first one changed its window handle.
            forwardedType = QEvent::MouseButtonDblClick;
            m_doubleForwarded = true;
        }
        if (press)
            m_activationClick.invalidate();
        if (activated && type == QEvent::MouseButtonPress && (e->button() == Qt::LeftButton || e->button() == Qt::MiddleButton)) {
            m_activationClick.start();
            m_activationPoint = local;
            m_activationButton = e->button();
            m_activationModifiers = e->modifiers();
            m_activationHandler = m_window->inputHandler();
        }
        QMouseEvent forwarded(forwardedType, local, local, e->globalPosition(), e->button(), e->buttons(), e->modifiers());
        m_forwarding = true;
        m_window->forwardInput(&forwarded, event);
        m_forwarding = false;
        if (type == QEvent::MouseButtonRelease && e->buttons() == Qt::NoButton) {
            m_captureSource = nullptr;
            m_doubleForwarded = false;
        }
        return true;
    }
    if (type == QEvent::Wheel) {
        auto* e = static_cast<QWheelEvent*>(event);
        QWheelEvent forwarded(m_window->mapFromGlobal(e->globalPosition()), e->globalPosition(), e->pixelDelta(), e->angleDelta(),
                              e->buttons(), e->modifiers(), e->phase(), e->inverted());
        m_forwarding = true;
        m_window->forwardInput(&forwarded, event);
        m_forwarding = false;
        return true;
    }
    // Inactive windows never select or invoke tools themselves. Their click activates the editing window above.
    if (index != 0 && (mouse || type == QEvent::Leave || type == QEvent::KeyPress || type == QEvent::KeyRelease))
        return true;
    return QWidget::eventFilter(object, event);
}

QImage Viewport::grabFramebuffer()
{
    return grabFramebuffer(ViewWindow::CaptureOptions{});
}

QImage Viewport::grabFramebuffer(const ViewWindow::CaptureOptions& options, bool activeOnly)
{
    if (!m_multiple || activeOnly)
        return m_window->grabFramebuffer(options);
    refreshPanes();
    const qreal ratio = devicePixelRatioF();
    QImage result(size() * ratio, QImage::Format_ARGB32_Premultiplied);
    result.setDevicePixelRatio(ratio);
    result.fill(options.background.isValid() ? options.background : palette().window().color());
    QPainter painter(&result);
    for (int slot = 0; slot < 4; ++slot) {
        const QImage frame = pane(slot)->grabFramebuffer(options);
        if (frame.isNull())
            return {};
        painter.drawImage(paneRect(slot), frame);
    }
    return result;
}

} // namespace cc::render
