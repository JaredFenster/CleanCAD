#pragma once
#include "cc/render/Camera.h"
#include <QObject>
#include <QCursor>
#include <QElapsedTimer>
#include <QPointer>
#include <QProcess>
#include <QSet>
#include <QTemporaryDir>
#include <QTimer>
#include <array>
#include <functional>
namespace cc::render { class Viewport; class ViewWindow; }
class QWidget;
namespace cc::ui {
// Navigation never edits a document. All camera/input state lives on the GUI thread.
class SpaceMouse : public QObject {
public:
    struct Motion {
        QVector3D velocity;
        QPointF orbitVelocity;
        double wheelVelocity = 0;
        void step(render::Camera&, QVector3D input, QPointF mousePixels, double wheel,
                  double speed, double dt);
        void clear() { *this = {}; }
    };
    SpaceMouse(render::Viewport*, QWidget* owner, std::function<bool()> allowed = {});
    ~SpaceMouse() override;
    QWidget* createPage(QWidget* parent);
    bool active() const { return m_active; }
    bool enabled() const { return m_enabled; }
    bool nativeReady() const { return m_nativeReady; }
    QString nativeStatus() const { return m_nativeStatus; }
    void cancel();
    void reload();
protected:
    bool eventFilter(QObject*, QEvent*) override;
private:
    bool eligible() const;
    bool viewReceiver(QObject*) const;
    void begin();
    void trigger(bool down, bool native = false);
    void tick();
    void nativeTick();
    void nativeOutput();
    render::Viewport* m_viewport;
    QWidget* m_owner;
    std::function<bool()> m_allowed;
    QPointer<render::ViewWindow> m_view;
    QTimer m_timer, m_nativeTimer;
    QElapsedTimer m_elapsed, m_nativeRetry;
    QProcess m_worker;
    QTemporaryDir m_workerDir;
    QByteArray m_output;
    QString m_nativeStatus;
    int m_nativeButton = -1;
    bool m_nativeReady = false, m_nativeHeld = false, m_nativeOwned = false;
    bool m_enabled = false, m_active = false, m_toggle = false, m_native = false;
    bool m_triggerHeld = false, m_keyboard = false, m_wheelZoom = true;
    Qt::MouseButton m_button = Qt::ForwardButton;
    int m_triggerKey = Qt::Key_I;
    Qt::KeyboardModifiers m_triggerMods;
    std::array<int, 6> m_keys{Qt::Key_W, Qt::Key_S, Qt::Key_A, Qt::Key_D, Qt::Key_Shift, Qt::Key_Control};
    QSet<int> m_down;
    QPoint m_anchor, m_restore;
    QCursor m_previousCursor;
    QPointF m_mouse;
    double m_wheel = 0, m_speed = .3;
    Motion m_motion;
};
}
