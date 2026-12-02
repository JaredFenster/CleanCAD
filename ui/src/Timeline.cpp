#include "cc/ui/Timeline.h"
#include "cc/ui/MainWindow.h"
#include "cc/ui/KeyBindings.h"

#include "cc/ui/FeatureDialog.h"
#include "cc/ui/Theme.h"

#include <QAction>
#include <QApplication>
#include <QHash>
#include <QPainterPathStroker>
#include <QPointer>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QHelpEvent>
#include <QInputDialog>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QScrollArea>
#include <QScrollBar>
#include <QTimer>
#include <QToolButton>
#include <QToolTip>

#include <map>
#include <set>

namespace cc::ui {

using Status = cc::doc::FeatureRecord::Status;

namespace {
constexpr int kCell = 28, kMarker = 10, kPad = 6, kRowH = kCell + 8;

QString iconFor(const std::string& type)
{
    if (type == "sketch")
        return "sketch-feature";
    if (type == "plane")
        return "plane-offset";
    if (type == "copy_component" || type == "to_component")
        return "component";
    QString name = QString::fromStdString(type);
    name.replace(QLatin1Char('_'), QLatin1Char('-'));
    if (theme::hasIcon(name))
        return name;
    return "box";
}
} // namespace

// The strip of features, painted.
class TimelineStrip : public QWidget {
public:
    explicit TimelineStrip(TimelineBar* bar) : QWidget(bar), m_bar(bar)
    {
        setMouseTracking(true);
        setMinimumHeight(kCell + 8);
        setFocusPolicy(Qt::ClickFocus);   // Delete deletes the selected features
        // The keyboard focus may stay in the view (a native window) after a click here: Delete
        // is taken from anywhere while the timeline's selection is the latest thing picked, and a
        // click elsewhere (the view, the browser) ends that selection, as in Fusion.
        qApp->installEventFilter(this);
        setObjectName("timelineStrip");   // scripts' input: cc.app.mouse(..., widget="timeline")
        setProperty("keybindNative", QStringList{"Delete selected features\tDel\tBackspace", "Clear selected features\tEsc"});
        setProperty("keybindNativeEnabled", false);
    }

    bool hasSelection() const { return !m_sel.empty(); }
    void selectedContextMenu()
    {
        for (int i = 0; i < count(); ++i)
            if (m_sel.count(idAt(i))) {
                const QPoint p(cellX(i) + kCell / 2, cellY(i) + kCell / 2);
                QContextMenuEvent e(QContextMenuEvent::Keyboard, p, mapToGlobal(p));
                contextMenuEvent(&e);
                return;
            }
    }

