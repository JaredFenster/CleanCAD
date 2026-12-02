#include "cc/ui/MarkingMenu.h"

#include "cc/ui/Theme.h"

#include <QAction>
#include <QApplication>
#include <QGuiApplication>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPointer>
#include <QScreen>
#include <QTimer>

#include <cmath>
#include <numbers>

namespace cc::ui {

namespace {

constexpr int kPillHeight = 30;
constexpr int kDeadZone = 26;    // no direction nearer the middle than this
constexpr int kRadiusY = 98;     // how far out the top and bottom ones are
constexpr int kRadiusX = 130;    // ... the side ones (their pills are wide)
constexpr int kListRow = 26;
constexpr int kMargin = 12;

QString labelOf(const QAction* a)
{
    QString s = a->text();
    s.remove('&');
    return s;
}

} // namespace

MarkingMenu::MarkingMenu(QWidget* parent, const std::array<QAction*, 8>& around, const std::vector<QAction*>& list)
    : QWidget(parent, Qt::Tool | Qt::FramelessWindowHint | Qt::NoDropShadowWindowHint | Qt::WindowStaysOnTopHint |
                          Qt::WindowDoesNotAcceptFocus)
{
    setObjectName("marking:menu");
    setProperty("keybindScope", "tool/marking_menu");
    setProperty("keybindTitle", tr("Marking menu"));
    setProperty("keybindNative", QStringList{QStringLiteral("Close menu\tEsc")});
    setAttribute(Qt::WA_TranslucentBackground);
    setAttribute(Qt::WA_ShowWithoutActivating);
    setAttribute(Qt::WA_DeleteOnClose);
    setMouseTracking(true);
    for (size_t i = 0; i < around.size(); ++i)
        m_around[i].action = around[i];
    for (QAction* a : list)
        m_list.push_back({a, {}});
    layOut();
}

void MarkingMenu::layOut()
{
    const QFontMetrics fm(font());
    // The pills' places about the middle, then the box that holds them all and the list.
    constexpr int kDir[8][2] = {{0, -1}, {1, -1}, {1, 0}, {1, 1}, {0, 1}, {-1, 1}, {-1, 0}, {-1, -1}};
    QRect all(QPoint(0, 0), QSize(1, 1));
    for (size_t i = 0; i < m_around.size(); ++i) {
        Row& r = m_around[i];
        if (!r.action)
            continue;
        const int w = fm.horizontalAdvance(labelOf(r.action)) + 44;
        const int dx = kDir[i][0], dy = kDir[i][1];
        // Top and bottom centred on the axis; the rest start beside it, so they read outwards.
        QPoint at(dx * (dy ? kRadiusX * 2 / 3 : kRadiusX), dy * (dx ? kRadiusY * 2 / 3 : kRadiusY));
        QRect rect(0, 0, w, kPillHeight);
        if (dx == 0)
            rect.moveCenter(at);
        else if (dx > 0)
            rect.moveTopLeft(at - QPoint(0, kPillHeight / 2));
        else
            rect.moveTopRight(at - QPoint(0, kPillHeight / 2));
        r.rect = rect;
        all |= rect;
    }
    // The list below the bottom one.
    if (!m_list.empty()) {
        int w = 150;
        for (const Row& r : m_list) {
            const QString key = r.action->shortcut().toString(QKeySequence::NativeText);
            w = std::max(w, fm.horizontalAdvance(labelOf(r.action)) + 46 + (key.isEmpty() ? 0 : fm.horizontalAdvance(key) + 18));
        }
        m_listBox = QRect(-w / 2, kRadiusY + kPillHeight / 2 + 10, w, kListRow * int(m_list.size()) + 8);
        int y = m_listBox.top() + 4;
        for (Row& r : m_list) {
            r.rect = QRect(m_listBox.left() + 1, y, m_listBox.width() - 2, kListRow);
            y += kListRow;
        }
        all |= m_listBox;
    }
    // Local coordinates: the middle where the box's corner puts it.
    all.adjust(-kMargin, -kMargin, kMargin, kMargin);
    const QPoint shift = -all.topLeft();
    for (Row& r : m_around)
        r.rect.translate(shift);
    for (Row& r : m_list)
        r.rect.translate(shift);
    m_listBox.translate(shift);
    m_center = shift;
    resize(all.size());
    setProperty("testText", describe());
}

QString MarkingMenu::describe() const
{
    static const char* const kNames[8] = {"N", "NE", "E", "SE", "S", "SW", "W", "NW"};
    QString out = QStringLiteral("middle\t%1,%2\n").arg(m_center.x()).arg(m_center.y());
    auto line = [&](const QString& where, const Row& r, int index) {
        out += (index == m_hot ? QStringLiteral("> ") : QString()) + where + QLatin1Char('\t') + labelOf(r.action) +
               (r.action->isEnabled() ? QString() : QStringLiteral("\t(off)")) + QLatin1Char('\n');
    };
    for (size_t i = 0; i < m_around.size(); ++i)
        if (m_around[i].action)
            line(QString::fromLatin1(kNames[i]), m_around[i], int(i));
    for (size_t i = 0; i < m_list.size(); ++i)
        line(QStringLiteral("list"), m_list[i], 8 + int(i));
    return out;
}

void MarkingMenu::open(const QPoint& globalCenter)
{
    m_held = true;
    move(globalCenter - m_center);
    // All of it on the screen; its middle stays under the cursor where it can.
    if (const QScreen* s = QGuiApplication::screenAt(globalCenter)) {
        const QRect g = s->availableGeometry();
        QPoint p = pos();
        p.setX(std::clamp(p.x(), g.left(), std::max(g.left(), g.right() - width())));
        p.setY(std::clamp(p.y(), g.top(), std::max(g.top(), g.bottom() - height())));
        move(p);
    }
    m_pressedAt = globalCenter - pos();
    setProperty("testText", describe());
    show();
    raise();
}

int MarkingMenu::rowAt(const QPoint& local) const
{
    for (size_t i = 0; i < m_list.size(); ++i)
        if (m_list[i].rect.contains(local))
            return m_list[i].action->isEnabled() ? 8 + int(i) : -1;
    if (m_listBox.contains(local))
        return -1;
    const QPoint d = local - (m_held ? m_pressedAt : m_center);
    if (std::hypot(double(d.x()), double(d.y())) < kDeadZone)
        return -1;
    // A wedge of the circle for each: whichever way it's pointing, however far.
    const double a = std::atan2(double(d.x()), double(-d.y()));   // from the top, clockwise
    const int i = (int(std::lround(a / (std::numbers::pi / 4))) + 8) % 8;
    return m_around[size_t(i)].action && m_around[size_t(i)].action->isEnabled() ? i : -1;
}

void MarkingMenu::setHot(int row)
{
    if (row == m_hot)
        return;
    m_hot = row;
    setProperty("testText", describe());
    update();
}

void MarkingMenu::track(const QPoint& global)
{
    setHot(rowAt(mapFromGlobal(global)));
}

void MarkingMenu::released(const QPoint& global)
{
    if (!m_held)
        return;
    const QPoint local = mapFromGlobal(global);
    const int row = rowAt(local);   // (from where it was pressed)
    m_held = false;
    if (row >= 0) {   // (rowAt has looked after the dead zone)
        finish(row >= 8 ? m_list[size_t(row - 8)].action : m_around[size_t(row)].action);
        return;
    }
    // Let go on the spot: it stays, and now takes the mouse and keys itself.
    grabMouse();
    grabKeyboard();
}

void MarkingMenu::finish(QAction* run)
{
    if (m_closing)
        return;
    m_closing = true;
    releaseMouse();
    releaseKeyboard();
    hide();
    // (When it has let go of the input: a command may open its own.)
    QPointer<QAction> a = run;
    QPointer<MarkingMenu> self = this;
    QTimer::singleShot(0, parent(), [a, self] {
        if (a && a->isEnabled())
            a->trigger();
        if (self)
            self->QWidget::close();   // (deletes it, and any actions made just for it)
    });
}

bool MarkingMenu::event(QEvent* e)
{
    // Another window or program took over: it goes.
    if (e->type() == QEvent::ApplicationStateChange && QGuiApplication::applicationState() != Qt::ApplicationActive && !m_closing) {
        finish(nullptr);
        return true;
    }
    return QWidget::event(e);
}

void MarkingMenu::mouseMoveEvent(QMouseEvent* e)
{
    setHot(rowAt(e->position().toPoint()));
}

void MarkingMenu::mousePressEvent(QMouseEvent* e)
{
    if (e->button() != Qt::LeftButton) {
        finish(nullptr);
        return;
    }
    const int row = rowAt(e->position().toPoint());
    finish(row >= 8 ? m_list[size_t(row - 8)].action : row >= 0 ? m_around[size_t(row)].action : nullptr);
}

void MarkingMenu::mouseReleaseEvent(QMouseEvent*) {}

void MarkingMenu::keyPressEvent(QKeyEvent* e)
{
    if (e->key() == Qt::Key_Escape) {
        finish(nullptr);
        return;
    }
    QWidget::keyPressEvent(e);
}

void MarkingMenu::paintEvent(QPaintEvent*)
{
    const theme::Palette& pal = theme::pal();
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);

