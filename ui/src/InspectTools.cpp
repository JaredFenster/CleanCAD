#include "cc/ui/InspectTools.h"

#include "cc/doc/Assembly.h"
#include "cc/doc/Definition.h"
#include "cc/doc/Materials.h"
#include "cc/doc/Appearance.h"
#include "cc/doc/Naming.h"
#include "cc/doc/SheetMetal.h"
#include "cc/kernel/Mesh.h"
#include "cc/render/Viewport.h"
#include "cc/ui/Canvas.h"
#include "cc/ui/Theme.h"

#include <BRepAdaptor_Curve.hxx>
#include <BRepAdaptor_Surface.hxx>
#include <BRepLProp_CLProps.hxx>
#include <Standard_Failure.hxx>
#include <TopoDS.hxx>
#include <gp_Dir.hxx>

#include <QCheckBox>
#include <QColor>
#include <QComboBox>
#include <QKeyEvent>
#include <QLabel>
#include <QLayout>
#include <QLineEdit>
#include <QListWidget>
#include <QMouseEvent>
#include <QPainter>
#include <QPixmap>
#include <QPushButton>
#include <QSettings>
#include <QSignalBlocker>
#include <QApplication>
#include <QPointer>

#include <algorithm>
#include <cmath>
#include <thread>

