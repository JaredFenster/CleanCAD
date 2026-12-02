#include "cc/ui/KeyBindings.h"
#include "cc/ui/MarkingMenu.h"
#include "cc/ui/Browser.h"
#include "cc/ui/AppUpdate.h"
#include "cc/doc/Document.h"
#include "cc/render/Viewport.h"
#include <catch2/catch_test_macros.hpp>
#include <QApplication>
#include <QAction>
#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMenu>
#include <QSettings>
#include <QTemporaryDir>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <memory>

namespace { QApplication& app(); }

TEST_CASE("Update cache survives portable migration but follows a moved installation", "[updater]")
{
    app();
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const auto put = [](const QString& path, const QByteArray& contents) {
        QFile file(path);
        REQUIRE(file.open(QIODevice::WriteOnly));
        REQUIRE(file.write(contents) == contents.size());
    };
    const QString executable = dir.filePath("cleancad.exe"), moved = dir.filePath("moved.exe");
    put(executable, "runtime");
    put(moved, "runtime");
    const QString build = dir.filePath("larger-drive/build");
    REQUIRE(QDir().mkpath(build));
    const QString original = cc::ui::AppUpdate::cacheRoot(executable, {{"build", build}});
    REQUIRE(original.startsWith(dir.filePath("larger-drive/.cleancad-updates/updates/")));
    const QString location = dir.filePath(".cleancad-update-location.json");
    put(location, QJsonDocument(QJsonObject{{"executable", executable}, {"root", original}}).toJson());
    REQUIRE(cc::ui::AppUpdate::cacheRoot(executable, {{"portable", true}}) == original);
    REQUIRE(cc::ui::AppUpdate::cacheRoot(moved, {{"portable", true}}) != original);
    REQUIRE(cc::ui::AppUpdate::cacheRoot(executable, {}, dir.filePath("isolated")).startsWith(dir.filePath("isolated/updates/")));
    put(location, QJsonDocument(QJsonObject{{"executable", executable}, {"root", "relative/cache"}}).toJson());
    REQUIRE(cc::ui::AppUpdate::cacheRoot(executable, {{"build", build}}) == original);
    put(location, "invalid JSON");
    REQUIRE(cc::ui::AppUpdate::cacheRoot(executable, {{"build", build}}) == original);
}

namespace {
QApplication& app()
{
    static int argc = 1;
    static char name[] = "cc_keybinding_tests";
    static char* argv[] = {name, nullptr};
    static QApplication application(argc, argv);
    application.setOrganizationName("CleanCAD-tests");
    application.setApplicationName("Keybindings");
    return application;
}
struct Fixture {
    QTemporaryDir dir;
    QWidget window;
    bool sketch = false, permitted = true;
    Fixture() {
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, dir.path());
        QSettings::setPath(QSettings::IniFormat, QSettings::SystemScope, dir.path());
        window.show();
    }
    cc::ui::KeyBindings::Host host() {
        cc::ui::KeyBindings::Host h;
        h.view = &window;
        h.sketch = [this] { return sketch; };
        h.inputAllowed = [this](QEvent*) { return permitted; };
        return h;
    }
};
void add(cc::ui::KeyBindings& b, QString id, QString key, int& count, QString context = "global")
{
    cc::ui::KeyBindings::Entry e;
    e.id = id; e.label = id; e.context = context;
    if (!key.isEmpty()) e.defaults = {QKeySequence(key)};
    e.run = [&count](const QString&) { ++count; };
    b.add(std::move(e));
}
void press(QWidget& target, QString text)
{
    const auto key = QKeySequence(text)[0];
    const QString typed = key.keyboardModifiers() == Qt::NoModifier && key.key() >= Qt::Key_Space && key.key() <= Qt::Key_AsciiTilde
                              ? QString(QChar(char16_t(key.key()))).toLower() : QString();
    QKeyEvent e(QEvent::KeyPress, key.key(), key.keyboardModifiers(), typed);
    QApplication::sendEvent(&target, &e);
}
}

