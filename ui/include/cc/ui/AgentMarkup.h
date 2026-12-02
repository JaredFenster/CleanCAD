#pragma once
#include <QDialog>
#include <QImage>
#include <QThreadPool>
#include <nlohmann/json.hpp>
#include <functional>
#include "cc/render/Scene.h"
#include "cc/render/Camera.h"

class QLabel;
class QListWidget;
class QPushButton;
class QPlainTextEdit;

namespace cc::ui {
class MarkupCanvas;
// Local, durable communication, independent of document edits and agent reservations.
class AgentMarkupStore : public QObject {
    Q_OBJECT
public:
    explicit AgentMarkupStore(QObject* parent);
    ~AgentMarkupStore() override;
    nlohmann::json request(const nlohmann::json& request);
    nlohmann::json state() const;
    void submit(nlohmann::json entry, QImage image);
signals:
    void changed();
private:
    QString m_root, m_error;
    nlohmann::json m_entries = nlohmann::json::array();
    QThreadPool m_worker;
    bool m_busy = true, m_loaded = false;
    void load();
    void write(nlohmann::json entry, QImage image = {});
};

class AgentMarkupDialog : public QDialog {
    Q_OBJECT
public:
    AgentMarkupDialog(AgentMarkupStore* store, nlohmann::json context, QImage image,
                      std::vector<cc::render::SceneObject> objects, cc::render::Camera camera, QWidget* parent);
    nlohmann::json state() const;
private:
    AgentMarkupStore* m_store;
    nlohmann::json m_context;
    MarkupCanvas* m_canvas;
    QPlainTextEdit* m_message;
    QLabel* m_status;
    QListWidget* m_inbox;
    QPushButton* m_submit;
    QString m_submitted;
    void refresh();
    void submit();
};
} // namespace cc::ui
