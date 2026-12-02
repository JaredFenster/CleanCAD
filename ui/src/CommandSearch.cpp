#include "cc/ui/CommandSearch.h"

#include "cc/ui/Theme.h"

#include <QAction>
#include <QApplication>
#include <QKeyEvent>
#include <QLineEdit>
#include <QListWidget>
#include <QPainter>
#include <QPointer>
#include <QRegularExpression>
#include <QScreen>
#include <QSettings>
#include <QStyledItemDelegate>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <map>

namespace cc::ui {

namespace {

constexpr int kWidth = 460;
constexpr int kRow = 30;
constexpr int kHeader = 24;
constexpr int kVisibleRows = 10;
constexpr int kMaxRecent = 6;
const char* const kRecentKey = "commandSearch/recent";

constexpr int kActionRole = Qt::UserRole;      // a command's row: its action (headers have none)
constexpr int kKeyRole = Qt::UserRole + 1;     // its shortcut, as shown

QString cleanText(const QAction* a)
{
    QString s = a->text();
    s.remove('&');
    return s;
}

// The words Fusion and SolidWorks people reach for, by command id.
const QString& keywordsOf(const QString& id)
{
    static const std::map<QString, QString> words = {
        {"extrude", "pad boss cut pull"},
        {"revolve", "lathe turn"},
        {"sweep", "pipe"},
        {"loft", "blend"},
        {"hole", "counterbore countersink cbore csink tap drill"},
        {"thread", "tap"},
        {"fillet", "round blend"},
        {"chamfer", "bevel"},
        {"shell", "hollow"},
        {"press_pull", "offset face push"},
        {"combine", "boolean join subtract intersect merge union"},
        {"draft", "taper"},
        {"thicken", "offset surface"},
        {"change_parameters", "variables equations dimensions"},
        {"sketch_dimension", "smart dimension size"},
        {"trim", "cut"},
        {"project", "convert entities include"},
        {"offset", "parallel copy"},
    };
    static const QString none;
    const auto it = words.find(id);
    return it != words.end() ? it->second : none;
}

// How well a query matches a name: higher is better, negative is not at all.
int matchScore(const QString& query, const QString& name, const QString& keywords)
{
    const QString q = query.trimmed().toLower(), n = name.toLower();
    if (q.isEmpty())
        return 0;
    if (n == q)
        return 1000;
    if (n.startsWith(q))
        return 900;
    const QStringList words = n.split(QRegularExpression("[^a-z0-9]+"), Qt::SkipEmptyParts);
    for (const QString& w : words)
        if (w.startsWith(q))
            return 800;
    // Its initials: "cp" Change Parameters, "cdc" Center Diameter Circle.
    QString initials;
    for (const QString& w : words)
        initials += w[0];
    if (q.size() >= 2 && initials.startsWith(q))
        return 750;
    // Several words, each the start of one of its words: "circ dia".
    const QStringList parts = q.split(QRegularExpression("\\s+"), Qt::SkipEmptyParts);
    if (parts.size() > 1) {
        bool all = true;
        for (const QString& p : parts)
            all = all && std::any_of(words.begin(), words.end(), [&](const QString& w) { return w.startsWith(p); });
        if (all)
            return 700;
    }
    // A word another CAD program calls it beats the same letters inside a word of its name ("boss": Extrude, then Emboss).
    for (const QString& w : keywords.split(' ', Qt::SkipEmptyParts))
        if (w.startsWith(q))
            return 650;
    if (n.contains(q))
        return 600;
    // Its letters in order, a typing slip's worth: the closer together the better.
    if (q.size() >= 3) {
        int from = 0, first = -1, last = -1;
        for (const QChar c : q) {
            const int at = int(n.indexOf(c, from));
            if (at < 0)
                return -1;
            if (first < 0)
                first = at;
            last = at;
            from = at + 1;
        }
        const int gaps = last - first + 1 - int(q.size());
        if (gaps <= int(q.size()) + 3)
            return 300 - gaps;
    }
    return -1;
}

QStringList recentIds()
{
    return QSettings().value(kRecentKey).toStringList();
}

void remember(const QString& id)
{
    QStringList ids = recentIds();
    ids.removeAll(id);
    ids.prepend(id);
    while (ids.size() > kMaxRecent * 2)   // (some may not be on offer at the time)
        ids.removeLast();
    QSettings().setValue(kRecentKey, ids);
}

// A row: the command's icon and name, then where it lives and its key, dimmed.
class RowDelegate : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;

    QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const override
    {
        return {option.rect.width(), index.data(kActionRole).isValid() ? kRow : kHeader};
    }

    void paint(QPainter* p, const QStyleOptionViewItem& option, const QModelIndex& index) const override
    {
        const theme::Palette& pal = theme::pal();
        const QRect r = option.rect;
        p->save();
        const bool isRow = index.data(kActionRole).isValid();
        const QString text = index.data(Qt::DisplayRole).toString();
        if (!isRow) {   // a heading, or that nothing matched
            QFont f = option.font;
            f.setPointSizeF(f.pointSizeF() * 0.9);
            p->setFont(f);
            p->setPen(pal.textDim);
            p->drawText(r.adjusted(10, 0, -10, 0), Qt::AlignVCenter | Qt::AlignLeft, text);
            p->restore();
            return;
        }
        if (option.state & QStyle::State_Selected)
            p->fillRect(r, pal.menuSelected);
        const QIcon icon = index.data(Qt::DecorationRole).value<QIcon>();
        icon.paint(p, QRect(r.left() + 8, r.top() + (r.height() - 20) / 2, 20, 20));
        int right = r.right() - 10;
        // Its key, in a small box.
        const QString key = index.data(kKeyRole).toString();
        if (!key.isEmpty()) {
            const int w = option.fontMetrics.horizontalAdvance(key) + 10;
            const QRect box(right - w, r.top() + (r.height() - 18) / 2, w, 18);
            p->setRenderHint(QPainter::Antialiasing);
            p->setPen(pal.fieldBorder);
            p->setBrush(Qt::NoBrush);
            p->drawRoundedRect(QRectF(box).adjusted(0.5, 0.5, -0.5, -0.5), 2, 2);
            p->setPen(pal.textDim);
            p->drawText(box, Qt::AlignCenter, key);
            right = box.left() - 10;
        }
        const QString where = index.data(Qt::ToolTipRole).toString();
        const int nameLeft = r.left() + 36;
        const int nameWidth = option.fontMetrics.horizontalAdvance(text);
        if (!where.isEmpty()) {
            p->setPen(pal.textDim);
            const int room = right - (nameLeft + nameWidth + 12);
            if (room > 20)
                p->drawText(QRect(nameLeft + nameWidth + 12, r.top(), room, r.height()), Qt::AlignVCenter | Qt::AlignRight,
                            option.fontMetrics.elidedText(where, Qt::ElideLeft, room));
        }
        p->setPen(pal.text);
        p->drawText(QRect(nameLeft, r.top(), right - nameLeft, r.height()), Qt::AlignVCenter | Qt::AlignLeft,
                    option.fontMetrics.elidedText(text, Qt::ElideRight, right - nameLeft));
        p->restore();
    }
};

} // namespace

