#include "cc/ui/ParametersDialog.h"
#include "cc/ui/DocumentUnits.h"

#include "cc/doc/Definition.h"
#include "cc/doc/Expression.h"
#include "cc/ui/Theme.h"

#include <QAbstractItemView>
#include <QApplication>
#include <QComboBox>
#include <QCompleter>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QPointer>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollBar>
#include <QSettings>
#include <QStringListModel>
#include <QStyledItemDelegate>
#include <QTimer>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <functional>
#include <map>
#include <vector>

namespace cc::ui {

using cc::doc::Json;

namespace {

constexpr int kNameRole = Qt::UserRole;        // a parameter's row: its name
constexpr int kGroupRole = Qt::UserRole + 1;   // a group's row: its key

const char* const kFavorites = "favorites";
const char* const kUser = "user";
const char* const kModel = "model";

QString unitText(cc::doc::UnitKind k)
{
    switch (k) {
    case cc::doc::UnitKind::Length: return QStringLiteral("mm");
    case cc::doc::UnitKind::Angle: return QStringLiteral("deg");
    default: return QObject::tr("No Units");
    }
}

// What a feature's parameter is: the field of its data holding the name, in words.
QString fieldWords(const std::string& key)
{
    static const std::map<std::string, const char*> known = {
        {"distance", "Distance"},       {"distance2", "Distance 2"},    {"taper", "Taper Angle"},
        {"taper2", "Taper Angle 2"},    {"radius", "Radius"},           {"radius2", "Radius 2"},
        {"angle", "Angle"},             {"angle2", "Angle 2"},          {"thickness", "Thickness"},
        {"offset", "Offset"},           {"start_offset", "Start Offset"}, {"to_offset", "Object Offset"},
        {"to_offset2", "Object Offset 2"}, {"thin_thickness", "Wall Thickness"},
        {"thin_thickness2", "Wall Thickness 2"}, {"thin_cap", "Cap Thickness"},
        {"diameter", "Diameter"},       {"depth", "Depth"},             {"cbore_diameter", "Counterbore Diameter"},
        {"cbore_depth", "Counterbore Depth"}, {"csink_diameter", "Countersink Diameter"},
        {"csink_angle", "Countersink Angle"}, {"spacing", "Spacing"},   {"spacing2", "Spacing 2"},
        {"count", "Quantity"},          {"count2", "Quantity 2"},       {"twist", "Twist"},
        {"length", "Length"},           {"factor", "Scale"},
    };
    if (auto it = known.find(key); it != known.end())
        return QObject::tr(it->second);
    QString s = QString::fromStdString(key);
    s.replace('_', ' ');
    if (!s.isEmpty())
        s[0] = s[0].toUpper();
    return s;
}

QString dimensionWords(const std::string& type)
{
    static const std::map<std::string, const char*> known = {
        {"distance", "Linear Dimension"}, {"radius", "Radial Dimension"}, {"diameter", "Diameter Dimension"},
        {"angle", "Angular Dimension"},   {"major_radius", "Major Radius"}, {"minor_radius", "Minor Radius"},
        {"rho", "Rho"},
    };
    if (auto it = known.find(type); it != known.end())
        return QObject::tr(it->second);
    return fieldWords(type);
}

bool findField(const Json& j, const std::string& name, QString& out)
{
    if (j.is_object()) {
        for (auto it = j.begin(); it != j.end(); ++it) {
            if (it.value().is_string() && it.value().get<std::string>() == name) {
                out = it.key() == "value" && j.contains("type") && j["type"].is_string()
                          ? dimensionWords(j["type"].get<std::string>())
                          : fieldWords(it.key());
                return true;
            }
            if (it.value().is_structured() && findField(it.value(), name, out))
                return true;
        }
    } else if (j.is_array()) {
        for (const Json& x : j) {
            if (x.is_structured() && findField(x, name, out))
                return true;
            if (x.is_string() && x.get<std::string>() == name)
                return false;   // (in a plain list: its key is the caller's)
        }
    }
    return false;
}

} // namespace

// The cells' editors: only where a cell can be edited; an expression's completes parameter names
// as they're typed; Tab goes on to the next expression, as a spreadsheet's.
class ParameterDelegate : public QStyledItemDelegate {
public:
    explicit ParameterDelegate(ParametersDialog* dlg) : QStyledItemDelegate(dlg), m_dlg(dlg) {}

