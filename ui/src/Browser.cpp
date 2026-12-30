#include "cc/ui/Browser.h"
#include "cc/kernel/Mesh.h"
#include "cc/ui/KeyBindings.h"

#include "cc/doc/Assembly.h"
#include "cc/doc/Feature.h"
#include "cc/render/Viewport.h"
#include "cc/ui/Theme.h"

#include <QApplication>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QFontMetrics>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPixmap>
#include <QPointer>
#include <QThread>
#include <QThreadPool>
#include <QStyledItemDelegate>
#include <QToolButton>
#include <QRegularExpression>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <filesystem>
#include <functional>
#include <unordered_set>
#include <map>

namespace cc::ui {

namespace {

constexpr int kComponent = Qt::UserRole + 7;   // an occurrence's row: its component
constexpr int kGrounded = Qt::UserRole + 8;
constexpr int kKey = Qt::UserRole + 1;    // "body:<id>", "sketch:<id>", "folder:<id>", "bodies", ...
constexpr int kEye = Qt::UserRole + 2;    // has a visibility eye
constexpr int kKind = Qt::UserRole + 3;   // bodies | sketches | components: what it is or holds
constexpr int kFile = Qt::UserRole + 9;     // a part row's: the design file it shows
constexpr int kEyeWidth = 20;
constexpr size_t kEagerBodies = 64;   // an occurrence's bodies past this many: their rows made when it's opened out

bool isJointRow(const QString& k) { return k.startsWith("joint:") || k.startsWith("rigidgroup:") || k.startsWith("motionlink:"); }

bool isFolderKey(const QString& k) { return k.startsWith("folder:") || k == "bodies" || k == "sketches" || k == "components"; }
bool isFileable(const QString& k) { return k.startsWith("body:") || k.startsWith("sketch:") || k.startsWith("folder:"); }

// Rows as Fusion draws them: the eye, then the icon and the name.
class RowDelegate : public QStyledItemDelegate {
public:
    RowDelegate(const BrowserPanel* panel, QObject* parent) : QStyledItemDelegate(parent), m_panel(panel) {}
    void paint(QPainter* p, const QStyleOptionViewItem& option, const QModelIndex& index) const override
    {
        if (index.column() != 0)   // (the Update buttons' column)
            return QStyledItemDelegate::paint(p, option, index);
        QStyleOptionViewItem o = option;
        if (index.data(kEye).toBool()) {
            const std::string key = index.data(kKey).toString().toStdString();
            const QRect eye(o.rect.left() + 1, o.rect.top() + (o.rect.height() - 16) / 2, 16, 16);
            theme::icon(m_panel->isHidden(key) ? "eye-off" : "eye").paint(p, eye);
        }
        o.rect.setLeft(o.rect.left() + kEyeWidth);
        QStyledItemDelegate::paint(p, o, index);
    }
    QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const override
    {
        QSize s = QStyledItemDelegate::sizeHint(option, index);
        return {s.width() + (index.column() == 0 ? kEyeWidth : 0), std::max(s.height(), 22)};
    }
    void updateEditorGeometry(QWidget* editor, const QStyleOptionViewItem& option, const QModelIndex& index) const override
    {
        // (A name's editor past the eye and the icon; the Update button its whole cell.)
        editor->setGeometry(index.column() == 0 ? option.rect.adjusted(kEyeWidth + 20, 0, 0, 0) : option.rect);
    }

private:
    const BrowserPanel* m_panel;
};

// What an out-of-date reference is marked with: amber.
QColor outOfDate() { return cc::ui::theme::pal().outOfDate; }

// The row's icon with an amber dot on its corner: what's in it has changed in its own file.
QIcon outOfDateIcon(const QIcon& base)
{
    const qreal dpr = qApp->devicePixelRatio();
    QPixmap pm = base.pixmap(QSize(16, 16), dpr);
    if (pm.isNull()) {
        pm = QPixmap(QSize(16, 16) * dpr);
        pm.setDevicePixelRatio(dpr);
        pm.fill(Qt::transparent);
    }
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QPen(theme::pal().warning, 1.0));
    p.setBrush(outOfDate());
    p.drawEllipse(QRectF(8.5, 8.5, 7, 7));
    return QIcon(pm);
}

} // namespace

// The tree, taking drops itself: a drop files the dragged items in a folder (as an op), the
// tree is then rebuilt from the document.
class BrowserTree : public QTreeWidget {
public:
    explicit BrowserTree(BrowserPanel* panel) : QTreeWidget(panel), m_panel(panel) {}

protected:
    void dragMoveEvent(QDragMoveEvent* e) override
    {
        QTreeWidgetItem* target = itemAt(e->position().toPoint());
        if (target && accepts(target)) {
            e->acceptProposedAction();
            setCurrentItem(target);
        } else {
            e->ignore();
        }
    }
    void dropEvent(QDropEvent* e) override
    {
        QTreeWidgetItem* target = itemAt(e->position().toPoint());
        const QList<QTreeWidgetItem*> items = selectedItems();
        e->setDropAction(Qt::IgnoreAction);   // the model moves them, not the widget
        e->accept();
        if (target && accepts(target))
            m_panel->drop(target, items);
    }

private:
    bool accepts(QTreeWidgetItem* target) const
    {
        const QString kind = target->data(0, kKind).toString();
        if (kind.isEmpty())
            return false;
        for (QTreeWidgetItem* it : selectedItems())
            if (!isFileable(it->data(0, kKey).toString()) || it->data(0, kKind).toString() != kind || it == target)
                return false;
        return !selectedItems().isEmpty();
    }
    BrowserPanel* m_panel;
};

BrowserPanel::BrowserPanel(cc::render::Viewport* canvas) : CanvasPanel(canvas, Anchor::Browser, QPoint(0, 0), false)
{
    setObjectName("browser:panel");
    setMinimumWidth(280);
    resize(280, height());
    auto* v = new QVBoxLayout(this);
    v->setContentsMargins(1, 1, 1, 5);
    v->setSpacing(4);
    auto* bar = new QWidget(this);
    bar->setObjectName("browserHeader");
    bar->setAttribute(Qt::WA_StyledBackground);
    auto* header = new QHBoxLayout(bar);
    header->setContentsMargins(7, 5, 8, 5);
    header->setSpacing(5);
    m_collapse = new QToolButton(this);
    m_collapse->setObjectName("browser:collapse");
    m_collapse->setText(QStringLiteral("▾"));
    m_collapse->setAutoRaise(true);
    m_collapse->setFixedSize(18, 18);
    header->addWidget(m_collapse);
    auto* title = new QLabel(tr("Browser"), this);
    title->setObjectName("panelTitle");
    header->addWidget(title, 1);
    // Every inserted design that's out of date brought in again (only shown while there's one).
    m_updateAll = new QToolButton(this);
    m_updateAll->setObjectName("browser:update_all");
    m_updateAll->setText(tr("Update All"));
    m_updateAll->setToolTip(tr("Bring in every inserted design that has changed in its own file"));
    m_updateAll->setAutoRaise(true);
    m_updateAll->setCursor(Qt::PointingHandCursor);
    m_updateAll->setStyleSheet(QStringLiteral("QToolButton { color: %1; font-weight: bold; padding: 0 4px; }").arg(theme::pal().warning.name()));
    m_updateAll->hide();
    connect(m_updateAll, &QToolButton::clicked, this, [this] {
        QMetaObject::invokeMethod(this, [this] { emit updateReference({}); }, Qt::QueuedConnection);   // (the rows are rebuilt)
    });
    header->addWidget(m_updateAll);
    // Every hidden body shown again (Fusion's Show All Bodies; only shown while one is hidden).
    m_showAll = new QToolButton(this);
    m_showAll->setObjectName("browser:show_all_bodies");
    m_showAll->setIcon(theme::icon("eye"));
    m_showAll->setIconSize(QSize(16, 16));
    m_showAll->setToolTip(tr("Show All Bodies and Surfaces (Shift+V)"));
    m_showAll->setAutoRaise(true);
    m_showAll->setFixedSize(20, 18);
    m_showAll->setCursor(Qt::PointingHandCursor);
    m_showAll->hide();
    connect(m_showAll, &QToolButton::clicked, this, [this] {
        QMetaObject::invokeMethod(this, [this] { emit showAllBodiesRequested(); }, Qt::QueuedConnection);   // (the rows are rebuilt)
    });
    header->addWidget(m_showAll);
    v->addWidget(bar);

    m_tree = new BrowserTree(this);
    m_tree->setObjectName("browser:tree");
    m_tree->setHeaderHidden(true);
    // The name, and a narrow column for an out-of-date occurrence's Update button (hidden while there's none).
    m_tree->setColumnCount(2);
    m_tree->header()->setStretchLastSection(false);
    m_tree->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_tree->header()->setSectionResizeMode(1, QHeaderView::Fixed);
    m_tree->header()->resizeSection(1, 58);
    m_tree->setColumnHidden(1, true);
    m_tree->setIndentation(14);
    m_tree->setUniformRowHeights(true);
    m_tree->setItemDelegate(new RowDelegate(this, m_tree));
    m_tree->setIconSize(QSize(16, 16));
    m_tree->setEditTriggers(QAbstractItemView::EditKeyPressed);
    m_tree->setContextMenuPolicy(Qt::CustomContextMenu);
    m_tree->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_tree->setFrameShape(QFrame::NoFrame);
    m_tree->setSelectionMode(QAbstractItemView::ExtendedSelection);
    m_tree->setDragEnabled(true);
    m_tree->setAcceptDrops(true);
    m_tree->setDropIndicatorShown(true);
    m_tree->setDragDropMode(QAbstractItemView::DragDrop);
    m_tree->setDefaultDropAction(Qt::MoveAction);
    m_tree->viewport()->installEventFilter(this);
    auto* treeRow = new QHBoxLayout;
    treeRow->setContentsMargins(5, 0, 5, 0);
    treeRow->addWidget(m_tree);
    v->addLayout(treeRow, 1);

    connect(m_collapse, &QToolButton::clicked, this, [this] {
        m_tree->setVisible(!m_tree->isVisible());
        m_collapse->setText(m_tree->isVisible() ? QStringLiteral("▾") : QStringLiteral("▸"));
        fitHeight();
    });
    connect(m_tree, &QTreeWidget::itemExpanded, this, [this](QTreeWidgetItem* it) {
        fill(it);   // (a part's rows, a big occurrence's bodies: made now)
        if (!m_rebuilding) {
            m_expanded.insert(it->data(0, kKey).toString().toStdString());
            for (int i = 0; i < it->childCount(); ++i)
                restoreExpanded(it->child(i));
        }
        fitHeight();
    });
    connect(m_tree, &QTreeWidget::itemCollapsed, this, [this](QTreeWidgetItem* it) {
        if (!m_rebuilding)
            m_expanded.erase(it->data(0, kKey).toString().toStdString());
        fitHeight();
    });
    connect(m_tree, &QTreeWidget::itemDoubleClicked, this, [this](QTreeWidgetItem* it) {
        const QString key = it->data(0, kKey).toString();
        if (key.startsWith("sketch:"))
            emit editSketch(key.mid(7).toStdString());
        else if (key.startsWith("analysis:"))
            emit editSection(key.mid(9).toStdString());
        else if (key.startsWith("pose:"))
            emit activatePose(key.mid(5).toStdString());
        else if (isJointRow(key))
            emit editFeature(key.section(':', 1).toStdString());
    });
    connect(m_tree, &QTreeWidget::itemChanged, this, [this](QTreeWidgetItem* it) {
        if (m_rebuilding)
            return;
        const QString key = it->data(0, kKey).toString(), name = it->text(0).trimmed();
        if (name.isEmpty())
            return;
        if (key.startsWith("sketch:") || key.startsWith("plane:") || key.startsWith("axis:") || key.startsWith("point:") || key.startsWith("jointorigin:") || key.startsWith("picture:") || key.startsWith("helix:") || (key.startsWith("projected_curve:") || key.startsWith("curve:")) || isJointRow(key))
            emit renameFeature(key.section(':', 1).toStdString(), name);
        else if (key.startsWith("body:"))
            emit renameBody(key.mid(5).section('@', 0, 0).toStdString(), name);
        else if (key.startsWith("analysis:"))
            emit renameSection(key.mid(9).toStdString(), name);
        else if (key.startsWith("pose:"))
            emit renamePose(key.mid(5).toStdString(), name);
        else if (key.startsWith("occurrence:")) {
            // (Its "(-)" / "(f)" mark isn't part of its name.)
            QString plain = name;
            static const QRegularExpression mark(QStringLiteral(R"(^\((-|f)\)\s*)"));
            plain.remove(mark);
            emit renameOccurrence(key.mid(11).toStdString(), plain);
        }
        else if (key.startsWith("folder:"))
            emit renameFolder(key.mid(7), name);
        else if (key == "doc")
            emit renameDocument(name);
    });
    connect(m_tree, &QTreeWidget::customContextMenuRequested, this, &BrowserPanel::contextMenu);
    rebuild();
}