    void setResult(cc::doc::RegenResultPtr r)
    {
        m_r = std::move(r);
        const int n = m_r ? int(m_r->definition->features.size()) : 0;
        // The selection keeps to the features still there.
        std::set<std::string> still;
        for (int i = 0; i < n; ++i)
            if (m_sel.count(idAt(i)))
                still.insert(idAt(i));
        m_sel = std::move(still);
        // A collapsed group: its first feature's cell stands for them all (unless the marker's inside it).
        m_hidden.assign(size_t(n), 0);
        m_groupHead.assign(size_t(n), -1);
        m_visibleBefore.assign(size_t(n) + 1, 0);
        if (m_r) {
            const auto& groups = m_r->definition->timelineGroups;
            for (size_t g = 0; g < groups.size(); ++g) {
                if (groups[g].features.empty())
                    continue;
                const auto first = m_r->definition->indexOf(groups[g].features.front());
                if (!first)
                    continue;
                const int a = int(*first), last = a + int(groups[g].features.size()) - 1;
                const bool markerInside = active() > a && active() <= last;
                m_groupHead[size_t(a)] = int(g);
                if (groups[g].collapsed && !markerInside)
                    for (int k = a + 1; k <= last && k < n; ++k)
                        m_hidden[size_t(k)] = 1;
            }
        }
        for (int i = 0; i < n; ++i)
            m_visibleBefore[size_t(i) + 1] = m_visibleBefore[size_t(i)] + (m_hidden[size_t(i)] ? 0 : 1);
        layoutRows();
        update();
        told();
        updateTestText();
    }
    // For scripts (cc.app.widget_text("timeline")): JSON, each cell shown {name, x, y, row} (its top left), the marker's x,
    // and each branch's swoop {id, x, y} (a point on it).
    void updateTestText()
    {
        cc::doc::Json cells = cc::doc::Json::array(), swoops = cc::doc::Json::array();
        for (int i = 0; i < count(); ++i)
            if (!hidden(i))
                cells.push_back({{"name", m_r->definition->features[size_t(i)]->name}, {"x", cellX(i)}, {"y", cellY(i)}, {"row", rowOf(i)},
                                 {"locked", m_r->definition->features[size_t(i)]->data.value("locked", false)}});
        for (const BranchRow& br : m_branchRows) {
            const double x0 = br.point >= 0 ? cellX(br.point) + kCell / 2.0 : kPad + 2.0;
            swoops.push_back({{"id", br.id}, {"name", br.name.toStdString()}, {"x", int(x0)}, {"y", int((rowY(0) + kCell + rowY(br.row) + kCell / 2.0) / 2)}});
        }
        cc::doc::Json position;   // (Fusion's "Position" at the end: moves not captured)
        if (m_position) {
            const QRect r = positionRect();
            position = {{"x", r.x()}, {"y", r.y()}};
        }
        setProperty("testText", QString::fromStdString(
                                    cc::doc::Json{{"cells", cells}, {"marker_x", markerX()}, {"branches", swoops}, {"position", position}}.dump()));
    }
    void setPositionPending(bool on)
    {
        if (on == m_position)
            return;
        m_position = on;
        layoutRows();
        update();
        updateTestText();
    }
    // Fusion's Position marker: after everything in the main row.
    QRect positionRect() const
    {
        if (!m_position)
            return {};
        int endX = kPad;
        for (int i = 0; i < count(); ++i)
            if (rowOf(i) == 0 && !hidden(i))
                endX = std::max(endX, cellX(i) + kCell);
        if (markerRow() == 0)
            endX = std::max(endX, markerX() + kMarker);
        return QRect(endX + 6, rowY(0), kCell, kCell);
    }
    // Each feature's row (0: the main timeline; a branch's below, in order) and column (main: its place among the main
    // features shown; a branch's: on from the column of the feature it comes off after).
    void layoutRows()
    {
        const int n = count();
        m_row.assign(size_t(n), 0);
        m_col.assign(size_t(n), 0);
        m_in = m_r ? m_r->definition->branchMask() : std::vector<char>();
        m_in.resize(size_t(n), 1);
        m_branchRows.clear();
        std::map<std::string, int> rowOf;
        if (m_r)
            for (const auto& b : m_r->definition->branches) {
                BranchRow br;
                br.id = b.id;
                br.name = QString::fromStdString(b.name);
                br.row = int(m_branchRows.size()) + 1;
                br.point = b.after.empty() ? -1 : (m_r->definition->indexOf(b.after) ? int(*m_r->definition->indexOf(b.after)) : -1);
                br.active = m_r->definition->activeBranch() == b.id;
                for (const auto& c : m_r->definition->configurations)
                    if (c.branch == b.id) {
                        br.configuration = QString::fromStdString(c.name);
                        break;
                    }
                rowOf[b.id] = br.row;
                m_branchRows.push_back(br);
            }
        int col = 0;
        for (int i = 0; i < n; ++i) {
            const auto& f = *m_r->definition->features[size_t(i)];
            if (!f.branch.empty())
                continue;
            m_col[size_t(i)] = col;
            if (!hidden(i))
                ++col;
        }
        m_mainCols = col;
        int widest = col;
        for (BranchRow& br : m_branchRows) {
            int c = br.point >= 0 ? m_col[size_t(br.point)] + 1 : 0;
            br.startCol = c;
            for (int i = 0; i < n; ++i)
                if (m_r->definition->features[size_t(i)]->branch == br.id) {
                    m_row[size_t(i)] = br.row;
                    m_col[size_t(i)] = c++;
                }
            br.endCol = c;
            widest = std::max(widest, c);
        }
        m_rows = 1 + int(m_branchRows.size());
        setMinimumWidth(kPad * 2 + widest * (kCell + 2) + kMarker + 8 + (m_branchRows.empty() ? 0 : 140) + (m_position ? kCell + 8 : 0));
        setMinimumHeight(m_rows == 1 ? kCell + 8 : 6 + m_rows * kRowH);
        m_bar->setRows(m_rows);
    }
    int count() const { return m_r ? int(m_r->definition->features.size()) : 0; }
    // A feature's icon: its command's on the ribbon (a circular pattern's, a midplane's), else its type's.
    QIcon featureIcon(const cc::doc::FeatureDef& f)
    {
        if (f.type != "sketch") {
            const QString cmd = QString::fromStdString(featureCommandFor(f.type, f.data));
            if (!cmd.isEmpty()) {
                auto it = m_actions.find(cmd);
                if (it == m_actions.end() || !it.value())
                    it = m_actions.insert(cmd, window()->findChild<QAction*>(cmd));
                if (it.value() && !it.value()->icon().isNull())
                    return it.value()->icon();
            }
        }
        return theme::icon(iconFor(f.type));
    }
    int active() const { return m_r ? m_r->definition->activeCount() : 0; }
    std::string idAt(int i) const { return i >= 0 && i < count() ? m_r->definition->features[size_t(i)]->id : std::string(); }

protected:
    // x of a feature cell (the marker sits between cells, after the active ones).
    int visibleBefore(int i) const { return i >= 0 && size_t(i) < m_visibleBefore.size() ? m_visibleBefore[size_t(i)] : i; }
    bool hidden(int i) const { return i >= 0 && size_t(i) < m_hidden.size() && m_hidden[size_t(i)]; }
    // (Columns and rows: layoutRows. Past the marker, in the timeline being built, the cells make room for it.)
    int colOf(int i) const { return i >= 0 && size_t(i) < m_col.size() ? m_col[size_t(i)] : visibleBefore(i); }
    int rowOf(int i) const { return i >= 0 && size_t(i) < m_row.size() ? m_row[size_t(i)] : 0; }
    bool inTimeline(int i) const { return i < 0 || size_t(i) >= m_in.size() || m_in[size_t(i)]; }
    // A column's x. From the marker's column on, in every row, the cells make room for it: the rows stay in line (a cell
    // the active configuration doesn't build, past the marker, used to stay put while the one before it moved over it).
    int colX(int col) const { return kPad + col * (kCell + 2) + (col >= markerCol() ? kMarker + 2 : 0); }
    int cellX(int i) const { return colX(colOf(i)); }
    int markerCol() const
    {
        const int i = lastBuiltBefore();
        return i >= 0 ? colOf(i) + 1 : 0;
    }
    int rowY(int row) const { return m_rows <= 1 ? (height() - kCell) / 2 : 5 + row * kRowH; }
    int cellY(int i) const { return rowY(rowOf(i)); }
    // The marker: after the last feature before it that the active configuration builds.
    int lastBuiltBefore() const
    {
        for (int i = std::min(active(), count()) - 1; i >= 0; --i)
            if (inTimeline(i))
                return i;
        return -1;
    }
    int markerRow() const
    {
        const int i = lastBuiltBefore();
        return i >= 0 ? (size_t(i) < m_row.size() ? m_row[size_t(i)] : 0) : 0;
    }
    int markerX() const { return kPad + markerCol() * (kCell + 2); }
    int cellAt(QPointF p) const
    {
        for (int i = 0; i < count(); ++i)
            if (!hidden(i) && p.x() >= cellX(i) && p.x() < cellX(i) + kCell && p.y() >= cellY(i) - 3 && p.y() < cellY(i) + kCell + 3)
                return i;
        return -1;
    }
    int rowAt(double y) const
    {
        if (m_rows <= 1)
            return 0;
        return std::clamp(int((y - 5 + 4) / kRowH), 0, m_rows - 1);
    }
    // The group a feature's in, or null.
    const cc::doc::TimelineGroup* groupOf(const std::string& id) const
    {
        if (m_r)
            for (const auto& g : m_r->definition->timelineGroups)
                if (std::find(g.features.begin(), g.features.end(), id) != g.features.end())
                    return &g;
        return nullptr;
    }
    // Where a drop / the marker would go in a row: a gap index 0..count (features [0, g) before it).
    int gapAt(double x, int row = 0) const
    {
        // Before the row's first cell: the start (main), or right after the feature the branch comes off.
        int start = 0;
        if (row > 0)
            for (const BranchRow& br : m_branchRows)
                if (br.row == row)
                    start = br.point + 1;
        int best = start;
        double bestD = std::abs(colX(row > 0 ? startColOf(row) : 0) - x);
        for (int i = 0; i < count(); ++i) {
            if (rowOf(i) != row || hidden(i) || (i + 1 < count() && hidden(i + 1) && rowOf(i + 1) == row && false))
                continue;
            const double gx = cellX(i) + kCell + 1;
            if (std::abs(gx - x) < bestD) {
                bestD = std::abs(gx - x);
                best = i + 1;
            }
        }
        return best;
    }
    int startColOf(int row) const
    {
        for (const BranchRow& br : m_branchRows)
            if (br.row == row)
                return br.startCol;
        return 0;
    }
    // A rollback to gap g, or to the end when nothing the active configuration builds comes after it.
    std::string rollbackTarget(int g) const
    {
        bool more = false;
        for (int i = g; i < count() && !more; ++i)
            more = inTimeline(i);
        return !more || g >= count() ? std::string() : idAt(std::max(0, g - 1));
    }

