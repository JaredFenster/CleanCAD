#include "cc/kernel/SoftRender.h"

#include <miniz.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <stdexcept>

namespace cc::kernel {

namespace {

using V = std::array<double, 3>;

V sub(const V& a, const V& b) { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }
double dot(const V& a, const V& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
V cross(const V& a, const V& b) { return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]}; }
V unit(const V& a)
{
    const double n = std::sqrt(dot(a, a));
    return n > 1e-300 ? V{a[0] / n, a[1] / n, a[2] / n} : V{0, 0, 0};
}

// Five columns a letter, low bit at the top: the classic 5 x 7 terminal font, 0x20 to 0x7e.
const uint8_t kFont[95][5] = {
    {0x00, 0x00, 0x00, 0x00, 0x00}, {0x00, 0x00, 0x5F, 0x00, 0x00}, {0x00, 0x07, 0x00, 0x07, 0x00}, {0x14, 0x7F, 0x14, 0x7F, 0x14},
    {0x24, 0x2A, 0x7F, 0x2A, 0x12}, {0x23, 0x13, 0x08, 0x64, 0x62}, {0x36, 0x49, 0x56, 0x20, 0x50}, {0x00, 0x08, 0x07, 0x03, 0x00},
    {0x00, 0x1C, 0x22, 0x41, 0x00}, {0x00, 0x41, 0x22, 0x1C, 0x00}, {0x2A, 0x1C, 0x7F, 0x1C, 0x2A}, {0x08, 0x08, 0x3E, 0x08, 0x08},
    {0x00, 0x80, 0x70, 0x30, 0x00}, {0x08, 0x08, 0x08, 0x08, 0x08}, {0x00, 0x00, 0x60, 0x60, 0x00}, {0x20, 0x10, 0x08, 0x04, 0x02},
    {0x3E, 0x51, 0x49, 0x45, 0x3E}, {0x00, 0x42, 0x7F, 0x40, 0x00}, {0x72, 0x49, 0x49, 0x49, 0x46}, {0x21, 0x41, 0x49, 0x4D, 0x33},
    {0x18, 0x14, 0x12, 0x7F, 0x10}, {0x27, 0x45, 0x45, 0x45, 0x39}, {0x3C, 0x4A, 0x49, 0x49, 0x31}, {0x41, 0x21, 0x11, 0x09, 0x07},
    {0x36, 0x49, 0x49, 0x49, 0x36}, {0x46, 0x49, 0x49, 0x29, 0x1E}, {0x00, 0x00, 0x14, 0x00, 0x00}, {0x00, 0x40, 0x34, 0x00, 0x00},
    {0x00, 0x08, 0x14, 0x22, 0x41}, {0x14, 0x14, 0x14, 0x14, 0x14}, {0x00, 0x41, 0x22, 0x14, 0x08}, {0x02, 0x01, 0x59, 0x09, 0x06},
    {0x3E, 0x41, 0x5D, 0x59, 0x4E}, {0x7C, 0x12, 0x11, 0x12, 0x7C}, {0x7F, 0x49, 0x49, 0x49, 0x36}, {0x3E, 0x41, 0x41, 0x41, 0x22},
    {0x7F, 0x41, 0x41, 0x41, 0x3E}, {0x7F, 0x49, 0x49, 0x49, 0x41}, {0x7F, 0x09, 0x09, 0x09, 0x01}, {0x3E, 0x41, 0x41, 0x51, 0x73},
    {0x7F, 0x08, 0x08, 0x08, 0x7F}, {0x00, 0x41, 0x7F, 0x41, 0x00}, {0x20, 0x40, 0x41, 0x3F, 0x01}, {0x7F, 0x08, 0x14, 0x22, 0x41},
    {0x7F, 0x40, 0x40, 0x40, 0x40}, {0x7F, 0x02, 0x1C, 0x02, 0x7F}, {0x7F, 0x04, 0x08, 0x10, 0x7F}, {0x3E, 0x41, 0x41, 0x41, 0x3E},
    {0x7F, 0x09, 0x09, 0x09, 0x06}, {0x3E, 0x41, 0x51, 0x21, 0x5E}, {0x7F, 0x09, 0x19, 0x29, 0x46}, {0x26, 0x49, 0x49, 0x49, 0x32},
    {0x03, 0x01, 0x7F, 0x01, 0x03}, {0x3F, 0x40, 0x40, 0x40, 0x3F}, {0x1F, 0x20, 0x40, 0x20, 0x1F}, {0x3F, 0x40, 0x38, 0x40, 0x3F},
    {0x63, 0x14, 0x08, 0x14, 0x63}, {0x03, 0x04, 0x78, 0x04, 0x03}, {0x61, 0x59, 0x49, 0x4D, 0x43}, {0x00, 0x7F, 0x41, 0x41, 0x41},
    {0x02, 0x04, 0x08, 0x10, 0x20}, {0x00, 0x41, 0x41, 0x41, 0x7F}, {0x04, 0x02, 0x01, 0x02, 0x04}, {0x40, 0x40, 0x40, 0x40, 0x40},
    {0x00, 0x03, 0x07, 0x08, 0x00}, {0x20, 0x54, 0x54, 0x78, 0x40}, {0x7F, 0x28, 0x44, 0x44, 0x38}, {0x38, 0x44, 0x44, 0x44, 0x28},
    {0x38, 0x44, 0x44, 0x28, 0x7F}, {0x38, 0x54, 0x54, 0x54, 0x18}, {0x00, 0x08, 0x7E, 0x09, 0x02}, {0x18, 0xA4, 0xA4, 0x9C, 0x78},
    {0x7F, 0x08, 0x04, 0x04, 0x78}, {0x00, 0x44, 0x7D, 0x40, 0x00}, {0x20, 0x40, 0x40, 0x3D, 0x00}, {0x7F, 0x10, 0x28, 0x44, 0x00},
    {0x00, 0x41, 0x7F, 0x40, 0x00}, {0x7C, 0x04, 0x78, 0x04, 0x78}, {0x7C, 0x08, 0x04, 0x04, 0x78}, {0x38, 0x44, 0x44, 0x44, 0x38},
    {0xFC, 0x18, 0x24, 0x24, 0x18}, {0x18, 0x24, 0x24, 0x18, 0xFC}, {0x7C, 0x08, 0x04, 0x04, 0x08}, {0x48, 0x54, 0x54, 0x54, 0x24},
    {0x04, 0x04, 0x3F, 0x44, 0x24}, {0x3C, 0x40, 0x40, 0x20, 0x7C}, {0x1C, 0x20, 0x40, 0x20, 0x1C}, {0x3C, 0x40, 0x30, 0x40, 0x3C},
    {0x44, 0x28, 0x10, 0x28, 0x44}, {0x4C, 0x90, 0x90, 0x90, 0x7C}, {0x44, 0x64, 0x54, 0x4C, 0x44}, {0x00, 0x08, 0x36, 0x41, 0x00},
    {0x00, 0x00, 0x77, 0x00, 0x00}, {0x00, 0x41, 0x36, 0x08, 0x00}, {0x02, 0x01, 0x02, 0x04, 0x02},
};

uint64_t edgeKey(int a, int b)
{
    return (uint64_t(uint32_t(std::min(a, b))) << 32) | uint32_t(std::max(a, b));
}

struct Canvas {
    int w, h;
    std::vector<float> color;   // r, g, b
    std::vector<float> depth;

