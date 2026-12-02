#pragma once

// Fusion-style parameter expressions: "40 mm", "w/2 + 3 mm", "2 * pitch", "30 deg", "n".
//
// Values are carried in base units: millimetres for lengths, radians for angles. Every value
// has a dimension (powers of length and angle), so "10 mm + 5 deg" is an error and "w * h"
// is an area.
//
// Fusion's rule for plain numbers: a number written without a unit is "flexible". It takes the
// unit of what it is combined with ("d1 + 5" is d1 + 5 mm) and, if the whole expression is
// unitless, the unit of the field it is evaluated for ("5 * 2" in a length field is 10 mm,
// in an angle field 10 deg). A parameter's value is never flexible: a unitless count parameter
// used where a length is expected is an error.

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace cc::doc {

enum class UnitKind { Length, Angle, Unitless };

struct Dim {
    int8_t length = 0;
    int8_t angle = 0;
    bool operator==(const Dim&) const = default;
    bool dimensionless() const { return length == 0 && angle == 0; }
    static Dim of(UnitKind k);
};

struct Quantity {
    double value = 0;    // base units: mm, rad
    Dim dim;
    bool flexible = false;
};

class ExprError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// Looks up a parameter's value by name; nullopt = unknown name.
using NameLookup = std::function<std::optional<Quantity>(std::string_view)>;

class Expression {
public:
    Expression() = default;
    static Expression parse(std::string_view text);   // throws ExprError

    const std::string& text() const { return m_text; }
    // Parameter names referenced (functions, constants and units excluded).
    const std::set<std::string>& names() const { return m_names; }
    bool empty() const { return !m_root; }

    // mathematical=true: bare trigonometric arguments and inverse-trig results use radians.
    Quantity evaluate(const NameLookup& lookup, bool mathematical = false) const;
    // Evaluates for a field of the given kind, applying the flexible-number rule and checking
    // the dimension. Returns base units (mm / rad / plain).
    double evaluateAs(UnitKind kind, const NameLookup& lookup) const;

    // The same expression text with every reference to `from` renamed to `to`; spacing and
    // everything else is kept as written.
    std::string renamed(std::string_view from, std::string_view to) const;

    struct Node;

private:
    std::string m_text;
    std::shared_ptr<const Node> m_root;
    std::set<std::string> m_names;
    struct NameSpan {
        size_t pos, len;
    };
    std::vector<NameSpan> m_nameSpans;   // where each parameter reference sits in m_text
};

// Unit names ("mm", "in", "deg", ...) and their factor to base units, or nullopt.
std::optional<Quantity> unitFactor(std::string_view unit);
bool isReservedName(std::string_view name);     // units, functions, constants
bool isValidParameterName(std::string_view name);

// "12.5 mm", "30 deg", "4": a literal expression for a value in base units.
std::string formatValue(double baseValue, UnitKind kind, int maxDecimals = 6);
std::string_view unitKindName(UnitKind kind);   // "length" / "angle" / "unitless"
std::optional<UnitKind> unitKindFromName(std::string_view name);
std::string describeDim(Dim d);                 // "mm", "deg", "mm^2", "unitless"

} // namespace cc::doc
