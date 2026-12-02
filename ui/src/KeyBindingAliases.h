#pragma once

#include <QString>

namespace cc::ui {
// Older catalogs declared these document-wide commands as selection-specific menu actions. Keep their saved IDs
// working, including Revert's two display names, without requiring that menu or a selected browser/timeline row.
inline QString positionMenuCommand(const QString& id)
{
    if (!id.startsWith("menu/browser/") && !id.startsWith("menu/timeline/") && !id.startsWith("menu/view/"))
        return {};
    const QString name = id.section('/', 2);
    if (name == "capture_position") return QStringLiteral("capture_position");
    if (name == "revert" || name == "revert_position") return QStringLiteral("revert_position");
    return {};
}
}
