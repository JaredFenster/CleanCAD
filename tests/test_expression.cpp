#include "cc/doc/Expression.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <map>

using namespace cc::doc;
using Catch::Approx;

namespace {

constexpr double kDeg = 3.14159265358979323846 / 180.0;

NameLookup env(std::map<std::string, Quantity> vars)
{
    return [vars = std::move(vars)](std::string_view n) -> std::optional<Quantity> {
        auto it = vars.find(std::string(n));
        if (it == vars.end()) return std::nullopt;
        return it->second;
    };
}

Quantity mm(double v) { return {v, {1, 0}, false}; }
Quantity deg(double v) { return {v * kDeg, {0, 1}, false}; }
Quantity num(double v) { return {v, {0, 0}, false}; }

double len(std::string_view s, const NameLookup& e = {}) { return Expression::parse(s).evaluateAs(UnitKind::Length, e); }
double ang(std::string_view s, const NameLookup& e = {}) { return Expression::parse(s).evaluateAs(UnitKind::Angle, e); }

} // namespace

TEST_CASE("units convert to mm and radians")
{
    CHECK(len("40 mm") == Approx(40));
    CHECK(len("4cm") == Approx(40));
    CHECK(len("1 in") == Approx(25.4));
    CHECK(len("0.5 m") == Approx(500));
    CHECK(len("1 ft + 1 in") == Approx(330.2));
    CHECK(ang("90 deg") == Approx(90 * kDeg));
    CHECK(ang("1 rad") == Approx(1.0));
    CHECK(len("2e1 mm") == Approx(20));
    CHECK(len(".5 mm") == Approx(0.5));
}

TEST_CASE("plain numbers take the field's unit (Fusion's rule)")
{
    CHECK(len("10") == Approx(10));                 // 10 mm in a length field
    CHECK(ang("30") == Approx(30 * kDeg));          // 30 deg in an angle field
    CHECK(len("5 * 2") == Approx(10));
    auto e = env({{"d1", mm(10)}, {"a", deg(30)}});
    CHECK(len("d1 + 5", e) == Approx(15));          // 5 adopts mm
    CHECK(ang("a + 15", e) == Approx(45 * kDeg));   // 15 adopts deg
    CHECK(len("d1 * 2", e) == Approx(20));
    CHECK(len("w / 2 + 3 mm", env({{"w", mm(40)}})) == Approx(23));
}

TEST_CASE("precedence and functions")
{
    CHECK(len("2 + 3 * 4") == Approx(14));
    CHECK(len("(2 + 3) * 4") == Approx(20));
    CHECK(len("-2^2") == Approx(-4));
    CHECK(len("2^3^2") == Approx(512));            // right-associative
    CHECK(len("10 mm * cos(60 deg)") == Approx(5));
    CHECK(len("10 mm * sin(30)") == Approx(5));     // plain number in a trig function = degrees
    CHECK(ang("atan(1)") == Approx(45 * kDeg));
    CHECK(len("sqrt(9 mm * 4 mm)") == Approx(6));
    CHECK(len("max(3 mm, 5 mm, 4 mm)") == Approx(5));
    CHECK(len("min(3, 5 mm)") == Approx(3));
    CHECK(len("abs(-3 mm)") == Approx(3));
    CHECK(len("2 * pi * 10 mm") == Approx(20 * 3.14159265358979));
    CHECK(Expression::parse("floor(2.7)").evaluateAs(UnitKind::Unitless, {}) == Approx(2));
}

TEST_CASE("unit errors are reported")
{
    auto e = env({{"n", num(4)}, {"w", mm(40)}, {"a", deg(10)}});
    CHECK_THROWS_AS(len("10 mm + 5 deg"), ExprError);
    CHECK_THROWS_AS(len("w * w", e), ExprError);         // area in a length field
    CHECK_THROWS_AS(len("n", e), ExprError);             // a count is not a length
    CHECK_THROWS_AS(ang("w", e), ExprError);
    CHECK_THROWS_AS(len("w mm", e), ExprError);          // unit on a value with units
    CHECK_THROWS_AS(len("1 / 0"), ExprError);
    CHECK(Expression::parse("n * w").evaluateAs(UnitKind::Length, e) == Approx(160));
    CHECK(Expression::parse("w * w").evaluate(e).dim == Dim{2, 0});
}

TEST_CASE("syntax errors and names")
{
    CHECK_THROWS_AS(Expression::parse(""), ExprError);
    CHECK_THROWS_AS(Expression::parse("2 +"), ExprError);
    CHECK_THROWS_AS(Expression::parse("(2"), ExprError);
    CHECK_THROWS_AS(Expression::parse("2 $ 3"), ExprError);
    CHECK_THROWS_AS(Expression::parse("foo(2)"), ExprError);
    CHECK_THROWS_AS(Expression::parse("mm"), ExprError);
    CHECK_THROWS_AS(Expression::parse("w h"), ExprError);
    CHECK_THROWS_AS(len("missing"), ExprError);

    const Expression e = Expression::parse("w/2 + max(h, t) * 3 mm - sin(a)");
    CHECK(e.names() == std::set<std::string>{"w", "h", "t", "a"});
}

TEST_CASE("renaming keeps the text as written")
{
    const Expression e = Expression::parse("w/2 + width*w - (w)");
    CHECK(e.renamed("w", "plate_w") == "plate_w/2 + width*plate_w - (plate_w)");
    CHECK(Expression::parse("d3 + 1").renamed("d3", "(12 mm)") == "(12 mm) + 1");
}

TEST_CASE("value formatting")
{
    CHECK(formatValue(12.5, UnitKind::Length) == "12.5 mm");
    CHECK(formatValue(40, UnitKind::Length) == "40 mm");
    CHECK(formatValue(30 * kDeg, UnitKind::Angle) == "30 deg");
    CHECK(formatValue(4, UnitKind::Unitless) == "4");
    CHECK(formatValue(-0.0000000001, UnitKind::Length) == "0 mm");
}

TEST_CASE("parameter names")
{
    CHECK(isValidParameterName("w"));
    CHECK(isValidParameterName("plate_width2"));
    CHECK_FALSE(isValidParameterName("2w"));
    CHECK_FALSE(isValidParameterName("mm"));
    CHECK_FALSE(isValidParameterName("in"));
    CHECK_FALSE(isValidParameterName("sin"));
    CHECK_FALSE(isValidParameterName("pi"));
    CHECK_FALSE(isValidParameterName("a-b"));
    CHECK_FALSE(isValidParameterName(""));
}
