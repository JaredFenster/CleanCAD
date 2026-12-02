#include "cc/doc/Expression.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <numbers>
#include <variant>

namespace cc::doc {

namespace {

constexpr double kPi = std::numbers::pi;
constexpr double kDegToRad = kPi / 180.0;

struct UnitDef {
    std::string_view name;
    double factor;   // to base units
    Dim dim;
};

constexpr std::array kUnits = {
    UnitDef{"mm", 1.0, {1, 0}},       UnitDef{"cm", 10.0, {1, 0}},   UnitDef{"m", 1000.0, {1, 0}},
    UnitDef{"um", 1e-3, {1, 0}},      UnitDef{"micron", 1e-3, {1, 0}}, UnitDef{"in", 25.4, {1, 0}},
    UnitDef{"inch", 25.4, {1, 0}},    UnitDef{"ft", 304.8, {1, 0}},  UnitDef{"foot", 304.8, {1, 0}},
    UnitDef{"deg", kDegToRad, {0, 1}}, UnitDef{"rad", 1.0, {0, 1}},
};

constexpr std::array<std::string_view, 15> kFunctions = {
    "sin", "cos", "tan", "asin", "acos", "atan", "atan2", "sqrt",
    "abs", "min", "max", "floor", "ceil", "round", "sign",
};

constexpr std::array<std::string_view, 2> kConstants = {"pi", "PI"};

bool isFunction(std::string_view s)
{
    return std::find(kFunctions.begin(), kFunctions.end(), s) != kFunctions.end();
}

bool isConstant(std::string_view s)
{
    return std::find(kConstants.begin(), kConstants.end(), s) != kConstants.end();
}

// Factor that turns a flexible number into a value of dimension `d` in Fusion's default units
// (mm for lengths, deg for angles).
double defaultFactor(Dim d)
{
    return std::pow(1.0, d.length) * std::pow(kDegToRad, d.angle);
}

// ---- Lexer -----------------------------------------------------------------------------

enum class Tok { Number, Ident, Plus, Minus, Star, Slash, Caret, LParen, RParen, Comma, End };

struct Token {
    Tok kind;
    size_t pos;
    size_t len;
    double number = 0;
};

std::vector<Token> lex(std::string_view s)
{
    std::vector<Token> out;
    size_t i = 0;
    while (i < s.size()) {
        const char c = s[i];
        if (std::isspace(static_cast<unsigned char>(c))) {
            ++i;
            continue;
        }
        if (std::isdigit(static_cast<unsigned char>(c)) || (c == '.' && i + 1 < s.size() && std::isdigit(static_cast<unsigned char>(s[i + 1])))) {
            size_t j = i;
            while (j < s.size() && std::isdigit(static_cast<unsigned char>(s[j]))) ++j;
            if (j < s.size() && s[j] == '.') {
                ++j;
                while (j < s.size() && std::isdigit(static_cast<unsigned char>(s[j]))) ++j;
            }
            // Exponent only if digits follow: "2e3" is a number, "2em" is not.
            if (j < s.size() && (s[j] == 'e' || s[j] == 'E')) {
                size_t k = j + 1;
                if (k < s.size() && (s[k] == '+' || s[k] == '-')) ++k;
                if (k < s.size() && std::isdigit(static_cast<unsigned char>(s[k]))) {
                    while (k < s.size() && std::isdigit(static_cast<unsigned char>(s[k]))) ++k;
                    j = k;
                }
            }
            double v = 0;
            const auto res = std::from_chars(s.data() + i, s.data() + j, v);
            if (res.ec != std::errc())
                throw ExprError("bad number '" + std::string(s.substr(i, j - i)) + "'");
            out.push_back({Tok::Number, i, j - i, v});
            i = j;
            continue;
        }
        if (std::isalpha(static_cast<unsigned char>(c)) || c == '_') {
            size_t j = i + 1;
            while (j < s.size() && (std::isalnum(static_cast<unsigned char>(s[j])) || s[j] == '_')) ++j;
            out.push_back({Tok::Ident, i, j - i});
            i = j;
            continue;
        }
        Tok k;
        switch (c) {
        case '+': k = Tok::Plus; break;
        case '-': k = Tok::Minus; break;
        case '*': k = Tok::Star; break;
        case '/': k = Tok::Slash; break;
        case '^': k = Tok::Caret; break;
        case '(': k = Tok::LParen; break;
        case ')': k = Tok::RParen; break;
        case ',': k = Tok::Comma; break;
        default: throw ExprError(std::string("unexpected character '") + c + "'");
        }
        out.push_back({k, i, 1});
        ++i;
    }
    out.push_back({Tok::End, s.size(), 0});
    return out;
}

} // namespace

// ---- AST -------------------------------------------------------------------------------

struct Expression::Node {
    enum class Kind { Number, Name, Unit, Neg, Add, Sub, Mul, Div, Pow, Call } kind;
    double number = 0;         // Number
    Quantity unit;             // Unit: factor
    std::string name;          // Name, Call
    std::vector<std::shared_ptr<const Node>> kids;
};

namespace {

using NodeP = std::shared_ptr<const Expression::Node>;
using Kind = Expression::Node::Kind;

NodeP make(Kind k, std::vector<NodeP> kids = {})
{
    auto n = std::make_shared<Expression::Node>();
    n->kind = k;
    n->kids = std::move(kids);
    return n;
}

class Parser {
public:
    Parser(std::string_view text, std::vector<Token> toks)
        : m_text(text), m_toks(std::move(toks)) {}

