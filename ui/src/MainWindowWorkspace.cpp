#include "cc/ui/MainWindow.h"
#include "cc/ui/AgentTabBar.h"
#include "cc/ui/DrawingPanel.h"
#include "cc/ui/KeyBindings.h"
#include "cc/ui/Theme.h"
#include "cc/render/Viewport.h"
#include "cc/doc/AgentReservations.h"
#include <QApplication>
#include <QDialog>
#include <QLabel>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QScreen>
#include <QSettings>
#include <QSplitter>
#include <QScopedValueRollback>
#include <algorithm>

namespace cc::ui {
namespace {
QPointer<MainWindow> workspace;
QRect globalRect(QWidget* w) { return {w->mapToGlobal(QPoint(0, 0)), w->size()}; }
std::vector<std::pair<QString, QRect>> dockTargets(const QRect& view)
{
    const int w = std::clamp(view.width() / 5, 72, 116), h = 54, gap = 6;
    const QPoint c = view.center();
    const QRect middle(c.x() - w / 2, c.y() - h / 2, w, h);
    return {{"left", middle.translated(-w-gap, 0)}, {"right", middle.translated(w+gap, 0)},
            {"top", middle.translated(0, -h-gap)}, {"bottom", middle.translated(0, h+gap)}, {"tabs", middle}};
}
class DockGuide : public QWidget {
public:
    explicit DockGuide(QWidget* parent) : QWidget(parent, Qt::ToolTip | Qt::FramelessWindowHint |
        Qt::WindowDoesNotAcceptFocus | Qt::WindowTransparentForInput) {
        setAttribute(Qt::WA_TransparentForMouseEvents);
        setAttribute(Qt::WA_TranslucentBackground);
        setObjectName("workspace:drop_target");
    }
    QRect preview;
    QString mode;
    std::vector<std::pair<QString, QRect>> targets;
protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const QColor accent = theme::pal().accent;
        QColor wash = accent; wash.setAlpha(48);
        p.setPen(QPen(accent, 2)); p.setBrush(wash);
        p.drawRoundedRect(preview.translated(-geometry().topLeft()).adjusted(2, 2, -2, -2), 5, 5);
        if (targets.empty()) {
            p.fillRect(rect(), palette().window()); p.setPen(palette().windowText().color());
            p.drawText(rect(), Qt::AlignCenter, tr("Release to create a new window"));
        }
        for (const auto& [id, bounds] : targets) {
            const auto r = bounds.translated(-geometry().topLeft());
            p.setBrush(id == mode ? accent : palette().window().color());
            p.setPen(QPen(accent, id == mode ? 3 : 1)); p.drawRoundedRect(r, 5, 5);
            p.setPen(id == mode ? theme::inkOn(accent) : palette().windowText().color());
            const QString label = id == "tabs" ? tr("Join tabs") : id == "left" ? tr("Split left") :
                id == "right" ? tr("Split right") : id == "top" ? tr("Split above") : tr("Split below");
            p.drawText(r, Qt::AlignCenter, label);
        }
    }
};
}

MainWindow* MainWindow::currentPane()
{
    if (!workspace) return nullptr;
    return workspace->m_scriptPane ? workspace->m_scriptPane.data() : workspace->activePane();
}

MainWindow* MainWindow::activePane() const
{
    return m_workspaceRoot->m_activePane ? m_workspaceRoot->m_activePane.data() : m_workspaceRoot;
}

MainWindow* MainWindow::paneById(int id) const
{
    for (const auto& pane : m_workspaceRoot->m_workspacePanes) if (pane && pane->m_paneId == id) return pane;
    return nullptr;
}

void MainWindow::activatePane()
{
    workspace = m_workspaceRoot;
    m_workspaceRoot->m_activePane = this;
}

std::vector<std::shared_ptr<cc::doc::Document>> MainWindow::documents() const
{
    std::vector<std::shared_ptr<cc::doc::Document>> out;
    for (const auto& pane : m_workspaceRoot->m_workspacePanes)
        if (pane) out.insert(out.end(), pane->m_shown.begin(), pane->m_shown.end());
    return out;
}

MainWindow* MainWindow::documentPane(const cc::doc::Document* doc) const
{
    for (const auto& pane : m_workspaceRoot->m_workspacePanes)
        if (pane)
            for (const auto& shown : pane->m_shown)
                if (shown.get() == doc) return pane;
    return nullptr;
}

