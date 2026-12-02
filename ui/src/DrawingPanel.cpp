#include "cc/ui/DrawingPanel.h"

#include "cc/doc/Assembly.h"
#include "cc/doc/Naming.h"
#include "cc/kernel/Mesh.h"
#include "cc/ui/Theme.h"

#include <BRepAdaptor_Curve.hxx>
#include <BRep_Tool.hxx>
#include <GCPnts_TangentialDeflection.hxx>
#include <GeomAbs_CurveType.hxx>
#include <Standard_Failure.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Edge.hxx>
#include <TopoDS_Vertex.hxx>
#include <gp_Circ.hxx>
#include <gp_Trsf.hxx>

#include <QApplication>
#include <QComboBox>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPointer>
#include <QPushButton>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <set>
#include <thread>

namespace cc::ui {

using cc::doc::Json;
using cc::doc::SheetLayer;
using cc::doc::SheetPoint;

namespace {

constexpr double kPi = 3.14159265358979323846;

QString fromUtf8(const std::string& s)
{
    return QString::fromUtf8(s.c_str(), qsizetype(s.size()));
}

// Paper is paper in either theme: the sheet's inks are the theme's paper tokens.
QPen penFor(SheetLayer layer, double k)
{
    const auto width = [&](double mm) { return std::max(1.0, mm * k); };
    const auto& tk = cc::ui::theme::tokens();
    switch (layer) {
    case SheetLayer::Visible:
        return QPen(tk.paperInk, width(0.35), Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    case SheetLayer::Hidden: {
        QPen p(tk.paperHidden, width(0.18));
        p.setDashPattern({std::max(2.0 / std::max(0.18, 1 / k), 3.0), 2.0});
        return p;
    }
    case SheetLayer::Tangent:
        return QPen(tk.paperTangent, width(0.13));
    case SheetLayer::Center: {
        QPen p(tk.paperHidden, width(0.18));
        p.setDashPattern({10, 2, 2, 2});
        return p;
    }
    case SheetLayer::Dimension:
        return QPen(tk.paperDim, width(0.18));
    case SheetLayer::Hatch:
        return QPen(tk.paperHatch, width(0.13));
    case SheetLayer::Frame:
        return QPen(tk.paperInk, width(0.5));
    case SheetLayer::Note:
        break;
    }
    return QPen(tk.paperInk, width(0.18));
}

} // namespace

DrawingPanel::DrawingPanel(Host host, QWidget* parent) : QWidget(parent), m_host(std::move(host))
{
    setObjectName("drawing:panel");
    setProperty("keybindScope", "panel/drawing");
    setProperty("keybindTitle", tr("Drawing"));
    setProperty("keybindNative", QStringList{"Fit drawing\tF", "Delete selected drawing view\tDel\tBackspace", "Cancel drawing activity\tEsc"});
    setFocusPolicy(Qt::StrongFocus);
    auto* row = new QHBoxLayout(this);
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(0);

    auto* left = new QWidget(this);
    left->setFixedWidth(170);
    auto* leftLayout = new QVBoxLayout(left);
    leftLayout->setContentsMargins(8, 8, 8, 8);
    leftLayout->addWidget(new QLabel(tr("Sheets"), left));
    m_sheets = new QListWidget(left);
    m_sheets->setObjectName("drawing:sheets");
    leftLayout->addWidget(m_sheets, 1);
    auto* addSheet = new QPushButton(tr("New Sheet"), left);
    addSheet->setObjectName("drawing:add_sheet");
    auto* deleteSheet = new QPushButton(tr("Delete Sheet"), left);
    deleteSheet->setObjectName("drawing:delete_sheet");
    leftLayout->addWidget(addSheet);
    leftLayout->addWidget(deleteSheet);
    row->addWidget(left);

    m_canvas = new QWidget(this);
    m_canvas->setObjectName("drawing:canvas");
    m_canvas->setMouseTracking(true);
    m_canvas->setFocusPolicy(Qt::ClickFocus);
    m_canvas->setAutoFillBackground(false);
    m_canvas->installEventFilter(this);
    row->addWidget(m_canvas, 1);

    m_side = new QWidget(this);
    m_side->setFixedWidth(240);
    m_sideLayout = new QVBoxLayout(m_side);
    m_sideLayout->setContentsMargins(10, 10, 10, 10);
    m_message = new QLabel(m_side);
    m_message->setObjectName("drawing:message");
    m_message->setWordWrap(true);
    row->addWidget(m_side);

    connect(m_sheets, &QListWidget::currentItemChanged, this, [this](QListWidgetItem* item) {
        if (m_filling || !item)
            return;
        m_sheet = item->data(Qt::UserRole).toString().toStdString();
        m_fitted = false;
        m_selected.clear();
        setTool(Tool::None);
        m_geometry.reset();
        requestCompute();
    });
    connect(m_sheets, &QListWidget::itemChanged, this, [this](QListWidgetItem* item) {
        if (m_filling)
            return;
        const auto doc = m_host.document();
        const std::string id = item->data(Qt::UserRole).toString().toStdString();
        try {
            doc->apply("drawing.rename", {{"drawing", id}, {"name", item->text().trimmed().toStdString()}});
        } catch (const std::exception& e) {
            say(QString::fromUtf8(e.what()));
        }
        updateSheets();
    });
    connect(addSheet, &QPushButton::clicked, this, [this] {
        const auto doc = m_host.document();
        if (!doc)
            return;
        try {
            const Json made = doc->apply("drawing.add", {{"data", {{"size", "A3"}, {"views", Json::array()}}}});
            m_sheet = made.at("id").get<std::string>();
            m_fitted = false;
            m_selected.clear();
            m_geometry.reset();
            updateSheets();
            requestCompute();
        } catch (const std::exception& e) {
            say(QString::fromUtf8(e.what()));
        }
    });
    connect(deleteSheet, &QPushButton::clicked, this, [this] {
        const auto doc = m_host.document();
        if (!doc || m_sheet.empty())
            return;
        doc->apply("drawing.delete", {{"drawing", m_sheet}});
        const auto def = doc->definition();
        m_sheet = def->drawings.empty() ? std::string() : def->drawings.front().id;
        m_selected.clear();
        m_geometry.reset();
        if (m_sheet.empty()) {
            m_host.close();
            return;
        }
        m_fitted = false;
        updateSheets();
        requestCompute();
    });
    setTool(Tool::None);
}

DrawingPanel::~DrawingPanel()
{
    ++m_run;
}

void DrawingPanel::open(const std::string& sheet)
{
    const auto doc = m_host.document();
    if (!doc)
        return;
    const auto def = doc->definition();
    m_sheet.clear();
    for (const cc::doc::DrawingSheet& s : def->drawings)
        if (s.id == sheet || s.name == sheet || sheet.empty()) {
            m_sheet = s.id;
            break;
        }
    if (m_sheet.empty()) {
        Json args{{"data", {{"size", "A3"}, {"views", Json::array()}}}};
        if (!sheet.empty())
            args["name"] = sheet;
        m_sheet = doc->apply("drawing.add", args).at("id").get<std::string>();
    }
    m_fitted = false;
    m_selected.clear();
    m_geometry.reset();
    updateSheets();
    setTool(Tool::None);
    requestCompute();
    setFocus();
}

Json DrawingPanel::data() const
{
    const auto doc = m_host.document();
    if (doc)
        for (const cc::doc::DrawingSheet& s : doc->definition()->drawings)
            if (s.id == m_sheet)
                return s.data;
    return Json::object();
}

void DrawingPanel::write(Json value, const QString& label)
{
    const auto doc = m_host.document();
    if (!doc || m_sheet.empty())
        return;
    try {
        doc->apply("drawing.set", {{"drawing", m_sheet}, {"data", std::move(value)}, {"label", label.toStdString()}});
        requestCompute();
    } catch (const std::exception& e) {
        say(QString::fromUtf8(e.what()));
    }
}

void DrawingPanel::say(const QString& message)
{
    m_message->setText(message);
    if (m_host.status && !message.isEmpty())
        m_host.status(message);
}

void DrawingPanel::modelChanged()
{
    const auto doc = m_host.document();
    if (!doc || !isVisible())
        return;
    // Only when there's something new: the window comes through here for other reasons too.
    const auto last = m_host.last();
    if (!last || last->generation == m_computedGeneration)
        return;
    m_computedGeneration = last->generation;
    // A sheet undone away, or its document changed.
    const auto def = doc->definition();
    if (!def->drawings.empty() && std::none_of(def->drawings.begin(), def->drawings.end(), [&](const cc::doc::DrawingSheet& s) { return s.id == m_sheet; }))
        m_sheet = def->drawings.front().id;
    if (def->drawings.empty()) {
        m_sheet.clear();
        m_host.close();
        return;
    }
    updateSheets();
    updateFields();
    requestCompute();
}

void DrawingPanel::updateSheets()
{
    const auto doc = m_host.document();
    if (!doc)
        return;
    m_filling = true;
    m_sheets->clear();
    for (const cc::doc::DrawingSheet& s : doc->definition()->drawings) {
        auto* item = new QListWidgetItem(fromUtf8(s.name), m_sheets);
        item->setData(Qt::UserRole, QString::fromStdString(s.id));
        item->setFlags(item->flags() | Qt::ItemIsEditable);
        if (s.id == m_sheet)
            m_sheets->setCurrentItem(item);
    }
    m_filling = false;
}

void DrawingPanel::requestCompute()
{
    if (m_sheet.empty())
        return;
    if (m_computing) {
        m_dirty = true;
        return;
    }
    const auto doc = m_host.document();
    const auto r = m_host.last();
    if (!doc || !r)
        return;
    const Json sheet = data();
    m_computing = true;
    const unsigned run = ++m_run;
    updateTestText();
    QPointer<DrawingPanel> self(this);
    std::thread([self, run, r, sheet] {
        auto g = std::make_shared<cc::doc::SheetGeometry>();
        try {
            *g = cc::doc::computeSheet(*r, sheet);
        } catch (const std::exception& e) {
            g->warnings.push_back(e.what());
        } catch (const Standard_Failure& e) {
            g->warnings.push_back(e.GetMessageString() ? e.GetMessageString() : "the sheet failed");
        }
        QMetaObject::invokeMethod(qApp, [self, g, run] {
            if (self)
                self->computed(g, run);
        }, Qt::QueuedConnection);
    }).detach();
}

void DrawingPanel::computed(std::shared_ptr<cc::doc::SheetGeometry> g, unsigned run)
{
    m_computing = false;
    if (run == m_run)
        m_geometry = std::move(g);
    if (m_dirty) {
        m_dirty = false;
        requestCompute();
    } else if (m_geometry) {
        if (!m_fitted) {
            fit();
            m_fitted = true;
        }
        QString notes;
        for (const std::string& w : m_geometry->warnings)
            notes += fromUtf8(w) + QLatin1Char('\n');
        if (m_tool == Tool::None)
            m_message->setText(notes.trimmed());
    }
    updateTestText();
    m_canvas->update();
}

void DrawingPanel::fit()
{
    if (!m_geometry)
        return;
    const double w = m_canvas->width(), h = m_canvas->height();
    if (w < 10 || h < 10)
        return;
    m_k = std::min(w / m_geometry->width, h / m_geometry->height) * 0.94;
    m_ox = (w - m_geometry->width * m_k) / 2;
    m_oy = (h + m_geometry->height * m_k) / 2;
    updateTestText();
    m_canvas->update();
}

void DrawingPanel::resizeEvent(QResizeEvent* e)
{
    QWidget::resizeEvent(e);
    if (m_fitted)
        fit();
}

void DrawingPanel::updateTestText()
{
    Json j{{"k", m_k}, {"ox", m_ox}, {"oy", m_oy}, {"sheet", m_sheet}, {"selected", m_selected}, {"tool", int(m_tool)}, {"busy", m_computing || m_dirty}};
    if (m_geometry) {
        j["views"] = m_geometry->views;
        j["warnings"] = m_geometry->warnings;
        j["strokes"] = m_geometry->strokes.size();
        j["dimensions"] = m_geometry->dimensions;
    }
    m_canvas->setProperty("testText", QString::fromStdString(j.dump()));
}

QPointF DrawingPanel::toSheet(const QPointF& c) const
{
    return {(c.x() - m_ox) / m_k, (m_oy - c.y()) / m_k};
}

QPointF DrawingPanel::toCanvas(double x, double y) const
{
    return {m_ox + x * m_k, m_oy - y * m_k};
}

const Json* DrawingPanel::viewById(const std::string& id) const
{
    if (m_geometry)
        for (const Json& v : m_geometry->views)
            if (v.value("id", std::string()) == id)
                return &v;
    return nullptr;
}

const Json* DrawingPanel::viewAt(const QPointF& sheet) const
{
    if (!m_geometry)
        return nullptr;
    const double slack = 3;
    const Json* best = nullptr;
    double bestArea = 1e300;
    for (const Json& v : m_geometry->views) {
        const Json& b = v["bounds"];
        const double x0 = b[0].get<double>() - slack, y0 = b[1].get<double>() - slack, x1 = b[2].get<double>() + slack, y1 = b[3].get<double>() + slack;
        if (sheet.x() < x0 || sheet.x() > x1 || sheet.y() < y0 || sheet.y() > y1)
            continue;
        const double area = (x1 - x0) * (y1 - y0);
        if (area < bestArea) {
            bestArea = area;
            best = &v;
        }
    }
    return best;
}

SheetPoint DrawingPanel::toUv(const Json& view, const QPointF& sheet) const
{
    const double s = view["scale"].get<double>();
    return {view["center"][0].get<double>() + (sheet.x() - view["at"][0].get<double>()) / s, view["center"][1].get<double>() + (sheet.y() - view["at"][1].get<double>()) / s};
}

DrawingPanel::Entity DrawingPanel::pick(const Json& view, const QPointF& sheet) const
{
    Entity out;
    const auto r = m_host.last();
    if (!r || !r->finalState)
        return out;
    const auto vec = [&](const char* key) { return gp_XYZ(view[key][0].get<double>(), view[key][1].get<double>(), view[key][2].get<double>()); };
    const gp_XYZ R = vec("r"), U = vec("u");
    const double s = view["scale"].get<double>();
    const SheetPoint at = toUv(view, sheet);
    const auto toView = [&](const gp_Pnt& p) { return SheetPoint{p.XYZ().Dot(R), p.XYZ().Dot(U)}; };
    const auto back = [&](const SheetPoint& uv) {
        return SheetPoint{view["at"][0].get<double>() + (uv[0] - view["center"][0].get<double>()) * s, view["at"][1].get<double>() + (uv[1] - view["center"][1].get<double>()) * s};
    };
    double best = 2.5 / s;   // sheet mm, in the model
    // Each body where it's placed: once, or at each occurrence of its component.
    struct Placed {
        const cc::doc::Body* body;
        gp_Trsf place;
        std::string path;
    };
    std::vector<Placed> placed;
    for (const auto& b : r->finalState->bodies) {
        if (cc::kernel::isMeshShape(b->shape))
            continue;
        const std::vector<int>* where = nullptr;
        if (r->assembly && !b->owner.empty())
            if (const auto it = r->assembly->ofComponent.find(b->owner); it != r->assembly->ofComponent.end())
                where = &it->second;
        if (!where) {
            placed.push_back({b.get(), gp_Trsf(), std::string()});
            continue;
        }
        for (const int i : *where) {
            const cc::assembly::Xform& x = r->assembly->poses[size_t(i)];
            gp_Trsf t;
            t.SetValues(x.r(0, 0), x.r(0, 1), x.r(0, 2), x.p[0], x.r(1, 0), x.r(1, 1), x.r(1, 2), x.p[1], x.r(2, 0), x.r(2, 1), x.r(2, 2), x.p[2]);
            placed.push_back({b.get(), t, r->assembly->instances[size_t(i)].path});
        }
    }
    const auto refOf = [](const Placed& q, cc::doc::RefKind kind, int index) {
        cc::doc::Json ref = cc::doc::makeReference(*q.body, kind, index);
        if (!q.path.empty())
            ref["occurrence"] = q.path;
        return ref;
    };
    for (const Placed& q : placed) {
        const cc::doc::Body* b = q.body;
        const auto topo = b->topology();
        // Real corners only: a whole circle has a vertex where its curve happens to start, and a cylinder a seam there; neither is anything to the eye.
        std::vector<char> corner(size_t(topo->vertices.Extent()), 0);
        for (size_t e = 0; e < topo->edgeVertices.size(); ++e) {
            const auto& ends = topo->edgeVertices[e];
            const auto& faces = topo->edgeFaces[e];
            const bool seam = faces.size() < 2 || std::all_of(faces.begin(), faces.end(), [&](int f) { return f == faces[0]; });
            if (ends[0] < 0 || ends[1] < 0 || ends[0] == ends[1] || seam)
                continue;
            corner[size_t(ends[0])] = corner[size_t(ends[1])] = 1;
        }
        for (int i = 1; i <= topo->vertices.Extent(); ++i) {
            if (!corner[size_t(i - 1)])
                continue;
            const gp_Pnt p = BRep_Tool::Pnt(TopoDS::Vertex(topo->vertices(i))).Transformed(q.place);
            const SheetPoint uv = toView(p);
            const double d = std::hypot(uv[0] - at[0], uv[1] - at[1]);
            if (d < best) {
                best = d;
                out.ok = true;
                out.kind = "vertex";
                out.at = back(uv);
                try {
                    out.anchor = {{"ref", refOf(q, cc::doc::RefKind::Vertex, i - 1)}, {"p", {p.X(), p.Y(), p.Z()}}};
                } catch (const std::exception&) {
                    out.anchor = {{"p", {p.X(), p.Y(), p.Z()}}};
                }
            }
        }
    }
    if (out.ok)
        return out;
    best = 1.5 / s;
    for (const Placed& q : placed) {
        const cc::doc::Body* b = q.body;
        const auto topo = b->topology();
        for (int i = 1; i <= topo->edges.Extent(); ++i) {
            const auto& faces = topo->edgeFaces[size_t(i - 1)];
            if (faces.size() < 2 || std::all_of(faces.begin(), faces.end(), [&](int f) { return f == faces[0]; }))
                continue;   // a seam
            try {
                BRepAdaptor_Curve curve(TopoDS::Edge(topo->edges(i)));
                const bool circle = curve.GetType() == GeomAbs_Circle;
                const bool line = curve.GetType() == GeomAbs_Line;
                const int steps = line ? 1 : 48;
                SheetPoint previous{};
                for (int k = 0; k <= steps; ++k) {
                    const double t = curve.FirstParameter() + (curve.LastParameter() - curve.FirstParameter()) * k / steps;
                    const SheetPoint uv = toView(curve.Value(t).Transformed(q.place));
                    if (k > 0) {
                        const double dx = uv[0] - previous[0], dy = uv[1] - previous[1], len = dx * dx + dy * dy;
                        const double u = len > 0 ? std::clamp(((at[0] - previous[0]) * dx + (at[1] - previous[1]) * dy) / len, 0.0, 1.0) : 0.0;
                        const double d = std::hypot(previous[0] + dx * u - at[0], previous[1] + dy * u - at[1]);
                        if (d < best) {
                            best = d;
                            out.ok = true;
                            out.kind = circle ? "circle" : line ? "line" : "other";
                            out.at = back(at);
                            out.dir = {uv[0] - previous[0], uv[1] - previous[1]};
                            out.anchor = {{"ref", refOf(q, cc::doc::RefKind::Edge, i - 1)}};
                        }
                    }
                    previous = uv;
                }
            } catch (const Standard_Failure&) {
            } catch (const std::exception&) {
            }
        }
    }
    return out;
}

// ---- Painting

void DrawingPanel::paint(QPainter& p)
{
    const QRect all = m_canvas->rect();
    p.fillRect(all, theme::pal().paperDesk);
    p.setRenderHint(QPainter::Antialiasing, true);
    if (!m_geometry) {
        p.setPen(theme::pal().paperDeskText);
        p.drawText(all, Qt::AlignCenter, m_computing ? tr("Working out the sheet...") : tr("No sheet"));
        return;
    }
    const auto& g = *m_geometry;
    const QRectF page(toCanvas(0, g.height), toCanvas(g.width, 0));
    p.fillRect(page.translated(3, 3), theme::pal().shadow);
    p.fillRect(page, theme::pal().paper);
    SheetLayer last = SheetLayer::Note;
    bool any = false;
    QPen pen;
    for (const cc::doc::SheetStroke& s : g.strokes) {
        if (s.points.empty())
            continue;
        if (!any || s.layer != last) {
            pen = penFor(s.layer, m_k);
            last = s.layer;
            any = true;
        }
        p.setPen(pen);
        QPainterPath path(toCanvas(s.points[0][0], s.points[0][1]));
        for (size_t i = 1; i < s.points.size(); ++i)
            path.lineTo(toCanvas(s.points[i][0], s.points[i][1]));
        if (s.closed || s.filled)
            path.closeSubpath();
        if (s.filled)
            p.fillPath(path, pen.color());
        else
            p.drawPath(path);
    }
    p.setPen(theme::pal().paperInk);
    for (const cc::doc::SheetText& t : g.texts) {
        if (t.text.empty())
            continue;
        QFont font = p.font();
        font.setPixelSize(std::max(4, int(std::lround(t.height * 1.35 * m_k))));
        p.setFont(font);
        const QString text = fromUtf8(t.text);
        const double width = QFontMetricsF(font).horizontalAdvance(text);
        p.save();
        p.translate(toCanvas(t.at[0], t.at[1]));
        p.rotate(-t.angle);
        const double x = t.anchor == 1 ? -width / 2 : t.anchor == 2 ? -width : 0;
        p.drawText(QPointF(x, 0), text);
        p.restore();
    }
    // What's selected, and what a tool's doing.
    const QColor accent = theme::pal().paperPick;
    if (const Json* v = viewById(m_selected)) {
        const Json& b = v->at("bounds");
        QRectF box(toCanvas(b[0].get<double>() - 2, b[3].get<double>() + 2), toCanvas(b[2].get<double>() + 2, b[1].get<double>() - 2));
        QPen dashed(accent, 1.2, Qt::DashLine);
        p.setPen(dashed);
        p.setBrush(Qt::NoBrush);
        if (m_dragging)
            box.translate(m_dragOffset);
        p.drawRect(box);
    }
    p.setPen(QPen(accent, 1.5));
    p.setBrush(Qt::NoBrush);
    if (m_tool == Tool::Section && m_first)
        p.drawLine(toCanvas(m_first->x(), m_first->y()), m_mouse);
    if (m_tool == Tool::Detail && m_first) {
        const QPointF c = toCanvas(m_first->x(), m_first->y());
        const double r = std::hypot(m_mouse.x() - c.x(), m_mouse.y() - c.y());
        p.drawEllipse(c, r, r);
    }
    if (m_tool == Tool::Dimension || m_tool == Tool::Balloon) {
        for (const auto* e : {&m_dimA, &m_dimB})
            if (*e) {
                p.setBrush(accent);
                p.drawEllipse(toCanvas((*e)->at[0], (*e)->at[1]), 3.5, 3.5);
                p.setBrush(Qt::NoBrush);
            }
    }
    if (m_computing || m_dirty) {
        p.setPen(theme::pal().paperLabel);
        QFont font = p.font();
        font.setPixelSize(12);
        p.setFont(font);
        p.drawText(all.adjusted(8, 4, -8, -4), Qt::AlignTop | Qt::AlignRight, tr("Updating..."));
    }
}

// ---- Tools

QString DrawingPanel::prompt() const
{
    switch (m_tool) {
    case Tool::Base:
        return tr("Choose a direction, then click on the sheet to place the view.");
    case Tool::Projected:
        return m_parent.empty() ? tr("Click the view to project from.") : tr("Click beside it: right, left, above or below. Escape when done.");
    case Tool::Section:
        return m_parent.empty() ? tr("Click in the view to cut.") : !m_first ? tr("Click where the section line starts.") : tr("Click where it ends. It keeps square within a few degrees.");
    case Tool::Detail:
        return m_parent.empty() || !m_first ? tr("Click the middle of what to enlarge.") : tr("Click to set how far round it.");
    case Tool::Dimension:
        return !m_dimA ? tr("Click an edge or a corner.") : tr("Click another corner or edge to measure between them (two lines at an angle: the angle), or empty space to place it.");
    case Tool::Note:
        return tr("Type the text, then click on the sheet to place it.");
    case Tool::Balloon:
        return !m_dimA ? tr("Click an edge or corner of the part.") : tr("Click where the balloon goes.");
    default:
        return {};
    }
}

void DrawingPanel::updateFields()
{
    // Only the settings panels show the sheet's values; they're rebuilt on opening. A change from elsewhere is picked up next time they open.
}

void DrawingPanel::setTool(Tool tool)
{
    m_tool = tool;
    m_parent.clear();
    m_first.reset();
    m_dimA.reset();
    m_dimB.reset();
    m_dimView.clear();
    if ((tool == Tool::Projected || tool == Tool::Section) && !m_selected.empty())
        m_parent = m_selected;
    for (auto& [name, w] : m_fields)
        w->deleteLater();
    m_fields.clear();
    while (QLayoutItem* item = m_sideLayout->takeAt(0)) {
        if (item->widget() && item->widget() != m_message) {
            item->widget()->hide();
            item->widget()->deleteLater();
        }
        delete item;
    }
    const auto title = [&](const QString& text) {
        auto* l = new QLabel(QStringLiteral("<b>%1</b>").arg(text), m_side);
        m_sideLayout->addWidget(l);
    };
    const auto addEdit = [&](const QString& label, const char* name, const QString& value) {
        m_sideLayout->addWidget(new QLabel(label, m_side));
        auto* e = new QLineEdit(value, m_side);
        e->setObjectName(name);
        m_sideLayout->addWidget(e);
        return e;
    };
    const auto addCombo = [&](const QString& label, const char* name, const QStringList& items, const QString& value) {
        m_sideLayout->addWidget(new QLabel(label, m_side));
        auto* c = new QComboBox(m_side);
        c->setObjectName(name);
        c->addItems(items);
        if (const int at = c->findText(value); at >= 0)
            c->setCurrentIndex(at);
        m_sideLayout->addWidget(c);
        return c;
    };
    switch (tool) {
    case Tool::None:
        title(tr("Drawing"));
        break;
    case Tool::Base:
        title(tr("Base View"));
        addCombo(tr("Direction"), "drawing:direction", {tr("Front"), tr("Back"), tr("Left"), tr("Right"), tr("Top"), tr("Bottom"), tr("Iso")}, tr("Front"));
        addEdit(tr("Scale (empty: the sheet's)"), "drawing:scale", QString());
        break;
    case Tool::Projected:
        title(tr("Projected View"));
        break;
    case Tool::Section:
        title(tr("Section View"));
        break;
    case Tool::Detail:
        title(tr("Detail View"));
        addEdit(tr("Scale (empty: twice its parent's)"), "drawing:scale", QString());
        break;
    case Tool::Dimension:
        title(tr("Smart Dimension"));
        break;
    case Tool::Note:
        title(tr("Note"));
        addEdit(tr("Text"), "drawing:note_text", QString());
        break;
    case Tool::Balloon:
        title(tr("Balloon"));
        addEdit(tr("Text (empty: its item number)"), "drawing:balloon_text", QString());
        break;
    case Tool::Title: {
        title(tr("Title Block"));
        const Json values = data().value("title", Json::object());
        for (const auto& [key, label] : std::vector<std::pair<const char*, QString>>{{"title", tr("Title")}, {"number", tr("Number")}, {"author", tr("Drawn by")}, {"date", tr("Date")},
                                                                                     {"revision", tr("Revision")}, {"company", tr("Company")}, {"material", tr("Material")}}) {
            const std::string field = key;
            const QByteArray name = QByteArray("drawing:title:") + key;
            auto* e = addEdit(label, name.constData(), fromUtf8(values.value(field, std::string())));
            connect(e, &QLineEdit::editingFinished, this, [this, e, field] {
                Json d = data();
                Json t = d.value("title", Json::object());
                const std::string value = e->text().toStdString();
                if (t.value(field, std::string()) == value)
                    return;
                t[field] = value;
                d["title"] = t;
                write(std::move(d), tr("Change title block"));
            });
        }
        break;
    }
    case Tool::Settings: {
        title(tr("Sheet"));
        const Json d = data();
        const QString size = d.contains("size") && d["size"].is_string() ? QString::fromStdString(d["size"].get<std::string>()) : QStringLiteral("A3");
        auto* sizeBox = addCombo(tr("Size"), "drawing:size", {"A0", "A1", "A2", "A3", "A4", "ANSI A", "ANSI B", "ANSI C", "ANSI D", "ANSI E"}, size);
        connect(sizeBox, &QComboBox::currentTextChanged, this, [this](const QString& text) {
            Json v = data();
            v["size"] = text.toStdString();
            m_fitted = false;
            write(std::move(v), tr("Change sheet size"));
        });
        auto* orientation = addCombo(tr("Orientation"), "drawing:orientation", {tr("Landscape"), tr("Portrait")}, d.value("orientation", std::string("landscape")) == "portrait" ? tr("Portrait") : tr("Landscape"));
        connect(orientation, &QComboBox::currentIndexChanged, this, [this](int index) {
            Json v = data();
            v["orientation"] = index == 1 ? "portrait" : "landscape";
            m_fitted = false;
            write(std::move(v), tr("Change sheet orientation"));
        });
        auto* scale = addEdit(tr("Scale (empty: chosen; 0.5 or 1:2)"), "drawing:sheet_scale", d.contains("scale") && d["scale"].is_number() ? QString::number(d["scale"].get<double>()) : QString());
        connect(scale, &QLineEdit::editingFinished, this, [this, scale] {
            Json v = data();
            const QString text = scale->text().trimmed();
            if (text.isEmpty()) {
                if (!v.contains("scale"))
                    return;
                v.erase("scale");
            } else {
                double value = 0;
                bool ok = false;
                const int colon = text.indexOf(':');
                if (colon > 0) {
                    bool a = false, b = false;
                    const double top = text.left(colon).toDouble(&a), bottom = text.mid(colon + 1).toDouble(&b);
                    ok = a && b && bottom > 0;
                    value = ok ? top / bottom : 0;
                } else {
                    value = text.toDouble(&ok);
                }
                if (!ok || value <= 0) {
                    say(tr("A scale is a number above zero, or like 1:2"));
                    return;
                }
                if (v.contains("scale") && v["scale"].is_number() && v["scale"].get<double>() == value)
                    return;
                v["scale"] = value;
            }
            write(std::move(v), tr("Change sheet scale"));
        });
        auto* projection = addCombo(tr("Projection"), "drawing:projection", {tr("Third angle"), tr("First angle")}, d.value("projection", std::string("third")) == "first" ? tr("First angle") : tr("Third angle"));
        connect(projection, &QComboBox::currentIndexChanged, this, [this](int index) {
            Json v = data();
            v["projection"] = index == 1 ? "first" : "third";
            write(std::move(v), tr("Change projection"));
        });
        break;
    }
    }
    m_sideLayout->addWidget(m_message);
    m_sideLayout->addStretch(1);
    m_message->setText(prompt());
    updateTestText();
    m_canvas->update();
}

void DrawingPanel::addView(Json spec, const QPointF& at, bool place)
{
    Json d = data();
    const int n = d.value("counter", 0) + 1;
    d["counter"] = n;
    spec["id"] = "v" + std::to_string(n);
    if (place)
        spec["at"] = {at.x(), at.y()};
    if (!d.contains("views"))
        d["views"] = Json::array();
    d["views"].push_back(spec);
    m_selected = spec["id"].get<std::string>();
    write(std::move(d), tr("Add view"));
}

namespace {

std::string nextLabel(const Json& d)
{
    std::set<std::string> used;
    for (const Json& v : d.value("views", Json::array()))
        used.insert(v.value("label", std::string()));
    for (const char* c : {"A", "B", "C", "D", "E", "F", "G", "H", "J", "K", "L", "M", "N", "P", "R", "S", "T", "U", "V", "W", "Y", "Z"})
        if (!used.count(c))
            return c;
    return "X";
}

} // namespace

void DrawingPanel::pressed(const QPointF& canvas, Qt::MouseButton button, Qt::KeyboardModifiers mods)
{
    setFocus();
    m_mouse = canvas;
    if (button == Qt::MiddleButton || button == Qt::RightButton) {
        m_panning = true;
        m_panFrom = canvas;
        return;
    }
    if (button != Qt::LeftButton)
        return;
    const QPointF sheet = toSheet(canvas);
    const Json* view = viewAt(sheet);
    switch (m_tool) {
    case Tool::Base: {
        auto* direction = m_side->findChild<QComboBox*>("drawing:direction");
        auto* scale = m_side->findChild<QLineEdit*>("drawing:scale");
        static const char* const names[] = {"front", "back", "left", "right", "top", "bottom", "iso"};
        Json spec{{"type", "base"}, {"direction", names[direction ? std::max(direction->currentIndex(), 0) : 0]}};
        bool ok = false;
        const double value = scale ? scale->text().toDouble(&ok) : 0;
        if (ok && value > 0)
            spec["scale"] = value;
        addView(std::move(spec), sheet, true);
        setTool(Tool::None);
        return;
    }
    case Tool::Projected:
        if (m_parent.empty()) {
            if (view) {
                m_parent = view->value("id", std::string());
                m_selected = m_parent;
                m_message->setText(prompt());
                m_canvas->update();
            }
            return;
        }
        if (const Json* parent = viewById(m_parent)) {
            const double dx = sheet.x() - parent->at("at")[0].get<double>(), dy = sheet.y() - parent->at("at")[1].get<double>();
            const char* side = std::abs(dx) > std::abs(dy) ? (dx > 0 ? "right" : "left") : (dy > 0 ? "top" : "bottom");
            const std::string keep = m_parent;
            addView({{"type", "projected"}, {"parent", m_parent}, {"side", side}}, sheet, true);
            m_selected = keep;
        }
        return;
    case Tool::Section:
        if (m_parent.empty()) {
            if (view) {
                m_parent = view->value("id", std::string());
                m_selected = m_parent;
                m_message->setText(prompt());
                m_canvas->update();
            }
            return;
        }
        if (!m_first) {
            m_first = sheet;
            m_message->setText(prompt());
            return;
        }
        if (const Json* parent = viewById(m_parent)) {
            SheetPoint a = toUv(*parent, *m_first), b = toUv(*parent, sheet);
            const double angle = std::atan2(b[1] - a[1], b[0] - a[0]) * 180 / kPi;
            const double off = std::fmod(std::abs(angle), 90.0);
            if (std::min(off, 90 - off) < 6) {
                if (std::abs(b[1] - a[1]) < std::abs(b[0] - a[0]))
                    b[1] = a[1];
                else
                    b[0] = a[0];
            }
            if (std::hypot(b[0] - a[0], b[1] - a[1]) < 1e-6)
                return;
            Json d = data();
            addView({{"type", "section"}, {"parent", m_parent}, {"line", {{a[0], a[1]}, {b[0], b[1]}}}, {"label", nextLabel(d)}}, sheet, false);
            setTool(Tool::None);
        }
        return;
    case Tool::Detail:
        if (!m_first) {
            if (view) {
                m_parent = view->value("id", std::string());
                m_first = sheet;
                m_message->setText(prompt());
            }
            return;
        }
        if (const Json* parent = viewById(m_parent)) {
            const SheetPoint c = toUv(*parent, *m_first);
            const double r = std::hypot(sheet.x() - m_first->x(), sheet.y() - m_first->y()) / parent->at("scale").get<double>();
            if (r <= 0)
                return;
            Json spec{{"type", "detail"}, {"parent", m_parent}, {"center", {c[0], c[1]}}, {"radius", r}, {"label", nextLabel(data())}};
            if (auto* scale = m_side->findChild<QLineEdit*>("drawing:scale")) {
                bool ok = false;
                const double value = scale->text().toDouble(&ok);
                if (ok && value > 0)
                    spec["scale"] = value;
            }
            addView(std::move(spec), sheet, false);
            setTool(Tool::None);
        }
        return;
    case Tool::Dimension: {
        if (m_dimView.empty() && !view) {
            m_message->setText(tr("Nothing there to measure: click an edge or a corner of a view."));
            return;
        }
        const Json* within = m_dimView.empty() ? view : viewById(m_dimView);
        if (!within)
            return;
        const Entity entity = view && view->value("id", std::string()) == within->value("id", std::string()) ? pick(*within, sheet) : Entity{};
        if (!m_dimA) {
            if (!entity.ok) {
                m_message->setText(tr("Nothing there to measure: click an edge or a corner of a view."));
                return;
            }
            m_dimA = entity;
            m_dimView = within->value("id", std::string());
            m_message->setText(prompt());
            m_canvas->update();
            return;
        }
        if (!m_dimB && entity.ok && entity.kind != "circle") {
            m_dimB = entity;
            m_canvas->update();
            return;
        }
        placeDimension(sheet, mods);
        return;
    }
    case Tool::Balloon: {
        if (!m_dimA) {
            const Entity entity = view ? pick(*view, sheet) : Entity{};
            if (!entity.ok) {
                m_message->setText(tr("Nothing there: click an edge or a corner of a part in a view."));
                return;
            }
            m_dimA = entity;
            m_dimView = view->value("id", std::string());
            m_message->setText(prompt());
            m_canvas->update();
            return;
        }
        Json d = data();
        if (!d.contains("balloons"))
            d["balloons"] = Json::array();
        Json row{{"view", m_dimView}, {"a", m_dimA->anchor}, {"at", {sheet.x(), sheet.y()}}};
        if (auto* text = m_side->findChild<QLineEdit*>("drawing:balloon_text"); text && !text->text().trimmed().isEmpty())
            row["text"] = text->text().trimmed().toStdString();
        d["balloons"].push_back(std::move(row));
        write(std::move(d), tr("Add balloon"));
        // (On to the next part: the tool stays, as SolidWorks' does.)
        m_dimA.reset();
        m_dimView.clear();
        m_message->setText(prompt());
        m_canvas->update();
        return;
    }
    case Tool::Note: {
        auto* text = m_side->findChild<QLineEdit*>("drawing:note_text");
        const std::string value = text ? text->text().trimmed().toStdString() : std::string();
        if (value.empty()) {
            m_message->setText(tr("Type the text first."));
            return;
        }
        Json d = data();
        if (!d.contains("notes"))
            d["notes"] = Json::array();
        d["notes"].push_back({{"text", value}, {"at", {sheet.x(), sheet.y()}}, {"height", 3.5}});
        write(std::move(d), tr("Add note"));
        setTool(Tool::None);
        return;
    }
    default:
        break;
    }
    // The selection, and dragging a view by it.
    m_selected = view ? view->value("id", std::string()) : std::string();
    m_pressedLeft = view != nullptr;
    m_pressAt = canvas;
    m_dragOffset = {};
    updateTestText();
    m_canvas->update();
}

void DrawingPanel::placeDimension(const QPointF& sheet, Qt::KeyboardModifiers mods)
{
    if (!m_dimA)
        return;
    Json d = data();
    if (!d.contains("dimensions"))
        d["dimensions"] = Json::array();
    Json row{{"view", m_dimView}};
    if (!m_dimB && m_dimA->kind == "circle") {
        const Json* view = viewById(m_dimView);
        row["type"] = (mods & Qt::ShiftModifier) ? "radius" : "diameter";
        row["a"] = m_dimA->anchor;
        if (view) {
            const double dx = sheet.x() - m_dimA->at[0], dy = sheet.y() - m_dimA->at[1];
            row["angle"] = std::atan2(dy, dx) * 180 / kPi;
        }
    } else if (m_dimB && m_dimA->kind == "line" && m_dimB->kind == "line" &&
               std::abs(m_dimA->dir[0] * m_dimB->dir[1] - m_dimA->dir[1] * m_dimB->dir[0]) >
                   1e-3 * std::hypot(m_dimA->dir[0], m_dimA->dir[1]) * std::hypot(m_dimB->dir[0], m_dimB->dir[1])) {
        // Two lines at an angle: the angle between them, on the side clicked.
        row["type"] = "angle";
        row["a"] = m_dimA->anchor;
        row["b"] = m_dimB->anchor;
        row["through"] = {sheet.x(), sheet.y()};
    } else if (!m_dimB && m_dimA->kind != "line") {
        m_message->setText(tr("That's one point: click a second to measure to."));
        return;
    } else {
        row["type"] = "linear";
        row["a"] = m_dimA->anchor;
        if (m_dimB)
            row["b"] = m_dimB->anchor;
        row["through"] = {sheet.x(), sheet.y()};
        // Beside the two points it measures across; above or below them it measures along. Ctrl: true length.
        const double x0 = m_dimA->at[0], y0 = m_dimA->at[1];
        const double x1 = m_dimB ? m_dimB->at[0] : x0, y1 = m_dimB ? m_dimB->at[1] : y0;
        if (mods & Qt::ControlModifier)
            row["orient"] = "aligned";
        else if (!m_dimB)
            row["orient"] = "aligned";
        else if (sheet.x() < std::min(x0, x1) || sheet.x() > std::max(x0, x1))
            row["orient"] = "vertical";
        else
            row["orient"] = "horizontal";
    }
    d["dimensions"].push_back(std::move(row));
    write(std::move(d), tr("Add dimension"));
    const Tool again = m_tool;
    setTool(again);
}

void DrawingPanel::moved(const QPointF& canvas, Qt::MouseButtons)
{
    if (m_panning) {
        m_ox += canvas.x() - m_panFrom.x();
        m_oy += canvas.y() - m_panFrom.y();
        m_panFrom = canvas;
        updateTestText();
        m_canvas->update();
    } else if (m_pressedLeft && !m_selected.empty()) {
        if ((canvas - m_pressAt).manhattanLength() > 4)
            m_dragging = true;
        if (m_dragging) {
            m_dragOffset = canvas - m_pressAt;
            m_canvas->update();
        }
    }
    m_mouse = canvas;
    if (m_tool == Tool::Section || m_tool == Tool::Detail)
        m_canvas->update();
}

void DrawingPanel::released(const QPointF& canvas, Qt::MouseButton button)
{
    if (m_panning && (button == Qt::MiddleButton || button == Qt::RightButton)) {
        m_panning = false;
        return;
    }
    if (button != Qt::LeftButton)
        return;
    m_pressedLeft = false;
    if (!m_dragging)
        return;
    m_dragging = false;
    Json d = data();
    if (d.contains("views"))
        for (Json& v : d["views"])
            if (v.value("id", std::string()) == m_selected) {
                const Json* now = viewById(m_selected);
                if (!now)
                    break;
                const QPointF delta(m_dragOffset.x() / m_k, -m_dragOffset.y() / m_k);
                v["at"] = {now->at("at")[0].get<double>() + delta.x(), now->at("at")[1].get<double>() + delta.y()};
                write(std::move(d), tr("Move view"));
                break;
            }
    m_dragOffset = {};
    (void)canvas;
    m_canvas->update();
}

void DrawingPanel::keyPressEvent(QKeyEvent* e)
{
    if (e->key() == Qt::Key_Escape) {
        if (m_tool != Tool::None)
            setTool(Tool::None);
        else {
            m_selected.clear();
            updateTestText();
            m_canvas->update();
        }
        return;
    }
    if ((e->key() == Qt::Key_Delete || e->key() == Qt::Key_Backspace) && !m_selected.empty()) {
        Json d = data();
        std::set<std::string> gone{m_selected};
        for (bool grew = true; grew;) {
            grew = false;
            for (const Json& v : d.value("views", Json::array()))
                if (gone.count(v.value("parent", std::string())) && gone.insert(v.value("id", std::string())).second)
                    grew = true;
        }
        const auto drop = [&](const char* key) {
            if (!d.contains(key))
                return;
            Json kept = Json::array();
            for (const Json& item : d[key])
                if (!gone.count(item.value(key == std::string("views") ? "id" : "view", std::string())))
                    kept.push_back(item);
            d[key] = std::move(kept);
        };
        drop("views");
        drop("dimensions");
        drop("balloons");
        m_selected.clear();
        write(std::move(d), tr("Delete view"));
        return;
    }
    if (e->key() == Qt::Key_F) {
        fit();
        return;
    }
    QWidget::keyPressEvent(e);
}

bool DrawingPanel::eventFilter(QObject* watched, QEvent* e)
{
    if (watched != m_canvas)
        return QWidget::eventFilter(watched, e);
    switch (e->type()) {
    case QEvent::Paint: {
        QPainter p(m_canvas);
        paint(p);
        return true;
    }
    case QEvent::MouseButtonPress: {
        auto* m = static_cast<QMouseEvent*>(e);
        pressed(m->position(), m->button(), m->modifiers());
        return true;
    }
    case QEvent::MouseMove: {
        auto* m = static_cast<QMouseEvent*>(e);
        moved(m->position(), m->buttons());
        return true;
    }
    case QEvent::MouseButtonRelease: {
        auto* m = static_cast<QMouseEvent*>(e);
        released(m->position(), m->button());
        return true;
    }
    case QEvent::Wheel: {
        auto* w = static_cast<QWheelEvent*>(e);
        const double steps = w->angleDelta().y() / 120.0;
        const double factor = std::pow(1.15, steps);
        const QPointF at = w->position();
        // What's under the cursor stays there. Forward zooms in.
        m_ox = at.x() - (at.x() - m_ox) * factor;
        m_oy = at.y() - (at.y() - m_oy) * factor;
        m_k *= factor;
        updateTestText();
        m_canvas->update();
        return true;
    }
    case QEvent::KeyPress:
        keyPressEvent(static_cast<QKeyEvent*>(e));
        return true;
    case QEvent::Resize:
        if (m_fitted)
            fit();
        return false;
    default:
        return false;
    }
}

// ---- Commands

void DrawingPanel::overallDimensions()
{
    const std::string view = !m_selected.empty() ? m_selected : (m_geometry && !m_geometry->views.empty() ? m_geometry->views[0].value("id", std::string()) : std::string());
    if (view.empty()) {
        say(tr("Place a view first."));
        return;
    }
    Json d = data();
    if (!d.contains("dimensions"))
        d["dimensions"] = Json::array();
    for (const char* orient : {"horizontal", "vertical"})
        d["dimensions"].push_back({{"view", view}, {"type", "overall"}, {"orient", orient}, {"offset", 10.0}});
    write(std::move(d), tr("Add overall dimensions"));
}

void DrawingPanel::toggleBom()
{
    Json d = data();
    if (d.contains("bom"))
        d.erase("bom");
    else
        d["bom"] = Json::object();
    write(std::move(d), tr("Bill of materials"));
}

void DrawingPanel::exportSheet(const QString& extension)
{
    const auto doc = m_host.document();
    const auto r = m_host.last();
    if (!doc || !r || m_sheet.empty())
        return;
    const QString name = fromUtf8(doc->definition()->name);
    const QString path = m_host.askFile(true, tr("Export Drawing"), extension.toUpper() + QStringLiteral(" (*.") + extension + QStringLiteral(")"), name + QLatin1Char('.') + extension);
    if (path.isEmpty())
        return;
    try {
        const cc::doc::SheetGeometry g = cc::doc::computeSheet(*r, data());
        const std::string file = path.toStdString();
        if (extension == "pdf")
            cc::doc::writeSheetPdf(file, g);
        else if (extension == "dxf")
            cc::doc::writeSheetDxf(file, g);
        else
            cc::doc::writeSheetSvg(file, g);
        say(tr("Saved %1").arg(QFileInfo(path).fileName()));
    } catch (const std::exception& e) {
        say(QString::fromUtf8(e.what()));
    }
}

} // namespace cc::ui
