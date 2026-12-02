#include "cc/ui/RecoveryManager.h"
#include "cc/ui/MainWindow.h"
#include "cc/doc/AgentReservations.h"
#include <QApplication>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QHeaderView>
#include <QLabel>
#include <QLockFile>
#include <QPushButton>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <fstream>
#include <cstdlib>
#include <algorithm>
#include <set>
#include <sstream>
#ifdef Q_OS_WIN
#include <windows.h>
#else
#include <cerrno>
#include <csignal>
#include <unistd.h>
#endif

namespace cc::ui {
namespace fs = std::filesystem;
namespace {
bool alive(qint64 pid, qint64 journalTime)
{
    if (pid <= 0) return false;
#ifdef Q_OS_WIN
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, DWORD(pid));
    if (!h) return GetLastError() == ERROR_ACCESS_DENIED;
    DWORD exitCode = 0;
    bool running = GetExitCodeProcess(h, &exitCode) && exitCode == STILL_ACTIVE;
    FILETIME created{}, exited{}, kernel{}, user{};
    if (running && journalTime > 0 && GetProcessTimes(h, &created, &exited, &kernel, &user)) {
        const uint64_t ticks = (uint64_t(created.dwHighDateTime) << 32) | created.dwLowDateTime;
        const auto started = qint64(ticks / 10000000ULL) - 11644473600LL;
        if (started > journalTime + 1) running = false; // PID reused since this journal was written
    }
    CloseHandle(h);
    return running;
#else
    if (kill(pid_t(pid), 0) != 0 && errno != EPERM) return false;
    if (journalTime > 0) {
        std::ifstream stat("/proc/" + std::to_string(pid) + "/stat"), system("/proc/stat");
        std::string line, value;
        if (std::getline(stat, line)) {
            const auto end = line.rfind(')');
            std::istringstream fields(end == std::string::npos ? "" : line.substr(end + 1));
            // Fields after comm start at state (3); starttime is field 22, in clock ticks after boot.
            for (int n = 3; n <= 22; ++n) fields >> value;
            if (fields) {
                const auto ticks = std::strtoull(value.c_str(), nullptr, 10);
                while (std::getline(system, line)) if (line.starts_with("btime ")) {
                    const auto boot = std::strtoll(line.c_str() + 6, nullptr, 10);
                    const long rate = sysconf(_SC_CLK_TCK);
                    if (rate > 0 && boot + qint64(ticks / uint64_t(rate)) > journalTime + 1) return false;
                    break;
                }
            }
        }
    }
    return true;
#endif
}
std::string recoveryPathKey(const fs::path& path)
{
    if (path.empty()) return {};
    std::error_code ec;
    QString value = QString::fromStdString(fs::weakly_canonical(path, ec).generic_string());
#ifdef Q_OS_WIN
    value = value.toCaseFolded();
#endif
    return value.toStdString();
}
}

RecoveryManager::RecoveryManager(MainWindow* window) : QDialog(window), m_window(window)
{
    setObjectName("recovery:dialog");
    setWindowTitle(tr("Recovery Manager"));
    resize(780, 390);
    auto* layout = new QVBoxLayout(this);
    auto* intro = new QLabel(tr("Unsaved work from an earlier session. Save a copy or delete its recovery data.\n"
                               "Your original saved files are kept. Later leaves these recoveries for another time."), this);
    intro->setWordWrap(true);
    layout->addWidget(intro);
    m_list = new QTreeWidget(this);
    m_list->setObjectName("recovery:list");
    m_list->setHeaderLabels({tr("Document"), tr("Original file"), tr("Last changed"), tr("Status")});
    m_list->setRootIsDecorated(false);
    m_list->setSelectionMode(QAbstractItemView::SingleSelection);
    m_list->setTextElideMode(Qt::ElideMiddle);
    m_list->header()->setStretchLastSection(false);
    m_list->header()->setSectionResizeMode(QHeaderView::Interactive);
    m_list->header()->setSectionResizeMode(1, QHeaderView::Stretch);
    m_list->setColumnWidth(0, 160);
    m_list->setColumnWidth(2, 145);
    m_list->setColumnWidth(3, 150);
    layout->addWidget(m_list, 1);
    m_message = new QLabel(this);
    m_message->setObjectName("recovery:message");
    m_message->setTextFormat(Qt::PlainText);
    m_message->setWordWrap(true);
    layout->addWidget(m_message);
    auto* buttons = new QHBoxLayout;
    const auto button = [&](const char* id, const QString& text) {
        auto* b = new QPushButton(text, this);
        b->setObjectName(QString::fromLatin1(id));
        b->setAutoDefault(false);
        buttons->addWidget(b);
        return b;
    };
    m_save = button("recovery:save", tr("Save As…"));
    m_delete = button("recovery:delete", tr("Delete Recovery"));
    buttons->addStretch();
    m_rescan = button("recovery:refresh", tr("Refresh"));
    auto* later = button("recovery:later", tr("Later"));
    layout->addLayout(buttons);
    connect(m_save, &QPushButton::clicked, this, [this] { act(true); });
    connect(m_delete, &QPushButton::clicked, this, [this] { act(false); });
    connect(m_rescan, &QPushButton::clicked, this, [this] { scan(false); });
    connect(later, &QPushButton::clicked, this, &QDialog::hide);
    connect(m_list, &QTreeWidget::currentItemChanged, this, [this] {
        m_save->setEnabled(!m_busy && m_list->currentItem() && m_list->currentItem()->text(3).isEmpty());
        m_delete->setEnabled(!m_busy && m_list->currentItem());
    });
    refresh();
}