QTreeWidgetItem* BrowserPanel::add(QTreeWidgetItem* parent, const QString& label, const QString& icon, const QString& key,
                                   bool eye, const QString& kind)
{
    auto* it = parent ? new QTreeWidgetItem(parent) : new QTreeWidgetItem(m_tree);
    it->setText(0, label);
    it->setIcon(0, theme::icon(icon));
    if (key.startsWith("body:") && m_result && m_result->finalState) {
        const auto* body = m_result->finalState->body(key.mid(5).toStdString());
        if (body) {
            const bool surface = body->isSurface();
            const bool mesh = cc::kernel::isMeshShape(body->shape);
            it->setIcon(0, theme::icon(surface ? "surface-object" : mesh ? "tessellate" : "body"));
            it->setToolTip(0, surface ? tr("Surface: no enclosed solid volume") : mesh ? tr("Mesh") : tr("Solid body"));
        }
    }
    it->setData(0, kKey, key);
    it->setData(0, kEye, eye);
    it->setData(0, kKind, kind);
    Qt::ItemFlags flags = Qt::ItemIsEnabled | Qt::ItemIsSelectable;
    if (key == "doc" || key.startsWith("sketch:") || key.startsWith("body:") || key.startsWith("plane:") ||
        key.startsWith("axis:") || key.startsWith("point:") || key.startsWith("jointorigin:") || key.startsWith("picture:") || key.startsWith("helix:") || (key.startsWith("projected_curve:") || key.startsWith("curve:")) || key.startsWith("folder:") || key.startsWith("analysis:") || key.startsWith("occurrence:") || key.startsWith("pose:") || isJointRow(key))
        flags |= Qt::ItemIsEditable;
    if (isFileable(key) && !key.contains('@'))
        flags |= Qt::ItemIsDragEnabled;
    if (isFolderKey(key))
        flags |= Qt::ItemIsDropEnabled;
    it->setFlags(flags);
    m_rows.emplace(key.toStdString(), it);   // (the first of a key: a sketch under each occurrence of its component)
    return it;
}

std::vector<std::string> BrowserPanel::visibilityParents(const std::string& key) const
{
    if (key.rfind("body:", 0) == 0) {
        auto chain = chainOf(key.substr(5));
        chain.pop_back();
        return chain;
    }
    const bool part = key.rfind("part:", 0) == 0;
    if (!part && key.rfind("occurrence:", 0) != 0)
        return {};
    const std::string path = key.substr(part ? 5 : 11);
    const size_t hash = path.find('#');
    const std::string outer = path.substr(0, hash);
    std::vector<std::string> parents;
    for (size_t slash = outer.find('/'); slash != std::string::npos; slash = outer.find('/', slash + 1))
        parents.push_back("occurrence:" + outer.substr(0, slash));
    if (part) {
        parents.push_back("occurrence:" + outer);
        if (hash != std::string::npos)
            for (size_t at = path.find_first_of("/#", hash + 1); at != std::string::npos; at = path.find_first_of("/#", at + 1))
                parents.push_back("part:" + path.substr(0, at));
    }
    return parents;
}

bool BrowserPanel::isShown(const std::string& key) const
{
    if (isHidden(key) || m_hidden.count("doc"))
        return false;
    if (key.rfind("occurrence:", 0) == 0 || key.rfind("part:", 0) == 0)
        for (const auto& parent : visibilityParents(key))
            if (m_hidden.count(parent))
                return false;
    const auto& def = m_result ? m_result->definition : nullptr;
    // The user's folders it is in.
    if (def) {
        auto f = def->folderOf.find(key);
        const cc::doc::BrowserFolder* folder = f != def->folderOf.end() ? def->folder(f->second) : nullptr;
        for (int guard = 0; folder && guard < 64; ++guard) {
            if (m_hidden.count("folder:" + folder->id))
                return false;
            folder = folder->parent.empty() ? nullptr : def->folder(folder->parent);
        }
    }
    // The kind's own folder.
    if (key.rfind("origin:", 0) == 0)
        return !m_hidden.count("origin");
    if (key.rfind("analysis:", 0) == 0)
        return !m_hidden.count("analysis");
    if (key.rfind("sketch:", 0) == 0)
        return !m_hidden.count("sketches");
    if (key.rfind("plane:", 0) == 0 || key.rfind("axis:", 0) == 0 || key.rfind("point:", 0) == 0 || key.rfind("jointorigin:", 0) == 0 || key.rfind("picture:", 0) == 0 || key.rfind("helix:", 0) == 0 || (key.rfind("projected_curve:", 0) == 0 || key.rfind("curve:", 0) == 0))
        return !m_hidden.count("construction");
    if (key.rfind("joint:", 0) == 0 || key.rfind("rigidgroup:", 0) == 0 || key.rfind("motionlink:", 0) == 0)
        return !m_hidden.count("joints");
    if (const size_t at = key.find('@'); key.rfind("body:", 0) == 0 && at != std::string::npos) {
        const std::string path = key.substr(at + 1);
        for (size_t slash = path.find('/');; slash = path.find('/', slash + 1)) {
            if (m_hidden.count("occurrence:" + path.substr(0, slash)))
                return false;
            if (slash == std::string::npos)
                break;
        }
        // The part rows of a rigid sub-assembly it's in (only looked up while one is hidden).
        if (anyPartHidden())
            for (const std::string& k : chainOf(key.substr(5)))
                if (k.rfind("part:", 0) == 0 && m_hidden.count(k))
                    return false;
        return true;
    }
    if (key.rfind("body:", 0) == 0) {
        bool component = false;
        if (m_result && m_result->finalState)
            if (const auto* b = m_result->finalState->body(key.substr(5)))
                component = b->component;
        return !m_hidden.count(component ? "components" : "bodies");
    }
    return true;
}

void BrowserPanel::toggle(QTreeWidgetItem* it, bool hide)
{
    setShown(it->data(0, kKey).toString().toStdString(), !hide);
}

void BrowserPanel::setShown(const std::string& key, bool shown)
{
    setShownMany({key}, shown);
}

void BrowserPanel::setTemporaryShown(std::set<std::string> keys)
{
    if (m_temporaryShown == keys)
        return;
    m_temporaryShown = std::move(keys);
    m_tree->viewport()->update();
}

