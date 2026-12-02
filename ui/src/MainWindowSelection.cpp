#include "cc/ui/MainWindow.h"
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

QAction* MainWindow::commandNamed(const QString& id) const
{
    QAction* any = nullptr;
    for (QAction* a : findChildren<QAction*>(id)) {
        if (a->property("pending").toBool())
            continue;
        if (a->isEnabled())
            return a;
        any = a;
    }
    return any;
}

void MainWindow::deleteSelection()
{
    using cc::doc::Json;
    if (m_sketch) {   // as its Delete key
        QKeyEvent key(QEvent::KeyPress, Qt::Key_Delete, Qt::NoModifier);
        m_sketch->keyPress(&key);
        return;
    }
    auto* view = m_viewport->view();
    Json bodies = Json::array(), faces = Json::array();
    bool other = false;
    const auto& scene = view->scene();
    for (const cc::render::SelectionItem& s : scene.selection) {
        const int i = scene.indexOf(s.object);
        std::string bodyId, path;
        cc::doc::splitObjectId(s.object, bodyId, path);
        if (s.kind == cc::render::PickKind::Body) {
            bodies.push_back(bodyId);
        } else if (s.kind == cc::render::PickKind::Face && i >= 0 && size_t(s.index) < scene.objects()[size_t(i)].mesh->faces.size()) {
            faces.push_back({{"body", bodyId}, {"kind", "face"}, {"topo", scene.objects()[size_t(i)].mesh->faces[size_t(s.index)].topoIndex}});
        } else {
            other = true;
        }
    }
    std::vector<std::string> features;
    for (const std::string& id : view->referenceSelection())
        for (const char* prefix : {"plane:", "axis:", "point:"})
            if (id.rfind(prefix, 0) == 0)
                features.push_back(id.substr(std::strlen(prefix)));
    if (bodies.empty() && faces.empty() && features.empty()) {
        showStatus(other ? tr("Bodies, faces and construction geometry can be deleted") : tr("Select what to delete"));
        return;
    }
    m_doc->beginTransaction("Delete");
    try {
        if (!bodies.empty())
            m_doc->apply("feature.add", {{"type", "remove"}, {"data", {{"bodies", bodies}}}});
        if (!faces.empty())
            m_doc->apply("feature.add", {{"type", "delete_face"}, {"data", {{"faces", faces}}}});
        for (const std::string& id : features)
            m_doc->apply("feature.delete", {{"feature", id}});
        m_doc->commitTransaction();
    } catch (const cc::doc::OpError& e) {
        m_doc->abortTransaction();
        showStatus(QString::fromUtf8(e.what()), 8000);
        return;
    }
    view->scene().selection.clear();
    view->setReferenceSelection({});
    m_viewport->sceneChanged();
}

