#pragma once

// Preferences: tabs of settings that apply as they're changed (nothing to confirm). The Theme tab holds
// complete neutral workspace presets and a collapsed section for custom body and accent colours.
// A theme changes the whole app, not just its icons.

#include "cc/ui/Theme.h"

#include <QDialog>

#include <functional>
#include <map>

class QAbstractButton;
class QLabel;
class QTabWidget;

namespace cc::ui {

class PreferencesDialog : public QDialog {
    Q_OBJECT
public:
    using ApplyTheme = std::function<void(const theme::ThemeChoice&)>;
    PreferencesDialog(ApplyTheme applyTheme, QWidget* parent = nullptr);

    void showTab(const QString& tab);
    void themeChanged();   // from anywhere (a script, the Light / Dark menu): the swatches follow

    // Added by the window, as what it does isn't ours (Shortcuts, say).
    void addAction(const QString& label, const QString& about, std::function<void()> run);
    void addPage(QWidget* page, const QString& label);

signals:
    void interfaceChanged();

private:
    QWidget* buildTheme();
    QWidget* buildGeneral();
    QWidget* buildInterface();
    void choose(const theme::ThemeChoice& c);
    void markSwatches();

    ApplyTheme m_apply;
    QTabWidget* m_tabs = nullptr;
    QWidget* m_generalPage = nullptr;
    QLabel* m_summary = nullptr;
    QWidget* m_preview = nullptr;
    std::map<QString, QAbstractButton*> m_body, m_accent, m_usage, m_mode;
    std::map<int, QAbstractButton*> m_presets;
};

} // namespace cc::ui