    QWidget* createEditor(QWidget* parent, const QStyleOptionViewItem& option, const QModelIndex& index) const override
    {
        const int col = index.column();
        const bool isParam = index.sibling(index.row(), 0).data(kNameRole).isValid();
        if (!isParam || (col != ParametersDialog::ColName && col != ParametersDialog::ColExpression &&
                         col != ParametersDialog::ColComment))
            return nullptr;
        auto* e = qobject_cast<QLineEdit*>(QStyledItemDelegate::createEditor(parent, option, index));
        if (!e)
            return nullptr;
        m_dlg->m_editName = index.sibling(index.row(), 0).data(kNameRole).toString().toStdString();
        m_dlg->m_editColumn = col;
        e->setObjectName("params:editor");
        if (col == ParametersDialog::ColExpression) {
            auto* c = new QCompleter(m_dlg->parameterNames(), e);
            c->setCaseSensitivity(Qt::CaseInsensitive);
            c->setCompletionMode(QCompleter::PopupCompletion);
            c->setWidget(e);
            c->popup()->setObjectName("params:completer");
            static const QRegularExpression word(QStringLiteral("[A-Za-z_][A-Za-z0-9_]*$"));
            QObject::connect(e, &QLineEdit::textEdited, c, [e, c](const QString& text) {
                const QRegularExpressionMatch m = word.match(text.left(e->cursorPosition()));
                if (!m.hasMatch()) {
                    c->popup()->hide();
                    return;
                }
                c->setCompletionPrefix(m.captured());
                if (c->completionCount() > 0)
                    c->complete();
                else
                    c->popup()->hide();
            });
            QObject::connect(c, qOverload<const QString&>(&QCompleter::activated), e, [e](const QString& name) {
                const int at = e->cursorPosition();
                const QRegularExpressionMatch m = word.match(e->text().left(at));
                if (m.hasMatch()) {
                    e->setSelection(at - int(m.captured().size()), int(m.captured().size()));
                    e->insert(name);
                }
            });
        }
        return e;
    }

    void setEditorData(QWidget* editor, const QModelIndex& index) const override
    {
        QStyledItemDelegate::setEditorData(editor, index);
        // A value that was refused: back as it was typed, to be put right.
        if (!m_dlg->m_retryText.isEmpty()) {
            if (auto* e = qobject_cast<QLineEdit*>(editor))
                e->setText(m_dlg->m_retryText);
            m_dlg->m_retryText.clear();
        } else if (auto* e = qobject_cast<QLineEdit*>(editor)) {
            QTimer::singleShot(0, e, [e] { e->selectAll(); });
        }
    }

    bool eventFilter(QObject* o, QEvent* ev) override
    {
        auto* e = qobject_cast<QLineEdit*>(o);
        if (e && ev->type() == QEvent::KeyPress) {
            auto* k = static_cast<QKeyEvent*>(ev);
            if (k->key() == Qt::Key_Tab || k->key() == Qt::Key_Backtab) {
                const int col = m_dlg->m_editColumn;
                const bool back = k->key() == Qt::Key_Backtab || (k->modifiers() & Qt::ShiftModifier);
                m_dlg->m_lastEdited = m_dlg->m_editName;
                m_dlg->m_refused = false;
                QPointer<ParametersDialog> dlg(m_dlg);
                emit commitData(e);
                emit closeEditor(e, QAbstractItemDelegate::NoHint);
                // (A refused value goes back in its editor instead.)
                if (!m_dlg->m_refused)
                    QTimer::singleShot(0, m_dlg, [dlg, col, back] {
                        if (dlg)
                            dlg->editNext(dlg->m_lastEdited, col, back);
                    });
                return true;
            }
        }
        return QStyledItemDelegate::eventFilter(o, ev);
    }

