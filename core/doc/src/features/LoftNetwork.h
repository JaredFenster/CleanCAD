#pragma once
#include <Geom_BSplineSurface.hxx>
#include <TopoDS_Wire.hxx>
#include <gp_Pnt.hxx>
#include <vector>

namespace cc::doc::features {
struct LoftNetworkSurface {
    Handle(Geom_BSplineSurface) surface;
    std::vector<double> sections, guides;
    double error = 0;
};

// A Gordon network: sections and rails are iso-curves of the same surface.
// Crossings are [section][rail], after GuidedLoft has oriented/trimmed the inputs.
LoftNetworkSurface loftNetwork(const std::vector<TopoDS_Wire>& sections, const std::vector<TopoDS_Wire>& rails,
                               const std::vector<std::vector<gp_Pnt>>& crossings, bool closed, double tolerance);
} // namespace cc::doc::features