void BrowserPanel::setShownMany(const std::vector<std::string>& keys, bool shown)
{
    if (keys.empty())
        return;
    const auto setKey = [&](const std::string& key) {
        m_temporaryShown.erase(key);
        if (shown)
            m_hidden.erase(key);
        else
            m_hidden.insert(key);
    };
    std::function<void(QTreeWidgetItem*)> set = [&](QTreeWidgetItem* x) {
        const std::string k = x->data(0, kKey).toString().toStdString();
        setKey(k);
        // Component visibility is inherited. Never overwrite the individual choices inside it,
        // or make its behavior depend on which lazy browser rows have been expanded.
        if (k.rfind("occurrence:", 0) == 0 || k.rfind("part:", 0) == 0)
            return;
        for (int i = 0; i < x->childCount(); ++i)
            set(x->child(i));
    };
    for (const auto& key : keys) {
        if (const auto row = m_rows.find(key); row != m_rows.end()) {
            set(row->second);
            if (shown)
                for (QTreeWidgetItem* p = row->second->parent(); p; p = p->parent())
                    m_hidden.erase(p->data(0, kKey).toString().toStdString());
        } else {
            setKey(key);
        }
        // These ancestors also exist when their browser rows haven't been materialized.
        if (shown)
            for (const auto& parent : visibilityParents(key))
                m_hidden.erase(parent);
    }
    m_tree->viewport()->update();
    updateShowAll();
    emit visibilityChanged();
}

bool BrowserPanel::anyPartHidden() const
{
    const auto it = m_hidden.lower_bound("part:");
    return it != m_hidden.end() && it->rfind("part:", 0) == 0;
}

bool BrowserPanel::isBodyKey(const std::string& key) const
{
    if (key.rfind("body:", 0) == 0 || key.rfind("part:", 0) == 0 || key.rfind("occurrence:", 0) == 0 || key == "bodies" || key == "components" || key == "doc")
        return true;
    if (key.rfind("folder:", 0) == 0 && m_result && m_result->definition)
        if (const auto* f = m_result->definition->folder(key.substr(7)))
            return f->kind == "bodies" || f->kind == "components";
    return false;
}

bool BrowserPanel::anyBodyHidden() const
{
    if (!m_isolated.empty())
        return true;
    for (const std::string& k : m_hidden)
        if (isBodyKey(k))
            return true;
    return false;
}

int BrowserPanel::showAllBodies()
{
    int n = 0;
    for (auto it = m_hidden.begin(); it != m_hidden.end();) {
        if (isBodyKey(*it)) {
            n += it->rfind("body:", 0) == 0;
            it = m_hidden.erase(it);
        } else {
            ++it;
        }
    }
    m_tree->viewport()->update();
    updateShowAll();
    emit visibilityChanged();
    return n;
}

void BrowserPanel::updateShowAll()
{
    m_showAll->setVisible(anyBodyHidden());
}

void BrowserPanel::renameWhenShown(const std::string& folderId)
{
    m_renameFolder = folderId;
    m_expanded.insert("folder:" + folderId);
}

void BrowserPanel::setResult(cc::doc::RegenResultPtr r, const std::string& editingSketch)
{
    m_result = std::move(r);
    m_editing = editingSketch;
    // Each design has its own visibility (feature ids repeat between designs).
    const std::string uuid = m_result && m_result->definition ? m_result->definition->uuid : std::string();
    if (uuid != m_uuid) {
        m_uuid = uuid;
        m_shownSelected.clear();
        m_hidden.clear();
        m_temporaryShown.clear();
        m_consumed.clear();
        // Fusion starts with the origin hidden.
        for (const char* k : {"origin", "origin:O", "origin:X", "origin:Y", "origin:Z", "origin:XY", "origin:XZ", "origin:YZ"})
            m_hidden.insert(k);
    }
    // A sketch a later feature uses is hidden when that happens (Fusion's "auto hide sketch on
    // feature creation"); showing it again is the user's choice.
    if (m_result && m_result->definition) {
        const auto& feats = m_result->definition->features;
        // (From the end: every string of the features after each sketch, gathered once. A sketch is used when one of
        // them names it. Scanning each later feature's data again for every sketch took 100s of ms on 200 features.)
        std::vector<char> usedAt(feats.size(), 0);
        std::unordered_set<std::string> later;
        const std::function<void(const cc::doc::Json&)> gather = [&](const cc::doc::Json& j) {
            if (j.is_string()) {
                if (j.get_ref<const std::string&>().size() <= 64)
                    later.insert(j.get_ref<const std::string&>());
            }
            else if (j.is_array() || j.is_object())
                for (const auto& v : j)
                    gather(v);
        };
        for (size_t i = feats.size(); i-- > 0;) {
            const std::string& type = feats[i]->type;
            if (type == "sketch" || type == "helix" || (type == "projected_curve" || type == "curve"))
                usedAt[i] = later.count(feats[i]->id) ? 1 : 0;
            if (type != "sketch" && type != "helix" && type != "external_design" && type != "base_feature" && type != "derive")
                gather(feats[i]->data);
        }
        for (size_t i = 0; i < feats.size(); ++i) {
            if (feats[i]->type != "sketch" && feats[i]->type != "helix" && feats[i]->type != "projected_curve" && feats[i]->type != "curve")
                continue;
            const std::string& id = feats[i]->id;
            const std::string key = feats[i]->type + ":" + id;
            const bool used = usedAt[i] != 0;
            if (used && !m_consumed.count(id)) {
                m_consumed.insert(id);
                m_hidden.insert(key);
            } else if (!used && m_consumed.erase(id)) {
                m_hidden.erase(key);   // what used it has gone (undone, deleted): it comes back, as it was hidden for that
            }
        }
    }
    updateTrees();
    if (QWidget* f = QApplication::focusWidget(); f && m_tree->isAncestorOf(f) && f != m_tree)
        return;   // not while a name is being typed
    rebuild();
}

void BrowserPanel::updateTrees()
{
    m_trees.clear();
    const auto& def = m_result ? m_result->definition : nullptr;
    if (!def)
        return;
    for (const cc::doc::FeaturePtr& f : def->features) {
        if (!cc::doc::mayHavePartTree(*f))
            continue;
        if (cc::doc::partTreeKnown(*f, m_docPath)) {
            m_trees[f->id] = cc::doc::knownPartTree(*f, m_docPath);
            continue;
        }
        // Not known yet: read from its file off this thread (a sub-assembly's design, tens of MB), shown when it comes.
        const std::string ask = f->data.value("source", std::string()) + "|" + f->data.value("version", std::string()) + "|" + m_docPath;
        if (!m_treesAsked.insert(ask).second)
            continue;
        ++m_treesPending;
        QPointer<BrowserPanel> self(this);
        const cc::doc::FeaturePtr feature = f;
        const std::string doc = m_docPath;
        const int delay = std::clamp(qEnvironmentVariableIntValue("CLEANCAD_TEST_PART_TREE_DELAY_MS"), 0, 5000);
        QThreadPool::globalInstance()->start([self, feature, doc, delay] {
            if (delay)
                QThread::msleep(unsigned(delay));   // deterministic tests of a click while the tree is still being read
            cc::doc::partTreeOf(*feature, doc);
            QMetaObject::invokeMethod(qApp, [self] {
                if (!self)
                    return;
                --self->m_treesPending;
                self->updateTrees();
                if (QWidget* f = QApplication::focusWidget(); f && self->m_tree->isAncestorOf(f) && f != self->m_tree)
                    return;   // (the next result shows it)
                self->rebuild();
                emit self->partTreesChanged();
                if (self->anyPartHidden() || self->m_isolated.rfind("part:", 0) == 0)
                    emit self->visibilityChanged();   // (a part hidden or isolated: what it holds is known now)
            }, Qt::QueuedConnection);
        });
    }
}

void BrowserPanel::fill(QTreeWidgetItem* it)
{
    const auto f = m_lazy.find(it);
    if (f == m_lazy.end())
        return;
    const auto make = std::move(f->second);
    m_lazy.erase(f);
    const bool was = m_rebuilding;
    m_rebuilding = true;   // (no rename for the names set)
    make(it);
    m_rebuilding = was;
    for (const std::string& k : m_shownSelected)   // (what's selected among the rows just made)
        if (const auto row = m_rows.find(k); row != m_rows.end() && row->second->parent() == it)
            row->second->setSelected(true);
}

void BrowserPanel::restoreExpanded(QTreeWidgetItem* it)
{
    const bool open = m_expanded.count(it->data(0, kKey).toString().toStdString()) > 0;
    if (open)
        fill(it);
    if (it->isExpanded() != open)
        it->setExpanded(open);
    for (int i = 0; i < it->childCount(); ++i)
        restoreExpanded(it->child(i));
}

void BrowserPanel::addBodyRows(QTreeWidgetItem* parent, const std::vector<std::string>& ids, const std::string& path)
{
    for (const std::string& id : ids)
        add(parent, QString::fromStdString(m_result ? m_result->bodyName(id) : id), "body",
            QString::fromStdString("body:" + id + (path.empty() ? std::string() : "@" + path)), true);
}

