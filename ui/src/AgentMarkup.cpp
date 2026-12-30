#include "cc/ui/AgentMarkup.h"
#include "cc/ui/Theme.h"
#include "cc/ui/MainWindow.h"
#include "cc/render/Viewport.h"
#include "cc/doc/Assembly.h"
#include "cc/doc/Document.h"
#include <QApplication>
#include <QButtonGroup>
#include <QClipboard>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QSaveFile>
#include <QShortcut>
#include <QSplitter>
#include <QTabWidget>
#include <QPlainTextEdit>
#include <QTimer>
#include <QToolButton>
#include <QUuid>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>

namespace cc::ui {
using Json = nlohmann::json;
void MainWindow::showAgentMarkup()
{
    if (m_markupDialog) { m_markupDialog->show(); m_markupDialog->raise(); m_markupDialog->activateWindow(); return; }
    if (!m_doc || !m_last) { showStatus(tr("Open a model before creating a markup."), 5000); return; }
    auto* view = m_viewport->view();
    auto image = view->grabFramebuffer(false); // capture the displayed result, never wait for a rebuild or refinement
    if (image.isNull()) { showStatus(tr("The view is not ready to capture yet. Try again in a moment."), 5000); return; }
    image.setDevicePixelRatio(1.);
    if (image.width() > 2048 || image.height() > 2048) image = image.scaled(2048, 2048, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    const auto& camera = view->camera(); const auto at = camera.target();
    const auto def = m_last->definition;
    Json context{{"document", {{"uuid", def->uuid}, {"name", def->name}, {"path", m_doc->path().string()},
        {"generation", m_last->generation}, {"pending_rebuild", m_last->generation != m_doc->generation()}}},
        {"camera", {{"target", {at.x(), at.y(), at.z()}}, {"distance", camera.distance()}, {"yaw", camera.yaw()},
        {"pitch", camera.pitch()}, {"roll", camera.roll()}, {"projection", camera.projection() == cc::render::Camera::Projection::Perspective ? "perspective" : "orthographic"},
        {"viewport", {camera.viewport().width(), camera.viewport().height()}}}},
        {"captured", QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs).toStdString()},
        {"reference_scope", "Captured display mesh and live occurrence placement. Revalidate topology against the current design before editing."}};
    m_markupDialog = new AgentMarkupDialog(m_markupStore, std::move(context), std::move(image), view->scene().objects(), camera, this);
    m_markupDialog->show(); m_markupDialog->raise();
}
Json MainWindow::agentMarkup(const Json& request) { return m_workspaceRoot->m_markupStore->request(request); }
namespace {
QString q(const std::string& s) { return QString::fromStdString(s); }
std::string now() { return QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs).toStdString(); }
void atomicJson(const QString& path, const Json& value) {
    QSaveFile file(path);
    const auto data = QByteArray::fromStdString(value.dump());
    if (data.size() > 1024 * 1024) throw std::runtime_error("This markup contains too much ink. Undo some marks or split it into separate requests.");
    if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size() || !file.commit())
        throw std::runtime_error("Could not save the markup: " + file.errorString().toStdString());
}
QString prompt(const Json& item) {
    return QObject::tr("CleanCAD markup %1 — %2\n%3\n\nRead cc.app.markup(%4) and view its image_path. Geometry references belong to the captured view; check them against the current model before editing.")
        .arg(q(item.value("id", "")), q(item.at("document").value("name", "")), q(item.value("message", "")), q(Json(item.value("id", "")).dump()));
}
}

