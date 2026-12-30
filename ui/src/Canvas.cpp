#include "cc/ui/Canvas.h"
#include "cc/ui/KeyBindings.h"
#include "cc/ui/MainWindow.h"

#include "cc/render/ViewWindow.h"
#include "cc/render/Viewport.h"
#include "cc/ui/Ribbon.h"
#include "cc/ui/Theme.h"

#include <QAction>
#include "cc/doc/Progress.h"
#include <QProgressBar>
#include <QLabel>
#include <QGridLayout>
#include <QButtonGroup>
#include <QApplication>
#include <QCursor>
#include <QComboBox>
#include <QEvent>
#include <QKeyEvent>
#include <QLineEdit>
#include <QSpinBox>
#include <QHBoxLayout>
#include <QLinearGradient>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollArea>
#include <QFrame>
#include <QCheckBox>
#include <QStyle>
#include <QSettings>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <array>
#include <cmath>

namespace cc::ui {

// ---- Panel ----------------------------------------------------------------------------------

CanvasPanel::CanvasPanel(cc::render::Viewport* canvas, Anchor anchor, QPoint margin, bool card)
    : QWidget(canvas), m_canvas(canvas), m_anchor(anchor), m_margin(margin), m_card(card)
{
    // Native, so it stacks over the canvas's native window.
    setAttribute(Qt::WA_NativeWindow);
    setAttribute(Qt::WA_DontCreateNativeAncestors);
    setAutoFillBackground(false);
    canvas->installEventFilter(this);
    connect(canvas, &cc::render::Viewport::activeViewChanged, this, [this] { reposition(); update(); });
    QTimer::singleShot(0, this, [this] {
        reposition();
        raise();
    });
}

CanvasPanel::~CanvasPanel()
{
    if ((m_anchor == Anchor::Dock || m_anchor == Anchor::Browser) && m_canvas)
        updateDockInset(m_canvas, this);
}

void CanvasPanel::showEvent(QShowEvent* e)
{
    QWidget::showEvent(e);
    if (m_anchor == Anchor::Dock || m_anchor == Anchor::Browser)
        updateDockInset(m_canvas);
}

void CanvasPanel::hideEvent(QHideEvent* e)
{
    QWidget::hideEvent(e);
    if (m_anchor == Anchor::Dock || m_anchor == Anchor::Browser)
        updateDockInset(m_canvas);
}

void CanvasPanel::updateDockInset(cc::render::Viewport* canvas, const CanvasPanel* going)
{
    int inset = 0, left = 0;
    bool commandShown = false;
    for (CanvasPanel* p : canvas->findChildren<CanvasPanel*>(Qt::FindDirectChildrenOnly))
        if (p != going && p->isVisible()) {
            if (p->m_anchor == Anchor::Browser) left = std::max(left, p->minimumWidth());
            if (p->m_anchor == Anchor::Dock) {
                commandShown = true;
                if (theme::interfaceOptions().propertiesLeft) left = std::max(left, p->width());
                else inset = std::max(inset, p->width());
            }
        }
    canvas->setProperty("dockInset", inset);
    canvas->setProperty("dockLeftInset", left);
    canvas->setProperty("commandDockVisible", commandShown);
    if (auto* view = canvas->view()) {
        // The browser overlays the render surface. When it is folded up,
        // only its title bar obscures the viewport unless a tool fills the dock.
        const bool headerOnly = canvas->property("browserCollapsed").toBool() &&
                                !(commandShown && theme::interfaceOptions().propertiesLeft);
        view->setProperty("sketchLeftDock", QSize(left, headerOnly ? canvas->property("browserContentHeight").toInt() : -1));
        view->setProperty("sketchRightDock", inset);
        view->requestUpdate();
    }
}

void CanvasPanel::refreshLayout(cc::render::Viewport* canvas)
{
    updateDockInset(canvas);
    for (CanvasPanel* panel : canvas->findChildren<CanvasPanel*>(Qt::FindDirectChildrenOnly)) {
        panel->reposition();
        panel->update();
    }
}

namespace {
int browserDockHeight(cc::render::Viewport* canvas)
{
    const int height = canvas->activeRect().height();
    const int content = canvas->property("browserContentHeight").toInt();
    if (canvas->property("browserCollapsed").toBool()) return std::min(content, height);
    if (theme::interfaceOptions().propertiesLeft && canvas->property("commandDockVisible").toBool())
        return std::min(std::max(100, content), std::max(30, int(height * 0.38)));
    return height;
}
}

void CanvasPanel::reposition()
{
    const QRect pane = m_canvas->activeRect();
    QSize c = pane.size();
    const QSize s = sizeHint().expandedTo(minimumSize());
    QSize sz = size().isEmpty() ? s : size();
    if (layout())
        sz = s;
    if (m_anchor == Anchor::Dock) {
        const bool left = theme::interfaceOptions().propertiesLeft;
        const int top = left && m_canvas->property("dockLeftInset").toInt() > 0 ? browserDockHeight(m_canvas) : 0;
        setGeometry(QRect(pane.topLeft() + QPoint(left ? 0 : c.width() - sz.width(), top), QSize(sz.width(), c.height() - top)));
        raise();
        return;
    }
    if (m_anchor == Anchor::Browser) {
        setGeometry(QRect(pane.topLeft(), QSize(std::max(minimumWidth(), m_canvas->property("dockLeftInset").toInt()), browserDockHeight(m_canvas))));
        raise();
        return;
    }
    const int leftInset = m_canvas->property("dockLeftInset").toInt();
    c.setWidth(std::max(0, c.width() - leftInset - m_canvas->property("dockInset").toInt()));
    QPoint at;
    switch (m_anchor) {
    case Anchor::TopLeft: at = m_margin; break;
    case Anchor::TopRight: at = QPoint(c.width() - sz.width() - m_margin.x(), m_margin.y()); break;
    case Anchor::BottomCenter: at = QPoint((c.width() - sz.width()) / 2, c.height() - sz.height() - m_margin.y()); break;
    case Anchor::BottomLeft: at = QPoint(m_margin.x(), c.height() - sz.height() - m_margin.y()); break;
    case Anchor::BottomRight: at = QPoint(c.width() - sz.width() - m_margin.x(), c.height() - sz.height() - m_margin.y()); break;
    case Anchor::Right:
        // (kept inside the view: moved up as far as it must, never past its top)
        at = QPoint(c.width() - sz.width() - m_margin.x(),
                    std::max(8, std::min(m_margin.y(), c.height() - sz.height() - 8)));
        break;
    }
    setGeometry(QRect(pane.topLeft() + QPoint(leftInset, 0) + at, sz));
    raise();
}

void CanvasPanel::enterEvent(QEnterEvent* e)
{
    if (m_canvas && m_canvas->view())
        m_canvas->view()->hoverNone();
    QWidget::enterEvent(e);
}

bool CanvasPanel::eventFilter(QObject* o, QEvent* e)
{
    if (o == m_canvas && (e->type() == QEvent::Resize || e->type() == QEvent::Show ||
                          e->type() == QEvent::DynamicPropertyChange))
        reposition();
    return QWidget::eventFilter(o, e);
}

void CanvasPanel::paintBackground(QPainter& p)
{
    if (m_anchor == Anchor::Dock || m_anchor == Anchor::Browser) {
        // A pane of its own against the view's edge: the panels' colour, a line where it meets the view.
        p.fillRect(rect(), theme::pal().card);
        p.setPen(theme::pal().cardBorder);
        p.drawLine(0, 0, 0, height());
        p.drawLine(width() - 1, 0, width() - 1, height());
        p.drawLine(0, 0, width(), 0);
        return;
    }
    // The canvas's gradient where this panel sits, so it looks like part of the canvas.
    const QRect pane = m_canvas->activeRect();
    const double h = std::max(1, pane.height());
    const int offsetY = y() - pane.y();
    QLinearGradient g(0, -offsetY, 0, h - offsetY);
    g.setColorAt(0, theme::canvasAt(0));
    g.setColorAt(1, theme::canvasAt(1));
    if (QSettings().value("view/environment", "photo_booth").toString() == "solid")
        p.fillRect(rect(), theme::pal().canvasBottom);
    else
        p.fillRect(rect(), g);
    if (m_card) {
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(theme::pal().cardBorder);
        p.setBrush(theme::pal().card);
        p.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), 4, 4);
    }
}

void CanvasPanel::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    paintBackground(p);
}

// ---- ViewCube -------------------------------------------------------------------------------
//
// Fusion's ViewCube, drawn by the view over the model (see-through, no panel behind it):
// near-white faces with a faint bevel, grey edges and labels, a light-blue highlight on the
// face, edge or corner under the cursor, the world axes from the origin corner (hidden where the
// cube covers them), arrows to the neighbouring faces when a face is seen straight on, faded
// until the cursor comes near. Drag the grip in its corner to resize it.

namespace {

struct Face {
    QVector3D n, u, v;   // outward normal; label right, label up
    const char* label;
    const char* view;
};
const std::array<Face, 6> kFaces = {{
    {{0, 0, 1}, {1, 0, 0}, {0, 1, 0}, "TOP", "top"},
    {{0, 0, -1}, {1, 0, 0}, {0, -1, 0}, "BOTTOM", "bottom"},
    {{0, -1, 0}, {1, 0, 0}, {0, 0, 1}, "FRONT", "front"},
    {{0, 1, 0}, {-1, 0, 0}, {0, 0, 1}, "BACK", "back"},
    {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}, "RIGHT", "right"},
    {{-1, 0, 0}, {0, -1, 0}, {0, 0, 1}, "LEFT", "left"},
}};

constexpr int kHudId = 1;
constexpr int kMinSize = 90, kMaxSize = 360;
constexpr QPoint kMargin(10, 6);           // from the view's top right corner
constexpr double kIdleOpacity = 0.72;      // Fusion fades the cube until the cursor comes near

int faceWithNormal(const QVector3D& n)
{
    for (int i = 0; i < 6; ++i)
        if (QVector3D::dotProduct(kFaces[size_t(i)].n, n) > 0.99f)
            return i;
    return -1;
}

QPointF projectCube(const cc::render::Camera& cam, const QVector3D& v, QPointF c, double s)
{
    return {c.x() + s * QVector3D::dotProduct(v, cam.right()), c.y() - s * QVector3D::dotProduct(v, cam.up())};
}

// Whether a point (cube coordinates, the cube spanning -0.5..0.5) is hidden by the cube: the ray
// from it towards the viewer passes through the cube. Points on the visible surface are not.
bool hiddenByCube(const QVector3D& pt, const QVector3D& toViewer)
{
    const float half = 0.5f - 0.004f;
    float t0 = 1e-4f, t1 = 1e9f;
    for (int a = 0; a < 3; ++a) {
        const float o = pt[a], d = toViewer[a];
        if (std::abs(d) < 1e-7f) {
            if (o < -half || o > half)
                return false;
            continue;
        }
        float ta = (-half - o) / d, tb = (half - o) / d;
        if (ta > tb)
            std::swap(ta, tb);
        t0 = std::max(t0, ta);
        t1 = std::min(t1, tb);
        if (t0 > t1)
            return false;
    }
    return true;
}

} // namespace

ViewCube::ViewCube(cc::render::Viewport* canvas) : QObject(canvas), m_canvas(canvas), m_view(canvas->view())
{
    m_size = std::clamp(QSettings().value("view/cubeSize", 150).toInt(), kMinSize, kMaxSize);
    canvas->installEventFilter(this);
    m_view->addHudInput(this);
    // Follows the camera: before each frame, redrawn if the view turned (no extra frame).
    m_view->setBeforeFrame([this] {
        const auto& cam = m_canvas->camera();
        if (cam.forward() != m_lastForward || cam.up() != m_lastUp || placement() != m_rect)
            redraw(false);
    });
    redraw();
}