MainWindow* MainWindow::scriptWindow() const
{
    const auto* root = m_workspaceRoot;
    if (root->m_scriptPane) return root->m_scriptPane;
    if (root->m_scriptEntry && root->m_scriptDocument)
        if (auto* pane = documentPane(root->m_scriptDocument.get())) return pane;
    return activePane();
}

MainWindow* MainWindow::paneForObject(QObject* object)
{
    // Native ViewWindows do not have the widget container in their QObject ancestry.
    if (workspace && qobject_cast<QWindow*>(object))
        for (const auto& pane : workspace->m_workspacePanes)
            if (pane && pane->m_viewport)
                for (int i = 0; i < 4; ++i)
                    if (pane->m_viewport->pane(i) == object) return pane;
    for (auto* at = object; at; at = at->parent())
        if (auto* pane = qobject_cast<MainWindow*>(at)) return pane;
    return nullptr;
}

bool MainWindow::ownsInput(QObject* object, QEvent* event) const
{
    if ((object == this || object == m_workspaceSplit) &&
        (event->type() == QEvent::KeyPress || event->type() == QEvent::KeyRelease || event->type() == QEvent::ShortcutOverride) &&
        activePane()->window() == window()) return activePane() == this;
    // A native top-level event reaches the window before Qt forwards it to its child editor.
    if (object == window()->windowHandle()) {
        if (auto* mouse = dynamic_cast<QMouseEvent*>(event)) {
            const auto pos = mouse->globalPosition().toPoint();
            for (const auto& pane : m_workspaceRoot->m_workspacePanes)
                if (pane && pane->window() == window() && pane->m_paneContent && globalRect(pane->m_paneContent).contains(pos))
                    return pane == this;
        }
        return activePane() == this;
    }
    return paneForObject(object) == this;
}

void MainWindow::saveDocumentView()
{
    if (!m_doc) return;
    const auto& c = m_viewport->camera();
    m_docViews[m_doc.get()] = {m_browser->viewState(), c.target(), c.distance(), c.yaw(), c.pitch(), c.roll(), c.projection(),
                             m_viewport->scene().selection, m_viewport->view()->referenceSelection()};
}

bool MainWindow::canMoveDocument(const std::shared_ptr<cc::doc::Document>& doc)
{
    const auto held = cc::doc::agentReservation(*doc);
    if (doc->inTransaction() || (!held.is_null() && held.value("running", false) && !m_scriptViewDepth) || m_updating || m_busyRequested ||
        (doc == m_doc && (m_tool || m_feature || m_sketch || m_pickingSketchPlane || m_drawing->isVisible()))) {
        showStatus(tr("Finish the active tool, transaction or agent step before moving this tab."), 6000);
        return false;
    }
    for (auto* dialog : findChildren<QDialog*>())
        if (dialog->isVisible()) {
            showStatus(tr("Close this editor's dialog before moving its tab."), 6000);
            return false;
        }
    return true;
}

MainWindow* MainWindow::createPane(MainWindow* host, const QString& mode, QPoint position)
{
    auto* root = m_workspaceRoot;
    if (mode != "window") {
        if (host->m_splitHost) return host->m_splitHost;
        if (host->m_splitPeer) return host->m_splitPeer;
    }
    auto* pane = new MainWindow(root->m_graphicsApi, nullptr, root);
    pane->setPython(root->m_pythonRun, root->m_pythonEval);
    pane->setScriptEntry(root->m_scriptEntry);
    {
        QScopedValueRollback<bool> syncing(root->m_syncCommands, true);
        for (const auto& [id, command] : root->m_workspaceCommands)
            pane->addCommand(id, command.label, command.icon, command.key, command.run, command.group);
    }
    if (root->m_initializePane) root->m_initializePane(pane);
    if (mode == "window") {
        if (position.isNull()) position = mapToGlobal(QPoint(60, 60));
        QScreen* screen = QGuiApplication::screenAt(position);
        if (!screen) screen = QGuiApplication::primaryScreen();
        const QRect available = screen->availableGeometry();
        const QSize size(std::min(1200, available.width()), std::min(850, available.height()));
        position.setX(std::clamp(position.x() - 120, available.left(), available.right() - size.width() + 1));
        position.setY(std::clamp(position.y() - 18, available.top(), available.bottom() - size.height() + 1));
        pane->setGeometry({position, size});
    } else {
        const bool vertical = mode == "top" || mode == "bottom";
        host->m_workspaceSplit = new QSplitter(vertical ? Qt::Vertical : Qt::Horizontal, host);
        host->m_workspaceSplit->setObjectName("workspace:splitter");
        host->m_workspaceSplit->setChildrenCollapsible(false);
        // Move the live viewport directly to its new parent. takeCentralWidget()
        // briefly makes it a top-level window. Windows can then keep its screen
        // position as a child offset, shifting picks even after the split closes.
        auto* content = host->m_paneContent;
        content->setParent(host->m_workspaceSplit);
        host->setCentralWidget(host->m_workspaceSplit);
        pane->setParent(host->m_workspaceSplit, Qt::Widget);
        pane->setMinimumSize(300, 240);
        content->setMinimumSize(300, 240);
        if (mode == "left" || mode == "top") {
            host->m_workspaceSplit->addWidget(pane);
            host->m_workspaceSplit->addWidget(content);
        } else {
            host->m_workspaceSplit->addWidget(content);
            host->m_workspaceSplit->addWidget(pane);
        }
        host->m_workspaceSplit->setSizes({1000, 1000});
        host->m_splitPeer = pane;
        pane->m_splitHost = host;
    }
    pane->show();
    return pane;
}

