#pragma once

#include <QColor>
#include <QSettings>

namespace cc::ui::theme {

inline const char* const partColourKey = "ui/defaultPartColour";
extern const QColor cream;
QColor originPlaneColour();

// A personal viewport colour survives workspace changes. Preserve existing non-default
// body swatches, and let an explicit choice of Steel restore its original colour too.
inline QColor partColourOverride(const QString& body)
{
    const QString value = QSettings().value(partColourKey).toString();
    if (value == "theme")
        return {};
    const QColor custom(value);
    if (custom.isValid())
        return custom.toRgb();
    return body == "steel" ? cream : QColor{};
}

} // namespace cc::ui::theme