    void destroyEditor(QWidget* editor, const QModelIndex& index) const override
    {
        editor->setObjectName({});   // (it goes later: not to be found by its name till then)
        QStyledItemDelegate::destroyEditor(editor, index);
        m_dlg->m_editName.clear();
        m_dlg->m_editColumn = -1;
        // (What was held back while it was open.)
        QPointer<ParametersDialog> dlg(m_dlg);
        QTimer::singleShot(0, m_dlg, [dlg] {
            if (dlg)
                dlg->refresh();
        });
    }

private:
    ParametersDialog* m_dlg;
};

ParametersDialog::ParametersDialog(QWidget* parent) : QDialog(parent, Qt::Tool)
{
    setObjectName("params:dialog");
    setWindowTitle(tr("Parameters"));
    setModal(false);
    resize(1000, 600);
    applyStyle();

    auto* v = new QVBoxLayout(this);
    v->setContentsMargins(10, 10, 10, 10);
    v->setSpacing(8);

    auto* bar = new QHBoxLayout;
    m_add = new QPushButton(QStringLiteral("+  ") + tr("User Parameter"), this);
    m_add->setObjectName("params:add");
    m_add->setAutoDefault(false);
    connect(m_add, &QPushButton::clicked, this, [this] { startAdd(); });
    bar->addWidget(m_add);
    m_remove = new QPushButton(tr("Delete"), this);
    m_remove->setObjectName("params:delete");
    m_remove->setAutoDefault(false);
    m_remove->setEnabled(false);
    m_remove->setToolTip(tr("Delete the selected user parameter"));
    connect(m_remove, &QPushButton::clicked, this, [this] { removeSelected(); });
    bar->addWidget(m_remove);
    bar->addStretch(1);
    m_filter = new QLineEdit(this);
    m_filter->setObjectName("params:filter");
    m_filter->setPlaceholderText(tr("Filter parameters"));
    m_filter->setClearButtonEnabled(true);
    m_filter->setFixedWidth(240);
    connect(m_filter, &QLineEdit::textChanged, this, [this] { applyFilter(); });
    bar->addWidget(m_filter);
    v->addLayout(bar);

    // A new user parameter: in the window, not a modal box over it.
    m_addForm = new QFrame(this);
    m_addForm->setObjectName("params:add_form");
    auto* form = new QHBoxLayout(m_addForm);
    form->setContentsMargins(0, 0, 0, 0);
    form->setSpacing(6);
    auto field = [&](const QString& label, QWidget* w, int stretch) {
        form->addWidget(new QLabel(label, m_addForm));
        form->addWidget(w, stretch);
    };
    m_newName = new QLineEdit(m_addForm);
    m_newName->setObjectName("params:new_name");
    field(tr("Name"), m_newName, 2);
    m_newUnit = new QComboBox(m_addForm);
    m_newUnit->setObjectName("params:new_unit");
    m_newUnit->addItem(QStringLiteral("mm"), "length");
    m_newUnit->addItem(QStringLiteral("deg"), "angle");
    m_newUnit->addItem(tr("No Units"), "unitless");
    field(tr("Unit"), m_newUnit, 0);
    m_newExpression = new QLineEdit(m_addForm);
    m_newExpression->setObjectName("params:new_expression");
    field(tr("Expression"), m_newExpression, 3);
    m_newComment = new QLineEdit(m_addForm);
    m_newComment->setObjectName("params:new_comment");
    field(tr("Comment"), m_newComment, 3);
    auto* ok = new QPushButton(tr("Add"), m_addForm);
    ok->setObjectName("params:new_ok");
    ok->setAutoDefault(false);
    connect(ok, &QPushButton::clicked, this, [this] { finishAdd(); });
    form->addWidget(ok);
    auto* cancel = new QPushButton(tr("Cancel"), m_addForm);
    cancel->setAutoDefault(false);
    connect(cancel, &QPushButton::clicked, this, [this] {
        m_addForm->hide();
        showMessage({});
    });
    form->addWidget(cancel);
    for (QLineEdit* e : {m_newName, m_newExpression, m_newComment})
        connect(e, &QLineEdit::returnPressed, this, [this] { finishAdd(); });
    m_addForm->hide();
    v->addWidget(m_addForm);

    m_tree = new QTreeWidget(this);
    m_tree->setObjectName("params:tree");
    m_tree->viewport()->setObjectName("params:tree_view");
    m_tree->setColumnCount(ColCount);
    m_tree->setHeaderLabels({tr("Parameter"), QStringLiteral("★"), tr("Name"), tr("Unit"), tr("Expression"), tr("Value"),
                             tr("Comments")});
    m_tree->setItemDelegate(new ParameterDelegate(this));
    m_tree->setEditTriggers(QAbstractItemView::EditKeyPressed);   // (a click: cellClicked)
    m_tree->setSelectionMode(QAbstractItemView::SingleSelection);
    m_tree->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_tree->setRootIsDecorated(true);
    m_tree->setUniformRowHeights(true);
    m_tree->setAlternatingRowColors(false);
    auto* h = m_tree->header();
    h->setStretchLastSection(true);
    h->setSectionsMovable(false);
    h->setSectionResizeMode(ColStar, QHeaderView::Fixed);
    h->resizeSection(ColParameter, 220);
    h->resizeSection(ColStar, 30);
    h->resizeSection(ColName, 130);
    h->resizeSection(ColUnit, 70);
    h->resizeSection(ColExpression, 210);
    h->resizeSection(ColValue, 110);
    connect(m_tree, &QTreeWidget::itemChanged, this, [this](QTreeWidgetItem* item, int col) {
        if (!m_updating)
            cellEdited(item, col);
    });
    connect(m_tree, &QTreeWidget::itemClicked, this, [this](QTreeWidgetItem* item, int col) { cellClicked(item, col); });
    connect(m_tree, &QTreeWidget::itemSelectionChanged, this, [this] { selectionChanged(); });
    connect(m_tree, &QTreeWidget::itemCollapsed, this, [this](QTreeWidgetItem* item) {
        if (!m_updating)
            m_collapsed.insert(item->data(0, kGroupRole).toString().toStdString());
    });
    connect(m_tree, &QTreeWidget::itemExpanded, this, [this](QTreeWidgetItem* item) {
        if (!m_updating)
            m_collapsed.erase(item->data(0, kGroupRole).toString().toStdString());
    });
    v->addWidget(m_tree, 1);

    auto* bottom = new QHBoxLayout;
    m_message = new QLabel(this);
    m_message->setObjectName("params:message");
    m_message->setStyleSheet(QStringLiteral("color: %1;").arg(theme::pal().danger.name()));
    m_message->setWordWrap(true);
    bottom->addWidget(m_message, 1);
    auto* close = new QPushButton(tr("Close"), this);
    close->setObjectName("params:close");
    close->setAutoDefault(false);
    connect(close, &QPushButton::clicked, this, [this] { this->close(); });
    bottom->addWidget(close);
    v->addLayout(bottom);

    const QByteArray geo = QSettings().value("params/geometry").toByteArray();
    if (!geo.isEmpty())
        restoreGeometry(geo);
}

void ParametersDialog::hideEvent(QHideEvent* e)
{
    QSettings().setValue("params/geometry", saveGeometry());
    QDialog::hideEvent(e);
}

void ParametersDialog::applyStyle()
{
    const theme::Palette& p = theme::pal();
    setStyleSheet(QStringLiteral(
        "#params\\:dialog { background: %1; }"
        "QHeaderView::section { background: %2; color: %3; border: none; border-bottom: 1px solid %4;"
        " border-right: 1px solid %4; padding: 4px 6px; font-weight: 600; }"
        "QTreeWidget { background: %5; border: 1px solid %4; alternate-background-color: %1; }"
        "QTreeWidget::item { height: 24px; }"
        "QPushButton { padding: 4px 12px; border: 1px solid %6; border-radius: 2px; background: %5; color: %7; }"
        "QPushButton:hover { border-color: %8; }"
        "QPushButton:disabled { color: %3; border-color: %4; }")
                      .arg(p.card.name(), p.toolbar.name(), p.textDim.name(), p.separator.name(), p.field.name(),
                           p.fieldBorder.name(), p.text.name(), p.accent.name()));
}

void ParametersDialog::themeChanged()
{
    applyStyle();
    m_structure.clear();
    refresh();
}

bool ParametersDialog::event(QEvent* e)
{
    // The app's single-key commands (E: extrude, L: line, ...) reach every window: keys typed here
    // are for here.
    if (e->type() == QEvent::ShortcutOverride) {
        auto* k = static_cast<QKeyEvent*>(e);
        const bool plain = !(k->modifiers() & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier));
        if (plain && (!k->text().isEmpty() || k->key() == Qt::Key_Delete || k->key() == Qt::Key_Backspace)) {
            e->accept();
            return true;
        }
    }
    return QDialog::event(e);
}