ViewCube::~ViewCube()
{
    if (m_view) {
        m_view->removeHudInput(this);
        m_view->setBeforeFrame({});
        m_view->setHud(kHudId, QImage(), QRect(), false);
    }
}

void ViewCube::refresh() { redraw(); }

bool ViewCube::eventFilter(QObject* o, QEvent* e)
{
    if (o == m_canvas && (e->type() == QEvent::Resize || e->type() == QEvent::Show))
        redraw();
    return QObject::eventFilter(o, e);
}

QRect ViewCube::placement() const
{
    const int w = (m_view ? m_view->width() : m_canvas->width()) - m_canvas->property("dockInset").toInt();
    return QRect(w - m_size - kMargin.x(), kMargin.y(), m_size, m_size);
}

double ViewCube::scale() const { return m_size * 0.36; }
QPointF ViewCube::centre() const { return {m_size / 2.0 + m_size * 0.02, m_size / 2.0 + m_size * 0.03}; }

int ViewCube::faceOn() const
{
    const auto& cam = m_canvas->camera();
    for (int i = 0; i < 6; ++i)
        if (-QVector3D::dotProduct(kFaces[size_t(i)].n, cam.forward()) > 0.999f)
            return i;
    return -1;
}

// Face-on: a small triangle beyond the middle of each edge, pointing at the face over it
// (k: 0 up the face's v, 1 along u, 2 down v, 3 against u).
QPolygonF ViewCube::arrowShape(int face, int k) const
{
    const auto& cam = m_canvas->camera();
    const Face& f = kFaces[size_t(face)];
    const QVector3D dir = k == 0 ? f.v : k == 1 ? f.u : k == 2 ? -f.v : -f.u;
    const QVector3D side = k % 2 == 0 ? f.u : f.v;
    const QPointF c = centre();
    const double s = scale();
    auto P = [&](float out, float across) { return projectCube(cam, f.n * 0.5f + dir * out + side * across, c, s); };
    return QPolygonF({P(0.82f, 0.f), P(0.62f, 0.16f), P(0.62f, -0.16f)});
}

void ViewCube::setCubeSize(int px)
{
    m_size = std::clamp(px, kMinSize, kMaxSize);
    redraw();
}

void ViewCube::redraw(bool request)
{
    if (!m_view)
        return;
    const auto& cam = m_canvas->camera();
    m_lastForward = cam.forward();
    m_lastUp = cam.up();
    m_rect = placement();
    const qreal dpr = m_view->devicePixelRatio();
    QImage img(QSize(int(std::ceil(m_size * dpr)), int(std::ceil(m_size * dpr))), QImage::Format_RGBA8888_Premultiplied);
    img.setDevicePixelRatio(dpr);
    img.fill(Qt::transparent);
    {
        QPainter p(&img);
        paint(p);
    }
    m_view->setHud(kHudId, img, m_rect, request);
}

void ViewCube::paint(QPainter& p)
{
    p.setRenderHint(QPainter::Antialiasing);
    p.setRenderHint(QPainter::TextAntialiasing);
    const bool active = m_inside || m_pressed || m_resizing;
    p.setOpacity(active ? 1.0 : kIdleOpacity);

    const auto& cam = m_canvas->camera();
    const QPointF c = centre();
    const double s = scale();
    // Fusion's shades, the same on its light and dark themes: near-white faces, mid-grey edges
    // and labels (the theme's cube tokens).
    const auto& tk = theme::tokens();
    const QColor faceTop = tk.cubeTop, faceBottom = tk.cubeBottom;
    const QColor edge = tk.cubeEdge, bevel = tk.cubeBevel, text = tk.cubeText;
    QColor hover = theme::pal().hoverFace;
    hover.setAlpha(170);

    std::vector<int> order;
    for (int i = 0; i < 6; ++i)
        if (QVector3D::dotProduct(kFaces[size_t(i)].n, cam.forward()) < -1e-4)
            order.push_back(i);
    std::sort(order.begin(), order.end(), [&](int a, int b) {
        return QVector3D::dotProduct(kFaces[size_t(a)].n, cam.forward()) > QVector3D::dotProduct(kFaces[size_t(b)].n, cam.forward());
    });
    for (int i : order) {
        const Face& f = kFaces[size_t(i)];
        auto P = [&](double a, double b) { return projectCube(cam, f.n * 0.5f + f.u * float(a) + f.v * float(b), c, s); };
        const QPolygonF quad({P(-0.5, 0.5), P(0.5, 0.5), P(0.5, -0.5), P(-0.5, -0.5)});
        const double facing = -QVector3D::dotProduct(f.n, cam.forward());
        // A little darker as the face turns away, as Fusion's lighting does.
        const int dim = int(14 * (1 - facing));
        const QRectF br = quad.boundingRect();
        QLinearGradient g(br.topLeft(), br.bottomLeft());
        g.setColorAt(0, faceTop.darker(100 + dim));
        g.setColorAt(1, faceBottom.darker(100 + dim));
        p.setPen(QPen(edge, 1.0));
        p.setBrush(g);
        p.drawPolygon(quad);
        // The bevel: an inset outline where the edges' and corners' click regions begin.
        const double in = 0.5 - 0.11;
        p.setPen(QPen(bevel, 0.8));
        p.setBrush(Qt::NoBrush);
        p.drawPolygon(QPolygonF({P(-in, in), P(in, in), P(in, -in), P(-in, -in)}));
        if (m_hover.face == i && m_hover.arrow < 0) {
            const int rx = m_hover.region % 3, ry = m_hover.region / 3;
            const double e = 0.32;
            const double a0 = rx == 0 ? -0.5 : rx == 1 ? -e : e, a1 = rx == 0 ? -e : rx == 1 ? e : 0.5;
            const double b1 = ry == 0 ? 0.5 : ry == 1 ? e : -e, b0 = ry == 0 ? e : ry == 1 ? -e : -0.5;
            p.setPen(Qt::NoPen);
            p.setBrush(hover);
            p.drawPolygon(QPolygonF({P(a0, b1), P(a1, b1), P(a1, b0), P(a0, b0)}));
        }
        if (facing > 0.2) {
            QTransform t;
            if (QTransform::quadToQuad(QPolygonF({QPointF(0, 0), QPointF(100, 0), QPointF(100, 100), QPointF(0, 100)}), quad, t)) {
                p.save();
                p.setTransform(t, true);
                QFont font(QStringLiteral("Segoe UI"));
                font.setPixelSize(19);
                font.setWeight(QFont::DemiBold);
                font.setLetterSpacing(QFont::PercentageSpacing, 104);
                p.setFont(font);
                p.setPen(text);
                p.drawText(QRectF(0, 0, 100, 100), Qt::AlignCenter, QString::fromLatin1(f.label));
                p.restore();
            }
        }
    }

    // The world axes from the origin corner (x red, y green, z blue), only where the cube does
    // not cover them.
    const QVector3D origin(-0.5f, -0.5f, -0.5f), toViewer = -cam.forward();
    const std::pair<QVector3D, QColor> axes[] = {{{1, 0, 0}, tk.axisX}, {{0, 1, 0}, tk.axisY}, {{0, 0, 1}, tk.axisZ}};
    const double axisWidth = std::max(1.6, m_size / 75.0);
    for (const auto& [a, col] : axes) {
        constexpr int kSteps = 48;
        constexpr float kLength = 1.32f;
        QPainterPath path;
        bool drawing = false;
        for (int k = 0; k <= kSteps; ++k) {
            const QVector3D pt = origin + a * (kLength * float(k) / kSteps);
            const bool visible = !hiddenByCube(pt, toViewer);
            const QPointF q = projectCube(cam, pt, c, s);
            if (visible && !drawing)
                path.moveTo(q);
            else if (visible)
                path.lineTo(q);
            drawing = visible;
        }
        p.setPen(QPen(col, axisWidth, Qt::SolidLine, Qt::FlatCap));
        p.setBrush(Qt::NoBrush);
        p.drawPath(path);
    }

    // Face-on: arrows to the neighbouring faces.
    if (const int on = faceOn(); on >= 0) {
        for (int k = 0; k < 4; ++k) {
            const bool hot = m_hover.arrow == k;
            p.setPen(QPen(edge, 0.8));
            p.setBrush(hot ? theme::pal().hoverFace : faceBottom);
            p.drawPolygon(arrowShape(on, k));
        }
    }

    // Home, at the top left.
    const int hs = std::max(14, int(m_size * 0.11));
    p.setOpacity(m_hover.home ? 1.0 : active ? 0.85 : kIdleOpacity * 0.8);
    theme::icon("home").paint(&p, QRect(int(m_size * 0.05), int(m_size * 0.05), hs, hs));

    // The resize grip, in the corner towards the canvas (bottom left), while the cursor is here.
    if (active) {
        p.setOpacity(m_hover.grip || m_resizing ? 1.0 : 0.6);
        p.setPen(QPen(tk.cubeGrip, 1.2, Qt::SolidLine, Qt::RoundCap));
        const double h = m_size;
        for (int k = 0; k < 3; ++k) {
            const double o = 4 + k * 3.5;
            p.drawLine(QPointF(3, h - 3 - o), QPointF(3 + o, h - 3));
        }
    }
}

bool ViewCube::hudContains(QPointF logical) const
{
    if (!m_rect.contains(logical.toPoint()))
        return false;
    // The empty corners of the square stay the model's, except the home button and the grip.
    const Hit h = hitAt(logical - m_rect.topLeft());
    return h.face >= 0 || h.home || h.grip || h.arrow >= 0 || m_pressed || m_resizing
           || QLineF(logical - m_rect.topLeft(), centre()).length() < scale() * 0.95;
}

ViewCube::Hit ViewCube::hitAt(QPointF pos) const
{
    Hit h;
    if (QRectF(0, m_size - 16, 16, 16).contains(pos)) {
        h.grip = true;
        return h;
    }
    const int hs = std::max(14, int(m_size * 0.11));
    if (QRectF(m_size * 0.05 - 3, m_size * 0.05 - 3, hs + 6, hs + 6).contains(pos)) {
        h.home = true;
        return h;
    }
    if (const int on = faceOn(); on >= 0)
        for (int k = 0; k < 4; ++k) {
            const QPolygonF a = arrowShape(on, k);
            const QPointF ac = (a[0] + a[1] + a[2]) / 3;
            if (QLineF(ac, pos).length() < std::max(8.0, scale() * 0.16)) {
                h.arrow = k;
                h.face = on;
                return h;
            }
        }
    const auto& cam = m_canvas->camera();
    const QPointF c = centre();
    const double s = scale();
    double best = 1e300;
    for (int i = 0; i < 6; ++i) {
        const Face& f = kFaces[size_t(i)];
        const double facing = -QVector3D::dotProduct(f.n, cam.forward());
        if (facing < 1e-4)
            continue;
        auto P = [&](double a, double b) { return projectCube(cam, f.n * 0.5f + f.u * float(a) + f.v * float(b), c, s); };
        const QPolygonF quad({P(-0.5, 0.5), P(0.5, 0.5), P(0.5, -0.5), P(-0.5, -0.5)});
        if (!quad.containsPoint(pos, Qt::OddEvenFill))
            continue;
        QTransform t;
        if (!QTransform::quadToQuad(quad, QPolygonF({QPointF(0, 0), QPointF(1, 0), QPointF(1, 1), QPointF(0, 1)}), t))
            continue;
        const QPointF uv = t.map(pos);   // 0..1 across (u), 0..1 down (v)
        auto band = [](double x) { return x < 0.18 ? 0 : x > 0.82 ? 2 : 1; };
        if (-facing < best) {
            best = -facing;
            h.face = i;
            h.region = band(uv.y()) * 3 + band(uv.x());
        }
    }
    return h;
}