bool MainWindow::moveDocument(std::shared_ptr<cc::doc::Document> doc, const QString& destination,
                              MainWindow* target, QPoint position)
{
    auto* source = documentPane(doc.get());
    if (!source || !source->canMoveDocument(doc)) return false;
    auto* root = m_workspaceRoot;
    const bool wasChanging = root->m_workspaceChanging;
    QScopedValueRollback<bool> changing(root->m_workspaceChanging, true);
    // Switching the source to its neighbour is layout housekeeping, not a scripted tab selection.
    QScopedValueRollback<int> sourceView(source->m_scriptViewDepth, 0);
    QScopedValueRollback<std::shared_ptr<cc::doc::Document>> pinned(root->m_scriptDocument);
    const bool background = destination == "main_background";
    if (destination == "main" || background) target = root;
    else if (destination != "tabs") target = source->createPane(target ? target : source, destination, position);
    if (!target || target == source) return false;
    if (!background && target->m_doc && !target->canMoveDocument(target->m_doc)) return false;
    source->saveDocumentView();
    const auto view = source->m_docViews.find(doc.get());
    if (view != source->m_docViews.end()) target->m_docViews[doc.get()] = view->second;
    if (source->m_doc == doc) {
        doc->setResultCallback(nullptr);
        doc->setAssemblyListener(nullptr);
        doc->setPositionPrompt(nullptr);
        source->m_doc.reset();
    }
    std::erase(source->m_shown, doc);
    source->m_docViews.erase(doc.get());
    if (!source->m_doc) {
        if (!source->m_shown.empty()) source->setDocument(source->m_shown.front(), true);
        else {
            source->m_last.reset();
            source->m_viewport->setScene({}, false);
        }
    }
    if (background) {
        // Closing a secondary window must not finish the main editor's tool, take its
        // reservation or switch the user's active document. Return these as inactive tabs.
        target->m_shown.push_back(doc);
        target->registerDocument(doc);
        target->updateTabs();
    } else {
        target->setDocument(doc);
        target->activatePane();
    }
    source->updateTitle();
    root->removeEmptyPane(source);
    root->m_workspaceChanging = wasChanging;
    root->persistSession();
    return true;
}

void MainWindow::removeEmptyPane(MainWindow* pane)
{
    if (!pane || !pane->m_shown.empty()) return;
    if (pane == m_workspaceRoot || pane->m_splitPeer) {
        pane->newDocument();
        return;
    }
    if (auto* host = pane->m_splitHost.data()) {
        auto* split = host->m_workspaceSplit;
        pane->hide();
        pane->setParent(nullptr, Qt::Window);
        host->m_paneContent->setParent(host);
        host->setCentralWidget(host->m_paneContent);
        host->m_workspaceSplit = nullptr;
        host->m_splitPeer.clear();
        pane->m_splitHost.clear();
        split->deleteLater();
    }
    std::erase_if(m_workspaceRoot->m_workspacePanes, [pane](const auto& p) { return !p || p == pane; });
    pane->hide();
    pane->deleteLater();
}