void BrowserPanel::addPartNode(QTreeWidgetItem* parent, const cc::doc::PartTreePtr& tree, const std::string& feature,
                               const std::string& path, int n)
{
    const cc::doc::PartNode& node = tree->nodes[size_t(n)];
    QTreeWidgetItem* row = add(parent, QString::fromStdString(node.name), node.assembly ? "document-assembly" : "component",
                               QString::fromStdString("part:" + path + "#" + node.path), true);
    const QString file = QString::fromStdString(node.file);
    row->setData(0, kFile, file);
    const size_t bodies = tree->bodiesUnder(n).size();
    QString tip = file.isEmpty() ? QString() : QString::fromStdString(std::filesystem::path(node.file).filename().string());
    tip += (tip.isEmpty() ? QString() : QStringLiteral(": ")) + tr("%n body(-ies)", nullptr, int(bodies));
    row->setToolTip(0, tip + tr("\nClick: its bodies selected. Right-click: Open, Isolate"));
    if (node.children.empty() && node.bodies.empty())
        return;
    row->setChildIndicatorPolicy(QTreeWidgetItem::ShowIndicator);
    m_lazy[row] = [this, tree, feature, path, n](QTreeWidgetItem* it) {
        const cc::doc::PartNode& nd = tree->nodes[size_t(n)];
        for (const int c : nd.children)
            addPartNode(it, tree, feature, path, c);
        std::vector<std::string> ids;
        ids.reserve(nd.bodies.size());
        for (const int k : nd.bodies)
            ids.push_back(feature + ".b" + std::to_string(k));
        addBodyRows(it, ids, path);
    };
}

std::vector<std::string> BrowserPanel::chainOf(const std::string& object) const
{
    std::vector<std::string> keys;
    std::string body, path;
    cc::doc::splitObjectId(object, body, path);
    if (!path.empty())
        for (size_t slash = path.find('/');; slash = path.find('/', slash + 1)) {
            keys.push_back("occurrence:" + path.substr(0, slash));
            if (slash == std::string::npos)
                break;
        }
    std::string feature;
    int k = 0;
    if (!path.empty() && cc::doc::storedBodyIndex(body, feature, k))
        if (const auto t = m_trees.find(feature); t != m_trees.end() && t->second)
            for (const int n : t->second->chain(k))
                keys.push_back("part:" + path + "#" + t->second->nodes[size_t(n)].path);
    keys.push_back("body:" + object);
    return keys;
}

bool BrowserPanel::holds(const std::string& key, const std::string& object) const
{
    const std::vector<std::string> chain = chainOf(object);
    return std::find(chain.begin(), chain.end(), key) != chain.end();
}

std::vector<std::string> BrowserPanel::bodiesOf(const std::string& key) const
{
    std::vector<std::string> out;
    const auto& def = m_result ? m_result->definition : nullptr;
    if (!def || !m_result->finalState)
        return out;
    // (The component an occurrence path places: its last step's.)
    const auto componentAt = [&](const std::string& path) {
        const size_t slash = path.rfind('/');
        const std::string last = slash == std::string::npos ? path : path.substr(slash + 1);
        for (const auto& o : def->occurrences)
            if (o.id == last)
                return o.component;
        return std::string("\x01");
    };
    if (key.rfind("part:", 0) == 0) {
        const std::string rest = key.substr(5);
        const size_t hash = rest.find('#');
        if (hash == std::string::npos)
            return out;
        const std::string path = rest.substr(0, hash), inner = rest.substr(hash + 1), component = componentAt(path);
        for (const auto& f : def->features) {
            const auto t = m_trees.find(f->id);
            if (f->component != component || t == m_trees.end() || !t->second)
                continue;
            if (const int n = t->second->find(inner); n >= 0) {
                for (const int k : t->second->bodiesUnder(n))
                    out.push_back(f->id + ".b" + std::to_string(k) + "@" + path);
                return out;
            }
        }
        return out;
    }
    if (key.rfind("occurrence:", 0) == 0 && m_result->assembly) {
        const std::string want = key.substr(11);
        std::unordered_map<std::string, std::vector<std::string>> owned;
        for (const auto& b : m_result->finalState->bodies)
            if (b)
                owned[b->owner].push_back(b->id);
        for (const auto& in : m_result->assembly->instances)
            if (!in.path.empty() && (in.path == want || in.path.rfind(want + "/", 0) == 0))
                if (const auto own = owned.find(in.component); own != owned.end())
                    for (const std::string& id : own->second)
                        out.push_back(id + "@" + in.path);
    }
    return out;
}

std::pair<std::string, std::vector<std::string>> BrowserPanel::partOf(const std::string& object) const
{
    if (partPending(object))
        return {};   // don't select the whole rigid sub-assembly while its part tree is still being read
    const std::vector<std::string> chain = chainOf(object);
    if (chain.size() < 2)
        return {};
    const std::string& key = chain[chain.size() - 2];
    if (key.rfind("part:", 0) == 0)
        return {key, bodiesOf(key)};
    // A part placed as an occurrence of its own: what's placed by it, not by what's in it.
    std::string body, path;
    cc::doc::splitObjectId(object, body, path);
    const std::string tail = "@" + path;
    std::vector<std::string> out;
    for (const std::string& o : bodiesOf(key))
        if (o.size() > tail.size() && o.compare(o.size() - tail.size(), std::string::npos, tail) == 0)
            out.push_back(o);
    return {key, out};
}

bool BrowserPanel::partPending(const std::string& object) const
{
    std::string body, path, feature;
    int index = 0;
    cc::doc::splitObjectId(object, body, path);
    if (path.empty() || !cc::doc::storedBodyIndex(body, feature, index) || m_trees.count(feature))
        return false;
    const auto& def = m_result ? m_result->definition : nullptr;
    if (def)
        for (const auto& f : def->features)
            if (f->id == feature)
                return cc::doc::mayHavePartTree(*f);
    return false;
}

void BrowserPanel::setMoved(std::set<std::string> paths)
{
    if (paths == m_moved)
        return;
    m_moved = std::move(paths);
    if (QWidget* f = QApplication::focusWidget(); f && m_tree->isAncestorOf(f) && f != m_tree)
        return;   // (not while a name is being typed: the next rebuild shows it)
    rebuild();
}

void BrowserPanel::setReferences(const cc::doc::Json& refs)
{
    std::map<std::string, Reference> now;
    bool stale = false;
    std::string seen;
    if (refs.is_array())
        for (const cc::doc::Json& r : refs) {
            Reference ref{r.value("id", std::string()), r.value("name", std::string()), r.value("state", std::string()), r.value("path", std::string())};
            const std::string component = r.value("component", std::string());
            stale = stale || ref.state == "out_of_date";
            seen += ref.id + "=" + ref.state + "@" + component + ";";
            if (component.empty())
                continue;   // (a derive into the design itself: no occurrence row, Update All takes it)
            auto it = now.find(component);
            if (it == now.end())
                now.emplace(component, std::move(ref));
            else if (it->second.state != "out_of_date" && ref.state == "out_of_date")
                it->second = std::move(ref);
        }
    m_updateAll->setVisible(stale);
    if (seen == m_referencesSeen)
        return;
    m_referencesSeen = seen;
    m_references = std::move(now);
    if (QWidget* f = QApplication::focusWidget(); f && m_tree->isAncestorOf(f) && f != m_tree) {
        m_referencesSeen.clear();   // not while a name is being typed: again next time
        return;
    }
    rebuild();
}

void BrowserPanel::fillWithFolders(QTreeWidgetItem* top, const QString& kind, const std::vector<Entry>& entries)
{
    const auto& def = m_result ? m_result->definition : nullptr;
    std::map<std::string, QTreeWidgetItem*> folderItems;
    if (def) {
        // Folders in creation order; a parent may come after its child, so place in passes.
        std::vector<const cc::doc::BrowserFolder*> pending;
        for (const auto& f : def->folders)
            if (QString::fromStdString(f.kind) == kind)
                pending.push_back(&f);
        bool progress = true;
        while (!pending.empty() && progress) {
            progress = false;
            for (auto it = pending.begin(); it != pending.end();) {
                const auto* f = *it;
                QTreeWidgetItem* parent = f->parent.empty() ? top : nullptr;
                if (!parent && folderItems.count(f->parent))
                    parent = folderItems[f->parent];
                if (!parent) {
                    ++it;
                    continue;
                }
                folderItems[f->id] = add(parent, QString::fromStdString(f->name), "folder",
                                         QStringLiteral("folder:%1").arg(QString::fromStdString(f->id)), true, kind);
                it = pending.erase(it);
                progress = true;
            }
        }
        for (const auto* f : pending)   // a broken parent: at the top
            folderItems[f->id] = add(top, QString::fromStdString(f->name), "folder",
                                     QStringLiteral("folder:%1").arg(QString::fromStdString(f->id)), true, kind);
    }
    for (const Entry& e : entries) {
        QTreeWidgetItem* parent = top;
        if (def) {
            auto f = def->folderOf.find(e.key.toStdString());
            if (f != def->folderOf.end() && folderItems.count(f->second))
                parent = folderItems[f->second];
        }
        QTreeWidgetItem* it = add(parent, e.label, e.icon, e.key, true, kind);
        if (e.error)
            it->setForeground(0, theme::pal().danger);
        if (e.bold) {
            QFont bold = it->font(0);
            bold.setBold(true);
            it->setFont(0, bold);
        }
    }
}