TEST_CASE("keybindings replace only conflicting strokes and survive a restart", "[keybindings]")
{
    app(); Fixture f; int a = 0, b = 0;
    {
        cc::ui::KeyBindings keys(&f.window, f.host());
        add(keys, "a", "Ctrl+1", a); add(keys, "b", "Ctrl+2", b);
        REQUIRE(keys.assign("b", {QKeySequence("Ctrl+2"), QKeySequence("Ctrl+3")}).isEmpty());
        REQUIRE_FALSE(keys.assign("a", {QKeySequence("Ctrl+2")}).isEmpty());
        REQUIRE(keys.entry("a")->keys.front() == QKeySequence("Ctrl+1"));
        REQUIRE(keys.assign("a", {QKeySequence("Ctrl+2")}, {}, true).isEmpty());
        REQUIRE(keys.entry("b")->keys == QList<QKeySequence>{QKeySequence("Ctrl+3")});
        press(f.window, "Ctrl+2"); press(f.window, "Ctrl+3");
        REQUIRE(a == 1); REQUIRE(b == 1);
    }
    cc::ui::KeyBindings restored(&f.window, f.host());
    add(restored, "a", "Ctrl+1", a); add(restored, "b", "Ctrl+2", b);
    REQUIRE(restored.entry("a")->keys.front() == QKeySequence("Ctrl+2"));
    REQUIRE(restored.entry("b")->keys.front() == QKeySequence("Ctrl+3"));
    restored.reset();
    REQUIRE(restored.entry("a")->keys.front() == QKeySequence("Ctrl+1"));
}

TEST_CASE("chords and sketch scopes dispatch once without stealing text or busy input", "[keybindings]")
{
    app(); Fixture f; int model = 0, sketch = 0, chord = 0;
    cc::ui::KeyBindings keys(&f.window, f.host());
    add(keys, "model", "L", model); add(keys, "line", "L", sketch, "sketch"); add(keys, "chord", {}, chord);
    REQUIRE(keys.assign("chord", {QKeySequence("Ctrl+K, Ctrl+C")}).isEmpty());
    press(f.window, "Ctrl+K"); REQUIRE(chord == 0);
    press(f.window, "Ctrl+C"); REQUIRE(chord == 1);
    REQUIRE_FALSE(keys.assign("model", {QKeySequence("Ctrl+K")}).isEmpty());
    press(f.window, "L"); REQUIRE(model == 1); REQUIRE(sketch == 0);
    f.sketch = true; press(f.window, "L"); REQUIRE(model == 1); REQUIRE(sketch == 1);
    QLineEdit editor(&f.window); editor.show();
    QKeyEvent text(QEvent::KeyPress, 0, Qt::NoModifier, "2");
    QApplication::sendEvent(&editor, &text);
    REQUIRE(editor.text() == "2");
    press(editor, "L"); REQUIRE(sketch == 1);
    f.permitted = false; press(f.window, "L"); REQUIRE(sketch == 1);
}

TEST_CASE("shared model and sketch actions keep sketch-specific shortcut precedence", "[keybindings]")
{
    app(); Fixture f; int moved = 0, sketched = 0, midline = 0;
    cc::ui::KeyBindings keys(&f.window, f.host());
    QAction model("Move/Copy", &f.window), sketch("Move/Copy", &f.window);
    model.setObjectName("move_copy"); model.setShortcut(QKeySequence("M"));
    sketch.setObjectName("move_copy");
    QObject::connect(&model, &QAction::triggered, [&] { ++moved; });
    QObject::connect(&sketch, &QAction::triggered, [&] { ++sketched; });
    sketch.setEnabled(false);
    keys.addAction(&model, {}, "global");
    keys.addAction(&sketch, {}, "sketch");
    add(keys, "midline", "M", midline, "sketch");
    REQUIRE(keys.entry("move_copy")->context == "global");
    press(f.window, "M"); CHECK(moved == 1); CHECK(midline == 0);
    f.sketch = true; sketch.setEnabled(true); // The solid action can remain enabled while sketching.
    press(f.window, "M"); CHECK(midline == 1); CHECK(sketched == 0);
    REQUIRE(keys.assign("move_copy", {QKeySequence("Ctrl+Shift+M")}).isEmpty());
    press(f.window, "Ctrl+Shift+M"); CHECK(sketched == 1);
    press(f.window, "M"); CHECK(midline == 2);
}

