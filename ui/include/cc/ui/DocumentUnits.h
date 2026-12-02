#pragma once

#include "cc/doc/Definition.h"
#include <QRegularExpression>
#include <QString>
#include <cmath>

namespace cc::ui::units {

// Presentation and bare UI input units. Geometry, stored expressions and Python numeric values stay in millimetres.
inline QString length(const cc::doc::Definition& definition)
{
    const auto it = definition.extras.find("display_units");
    const QString value = it != definition.extras.end() && it->is_string() ? QString::fromStdString(it->get<std::string>()) : QString();
    return value == "cm" || value == "m" || value == "in" || value == "ft" ? value : QStringLiteral("mm");
}

inline double factor(const QString& unit)
{
    if (unit == "cm") return 10;
    if (unit == "m") return 1000;
    if (unit == "in") return 25.4;
    if (unit == "ft") return 304.8;
    return 1;
}

inline QString suffix(const QString& unit, int power)
{
    return unit + (power == 2 ? QStringLiteral("\u00b2") : power == 3 ? QStringLiteral("\u00b3") : QString());
}

inline QString format(double mm, const QString& unit, int power = 1, int precision = 3, bool symbol = true)
{
    QString value = QString::number(mm / std::pow(factor(unit), power), 'f', precision);
    if (value.startsWith('-') && value.toDouble() == 0)
        value.remove(0, 1);
    return symbol ? value + ' ' + suffix(unit, power) : value;
}

inline QString input(const QString& text, const char* kind, const cc::doc::Definition& definition)
{
    const QString unit = QString::fromLatin1(kind) == "mm" ? length(definition) : QString::fromLatin1(kind);
    const QString value = text.trimmed();
    if (unit.isEmpty())
        return value;
    static const QRegularExpression number(QStringLiteral("^[+-]?(?:\\d+(?:\\.\\d*)?|\\.\\d+)(?:[eE][+-]?\\d+)?$"));
    if (number.match(value).hasMatch())
        return value + ' ' + unit;
    // Numeric arithmetic (e.g. 1/2) has the same default unit. Parameter expressions keep their dimensional semantics.
    static const QRegularExpression arithmetic(QStringLiteral("^(?=.*[0-9])[0-9.eE+*/()\\s-]+$"));
    if (!value.isEmpty() && arithmetic.match(value).hasMatch())
        return '(' + value + ") * 1 " + unit;
    return value;
}

} // namespace cc::ui::units