void BrowserPanel::rebuild()
{
    m_rebuilding = true;
    for (QTreeWidgetItemIterator it(m_tree); *it; ++it)
        if (QWidget* w = m_tree->itemWidget(*it, 1)) {
            w->setObjectName({});   // (deleted later: not to be found in the meantime for the new one)
            w->hide();
        }
    m_rows.clear();
    m_lazy.clear();
    m_tree->clear();
    const auto& def = m_result ? m_result->definition : nullptr;
    const QString docName = def ? QString::fromStdString(def->name) : tr("Untitled");
    QTreeWidgetItem* doc = add(nullptr, docName, def && def->isAssembly() ? "document-assembly" : "document", "doc", true);
    QFont docFont = doc->font(0);
    docFont.setWeight(QFont::DemiBold);
    doc->setFont(0, docFont);

    QTreeWidgetItem* origin = add(doc, tr("Origin"), "folder", "origin", true);
    add(origin, QStringLiteral("O"), "point3d", "origin:O", true);
    for (const char* a : {"X", "Y", "Z"})
        add(origin, QString::fromLatin1(a), "axis", QStringLiteral("origin:%1").arg(QString::fromLatin1(a)), true);
    for (const char* pl : {"XY", "XZ", "YZ"})
        add(origin, QString::fromLatin1(pl), "plane", QStringLiteral("origin:%1").arg(QString::fromLatin1(pl)), true);

    // The section analyses (no folder till there's one).
    if (def && !def->sections.empty()) {
        QTreeWidgetItem* analysis = add(doc, tr("Analysis"), "folder", "analysis", true);
        for (const auto& s : def->sections)
            add(analysis, QString::fromStdString(s.name), "section", QStringLiteral("analysis:%1").arg(QString::fromStdString(s.id)), true);
    }

    // Named poses (Fusion's Snapshots, SolidWorks' configurations of a pose): a row each, double-clicked to switch to; an
    // assembly with parts placed has the folder to save the first one from.
    if (def && (!def->namedPoses.empty() || (def->isAssembly() && !def->occurrences.empty()))) {
        QTreeWidgetItem* poses = add(doc, tr("Poses"), "folder", "poses", false);
        poses->setToolTip(0, tr("Named poses: where everything stands, kept by name. Right-click: Save Pose"));
        for (const auto& p : def->namedPoses) {
            QTreeWidgetItem* row = add(poses, QString::fromStdString(p.name), "save-pose", QStringLiteral("pose:%1").arg(QString::fromStdString(p.name)), false);
            row->setToolTip(0, tr("%n component(s), ", nullptr, int(p.poses.size())) + tr("%n joint(s)", nullptr, int(p.values.size())) +
                                   tr("\nDouble-click: everything placed so. Right-click: Update from Current, Rename, Delete"));
        }
    }

    // Joints (Fusion's folder): every joint, as-built joint, rigid group and motion link, in timeline order. Red when it
    // fails, greyed when suppressed or rolled back; a moving joint's eye shows or hides its glyph in the view. Clicked: its
    // jog handles (as its glyph); double-clicked: edited; right-click: Edit, Drive, Suppress, Rename, Delete.
    if (def) {
        QTreeWidgetItem* joints = nullptr;
        for (size_t i = 0; i < def->features.size(); ++i) {
            const auto& f = def->features[i];
            const bool joint = f->type == "joint", rigidGroup = f->type == "rigid_group", link = f->type == "motion_link";
            if (!joint && !rigidGroup && !link)
                continue;
            if (!joints) {
                joints = add(doc, tr("Joints"), "folder", "joints", true);
                joints->setToolTip(0, tr("Joints, rigid groups and motion links. Click a joint: its handles in the view, to drag"));
            }
            const std::string type = f->data.value("type", std::string());
            const bool moves = joint && type != "rigid";
            const bool locked = joint && f->data.value("locked", false);
            const QString icon = locked ? QStringLiteral("joint-lock") : rigidGroup ? QStringLiteral("rigid-group") : link ? QStringLiteral("motion-link")
                                 : f->data.contains("mate_kind") ? QStringLiteral("mate")
                                 : f->data.value("as_built", false) ? QStringLiteral("joint-asbuilt") : QStringLiteral("joint");
            const QString prefix = rigidGroup ? QStringLiteral("rigidgroup:") : link ? QStringLiteral("motionlink:") : QStringLiteral("joint:");
            QTreeWidgetItem* row = add(joints, QString::fromStdString(f->name), icon, prefix + QString::fromStdString(f->id), moves);
            QString kindName = QString::fromStdString(type.empty() ? std::string("joint") : type);
            kindName.replace(QLatin1Char('_'), QLatin1Char(' '));
            if (!kindName.isEmpty())
                kindName[0] = kindName[0].toUpper();
            QString tip = rigidGroup ? tr("Rigid group") : link ? tr("Motion link")
                          : kindName + (f->data.value("as_built", false) ? tr(" (as-built) joint") : tr(" joint"));
            if (locked)
                tip += tr("\nLocked: unlock it to move it");
            using St = cc::doc::FeatureRecord::Status;
            const St st = m_result && i < m_result->records.size() ? m_result->records[i].status : St::Ok;
            if (f->suppressed || st == St::Suppressed || st == St::RolledBack || st == St::OtherBranch) {
                row->setForeground(0, theme::pal().disabled);
                QFont italic = row->font(0);
                italic.setItalic(true);
                row->setFont(0, italic);
                tip += f->suppressed || st == St::Suppressed ? tr("\nSuppressed: Unsuppress (right-click) brings it back") : tr("\nRolled back");
            } else if (st == St::Error || st == St::Warning) {
                row->setForeground(0, st == St::Error ? theme::pal().danger : theme::pal().warning);
                for (const std::string& m : m_result->records[i].messages)
                    tip += QLatin1Char('\n') + QString::fromStdString(m);
            }
            row->setToolTip(0, tip);
        }
    }

    auto hasFolders = [&](const char* kind) {
        return def && std::any_of(def->folders.begin(), def->folders.end(), [&](const auto& f) { return f.kind == kind; });
    };
    // The root's bodies; each occurrence's come with it, below.
    std::vector<Entry> bodies, components;
    if (m_result && m_result->finalState)
        for (const auto& b : m_result->finalState->bodies) {
            Entry e{QStringLiteral("body:%1").arg(QString::fromStdString(b->id)), QString::fromStdString(m_result->bodyName(b->id)),
                    b->component ? QStringLiteral("component") : QStringLiteral("body")};
            if (!b->component)
                bodies.push_back(e);
        }
    // Occurrences, each with its bodies, sketches and the occurrences inside it (Fusion's tree).
    std::vector<std::pair<QTreeWidgetItem*, QToolButton*>> updateRows;   // (out of date: their Update buttons)
    std::unordered_map<std::string, std::vector<std::string>> owned;     // component -> its bodies (looked up once)
    if (m_result && m_result->finalState && def && !def->occurrences.empty())
        for (const auto& b : m_result->finalState->bodies)
            if (b && !b->owner.empty())
                owned[b->owner].push_back(b->id);
    if (def) {
        std::function<void(QTreeWidgetItem*, const std::string&, const std::string&)> placed =
            [&](QTreeWidgetItem* parent, const std::string& component, const std::string& prefix) {
                for (const auto& o : def->occurrences) {
                    if (o.parent != component)
                        continue;
                    const std::string path = prefix.empty() ? o.id : prefix + "/" + o.id;
                    // SolidWorks' marks: (f) grounded, (-) still free to move some way (under-defined); fully constrained, none.
                    QString shown = QString::fromStdString(o.name);
                    {   // SolidWorks' marks: (f) fixed, (-) still free to move; fully held by joints, none
                        int free = -1;
                        if (m_result && m_result->assembly)
                            if (const int i = m_result->assembly->instanceOf(path); i >= 0 && size_t(i) < m_result->assembly->freeDofs.size())
                                free = m_result->assembly->freeDofs[size_t(i)];
                        if (o.grounded)
                            shown = QStringLiteral("(f) ") + shown;
                        else if (free > 0)
                            shown = QStringLiteral("(-) ") + shown;
                    }
                    QTreeWidgetItem* it = add(parent, shown, "component",
                                              QStringLiteral("occurrence:%1").arg(QString::fromStdString(path)), true);
                    if (!o.grounded && m_result && m_result->assembly)
                        if (const int i = m_result->assembly->instanceOf(path); i >= 0 && size_t(i) < m_result->assembly->freeDofs.size())
                            it->setToolTip(0, m_result->assembly->freeDofs[size_t(i)] == 0 ? tr("Fully constrained")
                                              : m_result->assembly->freeDofs[size_t(i)] > 0
                                                  ? tr("%n degree(s) of freedom left", nullptr, m_result->assembly->freeDofs[size_t(i)])
                                                  : QString());
                    it->setData(0, kComponent, QString::fromStdString(o.component));
                    it->setData(0, kGrounded, o.grounded);
                    if (o.grounded)
                        it->setToolTip(0, tr("Grounded"));
                    // From a file that has changed since: amber, said, and an Update button on the row.
                    if (const auto ref = m_references.find(o.component); ref != m_references.end() && ref->second.state == "out_of_date") {
                        const Reference& r = ref->second;
                        it->setIcon(0, outOfDateIcon(theme::icon("component")));
                        it->setForeground(0, theme::pal().warning);
                        const QString file = QString::fromStdString(std::filesystem::path(r.path).filename().string());
                        const QString tip = tr("Out of date: %1 has changed since it was brought in. Update brings it in as it is now.").arg(file);
                        it->setToolTip(0, it->toolTip(0).isEmpty() ? tip : tip + QLatin1Char('\n') + it->toolTip(0));
                        auto* b = new QToolButton;
                        b->setObjectName(QStringLiteral("browser:update:%1").arg(QString::fromStdString(path)));
                        b->setText(tr("Update"));
                        b->setToolTip(tr("Bring in %1 as it is in its file now").arg(file));
                        b->setAutoRaise(true);
                        b->setCursor(Qt::PointingHandCursor);
                        b->setStyleSheet(QStringLiteral("QToolButton { color: %1; font-weight: bold; padding: 0 2px; }").arg(theme::pal().warning.name()));
                        const std::string id = r.id;
                        connect(b, &QToolButton::clicked, this, [this, id] {
                            QMetaObject::invokeMethod(this, [this, id] { emit updateReference(id); }, Qt::QueuedConnection);   // (this row is rebuilt)
                        });
                        updateRows.push_back({it, b});
                    }
                    if (m_moved.count(path)) {   // moved, not captured (Fusion's pending position): in italics, said
                        QFont italic = it->font(0);
                        italic.setItalic(true);
                        it->setFont(0, italic);
                        const QString tip = tr("Moved: its position isn't captured yet. Capture Position keeps it, Revert puts it back.");
                        it->setToolTip(0, it->toolTip(0).isEmpty() ? tip : tip + QLatin1Char('\n') + it->toolTip(0));
                    }
                    if (o.component == def->activeComponent) {   // the active one (Fusion's radio button)
                        QFont bold = it->font(0);
                        bold.setBold(true);
                        it->setFont(0, bold);
                        it->setForeground(0, theme::pal().accent);
                    }
                    {
                        // Its bodies: a rigidly inserted assembly's as its parts (a row each, its bodies under it), the rest
                        // as rows of their own; many: made when it's opened out.
                        std::vector<std::string> direct, treed;
                        if (const auto own = owned.find(o.component); own != owned.end())
                            for (const std::string& id : own->second) {
                                std::string fid;
                                int k = 0;
                                const auto t = cc::doc::storedBodyIndex(id, fid, k) ? m_trees.find(fid) : m_trees.end();
                                if (t != m_trees.end() && t->second && size_t(k) < t->second->nodeOf.size() && t->second->nodeOf[size_t(k)] >= 0) {
                                    if (std::find(treed.begin(), treed.end(), fid) == treed.end())
                                        treed.push_back(fid);
                                } else {
                                    direct.push_back(id);
                                }
                            }
                        for (const std::string& fid : treed)
                            for (const int n : m_trees[fid]->roots)
                                addPartNode(it, m_trees[fid], fid, path, n);
                        if (direct.size() <= kEagerBodies) {
                            addBodyRows(it, direct, path);
                        } else {
                            it->setChildIndicatorPolicy(QTreeWidgetItem::ShowIndicator);
                            m_lazy[it] = [this, direct, path](QTreeWidgetItem* row) { addBodyRows(row, direct, path); };
                        }
                    }
                    for (const auto& f : def->features)
                        if (f->type == "sketch" && f->component == o.component)
                            add(it, QString::fromStdString(f->name), "sketch-feature", QStringLiteral("sketch:%1").arg(QString::fromStdString(f->id)), true);
                    placed(it, o.component, path);
                }
            };
        placed(doc, "", "");
    }
    if (!components.empty() || hasFolders("components"))
        fillWithFolders(add(doc, tr("Components"), "folder", "components", true, "components"), "components", components);
    if (!bodies.empty() || hasFolders("bodies")) {
        // Keep one stable folder/visibility key so saved custom folders and eyes
        // survive Stitch/Unstitch. The label describes its current contents.
        size_t surfaces = 0;
        if (m_result && m_result->finalState)
            for (const auto& b : m_result->finalState->bodies)
                surfaces += !b->component && b->isSurface();
        const QString label = surfaces == 0 ? tr("Bodies") : surfaces == bodies.size() ? tr("Surfaces") : tr("Bodies and Surfaces");
        fillWithFolders(add(doc, label, "folder", "bodies", true, "bodies"), "bodies", bodies);
    }

    if (def) {
        std::vector<Entry> sketches;
        QTreeWidgetItem* construction = nullptr;
        for (size_t i = 0; i < def->features.size(); ++i) {
            const auto& f = def->features[i];
            const bool error = m_result && i < m_result->records.size() &&
                               m_result->records[i].status == cc::doc::FeatureRecord::Status::Error;
            const QString id = QString::fromStdString(f->id), name = QString::fromStdString(f->name);
            if (f->type == "sketch" && !f->component.empty()) {
                // (under its occurrences)
            } else if (f->type == "sketch") {
                sketches.push_back({"sketch:" + id, name, "sketch-feature", error, f->id == m_editing});
            } else if (f->type == "plane" || f->type == "axis" || f->type == "point" || f->type == "joint_origin" || f->type == "canvas" || f->type == "decal" || f->type == "helix" || (f->type == "projected_curve" || f->type == "curve")) {
                if (!construction)
                    construction = add(doc, tr("Construction"), "folder", "construction", true);
                const QString icon = f->type == "plane" ? "plane" : f->type == "axis" ? "axis" : f->type == "point" ? "point3d" : f->type == "joint_origin" ? "joint-origin" : QString::fromStdString(f->type);
                const QString prefix = f->type == "joint_origin" ? QStringLiteral("jointorigin") : f->type == "canvas" || f->type == "decal" ? QStringLiteral("picture") : QString::fromStdString(f->type);
                QTreeWidgetItem* it = add(construction, name, icon, prefix + ":" + id, true);
                if (error)
                    it->setForeground(0, theme::pal().danger);
            }
        }
        if (!sketches.empty() || hasFolders("sketches"))
            fillWithFolders(add(doc, tr("Sketches"), "folder", "sketches", true, "sketches"), "sketches", sketches);
    }
    // A sketch taken from an assembly: linked, never flagged out of date; a plain button on its row (and Update from Assembly
    // in its right-click menu) takes it as it is in the assembly now, when wanted.
    if (def)
        for (QTreeWidgetItemIterator at(m_tree); *at; ++at) {
            const QString key = (*at)->data(0, kKey).toString();
            if (!key.startsWith(QLatin1String("sketch:")))
                continue;
            const cc::doc::FeaturePtr f = def->feature(key.mid(7).toStdString());
            if (!f || !f->data.contains("from_assembly") || !f->data["from_assembly"].is_object())
                continue;
            const cc::doc::Json& from = f->data["from_assembly"];
            const QString assembly = QString::fromStdString(from.value("assembly_name", std::string()));
            const QString tip = tr("From %1's sketch %2. Update from Assembly takes it as it is there now; nothing changes till then.")
                                    .arg(assembly, QString::fromStdString(from.value("sketch", std::string())));
            (*at)->setToolTip(0, tip);
            auto* b = new QToolButton;
            b->setObjectName(QStringLiteral("browser:update_sketch:%1").arg(QString::fromStdString(f->id)));
            b->setIcon(theme::icon("refresh"));
            b->setToolTip(tr("Update from Assembly: %1's sketch as it is now").arg(assembly));
            b->setAutoRaise(true);
            b->setCursor(Qt::PointingHandCursor);
            const std::string id = f->id;
            connect(b, &QToolButton::clicked, this, [this, id] {
                QMetaObject::invokeMethod(this, [this, id] { emit updateReference(id); }, Qt::QueuedConnection);   // (this row is rebuilt)
            });
            updateRows.push_back({*at, b});
        }
    m_tree->setColumnHidden(1, updateRows.empty());
    int buttonWidth = 0;
    for (const auto& [it, b] : updateRows) {
        m_tree->setItemWidget(it, 1, b);
        QFont bold = b->font();
        bold.setBold(true);
        b->setFixedWidth(b->text().isEmpty() ? 22 : QFontMetrics(bold).horizontalAdvance(b->text()) + 12);   // (its text whole, bold as styled)
        buttonWidth = std::max(buttonWidth, b->width());
    }
    if (buttonWidth > 0)
        m_tree->header()->resizeSection(1, buttonWidth + 6);   // (its text whole)
    // Folders and their contents follow the expansion the user left them in (what's made when opened out, made so).
    for (int i = 0; i < m_tree->topLevelItemCount(); ++i)
        restoreExpanded(m_tree->topLevelItem(i));
    m_rebuilding = false;
    selectRows(false);   // (the view's selection still shown on the new rows)
    updateShowAll();
    fitHeight();

    if (!m_renameFolder.empty()) {
        const QString key = QStringLiteral("folder:%1").arg(QString::fromStdString(m_renameFolder));
        for (QTreeWidgetItemIterator it(m_tree); *it; ++it)
            if ((*it)->data(0, kKey).toString() == key) {
                m_renameFolder.clear();
                for (QTreeWidgetItem* p = (*it)->parent(); p; p = p->parent())
                    p->setExpanded(true);
                m_tree->scrollToItem(*it);
                m_tree->editItem(*it);
                break;
            }
    }
}