TEST_CASE("shared commands choose the current editing mode independent of registration order", "[keybindings]")
{
    app(); Fixture f; int modelCalls = 0, sketchCalls = 0, extrudes = 0;
    bool sketchFirst = false;
    SECTION("model registered first") {}
    SECTION("sketch registered first") { sketchFirst = true; }
    cc::ui::KeyBindings keys(&f.window, f.host());
    QAction model("Mirror", &f.window), sketch("Mirror", &f.window);
    model.setObjectName("mirror"); sketch.setObjectName("mirror");
    QObject::connect(&model, &QAction::triggered, [&] { ++modelCalls; });
    QObject::connect(&sketch, &QAction::triggered, [&] { ++sketchCalls; });
    if (sketchFirst) keys.addAction(&sketch, {}, "sketch");
    keys.addAction(&model, {}, "global");
    if (!sketchFirst) keys.addAction(&sketch, {}, "sketch");
    REQUIRE(keys.assign("mirror", {QKeySequence("Shift+X"), QKeySequence("Ctrl+K, Ctrl+X")}).isEmpty());
    // Both actions are enabled: ribbon visibility alone is not an editing-mode guard.
    press(f.window, "Shift+X"); CHECK(modelCalls == 1); CHECK(sketchCalls == 0);
    f.sketch = true;
    press(f.window, "Shift+X"); CHECK(modelCalls == 1); CHECK(sketchCalls == 1);
    press(f.window, "Ctrl+K"); press(f.window, "Ctrl+X");
    CHECK(modelCalls == 1); CHECK(sketchCalls == 2);
    sketch.setEnabled(false);
    CHECK_FALSE(keys.trigger("mirror"));
    CHECK(modelCalls == 1);
    add(keys, "extrude", "E", extrudes);
    press(f.window, "E"); CHECK(extrudes == 1); // A command without a sketch variant remains usable.
    sketch.setEnabled(true);
    f.sketch = false;
    press(f.window, "Shift+X"); CHECK(modelCalls == 2); CHECK(sketchCalls == 2);
    model.setEnabled(false);
    CHECK_FALSE(keys.trigger("mirror"));
    CHECK(sketchCalls == 2);
}

TEST_CASE("a marking menu owns Escape and its close key can be rebound", "[keybindings]")
{
    app(); Fixture f; int cancelled = 0;
    cc::ui::KeyBindings keys(&f.window, f.host());
    add(keys, "cancel", "Esc", cancelled);
    auto* menu = new cc::ui::MarkingMenu(&f.window, {}, {});
    menu->show();
    keys.discover();
    press(*menu, "Esc"); CHECK_FALSE(menu->isVisible()); CHECK(cancelled == 0);
    menu = new cc::ui::MarkingMenu(&f.window, {}, {});
    menu->show();
    keys.discover();
    const QString id = "activity/tool/marking_menu/close_menu";
    REQUIRE(keys.entry(id));
    REQUIRE(keys.assign(id, {QKeySequence("Alt+Esc")}).isEmpty());
    // The default must no longer fall through to MarkingMenu::keyPressEvent.
    press(*menu, "Esc"); CHECK(menu->isVisible());
    press(*menu, "Alt+Esc"); CHECK_FALSE(menu->isVisible());
    CHECK(cancelled <= 1);
}

TEST_CASE("default activity keys stay with widgets and custom bindings still dispatch", "[keybindings]")
{
    app(); Fixture f; int dispatched = 0;
    struct Panel : QWidget {
        using QWidget::QWidget;
        int entered = 0;
        void keyPressEvent(QKeyEvent* event) override {
            if (event->key() == Qt::Key_Return) { ++entered; event->accept(); }
            else QWidget::keyPressEvent(event);
        }
    } panel(&f.window);
    panel.show();
    cc::ui::KeyBindings keys(&f.window, f.host());
    cc::ui::KeyBindings::Entry e;
    e.id = "activity/confirm"; e.context = "global"; e.nativeDefault = true;
    e.defaults = {QKeySequence("Return")}; e.run = [&](const QString&) { ++dispatched; };
    keys.add(std::move(e));
    press(panel, "Return"); CHECK(panel.entered == 1); CHECK(dispatched == 0);
    REQUIRE(keys.assign("activity/confirm", {QKeySequence("Alt+Return")}).isEmpty());
    press(panel, "Return"); CHECK(panel.entered == 1);
    press(panel, "Alt+Return"); CHECK(dispatched == 1);
}

