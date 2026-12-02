#include "cc/ui/AddinForm.h"
#include <QDialog>
#include <QFormLayout>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QGridLayout>
#include <QScrollArea>
#include <QLineEdit>
#include <QComboBox>
#include <QLabel>
#include <QPushButton>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPixmap>
#include <nlohmann/json.hpp>
#include <map>

namespace cc::ui {
void showAddinForm(QWidget* parent, const std::string& text,
                   std::function<void(const std::string&, const std::string&)> event)
{
    using Json = nlohmann::json;
    const Json spec = Json::parse(text);
    const auto id = spec.at("id").get<std::string>();
    const QString prefix = "addin:" + QString::fromStdString(id) + ":";
    if (auto* previous = parent->findChild<QDialog*>(prefix + "panel")) {
        // Keep Qt's destroyed connections (including stylesheet cache cleanup).
        // Hiding/deleting does not emit rejected, so no old callback fires.
        previous->hide(); previous->deleteLater();
    }
    if (spec.value("close", false)) return;
    auto* dialog = new QDialog(parent);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setObjectName(prefix + "panel");
    dialog->setWindowTitle(QString::fromStdString(spec.value("title", id)));
    dialog->setModal(false);
    auto* layout = new QVBoxLayout(dialog);
    if (spec.contains("image")) {
        auto* preview = new QLabel(dialog);
        preview->setPixmap(QPixmap(QString::fromStdString(spec["image"].get<std::string>())).scaled(440, 220, Qt::KeepAspectRatio, Qt::SmoothTransformation));
        preview->setAlignment(Qt::AlignCenter);
        layout->addWidget(preview);
    }
    if (spec.contains("note")) {
        auto* note = new QLabel(QString::fromStdString(spec["note"].get<std::string>()), dialog);
        note->setWordWrap(true); note->setMaximumWidth(480); layout->addWidget(note);
    }
    auto* fields = new QWidget(dialog);
    auto* form = new QFormLayout(fields);
    auto* scroll = new QScrollArea(dialog);
    scroll->setWidget(fields); scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setMinimumSize(480, std::min(420, 40 + int(spec.value("fields", Json::array()).size()) * 34));
    layout->addWidget(scroll);
    std::map<std::string, std::function<std::string()>> values;
    for (const auto& f : spec.value("fields", Json::array())) {
        const auto key = f.at("key").get<std::string>();
        const auto value = f.value("value", std::string());
        QWidget* field = nullptr;
        if (f.contains("choices")) {
            auto* box = new QComboBox(dialog);
            for (const auto& c : f["choices"]) box->addItem(QString::fromStdString(c.get<std::string>()));
            box->setCurrentText(QString::fromStdString(value));
            field = box; values[key] = [box] { return box->currentText().toStdString(); };
        } else if (f.value("multiline", false)) {
            auto* edit = new QPlainTextEdit(QString::fromStdString(value), dialog);
            edit->setReadOnly(f.value("readonly", false));
            edit->setMinimumSize(300, 150);
            field = edit; values[key] = [edit] { return edit->toPlainText().toStdString(); };
        } else {
            auto* edit = new QLineEdit(QString::fromStdString(value), dialog);
            edit->setReadOnly(f.value("readonly", false));
            field = edit; values[key] = [edit] { return edit->text().toStdString(); };
        }
        field->setObjectName(prefix + QString::fromStdString(key));
        form->addRow(QString::fromStdString(f.value("label", key)), field);
    }
    auto* buttons = new QGridLayout;
    layout->addLayout(buttons);
    int buttonIndex = 0;
    for (const auto& b : spec.value("buttons", Json::array({{{"id", "ok"}, {"label", "OK"}}}))) {
        const auto action = b.at("id").get<std::string>();
        auto* button = new QPushButton(QString::fromStdString(b.value("label", action)), dialog);
        button->setObjectName(prefix + QString::fromStdString(action));
        buttons->addWidget(button, buttonIndex / 4, buttonIndex % 4);
        ++buttonIndex;
        QObject::connect(button, &QPushButton::clicked, dialog, [event, id, action, values] {
            Json data = {{"action", action}, {"values", Json::object()}};
            for (const auto& [key, read] : values) data["values"][key] = read();
            event(id, data.dump());
        });
    }
    auto* cancel = new QPushButton("Cancel", dialog);
    cancel->setObjectName(prefix + "cancel"); buttons->addWidget(cancel, buttonIndex / 4, buttonIndex % 4);
    QObject::connect(cancel, &QPushButton::clicked, dialog, &QDialog::reject);
    QObject::connect(dialog, &QDialog::rejected, dialog, [event, id] { event(id, R"({"action":"cancel","values":{}})"); });
    dialog->show();
}
}
