#include "cc/ui/KeyBindings.h"
#include "KeyBindingAliases.h"

#include <QCheckBox>
#include <QAction>
#include <QComboBox>
#include <QFile>
#include <QFileDialog>
#include <QFormLayout>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QKeySequenceEdit>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSaveFile>
#include <QSettings>
#include <QSignalBlocker>
#include <QTreeWidget>
#include <QVBoxLayout>

namespace cc::ui {
namespace {
QString bindingsText(const QList<QKeySequence>& keys)
{
    QStringList out;
    for (const auto& key : keys) out << key.toString(QKeySequence::NativeText);
    return out.join("  /  ");
}
QString contextText(const KeyBindings::Entry& e)
{
    if (!positionMenuCommand(e.id).isEmpty()) return QObject::tr("Application (%1 binding)").arg(e.category);
    bool sketch = false, model = false;
    for (const auto& action : e.actions)
        if (action && action->parent()) {
            if (action->property("keybindContext").toString() == "sketch") sketch = true;
            else model = true;
        }
    if (sketch && model) return QObject::tr("Model / Sketch");
    if (e.context == "global") return QObject::tr("Application");
    if (e.context == "sketch") return QObject::tr("Sketch");
    if (e.context == "context") return QObject::tr("Current selection");
    return e.category;
}

class KeyBindingsPage : public QWidget {
public:
    KeyBindingsPage(KeyBindings* bindings, QWidget* parent) : QWidget(parent), m_bindings(bindings)
    {
        setObjectName("keybindings:page");
        setProperty("keybindEditor", true);
        auto* layout = new QVBoxLayout(this);
        auto* about = new QLabel(tr("Bind commands, controls and menu actions. Shared model/sketch commands follow the current editing mode. Tool bindings work while that tool is open; menu actions use the current selection. Changes are saved when you apply them."), this);
        about->setWordWrap(true);
        layout->addWidget(about);
        auto* searchRow = new QHBoxLayout;
        m_search = new QLineEdit(this);
        m_search->setObjectName("keybindings:search");
        m_search->setPlaceholderText(tr("Search actions, tools or keys"));
        m_search->setClearButtonEnabled(true);
        searchRow->addWidget(m_search, 1);
        m_filter = new QComboBox(this);
        m_filter->setObjectName("keybindings:filter");
        m_filter->addItems({tr("All actions"), tr("Assigned"), tr("Unassigned"), tr("Customized"), tr("Available now")});
        searchRow->addWidget(m_filter);
        layout->addLayout(searchRow);
        m_tree = new QTreeWidget(this);
        m_tree->setObjectName("keybindings:tree");
        m_tree->setColumnCount(3);
        m_tree->setHeaderLabels({tr("Action"), tr("Context"), tr("Keys")});
        m_tree->setRootIsDecorated(false);
        m_tree->setUniformRowHeights(true);
        m_tree->setSelectionMode(QAbstractItemView::SingleSelection);
        m_tree->header()->setSectionResizeMode(0, QHeaderView::Stretch);
        m_tree->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
        m_tree->header()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
        m_tree->header()->setResizeContentsPrecision(40);
        layout->addWidget(m_tree, 1);
        m_summary = new QLabel(this);
        m_summary->setObjectName("keybindings:summary");
        layout->addWidget(m_summary);
        m_title = new QLabel(this);
        m_title->setWordWrap(true);
        m_title->setObjectName("keybindings:action");
        layout->addWidget(m_title);
        auto* keys = new QHBoxLayout;
        keys->addWidget(new QLabel(tr("Primary"), this));
        m_primary = new QKeySequenceEdit(this);
        m_primary->setObjectName("keybindings:primary");
        m_primary->setMaximumSequenceLength(4);
        m_primary->setFinishingKeyCombinations({}); // Tab is bindable too; click outside to leave the recorder.
        m_primary->setClearButtonEnabled(true);
        keys->addWidget(m_primary, 1);
        keys->addWidget(new QLabel(tr("Alternate"), this));
        m_alternate = new QKeySequenceEdit(this);
        m_alternate->setObjectName("keybindings:alternate");
        m_alternate->setMaximumSequenceLength(4);
        m_alternate->setFinishingKeyCombinations({});
        m_alternate->setClearButtonEnabled(true);
        keys->addWidget(m_alternate, 1);
        layout->addLayout(keys);
        m_value = new QLineEdit(this);
        m_value->setObjectName("keybindings:value");
        m_value->setPlaceholderText(tr("Optional value, such as 10 mm; leave empty to focus the field"));
        layout->addWidget(m_value);
        m_message = new QLabel(this);
        m_message->setObjectName("keybindings:message");
        m_message->setWordWrap(true);
        layout->addWidget(m_message);
        auto* editRow = new QHBoxLayout;
        auto* apply = button(editRow, tr("Apply"), "keybindings:apply");
        m_replace = button(editRow, tr("Replace conflicts"), "keybindings:replace");
        auto* clear = button(editRow, tr("Clear binding"), "keybindings:clear");
        auto* reset = button(editRow, tr("Reset action"), "keybindings:reset");
        editRow->addStretch();
        layout->addLayout(editRow);
        auto* profileRow = new QHBoxLayout;
        auto* importButton = button(profileRow, tr("Import…"), "keybindings:import");
        auto* exportButton = button(profileRow, tr("Export…"), "keybindings:export");
        profileRow->addStretch();
        auto* resetAll = button(profileRow, tr("Reset all bindings"), "keybindings:reset_all");
        layout->addLayout(profileRow);
        auto* heldRow = new QHBoxLayout;
        heldRow->addWidget(new QLabel(tr("Line tool: hold for a tangent arc"), this));
        auto* held = new QComboBox(this);
        held->setObjectName("shortcuts:arc_modifier");
        for (const auto& value : QStringList{"ctrl", "shift", "alt", "none"}) {
            held->addItem(value == "ctrl" ? tr("Ctrl") : value == "shift" ? tr("Shift") : value == "alt" ? tr("Alt") : tr("None"), value);
            if (value == QSettings().value("sketch/arcModifier", "ctrl").toString()) held->setCurrentIndex(held->count() - 1);
        }
        heldRow->addWidget(held);
        heldRow->addStretch();
        layout->addLayout(heldRow);
        connect(held, &QComboBox::currentIndexChanged, this, [this, held] {
            QSettings().setValue("sketch/arcModifier", held->currentData());
            emit m_bindings->bindingsChanged();
        });
        connect(m_search, &QLineEdit::textChanged, this, [this] { filter(); });
        connect(m_filter, &QComboBox::currentIndexChanged, this, [this] { filter(); });
        connect(m_tree, &QTreeWidget::currentItemChanged, this, [this] { selected(); });
        connect(m_primary, &QKeySequenceEdit::keySequenceChanged, this, [this] { conflicts(); });
        connect(m_alternate, &QKeySequenceEdit::keySequenceChanged, this, [this] { conflicts(); });
        connect(apply, &QPushButton::clicked, this, [this] { assign(false); });
        connect(m_replace, &QPushButton::clicked, this, [this] { assign(true); });
        connect(clear, &QPushButton::clicked, this, [this] { m_bindings->assign(id(), {}, m_value->text()); });
        connect(reset, &QPushButton::clicked, this, [this] { if (!id().isEmpty()) m_bindings->reset(id()); });
        connect(resetAll, &QPushButton::clicked, this, [this] { m_bindings->reset(); });
        connect(importButton, &QPushButton::clicked, this, [this] {
            const QString path = QFileDialog::getOpenFileName(this, tr("Import keybindings"), {}, tr("CleanCAD keybindings (*.json)"));
            if (path.isEmpty()) return;
            QFile file(path);
            if (!file.open(QIODevice::ReadOnly)) { m_message->setText(file.errorString()); return; }
            QJsonParseError error;
            const auto document = QJsonDocument::fromJson(file.readAll(), &error);
            if (error.error != QJsonParseError::NoError) { m_message->setText(error.errorString()); return; }
            const QString failure = m_bindings->importProfile(document.object());
            m_message->setText(failure.isEmpty() ? tr("Bindings imported.") : failure);
        });
        connect(exportButton, &QPushButton::clicked, this, [this] {
            const QString path = QFileDialog::getSaveFileName(this, tr("Export keybindings"), "CleanCAD-keybindings.json", tr("CleanCAD keybindings (*.json)"));
            if (path.isEmpty()) return;
            QSaveFile file(path);
            if (!file.open(QIODevice::WriteOnly)) { m_message->setText(file.errorString()); return; }
            const auto bytes = QJsonDocument(m_bindings->profile()).toJson(QJsonDocument::Indented);
            if (file.write(bytes) != bytes.size() || !file.commit()) { m_message->setText(file.errorString()); return; }
            m_message->setText(tr("Bindings exported."));
        });
        m_refresh.setSingleShot(true);
        connect(&m_refresh, &QTimer::timeout, this, [this] { refresh(); });
        connect(bindings, &KeyBindings::catalogChanged, this, [this] { if (!m_refresh.isActive()) m_refresh.start(0); });
        connect(bindings, &KeyBindings::bindingsChanged, this, [this] { refresh(); });
        connect(bindings, &KeyBindings::editorSelectionChanged, this, [this](const QString& selectedId) { select(selectedId); });
        refresh();
        select(bindings->editorSelection());
    }

private:
    QPushButton* button(QHBoxLayout* row, const QString& label, const char* object)
    {
        auto* button = new QPushButton(label, this);
        button->setObjectName(QLatin1String(object));
        row->addWidget(button);
        return button;
    }
    QString id() const { return m_tree->currentItem() ? m_tree->currentItem()->data(0, Qt::UserRole).toString() : QString(); }
    QList<QKeySequence> keys() const
    {
        QList<QKeySequence> keys;
        if (!m_primary->keySequence().isEmpty()) keys << m_primary->keySequence();
        if (!m_alternate->keySequence().isEmpty()) keys << m_alternate->keySequence();
        return keys;
    }
    void refresh()
    {
        const QString keep = id();
        const QSignalBlocker block(m_tree);
        m_tree->setUpdatesEnabled(false);
        m_tree->clear();
        int assigned = 0;
        for (const auto& [id, entry] : m_bindings->entries()) {
            // New assignments use the real command. Previously assigned menu IDs remain visible/editable and keep
            // all their keys; clearing one removes the redundant row without discarding any other saved binding.
            if (!positionMenuCommand(id).isEmpty() && entry.keys.isEmpty()) continue;
            auto* item = new QTreeWidgetItem(m_tree, {entry.label, contextText(entry), bindingsText(entry.keys)});
            item->setData(0, Qt::UserRole, id);
            item->setData(0, Qt::UserRole + 1, id); // generic scripted tree-row lookup
            item->setToolTip(0, entry.category + "\n" + id);
            assigned += !entry.keys.isEmpty();
            if (id == keep) m_tree->setCurrentItem(item);
        }
        m_tree->sortItems(0, Qt::AscendingOrder);
        m_summary->setText(tr("%1 actions · %2 assigned").arg(m_tree->topLevelItemCount()).arg(assigned));
        filter();
        selected();
        m_tree->setUpdatesEnabled(true);
    }
    void select(const QString& wanted)
    {
        if (wanted.isEmpty()) return;
        m_search->clear();
        m_filter->setCurrentIndex(0);
        for (int i = 0; i < m_tree->topLevelItemCount(); ++i) {
            auto* item = m_tree->topLevelItem(i);
            if (item->data(0, Qt::UserRole).toString() == wanted) { m_tree->setCurrentItem(item); m_tree->scrollToItem(item); break; }
        }
    }
    void filter()
    {
        const bool updates = m_tree->updatesEnabled();
        m_tree->setUpdatesEnabled(false);
        for (int i = 0; i < m_tree->topLevelItemCount(); ++i) {
            auto* item = m_tree->topLevelItem(i);
            const auto* e = m_bindings->entry(item->data(0, Qt::UserRole).toString());
            if (!e) continue;
            const QString text = e->label + " " + e->category + " " + e->id + " " + bindingsText(e->keys);
            const bool mode = m_filter->currentIndex() == 0 || (m_filter->currentIndex() == 1 && !e->keys.isEmpty()) ||
                              (m_filter->currentIndex() == 2 && e->keys.isEmpty()) ||
                              (m_filter->currentIndex() == 3 && (e->keys != e->defaults || !e->argument.isEmpty())) ||
                              (m_filter->currentIndex() == 4 && (!e->available || e->available()));
            item->setHidden(!mode || !text.contains(m_search->text(), Qt::CaseInsensitive));
        }
        m_tree->setUpdatesEnabled(updates);
    }
    void selected()
    {
        const auto* e = m_bindings->entry(id());
        const QSignalBlocker a(m_primary), b(m_alternate);
        m_primary->setKeySequence(e ? e->keys.value(0) : QKeySequence{});
        m_alternate->setKeySequence(e ? e->keys.value(1) : QKeySequence{});
        m_value->setVisible(e && e->takesValue);
        m_value->setText(e ? e->argument : QString());
        m_title->setText(e ? tr("%1 — %2\nDefault: %3").arg(e->label, contextText(*e), e->defaults.isEmpty() ? tr("Unassigned") : bindingsText(e->defaults))
                           : tr("Select an action to edit its binding."));
        conflicts();
    }
    void conflicts()
    {
        QStringList names;
        for (const auto& other : m_bindings->conflicts(id(), keys()))
            if (const auto* e = m_bindings->entry(other)) names << e->label;
        m_replace->setVisible(!names.isEmpty());
        m_message->setText(names.isEmpty() ? tr("Press a shortcut or a sequence of up to four keys, then Apply. Typing in text fields keeps its normal editing keys.")
                                          : tr("Conflicts with: %1. Choose another binding, or replace these conflicts.").arg(names.join(", ")));
    }
    void assign(bool replace)
    {
        const QString error = m_bindings->assign(id(), keys(), m_value->text(), replace);
        m_message->setText(error.isEmpty() ? tr("Binding saved.") : error);
    }
    KeyBindings* m_bindings;
    QLineEdit *m_search, *m_value;
    QComboBox* m_filter;
    QTreeWidget* m_tree;
    QKeySequenceEdit *m_primary, *m_alternate;
    QLabel *m_summary, *m_title, *m_message;
    QPushButton* m_replace;
    QTimer m_refresh;
};
}

QWidget* KeyBindings::createPage(QWidget* parent) { return new KeyBindingsPage(this, parent); }

} // namespace cc::ui