TEST_CASE("browser occurrence renames preserve leading f and minus characters", "[browser]")
{
    app();
    cc::render::Viewport canvas(cc::render::GraphicsApi::OpenGL);
    cc::ui::BrowserPanel browser(&canvas);
    cc::doc::Document document("names");
    document.apply("component.create", {{"name", "Original"}, {"activate", false}});
    browser.setResult(document.result(), {});
    auto* tree = browser.findChild<QTreeWidget*>("browser:tree");
    REQUIRE(tree);
    const auto matches = tree->findItems("Original", Qt::MatchContains | Qt::MatchRecursive);
    REQUIRE(matches.size() == 1);
    QString renamed;
    QObject::connect(&browser, &cc::ui::BrowserPanel::renameOccurrence,
                     [&](const std::string&, const QString& name) { renamed = name; });
    for (const auto& name : {QStringLiteral("fixture"), QStringLiteral("fastenerBracket"), QStringLiteral("-lead")}) {
        matches.front()->setText(0, name);
        CHECK(renamed == name);
    }
    matches.front()->setText(0, "(f) Fixed part"); CHECK(renamed == "Fixed part");
    matches.front()->setText(0, "(-) Free part"); CHECK(renamed == "Free part");
}

TEST_CASE("component visibility preserves child flags and bulk changes notify once", "[browser]")
{
    app();
    cc::render::Viewport canvas(cc::render::GraphicsApi::OpenGL);
    cc::ui::BrowserPanel browser(&canvas);
    cc::doc::Document document("visibility");
    document.apply("component.create", {{"name", "Part"}, {"activate", true}});
    document.apply("feature.add", {{"type", "primitive"}, {"data", {{"kind", "box"}, {"length", 10}, {"width", 10}, {"height", 10}}}});
    browser.setResult(document.result(), {});
    auto* tree = browser.findChild<QTreeWidget*>("browser:tree");
    REQUIRE(tree);
    tree->expandAll();
    const auto bodies = browser.bodiesOf("occurrence:o1");
    REQUIRE(bodies.size() == 1);
    const std::string body = "body:" + bodies.front();
    int changes = 0;
    QObject::connect(&browser, &cc::ui::BrowserPanel::visibilityChanged, [&] { ++changes; });
    browser.setShown("occurrence:o1", false);
    CHECK(changes == 1);
    CHECK(browser.isHidden("occurrence:o1"));
    CHECK_FALSE(browser.isHidden(body));
    CHECK_FALSE(browser.isShown(body));
    browser.setShown("occurrence:o1", true);
    CHECK(browser.isShown(body));
    browser.setShown(body, false);
    browser.setShown("occurrence:o1", false);
    browser.setShown("occurrence:o1", true);
    CHECK(browser.isHidden(body));

    // Lazy, unmaterialized nested rows inherit visibility without their own flags being changed.
    browser.setShown("part:o1#o2", false);
    CHECK_FALSE(browser.isShown("part:o1#o2#o3/o4"));
    CHECK(browser.isShown("part:o1#o20"));
    browser.setShown("part:o1#o2#o3/o4", true);
    CHECK(browser.isShown("part:o1#o2#o3/o4"));
    browser.setShown("occurrence:o1", false);
    CHECK_FALSE(browser.isShown("occurrence:o1/o2"));
    CHECK_FALSE(browser.isShown("part:o1#o2"));
    CHECK(browser.isShown("occurrence:o10"));

    std::vector<std::string> many;
    for (int i = 0; i < 5000; ++i)
        many.push_back("body:bulk" + std::to_string(i));
    changes = 0;
    browser.setShownMany(many, false);
    CHECK(changes == 1);
    for (const auto& key : many)
        REQUIRE(browser.isHidden(key));
    browser.showAllBodies();
    CHECK(changes == 2);
    CHECK_FALSE(browser.anyBodyHidden());
}