    void blend(int x, int y, const std::array<float, 3>& c, float a)
    {
        float* p = &color[(size_t(y) * size_t(w) + size_t(x)) * 3];
        for (int k = 0; k < 3; ++k)
            p[k] += (c[size_t(k)] - p[k]) * a;
    }
};

} // namespace

RenderedImage softRender(const std::vector<RenderBody>& bodies, const std::vector<RenderMark>& marks, const RenderOptions& o)
{
    if (o.width < 1 || o.height < 1 || o.width > 8192 || o.height > 8192)
        throw std::invalid_argument("a picture from 1 to 8192 pixels a side");
    const double kDeg = 3.14159265358979323846 / 180.0;
    const double pitch = std::clamp(o.pitch, -89.9, 89.9);
    const V toEye{std::cos(pitch * kDeg) * std::cos(o.yaw * kDeg), std::cos(pitch * kDeg) * std::sin(o.yaw * kDeg), std::sin(pitch * kDeg)};
    const V forward{-toEye[0], -toEye[1], -toEye[2]};
    const V right = unit(cross(forward, V{0, 0, 1}));
    const V up = unit(cross(right, forward));

    // Fitted: what's seen, to the picture.
    double x0 = 1e300, x1 = -1e300, y0 = 1e300, y1 = -1e300, z0 = 1e300, z1 = -1e300;
    for (const RenderBody& b : bodies)
        for (const V& p : b.mesh.points) {
            x0 = std::min(x0, dot(p, right));
            x1 = std::max(x1, dot(p, right));
            y0 = std::min(y0, dot(p, up));
            y1 = std::max(y1, dot(p, up));
            z0 = std::min(z0, dot(p, forward));
            z1 = std::max(z1, dot(p, forward));
        }
    if (x1 < x0) {
        x0 = y0 = z0 = -1;
        x1 = y1 = z1 = 1;
    }
    const int ss = 2;   // two samples a side, averaged at the end
    Canvas canvas{o.width * ss, o.height * ss, {}, {}};
    canvas.color.resize(size_t(canvas.w) * size_t(canvas.h) * 3);
    canvas.depth.assign(size_t(canvas.w) * size_t(canvas.h), 1e30f);
    const std::array<float, 3> top{0.69f, 0.76f, 0.84f}, bottom{0.96f, 0.965f, 0.98f};
    for (int y = 0; y < canvas.h; ++y) {
        const float t = float(y) / float(std::max(canvas.h - 1, 1));
        for (int x = 0; x < canvas.w; ++x) {
            float* p = &canvas.color[(size_t(y) * size_t(canvas.w) + size_t(x)) * 3];
            for (size_t k = 0; k < 3; ++k)
                p[k] = o.gradient ? top[k] + (bottom[k] - top[k]) * t : o.background[k];
        }
    }
    const double extent = std::max({x1 - x0, y1 - y0, 1e-9});
    const double scale = std::min(canvas.w / std::max(x1 - x0, extent * 1e-3), canvas.h / std::max(y1 - y0, extent * 1e-3)) * 0.92 * std::max(o.zoom, 1e-3);
    const double cx = (x0 + x1) / 2, cy = (y0 + y1) / 2;
    struct Screen {
        double x, y;
        float z;
    };
    const auto project = [&](const V& p) {
        return Screen{canvas.w / 2.0 + (dot(p, right) - cx) * scale, canvas.h / 2.0 - (dot(p, up) - cy) * scale, float(dot(p, forward))};
    };
    const V light = unit(V{toEye[0] * 0.75 + up[0] * 0.55 - right[0] * 0.35, toEye[1] * 0.75 + up[1] * 0.55 - right[1] * 0.35, toEye[2] * 0.75 + up[2] * 0.55 - right[2] * 0.35});
    const double creaseCos = std::cos(30.0 * kDeg);
    const double facetCos = std::cos(70.0 * kDeg);   // a mesh body's folds worth a line
    const float depthSlack = float(std::max(z1 - z0, extent) * 2e-3);

    const auto drawBody = [&](const RenderBody& b, bool blend) {
        const TriMesh& m = b.mesh;
        std::vector<V> normals(m.tris.size());
        std::vector<std::vector<int>> around(m.points.size());
        for (size_t t = 0; t < m.tris.size(); ++t) {
            const auto& q = m.tris[t];
            normals[t] = unit(cross(sub(m.points[size_t(q[1])], m.points[size_t(q[0])]), sub(m.points[size_t(q[2])], m.points[size_t(q[0])])));
            for (int v : q)
                around[size_t(v)].push_back(int(t));
        }
        std::vector<Screen> screen(m.points.size());
        for (size_t i = 0; i < m.points.size(); ++i)
            screen[i] = project(m.points[i]);
        for (size_t t = 0; t < m.tris.size(); ++t) {
            const auto& q = m.tris[t];
            const Screen& a = screen[size_t(q[0])];
            const Screen& c1 = screen[size_t(q[1])];
            const Screen& c2 = screen[size_t(q[2])];
            const double area = (c1.x - a.x) * (c2.y - a.y) - (c1.y - a.y) * (c2.x - a.x);
            if (std::abs(area) < 1e-12)
                continue;
            const int minX = std::max(0, int(std::floor(std::min({a.x, c1.x, c2.x}))));
            const int maxX = std::min(canvas.w - 1, int(std::ceil(std::max({a.x, c1.x, c2.x}))));
            const int minY = std::max(0, int(std::floor(std::min({a.y, c1.y, c2.y}))));
            const int maxY = std::min(canvas.h - 1, int(std::ceil(std::max({a.y, c1.y, c2.y}))));
            if (minX > maxX || minY > maxY)
                continue;
            // Normals at the corners: smooth across gentle joins, sharp across creases.
            V corner[3];
            for (int k = 0; k < 3; ++k) {
                V n{0, 0, 0};
                for (int o2 : around[size_t(q[size_t(k)])])
                    if (dot(normals[t], normals[size_t(o2)]) >= creaseCos)
                        for (size_t r = 0; r < 3; ++r)
                            n[r] += normals[size_t(o2)][r];
                corner[k] = unit(n);
            }
            for (int y = minY; y <= maxY; ++y)
                for (int x = minX; x <= maxX; ++x) {
                    const double px = x + 0.5, py = y + 0.5;
                    const double w1 = ((px - a.x) * (c2.y - a.y) - (py - a.y) * (c2.x - a.x)) / area;
                    const double w2 = ((c1.x - a.x) * (py - a.y) - (c1.y - a.y) * (px - a.x)) / area;
                    const double w0 = 1 - w1 - w2;
                    if (w0 < 0 || w1 < 0 || w2 < 0)
                        continue;
                    const float z = float(w0 * a.z + w1 * c1.z + w2 * c2.z);
                    float& depth = canvas.depth[size_t(y) * size_t(canvas.w) + size_t(x)];
                    if (z >= depth)
                        continue;
                    V n{w0 * corner[0][0] + w1 * corner[1][0] + w2 * corner[2][0], w0 * corner[0][1] + w1 * corner[1][1] + w2 * corner[2][1],
                        w0 * corner[0][2] + w1 * corner[1][2] + w2 * corner[2][2]};
                    n = unit(n);
                    double groove = 1;   // a thread's shadow in its roots
                    for (const RenderThread& th : b.threads) {
                        // Where this pixel is on the model, and whether that's on the thread.
                        const auto& p0 = m.points[size_t(q[0])];
                        const auto& p1 = m.points[size_t(q[1])];
                        const auto& p2 = m.points[size_t(q[2])];
                        const V p{w0 * p0[0] + w1 * p1[0] + w2 * p2[0], w0 * p0[1] + w1 * p1[1] + w2 * p2[1], w0 * p0[2] + w1 * p1[2] + w2 * p2[2]};
                        const V d{th.direction[0], th.direction[1], th.direction[2]};
                        const V rel = sub(p, V{th.origin[0], th.origin[1], th.origin[2]});
                        const double s = dot(rel, d);
                        const V radial{rel[0] - d[0] * s, rel[1] - d[1] * s, rel[2] - d[2] * s};
                        const double rho = std::sqrt(dot(radial, radial));
                        if (s < th.start || s > th.end || std::abs(rho - th.radius) > std::max(0.02 * th.radius, 0.05))
                            continue;
                        const V x = unit(std::abs(d[0]) < 0.9 ? cross(d, V{1, 0, 0}) : cross(d, V{0, 1, 0}));
                        const V y = cross(d, x);
                        double phase = s / th.pitch - (th.rightHanded ? 1 : -1) * std::atan2(dot(radial, y), dot(radial, x)) / (2 * 3.14159265358979323846);
                        phase -= std::floor(phase);
                        const double t = std::min(phase, 1 - phase);   // 0 crest, 0.5 root
                        const double crest = th.internal ? 0.125 : 0.0625, root = th.internal ? 0.4375 : 0.375;
                        const double flank = t > crest && t < root ? 1.0 : 0.0;
                        const double slope = (phase < 0.5 ? -1 : 1) * flank * 1.25;
                        n = unit(V{n[0] - d[0] * slope, n[1] - d[1] * slope, n[2] - d[2] * slope});
                        groove = 0.78 + 0.22 * (1 - std::clamp((t - crest) / (root - crest), 0.0, 1.0));
                        break;
                    }
                    if (dot(n, toEye) < 0)      // a surface's other side
                        n = {-n[0], -n[1], -n[2]};
                    const double diffuse = std::max(0.0, dot(n, light));
                    const double fill = std::max(0.0, dot(n, toEye));
                    const double spec = std::pow(std::max(0.0, dot(unit(V{light[0] + toEye[0], light[1] + toEye[1], light[2] + toEye[2]}), n)), 40.0);
                    const float shade = float(0.34 + 0.46 * diffuse + 0.2 * fill);
                    std::array<float, 3> color{}, base = b.triColors.size() == m.tris.size() ? b.triColors[t] : b.color;
                    if (b.pointColors.size() == m.points.size())
                        for (size_t k = 0; k < 3; ++k)
                            base[k] = float(w0 * b.pointColors[size_t(q[0])][k] + w1 * b.pointColors[size_t(q[1])][k] + w2 * b.pointColors[size_t(q[2])][k]);
                    for (size_t k = 0; k < 3; ++k)
                        color[k] = std::min(1.f, float(base[k] * shade * groove + 0.12 * spec));
                    if (blend) {
                        canvas.blend(x, y, color, b.opacity);
                    } else {
                        depth = z;
                        float* out = &canvas.color[(size_t(y) * size_t(canvas.w) + size_t(x)) * 3];
                        out[0] = color[0];
                        out[1] = color[1];
                        out[2] = color[2];
                    }
                }
        }
    };
    for (const RenderBody& b : bodies)
        if (b.opacity >= 0.999f)
            drawBody(b, false);
    for (const RenderBody& b : bodies)
        if (b.opacity < 0.999f)
            drawBody(b, true);

    // Sharp edges, and where a surface turns away.
    if (o.edges) {
        const std::array<float, 3> ink{0.13f, 0.15f, 0.19f};
        for (const RenderBody& b : bodies) {
            const TriMesh& m = b.mesh;
            std::map<uint64_t, std::vector<int>> edges;
            std::vector<V> normals(m.tris.size());
            for (size_t t = 0; t < m.tris.size(); ++t) {
                const auto& q = m.tris[t];
                normals[t] = unit(cross(sub(m.points[size_t(q[1])], m.points[size_t(q[0])]), sub(m.points[size_t(q[2])], m.points[size_t(q[0])])));
                for (size_t k = 0; k < 3; ++k)
                    edges[edgeKey(q[k], q[(k + 1) % 3])].push_back(int(t));
            }
            for (const auto& [key, tris] : edges) {
                bool draw = b.faceted ? tris.size() == 1 : tris.size() != 2;
                if (!draw && tris.size() == 2) {
                    const V& n0 = normals[size_t(tris[0])];
                    const V& n1 = normals[size_t(tris[1])];
                    draw = b.faceted ? dot(n0, n1) < facetCos
                                     : dot(n0, n1) < creaseCos || (dot(n0, toEye) > 0) != (dot(n1, toEye) > 0);
                }
                if (!draw)
                    continue;
                const Screen a = project(m.points[size_t(key >> 32)]), c = project(m.points[size_t(key & 0xffffffffu)]);
                const double length = std::max(std::abs(c.x - a.x), std::abs(c.y - a.y));
                const int steps = std::max(1, int(std::ceil(length)));
                for (int i = 0; i <= steps; ++i) {
                    const double t = double(i) / steps;
                    const double x = a.x + (c.x - a.x) * t, y = a.y + (c.y - a.y) * t;
                    const float z = a.z + (c.z - a.z) * float(t);
                    for (int dy = 0; dy < ss; ++dy)
                        for (int dx = 0; dx < ss; ++dx) {
                            const int px = int(x) + dx - ss / 2, py = int(y) + dy - ss / 2;
                            if (px < 0 || py < 0 || px >= canvas.w || py >= canvas.h)
                                continue;
                            if (z <= canvas.depth[size_t(py) * size_t(canvas.w) + size_t(px)] + depthSlack)
                                canvas.blend(px, py, ink, 0.85f);
                        }
                }
            }
        }
    }

    RenderedImage out;
    out.width = o.width;
    out.height = o.height;
    out.rgba.resize(size_t(o.width) * size_t(o.height) * 4);
    for (int y = 0; y < o.height; ++y)
        for (int x = 0; x < o.width; ++x) {
            float sum[3] = {0, 0, 0};
            for (int dy = 0; dy < ss; ++dy)
                for (int dx = 0; dx < ss; ++dx) {
                    const float* p = &canvas.color[(size_t(y * ss + dy) * size_t(canvas.w) + size_t(x * ss + dx)) * 3];
                    for (int k = 0; k < 3; ++k)
                        sum[k] += p[k];
                }
            uint8_t* to = &out.rgba[(size_t(y) * size_t(o.width) + size_t(x)) * 4];
            for (int k = 0; k < 3; ++k)
                to[k] = uint8_t(std::clamp(sum[k] / (ss * ss) * 255.f + 0.5f, 0.f, 255.f));
            to[3] = 255;
        }

    // Marks over everything, at the picture's own pixels so their letters are crisp.
    const auto put = [&](int x, int y, const std::array<float, 3>& c) {
        if (x < 0 || y < 0 || x >= out.width || y >= out.height)
            return;
        uint8_t* to = &out.rgba[(size_t(y) * size_t(out.width) + size_t(x)) * 4];
        for (size_t k = 0; k < 3; ++k)
            to[k] = uint8_t(std::clamp(c[k] * 255.f, 0.f, 255.f));
    };
    for (const RenderMark& mark : marks) {
        const Screen s = project(mark.point);
        const int px = int(s.x / ss), py = int(s.y / ss);
        for (int dy = -5; dy <= 5; ++dy)
            for (int dx = -5; dx <= 5; ++dx) {
                const int rr = dx * dx + dy * dy;
                if (rr <= 25)
                    put(px + dx, py + dy, rr > 13 ? std::array<float, 3>{1, 1, 1} : mark.color);
            }
        if (mark.text.empty())
            continue;
        const int zoom = 2, advance = 6 * zoom;
        const int textW = int(mark.text.size()) * advance, textH = 8 * zoom;
        int left = px + 10, topY = py - textH - 8;
        if (left + textW + 8 > out.width)
            left = std::max(2, px - textW - 14);
        if (topY < 2)
            topY = py + 10;
        for (int y = topY - 3; y < topY + textH + 3; ++y)
            for (int x = left - 4; x < left + textW + 3; ++x) {
                const bool rim = y == topY - 3 || y == topY + textH + 2 || x == left - 4 || x == left + textW + 2;
                put(x, y, rim ? mark.color : std::array<float, 3>{1, 1, 1});
            }
        int at = left;
        for (char ch : mark.text) {
            const int index = int(static_cast<unsigned char>(ch)) - 0x20;
            const uint8_t* glyph = kFont[index >= 0 && index < 95 ? index : int('?') - 0x20];
            for (int col = 0; col < 5; ++col)
                for (int row = 0; row < 8; ++row)
                    if (glyph[col] & (1 << row))
                        for (int zy = 0; zy < zoom; ++zy)
                            for (int zx = 0; zx < zoom; ++zx)
                                put(at + col * zoom + zx, topY + row * zoom + zy, {0.08f, 0.09f, 0.12f});
            at += advance;
        }
    }
    return out;
}