void BrowserPanel::showSelected(const std::vector<std::string>& objects, const std::vector<std::string>& references,
                                const std::vector<std::string>& hints)
{
    std::vector<std::string> chosen;
    auto choose = [&](const std::string& key) {
        if (std::find(chosen.begin(), chosen.end(), key) == chosen.end())
            chosen.push_back(key);
    };
    for (const std::string& object : objects) {
        // Its own row, else the nearest one up (a body of a part inserted as one: its occurrence's); a part picked whole: the
        // part's row. Rows made when opened out are made on the way down.
        const std::vector<std::string> chain = chainOf(object);
        std::string deepest;
        for (const std::string& key : chain) {
            const auto row = m_rows.find(key);
            if (row == m_rows.end())
                break;
            deepest = key;
            if (std::find(hints.begin(), hints.end(), key) != hints.end())
                break;
            fill(row->second);
        }
        if (!deepest.empty())
            choose(deepest);
    }
    for (const std::string& ref : references) {
        if (m_rows.count(ref))
            choose(ref);
        else if (const size_t at = ref.find_first_of("@#"); ref.rfind("joint:", 0) == 0 && at != std::string::npos && m_rows.count(ref.substr(0, at)))
            choose(ref.substr(0, at));   // a joint of a component placed again ("joint:f3@o2"): its feature's row
        else if (const size_t slash = ref.find('/'); slash != std::string::npos && m_rows.count(ref.substr(0, slash)))
            choose(ref.substr(0, slash));   // a sketch's curve or point: the sketch
    }
    if (chosen == m_shownSelected)
        return;
    m_shownSelected = std::move(chosen);
    selectRows(true);
}