RecoveryManager::~RecoveryManager()
{
    m_stop = true;
    if (m_worker.joinable()) m_worker.join();
}

void RecoveryManager::scan(bool startup)
{
    if (!startup) { show(); raise(); }
    if (m_busy) return;
    if (m_worker.joinable()) m_worker.join();
    std::set<std::string> active;
    for (const auto& doc : m_window->documents()) active.insert(recoveryPathKey(doc->journalPath()));
    m_busy = true;
    refresh();
    m_message->setText(tr("Looking for unsaved work…"));
    const fs::path directory = cc::doc::Document::defaultRecoveryDir();
    m_worker = std::thread([this, directory, active, startup] {
        std::vector<Entry> entries;
        QString error;
        try {
            std::error_code ec;
            for (const auto& file : fs::directory_iterator(directory, ec)) {
                if (m_stop) return;
                if (file.path().extension() != ".journal" || active.contains(recoveryPathKey(file.path()))) continue;
                Entry entry;
                entry.journal = file.path();
                entry.name = file.path().stem().string();
                entry.size = file.file_size();
                entry.time = file.last_write_time();
                try {
                    std::ifstream input(file.path(), std::ios::binary);
                    std::string line;
                    if (!std::getline(input, line)) throw std::runtime_error("Empty recovery journal");
                    const auto header = nlohmann::json::parse(line);
                    if (alive(header.value("process", int64_t(0)), header.value("time", int64_t(0)))) continue;
                    entry.original = header.value("path", "");
                    const auto def = header.value("definition", nlohmann::json::object());
                    entry.name = def.value("name", entry.original.empty() ? entry.name : fs::path(entry.original).stem().string());
                    entry.assembly = def.value("kind", "part") == "assembly" || fs::path(entry.original).extension() == ".cca";
                    const bool operations = (input >> std::ws).peek() != std::char_traits<char>::eof();
                    if (!operations && !header.value("modified", false)) {
                        // An unchanged saved file is restored only through session/files, never through a stale journal.
                        if (!entry.original.empty()) continue;
                        if (def.value("features", nlohmann::json::array()).empty() &&
                            def.value("parameters", nlohmann::json::array()).empty()) continue;
                    }
                } catch (const std::exception& e) {
                    entry.error = e.what(); // Damaged entries remain visible and can be explicitly deleted.
                }
                entries.push_back(std::move(entry));
            }
            if (ec && ec != std::errc::no_such_file_or_directory) error = QString::fromStdString(ec.message());
            std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) { return a.time > b.time; });
        } catch (const std::exception& e) { error = QString::fromUtf8(e.what()); }
        QMetaObject::invokeMethod(this, [this, entries = std::move(entries), error, startup] {
            m_entries = entries;
            m_busy = false;
            m_scanned = true;
            refresh();
            m_message->setText(error.isEmpty() ? (m_entries.empty() ? tr("No recovery documents.") : tr("Select a document to save or delete.")) : error);
            if (startup && (!m_entries.empty() || !error.isEmpty())) { show(); raise(); }
        }, Qt::QueuedConnection);
    });
}