void ParametersDialog::keyPressEvent(QKeyEvent* e)
{
    if (e->key() == Qt::Key_Delete && m_tree->hasFocus()) {
        removeSelected();
        return;
    }
    if (e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter)
        return;   // (not the first button)
    QDialog::keyPressEvent(e);
}

void ParametersDialog::setDocument(std::shared_ptr<cc::doc::Document> doc)
{
    m_doc = std::move(doc);
    m_structure.clear();
    m_collapsed.clear();
    showMessage({});
    refresh();
}

QStringList ParametersDialog::parameterNames() const
{
    QStringList out;
    if (m_doc)
        for (const cc::doc::Parameter& p : m_doc->definition()->params.all())
            out << QString::fromStdString(p.name);
    out.sort(Qt::CaseInsensitive);
    return out;
}

void ParametersDialog::refresh()
{
    if (!isVisible() || !m_doc)
        return;
    const auto def = m_doc->definition();
    m_newUnit->setItemText(0, units::length(*def));
    // What the rows are: rebuilt only when that changes, so a change of value doesn't lose the
    // place, the scroll or a cell being edited.
    std::string structure;
    for (const cc::doc::Parameter& p : def->params.all())
        structure += p.name + (p.favorite ? "*" : "") + (p.user ? "u" : "m") + p.owner + ";";
    for (const auto& f : def->features)
        structure += f->id + "=" + f->name + ";";
    if (structure != m_structure) {
        if (m_editColumn >= 0)
            return;   // (when the edit is over)
        m_structure = structure;
        rebuild();
        return;
    }
    m_updating = true;
    const cc::doc::ParameterValues values = def->params.evaluate();
    std::function<void(QTreeWidgetItem*)> walk = [&](QTreeWidgetItem* it) {
        if (it->data(0, kNameRole).isValid())
            updateRow(it, values);
        for (int i = 0; i < it->childCount(); ++i)
            walk(it->child(i));
    };
    for (int i = 0; i < m_tree->topLevelItemCount(); ++i)
        walk(m_tree->topLevelItem(i));
    m_updating = false;
}

