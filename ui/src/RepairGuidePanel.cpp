#include "cc/ui/RepairGuidePanel.h"
#include "cc/ui/MainWindow.h"
#include "cc/doc/RepairGuide.h"
#include "cc/doc/Document.h"
#include "cc/render/Viewport.h"
#include "cc/kernel/Mesh.h"
#include <QDialog>
#include <QTreeWidget>
#include <QHeaderView>
#include <QLabel>
#include <QPushButton>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QTimer>
#include <atomic>
#include <thread>

namespace cc::ui {
namespace {
class RepairDialog final : public QDialog {
    std::shared_ptr<cc::doc::Document> source;
    std::thread worker;
    std::atomic<bool> done{false};
    cc::doc::Json report;
    std::string error;
    QTreeWidget* list;
    QLabel* status;
public:
    RepairDialog(MainWindow* window, std::function<void(const std::string&)> edit) : QDialog(window), source(window->document()) {
        setObjectName("repairGuide"); setProperty("sourceScope", QString::fromStdString(source->checkScope()));
        setWindowTitle(tr("Repair Guide — %1").arg(QString::fromStdString(source->definition()->name))); resize(850, 520); setAttribute(Qt::WA_DeleteOnClose);
        auto* layout = new QVBoxLayout(this);
        status = new QLabel(tr("Inspecting build failures in the background…"), this); status->setObjectName("repair:status"); layout->addWidget(status);
        list = new QTreeWidget(this); list->setObjectName("repair:features"); list->setHeaderLabels({tr("Feature / reference"), tr("Status"), tr("Explanation")});
        list->header()->setSectionResizeMode(QHeaderView::ResizeToContents); layout->addWidget(list, 1);
        layout->addWidget(new QLabel(tr("Fix root failures first. Edit opens the normal feature tool: reselect missing inputs and inspect its preview before OK."), this));
        auto* buttons = new QHBoxLayout;
        auto* highlight = new QPushButton(tr("Highlight reference"), this); highlight->setObjectName("repair:highlight"); buttons->addWidget(highlight);
        auto* modify = new QPushButton(tr("Edit selected feature…"), this); modify->setObjectName("repair:edit"); buttons->addWidget(modify); layout->addLayout(buttons);
        auto selectedFeature = [this]() -> QTreeWidgetItem* {
            auto* item = list->currentItem(); if (item && item->parent()) item = item->parent(); return item;
        };
        connect(modify, &QPushButton::clicked, this, [this, window, edit, selectedFeature] {
            auto* item = selectedFeature(); if (!item) return;
            if (window->document() != source) { status->setText(tr("Return to this document's tab to edit it.")); return; }
            if (!cc::doc::agentReservation(*source).is_null()) { status->setText(tr("Release the agent's reservation before editing.")); return; }
            const auto id = item->data(0, Qt::UserRole).toString().toStdString();
            close(); edit(id);
        });
        connect(highlight, &QPushButton::clicked, this, [this, window] {
            auto* item = list->currentItem();
            if (!item || !item->parent() || window->document() != source) return;
            if (source->generation() != report["generation"].get<uint64_t>()) { status->setText(tr("The model has changed. Reopen the guide for current references.")); return; }
            const auto reference = cc::doc::Json::parse(item->data(0, Qt::UserRole).toString().toStdString());
            auto body = reference.value("display_body", std::string());
            if (body.empty()) body = reference.at("reference").value("body", std::string());
            auto& scene = window->viewport()->scene(); scene.selection.clear();
            const auto raw = reference.at("reference");
            const auto kind = raw.contains("face") ? cc::render::PickKind::Face : raw.contains("edge") ? cc::render::PickKind::Edge : cc::render::PickKind::Vertex;
            for (const auto& object : scene.objects()) if (object.id == body || object.id.starts_with(body + "@")) {
                if (reference["display_topo"].empty() || kind == cc::render::PickKind::Vertex || !object.mesh)
                    scene.selection.push_back({object.id, cc::render::PickKind::Body, -1});
                else for (const auto& topo : reference["display_topo"]) {
                    if (kind == cc::render::PickKind::Face)
                        for (size_t i = 0; i < object.mesh->faces.size(); ++i) if (object.mesh->faces[i].topoIndex == topo.get<uint32_t>())
                            scene.selection.push_back({object.id, kind, int(i)});
                    if (kind == cc::render::PickKind::Edge)
                        for (size_t i = 0; i < object.mesh->edges.size(); ++i) if (object.mesh->edges[i].topoIndex == topo.get<uint32_t>())
                            scene.selection.push_back({object.id, kind, int(i)});
                }
            }
            window->viewport()->sceneChanged();
            status->setText(scene.selection.empty() ? tr("The referenced geometry no longer exists. Edit the feature to choose a replacement.") : tr("Referenced geometry highlighted."));
        });
        try {
            const auto model = source->snapshot()->result(false);
            worker = std::thread([this, model] {
                try { report = cc::doc::repairReport(*model); }
                catch (const std::exception& e) { error = e.what(); }
                done = true;
            });
        } catch (const std::exception& e) { error = e.what(); done = true; }
        auto* timer = new QTimer(this);
        connect(timer, &QTimer::timeout, this, [this, timer] {
            if (!done) return;
            timer->stop(); if (worker.joinable()) worker.join();
            if (!error.empty()) { status->setText(QString::fromStdString(error)); return; }
            for (const auto& f : report["features"]) {
                if (f["status"] != "error" && f["status"] != "warning") continue;
                QStringList messages;
                for (const auto& m : f["messages"]) messages << QString::fromStdString(m.get<std::string>());
                QString explanation = messages.join("; ");
                if (!f["affected"].empty()) explanation += tr(" · %1 downstream features").arg(f["affected"].size());
                auto* row = new QTreeWidgetItem(list, {QString::fromStdString(f["name"]), f["root"].get<bool>() ? tr("Root failure") : QString::fromStdString(f["status"]), explanation});
                row->setData(0, Qt::UserRole, QString::fromStdString(f["id"]));
                for (const auto& ref : f["references"]) {
                    auto* child = new QTreeWidgetItem(row, {QString::fromStdString(ref["pointer"]), QString::fromStdString(ref["how"]), QString::fromStdString(ref.value("message", std::string()))});
                    child->setData(0, Qt::UserRole, QString::fromStdString(ref.dump()));
                }
                if (report["first_failure"] == f["id"]) { list->setCurrentItem(row); row->setExpanded(true); }
            }
            status->setText(list->topLevelItemCount() ? tr("Fix the first root failure, then reopen the guide to reassess dependent features.") : tr("No feature failures or warnings in the last completed model."));
        }); timer->start(40);
    }
    ~RepairDialog() override {
        for (auto* timer : findChildren<QTimer*>()) timer->stop();
        if (worker.joinable()) cc::doc::Regenerator::runPumping([this] { worker.join(); }, "closing repair guide");
    }
};
}
void showRepairGuide(MainWindow* window, std::function<void(const std::string&)> edit) {
    if (!window->document()) return;
    if (auto* existing = window->findChild<QDialog*>("repairGuide")) {
        if (existing->property("sourceScope").toString() == QString::fromStdString(window->document()->checkScope())) { existing->show(); existing->raise(); return; }
        existing->setObjectName(QString()); existing->close();
    }
    (new RepairDialog(window, std::move(edit)))->show();
}
}
