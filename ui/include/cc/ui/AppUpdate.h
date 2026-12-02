#pragma once
#include <QObject>
#include <QJsonObject>
#include <QPointer>
#include <QTimer>
#include <functional>

class QDialog;
class QLabel;
class QProgressBar;
class QPushButton;
class QToolButton;
class QWidget;

namespace cc::ui {
// Git/build/install run in a separate process, including while Python's script thread is busy.
class AppUpdate : public QObject {
    Q_OBJECT
public:
    AppUpdate(QWidget* window, QToolButton* badge, std::function<QString()> restartGuard,
              std::function<bool()> closeWindow);
    void check(bool show = true);
    void show();
    QJsonObject state() const;
    // Resolve installation-local update storage; moving/copying an app gets its own location.
    static QString cacheRoot(const QString& executable, const QJsonObject& config, const QString& isolatedBase = {});
private:
    QJsonObject config() const;
    void start(const QString& operation);
    void poll();
    void refresh();
    void restart();
    bool busy() const;
    QWidget* m_window;
    QToolButton* m_badge;
    QPointer<QDialog> m_dialog;
    QLabel *m_message = nullptr, *m_version = nullptr;
    QProgressBar* m_progress = nullptr;
    QPushButton *m_download = nullptr, *m_restart = nullptr, *m_check = nullptr, *m_log = nullptr, *m_source = nullptr;
    QTimer m_poll, m_periodic;
    QString m_root, m_statusPath, m_cancel, m_notice;
    bool m_waitingRestart = false;
    QJsonObject m_state;
    std::function<QString()> m_restartGuard;
    std::function<bool()> m_closeWindow;
};
}