TEST_CASE("profiles validate atomically and preserve future add-in bindings", "[keybindings]")
{
    app(); Fixture f; int count = 0;
    cc::ui::KeyBindings keys(&f.window, f.host());
    add(keys, "a", "Ctrl+1", count); add(keys, "b", "Ctrl+2", count);
    const auto before = keys.profile();
    auto profile = before;
    profile["bindings"] = QJsonObject{{"a", QJsonObject{{"keys", QJsonArray{"Ctrl+2"}}}}};
    REQUIRE_FALSE(keys.importProfile(profile).isEmpty()); REQUIRE(keys.profile() == before);
    profile["bindings"] = QJsonObject{{"a", QJsonObject{{"keys", QJsonArray{"Ctrl+K, NonsenseKey"}}}}};
    REQUIRE_FALSE(keys.importProfile(profile).isEmpty()); REQUIRE(keys.profile() == before);
    profile["bindings"] = QJsonObject{{"future", QJsonObject{{"keys", QJsonArray{"Alt+9"}}}}};
    REQUIRE(keys.importProfile(profile).isEmpty());
    add(keys, "future", {}, count);
    press(f.window, "Alt+9"); REQUIRE(count == 1);
}

TEST_CASE("menu bindings rebuild against the current selection without opening a popup", "[keybindings]")
{
    app(); Fixture f; int selected = 1, modified = 0;
    cc::ui::KeyBindings keys(&f.window, f.host());
    keys.addMenuProvider("test", "Selection", [&] {
        QMenu menu(&f.window);
        const int target = selected;
        menu.addAction("Lock", [&] { modified = target; });
        keys.execMenu(menu, {}, "test");
    }, [&] { return selected > 0; });
    keys.seedMenu("test", "Selection", {"Lock"});
    REQUIRE(keys.assign("menu/test/lock", {QKeySequence("Alt+L")}).isEmpty());
    press(f.window, "Alt+L"); REQUIRE(modified == 1);
    selected = 2; press(f.window, "Alt+L"); REQUIRE(modified == 2);
    selected = 0; press(f.window, "Alt+L"); REQUIRE(modified == 2);
    REQUIRE(QApplication::activePopupWidget() == nullptr);
}

TEST_CASE("control bindings find recreated tool controls and respect visibility", "[keybindings]")
{
    app(); Fixture f;
    cc::ui::KeyBindings keys(&f.window, f.host());
    keys.seedControl("tool/test", "Test", "command:flip", "Flip", "check");
    REQUIRE(keys.assign("control/tool/test/command:flip/on", {QKeySequence("Alt+F")}).isEmpty());
    for (int i = 0; i < 2; ++i) {
        QWidget panel(&f.window); panel.setProperty("keybindScope", "tool/test");
        QCheckBox check(&panel); check.setObjectName("command:flip"); panel.show(); check.show();
        press(f.window, "Alt+F"); REQUIRE(check.isChecked());
        press(f.window, "Alt+F"); REQUIRE(check.isChecked()); // on means on, not toggle
        check.setChecked(false); panel.hide();
        press(f.window, "Alt+F"); REQUIRE_FALSE(check.isChecked());
    }
}

TEST_CASE("native widget activities release their previous key when rebound", "[keybindings]")
{
    app(); Fixture f;
    struct Canvas : QWidget {
        using QWidget::QWidget;
        int fits = 0;
        void keyPressEvent(QKeyEvent* event) override { if (event->key() == Qt::Key_F) ++fits; }
    } canvas(&f.window);
    canvas.setObjectName("drawing:canvas");
    canvas.setProperty("keybindScope", "panel/drawing");
    canvas.setProperty("keybindNative", QStringList{"Fit drawing\tF"});
    canvas.show();
    cc::ui::KeyBindings keys(&f.window, f.host());
    keys.discover();
    press(canvas, "F"); REQUIRE(canvas.fits == 1);
    REQUIRE(keys.assign("activity/panel/drawing/fit_drawing", {QKeySequence("Alt+F")}).isEmpty());
    press(canvas, "F"); REQUIRE(canvas.fits == 1);
    press(canvas, "Alt+F"); REQUIRE(canvas.fits == 2);
}