void ViewCube::go(const Hit& h)
{
    if (h.home) {
        m_canvas->homeView();
        return;
    }
    if (h.face < 0)
        return;
    const Face& f = kFaces[size_t(h.face)];
    if (h.arrow >= 0) {
        const QVector3D dir = h.arrow == 0 ? f.v : h.arrow == 1 ? f.u : h.arrow == 2 ? -f.v : -f.u;
        if (const int next = faceWithNormal(dir); next >= 0)
            m_canvas->setView(QString::fromLatin1(kFaces[size_t(next)].view));
        return;
    }
    if (h.region == 4) {
        m_canvas->setView(QString::fromLatin1(f.view));
        return;
    }
    // An edge or a corner: the view from between the faces that meet there.
    const int rx = h.region % 3, ry = h.region / 3;
    QVector3D d = f.n;
    if (rx != 1)
        d += f.u * (rx == 0 ? -1.f : 1.f);
    if (ry != 1)
        d += f.v * (ry == 0 ? 1.f : -1.f);
    d.normalize();
    const float yaw = float(std::atan2(d.y(), d.x()) * 180 / 3.14159265358979);
    const float pitch = std::clamp(float(std::asin(std::clamp(d.z(), -1.f, 1.f)) * 180 / 3.14159265358979), -89.9f, 89.9f);
    m_canvas->setViewDirection(yaw, pitch);
}

void ViewCube::hudMove(QMouseEvent* e)
{
    const QPointF local = e->position() - m_rect.topLeft();
    if (m_resizing) {
        // Anchored top right: dragging the grip left or down grows the cube.
        const QPointF g = e->globalPosition() - m_press;
        setCubeSize(m_pressSize + int(std::lround((-g.x() + g.y()) / 2)));
        return;
    }
    if (m_pressed) {
        // Dragging the cube orbits the view.
        const QPointF d = e->position() - m_last;
        if ((e->position() - m_press).manhattanLength() > 3)
            m_dragged = true;
        if (m_dragged) {
            m_canvas->view()->stopFlight();
            m_canvas->camera().orbit(d * 2.0 * (m_view ? m_view->devicePixelRatio() : 1.0));
            m_canvas->view()->requestUpdate();
        }
        m_last = e->position();
        return;
    }
    const Hit h = hitAt(local);
    if (m_view)
        m_view->setCursor(h.grip ? Qt::SizeBDiagCursor : Qt::ArrowCursor);
    const bool entered = !m_inside;
    m_inside = true;
    if (entered || h.face != m_hover.face || h.region != m_hover.region || h.home != m_hover.home
        || h.arrow != m_hover.arrow || h.grip != m_hover.grip) {
        m_hover = h;
        redraw();
    }
}

void ViewCube::hudPress(QMouseEvent* e)
{
    if (e->button() != Qt::LeftButton)
        return;
    if (hitAt(e->position() - m_rect.topLeft()).grip) {
        m_resizing = true;
        m_press = e->globalPosition();
        m_pressSize = m_size;
        return;
    }
    m_pressed = true;
    m_dragged = false;
    m_press = m_last = e->position();
}

void ViewCube::hudRelease(QMouseEvent* e)
{
    if (m_resizing) {
        m_resizing = false;
        QSettings().setValue("view/cubeSize", m_size);
        redraw();
        return;
    }
    if (!m_pressed)
        return;
    m_pressed = false;
    if (!m_dragged)
        go(hitAt(e->position() - m_rect.topLeft()));
    redraw();
}

void ViewCube::hudLeave()
{
    m_inside = false;
    m_hover = Hit{};
    if (m_view)
        m_view->unsetCursor();
    redraw();
}

// ---- Navigation bar ------------------------------------------------------------------------

NavBar::NavBar(cc::render::Viewport* canvas, QMenu* display, QAction* layoutGrid, QAction* snapGrid)
    : CanvasPanel(canvas, Anchor::BottomCenter, QPoint(0, 8))
{
    setObjectName("navigation");
    setProperty("keybindScope", "panel/navigation");
    setProperty("keybindTitle", tr("Navigation"));
    auto* h = new QHBoxLayout(this);
    h->setContentsMargins(5, 3, 5, 3);
    h->setSpacing(1);
    auto add = [&](const QString& icon, const QString& tip, std::function<void()> run, QMenu* menu = nullptr) {
        auto* b = new QToolButton(this);
        b->setIcon(theme::icon(icon));
        b->setIconSize(QSize(20, 20));
        b->setFixedSize(menu ? QSize(34, 28) : QSize(28, 28));
        b->setToolTip(tip);
        b->setAutoRaise(true);
        if (menu) {
            b->setMenu(menu);
            b->setPopupMode(QToolButton::InstantPopup);
            b->setStyleSheet("QToolButton::menu-indicator { image: none; }");
            b->setText(QStringLiteral("▾"));
            b->setToolButtonStyle(Qt::ToolButtonIconOnly);
        }
        if (run)
            connect(b, &QToolButton::clicked, this, run);
        h->addWidget(b);
        return b;
    };
    auto sep = [&] {
        auto* line = new QWidget(this);
        line->setFixedSize(1, 20);
        line->setObjectName("navSeparator");
        line->setAttribute(Qt::WA_StyledBackground);
        h->addWidget(line);
    };
    using Nav = cc::render::ViewWindow::NavigationTool;
    auto navigation = [&](const char* icon, const QString& label, Nav mode) {
        auto* action = new QAction(theme::icon(icon), label, this);
        action->setObjectName("navigation_" + QString::fromLatin1(icon));
        action->setCheckable(true);
        action->setToolTip(tr("%1: drag with the left mouse button; Escape returns to selection").arg(label));
        auto* button = add(icon, label, nullptr);
        // Saved catalogues from the former hint-only buttons still resolve this widget.
        button->setObjectName("keybind:navigation:" + QString::fromLatin1(icon));
        button->setDefaultAction(action);
        connect(action, &QAction::triggered, this, [this, canvas, mode, label](bool on) {
            canvas->view()->setNavigationTool(on ? mode : Nav::Select);
            emit hint(on ? tr("%1: left-drag in the view. Escape to select.").arg(label) : tr("Select"));
        });
        connect(canvas->view(), &cc::render::ViewWindow::navigationToolChanged, action, [canvas, action, mode] {
            action->setChecked(canvas->view()->navigationTool() == mode);
        });
    };
    navigation("orbit", tr("Orbit"), Nav::Orbit);
    add("lookat", tr("Look At"), [this] { emit lookAt(); });
    navigation("pan", tr("Pan"), Nav::Pan);
    navigation("zoom", tr("Zoom"), Nav::Zoom);
    add("fit", tr("Fit (F6)"), [canvas] { canvas->fitAll(); });
    sep();
    add("display", tr("Display Settings"), nullptr, display);
    auto* gridMenu = new QMenu(this);
    gridMenu->setObjectName("nav:grid");
    gridMenu->addAction(layoutGrid);
    gridMenu->addAction(snapGrid);
    add("grid", tr("Grid and Snaps"), nullptr, gridMenu);
    auto* vpMenu = new QMenu(this);
    vpMenu->setObjectName("nav:viewports");
    auto* single = vpMenu->addAction(tr("Single View"));
    auto* multiple = vpMenu->addAction(tr("Multiple Views"));
    single->setObjectName("single_view");
    multiple->setObjectName("multiple_views");
    single->setCheckable(true);
    multiple->setCheckable(true);
    single->setChecked(true);
    connect(single, &QAction::triggered, this, [canvas] { canvas->setMultipleViews(false); });
    connect(multiple, &QAction::triggered, this, [canvas] { canvas->setMultipleViews(true); });
    connect(canvas, &cc::render::Viewport::viewLayoutChanged, this, [canvas, single, multiple] {
        single->setChecked(!canvas->multipleViews());
        multiple->setChecked(canvas->multipleViews());
        QSettings().setValue("view/multiple", canvas->multipleViews());
    });
    auto* activate = vpMenu->addMenu(tr("Activate View"));
    for (int i = 0; i < 4; ++i) {
        auto* action = activate->addAction(tr("View %1").arg(i + 1));
        action->setObjectName("activate_view_" + QString::number(i + 1));
        action->setEnabled(false);
        connect(action, &QAction::triggered, this, [canvas, i] { canvas->activatePane(i); });
        connect(canvas, &cc::render::Viewport::viewLayoutChanged, action, [canvas, action] { action->setEnabled(canvas->multipleViews()); });
    }
    add("viewports", tr("Viewports"), nullptr, vpMenu);
    if (QSettings().value("view/multiple", false).toBool())
        QTimer::singleShot(0, canvas, [canvas] { canvas->setMultipleViews(true); });
    adjustSize();
}

// ---- Sketch palette -------------------------------------------------------------------------

SketchPalette::SketchPalette(cc::render::Viewport* canvas) : CanvasPanel(canvas, Anchor::Right, QPoint(14, 150))
{
    setObjectName("sketch_palette");
    setProperty("keybindScope", "panel/sketch_palette");
    setProperty("keybindTitle", tr("Sketch palette"));
    setFixedWidth(230);
    auto* v = new QVBoxLayout(this);
    v->setContentsMargins(10, 8, 10, 10);
    v->setSpacing(4);
    auto* title = new QLabel(tr("SKETCH PALETTE"), this);
    title->setObjectName("panelTitle");
    v->addWidget(title);
    auto* options = new QLabel(QStringLiteral("▾  ") + tr("Options"), this);
    options->setObjectName("panelSection");
    v->addWidget(options);
    auto row = [&](const QString& label, QWidget* control) {
        control->setProperty("keybindLabel", label);
        auto* h = new QHBoxLayout;
        h->setContentsMargins(14, 0, 0, 0);
        auto* l = new QLabel(label, this);
        h->addWidget(l, 1);
        h->addWidget(control);
        v->addLayout(h);
    };
    auto* line = new QToolButton(this);
    line->setIcon(theme::icon("construction"));
    line->setIconSize(QSize(20, 20));
    line->setToolTip(tr("Construction (X)"));
    connect(line, &QToolButton::clicked, this, &SketchPalette::construction);
    m_lineType = line;
    auto* mid = new QToolButton(this);
    m_midType = mid;
    mid->setIcon(theme::icon("midline"));
    mid->setIconSize(QSize(20, 20));
    mid->setToolTip(tr("Midline (M)"));
    connect(mid, &QToolButton::clicked, this, &SketchPalette::centerline);
    auto* types = new QWidget(this);
    auto* th = new QHBoxLayout(types);
    th->setContentsMargins(0, 0, 0, 0);
    th->setSpacing(2);
    th->addWidget(line);
    th->addWidget(mid);
    row(tr("Linetype"), types);
    auto* look = new QToolButton(this);
    look->setIcon(theme::icon("lookat"));
    look->setIconSize(QSize(20, 20));
    look->setToolTip(tr("Look At"));
    connect(look, &QToolButton::clicked, this, &SketchPalette::lookAt);
    row(tr("Look At"), look);
    auto check = [&](const QString& label, bool on, bool enabled) {
        auto* c = new QCheckBox(this);
        c->setObjectName("sketch_palette:" + KeyBindings::slug(label));
        c->setChecked(on);
        c->setEnabled(enabled);
        row(label, c);
        return c;
    };
    m_grid = check(tr("Sketch Grid"), true, true);
    m_snap = check(tr("Snap"), true, true);
    check(tr("Slice"), false, false);
    m_prof = check(tr("Show Profile"), true, true);
    m_points = check(tr("Show Points"), true, true);
    m_dims = check(tr("Show Dimensions"), true, true);
    m_cons = check(tr("Show Constraints"), true, true);
    m_proj = check(tr("Show Projected Geometries"), true, true);
    check(tr("3D Sketch"), false, false);
    for (QCheckBox* c : {m_points, m_dims, m_cons, m_proj, m_prof, m_grid, m_snap})
        connect(c, &QCheckBox::toggled, this, [this] {
            emit displayChanged(m_points->isChecked(), m_dims->isChecked(), m_cons->isChecked(), m_proj->isChecked(),
                                m_prof->isChecked(), m_grid->isChecked(), m_snap->isChecked());
        });
    v->addSpacing(8);
    auto* finish = new QPushButton(tr("Finish Sketch"), this);
    finish->setObjectName("finishButton");
    connect(finish, &QPushButton::clicked, this, &SketchPalette::finish);
    v->addWidget(finish);
    adjustSize();
}