void MainWindow::showMarkingMenu(const QPoint& global, QPointF logical)
{
    using cc::doc::Json;
    if (m_marking) {   // (it should have had this press itself)
        m_marking->close();
        m_marking = nullptr;
        return;
    }
    auto* view = m_viewport->view();
    auto& scene = view->scene();
    std::array<QAction*, 8> around{};
    std::vector<QAction*> list;
    auto* holder = new QObject(this);   // what's made just for this menu goes with it
    auto make = [&](const QString& text, const QString& icon, std::function<void()> run) {
        auto* a = new QAction(theme::icon(icon), text, holder);
        connect(a, &QAction::triggered, this, std::move(run));
        return a;
    };
    auto add = [&](const QString& id) {
        if (QAction* a = commandNamed(id); a && a->isEnabled())
            list.push_back(a);
    };

    // Select Other: the list of what's under the cursor (SolidCraft's), when there's more than the one a click takes.
    const QPoint at = global;
    auto selectOther = [&] {
        if (!m_sketch && view->selectOtherList(logical).size() > 1)
            list.push_back(make(tr("Select Other..."), "select", [this, at, logical] { showSelectOther(at, logical); }));
    };
    if (m_feature) {
        // A command is open: finish it or leave it.
        around[0] = make(tr("OK"), "finish", [this] { if (m_feature) m_feature->ok(); });
        around[4] = make(tr("Cancel"), "close", [this] { if (m_feature) m_feature->cancel(); });
        selectOther();
    } else if (m_tool) {
        around[0] = make(tr("Close"), "close", [this] { endTool(); });
    } else {
        // (Right-clicking something not selected has selected it, the view's own rule: the menu is about it.)
        // Around it: the same places in the model and in a sketch, so a flick stays where it was.
        const QString last = m_lastCommand ? m_lastCommand->text().remove('&') : QString();
        QAction* repeat = make(last.isEmpty() ? tr("Repeat") : tr("Repeat %1").arg(last),
                               m_lastCommand ? QString() : QStringLiteral("undo"), [this] {
            if (m_lastCommand && m_lastCommand->isEnabled())
                m_lastCommand->trigger();
        });
        repeat->setProperty("keybindName", "Repeat");
        if (m_lastCommand)
            repeat->setIcon(m_lastCommand->icon());
        else
            repeat->setEnabled(false);
        around[0] = repeat;
        around[1] = commandNamed("delete");
        around[3] = commandNamed("undo");
        around[4] = commandNamed("redo");
        if (m_sketch) {
            around[2] = commandNamed("line");
            around[5] = commandNamed("2_point_rectangle");
            around[6] = commandNamed("center_diameter_circle");
            around[7] = commandNamed("sketch_dimension");
            add("finish_sketch");
            add("trim");
            add("offset");
            add("project");
            add("measure");
            add("change_parameters");
        } else {
            const bool assembly = m_doc && m_doc->definition()->isAssembly();
            around[2] = commandNamed(assembly ? "joint" : "press_pull");
            around[5] = commandNamed(assembly ? "insert_into_current_design" : "move_copy");
            around[6] = commandNamed(assembly ? "drive_joints" : "hole");
            around[7] = commandNamed(assembly ? "as_built_joint" : "create_sketch");
            selectOther();
            // The list: what suits the selection.
            bool face = false, edge = false, body = false;
            std::string bodyId, occurrencePath;
            Json faceAt;
            for (const cc::render::SelectionItem& s : scene.selection) {
                std::string path;
                cc::doc::splitObjectId(s.object, bodyId, path);
                if (!path.empty())
                    occurrencePath = path;
                face = face || s.kind == cc::render::PickKind::Face;
                edge = edge || s.kind == cc::render::PickKind::Edge;
                body = body || s.kind == cc::render::PickKind::Body;
                const int i = scene.indexOf(s.object);
                if (s.kind == cc::render::PickKind::Face && i >= 0 && size_t(s.index) < scene.objects()[size_t(i)].mesh->faces.size())
                    faceAt = {{"body", bodyId}, {"face", scene.objects()[size_t(i)].mesh->faces[size_t(s.index)].topoIndex}};
            }
            std::string datumPlane, sketchRef, jointRef;
            for (const std::string& id : view->referenceSelection()) {
                if (id.rfind("plane:", 0) == 0)
                    datumPlane = id.substr(6);
                else if (id.rfind("origin:", 0) == 0 && id.size() == 9)
                    datumPlane = id.substr(7);
                else if (id.rfind("sketch:", 0) == 0)
                    sketchRef = id.substr(7, id.find('/') - 7);
                else if (id.rfind("joint:", 0) == 0)
                    jointRef = id.substr(6, id.find_first_of("@#") - 6);
            }
            if (!jointRef.empty()) {
                const auto f = m_doc ? m_doc->definition()->feature(jointRef) : nullptr;
                if (f && f->type == "joint") {
                    const bool locked = f->data.value("locked", false);
                    list.push_back(make(locked ? tr("Unlock") : tr("Lock"), locked ? "joint-unlock" : "joint-lock",
                                        [this, jointRef, locked] { op("joint.lock", {{"joint", jointRef}, {"locked", !locked}}); }));
                }
            }
            if (edge) {
                add("fillet");
                add("chamfer");
            }
            if (scene.selection.size() == 1 && face && !faceAt.is_null() && !assembly) {
                list.push_back(make(tr("Create Sketch"), "sketch", [this, faceAt] {
                    createSketch(faceAt);
                }));
            }
            if (!datumPlane.empty() && !assembly)
                list.push_back(make(tr("Create Sketch"), "sketch", [this, datumPlane] { createSketch(Json(datumPlane)); }));
            if (!sketchRef.empty()) {
                const auto feature = m_doc ? m_doc->definition()->feature(sketchRef) : nullptr;
                if (feature && (feature->type == "helix" || (feature->type == "projected_curve" || feature->type == "curve"))) {
                    list.push_back(make(tr("Edit Feature"), feature->type.c_str(), [this, sketchRef] { editFeature(sketchRef); }));
                    const std::string key = feature->type + ":" + sketchRef;
                    list.push_back(make(tr("Hide Curve"), "eye", [this, key] { setVisibility(key, 0); }));
                } else {
                    list.push_back(make(tr("Edit Sketch"), "sketch", [this, sketchRef] { editSketch(sketchRef); }));
                    list.push_back(make(tr("Hide Sketch"), "eye", [this, sketchRef] { setVisibility("sketch:" + sketchRef, 0); }));
                }
            }
            if (!bodyId.empty()) {
                list.push_back(make(tr("Hide Body"), "eye", [this, bodyId] {
                    setVisibility("body:" + bodyId, 0);
                    m_viewport->scene().selection.clear();
                    m_viewport->sceneChanged();
                }));
                add("appearance");
            }
            if (!occurrencePath.empty())   // (a body of a placed component: Fusion's Replace Component, on it)
                list.push_back(make(tr("Replace Component..."), "replace-component", [this, occurrencePath] {
                    QMetaObject::invokeMethod(this, [this, occurrencePath] { replaceComponent(occurrencePath); }, Qt::QueuedConnection);
                }));
            add("measure");
            if (scene.selection.empty() && view->referenceSelection().empty()) {
                add("fit");
                add("home");
                add("change_parameters");
                add("command_search");
            }
        }
    }
    if (m_keybindings) {
        QList<QAction*> actions;
        for (auto* a : around) if (a) actions << a;
        for (auto* a : list) if (a) actions << a;
        if (m_keybindings->menuActions(actions, "view")) { delete holder; return; }
    }
    auto* menu = new MarkingMenu(this, around, list);
    holder->setParent(menu);
    m_marking = menu;
    menu->open(global);
}

