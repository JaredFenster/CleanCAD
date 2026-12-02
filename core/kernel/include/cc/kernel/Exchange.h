#pragma once

// Files in and out. B-rep: STEP (.step, .stp), IGES (.iges, .igs), BREP (.brep). Meshes: STL, OBJ, 3MF.
// A mesh comes in as a mesh shape (cc/kernel/Mesh.h's isMeshShape): faces holding triangulations with no
// surfaces, which draw, pick and measure like any body, and which ops that need real surfaces refuse.

#include <TopoDS_Shape.hxx>

#include <array>
#include <filesystem>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace cc::kernel {

class ExchangeError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

struct ImportedBody {
    std::string name;                      // from the file, if it says
    TopoDS_Shape shape;                    // a solid, an open shell or a mesh shape
    std::optional<std::string> color;      // "#rrggbb"
};

struct ImportOptions {
    double scale = 1.0;                    // meshes carry no units: millimetres per file unit
    bool colors = true;                    // false: a STEP's presentation styles aren't read (no colours; quicker on big files)
};

// Everything the file holds, placed as it says. Throws ExchangeError naming the file and what's wrong.
std::vector<ImportedBody> importFile(const std::filesystem::path& path, const ImportOptions& options = {});

// A STEP file's product tree (OCCT's XCAF), not flattened: each product once, a part with its bodies in its own coordinates,
// an assembly with the instances of other products it holds, each placed relative to it. A product used several times is
// one entry its instances share.
struct StepInstance {
    int product = -1;                      // index into StepAssembly::products
    std::string name;                      // the instance's own ("Shaft:1"), if the file names it
    std::array<double, 12> transform{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};   // row-major 3x4, mm, relative to its parent
};
struct StepProduct {
    std::string name;                      // the product's name ("" if the file gives none)
    bool assembly = false;
    std::vector<ImportedBody> bodies;      // a part's
    std::vector<StepInstance> children;    // an assembly's
};
struct StepAssembly {
    std::vector<StepProduct> products;
    std::vector<StepInstance> roots;       // the file's top-level shapes
};
// Throws ExchangeError.
StepAssembly readStepAssembly(const std::filesystem::path& path, bool colors = true);
// The same written out (AP214, mm): a part's bodies one shape (each body's name and colour on its sub-shape), an assembly's
// instances components of it. The roots are the file's top shapes (their transforms aren't written). Throws ExchangeError.
void writeStepAssembly(const std::filesystem::path& path, const StepAssembly& assembly);

struct ExportBody {
    std::string name;
    std::string id;   // the body's id in its design (empty: not from one)
    TopoDS_Shape shape;
    std::optional<std::string> color;
    std::vector<std::pair<int, std::string>> faceColors;   // by topology index (TopExp's face map of `shape`)
    // Its faces' persistent names in the design it comes from, by topology index (an inserted design keeps them, so what refers
    // to its faces finds them again after the source changes: a chamfer added there renumbers the faces, not their names).
    std::vector<std::vector<std::string>> faceNames;
    std::string decalsJson;
    std::string surfaceJson; // native design appearance, ignored by neutral CAD writers
    std::vector<std::pair<int, std::string>> faceSurfaceJson;
};

struct ExportOptions {
    double linearDeflection = 0;           // a mesh's chord error (mm); 0: 1/1000 of the size
    double angularDeflection = 0.35;       // radians
    double scale = 1.0;                    // file units per millimetre (meshes)
    bool binary = true;                    // STL
};

// By the path's extension. Writes to a temporary name and renames, so a failure leaves no half a file.
// Throws ExchangeError.
void exportFile(const std::filesystem::path& path, const std::vector<ExportBody>& bodies, const ExportOptions& options = {});

// The extensions each direction takes, lower case, without the dot.
std::vector<std::string> importExtensions();
std::vector<std::string> exportExtensions();

// A shape as text, small enough to keep in a design's JSON: its binary form, deflated, in base64. A mesh
// shape's triangles go with it. Throws ExchangeError for a blob that won't read.
std::string shapeToBlob(const TopoDS_Shape& shape);
TopoDS_Shape shapeFromBlob(const std::string& blob);

// A mesh shape from triangles (vertices welded within a small tolerance, degenerate triangles left out).
TopoDS_Shape meshShape(const std::vector<std::array<double, 3>>& vertices, const std::vector<std::array<int, 3>>& triangles);

} // namespace cc::kernel