bool MainWindow::returnPaneDocuments()
{
    auto* root = m_workspaceRoot;
    std::vector<std::shared_ptr<cc::doc::Document>> all = m_shown;
    if (m_splitPeer) all.insert(all.end(), m_splitPeer->m_shown.begin(), m_splitPeer->m_shown.end());
    for (const auto& doc : all)
        if (!documentPane(doc.get())->canMoveDocument(doc)) return false;
    // Move the peer first; the last host tab can then remove the empty detached window.
    std::reverse(all.begin(), all.end());
    for (const auto& doc : all)
        if (!moveDocument(doc, "main_background")) return false;
    root->show();
    root->raise();
    return true;
}

void MainWindow::addTabLayoutActions(QMenu& menu, const std::shared_ptr<cc::doc::Document>& doc)
{
    menu.addSeparator();
    for (const auto& item : std::vector<std::pair<QString, QString>>{{"right", tr("Split Right")}, {"bottom", tr("Split Below")},
                                                                  {"window", tr("Move to New Window")}, {"main", tr("Move to Main Window")}}) {
        auto* action = menu.addAction(item.second, this, [this, doc, mode = item.first] { moveDocument(doc, mode); });
        action->setObjectName("doc:move_" + item.first);
        action->setEnabled(item.first != "main" || this != m_workspaceRoot);
    }
}

void MainWindow::tabDrag(const QString& id, const QPoint& global, int phase)
{
    auto* root = m_workspaceRoot;
    if (phase == 3) {
        if (root->m_tabDropGuide) root->m_tabDropGuide->hide();
        root->m_tabDragSource.clear();
        return;
    }
    if (phase == 0) { root->m_tabDragSource = this; root->m_tabDragDocument = id; }
    root->m_tabDropTarget.clear();
    root->m_tabDropMode = "window";
    QRect preview(global + QPoint(12, 12), QSize(280, 42)), guideBounds = preview;
    std::vector<std::pair<QString, QRect>> targets;
    QWidget* under = QApplication::widgetAt(global);
    QWidget* top = under ? under->window() : nullptr;
    // The transparent preview and native viewport containers are not destination windows.
    // Only trust widgetAt's top-level if it is an actual editor window.
    const bool editorWindow = std::any_of(root->m_workspacePanes.begin(), root->m_workspacePanes.end(),
        [top](const auto& p) { return p && p->window() == top; });
    if (!editorWindow) top = nullptr;
    auto candidates = root->m_workspacePanes;
    std::stable_sort(candidates.begin(), candidates.end(), [root](const auto& a, const auto& b) {
        return a && b && a->window() == root->activePane()->window() && b->window() != root->activePane()->window();
    });
    for (const auto& pane : candidates) {
        if (!pane || !pane->isVisible() || !pane->m_paneContent) continue;
        if (top && pane->window() != top) continue;
        const QRect rect = globalRect(pane->m_paneContent);
        if (!rect.contains(global)) continue;
        root->m_tabDropTarget = pane;
        const QRect view = globalRect(pane->m_viewport);
        QString mode = "tabs";
        if (view.contains(global) && !pane->m_splitHost && !pane->m_splitPeer) {
            // Large quarter-width/height regions, plus explicit targets at the centre.
            const double x = double(global.x() - view.left()) / std::max(1, view.width());
            const double y = double(global.y() - view.top()) / std::max(1, view.height());
            const double nearest = std::min({x, 1-x, y, 1-y});
            if (nearest <= .28) mode = nearest == x ? "left" : nearest == 1-x ? "right" : nearest == y ? "top" : "bottom";
            targets = dockTargets(view);
            for (const auto& [id, bounds] : targets) if (bounds.contains(global)) { mode = id; break; }
        }
        if (pane->m_splitHost || pane->m_splitPeer) mode = "tabs";
        root->m_tabDropMode = mode;
        preview = rect;
        guideBounds = rect;
        if (mode == "right") preview.setLeft(rect.center().x());
        if (mode == "left") preview.setRight(rect.center().x());
        if (mode == "bottom") preview.setTop(rect.center().y());
        if (mode == "top") preview.setBottom(rect.center().y());
        if (targets.empty()) targets.push_back({"tabs", QRect(view.center() - QPoint(58, 27), QSize(116, 54))});
        break;
    }
    if (phase == 2) {
        if (root->m_tabDropGuide) root->m_tabDropGuide->hide();
        root->m_tabDragSource.clear();
        for (const auto& doc : documents())
            if (QString::number(qulonglong(reinterpret_cast<quintptr>(doc.get())), 16) == id) {
                moveDocument(doc, root->m_tabDropMode, root->m_tabDropTarget, global);
                break;
            }
        return;
    }
    if (!root->m_tabDropGuide) {
        root->m_tabDropGuide = new DockGuide(root);
    }
    auto* guide = static_cast<DockGuide*>(root->m_tabDropGuide.data());
    guide->preview = preview; guide->mode = root->m_tabDropMode; guide->targets = targets;
    root->m_tabDropGuide->setGeometry(guideBounds);
    root->m_tabDropGuide->update();
    root->m_tabDropGuide->show();
}

