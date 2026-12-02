#include "cc/ui/ProjectPanel.h"
#include "cc/ui/KeyBindings.h"

#include "cc/doc/Sheet.h"
#include "cc/kernel/Mesh.h"
#include "cc/render/ViewWindow.h"

#include <QApplication>
#include <QFile>
#include <QFileInfo>
#include <QTextStream>
#include <QTreeWidget>
#include <cmath>
#include <map>
#include <QComboBox>
#include <QLineEdit>
#include <set>

#include "cc/doc/Document.h"
#include "cc/doc/Project.h"
#include "cc/doc/Dependencies.h"
#include "cc/render/Viewport.h"
#include "cc/ui/Canvas.h"
#include "cc/ui/Theme.h"

#include <QCheckBox>
#include <QDateTime>
#include <QDesktopServices>
#include <QSignalBlocker>
#include <QStandardPaths>
#include <QUrl>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPainter>
#include <QRegularExpression>
#include <QKeyEvent>
#include <QDir>
#include <QTimer>
#include <QThreadPool>
#include <QToolButton>
#include <QMenu>
#include <QFileSystemWatcher>
#include <QLayout>
#include <QLineEdit>
#include <QListWidget>
#include <QPixmap>
#include <QPointer>
#include <QPushButton>
#include <QSettings>
#include <QVBoxLayout>

namespace cc::ui {

using Json = nlohmann::json;

namespace {

QString agoText(qint64 seconds)
{
    return QDateTime::fromSecsSinceEpoch(seconds).toString(QStringLiteral("d MMM yyyy, hh:mm"));
}

} // namespace

namespace {

// Where a project lives until one's chosen. (A separate instance, a test's, has its own.)
QString defaultProjectFolder()
{
    const QByteArray state = qgetenv("CLEANCAD_STATE_DIR");
    const QString dir = !state.isEmpty() ? QString::fromLocal8Bit(state) + QStringLiteral("/projects")
                                         : QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation) + QStringLiteral("/CleanCAD");
    QDir().mkpath(dir);
    return dir;
}

// A folder or a design with no picture yet: its icon a sensible size, in the space a picture would take.
QIcon placeholderIcon(const QString& name)
{
    QPixmap canvas(72 * 2, 54 * 2);
    canvas.fill(Qt::transparent);
    QPainter p(&canvas);
    const QPixmap icon = theme::icon(name).pixmap(68, 68);
    p.drawPixmap((canvas.width() - icon.width()) / 2, (canvas.height() - icon.height()) / 2, icon);
    p.end();
    return QIcon(canvas);
}

QToolButton* panelButton(QWidget* parent, const QString& icon, const QString& tip, const char* name)
{
    auto* b = new QToolButton(parent);
    b->setIcon(theme::icon(icon));
    b->setIconSize(QSize(16, 16));
    b->setAutoRaise(true);
    b->setToolTip(tip);
    b->setObjectName(name);
    return b;
}

} // namespace

ProjectPanel::ProjectPanel(Host host, QWidget* parent) : QFrame(parent), m_host(std::move(host))
{
    setObjectName("project:panel");
    setProperty("keybindNative", QStringList{"Open selected design\tReturn\tEnter", "Delete selected design\tDel", "Rename selected design\tF2", "Close data panel\tEsc"});
    setProperty("keybindNativeFocus", true);
    setAttribute(Qt::WA_StyledBackground);
    setFrameShape(QFrame::StyledPanel);
    setFocusPolicy(Qt::StrongFocus);
    auto* v = new QVBoxLayout(this);
    v->setContentsMargins(8, 8, 8, 8);
    v->setSpacing(6);

    auto* head = new QHBoxLayout;
    auto* title = new QLabel(tr("Data Panel"), this);
    QFont f = title->font();
    f.setBold(true);
    title->setFont(f);
    head->addWidget(title, 1);
    auto* refreshButton = panelButton(this, "refresh", tr("Refresh"), "project:refresh");
    connect(refreshButton, &QToolButton::clicked, this, [this] {
        m_listing.clear();
        refresh();
    });
    head->addWidget(refreshButton);
    auto* closeButton = panelButton(this, "close", tr("Close (Esc)"), "project:close");
    connect(closeButton, &QToolButton::clicked, this, &QWidget::hide);
    head->addWidget(closeButton);
    v->addLayout(head);

    auto* top = new QHBoxLayout;
    m_up = panelButton(this, "up", tr("Up a folder"), "project:up");
    connect(m_up, &QToolButton::clicked, this, [this] {
        if (m_folder != m_root)
            enterFolder(QFileInfo(m_folder).absolutePath());
    });
    top->addWidget(m_up);
    m_folderLabel = new QLabel(this);
    m_folderLabel->setObjectName("project:folder");
    m_folderLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    top->addWidget(m_folderLabel, 1);
    auto* folderButton = panelButton(this, "folder", tr("New Folder"), "project:new_folder");
    connect(folderButton, &QToolButton::clicked, this, [this] { newFolder(); });
    top->addWidget(folderButton);
    auto* choose = new QPushButton(tr("Project..."), this);
    choose->setObjectName("project:choose");
    choose->setToolTip(tr("Choose the folder this project is in"));
    connect(choose, &QPushButton::clicked, this, [this] {
        const QString dir = m_host.chooseFolder ? m_host.chooseFolder(tr("Project folder")) : QString();
        if (!dir.isEmpty())
            setFolder(dir);
    });
    top->addWidget(choose);
    v->addLayout(top);

    m_list = new QListWidget(this);
    m_list->setObjectName("project:list");
    m_list->setIconSize(QSize(72, 54));
    m_list->setUniformItemSizes(true);
    m_list->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_list, &QListWidget::currentRowChanged, this, [this] { fillVersions(); });
    connect(m_list, &QListWidget::itemDoubleClicked, this, [this] { openCurrent(); });
    connect(m_list, &QWidget::customContextMenuRequested, this, [this](const QPoint& at) { showListMenu(at); });
    v->addWidget(m_list, 3);
    m_empty = new QLabel(tr("No designs here yet. Name the design in the window below and save it, and each save is kept as a version."), this);
    m_empty->setObjectName("project:empty");
    m_empty->setWordWrap(true);
    m_empty->setAlignment(Qt::AlignCenter);
    v->addWidget(m_empty);

    m_versionsLabel = new QLabel(tr("Versions"), this);
    v->addWidget(m_versionsLabel);
    m_versions = new QListWidget(this);
    m_versions->setObjectName("project:versions");
    m_versions->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_versions, &QListWidget::itemDoubleClicked, this, [this] { openCurrent(); });
    connect(m_versions, &QListWidget::currentRowChanged, this, [this] {
        if (m_promote)
            m_promote->setEnabled(m_versions->currentRow() > 0);
    });
    connect(m_versions, &QWidget::customContextMenuRequested, this, [this](const QPoint& at) { showVersionMenu(at); });
    v->addWidget(m_versions, 1);

    auto* buttons = new QHBoxLayout;
    m_open = new QPushButton(tr("Open"), this);
    m_open->setObjectName("project:open");
    connect(m_open, &QPushButton::clicked, this, [this] { openCurrent(); });
    buttons->addWidget(m_open);
    m_insert = new QPushButton(tr("Insert into Current Design"), this);
    m_insert->setObjectName("project:insert");
    connect(m_insert, &QPushButton::clicked, this, [this] {
        if (m_host.insert && !currentDesign().isEmpty())
            m_host.insert(currentPath());
    });
    buttons->addWidget(m_insert);
    v->addLayout(buttons);
    m_promote = new QPushButton(tr("Make This Version Current"), this);
    m_promote->setObjectName("project:promote");
    connect(m_promote, &QPushButton::clicked, this, [this] { promoteCurrent(); });
    v->addWidget(m_promote);

    m_name = new QLineEdit(this);
    m_name->setObjectName("project:name");
    m_name->setPlaceholderText(tr("Name (the design's own, if left empty)"));
    connect(m_name, &QLineEdit::returnPressed, this, [this] { saveVersion(); });
    v->addWidget(m_name);
    m_comment = new QLineEdit(this);
    m_comment->setObjectName("project:comment");
    m_comment->setPlaceholderText(tr("What changed (optional)"));
    connect(m_comment, &QLineEdit::returnPressed, this, [this] { saveVersion(); });
    v->addWidget(m_comment);
    auto* saveButton = new QPushButton(tr("Save New Version"), this);
    saveButton->setObjectName("project:save");
    connect(saveButton, &QPushButton::clicked, this, [this] { saveVersion(); });
    v->addWidget(saveButton);
    m_message = new QLabel(this);
    m_message->setObjectName("project:message");
    m_message->setWordWrap(true);
    v->addWidget(m_message);
    setFixedWidth(330);

    // What changes in the folder outside here shows up here. (A burst of changes comes as one refresh; refresh() ignores what changed nothing.)
    m_watcher = new QFileSystemWatcher(this);
    auto* later = new QTimer(this);
    later->setSingleShot(true);
    later->setInterval(250);
    connect(later, &QTimer::timeout, this, [this] {
        if (isVisible())
            refresh();
    });
    connect(m_watcher, &QFileSystemWatcher::directoryChanged, later, qOverload<>(&QTimer::start));

    const QString saved = QSettings().value("project/folder").toString();
    setFolder(!saved.isEmpty() && QDir(saved).exists() ? saved : defaultProjectFolder());
}

