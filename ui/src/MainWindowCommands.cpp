#include "cc/ui/MainWindow.h"
#include "cc/ui/Timeline.h"
#include <QCursor>
#include <cmath>
#include "cc/ui/Browser.h"
#include "cc/ui/Canvas.h"
#include "cc/ui/FeatureDialog.h"
#include "cc/ui/JointJog.h"
#include "cc/ui/KeyBindings.h"
#include "cc/ui/MarkingMenu.h"
#include "cc/ui/SketchEditor.h"
#include "cc/ui/ViewTools.h"
#include "cc/ui/Theme.h"
#include "cc/render/Viewport.h"
#include "cc/doc/Measure.h"
#include "cc/doc/Project.h"
#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QKeyEvent>
#include <QListWidget>
#include <QMenu>
#include <QPointer>
#include <QRegularExpression>
#include <QSettings>
#include <QThreadPool>
#include <QTimer>
#include <algorithm>
#include <cstring>
#include <tuple>

namespace cc::ui {
using Tool = SketchEditor::Tool;

QAction* MainWindow::commandId(const char* id, const QString& text, const QString& icon, std::function<void()> run,
                               const QKeySequence& key, const QString& tip)
{
    auto* action = command(text, icon, std::move(run), key, tip);
    action->setObjectName(QString::fromLatin1(id));
    return action;
}

QAction* MainWindow::sketchToolId(const char* id, const QString& text, const QString& icon, int tool, const QKeySequence& key)
{
    auto* action = sketchTool(text, icon, tool, key);
    action->setObjectName(QString::fromLatin1(id));
    return action;
}

QAction* MainWindow::command(const QString& text, const QString& icon, std::function<void()> run, const QKeySequence& key,
                             const QString& tip)
{
    auto* a = new QAction(theme::icon(icon), text, this);
    // A stable id (pins, shortcuts): the command's name.
    QString id = text.toLower();
    id.replace(QRegularExpression("[^a-z0-9]+"), "_");
    a->setObjectName(id);
    a->setProperty("defaultShortcut", key.toString(QKeySequence::PortableText));
    if (!key.isEmpty())
        a->setShortcut(key);
    // Shortcuts work wherever the focus is (the canvas is a native window), set later ones too.
    a->setShortcutContext(Qt::WidgetWithChildrenShortcut);
    addAction(a);
    if (!tip.isEmpty())
        a->setStatusTip(tip);
    if (!run) {
        // Fusion's command, to come: it looks like the others, and says so when used.
        a->setProperty("pending", true);
        run = [this, text] { showStatus(tr("%1 is coming in a later phase").arg(text), 4000); };
    }
    connect(a, &QAction::triggered, this, std::move(run));
    // What Repeat runs. (Its own receiver: a command that becomes real drops the ones on this.)
    connect(a, &QAction::triggered, m_commandLog, [this, a] {
        const std::string name = a->objectName().toStdString();
        const bool sketch = std::find(m_sketchActions.begin(), m_sketchActions.end(), a) != m_sketchActions.end();
        if (name != "select" && name != "construction" && name != "midline" &&
            (sketch || featureSpec(name) || name == "create_sketch" || name == "measure"))
            m_lastCommand = a;
    });
    return a;
}

void MainWindow::setShortcut(const QString& id, const QKeySequence& key)
{
    for (QAction* a : findChildren<QAction*>(id))
        a->setShortcuts(key.isEmpty() ? QList<QKeySequence>{} : QList<QKeySequence>{key});
    if (m_sketch && m_construction && id == m_construction->objectName())
        m_sketch->setConstructionKey(key);
    if (m_sketch && m_centerline && id == m_centerline->objectName())
        m_sketch->setCenterlineKey(key);
    if (m_sketch) {   // sketch mode: its keys taken again (this one may be one of them)
        parkShortcuts(false);
        parkShortcuts(true);
    }
}

void MainWindow::parkShortcuts(bool sketchMode)
{
    const auto actions = findChildren<QAction*>();
    for (auto* a : actions) {
        if (a->property("parkedShortcuts").isValid()) {
            QList<QKeySequence> restored;
            for (const auto& text : a->property("parkedShortcuts").toStringList())
                restored << QKeySequence(text, QKeySequence::PortableText);
            // Edits made while sketching supersede whatever was parked before.
            if (m_keybindings)
                if (const auto* e = m_keybindings->entry(a->objectName())) restored = e->keys;
            a->setShortcuts(restored);
            a->setProperty("parkedShortcuts", QVariant());
            a->setProperty("parkedShortcut", QVariant());
        }
    }
    if (!sketchMode) return;
    QList<QKeySequence> keys;
    for (auto* a : m_sketchActions)
        for (const auto& key : a->shortcuts()) if (!key.isEmpty()) keys << key;
    for (auto* a : actions) {
        if (std::find(m_sketchActions.begin(), m_sketchActions.end(), a) != m_sketchActions.end()) continue;
        QList<QKeySequence> remaining;
        for (const auto& key : a->shortcuts()) if (!keys.contains(key)) remaining << key;
        if (remaining != a->shortcuts()) {
            QStringList saved;
            for (const auto& key : a->shortcuts()) saved << key.toString(QKeySequence::PortableText);
            a->setProperty("parkedShortcuts", saved);
            a->setProperty("parkedShortcut", a->shortcut().toString(QKeySequence::PortableText));
            a->setShortcuts(remaining);
        }
    }
    if (m_sketch) m_sketch->setCommandKeys(keys);
}

Qt::KeyboardModifier MainWindow::arcModifier() const
{
    const QString m = QSettings().value("sketch/arcModifier", "ctrl").toString();
    return m == "shift" ? Qt::ShiftModifier : m == "alt" ? Qt::AltModifier : m == "none" ? Qt::NoModifier
                                                                                         : Qt::ControlModifier;
}

void MainWindow::applyShortcuts()
{
    KeyBindings::Host host;
    host.view = m_viewport->view();
    host.sketch = [this] { return bool(m_sketch); };
    host.canvasTyping = [this] { return m_sketch && m_sketch->typingValue(); };
    host.inputAllowed = [this](QEvent* e) { return !m_scriptBusy || !cc::render::ViewWindow::userInput(e); };
    host.status = [this](const QString& s) { showStatus(s, 5000); };
    host.openEditor = [this] { showShortcuts(); };
    host.changed = [this] {
        parkShortcuts(bool(m_sketch));
        if (m_sketch) {
            m_sketch->setConstructionKey(m_construction->shortcut());
            m_sketch->setCenterlineKey(m_centerline->shortcut());
            m_sketch->setArcModifier(arcModifier());
        }
    };
    m_keybindings = new KeyBindings(this, std::move(host));
    for (const auto& item : std::vector<std::tuple<QString, QString, QList<QKeySequence>>>{
             {"cancel", tr("Cancel / back out of current activity"), {QKeySequence(Qt::Key_Escape)}},
             {"confirm", tr("Confirm / finish current activity"), {QKeySequence(Qt::Key_Return), QKeySequence(Qt::Key_Enter)}},
             {"next_pick", tr("Next selection field / next drawing value"), {QKeySequence(Qt::Key_Tab)}},
             {"previous_pick", tr("Previous selection field / drawing value"), {QKeySequence(Qt::SHIFT | Qt::Key_Tab)}}}) {
        KeyBindings::Entry e;
        e.id = "activity/" + std::get<0>(item); e.label = std::get<1>(item); e.defaults = std::get<2>(item);
        e.category = tr("Activities"); e.context = "global"; e.nativeDefault = true;
        const auto canonical = e.defaults.front()[0];
        e.run = [this, canonical](const QString&) {
            if (canonical.key() == Qt::Key_Escape && m_cancelPick && m_cancelPick->isEnabled()) {
                m_cancelPick->trigger();
                return;
            }
            if (canonical.key() == Qt::Key_Return && m_tool) {
                for (auto* panel : findChildren<CommandPanel*>())
                    if (panel->isVisible()) {
                        emit panel->accepted();
                        return;
                    }
            }
            QKeyEvent press(QEvent::KeyPress, canonical.key(), canonical.keyboardModifiers());
            QCoreApplication::sendEvent(m_viewport->view(), &press);
        };
        m_keybindings->add(std::move(e));
    }
    connect(m_keybindings, &KeyBindings::bindingsChanged, this, [this] {
        if (m_sketch) m_sketch->setArcModifier(arcModifier());
    });
    for (auto* a : findChildren<QAction*>()) {
        const bool sketch = std::find(m_sketchActions.begin(), m_sketchActions.end(), a) != m_sketchActions.end();
        a->setProperty("keybindContext", sketch ? "sketch" : "global");
        m_keybindings->addAction(a, sketch ? tr("Sketch commands") : tr("Commands"), sketch ? "sketch" : "global");
        if (const auto* spec = featureSpec(a->objectName().toStdString())) {
            const QString scope = "tool/" + KeyBindings::slug(spec->title);
            m_keybindings->seedControl(scope, spec->title, "command:ok", tr("OK"), "button");
            m_keybindings->seedControl(scope, spec->title, "command:cancel", tr("Cancel"), "button");
            for (const auto& f : spec->fields) {
                if (f.kind == FieldSpec::Table) {
                    const QString name = "command:" + QString::fromStdString(f.key);
                    for (const auto& action : std::vector<std::pair<QString, QString>>{
                             {"add", tr("Add row")}, {"remove", tr("Remove row")},
                             {"paste", tr("Paste table")}, {"import", tr("Import table")}})
                        m_keybindings->seedControl(scope, spec->title, name + "_" + action.first,
                                                  f.label + ": " + action.second, "button");
                    continue;
                }
                QString name = f.label.toLower(); name.replace(QRegularExpression("[^a-z0-9]+"), "_");
                QStringList choices;
                for (const auto& choice : f.choices) choices << choice.first;
                const QString kind = f.kind == FieldSpec::Select ? "button" : f.kind == FieldSpec::Check ? "check" :
                                     f.kind == FieldSpec::Choice ? "choice" : f.kind == FieldSpec::Count ? "count" : "value";
                m_keybindings->seedControl(scope, spec->title, "command:" + name, f.label, kind, choices);
                if (f.kind == FieldSpec::Select)
                    m_keybindings->seedControl(scope, spec->title, "command:" + name + ":clear", tr("Clear %1").arg(f.label), "button");
                if (f.pathGroups)
                    m_keybindings->seedControl(scope, spec->title, "command:group_" + QString::fromStdString(f.key),
                                              tr("Group %1").arg(f.label), "choice");
            }
        }
    }
    m_keybindings->addMenuProvider("browser", tr("Browser menu"), [this] { m_browser->selectedContextMenu(); },
                                  [this] { return !m_browser->selectedKeys().empty(); });
    m_keybindings->addMenuProvider("timeline", tr("Timeline menu"), [this] { m_timeline->selectedContextMenu(); },
                                  [this] { return m_timeline->hasSelection(); });
    m_keybindings->addMenuProvider("view", tr("3D view menu"), [this] {
        const QPoint global = QCursor::pos();
        showMarkingMenu(global, m_viewport->view()->mapFromGlobal(global));
    }, [this] { return bool(m_doc); });
    for (const QString& scope : {QStringLiteral("browser"), QStringLiteral("timeline"), QStringLiteral("view")})
        m_keybindings->seedMenu(scope, scope == "browser" ? tr("Browser menu") : scope == "timeline" ? tr("Timeline menu") : tr("3D view menu"),
                               {tr("Lock"), tr("Unlock"), tr("Rename"), tr("Delete"), tr("Edit Sketch"), tr("Edit Feature")});
    m_keybindings->seedMenu("view", tr("3D view menu"), {tr("Repeat"), tr("OK"), tr("Cancel"), tr("Close"), tr("Hide Body"), tr("Hide Sketch"), tr("Select Other..."), tr("Replace Component...")});
    m_keybindings->discover();
    for (const QString& kind : {QStringLiteral("orbit"), QStringLiteral("pan"), QStringLiteral("zoom")})
        for (const QString& direction : kind == "zoom" ? QStringList{"in", "out"} : QStringList{"left", "right", "up", "down"}) {
            KeyBindings::Entry e;
            e.id = "view/" + kind + "/" + direction;
            e.label = (kind == "orbit" ? tr("Orbit %1") : kind == "pan" ? tr("Pan %1") : tr("Zoom %1")).arg(direction);
            e.category = tr("Navigation"); e.context = "global"; e.takesValue = true;
            e.run = [this, kind, direction](const QString& value) {
                bool ok = false; double amount = value.toDouble(&ok);
                if (value.isEmpty()) { amount = kind == "zoom" ? 1 : 30; ok = true; }
                if (!ok || !std::isfinite(amount) || amount <= 0) { showStatus(tr("Use a positive number: pixels for orbit/pan, wheel steps for zoom."), 5000); return; }
                auto goal = m_viewport->viewGoal();
                const QPointF center(goal.viewport().width() / 2., goal.viewport().height() / 2.);
                const QPointF delta(direction == "left" ? -amount : direction == "right" ? amount : 0,
                                    direction == "up" ? -amount : direction == "down" ? amount : 0);
                if (kind == "orbit") goal.orbit(delta);
                else if (kind == "pan") goal.pan(center, center + delta);
                else goal.zoomAt(center, float(direction == "in" ? amount : -amount));
                m_viewport->flyTo(goal);
            };
            m_keybindings->add(std::move(e));
        }
}

void MainWindow::showShortcuts()
{
    showPreferences(QStringLiteral("Keybindings"));
}

QAction* MainWindow::sketchTool(const QString& text, const QString& icon, int tool, const QKeySequence& key)
{
    QAction* a = command(text, icon, [this, tool] {
        if (m_sketch)
            m_sketch->setTool(Tool(tool));
    }, key);
    a->setCheckable(true);
    m_sketchTools->addAction(a);
    m_sketchActions.push_back(a);
    a->setEnabled(false);
    return a;
}

cc::doc::Json MainWindow::op(const char* name, const cc::doc::Json& args)
{
    if (!m_doc)
        return nullptr;
    try {
        return m_doc->apply(name, args);
    } catch (const cc::doc::OpError& e) {
        showStatus(QString::fromUtf8(e.what()), 8000);
    }
    return nullptr;
}

} // namespace cc::ui