void SketchPalette::setValues(bool points, bool dimensions, bool constraints, bool projected, bool profiles, bool grid,
                              bool snap)
{
    const QSignalBlocker b1(m_points), b2(m_dims), b3(m_cons), b4(m_proj), b5(m_prof), b6(m_grid), b7(m_snap);
    m_snap->setChecked(snap);
    m_prof->setChecked(profiles);
    m_grid->setChecked(grid);
    m_points->setChecked(points);
    m_dims->setChecked(dimensions);
    m_cons->setChecked(constraints);
    m_proj->setChecked(projected);
}

// ---- Prompt line ----------------------------------------------------------------------------

ProgressBoard::ProgressBoard(cc::render::Viewport* canvas) : CanvasPanel(canvas, Anchor::BottomRight, QPoint(14, 56))
{
    setObjectName("progress:board");
    setFixedWidth(320);
    auto* v = new QVBoxLayout(this);
    v->setContentsMargins(12, 10, 12, 10);
    v->setSpacing(6);
    m_rows = v;
    m_text = new QLabel(this);
    m_text->setObjectName("progress:rows");
    m_text->hide();
    m_timer = new QTimer(this);
    m_timer->setInterval(120);
    connect(m_timer, &QTimer::timeout, this, &ProgressBoard::refresh);
    m_timer->start();   // (cheap: a snapshot under a lock, and nothing redrawn unless it changed)
    hide();
}

void ProgressBoard::flag(const QString& key, const QString& text, bool warning)
{
    if (warning)
        m_warnings.insert(key);
    else
        m_warnings.erase(key);
    for (auto& [k, t] : m_flags)
        if (k == key) {
            t = text;
            refresh();
            return;
        }
    m_flags.emplace_back(key, text);
    if (m_flags.size() > 6)
        m_flags.erase(m_flags.begin());
    refresh();
}

void ProgressBoard::unflag(const QString& key)
{
    std::erase_if(m_flags, [&](const auto& f) { return f.first == key; });
    m_warnings.erase(key);
    refresh();
}

QStringList ProgressBoard::flagged() const
{
    QStringList out;
    for (const auto& [k, t] : m_flags)
        out << t;
    return out;
}

void ProgressBoard::refresh()
{
    // Only what's taken a moment: a rebuild that's done in a blink never shows.
    std::vector<cc::doc::ProgressState> tasks;
    for (const cc::doc::ProgressState& t : cc::doc::ProgressTask::snapshot())
        if (t.seconds > 0.25)
            tasks.push_back(t);
    // A card a job (SolidWorks' / Fusion's progress, with more said): what it is, the step it's on (its kind, its name, n of
    // m), how long so far, how long on this step once that's a while, and the slowest step so far: what's actually computing.
    const auto clock = [](double sec) {
        const int s = int(sec);
        return s < 60 ? QStringLiteral("%1 s").arg(s) : QStringLiteral("%1:%2").arg(s / 60).arg(s % 60, 2, 10, QLatin1Char('0'));
    };
    const auto notesOf = [&](const cc::doc::ProgressState& t) {
        QStringList notes;
        if (t.stepSeconds >= 3 && !t.detail.empty())
            notes << tr("%1 on this step").arg(clock(t.stepSeconds));
        if (t.slowestSeconds >= 3 && !t.slowest.empty())
            notes << tr("slowest so far: %1 (%2)").arg(QString::fromStdString(t.slowest), clock(t.slowestSeconds));
        return notes.join(QStringLiteral(" \u00b7 "));
    };
    const auto lineOf = [](const cc::doc::ProgressState& t) {   // (for scripts: as it always read)
        QString line = QString::fromStdString(t.label);
        if (!t.detail.empty())
            line += QStringLiteral(": ") + QString::fromStdString(t.detail);
        return line + QStringLiteral("  (%1 s)").arg(int(t.seconds));
    };
    const auto stopShown = [](const cc::doc::ProgressState& t) { return t.stoppable && t.stepSeconds >= 2; };
    // What the cards are made of; the clocks and notes alone changing (every second) are set in place, the cards kept: made
    // again each second, a Stop pressed could be gone by its release, and the hover with it.
    QString sig;
    for (const auto& t : tasks)
        sig += QStringLiteral("%1|%2|%3|%4|%5|%6|%7|%8|%9\n")
                   .arg(t.id)
                   .arg(QString::fromStdString(t.label), QString::fromStdString(t.detail), QString::fromStdString(t.kind))
                   .arg(t.done)
                   .arg(t.total)
                   .arg(QString(stopShown(t) ? "s" : "") + (t.stopping ? "#" : ""))
                   .arg(notesOf(t).isEmpty() ? 0 : 1)
                   .arg(QString::fromStdString(t.slowest));
    for (const auto& [k, t] : m_flags)
        sig += k + t + (m_warnings.count(k) ? "!" : "") + "\n";
    QStringList text;   // (for scripts)
    for (const auto& t : tasks)
        text << lineOf(t);
    for (const auto& [k, t] : m_flags)
        text << t;
    if (sig == m_shown) {
        for (size_t i = 0; i < tasks.size() && i < m_clocks.size(); ++i) {
            if (m_clocks[i])
                m_clocks[i]->setText(clock(tasks[i].seconds));
            if (i < m_notes.size() && m_notes[i])
                m_notes[i]->setText(notesOf(tasks[i]));
        }
        m_text->setText(text.join('\n'));
        return;
    }
    // (Not made again under a button held down on it: its release would find nothing, the click lost.)
    if ((QApplication::mouseButtons() & Qt::LeftButton) && rect().contains(mapFromGlobal(QCursor::pos())))
        return;
    m_shown = sig;
    m_clocks.clear();
    m_notes.clear();
    while (QLayoutItem* it = m_rows->takeAt(0)) {
        if (QWidget* w = it->widget())
            w->deleteLater();
        delete it;
    }
    if (tasks.empty() && m_flags.empty()) {
        m_text->clear();
        hide();
        return;
    }
    const auto& pal = theme::pal();
    const auto kindName = [](const std::string& k) {
        QString q = QString::fromStdString(k).replace('_', ' ');
        if (!q.isEmpty())
            q[0] = q[0].toUpper();
        return q;
    };
    const auto small = [this](const QString& t, const QColor& c, int px, bool bold = false) {
        auto* l = new QLabel(t, this);
        QFont f = l->font();
        f.setPixelSize(px);
        f.setBold(bold);
        l->setFont(f);
        l->setStyleSheet(QStringLiteral("color: %1;").arg(c.name()));
        return l;
    };
    for (size_t ti = 0; ti < tasks.size(); ++ti) {
        const auto& t = tasks[ti];
        auto* row = new QWidget(this);
        row->setObjectName(QStringLiteral("progress:task_%1").arg(ti));
        auto* v = new QVBoxLayout(row);
        v->setContentsMargins(0, ti ? 6 : 0, 0, 0);
        v->setSpacing(3);
        if (ti) {
            auto* sep = new QFrame(row);
            sep->setFixedHeight(1);
            sep->setStyleSheet(QStringLiteral("background: %1;").arg(pal.separator.name()));
            v->addWidget(sep);
        }
        auto* top = new QHBoxLayout;
        top->setSpacing(6);
        top->addWidget(small(QString::fromStdString(t.label), pal.text, 12, true), 1);
        m_clocks.push_back(small(clock(t.seconds), pal.textDim, 11));
        top->addWidget(m_clocks.back(), 0, Qt::AlignRight);
        if (stopShown(t)) {
            // Kill the step it's on (a feature that's run away): it's left out with an error, the rest goes on, CleanCAD too.
            auto* stop = new QToolButton(row);
            stop->setObjectName(QStringLiteral("progress:stop_%1").arg(ti));
            stop->setAutoRaise(true);
            stop->setText(t.stopping ? tr("Stopping…") : tr("Stop"));
            stop->setEnabled(!t.stopping);
            stop->setToolTip(tr("Stop the step it's on: that feature is left out with an error (change it to try again); "
                                "the rest of the rebuild goes on"));
            // (On the press: a step ending meanwhile makes the cards again, so a button pressed may be gone by the release.)
            connect(stop, &QToolButton::pressed, this, [this, id = t.id] {
                cc::doc::ProgressTask::requestStop(id);
                refresh();
            });
            top->addWidget(stop, 0, Qt::AlignRight);
        }
        v->addLayout(top);
        if (!t.detail.empty()) {
            auto* step = new QHBoxLayout;
            step->setSpacing(6);
            QString what = QString::fromStdString(t.detail);
            if (!t.kind.empty() && t.kind != t.detail)
                what = kindName(t.kind) + QStringLiteral(" \u00b7 ") + what;
            auto* wl = small(what, pal.text, 11);
            wl->setTextFormat(Qt::PlainText);
            wl->setMinimumWidth(0);
            wl->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
            step->addWidget(wl, 1);
            if (t.total > 0)
                step->addWidget(small(QStringLiteral("%1 / %2").arg(std::min(t.done + 1, t.total)).arg(t.total), pal.textDim, 11), 0,
                                Qt::AlignRight);
            v->addLayout(step);
        }
        auto* bar = new QProgressBar(row);
        bar->setTextVisible(false);
        bar->setFixedHeight(4);
        bar->setStyleSheet(QStringLiteral("QProgressBar { background: %1; border: none; border-radius: 2px; }"
                                          "QProgressBar::chunk { background: %2; border-radius: 2px; }")
                               .arg(pal.separator.name(), pal.accent.name()));
        if (t.total > 0) {
            bar->setRange(0, t.total);
            bar->setValue(std::min(t.done, t.total));
        } else {
            bar->setRange(0, 0);   // (no telling: it moves)
        }
        v->addWidget(bar);
        QLabel* n = nullptr;
        if (const QString notes = notesOf(t); !notes.isEmpty()) {
            n = small(notes, pal.caption, 10);
            n->setWordWrap(true);
            v->addWidget(n);
        }
        m_notes.push_back(n);
        m_rows->addWidget(row);
        row->show();   // (now: added to a board already shown, it'd show later, after the board took its size without it: an empty strip)
    }
    for (size_t i = 0; i < m_flags.size(); ++i) {
        const auto& [key, msg] = m_flags[i];
        auto* row = new QWidget(this);
        auto* h = new QHBoxLayout(row);
        h->setContentsMargins(0, 0, 0, 0);
        h->setSpacing(4);
        const bool warning = m_warnings.count(key) > 0;
        auto* mark = new QLabel(QStringLiteral("\u25cf"), row);
        mark->setStyleSheet(QStringLiteral("color: %1;").arg((warning ? theme::pal().warning : theme::pal().danger).name()));
        h->addWidget(mark, 0, Qt::AlignTop);
        auto* l = new QLabel(msg, row);
        l->setWordWrap(true);
        // Its font set here, not by a style sheet (applied later: the wrapped height would be worked out with another font and
        // cut off), and its width fixed, so its height is known now.
        QFont small = l->font();
        small.setPixelSize(11);
        l->setFont(small);
        l->setStyleSheet(QStringLiteral("color: %1;").arg(pal.text.name()));
        const int textWidth = warning ? 160 : 222;   // (a warning's Disregard beside it)
        l->setFixedWidth(textWidth);
        l->setMinimumHeight(l->heightForWidth(textWidth));
        l->setCursor(Qt::PointingHandCursor);
        l->installEventFilter(this);
        l->setProperty("flagKey", key);
        l->setObjectName(QStringLiteral("progress:flag_%1").arg(i));   // (a click opens what it's about)
        h->addWidget(l, 1);
        if (warning) {
            // A warning: set aside in the design (the timeline's Disregard Warning), not only off the board.
            auto* dis = new QToolButton(row);
            dis->setText(tr("Disregard"));
            dis->setAutoRaise(true);
            dis->setToolTip(tr("Disregard this warning: the feature shows as built fine until a different warning comes up"));
            dis->setObjectName(QStringLiteral("progress:disregard_%1").arg(i));
            connect(dis, &QToolButton::clicked, this, [this, k = key] {
                QTimer::singleShot(0, this, [this, k] { emit disregardClicked(k); });   // (its row is rebuilt)
            });
            h->addWidget(dis, 0, Qt::AlignTop);
        }
        auto* x = new QToolButton(row);
        x->setText(QStringLiteral("\u00d7"));
        x->setAutoRaise(true);
        x->setObjectName(QStringLiteral("progress:dismiss_%1").arg(i));
        connect(x, &QToolButton::clicked, this, [this, k = key] {
            unflag(k);
            emit dismissed(k);
        });
        h->addWidget(x, 0, Qt::AlignTop);
        m_rows->addWidget(row);
        row->show();   // (now: added to a board already shown, it'd show later, after the board took its size without it: an empty strip)
    }
    m_text->setText(text.join('\n'));
    adjustSize();
    reposition();
    show();
    raise();
}