    NodeP parseAll()
    {
        if (peek().kind == Tok::End)
            throw ExprError("empty expression");
        NodeP n = parseAdd();
        if (peek().kind != Tok::End)
            throw ExprError("unexpected '" + tokText(peek()) + "'");
        return n;
    }

    std::set<std::string> names;
    std::vector<std::pair<size_t, size_t>> nameSpans;

private:
    const Token& peek() const { return m_toks[m_i]; }
    const Token& next() { return m_toks[m_i++]; }
    std::string tokText(const Token& t) const
    {
        return t.kind == Tok::End ? std::string("end of expression") : std::string(m_text.substr(t.pos, t.len));
    }
    void expect(Tok k, const char* what)
    {
        if (peek().kind != k)
            throw ExprError(std::string("expected ") + what + ", found '" + tokText(peek()) + "'");
        ++m_i;
    }

    NodeP parseAdd()
    {
        NodeP l = parseMul();
        while (peek().kind == Tok::Plus || peek().kind == Tok::Minus) {
            const Kind k = next().kind == Tok::Plus ? Kind::Add : Kind::Sub;
            l = make(k, {l, parseMul()});
        }
        return l;
    }

    NodeP parseMul()
    {
        NodeP l = parseUnary();
        while (peek().kind == Tok::Star || peek().kind == Tok::Slash) {
            const Kind k = next().kind == Tok::Star ? Kind::Mul : Kind::Div;
            l = make(k, {l, parseUnary()});
        }
        return l;
    }

    NodeP parseUnary()
    {
        if (peek().kind == Tok::Minus) {
            next();
            return make(Kind::Neg, {parseUnary()});
        }
        if (peek().kind == Tok::Plus) {
            next();
            return parseUnary();
        }
        return parsePow();
    }

    NodeP parsePow()
    {
        NodeP base = parsePostfix();
        if (peek().kind == Tok::Caret) {
            next();
            return make(Kind::Pow, {base, parseUnary()});   // right-associative, allows 2^-1
        }
        return base;
    }

    // primary [unit]
    NodeP parsePostfix()
    {
        NodeP p = parsePrimary();
        if (peek().kind == Tok::Ident) {
            const std::string id(m_text.substr(peek().pos, peek().len));
            if (auto u = unitFactor(id)) {
                next();
                auto n = std::make_shared<Expression::Node>();
                n->kind = Kind::Unit;
                n->unit = *u;
                n->name = id;
                n->kids = {p};
                return n;
            }
            throw ExprError("unexpected '" + id + "' (missing operator?)");
        }
        return p;
    }

