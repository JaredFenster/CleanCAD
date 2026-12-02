#include "cc/ui/SpaceMouse.h"
#include "cc/render/Viewport.h"
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QCursor>
#include <QDoubleSpinBox>
#include <QFile>
#include <QFormLayout>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QKeyEvent>
#include <QKeySequenceEdit>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QTextEdit>
#include <QAbstractSpinBox>
#include <QSettings>
#include <QStandardPaths>
#include <QWheelEvent>
#include <QVBoxLayout>
#include <cmath>

namespace cc::ui {
namespace {
const char* names[] = {"pan_up", "pan_down", "pan_left", "pan_right", "zoom_in", "zoom_out"};
int qtKey(int vk) {
    if (vk == 16) return Qt::Key_Shift;
    if (vk == 17) return Qt::Key_Control;
    if (vk == 18) return Qt::Key_Alt;
    if (vk == 32) return Qt::Key_Space;
    if (vk >= 112 && vk <= 135) return Qt::Key_F1 + vk - 112;
    return (vk >= 48 && vk <= 90) ? vk : 0;
}
bool typing() {
    auto* w = QApplication::focusWidget();
    return qobject_cast<QLineEdit*>(w) || qobject_cast<QTextEdit*>(w) ||
           qobject_cast<QPlainTextEdit*>(w) || qobject_cast<QAbstractSpinBox*>(w) ||
           (qobject_cast<QComboBox*>(w) && static_cast<QComboBox*>(w)->isEditable());
}
void importSettings() {
    QSettings s;
    if (s.contains("spacemouse/enabled")) return;
    // Import once; subsequent CleanCAD changes never alter the Fusion controller's config.
    QFile f(qEnvironmentVariable("APPDATA") + "/SpaceMouseWASD/config.json");
    if (qEnvironmentVariableIsEmpty("APPDATA") || !f.open(QIODevice::ReadOnly)) return;
    const auto config = QJsonDocument::fromJson(f.readAll()).object();
    if (config.isEmpty()) return;
    s.setValue("spacemouse/enabled", true);
    s.setValue("spacemouse/native", config.value("native_logitech_button").toBool());
    s.setValue("spacemouse/speed", config.value("speed").toDouble(.3));
    s.setValue("spacemouse/button", config.value("fly_button").toInt(2));
    s.setValue("spacemouse/toggle", config.value("activation_mode").toString() == "toggle");
    s.setValue("spacemouse/keyboard", config.value("trigger_type").toString() == "combo");
    s.setValue("spacemouse/wheelZoom", config.value("scroll_mode").toString() == "zoom");
    const auto binds = config.value("binds_win").toObject();
    for (auto name : names) if (int key = qtKey(binds.value(name).toInt()))
        s.setValue(QString("spacemouse/") + name, key);
    const auto combo = config.value("combo_win").toObject();
    if (int key = qtKey(combo.value("code").toInt())) s.setValue("spacemouse/triggerKey", key);
    int mods = 0;
    for (const auto v : combo.value("mods").toArray()) {
        if (v.toInt() == 16) mods |= Qt::ShiftModifier;
        if (v.toInt() == 17) mods |= Qt::ControlModifier;
        if (v.toInt() == 18) mods |= Qt::AltModifier;
    }
    s.setValue("spacemouse/triggerMods", mods);
}
}

void SpaceMouse::Motion::step(render::Camera& c, QVector3D input, QPointF mouse, double wheel,
                               double speed, double dt) {
    if (!std::isfinite(dt) || dt <= 0 || !std::isfinite(speed)) return;
    dt = std::min(dt, .05); // no jump after a blocked event loop
    speed = std::clamp(speed, .15, 5.);
    const float alpha = float(1 - std::exp(-dt / .12));
    velocity += (input - velocity) * alpha;
    orbitVelocity += (mouse / dt - orbitVelocity) * (1 - std::exp(-dt / .06));
    wheelVelocity += wheel * .7 / .15;
    const QPointF center(c.viewport().width() * .5, c.viewport().height() * .5);
    // Match the Fusion add-in's .005 radians/pixel; Camera::orbit uses .35 degrees/pixel.
    c.orbit(orbitVelocity * (dt * speed * .8185111359));
    const double pixels = c.viewport().height() * 1.4 * speed * dt;
    c.pan(center, center + QPointF(-velocity.x() * pixels, velocity.y() * pixels));
    // Camera::zoomAt uses pow(.85, steps). Wheel impulses integrate independently of frame rate.
    const double wheelIntegral = wheelVelocity * .15 * (1 - std::exp(-dt / .15));
    wheelVelocity *= std::exp(-dt / .15);
    c.zoomAt(center, float((velocity.z() * 1.6 * dt + wheelIntegral) * speed / -std::log(.85)));
}

SpaceMouse::SpaceMouse(render::Viewport* viewport, QWidget* owner, std::function<bool()> allowed)
    : QObject(owner), m_viewport(viewport), m_owner(owner), m_allowed(std::move(allowed)) {
    setObjectName("spacemouse");
    importSettings();
    reload();
    qApp->installEventFilter(this);
    m_timer.setTimerType(Qt::PreciseTimer);
    m_timer.setInterval(11);
    connect(&m_timer, &QTimer::timeout, this, [this] { tick(); });
    connect(&m_nativeTimer, &QTimer::timeout, this, [this] { nativeTick(); });
    connect(&m_worker, &QProcess::readyReadStandardOutput, this, [this] { nativeOutput(); });
    connect(&m_worker, &QProcess::errorOccurred, this, [this] {
        m_nativeStatus = "Logitech reader: " + m_worker.errorString(); m_nativeReady = false; cancel();
    });
    connect(&m_worker, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), this, [this] {
        m_nativeReady = false; m_nativeButton = -1;
        m_nativeStatus = "Logitech reader stopped; reconnecting…"; cancel();
    });
    connect(viewport, &render::Viewport::activeViewChanged, this, [this] { cancel(); });
    m_nativeTimer.start(200);
}
SpaceMouse::~SpaceMouse() {
    cancel();
    m_nativeTimer.stop();
    if (m_worker.state() != QProcess::NotRunning) {
        m_worker.closeWriteChannel();
        if (!m_worker.waitForFinished(3500)) { m_worker.kill(); m_worker.waitForFinished(1000); }
    }
}
void SpaceMouse::reload() {
    cancel();
    QSettings s;
    m_enabled = s.value("spacemouse/enabled", false).toBool();
    m_native = s.value("spacemouse/native", false).toBool();
    m_toggle = s.value("spacemouse/toggle", false).toBool();
    m_keyboard = s.value("spacemouse/keyboard", false).toBool();
    m_wheelZoom = s.value("spacemouse/wheelZoom", true).toBool();
    m_speed = std::clamp(s.value("spacemouse/speed", .3).toDouble(), .15, 5.);
    m_button = s.value("spacemouse/button", 2).toInt() == 1 ? Qt::BackButton : Qt::ForwardButton;
    m_triggerKey = s.value("spacemouse/triggerKey", int(Qt::Key_I)).toInt();
    m_triggerMods = Qt::KeyboardModifiers(s.value("spacemouse/triggerMods", 0).toInt());
    const std::array<int, 6> defaults{Qt::Key_W, Qt::Key_S, Qt::Key_A, Qt::Key_D, Qt::Key_Shift, Qt::Key_Control};
    for (size_t i = 0; i < m_keys.size(); ++i)
        m_keys[i] = s.value(QString("spacemouse/") + names[i], defaults[i]).toInt();
    m_nativeButton = -1;
}
bool SpaceMouse::viewReceiver(QObject* receiver) const {
    for (int i = 0; i < 4; ++i) if (auto* v = m_viewport->pane(i)) if (receiver == v) return true;
    auto* w = qobject_cast<QWidget*>(receiver);
    return w && w->objectName().startsWith("viewpane:") && m_viewport->isAncestorOf(w);
}
bool SpaceMouse::eligible() const {
    if (!m_enabled || qApp->property("numpadJointActive").toBool() || !m_owner->isActiveWindow() || QApplication::activeModalWidget() ||
        QApplication::activePopupWidget() || typing() || (m_allowed && !m_allowed())) return false;
    return true;
}
void SpaceMouse::begin() {
    if (!eligible() || m_active) return;
    const QPoint local = m_viewport->mapFromGlobal(QCursor::pos());
    int slot = -1;
    for (int i = 0; i < 4; ++i) if (m_viewport->pane(i) && m_viewport->paneRect(i).contains(local)) slot = i;
    if (slot < 0) return;
    // Floating panels over the viewport are not navigation surfaces.
    if (auto* under = QApplication::widgetAt(QCursor::pos()); under && under != m_viewport &&
        !under->objectName().startsWith("viewpane:")) return;
    m_viewport->activatePane(slot);
    m_view = m_viewport->view();
    m_view->stopFlight();
    m_restore = QCursor::pos();
    m_anchor = m_view->mapToGlobal(QPoint(m_view->width() / 2, m_view->height() / 2));
    m_view->requestActivate();
    m_previousCursor = m_view->cursor();
    m_view->setCursor(Qt::BlankCursor);
    m_view->setMouseGrabEnabled(true);
    m_active = true;
    qApp->setProperty("spaceMouseActive", true);
    m_down.clear(); m_mouse = {}; m_wheel = 0; m_motion.clear();
    QCursor::setPos(m_anchor);
    m_elapsed.start(); m_timer.start();
}
void SpaceMouse::cancel() {
    m_triggerHeld = false;
    if (!m_active) return;
    m_active = false;
    m_timer.stop();
    m_down.clear(); m_mouse = {}; m_wheel = 0; m_motion.clear();
    qApp->setProperty("spaceMouseActive", false);
    if (m_view) { m_view->setMouseGrabEnabled(false); m_view->setCursor(m_previousCursor); m_view->refreshCursor(); }
    QCursor::setPos(m_restore);
    m_view = nullptr;
}
void SpaceMouse::trigger(bool down, bool native) {
    if (down) {
        if (m_triggerHeld) return;
        m_triggerHeld = true;
        if (m_active && m_toggle) cancel();
        else if (!m_active) begin();
        if (native) m_nativeOwned = m_active;
    } else {
        m_triggerHeld = false;
        if (!m_toggle) cancel();
        if (native && !m_active) m_nativeOwned = false;
    }
}
bool SpaceMouse::eventFilter(QObject* receiver, QEvent* event) {
    const auto type = event->type();
    if (type == QEvent::ApplicationDeactivate ||
        (m_active && (type == QEvent::FocusOut && receiver == m_view)) ||
        (type == QEvent::Hide && receiver == m_owner)) cancel();
    if (!m_enabled) return false;
    if (m_active && !eligible()) cancel();
    if (type == QEvent::MouseButtonPress || type == QEvent::MouseButtonRelease) {
        auto* e = static_cast<QMouseEvent*>(event);
        if (!m_keyboard && e->button() == m_button && (m_active || viewReceiver(receiver))) {
            // An ordinary press that began before HID was ready must still receive its release.
            if (!(m_native && m_nativeReady && (!m_active || m_nativeOwned)))
                trigger(type == QEvent::MouseButtonPress);
            e->accept(); return true;
        }
        if (m_active) { e->accept(); return true; }
    }
    if (type == QEvent::ShortcutOverride || type == QEvent::KeyPress || type == QEvent::KeyRelease) {
        auto* e = static_cast<QKeyEvent*>(event);
        const bool activation = m_keyboard && e->key() == m_triggerKey &&
            (type == QEvent::KeyRelease || (e->modifiers() & ~Qt::KeypadModifier) == m_triggerMods);
        if (activation && (m_active || (viewReceiver(receiver) && eligible()))) {
            if (type != QEvent::ShortcutOverride && !e->isAutoRepeat()) trigger(type == QEvent::KeyPress);
            e->accept(); return true;
        }
        if (m_active) {
            if (type != QEvent::ShortcutOverride && !e->isAutoRepeat()) {
                if (e->key() == Qt::Key_Escape) cancel();
                else if (type == QEvent::KeyPress) m_down.insert(e->key());
                else m_down.remove(e->key());
            }
            e->accept(); return true;
        }
    }
    if (m_active && type == QEvent::MouseMove) {
        auto* e = static_cast<QMouseEvent*>(event);
        const auto delta = e->globalPosition() - m_anchor;
        if (!delta.isNull()) { m_mouse += delta; QCursor::setPos(m_anchor); }
        e->accept(); return true;
    }
    if (m_active && type == QEvent::Wheel) {
        auto* e = static_cast<QWheelEvent*>(event);
        const double steps = e->angleDelta().y() / 120.;
        if (m_wheelZoom) m_wheel += steps;
        else { m_speed = std::clamp(m_speed * std::pow(1.15, steps), .15, 5.); QSettings().setValue("spacemouse/speed", m_speed); }
        e->accept(); return true;
    }
    return false;
}
void SpaceMouse::tick() {
    if (!m_active || !m_view || !eligible()) { cancel(); return; }
    const double dt = m_elapsed.nsecsElapsed() / 1.e9; m_elapsed.restart();
    const auto key = [this](int i) { return m_down.contains(m_keys[i]) ? 1.f : 0.f; };
    m_motion.step(m_view->camera(), {key(3)-key(2), key(0)-key(1), key(4)-key(5)}, m_mouse, m_wheel, m_speed, dt);
    m_mouse = {}; m_wheel = 0;
    m_view->sceneChanged();
}