    void paintEvent(QPaintEvent*) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const int y = rowY(0);
        // Branches: a swoop down and right from the feature each comes off after, to its row; its name at the row's end.
        m_labels.clear();
        m_labelBranch.clear();
        m_swoops.clear();
        for (const BranchRow& br : m_branchRows) {
            const QColor c = br.active ? theme::pal().accent : theme::mixed(theme::pal().text, theme::pal().card, 0.45);
            const double x0 = br.point >= 0 ? cellX(br.point) + kCell / 2.0 : kPad + 2.0;
            const double y0 = rowY(0) + kCell + 1.0;
            const double x1 = colX(br.startCol) - 3.0;
            const double y1 = rowY(br.row) + kCell / 2.0;
            QPainterPath swoop(QPointF(x0, y0));
            swoop.cubicTo(QPointF(x0, y1 - 2), QPointF(x0 + 4, y1), QPointF(std::max(x0 + 8, x1), y1));
            p.setPen(QPen(c, 1.6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.setBrush(Qt::NoBrush);
            p.drawPath(swoop);
            {
                QPainterPathStroker wide;
                wide.setWidth(12);   // (a right-click near it is on it)
                m_swoops.push_back({wide.createStroke(swoop), br.id});
            }
            const QPointF tip(std::max(x0 + 8, x1), y1);
            p.setBrush(c);
            p.setPen(Qt::NoPen);
            p.drawPolygon(QPolygonF({tip + QPointF(1, 0), tip + QPointF(-5, -3.5), tip + QPointF(-5, 3.5)}));
            // Its name (and its configuration's, when they differ), after its last cell: click, it's built.
            int endX = colX(br.endCol) + 6;
            for (int i = 0; i < count(); ++i)
                if (rowOf(i) == br.row)
                    endX = std::max(endX, cellX(i) + kCell + 6);
            if (markerRow() == br.row)
                endX = std::max(endX, markerX() + kMarker + 6);
            QString text = br.name;
            if (!br.configuration.isEmpty() && br.configuration != br.name)
                text += QStringLiteral(" (%1)").arg(br.configuration);
            QFont font = p.font();
            font.setPointSizeF(std::max(7.0, font.pointSizeF() - 1));
            font.setBold(br.active);
            p.setFont(font);
            const QRect r(endX, rowY(br.row), QFontMetrics(font).horizontalAdvance(text) + 6, kCell);
            p.setPen(c);
            p.drawText(r, Qt::AlignVCenter | Qt::AlignLeft, text);
            m_labels.push_back({r, br.configuration.isEmpty() ? br.name : br.configuration});
            m_labelBranch.push_back({r, br.id});
        }
        if (!m_branchRows.empty()) {
            // The main timeline's own name, to go back to it.
            bool mainActive = true;
            for (const BranchRow& br : m_branchRows)
                mainActive = mainActive && !br.active;
            int endX = kPad + 6;
            for (int i = 0; i < count(); ++i)
                if (rowOf(i) == 0 && !hidden(i))
                    endX = std::max(endX, cellX(i) + kCell + 6);
            if (markerRow() == 0)
                endX = std::max(endX, markerX() + kMarker + 6);
            if (m_position)
                endX = positionRect().right() + 7;   // (after the Position marker)
            QFont font = p.font();
            font.setPointSizeF(std::max(7.0, font.pointSizeF() - 1));
            font.setBold(mainActive);
            p.setFont(font);
            const QString text = tr("Main");
            const QRect r(endX, rowY(0), QFontMetrics(font).horizontalAdvance(text) + 6, kCell);
            p.setPen(mainActive ? theme::pal().accent : theme::mixed(theme::pal().text, theme::pal().card, 0.45));
            p.drawText(r, Qt::AlignVCenter | Qt::AlignLeft, text);
            m_labels.push_back({r, QString()});
        }
        // Groups: a bracket over their cells.
        if (m_r)
            for (const auto& g : m_r->definition->timelineGroups) {
                const auto first = g.features.empty() ? std::nullopt : m_r->definition->indexOf(g.features.front());
                const auto last = g.features.empty() ? std::nullopt : m_r->definition->indexOf(g.features.back());
                if (!first || !last)
                    continue;
                int end = int(*last);
                while (end > int(*first) && hidden(end))
                    --end;
                const int x0 = cellX(int(*first)) - 1, x1 = cellX(end) + kCell + 1;
                p.setPen(QPen(theme::pal().accent, 1.4));
                p.setBrush(Qt::NoBrush);
                p.drawLine(x0, y - 2, x1, y - 2);
                p.drawLine(x0, y - 2, x0, y + 1);
                p.drawLine(x1, y - 2, x1, y + 1);
            }
        for (int i = 0; i < count(); ++i) {
            if (hidden(i))
                continue;
            const auto& f = m_r->definition->features[size_t(i)];
            const Status st = i < int(m_r->records.size()) ? m_r->records[size_t(i)].status : Status::Ok;
            const QRect cell(cellX(i), cellY(i), kCell, kCell);
            // In error: the one red at 12% with a red border; a warning: the amber at 14% with its border (theme.md 8.1).
            QColor bg = Qt::transparent, border = Qt::transparent;
            if (st == Status::Error) {
                bg = theme::withAlpha(theme::pal().danger, 0.12);
                border = theme::pal().danger;
            } else if (st == Status::Warning) {
                bg = theme::withAlpha(theme::pal().warning, 0.14);
                border = theme::pal().warning;
            }
            const bool sel = m_sel.count(f->id) > 0;
            if (i == m_hover || sel) {
                bg = sel ? theme::pal().menuSelected : theme::pal().hover;
                border = theme::pal().accent;
            }
            p.setPen(border.alpha() ? QPen(border, 1) : Qt::NoPen);
            p.setBrush(bg);
            p.drawRoundedRect(QRectF(cell).adjusted(0.5, 0.5, -0.5, -0.5), 3, 3);
            const bool faded = i >= active() || f->suppressed || !inTimeline(i);
            p.setOpacity(faded ? 0.38 : 1.0);
            const bool shutGroup = i + 1 < count() && hidden(i + 1);
            (shutGroup ? theme::icon(QStringLiteral("timeline-group")) : featureIcon(*f)).paint(&p, cell.adjusted(3, 3, -3, -3));
            if (f->type == "joint" && f->data.value("locked", false)) {
                const QRect badge(cell.right() - 12, cell.bottom() - 14, 14, 16);
                p.fillRect(badge, theme::pal().timeline);
                theme::icon("joint-lock").paint(&p, badge);
            }
            p.setOpacity(1.0);
            if (f->suppressed) {
                p.setPen(QPen(theme::pal().textDim, 1.4));
                p.drawLine(cell.topLeft() + QPoint(4, 4), cell.bottomRight() - QPoint(4, 4));
            }
            if (st == Status::Ok && i < int(m_r->records.size()) && !m_r->records[size_t(i)].disregarded.empty()) {
                // A warning disregarded: a small muted dot at the corner (its tooltip says what it was).
                p.setPen(Qt::NoPen);
                p.setBrush(theme::mixed(theme::pal().warning, theme::pal().textDim, 0.6));
                p.drawEllipse(QPointF(cell.right() - 3.5, cell.bottom() - 3.5), 2.2, 2.2);
            }
        }
        // Moves not captured: Fusion's Position marker, dashed in the accent, at the end.
        if (m_position) {
            const QRect r = positionRect();
            p.setPen(QPen(theme::pal().accent, 1.2, Qt::DashLine));
            p.setBrush(theme::withAlpha(theme::pal().accent, 0.10));
            p.drawRoundedRect(QRectF(r).adjusted(0.5, 0.5, -0.5, -0.5), 3, 3);
            theme::icon(QStringLiteral("capture-position")).paint(&p, r.adjusted(3, 3, -3, -3));
        }
        // The history marker: a bar with a grip, in the row it's in.
        const int my = rowY(markerRow());
        const int mx = m_dragMarker ? m_markerDragX : markerX() + kMarker / 2;
        p.setPen(Qt::NoPen);
        p.setBrush(theme::pal().iconInk);
        p.drawRect(QRectF(mx - 1.5, my - 2, 3, kCell + 4));
        p.drawRoundedRect(QRectF(mx - 4.5, my - 4, 9, 8), 2, 2);
        // A feature being dragged: where it would land.
        if (m_dragFeature >= 0 && m_dropGap >= 0) {
            const int dy = rowY(rowOf(m_dragFeature));
            const double gx = m_dropGap == 0 || (rowOf(m_dragFeature) > 0 && m_dropGap - 1 < count() && rowOf(m_dropGap - 1) != rowOf(m_dragFeature))
                                  ? colX(startColOf(rowOf(m_dragFeature))) - 1
                                  : cellX(m_dropGap - 1) + kCell + 1;
            p.setPen(QPen(theme::pal().accent, 2));
            p.drawLine(QPointF(gx, dy - 2), QPointF(gx, dy + kCell + 2));
        }
    }

    bool event(QEvent* e) override
    {
        // Delete / Backspace with features selected are this strip's, not a shortcut's.
        if (e->type() == QEvent::ShortcutOverride) {
            const int k = static_cast<QKeyEvent*>(e)->key();
            if ((k == Qt::Key_Delete || k == Qt::Key_Backspace || k == Qt::Key_Escape) && !m_sel.empty()) {
                e->accept();
                return true;
            }
        }
        if (e->type() == QEvent::ToolTip) {
            auto* he = static_cast<QHelpEvent*>(e);
            if (m_position && positionRect().contains(he->pos())) {
                QToolTip::showText(he->globalPos(), tr("<b>Position</b><br>Components moved, their positions not captured.<br>"
                                                       "Right-click: Capture Position or Revert"), this);
                return true;
            }
            const int i = cellAt(he->pos());
            if (i >= 0) {
                const auto& f = m_r->definition->features[size_t(i)];
                QString tip = QStringLiteral("<b>%1</b>").arg(QString::fromStdString(f->name));
                if (f->type == "joint" && f->data.value("locked", false))
                    tip += "<br>" + tr("Locked: unlock it to move it");
                if (f->type == "position") {   // (Capture Position's: what it holds)
                    const auto count = [&](const char* k) { return f->data.contains(k) && f->data[k].is_object() ? int(f->data[k].size()) : 0; };
                    tip += "<br>" + tr("Captured position: %n component(s)", nullptr, count("poses")) +
                           tr(", %n joint(s)", nullptr, count("values")) + "<br><i>" + tr("Double-click: what it moves") + "</i>";
                }
                if (i < int(m_r->records.size())) {
                    const auto& rec = m_r->records[size_t(i)];
                    for (const auto& msg : rec.messages)
                        tip += "<br>" + QString::fromStdString(msg).toHtmlEscaped();
                    if (rec.status == Status::Warning)
                        tip += "<br><i>" + tr("Right-click: Disregard Warning").toHtmlEscaped() + "</i>";
                    for (const auto& msg : rec.disregarded)
                        tip += "<br><i>" + tr("Disregarded: %1").arg(QString::fromStdString(msg)).toHtmlEscaped() + "</i>";
                }
                QToolTip::showText(he->globalPos(), tip, this);
            } else {
                QToolTip::hideText();
            }
            return true;
        }
        return QWidget::event(e);
    }

    void mousePressEvent(QMouseEvent* e) override
    {
        if (e->button() != Qt::LeftButton)
            return;
        m_press = e->position();
        for (const auto& [r, config] : m_labels)
            if (r.contains(e->position().toPoint())) {
                emit m_bar->activateConfiguration(config);
                return;
            }
        const double mx = markerX() + kMarker / 2.0;
        if (std::abs(e->position().x() - mx) <= 6 && rowAt(e->position().y()) == markerRow()) {
            m_dragMarker = true;
            m_markerDragX = int(mx);
            return;
        }
        m_pressCell = cellAt(e->position());
        select(m_pressCell, e->modifiers());
        update();
        told();
    }
    bool eventFilter(QObject* o, QEvent* e) override
    {
        if (auto* pane = MainWindow::paneForObject(this); pane && !pane->ownsInput(o, e)) return false;
        if (m_sel.empty())
            return false;
        if (e->type() == QEvent::MouseButtonPress) {
            // A press outside the strip (and outside its own menus): the selection ends.
            auto* w = qobject_cast<QWidget*>(o);
            const bool inside = w && (w == this || isAncestorOf(w));
            const bool menu = w && w->inherits("QMenu");
            // (A widget's press reaches its top-level window first: only the view's own window,
            // a native one, counts as a press outside.)
            const bool outside = w ? !inside && !menu : o->isWindowType() && !o->inherits("QWidgetWindow");
            // Only a plain left click ends it (Fusion's): orbiting, panning or a box drag don't.
            auto* me = static_cast<QMouseEvent*>(e);
            if (outside && me->button() == Qt::LeftButton && !m_outsidePress) {
                m_outsidePress = true;
                m_outsideAt = me->globalPosition();
            } else if (outside && me->button() != Qt::LeftButton) {
                m_outsidePress = false;
            }
            return false;
        }
        if (e->type() == QEvent::MouseButtonRelease && m_outsidePress) {
            m_outsidePress = false;
            const QPointF dd = static_cast<QMouseEvent*>(e)->globalPosition() - m_outsideAt;
            if (std::abs(dd.x()) + std::abs(dd.y()) < 5) {
                m_sel.clear();
                update();
                told();
            }
            return false;
        }
        if (e->type() == QEvent::ShortcutOverride || e->type() == QEvent::KeyPress) {
            const int k = static_cast<QKeyEvent*>(e)->key();
            if (k != Qt::Key_Delete && k != Qt::Key_Backspace)
                return false;
            // Not while typing (a name, a value box).
            QWidget* f = QApplication::focusWidget();
            if (QApplication::activePopupWidget() || (f && (f->inherits("QLineEdit") || f->inherits("QAbstractSpinBox") ||
                                                             f->inherits("QTextEdit") || f->inherits("QKeySequenceEdit"))))
                return false;
            if (e->type() == QEvent::ShortcutOverride) {
                e->accept();
                return false;
            }
            deleteSelected();
            return true;
        }
        return false;
    }
    void keyPressEvent(QKeyEvent* e) override
    {
        if ((e->key() == Qt::Key_Delete || e->key() == Qt::Key_Backspace) && !m_sel.empty()) {
            deleteSelected();
            return;
        }
        if (e->key() == Qt::Key_Escape && !m_sel.empty()) {
            m_sel.clear();
            update();
        told();
            return;
        }
        QWidget::keyPressEvent(e);
    }
    // Click: just it. Ctrl: it in or out. Shift: the run from the last one clicked to it.
    void select(int i, Qt::KeyboardModifiers mods)
    {
        if (i < 0) {
            if (!(mods & (Qt::ShiftModifier | Qt::ControlModifier)))
                m_sel.clear();
            return;
        }
        const std::string id = idAt(i);
        if (mods & Qt::ShiftModifier) {
            int a = indexOf(m_anchor);
            if (a < 0)
                a = i;
            if (!(mods & Qt::ControlModifier))
                m_sel.clear();
            for (int k = std::min(a, i); k <= std::max(a, i); ++k)
                m_sel.insert(idAt(k));
            return;   // the anchor stays where the run started
        }
        if (mods & Qt::ControlModifier) {
            if (!m_sel.erase(id))
                m_sel.insert(id);
        } else if (!m_sel.count(id) || m_sel.size() == 1) {
            m_sel = {id};
        }
        m_anchor = id;
    }
    int indexOf(const std::string& id) const
    {
        for (int i = 0; i < count(); ++i)
            if (idAt(i) == id)
                return i;
        return -1;
    }
    std::vector<std::string> selectedInOrder() const
    {
        std::vector<std::string> out;
        for (int i = 0; i < count(); ++i)
            if (m_sel.count(idAt(i)))
                out.push_back(idAt(i));
        return out;
    }
    void deleteSelected()
    {
        const auto ids = selectedInOrder();
        m_sel.clear();
        if (ids.size() == 1)
            emit m_bar->deleteFeature(ids[0]);
        else if (!ids.empty())
            emit m_bar->deleteFeatures(ids);
        update();
        told();
    }
    void mouseMoveEvent(QMouseEvent* e) override
    {
        if (m_dragMarker) {
            m_markerDragX = int(std::clamp(e->position().x(), double(kPad), double(width() - kPad)));
            update();
        told();
            return;
        }
        if (m_pressCell >= 0 && (e->buttons() & Qt::LeftButton) && !(e->modifiers() & (Qt::ShiftModifier | Qt::ControlModifier)) &&
            (e->position() - m_press).manhattanLength() > 6) {
            m_dragFeature = m_pressCell;
            m_dropGap = gapAt(e->position().x(), rowOf(m_pressCell));
            update();
        told();
            return;
        }
        const int h = cellAt(e->position());
        if (h != m_hover) {
            m_hover = h;
            update();
        told();
        }
    }
    void mouseReleaseEvent(QMouseEvent* e) override
    {
        if (m_dragMarker) {
            m_dragMarker = false;
            const int g = gapAt(e->position().x(), markerRow());
            // The marker after gap g's feature: features [0, g) active. (Before the first feature
            // the marker can't go yet: it stops after the first.)
            emit m_bar->rollbackTo(rollbackTarget(g));
            update();
        told();
            return;
        }
        if (m_dragFeature >= 0) {
            const int from = m_dragFeature, g = m_dropGap;
            m_dragFeature = -1;
            m_dropGap = -1;
            if (g != from && g != from + 1) {
                // After the feature before the gap (skipping the dragged one itself).
                const int afterIdx = g - 1 == from ? g - 2 : g - 1;
                emit m_bar->moveFeature(idAt(from), afterIdx >= 0 ? idAt(afterIdx) : std::string());
            }
            update();
        told();
        } else if (m_pressCell >= 0 && !(e->modifiers() & (Qt::ShiftModifier | Qt::ControlModifier)) &&
                   m_sel.size() > 1 && m_sel.count(idAt(m_pressCell))) {
            // A plain click (no drag) on one of several selected: just it.
            m_sel = {idAt(m_pressCell)};
            m_anchor = idAt(m_pressCell);
            update();
        told();
        }
        m_pressCell = -1;
    }
    void mouseDoubleClickEvent(QMouseEvent* e) override
    {
        // A collapsed group opens.
        if (const int at = cellAt(e->position()); at >= 0 && at + 1 < count() && hidden(at + 1)) {
            if (const auto* g = groupOf(idAt(at)))
                emit m_bar->collapseGroup(g->id, false);
            return;
        }
        const int i = cellAt(e->position());
        if (i >= 0)
            emit m_bar->editFeature(idAt(i));
    }
    void leaveEvent(QEvent*) override
    {
        m_hover = -1;
        update();
        told();
    }
    // The branch whose swoop or name is at p, or empty.
    std::string branchAt(QPoint p) const
    {
        for (const auto& [r, id] : m_labelBranch)
            if (r.contains(p))
                return id;
        for (const auto& [path, id] : m_swoops)
            if (path.contains(QPointF(p)))
                return id;
        return {};
    }
    void contextMenuEvent(QContextMenuEvent* e) override
    {
        if (m_position && positionRect().contains(e->pos())) {   // Fusion's Position marker: what it offers
            QMenu menu(this);
            menu.setObjectName("timeline:position_menu");
            menu.addAction(theme::icon("capture-position"), tr("Capture Position"), this, [this] { emit m_bar->capturePosition(); });
            menu.addAction(theme::icon("revert-position"), tr("Revert"), this, [this] { emit m_bar->revertPosition(); });
            execBindableMenu(menu, e->globalPos(), "timeline");
            return;
        }
        // A branch's swoop or name: what a branch can do (Delete without hunting for one of its features).
        if (const std::string bid = cellAt(e->pos()) < 0 ? branchAt(e->pos()) : std::string(); !bid.empty() && m_r) {
            const cc::doc::Branch* b = m_r->definition->branch(bid);
            QString config;
            for (const BranchRow& br : m_branchRows)
                if (br.id == bid)
                    config = br.configuration;
            QMenu menu(this);
            menu.setObjectName("timeline:branch_menu");
            if (!config.isEmpty() && m_r->definition->activeBranch() != bid)
                menu.addAction(tr("Switch to %1").arg(config), this, [this, config] { emit m_bar->activateConfiguration(config); });
            menu.addAction(tr("Rename Branch..."), this, [this, bid] { emit m_bar->renameBranch(bid); });
            menu.addSeparator();
            menu.addAction(theme::icon("delete"), tr("Delete Branch %1").arg(b ? QString::fromStdString(b->name) : QString()), this,
                           [this, bid] { emit m_bar->deleteBranch(bid); });
            execBindableMenu(menu, e->globalPos(), "timeline");
            return;
        }
        const int i = cellAt(e->pos());
        if (i < 0) {
            if (!m_r || count() == 0)
                return;
            QMenu menu(this);
            menu.addAction(tr("New Branch From the End..."), this, [this] { emit m_bar->branchFrom(std::string()); });
            execBindableMenu(menu, e->globalPos(), "timeline");
            return;
        }
        if (!m_sel.count(idAt(i))) {
            m_sel = {idAt(i)};
            m_anchor = idAt(i);
        }
        update();
        told();
        const auto f = m_r->definition->features[size_t(i)];
        const std::string id = f->id;
        QMenu menu(this);
        if (const auto* g = groupOf(id)) {
            const std::string gid = g->id;
            menu.addAction(g->collapsed ? tr("Expand Group") : tr("Collapse Group"), this, [this, gid, shut = !g->collapsed] { emit m_bar->collapseGroup(gid, shut); });
            menu.addAction(tr("Ungroup"), this, [this, gid] { emit m_bar->ungroup(gid); });
            menu.addSeparator();
        }
        if (m_sel.size() > 1) {
            // Several selected: what applies to them all.
            const auto ids = selectedInOrder();
            menu.addAction(tr("Group"), this, [this, ids] { emit m_bar->groupFeatures(ids); });
            menu.addAction(tr("Suppress Features"), this, [this, ids] { emit m_bar->suppressFeatures(ids, true); });
            menu.addAction(tr("Unsuppress Features"), this, [this, ids] { emit m_bar->suppressFeatures(ids, false); });
            menu.addSeparator();
            menu.addAction(theme::icon("delete"), tr("Delete %1 Features").arg(ids.size()), this, [this] { deleteSelected(); })->setProperty("keybindName", "Delete Selected Features");
            execBindableMenu(menu, e->globalPos(), "timeline");
            return;
        }
        menu.addAction(theme::icon(iconFor(f->type)), f->type == "sketch" ? tr("Edit Sketch") : tr("Edit Feature"), this,
                       [this, id] { emit m_bar->editFeature(id); });
        if (f->type == "joint") {
            const bool locked = f->data.value("locked", false);
            menu.addAction(theme::icon(locked ? "joint-unlock" : "joint-lock"), locked ? tr("Unlock") : tr("Lock"), this,
                           [this, id, locked] { emit m_bar->lockJoint(id, !locked); });
        }
        menu.addAction(tr("Roll History Marker Here"), this, [this, id] { emit m_bar->rollbackTo(id); });
        menu.addSeparator();
        // A branch of the timeline: off a main feature; a branch's own feature has its branch's entries.
        if (f->branch.empty()) {
            menu.addAction(tr("Branch From Here..."), this, [this, id] { emit m_bar->branchFrom(id); });
        } else {
            const std::string bid = f->branch;
            menu.addAction(tr("Rename Branch..."), this, [this, bid] { emit m_bar->renameBranch(bid); });
            menu.addAction(tr("Delete Branch"), this, [this, bid] { emit m_bar->deleteBranch(bid); });
        }
        menu.addSeparator();
        // A warning (amber): set aside, as it reads now (a new one shows again); one set aside: back. Errors can't be.
        if (i < int(m_r->records.size())) {
            const auto& rec = m_r->records[size_t(i)];
            if (rec.status == Status::Warning)
                menu.addAction(tr("Disregard Warning"), this, [this, id] { emit m_bar->disregardWarning(id, true); });
            if (!rec.disregarded.empty())
                menu.addAction(tr("Show Disregarded Warning"), this, [this, id] { emit m_bar->disregardWarning(id, false); });
        }
        menu.addAction(f->suppressed ? tr("Unsuppress Feature") : tr("Suppress Feature"), this,
                       [this, id, s = !f->suppressed] { emit m_bar->suppressFeature(id, s); });
        menu.addAction(tr("Rename"), this, [this, id] { emit m_bar->renameRequested(id); });
        menu.addSeparator();
        menu.addAction(theme::icon("delete"), tr("Delete"), this, [this, id] { emit m_bar->deleteFeature(id); });
        execBindableMenu(menu, e->globalPos(), "timeline");
    }

private:
    TimelineBar* m_bar;
    bool m_position = false;   // moves not captured: the Position marker shown
    cc::doc::RegenResultPtr m_r;
    struct BranchRow {
        std::string id;
        QString name, configuration;
        int row = 1, point = -1, startCol = 0, endCol = 0;
        bool active = false;
    };
    std::vector<BranchRow> m_branchRows;
    QHash<QString, QPointer<QAction>> m_actions;   // the ribbon's, by command id
    std::vector<int> m_row, m_col;
    std::vector<char> m_in;   // in the timeline the active configuration builds
    int m_rows = 1, m_mainCols = 0;
    std::vector<std::pair<QRect, QString>> m_labels;
    std::vector<std::pair<QRect, std::string>> m_labelBranch;          // branch names drawn: where, and the branch
    std::vector<std::pair<QPainterPath, std::string>> m_swoops;        // each branch's swoop, widened: for right-clicks   // branch names drawn: where, and the configuration a click makes active
    std::vector<char> m_hidden;
    std::vector<int> m_groupHead, m_visibleBefore;
    int m_hover = -1, m_pressCell = -1, m_dragFeature = -1, m_dropGap = -1;
    std::set<std::string> m_sel;   // selected features (ids: they survive regenerations)
    std::set<std::string> m_told;  // the selection last told (selectionChanged)
    bool m_outsidePress = false;   // a left press outside: a click (not a drag) ends the selection
    QPointF m_outsideAt;
    void told()
    {
        setProperty("keybindNativeEnabled", !m_sel.empty());
        if (m_sel == m_told)
            return;
        m_told = m_sel;
        emit m_bar->selectionChanged(selectedInOrder());
    }
    std::string m_anchor;          // where a Shift+click run starts
    QPointF m_press;
    bool m_dragMarker = false;
    int m_markerDragX = 0;
};

bool TimelineBar::hasSelection() const { return m_strip->hasSelection(); }
void TimelineBar::selectedContextMenu() { m_strip->selectedContextMenu(); }

TimelineBar::TimelineBar(QWidget* parent) : QWidget(parent)
{
    setObjectName("timeline");
    setAttribute(Qt::WA_StyledBackground);
    setFixedHeight(42);
    auto* h = new QHBoxLayout(this);
    h->setContentsMargins(8, 2, 8, 2);
    h->setSpacing(0);
    auto button = [&](const QString& icon, const QString& tip) {
        auto* b = new QToolButton(this);
        b->setIcon(theme::icon(icon));
        b->setIconSize(QSize(16, 16));
        b->setFixedSize(24, 24);
        b->setAutoRaise(true);
        b->setToolTip(tip);
        h->addWidget(b);
        return b;
    };
    connect(button("tl-first", tr("Go to Beginning")), &QToolButton::clicked, this, [this] {
        if (m_strip->count() > 0)
            emit rollbackTo(m_strip->idAt(0));
    });
    connect(button("tl-prev", tr("Step Back")), &QToolButton::clicked, this, [this] { step(-1); });
    m_play = button("tl-play", tr("Play"));
    connect(m_play, &QToolButton::clicked, this, [this] {
        // Step forward to the end, a feature at a time.
        auto* t = new QTimer(this);
        connect(t, &QTimer::timeout, this, [this, t] {
            if (m_strip->active() >= m_strip->count()) {
                t->deleteLater();
                return;
            }
            step(1);
        });
        t->start(350);
    });
    connect(button("tl-next", tr("Step Forward")), &QToolButton::clicked, this, [this] { step(1); });
    connect(button("tl-last", tr("Go to End")), &QToolButton::clicked, this, [this] { emit rollbackTo({}); });
    h->addSpacing(10);

    auto* scroll = new QScrollArea(this);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    scroll->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_strip = new TimelineStrip(this);
    scroll->setWidget(m_strip);
    h->addWidget(scroll, 1);

    auto* gear = button("gear", tr("Timeline Settings"));
    gear->setPopupMode(QToolButton::InstantPopup);
    auto* menu = new QMenu(gear);
    m_settingsMenu = menu;
    menu->setObjectName("timeline:settings");
    gear->setMenu(menu);
}

void TimelineBar::setComponentColorsAction(QAction* action) { m_settingsMenu->addAction(action); }

void TimelineBar::setResult(cc::doc::RegenResultPtr r) { m_strip->setResult(std::move(r)); }

void TimelineBar::setPositionPending(bool pending) { m_strip->setPositionPending(pending); }

void TimelineBar::setRows(int rows)
{
    // A row more for each branch.
    setFixedHeight(42 + std::max(0, rows - 1) * kRowH);
}

void TimelineBar::step(int delta)
{
    const int active = m_strip->active() + delta, n = m_strip->count();
    if (n == 0)
        return;
    if (active >= n)
        emit rollbackTo({});
    else
        emit rollbackTo(m_strip->idAt(std::clamp(active - 1, 0, n - 1)));
}

} // namespace cc::ui