TEST_CASE("saved position menu bindings run document commands without a menu selection", "[keybindings]")
{
    app(); Fixture f;
    for (const QString& scope : {QStringLiteral("view"), QStringLiteral("browser"), QStringLiteral("timeline")})
        for (const QString& name : {QStringLiteral("revert_position"), QStringLiteral("revert"), QStringLiteral("capture_position")}) {
            QSettings().clear();
            const QString id = "menu/" + scope + "/" + name;
            const QString command = name == "capture_position" ? name : QStringLiteral("revert_position");
            QSettings().setValue("keybindings/overrides", QJsonDocument(QJsonObject{
                {id, QJsonObject{{"keys", QJsonArray{"Ctrl+Shift+R", "Alt+R"}}}}
            }).toJson(QJsonDocument::Compact));
            int calls = 0, menus = 0;
            for (int restart = 0; restart < 2; ++restart) {
                cc::ui::KeyBindings keys(&f.window, f.host());
                QAction action("Position command", &f.window);
                action.setObjectName(command);
                action.setEnabled(false);
                QObject::connect(&action, &QAction::triggered, [&] { ++calls; });
                keys.addAction(&action);
                keys.addMenuProvider(scope, "Unused menu", [&] { ++menus; }, [] { return false; });
                REQUIRE(keys.entry(id));
                REQUIRE(keys.entry(id)->context == "global");
                REQUIRE_FALSE(keys.trigger(id)); // nothing pending
                const int before = calls;
                press(f.window, "Ctrl+Shift+R"); REQUIRE(calls == before);
                action.setEnabled(true);
                press(f.window, "Ctrl+Shift+R"); REQUIRE(calls == before + 1);
                press(f.window, "Alt+R"); REQUIRE(calls == before + 2);
                REQUIRE(menus == 0);
                REQUIRE(keys.profile()["bindings"].toObject()[id].toObject()["keys"].toArray().size() == 2);
                std::unique_ptr<QWidget> page(keys.createPage(&f.window));
                const auto* tree = page->findChild<QTreeWidget*>("keybindings:tree");
                REQUIRE(tree);
                bool savedVisible = false, emptyAliasVisible = false;
                for (int i = 0; i < tree->topLevelItemCount(); ++i) {
                    const QString row = tree->topLevelItem(i)->data(0, Qt::UserRole).toString();
                    savedVisible |= row == id;
                    emptyAliasVisible |= row == "menu/view/" + (name == "capture_position" ? QStringLiteral("revert_position") : QStringLiteral("capture_position"));
                }
                REQUIRE(savedVisible);
                REQUIRE_FALSE(emptyAliasVisible);
            }
        }
}