void ProjectPanel::changeEvent(QEvent* e)
{
    QFrame::changeEvent(e);
    // A theme's change: the icons are drawn in its colours.
    if (e->type() == QEvent::StyleChange && m_message) {
        m_listing.clear();
        if (isVisible())
            refresh();
    }
}

void ProjectPanel::keyPressEvent(QKeyEvent* e)
{
    if (e->key() == Qt::Key_Escape) {
        hide();
        return;
    }
    if (e->key() == Qt::Key_Delete) {
        deleteCurrent();
        return;
    }
    if (e->key() == Qt::Key_F2) {
        renameCurrent();
        return;
    }
    if (e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter) {
        openCurrent();
        return;
    }
    QFrame::keyPressEvent(e);
}

void ProjectPanel::say(const QString& text)
{
    m_message->setText(text);
}

void ProjectPanel::setFolder(const QString& folder)
{
    m_root = folder;
    QSettings().setValue("project/folder", folder);
    enterFolder(folder);
}

void ProjectPanel::enterFolder(const QString& folder)
{
    if (m_watcher && !m_folder.isEmpty())
        m_watcher->removePath(m_folder);
    m_folder = folder;
    if (m_watcher && !m_folder.isEmpty())
        m_watcher->addPath(m_folder);
    // All of it in the tip; here, what fits, with the end that says where you are.
    const QString shown = QDir::toNativeSeparators(folder);
    m_folderLabel->setText(m_folderLabel->fontMetrics().elidedText(shown, Qt::ElideMiddle, 150));
    m_folderLabel->setToolTip(shown);
    m_folderLabel->setProperty("testText", folder);
    m_up->setEnabled(m_folder != m_root);
    m_listing.clear();
    refresh();
}

void ProjectPanel::refresh()
{
    if (m_folder.isEmpty())
        return;
    // The folder gone (deleted, a drive taken away): somewhere that's still there, saying so.
    if (!QDir(m_folder).exists()) {
        const QString gone = m_folder;
        if (m_folder != m_root && QDir(m_root).exists())
            enterFolder(m_root);
        else
            setFolder(defaultProjectFolder());
        say(tr("%1 isn't there any more").arg(QDir::toNativeSeparators(gone)));
        return;
    }
    QString listing;
    Json entries = Json::array();
    QStringList folders;
    try {
        entries = cc::doc::listProject(m_folder.toStdString());
        folders = QDir(m_folder).entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name | QDir::IgnoreCase);
        folders.removeIf([](const QString& n) { return n.startsWith(QLatin1Char('.')); });
        listing = QString::fromStdString(entries.dump()) + folders.join(QLatin1Char('/'));
    } catch (const std::exception& e) {
        say(QString::fromUtf8(e.what()));
        m_list->clear();
        m_versions->clear();
        return;
    }
    const bool same = listing == m_listing;
    m_listing = listing;
    if (!same) {
        const QString current = m_list->currentItem() ? m_list->currentItem()->data(Qt::UserRole).toString() : QString();
        const QSignalBlocker block(m_list);
        m_list->clear();
        for (const QString& name : folders) {
            auto* it = new QListWidgetItem(placeholderIcon("folder"), name, m_list);
            it->setData(Qt::UserRole, m_folder + QLatin1Char('/') + name);
            it->setData(Qt::UserRole + 2, true);
            it->setToolTip(tr("Folder"));
            if (it->data(Qt::UserRole).toString() == current)
                m_list->setCurrentItem(it);
        }
        for (const Json& e : entries) {
            const int versions = int(e.value("versions", Json::array()).size());
            const QString text = QString::fromStdString(e["name"].get<std::string>()) + "\n" + agoText(e["modified"].get<qint64>()) +
                                 (versions ? tr("  (v%1)").arg(versions) : QString());
            auto* it = new QListWidgetItem(text, m_list);
            const QString path = QString::fromStdString(e["path"].get<std::string>());
            it->setData(Qt::UserRole, path);
            it->setData(Qt::UserRole + 1, QString::fromStdString(e.dump()));
            it->setToolTip(path);
            bool hasPicture = false;
            if (e.contains("thumbnail")) {
                const QPixmap pix(QString::fromStdString(e["thumbnail"].get<std::string>()));
                if (!pix.isNull()) {
                    it->setIcon(pix.scaled(72, 54, Qt::KeepAspectRatio, Qt::SmoothTransformation));
                    hasPicture = true;
                }
            }
            const bool assembly = e.value("kind", std::string()) == "assembly";
            if (!hasPicture)
                it->setIcon(placeholderIcon(assembly ? "document-assembly" : "document"));
            it->setToolTip((assembly ? tr("Assembly: ") : tr("Part: ")) + path);
            if (path == current)
                m_list->setCurrentItem(it);
        }
    }
    // Which are open is worth showing, and changes without the folder changing.
    for (int i = 0; i < m_list->count(); ++i) {
        QListWidgetItem* it = m_list->item(i);
        QFont font = m_list->font();
        const bool open = !it->data(Qt::UserRole + 2).toBool() && m_host.isOpen && m_host.isOpen(it->data(Qt::UserRole).toString());
        font.setBold(open);
        it->setFont(font);
        if (!it->data(Qt::UserRole + 2).toBool())
            it->setToolTip(it->data(Qt::UserRole).toString() + (open ? tr("\nOpen in a tab") : QString()));
    }
    const bool none = m_list->count() == 0;
    m_list->setVisible(!none);
    m_empty->setVisible(none);
    if (!same)
        fillVersions();
    if (m_name->text().isEmpty() && m_host.document && m_host.document())
        m_name->setPlaceholderText(QString::fromStdString(m_host.document()->definition()->name));
}

void ProjectPanel::fillVersions()
{
    const QString previous = m_versions->currentItem() ? m_versions->currentItem()->data(Qt::UserRole).toString() : QString();
    m_versions->clear();
    QListWidgetItem* item = m_list->currentItem();
    const bool design = item && !item->data(Qt::UserRole + 2).toBool();
    m_open->setEnabled(item != nullptr);
    m_open->setText(item && !design ? tr("Open Folder") : tr("Open"));
    m_insert->setEnabled(design);
    m_promote->setEnabled(false);
    m_versionsLabel->setVisible(design);
    m_versions->setVisible(design);
    m_promote->setVisible(design);
    if (!design)
        return;
    const Json e = Json::parse(item->data(Qt::UserRole + 1).toString().toStdString());
    for (const Json& v : e.value("versions", Json::array())) {
        QString text = tr("v%1  %2").arg(v["n"].get<int>()).arg(agoText(v["modified"].get<qint64>()));
        if (v.contains("comment"))
            text += "  " + QString::fromStdString(v["comment"].get<std::string>());
        auto* it = new QListWidgetItem(text, m_versions);
        it->setData(Qt::UserRole, QString::fromStdString(v["path"].get<std::string>()));
        it->setData(Qt::UserRole + 1, v["n"].get<int>());
        if (it->data(Qt::UserRole).toString() == previous)
            m_versions->setCurrentItem(it);
    }
}

QString ProjectPanel::currentPath() const
{
    if (m_versions->currentItem())
        return m_versions->currentItem()->data(Qt::UserRole).toString();
    return m_list->currentItem() ? m_list->currentItem()->data(Qt::UserRole).toString() : QString();
}

QString ProjectPanel::currentDesign() const
{
    const QListWidgetItem* item = m_list->currentItem();
    return item && !item->data(Qt::UserRole + 2).toBool() ? QFileInfo(item->data(Qt::UserRole).toString()).completeBaseName() : QString();
}

