#include "cc/ui/KeyBindings.h"
#include "cc/ui/MainWindow.h"
#include "KeyBindingAliases.h"

#include <QAbstractButton>
#include <QAbstractSpinBox>
#include <QAbstractItemView>
#include <QAbstractSlider>
#include <QPlainTextEdit>
#include <QTextEdit>
#include <QTreeView>
#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDoubleSpinBox>
#include <QJsonDocument>
#include <QKeyEvent>
#include <QKeySequenceEdit>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QRegularExpression>
#include <QSettings>
#include <QSpinBox>
#include <QScopedValueRollback>
#include <QTabBar>
#include <QToolButton>
#include <QWidget>
#include <algorithm>

namespace cc::ui {
namespace {
QList<KeyBindings*> registries;
QString clean(QString text) { return text.remove('&').section('\t', 0, 0).trimmed(); }
QList<QKeySequence> readKeys(const QJsonArray& array)
{
    QList<QKeySequence> keys;
    for (const auto& value : array) {
        const QKeySequence key(value.toString(), QKeySequence::PortableText);
        if (!key.isEmpty() && !keys.contains(key))
            keys.push_back(key);
    }
    return keys;
}
QJsonArray writeKeys(const QList<QKeySequence>& keys)
{
    QJsonArray out;
    for (const auto& key : keys)
        if (!key.isEmpty())
            out.append(key.toString(QKeySequence::PortableText));
    return out;
}
bool overlaps(const QKeySequence& a, const QKeySequence& b)
{
    return !a.isEmpty() && !b.isEmpty() &&
           (a.matches(b) != QKeySequence::NoMatch || b.matches(a) != QKeySequence::NoMatch);
}
QAction* currentAction(const KeyBindings::Entry& entry, bool sketch)
{
    // Several ribbon actions can share one saved binding. Prefer the sketch variant even when the solid action
    // remains enabled (solid commands such as Extrude can intentionally be started while editing a sketch).
    const bool useSketch = sketch && std::any_of(entry.actions.begin(), entry.actions.end(), [](const auto& a) {
        return a && a->parent() && a->property("keybindContext").toString() == "sketch";
    });
    for (const auto& a : entry.actions)
        if (a && a->parent() && (a->property("keybindContext").toString() == "sketch") == useSketch &&
            a->isEnabled() && a->isVisible())
            return a;
    return nullptr; // A disabled sketch variant must not fall through to a different solid operation.
}
bool choiceEnabled(QComboBox* combo, int index)
{
    return index >= 0 && index < combo->count() && (combo->model()->flags(combo->model()->index(index, combo->modelColumn(), combo->rootModelIndex())) & Qt::ItemIsEnabled);
}
void stepChoice(QWidget* widget, int by)
{
    if (auto* combo = qobject_cast<QComboBox*>(widget)) {
        const int n = combo->count();
        for (int step = 1; step <= n; ++step) {
            const int i = (combo->currentIndex() + n + by * step) % n;
            if (choiceEnabled(combo, i)) { combo->setCurrentIndex(i); return; }
        }
    } else if (auto* tabs = qobject_cast<QTabBar*>(widget)) {
        const int n = tabs->count();
        for (int step = 1; step <= n; ++step) {
            const int i = (tabs->currentIndex() + n + by * step) % n;
            if (tabs->isTabEnabled(i) && tabs->isTabVisible(i)) { tabs->setCurrentIndex(i); return; }
        }
    }
}
// Tool panels replace one another; sketch commands intentionally override a model command on the same key.
// Other panels may coexist, so their bindings must not silently become ambiguous.
bool sameScope(const QString& a, const QString& b)
{
    if (a == b)
        return true;
    if (a == "sketch" || b == "sketch" || a.startsWith("tool/") || b.startsWith("tool/"))
        return false;
    if (a.startsWith("window/") || b.startsWith("window/"))
        return false;
    if (a.startsWith("focus/") || b.startsWith("focus/")) return false;
    return true;
}
QString scopeOf(QWidget* widget, QWidget* main, QString* title)
{
    for (QWidget* p = widget; p && p != main; p = p->parentWidget()) {
        if (p->property("keybindScope").isValid()) {
            *title = p->property("keybindTitle").toString();
            return p->property("keybindScope").toString();
        }
        if (qobject_cast<QDialog*>(p)) {
            *title = clean(p->windowTitle());
            return "window/" + KeyBindings::slug(p->objectName().isEmpty() ? *title : p->objectName());
        }
    }
    QString name = widget->objectName().section(':', 0, 0);
    *title = name.isEmpty() ? QObject::tr("Window controls") : name;
    return "panel/" + (name.isEmpty() ? QStringLiteral("window") : name);
}
bool editorWidget(QWidget* widget)
{
    for (QWidget* p = widget; p; p = p->parentWidget())
        if (p->property("keybindEditor").toBool() || qobject_cast<QKeySequenceEdit*>(p))
            return true;
    return false;
}
}

KeyBindings::KeyBindings(QWidget* window, Host host) : QObject(window), m_window(window), m_host(std::move(host))
{
    registries.push_back(this);
    setObjectName("keybindings:registry");
    QSettings settings;
    m_overrides = QJsonDocument::fromJson(settings.value("keybindings/overrides").toByteArray()).object();
    settings.beginGroup("shortcuts");
    for (const auto& id : settings.allKeys())
        if (!m_overrides.contains(id)) {
            const QKeySequence key(settings.value(id).toString(), QKeySequence::PortableText);
            m_overrides[id] = QJsonObject{{"keys", key.isEmpty() ? QJsonArray{} : QJsonArray{key.toString(QKeySequence::PortableText)}}};
        }
    settings.endGroup();
    m_savedCatalog = QJsonDocument::fromJson(settings.value("keybindings/catalog").toByteArray()).array();
    for (qsizetype i = m_savedCatalog.size(); i-- > 0;)
        if (slug(m_savedCatalog[i].toObject()["label"].toString()).isEmpty()) m_savedCatalog.removeAt(i);
    m_discoverTimer.setSingleShot(true);
    connect(&m_discoverTimer, &QTimer::timeout, this, &KeyBindings::discover);
    m_saveTimer.setSingleShot(true);
    connect(&m_saveTimer, &QTimer::timeout, this, &KeyBindings::save);
    m_chordTimer.setSingleShot(true);
    m_chordTimer.setInterval(1500);
    connect(&m_chordTimer, &QTimer::timeout, this, [this] { clearChord(); });
    for (const auto& value : m_savedCatalog) {
        const auto c = value.toObject();
        if (c["menu"].toBool()) {
            seedMenu(c["scope"].toString(), c["title"].toString(), {c["label"].toString()});
            continue;
        }
        QStringList choices;
        for (const auto& choice : c["choices"].toArray())
            choices << choice.toString();
        seedControl(c["scope"].toString(), c["title"].toString(), c["object"].toString(),
                    c["label"].toString(), c["kind"].toString(), choices);
    }
    seedBuiltins();
    qApp->installEventFilter(this);
}

KeyBindings::~KeyBindings()
{
    save();
    registries.removeAll(this);
}

KeyBindings* KeyBindings::instance(QObject* owner) {
    auto* pane = owner ? MainWindow::paneForObject(owner) : MainWindow::currentPane();
    if (!pane) pane = MainWindow::currentPane();
    for (auto* registry : registries) if (registry->m_window == pane) return registry;
    return registries.size() == 1 ? registries.front() : nullptr;
}

QString KeyBindings::slug(QString text)
{
    text = clean(text).toLower();
    text.replace(QRegularExpression("[^a-z0-9]+"), "_");
    while (text.startsWith('_')) text.remove(0, 1);
    while (text.endsWith('_')) text.chop(1);
    return text;
}

const KeyBindings::Entry* KeyBindings::entry(const QString& id) const
{
    const auto it = m_entries.find(id);
    return it == m_entries.end() ? nullptr : &it->second;
}

void KeyBindings::add(Entry next)
{
    if (next.id.isEmpty())
        return;
    const auto old = m_entries.find(next.id);
    if (old != m_entries.end()) {
        next.keys = old->second.keys;
        next.argument = old->second.argument;
        if (next.actions.empty())
            next.actions = old->second.actions;
    } else {
        next.keys = next.defaults;
        if (m_overrides.contains(next.id)) {
            const auto binding = m_overrides[next.id].toObject();
            next.keys = readKeys(binding["keys"].toArray());
            next.argument = binding["value"].toString();
        }
    }
    const QString id = next.id;
    m_entries[id] = std::move(next);
    apply(m_entries[id]);
    if (old == m_entries.end())
        emit catalogChanged();
}

void KeyBindings::addAction(QAction* action, const QString& category, const QString& context)
{
    if (!action || action->objectName().isEmpty() || action->isSeparator() || action->menu() ||
        action->property("alias").toBool() || action->objectName().startsWith('_'))
        return;
    const QString id = action->objectName();
    Entry e;
    if (const auto* old = entry(id)) {
        e = *old;
        e.actions.erase(std::remove_if(e.actions.begin(), e.actions.end(), [](const auto& a) { return !a || !a->parent(); }), e.actions.end());
        if (std::any_of(e.actions.begin(), e.actions.end(), [action](const auto& p) { return p == action; }))
            return;
    }
    e.id = id;
    e.label = clean(action->text());
    e.category = category.isEmpty() ? tr("Commands") : category;
    const QString actionContext = context.isEmpty() ? QStringLiteral("global") : context;
    action->setProperty("keybindContext", actionContext);
    // One command can have both model and sketch ribbon actions (Move/Copy). Registering its sketch action must not
    // promote the model default to sketch priority: M belongs to Midline there. Keep the shared command's broad scope.
    if (!e.actions.empty() && ((e.context == "global" && actionContext == "sketch") ||
                              (e.context == "sketch" && actionContext == "global")))
        e.context = QStringLiteral("global");
    else
        e.context = actionContext;
    e.nativeDefault = id == "fit" || id == "home";
    if (e.actions.empty()) {
        if (action->property("defaultShortcuts").isValid()) {
            for (const auto& key : action->property("defaultShortcuts").toStringList())
                e.defaults << QKeySequence(key, QKeySequence::PortableText);
        } else if (action->property("defaultShortcut").isValid()) {
            const QKeySequence key(action->property("defaultShortcut").toString(), QKeySequence::PortableText);
            if (!key.isEmpty()) e.defaults << key;
        } else {
            e.defaults = action->shortcuts();
        }
    }
    e.actions.push_back(action);
    e.available = [this, id] {
        if (const auto* value = entry(id))
            return currentAction(*value, m_host.sketch && m_host.sketch()) != nullptr;
        return false;
    };
    e.run = [this, id](const QString&) {
        if (const auto* value = entry(id))
            if (auto* action = currentAction(*value, m_host.sketch && m_host.sketch())) action->trigger();
    };
    add(std::move(e));
}

void KeyBindings::apply(Entry& e)
{
    bool first = true;
    for (const auto& action : e.actions)
        if (action) {
            // Only one QAction owns a native shortcut. Aliases in other ribbon tabs share the binding.
            action->setShortcuts(first ? e.keys : QList<QKeySequence>{});
            action->setProperty("parkedShortcut", QVariant());
            first = false;
        }
}

QStringList KeyBindings::conflicts(const QString& id, const QList<QKeySequence>& keys) const
{
    QStringList out;
    const auto* target = entry(id);
    if (!target) return out;
    for (const auto& [other, e] : m_entries) {
        if (other == id || !sameScope(target->context, e.context)) continue;
        bool conflict = false;
        for (const auto& key : keys)
            for (const auto& used : e.keys)
                conflict = conflict || overlaps(key, used);
        if (conflict) out << other;
    }
    return out;
}

QString KeyBindings::assign(const QString& id, const QList<QKeySequence>& keys, const QString& argument, bool replace)
{
    auto it = m_entries.find(id);
    if (it == m_entries.end()) return tr("That action is not available.");
    if (keys.size() > 2) return tr("An action can have a primary and an alternate binding.");
    QList<QKeySequence> cleanKeys;
    for (const auto& key : keys) {
        if (key.isEmpty()) continue;
        for (int i = 0; i < key.count(); ++i)
            if (key[i].key() == Qt::Key_unknown) return tr("Invalid key sequence.");
        for (const auto& used : cleanKeys)
            if (overlaps(key, used)) return tr("The two bindings duplicate or start one another.");
        cleanKeys << key;
    }
    const QStringList clashes = conflicts(id, cleanKeys);
    if (!clashes.isEmpty() && !replace) return tr("This binding conflicts with %1.").arg(m_entries.at(clashes.front()).label);
    for (const auto& other : clashes) {
        auto& e = m_entries.at(other);
        e.keys.erase(std::remove_if(e.keys.begin(), e.keys.end(), [&](const auto& used) {
            return std::any_of(cleanKeys.begin(), cleanKeys.end(), [&](const auto& key) { return overlaps(key, used); });
        }), e.keys.end());
        m_overrides[other] = QJsonObject{{"keys", writeKeys(e.keys)}, {"value", e.argument}};
        apply(e);
    }
    auto& e = it->second;
    e.keys = cleanKeys;
    e.argument = argument;
    m_overrides[id] = QJsonObject{{"keys", writeKeys(e.keys)}, {"value", argument}};
    apply(e);
    clearChord();
    save();
    if (m_host.changed) m_host.changed();
    emit bindingsChanged();
    return {};
}

void KeyBindings::reset(const QString& id)
{
    for (auto& [key, e] : m_entries) {
        if (!id.isEmpty() && key != id) continue;
        e.keys = e.defaults;
        e.argument.clear();
        m_overrides.remove(key);
        apply(e);
    }
    if (id.isEmpty()) { m_overrides = {}; QSettings().remove("shortcuts"); }
    else QSettings().remove("shortcuts/" + id);
    clearChord();
    save();
    if (m_host.changed) m_host.changed();
    emit bindingsChanged();
}

void KeyBindings::save()
{
    for (auto* peer : registries) {
        if (peer == this || peer->m_overrides == m_overrides) continue;
        peer->m_overrides = m_overrides;
        for (auto& [id, e] : peer->m_entries) {
            e.keys = m_overrides.contains(id) ? readKeys(m_overrides[id].toObject()["keys"].toArray()) : e.defaults;
            e.argument = m_overrides[id].toObject()["value"].toString();
            peer->apply(e);
        }
        peer->clearChord();
        if (peer->m_host.changed) peer->m_host.changed();
        emit peer->bindingsChanged();
    }
    QSettings s;
    s.setValue("keybindings/overrides", QJsonDocument(m_overrides).toJson(QJsonDocument::Compact));
    s.setValue("keybindings/catalog", QJsonDocument(m_savedCatalog).toJson(QJsonDocument::Compact));
    s.sync();
}

QJsonObject KeyBindings::profile() const
{
    return {{"format", "cleancad-keybindings"}, {"version", 1}, {"bindings", m_overrides}};
}

QString KeyBindings::importProfile(const QJsonObject& data)
{
    if (data["format"] != "cleancad-keybindings" || data["version"].toInt() != 1 || !data["bindings"].isObject())
        return tr("This is not a CleanCAD keybindings profile (version 1).");
    const auto bindings = data["bindings"].toObject();
    // Validate the complete import before modifying anything. Unknown action IDs are retained for add-ins and controls
    // which are not present yet; they cannot execute code from the file.
    for (auto it = bindings.begin(); it != bindings.end(); ++it) {
        const auto row = it.value().toObject();
        if (it.key().isEmpty() || !it.value().isObject() || !row["keys"].isArray() || row["keys"].toArray().size() > 2 ||
            (row.contains("value") && !row["value"].isString()))
            return tr("Invalid binding for %1.").arg(it.key());
        for (const auto& value : row["keys"].toArray()) {
            const QKeySequence key(value.toString(), QKeySequence::PortableText);
            if (!value.isString() || value.toString().isEmpty() || key.isEmpty() || key[0].key() == Qt::Key_unknown)
                return tr("Invalid key sequence for %1.").arg(it.key());
            for (int i = 0; i < key.count(); ++i)
                if (key[i].key() == Qt::Key_unknown) return tr("Invalid key sequence for %1.").arg(it.key());
        }
        const auto keys = readKeys(row["keys"].toArray());
        if (keys.size() != row["keys"].toArray().size() || (keys.size() == 2 && overlaps(keys[0], keys[1])))
            return tr("Duplicate or overlapping bindings for %1.").arg(it.key());
    }
    auto proposed = m_entries;
    for (auto& [id, e] : proposed)
        e.keys = bindings.contains(id) ? readKeys(bindings[id].toObject()["keys"].toArray()) : e.defaults;
    for (auto a = proposed.begin(); a != proposed.end(); ++a)
        for (auto b = std::next(a); b != proposed.end(); ++b) {
            if (a->second.keys.isEmpty() || b->second.keys.isEmpty()) continue;
            if (!sameScope(a->second.context, b->second.context)) continue;
            for (const auto& x : a->second.keys)
                for (const auto& y : b->second.keys)
                    if (overlaps(x, y)) return tr("Profile conflict: %1 and %2.").arg(a->second.label, b->second.label);
        }
    m_overrides = bindings;
    QSettings().remove("shortcuts");
    for (auto& [id, e] : m_entries) {
        e.keys = proposed.at(id).keys;
        e.argument = bindings[id].toObject()["value"].toString();
        apply(e);
    }
    clearChord();
    save();
    if (m_host.changed) m_host.changed();
    emit bindingsChanged();
    return {};
}

bool KeyBindings::available(const Entry& e) const
{
    if (QApplication::activeModalWidget() && !e.context.startsWith("window/")) return false;
    if (qobject_cast<QDialog*>(QApplication::activeWindow()) && !e.context.startsWith("window/")) return false;
    return (e.context != "sketch" || (m_host.sketch && m_host.sketch())) && e.run && (!e.available || e.available());
}

int KeyBindings::priority(const Entry& e) const
{
    return e.context.startsWith("window/") ? 50 : e.context.startsWith("focus/") ? 45 : e.context.startsWith("tool/") ? 40 :
           e.context.startsWith("panel/") ? 30 : e.context == "sketch" ? 20 : 10;
}

QJsonArray KeyBindings::inspect() const
{
    QJsonArray out;
    for (const auto& [id, e] : m_entries)
        out.append(QJsonObject{{"id", id}, {"label", e.label}, {"category", e.category}, {"context", e.context},
                               {"keys", writeKeys(e.keys)}, {"defaults", writeKeys(e.defaults)}, {"value", e.argument},
                               {"takes_value", e.takesValue}, {"available", available(e)}, {"custom", m_overrides.contains(id)}});
    return out;
}

bool KeyBindings::trigger(const QString& id)
{
    const auto* e = entry(id);
    if (!e || !available(*e)) return false;
    // A callback can close a panel and discover another catalogue entry. Copy it before invoking it.
    const auto run = e->run;
    const QString argument = e->argument;
    QScopedValueRollback<bool> running(m_running, true);
    run(argument);
    return true;
}

QWidget* KeyBindings::control(const QString& scope, const QString& object) const
{
    for (QWidget* widget : QApplication::allWidgets()) {
        if (widget->objectName() != object || !widget->isEnabled() || editorWidget(widget)) continue;
        QString title;
        if (scopeOf(widget, m_window, &title) != scope) continue;
        // Button grids use a hidden QComboBox as their model. Its parent, rather than that combo, is visible.
        if (!widget->isVisible() && !(qobject_cast<QComboBox*>(widget) && widget->parentWidget() && widget->parentWidget()->isVisible()))
            continue;
        if (widget->window() != m_window && widget->window() != QApplication::activeWindow() &&
            widget->window() != QApplication::activeModalWidget()) continue;
        if (QWidget* modal = QApplication::activeModalWidget(); modal && widget->window() != modal) continue;
        return widget;
    }
    return nullptr;
}

void KeyBindings::seedControl(const QString& scope, const QString& title, const QString& object,
                              const QString& label, const QString& kind, const QStringList& choices)
{
    if (scope.isEmpty() || object.isEmpty()) return;
    const QString base = "control/" + scope + "/" + object;
    if (kind == "button") { m_entries.erase(base + "/on"); m_entries.erase(base + "/off"); }
    auto addOne = [&](const QString& suffix, const QString& text, bool value, std::function<void(QWidget*, const QString&)> run) {
        Entry e;
        e.id = base + suffix; e.label = text; e.category = title; e.context = scope; e.takesValue = value;
        e.available = [this, scope, object] { return control(scope, object) != nullptr; };
        e.run = [this, scope, object, run = std::move(run)](const QString& argument) {
            if (auto* w = control(scope, object)) run(w, argument);
        };
        add(std::move(e));
    };
    if (kind == "button" || kind == "check") {
        addOne({}, kind == "check" ? tr("Toggle %1").arg(label) : label, false, [](QWidget* w, const QString&) {
            if (auto* tool = qobject_cast<QToolButton*>(w); tool && tool->menu()) { tool->showMenu(); return; }
            if (auto* b = qobject_cast<QAbstractButton*>(w)) b->click();
        });
        if (kind == "check")
            for (bool on : {false, true})
                addOne(on ? "/on" : "/off", tr("%1: %2").arg(label, on ? tr("On") : tr("Off")), false,
                       [on](QWidget* w, const QString&) { if (auto* b = qobject_cast<QAbstractButton*>(w); b && b->isChecked() != on) b->click(); });
    } else if (kind == "choice" || kind == "tabs") {
        addOne({}, tr("Next %1").arg(label), false, [](QWidget* w, const QString&) {
            stepChoice(w, 1);
        });
        addOne("/previous", tr("Previous %1").arg(label), false, [](QWidget* w, const QString&) {
            stepChoice(w, -1);
        });
        for (const QString& choice : choices)
            addOne("/" + slug(choice), label + ": " + clean(choice), false, [choice](QWidget* w, const QString&) {
                if (auto* c = qobject_cast<QComboBox*>(w)) { const int i = c->findText(choice); if (choiceEnabled(c, i)) c->setCurrentIndex(i); }
                if (auto* t = qobject_cast<QTabBar*>(w))
                    for (int i = 0; i < t->count(); ++i) if (t->tabText(i) == choice && t->isTabEnabled(i)) { t->setCurrentIndex(i); break; }
            });
    } else if (kind == "value" || kind == "count" || kind == "slider" || kind == "text") {
        addOne({}, tr("Focus / set %1").arg(label), true, [](QWidget* w, const QString& value) {
            w->setFocus(Qt::ShortcutFocusReason);
            if (auto* e = qobject_cast<QLineEdit*>(w)) {
                if (!value.isEmpty()) e->setText(value);
                e->selectAll();
                if (!value.isEmpty()) QMetaObject::invokeMethod(e, "editingFinished", Qt::DirectConnection);
            } else if (auto* n = qobject_cast<QSpinBox*>(w)) {
                bool ok = false; const int v = value.toInt(&ok); if (ok) n->setValue(v); n->selectAll();
            } else if (auto* n = qobject_cast<QDoubleSpinBox*>(w)) {
                bool ok = false; const double v = value.toDouble(&ok); if (ok) n->setValue(v); n->selectAll();
            } else if (auto* n = qobject_cast<QAbstractSlider*>(w)) {
                bool ok = false; const int v = value.toInt(&ok); if (ok) n->setValue(v);
            } else if (auto* editor = qobject_cast<QPlainTextEdit*>(w)) {
                if (!value.isEmpty()) editor->insertPlainText(value);
            } else if (auto* editor = qobject_cast<QTextEdit*>(w)) {
                if (!value.isEmpty()) editor->insertPlainText(value);
            }
        });
        if (kind == "count" || kind == "slider")
            for (int step : {-1, 1})
                addOne(step > 0 ? "/increase" : "/decrease", tr("%1 %2").arg(step > 0 ? tr("Increase") : tr("Decrease"), label),
                       false, [step](QWidget* w, const QString&) {
                    if (auto* n = qobject_cast<QAbstractSpinBox*>(w)) { if (step > 0) n->stepUp(); else n->stepDown(); }
                    if (auto* n = qobject_cast<QAbstractSlider*>(w)) n->triggerAction(step > 0 ? QAbstractSlider::SliderSingleStepAdd : QAbstractSlider::SliderSingleStepSub);
                });
    } else if (kind == "list") {
        addOne({}, tr("Focus %1").arg(label), false, [](QWidget* w, const QString&) { w->setFocus(Qt::ShortcutFocusReason); });
        for (const auto& operation : {QStringLiteral("next"), QStringLiteral("previous"), QStringLiteral("expand"), QStringLiteral("collapse"), QStringLiteral("activate")})
            addOne("/" + operation, label + ": " + operation, false, [operation](QWidget* w, const QString&) {
                auto* list = qobject_cast<QAbstractItemView*>(w);
                if (!list || !list->model()) return;
                const auto current = list->currentIndex();
                if (operation == "activate") { if (current.isValid()) emit list->activated(current); return; }
                if (auto* tree = qobject_cast<QTreeView*>(list)) {
                    if (operation == "expand") { tree->expand(current); return; }
                    if (operation == "collapse") { tree->collapse(current); return; }
                    const auto next = operation == "next" ? tree->indexBelow(current) : tree->indexAbove(current);
                    if (next.isValid()) list->setCurrentIndex(next);
                } else {
                    const int count = list->model()->rowCount(current.parent());
                    if (count) list->setCurrentIndex(list->model()->index(std::clamp(current.row() + (operation == "next" ? 1 : -1), 0, count - 1), 0, current.parent()));
                }
            });
    }
}

void KeyBindings::addControl(QWidget* widget, const QString& scope, const QString& title)
{
    if ((widget->objectName().startsWith("qt_") && !qobject_cast<QTabBar*>(widget)) || editorWidget(widget)) return;
    if (qobject_cast<QComboBox*>(widget->parentWidget()) || qobject_cast<QAbstractSpinBox*>(widget->parentWidget())) return;
    QString kind, label = widget->property("keybindLabel").toString();
    QStringList choices;
    if (auto* b = qobject_cast<QAbstractButton*>(widget)) {
        if (auto* tool = qobject_cast<QToolButton*>(b); tool && tool->defaultAction()) return; // same command, one entry
        if (auto* tool = qobject_cast<QToolButton*>(b); tool && tool->menu() && tool->menu()->objectName().isEmpty())
            tool->menu()->setObjectName("options_" + slug(tool->toolTip()));
        kind = widget->property("keybindKind").isValid() ? widget->property("keybindKind").toString() : b->isCheckable() ? "check" : "button";
        if (label.isEmpty()) label = clean(b->text());
    } else if (auto* c = qobject_cast<QComboBox*>(widget)) {
        kind = "choice";
        for (int i = 0; i < c->count(); ++i) choices << c->itemText(i);
    } else if (auto* t = qobject_cast<QTabBar*>(widget)) {
        kind = "tabs";
        for (int i = 0; i < t->count(); ++i) choices << t->tabText(i);
    } else if (qobject_cast<QAbstractSpinBox*>(widget)) {
        kind = "count";
    } else if (qobject_cast<QAbstractSlider*>(widget)) {
        kind = "slider";
    } else if (qobject_cast<QAbstractItemView*>(widget)) {
        kind = "list";
    } else if (auto* e = qobject_cast<QPlainTextEdit*>(widget); e && !e->isReadOnly()) {
        kind = "text";
    } else if (auto* e = qobject_cast<QTextEdit*>(widget); e && !e->isReadOnly()) {
        kind = "text";
    } else if (auto* e = qobject_cast<QLineEdit*>(widget); e && !e->isReadOnly()) {
        kind = "value";
    } else return;
    if (slug(label).isEmpty()) label = clean(widget->toolTip()).section('(', 0, 0).trimmed();
    label.remove(QRegularExpression("<[^>]+>"));
    if (slug(label).isEmpty()) {
        label = widget->objectName();
        if (label.startsWith("command:")) label.remove(0, 8);
        label.replace(':', ' '); label.replace('_', ' ');
    }
    if (label.isEmpty()) label = widget->accessibleName();
    if (label.isEmpty()) {
        for (auto* l : widget->window()->findChildren<QLabel*>())
            if (l->buddy() == widget) { label = clean(l->text()); break; }
    }
    if (slug(label).isEmpty()) return; // internal anonymous editor: its owning control is registered instead
    if (widget->objectName().isEmpty()) {
        QString path;
        for (QWidget* p = widget->parentWidget(); p && p != m_window; p = p->parentWidget())
            if (!p->objectName().isEmpty()) { path = p->objectName() + ":"; break; }
        widget->setObjectName("keybind:" + path + slug(label));
        widget->setProperty("keybindScope", scope);
        widget->setProperty("keybindTitle", title);
    }
    seedControl(scope, title, widget->objectName(), label, kind, choices);
    QJsonObject saved{{"scope", scope}, {"title", title}, {"object", widget->objectName()}, {"label", label}, {"kind", kind},
                      {"choices", QJsonArray::fromStringList(choices)}};
    bool found = false, changed = false;
    for (qsizetype i = 0; i < m_savedCatalog.size(); ++i) {
        const auto old = m_savedCatalog[i].toObject();
        if (old["scope"] == scope && old["object"] == widget->objectName()) {
            if (old != saved) { m_savedCatalog[i] = saved; changed = true; }
            found = true; break;
        }
    }
    if (!found) m_savedCatalog.append(saved);
    if (!found || changed) m_saveTimer.start(500);
}

void KeyBindings::discoverWidgets(QWidget* root)
{
    if (!root || editorWidget(root)) return;
    auto widgets = root->findChildren<QWidget*>();
    widgets.prepend(root);
    for (QWidget* widget : widgets) {
        if (qobject_cast<MainWindow*>(m_window.data()) && MainWindow::paneForObject(widget) != m_window) continue;
        if (widget->contextMenuPolicy() == Qt::CustomContextMenu &&
            (qobject_cast<QAbstractItemView*>(widget) || qobject_cast<QTabBar*>(widget)) && !widget->objectName().isEmpty()) {
            const QPointer<QWidget> guarded(widget);
            const QString scope = widget->objectName();
            addMenuProvider(scope, tr("%1 menu").arg(scope), [guarded] {
                if (!guarded) return;
                QPoint at = guarded->rect().center();
                if (auto* list = qobject_cast<QAbstractItemView*>(guarded.data()))
                    at = list->visualRect(list->currentIndex()).center();
                else if (auto* tabs = qobject_cast<QTabBar*>(guarded.data()))
                    at = tabs->tabRect(tabs->currentIndex()).center();
                QMetaObject::invokeMethod(guarded, "customContextMenuRequested", Qt::DirectConnection, Q_ARG(QPoint, at));
            }, [guarded] { return guarded && guarded->isVisible() && guarded->isEnabled(); });
        }
        QString title;
        const QString scope = scopeOf(widget, m_window, &title);
        addControl(widget, scope, title);
        const QPointer<QWidget> guarded(widget);
        for (const auto& spec : widget->property("keybindNative").toStringList()) {
            const QStringList parts = spec.split('\t');
            if (parts.size() < 2) continue;
            Entry e;
            e.id = "activity/" + scope + "/" + slug(parts.front());
            e.label = parts.front(); e.category = title;
            e.context = scope.startsWith("window/") ? scope : "focus/" + scope;
            for (qsizetype i = 1; i < parts.size(); ++i) e.defaults << QKeySequence(parts[i], QKeySequence::PortableText);
            e.nativeDefault = true;
            e.available = [guarded] {
                if (!guarded || !guarded->isVisible() || !guarded->isEnabled()) return false;
                if (guarded->property("keybindNativeEnabled").isValid() && !guarded->property("keybindNativeEnabled").toBool()) return false;
                if (guarded->property("keybindNativeFocus").toBool()) {
                    auto* focus = QApplication::focusWidget();
                    return focus && (focus == guarded || guarded->isAncestorOf(focus));
                }
                return true;
            };
            const auto key = e.defaults.front()[0];
            e.run = [guarded, key](const QString&) {
                if (guarded) { QKeyEvent event(QEvent::KeyPress, key.key(), key.keyboardModifiers()); QApplication::sendEvent(guarded, &event); }
            };
            add(std::move(e));
        }
    }
}

void KeyBindings::discover()
{
    if (!m_window || m_discovering) return;
    m_discovering = true;
    for (auto* a : m_window->findChildren<QAction*>())
        if ((!qobject_cast<MainWindow*>(m_window.data()) || MainWindow::paneForObject(a) == m_window) &&
            (a->property("defaultShortcut").isValid() || a->property("keybindContext").isValid()))
            addAction(a, {}, a->property("keybindContext").toString());
    // Persistent menu choices (camera mode, display options, navigation style, etc.) are actions too, even if they
    // were not made by MainWindow::command. Transient row menus use a fresh-selection provider instead.
    for (auto* menu : m_window->findChildren<QMenu*>()) {
        if (qobject_cast<MainWindow*>(m_window.data()) && MainWindow::paneForObject(menu) != m_window) continue;
        if (menu->property("keybindTransient").toBool()) continue;
        QString path;
        for (auto* p = menu; p; p = qobject_cast<QMenu*>(p->parent())) {
            const QString segment = slug(p->title().isEmpty() ? p->objectName() : p->title());
            if (!segment.isEmpty()) path = segment + "/" + path;
        }
        if (path.isEmpty()) continue;
        for (auto* a : menu->actions()) {
            if (a->isSeparator() || a->menu() || clean(a->text()).isEmpty()) continue;
            if (a->objectName().isEmpty()) a->setObjectName("action/" + path + slug(a->text()));
            addAction(a, tr("Menu choices"), a->property("keybindContext").toString());
        }
    }
    for (QWidget* top : QApplication::topLevelWidgets())
        if (top == m_window || m_window->isAncestorOf(top)) discoverWidgets(top);
    discoverPanelKeys();
    m_discovering = false;
}

void KeyBindings::panelKeys(QWidget* panel, std::function<bool(int, bool)> run, std::function<bool(QWidget*)> armed)
{
    m_panels.push_back({panel, std::move(run), std::move(armed)});
    scheduleDiscover();
}

void KeyBindings::discoverPanelKeys()
{
    const std::pair<int, const char*> keys[] = {
        {Qt::Key_F, QT_TR_NOOP("Flip direction")}, {Qt::Key_X, QT_TR_NOOP("Normal axis X")},
        {Qt::Key_Y, QT_TR_NOOP("Normal axis Y")}, {Qt::Key_Z, QT_TR_NOOP("Normal axis Z")},
        {Qt::CTRL | Qt::Key_X, QT_TR_NOOP("Snap normal axis X")}, {Qt::CTRL | Qt::Key_Y, QT_TR_NOOP("Snap normal axis Y")},
        {Qt::CTRL | Qt::Key_Z, QT_TR_NOOP("Snap normal axis Z")},
        {Qt::Key_Up, QT_TR_NOOP("Previous extent type")}, {Qt::Key_Down, QT_TR_NOOP("Next extent type")},
        {Qt::SHIFT | Qt::Key_A, QT_TR_NOOP("Extent: Through All")}, {Qt::SHIFT | Qt::Key_N, QT_TR_NOOP("Extent: Up To Next")},
        {Qt::SHIFT | Qt::Key_B, QT_TR_NOOP("Extent: Up To Body")}, {Qt::SHIFT | Qt::Key_O, QT_TR_NOOP("Extent: Up To Object")},
        {Qt::SHIFT | Qt::Key_D, QT_TR_NOOP("Extent: Distance")}, {Qt::Key_S, QT_TR_NOOP("Toggle symmetric direction")},
        {Qt::Key_O, QT_TR_NOOP("Toggle one / two sides")}, {Qt::Key_H, QT_TR_NOOP("Toggle half / whole length")},
        {Qt::Key_C, QT_TR_NOOP("Operation: Cut")}, {Qt::Key_J, QT_TR_NOOP("Operation: Join")},
        {Qt::Key_B, QT_TR_NOOP("Operation: New Body")}, {Qt::Key_I, QT_TR_NOOP("Operation: Intersect")},
        {Qt::Key_N, QT_TR_NOOP("Operation: New Component / Body")}};
    m_panels.erase(std::remove_if(m_panels.begin(), m_panels.end(), [](const auto& p) { return !p.panel; }), m_panels.end());
    for (const auto& p : m_panels) {
        if (!p.panel->isVisible()) continue;
        for (const auto& [key, label] : keys) {
            if (!p.run(key, false)) continue;
            const auto panel = p.panel;
            const auto run = p.run;
            const QString scope = panel->property("keybindScope").toString();
            Entry e;
            e.id = "gesture/" + scope + "/" + slug(QString::fromLatin1(label));
            e.label = tr(label); e.category = panel->property("keybindTitle").toString(); e.context = scope;
            e.defaults = {QKeySequence(key)};
            e.available = [panel, run, key] { return panel && panel->isVisible() && run(key, false); };
            e.run = [panel, run, key](const QString&) { if (panel) run(key, true); };
            add(std::move(e));
        }
    }
}

void KeyBindings::scheduleDiscover()
{
    if (!m_discovering && !m_discoverTimer.isActive()) m_discoverTimer.start(0);
}

void KeyBindings::addMenuProvider(const QString& scope, const QString& label, std::function<void()> build,
                                  std::function<bool()> enabled)
{
    m_menus[scope] = {label, std::move(build), std::move(enabled)};
}

void KeyBindings::seedMenu(const QString& scope, const QString& label, const QStringList& actions)
{
    for (const QString& name : actions) {
        Entry e;
        e.id = "menu/" + scope + "/" + slug(name); e.label = clean(name); e.category = label; e.context = "context";
        e.available = [this, scope] { const auto it = m_menus.find(scope); return it != m_menus.end() && (!it->second.available || it->second.available()); };
        e.run = [this, scope, id = e.id](const QString&) {
            const auto it = m_menus.find(scope);
            if (it == m_menus.end() || !m_menuScope.isEmpty()) return;
            QScopedValueRollback<QString> menuScope(m_menuScope, scope), menuAction(m_menuAction, id);
            m_menuMatched = false;
            it->second.build();
            const bool matched = m_menuMatched;
            if (!matched && m_host.status) m_host.status(tr("That action is not available for the current selection."));
        };
        if (const QString command = positionMenuCommand(e.id); !command.isEmpty()) {
            e.context = "global";
            e.available = [this, command] { const auto* target = entry(command); return target && target->run && (!target->available || target->available()); };
            e.run = [this, command](const QString&) { trigger(command); };
        }
        const bool fresh = !entry(e.id);
        add(std::move(e));
        if (fresh && !m_discovering) {
            const QJsonObject c{{"menu", true}, {"scope", scope}, {"title", label}, {"label", name}};
            bool saved = false;
            for (const auto& value : m_savedCatalog) if (value.toObject() == c) { saved = true; break; }
            if (!saved) { m_savedCatalog.append(c); m_saveTimer.start(500); }
        }
    }
}

bool KeyBindings::requestingMenu(const QString& scope) const { return m_menuScope == scope; }

bool KeyBindings::menuActions(const QList<QAction*>& actions, const QString& scope)
{
    const auto provider = m_menus.find(scope);
    const QString category = provider != m_menus.end() ? provider->second.label : tr("Context menu");
    QAction* requested = nullptr;
    std::function<void(const QList<QAction*>&, const QString&)> walk = [&](const QList<QAction*>& list, const QString& path) {
        for (auto* action : list) {
            if (!action || action->isSeparator()) continue;
            const QString name = path + (action->property("keybindName").isValid() ? action->property("keybindName").toString() : clean(action->text()));
            if (action->menu()) { walk(action->menu()->actions(), name + " / "); continue; }
            seedMenu(scope, category, {name});
            const QString id = "menu/" + scope + "/" + slug(name);
            action->setProperty("keybindId", id);
            if (const auto* e = entry(id); e && !e->keys.isEmpty())
                action->setText(clean(action->text()) + '\t' + e->keys.front().toString(QKeySequence::NativeText));
            if (m_menuScope == scope && m_menuAction == id && action->isEnabled()) requested = action;
        }
    };
    walk(actions, {});
    if (m_menuScope != scope) return false;
    m_menuMatched = requested != nullptr;
    if (requested) requested->trigger();
    return true;
}

void KeyBindings::execMenu(QMenu& menu, const QPoint& at, const QString& scope)
{
    menu.setProperty("keybindTransient", true);
    if (!menuActions(menu.actions(), scope)) menu.exec(at);
}

void execBindableMenu(QMenu& menu, const QPoint& at, const QString& scope)
{
    if (auto* bindings = KeyBindings::instance(&menu)) bindings->execMenu(menu, at, scope);
    else menu.exec(at);
}

bool KeyBindings::typing(QObject* receiver, const QKeySequence& key) const
{
    if (receiver == m_host.view && m_host.canvasTyping && m_host.canvasTyping() &&
        !(key[0].keyboardModifiers() & (Qt::AltModifier | Qt::ControlModifier | Qt::MetaModifier))) return true;
    auto* w = qobject_cast<QWidget*>(receiver);
    if (!w) return false;
    for (const auto& p : m_panels)
        if (p.panel && p.panel->isVisible() && p.armed && p.armed(w)) {
            // A tool's selected value box is armed for its option keys until typing begins. Other commands still leave
            // that box alone; the original panel filter made the same distinction.
            const QString scope = p.panel->property("keybindScope").toString();
            for (const auto& [id, e] : m_entries)
                if (e.context == scope && available(e))
                    for (const auto& binding : e.keys)
                        if (key.matches(binding) != QKeySequence::NoMatch) return false;
        }
    for (auto* p = w; p; p = p->parentWidget()) {
        if (qobject_cast<QKeySequenceEdit*>(p) || p->property("keybindEditor").toBool()) return true;
        const bool text = qobject_cast<QLineEdit*>(p) || qobject_cast<QAbstractSpinBox*>(p) || p->inherits("QTextEdit") || p->inherits("QPlainTextEdit");
        if (text) {
            const auto combo = key[0];
            // Editing keys, including Ctrl+C/V/Z, belong to the editor. Explicit Alt combinations and function keys
            // remain useful for changing a tool option while a dimension has focus.
            return !(combo.keyboardModifiers() & Qt::AltModifier) && !(combo.key() >= Qt::Key_F1 && combo.key() <= Qt::Key_F35);
        }
    }
    return false;
}

QStringList KeyBindings::matching(const QKeySequence& sequence, bool partial) const
{
    QStringList out;
    int best = -1;
    for (const auto& [id, e] : m_entries) {
        bool match = false;
        for (const auto& key : e.keys) {
            const auto result = sequence.matches(key);
            match = match || (partial ? result == QKeySequence::PartialMatch : result == QKeySequence::ExactMatch);
        }
        if (!match || !available(e)) continue;
        const int rank = priority(e);
        if (rank < best) continue;
        if (rank > best) { out.clear(); best = rank; }
        out << id;
    }
    return out;
}

void KeyBindings::clearChord() { m_chord.clear(); m_chordTimer.stop(); }

bool KeyBindings::eventFilter(QObject* receiver, QEvent* event)
{
    if (auto* pane = qobject_cast<MainWindow*>(m_window.data()); pane && !pane->ownsInput(receiver, event)) return false;
    if (event->type() == QEvent::KeyPress && cc::render::ViewWindow::userInput(event))
        if (auto* pane = qobject_cast<MainWindow*>(m_window.data())) pane->activatePane();
    if (event->type() == QEvent::Show || event->type() == QEvent::ChildPolished || event->type() == QEvent::ActionAdded)
        scheduleDiscover();
    if (event->type() != QEvent::ShortcutOverride && event->type() != QEvent::KeyPress) return false;
    if (!m_window) return false;
    // A pending move can interrupt another shortcut or a script. While it
    // waits only the active prompt's own buttons may handle shortcuts.
    QWidget* prompt = QApplication::activeModalWidget();
    const bool answering = prompt && prompt->parentWidget() == m_window &&
        prompt->property("keybindScope").toString() == "window/capture_position" &&
        (receiver == prompt || prompt->isAncestorOf(qobject_cast<QWidget*>(receiver)));
    if (!answering && (m_running || (m_host.inputAllowed && !m_host.inputAllowed(event)))) return false;
    if (receiver != m_host.view && !receiver->isWidgetType()) return false;
    if (qApp->property("spaceMouseActive").toBool()) return false;
    discoverPanelKeys();
    auto* key = static_cast<QKeyEvent*>(event);
    // IME/text commits and cc.app.type carry text without a physical key. An empty QKeySequence is a prefix of every
    // binding in Qt; treating it as a chord swallowed typing and then the next Escape.
    if (key->key() <= 0 || key->key() == Qt::Key_unknown) return false;
    if (key->key() == Qt::Key_Control || key->key() == Qt::Key_Shift || key->key() == Qt::Key_Alt || key->key() == Qt::Key_Meta) return false;
    const int combined = key->key() | int(key->modifiers() & ~Qt::KeyboardModifiers(Qt::KeypadModifier));
    const QKeySequence stroke(combined);
    if (typing(receiver, stroke)) { clearChord(); return false; }
    if (QWidget* modal = QApplication::activeModalWidget(); modal && modal != m_window && receiver != modal && !modal->isAncestorOf(qobject_cast<QWidget*>(receiver))) return false;
    if (QApplication::activePopupWidget()) return false;
    QList<int> sequence = m_chord;
    if (sequence.size() == 4) sequence.clear();
    sequence << combined;
    const QKeySequence candidate(sequence.value(0), sequence.value(1), sequence.value(2), sequence.value(3));
    const auto exact = matching(candidate, false), prefixes = matching(candidate, true);
    if (exact.isEmpty() && prefixes.isEmpty()) {
        if (!m_chord.isEmpty() && event->type() == QEvent::KeyPress) { clearChord(); return true; }
        // The view still understands its canonical navigation keys. Once remapped, the old key must no longer fall
        // through to that handler. Text editing and modal widgets have already retained their own keys above.
        for (const auto& [id, e] : m_entries)
            if (e.nativeDefault && e.defaults.contains(stroke) && !e.keys.contains(stroke) && available(e)) {
                key->accept(); return true;
            }
        return false;
    }
    if (exact.size() == 1 && prefixes.isEmpty() && receiver->isWidgetType()) {
        const auto* e = entry(exact.front());
        // Canonical activity keys already belong to the receiving widget. Redirecting Return from a panel to the view
        // bypassed Motion Link's OK, and redirecting a QLineEdit's propagated Return closed Appearance after applying it.
        // Remapped activities still dispatch through the registry; dedicated tool/native-widget bindings keep priority.
        if (e && e->nativeDefault && e->context == "global" && e->id.startsWith("activity/") &&
            e->defaults.contains(candidate)) {
            clearChord();
            return false;
        }
    }
    if (event->type() == QEvent::ShortcutOverride) { key->accept(); return true; }
    if (key->isAutoRepeat()) return true;
    if (exact.size() == 1 && prefixes.isEmpty()) {
        clearChord();
        QScopedValueRollback<bool> running(m_running, true);
        trigger(exact.front());
    } else if (exact.isEmpty()) {
        m_chord = sequence;
        m_chordTimer.start();
        if (m_host.status) m_host.status(tr("%1 — waiting for the next key").arg(candidate.toString(QKeySequence::NativeText)));
    } else {
        clearChord();
        if (m_host.status) m_host.status(tr("Conflicting keybindings. Open Preferences > Keybindings to resolve them."));
    }
    return true;
}

void KeyBindings::selectInEditor(const QString& id)
{
    m_editorSelection = id;
    if (m_host.openEditor) m_host.openEditor();
    emit editorSelectionChanged(id);
}

} // namespace cc::ui
