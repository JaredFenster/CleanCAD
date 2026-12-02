#pragma once

// User and model parameters, as in Fusion's Change Parameters dialog.
//
// User parameters are named by the user ("w", "thickness"). Model parameters are created for
// every dimension a feature has (an extrude's distance, a fillet's radius) and named d1, d2,
// ... in creation order; their expression is whatever the user typed in the feature ("t + 2").
// Both kinds can be referenced by any expression.

#include "cc/doc/Expression.h"

#include <map>
#include <string>
#include <vector>

namespace cc::doc {

struct Parameter {
    std::string name;
    std::string expression;
    UnitKind unit = UnitKind::Length;
    std::string comment;
    bool user = true;            // false: a model parameter owned by a feature
    std::string owner;           // model parameters: id of the owning feature
    bool favorite = false;
};

struct ParameterValue {
    double value = 0;            // base units (mm / rad)
    std::string error;           // non-empty: this parameter can't be evaluated
    bool ok() const { return error.empty(); }
};

using ParameterValues = std::map<std::string, ParameterValue, std::less<>>;

class ParameterError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// A value type: copying is cheap enough to keep one per undo step.
class ParameterTable {
public:
    // All of these validate and throw ParameterError, leaving the table unchanged.
    void add(Parameter p);
    void setExpression(std::string_view name, std::string expression);
    void setComment(std::string_view name, std::string comment);
    void setFavorite(std::string_view name, bool favorite);
    void remove(std::string_view name);        // fails while other expressions use it
    void rename(std::string_view from, std::string_view to);   // rewrites every reference

    // Next free model parameter name (d1, d2, ...); reserves it.
    std::string allocateModelName();

    const Parameter* find(std::string_view name) const;
    bool contains(std::string_view name) const { return find(name) != nullptr; }
    const std::vector<Parameter>& all() const { return m_params; }   // creation order
    std::vector<std::string> usersOf(std::string_view name) const;  // parameters whose expression uses `name`

    // Evaluates everything in dependency order. Never throws: errors are per parameter
    // (and propagate to the parameters that depend on a broken one).
    ParameterValues evaluate() const;

    int modelCounter() const { return m_modelCounter; }
    void setModelCounter(int n) { m_modelCounter = n; }

private:
    void checkNoCycle(std::string_view changed, const Expression& expr) const;
    Parameter* findMutable(std::string_view name);

    std::vector<Parameter> m_params;
    int m_modelCounter = 0;
};

// Evaluates a free-standing expression (a sketch coordinate, a feature field) against values.
double evaluateExpression(std::string_view text, UnitKind kind, const ParameterTable& table,
                          const ParameterValues& values);

} // namespace cc::doc
