// The drawn icons (ui/src/Icons.cpp): every one draws something, no two tool icons are the same picture, and they stay
// apart at the sizes the toolbars use.

#include "cc/ui/Theme.h"

#include <catch2/catch_test_macros.hpp>

#include <QCryptographicHash>
#include <QGuiApplication>
#include <QHash>
#include <QImage>
#include <QPixmap>

namespace {

QGuiApplication& app()
{
    static int argc = 1;
    static char name[] = "cc_icon_tests";
    static char* argv[] = {name, nullptr};
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM"))
        qputenv("QT_QPA_PLATFORM", "offscreen");
    static QGuiApplication a(argc, argv);
    return a;
}

QImage render(const QString& name, int px)
{
    return cc::ui::theme::icon(name).pixmap(QSize(px, px), 1.0).toImage().convertToFormat(QImage::Format_ARGB32);
}

QByteArray hash(const QImage& img)
{
    return QCryptographicHash::hash(QByteArrayView(img.constBits(), img.sizeInBytes()), QCryptographicHash::Sha1);
}

} // namespace

TEST_CASE("every icon draws, and no two are the same picture", "[icons]")
{
    app();
    namespace th = cc::ui::theme;
    for (th::Mode mode : {th::Mode::Light, th::Mode::Dark}) {
        th::ThemeChoice c = th::currentTheme();
        c.mode = mode;
        th::setTheme(c);
        for (int px : {32, 24, 16}) {
            QHash<QByteArray, QString> seen;
            for (const QString& name : th::iconNames()) {
                const QImage img = render(name, px);
                int inked = 0;
                for (int y = 0; y < img.height(); ++y)
                    for (int x = 0; x < img.width(); ++x)
                        inked += qAlpha(img.pixel(x, y)) > 64;
                INFO(name.toStdString() << " at " << px << " px");
                CHECK(inked >= px / 2);   // something there, not a blank square
                const QByteArray h = hash(img);
                INFO("the same picture as " << seen.value(h).toStdString());
                CHECK_FALSE(seen.contains(h));
                seen.insert(h, name);
            }
        }
    }
}

TEST_CASE("context cursors keep the exact pick hotspot and cache at each display scale", "[icons]")
{
    app();
    namespace th = cc::ui::theme;
    for (qreal scale : {1.0, 1.5, 2.0}) {
        QHash<QByteArray, QString> seen;
        for (const QString& hint : {QString("face"), QString("edge"), QString("vertex"), QString("tool:fillet"), QString("orbit")}) {
            const auto cursor = th::cursor(hint, scale);
            CHECK(cursor.shape() == Qt::BitmapCursor);
            CHECK(cursor.hotSpot() == QPoint(2, 2));
            CHECK(cursor.pixmap().devicePixelRatio() == scale);
            CHECK(cursor.pixmap().cacheKey() == th::cursor(hint, scale).pixmap().cacheKey());
            const auto picture = hash(cursor.pixmap().toImage());
            CHECK_FALSE(seen.contains(picture));
            seen.insert(picture, hint);
        }
    }
    CHECK(th::cursor({}).shape() == Qt::ArrowCursor);
    CHECK(th::cursor("sketch").shape() == Qt::CrossCursor);
    CHECK(th::cursor("grabbing").shape() == Qt::ClosedHandCursor);
}
