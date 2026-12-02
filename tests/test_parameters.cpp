#include "cc/doc/Parameters.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

using namespace cc::doc;
using Catch::Approx;

namespace {
Parameter P(std::string name, std::string expr, UnitKind unit = UnitKind::Length)
{
    Parameter p;
    p.name = std::move(name);
    p.expression = std::move(expr);
    p.unit = unit;
    return p;
}
} // namespace

TEST_CASE("parameters evaluate in dependency order")
{
    ParameterTable t;
    t.add(P("w", "40 mm"));
    t.add(P("h", "w / 2"));
    t.add(P("n", "4", UnitKind::Unitless));
    t.add(P("pitch", "w / n"));
    auto v = t.evaluate();
    CHECK(v["h"].value == Approx(20));
    CHECK(v["pitch"].value == Approx(10));

    t.setExpression("w", "60 mm");
    v = t.evaluate();
    CHECK(v["h"].value == Approx(30));
    CHECK(v["pitch"].value == Approx(15));
}

TEST_CASE("bad edits are refused and leave the table unchanged")
{
    ParameterTable t;
    t.add(P("a", "10 mm"));
    t.add(P("b", "a * 2"));
    CHECK_THROWS_AS(t.setExpression("a", "b + 1"), ParameterError);   // cycle a -> b -> a
    CHECK_THROWS_AS(t.setExpression("a", "a + 1"), ParameterError);   // self
    CHECK_THROWS_AS(t.add(P("a", "1")), ParameterError);              // duplicate
    CHECK_THROWS_AS(t.add(P("mm", "1")), ParameterError);             // reserved
    CHECK_THROWS_AS(t.add(P("c", "nope + 1")), ParameterError);       // unknown name
    CHECK_THROWS_AS(t.add(P("c", "2 +")), ParameterError);            // syntax
    CHECK_THROWS_AS(t.remove("a"), ParameterError);                   // used by b
    CHECK(t.find("a")->expression == "10 mm");
    CHECK(t.all().size() == 2);
}

TEST_CASE("unit mismatches are per-parameter errors that propagate")
{
    ParameterTable t;
    t.add(P("ang", "30 deg", UnitKind::Angle));
    t.add(P("bad", "ang"));            // an angle in a length parameter
    t.add(P("worse", "bad * 2"));
    t.add(P("fine", "5 mm"));
    auto v = t.evaluate();
    CHECK_FALSE(v["bad"].ok());
    CHECK_FALSE(v["worse"].ok());
    CHECK(v["fine"].ok());
    CHECK(v["ang"].ok());
}

TEST_CASE("rename rewrites every reference")
{
    ParameterTable t;
    t.add(P("w", "40 mm"));
    t.add(P("h", "w/2 + w"));
    t.rename("w", "width");
    CHECK(t.find("width"));
    CHECK_FALSE(t.find("w"));
    CHECK(t.find("h")->expression == "width/2 + width");
    CHECK(t.evaluate()["h"].value == Approx(60));
    CHECK_THROWS_AS(t.rename("h", "width"), ParameterError);
    CHECK_THROWS_AS(t.rename("h", "deg"), ParameterError);
}

TEST_CASE("model parameter names")
{
    ParameterTable t;
    CHECK(t.allocateModelName() == "d1");
    t.add(P("d2", "1"));   // a user parameter that happens to be named d2
    CHECK(t.allocateModelName() == "d3");
}
