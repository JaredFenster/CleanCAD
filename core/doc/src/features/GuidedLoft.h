#pragma once
#include "Common.h"

namespace cc::doc::features {
// A compatible Gordon curve network. Each guide crosses every section; all
// patches share a surface and its derivatives, rather than independent fillings.
NamedShape guidedLoft(BuildContext& ctx, const std::vector<TopoDS_Wire>& sections, bool solid);
bool hasLoftGuides(const Json& data);
} // namespace cc::doc::features