bool ProgressBoard::eventFilter(QObject* o, QEvent* e)
{
    if (e->type() == QEvent::MouseButtonRelease && o->property("flagKey").isValid())
        emit flagClicked(o->property("flagKey").toString());
    return CanvasPanel::eventFilter(o, e);
}

QuickMeasure::QuickMeasure(cc::render::Viewport* canvas) : CanvasPanel(canvas, Anchor::BottomRight, QPoint(14, 10))
{
    auto* h = new QHBoxLayout(this);
    h->setContentsMargins(10, 4, 10, 4);
    m_label = new QLabel(this);
    m_label->setObjectName("measure:quick");
    m_label->setTextFormat(Qt::RichText);
    h->addWidget(m_label);
    hide();
}

void QuickMeasure::setText(const QString& text)
{
    m_label->setText(text);
    if (text.isEmpty()) {
        hide();
        return;
    }
    adjustSize();
    reposition();
    QWidget::show();
    raise();
}

PromptLine::PromptLine(cc::render::Viewport* canvas) : CanvasPanel(canvas, Anchor::BottomLeft, QPoint(14, 10))
{
    auto* h = new QHBoxLayout(this);
    h->setContentsMargins(10, 4, 10, 4);
    m_label = new QLabel(this);
    m_label->setObjectName("prompt:text");   // (scripts: cc.app.widget_text("prompt:text"), what the status line says)
    h->addWidget(m_label);
    m_hide.setSingleShot(true);
    connect(&m_hide, &QTimer::timeout, this, &QWidget::hide);
    hide();
}

void PromptLine::show(const QString& message, int ms)
{
    if (message.isEmpty()) {
        hide();
        return;
    }
    m_label->setText(message);
    adjustSize();
    reposition();
    QWidget::show();
    raise();
    m_hide.start(std::max(1500, ms));
}

} // namespace cc::ui

namespace cc::ui {

void SketchPalette::setLinetypeActions(QAction* construction, QAction* midline)
{
    const std::pair<QToolButton*, QAction*> pairs[] = {{m_lineType, construction}, {m_midType, midline}};
    for (const auto& [button, action] : pairs) {
        if (!button || !action)
            continue;
        auto tip = [b = button, a = action] {
            const QString key = a->shortcut().toString(QKeySequence::NativeText);
            b->setToolTip(key.isEmpty() ? a->text() : QStringLiteral("%1 (%2)").arg(a->text(), key));
        };
        tip();
        connect(action, &QAction::changed, button, tip);
        button->setContextMenuPolicy(Qt::CustomContextMenu);
        connect(button, &QToolButton::customContextMenuRequested, this, [this, b = button, a = action](const QPoint& p) {
            QMenu menu;
            menu.addAction(tr("Change Keyboard Shortcut..."), this, [this, a] { shortcuts::edit(a, window()); });
            menu.exec(b->mapToGlobal(p));
        });
    }
}

} // namespace cc::ui