void BrowserPanel::selectRows(bool reveal)
{
    m_tree->clearSelection();
    QTreeWidgetItem* first = nullptr;
    for (const std::string& key : m_shownSelected) {
        const auto row = m_rows.find(key);
        if (row == m_rows.end())
            continue;
        row->second->setSelected(true);
        if (!first)
            first = row->second;
        if (reveal)   // (opened out as the user would: kept so)
            for (QTreeWidgetItem* p = row->second->parent(); p; p = p->parent())
                p->setExpanded(true);
    }
    if (first) {
        m_tree->setCurrentItem(first, 0, QItemSelectionModel::NoUpdate);
        if (reveal)
            m_tree->scrollToItem(first);
    }
}

void BrowserPanel::fitHeight()
{
    // As tall as its rows, up to most of the canvas.
    int rows = 0;
    for (QTreeWidgetItemIterator it(m_tree, QTreeWidgetItemIterator::NotHidden); *it; ++it) {
        bool shown = true;
        for (QTreeWidgetItem* p = (*it)->parent(); p; p = p->parent())
            shown = shown && p->isExpanded();
        rows += shown;
    }
    // Reparenting an editor temporarily hides its ancestors. Only the tree's own collapse state affects its height.
    const bool collapsed = m_tree->isHidden();
    // The tree's minimum size can still be cached on the click that hides it.
    // Measure just the header, then include space for rows only when expanded.
    const QMargins margins = layout()->contentsMargins();
    const int heading = m_collapse->parentWidget()->sizeHint().height() + margins.top() + margins.bottom();
    const int body = collapsed ? 0 : layout()->spacing() + rows * 22 + 6;
    m_canvas->setProperty("browserContentHeight", heading + body);
    m_canvas->setProperty("browserCollapsed", collapsed);
    CanvasPanel::refreshLayout(m_canvas);
}

void BrowserPanel::drop(QTreeWidgetItem* target, const QList<QTreeWidgetItem*>& items)
{
    // Onto a folder: into it; onto the kind's own folder: to the top; onto an item: beside it.
    QTreeWidgetItem* folder = target;
    while (folder && !isFolderKey(folder->data(0, kKey).toString()))
        folder = folder->parent();
    if (!folder)
        return;
    const QString key = folder->data(0, kKey).toString();
    const QString to = key.startsWith("folder:") ? key.mid(7) : QString();
    QStringList keys;
    for (QTreeWidgetItem* it : items) {
        const QString k = it->data(0, kKey).toString();
        if (k != key)
            keys << k;
    }
    if (!keys.isEmpty())
        emit moveToFolder(keys, to);
}

bool BrowserPanel::eventFilter(QObject* o, QEvent* e)
{
    if (o == m_tree->viewport() && e->type() == QEvent::MouseButtonPress) {
        auto* me = static_cast<QMouseEvent*>(e);
        QTreeWidgetItem* it = m_tree->itemAt(me->position().toPoint());
        if (it && it->data(0, kEye).toBool()) {
            const QRect r = m_tree->visualItemRect(it);
            if (me->position().x() >= r.left() && me->position().x() < r.left() + kEyeWidth) {
                // The eye: show / hide (a folder: everything in it).
                toggle(it, !isHidden(it->data(0, kKey).toString().toStdString()));
                return true;
            }
        }
        if (it && me->button() == Qt::LeftButton) {
            const QString key = it->data(0, kKey).toString();
            if (key.startsWith("sketch:") || key.startsWith("curve:") || key.startsWith("projected_curve:") || key.startsWith("helix:"))
                emit sketchClicked(key.section(':', 1).toStdString());
        }
        if (it && me->button() == Qt::LeftButton && it->data(0, kKey).toString().startsWith(QLatin1String("body:")))
            emit bodyClicked(it->data(0, kKey).toString().mid(5).toStdString());
        // A part row: its bodies selected in the view (the row standing for them); a joint's: its handles. (After the tree has
        // taken the click: its own selection first.)
        if (it && me->button() == Qt::LeftButton && !(me->modifiers() & (Qt::ShiftModifier | Qt::ControlModifier))) {
            const std::string key = it->data(0, kKey).toString().toStdString();
            QPointer<BrowserPanel> self(this);
            if (key.rfind("part:", 0) == 0)
                QMetaObject::invokeMethod(this, [self, key] {
                    if (self)
                        emit self->selectBodies(self->bodiesOf(key), key);
                }, Qt::QueuedConnection);
            else if (key.rfind("joint:", 0) == 0)
                QMetaObject::invokeMethod(this, [self, key] {
                    if (self)
                        emit self->jointClicked(key.substr(6));
                }, Qt::QueuedConnection);
        }
    }
    return CanvasPanel::eventFilter(o, e);
}

bool BrowserPanel::isHideable(const QString& key) const
{
    // What has an eye in the tree: everything but the design itself and a folder of components.
    return key != QLatin1String("doc") && key != QLatin1String("components") && key != QLatin1String("poses") && !key.startsWith(QLatin1String("pose:")) &&
           !key.isEmpty();
}

void BrowserPanel::selectedContextMenu()
{
    auto* item = m_tree->currentItem();
    if (!item || !item->isSelected()) {
        const auto selected = m_tree->selectedItems();
        item = selected.isEmpty() ? nullptr : selected.front();
    }
    if (item) contextMenu(m_tree->visualItemRect(item).center());
}