CommandSearch::CommandSearch(QWidget* parent) : QFrame(parent, Qt::Popup | Qt::FramelessWindowHint | Qt::NoDropShadowWindowHint)
{
    setObjectName("search:popup");
    auto* v = new QVBoxLayout(this);
    v->setContentsMargins(1, 1, 1, 1);
    v->setSpacing(0);
    m_field = new QLineEdit(this);
    m_field->setObjectName("search:field");
    m_field->setPlaceholderText(tr("Search commands"));
    m_field->setFixedHeight(34);
    m_field->installEventFilter(this);
    connect(m_field, &QLineEdit::textChanged, this, [this] { refill(); });
    v->addWidget(m_field);
    setFocusProxy(m_field);

    m_list = new QListWidget(this);
    m_list->setObjectName("search:list");
    m_list->viewport()->setObjectName("search:list_view");
    m_list->setItemDelegate(new RowDelegate(m_list));
    m_list->setFocusPolicy(Qt::NoFocus);
    m_list->setMouseTracking(true);
    m_list->setUniformItemSizes(false);
    m_list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_list->setSelectionMode(QAbstractItemView::SingleSelection);
    // Under the mouse is the one Enter would run, as a menu's.
    connect(m_list, &QListWidget::itemEntered, this, [this](QListWidgetItem* it) {
        // The list scrolling under a mouse that hasn't moved isn't a hover: the keys chose the row.
        if (m_keyMoved.isValid() && m_keyMoved.elapsed() < 300)
            return;
        if (it->data(kActionRole).isValid())
            m_list->setCurrentItem(it);
    });
    connect(m_list, &QListWidget::itemClicked, this, [this](QListWidgetItem* it) { runItem(it); });
    v->addWidget(m_list);
    setFixedWidth(kWidth);
}

void CommandSearch::applyStyle()
{
    const theme::Palette& p = theme::pal();
    setStyleSheet(QStringLiteral(
        "#search\\:popup { background: %1; border: 1px solid %2; }"
        "#search\\:field { background: %3; border: none; border-bottom: 1px solid %2; padding: 0 10px; color: %4; }"
        "#search\\:list { background: transparent; border: none; }")
                      .arg(p.menu.name(), p.menuBorder.name(), p.field.name(), p.text.name()));
}

void CommandSearch::open(std::vector<Entry> entries, bool sketchMode, const QPoint& at)
{
    m_entries = std::move(entries);
    m_sketchMode = sketchMode;
    applyStyle();
    {
        const QSignalBlocker block(m_field);
        m_field->clear();
    }
    refill();

    // The box under the cursor, all of it (at its tallest) on the screen, so typing doesn't move it.
    const int tallest = 2 + m_field->height() + kVisibleRows * kRow;
    QPoint pos(at.x() - kWidth / 2, at.y() - m_field->height() / 2);
    if (const QScreen* s = QGuiApplication::screenAt(at)) {
        const QRect g = s->availableGeometry();
        pos.setX(std::clamp(pos.x(), g.left(), std::max(g.left(), g.right() - kWidth)));
        pos.setY(std::clamp(pos.y(), g.top(), std::max(g.top(), g.bottom() - tallest)));
    }
    move(pos);
    show();
    raise();
    m_field->setFocus(Qt::PopupFocusReason);
}

QListWidgetItem* CommandSearch::addRow(const Entry& e)
{
    auto* it = new QListWidgetItem(e.action->icon(), cleanText(e.action), m_list);
    it->setData(kActionRole, QVariant::fromValue(static_cast<QObject*>(e.action)));
    it->setData(kKeyRole, e.action->shortcut().toString(QKeySequence::NativeText));
    it->setToolTip(e.where);
    it->setSizeHint({0, kRow});
    return it;
}