void ParametersDialog::updateRow(QTreeWidgetItem* item, const cc::doc::ParameterValues& values)
{
    const auto def = m_doc->definition();
    const std::string name = item->data(0, kNameRole).toString().toStdString();
    const cc::doc::Parameter* p = def->params.find(name);
    if (!p)
        return;
    const auto v = values.find(name);
    auto put = [&](int col, const QString& text) {
        if (col == m_editColumn && name == m_editName)
            return;
        if (item->text(col) != text)
            item->setText(col, text);
    };
    put(ColStar, p->favorite ? QStringLiteral("★") : QStringLiteral("☆"));
    put(ColName, QString::fromStdString(p->name));
    put(ColUnit, p->unit == cc::doc::UnitKind::Length ? units::length(*def) : unitText(p->unit));
    put(ColExpression, QString::fromStdString(p->expression));
    // (A model parameter's comment starts as its feature's name, the row's group already says so.)
    const auto owner = p->user ? nullptr : def->feature(p->owner);
    put(ColComment, owner && owner->name == p->comment ? QString() : QString::fromStdString(p->comment));
    if (v != values.end() && v->second.ok()) {
        put(ColValue, p->unit == cc::doc::UnitKind::Length && units::length(*def) != "mm" ? units::format(v->second.value, units::length(*def), 1, 6)
                                                        : QString::fromStdString(cc::doc::formatValue(v->second.value, p->unit)));
        item->setForeground(ColValue, theme::pal().text);
        item->setToolTip(ColValue, {});
    } else {
        put(ColValue, tr("Error"));
        item->setForeground(ColValue, theme::pal().danger);
        item->setToolTip(ColValue, v != values.end() ? QString::fromStdString(v->second.error) : QString());
    }
    item->setForeground(ColStar, p->favorite ? theme::pal().favorite : theme::pal().textDim);
    item->setForeground(ColParameter, theme::pal().textDim);
    item->setForeground(ColUnit, theme::pal().textDim);
}