nlohmann::json MainWindow::workspaceState() const
{
    nlohmann::json panes = nlohmann::json::array();
    for (const auto& pane : m_workspaceRoot->m_workspacePanes) {
        if (!pane) continue;
        nlohmann::json docs = nlohmann::json::array();
        for (const auto& doc : pane->m_shown)
            docs.push_back({{"uuid", doc->definition()->uuid}, {"name", doc->definition()->name}, {"path", doc->path().string()}, {"active", doc == pane->m_doc}});
        const auto rect = globalRect(pane->m_paneContent);
        const auto tabs = globalRect(pane->m_docTabs);
        const auto view = globalRect(pane->m_viewport);
        const auto* host = pane->m_splitHost ? pane->m_splitHost.data() : pane.data();
        panes.push_back({{"id", pane->m_paneId}, {"window", host->m_paneId}, {"documents", docs},
                         {"rect", {rect.x(), rect.y(), rect.width(), rect.height()}},
                         {"tabs_rect", {tabs.x(), tabs.y(), tabs.width(), tabs.height()}},
                         {"view_rect", {view.x(), view.y(), view.width(), view.height()}}, {"detached", host != m_workspaceRoot}});
    }
    return {{"active", activePane()->m_paneId}, {"panes", panes}, {"dragging", bool(m_workspaceRoot->m_tabDragSource)},
            {"drop", m_workspaceRoot->m_tabDropMode.toStdString()}};
}

QPixmap MainWindow::grabWorkspace()
{
    QWidget* top = window();
    QPixmap all = top->grab();
    QPainter painter(&all);
    for (const auto& pane : m_workspaceRoot->m_workspacePanes) {
        if (!pane || pane->window() != top || !pane->m_viewport->isVisible()) continue;
        auto* view = pane->m_viewport;
        const auto image = view->grabFramebuffer();
        if (image.isNull()) continue;
        painter.drawImage(QRect(top->mapFromGlobal(view->mapToGlobal(QPoint(0, 0))), view->size()), image);
        for (auto* w : view->findChildren<QWidget*>(Qt::FindDirectChildrenOnly))
            if (w->isVisible() && qstrcmp(w->metaObject()->className(), "QWindowContainer") != 0)
                w->render(&painter, top->mapFromGlobal(w->mapToGlobal(QPoint(0, 0))));
    }
    return all;
}

QString MainWindow::workspaceRestartGuard() const
{
    for (const auto& pane : m_workspaceRoot->m_workspacePanes) {
        if (!pane) continue;
        if (pane->m_scriptEntry || pane->m_busyRequested || pane->m_updating)
            return tr("An agent or document update is still running. Restart when it finishes.");
        if (pane->m_tool || pane->m_feature || pane->m_sketch || pane->m_pickingSketchPlane || QApplication::activeModalWidget())
            return tr("Finish or cancel the open tool or dialog before restarting.");
        for (auto* dialog : pane->findChildren<QDialog*>())
            if (dialog->isVisible() && dialog->objectName() != "updater:dialog")
                return tr("Finish or close the other open dialogs before restarting.");
    }
    for (const auto& doc : documents()) {
        if (doc->inTransaction()) return tr("Finish the open transaction before restarting.");
        if (doc->positionPending()) return tr("Capture or revert moved assembly positions before restarting.");
    }
    return {};
}