    // The middle: a ring, with a mark on the way it's pointing.
    const QPointF c = m_center;
    p.setPen(QPen(pal.menuBorder, 1));
    p.setBrush(pal.menu);
    p.drawEllipse(c, 14, 14);
    if (m_hot >= 0 && m_hot < 8) {
        const double a = m_hot * std::numbers::pi / 4;
        const QPointF dir(std::sin(a), -std::cos(a));
        p.setPen(QPen(pal.accent, 3, Qt::SolidLine, Qt::RoundCap));
        p.setBrush(Qt::NoBrush);
        p.drawArc(QRectF(c.x() - 14, c.y() - 14, 28, 28), int((90 - m_hot * 45 - 25) * 16), 50 * 16);
        p.drawPoint(c + dir * 6);
    }

    const auto row = [&](const Row& r, bool hot, bool pill) {
        const bool on = r.action->isEnabled();
        if (pill) {
            p.setPen(QPen(hot ? pal.accent : pal.menuBorder, 1));
            p.setBrush(hot ? pal.menuSelected : pal.menu);
            p.drawRoundedRect(QRectF(r.rect).adjusted(0.5, 0.5, -0.5, -0.5), kPillHeight / 2.0, kPillHeight / 2.0);
        } else if (hot) {
            p.fillRect(r.rect, pal.menuSelected);
        }
        const QRect iconAt(r.rect.left() + (pill ? 9 : 8), r.rect.top() + (r.rect.height() - 18) / 2, 18, 18);
        r.action->icon().paint(&p, iconAt, Qt::AlignCenter, on ? QIcon::Normal : QIcon::Disabled);
        p.setPen(on ? pal.text : pal.textDim);
        QRect text = r.rect.adjusted(iconAt.right() - r.rect.left() + 7, 0, -8, 0);
        const QString key = pill ? QString() : r.action->shortcut().toString(QKeySequence::NativeText);
        if (!key.isEmpty()) {
            p.setPen(pal.textDim);
            p.drawText(text, Qt::AlignVCenter | Qt::AlignRight, key);
            p.setPen(on ? pal.text : pal.textDim);
        }
        p.drawText(text, Qt::AlignVCenter | Qt::AlignLeft, labelOf(r.action));
    };
    for (size_t i = 0; i < m_around.size(); ++i)
        if (m_around[i].action)
            row(m_around[i], int(i) == m_hot, true);
    if (!m_list.empty()) {
        p.setPen(QPen(pal.menuBorder, 1));
        p.setBrush(pal.menu);
        p.drawRoundedRect(QRectF(m_listBox).adjusted(0.5, 0.5, -0.5, -0.5), 3, 3);
        for (size_t i = 0; i < m_list.size(); ++i)
            row(m_list[i], 8 + int(i) == m_hot, false);
    }
}

} // namespace cc::ui
