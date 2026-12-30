#include "cc/ui/Ribbon.h"
#include "cc/ui/KeyBindings.h"

#include "cc/ui/Theme.h"

#include <QApplication>
#include <QHash>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDrag>
#include <QDragEnterEvent>
#include <QMimeData>
#include <QPainter>
#include <QPointer>
#include <QTimer>

#include <functional>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QKeySequenceEdit>
#include <QLabel>
#include <QMenu>
#include <QMouseEvent>
#include <QPushButton>
#include <QSettings>
#include <QScrollArea>
#include <QStackedWidget>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>

namespace cc::ui {

namespace {

int iconSize() { return theme::interfaceOptions().iconSize; }
int buttonHeight() { return iconSize() + (theme::interfaceOptions().labels ? 24 : 12); }

void styleButton(QToolButton* button, QAction* action)
{
    const auto& options = theme::interfaceOptions();
    QString label = action->text().remove('&').remove(QStringLiteral("..."));
    static const QHash<QString, QString> shortLabels{
        {"create_sketch", QObject::tr("Sketch")}, {"change_parameters", QObject::tr("Parameters")},
        {"new_component", QObject::tr("Component")}, {"insert_derive", QObject::tr("Derive")},
        {"insert_sketch_from_assembly", QObject::tr("Ref. Sketch")},
        {"axis_through_cylinder_cone_torus", QObject::tr("Axis")}, {"section_analysis", QObject::tr("Section")},
        {"point_at_vertex", QObject::tr("Vertex Point")}, {"plane_at_angle", QObject::tr("Angle Plane")},
        {"rectangular_pattern", QObject::tr("Rect. Pattern")}, {"circular_pattern", QObject::tr("Circ. Pattern")},
        {"finish_sketch", QObject::tr("Finish Sketch")}};
    if (shortLabels.contains(action->objectName())) label = shortLabels.value(action->objectName());
    const int width = options.labels ? std::clamp(button->fontMetrics().horizontalAdvance(label) + 12, 46, 100) : iconSize() + 14;
    button->setIconSize(QSize(iconSize(), iconSize()));
    button->setToolButtonStyle(options.labels ? Qt::ToolButtonTextUnderIcon : Qt::ToolButtonIconOnly);
    button->setText(button->fontMetrics().elidedText(label, Qt::ElideRight, width - 10));
    button->setFixedSize(width, buttonHeight());
}

QString tipFor(const QAction* a)
{
    QString t = QStringLiteral("<b>%1</b>").arg(a->text().remove('&'));
    if (!a->shortcut().isEmpty())
        t += QStringLiteral("&nbsp;&nbsp;<span style='color:%2'>%1</span>").arg(a->shortcut().toString(), theme::pal().tooltipKey.name());
    if (!a->statusTip().isEmpty())
        t += "<br>" + a->statusTip();
    if (a->property("pending").toBool())
        t += QStringLiteral("<br><span style='color:%1'>Coming in a later phase</span>").arg(theme::pal().disabled.name());
    return t;
}

// A dropdown as Fusion draws it: square, hanging from the toolbar, no shadow.
QMenu* dropdown(QWidget* parent)
{
    auto* m = new QMenu(parent);
    m->setObjectName("ribbonMenu");
    m->setWindowFlags(m->windowFlags() | Qt::NoDropShadowWindowHint);
    return m;
}

} // namespace

// ---- Group ----------------------------------------------------------------------------------

RibbonGroup::RibbonGroup(const QString& key, const QString& caption, QWidget* parent) : QWidget(parent), m_key(key)
{
    auto* v = new QVBoxLayout(this);
    v->setContentsMargins(5, 4, 5, 1);
    v->setSpacing(0);
    m_icons = new QHBoxLayout;
    m_icons->setSpacing(2);
    m_icons->setContentsMargins(0, 0, 0, 0);
    m_bigRow = new QHBoxLayout;
    m_bigRow->setSpacing(2);
    m_bigRow->setContentsMargins(0, 0, 0, 0);
    m_icons->addLayout(m_bigRow);
    v->addLayout(m_icons, 1);
    m_caption = new QToolButton(this);
    m_caption->setText(caption + QStringLiteral(" ▾"));
    m_caption->setObjectName("ribbonCaption");
    m_caption->setToolButtonStyle(Qt::ToolButtonTextOnly);
    m_menu = dropdown(this);
    m_menu->installEventFilter(this);
    connect(m_caption, &QToolButton::clicked, this, &RibbonGroup::popupMenu);
    v->addWidget(m_caption, 0, Qt::AlignHCenter);
    // The bar's icons drag to reorder (here) or move (into another group of the tab).
    setAcceptDrops(true);
    m_dropMark = new QWidget(this);
    m_dropMark->setObjectName("ribbonDropMark");
    m_dropMark->setAttribute(Qt::WA_StyledBackground);
    m_dropMark->setStyleSheet(QStringLiteral("background: %1;").arg(theme::pal().accent.name()));
    m_dropMark->setFixedSize(2, buttonHeight());
    m_dropMark->hide();
}

namespace {
constexpr char kCommandMime[] = "application/x-cleancad-command";
// A drop's change to the bar, made once the drag is over (the drag's source button is rebuilt).
std::function<void()> g_afterDrag;
}

void RibbonGroup::savePins()
{
    QStringList ids;
    for (QAction* p : m_pinned)
        ids << p->objectName();
    QSettings().setValue(settingsKey(), ids);
}

void RibbonGroup::placePinned(QAction* a, int index)
{
    if (!m_all.contains(a))
        m_all.push_back(a);
    const int at = int(m_pinned.indexOf(a));
    if (at >= 0) {
        m_pinned.removeAt(at);
        if (at < index)
            --index;
    }
    m_pinned.insert(std::clamp(index, 0, int(m_pinned.size())), a);
    savePins();
    rebuild();
}

int RibbonGroup::dropIndex(const QPoint& pos) const
{
    // Before the first icon whose middle is right of the cursor.
    int i = 0;
    for (; i < m_bigRow->count(); ++i)
        if (QWidget* w = m_bigRow->itemAt(i)->widget(); w && pos.x() < w->geometry().center().x())
            break;
    return i;
}

void RibbonGroup::dragEnterEvent(QDragEnterEvent* e)
{
    if (e->mimeData()->hasFormat(kCommandMime))
        e->acceptProposedAction();
}

void RibbonGroup::dragMoveEvent(QDragMoveEvent* e)
{
    if (!e->mimeData()->hasFormat(kCommandMime))
        return;
    e->acceptProposedAction();
    const int i = dropIndex(e->position().toPoint());
    int x = 0;
    if (m_bigRow->count() == 0)
        x = m_bigRow->geometry().left();
    else if (i < m_bigRow->count())
        x = m_bigRow->itemAt(i)->widget()->geometry().left() - 2;
    else
        x = m_bigRow->itemAt(m_bigRow->count() - 1)->widget()->geometry().right() + 1;
    m_dropMark->move(x, m_bigRow->geometry().top());
    m_dropMark->show();
    m_dropMark->raise();
}

void RibbonGroup::dragLeaveEvent(QDragLeaveEvent*) { m_dropMark->hide(); }

void RibbonGroup::dropEvent(QDropEvent* e)
{
    m_dropMark->hide();
    if (!e->mimeData()->hasFormat(kCommandMime))
        return;
    const QString id = QString::fromUtf8(e->mimeData()->data(kCommandMime));
    auto* srcW = qobject_cast<QWidget*>(e->source());
    auto* from = srcW ? qobject_cast<RibbonGroup*>(srcW->parentWidget()) : nullptr;
    QAction* a = nullptr;
    for (QAction* x : (from ? from->m_pinned : m_pinned))
        if (x->objectName() == id)
            a = x;
    if (!a)
        return;
    const int index = dropIndex(e->position().toPoint());
    e->acceptProposedAction();
    QPointer<RibbonGroup> self(this), src(from);
    g_afterDrag = [self, src, a, index] {
        if (src && src != self) {
            src->m_pinned.removeAll(a);
            src->savePins();
            src->rebuild();
        }
        if (self)
            self->placePinned(a, index);
    };
}

QString RibbonGroup::settingsKey() const { return QStringLiteral("ribbon/pins/") + m_key; }

void RibbonGroup::addBig(QAction* a)
{
    m_all.push_back(a);
    m_defaults.push_back(a);
    m_menu->addAction(a);
}

void RibbonGroup::addMenu(QAction* a)
{
    m_all.push_back(a);
    m_menu->addAction(a);
}

QMenu* RibbonGroup::addSubmenu(const QString& title, const QString& icon)
{
    QMenu* sub = m_menu->addMenu(title);
    sub->setObjectName("ribbonMenu");
    sub->setWindowFlags(sub->windowFlags() | Qt::NoDropShadowWindowHint);
    if (!icon.isEmpty())
        sub->setIcon(theme::icon(icon));
    sub->installEventFilter(this);
    return sub;
}

void RibbonGroup::addSeparator() { m_menu->addSeparator(); }

void RibbonGroup::addSmall(const QList<QAction*>& actions, int rows)
{
    auto* grid = new QGridLayout;
    grid->setSpacing(1);
    grid->setContentsMargins(0, 2, 0, 0);
    const int cols = (int(actions.size()) + rows - 1) / rows;
    for (int i = 0; i < actions.size(); ++i) {
        auto* b = new QToolButton(this);
        b->setDefaultAction(actions[i]);
        b->setIconSize(QSize(20, 20));
        b->setFixedSize(26, 24);
        b->setAutoRaise(true);
        b->setToolTip(tipFor(actions[i]));
        b->setContextMenuPolicy(Qt::CustomContextMenu);
        QAction* a = actions[i];
        connect(b, &QToolButton::customContextMenuRequested, this,
                [this, b, a](const QPoint& p) { contextFor(a, b->mapToGlobal(p)); });
        grid->addWidget(b, i / cols, i % cols);
        m_menu->addAction(actions[i]);
    }
    m_icons->addLayout(grid);
}

void RibbonGroup::finish()
{
    // The pins the user chose, else the defaults.
    QSettings s;
    if (s.contains(settingsKey())) {
        const QStringList ids = s.value(settingsKey()).toStringList();
        m_pinned.clear();
        for (const QString& id : ids) {
            QAction* found = nullptr;
            for (QAction* a : m_all)
                if (a->objectName() == id)
                    found = a;
            if (!found)   // pinned from a fly-out
                for (QMenu* sub : m_menu->findChildren<QMenu*>())
                    for (QAction* a : sub->actions())
                        if (a->objectName() == id)
                            found = a;
            if (found && !m_pinned.contains(found)) {
                if (!m_all.contains(found))
                    m_all.push_back(found);
                m_pinned.push_back(found);
            }
        }
    } else {
        m_pinned = m_defaults;
    }
    rebuild();
}

bool RibbonGroup::isPinned(QAction* a) const { return m_pinned.contains(a); }

void RibbonGroup::removeCommand(QAction* a)
{
    if (!m_all.contains(a)) return;
    m_all.removeAll(a);
    m_defaults.removeAll(a);
    m_pinned.removeAll(a);
    m_menu->removeAction(a);
    savePins();
    rebuild();
}

void RibbonGroup::setPinned(QAction* a, bool pinned)
{
    if (!m_all.contains(a))
        m_all.push_back(a);
    if (pinned && !m_pinned.contains(a)) {
        m_pinned.push_back(a);   // at the end, as Fusion adds them
    } else if (!pinned) {
        m_pinned.removeAll(a);
    }
    savePins();
    rebuild();
}

void RibbonGroup::rebuild()
{
    while (QLayoutItem* it = m_bigRow->takeAt(0)) {
        if (QWidget* w = it->widget()) {   // later: it may be the one being dragged
            w->hide();
            w->deleteLater();
        }
        delete it;
    }
    for (QAction* a : m_pinned) {
        auto* b = new QToolButton(this);
        b->setDefaultAction(a);
        styleButton(b, a);
        b->setAutoRaise(true);
        if (a->menu())
            b->setPopupMode(QToolButton::InstantPopup);
        b->setToolTip(tipFor(a));
        connect(a, &QAction::changed, b, [b, a] { styleButton(b, a); b->setToolTip(tipFor(a)); });
        b->setContextMenuPolicy(Qt::CustomContextMenu);
        connect(b, &QToolButton::customContextMenuRequested, this,
                [this, b, a](const QPoint& p) { contextFor(a, b->mapToGlobal(p)); });
        b->setProperty("ribbonCommand", a->objectName());
        b->setObjectName("ribbon:" + a->objectName());
        b->installEventFilter(this);   // dragging it reorders the bar
        m_bigRow->addWidget(b);
    }
}

void RibbonGroup::refreshStyle()
{
    m_dropMark->setFixedHeight(buttonHeight());
    rebuild();
}

void RibbonGroup::popupMenu()
{
    // Hanging from the toolbar's bottom edge, left-aligned with the group.
    QWidget* bar = this;
    while (bar && bar->objectName() != QLatin1String("ribbon"))
        bar = bar->parentWidget();
    const int y = bar ? bar->mapToGlobal(QPoint(0, bar->height() - 1)).y() : mapToGlobal(QPoint(0, height())).y();
    m_menu->popup(QPoint(mapToGlobal(QPoint(0, 0)).x(), y));
}

bool RibbonGroup::eventFilter(QObject* o, QEvent* e)
{
    // A bar icon dragged (past the start distance): picked up, to drop where it should go.
    if (auto* b = qobject_cast<QToolButton*>(o); b && b->property("ribbonCommand").isValid()) {
        auto* me = static_cast<QMouseEvent*>(e);
        if (e->type() == QEvent::MouseButtonPress && me->button() == Qt::LeftButton) {
            m_pressAt = me->position().toPoint();
            m_pressAction = b->defaultAction();
        } else if (e->type() == QEvent::MouseMove && (me->buttons() & Qt::LeftButton) && m_pressAction &&
                   (me->position().toPoint() - m_pressAt).manhattanLength() >= QApplication::startDragDistance()) {
            QAction* a = std::exchange(m_pressAction, nullptr);
            auto* drag = new QDrag(b);
            auto* mime = new QMimeData;
            mime->setData(kCommandMime, a->objectName().toUtf8());
            drag->setMimeData(mime);
            const qreal dpr = b->devicePixelRatioF();
            QPixmap pm = a->icon().pixmap(QSize(iconSize(), iconSize()), dpr);
            {
                QPainter p(&pm);   // a little see-through, as it's carried
                p.setCompositionMode(QPainter::CompositionMode_DestinationIn);
                p.fillRect(pm.rect(), theme::withAlpha(theme::kCoverage, 190 / 255.0));   // (its alpha alone counts)
            }
            drag->setPixmap(pm);
            drag->setHotSpot(QPoint(iconSize() / 2, iconSize() / 2));
            b->setDown(false);
            g_afterDrag = {};
            drag->exec(Qt::MoveAction);
            if (auto after = std::exchange(g_afterDrag, {}))
                QTimer::singleShot(0, after);   // out of this button's event: it is rebuilt
            return true;   // no click from it
        } else if (e->type() == QEvent::MouseButtonRelease) {
            m_pressAction = nullptr;
        }
    }
    // Right-click in a dropdown: the command's own menu (not running it).
    if (auto* menu = qobject_cast<QMenu*>(o)) {
        if (e->type() == QEvent::MouseButtonPress || e->type() == QEvent::MouseButtonRelease) {
            auto* me = static_cast<QMouseEvent*>(e);
            if (me->button() == Qt::RightButton) {
                if (e->type() == QEvent::MouseButtonPress)
                    if (QAction* a = menu->actionAt(me->position().toPoint()); a && !a->menu() && !a->isSeparator())
                        contextFor(a, me->globalPosition().toPoint());
                return true;
            }
        }
    }
    return QWidget::eventFilter(o, e);
}

void RibbonGroup::contextFor(QAction* a, const QPoint& at)
{
    QMenu ctx;
    const bool pinned = isPinned(a);
    ctx.addAction(pinned ? tr("Remove from Toolbar") : tr("Pin to Toolbar"), this, [this, a, pinned] { setPinned(a, !pinned); });
    ctx.addSeparator();
    ctx.addAction(tr("Change Keyboard Shortcut..."), this, [this, a] { shortcuts::edit(a, window()); });
    ctx.exec(at);
}

void RibbonGroup::setFinishStyle() { m_caption->setObjectName("ribbonCaptionFinish"); }

// ---- Tab ------------------------------------------------------------------------------------

RibbonTab::RibbonTab(const QString& key, QWidget* parent) : QWidget(parent), m_key(key)
{
    // Keep every pinned command reachable on laptops and at larger display scales, without
    // forcing the application's minimum width beyond the screen.
    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    auto* scroll = new QScrollArea(this);
    scroll->setObjectName("ribbonScroll");
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    auto* contents = new QWidget(scroll);
    m_layout = new QHBoxLayout(contents);
    scroll->setWidget(contents);
    outer->addWidget(scroll);
    m_layout->setContentsMargins(6, 0, 2, 0);
    m_layout->setSpacing(0);
}

RibbonGroup* RibbonTab::addGroup(const QString& caption)
{
    QLayoutItem* trailing = nullptr;
    if (m_layout->count() && m_layout->itemAt(m_layout->count() - 1)->spacerItem())
        trailing = m_layout->takeAt(m_layout->count() - 1);
    if (m_layout->count() > 0) {
        auto* line = new QFrame(this);
        line->setFrameShape(QFrame::VLine);
        line->setObjectName("ribbonSeparator");
        line->setFixedWidth(1);
        m_layout->addWidget(line);
    }
    auto* g = new RibbonGroup(m_key + "/" + caption.toLower(), caption, this);
    m_layout->addWidget(g);
    m_groups.push_back(g);
    if (trailing) m_layout->addItem(trailing);
    return g;
}

void RibbonTab::finish()
{
    for (RibbonGroup* g : m_groups)
        g->finish();
    // Stable left-aligned groups; extra space belongs to the model's working area.
    m_layout->addStretch(1);
}

// ---- Ribbon ---------------------------------------------------------------------------------

Ribbon::Ribbon(QWidget* parent) : QWidget(parent)
{
    setObjectName("ribbon");
    setAttribute(Qt::WA_StyledBackground);
    auto* v = new QVBoxLayout(this);
    v->setContentsMargins(0, 0, 0, 0);
    v->setSpacing(0);
    auto* tabs = new QWidget(this);
    tabs->setObjectName("ribbonTabs");
    tabs->setAttribute(Qt::WA_StyledBackground);
    tabs->setFixedHeight(26);
    m_tabRow = new QHBoxLayout(tabs);
    m_tabRow->setContentsMargins(8, 0, 6, 0);
    m_tabRow->setSpacing(2);
    m_tabRow->addStretch(1);
    v->addWidget(tabs);
    m_pages = new QStackedWidget(this);
    m_pages->setFixedHeight(std::max(48, buttonHeight()) + 30);
    v->addWidget(m_pages);
}

void Ribbon::refreshStyle()
{
    m_pages->setFixedHeight(std::max(48, buttonHeight()) + 30);
    for (RibbonGroup* group : findChildren<RibbonGroup*>()) group->refreshStyle();
    updateGeometry();
}

RibbonTab* Ribbon::addTab(const QString& name, bool contextual, int position)
{
    auto* page = new RibbonTab(name.toLower(), m_pages);
    m_pages->addWidget(page);
    auto* b = new QToolButton(this);
    b->setText(name.toUpper());
    b->setObjectName(contextual ? "ribbonTabContext" : "ribbonTab");
    b->setCheckable(true);
    b->setAutoRaise(true);
    if (position >= 0 && position < int(m_tabs.size())) {
        m_tabRow->insertWidget(m_tabRow->indexOf(m_tabs[position].button), b);
        m_tabs.insert(position, {page, b, contextual});
    } else {
        m_tabRow->insertWidget(m_tabRow->count() - 1, b);
        m_tabs.push_back({page, b, contextual});
    }
    connect(b, &QToolButton::clicked, this, [this, page] { setCurrent(page); });
    if (contextual)
        b->hide();
    if (m_tabs.size() == 1)
        setCurrent(page);
    return page;
}

void Ribbon::setCurrent(RibbonTab* tab)
{
    m_pages->setCurrentWidget(tab);
    for (Tab& t : m_tabs)
        t.button->setChecked(t.page == tab);
}

RibbonTab* Ribbon::current() const { return qobject_cast<RibbonTab*>(m_pages->currentWidget()); }

void Ribbon::setContextual(RibbonTab* tab, bool shown)
{
    for (Tab& t : m_tabs)
        if (t.page == tab) {
            t.button->setVisible(shown);
            if (shown) {
                if (!m_beforeContext || current() != tab)
                    m_beforeContext = current();
                setCurrent(tab);
            } else if (current() == tab) {
                setCurrent(m_beforeContext && tabShown(m_beforeContext) ? m_beforeContext : firstShown());
            }
        }
}

RibbonTab* Ribbon::firstShown() const
{
    for (const Tab& t : m_tabs)
        if (!t.contextual && !t.hidden)
            return t.page;
    return m_tabs.isEmpty() ? nullptr : m_tabs.front().page;
}

bool Ribbon::tabShown(RibbonTab* tab) const
{
    for (const Tab& t : m_tabs)
        if (t.page == tab)
            return !t.hidden;
    return false;
}

QStringList Ribbon::shownTabs() const
{
    QStringList out;
    for (const Tab& t : m_tabs)
        if (!t.hidden && (!t.contextual || t.button->isVisibleTo(const_cast<Ribbon*>(this))))
            out.push_back(t.button->text());
    return out;
}

QString Ribbon::currentName() const
{
    for (const Tab& t : m_tabs)
        if (t.page == current())
            return t.button->text();
    return {};
}

void Ribbon::setTabShown(RibbonTab* tab, bool shown)
{
    for (Tab& t : m_tabs)
        if (t.page == tab) {
            t.hidden = !shown;
            if (!t.contextual)
                t.button->setVisible(shown);
        }
    if (current() == tab && !shown)
        setCurrent(firstShown());
}

// ---- Keyboard shortcuts ---------------------------------------------------------------------

namespace shortcuts {

namespace {
QString keyFor(const QString& id) { return QStringLiteral("shortcuts/") + id; }

void apply(QWidget* window, const QString& id, const QKeySequence& seq)
{
    for (QAction* a : window->findChildren<QAction*>())
        if (a->objectName() == id) {
            a->setShortcut(seq);
            a->setShortcutContext(Qt::ApplicationShortcut);
            if (!seq.isEmpty() && !window->actions().contains(a))
                window->addAction(a);   // works wherever the focus is
        }
}
} // namespace

void restore(QWidget* window)
{
    QSettings s;
    s.beginGroup("shortcuts");
    for (const QString& id : s.childKeys())
        apply(window, id, QKeySequence(s.value(id).toString(), QKeySequence::PortableText));
}

bool edit(QAction* a, QWidget* parent)
{
    if (auto* bindings = KeyBindings::instance(parent)) {
        bindings->selectInEditor(a->objectName());
        return true;
    }
    QWidget* window = parent ? parent->window() : nullptr;
    if (!window || a->objectName().isEmpty())
        return false;
    QDialog dlg(parent);
    dlg.setWindowTitle(QObject::tr("Change Keyboard Shortcut"));
    auto* v = new QVBoxLayout(&dlg);
    v->addWidget(new QLabel(QObject::tr("Shortcut for <b>%1</b>:").arg(a->text().remove('&')), &dlg));
    auto* keyEdit = new QKeySequenceEdit(a->shortcut(), &dlg);
    keyEdit->setMaximumSequenceLength(1);
    v->addWidget(keyEdit);
    auto* note = new QLabel(&dlg);
    v->addWidget(note);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    QPushButton* clear = buttons->addButton(QObject::tr("Clear"), QDialogButtonBox::ResetRole);
    v->addWidget(buttons);
    QObject::connect(clear, &QPushButton::clicked, keyEdit, &QKeySequenceEdit::clear);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    QObject::connect(keyEdit, &QKeySequenceEdit::keySequenceChanged, &dlg, [&](const QKeySequence& seq) {
        QString who;
        for (QAction* o : window->findChildren<QAction*>())
            if (!seq.isEmpty() && o->shortcut() == seq && o->objectName() != a->objectName())
                who = o->text().remove('&');
        note->setText(who.isEmpty() ? QString() : QObject::tr("Now used by %1: it will move here.").arg(who));
    });
    if (dlg.exec() != QDialog::Accepted)
        return false;
    const QKeySequence seq = keyEdit->keySequence();
    QSettings s;
    // Whatever had it loses it.
    if (!seq.isEmpty())
        for (QAction* o : window->findChildren<QAction*>())
            if (o->shortcut() == seq && o->objectName() != a->objectName()) {
                apply(window, o->objectName(), {});
                s.setValue(keyFor(o->objectName()), QString());
            }
    apply(window, a->objectName(), seq);
    s.setValue(keyFor(a->objectName()), seq.toString(QKeySequence::PortableText));
    return true;
}

} // namespace shortcuts

} // namespace cc::ui
