#include "cc/ui/AssemblyOverviewPanel.h"
#include "cc/ui/MainWindow.h"
#include "cc/ui/Theme.h"
#include "cc/doc/AssemblyOverview.h"
#include <QDialog>
#include <QTreeWidget>
#include <QHeaderView>
#include <QLabel>
#include <QPushButton>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QTimer>
#include <QDateTime>
#include <QColor>
#include <thread>
#include <atomic>

namespace cc::ui {
namespace {
using cc::doc::Json;
QString statusLabel(const std::string& value) {
    if (value == "out_of_date") return QObject::tr("Needs update");
    if (value == "not_saved") return QObject::tr("Not saved yet");
    if (value == "root") return QObject::tr("This design");
    auto text = QString::fromStdString(value); text.replace('_', ' ');
    if (!text.isEmpty()) text[0] = text[0].toUpper();
    return text;
}
class AssemblyOverviewDialog final : public QDialog {
    MainWindow* window;
    std::shared_ptr<cc::doc::Document> source;
    std::thread worker;
    std::atomic<bool> done{false}, cancel{false};
    Json pending, report = Json::object();
    std::string error, lastRows;
    QTreeWidget* list;
    QLabel* status;
    QPushButton* refresh;
    uint64_t scannedGeneration = 0;
    QString scannedAt;
    void scan() {
        if (worker.joinable()) return;
        const auto def = source->definition(); const auto path = source->path();
        const auto open = cc::doc::openDesignMetadata(window->documents());
        scannedGeneration = source->generation(); done = false; cancel = false; error.clear();
        refresh->setEnabled(false); status->setText(tr("Scanning linked files in the background…"));
        worker = std::thread([this, def, path, open] {
            try { pending = cc::doc::assemblyAgentOverview(def, path, open, &cancel); }
            catch (const std::exception& e) { error = e.what(); }
            done = true;
        });
    }
    void poll() {
        if (worker.joinable() && done) {
            worker.join(); refresh->setEnabled(true);
            if (!error.empty()) { status->setText(QString::fromStdString(error)); return; }
            report = std::move(pending); scannedAt = QDateTime::currentDateTime().toString("hh:mm:ss"); lastRows.clear();
        }
        if (!report.contains("files")) return;
        cc::doc::overlayAssemblyAgents(report, cc::doc::openDesignMetadata(window->documents()), cc::doc::agentReservations());
        const auto rows = report["files"].dump();
        if (rows != lastRows) {
            lastRows = rows;
            const QString chosen = list->currentItem() ? list->currentItem()->data(0, Qt::UserRole).toString() : QString();
            list->clear();
            for (const auto& row : report["files"]) {
                QString agent = tr("Available");
                if (row["agent"].is_object()) agent = QString::fromStdString(row["agent"].value("agent", std::string("Agent"))) +
                    (row["agent"].value("running", false) ? tr(" · working") : tr(" · reserved"));
                const auto path = QString::fromStdString(row.value("path", std::string()));
                auto* item = new QTreeWidgetItem(list, {QString::fromStdString(row.value("name", std::string())), agent,
                    statusLabel(row.value("edit_state", std::string())), statusLabel(row.value("reference_state", std::string())), path});
                item->setData(0, Qt::UserRole, path);
                QString uses = path;
                for (const auto& ref : row["used_by"]) uses += "\n" + QString::fromStdString(ref.value("owner", std::string()) + " · " + ref.value("name", std::string()) + " · " + ref.value("state", std::string()));
                if (row.contains("error")) uses += "\n" + QString::fromStdString(row["error"]);
                for (int column = 0; column < 5; ++column) item->setToolTip(column, uses);
                if (row["agent"].is_object()) item->setForeground(1, theme::pal().agent);
                if (!chosen.isEmpty() && path == chosen) list->setCurrentItem(item);
            }
        }
        if (!worker.joinable()) status->setText(tr("Ownership and unsaved changes update live. References scanned at %1; Refresh after linked files are saved.").arg(scannedAt) +
            (source->generation() != scannedGeneration ? tr(" The assembly changed since this scan.") : QString()) +
            (report.value("state", std::string()) == "limited" ? tr(" Scan limited to 512 files / 64 levels.") : QString()));
    }
public:
    AssemblyOverviewDialog(MainWindow* w, std::function<void(const std::string&)> open, std::function<void()> references)
        : QDialog(w), window(w), source(w->document()) {
        setObjectName("assemblyOverview"); setProperty("sourceScope", QString::fromStdString(source->checkScope()));
        setWindowTitle(tr("Assembly Agents — %1").arg(QString::fromStdString(source->definition()->name)));
        setAttribute(Qt::WA_DeleteOnClose); resize(1000, 460);
        auto* layout = new QVBoxLayout(this);
        layout->addWidget(new QLabel(tr("Each agent edits a separate linked file. Save and release parts before the coordinator updates their parent."), this));
        list = new QTreeWidget(this); list->setObjectName("assembly_agents:list");
        list->setHeaderLabels({tr("Design"), tr("Agent"), tr("Edits"), tr("Reference"), tr("File")});
        list->header()->setSectionResizeMode(QHeaderView::ResizeToContents); layout->addWidget(list, 1);
        status = new QLabel(this); status->setObjectName("assembly_agents:status"); status->setWordWrap(true); layout->addWidget(status);
        auto* buttons = new QHBoxLayout;
        refresh = new QPushButton(tr("Refresh references"), this); refresh->setObjectName("assembly_agents:refresh"); buttons->addWidget(refresh);
        connect(refresh, &QPushButton::clicked, this, [this] { scan(); });
        auto* show = new QPushButton(tr("Open selected file"), this); show->setObjectName("assembly_agents:open"); buttons->addWidget(show);
        connect(show, &QPushButton::clicked, this, [this, open] {
            if (!list->currentItem()) return;
            const auto path = list->currentItem()->data(0, Qt::UserRole).toString(); if (!path.isEmpty()) open(path.toStdString());
        });
        auto* update = new QPushButton(tr("Reference Manager…"), this); update->setObjectName("assembly_agents:references"); buttons->addWidget(update);
        connect(update, &QPushButton::clicked, this, [this, references] {
            if (window->document() != source) { status->setText(tr("Return to the assembly's tab to update its references.")); return; }
            if (!cc::doc::agentReservation(*source).is_null() || source->inTransaction()) { status->setText(tr("Release the assembly and finish its transaction before updating references.")); return; }
            references();
        });
        layout->addLayout(buttons);
        auto* timer = new QTimer(this); connect(timer, &QTimer::timeout, this, [this] { if (isVisible()) poll(); }); timer->start(500);
        scan();
    }
    ~AssemblyOverviewDialog() override {
        for (auto* timer : findChildren<QTimer*>()) timer->stop(); cancel = true;
        if (worker.joinable()) cc::doc::Regenerator::runPumping([this] { worker.join(); }, "closing assembly overview");
    }
};
}
void showAssemblyOverview(MainWindow* w, std::function<void(const std::string&)> open, std::function<void()> references) {
    if (!w->document()) return;
    if (auto* existing = w->findChild<QDialog*>("assemblyOverview")) {
        if (existing->property("sourceScope").toString() == QString::fromStdString(w->document()->checkScope())) { existing->show(); existing->raise(); return; }
        existing->setObjectName(QString()); existing->close();
    }
    (new AssemblyOverviewDialog(w, std::move(open), std::move(references)))->show();
}
}