void ParametersDialog::rebuild()
{
    m_updating = true;
    const auto def = m_doc->definition();
    const int scroll = m_tree->verticalScrollBar()->value();
    const QString currentName = m_tree->currentItem() ? m_tree->currentItem()->data(0, kNameRole).toString() : QString();
    m_tree->clear();
    const cc::doc::ParameterValues values = def->params.evaluate();

    auto group = [&](QTreeWidgetItem* parent, const std::string& key, const QString& title) {
        auto* g = parent ? new QTreeWidgetItem(parent) : new QTreeWidgetItem(m_tree);
        g->setText(ColParameter, title);
        g->setData(0, kGroupRole, QString::fromStdString(key));
        g->setFirstColumnSpanned(true);
        QFont f = g->font(0);
        f.setWeight(QFont::DemiBold);
        g->setFont(0, f);
        return g;
    };
    auto row = [&](QTreeWidgetItem* parent, const cc::doc::Parameter& p, const QString& what) {
        auto* it = new QTreeWidgetItem(parent);
        it->setData(0, kNameRole, QString::fromStdString(p.name));
        it->setFlags(it->flags() | Qt::ItemIsEditable);
        it->setText(ColParameter, what);
        updateRow(it, values);
        return it;
    };
    auto whatIs = [&](const cc::doc::Parameter& p) {
        if (p.user)
            return tr("User Parameter");
        QString what;
        if (const auto f = def->feature(p.owner); f && findField(f->data, p.name, what))
            return what;
        return tr("Dimension");
    };

    std::vector<QTreeWidgetItem*> groups;
    // Favorites first (only when there are some).
    bool anyFavorite = false;
    for (const cc::doc::Parameter& p : def->params.all())
        anyFavorite = anyFavorite || p.favorite;
    if (anyFavorite) {
        auto* g = group(nullptr, kFavorites, tr("Favorites"));
        groups.push_back(g);
        for (const cc::doc::Parameter& p : def->params.all())
            if (p.favorite)
                row(g, p, whatIs(p));
    }
    auto* user = group(nullptr, kUser, tr("User Parameters"));
    groups.push_back(user);
    for (const cc::doc::Parameter& p : def->params.all())
        if (p.user)
            row(user, p, whatIs(p));
    // The model's: by the feature that owns them, in timeline order.
    auto* model = group(nullptr, kModel, tr("Model Parameters"));
    groups.push_back(model);
    for (const auto& f : def->features) {
        QTreeWidgetItem* g = nullptr;
        for (const cc::doc::Parameter& p : def->params.all()) {
            if (p.user || p.owner != f->id)
                continue;
            if (!g) {
                g = group(model, "feature:" + f->id, QString::fromStdString(f->name));
                groups.push_back(g);
            }
            row(g, p, whatIs(p));
        }
    }
    for (QTreeWidgetItem* g : groups)
        g->setExpanded(!m_collapsed.count(g->data(0, kGroupRole).toString().toStdString()));
    if (!currentName.isEmpty())
        if (QTreeWidgetItem* it = itemFor(currentName.toStdString()))
            m_tree->setCurrentItem(it);
    m_updating = false;
    applyFilter();
    m_tree->verticalScrollBar()->setValue(scroll);
}

