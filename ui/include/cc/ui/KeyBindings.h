#pragma once

// One catalogue for commands and the controls/menus which used to bypass commands. Bindings refer to stable
// semantic IDs, never to a widget address, a row number, or the object selected when a binding was made.
#include <QJsonArray>
#include <QJsonObject>
#include <QKeySequence>
#include <QObject>
#include <QPointer>
#include <QPoint>
#include <QTimer>
#include <functional>
#include <map>
#include <vector>

class QAction;
class QEvent;
class QKeyEvent;
class QMenu;
class QWidget;

namespace cc::ui {

class KeyBindings : public QObject {
    Q_OBJECT
public:
    struct Entry {
        QString id, label, category, context;
        QList<QKeySequence> defaults, keys;
        QString argument;
        bool takesValue = false;
        bool nativeDefault = false; // suppress the old hardcoded key after it is changed
        std::function<bool()> available;
        std::function<void(const QString&)> run;
        std::vector<QPointer<QAction>> actions;
    };
    struct Host {
        QObject* view = nullptr;
        std::function<bool()> sketch;
        std::function<bool(QEvent*)> inputAllowed;
        std::function<bool()> canvasTyping;
        std::function<void(const QString&)> status;
        std::function<void()> changed;
        std::function<void()> openEditor;
    };
    KeyBindings(QWidget* window, Host host);
    ~KeyBindings() override;
    static KeyBindings* instance(QObject* owner = nullptr);
    static QString slug(QString text);

    void add(Entry entry);
    void addAction(QAction* action, const QString& category = {}, const QString& context = {});
    void discover();
    void seedBuiltins(); // declarations exist before transient panels or joint handles are constructed
    void discoverWidgets(QWidget* root);
    void panelKeys(QWidget* panel, std::function<bool(int, bool)> run, std::function<bool(QWidget*)> armed = {});
    void seedControl(const QString& scope, const QString& title, const QString& object,
                     const QString& label, const QString& kind, const QStringList& choices = {});
    const std::map<QString, Entry>& entries() const { return m_entries; }
    const Entry* entry(const QString& id) const;
    QStringList conflicts(const QString& id, const QList<QKeySequence>& keys) const;
    QString assign(const QString& id, const QList<QKeySequence>& keys, const QString& argument = {}, bool replace = false);
    void reset(const QString& id = {});
    QJsonObject profile() const;
    QString importProfile(const QJsonObject& profile);
    QJsonArray inspect() const;
    bool trigger(const QString& id);
    bool dispatching() const { return m_running; }

    // Build fresh context menus using the current selection. execMenu registers their actions, then either opens
    // the menu normally or executes the requested binding without showing a menu. The callbacks aren't retained.
    void addMenuProvider(const QString& scope, const QString& label, std::function<void()> build,
                         std::function<bool()> available);
    void execMenu(QMenu& menu, const QPoint& at, const QString& scope);
    bool menuActions(const QList<QAction*>& actions, const QString& scope);
    bool requestingMenu(const QString& scope) const;
    void seedMenu(const QString& scope, const QString& label, const QStringList& actions);

    QWidget* createPage(QWidget* parent);
    void selectInEditor(const QString& id);
    QString editorSelection() const { return m_editorSelection; }

signals:
    void catalogChanged();
    void bindingsChanged();
    void editorSelectionChanged(const QString& id);

protected:
    bool eventFilter(QObject* receiver, QEvent* event) override;

private:
    struct MenuProvider { QString label; std::function<void()> build; std::function<bool()> available; };
    QWidget* control(const QString& scope, const QString& object) const;
    void addControl(QWidget* widget, const QString& scope, const QString& title);
    void apply(Entry& entry);
    void save();
    void scheduleDiscover();
    bool available(const Entry& entry) const;
    int priority(const Entry& entry) const;
    bool typing(QObject* receiver, const QKeySequence& key) const;
    QStringList matching(const QKeySequence& sequence, bool partial) const;
    void clearChord();
    void discoverPanelKeys();

    QPointer<QWidget> m_window;
    Host m_host;
    std::map<QString, Entry> m_entries;
    std::map<QString, MenuProvider> m_menus;
    struct PanelKeys {
        QPointer<QWidget> panel;
        std::function<bool(int, bool)> run;
        std::function<bool(QWidget*)> armed;
    };
    std::vector<PanelKeys> m_panels;
    QJsonObject m_overrides;
    QJsonArray m_savedCatalog;
    QTimer m_discoverTimer, m_chordTimer, m_saveTimer;
    QList<int> m_chord;
    QString m_menuScope, m_menuAction, m_editorSelection;
    bool m_menuMatched = false, m_discovering = false, m_running = false;
};

// The call site retains the normal QMenu lifetime and its existing triggered callbacks.
void execBindableMenu(QMenu& menu, const QPoint& at, const QString& scope);

} // namespace cc::ui