QString ProjectPanel::currentSubfolder() const
{
    const QListWidgetItem* item = m_list->currentItem();
    return item && item->data(Qt::UserRole + 2).toBool() ? item->data(Qt::UserRole).toString() : QString();
}

void ProjectPanel::openCurrent()
{
    if (!currentSubfolder().isEmpty()) {
        enterFolder(currentSubfolder());
        return;
    }
    if (m_host.open && !currentPath().isEmpty()) {
        m_host.open(currentPath());
        refresh();
    }
}

void ProjectPanel::newFolder()
{
    QString name = tr("New Folder");
    if (!m_host.askText || !m_host.askText(tr("New folder"), tr("Name"), name))
        return;
    if (name.contains(QRegularExpression(QStringLiteral("[/\\\\:*?\"<>|]"))) || name.startsWith(QLatin1Char('.'))) {
        say(tr("A folder's name can't have any of / \ : * ? \" < > | in it, or start with a dot"));
        return;
    }
    if (!QDir(m_folder).mkdir(name)) {
        say(tr("Couldn't make %1: it may already be there").arg(name));
        return;
    }
    m_listing.clear();
    refresh();
    say(tr("Made %1").arg(name));
}

void ProjectPanel::renameCurrent()
{
    const QString name = currentDesign();
    if (name.isEmpty())
        return;
    if (m_host.isOpen && m_host.isOpen(m_list->currentItem()->data(Qt::UserRole).toString())) {
        say(tr("%1 is open: close its tab first").arg(name));
        return;
    }
    QString to = name;
    if (!m_host.askText || !m_host.askText(tr("Rename design"), tr("Name"), to) || to == name)
        return;
    try {
        const QString from = QString::fromStdString(cc::doc::projectFile(m_folder.toStdString(), name.toStdString()).generic_string());
        const QString ext = from.endsWith(QStringLiteral(".cca")) ? QStringLiteral(".cca") : QStringLiteral(".ccd");
        const auto changed = cc::doc::renameInProject(m_folder.toStdString(), name.toStdString(), to.toStdString(), m_root.toStdString(),
                                                      m_host.openPaths ? m_host.openPaths() : std::vector<std::filesystem::path>());
        const int open = m_host.relink ? m_host.relink(from, m_folder + QLatin1Char('/') + to + ext) : 0;
        m_listing.clear();
        refresh();
        const int n = int(changed.size()) + open;
        say(n ? tr("Renamed to %1, and the %n design(s) that use it follow it", nullptr, n).arg(to) : tr("Renamed to %1").arg(to));
    } catch (const std::exception& e) {
        say(QString::fromUtf8(e.what()));
    }
}

void ProjectPanel::deleteCurrent()
{
    const QString name = currentDesign();
    if (name.isEmpty())
        return;
    if (m_host.isOpen && m_host.isOpen(m_list->currentItem()->data(Qt::UserRole).toString())) {
        say(tr("%1 is open: close its tab first").arg(name));
        return;
    }
    if (!m_host.confirm || !m_host.confirm(tr("Delete design"), tr("Delete %1 and all its versions? This can't be undone.").arg(name)))
        return;
    try {
        cc::doc::deleteFromProject(m_folder.toStdString(), name.toStdString());
        m_listing.clear();
        refresh();
        say(tr("Deleted %1").arg(name));
    } catch (const std::exception& e) {
        say(QString::fromUtf8(e.what()));
    }
}

void ProjectPanel::promoteCurrent()
{
    const QString name = currentDesign();
    const QListWidgetItem* version = m_versions->currentItem();
    if (name.isEmpty() || !version)
        return;
    if (m_host.isOpen && m_host.isOpen(m_list->currentItem()->data(Qt::UserRole).toString())) {
        say(tr("%1 is open: close its tab first").arg(name));
        return;
    }
    const int from = version->data(Qt::UserRole + 1).toInt();
    try {
        const int made = cc::doc::promoteVersion(m_folder.toStdString(), name.toStdString(), from);
        m_listing.clear();
        refresh();
        say(tr("Version %1 of %2 is now current, as version %3").arg(from).arg(name).arg(made));
    } catch (const std::exception& e) {
        say(QString::fromUtf8(e.what()));
    }
}

void ProjectPanel::saveVersion()
{
    const auto doc = m_host.document ? m_host.document() : nullptr;
    if (!doc)
        return;
    QString name = m_name->text().trimmed();
    if (name.isEmpty())
        name = QString::fromStdString(doc->definition()->name);
    if (name.contains(QRegularExpression(QStringLiteral("[/\\:*?\"<>|]")))) {
        say(tr("A design's name can't have any of / \ : * ? \" < > | in it"));
        return;
    }
    try {
        // A design goes by the name of its file.
        if (doc->definition()->name != name.toStdString())
            doc->apply("doc.rename", cc::doc::Json{{"name", name.toStdString()}});
        const int version = cc::doc::saveToProject(*doc, m_folder.toStdString(), name.toStdString(), m_comment->text().trimmed().toStdString());
        if (m_host.thumbnail)
            m_host.thumbnail(m_folder + "/.thumbnails/" + name + ".png");
        m_comment->clear();
        m_listing.clear();
        refresh();
        say(tr("Saved %1, version %2").arg(name).arg(version));
        if (m_host.saved)
            m_host.saved();
    } catch (const std::exception& e) {
        say(QString::fromUtf8(e.what()));
    }
}

void ProjectPanel::showListMenu(const QPoint& at)
{
    QListWidgetItem* item = m_list->itemAt(at);
    QMenu menu(this);
    if (item) {
        m_list->setCurrentItem(item);
        if (!currentSubfolder().isEmpty()) {
            menu.addAction(tr("Open Folder"), this, [this] { openCurrent(); });
        } else {
            menu.addAction(tr("Open"), this, [this] { openCurrent(); });
            menu.addAction(tr("Insert into Current Design"), this, [this] {
                if (m_host.insert)
                    m_host.insert(m_list->currentItem()->data(Qt::UserRole).toString());
            });
            menu.addSeparator();
            menu.addAction(tr("Rename..."), this, [this] { renameCurrent(); });
            menu.addAction(tr("Delete..."), this, [this] { deleteCurrent(); });
        }
        menu.addSeparator();
    }
    menu.addAction(tr("New Folder..."), this, [this] { newFolder(); });
    menu.addAction(tr("Show in File Manager"), this, [this] { QDesktopServices::openUrl(QUrl::fromLocalFile(m_folder)); });
    execBindableMenu(menu, m_list->viewport()->mapToGlobal(at), "project:list");
}

void ProjectPanel::showVersionMenu(const QPoint& at)
{
    QListWidgetItem* item = m_versions->itemAt(at);
    if (!item)
        return;
    m_versions->setCurrentItem(item);
    QMenu menu(this);
    menu.addAction(tr("Open This Version"), this, [this] { openCurrent(); });
    QAction* promote = menu.addAction(tr("Make This Version Current"), this, [this] { promoteCurrent(); });
    promote->setEnabled(m_versions->currentRow() > 0);
    execBindableMenu(menu, m_versions->viewport()->mapToGlobal(at), "project:versions");
}

// ---- Reference Manager

