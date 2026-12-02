#include "cc/doc/Materials.h"

#include "cc/doc/Assembly.h"
#include "cc/doc/Definition.h"
#include "cc/doc/Regen.h"

#include "cc/kernel/Mesh.h"

#include <BRepGProp.hxx>
#include <GProp_GProps.hxx>
#include <TopLoc_Location.hxx>
#include <gp_Mat.hxx>
#include <gp_Trsf.hxx>

#include <algorithm>

namespace cc::doc {

const std::vector<Material>& materialLibrary()
{
    static const std::vector<Material> lib{
        {"Steel, Mild", 7.85, "#8d9299"},
        {"Steel, Stainless 304", 8.00, "#b4b8bc"},
        {"Steel, Polished", 7.85, "#b8bdc3", {{"roughness", 0.08}, {"metallic", 1.0}}},
        {"Steel, Tool", 7.80, "#6f747a"},
        {"Cast Iron", 7.20, "#5f6266"},
        {"Aluminum 6061", 2.70, "#c8ccd0"},
        {"Aluminum 7075", 2.81, "#bfc3c7"},
        {"Titanium", 4.51, "#878681"},
        {"Brass", 8.50, "#c9a44c"},
        {"Bronze", 8.80, "#8c6a3a"},
        {"Copper", 8.96, "#b87043"},
        {"Magnesium", 1.74, "#b9bbb6"},
        {"Zinc", 7.14, "#a7abae"},
        {"ABS", 1.05, "#ecebe6"},
        {"PLA", 1.24, "#e8e6df"},
        {"PETG", 1.27, "#d9e2e4"},
        {"Nylon", 1.14, "#e9e4d4"},
        {"Polycarbonate", 1.20, "#dce3e6"},
        {"Acetal (POM)", 1.41, "#f0efe9"},
        {"Acrylic", 1.18, "#d4e4e6"},
        {"Rubber", 1.10, "#1c1c1e"},
        {"Glass", 2.50, "#a9c9c6"},
        {"Oak", 0.75, "#b08a5a"},
        {"Walnut", 0.64, "#6b4a33"},
        {"Pine", 0.50, "#d8bb86"},
        {"Carbon Fiber", 1.60, "#ffffff", {{"roughness", 0.24}, {"metallic", 0.25}, {"pattern", "carbon_fiber"}, {"scale", {6.0, 6.0}}}},
    };
    return lib;
}

const Material* findMaterial(const Definition& def, const std::string& name)
{
    for (const Material& m : def.customMaterials)
        if (m.name == name)
            return &m;
    for (const Material& m : materialLibrary())
        if (m.name == name)
            return &m;
    return nullptr;
}

Json massProperties(const RegenResult& r, const std::vector<std::string>& bodies, double fallback)
{
    if (!r.finalState)
        return Json::object();
    double volume = 0, area = 0, mass = 0;
    gp_XYZ moment(0, 0, 0);
    Json assumed = Json::array();
    int count = 0;
    // Each body's mass, centre and inertia about its own centre (which is what MatrixOfInertia gives).
    struct Piece {
        double mass;
        gp_XYZ center;
        gp_Mat inertia;
    };
    std::vector<Piece> pieces;
    for (const PlacedBody& p : placedBodies(r)) {
        const Body* b = r.finalState->body(p.body);
        if (!b || b->shape.IsNull())
            continue;
        if (!bodies.empty() && std::find(bodies.begin(), bodies.end(), b->id) == bodies.end())
            continue;
        TopoDS_Shape s = b->shape;
        if (!p.path.empty() && r.assembly) {
            const cc::assembly::Xform x = r.assembly->poses[size_t(p.part)];
            gp_Trsf t;
            t.SetValues(x.r(0, 0), x.r(0, 1), x.r(0, 2), x.p[0], x.r(1, 0), x.r(1, 1), x.r(1, 2), x.p[1], x.r(2, 0), x.r(2, 1), x.r(2, 2), x.p[2]);
            s = s.Moved(TopLoc_Location(t));
        }
        double density = fallback;
        const auto m = r.definition->bodyMaterial.find(b->id);
        const Material* mat = m != r.definition->bodyMaterial.end() ? findMaterial(*r.definition, m->second) : nullptr;
        if (mat)
            density = mat->density;
        else
            assumed.push_back(b->id);
        GProp_GProps g, a;
        // Off the true surfaces: only a mesh has nothing but triangles to go by.
        const bool mesh = cc::kernel::isMeshShape(s);
        BRepGProp::VolumeProperties(s, g, false, false, mesh);
        BRepGProp::SurfaceProperties(s, a, false, mesh);
        volume += g.Mass();
        area += a.Mass();
        // g/cm3 is 0.001 g/mm3.
        const double perMm3 = density * 0.001;
        mass += g.Mass() * perMm3;
        moment += g.CentreOfMass().XYZ() * (g.Mass() * perMm3);
        pieces.push_back({g.Mass() * perMm3, g.CentreOfMass().XYZ(), g.MatrixOfInertia() * perMm3});
        ++count;
    }
    gp_XYZ centre(0, 0, 0);
    if (mass > 0)
        centre = moment / mass;
    // All of them about the shared centre (parallel axes).
    const double cx = centre.X(), cy = centre.Y(), cz = centre.Z();
    double xx = 0, yy = 0, zz = 0, xy = 0, xz = 0, yz = 0;
    for (const Piece& p : pieces) {
        const double dx = p.center.X() - cx, dy = p.center.Y() - cy, dz = p.center.Z() - cz;
        xx += p.inertia.Value(1, 1) + p.mass * (dy * dy + dz * dz);
        yy += p.inertia.Value(2, 2) + p.mass * (dx * dx + dz * dz);
        zz += p.inertia.Value(3, 3) + p.mass * (dx * dx + dy * dy);
        xy += p.inertia.Value(1, 2) - p.mass * dx * dy;
        xz += p.inertia.Value(1, 3) - p.mass * dx * dz;
        yz += p.inertia.Value(2, 3) - p.mass * dy * dz;
    }
    return {{"bodies", count},
            {"volume", volume},
            {"area", area},
            {"mass", mass},
            {"center", Json::array({cx, cy, cz})},
            {"inertia", Json::array({Json::array({xx, xy, xz}), Json::array({xy, yy, yz}), Json::array({xz, yz, zz})})},
            {"assumed", assumed}};
}

} // namespace cc::doc
