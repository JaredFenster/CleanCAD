#include "cc/ui/AppUpdate.h"
#include "cc/ui/Theme.h"
#include "BuildInfo.h"
#include <QApplication>
#include <QCheckBox>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDesktopServices>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QProcess>
#include <QProcessEnvironment>
#include <QProgressBar>
#include <QPushButton>
#include <QSaveFile>
#include <QSettings>
#include <QStandardPaths>
#include <QThreadPool>
#include <QToolButton>
#include <QUrl>
#include <QUuid>
#include <QVBoxLayout>
#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace cc::ui {
namespace {
QJsonObject read(const QString& path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly) || f.size() > 65536) return {};
    return QJsonDocument::fromJson(f.readAll()).object();
}
bool write(const QString& path, const QJsonObject& data)
{
    QSaveFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(QJsonDocument(data).toJson()) >= 0 && file.commit();
}
}

QString AppUpdate::cacheRoot(const QString& executable, const QJsonObject& config, const QString& isolatedBase)
{
    const auto installation = QFileInfo(executable).canonicalFilePath();
    const auto key = QCryptographicHash::hash(installation.toUtf8(), QCryptographicHash::Sha256).toHex().left(16);
    QString base = isolatedBase;
    if (base.isEmpty()) {
        const auto saved = read(QFileInfo(executable).dir().filePath(".cleancad-update-location.json"));
        const QString previous = QFileInfo(saved["executable"].toString()).canonicalFilePath();
        const QString root = QDir::fromNativeSeparators(saved["root"].toString());
#ifdef Q_OS_WIN
        const bool same = !previous.isEmpty() && previous.compare(installation, Qt::CaseInsensitive) == 0;
#else
        const bool same = !previous.isEmpty() && previous == installation;
#endif
        if (same && QDir::isAbsolutePath(root))
            return QDir::cleanPath(root);
        // Keep the compiler cache on the build volume, which may be much larger than the system/profile drive.
        const QString build = QFileInfo(config["build"].toString()).canonicalFilePath();
        base = build.isEmpty() ? QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)
                              : QFileInfo(build).dir().filePath(".cleancad-updates");
    }
    return QDir::cleanPath(QDir::fromNativeSeparators(base + "/updates/" + QString::fromLatin1(key)));
}

AppUpdate::AppUpdate(QWidget* window, QToolButton* badge, std::function<QString()> guard, std::function<bool()> close)
    : QObject(window), m_window(window), m_badge(badge), m_restartGuard(std::move(guard)), m_closeWindow(std::move(close))
{
    m_root = cacheRoot(QCoreApplication::applicationFilePath(), config(), qEnvironmentVariable("CLEANCAD_STATE_DIR"));
    QDir().mkpath(m_root);
    m_statusPath = QDir::cleanPath(QDir::fromNativeSeparators(read(m_root + "/active.json")["status"].toString()));
#ifdef Q_OS_WIN
    if (!m_statusPath.startsWith(m_root + "/", Qt::CaseInsensitive)) m_statusPath.clear();
#else
    if (!m_statusPath.startsWith(m_root + "/")) m_statusPath.clear();
#endif
    m_state = {{"state", "idle"}, {"message", tr("Check GitHub for a newer CleanCAD build.")}};
    m_badge->setObjectName("app:update");
    m_badge->setIcon(theme::icon("refresh"));
    m_badge->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    m_badge->setAutoRaise(true);
    connect(m_badge, &QToolButton::clicked, this, &AppUpdate::show);
    connect(&m_poll, &QTimer::timeout, this, &AppUpdate::poll);
    m_poll.start(500);
    connect(&m_periodic, &QTimer::timeout, this, [this] {
        if (QSettings().value("updates/automatic", true).toBool()) check(false);
    });
    m_periodic.start(6 * 60 * 60 * 1000);
    poll();
    refresh();
    // Tests never contact GitHub unless they explicitly ask to check.
    if (!qEnvironmentVariableIsSet("CLEANCAD_STATE_DIR"))
        QTimer::singleShot(15000, this, [this] {
            if (QSettings().value("updates/automatic", true).toBool()) check(false);
        });
}

QJsonObject AppUpdate::config() const
{
    auto result = read(QCoreApplication::applicationDirPath() + "/update-install.json");
    if (result.isEmpty())
        result = {{"source", CC_UPDATE_SOURCE}, {"build", CC_UPDATE_BUILD}, {"cmake", CC_UPDATE_CMAKE}};
    result["revision"] = CC_BUILD_REVISION;
    result["executable"] = QCoreApplication::applicationFilePath();
    return result;
}

bool AppUpdate::busy() const
{
    return QStringList{"checking", "downloading", "building", "verifying", "starting_restart", "restarting", "installing"}.contains(m_state["state"].toString());
}

QJsonObject AppUpdate::state() const
{
    auto state = m_state;
    state["current"] = CC_BUILD_REVISION;
    state["root"] = m_root;
    state["automatic"] = QSettings().value("updates/automatic", true).toBool();
    state["visible"] = m_badge->isVisible();
    return state;
}