ReferenceTool::ReferenceTool(ToolHost host, std::function<void(const std::string&)> open, std::function<void(const cc::doc::Json&)> report)
    : ViewTool(std::move(host)), m_report(std::move(report)), m_open(std::move(open))
{
    m_panel = new CommandPanel(m_host.viewport, tr("Reference Manager"));
    m_panel->setObjectName("refs:panel");
    QWidget* box = m_panel->addList();
    box->layout()->setContentsMargins(0, 2, 0, 2);
    m_list = new QListWidget(box);
    m_list->setObjectName("refs:list");
    m_list->setFixedHeight(170);
    box->layout()->addWidget(m_list);
    box->show();
    const auto button = [&](const QString& text, const char* name) {
        QPushButton* b = m_panel->addButtonRow({}, text);
        b->setObjectName(name);
        return b;
    };
    // Update off the window's thread when the window can (ToolHost::update, MainWindow::startUpdate): the result comes back
    // here, if this panel is still open.
    const auto updateOff = [this](const std::string& ref) {
        QPointer<ReferenceTool> self(this);
        m_panel->setReadout(m_message, tr("Updating... (see the progress board)"));
        m_host.update(ref, [self, ref](const Json& r, const QString& error) {
            if (!self)
                return;
            self->fill();
            if (!error.isEmpty())
                self->m_panel->setReadout(self->m_message, error);
            else if (ref.empty() && r.value("updated", Json::array()).empty())
                self->m_panel->setReadout(self->m_message, tr("All up to date"));
            else
                self->reportUpdate(r);
        });
    };
    connect(button(tr("Update"), "refs:update"), &QPushButton::clicked, this, [this, updateOff] {
        if (m_host.update) {
            if (!current().empty() && m_host.document())
                updateOff(current());
            return;
        }
        Json report;
        run([&report](cc::doc::Document& d, const std::string& ref) { report = cc::doc::updateReferences(d, ref); });
        if (!report.is_null())
            reportUpdate(report);
    });
    connect(button(tr("Update All"), "refs:update_all"), &QPushButton::clicked, this, [this, updateOff] {
        const auto doc = m_host.document();
        if (!doc)
            return;
        if (m_host.update) {
            updateOff({});
            return;
        }
        try {
            const Json r = cc::doc::updateReferences(*doc);
            fill();
            if (r["updated"].empty())
                m_panel->setReadout(m_message, tr("All up to date"));
            else
                reportUpdate(r);
        } catch (const std::exception& e) {
            m_panel->setReadout(m_message, QString::fromUtf8(e.what()));
        }
    });
    connect(button(tr("Pin / Unpin"), "refs:pin"), &QPushButton::clicked, this, [this] {
        run([](cc::doc::Document& d, const std::string& ref) {
            const cc::doc::FeaturePtr f = d.definition()->feature(ref);
            cc::doc::pinReference(d, ref, !(f && f->data.value("pinned", false)));
        });
    });
    connect(button(tr("Break Link"), "refs:break"), &QPushButton::clicked, this, [this] {
        run([](cc::doc::Document& d, const std::string& ref) { cc::doc::breakReference(d, ref); });
    });
    connect(button(tr("Open"), "refs:open"), &QPushButton::clicked, this, [this] {
        const std::string ref = current();
        if (!ref.empty() && m_open)
            m_open(ref);
    });
    connect(button(tr("Locate File…"), "refs:locate"), &QPushButton::clicked, this, [this] { locate(false); });
    connect(button(tr("Find Missing in Folder…"), "refs:find_missing"), &QPushButton::clicked, this, [this] { locate(true); });
    m_message = m_panel->addReadout();
    m_message->setObjectName("refs:message");
    QPushButton* close = m_panel->addCloseButton();
    close->setObjectName("refs:close");
    connect(m_panel, &CommandPanel::accepted, this, &ViewTool::finished);
    connect(m_panel, &CommandPanel::cancelled, this, &ViewTool::finished);
    fill();
    m_panel->show();
    m_panel->reposition();
}

ReferenceTool::~ReferenceTool()
{
    delete m_panel;
}

void ReferenceTool::locate(bool searchFolder)
{
    const auto doc = m_host.document();
    if (!doc || m_locating) return;
    QString answer;
    Json replacements = Json::object();
    if (searchFolder) {
        if (m_host.askFolder) answer = m_host.askFolder(tr("Find missing designs in this folder"));
    } else {
        const std::string id = current();
        for (const auto& ref : cc::doc::listReferences(*doc))
            if (ref["id"] == id && m_host.askFile) {
                answer = m_host.askFile(false, tr("Locate %1").arg(QString::fromStdString(ref["name"].get<std::string>())),
                                        tr("CleanCAD designs (*.ccd *.cca)"), {});
                if (!answer.isEmpty()) replacements[ref["path"].get<std::string>()] = answer.toStdString();
                break;
            }
    }
    if (answer.isEmpty()) return;
    m_locating = true;
    m_panel->setReadout(m_message, tr("Looking for references…"));
    const auto definition = doc->definition(); const auto path = doc->path();
    QPointer<ReferenceTool> self(this);
    QThreadPool::globalInstance()->start([self, doc, definition, path, answer, searchFolder, replacements]() mutable {
        QString message;
        try {
            Json found;
            if (searchFolder) {
                found = cc::doc::findMissingReferences(*definition, path, answer.toStdString());
                replacements = found["replacements"];
            }
            // A tab or reference edited while the search runs must not receive an old search's replacements.
            if (doc->definition() != definition) throw cc::doc::OpError("The design changed while searching; search again");
            const int n = cc::doc::repairReferences(*doc, replacements);
            message = tr("Located %n reference(s). Geometry is kept; Update brings in the file's latest changes.", nullptr, n);
            if (searchFolder)
                for (const auto& row : found["missing"])
                    if (row["candidates"].size() != 1)
                        message += tr("\n%1: %2").arg(QString::fromStdString(row["path"].get<std::string>()),
                            row["candidates"].empty() ? tr("not found") : tr("several matches; select its row and use Locate File"));
        } catch (const std::exception& e) { message = QString::fromUtf8(e.what()); }
        QMetaObject::invokeMethod(qApp, [self, message] {
            if (!self) return;
            self->m_locating = false;
            self->fill();
            self->m_panel->setReadout(self->m_message, message);
        }, Qt::QueuedConnection);
    });
}

void ReferenceTool::modelChanged()
{
    fill();
}

void ReferenceTool::fill()
{
    const auto doc = m_host.document();
    const std::string keep = current();
    m_list->clear();
    if (!doc)
        return;
    int row = 0, chosen = 0;
    for (const Json& r : cc::doc::listReferences(*doc)) {
        const std::string state = r["state"].get<std::string>();
        // A sketch from an assembly is linked, never flagged: Update (with its row chosen) takes it as it is there now.
        const QString shown = state == "current"       ? tr("up to date")
                              : state == "out_of_date" ? tr("out of date")
                              : state == "missing"     ? tr("file missing")
                              : state == "linked"      ? tr("sketch from the assembly: Update takes it as it is now")
                                                       : tr("pinned");
        auto* it = new QListWidgetItem(tr("%1  (%2)").arg(QString::fromStdString(r["name"].get<std::string>()), shown), m_list);
        it->setData(Qt::UserRole, QString::fromStdString(r["id"].get<std::string>()));
        it->setToolTip(QString::fromStdString(r["path"].get<std::string>()));
        if (r["id"].get<std::string>() == keep)
            chosen = row;
        ++row;
    }
    if (m_list->count())
        m_list->setCurrentRow(chosen);
    else
        m_panel->setReadout(m_message, tr("This design has no other designs in it"));
}

std::string ReferenceTool::current() const
{
    return m_list->currentItem() ? m_list->currentItem()->data(Qt::UserRole).toString().toStdString() : std::string();
}

void ReferenceTool::reportUpdate(const cc::doc::Json& r)
{
    // SolidWorks' mate errors after a part changes: what the update did to how the parts are held, said here and flagged in
    // the view (a click there opens the mate to put it right).
    QStringList lines;
    const int n = int(r.value("updated", Json::array()).size());
    lines << tr("Updated %n", nullptr, n);
    // Each level below brought up to date first (bottom up), and how it was left.
    for (const Json& l : r.value("levels", Json::array())) {
        QStringList what;
        for (const Json& u : l.value("updated", Json::array()))
            what << QString::fromStdString(u.get<std::string>()).toHtmlEscaped();
        const QString name = QString::fromStdString(l.value("name", std::string())).toHtmlEscaped();
        const QString with = what.isEmpty() ? QString() : tr(" (%1)").arg(what.join(QStringLiteral(", ")));
        if (l.value("unsaved", false))
            lines << tr("<b>%1</b>: brought up to date in its tab%2, not saved: it has changes of its own (save it, then Update)").arg(name, with);
        else
            lines << tr("<b>%1</b>: brought up to date%2 and saved").arg(name, with);
    }
    for (const Json& s : r.value("built_sources", Json::array()))
        lines << tr("<b>%1</b> kept no built state: built to read it (saved again in CleanCAD, it keeps one)")
                     .arg(QString::fromStdString(s.get<std::string>()).toHtmlEscaped());
    for (const Json& j : r.value("joints", Json::array()))
        for (const Json& c : j.value("changes", Json::array()))
            lines << QStringLiteral("<b>%1</b>: %2").arg(QString::fromStdString(j.value("name", std::string())).toHtmlEscaped(),
                                                       QString::fromStdString(c.value("detail", std::string())).toHtmlEscaped());
    for (const Json& m : r.value("moved", Json::array())) {
        QString how = tr("moved %1 mm").arg(m.value("distance", 0.0), 0, 'f', 2);
        if (m.value("angle", 0.0) > 0.01)
            how += tr(", turned %1\u00b0").arg(m.value("angle", 0.0), 0, 'f', 1);
        lines << QStringLiteral("<b>%1</b> %2").arg(QString::fromStdString(m.value("name", std::string())).toHtmlEscaped(), how);
    }
    if (lines.size() > 1)
        lines << tr("Each is flagged bottom right: click one to open the mate that holds it.");
    m_panel->setReadout(m_message, lines.join(QStringLiteral("<br>")));
    if (m_report)
        m_report(r);
}