void CommandSearch::refill()
{
    m_list->clear();
    auto header = [this](const QString& text) {
        auto* it = new QListWidgetItem(text, m_list);
        it->setFlags(Qt::NoItemFlags);
        it->setSizeHint({0, kHeader});
    };
    const QStringList recent = recentIds();
    const QString query = m_field->text();
    if (query.trimmed().isEmpty()) {
        // What was used last, then everything.
        std::vector<const Entry*> last;
        for (const QString& id : recent)
            for (const Entry& e : m_entries)
                if (int(last.size()) < kMaxRecent && e.action->objectName() == id && (!m_sketchMode || e.sketch || !std::any_of(
                        m_entries.begin(), m_entries.end(), [&](const Entry& o) { return o.sketch && o.action->objectName() == id; })))
                    last.push_back(&e);
        if (!last.empty()) {
            header(tr("Recent"));
            for (const Entry* e : last)
                addRow(*e);
            header(tr("All Commands"));
        }
        std::vector<const Entry*> all;
        for (const Entry& e : m_entries)
            all.push_back(&e);
        std::sort(all.begin(), all.end(), [this](const Entry* a, const Entry* b) {
            if (m_sketchMode && a->sketch != b->sketch)
                return a->sketch;
            return QString::localeAwareCompare(cleanText(a->action), cleanText(b->action)) < 0;
        });
        for (const Entry* e : all)
            addRow(*e);
    } else {
        struct Hit {
            const Entry* entry;
            int score;
        };
        std::vector<Hit> hits;
        for (const Entry& e : m_entries) {
            int score = matchScore(query, cleanText(e.action), keywordsOf(e.action->objectName()));
            if (score < 0)
                continue;
            // Among matches as good: the ones used lately, and a sketch's own while in one.
            const int rank = int(recent.indexOf(e.action->objectName()));
            if (rank >= 0)
                score += std::max(1, 20 - rank);
            if (m_sketchMode && e.sketch)
                score += 25;
            hits.push_back({&e, score});
        }
        std::stable_sort(hits.begin(), hits.end(), [](const Hit& a, const Hit& b) {
            if (a.score != b.score)
                return a.score > b.score;
            return cleanText(a.entry->action).size() < cleanText(b.entry->action).size();
        });
        for (const Hit& h : hits)
            addRow(*h.entry);
        if (hits.empty())
            header(tr("No command matches"));
    }
    for (int i = 0; i < m_list->count(); ++i)
        if (m_list->item(i)->data(kActionRole).isValid()) {
            m_list->setCurrentRow(i);
            break;
        }
    m_list->scrollToTop();
    fitHeight();
}

void CommandSearch::fitHeight()
{
    int h = 0, rows = 0;
    for (int i = 0; i < m_list->count() && rows < kVisibleRows; ++i, ++rows)
        h += m_list->item(i)->sizeHint().height();
    m_list->setFixedHeight(h);
    setFixedHeight(2 + m_field->height() + h);
}

void CommandSearch::moveCurrent(int by)
{
    const int n = m_list->count();
    if (n == 0)
        return;
    int at = m_list->currentRow();
    m_keyMoved.start();
    // (Past the headings, round the ends.)
    for (int tried = 0; tried < n; ++tried) {
        at = (at + (by > 0 ? 1 : -1) + n) % n;
        if (m_list->item(at)->data(kActionRole).isValid()) {
            m_list->setCurrentRow(at);
            m_list->scrollToItem(m_list->item(at));
            return;
        }
    }
}

void CommandSearch::runCurrent()
{
    if (QListWidgetItem* it = m_list->currentItem())
        runItem(it);
}

void CommandSearch::runItem(QListWidgetItem* item)
{
    QPointer<QAction> a = qobject_cast<QAction*>(item->data(kActionRole).value<QObject*>());
    if (!a)
        return;
    remember(a->objectName());
    hide();
    // (Once the popup has let go of the input: the command may open its own.)
    QTimer::singleShot(0, this, [a] {
        if (a && a->isEnabled())
            a->trigger();
    });
}

bool CommandSearch::eventFilter(QObject* o, QEvent* e)
{
    if (o != m_field || e->type() != QEvent::KeyPress)
        return QFrame::eventFilter(o, e);
    auto* k = static_cast<QKeyEvent*>(e);
    switch (k->key()) {
    case Qt::Key_Down:
    case Qt::Key_Tab:
        moveCurrent(1);
        return true;
    case Qt::Key_Up:
    case Qt::Key_Backtab:
        moveCurrent(-1);
        return true;
    case Qt::Key_PageDown:
    case Qt::Key_PageUp:
        for (int i = 0; i < kVisibleRows - 1; ++i)
            moveCurrent(k->key() == Qt::Key_PageDown ? 1 : -1);
        return true;
    case Qt::Key_Return:
    case Qt::Key_Enter:
        runCurrent();
        return true;
    case Qt::Key_Escape:
        hide();
        return true;
    default:
        // (The S that opened it, held down, isn't a search for "ssss".)
        return k->isAutoRepeat() && m_field->text().isEmpty();
    }
}

} // namespace cc::ui
