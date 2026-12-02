#pragma once

// A picture of a model with no window and no GPU: a z-buffer on the CPU, for headless scripts and agents (cc.view.render).
// Orthographic, the view named as the window names them; everything fitted to the picture.

#include "cc/kernel/MeshOps.h"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace cc::kernel {

// A round face drawn as threaded though it's plain (as the window's thread.frag): its axis, in the world.
struct RenderThread {
    std::array<double, 3> origin{}, direction{0, 0, 1};
    double radius = 0, pitch = 1, start = 0, end = 0;
    bool rightHanded = true, internal = false;
};

struct RenderBody {
    std::vector<RenderThread> threads;
    TriMesh mesh;
    std::array<float, 3> color{0.72f, 0.75f, 0.80f};   // 0..1
    std::vector<std::array<float, 3>> pointColors;     // one per mesh point (a deviation map), else empty: `color`
    std::vector<std::array<float, 3>> triColors;       // one per triangle (faces coloured on their own), else empty
    float opacity = 1;
    // A mesh body (an STL, a tessellated body): its triangles are its facets, not a smooth surface's, so only its open
    // edges and folds sharper than 70 degrees are inked (a thin faceted tube, a tendon, had come out all ink).
    bool faceted = false;
};

// A place called out on the picture: a dot and, if given, a label (plain ASCII).
struct RenderMark {
    std::array<double, 3> point{};
    std::array<float, 3> color{0.85f, 0.2f, 0.17f};
    std::string text;
};

struct RenderOptions {
    int width = 1000, height = 750;
    double yaw = -45, pitch = 30;    // where the eye is, degrees: as the window's Camera
    double zoom = 1;
    bool edges = true;               // sharp edges and silhouettes
    bool gradient = true;            // the window's backdrop; false: `background` flat
    std::array<float, 3> background{1, 1, 1};
};

struct RenderedImage {
    int width = 0, height = 0;
    std::vector<uint8_t> rgba;       // top row first
};

RenderedImage softRender(const std::vector<RenderBody>& bodies, const std::vector<RenderMark>& marks, const RenderOptions& options);
std::vector<uint8_t> encodePng(const RenderedImage& image);
// A line of plain text in the 5 x 7 font, each dot `zoom` pixels. (x, y): its baseline at its left, middle or right (anchor 0, 1, 2); angle in degrees, counter-clockwise.
void drawLabel(RenderedImage& image, double x, double y, const std::string& text, int zoom, int anchor = 0, double angle = 0);

} // namespace cc::kernel