void ReferenceTool::run(const std::function<void(cc::doc::Document&, const std::string&)>& fn)
{
    const auto doc = m_host.document();
    const std::string ref = current();
    if (!doc || ref.empty())
        return;
    try {
        fn(*doc, ref);
        m_panel->setReadout(m_message, {});
        fill();
    } catch (const std::exception& e) {
        m_panel->setReadout(m_message, QString::fromUtf8(e.what()));
    }
}

// ---- Configurations

ConfigurationsTool::ConfigurationsTool(ToolHost host) : ViewTool(std::move(host))
{
    m_panel = new CommandPanel(m_host.viewport, tr("Configurations"));
    m_panel->setObjectName("config:panel");
    m_panel->setFixedWidth(380);
    m_panel->addNote(tr("Versions of this design in one file. Each can give parameters other values, leave features out "
                        "(suppressed), or build a branch of the timeline. The active one (bold) is what you see; "
                        "double-click a cell to change it."));
    // The configurations, a row each, and what can be done to the one selected.
    m_panel->beginGroup(tr("Configurations"));
    QWidget* box = m_panel->addList();
    box->layout()->setContentsMargins(0, 0, 0, 0);
    m_tree = new QTreeWidget(box);
    m_tree->setObjectName("config:tree");
    m_tree->setRootIsDecorated(false);
    m_tree->setMinimumHeight(150);
    m_tree->setMaximumHeight(260);
    m_tree->setEditTriggers(QAbstractItemView::DoubleClicked | QAbstractItemView::EditKeyPressed);
    m_tree->setSelectionBehavior(QAbstractItemView::SelectItems);
    box->layout()->addWidget(m_tree);
    box->show();
    connect(m_tree, &QTreeWidget::itemChanged, this, &ConfigurationsTool::cellEdited);
    QPushButton* activate = m_panel->makeButton(tr("Activate"));
    activate->setObjectName("config:activate");
    activate->setToolTip(tr("Make the selected configuration the one you see and work in"));
    QPushButton* del = m_panel->makeButton(tr("Delete"));
    del->setObjectName("config:delete");
    del->setToolTip(tr("Delete the selected configuration (not the active one)"));
    m_panel->addWidgets({activate, del});
    connect(activate, &QPushButton::clicked, this, [this] {
        if (current().empty()) {
            m_panel->setReadout(m_message, tr("Select a configuration in the list first"));
            return;
        }
        apply("config.activate", {{"name", current()}});
    });
    connect(del, &QPushButton::clicked, this, [this] {
        if (!current().empty())
            apply("config.delete", {{"name", current()}});
    });
    m_name = new QLineEdit;
    m_name->setObjectName("config:name");
    m_name->setPlaceholderText(tr("Name of a new configuration"));
    m_name->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    QPushButton* add = m_panel->makeButton(tr("Add"));
    add->setObjectName("config:add");
    add->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    add->setToolTip(tr("A new configuration, as the model is now (the first also makes Default)"));
    m_panel->addWidgets({m_name, add});
    const auto addNew = [this] {
        const std::string name = m_name->text().trimmed().toStdString();
        if (name.empty()) {
            m_panel->setReadout(m_message, tr("Type a name for it first"));
            return;
        }
        apply("config.add", {{"name", name}});
        m_name->clear();
    };
    connect(add, &QPushButton::clicked, this, addNew);
    connect(m_name, &QLineEdit::returnPressed, this, addNew);
    // What differs between them: the table's columns.
    m_panel->beginGroup(tr("What differs between them"));
    m_panel->addNote(tr("A column for each thing that changes from one configuration to another: a parameter's value, or "
                        "whether a feature is suppressed. Anything without a column is the same in all of them."));
    m_column = new QComboBox;
    m_column->setObjectName("config:column");
    m_column->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    m_column->setMinimumContentsLength(8);
    m_column->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    QPushButton* addColumn = m_panel->makeButton(tr("Add Column"));
    addColumn->setObjectName("config:add_column");
    addColumn->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    m_panel->addWidgets({m_column, addColumn});
    QPushButton* removeColumn = m_panel->makeButton(tr("Remove the Selected Cell's Column"));
    removeColumn->setObjectName("config:remove_column");
    m_panel->addWidgets({removeColumn});
    connect(addColumn, &QPushButton::clicked, this, [this] {
        const QString key = m_column->currentData().toString();
        const auto def = m_host.document() ? m_host.document()->definition() : nullptr;
        if (key.isEmpty() || !def)
            return;
        const std::string target = current().empty() ? (def->configurations.empty() ? std::string("Default") : def->configurations[0].name) : current();
        cc::doc::Json args{{"name", target}};
        if (key.startsWith("feature:")) {
            const std::string id = key.mid(8).toStdString();
            args["suppress"] = cc::doc::Json{{id, def->feature(id)->suppressed}};
        } else {
            const std::string param = key.toStdString();
            args["params"] = cc::doc::Json{{param, def->params.find(param)->expression}};
        }
        apply(def->configuration(target) ? "config.set" : "config.add", std::move(args));
    });
    connect(removeColumn, &QPushButton::clicked, this, [this] {
        const int c = m_tree->currentColumn() - m_firstData + 1;
        const auto def = m_host.document() ? m_host.document()->definition() : nullptr;
        if (c < 1 || size_t(c) > m_columns.size() || !def || def->configurations.empty()) {
            m_panel->setReadout(m_message, tr("Select a cell in the column first"));
            return;
        }
        std::string column = m_columns[size_t(c) - 1];
        if (column.rfind("feature:", 0) == 0)
            column = column.substr(8);
        apply("config.set", {{"name", def->configurations[0].name}, {"remove", cc::doc::Json::array({column})}});
    });
    m_message = m_panel->addReadout();
    m_message->setObjectName("config:message");
    m_message->setStyleSheet(QStringLiteral("color: %1;").arg(theme::pal().danger.name()));
    QPushButton* close = m_panel->addCloseButton();
    close->setObjectName("config:close");
    connect(m_panel, &CommandPanel::accepted, this, &ViewTool::finished);
    connect(m_panel, &CommandPanel::cancelled, this, &ViewTool::finished);
    fill();
    m_panel->show();
    m_panel->reposition();
}

ConfigurationsTool::~ConfigurationsTool()
{
    delete m_panel;
}

void ConfigurationsTool::modelChanged()
{
    // (Not under a cell being typed in.)
    QWidget* focus = QApplication::focusWidget();
    if (!focus || focus == m_tree || !m_tree->isAncestorOf(focus))
        fill();
}

std::string ConfigurationsTool::current() const
{
    const QTreeWidgetItem* item = m_tree->currentItem();
    return item ? item->data(0, Qt::UserRole).toString().toStdString() : std::string();
}

void ConfigurationsTool::apply(const char* op, cc::doc::Json args)
{
    const auto doc = m_host.document();
    if (!doc)
        return;
    try {
        doc->apply(op, args);
        m_panel->setReadout(m_message, {});
    } catch (const std::exception& e) {
        m_panel->setReadout(m_message, QString::fromUtf8(e.what()));
    }
    fill();
}

void ConfigurationsTool::cellEdited(QTreeWidgetItem* item, int column)
{
    if (m_filling || !item)
        return;
    const std::string name = item->data(0, Qt::UserRole).toString().toStdString();
    const QString text = item->text(column).trimmed();
    if (column == 0) {
        if (text.toStdString() != name)
            apply("config.rename", {{"name", name}, {"to", text.toStdString()}});
        return;
    }
    if (column < m_firstData || size_t(column - m_firstData + 1) > m_columns.size()) {
        fill();   // (the Timeline column: a branch is changed on the timeline)
        return;
    }
    const std::string key = m_columns[size_t(column - m_firstData)];
    if (key.rfind("feature:", 0) == 0) {
        const QString upper = text.toUpper();
        if (!upper.startsWith('S') && !upper.startsWith('U')) {
            m_panel->setReadout(m_message, tr("A feature's state: Suppressed or Unsuppressed"));
            fill();
            return;
        }
        apply("config.set", {{"name", name}, {"suppress", cc::doc::Json{{key.substr(8), upper.startsWith('S')}}}});
    } else {
        apply("config.set", {{"name", name}, {"params", cc::doc::Json{{key, text.toStdString()}}}});
    }
}