void AppUpdate::check(bool visible)
{
    if (visible) show();
    if (!busy() && m_state["state"] != "ready") start("check");
}

void AppUpdate::start(const QString& operation)
{
    if (busy()) return;
    m_notice.clear();
    const QString job = QUuid::createUuid().toString(QUuid::WithoutBraces);
    m_statusPath = m_root + "/" + job + ".json";
    const QString requestPath = m_root + "/" + job + "-request.json";
    m_cancel = m_root + "/" + job + "-cancel";
    QJsonObject request{{"operation", operation}, {"root", m_root}, {"job", job}, {"status", m_statusPath},
                        {"config", config()}, {"revision", m_state["revision"]}, {"staged", m_state["staged"]},
                        {"installed_hash", m_state["installed_hash"]}, {"pid", QCoreApplication::applicationPid()}, {"cancel", m_cancel}};
    if (!write(requestPath, request)) {
        m_state = {{"state", "error"}, {"message", tr("Could not write the update request. Check free disk space and permissions.")}};
        refresh();
        return;
    }
    QString program = operation == "apply" ? m_state["staged"].toString() + "/" + QFileInfo(QCoreApplication::applicationFilePath()).fileName()
                                           : QCoreApplication::applicationFilePath();
    QStringList arguments{"--update-worker", requestPath};
    // An isolated UI test can drive the real controls without fetching/building GitHub or replacing its test executable.
    if (qEnvironmentVariableIsSet("CLEANCAD_STATE_DIR") && qEnvironmentVariableIsSet("CLEANCAD_TEST_MODALS")) {
        const auto test = QJsonDocument::fromJson(qgetenv("CLEANCAD_TEST_UPDATE_WORKER")).array();
        if (!test.isEmpty()) {
            program = test[0].toString();
            arguments.clear();
            for (int i = 1; i < test.size(); ++i) arguments << test[i].toString();
            arguments << requestPath;
        }
    }
    auto environment = QProcessEnvironment::systemEnvironment();
    for (const QString& key : environment.keys())
        if (key == QStringLiteral("PYTHONPATH") || key == QStringLiteral("PYTHONHOME") ||
            key == QStringLiteral("CLEANCAD_PACKAGE_DIR") || key.endsWith(QStringLiteral("_BOOT"))) environment.remove(key);
    m_state["state"] = operation == "check" ? "checking" : operation == "apply" ? "starting_restart" : "downloading";
    m_state["operation"] = operation;
    m_state["message"] = operation == "check" ? tr("Checking GitHub for updates…") : operation == "apply" ? tr("Restarting CleanCAD…") : tr("Downloading the update…");
    m_state["updated"] = QDateTime::currentMSecsSinceEpoch() / 1000.0;
    refresh();
    // Even process creation can take hundreds of milliseconds on Windows. Keep that off the window thread too.
    const QString log = m_root + "/" + job + "-worker.log", statusPath = m_statusPath;
    QThreadPool::globalInstance()->start([self = QPointer<AppUpdate>(this), program, arguments, environment, log, statusPath] {
        QProcess process;
#ifdef Q_OS_WIN
        process.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments* args) { args->flags |= CREATE_NO_WINDOW; });
#endif
        process.setProcessEnvironment(environment);
        process.setProgram(program);
        process.setArguments(arguments);
        process.setStandardOutputFile(log);
        process.setStandardErrorFile(log, QIODevice::Append);
        if (!process.startDetached())
            QMetaObject::invokeMethod(qApp, [self, statusPath] {
                if (!self || self->m_statusPath != statusPath) return;
                self->m_state["state"] = "error";
                self->m_state["message"] = tr("Could not start the background updater. Your current installation is unchanged.");
                write(statusPath, self->m_state);
                self->refresh();
            }, Qt::QueuedConnection);
    });
}

void AppUpdate::poll()
{
    if (!m_statusPath.isEmpty()) {
        const auto next = read(m_statusPath);
        if (!next.isEmpty()) m_state = next;
    }
    if (busy() && QDateTime::currentMSecsSinceEpoch() / 1000.0 - m_state["updated"].toDouble() > 180) {
        m_state["state"] = "error";
        m_state["message"] = tr("The background updater stopped responding. Check its log, then retry.");
    }
    if (m_waitingRestart && m_state["state"] == "restarting") {
        m_waitingRestart = false;
        const QString reason = m_restartGuard();
        if (!reason.isEmpty() || !m_closeWindow()) {
            QFile cancel(m_cancel);
            if (cancel.open(QIODevice::WriteOnly)) cancel.write("cancel");
            m_notice = reason.isEmpty() ? tr("Finish the current activity before restarting.") : reason;
        }
    }
    refresh();
}