namespace cc::ui {

// Command properties appear below the browser or at the right edge. At the top are the command's icon,
// name and actions. Below are its fields in groups (the Advanced
// options in one of their own, folded), scrolled when they're more than fits. A field that takes picks is a box listing
// them, a row each with an x that takes it out; the box taking the clicks is framed in the accent.
CommandPanel::CommandPanel(cc::render::Viewport* canvas, const QString& title) : CanvasPanel(canvas, Anchor::Dock, QPoint(0, 0), false)
{
    QString scope = title.toLower();
    scope.replace(QRegularExpression("[^a-z0-9]+"), "_");
    while (scope.endsWith('_')) scope.chop(1);
    setProperty("keybindScope", "tool/" + scope);
    setProperty("keybindTitle", title);
    setFixedWidth(280);
    setAttribute(Qt::WA_StyledBackground, false);
    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(1, 0, 0, 0);   // (the line along its left edge)
    outer->setSpacing(0);
    // The heading.
    auto* head = new QWidget(this);
    head->setObjectName("command:header");
    head->setProperty("pmHeader", true);
    head->setAttribute(Qt::WA_StyledBackground);
    auto* hv = new QVBoxLayout(head);
    hv->setContentsMargins(10, 8, 10, 8);
    hv->setSpacing(6);
    auto* titleRow = new QHBoxLayout;
    titleRow->setSpacing(8);
    m_icon = new QLabel(head);
    m_icon->setFixedSize(24, 24);
    // Its command's icon, as on the ribbon (found by its name).
    QIcon icon;
    if (QWidget* w = canvas->window())
        for (QAction* a : w->findChildren<QAction*>())
            if (!a->icon().isNull() && a->text().remove(QLatin1Char('&')).compare(title, Qt::CaseInsensitive) == 0) {
                icon = a->icon();
                break;
            }
    if (!icon.isNull())
        m_icon->setPixmap(icon.pixmap(QSize(24, 24), devicePixelRatioF()));
    else
        m_icon->hide();
    titleRow->addWidget(m_icon);
    m_title = new QLabel(title, head);
    m_title->setObjectName("panelTitle");
    titleRow->addWidget(m_title, 1);
    hv->addLayout(titleRow);
    auto* buttons = new QHBoxLayout;
    buttons->setSpacing(8);
    m_ok = new QPushButton(tr("OK"), head);
    m_ok->setObjectName("command:ok");
    m_ok->setProperty("pmTop", "ok");
    m_ok->setToolTip(tr("OK (Enter)"));
    m_cancel = new QPushButton(tr("Cancel"), head);
    m_cancel->setObjectName("command:cancel");
    m_cancel->setProperty("pmTop", "cancel");
    m_cancel->setToolTip(tr("Cancel (Esc)"));
    for (QPushButton* b : {m_ok, m_cancel}) {
        b->setFixedSize(80, 28);
        b->setCursor(Qt::PointingHandCursor);
        b->setFocusPolicy(Qt::NoFocus);
        b->hide();
        buttons->addWidget(b);
    }
    connect(m_ok, &QPushButton::clicked, this, &CommandPanel::accepted);
    connect(m_cancel, &QPushButton::clicked, this, &CommandPanel::cancelled);
    buttons->addStretch(1);
    hv->addLayout(buttons);
    outer->addWidget(head);
    // The groups, scrolled.
    m_scroll = new QScrollArea(this);
    m_scroll->setObjectName("command:scroll");
    m_scroll->setProperty("pmScroll", true);
    m_scroll->viewport()->setProperty("pmScroll", true);
    m_scroll->setFrameShape(QFrame::NoFrame);
    m_scroll->setWidgetResizable(true);
    m_scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto* content = new QWidget(m_scroll);
    content->setObjectName("command:content");
    content->setProperty("pmScroll", true);
    m_groups = new QVBoxLayout(content);
    m_groups->setContentsMargins(8, 8, 8, 10);
    m_groups->setSpacing(8);
    m_groups->addStretch(1);
    m_scroll->setWidget(content);
    outer->addWidget(m_scroll, 1);
    addGroup(QString());
    m_rows = m_target;
    setFocusPolicy(Qt::StrongFocus);
    applyStyle();
}

QSize CommandPanel::sizeHint() const
{
    // The view's height whatever's in it (adjustSize() keeps it docked).
    return QSize(width() > 0 ? width() : 300, m_canvas ? m_canvas->activeRect().height() : QWidget::sizeHint().height());
}

void CommandPanel::applyStyle()
{
    const auto& pal = theme::pal();
    const bool dk = theme::dark();
    const QColor group = dk ? theme::mixed(pal.card, pal.field, 0.35) : theme::mixed(pal.card, pal.field, 0.55);
    const QColor head = pal.toolbar;
    const QColor active = theme::mixed(pal.field, pal.accent, dk ? 0.22 : 0.10);
    const QColor hover = theme::mixed(pal.field, pal.accent, dk ? 0.14 : 0.06);
    setStyleSheet(QStringLiteral(
        "QWidget[pmHeader=\"true\"] { background: %1; border-top: 2px solid %5; border-bottom: 1px solid %2; }"
        "QLabel#panelTitle { font-size: 14px; font-weight: 600; color: %3; letter-spacing: 0px; }"
        "QPushButton[pmTop] { font-size: 12px; font-weight: 600; border-radius: 4px; padding: 0px; }"
        "QPushButton[pmTop=\"ok\"] { color: @onOk; background: @ok; border: none; }"
        "QPushButton[pmTop=\"ok\"]:hover { background: @hoverOk; }"
        "QPushButton[pmTop=\"ok\"]:disabled { color: %9; background: %2; }"
        "QPushButton[pmTop=\"cancel\"] { color: %3; background: %4; border: 1px solid %10; }"
        "QPushButton[pmTop=\"cancel\"]:hover { border-color: %5; background: %6; }"
        "QScrollArea[pmScroll=\"true\"], QWidget[pmScroll=\"true\"] { background: %7; }"
        "QFrame[pmGroup=\"true\"] { background: %8; border: none; border-bottom: 1px solid %2; border-radius: 0; }"
        "QToolButton[pmSection=\"true\"] { border: none; background: transparent; padding: 2px 0px; font-weight: 600; color: %3; }"
        "QLabel { color: %3; background: transparent; }"
        "QLabel[pmCaption=\"true\"] { color: %9; font-size: 12px; font-weight: 600; }"
        // (Every control one height, SolidCraft's card: 26 px with its frame.)
        "QLineEdit, QSpinBox, QComboBox { background: %4; border: 1px solid %10; border-radius: 3px; padding: 2px 6px; min-height: 20px; color: %3; }"
        "QLineEdit:focus, QSpinBox:focus, QComboBox:focus { border-color: %5; }"
        "QFrame[pmBox=\"true\"] { background: %4; border: 1px solid %10; border-radius: 3px; }"
        "QFrame[pmBox=\"true\"][pmActive=\"true\"] { background: %11; border: 1px solid %5; }"
        "QPushButton[pmBoxHead=\"true\"] { border: none; background: transparent; text-align: left; padding: 4px 6px; color: %9; font-size: 11px; }"
        "QPushButton[pmBoxHead=\"true\"][pmChip=\"true\"] { padding: 3px 8px; font-size: 12px; color: %3; }"
        "QPushButton[pmBoxHead=\"true\"][pmChip=\"true\"][filled=\"false\"] { color: %9; }"
        "QWidget[pmItem=\"true\"] { background: transparent; border-radius: 2px; }"
        "QWidget[pmItem=\"true\"]:hover { background: %12; }"
        "QWidget[pmItem=\"true\"] QLabel { font-size: 11px; }"
        "QToolButton[pmRemove=\"true\"] { border: none; background: transparent; color: %9; font-size: 13px; }"
        "QToolButton[pmRemove=\"true\"]:hover { color: @cancel; }"
        "QPushButton[pmButton=\"true\"] { padding: 4px 8px; min-height: 16px; border-radius: 3px; background: %4; color: %3; border: 1px solid %10; }"
        "QPushButton[pmButton=\"true\"]:hover { border-color: %5; background: %6; }"
        "QPushButton[pmButton=\"true\"]:disabled { color: %9; }"
        "QTreeWidget { background: %4; border: 1px solid %10; border-radius: 3px; color: %3; }"
        "QHeaderView::section { background: %8; color: %9; border: none; border-bottom: 1px solid %10; padding: 3px 6px; font-size: 11px; }")
                      .arg(head.name(), pal.cardBorder.name(), pal.text.name(), pal.field.name(), pal.accent.name(),
                           theme::mixed(pal.field, pal.accent, 0.12).name(), pal.card.name(), group.name(), pal.textDim.name(),
                           pal.fieldBorder.name(), active.name())
                      .arg(hover.name())
                      .replace(QStringLiteral("@onOk"), pal.onSuccess.name())
                      .replace(QStringLiteral("@ok"), pal.success.name())
                      .replace(QStringLiteral("@hoverOk"), pal.success.darker(115).name())
                      .replace(QStringLiteral("@cancel"), pal.danger.name()));
}

QWidget* CommandPanel::addGroup(const QString& title)
{
    auto* g = new QFrame(this);
    g->setProperty("pmGroup", true);
    auto* v = new QVBoxLayout(g);
    v->setContentsMargins(9, 9, 9, 9);   // (SolidCraft's card: a 9 px inset, rows 5 apart)
    v->setSpacing(5);
    if (!title.isEmpty()) {
        auto* t = new QLabel(title, g);
        t->setStyleSheet(QStringLiteral("font-weight: 600;"));
        v->addWidget(t);
    }
    m_groups->insertWidget(m_groups->count() - 1, g);   // (before the stretch)
    m_target = v;
    return g;
}

bool CommandPanel::eventFilter(QObject* o, QEvent* e)
{
    // A click anywhere in a selection box (not on an x) makes it the one taking picks.
    if (e->type() == QEvent::MouseButtonPress && o->property("pmField").isValid() && !o->inherits("QToolButton")) {
        const int field = o->property("pmField").toInt();
        if (field >= 0 && field < int(m_fields.size()) && field != m_active) {
            setActive(field);
            emit activated(field);
        }
    }
    // A compact field's rows came or went: its fold-out (scrolled past six and a half) takes their height.
    if (e->type() == QEvent::LayoutRequest && o->property("pmField").isValid())
        if (auto it = m_compact.find(o->property("pmField").toInt()); it != m_compact.end() && it->second.rows->widget() == o) {
            it->second.rows->updateGeometry();
            if (it->second.rows->isVisible())
                QTimer::singleShot(0, this, [this] { relayout(); });
        }
    return CanvasPanel::eventFilter(o, e);
}

void CommandPanel::beginGroup(const QString& title)
{
    m_pendingBox = nullptr;
    m_section = nullptr;
    addGroup(title);
}

QLabel* CommandPanel::addNote(const QString& text)
{
    m_pendingBox = nullptr;
    auto* l = new QLabel(text, this);
    l->setWordWrap(true);
    l->setProperty("pmCaption", true);
    m_target->addWidget(l);
    return l;
}

QWidget* CommandPanel::addWidgets(const QList<QWidget*>& widgets)
{
    m_pendingBox = nullptr;
    auto* row = new QWidget(this);
    auto* h = new QHBoxLayout(row);
    h->setContentsMargins(0, 0, 0, 0);
    h->setSpacing(6);
    for (QWidget* w : widgets) {
        w->setParent(row);
        h->addWidget(w);
    }
    m_target->addWidget(row);
    return row;
}

void CommandPanel::makeMainGroup()
{
    if (!m_target || m_target == m_rows)
        return;
    if (m_rows && m_rows->count() == 0)
        if (QWidget* g = m_rows->parentWidget())
            g->hide();
    m_rows = m_target;
}

void CommandPanel::showRow(QWidget* row, bool shown)
{
    if (!row || row->isHidden() == !shown)
        return;
    row->setVisible(shown);
    relayout();
}

QPushButton* CommandPanel::makeButton(const QString& text)
{
    auto* b = new QPushButton(text, this);
    b->setProperty("pmButton", true);
    b->setCursor(Qt::PointingHandCursor);
    b->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    return b;
}

void CommandPanel::relayout()
{
    if (layout())
        layout()->activate();
    adjustSize();
    reposition();
}

void CommandPanel::beginSection(const QString& title, const QString& key)
{
    m_sectionKey = key;
    m_sectionTitle = title;
    m_pendingBox = nullptr;
    QWidget* g = addGroup(QString());
    auto* gv = static_cast<QVBoxLayout*>(g->layout());
    m_sectionHead = new QToolButton(g);
    m_sectionHead->setObjectName("command:section");
    m_sectionHead->setProperty("pmSection", true);
    m_sectionHead->setAutoRaise(true);
    m_sectionHead->setCursor(Qt::PointingHandCursor);
    m_sectionHead->setToolButtonStyle(Qt::ToolButtonTextOnly);
    gv->addWidget(m_sectionHead);
    m_section = new QWidget(g);
    auto* v = new QVBoxLayout(m_section);
    v->setContentsMargins(0, 2, 0, 0);
    v->setSpacing(6);
    gv->addWidget(m_section);
    m_target = v;
    // (Its own section and head: a group begun after it, rows out of the section, leaves its toggle working.)
    QWidget* section = m_section;
    QToolButton* head = m_sectionHead;
    connect(m_sectionHead, &QToolButton::clicked, this, [this, section, head, title, key] {
        const bool open = section->isHidden();
        head->setText((open ? QStringLiteral("▾  ") : QStringLiteral("▸  ")) + title);
        section->setVisible(open);
        relayout();
        QSettings().setValue("dialog/" + key, open);
    });
    setSectionOpen(QSettings().value("dialog/" + key, false).toBool());
}

void CommandPanel::setSectionOpen(bool open)
{
    if (!m_section)
        return;
    m_sectionHead->setText((open ? QStringLiteral("▾  ") : QStringLiteral("▸  ")) + m_sectionTitle);
    if (m_section->isHidden() == !open)
        return;
    m_section->setVisible(open);
    relayout();
}

bool CommandPanel::sectionOpen() const { return m_section && !m_section->isHidden(); }

QWidget* CommandPanel::addRow(const QString& label, QWidget* control)
{
    m_pendingBox = nullptr;
    auto* row = new QWidget(this);
    auto* h = new QHBoxLayout(row);
    h->setContentsMargins(0, 0, 0, 0);
    h->setSpacing(8);
    auto* l = new QLabel(label, row);
    l->setWordWrap(true);
    h->addWidget(l, 1);
    control->setParent(row);
    // Named for scripts (cc.app.set_widget("command:quantity_across", 2)).
    QString name = label.toLower();
    name.replace(QRegularExpression("[^a-z0-9]+"), "_");
    control->setObjectName("command:" + name);
    control->setProperty("keybindLabel", label);
    h->addWidget(control);
    m_target->addWidget(row);
    m_rowOf[control] = row;
    return row;
}

QWidget* CommandPanel::addList()
{
    // Right after a selection: its picks' rows, inside its box (a compact one's: in its fold-out).
    if (m_pendingBox && m_pendingBox->property("pmCompact").toBool()) {
        const int field = m_pendingBox->property("pmField").toInt();
        auto* w = new QWidget;
        w->setProperty("pmScroll", true);
        auto* v = new QVBoxLayout(w);
        v->setContentsMargins(4, 0, 4, 4);
        v->setSpacing(0);
        w->setProperty("pmField", field);
        w->installEventFilter(this);
        w->hide();
        m_compact[field].rows->setWidget(w);
        m_pendingBox = nullptr;
        return w;
    }
    if (m_pendingBox) {
        auto* w = new QWidget(m_pendingBox);
        auto* v = new QVBoxLayout(w);
        v->setContentsMargins(4, 0, 4, 4);
        v->setSpacing(0);
        w->setProperty("pmField", m_pendingBox->property("pmField"));
        w->installEventFilter(this);
        w->hide();
        m_pendingBox->layout()->addWidget(w);
        m_pendingBox = nullptr;
        return w;
    }
    auto* w = new QWidget(this);
    auto* v = new QVBoxLayout(w);
    v->setContentsMargins(0, 0, 0, 2);
    v->setSpacing(1);
    w->hide();
    m_target->addWidget(w);
    return w;
}

QToolButton* CommandPanel::addItemRow(QWidget* list, const QString& text, const QString& removeName)
{
    auto* row = new QWidget(list);
    row->setProperty("pmItem", true);
    row->setAttribute(Qt::WA_StyledBackground);
    row->setAttribute(Qt::WA_Hover);
    auto* h = new QHBoxLayout(row);
    h->setContentsMargins(4, 1, 0, 1);
    h->setSpacing(4);
    auto* name = new QLabel(text, row);
    name->setToolTip(text);
    name->setMinimumWidth(10);
    h->addWidget(name, 1);
    auto* x = new QToolButton(row);
    x->setText(QStringLiteral("✕"));
    x->setProperty("pmRemove", true);
    x->setToolTip(QObject::tr("Remove it from the selection"));
    x->setAutoRaise(true);
    x->setCursor(Qt::PointingHandCursor);
    x->setFixedSize(18, 18);
    x->setObjectName(removeName);
    h->addWidget(x);
    if (list->layout())
        list->layout()->addWidget(row);
    row->show();
    return x;
}

int CommandPanel::addSelection(const QString& label, bool compact)
{
    const int index = int(m_fields.size());
    QString name = label.toLower();
    name.replace(QRegularExpression("[^a-z0-9]+"), "_");
    if (compact) {
        // SolidCraft's chip: the field's name over one line, "N selected" (or the pick's name, or Select), the arrow that
        // folds out its picks and the x that clears it; the picks' rows under it, folded out on demand.
        auto* row = new QWidget(this);
        auto* v = new QVBoxLayout(row);
        v->setContentsMargins(0, 0, 0, 0);
        v->setSpacing(3);
        auto* caption = new QLabel(label, row);
        caption->setProperty("pmCaption", true);
        v->addWidget(caption);
        auto* box = new QFrame(row);
        box->setProperty("pmBox", true);
        box->setProperty("pmField", index);
        box->setProperty("pmCompact", true);
        box->setCursor(Qt::PointingHandCursor);
        box->installEventFilter(this);
        auto* bv = new QVBoxLayout(box);
        bv->setContentsMargins(0, 0, 0, 0);
        bv->setSpacing(0);
        auto* head = new QWidget(box);
        auto* hh = new QHBoxLayout(head);
        hh->setContentsMargins(0, 0, 2, 0);
        hh->setSpacing(0);
        auto* b = new QPushButton(head);
        b->setCheckable(true);
        b->setProperty("pmBoxHead", true);
        b->setProperty("keybindLabel", label);
        b->setProperty("keybindKind", "button");
        b->setProperty("pmChip", true);
        b->setFocusPolicy(Qt::NoFocus);
        b->setObjectName("command:" + name);
        b->setMinimumHeight(26);
        b->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        hh->addWidget(b, 1);
        Compact c;
        c.list = new QToolButton(head);
        c.list->setObjectName("command:" + name + ":list");
        c.list->setProperty("keybindLabel", tr("Expand / collapse %1 picks").arg(label));
        c.list->setProperty("pmRemove", true);
        c.list->setAutoRaise(true);
        c.list->setCursor(Qt::PointingHandCursor);
        c.list->setFixedSize(24, 24);
        c.list->setToolTip(tr("List what it holds (hover a row to see it in the view)"));
        c.clear = new QToolButton(head);
        c.clear->setObjectName("command:" + name + ":clear");
        c.clear->setProperty("keybindLabel", tr("Clear %1").arg(label));
        c.clear->setText(QStringLiteral("✕"));
        c.clear->setProperty("pmRemove", true);
        c.clear->setAutoRaise(true);
        c.clear->setCursor(Qt::PointingHandCursor);
        c.clear->setFixedSize(24, 24);
        c.clear->setToolTip(tr("Clear it (and pick again)"));
        hh->addWidget(c.list);
        hh->addWidget(c.clear);
        bv->addWidget(head);
        c.rows = new QScrollArea(box);
        c.rows->setObjectName("command:" + name + ":rows");
        c.rows->setProperty("pmScroll", true);
        c.rows->setFrameShape(QFrame::NoFrame);
        c.rows->setWidgetResizable(true);
        c.rows->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        c.rows->setMaximumHeight(6 * 22 + 11);   // (six and a half rows, then it scrolls)
        c.rows->hide();
        bv->addWidget(c.rows);
        v->addWidget(box);
        m_fields.push_back(b);
        m_fieldLabels.push_back(label);
        m_boxOf[index] = box;
        connect(b, &QPushButton::clicked, this, [this, index] {
            setActive(index);
            emit activated(index);
        });
        // Folded out or in by hand: so it is the next time (settings "dialog/picks_open/<label>").
        c.open = QSettings().value("dialog/picks_open/" + name, false).toBool();
        connect(c.list, &QToolButton::clicked, this, [this, index, name] {
            setSelectionOpen(index, !selectionOpen(index));
            QSettings().setValue("dialog/picks_open/" + name, selectionOpen(index));
        });
        connect(c.clear, &QToolButton::clicked, this, [this, index] {
            setActive(index);
            emit cleared(index);
            emit activated(index);
        });
        m_compact[index] = c;
        m_target->addWidget(row);
        m_rowOf[b] = row;
        m_pendingBox = box;
        setSelection(index, QString(), false);
        return index;
    }
    // The field's name over a box that lists what it holds (SolidWorks' selection box): clicked, it takes the picks.
    auto* row = new QWidget(this);
    auto* v = new QVBoxLayout(row);
    v->setContentsMargins(0, 0, 0, 0);
    v->setSpacing(3);
    auto* caption = new QLabel(label, row);
    caption->setProperty("pmCaption", true);
    v->addWidget(caption);
    auto* box = new QFrame(row);
    box->setProperty("pmBox", true);
    box->setProperty("pmField", index);
    box->setMinimumHeight(48);
    box->setCursor(Qt::PointingHandCursor);
    box->installEventFilter(this);
    auto* bv = new QVBoxLayout(box);
    bv->setContentsMargins(0, 0, 0, 0);
    bv->setSpacing(0);
    auto* b = new QPushButton(box);
    b->setCheckable(true);
    b->setProperty("pmBoxHead", true);
    b->setProperty("keybindLabel", label);
    b->setProperty("keybindKind", "button");
    b->setFocusPolicy(Qt::NoFocus);
    b->setObjectName("command:" + name);
    bv->addWidget(b);
    bv->addStretch(1);
    v->addWidget(box);
    m_fields.push_back(b);
    m_fieldLabels.push_back(label);
    m_boxOf[index] = box;
    connect(b, &QPushButton::clicked, this, [this, index] {
        setActive(index);
        emit activated(index);
    });
    m_target->addWidget(row);
    m_rowOf[b] = row;
    m_pendingBox = box;
    setSelection(index, QString(), false);
    return index;
}

void CommandPanel::setSelection(int field, const QString& text, bool filled)
{
    if (field < 0 || field >= int(m_fields.size()))
        return;
    QPushButton* b = m_fields[size_t(field)];
    if (auto it = m_compact.find(field); it != m_compact.end()) {
        // The chip: what it holds in a word, or Select; its x and its list only when it holds something.
        const QString shown = filled && !text.isEmpty() ? text : QStringLiteral("↖  ") + tr("Select");
        const int room = std::max(100, width() - 120);
        b->setText(b->fontMetrics().elidedText(shown, Qt::ElideRight, room));
        b->setProperty("testText", shown);   // (cc.app.widget_text: the whole of it)
        b->setToolTip(filled ? text : tr("Click here, then pick in the view"));
        if (b->property("filled").toBool() != filled) {
            b->setProperty("filled", filled);
            b->style()->unpolish(b);
            b->style()->polish(b);
        }
        it->second.filled = filled;
        updateCompact(field);
        return;
    }
    // Empty: what to do; else what it holds in a word (the rows under it name each).
    const QString shown = filled && !text.isEmpty() ? text : tr("Click here, then pick in the view");
    const int room = std::max(120, width() - 70);
    b->setText(b->fontMetrics().elidedText(shown, Qt::ElideRight, room));
    b->setToolTip(text);
    b->setProperty("filled", filled);
}

void CommandPanel::setSelectionOpen(int field, bool open)
{
    auto it = m_compact.find(field);
    if (it == m_compact.end() || it->second.open == open)
        return;
    it->second.open = open;
    updateCompact(field);
}

bool CommandPanel::selectionOpen(int field) const
{
    auto it = m_compact.find(field);
    return it != m_compact.end() && it->second.open;
}

void CommandPanel::updateCompact(int field)
{
    auto it = m_compact.find(field);
    if (it == m_compact.end())
        return;
    Compact& c = it->second;
    c.list->setText(c.open ? QStringLiteral("▾") : QStringLiteral("▸"));
    c.list->setToolTip(c.open ? tr("Fold the list away") : tr("List what it holds (hover a row to see it in the view)"));
    const bool rows = c.filled && c.open;
    const bool changed = c.list->isHidden() == c.filled || c.rows->isHidden() == rows;
    c.list->setVisible(c.filled);
    c.clear->setVisible(c.filled);
    c.rows->setVisible(rows);
    c.rows->updateGeometry();
    if (changed)
        relayout();
}

void CommandPanel::setSelectionItems(int field, const QStringList& items)
{
    if (field < 0 || field >= int(m_fields.size()))
        return;
    if (m_itemsShown.count(field) && m_itemsShown[field] == items)
        return;
    m_itemsShown[field] = items;
    QWidget*& list = m_itemLists[field];
    if (!list) {
        QWidget* box = m_boxOf.count(field) ? m_boxOf[field] : nullptr;
        list = new QWidget(box ? box : static_cast<QWidget*>(this));
        auto* v = new QVBoxLayout(list);
        v->setContentsMargins(4, 0, 4, 4);
        v->setSpacing(0);
        list->setProperty("pmField", field);
        list->installEventFilter(this);
        if (box)
            static_cast<QVBoxLayout*>(box->layout())->insertWidget(1, list);
        else
            m_target->addWidget(list);
    }
    for (QObject* c : list->children())
        if (auto* w = qobject_cast<QWidget*>(c)) {
            w->hide();
            w->deleteLater();
        }
    QString slug = m_fieldLabels[size_t(field)].toLower();
    slug.replace(QRegularExpression("[^a-z0-9]+"), "_");
    for (int i = 0; i < items.size(); ++i) {
        QToolButton* x = addItemRow(list, items[i], QStringLiteral("command:remove_%1_%2").arg(slug).arg(i));
        connect(x, &QToolButton::clicked, this, [this, field, i] {
            QTimer::singleShot(0, this, [this, field, i] { emit itemRemoved(field, i); });
        });
    }
    list->setVisible(!items.isEmpty());
    relayout();
}

void CommandPanel::setActive(int field)
{
    m_active = field;
    for (size_t i = 0; i < m_fields.size(); ++i) {
        QPushButton* b = m_fields[i];
        b->setChecked(int(i) == field);
        // The one taking clicks: framed in the accent (SolidWorks' box, Fusion's blue).
        if (QWidget* box = m_boxOf.count(int(i)) ? m_boxOf[int(i)] : nullptr; box && box->property("pmActive").toBool() != (int(i) == field)) {
            box->setProperty("pmActive", int(i) == field);
            box->style()->unpolish(box);
            box->style()->polish(box);
            box->update();
        }
    }
}

bool CommandPanel::nextSelection(bool back)
{
    std::vector<int> shown;
    for (size_t i = 0; i < m_fields.size(); ++i) {
        auto it = m_rowOf.find(m_fields[i]);
        if (it != m_rowOf.end() && it->second->isVisibleTo(this) && m_fields[i]->isEnabled())
            shown.push_back(int(i));
    }
    if (shown.size() < 2)
        return false;
    int at = -1;
    for (size_t k = 0; k < shown.size(); ++k)
        if (shown[k] == m_active)
            at = int(k);
    const int n = int(shown.size());
    const int next = shown[size_t(at < 0 ? 0 : (at + (back ? n - 1 : 1)) % n)];
    setActive(next);
    emit activated(next);
    return true;
}

QLineEdit* CommandPanel::addValue(const QString& label, const QString& text)
{
    auto* e = new QLineEdit(text, this);
    e->setFixedWidth(130);
    connect(e, &QLineEdit::textChanged, this, &CommandPanel::changed);
    connect(e, &QLineEdit::returnPressed, this, &CommandPanel::accepted);
    addRow(label, e);
    return e;
}

QSpinBox* CommandPanel::addCount(const QString& label, int value, int lo, int hi)
{
    auto* sb = new QSpinBox(this);
    sb->setRange(lo, hi);
    sb->setValue(value);
    sb->setFixedWidth(130);
    connect(sb, &QSpinBox::valueChanged, this, &CommandPanel::changed);
    addRow(label, sb);
    return sb;
}

QCheckBox* CommandPanel::addCheck(const QString& label, bool on)
{
    auto* c = new QCheckBox(this);
    c->setChecked(on);
    connect(c, &QCheckBox::toggled, this, &CommandPanel::changed);
    addRow(label, c);
    return c;
}

QPushButton* CommandPanel::addToggle(const QString& label, const QString& text, bool on)
{
    auto* b = new QPushButton(text, this);
    b->setCheckable(true);
    b->setChecked(on);
    b->setFixedWidth(130);
    b->setCursor(Qt::PointingHandCursor);
    // A button that looks like one in either theme; pressed in (blue) while on.
    b->setStyleSheet(QStringLiteral(
        "QPushButton { padding: 3px 6px; border-radius: 3px; background: %1; color: %2; border: 1px solid %3; }"
        "QPushButton:hover { border-color: %4; }"
        "QPushButton:checked { background: %4; color: %5; border: 1px solid %4; }")
        .arg(theme::pal().field.name(), theme::pal().text.name(), theme::pal().fieldBorder.name(), theme::pal().accent.name(), theme::pal().onAccent.name()));
    connect(b, &QPushButton::toggled, this, &CommandPanel::changed);
    addRow(label, b);
    return b;
}

QPushButton* CommandPanel::addButtonRow(const QString& label, const QString& text)
{
    auto* b = new QPushButton(text, this);
    if (label.isEmpty())
        b->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);   // (no label: the row's width)
    else
        b->setFixedWidth(130);
    b->setCursor(Qt::PointingHandCursor);
    b->setProperty("pmButton", true);
    QWidget* row = addRow(label, b);
    if (label.isEmpty())
        if (auto* l = row->findChild<QLabel*>())
            l->hide();
    return b;
}