void ConfigurationsTool::fill()
{
    const auto doc = m_host.document();
    if (!doc)
        return;
    const auto def = doc->definition();
    const std::string keep = current();
    const int keepColumn = m_tree->currentColumn();
    m_filling = true;
    m_tree->clear();
    m_columns.clear();
    std::set<std::string> params;
    std::set<std::string> features;
    for (const cc::doc::Configuration& c : def->configurations) {
        for (const auto& [name, e] : c.params)
            params.insert(name);
        for (const auto& [id, on] : c.suppressed)
            features.insert(id);
    }
    QStringList headers{tr("Configuration")};
    m_firstData = def->branches.empty() ? 1 : 2;
    if (!def->branches.empty())
        headers << tr("Timeline");
    for (const std::string& p : params) {
        m_columns.push_back(p);
        headers << QString::fromStdString(p);
    }
    for (const std::string& id : features) {
        m_columns.push_back("feature:" + id);
        const cc::doc::FeaturePtr f = def->feature(id);
        headers << QString::fromStdString(f ? f->name : id);
    }
    m_tree->setColumnCount(int(headers.size()));
    m_tree->setHeaderLabels(headers);
    for (const cc::doc::Configuration& c : def->configurations) {
        auto* item = new QTreeWidgetItem(m_tree);
        item->setFlags(item->flags() | Qt::ItemIsEditable);
        item->setText(0, QString::fromStdString(c.name));
        item->setData(0, Qt::UserRole, QString::fromStdString(c.name));
        if (c.name == def->activeConfiguration) {
            QFont bold = item->font(0);
            bold.setBold(true);
            for (int k = 0; k < headers.size(); ++k)
                item->setFont(k, bold);
        }
        if (c.name == def->activeConfiguration)
            item->setToolTip(0, tr("Active: what you see"));
        int col = 1;
        if (m_firstData == 2) {
            const cc::doc::Branch* b = c.branch.empty() ? nullptr : def->branch(c.branch);
            item->setText(col, b ? QString::fromStdString(b->name) : tr("Main"));
            item->setToolTip(col, tr("The timeline it builds (a branch: right-click it on the timeline)"));
            ++col;
        }
        for (const std::string& p : params) {
            const auto it = c.params.find(p);
            item->setText(col++, it != c.params.end() ? QString::fromStdString(it->second) : QString());
        }
        for (const std::string& id : features) {
            const auto it = c.suppressed.find(id);
            item->setText(col++, it != c.suppressed.end() && it->second ? tr("Suppressed") : tr("Unsuppressed"));
        }
        if (c.name == keep)
            m_tree->setCurrentItem(item, std::min(std::max(keepColumn, 0), int(headers.size()) - 1));
    }
    for (int c = 0; c < m_tree->columnCount(); ++c)
        m_tree->resizeColumnToContents(c);
    // What can be a column: user parameters first, then what's on the timeline.
    const QString was = m_column->currentData().toString();
    m_column->clear();
    for (const cc::doc::Parameter& p : def->params.all())
        if (p.user && !params.count(p.name))
            m_column->addItem(QString::fromStdString(p.name), QString::fromStdString(p.name));
    for (const cc::doc::Parameter& p : def->params.all())
        if (!p.user && !params.count(p.name)) {
            // A feature's dimension: which feature's it is, said (d3 alone says nothing).
            const cc::doc::FeaturePtr owner = p.owner.empty() ? nullptr : def->feature(p.owner);
            m_column->addItem(owner ? QStringLiteral("%1 (%2)").arg(QString::fromStdString(p.name), QString::fromStdString(owner->name))
                                    : QString::fromStdString(p.name),
                              QString::fromStdString(p.name));
        }
    for (const cc::doc::FeaturePtr& f : def->features)
        if (!features.count(f->id))
            m_column->addItem(tr("Suppress %1").arg(QString::fromStdString(f->name)), QStringLiteral("feature:") + QString::fromStdString(f->id));
    const int again = m_column->findData(was);
    if (again >= 0)
        m_column->setCurrentIndex(again);
    m_filling = false;
}

// ---- Parts and cut lists

BomTool::BomTool(ToolHost host, bool cutList) : ViewTool(std::move(host)), m_cutList(cutList)
{
    m_panel = new CommandPanel(m_host.viewport, cutList ? tr("Cut List") : tr("Parts List"));
    m_panel->setObjectName("bom:panel");
    QWidget* box = m_panel->addList();
    box->layout()->setContentsMargins(0, 2, 0, 2);
    m_tree = new QTreeWidget(box);
    m_tree->setObjectName("bom:tree");
    m_tree->setRootIsDecorated(false);
    m_tree->setFixedHeight(220);
    m_panel->setFixedWidth(cutList ? 300 : 420);
    m_tree->header()->setSectionResizeMode(QHeaderView::ResizeToContents);
    box->layout()->addWidget(m_tree);
    box->show();
    QPushButton* out = m_panel->addButtonRow({}, tr("Export CSV..."));
    out->setObjectName("bom:export");
    connect(out, &QPushButton::clicked, this, [this] { exportCsv(); });
    m_message = m_panel->addReadout();
    m_message->setObjectName("bom:message");
    QPushButton* close = m_panel->addCloseButton();
    close->setObjectName("bom:close");
    connect(m_panel, &CommandPanel::accepted, this, &ViewTool::finished);
    connect(m_panel, &CommandPanel::cancelled, this, &ViewTool::finished);
    fill();
    m_panel->show();
    m_panel->reposition();
}

BomTool::~BomTool()
{
    delete m_panel;
}

void BomTool::modelChanged()
{
    const auto r = m_host.last();
    if (r && r->generation != m_generation)
        fill();
}

void BomTool::fill()
{
    const auto r = m_host.last();
    if (!r)
        return;
    m_generation = r->generation;
    m_tree->clear();
    if (m_cutList) {
        m_tree->setColumnCount(3);
        m_tree->setHeaderLabels({tr("Section"), tr("Length"), tr("Qty")});
        std::map<std::pair<std::string, long long>, std::pair<double, int>> rows;
        if (r->finalState)
            for (const auto& [id, m] : r->finalState->weldMembers)
                if (r->finalState->body(id)) {
                    auto& row = rows[{m.profile, std::llround(m.length * 1000)}];
                    row.first = m.length;
                    ++row.second;
                }
        for (const auto& [key, row] : rows) {
            auto* item = new QTreeWidgetItem(m_tree);
            item->setText(0, QString::fromStdString(key.first));
            item->setData(0, Qt::UserRole, QString::fromStdString(key.first));
            item->setText(1, QString::number(row.first, 'f', 2));
            item->setText(2, QString::number(row.second));
        }
    } else {
        m_tree->setColumnCount(5);
        m_tree->setHeaderLabels({tr("Part"), tr("Qty"), tr("Material"), tr("Mass g"), tr("Total g")});
        for (const auto& row : cc::doc::billOfMaterials(*r)) {
            auto* item = new QTreeWidgetItem(m_tree);
            const QString name = QString::fromStdString(row.value("name", std::string()));
            item->setText(0, name);
            item->setData(0, Qt::UserRole, name);
            item->setText(1, QString::number(row.value("quantity", 1)));
            const std::string material = row.value("material", std::string());
            item->setText(2, QString::fromStdString(material));
            // No material: no mass to speak of, rather than a 0 that looks like one.
            item->setText(3, material.empty() ? QStringLiteral("\u2013") : QString::number(row.value("mass", 0.0), 'f', 2));
            item->setText(4, material.empty() ? QStringLiteral("\u2013") : QString::number(row.value("total_mass", 0.0), 'f', 2));
        }
    }
    for (int c = 0; c < m_tree->columnCount(); ++c)
        m_tree->resizeColumnToContents(c);
    m_panel->setReadout(m_message, m_tree->topLevelItemCount() == 0 ? (m_cutList ? tr("No structural members yet") : tr("No bodies yet")) : QString());
}