void SpaceMouse::nativeTick() {
#ifdef Q_OS_WIN
    if (QGuiApplication::platformName() == "offscreen" || qEnvironmentVariableIsSet("CLEANCAD_DISABLE_NATIVE_INPUT")) return;
    const bool wanted = m_enabled && m_native && !m_keyboard;
    if (wanted && m_worker.state() == QProcess::NotRunning && m_workerDir.isValid() &&
        (!m_nativeRetry.isValid() || m_nativeRetry.elapsed() > 5000)) {
        m_nativeRetry.start();
        for (const char* name : {"logitech_native.py", "logitech_worker.py"}) {
            const auto path = m_workerDir.filePath(name);
            if (!QFile::exists(path)) {
                QFile::copy(QString(":/spacemouse/") + name, path);
                QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner);
            }
        }
        QString python = QCoreApplication::applicationDirPath() + "/python/python.exe";
        const QString overrideHome = qEnvironmentVariable("CLEANCAD_PYTHONHOME");
        if (!overrideHome.isEmpty() && QFile::exists(overrideHome + "/python.exe")) python = overrideHome + "/python.exe";
        if (!QFile::exists(python)) python = QStringLiteral(CC_INPUT_PYTHON);
        m_worker.setProgram(python);
        m_worker.setArguments({"-E", "-u", m_workerDir.filePath("logitech_worker.py")});
        m_worker.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments* a) {
            a->flags |= 0x08000000; // CREATE_NO_WINDOW
        });
        m_nativeButton = -1;
        m_worker.start();
    }
    // Return the physical button to Options+ whenever CleanCAD isn't the foreground app.
    const int button = wanted && eligible() ? (m_button == Qt::BackButton ? 1 : 2) : 0;
    if (m_worker.state() == QProcess::Running && button != m_nativeButton) {
        m_nativeButton = button;
        m_nativeReady = false;
        m_worker.write(QJsonDocument(QJsonObject{{"button", button}}).toJson(QJsonDocument::Compact) + '\n');
        if (!button) cancel();
    }