AgentMarkupStore::AgentMarkupStore(QObject* parent) : QObject(parent)
{
    m_root = QString::fromStdString((cc::doc::Document::defaultRecoveryDir().parent_path() / "agent-markups").string());
    m_worker.setMaxThreadCount(1);
    QTimer::singleShot(0, this, [this] { load(); });
}
AgentMarkupStore::~AgentMarkupStore() { m_worker.waitForDone(); }
void AgentMarkupStore::load()
{
    m_worker.start([this, root = m_root] {
        Json entries = Json::array(); QString error;
        const auto files = QDir(root).entryInfoList({"*.json"}, QDir::Files, QDir::Time);
        for (const auto& info : files) {
            try {
            if (entries.size() >= 512) break;
            if (info.size() > 1024 * 1024) { error = tr("An oversized markup could not be loaded."); continue; }
            QFile file(info.absoluteFilePath());
            if (!file.open(QIODevice::ReadOnly)) { error = tr("A saved markup could not be read."); continue; }
            auto item = Json::parse(file.readAll().toStdString(), nullptr, false);
            if (!item.is_object() || !item.contains("document") || !item["document"].is_object() ||
                !item.contains("id") || !item["id"].is_string() || q(item["id"].get<std::string>()) != info.completeBaseName()) {
                error = tr("A damaged markup was left on disk for recovery."); continue;
            }
            if (QUuid(info.completeBaseName()).isNull() || item.value("schema", 0) != 1 ||
                !item.at("document").at("uuid").is_string() || !item.at("document").at("name").is_string() ||
                !item.at("document").at("path").is_string() || !item.at("message").is_string() || !item.at("reply").is_string() ||
                !item.at("status").is_string()) throw std::runtime_error("Invalid saved markup");
            item["image_path"] = (root + "/" + info.completeBaseName() + ".png").toStdString();
            item["image_available"] = QFile::exists(q(item["image_path"].get<std::string>()));
            entries.push_back(std::move(item));
            } catch (const std::exception&) { error = tr("A damaged markup was left on disk for recovery."); }
        }
        QMetaObject::invokeMethod(this, [this, entries = std::move(entries), error]() mutable {
            m_entries = std::move(entries); m_error = error; m_busy = false; m_loaded = true; emit changed();
        }, Qt::QueuedConnection);
    });
}
Json AgentMarkupStore::state() const
{
    size_t pending = 0;
    for (const auto& item : m_entries) pending += item.value("status", "pending") == "pending";
    return {{"loaded", m_loaded}, {"busy", m_busy}, {"pending", pending}, {"count", m_entries.size()},
            {"error", m_error.toStdString()}, {"root", m_root.toStdString()}};
}
void AgentMarkupStore::write(Json entry, QImage image)
{
    if (m_busy) throw std::runtime_error("The markup inbox is still loading or saving; try again in a moment");
    m_busy = true; m_error.clear(); emit changed();
    m_worker.start([this, entry = std::move(entry), image = std::move(image), root = m_root]() mutable {
        QString error;
        try {
            if (!QDir().mkpath(root)) throw std::runtime_error("Could not create the markup inbox folder");
            const QString base = root + "/" + q(entry.at("id").get<std::string>());
            if (!image.isNull()) {
                QSaveFile png(base + ".png");
                if (!png.open(QIODevice::WriteOnly) || !image.save(&png, "PNG") || !png.commit())
                    throw std::runtime_error("Could not save the marked-up image");
            }
            entry["image_path"] = (base + ".png").toStdString();
            entry["image_available"] = QFile::exists(base + ".png");
            atomicJson(base + ".json", entry);
        } catch (const std::exception& e) { error = QString::fromUtf8(e.what()); }
        QMetaObject::invokeMethod(this, [this, entry = std::move(entry), error]() mutable {
            if (error.isEmpty()) {
                auto found = std::find_if(m_entries.begin(), m_entries.end(), [&](const auto& item) { return item["id"] == entry["id"]; });
                if (found == m_entries.end()) m_entries.insert(m_entries.begin(), std::move(entry));
                else *found = std::move(entry);
            }
            m_busy = false; m_error = error; emit changed();
        }, Qt::QueuedConnection);
    });
}
void AgentMarkupStore::submit(Json entry, QImage image)
{
    if (m_entries.size() >= 512) throw std::runtime_error("The markup inbox is full; delete old entries first");
    entry["schema"] = 1; entry["created"] = now(); entry["status"] = "pending"; entry["reply"] = "";
    write(std::move(entry), std::move(image));
}
Json AgentMarkupStore::request(const Json& request)
{
    const auto op = request.value("op", "list");
    if (op == "state") return state();
    if (op == "list") {
        Json out = Json::array();
        const auto status = request.value("status", "pending"), doc = request.value("document", "");
        for (const auto& item : m_entries) {
            const auto& document = item.at("document");
            if (!status.empty() && status != item.value("status", "pending")) continue;
            if (!doc.empty() && doc != document.value("name", "") && doc != document.value("uuid", "") && doc != document.value("path", "")) continue;
            out.push_back(item);
        }
        return out;
    }
    const std::string id = request.at("id").get<std::string>();
    auto found = std::find_if(m_entries.begin(), m_entries.end(), [&](const auto& item) { return item["id"] == id; });
    if (found == m_entries.end()) throw std::runtime_error("No markup with that ID");
    if (op == "get") return *found;
    if (op == "resolve" || op == "reopen") {
        auto entry = *found;
        entry["status"] = op == "resolve" ? "resolved" : "pending";
        const auto reply = request.value("reply", "");
        if (reply.size() > 16000) throw std::runtime_error("Markup replies must be under 16000 characters");
        entry["reply"] = reply; entry["updated"] = now(); write(std::move(entry));
        return {{"id", id}, {"saving", true}};
    }
    if (op == "delete") {
        if (m_busy) throw std::runtime_error("The markup inbox is busy");
        // Only loaded, internally generated IDs are accepted; arbitrary paths never reach removal.
        if (QUuid(q(id)).isNull()) throw std::runtime_error("Invalid markup ID");
        const auto base = m_root + "/" + q(id);
        if (!QFile::remove(base + ".json")) throw std::runtime_error("Could not delete the markup");
        QFile::remove(base + ".png"); m_entries.erase(found); emit changed(); return true;
    }
    throw std::runtime_error("Unknown markup inbox operation");
}

