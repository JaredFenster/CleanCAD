#pragma once

#include <string>

namespace cc::kernel {

// A replacement for one stored B-rep. Empty blob means no safe reduction.
// The input bytes, the live shape and the shared stored-shape cache stay untouched.
struct SurfaceReduction {
    std::string blob;
    int surfaces = 0;
    int before = 0;
    int after = 0;
    double maxDeviation = 0; // mm, upper bound on the whole parametric domain
};
SurfaceReduction reduceSurfacePoles(const std::string& blob);

} // namespace cc::kernel