#endif
}
void SpaceMouse::nativeOutput() {
    m_output += m_worker.readAllStandardOutput();
    while (m_output.contains('\n')) {
        const int end = m_output.indexOf('\n');
        const auto o = QJsonDocument::fromJson(m_output.left(end)).object();
        m_output.remove(0, end + 1);
        if (o.contains("ready")) {
            m_nativeReady = o.value("ready").toBool();
            m_nativeStatus = o.value("status").toString();
            if (!o.value("error").toString().isEmpty()) m_nativeStatus += ": " + o.value("error").toString();
        }
        if (o.contains("button")) {
            if (o.value("reset").toBool()) {
                if (m_nativeOwned) cancel();
                m_nativeHeld = m_nativeOwned = false;
            } else if (o.value("button").toInt() == m_nativeButton) {
                m_nativeHeld = o.value("down").toBool();
                if (m_nativeHeld && m_active && !m_nativeOwned) {
                    m_nativeOwned = true; m_triggerHeld = true; // adopt an earlier Windows press
                } else trigger(m_nativeHeld, true);
            }
        }
    }
}
QWidget* SpaceMouse::createPage(QWidget* parent) {
    auto* page = new QWidget(parent);
    page->setObjectName("preferences:spacemouse");
    auto* layout = new QVBoxLayout(page);
    auto* intro = new QLabel(tr("SpaceMouse WASD — hold the forward side button over the model to navigate. Move the mouse to orbit, W/A/S/D to pan, Shift/Ctrl to zoom. Escape releases navigation. No separate SpaceMouse controller is needed."), page);
    intro->setWordWrap(true); layout->addWidget(intro);
    auto* form = new QFormLayout;
    layout->addLayout(form);
    const auto check = [this, page, form](const char* key, const QString& label, bool value) {
        auto* box = new QCheckBox(page); box->setObjectName(QString("spacemouse:") + key); box->setChecked(value);
        form->addRow(label, box);
        connect(box, &QCheckBox::toggled, this, [this, key](bool on) { QSettings().setValue(QString("spacemouse/") + key, on); reload(); });
        return box;
    };
    check("enabled", tr("Enable SpaceMouse WASD"), m_enabled);
    check("toggle", tr("Toggle instead of hold"), m_toggle);
    check("keyboard", tr("Use a keyboard shortcut as the trigger"), m_keyboard);
    auto* buttons = new QComboBox(page); buttons->setObjectName("spacemouse:button");
    buttons->addItems({tr("Back side button"), tr("Forward side button")});
    buttons->setCurrentIndex(m_button == Qt::BackButton ? 0 : 1); form->addRow(tr("Mouse trigger"), buttons);
    connect(buttons, &QComboBox::currentIndexChanged, this, [this](int i) { QSettings().setValue("spacemouse/button", i+1); reload(); });
    auto* triggerEdit = new QKeySequenceEdit(QKeySequence(QKeyCombination(m_triggerMods, Qt::Key(m_triggerKey))), page);
    triggerEdit->setMaximumSequenceLength(1); triggerEdit->setObjectName("spacemouse:trigger");
    form->addRow(tr("Keyboard trigger"), triggerEdit);
    connect(triggerEdit, &QKeySequenceEdit::editingFinished, this, [this, triggerEdit] {
        const auto seq = triggerEdit->keySequence(); if (seq.isEmpty()) return;
        QSettings s; s.setValue("spacemouse/triggerKey", int(seq[0].key()));
        s.setValue("spacemouse/triggerMods", int(seq[0].keyboardModifiers())); reload();
    });
    auto* native = check("native", tr("Read Logitech M650 physical side button directly"), m_native);
#ifndef Q_OS_WIN
    native->setEnabled(false);
#else
    Q_UNUSED(native);
#endif
    auto* status = new QLabel(page); status->setObjectName("spacemouse:status"); status->setWordWrap(true);
    auto* refresh = new QTimer(status);
    connect(refresh, &QTimer::timeout, status, [this, status] { status->setText(m_nativeStatus); }); refresh->start(500);
    form->addRow(tr("Logitech status"), status);
    check("wheelZoom", tr("Wheel zooms (off: wheel adjusts speed)"), m_wheelZoom);
    auto* speed = new QDoubleSpinBox(page); speed->setObjectName("spacemouse:speed");
    speed->setRange(.15, 5); speed->setSingleStep(.05); speed->setValue(m_speed); form->addRow(tr("Speed"), speed);
    connect(speed, &QDoubleSpinBox::valueChanged, this, [this](double v) { QSettings().setValue("spacemouse/speed", v); reload(); });
    const QStringList labels{tr("Pan up"), tr("Pan down"), tr("Pan left"), tr("Pan right"), tr("Zoom in"), tr("Zoom out")};
    for (int i = 0; i < 6; ++i) {
        // Unlike QKeySequenceEdit, a combo can represent a bare Shift/Ctrl key.
        auto* key = new QComboBox(page); key->setObjectName(QString("spacemouse:") + names[i]);
        for (int k = Qt::Key_A; k <= Qt::Key_Z; ++k) key->addItem(QString(QChar(char16_t(k))), k);
        key->addItem(tr("Shift"), int(Qt::Key_Shift)); key->addItem(tr("Ctrl"), int(Qt::Key_Control));
        key->addItem(tr("Alt"), int(Qt::Key_Alt)); key->addItem(tr("Space"), int(Qt::Key_Space));
        if (key->findData(m_keys[i]) < 0) key->addItem(QKeySequence(m_keys[i]).toString(), m_keys[i]);
        key->setCurrentIndex(key->findData(m_keys[i])); form->addRow(labels[i], key);
        connect(key, &QComboBox::currentIndexChanged, this, [this, key, i] { QSettings().setValue(QString("spacemouse/") + names[i], key->currentData()); reload(); });
    }
    auto* note = new QLabel(tr("Your existing SpaceMouse settings are imported once. Close the old controller while using direct Logitech input so only one application owns its physical-button reports. Standard side buttons and Options+ keyboard remaps also work."), page);
    note->setWordWrap(true); layout->addWidget(note); layout->addStretch();
    return page;
}
} // namespace cc::ui