QString MainWindow::pickName(const cc::render::PickHit& h) const
{
    using cc::render::HitKind;
    const auto def = m_doc ? m_doc->definition() : nullptr;
    auto featureName = [&](const std::string& id) {
        const auto f = def ? def->feature(id) : nullptr;
        return QString::fromStdString(f ? f->name : id);
    };
    QString text;
    if (h.model()) {
        std::string body, path;
        cc::doc::splitObjectId(h.item.object, body, path);
        const QString bodyName = QString::fromStdString(m_last ? m_last->bodyName(body) : body);
        const auto& scene = m_viewport->scene();
        const int oi = scene.indexOf(h.item.object);
        const auto* mesh = oi >= 0 ? scene.objects()[size_t(oi)].mesh.get() : nullptr;
        const size_t i = size_t(h.item.index);
        switch (h.item.kind) {
        case cc::render::PickKind::Face:
            text = tr("Face %1 of %2").arg(mesh && i < mesh->faces.size() ? int(mesh->faces[i].topoIndex) + 1 : h.item.index + 1).arg(bodyName);
            break;
        case cc::render::PickKind::Edge:
            text = tr("Edge %1 of %2").arg(mesh && i < mesh->edges.size() ? int(mesh->edges[i].topoIndex) + 1 : h.item.index + 1).arg(bodyName);
            break;
        case cc::render::PickKind::Vertex: text = tr("Vertex %1 of %2").arg(h.item.index + 1).arg(bodyName); break;
        default: text = tr("Body %1").arg(bodyName);
        }
    } else {
        const std::string& r = h.ref;
        auto after = [&](const char* p) { return r.substr(std::strlen(p)); };
        if (r.rfind("origin:", 0) == 0) {
            const std::string o = after("origin:");
            text = o == "O" ? tr("Origin") : o.size() == 1 ? tr("%1 axis").arg(QString::fromStdString(o)) : tr("%1 plane").arg(QString::fromStdString(o));
        } else if (r.rfind("sketch:", 0) == 0) {
            const size_t slash = r.find('/');
            const QString sk = featureName(r.substr(7, slash - 7));
            const std::string what = slash == std::string::npos ? std::string() : r.substr(slash + 1);
            text = what.rfind("point:", 0) == 0 ? tr("Point of %1").arg(sk)
                 : what.rfind("text:", 0) == 0  ? tr("Text of %1").arg(sk)
                                                : tr("Curve of %1").arg(sk);
        } else if (r.rfind("profile:", 0) == 0) {
            const size_t c = r.rfind(':');
            text = tr("Profile %1 of %2").arg(std::atoi(r.c_str() + c + 1) + 1).arg(featureName(r.substr(8, c - 8)));
        } else if (r.rfind("handle:", 0) == 0) {
            text = tr("Handle");
        } else {
            const size_t c = r.find(':');
            text = featureName(c == std::string::npos ? r : r.substr(c + 1));
        }
    }
    if (h.hidden)
        text += tr(" (hidden)");
    return text;
}

