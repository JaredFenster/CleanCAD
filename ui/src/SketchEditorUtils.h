#pragma once
#include <QRegularExpression>
#include <QString>
namespace cc::ui::sketchdetail {
inline constexpr double kPi = 3.14159265358979323846;
inline constexpr double kDrawDragPx = 24;
// A plain number gets the unit; anything else (an expression) is left as typed.
inline QString withUnit(const QString& t, const char* unit)
{
    static const QRegularExpression plain(QStringLiteral("^\\s*[-+]?(\\d+\\.?\\d*|\\.\\d+)\\s*$"));
    return plain.match(t).hasMatch() ? t.trimmed() + " " + unit : t.trimmed();
}

}