void BomTool::exportCsv()
{
    if (!m_host.askFile)
        return;
    const QString path = m_host.askFile(true, tr("Export"), tr("CSV (*.csv)"), m_cutList ? QStringLiteral("cut-list.csv") : QStringLiteral("parts.csv"));
    if (path.isEmpty())
        return;
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text)) {
        m_panel->setReadout(m_message, tr("Can't write %1").arg(path));
        return;
    }
    QTextStream out(&file);
    const auto quoted = [](QString text) {
        text.replace('"', QStringLiteral("\"\""));
        return QStringLiteral("\"%1\"").arg(text);
    };
    QStringList headers;
    for (int c = 0; c < m_tree->columnCount(); ++c)
        headers << quoted(m_tree->headerItem()->text(c));
    out << headers.join(',') << '\n';
    for (int r = 0; r < m_tree->topLevelItemCount(); ++r) {
        QStringList cells;
        for (int c = 0; c < m_tree->columnCount(); ++c)
            cells << quoted(m_tree->topLevelItem(r)->text(c));
        out << cells.join(',') << '\n';
    }
    m_panel->setReadout(m_message, tr("Saved %1").arg(QFileInfo(path).fileName()));
}

// ---- Undercuts

UndercutTool::UndercutTool(ToolHost host) : ViewTool(std::move(host))
{
    m_panel = new CommandPanel(m_host.viewport, tr("Undercut Analysis"));
    m_panel->setObjectName("undercut:panel");
    m_pull = m_panel->addChoice(tr("Pull"), {QStringLiteral("Z"), QStringLiteral("Y"), QStringLiteral("X")});
    m_pull->setObjectName("undercut:pull");
    connect(m_pull, &QComboBox::currentIndexChanged, this, [this] { compute(); });
    m_status = m_panel->addReadout();
    m_status->setObjectName("undercut:status");
    QPushButton* close = m_panel->addCloseButton();
    close->setObjectName("undercut:close");
    connect(m_panel, &CommandPanel::accepted, this, &ViewTool::finished);
    connect(m_panel, &CommandPanel::cancelled, this, &ViewTool::finished);
    compute();
    m_panel->show();
    m_panel->reposition();
}

UndercutTool::~UndercutTool()
{
    auto* view = m_host.viewport->view();
    view->scene().selection.clear();
    m_host.viewport->sceneChanged();
    delete m_panel;
}

void UndercutTool::modelChanged()
{
    const auto r = m_host.last();
    if (r && r->generation != m_generation)
        compute();
}

void UndercutTool::compute()
{
    const auto r = m_host.last();
    if (!r || !r->finalState)
        return;
    m_generation = r->generation;
    const int which = m_pull->currentIndex();
    const std::array<double, 3> pull = which == 0 ? std::array<double, 3>{0, 0, 1} : which == 1 ? std::array<double, 3>{0, 1, 0} : std::array<double, 3>{1, 0, 0};
    int cavity = 0, core = 0, either = 0, under = 0;
    auto* view = m_host.viewport->view();
    view->scene().selection.clear();
    for (const auto& b : r->finalState->bodies) {
        if (cc::kernel::isMeshShape(b->shape))
            continue;
        const cc::doc::Json found = cc::doc::moldAnalysis(*b, pull);
        cavity += int(found["cavity"].size());
        core += int(found["core"].size());
        either += int(found["either"].size());
        under += int(found["undercut"].size());
        // The undercuts, selected: the view shows them.
        const auto mesh = r->meshes.find(b->id);
        if (mesh == r->meshes.end() || !mesh->second)
            continue;
        for (const auto& face : found["undercut"])
            for (size_t i = 0; i < mesh->second->faces.size(); ++i)
                if (int(mesh->second->faces[i].topoIndex) == face.get<int>()) {
                    cc::render::SelectionItem item;
                    item.object = b->id;
                    item.kind = cc::render::PickKind::Face;
                    item.index = int(i);
                    view->scene().selection.push_back(item);
                    break;
                }
    }
    m_host.viewport->sceneChanged();
    m_panel->setReadout(m_status, tr("Undercuts: <b>%1</b> faces (selected in the view)<br>Lift out with the pull: %2<br>Against it: %3<br>Either way: %4").arg(under).arg(cavity).arg(core).arg(either));
}

// ---- Scripts and add-ins

AddinsTool::AddinsTool(ToolHost host, PythonRun run, PythonEval eval) : ViewTool(std::move(host)), m_run(std::move(run)), m_eval(std::move(eval))
{
    m_panel = new CommandPanel(m_host.viewport, tr("Scripts and Add-ins"));
    m_panel->setObjectName("scripts:panel");
    QWidget* box = m_panel->addList();
    box->layout()->setContentsMargins(0, 2, 0, 2);
    m_list = new QListWidget(box);
    m_list->setObjectName("scripts:list");
    m_list->setFixedHeight(190);
    box->layout()->addWidget(m_list);
    box->show();
    const auto button = [&](const QString& text, const char* name) {
        QPushButton* b = m_panel->addButtonRow({}, text);
        b->setObjectName(name);
        return b;
    };
    const auto call = [this](const char* action) {
        const QString name = currentName();
        if (name.isEmpty())
            return;
        if (m_run)
            m_run("import cleancad.addins as _a; _a._panel(" + Json(action).dump() + ", " + Json(name.toStdString()).dump() + ")");
        fill();
    };
    connect(button(tr("Run / Start"), "scripts:run"), &QPushButton::clicked, this, [call] { call("run"); });
    connect(button(tr("Stop"), "scripts:stop"), &QPushButton::clicked, this, [call] { call("stop"); });
    m_autostart = m_panel->addCheck(tr("Start With CleanCAD"), false);
    m_autostart->setObjectName("scripts:autostart");
    connect(m_list, &QListWidget::currentRowChanged, this, [this] {
        const QStringList on = QSettings().value("addins/autostart").toStringList();
        const QSignalBlocker quiet(m_autostart);
        m_autostart->setChecked(on.contains(currentName()));
    });
    connect(m_autostart, &QCheckBox::toggled, this, [this](bool checked) {
        QStringList on = QSettings().value("addins/autostart").toStringList();
        on.removeAll(currentName());
        if (checked && !currentName().isEmpty())
            on.push_back(currentName());
        QSettings().setValue("addins/autostart", on);
    });
    connect(button(tr("Open Folder"), "scripts:folder"), &QPushButton::clicked, this, [this] {
        if (m_eval)
            QDesktopServices::openUrl(QUrl::fromLocalFile(QString::fromStdString(m_eval("__import__('cleancad.addins').addins.folder()"))));
    });
    connect(button(tr("Refresh"), "scripts:refresh"), &QPushButton::clicked, this, [this] { fill(); });
    m_message = m_panel->addReadout();
    m_message->setObjectName("scripts:message");
    QPushButton* close = m_panel->addCloseButton();
    close->setObjectName("scripts:close");
    connect(m_panel, &CommandPanel::accepted, this, &ViewTool::finished);
    connect(m_panel, &CommandPanel::cancelled, this, &ViewTool::finished);
    fill();
    m_panel->show();
    m_panel->reposition();
}

AddinsTool::~AddinsTool()
{
    delete m_panel;
}

QString AddinsTool::currentName() const
{
    return m_list->currentItem() ? m_list->currentItem()->data(Qt::UserRole).toString() : QString();
}

void AddinsTool::fill()
{
    const QString keep = currentName();
    m_list->clear();
    const std::string text = m_eval ? m_eval("__import__('json').dumps(__import__('cleancad.addins').addins.listing())") : std::string();
    const Json items = text.empty() ? Json::array() : Json::parse(text);
    for (const Json& item : items) {
        const std::string kind = item["kind"].get<std::string>();
        const QString shown = kind == "script" ? tr("Script") : kind == "addin" ? tr("Add-in") : tr("Plugin");
        const QString name = QString::fromStdString(item["name"].get<std::string>());
        auto* it = new QListWidgetItem(tr("%1  (%2%3)").arg(name, shown, item["running"].get<bool>() ? tr(", running") : QString()), m_list);
        it->setData(Qt::UserRole, name);
        it->setToolTip(QString::fromStdString(item["path"].get<std::string>()));
        if (name == keep)
            m_list->setCurrentItem(it);
    }
    if (!m_list->count())
        m_panel->setReadout(m_message, tr("Nothing in the add-ins folder yet"));
}

// ---- Derive