QComboBox* CommandPanel::addChoice(const QString& label, const QStringList& items)
{
    auto* c = new QComboBox(this);
    c->addItems(items);
    c->setFixedWidth(130);
    connect(c, &QComboBox::currentIndexChanged, this, &CommandPanel::changed);
    addRow(label, c);
    return c;
}

QComboBox* CommandPanel::addChoiceButtons(const QString& label, const QStringList& items, int columns)
{
    m_pendingBox = nullptr;
    auto* row = new QWidget(this);
    auto* v = new QVBoxLayout(row);
    v->setContentsMargins(0, 3, 0, 3);
    v->setSpacing(4);
    if (!label.isEmpty()) {
        auto* caption = new QLabel(label, row);
        caption->setProperty("pmCaption", true);
        v->addWidget(caption);
    }
    auto* grid = new QGridLayout();
    grid->setSpacing(3);
    v->addLayout(grid);
    auto* c = new QComboBox(row);
    c->addItems(items);
    c->hide();
    auto slug = [](QString s) {
        s = s.toLower();
        s.replace(QRegularExpression("[^a-z0-9]+"), "_");
        return s;
    };
    c->setObjectName("command:" + slug(label));
    auto* group = new QButtonGroup(row);
    group->setExclusive(true);
    const auto& pal = theme::pal();
    const QString style = QStringLiteral("QToolButton { padding: 4px 6px; border: 1px solid %2; border-radius: 4px; background: %3; color: %4; }"
                                         "QToolButton:hover { border-color: %1; }"
                                         "QToolButton:checked { background: %1; color: %5; border-color: %1; }")
                              .arg(pal.accent.name(), pal.fieldBorder.name(), pal.field.name(), pal.text.name(), pal.onAccent.name());
    for (int i = 0; i < items.size(); ++i) {
        auto* b = new QToolButton(row);
        b->setText(items[i]);
        b->setCheckable(true);
        b->setToolButtonStyle(Qt::ToolButtonTextOnly);
        b->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        b->setStyleSheet(style);
        b->setObjectName(c->objectName() + ":" + slug(items[i]));
        b->setChecked(i == 0);
        grid->addWidget(b, i / std::max(1, columns), i % std::max(1, columns));
        group->addButton(b, i);
    }
    connect(group, &QButtonGroup::idClicked, c, &QComboBox::setCurrentIndex);
    connect(c, &QComboBox::currentIndexChanged, row, [group](int i) {
        if (QAbstractButton* b = group->button(i))
            b->setChecked(true);
    });
    connect(c, &QComboBox::currentIndexChanged, this, &CommandPanel::changed);
    m_target->addWidget(row);
    m_rowOf[c] = row;
    return c;
}

