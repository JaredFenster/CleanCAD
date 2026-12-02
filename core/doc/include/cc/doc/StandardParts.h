#pragma once

// The standard parts library (feature "standard_part", core/doc/src/features/StandardParts.cpp): what it has.

#include <nlohmann/json.hpp>

namespace cc::doc {

// {family: {"label", "sizes": [...], "length": bool (takes a length), "length_label", "sheet": bool (a clinch nut's sheet
// thickness), "shielded": bool (bearings: a "ZZ" size), "cut": what its cut makes, "seat": where it sits on its plane,
// "source": the catalogue its numbers are from}}, in the order the Insert Standard Part dialog lists them.
nlohmann::ordered_json standardPartCatalog();

} // namespace cc::doc