    NodeP parsePrimary()
    {
        const Token t = next();
        switch (t.kind) {
        case Tok::Number: {
            auto n = std::make_shared<Expression::Node>();
            n->kind = Kind::Number;
            n->number = t.number;
            return n;
        }
        case Tok::LParen: {
            NodeP inner = parseAdd();
            expect(Tok::RParen, "')'");
            return inner;
        }
        case Tok::Ident: {
            const std::string id(m_text.substr(t.pos, t.len));
            if (peek().kind == Tok::LParen) {
                if (!isFunction(id))
                    throw ExprError("unknown function '" + id + "'");
                next();
                auto n = std::make_shared<Expression::Node>();
                n->kind = Kind::Call;
                n->name = id;
                if (peek().kind != Tok::RParen) {
                    n->kids.push_back(parseAdd());
                    while (peek().kind == Tok::Comma) {
                        next();
                        n->kids.push_back(parseAdd());
                    }
                }
                expect(Tok::RParen, "')'");
                return n;
            }
            if (isConstant(id)) {
                auto n = std::make_shared<Expression::Node>();
                n->kind = Kind::Number;
                n->number = kPi;
                return n;
            }
            if (isFunction(id))
                throw ExprError("function '" + id + "' needs arguments: " + id + "(...)");
            if (unitFactor(id))
                throw ExprError("unit '" + id + "' without a value");
            auto n = std::make_shared<Expression::Node>();
            n->kind = Kind::Name;
            n->name = id;
            names.insert(id);
            nameSpans.emplace_back(t.pos, t.len);
            return n;
        }
        default:
            throw ExprError("unexpected '" + tokText(t) + "'");
        }
    }

