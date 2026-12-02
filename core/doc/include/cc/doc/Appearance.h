#pragma once

#include "cc/doc/Definition.h"
#include "cc/kernel/Mesh.h"

#include <gp_Pnt2d.hxx>
#include <TopoDS_Face.hxx>

namespace cc::doc {
struct Body;
struct RegenResult;

// Image bytes are embedded, never a path required to display a saved design.
// surface: roughness, metallic (0..1), texture {image: base64, size: [w,h]},
// pattern (carbon_fiber), scale [mm,mm], rotation (degrees), skin (exported atlas).
Json validateSurface(const Json& surface);
Appearance bodyAppearance(const Definition& def, const Body& body);

struct SurfaceTriangles {
    std::vector<float> vertices; // x,y,z,u,v, one vertex per triangle corner
    std::vector<float> normals;  // nx,ny,nz, same order
};

// Common mapping for viewport, skin export and decal preview. Coordinates on a
// cylinder measure arc length; general surfaces use their native UV chart.
SurfaceTriangles appearanceTriangles(const Body& body, const cc::kernel::MeshData& mesh,
                                    int face, const Json& surface);
SurfaceTriangles decalTriangles(const Body& body, const cc::kernel::MeshData& mesh,
                               int face, const gp_Ax3& frame, double width, double height,
                               const std::string& mapping);

// Export a PNG paint layer, a separate wire/labels PNG, a UV OBJ and a JSON atlas.
// The atlas is checked on import and after rebuild, preventing a stale layout
// from silently painting different geometry. No modelling features are added.
Json exportSkin(const RegenResult& result, const std::string& body,
                const std::string& path, int resolution = 2048);
void validateSkin(const Body& body, const Json& atlas);
std::string skinSignature(const Body& body);
Json decalFrame(const gp_Ax3& frame);
gp_Ax3 decalFrame(const Json& frame);
void transformDecals(Json& decals, const gp_Trsf& transform);
} // namespace cc::doc
