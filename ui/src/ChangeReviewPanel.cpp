#include "cc/ui/ChangeReviewPanel.h"
#include "cc/ui/MainWindow.h"
#include "cc/ui/Theme.h"
#include "cc/doc/ChangeReview.h"
#include "cc/doc/Document.h"
#include "cc/doc/Interference.h"
#include "cc/render/Viewport.h"
#include <QComboBox>
#include <QDialog>
#include <QLabel>
#include <QPushButton>
#include <QTimer>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QPlainTextEdit>
#include <atomic>
#include <thread>

namespace cc::ui {
namespace {
struct ReviewJob {
    std::atomic<uint64_t> cancel{0};
    std::atomic<bool> done{false};
    cc::doc::Json report;
    std::vector<cc::render::SceneObject> objects;
    std::string error;
};
class ReviewDialog final : public QDialog {
    std::shared_ptr<cc::doc::Document> doc;
    std::shared_ptr<ReviewJob> job;
    std::thread worker;
    QComboBox* choices;
    QLabel* status;
    QPlainTextEdit* details;
    cc::render::Viewport* view;
public:
    explicit ReviewDialog(MainWindow* window) : QDialog(window), doc(window->document()) {
        setAttribute(Qt::WA_DeleteOnClose);
        setObjectName("changeReview"); setProperty("sourceScope", QString::fromStdString(doc->checkScope()));
        setWindowTitle(tr("Change Review — %1").arg(QString::fromStdString(doc->definition()->name))); resize(940, 700);
        auto* layout = new QVBoxLayout(this);
        layout->addWidget(new QLabel(tr("Session history · latest 40 checkpoints · red: before, green: after, grey: unchanged"), this));
        auto* bar = new QHBoxLayout;
        choices = new QComboBox(this); choices->setObjectName("review:checkpoint"); bar->addWidget(choices, 1);
        auto* compare = new QPushButton(tr("Compare"), this); compare->setObjectName("review:compare"); bar->addWidget(compare);
        auto* restore = new QPushButton(tr("Restore checkpoint"), this); restore->setObjectName("review:restore"); bar->addWidget(restore);
        layout->addLayout(bar);
        status = new QLabel(this); status->setObjectName("review:status"); layout->addWidget(status);
        view = new cc::render::Viewport(window->viewport()->view()->api(), this); layout->addWidget(view, 3);
        details = new QPlainTextEdit(this); details->setReadOnly(true); details->setObjectName("review:details"); layout->addWidget(details, 1);
        const auto checkpoints = doc->checkpoints();
        for (auto it = checkpoints.rbegin(); it != checkpoints.rend(); ++it) {
            const auto label = it->at("label").get<std::string>();
            const auto actor = it->value("agent", std::string());
            choices->addItem(QString::fromStdString(label + (actor.empty() ? "" : " — " + actor)), qulonglong(it->at("id").get<uint64_t>()));
        }
        compare->setEnabled(!checkpoints.empty()); restore->setEnabled(!checkpoints.empty());
        connect(compare, &QPushButton::clicked, this, [this] { start(); });
        connect(restore, &QPushButton::clicked, this, [this, window] {
            try {
                if (window->document() != doc || doc->inTransaction()) throw cc::doc::OpError("Return to this document and finish its active transaction before restoring a checkpoint.");
                if (!cc::doc::agentReservation(*doc).is_null()) throw cc::doc::OpError("Release the agent's reservation before restoring this design.");
                doc->restoreCheckpoint(choices->currentData().toULongLong());
                if (window->document() == doc) window->refreshNow();
                status->setText(tr("Checkpoint restored. Undo returns to the previous model."));
            } catch (const std::exception& e) { status->setText(QString::fromUtf8(e.what())); }
        });
        auto* timer = new QTimer(this);
        connect(timer, &QTimer::timeout, this, [this] {
            if (!job || !job->done.load()) return;
            if (worker.joinable()) worker.join();
            auto finished = std::exchange(job, {});
            if (!finished->error.empty()) { status->setText(QString::fromStdString(finished->error)); return; }
            view->setScene(std::move(finished->objects), true);
            QStringList lines;
            for (const auto& p : finished->report["parameters"])
                lines << QString::fromStdString(p["id"].get<std::string>() + ": " + p["before"].dump() + " → " + p["after"].dump());
            for (const auto& f : finished->report["features"]) {
                const auto& value = f["after"].is_null() ? f["before"] : f["after"];
                lines << QString::fromStdString(value["name"].get<std::string>() + " (" + value["type"].get<std::string>() + "): " +
                    f["change"].get<std::string>() + (f["fields"].empty() ? "" : " — " + f["fields"].dump()));
            }
            std::map<std::string, int> counts;
            for (const auto& o : finished->report["objects"]) ++counts[o["change"]];
            for (const auto& [kind, count] : counts) lines << tr("%1 objects %2").arg(count).arg(QString::fromStdString(kind));
            details->setPlainText(lines.isEmpty() ? tr("No changes.") : lines.join('\n'));
            status->setText(tr("Comparison ready — captured positions. Current modelling remains unchanged."));
        }); timer->start(40);
        if (checkpoints.empty()) status->setText(tr("No changes yet. Completed edits and batches create checkpoints automatically."));
        else start();
    }
    ~ReviewDialog() override {
        for (auto* timer : findChildren<QTimer*>()) timer->stop();
        if (job) job->cancel = 1;
        if (worker.joinable()) cc::doc::Regenerator::runPumping([this] { worker.join(); }, "closing change review");
    }
    void start() {
        if (job) { status->setText(tr("Comparison is still running.")); return; }
        try {
            auto after = doc->snapshot()->result(false);
            const auto id = choices->currentData().toULongLong();
            doc->checkpointDefinition(id); // validate before starting
            job = std::make_shared<ReviewJob>();
            status->setText(tr("Comparing in the background…"));
            worker = std::thread([work = job, source = doc, after, id] {
                try {
                    auto before = source->checkpointResult(id, &work->cancel);
                    if (work->cancel || !before) return;
                    work->report = cc::doc::compareModels(*before, *after);
                    std::map<std::string, std::string> changes;
                    for (const auto& item : work->report["objects"]) changes[item["id"]] = item["change"];
                    auto add = [&](const cc::doc::RegenResult& r, bool old) {
                        for (const auto& item : cc::doc::interferenceItems(r, nullptr)) {
                            if (work->cancel) return;
                            const bool unchanged = changes[item.object] == "unchanged";
                            if (old && unchanged) continue;
                            cc::render::SceneObject o;
                            o.id = (old ? "before:" : "after:") + item.object; o.mesh = r.meshFor(item.body);
                            if (!o.mesh) continue;
                            for (int row = 0; row < 3; ++row) for (int col = 0; col < 4; ++col)
                                o.transform(row, col) = float(item.place.Value(row + 1, col + 1));
        o.color = unchanged ? theme::kReviewUnchanged : old ? theme::kReviewRemoved : theme::kReviewAdded;
                            o.opacity = old ? .35f : unchanged ? .3f : .85f; o.pickable = false;
                            work->objects.push_back(std::move(o));
                        }
                    }; add(*before, true); add(*after, false);
                } catch (const std::exception& e) { work->error = e.what(); }
                work->done = true;
            });
        } catch (const std::exception& e) { status->setText(QString::fromUtf8(e.what())); }
    }
};
}
void showChangeReview(MainWindow* window) {
    if (!window->document()) return;
    if (auto* existing = window->findChild<QDialog*>("changeReview")) {
        if (existing->property("sourceScope").toString() == QString::fromStdString(window->document()->checkScope())) { existing->show(); existing->raise(); return; }
        existing->setObjectName(QString()); existing->close();
    }
    (new ReviewDialog(window))->show();
}
}
