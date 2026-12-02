#pragma once

// Contact sets (Fusion's Enable Contact Sets, SolidWorks' collision detection): parts in a set stop when they run into
// each other while they're driven or dragged. LiveAssembly consults one after each step, and takes back a step that
// made two parts cross. Stored in the design: op contact.set {"enabled": bool, "occurrences": [paths] (empty: all)}.

#include "cc/assembly/Solver.h"

#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace cc::doc {

struct RegenResult;
struct ContactMesh;

class ContactSet {
public:
    // The placed bodies of `paths` (empty: every occurrence), their triangles readied for testing.
    ContactSet(const RegenResult& result, const std::vector<std::string>& paths);
    ~ContactSet();

    // Pairs that overlap in these poses are left alone from here on (or nothing touching could ever move).
    void baseline(const std::vector<cc::assembly::Xform>& poses);
    // Does anything that moved (`changed`: instances) now cross something it didn't?
    bool collides(const std::vector<cc::assembly::Xform>& poses, const std::vector<int>& changed) const;
    bool empty() const { return m_parts.empty(); }

private:
    struct Part {
        int instance;
        std::shared_ptr<const ContactMesh> mesh;
    };
    bool pairCrosses(const Part& a, const Part& b, const std::vector<cc::assembly::Xform>& poses) const;
    std::vector<Part> m_parts;
    std::set<std::pair<size_t, size_t>> m_ignored;
    double m_slack = 1e-6;
};

} // namespace cc::doc
