#include "cc/ui/ViewTools.h"
#include "DragArrow.h"
#include "cc/ui/DocumentUnits.h"

#include "cc/doc/Assembly.h"
#include "cc/doc/Appearance.h"
#include "cc/doc/Expression.h"
#include "cc/doc/Interference.h"
#include "cc/doc/Measure.h"
#include "cc/doc/Naming.h"
#include "cc/kernel/Mesh.h"
#include "cc/kernel/MeshOps.h"
#include "cc/render/ViewWindow.h"
#include "cc/render/Viewport.h"
#include "cc/ui/Canvas.h"
#include "cc/ui/Theme.h"

#include <QApplication>
#include <QComboBox>
#include <QKeyEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QPushButton>
#include <QSettings>
#include <QSignalBlocker>
#include <QLineEdit>
#include <QCheckBox>
#include <QListWidget>
#include <QColorDialog>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QVBoxLayout>
#include <QTimer>
#include <QFile>
#include <QFileInfo>

#include <spdlog/spdlog.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <set>
#include <thread>

namespace cc::ui {

using cc::doc::Json;

ViewTool::ViewTool(ToolHost host) : m_host(std::move(host)) {}

ViewTool::~ViewTool()
{
    if (m_took)
        m_host.viewport->view()->setInputHandler(m_previous);
    if (m_modelOnly)
        m_host.viewport->view()->setReferenceFilter({});
    m_host.viewport->view()->setToolOverlay({});
}

void ViewTool::modelOnly()
{
    m_modelOnly = true;
    m_host.viewport->view()->setReferenceFilter([](const std::string&) { return false; });
}

void ViewTool::takeInput()
{
    m_previous = m_host.viewport->view()->inputHandler();
    m_took = true;
    m_host.viewport->view()->setInputHandler(this);
}

// ---- Measure ------------------------------------------------------------------------------------

namespace {

QVector3D point3(const Json& j)
{
    return QVector3D(j[0].get<float>(), j[1].get<float>(), j[2].get<float>());
}

QString title(const Json& m)
{
    const std::string kind = m.value("kind", ""), type = m.value("type", "");
    if (kind == "vertex")
        return QObject::tr("Point");
    if (kind == "body")
        return QObject::tr("Body");
    if (kind == "edge") {
        if (type == "line")
            return QObject::tr("Straight Edge");
        if (type == "circle")
            return QObject::tr("Circular Edge");
        if (type == "arc")
            return QObject::tr("Arc");
        return QObject::tr("Edge");
    }
    if (type == "plane")
        return QObject::tr("Flat Face");
    if (type == "cylinder")
        return QObject::tr("Cylindrical Face");
    if (type == "cone")
        return QObject::tr("Conical Face");
    if (type == "sphere")
        return QObject::tr("Spherical Face");
    if (type == "torus")
        return QObject::tr("Toroidal Face");
    return QObject::tr("Face");
}

QString table(const QString& head, const std::vector<std::pair<QString, QString>>& rows)
{
    QString html = QStringLiteral("<div style='font-weight:600'>%1</div><table cellspacing='0' cellpadding='1'>").arg(head);
    for (const auto& [k, v] : rows)
        html += QStringLiteral("<tr><td style='padding-right:12px'>%1</td><td>%2</td></tr>").arg(k, v);
    return html + QStringLiteral("</table>");
}

} // namespace

QString MeasureTool::number(double v, const char* unit) const
{
    const QString given = QString::fromUtf8(unit);
    if (given.isEmpty() || given == "mm" || given == QStringLiteral("mm\u00b2") || given == QStringLiteral("mm\u00b3")) {
        const auto doc = m_host.document();
        const QString target = doc ? units::length(*doc->definition()) : QStringLiteral("mm");
        const int power = given.endsWith(QChar(0x00b2)) ? 2 : given.endsWith(QChar(0x00b3)) ? 3 : 1;
        return units::format(v, target, power, m_precision->currentIndex(), !given.isEmpty());
    }
    QString s = QString::number(v, 'f', m_precision->currentIndex());
    if (s.startsWith('-') && s.toDouble() == 0)
        s.remove(0, 1);
    return *unit ? s + QChar(' ') + QString::fromUtf8(unit) : s;
}

MeasureTool::MeasureTool(ToolHost host) : ViewTool(std::move(host))
{
    auto* view = m_host.viewport->view();
    m_filterBefore = view->selectionFilter();
    m_panel = new CommandPanel(m_host.viewport, tr("Measure"));
    m_panel->setObjectName("measure:panel");
    m_filter = m_panel->addChoice(tr("Select"), {tr("Geometry"), tr("Body")});
    m_filter->setObjectName("measure:filter");
    m_precision = m_panel->addChoice(tr("Precision"), {"0", "0.0", "0.00", "0.000", "0.0000", "0.00000", "0.000000"});
    m_precision->setObjectName("measure:precision");
    m_precision->setCurrentIndex(std::clamp(QSettings().value("measure/precision", 3).toInt(), 0, 6));
    m_first = m_panel->addReadout();
    m_first->setObjectName("measure:selection1");
    m_second = m_panel->addReadout();
    m_second->setObjectName("measure:selection2");
    m_results = m_panel->addReadout();
    m_results->setObjectName("measure:results");
    QPushButton* again = m_panel->addButtonRow({}, tr("Restart Selection"));
    again->setObjectName("measure:restart");
    connect(again, &QPushButton::clicked, this, [this] { restart(); });
    connect(m_filter, &QComboBox::currentIndexChanged, this, [this] {
        applyFilter();
        restart();
    });
    connect(m_precision, &QComboBox::currentIndexChanged, this, [this](int i) {
        QSettings().setValue("measure/precision", i);
        update();
    });
    QPushButton* close = m_panel->addCloseButton();
    close->setObjectName("measure:close");
    connect(m_panel, &CommandPanel::accepted, this, &ViewTool::finished);
    connect(m_panel, &CommandPanel::cancelled, this, &ViewTool::finished);
    applyFilter();
    takeInput();
    view->scene().selection.clear();
    view->setReferenceSelection({});
    m_host.viewport->sceneChanged();
    m_panel->show();
    m_panel->reposition();
    update();
}

MeasureTool::~MeasureTool()
{
    auto* view = m_host.viewport->view();
    view->selectionFilter() = m_filterBefore;
    view->setReferenceFilter({});
    view->scene().selection.clear();
    view->setReferenceSelection({});
    view->hoverNone();
    m_host.viewport->sceneChanged();
    delete m_panel;
}

void MeasureTool::applyFilter()
{
    const bool bodies = m_filter->currentIndex() == 1;
    cc::render::SelectionFilter& f = m_host.viewport->view()->selectionFilter();
    f.bodies = bodies;
    f.faces = f.edges = f.vertices = !bodies;
    // Whole bodies: no reference geometry hovered or picked either.
    if (bodies)
        m_host.viewport->view()->setReferenceFilter([](const std::string&) { return false; });
    else
        m_host.viewport->view()->setReferenceFilter({});
}

bool MeasureTool::mousePress(QMouseEvent* e)
{
    if (e->button() != Qt::LeftButton)
        return false;
    m_pressed = true;
    m_pressAt = e->position();
    return true;
}

bool MeasureTool::mouseMove(QMouseEvent* e)
{
    if (!(e->buttons() & Qt::LeftButton))
        m_host.viewport->view()->hoverAt(e->position());
    return true;
}

void MeasureTool::cursorMoved(QPointF at)
{
    m_host.viewport->view()->hoverAt(at);
}

bool MeasureTool::mouseRelease(QMouseEvent* e)
{
    if (e->button() != Qt::LeftButton || !m_pressed)
        return false;
    m_pressed = false;
    if ((e->position() - m_pressAt).manhattanLength() <= 4)
        pick(e->position());
    return true;
}

bool MeasureTool::keyPress(QKeyEvent* e)
{
    if (e->key() == Qt::Key_Escape || e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter) {
        emit finished();
        return true;
    }
    return false;
}

void MeasureTool::pick(QPointF logical)
{
    cc::render::PickHit hit;
    if (m_filter->currentIndex() == 0)
        hit.ref = m_host.sketchAt(logical);
    if (!hit.ref.empty())
        takeHit(hit);
    else if (const auto c = m_host.viewport->view()->candidateAt(logical))
        takeHit(*c);
}

void MeasureTool::selectBox(const cc::render::SelectionBox& box)
{
    auto* view = m_host.viewport->view();
    // A shallow crossing across a rim means its edges. A face window
    // still takes the face, and Body mode always measures whole bodies.
    std::vector<cc::render::SelectionItem> items;
    if (box.crossing && m_filter->currentIndex() == 0)
        items = view->boxItems(box, {false, false, true, false});
    if (items.empty())
        items = view->boxItems(box, view->selectionFilter());
    if (items.size() > 2) {
        m_host.status(tr("Select one or two items to measure"));
        return;
    }
    if (items.size() == 2)
        m_picks.clear();
    for (const auto& item : items) {
        cc::render::PickHit hit;
        hit.item = item;
        hit.objectIndex = view->scene().indexOf(item.object);
        takeHit(hit);
    }
}

void MeasureTool::takeHit(const cc::render::PickHit& hit)
{
    auto* view = m_host.viewport->view();
    const auto r = m_host.last();
    if (!r || !r->finalState)
        return;
    Picked p;
    if (!hit.model()) {
        p.item = {{"reference", hit.ref}};
        p.reference = hit.ref;
    } else {
        const cc::render::SceneObject& object = view->scene().objects()[size_t(hit.objectIndex)];
        const auto& mesh = object.mesh;
        p.selection = hit.item;
        std::string body, path;
        cc::doc::splitObjectId(hit.item.object, body, path);
        p.item = {{"body", body}};
        if (!path.empty()) {   // an occurrence's: where it is
            Json m = Json::array();
            for (int row = 0; row < 3; ++row)
                for (int col = 0; col < 4; ++col)
                    m.push_back(object.transform(row, col));
            p.item["transform"] = std::move(m);
        }
        switch (hit.item.kind) {
        case cc::render::PickKind::Face:
            p.item["kind"] = "face";
            p.item["topo"] = mesh->faces[size_t(hit.item.index)].topoIndex;
            break;
        case cc::render::PickKind::Edge:
            p.item["kind"] = "edge";
            p.item["topo"] = mesh->edges[size_t(hit.item.index)].topoIndex;
            break;
        case cc::render::PickKind::Vertex:
            p.item["kind"] = "vertex";
            p.item["topo"] = hit.item.index;
            break;
        default:
            break;
        }
    }
    try {
        (void)cc::doc::measureItem(*r->finalState, p.item);
    } catch (const std::exception& e) {
        m_host.status(QString::fromUtf8(e.what()));   // (a projected curve, say: nothing of its own to measure)
        return;
    }
    if (m_picks.size() >= 2)
        m_picks.clear();   // a third click starts again
    if (!m_picks.empty() && m_picks.front().item == p.item)
        return;
    m_picks.push_back(std::move(p));
    update();
}

void MeasureTool::restart()
{
    m_picks.clear();
    update();
}

void MeasureTool::modelChanged()
{
    update();
}

void MeasureTool::update()
{
    auto* view = m_host.viewport->view();
    const auto r = m_host.last();
    // What's shown on the model: the picks.
    std::vector<std::string> refs;
    view->scene().selection.clear();
    for (const Picked& p : m_picks) {
        if (p.selection)
            view->scene().selection.push_back(*p.selection);
        if (!p.reference.empty())
            refs.push_back(p.reference);
    }
    view->setReferenceSelection(refs);
    m_host.viewport->sceneChanged();

    cc::render::Overlay overlay;
    QString first, second, results;
    std::vector<Json> items;
    try {
        for (const Picked& p : m_picks)
            items.push_back(cc::doc::measureItem(*r->finalState, p.item));
    } catch (const std::exception& e) {
        // (An undo or an edit may have taken what was picked away.)
        spdlog::debug("measure: {}", e.what());
        m_picks.clear();
        items.clear();
        view->scene().selection.clear();
        view->setReferenceSelection({});
        m_host.viewport->sceneChanged();
    }
    const QString mm2 = QStringLiteral("mm²"), mm3 = QStringLiteral("mm³");
    auto describe = [&](const QString& head, const Json& m) {
        std::vector<std::pair<QString, QString>> rows;
        rows.emplace_back(tr("Type"), title(m));
        if (m.contains("length"))
            rows.emplace_back(tr("Length"), number(m["length"], "mm"));
        if (m.contains("radius"))
            rows.emplace_back(tr("Radius"), number(m["radius"], "mm"));
        if (m.contains("diameter"))
            rows.emplace_back(tr("Diameter"), number(m["diameter"], "mm"));
        if (m.contains("area"))
            rows.emplace_back(tr("Area"), number(m["area"], mm2.toUtf8().constData()));
        if (m.contains("volume"))
            rows.emplace_back(tr("Volume"), number(m["volume"], mm3.toUtf8().constData()));
        for (const char* key : {"position", "center"})
            if (m.contains(key))
                rows.emplace_back(key == std::string("center") ? tr("Center") : tr("Position"),
                                  number(m[key][0], "") + ", " + number(m[key][1], "") + ", " + number(m[key][2], "mm"));
        if (m.contains("bbox")) {
            const Json& b = m["bbox"];
            rows.emplace_back(tr("Size"), number(b[1][0].get<double>() - b[0][0].get<double>(), "") + " x " +
                                              number(b[1][1].get<double>() - b[0][1].get<double>(), "") + " x " +
                                              number(b[1][2].get<double>() - b[0][2].get<double>(), "mm"));
        }
        return table(head, rows);
    };
    if (!items.empty())
        first = describe(tr("Selection 1"), items[0]);
    if (items.size() > 1)
        second = describe(tr("Selection 2"), items[1]);
    if (items.size() > 1) {
        try {
            const Json m = cc::doc::measureBetween(*r->finalState, m_picks[0].item, m_picks[1].item);
            std::vector<std::pair<QString, QString>> rows;
            const double d = m["distance"];
            rows.emplace_back(tr("Minimum Distance"), number(d, "mm"));
            rows.emplace_back(QStringLiteral("ΔX"), number(m["dx"], "mm"));
            rows.emplace_back(QStringLiteral("ΔY"), number(m["dy"], "mm"));
            rows.emplace_back(QStringLiteral("ΔZ"), number(m["dz"], "mm"));
            if (m.contains("angle"))
                rows.emplace_back(tr("Angle"), number(m["angle"], "deg"));
            if (m.contains("center_distance"))
                rows.emplace_back(tr("Center Distance"), number(m["center_distance"], "mm"));
            results = table(tr("Results"), rows);
            // The line it's measured along, and its value, over the model.
            const QVector3D a = point3(m["a"]), b = point3(m["b"]);
            const QColor c = theme::pal().manipulator;
            overlay.points.push_back({a, c, 7.f, true, true, theme::pal().pointFill});
            overlay.points.push_back({b, c, 7.f, true, true, theme::pal().pointFill});
            if (d > 1e-9)
                overlay.lines.push_back({a, b, c, 2.f});
            cc::render::OverlayText label;
            label.at = (a + b) * 0.5f;
            label.text = number(d, "mm");
            label.color = theme::pal().labelText;
            label.background = theme::pal().labelChip;
            label.frame = c;
            label.offset = QPointF(0, -14);
            label.pad = 6;
            overlay.texts.push_back(label);
        } catch (const std::exception& e) {
            results = table(tr("Results"), {{QString::fromUtf8(e.what()), QString()}});
        }
    } else if (items.empty()) {
        first = tr("Click what to measure");
    }
    view->setToolOverlay(std::move(overlay));
    m_panel->setReadout(m_first, first);
    m_panel->setReadout(m_second, second);
    m_panel->setReadout(m_results, results);
}

// ---- Drive Joints, Motion Study, Motion Link -----------------------------------------------------

namespace {

// A joint type's values, in order, and whether each is a length.
std::vector<std::string> valuesOf(const std::string& type)
{
    if (type == "revolute")
        return {"rotation"};
    if (type == "slider")
        return {"slide"};
    if (type == "cylindrical" || type == "pin_slot")
        return {"rotation", "slide"};
    if (type == "planar")
        return {"rotation", "slide1", "slide2"};
    if (type == "ball")
        return {"yaw", "pitch", "roll"};
    if (type == "parallel")
        return {"rotation", "slide1", "slide2", "slide3"};
    if (type == "angle")
        return {"rotation", "slide1", "slide2", "slide3", "rotation2"};
    if (type == "tangent")
        return {"rotation", "slide1", "slide2", "rotation2"};
    return {};
}

bool isLength(const std::string& value)
{
    return value.rfind("slide", 0) == 0;
}

} // namespace

DriveTool::DriveTool(ToolHost host) : ViewTool(std::move(host))
{
    m_panel = new CommandPanel(m_host.viewport, tr("Drive Joints"));
    m_panel->setObjectName("drive:panel");
    m_joint = m_panel->addChoice(tr("Joint"), {});
    m_joint->setObjectName("drive:joint");
    m_which = m_panel->addChoice(tr("Value"), {});
    m_which->setObjectName("drive:which");
    m_value = m_panel->addValue(tr("To"), QString());
    m_value->setObjectName("drive:value");
    m_from = m_panel->addValue(tr("From"), QString());
    m_from->setObjectName("drive:from");
    m_to = m_panel->addValue(tr("Through To"), QString());
    m_to->setObjectName("drive:to");
    m_seconds = m_panel->addValue(tr("Seconds"), QStringLiteral("2"));
    m_seconds->setObjectName("drive:seconds");
    m_mode = m_panel->addChoice(tr("Play"), {tr("Once"), tr("Back and Forth"), tr("Loop")});
    m_mode->setObjectName("drive:mode");
    QPushButton* play = m_panel->addButtonRow({}, tr("Play"));
    play->setObjectName("drive:play");
    QPushButton* stop = m_panel->addButtonRow({}, tr("Stop"));
    stop->setObjectName("drive:stop");
    m_status = m_panel->addReadout();
    m_status->setObjectName("drive:status");
    QPushButton* close = m_panel->addCloseButton();
    close->setObjectName("drive:close");
    connect(close, &QPushButton::clicked, this, &ViewTool::finished);
    connect(play, &QPushButton::clicked, this, [this] { playIt(); });
    connect(stop, &QPushButton::clicked, this, [this] { m_host.stopPlaying(); });
    // (Fields here have their own Enter.)
    for (QLineEdit* e : {m_value, m_from, m_to, m_seconds})
        disconnect(e, nullptr, m_panel, nullptr);
    connect(m_value, &QLineEdit::returnPressed, this, [this] { drive(); });
    connect(m_panel, &CommandPanel::accepted, this, [this] {
        if (!m_value->hasFocus() && !m_from->hasFocus() && !m_to->hasFocus() && !m_seconds->hasFocus())
            emit finished();
    });
    connect(m_panel, &CommandPanel::cancelled, this, &ViewTool::finished);
    connect(m_joint, &QComboBox::currentIndexChanged, this, [this] {
        const QSignalBlocker b(m_which);
        m_which->clear();
        const auto r = m_host.last();
        if (r && r->assembly)
            for (const cc::doc::AssemblyJoint& j : r->assembly->joints)
                if (j.feature == jointId()) {
                    for (const std::string& v : valuesOf(j.type))
                        m_which->addItem(QString::fromStdString(v));
                    break;
                }
        showValue();
    });
    connect(m_which, &QComboBox::currentIndexChanged, this, [this] { showValue(); });
    if (const auto r = m_host.last())
        m_generation = r->generation;
    listJoints();
    m_panel->show();
    m_panel->reposition();
}

DriveTool::~DriveTool()
{
    m_host.stopPlaying();
    delete m_panel;
}

bool DriveTool::keyPress(QKeyEvent* e)
{
    if (e->key() == Qt::Key_Escape) {
        emit finished();
        return true;
    }
    return false;
}

std::string DriveTool::jointId() const
{
    return m_joint->currentData().toString().toStdString();
}

bool DriveTool::sliding() const
{
    return isLength(m_which->currentText().toStdString());
}

void DriveTool::listJoints()
{
    const auto doc = m_host.document();
    if (!doc)
        return;
    const QString was = m_joint->currentData().toString();
    const QSignalBlocker b(m_joint);
    m_joint->clear();
    for (const auto& f : doc->definition()->features)
        if (f->type == "joint" && f->data.value("type", "") != "rigid")
            m_joint->addItem(QString::fromStdString(f->name), QString::fromStdString(f->id));
    const int at = m_joint->findData(was);
    if (at >= 0)
        m_joint->setCurrentIndex(at);
    const QSignalBlocker c(m_which);
    m_which->clear();
    const auto r = m_host.last();
    if (r && r->assembly)
        for (const cc::doc::AssemblyJoint& j : r->assembly->joints)
            if (j.feature == jointId()) {
                for (const std::string& v : valuesOf(j.type))
                    m_which->addItem(QString::fromStdString(v));
                break;
            }
    if (m_joint->count() == 0)
        m_panel->setReadout(m_status, tr("No joints that move yet"));
    showValue();
}

void DriveTool::showValue()
{
    const auto r = m_host.last();
    const auto doc = m_host.document();
    if (!r || !r->assembly || !doc)
        return;
    const auto* live = doc->liveFor(r->assembly.get());
    const auto& a = *r->assembly;
    for (size_t i = 0; i < a.joints.size(); ++i) {
        if (a.joints[i].feature != jointId())
            continue;
        const int which = std::max(0, m_which->currentIndex());
        (void)live;
        const double q = i < a.values.size() ? a.values[i][size_t(which)] : 0;
        m_value->setText(sliding() ? units::format(q, units::length(*doc->definition()))
                                   : QString::number(q * 180.0 / 3.14159265358979323846, 'f', 2) + QStringLiteral(" deg"));
        break;
    }
}

void DriveTool::drive()
{
    const auto doc = m_host.document();
    if (!doc || jointId().empty())
        return;
    if (const auto f = doc->definition()->feature(jointId()); f && f->data.value("locked", false)) {
        m_panel->setReadout(m_status, tr("%1 is locked: unlock it to move it").arg(QString::fromStdString(f->name)));
        return;
    }
    try {
        // Live, Fusion's: where it goes is pending until captured (Capture Position) or reverted.
        cc::doc::LiveAssembly* live = doc->assembly();
        if (!live)
            throw cc::doc::OpError("this design has no occurrences or joints");
        const std::string value = m_which->currentText().toStdString();
        live->markStep();
        const QString input = sliding() ? units::input(m_value->text(), "mm", *doc->definition()) : m_value->text().trimmed();
        const Json r = live->drive(*doc->definition(), jointId(), Json{{value, input.toStdString()}});
        const bool limited = r.value("limited", false);
        // A loop that couldn't follow, or the joint whose limit held it, by name.
        const QString said = QString::fromStdString(r.value("message", std::string()));
        m_panel->setReadout(m_status, !r.value("ok", true) || limited ? (said.isEmpty() ? tr("Held at its limit") : said) : QString());
        if (!r.value("ok", true) && m_host.status)
            m_host.status(said);
    } catch (const std::exception& e) {
        m_panel->setReadout(m_status, QString::fromUtf8(e.what()));
    }
}

void DriveTool::playIt()
{
    if (jointId().empty())
        return;
    Json spec{{"joint", jointId()}, {"value", m_which->currentText().toStdString()}};
    try {
        const auto doc = m_host.document();
        if (!doc)
            return;
        const auto def = doc->definition();
        const auto values = def->params.evaluate();
        for (const auto& [key, field] : {std::pair{"from", m_from}, std::pair{"to", m_to}}) {
            if (field->text().trimmed().isEmpty())
                continue;
            const QString expression = units::input(field->text(), sliding() ? "mm" : "deg", *def);
            const double value = cc::doc::evaluateExpression(expression.toStdString(),
                                                            sliding() ? cc::doc::UnitKind::Length : cc::doc::UnitKind::Angle,
                                                            def->params, values);
            spec[key] = sliding() ? value : value * 180.0 / 3.14159265358979323846;
        }
        bool ok = false;
        const double seconds = m_seconds->text().toDouble(&ok);
        if (!ok || seconds <= 0)
            throw std::runtime_error("Seconds must be greater than zero");
        spec["duration"] = seconds;
        spec["mode"] = m_mode->currentIndex() == 1 ? "ping_pong" : m_mode->currentIndex() == 2 ? "loop" : "once";
        m_panel->setReadout(m_status, QString());
        m_host.play(spec.dump());
    } catch (const std::exception& e) {
        m_panel->setReadout(m_status, QString::fromUtf8(e.what()));
    }
}

void DriveTool::modelChanged()
{
    // (Only when it did: a value being typed isn't to be replaced by the same model shown again.)
    const auto r = m_host.last();
    if (!r || r->generation == m_generation)
        return;
    m_generation = r->generation;
    listJoints();
}

MotionLinkTool::MotionLinkTool(ToolHost host) : ViewTool(std::move(host))
{
    m_panel = new CommandPanel(m_host.viewport, tr("Motion Link"));
    m_panel->setObjectName("link:panel");
    m_a = m_panel->addChoice(tr("Joint 1"), {});
    m_a->setObjectName("link:a");
    m_b = m_panel->addChoice(tr("Joint 2"), {});
    m_b->setObjectName("link:b");
    m_ratio = m_panel->addValue(tr("Ratio"), QStringLiteral("1"));
    m_ratio->setObjectName("link:ratio");
    m_ratio->setToolTip(tr("Joint 2 per Joint 1, in radians and mm"));
    m_panel->addButtons();
    if (const auto doc = m_host.document())
        for (const auto& f : doc->definition()->features)
            if (f->type == "joint" && f->data.value("type", "") != "rigid") {
                m_a->addItem(QString::fromStdString(f->name), QString::fromStdString(f->id));
                m_b->addItem(QString::fromStdString(f->name), QString::fromStdString(f->id));
            }
    if (m_b->count() > 1)
        m_b->setCurrentIndex(1);
    connect(m_panel, &CommandPanel::accepted, this, [this] { ok(); });
    connect(m_panel, &CommandPanel::cancelled, this, &ViewTool::finished);
    m_panel->show();
    m_panel->reposition();
}

MotionLinkTool::~MotionLinkTool()
{
    delete m_panel;
}

bool MotionLinkTool::keyPress(QKeyEvent* e)
{
    if (e->key() == Qt::Key_Escape) {
        emit finished();
        return true;
    }
    return false;
}

void MotionLinkTool::ok()
{
    const auto doc = m_host.document();
    if (!doc || m_a->currentIndex() < 0 || m_b->currentIndex() < 0) {
        m_host.status(tr("A motion link takes two joints"));
        return;
    }
    if (m_a->currentIndex() == m_b->currentIndex()) {
        m_host.status(tr("Choose two different joints"));
        return;
    }
    try {
        doc->apply("feature.add", {{"type", "motion_link"},
                                   {"data", {{"a", m_a->currentData().toString().toStdString()},
                                             {"b", m_b->currentData().toString().toStdString()},
                                             {"ratio", m_ratio->text().trimmed().toStdString()}}}});
    } catch (const std::exception& e) {
        m_host.status(QString::fromUtf8(e.what()));
        return;
    }
    emit finished();
}

// ---- Appearance ----------------------------------------------------------------------------------

namespace {

struct Swatch {
    const char* name;
    const char* color;
};
// colour-data begin: a library of real materials' colours (what a body is painted), not the theme's
const Swatch kSwatches[] = {
    {"Steel", "#8d9299"},        {"Stainless Steel", "#b4b8bc"}, {"Aluminum", "#c8ccd0"},   {"Titanium", "#878681"},
    {"Brass", "#c9a44c"},        {"Copper", "#b87043"},          {"Bronze", "#8c6a3a"},     {"Gold", "#d4af37"},
    {"Anodized Black", "#2a2c30"}, {"Anodized Red", "#a3262a"},  {"Anodized Blue", "#27509b"}, {"Rubber", "#1c1c1e"},
    {"ABS White", "#ecebe6"},    {"ABS Gray", "#7d8085"},        {"ABS Black", "#26272a"},  {"ABS Red", "#c8322d"},
    {"ABS Orange", "#e8772e"},   {"ABS Yellow", "#eec22f"},      {"ABS Green", "#3c8f4a"},  {"ABS Blue", "#2f6cc0"},
    {"Oak", "#b08a5a"},          {"Walnut", "#6b4a33"},          {"Glass Tint", "#a9c9c6"}, {"Ceramic", "#e5e1d8"},
};
// colour-data end

// A sample of every colour (what a body is painted, not the theme's): twelve hues round the wheel, each in four shades from
// light to dark, then twelve greys from white to black. Sixty, in rows of twelve.
std::vector<QColor> spectrum()
{
    std::vector<QColor> out;
    const std::pair<double, double> shades[] = {{0.30, 1.00}, {0.62, 0.96}, {0.88, 0.82}, {0.90, 0.52}};   // (saturation, value)
    for (const auto& [s, v] : shades)
        for (int h = 0; h < 12; ++h)
            out.push_back(QColor::fromHsvF(h / 12.0, s, v));
    for (int i = 0; i < 12; ++i)
        out.push_back(QColor::fromHsvF(0, 0, 1.0 - i / 11.0));
    return out;
}

} // namespace

AppearanceTool::AppearanceTool(ToolHost host) : ViewTool(std::move(host))
{
    auto* view = m_host.viewport->view();
    m_filterBefore = view->selectionFilter();
    m_panel = new CommandPanel(m_host.viewport, tr("Appearance"));
    m_panel->setObjectName("appearance:panel");

    // Apply To: two buttons side by side, the one in force pressed.
    {
        QWidget* box = m_panel->addList();
        auto* row = new QWidget(box);
        auto* h = new QHBoxLayout(row);
        h->setContentsMargins(0, 0, 0, 0);
        h->setSpacing(0);
        auto* label = new QLabel(tr("Apply To"), row);
        h->addWidget(label, 1);
        for (auto [button, text, id] : {std::tuple{&m_bodies, tr("Bodies"), "bodies"}, std::tuple{&m_faces, tr("Faces"), "faces"}}) {
            auto* b = new QPushButton(text, row);
            b->setObjectName(QStringLiteral("appearance:target:") + id);
            b->setCheckable(true);
            b->setAutoExclusive(true);
            b->setMinimumWidth(64);
            h->addWidget(b);
            *button = b;
        }
        box->layout()->addWidget(row);
        box->show();
        connect(m_bodies, &QPushButton::clicked, this, [this] { setFaces(false); });
        connect(m_faces, &QPushButton::clicked, this, [this] { setFaces(true); });
    }

    // The library: a click makes it the colour, and paints what's picked. Small squares, twelve a row: every hue in
    // shades light to dark and the greys (appearance:swatch:<rrggbb>), then the materials by name, No Appearance, and
    // More... for any colour at all.
    QWidget* box = m_panel->addList();
    box->layout()->setContentsMargins(0, 2, 0, 2);
    auto* grid = new QWidget(box);
    auto* g = new QGridLayout(grid);
    g->setContentsMargins(0, 0, 0, 0);
    g->setHorizontalSpacing(3);
    g->setVerticalSpacing(3);
    constexpr int kColumns = 12;
    int row = 0, col = 0;
    auto heading = [&](const QString& text) {
        if (col)
            ++row;
        col = 0;
        auto* l = new QLabel(text, grid);
        l->setObjectName("panelSection");
        g->addWidget(l, row++, 0, 1, kColumns);
    };
    auto place = [&](QPushButton* b) {
        g->addWidget(b, row, col);
        if (++col == kColumns) {
            col = 0;
            ++row;
        }
    };
    auto addSwatch = [&](const QString& id, const Brush& brush, const QString& tip) {
        auto* b = new QPushButton(grid);
        b->setObjectName("appearance:swatch:" + id);
        b->setToolTip(tip);
        b->setFixedSize(18, 18);
        b->setCursor(Qt::PointingHandCursor);
        connect(b, &QPushButton::clicked, this, [this, brush] { choose(brush); });
        place(b);
        m_swatches.push_back({b, brush});
    };
    heading(tr("Colors"));
    for (const QColor& c : spectrum()) {
        const QString hex = c.name();   // #rrggbb
        addSwatch(hex.mid(1), {hex, hex.toUpper()}, hex.toUpper());
    }
    heading(tr("Materials"));
    for (const Swatch& s : kSwatches) {
        QString id = QString::fromUtf8(s.name).toLower();
        id.replace(QChar(' '), QChar('_'));
        const QString color = QString::fromUtf8(s.color);
        addSwatch(id, {color, QString::fromUtf8(s.name)}, QString::fromUtf8(s.name) + QStringLiteral("  ") + color.toUpper());
    }
    addSwatch(QStringLiteral("none"), {QString(), tr("No Appearance")}, tr("No Appearance: back to the body's colour (a face) or the default (a body)"));
    // Any colour: the full picker (scripts type one into "appearance:hex").
    auto* more = new QPushButton(QStringLiteral("…"), grid);
    more->setObjectName("appearance:swatch:more");
    more->setToolTip(tr("More colours: any colour at all"));
    more->setFixedSize(18, 18);
    more->setCursor(Qt::PointingHandCursor);
    more->setStyleSheet(QStringLiteral("QPushButton { background: %1; border: 1px solid %2; border-radius: 2px; padding: 0; font-size: 9px; }"
                                       "QPushButton:hover { border: 1px solid %3; }")
                            .arg(theme::pal().field.name(), theme::pal().fieldBorder.name(), theme::pal().accent.name()));
    place(more);
    {   // (For scripts: every swatch's id, "appearance:swatch:<id>", by widget_text("appearance:swatches").)
        QStringList ids;
        for (const auto& [b, brush] : m_swatches)
            ids << b->objectName().mid(18);
        ids << QStringLiteral("more");
        grid->setObjectName("appearance:swatches");
        grid->setProperty("testText", ids.join(QLatin1Char(' ')));
    }
    box->layout()->addWidget(grid);
    box->show();
    m_hex = m_panel->addValue(tr("Color"), QStringLiteral("#"));
    m_hex->setObjectName("appearance:hex");
    m_hex->setPlaceholderText(QStringLiteral("#rrggbb"));
    disconnect(m_hex, nullptr, m_panel, nullptr);
    connect(m_hex, &QLineEdit::returnPressed, this, [this] {
        const QString c = m_hex->text().trimmed();
        if (!QColor::isValidColorName(c) || !c.startsWith('#') || c.size() != 7) {
            m_panel->setReadout(m_status, tr("<span style='color:%2'>%1 isn't a colour: #rrggbb</span>").arg(c.toHtmlEscaped(), theme::pal().danger.name()));
            return;
        }
        auto brush = currentBrush(); brush.color = c.toLower(); brush.name = tr("Custom"); choose(brush);
    });
    QPushButton* pick = m_panel->addButtonRow({}, tr("Choose Color..."));
    pick->setObjectName("appearance:choose");
    auto picker = [this] {
        const QColor c = QColorDialog::getColor(QColor(m_hex->text().trimmed()), m_panel->window(), tr("Appearance"));
        if (c.isValid()) {
            m_hex->setText(c.name());
            auto brush = currentBrush(); brush.color = c.name(); brush.name = tr("Custom"); choose(brush);
        }
    };
    connect(pick, &QPushButton::clicked, this, picker);
    connect(more, &QPushButton::clicked, this, picker);
    m_panel->beginGroup(tr("Surface Finish"));
    auto* presets = m_panel->addChoice(tr("Preset"), {tr("Custom"), tr("Polished Steel"), tr("Brushed Metal"), tr("Matte Plastic"), tr("Carbon Fiber")});
    presets->setObjectName("appearance:preset");
    connect(presets, &QComboBox::currentIndexChanged, this, [this](int index) {
        if (index == 1) choose({kSteelPaint, tr("Polished Steel"), {{"roughness", .08}, {"metallic", 1.0}}});
        if (index == 2) choose({kSteelPaint, tr("Brushed Metal"), {{"roughness", .38}, {"metallic", 1.0}}});
        if (index == 3) { auto b = currentBrush(); b.surface = {{"roughness", .85}, {"metallic", 0.0}}; choose(b); }
        if (index == 4) choose({kUntinted, tr("Carbon Fiber"), {{"roughness", .24}, {"metallic", .25}, {"pattern", "carbon_fiber"}, {"scale", {6.,6.}}}});
    });
    m_roughness = m_panel->addValue(tr("Roughness (0–1)"), ".45"); m_roughness->setObjectName("appearance:roughness");
    m_metallic = m_panel->addValue(tr("Metallic (0–1)"), "0"); m_metallic->setObjectName("appearance:metallic");
    m_textureScale = m_panel->addValue(tr("Texture tile (mm)"), "10"); m_textureScale->setObjectName("appearance:texture_scale");
    m_textureRotation = m_panel->addValue(tr("Texture angle (deg)"), "0"); m_textureRotation->setObjectName("appearance:texture_rotation");
    for (auto* field : {m_roughness, m_metallic, m_textureScale, m_textureRotation}) {
        disconnect(field, nullptr, m_panel, nullptr);
        connect(field, &QLineEdit::returnPressed, this, &AppearanceTool::finishChanged);
    }
    auto* texture = m_panel->addButtonRow({}, tr("Load Texture Image…")); texture->setObjectName("appearance:texture");
    connect(texture, &QPushButton::clicked, this, [this] {
        const auto path = m_host.askFile(false, tr("Texture"), tr("Images (*.png *.jpg *.jpeg *.bmp)"), {});
        if (path.isEmpty()) return;
        QFile file(path); QImage image;
        if (!file.open(QIODevice::ReadOnly)) { m_host.status(tr("Cannot read texture")); return; }
        const QByteArray data = file.readAll(); image.loadFromData(data);
        if (image.isNull() || image.width() > 8192 || image.height() > 8192 || data.size() > 48 * 1024 * 1024) { m_host.status(tr("Use an image up to 8192 pixels and 48 MB")); return; }
        auto b = currentBrush(); b.color = kUntinted; b.name = QFileInfo(path).fileName();
        b.surface.erase("pattern"); b.surface.erase("skin");
        b.surface["texture"] = {{"image", data.toBase64().toStdString()}, {"size", {image.width(), image.height()}}};
        b.surface["scale"] = {10.,10.}; choose(b);
    });
    auto* removeTexture = m_panel->addButtonRow({}, tr("Remove Texture")); removeTexture->setObjectName("appearance:remove_texture");
    connect(removeTexture, &QPushButton::clicked, this, [this] { auto b = currentBrush(); b.surface.erase("texture"); b.surface.erase("skin"); b.surface.erase("pattern"); choose(b); });
    m_panel->beginGroup(tr("Body Skin"));
    m_panel->addNote(tr("Select one body. Export its paint template, edit the PNG, then import it with the saved atlas."));
    auto* exportButton = m_panel->addButtonRow({}, tr("Export Skin Template…")); exportButton->setObjectName("appearance:export_skin");
    connect(exportButton, &QPushButton::clicked, this, &AppearanceTool::exportSkin);
    auto* importButton = m_panel->addButtonRow({}, tr("Import Painted Skin…")); importButton->setObjectName("appearance:import_skin");
    connect(importButton, &QPushButton::clicked, this, &AppearanceTool::importSkin);
    m_status = m_panel->addReadout();
    m_status->setObjectName("appearance:status");
    QPushButton* close = m_panel->addCloseButton();
    close->setObjectName("appearance:close");
    connect(close, &QPushButton::clicked, this, &ViewTool::finished);
    // (Enter in the colour's field makes it the colour; the dialog stays.)
    connect(m_panel, &CommandPanel::accepted, this, [this] {
        if (!m_hex->hasFocus() && !m_roughness->hasFocus() && !m_metallic->hasFocus() && !m_textureScale->hasFocus() && !m_textureRotation->hasFocus())
            emit finished();
    });
    connect(m_panel, &CommandPanel::cancelled, this, &ViewTool::finished);

    // What's selected is what it starts with: whole bodies, or faces.
    bool anyFace = false;
    for (const cc::render::SelectionItem& s : view->scene().selection)
        if (s.kind == cc::render::PickKind::Face || s.kind == cc::render::PickKind::Body) {
            m_picks.push_back(s);
            anyFace = anyFace || s.kind == cc::render::PickKind::Face;
        }
    if (anyFace)
        std::erase_if(m_picks, [](const cc::render::SelectionItem& s) { return s.kind != cc::render::PickKind::Face; });
    (anyFace ? m_faces : m_bodies)->setChecked(true);
    view->selectionFilter() = cc::render::SelectionFilter{!anyFace, anyFace, false, false};
    modelOnly();
    takeInput();
    choose({});   // (no colour yet: nothing painted)
    m_brush.reset();
    const auto initial = currentBrush();
    m_hex->setText(initial.color);
    m_roughness->setText(QString::number(initial.surface.value("roughness", .45)));
    m_metallic->setText(QString::number(initial.surface.value("metallic", 0.0)));
    m_textureScale->setText(QString::number(initial.surface.value("scale", Json::array({10.,10.}))[0].get<double>()));
    m_textureRotation->setText(QString::number(initial.surface.value("rotation", 0.0)));
    showPicks();
    m_panel->show();
    m_panel->reposition();
}

AppearanceTool::~AppearanceTool()
{
    endStroke(true);   // (closed mid-stroke: what it painted kept, as one step)
    auto* view = m_host.viewport->view();
    view->selectionFilter() = m_filterBefore;
    view->scene().selection.clear();
    view->hoverNone();
    m_host.viewport->sceneChanged();
    delete m_panel;
}

void AppearanceTool::setFaces(bool faces)
{
    m_bodies->setChecked(!faces);
    m_faces->setChecked(faces);
    m_host.viewport->view()->selectionFilter() = cc::render::SelectionFilter{!faces, faces, false, false};
    m_picks.clear();
    showPicks();
}

QString AppearanceTool::describe(const std::vector<cc::render::SelectionItem>& items) const
{
    int bodies = 0, faces = 0;
    for (const auto& s : items)
        (s.kind == cc::render::PickKind::Body ? bodies : faces)++;
    if (bodies == 1 && !faces) {
        std::string body, path;
        cc::doc::splitObjectId(items[0].object, body, path);
        QString name = tr("the body");
        const auto r = m_host.last();
        if (r && r->definition)
            if (auto n = r->definition->bodyNames.find(body); n != r->definition->bodyNames.end())
                name = QString::fromStdString(n->second);
        // A part placed more than once is one body: every placement takes the colour (Fusion's).
        int placed = 0;
        for (const auto& o : m_host.viewport->view()->scene().objects()) {
            std::string b, p;
            cc::doc::splitObjectId(o.id, b, p);
            placed += b == body && !p.empty();
        }
        return placed > 1 ? tr("%1, all %2 placements of it").arg(name).arg(placed) : name;
    }
    if (bodies)
        return tr("%n bodies", nullptr, bodies);
    return tr("%n face(s)", nullptr, faces);
}

void AppearanceTool::choose(const Brush& b)
{
    m_brush = b;
    m_roughness->setText(QString::number(b.surface.value("roughness", .45)));
    m_metallic->setText(QString::number(b.surface.value("metallic", 0.0)));
    m_textureScale->setText(QString::number(b.surface.value("scale", Json::array({10.,10.}))[0].get<double>()));
    m_textureRotation->setText(QString::number(b.surface.value("rotation", 0.0)));
    // The current one marked: a ring round it.
    for (auto& [button, brush] : m_swatches) {
        const bool current = m_brush && brush.color == m_brush->color && brush.name == m_brush->name;
        const QString fill = brush.color.isEmpty() ? QStringLiteral("qlineargradient(x1:0, y1:1, x2:1, y2:0, stop:0 %1, stop:0.46 %1, stop:0.5 %2, "
                                                                     "stop:0.54 %1, stop:1 %1)").arg(theme::pal().field.name(), theme::pal().danger.name())
                                                   : brush.color;
        button->setStyleSheet(QStringLiteral("QPushButton { background: %1; border: %2px solid %3; border-radius: 2px; padding: 0; }"
                                             "QPushButton:hover { border: 2px solid %4; }")
                                  .arg(fill, current ? QStringLiteral("2") : QStringLiteral("1"),
                                       current ? theme::pal().accent.name() : theme::pal().fieldBorder.name(), theme::pal().accent.name()));
    }
    if (!b.color.isEmpty())
        m_hex->setText(b.color);
    if (!m_picks.empty() && (!b.color.isEmpty() || !b.name.isEmpty()))
        paint(m_picks);
    else
        showPicks();
}

void AppearanceTool::paint(const std::vector<cc::render::SelectionItem>& items)
{
    const auto doc = m_host.document();
    if (!doc || !m_brush || items.empty())
        return;
    auto& scene = m_host.viewport->view()->scene();
    Json bodies = Json::array(), faces = Json::array();
    for (const cc::render::SelectionItem& s : items) {
        std::string body, path;
        cc::doc::splitObjectId(s.object, body, path);
        const int i = scene.indexOf(s.object);
        if (s.kind == cc::render::PickKind::Body) {
            if (std::find(bodies.begin(), bodies.end(), Json(body)) == bodies.end())
                bodies.push_back(body);
        } else if (i >= 0 && size_t(s.index) < scene.objects()[size_t(i)].mesh->faces.size()) {
            faces.push_back({{"body", body}, {"kind", "face"}, {"topo", scene.objects()[size_t(i)].mesh->faces[size_t(s.index)].topoIndex}});
        }
    }
    const QString what = describe(items);
    try {
        Json args{{"bodies", bodies}, {"faces", faces}};
        args["color"] = m_brush->color.isEmpty() ? Json(nullptr) : Json(m_brush->color.toStdString());
        if (!m_brush->color.isEmpty())
            args["name"] = m_brush->name.toStdString();
        args["surface"] = m_brush->surface;
        doc->apply("appearance.set", args);
        const QString done = m_brush->color.isEmpty() ? tr("No appearance on %1").arg(what) : tr("%1 on %2").arg(m_brush->name, what);
        m_panel->setReadout(m_status, QStringLiteral("<b>%1</b><br><span style='color:%2'>%3</span>")
                                          .arg(done.toHtmlEscaped(), theme::pal().textDim.name(), tr("Another colour changes it again. Ctrl+Z undoes")));
        m_host.status(done + tr("  (Ctrl+Z undoes)"));
    } catch (const std::exception& e) {
        m_panel->setReadout(m_status, QStringLiteral("<span style='color:%2'>%1</span>").arg(QString::fromUtf8(e.what()).toHtmlEscaped(), theme::pal().danger.name()));
        m_host.status(QString::fromUtf8(e.what()));
    }
    m_picks = items;
    m_host.viewport->view()->hoverNone();   // (the colour, not a hover over it)
    showPicks();
}

void AppearanceTool::showPicks()
{
    // Picks by their outline: their edges, as selected edges are drawn, so the colour on them isn't covered.
    auto* view = m_host.viewport->view();
    auto& scene = view->scene();
    std::vector<cc::render::SelectionItem> shown;
    const auto r = m_host.last();
    for (const cc::render::SelectionItem& s : m_picks) {
        const int i = scene.indexOf(s.object);
        if (i < 0 || !scene.objects()[size_t(i)].mesh)
            continue;
        const auto& mesh = *scene.objects()[size_t(i)].mesh;
        std::set<int> faceTopo;
        if (s.kind == cc::render::PickKind::Face && size_t(s.index) < mesh.faces.size())
            faceTopo.insert(int(mesh.faces[size_t(s.index)].topoIndex));
        std::shared_ptr<const cc::doc::Topology> topo;
        if (s.kind == cc::render::PickKind::Face && r && r->finalState) {
            std::string body, path;
            cc::doc::splitObjectId(s.object, body, path);
            if (const cc::doc::Body* b = r->finalState->body(body))
                topo = b->topology();
        }
        for (size_t e = 0; e < mesh.edges.size(); ++e) {
            bool on = s.kind == cc::render::PickKind::Body;
            if (!on && topo && mesh.edges[e].topoIndex < topo->edgeFaces.size())
                for (int f : topo->edgeFaces[mesh.edges[e].topoIndex])
                    on = on || faceTopo.count(f);
            if (on)
                shown.push_back({s.object, cc::render::PickKind::Edge, int(e)});
        }
    }
    scene.selection = shown;
    m_host.viewport->sceneChanged();
    const bool faces = m_faces->isChecked();
    QString hint;
    if (!m_brush)
        hint = m_picks.empty() ? (faces ? tr("Pick a colour, then click faces to paint them") : tr("Pick a colour, then click bodies to paint them"))
                               : tr("%1 picked: a colour paints it").arg(describe(m_picks));
    else if (m_status->text().isEmpty() || m_picks.empty())
        hint = (m_brush->color.isEmpty() ? tr("No Appearance") : m_brush->name) + ": " +
               (faces ? tr("click faces, or drag over them, to paint them") : tr("click bodies, or drag over them, to paint them"));
    if (!hint.isEmpty())
        m_panel->setReadout(m_status, QStringLiteral("<span style='color:%1'>%2</span>").arg(theme::pal().textDim.name(), hint.toHtmlEscaped()));
}

void AppearanceTool::modelChanged()
{
    showPicks();
}

bool AppearanceTool::mousePress(QMouseEvent* e)
{
    if (e->button() != Qt::LeftButton)
        return false;
    m_pressed = true;
    m_strokeCancelled = false;
    m_pressAt = e->position();
    return true;
}

bool AppearanceTool::mouseMove(QMouseEvent* e)
{
    if (!(e->buttons() & Qt::LeftButton)) {
        m_host.viewport->view()->hoverAt(e->position());
        return true;
    }
    // With a colour: a drag paints what it passes over (as clicking each would), one undo step for the stroke.
    if (m_pressed && m_brush && !m_stroking && !m_strokeCancelled && (e->position() - m_pressAt).manhattanLength() > 4) {
        m_stroking = true;
        m_strokeOpen = false;
        m_stroke.clear();
        m_strokeBefore = m_picks;
        m_strokeLast = m_pressAt;
        m_host.viewport->view()->hoverNone();
        strokeTo(m_pressAt);
    }
    if (m_stroking)
        strokeTo(e->position());
    return true;
}

void AppearanceTool::strokeTo(QPointF to)
{
    auto* view = m_host.viewport->view();
    const auto doc = m_host.document();
    if (!doc)
        return;
    // Everything along the way, however fast the mouse went (paint selection's steps).
    const QPointF d = to - m_strokeLast;
    const int n = std::clamp(int(std::hypot(d.x(), d.y()) / 6.0), 1, 256);
    const size_t before = m_stroke.size();
    for (int i = (m_stroke.empty() && to == m_strokeLast) ? n : 1; i <= n; ++i) {
        const cc::render::PickResult hit = view->modelCandidateAt(m_strokeLast + d * (double(i) / n));
        if (!hit.hit() || std::find(m_stroke.begin(), m_stroke.end(), hit.item) != m_stroke.end())
            continue;
        if (!m_strokeOpen) {
            doc->beginTransaction("Paint appearance");
            m_strokeOpen = true;
        }
        m_stroke.push_back(hit.item);
        paint({hit.item});
    }
    m_strokeLast = to;
    if (m_stroke.size() != before) {
        m_picks = m_stroke;
        showPicks();
    }
}

void AppearanceTool::endStroke(bool keep)
{
    if (!m_stroking)
        return;
    m_stroking = false;
    const auto doc = m_host.document();
    if (m_strokeOpen && doc && doc->inTransaction()) {
        try {
            if (keep)
                doc->commitTransaction();
            else
                doc->abortTransaction();
        } catch (const std::exception& e) {
            m_host.status(QString::fromUtf8(e.what()));
        }
    }
    m_strokeOpen = false;
    if (!keep) {
        m_picks = m_strokeBefore;
        m_panel->setReadout(m_status, QStringLiteral("<span style='color:%1'>%2</span>").arg(theme::pal().textDim.name(), tr("Stroke taken back").toHtmlEscaped()));
        m_host.status(tr("Paint stroke taken back"));
        showPicks();
        return;
    }
    if (m_stroke.empty())
        return;
    const QString done = (m_brush && m_brush->color.isEmpty()) ? tr("No appearance on %1").arg(describe(m_stroke))
                                                               : tr("%1 on %2").arg(m_brush ? m_brush->name : QString(), describe(m_stroke));
    m_panel->setReadout(m_status, QStringLiteral("<b>%1</b><br><span style='color:%2'>%3</span>")
                                      .arg(done.toHtmlEscaped(), theme::pal().textDim.name(), tr("One stroke, one undo: Ctrl+Z takes it back")));
    m_host.status(done + tr("  (one stroke: Ctrl+Z undoes it)"));
    m_picks = m_stroke;
    showPicks();
}

void AppearanceTool::cursorMoved(QPointF at)
{
    m_host.viewport->view()->hoverAt(at);
}

void AppearanceTool::selectBox(const cc::render::SelectionBox& box)
{
    m_host.viewport->view()->addBoxItems(box, m_picks);
    showPicks();
}

bool AppearanceTool::mouseRelease(QMouseEvent* e)
{
    if (e->button() != Qt::LeftButton || !m_pressed)
        return false;
    m_pressed = false;
    if (m_stroking) {
        strokeTo(e->position());
        endStroke(true);
        return true;
    }
    if ((e->position() - m_pressAt).manhattanLength() > 4)
        return true;
    auto* view = m_host.viewport->view();
    const cc::render::PickResult hit = view->modelCandidateAt(e->position());
    if (!hit.hit()) {
        // A click on nothing: nothing picked any more.
        m_picks.clear();
        showPicks();
        return true;
    }
    const bool adding = e->modifiers() & (Qt::ShiftModifier | Qt::ControlModifier);
    if (m_brush) {
        // Painting: what's clicked takes the colour at once (with Shift / Ctrl, along with what was painted last).
        const std::vector<cc::render::SelectionItem> before = m_picks;
        paint({hit.item});
        if (adding) {
            m_picks = before;
            if (std::find(m_picks.begin(), m_picks.end(), hit.item) == m_picks.end())
                m_picks.push_back(hit.item);
            showPicks();
        }
        return true;
    }
    // No colour yet: clicks pick (again: unpick), for the first colour to paint.
    const auto it = std::find(m_picks.begin(), m_picks.end(), hit.item);
    if (it != m_picks.end())
        m_picks.erase(it);
    else
        m_picks.push_back(hit.item);
    showPicks();
    return true;
}

bool AppearanceTool::keyPress(QKeyEvent* e)
{
    if (e->key() == Qt::Key_Escape && m_stroking) {   // (the stroke undone; the tool stays, the release that follows is its)
        endStroke(false);
        m_strokeCancelled = true;
        return true;
    }
    if (e->key() == Qt::Key_Escape || e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter) {
        emit finished();
        return true;
    }
    return false;
}

// ---- Deviation Analysis --------------------------------------------------------------------------

namespace {

// Bands of distance over tolerance, -4 to 4: seven, by the usual convention of inspection software (green in tolerance, warm out,
// cool in). Fixed colours, in every theme: they mean something.
struct DeviationBand {
    double upTo;
    QString color;
};
std::array<DeviationBand, 7> deviationBands()
{
    const auto& p = theme::pal();
    return {{{-3, p.bandCool3.name()}, {-2, p.bandCool2.name()}, {-1, p.bandCool1.name()}, {1, p.bandOk.name()},
             {2, p.bandWarm1.name()}, {3, p.bandWarm2.name()}, {4, p.bandWarm3.name()}}};
}

const QImage& deviationRamp()
{
    static const QImage ramp = [] {
        QImage img(320, 1, QImage::Format_RGBA8888);
        for (int x = 0; x < img.width(); ++x) {
            const double at = (x + 0.5) / img.width() * 8 - 4;
            QColor c;
            for (const DeviationBand& b : deviationBands())
                if (at <= b.upTo) {
                    c = QColor(b.color);
                    break;
                }
            img.setPixelColor(x, 0, c);
        }
        return img;
    }();
    return ramp;
}

} // namespace

DeviationTool::DeviationTool(ToolHost host) : ViewTool(std::move(host))
{
    auto* view = m_host.viewport->view();
    m_filterBefore = view->selectionFilter();
    view->selectionFilter() = cc::render::SelectionFilter{true, false, false, false};
    modelOnly();
    m_panel = new CommandPanel(m_host.viewport, tr("Deviation Analysis"));
    m_panel->setObjectName("deviation:panel");
    m_panel->addSelection(tr("Scan"));
    m_panel->addSelection(tr("Compare To"));
    m_tolerance = m_panel->addValue(tr("Tolerance"), QSettings().value("deviation/tolerance", QStringLiteral("0.2 mm")).toString());
    m_tolerance->setObjectName("deviation:tolerance");
    connect(m_tolerance, &QLineEdit::editingFinished, this, [this] {
        QSettings().setValue("deviation/tolerance", m_tolerance->text());
        paint();
    });
    m_tolerance->installEventFilter(this);
    m_status = m_panel->addReadout();
    m_status->setObjectName("deviation:status");
    QPushButton* close = m_panel->addCloseButton();
    close->setObjectName("deviation:close");
    connect(m_panel, &CommandPanel::accepted, this, &ViewTool::finished);
    connect(m_panel, &CommandPanel::cancelled, this, &ViewTool::finished);
    // A lone mesh is the scan; whole bodies selected first are what it's compared to.
    if (const auto r = m_host.last(); r && r->finalState) {
        std::vector<std::string> meshes;
        for (const auto& b : r->finalState->bodies)
            if (cc::kernel::isMeshShape(b->shape))
                meshes.push_back(b->id);
        if (meshes.size() == 1)
            m_scan = meshes[0];
    }
    for (const cc::render::SelectionItem& s : view->scene().selection)
        if (s.kind == cc::render::PickKind::Body && s.object != m_scan) {
            std::string body, path;
            cc::doc::splitObjectId(s.object, body, path);
            if (m_scan.empty() && path.empty() && m_host.last() && m_host.last()->finalState && m_host.last()->finalState->body(body) &&
                cc::kernel::isMeshShape(m_host.last()->finalState->body(body)->shape))
                m_scan = body;
            else
                m_compare.push_back(body);
        }
    m_panel->setActive(m_scan.empty() ? 0 : 1);
    takeInput();
    updatePicks();
    m_panel->show();
    m_panel->reposition();
    compute();
}

DeviationTool::~DeviationTool()
{
    ++m_run;
    auto* view = m_host.viewport->view();
    view->selectionFilter() = m_filterBefore;
    view->scene().selection.clear();
    view->hoverNone();
    view->setToolImages({});
    m_host.viewport->sceneChanged();
    delete m_panel;
}

bool DeviationTool::eventFilter(QObject* watched, QEvent* e)
{
    // Enter in the tolerance recolours: what it was typed to see mustn't close with it.
    if (watched == m_tolerance && e->type() == QEvent::KeyPress) {
        const int key = static_cast<QKeyEvent*>(e)->key();
        if (key == Qt::Key_Return || key == Qt::Key_Enter) {
            QSettings().setValue("deviation/tolerance", m_tolerance->text());
            paint();
            return true;
        }
    }
    return ViewTool::eventFilter(watched, e);
}

void DeviationTool::modelChanged()
{
    const auto r = m_host.last();
    if (r && r->generation != m_generation)
        compute();
}

void DeviationTool::updatePicks()
{
    const auto r = m_host.last();
    const auto name = [&](const std::string& id) { return r ? QString::fromStdString(r->bodyName(id)) : QString::fromStdString(id); };
    if (m_scan.empty())
        m_panel->setSelection(0, tr("Pick the scan"), false);
    else
        m_panel->setSelection(0, name(m_scan), true);
    if (m_compare.empty())
        m_panel->setSelection(1, tr("All other bodies"), false);
    else if (m_compare.size() == 1)
        m_panel->setSelection(1, name(m_compare[0]), true);
    else
        m_panel->setSelection(1, tr("%1 bodies").arg(m_compare.size()), true);
}

void DeviationTool::compute()
{
    const auto r = m_host.last();
    if (!r || !r->finalState)
        return;
    m_generation = r->generation;
    const unsigned run = ++m_run;
    const cc::doc::Body* scan = m_scan.empty() ? nullptr : r->finalState->body(m_scan);
    if (!scan) {
        m_found = {};
        m_host.viewport->view()->setToolImages({});
        m_panel->setReadout(m_status, tr("Click the scan to compare"));
        return;
    }
    std::vector<TopoDS_Shape> others;
    for (const auto& b : r->finalState->bodies) {
        if (b->id == m_scan)
            continue;
        if (m_compare.empty() ? !cc::kernel::isMeshShape(b->shape) : std::find(m_compare.begin(), m_compare.end(), b->id) != m_compare.end())
            others.push_back(b->shape);
    }
    if (others.empty()) {
        m_found = {};
        m_host.viewport->view()->setToolImages({});
        m_panel->setReadout(m_status, tr("There's no body to compare the scan to yet"));
        return;
    }
    m_panel->setReadout(m_status, tr("Computing..."));
    QPointer<DeviationTool> self(this);
    std::thread([self, run, shape = scan->shape, others = std::move(others), keep = r] {
        Found found;
        try {
            const cc::kernel::TriMesh m = cc::kernel::meshOf(shape);
            cc::kernel::TriMesh to;
            for (const TopoDS_Shape& other : others) {
                // Finely: a body's own chords mustn't read as deviation.
                const cc::kernel::TriMesh one = cc::kernel::meshOf(other, 0.01, 0.1);
                const int base = int(to.points.size());
                to.points.insert(to.points.end(), one.points.begin(), one.points.end());
                for (const auto& t : one.tris)
                    to.tris.push_back({t[0] + base, t[1] + base, t[2] + base});
            }
            found.distances = cc::kernel::distancesTo(to, m.points);
            found.vertices.reserve(m.tris.size() * 12);
            for (const auto& t : m.tris)
                for (int v : t) {
                    const auto& p = m.points[size_t(v)];
                    found.vertices.insert(found.vertices.end(), {float(p[0]), float(p[1]), float(p[2]), found.distances[size_t(v)]});
                }
        } catch (const std::exception& e) {
            found.error = QString::fromUtf8(e.what());
        }
        QMetaObject::invokeMethod(qApp, [self, run, found = std::move(found)]() mutable {
            if (self)
                self->finishCompute(std::move(found), run);
        }, Qt::QueuedConnection);
    }).detach();
}

void DeviationTool::finishCompute(Found found, unsigned run)
{
    if (run != m_run)
        return;
    m_found = std::move(found);
    paint();
}

void DeviationTool::paint()
{
    auto* view = m_host.viewport->view();
    if (!m_found.error.isEmpty()) {
        view->setToolImages({});
        m_panel->setReadout(m_status, m_found.error);
        return;
    }
    if (m_found.distances.empty())
        return;
    const auto doc = m_host.document();
    if (!doc)
        return;
    const auto def = doc->definition();
    double tolerance = 0;
    try {
        tolerance = cc::doc::evaluateExpression(units::input(m_tolerance->text(), "mm", *def).toStdString(),
                                               cc::doc::UnitKind::Length, def->params, def->params.evaluate());
    } catch (const std::exception&) {
    }
    if (tolerance <= 0) {
        m_panel->setReadout(m_status, tr("Tolerance must be a length greater than zero"));
        return;
    }
    m_paintedTolerance = tolerance;
    cc::render::ModelImage item;
    item.id = "deviation";
    item.image = deviationRamp();
    item.imageKey = 1;
    item.vertices.reserve(m_found.vertices.size() / 4 * 5);
    for (size_t i = 0; i + 3 < m_found.vertices.size(); i += 4) {
        const double u = (std::clamp(double(m_found.vertices[i + 3]) / tolerance, -3.99, 3.99) + 4) / 8;
        item.vertices.insert(item.vertices.end(), {m_found.vertices[i], m_found.vertices[i + 1], m_found.vertices[i + 2], float(u), 0.5f});
    }
    std::vector<cc::render::ModelImage> images;
    images.push_back(std::move(item));
    view->setToolImages(std::move(images));
    // Numbers.
    std::vector<float> sizes(m_found.distances.size());
    double outside = 0, inside = 0;
    size_t within = 0;
    for (size_t i = 0; i < sizes.size(); ++i) {
        const double d = m_found.distances[i];
        sizes[i] = float(std::abs(d));
        outside = std::max(outside, d);
        inside = std::min(inside, d);
        if (std::abs(d) <= tolerance)
            ++within;
    }
    std::sort(sizes.begin(), sizes.end());
    const auto at = [&](double q) { return double(sizes[std::min(sizes.size() - 1, size_t(q * double(sizes.size())))]); };
    const QString unit = units::length(*def);
    QString html = tr("Within %1: <b>%2 %</b><br>Median %3, 90% %4<br>Worst +%5 / %6")
                       .arg(units::format(tolerance, unit), QString::number(100.0 * double(within) / double(sizes.size()), 'f', 1),
                            units::format(at(0.5), unit), units::format(at(0.9), unit), units::format(outside, unit), units::format(inside, unit));
    html += QStringLiteral("<br>");
    const auto swatch = [](const QString& c) { return QStringLiteral("<span style=\"background:%1\">&nbsp;&nbsp;&nbsp;</span>").arg(c); };
    const auto bands = deviationBands();
    html += swatch(bands[6].color) + swatch(bands[5].color) + swatch(bands[4].color) + tr(" scan outside body");
    html += QStringLiteral("<br>") + swatch(bands[3].color) + tr(" within tolerance");
    html += QStringLiteral("<br>") + swatch(bands[0].color) + swatch(bands[1].color) + swatch(bands[2].color) + tr(" scan inside body");
    m_panel->setReadout(m_status, html);
}

bool DeviationTool::mousePress(QMouseEvent* e)
{
    if (e->button() != Qt::LeftButton)
        return false;
    m_pressed = true;
    m_pressAt = e->position();
    return true;
}

bool DeviationTool::mouseMove(QMouseEvent* e)
{
    return m_pressed && (e->position() - m_pressAt).manhattanLength() <= 4;
}

void DeviationTool::cursorMoved(QPointF at)
{
    auto* view = m_host.viewport->view();
    view->hoverAt(at * view->devicePixelRatio());
}

void DeviationTool::selectBox(const cc::render::SelectionBox& box)
{
    auto* view = m_host.viewport->view();
    const auto items = view->boxItems(box, view->selectionFilter());
    if (items.empty())
        return;
    std::set<std::string> bodies;
    for (const auto& item : items) {
        std::string body, path;
        cc::doc::splitObjectId(item.object, body, path);
        bodies.insert(body);
    }
    if (m_panel->active() == 0) {
        if (bodies.size() != 1) {
            m_host.status(tr("Select just one scan body"));
            return;
        }
        m_scan = *bodies.begin();
        std::erase(m_compare, m_scan);
        m_panel->setActive(1);
    } else {
        for (const auto& body : bodies) {
            if (body == m_scan)
                continue;
            const auto it = std::find(m_compare.begin(), m_compare.end(), body);
            if (it == m_compare.end())
                m_compare.push_back(body);
            else if (box.modifiers & Qt::ControlModifier)
                m_compare.erase(it);
        }
    }
    updatePicks();
    compute();
}

bool DeviationTool::mouseRelease(QMouseEvent* e)
{
    if (e->button() != Qt::LeftButton || !m_pressed)
        return false;
    m_pressed = false;
    if ((e->position() - m_pressAt).manhattanLength() > 4)
        return true;
    auto* view = m_host.viewport->view();
    const cc::render::PickResult hit = view->modelCandidateAt(e->position());
    if (!hit.hit())
        return true;
    std::string body, path;
    cc::doc::splitObjectId(hit.item.object, body, path);
    if (m_panel->active() == 0) {
        m_scan = body;
        m_compare.erase(std::remove(m_compare.begin(), m_compare.end(), body), m_compare.end());
        m_panel->setActive(1);
    } else if (body != m_scan) {
        const auto it = std::find(m_compare.begin(), m_compare.end(), body);
        if (it != m_compare.end())
            m_compare.erase(it);
        else
            m_compare.push_back(body);
    }
    updatePicks();
    compute();
    return true;
}

bool DeviationTool::keyPress(QKeyEvent* e)
{
    if (e->key() == Qt::Key_Escape || e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter) {
        emit finished();
        return true;
    }
    return false;
}

// ---- Interference --------------------------------------------------------------------------------

InterferenceTool::InterferenceTool(ToolHost host) : ViewTool(std::move(host))
{
    auto* view = m_host.viewport->view();
    m_filterBefore = view->selectionFilter();
    view->selectionFilter() = cc::render::SelectionFilter{true, false, false, false};
    modelOnly();
    m_panel = new CommandPanel(m_host.viewport, tr("Interference"));
    m_panel->setObjectName("interference:panel");
    const int field = m_panel->addSelection(tr("Bodies"));
    m_panel->setSelection(field, tr("All bodies"), false);
    m_panel->setActive(field);
    // (Fusion's Interference options, and ours: a bought part's own bodies, the design's allowed overlaps, exact volumes.)
    m_withinParts = m_panel->addCheck(tr("Include Parts' Own Bodies"), false);
    m_withinParts->setObjectName("interference:within_parts");
    m_withinParts->setToolTip(tr("Check the bodies of one inserted or imported part against each other too (a bought servo's screws in its case)"));
    m_showAllowed = m_panel->addCheck(tr("Show Allowed Overlaps"), false);
    m_showAllowed->setObjectName("interference:show_allowed");
    m_exact = m_panel->addCheck(tr("Exact Volumes"), true);
    m_exact->setObjectName("interference:exact");
    m_exact->setToolTip(tr("Off: bodies that touch or cross by their triangles too (fast, approximate)"));
    m_compute = m_panel->addButtonRow({}, tr("Compute"));
    m_compute->setObjectName("interference:compute");
    connect(m_compute, &QPushButton::clicked, this, [this] { compute(); });
    m_status = m_panel->addReadout();
    m_status->setObjectName("interference:status");
    QWidget* box = m_panel->addList();
    m_results = new QListWidget(box);
    m_results->setObjectName("interference:results");
    m_results->setFixedHeight(130);
    m_results->setSelectionMode(QAbstractItemView::SingleSelection);
    box->layout()->addWidget(m_results);
    box->layout()->setContentsMargins(0, 2, 0, 2);
    box->setObjectName("interference:results_box");
    connect(m_results, &QListWidget::currentRowChanged, this, [this] { showOverlaps(); });
    QPushButton* close = m_panel->addCloseButton();
    close->setObjectName("interference:close");
    connect(m_panel, &CommandPanel::accepted, this, &ViewTool::finished);
    connect(m_panel, &CommandPanel::cancelled, this, &ViewTool::finished);

    // Whole bodies selected beforehand are what it looks at.
    for (const cc::render::SelectionItem& s : view->scene().selection)
        if (s.kind == cc::render::PickKind::Body)
            m_picks.push_back(s);
    takeInput();
    updatePicks();
    m_panel->show();
    m_panel->reposition();
}

InterferenceTool::~InterferenceTool()
{
    if (m_cancel)
        m_cancel->store(true);
    auto* view = m_host.viewport->view();
    view->selectionFilter() = m_filterBefore;
    view->scene().selection.clear();
    view->hoverNone();
    m_host.showExtra({});
    m_host.viewport->sceneChanged();
    delete m_panel;
}

void InterferenceTool::updatePicks()
{
    auto* view = m_host.viewport->view();
    view->scene().selection = m_picks;
    m_host.viewport->sceneChanged();
    if (m_picks.empty())
        m_panel->setSelection(0, tr("All bodies"), false);
    else
        m_panel->setSelection(0, tr("%1 selected").arg(m_picks.size()), true);
}

QString InterferenceTool::displayName(const std::string& object) const
{
    std::string body, path;
    cc::doc::splitObjectId(object, body, path);
    const auto r = m_host.last();
    QString name = r ? QString::fromStdString(r->bodyName(body)) : QString::fromStdString(body);
    if (path.empty())
        return name;
    // Where it's placed, by the names the browser shows ("Arm:1"), not the path's ids ("o2").
    QStringList where;
    for (const QString& id : QString::fromStdString(path).split('/', Qt::SkipEmptyParts)) {
        const cc::doc::Occurrence* o = r && r->definition ? r->definition->occurrence(id.toStdString()) : nullptr;
        where << (o ? QString::fromStdString(o->name) : id);
    }
    return where.join(QChar('/')) + QStringLiteral(" ") + name;
}

void InterferenceTool::compute()
{
    const auto r = m_host.last();
    const auto doc = m_host.document();
    if (!r || !doc || m_busy)
        return;
    const cc::doc::LiveAssembly* live = r->assembly ? doc->liveFor(r->assembly.get()) : nullptr;
    std::vector<cc::doc::InterferenceItem> items = cc::doc::interferenceItems(*r, live);
    if (!m_picks.empty()) {
        if (m_picks.size() < 2) {
            m_panel->setReadout(m_status, tr("Pick two or more bodies, or none for all of them"));
            return;
        }
        items.erase(std::remove_if(items.begin(), items.end(), [&](const cc::doc::InterferenceItem& i) {
                        return std::none_of(m_picks.begin(), m_picks.end(), [&](const cc::render::SelectionItem& s) { return s.object == i.object; });
                    }), items.end());
    }
    m_busy = true;
    m_compute->setEnabled(false);
    m_found.clear();
    m_results->clear();
    m_host.showExtra({});
    m_panel->setReadout(m_status, tr("Computing..."));
    m_computedGeneration = r->generation;
    const unsigned run = ++m_run;
    m_cancel = std::make_shared<std::atomic<bool>>(false);
    // The same check as d.interference (cc/doc/Interference.h): boxes, triangles, then booleans on all cores, answers kept
    // per pair (a second Compute after an edit looks only at what changed), the design's allowed overlaps left out.
    cc::doc::InterferenceOptions o;
    o.withinParts = m_withinParts->isChecked();
    o.reportAllowed = m_showAllowed->isChecked();
    o.exact = m_exact->isChecked();
    o.allowed = r->definition ? cc::doc::allowedOverlaps(*r->definition) : std::vector<cc::doc::AllowedOverlap>{};
    o.scope = "doc:" + std::to_string(reinterpret_cast<uintptr_t>(doc.get()));
    o.cancel = m_cancel.get();
    // (What it reads is its own to read: the shapes are shared, and never changed once made.)
    QPointer<InterferenceTool> self(this);
    std::thread([self, run, items = std::move(items), cancel = m_cancel, keep = r, o] {
        std::vector<Found> found;
        Summary sum;
        try {
            const cc::doc::InterferenceReport rep = cc::doc::checkInterference(items, o);
            const auto take = [&](const cc::doc::InterferenceHit& h) {
                std::shared_ptr<cc::kernel::MeshData> mesh;
                if (!h.overlap.IsNull()) {
                    mesh = std::make_shared<cc::kernel::MeshData>(cc::kernel::tessellateCopy(h.overlap, {}));
                    mesh->buildPickData();
                }
                Found f{h.a, h.b, h.volume, std::move(mesh)};
                f.method = h.method;
                f.allowed = h.isAllowed;
                f.reason = h.allowed;
                found.push_back(std::move(f));
            };
            for (const auto& h : rep.hits)
                take(h);
            for (const auto& h : rep.allowed)
                take(h);
            for (const auto& x : rep.failed) {
                Found f{x.a, x.b, std::numeric_limits<double>::quiet_NaN(), nullptr};
                f.failed = x.error;
                found.push_back(std::move(f));
            }
            sum.seconds = rep.stats.seconds;
            sum.cached = rep.stats.cached;
            sum.allowedSkipped = rep.stats.allowed;
            sum.samePart = rep.stats.samePart;
        } catch (const std::exception& e) {
            spdlog::warn("interference: {}", e.what());
        }
        if (cancel->load())
            return;
        QMetaObject::invokeMethod(qApp, [self, run, found = std::move(found), sum]() mutable {
            if (self)
                self->finishCompute(std::move(found), run, sum);
        }, Qt::QueuedConnection);
    }).detach();
}

void InterferenceTool::finishCompute(std::vector<Found> found, unsigned run, Summary sum)
{
    if (run != m_run)
        return;
    m_busy = false;
    m_compute->setEnabled(true);
    m_found = std::move(found);
    m_results->clear();
    int hits = 0, allowed = 0, failed = 0;
    for (const Found& f : m_found) {
        QString text = displayName(f.a) + QStringLiteral(" / ") + displayName(f.b) + QStringLiteral(":  ");
        QString tip;
        if (!f.failed.empty()) {
            ++failed;
            text += tr("couldn't check");
            tip = QString::fromStdString(f.failed);
        } else {
            const QString volume = std::isfinite(f.volume) ? (f.method == "mesh" ? QStringLiteral("~") : QString()) +
                                                                 QString::number(f.volume, 'f', 3) + QStringLiteral(" mm³")
                                                           : tr("crossing (open mesh)");
            text += volume;
            tip = volume + (f.method == "mesh" ? tr(" (from the triangles: a mesh body)") : f.method == "contained" ? tr(" (one inside the other)") : QString());
            if (f.allowed) {
                ++allowed;
                text += tr("  (allowed)");
                if (!f.reason.empty())
                    tip += QStringLiteral("; ") + tr("allowed: %1").arg(QString::fromStdString(f.reason));
            } else {
                ++hits;
            }
        }
        auto* it = new QListWidgetItem(text, m_results);
        it->setToolTip(tip);
    }
    m_results->parentWidget()->setVisible(!m_found.empty());
    QString status = hits == 0 ? tr("No interference") : tr("%n interference(s)", nullptr, hits);
    if (allowed)
        status += tr(", %n allowed", nullptr, allowed);
    else if (sum.allowedSkipped)
        status += tr(" (%n allowed pair(s) left out)", nullptr, sum.allowedSkipped);
    if (failed)
        status += tr(", %n couldn't be checked", nullptr, failed);
    m_panel->setReadout(m_status, status);
    m_status->setToolTip(tr("%1 s; %2 pair(s) as before; %3 pair(s) of one part's own bodies left out")
                             .arg(sum.seconds, 0, 'f', 1).arg(sum.cached).arg(sum.samePart));
    showOverlaps();
}

void InterferenceTool::showOverlaps()
{
    // All of them, or the row chosen.
    std::vector<cc::render::SceneObject> extra;
    const int only = m_results->currentRow();
    for (size_t i = 0; i < m_found.size(); ++i) {
        if (only >= 0 && size_t(only) != i)
            continue;
        if (!m_found[i].mesh)
            continue;   // (a mesh body's overlap, a pair that couldn't be checked: no shape to show)
        cc::render::SceneObject o;
        o.id = "interference:" + std::to_string(i);
        o.mesh = m_found[i].mesh;
        o.color = theme::pal().danger;   // where they overlap: red
        o.opacity = 0.85f;
        o.overlay = cc::render::SceneOverlay::Highlight;
        o.pickable = false;
        extra.push_back(std::move(o));
    }
    m_host.showExtra(std::move(extra));
}

void InterferenceTool::modelChanged()
{
    const auto r = m_host.last();
    if (!r || m_found.empty() || r->generation == m_computedGeneration)
        return;
    // What it found was of the model as it was.
    m_found.clear();
    m_results->clear();
    m_results->parentWidget()->hide();
    m_host.showExtra({});
    m_panel->setReadout(m_status, tr("The model changed: Compute again"));
}

bool InterferenceTool::mousePress(QMouseEvent* e)
{
    if (e->button() != Qt::LeftButton)
        return false;
    m_pressed = true;
    m_pressAt = e->position();
    return true;
}

bool InterferenceTool::mouseMove(QMouseEvent* e)
{
    if (!(e->buttons() & Qt::LeftButton))
        m_host.viewport->view()->hoverAt(e->position());
    return true;
}

void InterferenceTool::cursorMoved(QPointF at)
{
    m_host.viewport->view()->hoverAt(at);
}

void InterferenceTool::selectBox(const cc::render::SelectionBox& box)
{
    m_host.viewport->view()->addBoxItems(box, m_picks);
    updatePicks();
}

bool InterferenceTool::mouseRelease(QMouseEvent* e)
{
    if (e->button() != Qt::LeftButton || !m_pressed)
        return false;
    m_pressed = false;
    if ((e->position() - m_pressAt).manhattanLength() > 4)
        return true;
    auto* view = m_host.viewport->view();
    const cc::render::PickResult hit = view->modelCandidateAt(e->position());
    if (hit.hit()) {
        const auto it = std::find(m_picks.begin(), m_picks.end(), hit.item);
        if (it != m_picks.end())
            m_picks.erase(it);
        else
            m_picks.push_back(hit.item);
        updatePicks();
    }
    return true;
}

bool InterferenceTool::keyPress(QKeyEvent* e)
{
    if (e->key() == Qt::Key_Escape || e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter) {
        emit finished();
        return true;
    }
    return false;
}

// ---- Section Analysis ----------------------------------------------------------------------------

SectionTool::SectionTool(ToolHost host, std::string editing) : ViewTool(std::move(host)), m_editing(std::move(editing))
{
    auto* view = m_host.viewport->view();
    if (const cc::kernel::Aabb box = view->scene().bounds(); !box.empty()) {
        const cc::kernel::Vec3 c = box.centre();
        m_centre = QVector3D(c.x, c.y, c.z);
    }
    m_panel = new CommandPanel(m_host.viewport, tr("Section Analysis"));
    m_panel->setObjectName("section:panel");
    // Section Method (SolidWorks'): one plane, or several dividing the model into zones.
    m_method = m_panel->addChoiceButtons(tr("Section Method"), {tr("Planar"), tr("Zonal")}, 2);
    m_method->setObjectName("section:method");
    for (QWidget* b : m_panel->findChildren<QWidget*>())
        if (b->objectName().startsWith(QStringLiteral("command:section_method:")))
            b->setObjectName(QStringLiteral("section:method:") + b->objectName().mid(23));
    m_planeField = m_panel->addSelection(tr("Plane"));
    m_panel->setSelection(m_planeField, tr("Plane or face"), false);
    m_planesField = m_panel->addSelection(tr("Section Planes"));
    m_panel->setSelection(m_planesField, tr("Planes or faces"), false);
    m_panel->setActive(m_planeField);
    m_which = m_panel->addChoice(tr("Distance Of"), {});
    m_which->setObjectName("section:offset_plane");
    m_distance = m_panel->addValue(tr("Distance"), QStringLiteral("0 mm"));
    m_distance->setObjectName("section:distance");
    m_flip = m_panel->addToggle(tr("Flip"), tr("Flip"), false);
    m_flip->setObjectName("section:flip");
    m_zonesNote = m_panel->addNote(QString());
    m_zonesNote->setObjectName("section:zones");
    m_panel->addButtons();
    connect(m_method, &QComboBox::currentIndexChanged, this, [this] { methodChanged(); });
    connect(m_which, &QComboBox::currentIndexChanged, this, [this](int i) { choosePlane(i); });
    connect(m_panel, &CommandPanel::itemRemoved, this, [this](int field, int index) {
        if (field != m_planesField || index < 0 || index >= int(m_zonePlanes.size()))
            return;
        m_zonePlanes.erase(m_zonePlanes.begin() + index);
        m_removed.clear();   // (other planes, other zones)
        if (!m_zonePlanes.empty())
            m_removed.push_back(std::string(m_zonePlanes.size(), '+'));
        m_current = int(m_zonePlanes.size()) - 1;
        listPlanes();
        m_later->start();
    });
    connect(m_panel, &CommandPanel::changed, this, [this] { m_later->start(); });
    connect(m_panel, &CommandPanel::accepted, this, [this] { ok(); });
    connect(m_panel, &CommandPanel::cancelled, this, &ViewTool::finished);
    // (Dragging or typing: as fast as it'll go, the newest value each time.)
    m_later = new QTimer(this);
    m_later->setSingleShot(true);
    m_later->setInterval(0);
    connect(m_later, &QTimer::timeout, this, [this] { update(); });

    if (!m_editing.empty())
        if (const auto d = m_host.document())
            for (const cc::doc::SectionAnalysis& s : d->definition()->sections)
                if (s.id == m_editing) {
                    m_plane = s.plane;
                    m_distance->setText(QString::fromStdString(cc::doc::formatValue(s.offset, cc::doc::UnitKind::Length)));
                    m_flip->setChecked(s.flip);
                    if (s.zonal()) {
                        for (const cc::doc::SectionZonePlane& p : s.planes)
                            m_zonePlanes.push_back({p.plane, p.offset});
                        m_removed = s.removed;
                        m_current = int(m_zonePlanes.size()) - 1;
                        m_method->setCurrentIndex(1);
                    }
                }
    // A flat face or plane already selected is taken.
    if (m_plane.is_null() && m_zonePlanes.empty()) {
        const auto r = m_host.last();
        auto& scene = view->scene();
        if (scene.selection.size() == 1 && scene.selection[0].kind == cc::render::PickKind::Face && r && r->finalState) {
            const int i = scene.indexOf(scene.selection[0].object);
            if (i >= 0) {
                m_plane = planeOfFace(size_t(i), scene.selection[0].index);
            }
        }
        for (const std::string& id : view->referenceSelection()) {
            if (id == "origin:XY" || id == "origin:XZ" || id == "origin:YZ")
                m_plane = id.substr(7);
            else if (id.rfind("plane:", 0) == 0)
                m_plane = id.substr(6);
            else
                continue;
            m_preselected.push_back(m_plane);   // (several: Zonal's planes, if it's chosen)
        }
    }
    if (!m_plane.is_null())
        m_panel->setSelection(m_planeField, tr("1 selected"), true);
    methodChanged();
    if (zonal() && m_current >= 0)
        choosePlane(m_current);
    view->scene().selection.clear();
    view->setReferenceSelection({});
    takeInput();
    m_host.showOriginPlanes(true);
    m_camera = connect(view, &cc::render::ViewWindow::cameraChanged, this, [this] { updateArrow(); });
    m_panel->show();
    m_panel->reposition();
    update();
}

bool SectionTool::zonal() const
{
    return m_method && m_method->currentIndex() == 1;
}

void SectionTool::methodChanged()
{
    const bool z = zonal();
    // Planar to Zonal: its plane is the first; back: the zonal's current plane is the plane.
    if (z && m_zonePlanes.empty() && m_preselected.size() > 1) {
        for (const Json& p : m_preselected)
            m_zonePlanes.push_back({p, 0});
        m_current = int(m_zonePlanes.size()) - 1;
        m_removed = {std::string(m_zonePlanes.size(), '+')};
    } else if (z && m_zonePlanes.empty() && !m_plane.is_null()) {
        m_zonePlanes.push_back({m_plane, offsetValue()});
        m_current = 0;
        m_removed = {"+"};
    } else if (!z && m_plane.is_null() && m_current >= 0 && m_current < int(m_zonePlanes.size())) {
        m_plane = m_zonePlanes[size_t(m_current)].plane;
        m_panel->setSelection(m_planeField, tr("1 selected"), true);
    }
    m_panel->setFieldVisible(m_planeField, !z);
    m_panel->setFieldVisible(m_planesField, z);
    m_panel->setActive(z ? m_planesField : m_planeField);
    m_panel->setRowVisible(m_flip, !z);
    m_panel->setRowVisible(m_which, z && m_zonePlanes.size() > 1);
    m_zonesNote->setVisible(z);
    listPlanes();
    if (z && m_current >= 0 && m_current < int(m_zonePlanes.size()))
        setOffset(m_zonePlanes[size_t(m_current)].offset);
    m_host.showOriginPlanes(z || m_plane.is_null());
    if (m_later)
        m_later->start();
}

void SectionTool::listPlanes()
{
    const auto r = m_host.last();
    QStringList rows, choices;
    for (size_t i = 0; i < m_zonePlanes.size(); ++i) {
        const Json& p = m_zonePlanes[i].plane;
        QString name;
        if (p.is_string()) {
            const std::string id = p.get<std::string>();
            name = QString::fromStdString(id);
            if (r && r->definition)
                if (const auto idx = r->definition->indexOf(id))
                    name = QString::fromStdString(r->definition->features[*idx]->name);
        } else if (p.is_object() && p.contains("normal")) {
            name = tr("Plane");
        } else {
            name = tr("Face");
        }
        rows << QStringLiteral("%1  %2").arg(int(i) + 1).arg(name);
        choices << QStringLiteral("%1  %2").arg(int(i) + 1).arg(name);
    }
    m_panel->setSelectionItems(m_planesField, rows);
    m_panel->setSelection(m_planesField, rows.isEmpty() ? tr("Planes or faces") : tr("%n selected", nullptr, int(rows.size())),
                          !rows.isEmpty());
    {
        const QSignalBlocker quiet(m_which);
        m_which->clear();
        m_which->addItems(choices);
        m_which->setCurrentIndex(m_current);
    }
    m_panel->setRowVisible(m_which, zonal() && m_zonePlanes.size() > 1);
}

void SectionTool::choosePlane(int index)
{
    if (index < 0 || index >= int(m_zonePlanes.size()))
        return;
    m_current = index;
    if (m_which->currentIndex() != index) {
        const QSignalBlocker quiet(m_which);
        m_which->setCurrentIndex(index);
    }
    setOffset(m_zonePlanes[size_t(index)].offset);
    m_later->start();
}

std::optional<std::vector<cc::doc::SectionPlane>> SectionTool::zonalPlanes() const
{
    const auto r = m_host.last();
    if (!r || !r->finalState || m_zonePlanes.empty())
        return std::nullopt;
    std::vector<cc::doc::SectionPlane> out;
    for (const ZonePlane& p : m_zonePlanes) {
        const auto s = cc::doc::sectionPlane(*r->finalState, p.plane, p.offset, false);
        if (!s)
            return std::nullopt;
        out.push_back(*s);
    }
    return out;
}

void SectionTool::computeZones()
{
    const auto r = m_host.last();
    const auto planes = zonal() ? zonalPlanes() : std::nullopt;
    if (!planes || !r) {
        m_zones.clear();
        m_zonesKey.clear();
        return;
    }
    // (Toggling a zone moves nothing: worked out again only for other planes or another model.)
    const std::string key = std::to_string(reinterpret_cast<std::uintptr_t>(r.get())) + "/" +
                            cc::doc::SectionCells::zonal(*planes, {}).key();
    if (key == m_zonesKey)
        return;
    m_zonesKey = key;
    const auto d = m_host.document();
    const cc::doc::LiveAssembly* live = d && r->assembly ? d->liveFor(r->assembly.get()) : nullptr;
    m_zones = cc::doc::sectionZones(*planes, {}, cc::doc::sectionMeshItems(*r, live));
}

int SectionTool::calloutAt(QPointF logical) const
{
    int best = -1;
    double bestDist = 13;   // (a callout's chip is about 20 px across)
    for (size_t i = 0; i < m_calloutPx.size(); ++i) {
        const QPointF p = m_calloutPx[i];
        if (std::isnan(p.x()))
            continue;
        const double dist = std::hypot(p.x() - logical.x(), p.y() - logical.y());
        if (dist < bestDist) {
            bestDist = dist;
            best = int(i);
        }
    }
    return best;
}

void SectionTool::toggleZone(int index)
{
    if (index < 0 || index >= int(m_zones.size()))
        return;
    const std::string& signs = m_zones[size_t(index)].signs;
    const auto it = std::find(m_removed.begin(), m_removed.end(), signs);
    if (it == m_removed.end())
        m_removed.push_back(signs);
    else
        m_removed.erase(it);
    m_host.status(it == m_removed.end() ? tr("Zone %1 kept").arg(index + 1) : tr("Zone %1 sectioned").arg(index + 1));
    update();
}

Json SectionTool::inspect() const
{
    Json planes = Json::array();
    for (const ZonePlane& p : m_zonePlanes)
        planes.push_back({{"plane", p.plane}, {"offset", p.offset}});
    Json zones = Json::array();
    for (size_t i = 0; i < m_zones.size(); ++i) {
        const auto& z = m_zones[i];
        const bool removed = std::find(m_removed.begin(), m_removed.end(), z.signs) != m_removed.end();
        Json px = nullptr;
        if (i < m_calloutPx.size() && !std::isnan(m_calloutPx[i].x()))
            px = {m_calloutPx[i].x(), m_calloutPx[i].y()};
        zones.push_back({{"n", int(i) + 1}, {"signs", z.signs}, {"at", z.at}, {"volume", z.volume}, {"removed", removed}, {"px", px},
                         {"hot", int(i) == m_hotCallout}});
    }
    return {{"tool", "section"},
            {"method", zonal() ? "zonal" : "planar"},
            {"editing", m_editing},
            {"plane", m_plane},
            {"planes", planes},
            {"current", m_current},
            {"removed", m_removed},
            {"zones", zones}};
}

SectionTool::~SectionTool()
{
    disconnect(m_camera);
    m_host.previewSection(std::nullopt, {});
    m_host.showOriginPlanes(false);
    m_host.viewport->view()->hoverNone();
    delete m_panel;
}

Json SectionTool::planeOfFace(size_t object, int face) const
{
    auto& scene = m_host.viewport->view()->scene();
    const auto r = m_host.last();
    const cc::render::SceneObject& o = scene.objects()[object];
    std::string bodyId, path;
    cc::doc::splitObjectId(o.id, bodyId, path);
    const cc::doc::Body* b = r && r->finalState ? r->finalState->body(bodyId) : nullptr;
    if (!b || !o.mesh || face < 0 || size_t(face) >= o.mesh->faces.size())
        return nullptr;
    const Json ref = cc::doc::makeReference(*b, cc::doc::RefKind::Face, int(o.mesh->faces[size_t(face)].topoIndex));
    const auto plane = cc::doc::sectionPlane(*r->finalState, ref, 0, false);
    if (!plane)
        return nullptr;
    if (path.empty())
        return ref;   // it follows the face
    // An occurrence's moves with what's dragged: a plane where it is now.
    const QVector3D at = o.transform.map(QVector3D(float(plane->point[0]), float(plane->point[1]), float(plane->point[2])));
    const QVector3D n = o.transform.mapVector(QVector3D(float(plane->normal[0]), float(plane->normal[1]), float(plane->normal[2])));
    return {{"point", Json::array({at.x(), at.y(), at.z()})}, {"normal", Json::array({n.x(), n.y(), n.z()})}};
}

double SectionTool::offsetValue() const
{
    const auto d = m_host.document();
    if (!d)
        return 0;
    const auto def = d->definition();
    QString text = m_distance->text().trimmed();
    try {
        return cc::doc::evaluateExpression(units::input(text, "mm", *def).toStdString(), cc::doc::UnitKind::Length, def->params, def->params.evaluate());
    } catch (const std::exception&) {
        return 0;
    }
}

void SectionTool::setOffset(double mm)
{
    const auto doc = m_host.document();
    m_distance->setText(units::format(mm, doc ? units::length(*doc->definition()) : QStringLiteral("mm")));
}

bool SectionTool::arrowFrame(QVector3D& base, QVector3D& dir) const
{
    const auto r = m_host.last();
    const bool z = zonal();
    if (z && (m_current < 0 || m_current >= int(m_zonePlanes.size())))
        return false;
    const Json& picked = z ? m_zonePlanes[size_t(m_current)].plane : m_plane;
    if (picked.is_null() || !r || !r->finalState)
        return false;
    const double offset = offsetValue();
    const auto plane = cc::doc::sectionPlane(*r->finalState, picked, offset, false);
    if (!plane)
        return false;
    const QVector3D at(float(plane->point[0]), float(plane->point[1]), float(plane->point[2]));
    dir = QVector3D(float(plane->normal[0]), float(plane->normal[1]), float(plane->normal[2]));
    // In the middle of the model (as it was when the dialog opened), on the plane.
    base = m_centre - dir * QVector3D::dotProduct(m_centre - at, dir);
    return true;
}

void SectionTool::updateArrow()
{
    auto* view = m_host.viewport->view();
    cc::render::Overlay overlay;
    QVector3D base, dir;
    QPointF from, to;
    if (arrowFrame(base, dir) && dragarrow::draw(*view, &overlay, base, dir,
                                                m_dragging ? theme::pal().hot : theme::pal().manipulator, from, to)) {
        m_panel->setProperty("arrowFrom", from);
        m_panel->setProperty("arrowTo", to);
    }
    // Zonal: a numbered callout at each zone (SolidWorks'), a chip over the model; a zone taken away filled in, one kept
    // outlined, the one under the mouse framed in the hot colour.
    m_calloutPx.assign(zonal() ? m_zones.size() : 0, QPointF(std::nan(""), std::nan("")));
    const auto& pal = theme::pal();
    for (size_t i = 0; i < m_calloutPx.size(); ++i) {
        const auto& z = m_zones[i];
        const QVector3D at(float(z.at[0]), float(z.at[1]), float(z.at[2]));
        QPointF px;
        if (!view->toPixels(at, px))
            continue;
        m_calloutPx[i] = px;
        const bool removed = std::find(m_removed.begin(), m_removed.end(), z.signs) != m_removed.end();
        const bool hot = int(i) == m_hotCallout;
        cc::render::OverlayText t;
        t.at = at;
        t.text = removed ? QStringLiteral("%1 ✕").arg(int(i) + 1) : QString::number(int(i) + 1);
        t.color = removed ? pal.onAccent : pal.labelText;
        t.background = removed ? pal.manipulator : pal.labelChip;
        t.frame = hot ? pal.hot : pal.manipulator;
        t.pixelSize = 13;
        t.bold = true;
        t.pad = 9;
        t.padY = 4;
        overlay.texts.push_back(std::move(t));
    }
    view->setToolOverlay(std::move(overlay));
    const int zones = int(m_calloutPx.size());
    const int gone = int(std::count_if(m_zones.begin(), m_zones.end(), [&](const cc::doc::SectionZone& z) {
        return std::find(m_removed.begin(), m_removed.end(), z.signs) != m_removed.end();
    }));
    if (m_zonesNote)
        m_zonesNote->setText(!zonal() ? QString()
                             : m_zonePlanes.empty() ? tr("Pick the planes or flat faces that divide the model into zones.")
                             : tr("%1 zones, %2 sectioned. Click a zone's callout in the view to section it or keep it.").arg(zones).arg(gone));
}

void SectionTool::update()
{
    const auto r = m_host.last();
    std::optional<cc::doc::SectionCells> cells;
    if (zonal()) {
        if (m_current >= 0 && m_current < int(m_zonePlanes.size()))
            m_zonePlanes[size_t(m_current)].offset = offsetValue();
        computeZones();
        if (const auto planes = zonalPlanes())
            cells = cc::doc::SectionCells::zonal(*planes, m_removed);
    } else if (!m_plane.is_null() && r && r->finalState) {
        if (const auto plane = cc::doc::sectionPlane(*r->finalState, m_plane, offsetValue(), m_flip->isChecked()))
            cells = cc::doc::SectionCells::planar(*plane);
    }
    m_host.previewSection(cells, m_editing);
    updateArrow();
}

void SectionTool::modelChanged()
{
    update();
}

bool SectionTool::mousePress(QMouseEvent* e)
{
    if (e->button() != Qt::LeftButton)
        return false;
    // A zone's callout first: it's over everything.
    m_pressedCallout = zonal() ? calloutAt(e->position()) : -1;
    if (m_pressedCallout >= 0) {
        m_pressAt = e->position();
        return true;
    }
    QVector3D base, dir;
    QPointF from, to;
    if (arrowFrame(base, dir) && dragarrow::draw(*m_host.viewport->view(), nullptr, base, dir, {}, from, to) &&
        dragarrow::hit(e->position(), from, to)) {
        m_dragging = true;
        m_dragStart = offsetValue();
        m_dragFrom = e->position();
        updateArrow();
        return true;
    }
    m_pressed = true;
    m_pressAt = e->position();
    return true;
}

bool SectionTool::mouseMove(QMouseEvent* e)
{
    auto* view = m_host.viewport->view();
    if (m_dragging) {
        QVector3D base, dir;
        QPointF a, b;
        if (arrowFrame(base, dir) && view->toPixels(base, a) && view->toPixels(base + dir, b)) {
            // Along the arrow on the screen, at this many pixels to the millimetre.
            const QPointF ab = b - a;
            const double len2 = ab.x() * ab.x() + ab.y() * ab.y();
            if (len2 > 1e-9) {
                const QPointF moved = e->position() - m_dragFrom;
                setOffset(m_dragStart + (moved.x() * ab.x() + moved.y() * ab.y()) / len2);
            }
        }
        return true;
    }
    if (!(e->buttons() & Qt::LeftButton))
        cursorMoved(e->position());
    return true;
}

void SectionTool::cursorMoved(QPointF at)
{
    if (m_dragging)
        return;
    // Over a callout: it's lit (what a click there does), not the model under it.
    const int hot = zonal() ? calloutAt(at) : -1;
    if (hot != m_hotCallout) {
        m_hotCallout = hot;
        updateArrow();
    }
    if (hot >= 0)
        m_host.viewport->view()->hoverNone();
    else
        m_host.viewport->view()->hoverAt(at);
}

bool SectionTool::mouseRelease(QMouseEvent* e)
{
    if (e->button() != Qt::LeftButton)
        return false;
    if (m_dragging) {
        m_dragging = false;
        updateArrow();
        return true;
    }
    if (m_pressedCallout >= 0) {
        const int at = calloutAt(e->position());
        if (at == m_pressedCallout && (e->position() - m_pressAt).manhattanLength() <= 6)
            toggleZone(at);
        m_pressedCallout = -1;
        return true;
    }
    if (m_pressed && (e->position() - m_pressAt).manhattanLength() <= 4)
        pick(e->position());
    m_pressed = false;
    return true;
}

bool SectionTool::keyPress(QKeyEvent* e)
{
    if (e->key() == Qt::Key_Escape) {
        emit finished();
        return true;
    }
    if (e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter) {
        ok();
        return true;
    }
    return false;
}

void SectionTool::pick(QPointF logical)
{
    auto* view = m_host.viewport->view();
    const auto r = m_host.last();
    if (!r || !r->finalState)
        return;
    Json plane;
    // What the view hovers there (its one rule): a flat face, or a plane.
    const auto hit = view->candidateAt(logical);
    if (hit && hit->model() && hit->item.kind == cc::render::PickKind::Face) {
        plane = planeOfFace(size_t(hit->objectIndex), hit->item.index);
    } else if (hit && !hit->model()) {
        const std::string& ref = hit->ref;
        if (ref == "origin:XY" || ref == "origin:XZ" || ref == "origin:YZ")
            plane = ref.substr(7);
        else if (ref.rfind("plane:", 0) == 0)
            plane = ref.substr(6);
    }
    if (plane.is_null() || !cc::doc::sectionPlane(*r->finalState, plane, 0, false)) {
        m_host.status(tr("A section needs a plane or a flat face"));
        return;
    }
    if (zonal()) {
        // Another plane for the zones; one already listed comes out again.
        const auto same = std::find_if(m_zonePlanes.begin(), m_zonePlanes.end(), [&](const ZonePlane& p) { return p.plane == plane; });
        if (same != m_zonePlanes.end()) {
            m_zonePlanes.erase(same);
            m_host.status(tr("Plane taken out of the section"));
        } else if (m_zonePlanes.size() >= cc::doc::kMaxZonalPlanes) {
            m_host.status(tr("A zonal section takes up to %1 planes").arg(int(cc::doc::kMaxZonalPlanes)));
            return;
        } else {
            m_zonePlanes.push_back({plane, 0});
        }
        // Other planes, other zones: the one on every normal's side goes, as when it's made.
        m_removed.clear();
        if (!m_zonePlanes.empty())
            m_removed.push_back(std::string(m_zonePlanes.size(), '+'));
        m_current = int(m_zonePlanes.size()) - 1;
        listPlanes();
        setOffset(m_current >= 0 ? m_zonePlanes[size_t(m_current)].offset : 0);
        update();
        return;
    }
    m_plane = plane;
    m_panel->setSelection(m_planeField, tr("1 selected"), true);
    setOffset(0);
    m_host.showOriginPlanes(false);
    update();
}

void SectionTool::ok()
{
    const auto d = m_host.document();
    if (zonal()) {
        if (!d || m_zonePlanes.empty()) {
            m_host.status(tr("Click the planes or flat faces that divide the model first"));
            return;
        }
        update();   // (the Distance typed last is the current plane's)
        Json planes = Json::array();
        for (const ZonePlane& p : m_zonePlanes)
            planes.push_back({{"plane", p.plane}, {"offset", p.offset}});
        Json args{{"method", "zonal"}, {"planes", planes}, {"zones", m_removed}};
        try {
            if (m_editing.empty()) {
                d->apply("section.add", args);
            } else {
                args["section"] = m_editing;
                d->apply("section.edit", args);
            }
        } catch (const std::exception& e) {
            spdlog::warn("section: {}", e.what());
            m_host.status(QString::fromUtf8(e.what()));
            return;
        }
        emit finished();
        return;
    }
    if (!d || m_plane.is_null()) {
        spdlog::debug("section: no plane yet");
        m_host.status(tr("Click a plane or flat face first"));
        return;
    }
    try {
        Json args{{"method", "planar"}, {"plane", m_plane}, {"offset", offsetValue()}, {"flip", m_flip->isChecked()}};
        if (m_editing.empty()) {
            d->apply("section.add", args);
        } else {
            args["section"] = m_editing;
            d->apply("section.edit", args);
        }
    } catch (const std::exception& e) {
        spdlog::warn("section: {}", e.what());
        m_host.status(QString::fromUtf8(e.what()));
        return;
    }
    emit finished();
}

} // namespace cc::ui
