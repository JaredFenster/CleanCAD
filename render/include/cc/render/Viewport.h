#pragma once

// The 3D view as a widget: hosts a ViewWindow (a native window with its own swap chain) so the
// renderer presents straight to the screen, with no widget composition in between. Same API as
// the window; the window does the work.

#include "cc/render/ViewWindow.h"

#include <QWidget>
#include <array>

class QGridLayout;

namespace cc::render {

class Viewport : public QWidget {
    Q_OBJECT
public:
    explicit Viewport(GraphicsApi api, QWidget* parent = nullptr);
    void setMultipleViews(bool on);
    bool multipleViews() const { return m_multiple; }
    QRect activeRect() const { return m_container->geometry(); }
    int activePane() const;
    ViewWindow* pane(int slot) const;
    QRect paneRect(int slot) const;
    void activatePane(int slot);

    ViewWindow* view() const { return m_window; }

    Scene& scene() { return m_window->scene(); }
    void setScene(std::vector<SceneObject> objects, bool fit) { m_window->setScene(std::move(objects), fit); }
    void setMesh(cc::kernel::MeshData mesh, bool fit = true) { m_window->setMesh(std::move(mesh), fit); }
    void sceneChanged() { m_window->sceneChanged(); }
    void setAnimation(std::function<void(Scene&, double)> animate) { m_window->setAnimation(std::move(animate)); }
    Camera& camera() { return m_window->camera(); }
    void fitAll() { m_window->fitAll(); }
    void flyTo(const Camera& goal) { m_window->flyTo(goal); }
    Camera viewGoal() const { return m_window->viewGoal(); }
    void setViewDirection(float yawDeg, float pitchDeg) { m_window->setViewDirection(yawDeg, pitchDeg); }
    void setBackground(const QColor& top, const QColor& bottom) { m_window->setBackground(top, bottom); }
    void setHighlightColors(const QColor& selectFace, const QColor& hoverFace, const QColor& selectEdge, const QColor& hoverEdge)
    {
        m_window->setHighlightColors(selectFace, hoverFace, selectEdge, hoverEdge);
    }
    void homeView() { m_window->homeView(); }
    bool setView(const QString& name, double zoom = 1.0) { return m_window->setView(name, zoom); }
    void setOrthographic(bool ortho) { m_window->setOrthographic(ortho); }
    void setInvertZoom(bool invert) { m_window->setInvertZoom(invert); }
    void setNavigationStyle(NavigationStyle style) { m_window->setNavigationStyle(style); }
    NavigationStyle navigationStyle() const { return m_window->navigationStyle(); }
    SelectionFilter& selectionFilter() { return m_window->selectionFilter(); }
    PickResult pickAt(QPointF devicePixel) const { return m_window->pickAt(devicePixel); }
    double measurePicking(int count) const { return m_window->measurePicking(count); }
    void startBenchmark(int frames) { m_window->startBenchmark(frames); }
    void setVSync(bool on) { m_window->setVSync(on); }
    const FrameStats& stats() const { return m_window->stats(); }
    QString backendName() const { return m_window->backendName(); }
    QImage grabFramebuffer();
    QImage grabFramebuffer(const ViewWindow::CaptureOptions& options, bool activeOnly = false);

signals:
    void statsChanged(const cc::render::FrameStats& stats);
    void benchmarkFinished(double avgFrameMs, double worstFrameMs, double avgCpuMs);
    void firstFrameRendered();
    void selectionChanged();
    void hoverChanged();
    void activeViewChanged();
    void viewLayoutChanged();

protected:
    bool eventFilter(QObject* object, QEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;

private:
    ViewWindow* m_window = nullptr;
    QWidget* m_container = nullptr;
    QGridLayout* m_layout = nullptr;
    std::array<ViewWindow*, 4> m_windows{};
    std::array<QWidget*, 4> m_containers{};
    std::array<int, 4> m_slots{0, 1, 2, 3};
    bool m_multiple = false, m_forwarding = false;
    QObject* m_captureSource = nullptr;
    QElapsedTimer m_activationClick;
    QPointF m_activationPoint;
    Qt::MouseButton m_activationButton = Qt::NoButton;
    Qt::KeyboardModifiers m_activationModifiers;
    ViewInputHandler* m_activationHandler = nullptr;
    bool m_doubleForwarded = false;
    void arrange();
    void refreshPanes();
};

} // namespace cc::render
