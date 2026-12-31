#pragma once

#include <QString>
#include <functional>

namespace cc::doc { class Document; }

namespace cc::ui {
class MainWindow;
void rememberGitPreview(cc::doc::Document& doc);
struct GitPanelHost {
    std::function<void(const QString&)> open;
    std::function<bool(const QString&, const QString&)> confirm;
    std::function<bool(const QString&, const QString&, QString&)> ask;
    std::function<void()> copy;
};
void showGitPanel(MainWindow* window, GitPanelHost host, const QString& folder = {});
}