void drawLabel(RenderedImage& image, double x, double y, const std::string& text, int zoom, int anchor, double angle)
{
    const double width = double(text.size()) * 6 * zoom;
    const double a = angle * 3.14159265358979323846 / 180.0, c = std::cos(a), s = std::sin(a);
    const double shift = anchor == 1 ? width / 2 : anchor == 2 ? width : 0;
    int at = 0;
    for (char ch : text) {
        // The few marks drawings need beyond ASCII (Windows-1252): a diameter, a degree, plus or minus.
        static const uint8_t diameter[5] = {0x5E, 0x31, 0x49, 0x46, 0x3D}, degree[5] = {0x00, 0x06, 0x09, 0x06, 0x00}, plusMinus[5] = {0x44, 0x44, 0x5F, 0x44, 0x44};
        const unsigned char code = static_cast<unsigned char>(ch);
        const int index = int(code) - 0x20;
        const uint8_t* glyph = code == 0xD8 ? diameter : code == 0xB0 ? degree : code == 0xB1 ? plusMinus : kFont[index >= 0 && index < 95 ? index : int('?') - 0x20];
        for (int col = 0; col < 5; ++col)
            for (int row = 0; row < 8; ++row)
                if (glyph[col] & (1 << row))
                    for (int zy = 0; zy < zoom; ++zy)
                        for (int zx = 0; zx < zoom; ++zx) {
                            const double u = at + col * zoom + zx - shift, v = (7 - row) * zoom - zy;
                            const int px = int(x + c * u - s * v), py = int(y - s * u - c * v);
                            if (px < 0 || py < 0 || px >= image.width || py >= image.height)
                                continue;
                            uint8_t* to = &image.rgba[(size_t(py) * size_t(image.width) + size_t(px)) * 4];
                            to[0] = to[1] = to[2] = 20;
                        }
        at += 6 * zoom;
    }
}

std::vector<uint8_t> encodePng(const RenderedImage& image)
{
    size_t size = 0;
    void* data = tdefl_write_image_to_png_file_in_memory_ex(image.rgba.data(), image.width, image.height, 4, &size, 6, MZ_FALSE);
    if (!data)
        throw std::runtime_error("the picture wouldn't compress");
    std::vector<uint8_t> out(static_cast<uint8_t*>(data), static_cast<uint8_t*>(data) + size);
    mz_free(data);
    return out;
}

} // namespace cc::kernel