void BrowserPanel::contextMenu(const QPoint& at)
{
    QTreeWidgetItem* it = m_tree->itemAt(at);
    if (!it)
        return;
    const QString key = it->data(0, kKey).toString(), kind = it->data(0, kKind).toString();
    const auto& def = m_result ? m_result->definition : nullptr;
    QMenu menu(this);
    // Its eye, from the menu too (Fusion's Show / Hide). Rows without one have nothing to show or hide.
    auto showHide = [&]() {
        if (!(it->flags() & Qt::ItemIsUserCheckable) && it->data(0, Qt::CheckStateRole).isNull() && !isHideable(key))
            return;
        const bool shown = !isHidden(key.toStdString());
        menu.addAction(theme::icon("eye"), shown ? tr("Hide") : tr("Show"), this, [this, it, shown] { toggle(it, shown); });
    };
    auto newFolder = [&](const QString& parent) {
        menu.addAction(theme::icon("folder"), tr("New Folder"), this, [this, kind, parent] { emit createFolder(kind, parent); });
    };
    // "Move to Folder": the folders of the item's kind, and the top.
    auto moveTo = [&]() {
        if (!def || kind.isEmpty())
            return;
        QStringList keys;
        for (QTreeWidgetItem* s : m_tree->selectedItems())
            if (isFileable(s->data(0, kKey).toString()) && s->data(0, kKind).toString() == kind)
                keys << s->data(0, kKey).toString();
        if (!keys.contains(key))
            keys = {key};
        QMenu* sub = menu.addMenu(theme::icon("folder"), tr("Move to Folder"));
        const QString selfFolder = key.startsWith("folder:") ? key.mid(7) : QString();
        sub->addAction(tr("(Top Level)"), this, [this, keys] { emit moveToFolder(keys, QString()); });
        bool any = false;
        for (const auto& f : def->folders) {
            const QString fid = QString::fromStdString(f.id);
            if (QString::fromStdString(f.kind) != kind || fid == selfFolder)
                continue;
            if (!any)
                sub->addSeparator();
            any = true;
            sub->addAction(theme::icon("folder"), QString::fromStdString(f.name), this,
                           [this, keys, fid] { emit moveToFolder(keys, fid); });
        }
    };
    if (key.startsWith("sketch:")) {
        const std::string id = key.mid(7).toStdString();
        menu.addAction(theme::icon("sketch"), tr("Edit Sketch"), this, [this, id] { emit editSketch(id); });
        if (const cc::doc::FeaturePtr f = def ? def->feature(id) : nullptr; f && f->data.contains("from_assembly"))   // (taken from one)
            menu.addAction(theme::icon("refresh"), tr("Update from Assembly"), this, [this, id] { emit updateReference(id); });
        showHide();
        menu.addSeparator();
        moveTo();
        menu.addAction(tr("Rename"), this, [this, it] { m_tree->editItem(it); });
        menu.addAction(theme::icon("delete"), tr("Delete"), this, [this, id] { emit deleteFeature(id); });
    } else if (key.startsWith("occurrence:")) {
        const std::string path = key.mid(11).toStdString();
        const std::string component = it->data(0, kComponent).toString().toStdString();
        menu.addAction(theme::icon("component"), tr("Activate Component"), this, [this, component] { emit activateComponent(component); });
        menu.addAction(theme::icon("component"), tr("New Component"), this, [this, component] { emit newComponent(component); });
        // A design inserted from a file: opened in a tab of its own (saved there, Update brings it here).
        for (const auto& f : def->features)
            if (f->type == "external_design" && f->component == component) {
                const QString file = QString::fromStdString(f->data.value("source", std::string()));
                if (!file.isEmpty()) {
                    menu.addSeparator();
                    menu.addAction(tr("Open"), this, [this, file] { emit openDesign(file); });
                }
                break;
            }
        // Its file changed since: brought in again (as its row's Update button).
        if (const auto ref = m_references.find(component); ref != m_references.end() && ref->second.state == "out_of_date") {
            const std::string id = ref->second.id;
            menu.addAction(theme::icon("refresh"), tr("Update"), this, [this, id] { emit updateReference(id); });
        }
        menu.addSeparator();
        showHide();
        {
            const std::string me = "occurrence:" + path;   // (Fusion's Isolate: everything else hidden for now)
            menu.addAction(m_isolated == me ? tr("Exit Isolate") : tr("Isolate"), this,
                           [this, me] { emit isolate(m_isolated == me ? std::string() : me); });
        }
        const bool grounded = it->data(0, kGrounded).toBool();
        menu.addAction(grounded ? tr("Unground") : tr("Ground"), this, [this, path, grounded] { emit groundOccurrence(path, !grounded); });
        menu.addAction(tr("Copy"), this, [this, path] { emit copyOccurrence(path); });
        menu.addAction(theme::icon("replace-component"), tr("Replace Component..."), this, [this, path] {
            QMetaObject::invokeMethod(this, [this, path] { emit replaceOccurrence(path); }, Qt::QueuedConnection);   // (asks for a file)
        });
        menu.addAction(theme::icon("mirror"), tr("Mirror Component..."), this, [this, path] {
            QMetaObject::invokeMethod(this, [this, path] { emit mirrorOccurrence(path); }, Qt::QueuedConnection);   // (asks the plane)
        });
        menu.addAction(tr("Rename"), this, [this, it] { m_tree->editItem(it); });
        menu.addAction(theme::icon("delete"), tr("Delete"), this, [this, path] { emit deleteOccurrence(path); });
    } else if (key.startsWith("body:")) {
        const std::string id = key.mid(5).section('@', 0, 0).toStdString();
        const std::string placed = key.mid(5).toStdString();
        const bool part = !def->isAssembly();
        const auto* body = m_result && m_result->finalState ? m_result->finalState->body(id) : nullptr;
        const bool surface = body && body->isSurface();
        if (part)
            menu.addAction(theme::icon("move"), tr("Move/Copy"), this, [this, placed] { emit commandOnBody(QStringLiteral("move_copy"), placed); });
        menu.addAction(theme::icon("appearance"), tr("Appearance"), this, [this, placed] { emit commandOnBody(QStringLiteral("appearance"), placed); });
        if (part) {
            menu.addAction(theme::icon("appearance"), tr("Physical Material"), this, [this, placed] { emit commandOnBody(QStringLiteral("physical_material"), placed); });
            menu.addAction(theme::icon("component"), surface ? tr("Create Component from Surface") : tr("Create Components from Bodies"), this, [this, placed] { emit commandOnBody(QStringLiteral("create_components_from_bodies"), placed); });
            if (surface) {
                menu.addAction(theme::icon("stitch"), tr("Stitch"), this, [this, placed] { emit commandOnBody(QStringLiteral("surface_stitch"), placed); });
                menu.addAction(theme::icon("thicken"), tr("Thicken"), this, [this, placed] { emit commandOnBody(QStringLiteral("surface_thicken"), placed); });
            }
        }
        menu.addSeparator();
        showHide();
        menu.addAction(m_isolated == placed ? tr("Exit Isolate") : tr("Isolate"), this, [this, placed] { emit isolate(m_isolated == placed ? std::string() : placed); });
        QMenu* op = menu.addMenu(tr("Opacity Control"));
        for (int pct : {100, 75, 50, 25})
            op->addAction(QStringLiteral("%1%").arg(pct), this, [this, id, pct] { emit bodyOpacity(id, pct / 100.0); });
        menu.addSeparator();
        moveTo();
        menu.addAction(tr("Rename"), this, [this, it] { m_tree->editItem(it); });
        if (part)
            menu.addAction(theme::icon("delete"), tr("Remove"), this, [this, placed] { emit commandOnBody(QStringLiteral("remove"), placed); });
    } else if (key.startsWith("part:")) {
        // A part file (or a sub-assembly) of a rigidly inserted assembly: its bodies, its own file.
        const std::string k = key.toStdString();
        menu.addAction(tr("Select"), this, [this, k] { emit selectBodies(bodiesOf(k), k); });
        const QString file = it->data(0, kFile).toString();
        if (!file.isEmpty())
            menu.addAction(tr("Open"), this, [this, file] { emit openDesign(file); });
        menu.addSeparator();
        showHide();
        menu.addAction(m_isolated == k ? tr("Exit Isolate") : tr("Isolate"), this, [this, k] { emit isolate(m_isolated == k ? std::string() : k); });
    } else if (isJointRow(key)) {
        const std::string id = key.section(':', 1).toStdString();
        const cc::doc::FeaturePtr f = def ? def->feature(id) : nullptr;
        const bool suppressed = f && f->suppressed;
        const bool moves = key.startsWith("joint:") && f && f->data.value("type", std::string()) != "rigid";
        menu.addAction(theme::icon(key.startsWith("joint:") ? "joint" : key.startsWith("rigidgroup:") ? "rigid-group" : "motion-link"),
                       tr("Edit"), this, [this, id] { emit editFeature(id); });
        if (moves && !suppressed)
            menu.addAction(theme::icon("drive-joints"), tr("Drive"), this, [this, id] {
                QMetaObject::invokeMethod(this, [this, id] { emit driveJoint(id); }, Qt::QueuedConnection);
            });
        if (f && f->type == "joint") {
            const bool locked = f->data.value("locked", false);
            menu.addAction(theme::icon(locked ? "joint-unlock" : "joint-lock"), locked ? tr("Unlock") : tr("Lock"), this,
                           [this, id, locked] {
                QMetaObject::invokeMethod(this, [this, id, locked] { emit lockJoint(id, !locked); }, Qt::QueuedConnection);
            });
        }
        menu.addAction(suppressed ? tr("Unsuppress") : tr("Suppress"), this, [this, id, suppressed] {
            QMetaObject::invokeMethod(this, [this, id, suppressed] { emit suppressFeature(id, !suppressed); }, Qt::QueuedConnection);
        });
        if (moves)
            showHide();
        menu.addSeparator();
        menu.addAction(tr("Rename"), this, [this, it] { m_tree->editItem(it); });
        menu.addAction(theme::icon("delete"), tr("Delete"), this, [this, id] { emit deleteFeature(id); });
    } else if (key == "joints") {
        showHide();
    } else if (key.startsWith("analysis:")) {
        const std::string id = key.mid(9).toStdString();
        menu.addAction(theme::icon("section"), tr("Edit Section Analysis"), this, [this, id] { emit editSection(id); });
        showHide();
        menu.addSeparator();
        menu.addAction(tr("Rename"), this, [this, it] { m_tree->editItem(it); });
        menu.addAction(theme::icon("delete"), tr("Delete"), this, [this, id] { emit deleteSection(id); });
    } else if (key.startsWith("pose:")) {
        const std::string name = key.mid(5).toStdString();
        menu.addAction(theme::icon("save-pose"), tr("Switch to Pose"), this, [this, name] { emit activatePose(name); });
        menu.addAction(theme::icon("capture-position"), tr("Update from Current"), this, [this, name] { emit savePose(name); });
        menu.addSeparator();
        menu.addAction(tr("Rename"), this, [this, it] { m_tree->editItem(it); });
        menu.addAction(theme::icon("delete"), tr("Delete"), this, [this, name] { emit deletePose(name); });
    } else if (key == "poses") {
        menu.addAction(theme::icon("save-pose"), tr("Save Pose..."), this, [this] {
            QMetaObject::invokeMethod(this, [this] { emit savePose({}); }, Qt::QueuedConnection);   // (asks a name)
        });
    } else if (key.startsWith("folder:")) {
        const QString id = key.mid(7);
        newFolder(id);
        menu.addSeparator();
        moveTo();
        menu.addAction(tr("Rename"), this, [this, it] { m_tree->editItem(it); });
        menu.addAction(theme::icon("delete"), tr("Delete Folder"), this, [this, id] { emit deleteFolder(id); });
    } else if (key == "bodies" || key == "sketches" || key == "components") {
        newFolder(QString());
        showHide();
        if (key != "sketches")   // (Fusion's, on the Bodies folder)
            menu.addAction(theme::icon("eye"), tr("Show All Bodies and Surfaces"), this, [this] {
                QMetaObject::invokeMethod(this, [this] { emit showAllBodiesRequested(); }, Qt::QueuedConnection);
            });
    } else if (key == "construction" || key == "analysis" || key == "origin" || key.startsWith("origin:")) {
        showHide();
    } else if (key.startsWith("plane:") || key.startsWith("axis:") || key.startsWith("point:") || key.startsWith("jointorigin:") || key.startsWith("picture:") || key.startsWith("helix:") || (key.startsWith("projected_curve:") || key.startsWith("curve:"))) {
        const std::string id = key.section(':', 1).toStdString();
        if (!key.startsWith("picture:") || true)
            menu.addAction(tr("Edit Feature"), this, [this, id] { emit editFeature(id); });
        showHide();
        menu.addSeparator();
        menu.addAction(tr("Rename"), this, [this, it] { m_tree->editItem(it); });
        menu.addAction(theme::icon("delete"), tr("Delete"), this, [this, id] { emit deleteFeature(id); });
    } else if (key.startsWith("folder:") && false) {
    } else if (key == "doc") {
        menu.addAction(theme::icon("component"), tr("Activate Component"), this, [this] { emit activateComponent({}); });
        menu.addAction(theme::icon("component"), tr("New Component"), this, [this] { emit newComponent({}); });
        menu.addSeparator();
        menu.addAction(tr("Rename"), this, [this, it] { m_tree->editItem(it); });
    } else {
        return;
    }
    execBindableMenu(menu, m_tree->viewport()->mapToGlobal(at), "browser");
}

} // namespace cc::ui

namespace cc::ui {

QStringList BrowserPanel::selectedKeys() const
{
    QStringList keys;
    for (QTreeWidgetItem* it : m_tree->selectedItems())
        keys << it->data(0, kKey).toString();
    return keys;
}

} // namespace cc::ui