QTreeWidgetItem* ParametersDialog::itemFor(const std::string& name) const
{
    // Its own group's row rather than its Favorites one (the last found).
    QTreeWidgetItem* found = nullptr;
    std::function<void(QTreeWidgetItem*)> walk = [&](QTreeWidgetItem* it) {
        if (it->data(0, kNameRole).toString().toStdString() == name)
            found = it;
        for (int i = 0; i < it->childCount(); ++i)
            walk(it->child(i));
    };
    for (int i = 0; i < m_tree->topLevelItemCount(); ++i)
        walk(m_tree->topLevelItem(i));
    return found;
}

void ParametersDialog::applyFilter()
{
    const QString f = m_filter->text().trimmed();
    std::function<bool(QTreeWidgetItem*)> walk = [&](QTreeWidgetItem* it) {
        bool any = false;
        if (it->data(0, kNameRole).isValid()) {
            any = f.isEmpty();
            for (int c : {int(ColParameter), int(ColName), int(ColExpression), int(ColComment)})
                any = any || it->text(c).contains(f, Qt::CaseInsensitive);
        } else {
            for (int i = 0; i < it->childCount(); ++i)
                any = walk(it->child(i)) || any;
            // (The user's group shows even when it's empty: it's where the + puts them.)
            any = any || (f.isEmpty() && it->data(0, kGroupRole).toString() == kUser);
        }
        it->setHidden(!any);
        return any;
    };
    for (int i = 0; i < m_tree->topLevelItemCount(); ++i)
        walk(m_tree->topLevelItem(i));
}

bool ParametersDialog::apply(const char* op, const Json& args)
{
    try {
        m_doc->apply(op, args);
        showMessage({});
        return true;
    } catch (const std::exception& e) {
        showMessage(QString::fromUtf8(e.what()));
        return false;
    }
}

void ParametersDialog::showMessage(const QString& text)
{
    m_message->setText(text);
}

void ParametersDialog::cellEdited(QTreeWidgetItem* item, int column)
{
    const std::string name = item->data(0, kNameRole).toString().toStdString();
    if (name.empty() || !m_doc)
        return;
    const cc::doc::Parameter* p = m_doc->definition()->params.find(name);
    if (!p)
        return;
    const QString text = item->text(column).trimmed();
    bool ok = true;
    std::string newName = name;
    if (column == ColExpression) {
        if (text.toStdString() == p->expression)
            return;
        const QString expression = p->unit == cc::doc::UnitKind::Length ? units::input(text, "mm", *m_doc->definition()) : text;
        ok = apply("param.set", {{"name", name}, {"expression", expression.toStdString()}});
    } else if (column == ColName) {
        if (text.toStdString() == name)
            return;
        ok = apply("param.rename", {{"from", name}, {"to", text.toStdString()}});
        if (ok)
            newName = text.toStdString();
    } else if (column == ColComment) {
        if (text.toStdString() == p->comment)
            return;
        ok = apply("param.comment", {{"name", name}, {"comment", text.toStdString()}});
    } else {
        return;
    }
    if (!ok) {
        // Refused: as it was in the table, and back in the editor as typed, to be put right.
        const QString typed = text;
        m_refused = true;
        m_updating = true;
        updateRow(item, m_doc->definition()->params.evaluate());
        m_updating = false;
        // (The same refusal again, a click away say: let go of it, the message stays.)
        const std::string refusal = name + "|" + std::to_string(column) + "|" + typed.toStdString();
        if (refusal == m_lastRefusal) {
            m_lastRefusal.clear();
            return;
        }
        m_lastRefusal = refusal;
        QPointer<ParametersDialog> self(this);
        QTimer::singleShot(0, this, [self, name, column, typed] {
            if (self)
                self->editCell(name, column, typed);
        });
        return;
    }
    m_lastEdited = newName;
    m_lastRefusal.clear();
    if (column == ColName) {
        // Its row (and any twin in Favorites) by its new name; what's in the document follows.
        m_updating = true;
        std::function<void(QTreeWidgetItem*)> walk = [&](QTreeWidgetItem* it) {
            if (it->data(0, kNameRole).toString().toStdString() == name)
                it->setData(0, kNameRole, QString::fromStdString(newName));
            for (int i = 0; i < it->childCount(); ++i)
                walk(it->child(i));
        };
        for (int i = 0; i < m_tree->topLevelItemCount(); ++i)
            walk(m_tree->topLevelItem(i));
        m_updating = false;
    }
    QTimer::singleShot(0, this, [this] { refresh(); });
}