class MarkupCanvas : public QWidget {
public:
    QImage image;
    Json strokes = Json::array();
    QString mode = "pen";
    QColor color = theme::kMarkupRed;
    std::function<void()> changed;
    cc::render::Scene scene;
    cc::render::Camera camera;
    explicit MarkupCanvas(QWidget* parent) : QWidget(parent) {
        setObjectName("markup:canvas"); setMinimumSize(360, 260); setCursor(Qt::CrossCursor); setFocusPolicy(Qt::StrongFocus);
    }
    QRectF imageRect() const {
        if (image.isNull()) return {};
        const QSize size = image.size().scaled(this->size() - QSize(12, 12), Qt::KeepAspectRatio);
        return QRectF((width()-size.width())/2., (height()-size.height())/2., size.width(), size.height());
    }
    void undo() { drawing = false; if (!strokes.empty()) strokes.erase(strokes.size()-1); update(); if (changed) changed(); }
    void clear() { drawing = false; strokes = Json::array(); update(); if (changed) changed(); }
    Json references() const {
        Json out = Json::array();
        for (const auto& s : strokes) for (const auto& ref : s.value("references", Json::array()))
            if (std::none_of(out.begin(), out.end(), [&](const auto& r) {
                return r.value("body", "") == ref.value("body", "") && r.value("occurrence", "") == ref.value("occurrence", "") &&
                       r.value("kind", "") == ref.value("kind", "") && r.value("topo", -1) == ref.value("topo", -1);
            }) && out.size() < 128) out.push_back(ref);
        return out;
    }
    QImage rendered() const { QImage out = image.convertToFormat(QImage::Format_ARGB32_Premultiplied); QPainter p(&out); draw(p, QRectF(out.rect())); return out; }
protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this); p.fillRect(rect(), theme::pal().canvasBottom); p.drawImage(imageRect(), image); draw(p, imageRect());
    }
    void mousePressEvent(QMouseEvent* e) override {
        if (e->button() != Qt::LeftButton || !imageRect().contains(e->position()) || strokes.size() >= 80) return;
        drawing = true; setFocus();
        strokes.push_back({{"tool", mode.toStdString()}, {"color", color.name().toStdString()}, {"points", Json::array({point(e->position())})}, {"references", Json::array()}});
        update();
    }
    void mouseMoveEvent(QMouseEvent* e) override {
        if (!drawing) return;
        auto& points = strokes.back()["points"];
        const auto at = point(e->position());
        if (mode != "pen" && points.size() > 1) points.back() = at;
        else if (points.size() < 2048) {
            const auto& prev = points.back();
            if (std::hypot(at[0].get<double>()-prev[0].get<double>(), at[1].get<double>()-prev[1].get<double>()) > .001) points.push_back(at);
        }
        update();
    }
    void mouseReleaseEvent(QMouseEvent* e) override {
        if (!drawing || e->button() != Qt::LeftButton) return;
        mouseMoveEvent(e); drawing = false;
        auto& stroke = strokes.back(); const auto& points = stroke["points"];
        cc::render::SelectionFilter filter; filter.bodies = false; filter.edges = false; filter.vertices = false;
        auto sample = [&](double x, double y) {
            const auto pick = scene.pick(camera, QPointF(x * camera.viewport().width(), y * camera.viewport().height()), 3.f, filter);
            if (!pick.hit()) return;
            std::string body, occurrence; cc::doc::splitObjectId(pick.item.object, body, occurrence);
            Json ref{{"body", body}, {"occurrence", occurrence}, {"kind", "face"}, {"index", pick.item.index},
                     {"world", {pick.point.x(), pick.point.y(), pick.point.z()}}};
            if (pick.objectIndex >= 0) {
                const auto& mesh = scene.objects()[size_t(pick.objectIndex)].mesh;
                if (mesh && pick.item.index >= 0 && size_t(pick.item.index) < mesh->faces.size()) ref["topo"] = mesh->faces[size_t(pick.item.index)].topoIndex;
            }
            auto& refs = stroke["references"];
            if (std::none_of(refs.begin(), refs.end(), [&](const auto& r) { return r["body"] == ref["body"] && r["occurrence"] == ref["occurrence"] && r.value("topo", -1) == ref.value("topo", -1); })) refs.push_back(ref);
        };
        if (mode == "circle" && points.size() > 1) {
            const double cx = (points.front()[0].get<double>() + points.back()[0].get<double>())/2.;
            const double cy = (points.front()[1].get<double>() + points.back()[1].get<double>())/2.;
            const double rx = std::abs(points.front()[0].get<double>() - points.back()[0].get<double>())/2.;
            const double ry = std::abs(points.front()[1].get<double>() - points.back()[1].get<double>())/2.;
            sample(cx, cy);
            for (int i = 0; i < 16; ++i) sample(cx + rx*std::cos(i*6.283185307/16), cy + ry*std::sin(i*6.283185307/16));
        } else {
            const size_t step = std::max<size_t>(1, points.size()/16);
            for (size_t i = 0; i < points.size(); i += step) sample(points[i][0].get<double>(), points[i][1].get<double>());
        }
        sample(points.back()[0].get<double>(), points.back()[1].get<double>());
        update(); if (changed) changed();
    }