void MainWindow::persistWorkspace()
{
    nlohmann::json layout = nlohmann::json::array();
    for (const auto& pane : m_workspacePanes) {
        if (!pane) continue;
        nlohmann::json paths = nlohmann::json::array();
        for (const auto& doc : pane->m_shown)
            if (!doc->modified() && !doc->path().empty()) paths.push_back(doc->path().string());
        const QRect rect = pane->geometry();
        auto* host = pane->m_splitHost.data();
        const bool first = host && host->m_workspaceSplit->indexOf(pane) == 0;
        const QString mode = host ? (host->m_workspaceSplit->orientation() == Qt::Horizontal ? (first ? "left" : "right") : (first ? "top" : "bottom")) : "window";
        nlohmann::json sizes = nlohmann::json::array();
        if (pane->m_workspaceSplit) for (int size : pane->m_workspaceSplit->sizes()) sizes.push_back(size);
        layout.push_back({{"id", pane->m_paneId}, {"host", host ? host->m_paneId : -1}, {"mode", mode.toStdString()},
                          {"files", paths}, {"active", pane->m_doc ? pane->m_doc->path().string() : std::string()},
                          {"focused", activePane() == pane}, {"sizes", sizes}, {"geometry", {rect.x(), rect.y(), rect.width(), rect.height()}}});
    }
    QSettings().setValue("session/workspace", QByteArray::fromStdString(layout.dump()));
}

void MainWindow::restoreWorkspace() try
{
    const auto layout = nlohmann::json::parse(QSettings().value("session/workspace").toByteArray().toStdString(), nullptr, false);
    if (!layout.is_array()) return;
    QScopedValueRollback<bool> changing(m_workspaceChanging, true);
    std::map<int, MainWindow*> panes{{0, this}};
    MainWindow* focused = this;
    for (const auto& saved : layout) {
        if (!saved.is_object() || !saved.contains("files") || !saved["files"].is_array()) continue;
        const int id = saved.value("id", 0);
        MainWindow* pane = id == 0 ? this : nullptr;
        std::vector<std::shared_ptr<cc::doc::Document>> found;
        for (const auto& file : saved["files"])
            if (file.is_string())
                if (auto doc = openDesign(file.get<std::string>())) found.push_back(doc);
        if (found.empty()) continue;
        if (!pane) {
            const int host = saved.value("host", -1);
            auto it = panes.find(host);
            pane = createPane(it != panes.end() ? it->second : this,
                              it != panes.end() ? QString::fromStdString(saved.value("mode", "right")) : "window", {});
            panes[id] = pane;
            const auto geometry = saved.value("geometry", nlohmann::json::array());
            if (host < 0 && geometry.is_array() && geometry.size() == 4 &&
                std::all_of(geometry.begin(), geometry.end(), [](const auto& v) { return v.is_number_integer(); })) {
                QRect rect(geometry[0].get<int>(), geometry[1].get<int>(), std::clamp(geometry[2].get<int>(), 400, 8000),
                           std::clamp(geometry[3].get<int>(), 300, 8000));
                // A disconnected monitor must not strand the restored window off-screen.
                QScreen* screen = QGuiApplication::screenAt(rect.center());
                if (!screen) screen = QGuiApplication::primaryScreen();
                const auto available = screen->availableGeometry();
                rect.setSize(rect.size().boundedTo(available.size()));
                rect.moveLeft(std::clamp(rect.x(), available.left(), available.right() - rect.width() + 1));
                rect.moveTop(std::clamp(rect.y(), available.top(), available.bottom() - rect.height() + 1));
                pane->setGeometry(rect);
            }
        }
        for (const auto& doc : found) if (documentPane(doc.get()) != pane) moveDocument(doc, "tabs", pane);
        if (auto doc = openDesign(saved.value("active", "")); doc && documentPane(doc.get()) == pane) pane->setDocument(doc, true);
        if (saved.value("focused", false)) focused = pane;
    }
    for (const auto& saved : layout) {
        if (!saved.is_object()) continue;
        auto it = panes.find(saved.value("id", -1));
        if (it == panes.end() || !it->second->m_workspaceSplit || !saved.contains("sizes")) continue;
        const auto& sizes = saved["sizes"];
        if (sizes.is_array() && sizes.size() == 2 && sizes[0].is_number_integer() && sizes[1].is_number_integer())
            it->second->m_workspaceSplit->setSizes({std::clamp(sizes[0].get<int>(), 1, 20000), std::clamp(sizes[1].get<int>(), 1, 20000)});
    }
    focused->activatePane();
}
catch (const std::exception&) {
    showStatus(tr("The saved window layout could not be restored. Your saved documents are still open."), 10000);
}
} // namespace cc::ui