void AppUpdate::refresh()
{
    const QString state = m_state["state"].toString();
    m_badge->setVisible(state == "available" || state == "pending" || state == "ready" || (busy() && state != "checking") ||
                       (state == "error" && !m_state["operation"].toString().isEmpty() && m_state["operation"] != "check"));
    m_badge->setText(state == "ready" ? tr("Restart to update") : state == "available" ? tr("Update available") :
                     state == "error" ? tr("Update failed") : state == "pending" ? tr("Update being tested") : tr("Preparing update…"));
    m_badge->setToolTip(m_state["message"].toString());
    if (!m_dialog) return;
    m_message->setText(m_notice.isEmpty() ? m_state["message"].toString() : m_notice);
    m_version->setText(tr("Installed build: %1%2").arg(QString(CC_BUILD_REVISION).left(10), m_state["revision"].toString().isEmpty() ? QString() :
                         tr("\nGitHub build: %1").arg(m_state["revision"].toString().left(10))));
    m_progress->setVisible(busy());
    m_download->setVisible(state == "available" || (state == "error" && !m_state["revision"].toString().isEmpty()));
    m_download->setEnabled(!busy());
    m_source->setVisible(!config()["portable"].toBool() && (state == "pending" || state == "error") &&
                         !m_state["revision"].toString().isEmpty());
    m_source->setEnabled(!busy());
    m_restart->setVisible(state == "ready");
    m_check->setEnabled(!busy() && state != "ready");
    m_log->setVisible(!m_state["log"].toString().isEmpty());
}

void AppUpdate::show()
{
    if (m_dialog) { m_dialog->show(); m_dialog->raise(); return; }
    m_dialog = new QDialog(m_window, Qt::Tool);
    m_dialog->setObjectName("updater:dialog");
    m_dialog->setWindowTitle(tr("CleanCAD Updates"));
    m_dialog->setAttribute(Qt::WA_DeleteOnClose);
    m_dialog->setMinimumWidth(440);
    auto* layout = new QVBoxLayout(m_dialog);
    m_version = new QLabel(m_dialog);
    m_version->setObjectName("updater:version");
    layout->addWidget(m_version);
    m_message = new QLabel(m_dialog);
    m_message->setObjectName("updater:message");
    m_message->setWordWrap(true);
    layout->addWidget(m_message);
    auto* details = new QLabel(tr("Downloads include the tested application and its runtime dependencies. "
                                 "Your open documents are recovered after restart. "
                                 "Private GitHub access uses your existing Git credentials."), m_dialog);
    details->setWordWrap(true);
    layout->addWidget(details);
    m_progress = new QProgressBar(m_dialog);
    m_progress->setObjectName("updater:progress");
    m_progress->setRange(0, 0);
    layout->addWidget(m_progress);
    auto* automatic = new QCheckBox(tr("Automatically check for updates"), m_dialog);
    automatic->setObjectName("updater:automatic");
    automatic->setChecked(QSettings().value("updates/automatic", true).toBool());
    connect(automatic, &QCheckBox::toggled, this, [](bool on) { QSettings().setValue("updates/automatic", on); });
    layout->addWidget(automatic);
    auto* buttons = new QHBoxLayout;
    m_check = new QPushButton(tr("Check again"), m_dialog);
    m_check->setObjectName("updater:check");
    connect(m_check, &QPushButton::clicked, this, [this] { check(); });
    buttons->addWidget(m_check);
    m_log = new QPushButton(tr("View log"), m_dialog);
    m_log->setObjectName("updater:log");
    connect(m_log, &QPushButton::clicked, this, [this] { QDesktopServices::openUrl(QUrl::fromLocalFile(m_state["log"].toString())); });
    buttons->addWidget(m_log);
    buttons->addStretch();
    m_source = new QPushButton(tr("Build from source…"), m_dialog);
    m_source->setObjectName("updater:source");
    m_source->setToolTip(tr("Developer fallback: compiles with two jobs using this installation's existing toolchain. This can take much longer."));
    connect(m_source, &QPushButton::clicked, this, [this] { start("prepare_source"); });
    buttons->addWidget(m_source);
    m_download = new QPushButton(tr("Download update"), m_dialog);
    m_download->setObjectName("updater:download");
    connect(m_download, &QPushButton::clicked, this, [this] { start("prepare"); });
    buttons->addWidget(m_download);
    m_restart = new QPushButton(tr("Restart CleanCAD"), m_dialog);
    m_restart->setObjectName("updater:restart");
    connect(m_restart, &QPushButton::clicked, this, &AppUpdate::restart);
    buttons->addWidget(m_restart);
    layout->addLayout(buttons);
    refresh();
    m_dialog->show();
}

void AppUpdate::restart()
{
    if (m_state["state"] != "ready") return;
    const QString reason = m_restartGuard();
    if (!reason.isEmpty()) { m_notice = reason; refresh(); return; }
    start("apply");
    // Wait for the staged worker to verify its package and acknowledge readiness before closing the window.
    m_waitingRestart = m_state["state"] == "starting_restart";
}
}
