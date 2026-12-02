#pragma once

// Physical materials: what a body is made of, so it has a mass. The library is common engineering materials with
// handbook densities; a design can add its own (op material.define). A body's material also gives it its colour
// unless it has an appearance of its own.
//
// Ops: material.set {"bodies": [ids], "name": "Steel"} (null name: none), material.define {"name", "density" (g/cm3),
// "color": "#rrggbb"}, material.undefine {"name"}.

#include <nlohmann/json.hpp>

#include <map>
#include <string>
#include <vector>

namespace cc::doc {

using Json = nlohmann::ordered_json;

struct Material {
    std::string name;
    double density = 0;   // g/cm3
    std::string color;    // "#rrggbb"
    Json surface = Json::object(); // visual finish, independent of density
};

const std::vector<Material>& materialLibrary();

struct Definition;
struct RegenResult;

// By name: the design's own first, then the library. Null if neither has it.
const Material* findMaterial(const Definition& def, const std::string& name);

// Mass, volume, centre of mass and inertia of bodies (ids; empty: all that are built), where they're placed.
// {"volume" (mm3), "area" (mm2), "mass" (g; bodies with no material count as `fallback` g/cm3, and "assumed" lists them),
//  "center": [x, y, z], "inertia": [[...3], ...] (g mm2, about the centre of mass), "bodies": n}
Json massProperties(const RegenResult& result, const std::vector<std::string>& bodies = {}, double fallback = 1.0);

} // namespace cc::doc