private:
    bool drawing = false;
    Json point(QPointF p) const { const auto r = imageRect(); return {std::clamp((p.x()-r.x())/r.width(), 0., 1.), std::clamp((p.y()-r.y())/r.height(), 0., 1.)}; }
    void draw(QPainter& painter, const QRectF& r) const {
        painter.setRenderHint(QPainter::Antialiasing);
        for (const auto& stroke : strokes) {
            const auto& points = stroke["points"];
            if (points.empty()) continue;
            auto pos = [&](const auto& p) { return r.topLeft() + QPointF(p[0].template get<double>()*r.width(), p[1].template get<double>()*r.height()); };
            const QPointF a = pos(points.front()), b = pos(points.back());
            const QColor ink(q(stroke["color"].get<std::string>()));
            painter.setPen(QPen(ink, std::max(2., r.width()/550.), Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin)); painter.setBrush(Qt::NoBrush);
            if (stroke["tool"] == "circle") painter.drawEllipse(QRectF(a, b).normalized());
            else if (stroke["tool"] == "arrow") {
                painter.drawLine(a, b);
                const double angle = std::atan2(b.y()-a.y(), b.x()-a.x()), length = std::clamp(r.width()/65., 10., 24.);
                painter.drawLine(b, b - QPointF(std::cos(angle-.45), std::sin(angle-.45))*length);
                painter.drawLine(b, b - QPointF(std::cos(angle+.45), std::sin(angle+.45))*length);
            } else {
                QPainterPath path(a); for (const auto& at : points) path.lineTo(pos(at));
                if (points.size() == 1) painter.drawPoint(a); else painter.drawPath(path);
            }
        }
    }
};