void ParametersDialog::cellClicked(QTreeWidgetItem* item, int column)
{
    const std::string name = item->data(0, kNameRole).toString().toStdString();
    if (name.empty() || !m_doc)
        return;
    if (column == ColStar) {
        if (const cc::doc::Parameter* p = m_doc->definition()->params.find(name))
            apply("param.favorite", {{"name", name}, {"favorite", !p->favorite}});
        QTimer::singleShot(0, this, [this] { refresh(); });
        return;
    }
    if (column == ColName || column == ColExpression || column == ColComment)
        m_tree->editItem(item, column);
}

void ParametersDialog::editCell(const std::string& name, int column, const QString& text)
{
    if (QTreeWidgetItem* it = itemFor(name)) {
        m_retryText = text;
        m_tree->setCurrentItem(it, column);
        m_tree->editItem(it, column);
    }
}

void ParametersDialog::editNext(const std::string& name, int column, bool back)
{
    // The next (or last) parameter's same cell, in the order they're shown.
    std::vector<QTreeWidgetItem*> rows;
    std::function<void(QTreeWidgetItem*)> walk = [&](QTreeWidgetItem* it) {
        if (it->isHidden())
            return;
        if (it->data(0, kNameRole).isValid())
            rows.push_back(it);
        if (it->isExpanded())
            for (int i = 0; i < it->childCount(); ++i)
                walk(it->child(i));
    };
    for (int i = 0; i < m_tree->topLevelItemCount(); ++i)
        walk(m_tree->topLevelItem(i));
    if (rows.empty())
        return;
    int at = -1;
    for (size_t i = 0; i < rows.size(); ++i)
        if (rows[i]->data(0, kNameRole).toString().toStdString() == name)
            at = int(i);
    const int n = int(rows.size());
    QTreeWidgetItem* next = rows[size_t(at < 0 ? 0 : (at + (back ? n - 1 : 1)) % n)];
    m_tree->setCurrentItem(next, column);
    m_tree->scrollToItem(next);
    m_tree->editItem(next, column);
}

void ParametersDialog::startAdd()
{
    m_newName->clear();
    m_newExpression->clear();
    m_newComment->clear();
    m_newUnit->setCurrentIndex(0);
    m_addForm->show();
    m_newName->setFocus();
    showMessage({});
}

void ParametersDialog::finishAdd()
{
    if (!m_doc)
        return;
    const std::string name = m_newName->text().trimmed().toStdString();
    const QString text = m_newExpression->text().trimmed();
    const std::string expr = (m_newUnit->currentData().toString() == "length" ? units::input(text, "mm", *m_doc->definition()) : text).toStdString();
    if (name.empty()) {
        showMessage(tr("Give the parameter a name"));
        m_newName->setFocus();
        return;
    }
    if (expr.empty()) {
        showMessage(tr("Give the parameter an expression"));
        m_newExpression->setFocus();
        return;
    }
    if (!apply("param.add", {{"name", name}, {"expression", expr}, {"unit", m_newUnit->currentData().toString().toStdString()},
                             {"comment", m_newComment->text().trimmed().toStdString()}}))
        return;
    m_addForm->hide();
    refresh();
    if (QTreeWidgetItem* it = itemFor(name)) {
        m_tree->setCurrentItem(it);
        m_tree->scrollToItem(it);
    }
}

void ParametersDialog::removeSelected()
{
    if (!m_doc || !m_tree->currentItem())
        return;
    const std::string name = m_tree->currentItem()->data(0, kNameRole).toString().toStdString();
    if (name.empty())
        return;
    if (apply("param.remove", {{"name", name}}))
        refresh();
}

void ParametersDialog::selectionChanged()
{
    bool user = false;
    if (m_doc && m_tree->currentItem())
        if (const cc::doc::Parameter* p =
                m_doc->definition()->params.find(m_tree->currentItem()->data(0, kNameRole).toString().toStdString()))
            user = p->user;
    m_remove->setEnabled(user);
}

} // namespace cc::ui
