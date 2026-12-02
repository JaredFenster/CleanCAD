#include "cc/sketch/Sketch.h"
#include <algorithm>
#include <cmath>
#include <functional>
#include <stdexcept>

namespace cc::sketch {
namespace {
constexpr double pi = 3.14159265358979323846;
// Eight-point Gaussian quadrature, subdivided until the two estimates agree.
double integral(const std::function<double(double)>& f, double a, double b)
{
    constexpr double x[] = {0.1834346424956498, 0.5255324099163290, 0.7966664774136267, 0.9602898564975363};
    constexpr double w[] = {0.3626837833783620, 0.3137066458778873, 0.2223810344533745, 0.1012285362903763};
    double result = 0, mid = (a + b) / 2, half = (b - a) / 2;
    for (int i = 0; i < 4; ++i)
        result += w[i] * (f(mid - half * x[i]) + f(mid + half * x[i]));
    return half * result;
}
double adaptive(const std::function<double(double)>& f, double a, double b, double whole, int depth = 0)
{
    double m = (a + b) / 2, left = integral(f, a, m), right = integral(f, m, b);
    if (depth >= 12 || std::abs(left + right - whole) < 1e-10 * (1 + left + right))
        return left + right;
    return adaptive(f, a, m, left, depth + 1) + adaptive(f, m, b, right, depth + 1);
}
std::vector<double> basis(const std::vector<double>& knots, int degree, double t)
{
    std::vector<double> values(knots.size() - 1);
    for (size_t i = 0; i < values.size(); ++i)
        values[i] = knots[i] <= t && t < knots[i + 1] ? 1 : 0;
    for (int p = 1; p <= degree; ++p)
        for (size_t i = 0; i + size_t(p) + 1 < knots.size(); ++i) {
            double a = knots[i + p] - knots[i], b = knots[i + p + 1] - knots[i + 1];
            values[i] =
                (a > 0 ? (t - knots[i]) / a * values[i] : 0) + (b > 0 ? (knots[i + p + 1] - t) / b * values[i + 1] : 0);
        }
    return values;
}
} // namespace

double curveLength(const Sketch& s, const Curve& c)
{
    auto p = [&](const std::string& id) -> const Point& {
        auto point = s.point(id);
        if (!point)
            throw std::invalid_argument("Curve length: missing point '" + id + "'");
        return *point;
    };
    if (c.type == CurveType::Line) {
        if (c.infinite || s.isBuiltin(c.id))
            throw std::invalid_argument("Curve length requires finite curves");
        return std::hypot(p(c.b).x - p(c.a).x, p(c.b).y - p(c.a).y);
    }
    if (c.type == CurveType::Circle)
        return 2 * pi * std::abs(c.radius);
    if (c.type == CurveType::Arc) {
        auto arc = arcShape(s, c);
        return arc.r * (arc.end - arc.start);
    }
    if (c.type == CurveType::Ellipse) {
        auto e = ellipseShape(s, c);
        auto speed = [&](double t) { return std::hypot(e.major * std::sin(t), e.minor * std::cos(t)); };
        return 4 * adaptive(speed, 0, pi / 2, integral(speed, 0, pi / 2));
    }
    const auto curve = splineShape(s, c);
    auto speed = [&](double t) {
        const auto lower = basis(curve.knots, curve.degree - 1, t);
        const auto full = basis(curve.knots, curve.degree, t);
        double x = 0, y = 0, weight = 0, dx = 0, dy = 0, dw = 0;
        for (size_t i = 0; i < curve.poles.size(); ++i) {
            double a = curve.knots[i + curve.degree] - curve.knots[i];
            double b = curve.knots[i + curve.degree + 1] - curve.knots[i + 1];
            double derivative = curve.degree * ((a > 0 ? lower[i] / a : 0) - (b > 0 ? lower[i + 1] / b : 0));
            double w = curve.weights.empty() ? 1 : curve.weights[i];
            weight += full[i] * w;
            dw += derivative * w;
            x += full[i] * w * curve.poles[i][0];
            y += full[i] * w * curve.poles[i][1];
            dx += derivative * w * curve.poles[i][0];
            dy += derivative * w * curve.poles[i][1];
        }
        if (std::abs(weight) < 1e-14)
            throw std::invalid_argument("Curve length encounters a singular spline");
        return std::hypot(dx * weight - x * dw, dy * weight - y * dw) / (weight * weight);
    };
    double result = 0;
    for (size_t i = curve.degree; i < curve.poles.size(); ++i)
        if (curve.knots[i + 1] > curve.knots[i])
            result += adaptive(speed, curve.knots[i], curve.knots[i + 1],
                               integral(speed, curve.knots[i], curve.knots[i + 1]));
    return result;
}
} // namespace cc::sketch