AgentMarkupDialog::AgentMarkupDialog(AgentMarkupStore* store, Json context, QImage image,
    std::vector<cc::render::SceneObject> objects, cc::render::Camera camera, QWidget* parent)
    : QDialog(parent), m_store(store), m_context(std::move(context))
{
    setObjectName("markup:dialog"); setWindowTitle(tr("Mark up for Agent — %1").arg(q(m_context["document"].value("name", ""))));
    setAttribute(Qt::WA_DeleteOnClose); resize(1180, 780); setModal(false);
    auto* layout = new QVBoxLayout(this); auto* tools = new QHBoxLayout; layout->addLayout(tools);
    m_canvas = new MarkupCanvas(this); m_canvas->image = std::move(image); m_canvas->scene.setObjects(std::move(objects)); m_canvas->camera = camera;
    auto* group = new QButtonGroup(this);
    for (const auto& mode : {"pen", "arrow", "circle"}) {
        auto* b = new QToolButton(this); b->setText(mode == std::string("pen") ? tr("Pen") : mode == std::string("arrow") ? tr("Arrow") : tr("Circle"));
        b->setObjectName("markup:" + QString(mode)); b->setCheckable(true); b->setChecked(QString(mode) == "pen"); group->addButton(b); tools->addWidget(b);
        connect(b, &QToolButton::clicked, this, [this, mode] { m_canvas->mode = mode; });
    }
    for (const auto& [name, color] : std::vector<std::pair<QString, QColor>>{
             {"Red", theme::kMarkupRed}, {"Blue", theme::kMarkupBlue}, {"Yellow", theme::kMarkupYellow}}) {
        auto* b = new QToolButton(this); b->setText(name); b->setObjectName("markup:color_" + name.toLower()); b->setToolTip(name + tr(" ink")); tools->addWidget(b);
        connect(b, &QToolButton::clicked, this, [this, color] { m_canvas->color = color; });
    }
    auto* undo = new QPushButton(tr("Undo mark"), this); undo->setObjectName("markup:undo"); tools->addWidget(undo);
    connect(undo, &QPushButton::clicked, this, [this] { m_canvas->undo(); });
    auto* clear = new QPushButton(tr("Clear marks"), this); clear->setObjectName("markup:clear"); tools->addWidget(clear);
    connect(clear, &QPushButton::clicked, this, [this] { m_canvas->clear(); }); tools->addStretch();
    auto* split = new QSplitter(this); layout->addWidget(split, 1); split->addWidget(m_canvas);
    auto* side = new QWidget(split); auto* sideLayout = new QVBoxLayout(side); side->setMinimumWidth(290); side->setMaximumWidth(360);
    auto* hint = new QLabel(tr("Draw on this captured view and describe the change. Your model stays untouched."), side); hint->setWordWrap(true); sideLayout->addWidget(hint);
    m_message = new QPlainTextEdit(side); m_message->setObjectName("markup:message"); m_message->setPlaceholderText(tr("What should the agent change?")); m_message->setMaximumHeight(180); sideLayout->addWidget(m_message);
    m_submit = new QPushButton(tr("Add to agent inbox"), side); m_submit->setObjectName("markup:submit"); sideLayout->addWidget(m_submit); connect(m_submit, &QPushButton::clicked, this, &AgentMarkupDialog::submit);
    auto* inboxTitle = new QLabel(tr("This design's inbox"), side); sideLayout->addWidget(inboxTitle);
    m_inbox = new QListWidget(side); m_inbox->setObjectName("markup:inbox"); sideLayout->addWidget(m_inbox, 1);
    auto* copy = new QPushButton(tr("Copy request for agent"), side); copy->setObjectName("markup:copy"); sideLayout->addWidget(copy);
    connect(copy, &QPushButton::clicked, this, [this] {
        if (auto* item = m_inbox->currentItem()) QApplication::clipboard()->setText(prompt(m_store->request({{"op", "get"}, {"id", item->data(Qt::UserRole).toString().toStdString()}})));
    });
    auto* remove = new QPushButton(tr("Delete selected markup"), side); remove->setObjectName("markup:delete"); sideLayout->addWidget(remove);
    connect(remove, &QPushButton::clicked, this, [this] {
        if (auto* item = m_inbox->currentItem()) {
            const auto id = item->data(Qt::UserRole).toString().toStdString();
            if (QMessageBox::question(this, tr("Delete markup"), tr("Delete this request and its marked-up image?")) == QMessageBox::Yes)
                try { m_store->request({{"op", "delete"}, {"id", id}}); } catch (const std::exception& e) { m_status->setText(QString::fromUtf8(e.what())); }
        }
    });
    split->addWidget(side); split->setStretchFactor(0, 1);
    m_status = new QLabel(this); m_status->setObjectName("markup:status"); m_status->setWordWrap(true); layout->addWidget(m_status);
    auto* close = new QPushButton(tr("Close"), this); close->setObjectName("markup:close"); layout->addWidget(close, 0, Qt::AlignRight); connect(close, &QPushButton::clicked, this, &QDialog::close);
    auto* undoKey = new QShortcut(QKeySequence::Undo, m_canvas); undoKey->setContext(Qt::WidgetShortcut); connect(undoKey, &QShortcut::activated, this, [this] { m_canvas->undo(); });
    connect(m_store, &AgentMarkupStore::changed, this, &AgentMarkupDialog::refresh);
    connect(m_message, &QPlainTextEdit::textChanged, this, &AgentMarkupDialog::refresh);
    m_canvas->changed = [this] { refresh(); }; refresh();
}
void AgentMarkupDialog::refresh()
{
    const auto state = m_store->state(); const bool busy = state["busy"].get<bool>();
    if (!busy && !state.value("error", "").empty()) m_submitted.clear();
    const QString selected = m_inbox->currentItem() ? m_inbox->currentItem()->data(Qt::UserRole).toString() : m_submitted;
    m_inbox->clear();
    for (const auto& entry : m_store->request({{"op", "list"}, {"status", ""}, {"document", m_context["document"]["uuid"]}})) {
        auto* item = new QListWidgetItem(q(entry.value("status", "pending")) + " — " + q(entry.value("message", "Drawing instruction")).left(80), m_inbox);
        item->setData(Qt::UserRole, q(entry["id"].get<std::string>()));
        item->setToolTip(q(entry.value("message", "")) + "\n" + q(entry.value("reply", "")));
        if (item->data(Qt::UserRole).toString() == selected) m_inbox->setCurrentItem(item);
    }
    const bool content = !m_message->toPlainText().trimmed().isEmpty() || !m_canvas->strokes.empty();
    m_submit->setEnabled(!busy && content && m_submitted.isEmpty());
    const auto error = q(state.value("error", ""));
    m_status->setText(!error.isEmpty() ? error : busy ? tr("Saving / loading inbox…") : !m_submitted.isEmpty() ?
        tr("Ready for agents. They read this inbox when working; use Copy request to point an agent to it now.") :
        tr("%1 marked references. Captured view: close and reopen to choose another angle.").arg(m_canvas->references().size()));
}
void AgentMarkupDialog::submit()
{
    try {
        const auto text = m_message->toPlainText().trimmed();
        if (text.size() > 16000) throw std::runtime_error("Please keep the instruction under 16000 characters");
        auto entry = m_context; const QString id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        entry["id"] = id.toStdString(); entry["message"] = text.toStdString(); entry["strokes"] = m_canvas->strokes;
        entry["references"] = m_canvas->references(); entry["image_size"] = {m_canvas->image.width(), m_canvas->image.height()};
        m_store->submit(std::move(entry), m_canvas->rendered()); m_submitted = id; refresh();
    } catch (const std::exception& e) { m_status->setText(QString::fromUtf8(e.what())); }
}
Json AgentMarkupDialog::state() const {
    const auto r = m_canvas->imageRect();
    return {{"visible", isVisible()}, {"strokes", m_canvas->strokes.size()}, {"references", m_canvas->references()},
            {"source", m_context}, {"submitted", m_submitted.toStdString()}, {"image_rect", {r.x(), r.y(), r.width(), r.height()}}};
}
} // namespace cc::ui
