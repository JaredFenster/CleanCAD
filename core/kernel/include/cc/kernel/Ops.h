#pragma once

// Kernel operations that can crash OCCT (fillet, chamfer, shell, hard booleans), behind one
// request / result interface so they can run either here or in the guard process
// (`cleancad-guard`): an OCCT segfault there becomes an error for the feature, not a dead app.
//
// Sub-shapes are given by topology index (TopExp map order of shapes[0], 0-based), the same in
// both processes. The result carries a BRepTools_History from the inputs' sub-shapes (vertices,
// edges, faces) to the result's, which persistent naming reads.
//
//   fillet   {"edges": [{"index": i, "r": r} | {"index", "r1", "r2"} | {"index", "law": [[t, r], ...]}]}
//   chamfer  {"edges": [{"index": i, "d": d, "d2"?: d2, "angle"?: rad, "face"?: face index}]}
//   shell    {"faces": [i, ...], "thickness": t (> 0 inward, < 0 outward), "join": "arc" | "intersection"}
//   boolean  {"kind": "fuse" | "cut" | "common", "unify": true}   shapes[0] the object, the rest tools
//   crash    {}   (tests only: dies; refused outside the guard)

#include <BRepTools_History.hxx>
#include <TopoDS_Shape.hxx>

#include <nlohmann/json.hpp>

#include <stdexcept>
#include <string>
#include <vector>

namespace cc::kernel {

class KernelError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

struct OpRequest {
    std::string op;
    nlohmann::json params = nlohmann::json::object();
    std::vector<TopoDS_Shape> shapes;
};

struct OpResult {
    TopoDS_Shape shape;
    Handle(BRepTools_History) history;
    std::vector<std::string> warnings;
};

// Runs the op in this process. Throws KernelError.
OpResult runOp(const OpRequest& req);

// Faces of one surface merged into one, as a join leaves them in Fusion (a ring joined to its mirror: one bore, no seam round the
// middle). OCCT's UnifySameDomain, again until nothing more merges; then faces it leaves apart on one cylinder (OCCT 8 won't merge a
// cylinder with its mirror image: their parameters run opposite ways) moved onto one shared surface, their outlines mapped exactly,
// and merged after all. What isn't a valid solid of the same volume afterwards is put back. `history`, if given, gets what became of
// each face and edge.
TopoDS_Shape unifyFaces(const TopoDS_Shape& shape, const Handle(BRepTools_History)& history = nullptr);

// Runs the op in the guard process when it is on and found, else here. A guard that crashes
// or hangs (past `timeoutSeconds`) gives a KernelError; the next request starts a fresh one.
OpResult runGuarded(const OpRequest& req, double timeoutSeconds = 120);

// The guard is on unless CLEANCAD_GUARD=0 or setGuardEnabled(false).
void setGuardEnabled(bool on);
bool guardEnabled();
// The guard executable (CLEANCAD_GUARD_EXE, next to this executable, or the build's), or "".
std::string guardExecutable();
// Requests the guard has served, and how many times it was (re)started (for tests).
struct GuardStats {
    int served = 0;
    int started = 0;
    int crashed = 0;
};
GuardStats guardStats();

// The guard process's main loop: requests on stdin, results on stdout.
int guardMain();

// Serialization shared by both sides.
std::string encodeRequest(const OpRequest& req);
OpRequest decodeRequest(const std::string& bytes);
std::string encodeResult(const OpRequest& req, const OpResult& res, const std::string& error);
// Rebuilds the result (and its history against req's shapes); throws KernelError for an error.
OpResult decodeResult(const OpRequest& req, const std::string& bytes);

} // namespace cc::kernel