void MainWindow::showSelectOther(const QPoint& global, QPointF logical)
{
    auto* view = m_viewport->view();
    const std::vector<cc::render::PickHit> hits = view->selectOtherList(logical);
    if (m_selectOther)
        m_selectOther->close();
    if (hits.empty())
        return;
    // A list at the cursor, in SolidCraft's: 24 px rows, a row a thing. Esc closes it (Esc's layers: the list before the
    // dialog and the selection).
    class SelectOtherList : public QListWidget {
    protected:
        void keyPressEvent(QKeyEvent* e) override
        {
            if (e->key() == Qt::Key_Escape) {
                close();
                return;
            }
            QListWidget::keyPressEvent(e);
        }
    };
    auto* list = new SelectOtherList;
    list->setWindowFlags(Qt::Popup | Qt::FramelessWindowHint);
    list->setAttribute(Qt::WA_DeleteOnClose);
    list->setObjectName(QStringLiteral("select:other"));
    list->setMouseTracking(true);
    list->setUniformItemSizes(true);
    list->setToolTip(tr("Select Other: %n thing(s) here", "", int(hits.size())));
    for (const cc::render::PickHit& h : hits) {
        auto* item = new QListWidgetItem(pickName(h), list);
        item->setSizeHint(QSize(0, 24));
        item->setToolTip(h.model() ? QString::fromStdString(h.item.object) : QString::fromStdString(h.ref));
    }
    const int rows = std::min<int>(int(hits.size()), 20);
    list->resize(std::max(220, list->sizeHintForColumn(0) + 24), rows * 24 + 4);
    list->move(global + QPoint(8, 8));
    const Qt::KeyboardModifiers mods = QGuiApplication::keyboardModifiers();
    auto hover = [view, hits](int row) {
        if (row >= 0 && size_t(row) < hits.size())
            view->showHover(hits[size_t(row)]);
    };
    connect(list, &QListWidget::currentRowChanged, list, hover);
    connect(list, &QListWidget::itemEntered, list, [list, hover](QListWidgetItem* it) { hover(list->row(it)); });
    auto choose = [this, list, view, hits, mods](QListWidgetItem* it) {
        const int row = list->row(it);
        if (row < 0 || size_t(row) >= hits.size())
            return;
        const cc::render::PickHit hit = hits[size_t(row)];
        list->close();
        if (m_feature) {
            if (!m_feature->pickHit(hit))
                showStatus(tr("The field taking picks doesn't take that"), 3000);
            return;
        }
        view->selectHit(hit, mods);
        m_viewport->sceneChanged();
    };
    connect(list, &QListWidget::itemClicked, list, choose);
    connect(list, &QListWidget::itemActivated, list, choose);
    connect(list, &QObject::destroyed, view, [view] {
        view->setSelectOtherOpen(false);
        view->showHover(std::nullopt);
    });
    m_selectOther = list;
    view->setSelectOtherOpen(true);
    list->show();
    list->setFocus();
}

} // namespace cc::ui