AssemblySketchTool::AssemblySketchTool(ToolHost host, std::function<QString()> ask) : ViewTool(std::move(host)), m_ask(std::move(ask))
{
    m_panel = new CommandPanel(m_host.viewport, tr("Insert Sketch from Assembly"));
    m_panel->setObjectName("asmsketch:panel");
    m_panel->setFixedWidth(340);
    m_panel->addNote(tr("A reference sketch of an assembly this part is in, brought here where it stands relative to the part "
                        "there. Its lines are the assembly's: fixed, and updated from it (Reference Manager). Draw your own "
                        "in the sketch beside them."));
    m_panel->beginGroup(tr("Reference sketches"));
    QWidget* box = m_panel->addList();
    box->layout()->setContentsMargins(0, 2, 0, 2);
    m_list = new QListWidget(box);
    m_list->setObjectName("asmsketch:list");
    m_list->setFixedHeight(200);
    box->layout()->addWidget(m_list);
    box->show();
    QPushButton* browse = m_panel->addButtonRow({}, tr("An Assembly Somewhere Else..."));
    browse->setObjectName("asmsketch:browse");
    connect(browse, &QPushButton::clicked, this, [this] {
        const QString path = m_ask ? m_ask() : QString();
        const auto doc = m_host.document();
        if (path.isEmpty() || !doc)
            return;
        Json found = cc::doc::assembliesUsing(doc->path(), QFileInfo(path).absolutePath().toStdString());
        Json only = Json::array();
        for (const Json& a : found)
            if (QFileInfo(QString::fromStdString(a["path"].get<std::string>())) == QFileInfo(path))
                only.push_back(a);
        if (only.empty())
            m_panel->setReadout(m_message, tr("This part isn't in %1: insert it there first").arg(QFileInfo(path).fileName()));
        fill(only, false);
    });
    QPushButton* ok = m_panel->addButtonRow({}, tr("Insert"));
    ok->setObjectName("asmsketch:ok");
    connect(ok, &QPushButton::clicked, this, [this] { apply(); });
    connect(m_list, &QListWidget::itemDoubleClicked, this, [this] { apply(); });
    m_message = m_panel->addReadout();
    m_message->setObjectName("asmsketch:message");
    connect(m_panel, &CommandPanel::accepted, this, [this] { apply(); });
    connect(m_panel, &CommandPanel::cancelled, this, &ViewTool::finished);
    const auto doc = m_host.document();
    if (!doc || doc->path().empty()) {
        m_panel->setReadout(m_message, tr("Save this part first: assemblies are found by the file they inserted"));
    } else {
        // Where it's kept, and the project above it (an assembly beside its parts, or a folder up).
        const std::filesystem::path here = doc->path().parent_path();
        Json found = cc::doc::assembliesUsing(doc->path(), here);
        if (found.empty() && here.has_parent_path())
            found = cc::doc::assembliesUsing(doc->path(), here.parent_path());
        fill(found, true);
        if (m_list->count() == 0)
            m_panel->setReadout(m_message, found.empty() ? tr("No assembly near this part inserts it: find one somewhere else, or insert the part into one")
                                                         : tr("The assemblies this part is in have no reference sketches yet (Assemble > Reference Sketch)"));
    }
    m_panel->show();
    m_panel->reposition();
}

AssemblySketchTool::~AssemblySketchTool()
{
    delete m_panel;
}

void AssemblySketchTool::fill(const cc::doc::Json& assemblies, bool replace)
{
    if (replace)
        m_list->clear();
    for (const Json& a : assemblies) {
        const QString asmName = QString::fromStdString(a.value("name", std::string()));
        for (const Json& s : a.value("sketches", Json::array())) {
            if (!s.value("reference", false))
                continue;
            for (const Json& o : a.value("occurrences", Json::array())) {
                const QString text = tr("%1  \u2014  in %2 (%3)").arg(QString::fromStdString(s["name"].get<std::string>()), asmName,
                                                                     QString::fromStdString(o["name"].get<std::string>()));
                bool there = false;
                for (int i = 0; i < m_list->count(); ++i)
                    there = there || m_list->item(i)->text() == text;
                if (there)
                    continue;
                auto* it = new QListWidgetItem(text, m_list);
                it->setData(Qt::UserRole, QString::fromStdString(a["path"].get<std::string>()));
                it->setData(Qt::UserRole + 1, QString::fromStdString(s["id"].get<std::string>()));
                it->setData(Qt::UserRole + 2, QString::fromStdString(o["path"].get<std::string>()));
                it->setToolTip(QString::fromStdString(a["path"].get<std::string>()));
            }
        }
    }
    if (m_list->currentRow() < 0 && m_list->count() > 0)
        m_list->setCurrentRow(0);
    if (m_list->count() > 0)
        m_panel->setReadout(m_message, {});
}

void AssemblySketchTool::apply()
{
    const auto doc = m_host.document();
    QListWidgetItem* it = m_list->currentItem();
    if (!doc || !it) {
        m_panel->setReadout(m_message, tr("Pick a sketch in the list"));
        return;
    }
    try {
        cc::doc::insertAssemblySketch(*doc, it->data(Qt::UserRole).toString().toStdString(), it->data(Qt::UserRole + 1).toString().toStdString(),
                                      it->data(Qt::UserRole + 2).toString().toStdString());
        emit finished();
    } catch (const std::exception& e) {
        m_panel->setReadout(m_message, QString::fromUtf8(e.what()));
    }
}

DeriveTool::DeriveTool(ToolHost host, const QString& path) : ViewTool(std::move(host)), m_path(path)
{
    m_panel = new CommandPanel(m_host.viewport, tr("Derive from %1").arg(QFileInfo(path).fileName()));
    m_panel->setProperty("keybindScope", "tool/derive");
    m_panel->setProperty("keybindTitle", tr("Derive"));
    m_panel->setObjectName("derive:panel");
    QWidget* box = m_panel->addList();
    box->layout()->setContentsMargins(0, 2, 0, 2);
    m_list = new QListWidget(box);
    m_list->setObjectName("derive:list");
    m_list->setFixedHeight(240);
    box->layout()->addWidget(m_list);
    box->show();
    // SolidWorks' Mirror Part: the bodies mirrored across a plane of this design (an Update keeps them so).
    m_mirror = m_panel->addChoice(tr("Mirror"), {tr("None"), tr("Across YZ"), tr("Across XZ"), tr("Across XY")});
    m_mirror->setObjectName("derive:mirror");
    m_message = m_panel->addReadout();
    m_message->setObjectName("derive:message");
    QPushButton* ok = m_panel->addButtonRow({}, tr("OK"));
    ok->setObjectName("derive:ok");
    connect(ok, &QPushButton::clicked, this, [this] { apply(); });
    connect(m_panel, &CommandPanel::accepted, this, [this] { apply(); });
    connect(m_panel, &CommandPanel::cancelled, this, &ViewTool::finished);
    try {
        const Json info = cc::doc::describeDesign(path.toStdString());
        const auto add = [&](const QString& group, const std::string& kind, const std::string& name, bool on) {
            auto* it = new QListWidgetItem(group + ": " + QString::fromStdString(name), m_list);
            it->setFlags(Qt::ItemIsEnabled | Qt::ItemIsUserCheckable | Qt::ItemIsSelectable);
            it->setCheckState(on ? Qt::Checked : Qt::Unchecked);
            it->setData(Qt::UserRole, QString::fromStdString(kind));
            it->setData(Qt::UserRole + 1, QString::fromStdString(name));
        };
        for (const Json& b : info["bodies"])
            add(tr("Body"), "bodies", b.get<std::string>(), true);
        for (const Json& p : info["params"])
            add(tr("Parameter"), "params", p["name"].get<std::string>(), false);
        for (const Json& s : info["sketches"])
            add(tr("Sketch"), "sketches", s.get<std::string>(), false);
    } catch (const std::exception& e) {
        m_panel->setReadout(m_message, QString::fromUtf8(e.what()));
    }
    m_panel->show();
    m_panel->reposition();
}

DeriveTool::~DeriveTool()
{
    delete m_panel;
}

void DeriveTool::apply()
{
    const auto doc = m_host.document();
    if (!doc)
        return;
    Json options{{"bodies", Json::array()}, {"params", Json::array()}, {"sketches", Json::array()}};
    for (int i = 0; i < m_list->count(); ++i) {
        const QListWidgetItem* it = m_list->item(i);
        if (it->checkState() == Qt::Checked)
            options[it->data(Qt::UserRole).toString().toStdString()].push_back(it->data(Qt::UserRole + 1).toString().toStdString());
    }
    if (m_mirror && m_mirror->currentIndex() > 0) {
        static const char* planes[] = {"", "YZ", "XZ", "XY"};
        options["mirror"] = planes[m_mirror->currentIndex()];
        options["name"] = "Mirror " + QFileInfo(m_path).completeBaseName().toStdString();
    }
    try {
        cc::doc::applyDerive(*doc, m_path.toStdString(), options);
        emit finished();
    } catch (const std::exception& e) {
        m_panel->setReadout(m_message, QString::fromUtf8(e.what()));
    }
}

} // namespace cc::ui