void CommandPanel::setRowVisible(QWidget* control, bool shown)
{
    // (Laid out again only when a row comes or goes: not on every refresh.)
    auto it = m_rowOf.find(control);
    if (it == m_rowOf.end() || it->second->isHidden() == !shown)
        return;
    it->second->setVisible(shown);
    relayout();
}

void CommandPanel::setFieldVisible(int field, bool shown)
{
    if (field >= 0 && field < int(m_fields.size()))
        setRowVisible(m_fields[size_t(field)], shown);
}

void CommandPanel::addButtons()
{
    // OK and Cancel: the check and the cross at the top.
    m_ok->show();
    m_cancel->show();
    m_ok->setDefault(true);
    m_pendingBox = nullptr;
    m_target = m_rows;
    relayout();
}

QLabel* CommandPanel::addReadout()
{
    m_pendingBox = nullptr;
    auto* l = new QLabel(this);
    l->setTextFormat(Qt::RichText);
    l->setTextInteractionFlags(Qt::TextSelectableByMouse);
    l->setWordWrap(true);
    l->setContentsMargins(0, 4, 0, 2);
    l->hide();
    m_target->addWidget(l);
    return l;
}

void CommandPanel::setReadout(QLabel* readout, const QString& html)
{
    readout->setText(html);
    readout->setVisible(!html.isEmpty());
    // Word wrapped: all its lines, which a panel sized to its hint would cut short.
    readout->setMinimumHeight(html.isEmpty() ? 0 : readout->heightForWidth(std::max(120, width() - 2 * (8 + 10) - 4)));
    relayout();
}

QPushButton* CommandPanel::addCloseButton()
{
    // Close: the check at the top (nothing to cancel).
    m_ok->show();
    m_ok->setToolTip(tr("Close"));
    m_ok->setDefault(true);
    m_pendingBox = nullptr;
    m_target = m_rows;
    relayout();
    return m_ok;
}

namespace {
// Keys anywhere in the application, the shortcuts' override asked first too: to a callback, which takes them or not.
class AppKeyFilter : public QObject {
public:
    AppKeyFilter(QObject* parent, std::function<bool(QObject*, QKeyEvent*)> fn) : QObject(parent), m_fn(std::move(fn)) {}
    bool eventFilter(QObject* o, QEvent* e) override
    {
        if (auto* pane = MainWindow::paneForObject(parent()); pane && !pane->ownsInput(o, e)) return false;
        return (e->type() == QEvent::KeyPress || e->type() == QEvent::ShortcutOverride) && m_fn(o, static_cast<QKeyEvent*>(e));
    }

private:
    std::function<bool(QObject*, QKeyEvent*)> m_fn;
};
} // namespace

void CommandPanel::setFlipKey(std::function<bool(bool apply)> flip, std::function<bool(QWidget*)> armed)
{
    setPanelKeys([flip = std::move(flip)](int key, bool apply) { return key == Qt::Key_F && flip(apply); }, std::move(armed));
}

void CommandPanel::setPanelKeys(std::function<bool(int key, bool apply)> fn, std::function<bool(QWidget*)> armed)
{
    if (auto* bindings = KeyBindings::instance(this)) {
        bindings->panelKeys(this, [this, fn = std::move(fn)](int key, bool apply) {
            if (key & int(Qt::ControlModifier))
                return m_ctrlKeys && m_ctrlKeys(key & ~int(Qt::ControlModifier), apply);
            return fn(key, apply);
        }, std::move(armed));
        return;
    }
    qApp->installEventFilter(new AppKeyFilter(this, [this, fn0 = std::move(fn), armed = std::move(armed)](QObject* o, QKeyEvent* k) {
        const Qt::KeyboardModifiers mods = k->modifiers() & ~Qt::KeyboardModifiers(Qt::KeypadModifier);
        const bool ctrl = mods == Qt::ControlModifier && m_ctrlKeys;   // (Ctrl alone: asked of setCtrlPanelKeys' only)
        const bool shift = mods == Qt::ShiftModifier;   // (Shift alone: asked as key | Qt::ShiftModifier, Extrude's extents)
        if ((mods && !ctrl && !shift) || !isVisible() || QApplication::activeModalWidget() || QApplication::activePopupWidget())
            return false;
        const auto& fn = ctrl ? m_ctrlKeys : fn0;
        const int key = k->key() | (shift ? int(Qt::ShiftModifier) : 0);
        const bool arrow = key == Qt::Key_Left || key == Qt::Key_Right || key == Qt::Key_Up || key == Qt::Key_Down;
        if (o->isWidgetType()) {
            auto* w = static_cast<QWidget*>(o);
            if (w->window() != window())
                return false;
            const bool text = qobject_cast<QLineEdit*>(w) || qobject_cast<QAbstractSpinBox*>(w) || w->inherits("QTextEdit") ||
                              w->inherits("QPlainTextEdit") || w->inherits("QKeySequenceEdit") ||
                              (qobject_cast<QComboBox*>(w) && static_cast<QComboBox*>(w)->isEditable());
            if (text && !(armed && armed(w)))
                return false;   // (typed into: the key is the field's)
            if (arrow && (qobject_cast<QComboBox*>(w) || w->inherits("QAbstractItemView") || w->inherits("QAbstractSlider")))
                return false;   // (arrows step what has the focus: a list, a dropdown)
        } else if (!m_canvas || o != static_cast<QObject*>(m_canvas->view())) {
            return false;   // (the window's own: the key goes on to the widget with the focus, asked there)
        }
        if (!fn(key, false))
            return false;
        if (k->type() == QEvent::ShortcutOverride) {
            k->accept();   // (the shortcut gives way: the key comes here)
            return true;
        }
        if (!k->isAutoRepeat() || arrow)
            fn(key, true);
        return true;
    }));
}

void CommandPanel::setTabKey(std::function<bool(bool back)> fn, std::function<bool(QObject*)> skip)
{
    // Asked before the receiver (an application filter): a dialog without a value box leaves the focus wherever it was (the
    // view's container, the browser, a row the dialog made later), where Tab only moved Qt's focus on.
    qApp->installEventFilter(new AppKeyFilter(this, [this, fn = std::move(fn), skip = std::move(skip)](QObject* o, QKeyEvent* k) {
        if (auto* bindings = KeyBindings::instance(this); bindings && !bindings->dispatching()) {
            const bool back = k->key() == Qt::Key_Backtab || (k->modifiers() & Qt::ShiftModifier);
            const auto* binding = bindings->entry(back ? "activity/previous_pick" : "activity/next_pick");
            if (!binding || !binding->keys.contains(QKeySequence(back ? int(Qt::SHIFT | Qt::Key_Tab) : int(Qt::Key_Tab)))) return false;
        }
        if (k->type() != QEvent::KeyPress || (k->key() != Qt::Key_Tab && k->key() != Qt::Key_Backtab) ||
            (k->modifiers() & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier)) || !isVisible() ||
            QApplication::activeModalWidget() || QApplication::activePopupWidget() || (skip && skip(o)))
            return false;
        if (o->isWidgetType()) {
            auto* w = static_cast<QWidget*>(o);
            if (w->window() != window())
                return false;
            const bool text = qobject_cast<QLineEdit*>(w) || qobject_cast<QAbstractSpinBox*>(w) || w->inherits("QTextEdit") ||
                              w->inherits("QPlainTextEdit") || w->inherits("QKeySequenceEdit");
            if (text && !isAncestorOf(w) && !(m_canvas && m_canvas->isAncestorOf(w)))
                return false;   // (another field's: a rename in the browser, the parameters' editor)
        } else if (!m_canvas || o != static_cast<QObject*>(m_canvas->view())) {
            return false;   // (the window's own: the key goes on to the widget with the focus, asked there)
        }
        return fn(k->key() == Qt::Key_Backtab || (k->modifiers() & Qt::ShiftModifier));
    }));
}

void CommandPanel::keyPressEvent(QKeyEvent* e)
{
    if (e->key() == Qt::Key_Escape) {
        emit cancelled();
        return;
    }
    if (e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter) {
        // A field of this panel had it first: its returnPressed has accepted already (a QLineEdit passes the key on).
        if (QWidget* f = QApplication::focusWidget(); f && f->inherits("QLineEdit") && isAncestorOf(f))
            return;
        emit accepted();
        return;
    }
    CanvasPanel::keyPressEvent(e);
}

} // namespace cc::ui