void RecoveryManager::refresh()
{
    const int selected = m_list->indexOfTopLevelItem(m_list->currentItem());
    m_list->clear();
    for (const auto& entry : m_entries) {
        auto* row = new QTreeWidgetItem(m_list, {QString::fromStdString(entry.name),
            entry.original.empty() ? tr("Never saved") : QString::fromStdString(entry.original),
            QFileInfo(QString::fromStdString(entry.journal.string())).lastModified().toString("yyyy-MM-dd HH:mm"),
            entry.error.empty() ? QString() : tr("Cannot read recovery")});
        row->setToolTip(1, row->text(1));
        row->setToolTip(3, QString::fromStdString(entry.error));
    }
    if (!m_entries.empty()) m_list->setCurrentItem(m_list->topLevelItem(std::clamp(selected, 0, int(m_entries.size()) - 1)));
    m_list->setEnabled(!m_busy);
    m_save->setEnabled(!m_busy && m_list->currentItem() && m_list->currentItem()->text(3).isEmpty());
    m_delete->setEnabled(!m_busy && m_list->currentItem());
    m_rescan->setEnabled(!m_busy);
}

void RecoveryManager::act(bool save)
{
    const int index = m_list->indexOfTopLevelItem(m_list->currentItem());
    if (m_busy || index < 0 || size_t(index) >= m_entries.size()) return;
    const Entry entry = m_entries[size_t(index)];
    QString destination;
    if (save) {
        const QString extension = entry.assembly ? ".cca" : ".ccd";
        QString suggested = QString::fromStdString(entry.name) + tr(" recovered") + extension;
        if (!entry.original.empty()) suggested = QFileInfo(QString::fromStdString(entry.original)).dir().filePath(suggested);
        destination = m_window->askFile(true, tr("Save recovered document"), entry.assembly ? tr("CleanCAD assemblies (*.cca)") : tr("CleanCAD parts (*.ccd)"), suggested);
        if (destination.isEmpty()) return;
        if (!destination.endsWith(extension, Qt::CaseInsensitive)) destination += extension;
        const auto target = recoveryPathKey(destination.toStdString());
        for (const auto& doc : m_window->documents())
            if (recoveryPathKey(doc->path()) == target) {
                m_message->setText(tr("That file is open. Save the recovery with a different name."));
                return;
            }
        for (const auto& lease : cc::doc::agentReservations())
            if (recoveryPathKey(lease.value("path", "")) == target) {
                m_message->setText(tr("That file is reserved by an agent. Save the recovery with a different name."));
                return;
            }
    } else if (!m_window->confirm(tr("Delete recovery"), tr("Delete the recovered changes for %1? The original saved file will be kept.")
                                .arg(QString::fromStdString(entry.name)))) return;
    if (m_worker.joinable()) m_worker.join();
    m_busy = true;
    refresh();
    m_message->setText(save ? tr("Recovering and saving in the background…") : tr("Deleting recovery data…"));
    m_worker = std::thread([this, entry, destination, save] {
        QString error;
        bool saved = false;
        try {
            QLockFile lock(QString::fromStdString(entry.journal.string()) + ".recovery-lock");
            if (!lock.tryLock(0)) throw std::runtime_error("Another window is handling this recovery. Try again later.");
            const auto unchanged = [&] {
                if (fs::file_size(entry.journal) != entry.size || fs::last_write_time(entry.journal) != entry.time)
                    throw std::runtime_error("This recovery changed. Refresh the list before continuing.");
            };
            unchanged();
            if (save) {
                auto doc = cc::doc::Document::recover(entry.journal, [](cc::doc::Document& d) { d.setMeshDiskCache(MainWindow::meshDiskCache()); },
                                                     [this] { return !m_stop.load(); });
                if (!doc || m_stop) return;
                doc->save(destination.toStdString());
                saved = true;
            }
            unchanged();
            // Remove only this recovery's journal and derived cache, never its original file.
            fs::remove(entry.journal);
            std::error_code ec;
            fs::remove(fs::path(entry.journal.string() + ".state"), ec);
        } catch (const std::exception& e) { error = QString::fromUtf8(e.what()); }
        QMetaObject::invokeMethod(this, [this, entry, destination, error, saved] {
            m_busy = false;
            if (error.isEmpty()) std::erase_if(m_entries, [&](const Entry& e) { return e.journal == entry.journal; });
            refresh();
            m_message->setText(error.isEmpty() ? (saved ? tr("Saved recovered document: %1").arg(destination) : tr("Recovery deleted. The original file was kept."))
                                              : (saved ? tr("The copy was saved, but recovery cleanup failed: %1").arg(error) : error));
        }, Qt::QueuedConnection);
    });
}

nlohmann::json RecoveryManager::state() const
{
    auto entries = nlohmann::json::array();
    for (const auto& e : m_entries) entries.push_back({{"name", e.name}, {"path", e.original}, {"journal", e.journal.string()}, {"error", e.error}});
    return {{"visible", isVisible()}, {"busy", m_busy}, {"scanned", m_scanned}, {"entries", entries}};
}
}
