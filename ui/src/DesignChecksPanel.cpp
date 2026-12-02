#include "cc/ui/DesignChecksPanel.h"
#include "cc/ui/MainWindow.h"
#include "cc/doc/DesignChecks.h"
#include "cc/doc/Document.h"
#include "cc/doc/Interference.h"
#include "cc/doc/Assembly.h"
#include "cc/kernel/Faults.h"
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QTimer>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <thread>
#include <atomic>
#include <algorithm>

namespace cc::ui {
namespace {
using cc::doc::Json;
QString checkKindLabel(const std::string& kind) {
    if (kind == "parameter") return QObject::tr("Parameter range");
    if (kind == "mass") return QObject::tr("Mass budget");
    if (kind == "distance") return QObject::tr("Distance");
    if (kind == "clearance") return QObject::tr("Clearance");
    if (kind == "fixed_geometry") return QObject::tr("Fixed geometry");
    if (kind == "joint_reachable") return QObject::tr("Joint target");
    return QString::fromStdString(kind);
}
class ChecksDialog final : public QDialog {
    MainWindow* window;
    std::shared_ptr<cc::doc::Document> doc;
    QTreeWidget* list;
    QLabel* status;
    QCheckBox* automatic;
    std::string last;
    std::thread fingerprintWorker;
    std::atomic<bool> fingerprintDone{false};
    Json pendingRule;
    std::string fingerprintError;
    int pendingIndex = -1;
    uint64_t pendingGeneration = 0;
    Json config() const { return doc->definition()->extras.value("design_checks", Json{{"automatic", false}, {"rules", Json::array()}}); }
    bool writable() {
        if (window->document() != doc) { status->setText(tr("Return to this document's tab to edit its checks.")); return false; }
        if (doc->inTransaction() || !cc::doc::agentReservation(*doc).is_null()) { status->setText(tr("Finish the transaction or release the agent reservation before editing checks.")); return false; }
        if (auto model = doc->result(false); model && model->definition->rollback != doc->definition()->rollback) {
            status->setText(tr("Finish the feature tool before editing checks.")); return false;
        }
        return true;
    }
    void save(Json next) {
        if (!writable()) return;
        try { cc::doc::validateDesignChecks(next); doc->apply("design.extra", {{"key", "design_checks"}, {"value", next}, {"label", "Edit design checks"}}); last.clear(); }
        catch (const std::exception& e) { status->setText(QString::fromUtf8(e.what())); }
    }
    void saveRule(Json rule, int index) {
        auto next = config(); auto& rules = next["rules"];
        if (index >= 0 && size_t(index) < rules.size()) rules[size_t(index)] = std::move(rule); else rules.push_back(std::move(rule));
        save(std::move(next));
    }
    int selected() const { return list->currentItem() ? list->currentItem()->data(0, Qt::UserRole).toInt() : -1; }
    void edit(int index) {
        if (!writable() || fingerprintWorker.joinable()) return;
        const auto model = doc->snapshot()->result(false);
        if (model->generation != doc->generation()) { status->setText(tr("Wait for the current rebuild to complete.")); return; }
        const auto saved = config().value("rules", Json::array());
        const Json original = index >= 0 && size_t(index) < saved.size() ? saved[size_t(index)] : Json::object();
        auto* form = new QDialog(this); form->setAttribute(Qt::WA_DeleteOnClose); form->setWindowTitle(index < 0 ? tr("New Design Check") : tr("Edit Design Check")); form->setObjectName("checkEditor");
        auto* fields = new QFormLayout(form);
        auto* name = new QLineEdit(QString::fromStdString(original.value("name", std::string())), form); name->setObjectName("check:name"); fields->addRow(tr("Name"), name);
        auto* kind = new QComboBox(form); kind->setObjectName("check:kind");
        for (const auto& [id, label] : std::vector<std::pair<const char*, QString>>{{"parameter", tr("Parameter range")}, {"mass", tr("Mass budget")},
             {"clearance", tr("Minimum clearance")}, {"distance", tr("Body distance")}, {"fixed_geometry", tr("Fixed body geometry")}, {"joint_reachable", tr("Joint target")}})
            kind->addItem(label, id);
        kind->setCurrentIndex(std::max(0, kind->findData(QString::fromStdString(original.value("kind", std::string("parameter")))))); fields->addRow(tr("Check"), kind);
        auto* parameter = new QComboBox(form); parameter->setObjectName("check:parameter");
        for (const auto& p : model->definition->params.all()) parameter->addItem(QString::fromStdString(p.name));
        parameter->setCurrentText(QString::fromStdString(original.value("parameter", std::string()))); fields->addRow(tr("Parameter"), parameter);
        auto* joint = new QComboBox(form); joint->setObjectName("check:joint");
        if (model->assembly) for (const auto& j : model->assembly->joints)
            joint->addItem(QString::fromStdString(j.name + (j.prefix.empty() ? "" : " · " + j.prefix)), QString::fromStdString(j.key));
        if (original.contains("joint")) joint->setCurrentIndex(joint->findData(QString::fromStdString(original["joint"]))); fields->addRow(tr("Joint"), joint);
        auto* a = new QComboBox(form); auto* b = new QComboBox(form); a->setObjectName("check:a"); b->setObjectName("check:b");
        for (const auto& item : cc::doc::interferenceItems(*model, nullptr)) {
            const auto label = QString::fromStdString(model->bodyName(item.body) + (item.path.empty() ? "" : " · " + item.path));
            a->addItem(label, QString::fromStdString(item.object)); b->addItem(label, QString::fromStdString(item.object));
        }
        if (b->count() > 1) b->setCurrentIndex(1);
        auto objectId = [](const Json& value) {
            if (value.is_string()) return value.get<std::string>();
            auto id = value.value("body", std::string());
            if (value.contains("occurrence") && id.find('@') == std::string::npos) id += "@" + value["occurrence"].get<std::string>();
            return id;
        };
        auto side = [&](const char* key, QComboBox* box) {
            if (original.contains(key)) {
                const auto id = objectId(original[key]);
                const auto at = box->findData(QString::fromStdString(id)); if (at >= 0) box->setCurrentIndex(at);
            }
        }; side("a", a); side("b", b); side("body", a);
        fields->addRow(tr("Body A"), a); fields->addRow(tr("Body B"), b);
        auto* minimum = new QDoubleSpinBox(form); auto* maximum = new QDoubleSpinBox(form); auto* target = new QDoubleSpinBox(form);
        for (auto* spin : {minimum, maximum, target}) { spin->setRange(-1e12, 1e12); spin->setDecimals(6); }
        minimum->setObjectName("check:min"); maximum->setObjectName("check:max"); target->setObjectName("check:value");
        minimum->setValue(original.value("min", 0.0)); maximum->setValue(original.value("max", 100.0)); target->setValue(original.contains("value") && original["value"].is_number() ? original["value"].get<double>() : 0.0);
        auto* minOn = new QCheckBox(tr("Minimum"), form); auto* maxOn = new QCheckBox(tr("Maximum"), form);
        minOn->setChecked(original.contains("min")); maxOn->setChecked(original.contains("max") || original.empty());
        fields->addRow(minOn, minimum); fields->addRow(maxOn, maximum); fields->addRow(tr("Joint value (mm / degrees)"), target);
        auto* units = new QLabel(tr("Lengths: mm · angles: degrees · mass: grams. Geometry baselines are in the body's local coordinates."), form); units->setWordWrap(true); fields->addRow(units);
        auto* error = new QLabel(form); error->setWordWrap(true); fields->addRow(error);
        auto* buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, form); fields->addRow(buttons);
        buttons->button(QDialogButtonBox::Save)->setObjectName("check:save");
        auto update = [=] {
            const auto type = kind->currentData().toString();
            parameter->setEnabled(type == "parameter"); joint->setEnabled(type == "joint_reachable"); target->setEnabled(type == "joint_reachable");
            a->setEnabled(type == "distance" || type == "clearance" || type == "fixed_geometry"); b->setEnabled(type == "distance" || type == "clearance");
            const bool numeric = type != "fixed_geometry" && type != "joint_reachable";
            minOn->setEnabled(numeric); maxOn->setEnabled(numeric); minimum->setEnabled(numeric && minOn->isChecked()); maximum->setEnabled(numeric && maxOn->isChecked());
        }; connect(kind, &QComboBox::currentIndexChanged, form, [=] {
            if (original.empty()) { const bool clearance = kind->currentData().toString() == "clearance"; minOn->setChecked(clearance); maxOn->setChecked(!clearance); }
            update();
        }); connect(minOn, &QCheckBox::toggled, form, update); connect(maxOn, &QCheckBox::toggled, form, update); update();
        connect(buttons, &QDialogButtonBox::rejected, form, &QDialog::close);
        connect(buttons, &QDialogButtonBox::accepted, form, [=, this] {
            try {
                if (!writable()) return;
                if (doc->generation() != model->generation) { error->setText(tr("The model changed. Reopen the check editor for current geometry.")); return; }
                const auto type = kind->currentData().toString().toStdString();
                Json rule = {{"name", name->text().trimmed().toStdString()}, {"kind", type}, {"enabled", original.value("enabled", true)}};
                if (type != "fixed_geometry" && type != "joint_reachable") {
                    if (minOn->isChecked()) rule["min"] = minimum->value(); if (maxOn->isChecked()) rule["max"] = maximum->value();
                }
                if (type == "parameter") rule["parameter"] = parameter->currentText().toStdString();
                if (type == "joint_reachable") { rule["joint"] = joint->currentData().toString().toStdString(); rule["value"] = target->value(); }
                if (type == "clearance") { rule["a"] = a->currentData().toString().toStdString(); rule["b"] = b->currentData().toString().toStdString(); }
                if (type == "distance") {
                    // Keep a scripted face/edge reference when editing its limits; changing a body chooses a body distance.
                    for (const auto& [key, box] : std::vector<std::pair<const char*, QComboBox*>>{{"a", a}, {"b", b}}) {
                        const auto id = box->currentData().toString().toStdString();
                        rule[key] = original.contains(key) && original[key].is_object() && objectId(original[key]) == id ? original[key] : Json{{"body", id}};
                    }
                    if (original.contains("metric")) rule["metric"] = original["metric"];
                }
                if (type == "mass") for (const char* key : {"bodies", "allow_assumed", "fallback_density"}) if (original.contains(key)) rule[key] = original[key];
                if (type == "fixed_geometry") {
                    auto id = a->currentData().toString().toStdString(); id = id.substr(0, id.find('@'));
                    rule["body"] = id; rule["fingerprint"] = "pending";
                }
                if (original.contains("allow_approximate")) rule["allow_approximate"] = original["allow_approximate"];
                if (original.contains("tolerance")) rule["tolerance"] = original["tolerance"];
                auto next = config(); if (index < 0) next["rules"].push_back(rule); else next["rules"][size_t(index)] = rule;
                cc::doc::validateDesignChecks(next);
                if (type == "fixed_geometry") {
                    if (original.value("kind", std::string()) == type && original.value("body", std::string()) == rule["body"].get<std::string>() && original.contains("fingerprint")) {
                        rule["fingerprint"] = original["fingerprint"]; saveRule(rule, index);
                    } else {
                        pendingRule = rule; pendingIndex = index; pendingGeneration = doc->generation(); fingerprintDone = false; fingerprintError.clear();
                        const auto snapshot = doc->snapshot()->result(false);
                        status->setText(tr("Recording geometry baseline in the background…"));
                        fingerprintWorker = std::thread([this, snapshot] {
                            try { cc::kernel::catchingFaults([&] { pendingRule["fingerprint"] = cc::doc::checkedGeometryFingerprint(*snapshot, pendingRule["body"]); }); }
                            catch (const std::exception& e) { fingerprintError = e.what(); } fingerprintDone = true;
                        });
                    }
                } else saveRule(rule, index);
                form->close();
            } catch (const std::exception& e) { error->setText(QString::fromUtf8(e.what())); }
        });
        form->show();
    }
public:
    explicit ChecksDialog(MainWindow* w) : QDialog(w), window(w), doc(w->document()) {
        setObjectName("designChecks"); setProperty("checkScope", QString::fromStdString(doc->checkScope()));
        setWindowTitle(tr("Design Checks — %1").arg(QString::fromStdString(doc->definition()->name))); setAttribute(Qt::WA_DeleteOnClose); resize(800, 450);
        auto* layout = new QVBoxLayout(this);
        automatic = new QCheckBox(tr("Run automatically after rebuilds"), this); automatic->setObjectName("checks:automatic"); layout->addWidget(automatic);
        list = new QTreeWidget(this); list->setObjectName("checks:list"); list->setHeaderLabels({tr("Check"), tr("Type"), tr("Result"), tr("Value / explanation")});
        list->header()->setSectionResizeMode(QHeaderView::ResizeToContents); layout->addWidget(list, 1);
        status = new QLabel(this); status->setObjectName("checks:status"); status->setWordWrap(true); layout->addWidget(status);
        auto* actions = new QHBoxLayout;
        auto button = [&](const QString& label, const char* name, auto fn) {
            auto* b = new QPushButton(label, this); b->setObjectName(name); actions->addWidget(b);
            connect(b, &QPushButton::clicked, this, [this, fn] { try { fn(); } catch (const std::exception& e) { status->setText(QString::fromUtf8(e.what())); } });
        };
        button(tr("New check…"), "checks:new", [this] { edit(-1); });
        button(tr("Edit…"), "checks:edit", [this] { if (selected() >= 0) edit(selected()); });
        button(tr("Delete"), "checks:delete", [this] { const auto i = selected(); if (i < 0) return; auto next = config(); if (size_t(i) < next["rules"].size()) { next["rules"].erase(size_t(i)); save(next); } });
        button(tr("Run checks"), "checks:run", [this] {
            try {
                auto snapshot = doc->snapshot()->result(false);
                if (snapshot->generation != doc->generation()) { status->setText(tr("Wait for the current rebuild to complete.")); return; }
                cc::doc::scheduleDesignChecks(doc->checkScope(), snapshot, true); last.clear();
            } catch (const std::exception& e) { status->setText(QString::fromUtf8(e.what())); }
        });
        layout->addLayout(actions);
        connect(automatic, &QCheckBox::toggled, this, [this](bool on) {
            auto next = config(); next["automatic"] = on; save(next);
            const QSignalBlocker guard(automatic); automatic->setChecked(config().value("automatic", false));
        });
        auto* timer = new QTimer(this);
        connect(timer, &QTimer::timeout, this, [this] {
            if (fingerprintWorker.joinable() && fingerprintDone) {
                fingerprintWorker.join();
                if (!fingerprintError.empty()) status->setText(QString::fromStdString(fingerprintError));
                else if (doc->generation() != pendingGeneration) status->setText(tr("The model changed while recording the baseline. Add the check again."));
                else saveRule(pendingRule, pendingIndex);
            }
            const auto current = config(), report = cc::doc::designCheckStatus(doc->checkScope());
            const Json state = {{"state", report.value("state", std::string())}, {"generation", report.value("generation", uint64_t(-1))},
                                {"pending", report.value("pending_generation", uint64_t(-1))}, {"seconds", report.value("seconds", 0.0)}};
            const auto signature = current.dump() + state.dump() + std::to_string(doc->generation()); if (signature == last) return; last = signature;
            const bool stale = report.contains("generation") && report["generation"] != doc->generation();
            const QSignalBlocker guard(automatic); automatic->setChecked(current.value("automatic", false));
            const int chosen = selected(); list->clear(); const auto rs = current.value("rules", Json::array());
            const auto values = report.value("checks", Json::array());
            for (size_t i = 0; i < rs.size(); ++i) {
                Json result; for (const auto& r : values) if (r.value("name", std::string()) == rs[i].value("name", std::string())) { result = r; break; }
                const std::string explanation = result.is_object() ? result.value("message", result.contains("value") ? result["value"].dump() + " " + result.value("unit", std::string()) : std::string()) : std::string();
                auto* row = new QTreeWidgetItem(list, {QString::fromStdString(rs[i].value("name", std::string())), checkKindLabel(rs[i].value("kind", std::string())),
                    QString::fromStdString(result.is_object() ? result.value("status", std::string("not run")) + (stale ? " (stale)" : "") : "not run"), QString::fromStdString(explanation)});
                row->setData(0, Qt::UserRole, int(i)); if (int(i) == chosen) list->setCurrentItem(row);
            }
            status->setText(QString::fromStdString(report.value("message", std::string("Checks: ") + report.value("state", std::string("not run")))) +
                (stale ? tr(" · Results are from an older model.") : tr(" · Captured positions.")));
        }); timer->start(150);
    }
    ~ChecksDialog() override {
        for (auto* t : findChildren<QTimer*>()) t->stop();
        if (fingerprintWorker.joinable()) cc::doc::Regenerator::runPumping([this] { fingerprintWorker.join(); }, "closing checks");
    }
};
}
void showDesignChecks(MainWindow* window) {
    if (!window->document()) return;
    if (auto* existing = window->findChild<QDialog*>("designChecks")) {
        if (existing->property("checkScope").toString() == QString::fromStdString(window->document()->checkScope())) { existing->show(); existing->raise(); return; }
        existing->setObjectName(QString()); existing->close();
    }
    (new ChecksDialog(window))->show();
}
}