namespace cc::ui {

namespace {

// A simple click, told from a drag (which orbits or pans).
constexpr int kClickSlop = 4;

const cc::render::SceneObject* objectOf(cc::render::Viewport* vp, const std::string& id)
{
    const int i = vp->scene().indexOf(id);
    return i >= 0 ? &vp->scene().objects()[size_t(i)] : nullptr;
}

// An axis direction by its row in the direction choice; beyond them, what a click picked.
QVector3D directionAt(int row, const QVector3D& picked)
{
    static const QVector3D axes[] = {{0, 0, 1}, {0, 0, -1}, {0, 1, 0}, {0, -1, 0}, {1, 0, 0}, {-1, 0, 0}};
    return row >= 0 && row < 6 ? axes[row] : picked;
}

QString number(double v, int digits = 3)
{
    return QString::number(v, 'f', digits);
}

} // namespace

// ---- The surface analyses ---------------------------------------------------------------------

AnalysisTool::AnalysisTool(ToolHost host, Mode mode) : ViewTool(std::move(host)), m_mode(mode)
{
    auto* view = m_host.viewport->view();
    m_filterBefore = view->selectionFilter();
    view->selectionFilter() = cc::render::SelectionFilter{false, true, false, false};
    modelOnly();
    const char* titles[] = {"", "Zebra Analysis", "Draft Analysis", "Curvature Map Analysis", "Accessibility Analysis", "Minimum Radius Analysis"};
    m_panel = new CommandPanel(m_host.viewport, tr(titles[int(mode)]));
    m_panel->setObjectName("analysis:panel");
    QSettings settings;
    const QString key = QStringLiteral("analysis/value%1").arg(int(mode));
    if (mode == Zebra)
        m_value = m_panel->addValue(tr("Stripes"), settings.value(key, QStringLiteral("24")).toString());
    else if (mode == Draft)
        m_value = m_panel->addValue(tr("Draft Angle (deg)"), settings.value(key, QStringLiteral("3")).toString());
    else if (mode == Curvature)
        m_value = m_panel->addValue(tr("Red At Radius (mm)"), settings.value(key, QStringLiteral("5")).toString());
    else if (mode == MinimumRadius)
        m_value = m_panel->addValue(tr("Min Radius (mm)"), settings.value(key, QStringLiteral("2")).toString());
    if (m_value) {
        m_value->setObjectName("analysis:value");
        connect(m_value, &QLineEdit::textChanged, this, [this] { apply(); });
    }
    if (mode == Draft || mode == Accessibility) {
        m_direction = m_panel->addChoice(mode == Draft ? tr("Pull Direction") : tr("Tool Direction"),
                                         {tr("+Z"), tr("-Z"), tr("+Y"), tr("-Y"), tr("+X"), tr("-X"), tr("Picked Face")});
        m_direction->setObjectName("analysis:direction");
        connect(m_direction, &QComboBox::currentIndexChanged, this, [this] { apply(); });
        m_panel->addReadout()->setText(tr("Or click a flat face: its normal"));
    }
    m_keep = m_panel->addCheck(tr("Keep Showing"), false);
    m_keep->setObjectName("analysis:keep");
    QPushButton* close = m_panel->addCloseButton();
    close->setObjectName("analysis:close");
    connect(m_panel, &CommandPanel::accepted, this, &ViewTool::finished);
    connect(m_panel, &CommandPanel::cancelled, this, &ViewTool::finished);
    takeInput();
    apply();
    m_panel->show();
    m_panel->reposition();
}

AnalysisTool::~AnalysisTool()
{
    auto* view = m_host.viewport->view();
    view->selectionFilter() = m_filterBefore;
    view->hoverNone();
    if (!m_keep->isChecked())
        view->setAnalysis(0);
    delete m_panel;
}

void AnalysisTool::apply()
{
    float a = 0;
    if (m_value) {
        bool ok = false;
        const double v = m_value->text().trimmed().toDouble(&ok);
        if (!ok || !(m_mode == Draft ? v >= 0 : v > 0)) {
            m_host.status(tr("That needs a number above zero"));
            return;
        }
        a = float(v);
        QSettings().setValue(QStringLiteral("analysis/value%1").arg(int(m_mode)), m_value->text().trimmed());
    }
    const QVector3D dir = m_direction ? directionAt(m_direction->currentIndex(), m_picked) : QVector3D(0, 0, 1);
    m_host.viewport->view()->setAnalysis(int(m_mode), dir.isNull() ? QVector3D(0, 0, 1) : dir, a);
}

bool AnalysisTool::mousePress(QMouseEvent* e)
{
    if (e->button() != Qt::LeftButton)
        return false;
    m_pressed = true;
    m_pressAt = e->position();
    return true;
}
bool AnalysisTool::mouseMove(QMouseEvent* e)
{
    if (m_direction && !(e->buttons() & Qt::LeftButton))
        m_host.viewport->view()->hoverAt(e->position());
    return true;
}
void AnalysisTool::cursorMoved(QPointF at)
{
    if (m_direction)
        m_host.viewport->view()->hoverAt(at);
}
bool AnalysisTool::mouseRelease(QMouseEvent* e)
{
    if (e->button() != Qt::LeftButton || !m_pressed)
        return false;
    m_pressed = false;
    if (!m_direction || (e->position() - m_pressAt).manhattanLength() > kClickSlop)
        return true;
    auto* view = m_host.viewport->view();
    const cc::render::PickResult hit = view->modelCandidateAt(e->position());
    if (hit.hit() && hit.item.kind == cc::render::PickKind::Face) {
        const auto* o = objectOf(m_host.viewport, hit.item.object);
        const auto last = m_host.last();
        if (o && o->mesh && last && last->finalState && size_t(hit.item.index) < o->mesh->faces.size()) {
            std::string body, path;
            cc::doc::splitObjectId(hit.item.object, body, path);
            if (const cc::doc::Body* b = last->finalState->body(body)) {
                const auto topo = b->topology();
                const int f = int(o->mesh->faces[size_t(hit.item.index)].topoIndex);
                if (topo && f >= 0 && f < topo->faces.Extent()) {
                    const TopoDS_Face face = TopoDS::Face(topo->faces(f + 1));
                    BRepAdaptor_Surface su(face, false);
                    if (su.GetType() == GeomAbs_Plane) {
                        gp_Dir n = su.Plane().Axis().Direction();
                        if (face.Orientation() == TopAbs_REVERSED)
                            n.Reverse();
                        m_picked = o->transform.mapVector(QVector3D(float(n.X()), float(n.Y()), float(n.Z())));
                        m_direction->setCurrentIndex(m_direction->count() - 1);
                        apply();
                    } else {
                        m_host.status(tr("A flat face has a direction; that one doesn't"));
                    }
                }
            }
        }
    }
    return true;
}
bool AnalysisTool::keyPress(QKeyEvent* e)
{
    if (e->key() == Qt::Key_Escape || e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter) {
        emit finished();
        return true;
    }
    return false;
}

// ---- Curvature comb ----------------------------------------------------------------------------

CurvatureCombTool::CurvatureCombTool(ToolHost host) : ViewTool(std::move(host))
{
    auto* view = m_host.viewport->view();
    m_filterBefore = view->selectionFilter();
    view->selectionFilter() = cc::render::SelectionFilter{false, false, true, false};
    modelOnly();
    m_panel = new CommandPanel(m_host.viewport, tr("Curvature Comb Analysis"));
    m_panel->setObjectName("comb:panel");
    m_field = m_panel->addSelection(tr("Edges"));
    m_panel->setSelection(m_field, tr("Pick edges"), false);
    m_panel->setActive(m_field);
    m_scale = m_panel->addValue(tr("Comb Density"), QStringLiteral("1"));
    m_scale->setObjectName("comb:scale");
    connect(m_scale, &QLineEdit::textChanged, this, [this] { rebuild(); });
    m_readout = m_panel->addReadout();
    m_readout->setObjectName("comb:readout");
    QPushButton* close = m_panel->addCloseButton();
    close->setObjectName("comb:close");
    connect(m_panel, &CommandPanel::accepted, this, &ViewTool::finished);
    connect(m_panel, &CommandPanel::cancelled, this, &ViewTool::finished);
    for (const cc::render::SelectionItem& s : view->scene().selection)
        if (s.kind == cc::render::PickKind::Edge)
            m_picks.push_back(s);
    takeInput();
    rebuild();
    m_panel->show();
    m_panel->reposition();
}

CurvatureCombTool::~CurvatureCombTool()
{
    auto* view = m_host.viewport->view();
    view->selectionFilter() = m_filterBefore;
    view->setToolOverlay({});
    view->scene().selection.clear();
    view->hoverNone();
    m_host.viewport->sceneChanged();
    delete m_panel;
}

void CurvatureCombTool::modelChanged()
{
    rebuild();
}

void CurvatureCombTool::rebuild()
{
    auto* view = m_host.viewport->view();
    view->scene().selection = m_picks;
    m_host.viewport->sceneChanged();
    m_panel->setSelection(m_field, m_picks.empty() ? tr("Pick edges") : tr("%n edge(s)", nullptr, int(m_picks.size())), !m_picks.empty());
    cc::render::Overlay overlay;
    const auto last = m_host.last();
    if (m_picks.empty() || !last || !last->finalState) {
        view->setToolOverlay({});
        m_panel->setReadout(m_readout, tr("Teeth stand off a curve as long as it's curved."));
        return;
    }
    bool okScale = false;
    const double density = std::max(0.05, m_scale->text().trimmed().toDouble(&okScale));
    const double factor = okScale ? density : 1.0;

    // Sampled first, so the longest tooth can be sized to the model whatever the curvature's number.
    struct Sample {
        QVector3D p, n;
        double k;
    };
    std::vector<std::vector<Sample>> combs;
    double most = 0;
    for (const cc::render::SelectionItem& item : m_picks) {
        const auto* o = objectOf(m_host.viewport, item.object);
        if (!o || !o->mesh || size_t(item.index) >= o->mesh->edges.size())
            continue;
        std::string body, path;
        cc::doc::splitObjectId(item.object, body, path);
        const cc::doc::Body* b = last->finalState->body(body);
        const auto topo = b ? b->topology() : nullptr;
        const int e = int(o->mesh->edges[size_t(item.index)].topoIndex);
        if (!topo || e < 0 || e >= topo->edges.Extent())
            continue;
        try {
            BRepAdaptor_Curve c(TopoDS::Edge(topo->edges(e + 1)));
            BRepLProp_CLProps props(c, 2, 1e-7);
            const double t0 = c.FirstParameter(), t1 = c.LastParameter();
            const int n = 96;
            std::vector<Sample> comb;
            for (int i = 0; i <= n; ++i) {
                props.SetParameter(t0 + (t1 - t0) * i / n);
                const gp_Pnt p = props.Value();
                const double k = props.Curvature();
                QVector3D nv(0, 0, 0);
                if (k > 1e-9) {
                    gp_Dir nd;
                    props.Normal(nd);
                    // Off the outside of the bend.
                    nv = o->transform.mapVector(QVector3D(-float(nd.X()), -float(nd.Y()), -float(nd.Z())));
                }
                comb.push_back({o->transform.map(QVector3D(float(p.X()), float(p.Y()), float(p.Z()))), nv, k});
                most = std::max(most, k);
            }
            combs.push_back(std::move(comb));
        } catch (const Standard_Failure&) {
        }
    }
    if (most <= 1e-9) {
        view->setToolOverlay({});
        m_panel->setReadout(m_readout, tr("Straight: no curvature to show."));
        return;
    }
    // The tallest tooth: a fifth of the model's size, times the setting.
    float radius = 10;
    for (const auto& o : m_host.viewport->scene().objects())
        if (o.mesh && o.visible) {
            const float dx = o.mesh->boundsMax[0] - o.mesh->boundsMin[0], dy = o.mesh->boundsMax[1] - o.mesh->boundsMin[1],
                        dz = o.mesh->boundsMax[2] - o.mesh->boundsMin[2];
            radius = std::max(radius, std::sqrt(dx * dx + dy * dy + dz * dz));
        }
    const double scale = 0.2 * radius / most * factor;
    const QColor teeth = theme::pal().manipulator;
    for (const auto& comb : combs) {
        QVector3D prev;
        for (size_t i = 0; i < comb.size(); ++i) {
            const Sample& s = comb[i];
            const QVector3D tip = s.p + s.n * float(s.k * scale);
            if (i % 2 == 0)
                overlay.lines.push_back({s.p, tip, teeth, 1.f, true});
            if (i)
                overlay.lines.push_back({prev, tip, teeth, 1.5f, true});
            prev = tip;
        }
    }
    view->setToolOverlay(std::move(overlay));
    m_panel->setReadout(m_readout, tr("Tightest radius <b>%1 mm</b>").arg(number(1.0 / most)));
}

bool CurvatureCombTool::mousePress(QMouseEvent* e)
{
    if (e->button() != Qt::LeftButton)
        return false;
    m_pressed = true;
    m_pressAt = e->position();
    return true;
}
bool CurvatureCombTool::mouseMove(QMouseEvent* e)
{
    if (!(e->buttons() & Qt::LeftButton))
        m_host.viewport->view()->hoverAt(e->position());
    return true;
}
void CurvatureCombTool::cursorMoved(QPointF at)
{
    m_host.viewport->view()->hoverAt(at);
}
void CurvatureCombTool::selectBox(const cc::render::SelectionBox& box)
{
    m_host.viewport->view()->addBoxItems(box, m_picks);
    rebuild();
}

bool CurvatureCombTool::mouseRelease(QMouseEvent* e)
{
    if (e->button() != Qt::LeftButton || !m_pressed)
        return false;
    m_pressed = false;
    if ((e->position() - m_pressAt).manhattanLength() > kClickSlop)
        return true;
    auto* view = m_host.viewport->view();
    const cc::render::PickResult hit = view->modelCandidateAt(e->position());
    if (hit.hit() && hit.item.kind == cc::render::PickKind::Edge) {
        const auto it = std::find(m_picks.begin(), m_picks.end(), hit.item);
        if (it != m_picks.end())
            m_picks.erase(it);
        else
            m_picks.push_back(hit.item);
        rebuild();
    }
    return true;
}
bool CurvatureCombTool::keyPress(QKeyEvent* e)
{
    if (e->key() == Qt::Key_Escape || e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter) {
        emit finished();
        return true;
    }
    return false;
}

// ---- Center of mass ----------------------------------------------------------------------------

MassTool::MassTool(ToolHost host) : ViewTool(std::move(host))
{
    auto* view = m_host.viewport->view();
    m_filterBefore = view->selectionFilter();
    view->selectionFilter() = cc::render::SelectionFilter{true, false, false, false};
    modelOnly();
    m_panel = new CommandPanel(m_host.viewport, tr("Center of Mass"));
    m_panel->setObjectName("mass:panel");
    m_field = m_panel->addSelection(tr("Bodies"));
    m_panel->setActive(m_field);
    m_readout = m_panel->addReadout();
    m_readout->setObjectName("mass:readout");
    QPushButton* close = m_panel->addCloseButton();
    close->setObjectName("mass:close");
    connect(m_panel, &CommandPanel::accepted, this, &ViewTool::finished);
    connect(m_panel, &CommandPanel::cancelled, this, &ViewTool::finished);
    for (const cc::render::SelectionItem& s : view->scene().selection)
        if (s.kind == cc::render::PickKind::Body)
            m_picks.push_back(s);
    takeInput();
    update();
    m_panel->show();
    m_panel->reposition();
}

MassTool::~MassTool()
{
    auto* view = m_host.viewport->view();
    view->selectionFilter() = m_filterBefore;
    view->setToolOverlay({});
    view->scene().selection.clear();
    view->hoverNone();
    m_host.viewport->sceneChanged();
    delete m_panel;
}

void MassTool::modelChanged()
{
    update();
}

void MassTool::update()
{
    auto* view = m_host.viewport->view();
    view->scene().selection = m_picks;
    m_host.viewport->sceneChanged();
    m_panel->setSelection(m_field, m_picks.empty() ? tr("All bodies") : tr("%n bod(ies)", nullptr, int(m_picks.size())), !m_picks.empty());
    const auto last = m_host.last();
    if (!last || !last->finalState)
        return;
    std::vector<std::string> ids;
    for (const cc::render::SelectionItem& s : m_picks) {
        std::string body, path;
        cc::doc::splitObjectId(s.object, body, path);
        ids.push_back(body);
    }
    const cc::doc::Json m = cc::doc::massProperties(*last, ids);
    if (m.value("bodies", 0) == 0) {
        view->setToolOverlay({});
        m_panel->setReadout(m_readout, tr("There's nothing to weigh yet."));
        return;
    }
    const auto c = m["center"];
    const double x = c[0].get<double>(), y = c[1].get<double>(), z = c[2].get<double>();
    const auto i = m["inertia"];
    QString html = tr("Mass <b>%1 g</b><br>Volume %2 mm&sup3;<br>Area %3 mm&sup2;<br>Center X %4, Y %5, Z %6 mm<br>Ixx %7, Iyy %8, Izz %9 g mm&sup2;")
                       .arg(number(m["mass"].get<double>()), number(m["volume"].get<double>(), 2), number(m["area"].get<double>(), 2), number(x), number(y), number(z),
                            number(i[0][0].get<double>(), 1), number(i[1][1].get<double>(), 1), number(i[2][2].get<double>(), 1));
    if (!m["assumed"].empty())
        html += QStringLiteral("<br>") + tr("%n bod(ies) with no material: taken as 1 g/cm&sup3;", nullptr, int(m["assumed"].size()));
    m_panel->setReadout(m_readout, html);
    cc::render::Overlay overlay;
    const QVector3D at{float(x), float(y), float(z)};
    overlay.points.push_back({at, theme::pal().manipulator, 12.f, true, true, theme::pal().pointFill, {}, 1.5f});
    view->setToolOverlay(std::move(overlay));
}

bool MassTool::mousePress(QMouseEvent* e)
{
    if (e->button() != Qt::LeftButton)
        return false;
    m_pressed = true;
    m_pressAt = e->position();
    return true;
}
bool MassTool::mouseMove(QMouseEvent* e)
{
    if (!(e->buttons() & Qt::LeftButton))
        m_host.viewport->view()->hoverAt(e->position());
    return true;
}
void MassTool::cursorMoved(QPointF at)
{
    m_host.viewport->view()->hoverAt(at);
}
void MassTool::selectBox(const cc::render::SelectionBox& box)
{
    m_host.viewport->view()->addBoxItems(box, m_picks);
    update();
}

bool MassTool::mouseRelease(QMouseEvent* e)
{
    if (e->button() != Qt::LeftButton || !m_pressed)
        return false;
    m_pressed = false;
    if ((e->position() - m_pressAt).manhattanLength() > kClickSlop)
        return true;
    auto* view = m_host.viewport->view();
    const cc::render::PickResult hit = view->modelCandidateAt(e->position());
    if (hit.hit()) {
        const auto it = std::find(m_picks.begin(), m_picks.end(), hit.item);
        if (it != m_picks.end())
            m_picks.erase(it);
        else
            m_picks.push_back(hit.item);
        update();
    }
    return true;
}
bool MassTool::keyPress(QKeyEvent* e)
{
    if (e->key() == Qt::Key_Escape || e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter) {
        emit finished();
        return true;
    }
    return false;
}

using Json = nlohmann::json;

// ---- Selection sets ----------------------------------------------------------------------------

SelectionSetsTool::SelectionSetsTool(ToolHost host) : ViewTool(std::move(host))
{
    m_panel = new CommandPanel(m_host.viewport, tr("Selection Sets"));
    m_panel->setObjectName("sets:panel");
    QWidget* box = m_panel->addList();
    box->layout()->setContentsMargins(0, 2, 0, 2);
    m_list = new QListWidget(box);
    m_list->setObjectName("sets:list");
    m_list->setFixedHeight(150);
    box->layout()->addWidget(m_list);
    box->show();
    connect(m_list, &QListWidget::itemDoubleClicked, this, [this] { recall(); });
    QPushButton* select = m_panel->addButtonRow({}, tr("Select"));
    select->setObjectName("sets:select");
    connect(select, &QPushButton::clicked, this, [this] { recall(); });
    QPushButton* del = m_panel->addButtonRow({}, tr("Delete Set"));
    del->setObjectName("sets:delete");
    connect(del, &QPushButton::clicked, this, [this] { remove(); });
    m_name = m_panel->addValue(tr("Name"), {});
    m_name->setObjectName("sets:name");
    disconnect(m_name, nullptr, m_panel, nullptr);
    connect(m_name, &QLineEdit::returnPressed, this, [this] { save(); });
    QPushButton* add = m_panel->addButtonRow({}, tr("Save Selection"));
    add->setObjectName("sets:save");
    connect(add, &QPushButton::clicked, this, [this] { save(); });
    m_message = m_panel->addReadout();
    m_message->setObjectName("sets:message");
    QPushButton* close = m_panel->addCloseButton();
    close->setObjectName("sets:close");
    connect(m_panel, &CommandPanel::accepted, this, &ViewTool::finished);
    connect(m_panel, &CommandPanel::cancelled, this, &ViewTool::finished);
    fill();
    m_panel->show();
    m_panel->reposition();
}

SelectionSetsTool::~SelectionSetsTool()
{
    delete m_panel;
}

void SelectionSetsTool::modelChanged()
{
    fill();
}

void SelectionSetsTool::fill()
{
    const auto last = m_host.last();
    const QString current = m_list->currentItem() ? m_list->currentItem()->data(Qt::UserRole).toString() : QString();
    m_list->clear();
    if (!last || !last->definition)
        return;
    for (const auto& s : last->definition->selectionSets) {
        const QString name = QString::fromStdString(s.name);
        auto* it = new QListWidgetItem(tr("%1  (%2)").arg(name).arg(s.items.size()), m_list);
        it->setData(Qt::UserRole, name);
        if (name == current)
            m_list->setCurrentItem(it);
    }
}

void SelectionSetsTool::save()
{
    const auto doc = m_host.document();
    if (!doc)
        return;
    const auto& scene = m_host.viewport->view()->scene();
    Json items = Json::array();
    for (const cc::render::SelectionItem& s : scene.selection) {
        const int oi = scene.indexOf(s.object);
        const auto* mesh = oi >= 0 ? scene.objects()[size_t(oi)].mesh.get() : nullptr;
        if (!mesh)
            continue;
        if (s.kind == cc::render::PickKind::Body)
            items.push_back(s.object);
        else if (s.kind == cc::render::PickKind::Face)
            items.push_back({{"body", s.object}, {"kind", "face"}, {"topo", int(mesh->faces[size_t(s.index)].topoIndex)}});
        else if (s.kind == cc::render::PickKind::Edge)
            items.push_back({{"body", s.object}, {"kind", "edge"}, {"topo", int(mesh->edges[size_t(s.index)].topoIndex)}});
        else if (s.kind == cc::render::PickKind::Vertex)
            items.push_back({{"body", s.object}, {"kind", "vertex"}, {"topo", s.index}});
    }
    if (items.empty()) {
        m_panel->setReadout(m_message, tr("Select something in the view first"));
        return;
    }
    const std::string name = m_name->text().trimmed().toStdString();
    try {
        doc->apply("selection_set.add", {{"name", name}, {"items", items}});
        m_panel->setReadout(m_message, tr("Saved %1 (%2)").arg(QString::fromStdString(name)).arg(items.size()));
        m_name->clear();
        fill();
    } catch (const std::exception& e) {
        m_panel->setReadout(m_message, QString::fromUtf8(e.what()));
    }
}

void SelectionSetsTool::recall()
{
    const auto last = m_host.last();
    if (!last || !last->definition || !last->finalState || !m_list->currentItem())
        return;
    const std::string name = m_list->currentItem()->data(Qt::UserRole).toString().toStdString();
    auto& scene = m_host.viewport->view()->scene();
    std::vector<cc::render::SelectionItem> out;
    size_t wanted = 0, gone = 0;
    for (const auto& s : last->definition->selectionSets) {
        if (s.name != name)
            continue;
        for (const Json& item : s.items) {
            ++wanted;
            if (item.is_string()) {
                if (scene.indexOf(item.get<std::string>()) >= 0)
                    out.push_back({item.get<std::string>(), cc::render::PickKind::Body, -1});
                else
                    ++gone;
                continue;
            }
            const cc::doc::Resolved at = cc::doc::resolveReference(*last->finalState, item);
            std::string object = at.body;
            if (item.contains("occurrence") && item["occurrence"].is_string())
                object += "@" + item["occurrence"].get<std::string>();
            const int oi = scene.indexOf(object);
            const auto* mesh = oi >= 0 ? scene.objects()[size_t(oi)].mesh.get() : nullptr;
            if (!mesh || at.topo.empty()) {
                ++gone;
                continue;
            }
            for (int topo : at.topo) {
                if (at.kind == cc::doc::RefKind::Vertex) {
                    out.push_back({object, cc::render::PickKind::Vertex, topo});
                } else if (at.kind == cc::doc::RefKind::Face) {
                    for (size_t i = 0; i < mesh->faces.size(); ++i)
                        if (int(mesh->faces[i].topoIndex) == topo)
                            out.push_back({object, cc::render::PickKind::Face, int(i)});
                } else {
                    for (size_t i = 0; i < mesh->edges.size(); ++i)
                        if (int(mesh->edges[i].topoIndex) == topo)
                            out.push_back({object, cc::render::PickKind::Edge, int(i)});
                }
            }
        }
    }
    scene.selection = std::move(out);
    m_host.viewport->sceneChanged();
    m_panel->setReadout(m_message, gone ? tr("%1 of %2 are no longer in the model").arg(gone).arg(wanted) : QString());
}

void SelectionSetsTool::remove()
{
    const auto doc = m_host.document();
    if (!doc || !m_list->currentItem())
        return;
    try {
        doc->apply("selection_set.delete", {{"name", m_list->currentItem()->data(Qt::UserRole).toString().toStdString()}});
        m_panel->setReadout(m_message, {});
        fill();
    } catch (const std::exception& e) {
        m_panel->setReadout(m_message, QString::fromUtf8(e.what()));
    }
}

// ---- Physical material -------------------------------------------------------------------------

MaterialTool::MaterialTool(ToolHost host) : ViewTool(std::move(host))
{
    auto* view = m_host.viewport->view();
    m_filterBefore = view->selectionFilter();
    view->selectionFilter() = cc::render::SelectionFilter{true, false, false, false};
    modelOnly();
    m_panel = new CommandPanel(m_host.viewport, tr("Physical Material"));
    m_panel->setObjectName("material:panel");
    m_field = m_panel->addSelection(tr("Bodies"));
    m_panel->setActive(m_field);
    QWidget* box = m_panel->addList();
    box->layout()->setContentsMargins(0, 2, 0, 2);
    m_list = new QListWidget(box);
    m_list->setObjectName("material:list");
    m_list->setFixedHeight(190);
    m_list->setIconSize(QSize(16, 16));
    box->layout()->addWidget(m_list);
    box->show();
    QPushButton* apply = m_panel->addButtonRow({}, tr("Apply"));
    apply->setObjectName("material:apply");
    connect(apply, &QPushButton::clicked, this, [this] { this->apply(false); });
    connect(m_list, &QListWidget::itemDoubleClicked, this, [this] { this->apply(false); });
    QPushButton* clear = m_panel->addButtonRow({}, tr("Remove Material"));
    clear->setObjectName("material:clear");
    connect(clear, &QPushButton::clicked, this, [this] { this->apply(true); });
    m_status = m_panel->addReadout();
    m_status->setObjectName("material:status");
    m_name = m_panel->addValue(tr("New Name"), {});
    m_name->setObjectName("material:new_name");
    m_density = m_panel->addValue(tr("Density (g/cm3)"), QStringLiteral("1"));
    m_density->setObjectName("material:new_density");
    m_color = m_panel->addValue(tr("Color"), theme::pal().modelBody.name());
    m_color->setObjectName("material:new_color");
    auto* useFinish = m_panel->addCheck(tr("Use selected body's finish"), false);
    useFinish->setObjectName("material:use_finish");
    for (QLineEdit* e : {m_name, m_density, m_color})
        disconnect(e, nullptr, m_panel, nullptr);
    m_message = m_panel->addReadout();
    m_message->setObjectName("material:message");
    QPushButton* add = m_panel->addButtonRow({}, tr("Add Material"));
    add->setObjectName("material:new_add");
    connect(add, &QPushButton::clicked, this, [this, useFinish] {
        const auto doc = m_host.document();
        if (!doc)
            return;
        try {
            cc::doc::Json args{{"name", m_name->text().trimmed().toStdString()}, {"density", m_density->text().trimmed().toDouble()},
                               {"color", m_color->text().trimmed().toStdString()}};
            if (useFinish->isChecked()) {
                const auto ids = pickedBodies();
                const auto result = m_host.last();
                if (ids.size() != 1 || !result || !result->finalState->body(ids[0])) throw std::runtime_error("Select one body whose finish to use");
                const auto look = cc::doc::bodyAppearance(*result->definition, *result->finalState->body(ids[0]));
                args["surface"] = look.surface; args["color"] = look.color.empty() ? m_color->text().toStdString() : look.color;
            }
            doc->apply("material.define", args);
            m_panel->setReadout(m_message, tr("Added %1").arg(m_name->text().trimmed()));
            fill();
        } catch (const std::exception& e) {
            m_panel->setReadout(m_message, QString::fromUtf8(e.what()));
        }
    });
    QPushButton* remove = m_panel->addButtonRow({}, tr("Remove Own Material"));
    remove->setObjectName("material:new_remove");
    connect(remove, &QPushButton::clicked, this, [this] {
        const auto doc = m_host.document();
        if (!doc || !m_list->currentItem())
            return;
        try {
            doc->apply("material.undefine", {{"name", m_list->currentItem()->data(Qt::UserRole).toString().toStdString()}});
            m_panel->setReadout(m_message, {});
            fill();
        } catch (const std::exception& e) {
            m_panel->setReadout(m_message, QString::fromUtf8(e.what()));
        }
    });
    QPushButton* close = m_panel->addCloseButton();
    close->setObjectName("material:close");
    connect(m_panel, &CommandPanel::accepted, this, &ViewTool::finished);
    connect(m_panel, &CommandPanel::cancelled, this, &ViewTool::finished);
    for (const cc::render::SelectionItem& s : view->scene().selection)
        if (s.kind == cc::render::PickKind::Body)
            m_picks.push_back(s);
    takeInput();
    fill();
    updatePicks();
    m_panel->show();
    m_panel->reposition();
}

MaterialTool::~MaterialTool()
{
    auto* view = m_host.viewport->view();
    view->selectionFilter() = m_filterBefore;
    view->scene().selection.clear();
    view->hoverNone();
    m_host.viewport->sceneChanged();
    delete m_panel;
}

void MaterialTool::modelChanged()
{
    updatePicks();
}

void MaterialTool::fill()
{
    const auto doc = m_host.document();
    if (!doc)
        return;
    const QString current = m_list->currentItem() ? m_list->currentItem()->data(Qt::UserRole).toString() : QString();
    m_list->clear();
    auto add = [&](const cc::doc::Material& m, bool own) {
        QPixmap chip(14, 14);
        chip.fill(QColor(QString::fromStdString(m.color)));
        auto* it = new QListWidgetItem(QIcon(chip), tr("%1   %2 g/cm3%3").arg(QString::fromStdString(m.name), QString::number(m.density, 'g', 4), own ? tr("   (yours)") : QString()), m_list);
        it->setData(Qt::UserRole, QString::fromStdString(m.name));
        if (it->data(Qt::UserRole).toString() == current)
            m_list->setCurrentItem(it);
    };
    const auto def = doc->definition();
    for (const cc::doc::Material& m : def->customMaterials)
        add(m, true);
    for (const cc::doc::Material& m : cc::doc::materialLibrary())
        add(m, false);
}

std::vector<std::string> MaterialTool::pickedBodies() const
{
    std::vector<std::string> ids;
    for (const cc::render::SelectionItem& s : m_picks) {
        std::string body, path;
        cc::doc::splitObjectId(s.object, body, path);
        if (std::find(ids.begin(), ids.end(), body) == ids.end())
            ids.push_back(body);
    }
    return ids;
}

void MaterialTool::updatePicks()
{
    auto* view = m_host.viewport->view();
    view->scene().selection = m_picks;
    m_host.viewport->sceneChanged();
    m_panel->setSelection(m_field, m_picks.empty() ? tr("Pick bodies") : tr("%n bod(ies)", nullptr, int(m_picks.size())), !m_picks.empty());
    const auto doc = m_host.document();
    if (!doc || m_picks.empty()) {
        m_panel->setReadout(m_status, {});
        return;
    }
    QStringList now;
    const auto def = doc->definition();
    for (const std::string& id : pickedBodies()) {
        const auto m = def->bodyMaterial.find(id);
        const QString name = m != def->bodyMaterial.end() ? QString::fromStdString(m->second) : tr("none");
        if (!now.contains(name))
            now.push_back(name);
    }
    m_panel->setReadout(m_status, tr("Now: %1").arg(now.join(QStringLiteral(", "))));
}

void MaterialTool::apply(bool clear)
{
    const auto doc = m_host.document();
    if (!doc)
        return;
    const auto ids = pickedBodies();
    if (ids.empty()) {
        m_panel->setReadout(m_message, tr("Click the bodies first"));
        return;
    }
    if (!clear && !m_list->currentItem()) {
        m_panel->setReadout(m_message, tr("Choose a material from the list"));
        return;
    }
    m_panel->setReadout(m_message, {});
    try {
        cc::doc::Json bodies = cc::doc::Json::array();
        for (const std::string& id : ids)
            bodies.push_back(id);
        cc::doc::Json args = {{"bodies", bodies}};
        if (clear)
            args["name"] = nullptr;
        else {
            args["name"] = m_list->currentItem()->data(Qt::UserRole).toString().toStdString();
            args["appearance"] = true;   // the body takes the material's look (Fusion's)
        }
        doc->apply("material.set", args);
        updatePicks();
    } catch (const std::exception& e) {
        m_panel->setReadout(m_message, QString::fromUtf8(e.what()));
    }
}

bool MaterialTool::mousePress(QMouseEvent* e)
{
    if (e->button() != Qt::LeftButton)
        return false;
    m_pressed = true;
    m_pressAt = e->position();
    return true;
}
bool MaterialTool::mouseMove(QMouseEvent* e)
{
    if (!(e->buttons() & Qt::LeftButton))
        m_host.viewport->view()->hoverAt(e->position());
    return true;
}
void MaterialTool::cursorMoved(QPointF at)
{
    m_host.viewport->view()->hoverAt(at);
}
void MaterialTool::selectBox(const cc::render::SelectionBox& box)
{
    m_host.viewport->view()->addBoxItems(box, m_picks);
    updatePicks();
}

bool MaterialTool::mouseRelease(QMouseEvent* e)
{
    if (e->button() != Qt::LeftButton || !m_pressed)
        return false;
    m_pressed = false;
    if ((e->position() - m_pressAt).manhattanLength() > kClickSlop)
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
bool MaterialTool::keyPress(QKeyEvent* e)
{
    if (e->key() == Qt::Key_Escape || e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter) {
        emit finished();
        return true;
    }
    return false;
}

// ---- Sheet Metal Check

SheetCheckTool::SheetCheckTool(ToolHost host) : ViewTool(std::move(host))
{
    m_panel = new CommandPanel(m_host.viewport, tr("Sheet Metal Check"));
    m_panel->setObjectName("sheetcheck:panel");
    m_status = m_panel->addReadout();
    m_status->setObjectName("sheetcheck:status");
    QWidget* box = m_panel->addList();
    box->layout()->setContentsMargins(0, 2, 0, 2);
    m_list = new QListWidget(box);
    m_list->setObjectName("sheetcheck:list");
    m_list->setFixedHeight(240);
    m_list->setWordWrap(true);
    m_list->setSelectionMode(QAbstractItemView::SingleSelection);
    box->layout()->addWidget(m_list);
    box->show();
    connect(m_list, &QListWidget::currentRowChanged, this, [this](int row) { showRow(row); });
    m_rules = m_panel->addReadout();
    m_rules->setObjectName("sheetcheck:rules");
    QPushButton* close = m_panel->addCloseButton();
    close->setObjectName("sheetcheck:close");
    connect(m_panel, &CommandPanel::accepted, this, &ViewTool::finished);
    connect(m_panel, &CommandPanel::cancelled, this, &ViewTool::finished);
    compute();
    m_panel->show();
    m_panel->reposition();
}

SheetCheckTool::~SheetCheckTool()
{
    auto* view = m_host.viewport->view();
    view->scene().selection.clear();
    m_host.viewport->sceneChanged();
    delete m_panel;
}

void SheetCheckTool::modelChanged()
{
    const auto r = m_host.last();
    if (r && r->generation != m_generation)
        compute();
}

void SheetCheckTool::compute()
{
    const auto r = m_host.last();
    const auto doc = m_host.document();
    if (!r || !r->finalState || !doc)
        return;
    m_generation = r->generation;
    const unsigned run = ++m_run;
    m_busy = true;
    cc::doc::Json limits = cc::doc::Json::object();
    QStringList problems;
    try {
        limits = cc::doc::sheetCheckLimits(*doc->definition());
    } catch (const std::exception& e) {
        problems << QString::fromStdString(e.what());
    }
    struct Part {
        std::string id, name;
        TopoDS_Shape shape;
        cc::doc::SheetInfo info;
    };
    std::vector<Part> parts;
    for (const auto& b : r->finalState->bodies) {
        if (!b)
            continue;
        const auto it = r->finalState->sheets.find(b->id);
        if (it == r->finalState->sheets.end() || it->second.isPattern || cc::kernel::isMeshShape(b->shape))
            continue;
        parts.push_back({b->id, b->name, b->shape, it->second});
    }
    m_panel->setReadout(m_status, tr("Checking %1 sheet part(s)...").arg(parts.size()));
    // Off this thread: a big plate takes a second (the shapes are shared, and never changed once made).
    QPointer<SheetCheckTool> self(this);
    std::thread([self, run, parts = std::move(parts), limits, problems, keep = r]() mutable {
        cc::doc::Json found = cc::doc::Json::array();
        for (const Part& p : parts) {
            try {
                for (cc::doc::Json f : cc::doc::checkSheet(p.shape, p.info, limits)) {
                    f["body"] = p.id;
                    f["body_name"] = p.name;
                    found.push_back(std::move(f));
                }
            } catch (const std::exception& e) {
                problems << QStringLiteral("%1: %2").arg(QString::fromStdString(p.name), QString::fromStdString(e.what()));
            }
        }
        const int count = int(parts.size());
        QMetaObject::invokeMethod(qApp, [self, run, found = std::move(found), problems, count, limits]() mutable {
            if (self)
                self->finish(run, std::move(found), problems, count, limits);
        }, Qt::QueuedConnection);
    }).detach();
}

void SheetCheckTool::finish(unsigned run, cc::doc::Json found, QStringList problems, int parts, cc::doc::Json limits)
{
    if (run != m_run)
        return;   // (the model changed meanwhile: a newer check is on its way)
    m_busy = false;
    m_parts = parts;
    QSignalBlocker quiet(m_list);
    m_list->clear();
    // Worst first: what overlaps or is missing, then by how far under its limit.
    std::vector<cc::doc::Json> rows(found.begin(), found.end());
    std::stable_sort(rows.begin(), rows.end(), [](const cc::doc::Json& a, const cc::doc::Json& b) {
        const bool ea = a.value("severity", "") == "error", eb = b.value("severity", "") == "error";
        if (ea != eb)
            return ea;
        const auto ratio = [](const cc::doc::Json& f) {
            const double l = f.value("limit", 0.0);
            return l > 0 ? f.value("value", 0.0) / l : 0.0;
        };
        return ratio(a) < ratio(b);
    });
    m_findings = cc::doc::Json::array();
    for (cc::doc::Json& f : rows)
        m_findings.push_back(std::move(f));
    for (const cc::doc::Json& f : m_findings) {
        const bool error = f.value("severity", "") == "error";
        auto* item = new QListWidgetItem(QStringLiteral("%1%2 — %3: %4")
                                             .arg(error ? QStringLiteral("✖ ") : QStringLiteral("⚠ "),
                                                  QString::fromStdString(f.value("rule", "")), QString::fromStdString(f.value("body_name", "")),
                                                  QString::fromStdString(f.value("message", ""))));
        item->setToolTip(item->text());
        m_list->addItem(item);
    }
    QString status;
    if (m_parts == 0)
        status = tr("No sheet metal parts here (bodies made by the Sheet Metal tab's features).");
    else if (m_findings.empty())
        status = tr("No findings: every rule is met on %1 sheet part(s).").arg(m_parts);
    else
        status = tr("<b>%1</b> finding(s) on %2 sheet part(s). Click one to see it on the part.").arg(m_findings.size()).arg(m_parts);
    if (!problems.isEmpty())
        status += QStringLiteral("<br>") + problems.join(QStringLiteral("<br>")).toHtmlEscaped();
    m_panel->setReadout(m_status, status);
    QStringList used;
    for (const auto& rule : cc::doc::sheetCheckRules()) {
        QString value = tr("off");
        if (limits.contains(rule.name))
            value = QString::fromStdString(limits[rule.name].is_string() ? limits[rule.name].get<std::string>() : limits[rule.name].dump());
        used << QStringLiteral("%1 %2").arg(QString::fromLatin1(rule.name), value);
    }
    m_panel->setReadout(m_rules, tr("Rules (t thickness, r bend radius; the sheet rule's checks set them): %1").arg(used.join(QStringLiteral(", "))));
    m_host.viewport->view()->scene().selection.clear();
    m_host.viewport->sceneChanged();
}

void SheetCheckTool::showRow(int row)
{
    auto* view = m_host.viewport->view();
    view->scene().selection.clear();
    const auto r = m_host.last();
    if (r && row >= 0 && row < int(m_findings.size())) {
        const cc::doc::Json& f = m_findings[size_t(row)];
        const std::string body = f.value("body", "");
        const auto mesh = r->meshes.find(body);
        if (mesh != r->meshes.end() && mesh->second) {
            for (const cc::doc::Json& face : f.value("faces", cc::doc::Json::array()))
                for (size_t i = 0; i < mesh->second->faces.size(); ++i)
                    if (int(mesh->second->faces[i].topoIndex) == face.get<int>()) {
                        cc::render::SelectionItem item;
                        item.object = body;
                        item.kind = cc::render::PickKind::Face;
                        item.index = int(i);
                        view->scene().selection.push_back(item);
                        break;
                    }
            for (const cc::doc::Json& edge : f.value("edges", cc::doc::Json::array()))
                for (size_t i = 0; i < mesh->second->edges.size(); ++i)
                    if (int(mesh->second->edges[i].topoIndex) == edge.get<int>()) {
                        cc::render::SelectionItem item;
                        item.object = body;
                        item.kind = cc::render::PickKind::Edge;
                        item.index = int(i);
                        view->scene().selection.push_back(item);
                        break;
                    }
        }
        if (m_host.status)
            m_host.status(QString::fromStdString(f.value("message", "")));
    }
    m_host.viewport->sceneChanged();
}

cc::doc::Json SheetCheckTool::inspect() const
{
    cc::doc::Json rows = cc::doc::Json::array();
    for (const cc::doc::Json& f : m_findings)
        rows.push_back({{"rule", f.value("rule", "")},
                        {"message", f.value("message", "")},
                        {"body", f.value("body", "")},
                        {"severity", f.value("severity", "")},
                        {"faces", f.value("faces", cc::doc::Json::array())},
                        {"edges", f.value("edges", cc::doc::Json::array())}});
    return {{"tool", "sheet_check"}, {"findings", rows}, {"row", m_list ? m_list->currentRow() : -1}, {"parts", m_parts}, {"busy", m_busy}};
}

} // namespace cc::ui
