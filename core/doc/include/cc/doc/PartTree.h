#pragma once

// What a rigid insert of an assembly is made of. An assembly inserted rigid (the default: insert_design of a .cca) is one
// external_design feature holding every body of every part of it, in one flat list as its file's build placed them. Its own
// design says which occurrence each came from: its occurrences, the part (or sub-assembly) each shows, and so on down
// through the rigid inserts inside it. That's what the browser shows under such an insert (its part files, each opened out
// to its bodies) and what a single click in the view selects (the whole of the lowest-level part file a body came from).
//
// Worked out from the source's definition alone (no build): its bodies in the order its build lists them (each stored-body
// feature's bodies, feature by feature; each placed once per instance of its component, instances in expandInstances'
// order), checked body for body against the names the insert holds. A source that has changed since it was brought in, or
// holds what the order can't be read from (a standard part placed as a component, say), gives no tree: the insert's bodies
// stay a flat list under it, as before.

#include "cc/doc/Definition.h"

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace cc::doc {

struct PartNode {
    // Within the insert: the source's occurrence path ("o3", "o1/o2"), "#" where it goes into a rigid insert inside it
    // ("o1#o4": occurrence o4 of what o1 shows). Unique within the tree.
    std::string path;
    std::string name;        // the occurrence's name
    std::string file;        // the design it shows (an inserted part / sub-assembly's file, as found now), "" for its own
    bool assembly = false;   // `file` is an assembly: what's in it are its children
    int parent = -1;         // node index; -1: a root
    std::vector<int> children;
    std::vector<int> bodies; // insert body indices that are this node's own (a part's bodies)
};

struct PartTree {
    std::vector<PartNode> nodes;
    std::vector<int> roots;
    std::vector<int> nodeOf;   // per insert body index: the deepest node it belongs to (-1: none)
    // Every insert body index under a node (its own, then its children's).
    std::vector<int> bodiesUnder(int node) const;
    // Node indices from a root down to the body's deepest node; empty for none.
    std::vector<int> chain(int body) const;
    int find(const std::string& path) const;   // -1: none
};
using PartTreePtr = std::shared_ptr<const PartTree>;

// The tree of `source` (an assembly's definition, read from `sourcePath`), for an insert holding `names` (its bodies' names,
// in order). Nested rigid inserts of assemblies are read from their files (cached). Null when it can't be worked out.
PartTreePtr buildPartTree(const Definition& source, const std::filesystem::path& sourcePath, const std::vector<std::string>& names);

// An insert feature's tree (an external_design whose source is an assembly: ".cca"): its source file read (`docPath` the
// file of the design holding it, for a relative source) and kept per file version, so it's read once. Reads files: call it
// off the window's thread. Null for a part, a file that can't be read or a tree that doesn't fit the insert's bodies.
PartTreePtr partTreeOf(const FeatureDef& insert, const std::filesystem::path& docPath);
// The same, only if already worked out (never reads a file): what the window asks.
PartTreePtr knownPartTree(const FeatureDef& insert, const std::filesystem::path& docPath);
// Whether it has been worked out (to a tree or to none).
bool partTreeKnown(const FeatureDef& insert, const std::filesystem::path& docPath);
// Is this an insert a tree is worked out for (an external_design of an assembly file)?
bool mayHavePartTree(const FeatureDef& f);

// "<feature id>.b<k>": the stored-body feature and the index k; false for any other body id.
bool storedBodyIndex(const std::string& bodyId, std::string& feature, int& index);

} // namespace cc::doc