#include "cc/ui/SpaceMouse.h"
#include <QEventLoop>
#include <QCursor>
#include <cmath>
#include <QMouseEvent>
#include <limits>
TEST_CASE("SpaceMouse integrates combined motion without changing camera scale with frame rate", "[spacemouse]") {
    using cc::ui::SpaceMouse;
    using cc::render::Camera;
    const auto run = [](int hz) {
        Camera c; c.setViewport({1000, 700}); SpaceMouse::Motion motion;
        for (int n = 0; n < hz * 2; ++n)
            motion.step(c, {1, 1, 1}, {50. / hz, 20. / hz}, n == 0 ? 1 : 0, .3, 1. / hz);
        return c;
    };
    const auto a = run(60), b = run(120);
    REQUIRE(a.distance() < 300);
    REQUIRE((a.target() - QVector3D()).length() > 20);
    REQUIRE(std::abs(a.yaw() + 45) > 5);
    REQUIRE(std::abs(a.distance() / b.distance() - 1) < .01);
    REQUIRE((a.target() - b.target()).length() < 2);
    SpaceMouse::Motion stopped;
    auto c = a;
    stopped.step(c, {}, {}, 0, .3, .01);
    REQUIRE(c.target() == a.target());
    REQUIRE(c.distance() == a.distance());
    stopped.step(c, {}, {}, 0, .3, std::numeric_limits<double>::quiet_NaN());
    REQUIRE(c.distance() == a.distance());
}
TEST_CASE("SpaceMouse owns shortcuts only during viewport activation and restores input", "[spacemouse]") {
    app(); Fixture f;
    QSettings s; s.setValue("spacemouse/enabled", true); s.setValue("spacemouse/native", false);
    auto* layout = new QVBoxLayout(&f.window);
    auto* viewport = new cc::render::Viewport(cc::render::GraphicsApi::OpenGL, &f.window);
    layout->addWidget(viewport);
    f.window.resize(800, 600); f.window.activateWindow();
    cc::ui::SpaceMouse nav(viewport, &f.window);
    const auto wait = [](int ms) { QEventLoop loop; QTimer::singleShot(ms, &loop, &QEventLoop::quit); loop.exec(); };
    wait(100);
    auto* view = viewport->view();
    int shortcutCalls = 0;
    auto host = f.host(); host.view = view;
    cc::ui::KeyBindings keys(&f.window, std::move(host));
    add(keys, "space-conflict", "D", shortcutCalls);
    const QPoint pos(view->width()/2, view->height()/2);
    const auto mouse = [&](QEvent::Type type) {
        QCursor::setPos(view->mapToGlobal(pos));
        QMouseEvent e(type, pos, pos, view->mapToGlobal(pos), Qt::ForwardButton,
                      type == QEvent::MouseButtonPress ? Qt::ForwardButton : Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(view, &e);
    };
    const auto key = [&](QEvent::Type type, int k) { QKeyEvent e(type, k, Qt::NoModifier); QApplication::sendEvent(view, &e); };
    INFO("owner active " << f.window.isActiveWindow() << " size " << view->width() << "x" << view->height()
         << " focus " << (QApplication::focusWidget() ? QApplication::focusWidget()->metaObject()->className() : "none"));
    mouse(QEvent::MouseButtonPress);
    INFO("cursor " << QCursor::pos().x() << "," << QCursor::pos().y() << " widget "
         << (QApplication::widgetAt(QCursor::pos()) ? QApplication::widgetAt(QCursor::pos())->objectName().toStdString() : "none"));
    REQUIRE(nav.active());
    REQUIRE(qApp->property("spaceMouseActive").toBool());
    const auto before = view->camera();
    key(QEvent::KeyPress, Qt::Key_D); key(QEvent::KeyPress, Qt::Key_Shift);
    wait(100);
    REQUIRE(shortcutCalls == 0);
    REQUIRE(view->camera().target() != before.target());
    REQUIRE(view->camera().distance() < before.distance());
    mouse(QEvent::MouseButtonRelease);
    REQUIRE_FALSE(nav.active());
    REQUIRE_FALSE(qApp->property("spaceMouseActive").toBool());
    key(QEvent::KeyPress, Qt::Key_D); REQUIRE(shortcutCalls == 1);
    const auto after = view->camera(); wait(50);
    REQUIRE(view->camera().target() == after.target());
    REQUIRE(view->camera().distance() == after.distance());
    mouse(QEvent::MouseButtonPress); REQUIRE(nav.active());
    key(QEvent::KeyPress, Qt::Key_Escape); REQUIRE_FALSE(nav.active());
    s.setValue("spacemouse/toggle", true); nav.reload();
    mouse(QEvent::MouseButtonPress); mouse(QEvent::MouseButtonRelease); REQUIRE(nav.active());
    QEvent blur(QEvent::ApplicationDeactivate); QApplication::sendEvent(qApp, &blur);
    REQUIRE_FALSE(nav.active());
    s.setValue("spacemouse/keyboard", true); s.setValue("spacemouse/toggle", false); nav.reload();
    key(QEvent::KeyPress, Qt::Key_I); REQUIRE(nav.active());
    key(QEvent::KeyRelease, Qt::Key_I); REQUIRE_FALSE(nav.active());
    auto* field = new QLineEdit(&f.window); layout->addWidget(field); field->setFocus(); wait(20);
    key(QEvent::KeyPress, Qt::Key_I); REQUIRE_FALSE(nav.active());
    field->clearFocus();
    s.setValue("spacemouse/enabled", false); nav.reload();
    mouse(QEvent::MouseButtonPress); REQUIRE_FALSE(nav.active());
}
