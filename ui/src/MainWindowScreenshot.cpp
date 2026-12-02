#include "cc/ui/MainWindow.h"
#include "cc/render/Viewport.h"
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileInfo>
#include <QFormLayout>
#include <QLabel>
#include <QPainter>
#include <QPushButton>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSettings>
#include <QStandardPaths>
#include <QThreadPool>
#include <QTimer>
#include <QVBoxLayout>
#include <algorithm>
#include <memory>
#include <stdexcept>

namespace cc::ui {
namespace {
class ScreenshotPreview : public QWidget {
public:
    explicit ScreenshotPreview(QWidget* parent) : QWidget(parent) {
        setMinimumSize(360, 220);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    }
    QImage image;
protected:
    void paintEvent(QPaintEvent*) override {
        QPainter painter(this);
        painter.fillRect(rect(), palette().window());
        if (image.isNull()) return;
        const QSize fit = image.size().scaled(size(), Qt::KeepAspectRatio);
        const QRect area(QPoint((width() - fit.width()) / 2, (height() - fit.height()) / 2), fit);
        painter.setRenderHint(QPainter::SmoothPixmapTransform);
        painter.drawImage(area, image);
    }
};
}

void MainWindow::showScreenshot()
{
    if (auto* existing = findChild<QDialog*>("screenshot:dialog")) {
        existing->raise();
        existing->activateWindow();
        return;
    }
    const auto source = m_doc;
    const QString name = source ? QString::fromStdString(source->definition()->name) : tr("View");
    auto* dialog = new QDialog(this, Qt::Tool);
    dialog->setObjectName("screenshot:dialog");
    dialog->setProperty("keybindScope", "dialog/screenshot");
    dialog->setProperty("keybindTitle", tr("Screenshot"));
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(tr("Screenshot - %1").arg(name));
    dialog->resize(720, 600);
    auto* layout = new QVBoxLayout(dialog);
    auto* hint = new QLabel(tr("Capture the model view. Adjust the view, then Refresh preview. Save or copy the image shown below."), dialog);
    hint->setWordWrap(true);
    layout->addWidget(hint);
    auto* form = new QFormLayout;
    layout->addLayout(form);
    auto* background = new QComboBox(dialog);
    background->setObjectName("screenshot:background");
    background->addItem(tr("Pure white"), "white");
    background->addItem(tr("Pure black"), "black");
    background->addItem(tr("Current background"), "current");
    background->setToolTip(tr("White is RGB 255, 255, 255; black is RGB 0, 0, 0. Applies only to this image."));
    QSettings settings;
    background->setCurrentIndex(std::max(0, background->findData(settings.value("screenshot/background", "white"))));
    form->addRow(tr("Background"), background);
    auto* views = new QComboBox(dialog);
    views->setObjectName("screenshot:views");
    views->addItem(tr("Active view"), "active");
    views->addItem(tr("All views"), "all");
    views->setCurrentIndex(settings.value("screenshot/allViews", false).toBool() ? 1 : 0);
    views->setToolTip(tr("All views includes the four-view layout when Multiple Views is enabled."));
    form->addRow(tr("Capture"), views);
    auto* grid = new QCheckBox(tr("Include visible grid"), dialog);
    grid->setObjectName("screenshot:grid");
    grid->setChecked(settings.value("screenshot/grid", false).toBool());
    grid->setToolTip(tr("Include the ground or sketch grid if it is visible in the workspace."));
    form->addRow(grid);
    auto* preview = new ScreenshotPreview(dialog);
    preview->setObjectName("screenshot:preview");
    layout->addWidget(preview, 1);
    auto* status = new QLabel(dialog);
    status->setObjectName("screenshot:status");
    status->setWordWrap(true);
    layout->addWidget(status);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, dialog);
    auto* refresh = buttons->addButton(tr("Refresh preview"), QDialogButtonBox::ActionRole);
    refresh->setObjectName("screenshot:refresh");
    auto* copy = buttons->addButton(tr("Copy Image"), QDialogButtonBox::ActionRole);
    copy->setObjectName("screenshot:copy");
    auto* save = buttons->addButton(tr("Save PNG..."), QDialogButtonBox::ActionRole);
    save->setObjectName("screenshot:save");
    save->setDefault(true);
    buttons->button(QDialogButtonBox::Close)->setObjectName("screenshot:close");
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);

    auto busy = std::make_shared<bool>(false);
    auto enable = [=](bool enabled) {
        background->setEnabled(enabled);
        views->setEnabled(enabled);
        grid->setEnabled(enabled);
        refresh->setEnabled(enabled);
        copy->setEnabled(enabled && !preview->image.isNull());
        save->setEnabled(enabled && !preview->image.isNull());
    };
    auto capture = [=, this] {
        if (*busy) return;
        *busy = true;
        enable(false);
        preview->image = {};
        try {
            if (m_doc != source)
                throw std::runtime_error("The active document changed. Close and reopen Screenshot for that document.");
            cc::render::ViewWindow::CaptureOptions options;
            const QString key = background->currentData().toString();
            if (key == "white") options.background = Qt::white;
            else if (key == "black") options.background = Qt::black;
            options.includeGrid = grid->isChecked();
            options.includeHud = false;
            m_viewport->view()->finishFlight();
            preview->image = m_viewport->grabFramebuffer(options, views->currentData() == "active");
            // Copy and save the same physical pixels regardless of the display's DPI.
            preview->image.setDevicePixelRatio(1);
            if (preview->image.isNull())
                throw std::runtime_error("Could not capture the view. Make sure the model window is visible, then refresh.");
            QSettings prefs;
            prefs.setValue("screenshot/background", key);
            prefs.setValue("screenshot/allViews", views->currentData() == "all");
            prefs.setValue("screenshot/grid", grid->isChecked());
            status->setText(tr("%1 x %2 pixels").arg(preview->image.width()).arg(preview->image.height()));
        } catch (const std::exception& error) {
            status->setText(QString::fromUtf8(error.what()));
        }
        preview->update();
        *busy = false;
        enable(true);
    };
    connect(background, &QComboBox::currentIndexChanged, dialog, capture);
    connect(views, &QComboBox::currentIndexChanged, dialog, capture);
    connect(grid, &QCheckBox::toggled, dialog, capture);
    connect(refresh, &QPushButton::clicked, dialog, capture);
    connect(copy, &QPushButton::clicked, dialog, [=] {
        if (preview->image.isNull() || *busy) return;
        QApplication::clipboard()->setImage(preview->image);
        status->setText(tr("Copied image (%1 x %2 pixels).").arg(preview->image.width()).arg(preview->image.height()));
    });
    connect(save, &QPushButton::clicked, dialog, [=, this] {
        if (preview->image.isNull() || *busy) return;
        QSettings prefs;
        const QString folder = prefs.value("screenshot/folder", QStandardPaths::writableLocation(QStandardPaths::PicturesLocation)).toString();
        QString filename = name;
        filename.replace(QRegularExpression("[<>:\"/\\\\|?*\\x00-\\x1f]"), "_");
        QString path = askFile(true, tr("Save Screenshot"), tr("PNG image (*.png)"), QDir(folder).filePath(filename + ".png"));
        if (path.isEmpty()) return;
        if (QFileInfo(path).suffix().isEmpty()) path += ".png";
        // QSaveFile makes a failed encode/write leave an existing destination intact.
        // PNG encoding and disk I/O run off the UI thread, with just one save per dialog.
        *busy = true;
        enable(false);
        status->setText(tr("Saving image..."));
        const QImage image = preview->image;
        const QPointer<QDialog> guard(dialog);
        QThreadPool::globalInstance()->start([=] {
            QSaveFile file(path);
            const bool ok = file.open(QIODevice::WriteOnly) && image.save(&file, "PNG") && file.commit();
            const QString error = file.errorString();
            QMetaObject::invokeMethod(QCoreApplication::instance(), [=] {
                if (!guard) return;
                *busy = false;
                enable(true);
                status->setText(ok ? tr("Saved %1").arg(QDir::toNativeSeparators(path)) : tr("Could not save image: %1").arg(error));
                if (ok) QSettings().setValue("screenshot/folder", QFileInfo(path).absolutePath());
            }, Qt::QueuedConnection);
        });
    });
    enable(false);
    dialog->show();
    QTimer::singleShot(0, dialog, capture);
}
} // namespace cc::ui