    std::string_view m_text;
    std::vector<Token> m_toks;
    size_t m_i = 0;
};

// ---- Evaluation ------------------------------------------------------------------------

Quantity adopt(Quantity q, Dim d)
{
    q.value *= defaultFactor(d);
    q.dim = d;
    q.flexible = false;
    return q;
}

// Brings a and b to the same dimension for + - min max atan2, applying the flexible rule.
void unify(Quantity& a, Quantity& b, const char* op)
{
    if (a.dim == b.dim)
        return;
    if (a.flexible && a.dim.dimensionless()) {
        a = adopt(a, b.dim);
        return;
    }
    if (b.flexible && b.dim.dimensionless()) {
        b = adopt(b, a.dim);
        return;
    }
    throw ExprError(std::string("units don't match: ") + describeDim(a.dim) + " " + op + " " + describeDim(b.dim));
}

Quantity eval(const Expression::Node& n, const NameLookup& lookup, bool mathematical);

Quantity evalCall(const Expression::Node& n, const NameLookup& lookup, bool mathematical)
{
    std::vector<Quantity> a;
    a.reserve(n.kids.size());
    for (const auto& k : n.kids)
        a.push_back(eval(*k, lookup, mathematical));
    const std::string& f = n.name;
    auto need = [&](size_t count) {
        if (a.size() != count)
            throw ExprError(f + "() takes " + std::to_string(count) + " argument" + (count == 1 ? "" : "s"));
    };
    auto angleArg = [&](const Quantity& q) {
        if (q.dim == Dim{0, 1})
            return q.value;
        if (q.dim.dimensionless())
            return q.value * (mathematical ? 1.0 : kDegToRad);   // plain numbers are degrees, as in Fusion's fields
        throw ExprError(f + "() needs an angle, got " + describeDim(q.dim));
    };
    auto unitlessArg = [&](const Quantity& q) {
        if (!q.dim.dimensionless())
            throw ExprError(f + "() needs a unitless value, got " + describeDim(q.dim));
        return q.value;
    };

    if (f == "sin" || f == "cos" || f == "tan") {
        need(1);
        const double r = angleArg(a[0]);
        return {f == "sin" ? std::sin(r) : f == "cos" ? std::cos(r) : std::tan(r), {}, false};
    }
    if (f == "asin" || f == "acos" || f == "atan") {
        need(1);
        const double x = unitlessArg(a[0]);
        if ((f == "asin" || f == "acos") && (x < -1.0 || x > 1.0))
            throw ExprError(f + "() argument must be between -1 and 1");
        return {f == "asin" ? std::asin(x) : f == "acos" ? std::acos(x) : std::atan(x), mathematical ? Dim{} : Dim{0, 1}, false};
    }
    if (f == "atan2") {
        need(2);
        unify(a[0], a[1], ",");
        return {std::atan2(a[0].value, a[1].value), mathematical ? Dim{} : Dim{0, 1}, false};
    }
    if (f == "sqrt") {
        need(1);
        if (a[0].dim.length % 2 || a[0].dim.angle % 2)
            throw ExprError("sqrt() of " + describeDim(a[0].dim) + " has no unit");
        if (a[0].value < 0)
            throw ExprError("sqrt() of a negative value");
        return {std::sqrt(a[0].value), {int8_t(a[0].dim.length / 2), int8_t(a[0].dim.angle / 2)}, a[0].flexible};
    }
    if (f == "abs" || f == "floor" || f == "ceil" || f == "round" || f == "sign") {
        need(1);
        Quantity q = a[0];
        if (f == "abs") q.value = std::abs(q.value);
        else if (f == "floor") q.value = std::floor(q.value);
        else if (f == "ceil") q.value = std::ceil(q.value);
        else if (f == "round") q.value = std::round(q.value);
        else { q.value = double((q.value > 0) - (q.value < 0)); q.dim = {}; }
        return q;
    }
    if (f == "min" || f == "max") {
        if (a.empty())
            throw ExprError(f + "() needs at least one argument");
        Quantity best = a[0];
        for (size_t i = 1; i < a.size(); ++i) {
            Quantity q = a[i];
            unify(best, q, ",");
            if (f == "min" ? q.value < best.value : q.value > best.value)
                best.value = q.value;
            best.flexible = best.flexible && q.flexible;
        }
        return best;
    }
    throw ExprError("unknown function '" + f + "'");
}

Quantity eval(const Expression::Node& n, const NameLookup& lookup, bool mathematical)
{
    switch (n.kind) {
    case Kind::Number:
        return {n.number, {}, true};
    case Kind::Name: {
        auto v = lookup ? lookup(n.name) : std::nullopt;
        if (!v)
            throw ExprError("unknown parameter '" + n.name + "'");
        Quantity q = *v;
        q.flexible = false;
        return q;
    }
    case Kind::Unit: {
        const Quantity q = eval(*n.kids[0], lookup, mathematical);
        if (!q.dim.dimensionless())
            throw ExprError("'" + n.name + "' applied to a value that already has units (" + describeDim(q.dim) + ")");
        return {q.value * n.unit.value, n.unit.dim, false};
    }
    case Kind::Neg: {
        Quantity q = eval(*n.kids[0], lookup, mathematical);
        q.value = -q.value;
        return q;
    }
    case Kind::Add:
    case Kind::Sub: {
        Quantity a = eval(*n.kids[0], lookup, mathematical);
        Quantity b = eval(*n.kids[1], lookup, mathematical);
        unify(a, b, n.kind == Kind::Add ? "+" : "-");
        return {n.kind == Kind::Add ? a.value + b.value : a.value - b.value, a.dim, a.flexible && b.flexible};
    }
    case Kind::Mul:
    case Kind::Div: {
        const Quantity a = eval(*n.kids[0], lookup, mathematical);
        const Quantity b = eval(*n.kids[1], lookup, mathematical);
        if (n.kind == Kind::Div && b.value == 0.0)
            throw ExprError("division by zero");
        const int sign = n.kind == Kind::Mul ? 1 : -1;
        return {n.kind == Kind::Mul ? a.value * b.value : a.value / b.value,
                {int8_t(a.dim.length + sign * b.dim.length), int8_t(a.dim.angle + sign * b.dim.angle)},
                a.flexible && b.flexible};
    }
    case Kind::Pow: {
        const Quantity a = eval(*n.kids[0], lookup, mathematical);
        const Quantity b = eval(*n.kids[1], lookup, mathematical);
        if (!b.dim.dimensionless())
            throw ExprError("an exponent can't have units (" + describeDim(b.dim) + ")");
        Dim d{};
        if (!a.dim.dimensionless()) {
            const double rounded = std::round(b.value);
            if (std::abs(b.value - rounded) > 1e-12 || std::abs(rounded) > 8)
                throw ExprError("a value with units can only be raised to a whole power");
            d = {int8_t(a.dim.length * int(rounded)), int8_t(a.dim.angle * int(rounded))};
        }
        const double v = std::pow(a.value, b.value);
        if (!std::isfinite(v))
            throw ExprError("power is not a finite number");
        return {v, d, a.flexible && b.flexible};
    }
    case Kind::Call:
        return evalCall(n, lookup, mathematical);
    }
    throw ExprError("bad expression node");
}

} // namespace

// ---- Public API ------------------------------------------------------------------------

Dim Dim::of(UnitKind k)
{
    switch (k) {
    case UnitKind::Length: return {1, 0};
    case UnitKind::Angle: return {0, 1};
    case UnitKind::Unitless: return {0, 0};
    }
    return {};
}

Expression Expression::parse(std::string_view text)
{
    Parser p(text, lex(text));
    Expression e;
    e.m_root = p.parseAll();
    e.m_text = std::string(text);
    e.m_names = std::move(p.names);
    for (auto [pos, len] : p.nameSpans)
        e.m_nameSpans.push_back({pos, len});
    return e;
}

Quantity Expression::evaluate(const NameLookup& lookup, bool mathematical) const
{
    if (!m_root)
        throw ExprError("empty expression");
    const Quantity q = eval(*m_root, lookup, mathematical);
    if (!std::isfinite(q.value))
        throw ExprError("result is not a finite number");
    return q;
}

double Expression::evaluateAs(UnitKind kind, const NameLookup& lookup) const
{
    const Quantity q = evaluate(lookup);
    const Dim target = Dim::of(kind);
    if (q.flexible && q.dim.dimensionless())
        return q.value * defaultFactor(target);
    if (q.dim != target)
        throw ExprError("expected " + std::string(unitKindName(kind)) + ", got " + describeDim(q.dim));
    return q.value;
}

std::string Expression::renamed(std::string_view from, std::string_view to) const
{
    std::string out;
    size_t last = 0;
    for (const NameSpan& s : m_nameSpans) {
        if (std::string_view(m_text).substr(s.pos, s.len) != from)
            continue;
        out.append(m_text, last, s.pos - last);
        out.append(to);
        last = s.pos + s.len;
    }
    out.append(m_text, last, std::string::npos);
    return out;
}

std::optional<Quantity> unitFactor(std::string_view unit)
{
    for (const UnitDef& u : kUnits)
        if (u.name == unit)
            return Quantity{u.factor, u.dim, false};
    return std::nullopt;
}

bool isReservedName(std::string_view name)
{
    return unitFactor(name).has_value() || isFunction(name) || isConstant(name);
}

bool isValidParameterName(std::string_view name)
{
    if (name.empty() || name.size() > 64)
        return false;
    if (!(std::isalpha(static_cast<unsigned char>(name[0])) || name[0] == '_'))
        return false;
    for (char c : name)
        if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '_'))
            return false;
    return !isReservedName(name);
}

