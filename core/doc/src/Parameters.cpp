#include "cc/doc/Parameters.h"

#include <algorithm>
#include <functional>
#include <set>
#include <utility>

namespace cc::doc {

namespace {

Expression parseOrThrow(std::string_view name, std::string_view text)
{
    try {
        return Expression::parse(text);
    } catch (const ExprError& e) {
        throw ParameterError("'" + std::string(name) + "': " + e.what());
    }
}

NameLookup lookupIn(const ParameterTable& table, const ParameterValues& values)
{
    return [&table, &values](std::string_view n) -> std::optional<Quantity> {
        const Parameter* p = table.find(n);
        if (!p)
            return std::nullopt;
        auto it = values.find(n);
        if (it == values.end())
            return std::nullopt;
        if (!it->second.ok())
            throw ExprError("'" + std::string(n) + "' has an error");
        return Quantity{it->second.value, Dim::of(p->unit), false};
    };
}

} // namespace

const Parameter* ParameterTable::find(std::string_view name) const
{
    for (const Parameter& p : m_params)
        if (p.name == name)
            return &p;
    return nullptr;
}

Parameter* ParameterTable::findMutable(std::string_view name)
{
    return const_cast<Parameter*>(std::as_const(*this).find(name));
}

std::vector<std::string> ParameterTable::usersOf(std::string_view name) const
{
    std::vector<std::string> out;
    for (const Parameter& p : m_params) {
        try {
            if (Expression::parse(p.expression).names().count(std::string(name)))
                out.push_back(p.name);
        } catch (const ExprError&) {
        }
    }
    return out;
}

void ParameterTable::checkNoCycle(std::string_view changed, const Expression& expr) const
{
    // Depth-first from the new expression's references; reaching `changed` is a cycle.
    std::set<std::string, std::less<>> seen;
    std::vector<std::string> path;
    std::function<void(const std::string&)> visit = [&](const std::string& n) {
        if (n == changed) {
            std::string chain(changed);
            for (const auto& s : path) chain += " -> " + s;
            chain += " -> " + std::string(changed);
            throw ParameterError("circular reference: " + chain);
        }
        if (!seen.insert(n).second)
            return;
        const Parameter* p = find(n);
        if (!p)
            return;
        path.push_back(n);
        try {
            const Expression e = Expression::parse(p->expression);   // keep it alive for the loop
            for (const auto& m : e.names())
                visit(m);
        } catch (const ExprError&) {
        }
        path.pop_back();
    };
    for (const auto& n : expr.names())
        visit(n);
}

void ParameterTable::add(Parameter p)
{
    if (!isValidParameterName(p.name))
        throw ParameterError("'" + p.name + "' is not a valid parameter name" +
                             (isReservedName(p.name) ? " (it is a unit, function or constant)" : ""));
    if (contains(p.name))
        throw ParameterError("a parameter named '" + p.name + "' already exists");
    const Expression e = parseOrThrow(p.name, p.expression);
    for (const auto& n : e.names())
        if (n != p.name && !contains(n))
            throw ParameterError("'" + p.name + "': unknown parameter '" + n + "'");
    checkNoCycle(p.name, e);
    m_params.push_back(std::move(p));
}

void ParameterTable::setExpression(std::string_view name, std::string expression)
{
    Parameter* p = findMutable(name);
    if (!p)
        throw ParameterError("no parameter named '" + std::string(name) + "'");
    const Expression e = parseOrThrow(name, expression);
    for (const auto& n : e.names())
        if (!contains(n))
            throw ParameterError("'" + std::string(name) + "': unknown parameter '" + n + "'");
    checkNoCycle(name, e);
    p->expression = std::move(expression);
}

void ParameterTable::setComment(std::string_view name, std::string comment)
{
    Parameter* p = findMutable(name);
    if (!p)
        throw ParameterError("no parameter named '" + std::string(name) + "'");
    p->comment = std::move(comment);
}

void ParameterTable::setFavorite(std::string_view name, bool favorite)
{
    Parameter* p = findMutable(name);
    if (!p)
        throw ParameterError("no parameter named '" + std::string(name) + "'");
    p->favorite = favorite;
}

void ParameterTable::remove(std::string_view name)
{
    auto it = std::find_if(m_params.begin(), m_params.end(), [&](const Parameter& p) { return p.name == name; });
    if (it == m_params.end())
        throw ParameterError("no parameter named '" + std::string(name) + "'");
    const auto users = usersOf(name);
    if (!users.empty()) {
        std::string list;
        for (const auto& u : users) list += (list.empty() ? "" : ", ") + u;
        throw ParameterError("'" + std::string(name) + "' is used by " + list);
    }
    m_params.erase(it);
}

void ParameterTable::rename(std::string_view from, std::string_view to)
{
    Parameter* p = findMutable(from);
    if (!p)
        throw ParameterError("no parameter named '" + std::string(from) + "'");
    if (from == to)
        return;
    if (!isValidParameterName(to))
        throw ParameterError("'" + std::string(to) + "' is not a valid parameter name");
    if (contains(to))
        throw ParameterError("a parameter named '" + std::string(to) + "' already exists");
    // Rewrite references first (on a copy, so a failure leaves the table as it was).
    std::vector<Parameter> next = m_params;
    for (Parameter& q : next) {
        try {
            q.expression = Expression::parse(q.expression).renamed(from, to);
        } catch (const ExprError&) {
        }
        if (q.name == from)
            q.name = std::string(to);
    }
    m_params = std::move(next);
}

std::string ParameterTable::allocateModelName()
{
    std::string name;
    do {
        name = "d" + std::to_string(++m_modelCounter);
    } while (contains(name));
    return name;
}

ParameterValues ParameterTable::evaluate() const
{
    ParameterValues values;
    std::map<std::string, Expression, std::less<>> parsed;
    for (const Parameter& p : m_params) {
        try {
            parsed.emplace(p.name, Expression::parse(p.expression));
        } catch (const ExprError& e) {
            values[p.name].error = e.what();
        }
    }

    // Depth-first evaluation with memoisation; cycles are prevented on edit but guarded here.
    std::set<std::string, std::less<>> inProgress;
    std::function<void(const std::string&)> eval = [&](const std::string& name) {
        if (values.count(name))
            return;
        auto pe = parsed.find(name);
        if (pe == parsed.end())
            return;
        if (!inProgress.insert(name).second) {
            values[name].error = "circular reference";
            return;
        }
        for (const auto& dep : pe->second.names())
            eval(dep);
        ParameterValue v;
        try {
            v.value = pe->second.evaluateAs(find(name)->unit, lookupIn(*this, values));
        } catch (const ExprError& e) {
            v.error = e.what();
        }
        values[name] = v;
        inProgress.erase(name);
    };
    for (const Parameter& p : m_params)
        eval(p.name);
    return values;
}

double evaluateExpression(std::string_view text, UnitKind kind, const ParameterTable& table,
                          const ParameterValues& values)
{
    return Expression::parse(text).evaluateAs(kind, lookupIn(table, values));
}

} // namespace cc::doc