std::string formatValue(double base, UnitKind kind, int maxDecimals)
{
    double v = base;
    if (kind == UnitKind::Angle)
        v = base / kDegToRad;
    if (std::abs(v) < 1e-12)
        v = 0;
    char buf[64];
    std::snprintf(buf, sizeof buf, "%.*f", maxDecimals, v);
    std::string s = buf;
    if (s.find('.') != std::string::npos) {
        while (!s.empty() && s.back() == '0') s.pop_back();
        if (!s.empty() && s.back() == '.') s.pop_back();
    }
    if (s == "-0")
        s = "0";
    switch (kind) {
    case UnitKind::Length: return s + " mm";
    case UnitKind::Angle: return s + " deg";
    case UnitKind::Unitless: return s;
    }
    return s;
}

std::string_view unitKindName(UnitKind kind)
{
    switch (kind) {
    case UnitKind::Length: return "length";
    case UnitKind::Angle: return "angle";
    case UnitKind::Unitless: return "unitless";
    }
    return "?";
}

std::optional<UnitKind> unitKindFromName(std::string_view name)
{
    if (name == "length" || name == "mm") return UnitKind::Length;
    if (name == "angle" || name == "deg") return UnitKind::Angle;
    if (name == "unitless" || name == "" || name == "none") return UnitKind::Unitless;
    return std::nullopt;
}

std::string describeDim(Dim d)
{
    if (d.dimensionless())
        return "unitless";
    std::string s;
    auto part = [&](const char* unit, int p) {
        if (p == 0) return;
        if (!s.empty()) s += "*";
        s += unit;
        if (p != 1) s += "^" + std::to_string(p);
    };
    part("mm", d.length);
    part("deg", d.angle);
    return s;
}

} // namespace cc::doc
