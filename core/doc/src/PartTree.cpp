#include "cc/doc/PartTree.h"

#include "cc/doc/Assembly.h"
#include "cc/doc/Document.h"
#include "cc/doc/Feature.h"
#include "cc/doc/Project.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <map>
#include <mutex>
#include <unordered_map>

namespace fs = std::filesystem;

namespace cc::doc {

std::vector<int> PartTree::bodiesUnder(int node) const
{
    std::vector<int> out;
    if (node < 0 || size_t(node) >= nodes.size())
        return out;
    std::vector<int> stack{node};
    while (!stack.empty()) {
        const int n = stack.back();
        stack.pop_back();
        const PartNode& p = nodes[size_t(n)];
        out.insert(out.end(), p.bodies.begin(), p.bodies.end());
        for (auto it = p.children.rbegin(); it != p.children.rend(); ++it)
            stack.push_back(*it);
    }
    return out;
}

std::vector<int> PartTree::chain(int body) const
{
    std::vector<int> out;
    if (body < 0 || size_t(body) >= nodeOf.size())
        return out;
    for (int n = nodeOf[size_t(body)]; n >= 0 && out.size() < 64; n = nodes[size_t(n)].parent)
        out.push_back(n);
    std::reverse(out.begin(), out.end());
    return out;
}

int PartTree::find(const std::string& path) const
{
    for (size_t i = 0; i < nodes.size(); ++i)
        if (nodes[i].path == path)
            return int(i);
    return -1;
}

bool storedBodyIndex(const std::string& bodyId, std::string& feature, int& index)
{
    const size_t at = bodyId.rfind(".b");
    if (at == std::string::npos || at == 0 || at + 2 >= bodyId.size())
        return false;
    int k = 0;
    for (size_t i = at + 2; i < bodyId.size(); ++i) {
        if (bodyId[i] < '0' || bodyId[i] > '9' || k > 100000000)
            return false;
        k = k * 10 + (bodyId[i] - '0');
    }
    feature = bodyId.substr(0, at);
    index = k;
    return true;
}

namespace {

bool storesBodies(const std::string& type)
{
    return type == "external_design" || type == "base_feature" || type == "derive";
}

bool isAssemblyFile(const std::string& file)
{
    return file.size() > 4 && (file.compare(file.size() - 4, 4, ".cca") == 0 || file.compare(file.size() - 4, 4, ".CCA") == 0);
}

// What an insert's own snapshot is, without reading anything: the cache's key.
std::string treeKey(const FeatureDef& f)
{
    const size_t n = f.data.is_object() && f.data.contains("bodies") && f.data["bodies"].is_array() ? f.data["bodies"].size() : 0;
    return f.data.value("source", std::string()) + "|" + (f.data.contains("relative") && f.data["relative"].is_string()
                                                               ? f.data["relative"].get<std::string>() : std::string()) +
           "|" + f.data.value("version", std::string()) + "|" + std::to_string(n);
}

std::mutex g_treesMutex;
std::unordered_map<std::string, PartTreePtr> g_trees;   // key -> tree (null: worked out, none)

thread_local int t_depth = 0;

} // namespace

bool mayHavePartTree(const FeatureDef& f)
{
    return f.type == "external_design" && f.data.is_object() && !f.data.contains("flexible") &&
           isAssemblyFile(f.data.value("source", std::string())) && f.data.contains("bodies") && f.data["bodies"].is_array();
}

PartTreePtr buildPartTree(const Definition& def, const fs::path& sourcePath, const std::vector<std::string>& names)
{
    const AssemblyPtr placed = storedPlacement(def);
    if (!placed)
        return nullptr;
    const Assembly& a = *placed;
    const std::vector<char> inBranch = def.branchMask();
    const int active = def.activeCount();

    // Each body as the build lists it: the feature's bodies in turn, each once per instance of its component.
    struct Entry {
        int instance;
        size_t feature;   // index in def.features
        int k;
    };
    std::vector<Entry> entries;
    entries.reserve(names.size());
    for (size_t i = 0; i < def.features.size(); ++i) {
        const FeatureDef& f = *def.features[i];
        if (f.suppressed || int(i) >= active || (i < inBranch.size() && !inBranch[i]))
            continue;
        if (storesBodies(f.type)) {
            if (!f.data.is_object() || !f.data.contains("bodies") || !f.data["bodies"].is_array())
                return nullptr;
            const auto inst = a.ofComponent.find(f.component);
            if (inst == a.ofComponent.end())
                continue;   // (its component isn't placed: none shown)
            const size_t n = f.data["bodies"].size();
            for (size_t k = 0; k < n; ++k)
                for (const int at : inst->second)
                    entries.push_back({at, i, int(k)});
            continue;
        }
        const FeatureType* ft = findFeatureType(f.type);
        if ((ft && ft->assemblyOnly) || f.type == "plane" || f.type == "axis" || f.type == "point" || f.type == "joint_origin" ||
            f.type == "sketch" || f.type == "helix" || (f.type == "projected_curve" || f.type == "curve") || f.type == "canvas" || f.type == "decal" || f.type == "copy_component")
            continue;
        return nullptr;   // (something whose bodies can't be counted without building it)
    }
    if (entries.size() != names.size())
        return nullptr;
    for (size_t e = 0; e < entries.size(); ++e) {
        const FeatureDef& f = *def.features[entries[e].feature];
        const std::string id = f.id + ".b" + std::to_string(entries[e].k);
        const auto renamed = def.bodyNames.find(id);
        const std::string name = renamed != def.bodyNames.end() ? renamed->second
                                                                : f.data["bodies"][size_t(entries[e].k)].value("name", std::string());
        if (name != names[e])
            return nullptr;
    }

    auto tree = std::make_shared<PartTree>();
    std::map<std::string, const Occurrence*> occurrence;
    for (const Occurrence& o : def.occurrences)
        occurrence[o.id] = &o;
    // What each component shows: its (first) stored-body feature, an inserted design's file.
    std::map<std::string, const FeatureDef*> shows;
    for (size_t i = 0; i < def.features.size(); ++i) {
        const FeatureDef& f = *def.features[i];
        if (storesBodies(f.type) && !f.suppressed && int(i) < active && !shows.count(f.component))
            shows[f.component] = &f;
    }
    std::vector<int> nodeOfInstance(a.instances.size(), -1);
    // A nested rigid insert's tree, and where its copy for each instance starts.
    std::map<std::string, PartTreePtr> nested;   // feature id ->
    std::map<std::pair<int, std::string>, int> graftAt;   // (instance, feature id) -> first node of its copy
    for (size_t i = 1; i < a.instances.size(); ++i) {
        const AssemblyInstance& in = a.instances[i];
        PartNode node;
        node.path = in.path;
        const auto o = occurrence.find(in.occurrence);
        node.name = o != occurrence.end() ? o->second->name : in.occurrence;
        node.parent = in.parent > 0 ? nodeOfInstance[size_t(in.parent)] : -1;
        const auto s = shows.find(in.component);
        const FeatureDef* src = s != shows.end() ? s->second : nullptr;
        if (src && src->type == "external_design") {
            node.file = referenceSourcePath(src->data, sourcePath).generic_string();
            node.assembly = isAssemblyFile(node.file) || isAssemblyFile(src->data.value("source", std::string()));
        }
        nodeOfInstance[i] = int(tree->nodes.size());
        tree->nodes.push_back(std::move(node));
        if (src && mayHavePartTree(*src)) {
            auto it = nested.find(src->id);
            if (it == nested.end())
                it = nested.emplace(src->id, partTreeOf(*src, sourcePath)).first;
            if (const PartTreePtr& t = it->second) {
                const int base = int(tree->nodes.size());
                graftAt[{int(i), src->id}] = base;
                for (const PartNode& nn : t->nodes) {
                    PartNode copy = nn;
                    copy.path = in.path + "#" + nn.path;
                    copy.parent = nn.parent < 0 ? nodeOfInstance[i] : base + nn.parent;
                    copy.children.clear();
                    copy.bodies.clear();
                    tree->nodes.push_back(std::move(copy));
                }
            }
        }
    }
    tree->nodeOf.assign(entries.size(), -1);
    for (size_t e = 0; e < entries.size(); ++e) {
        const Entry& en = entries[e];
        int node = en.instance > 0 ? nodeOfInstance[size_t(en.instance)] : -1;
        const FeatureDef& f = *def.features[en.feature];
        if (const auto g = graftAt.find({en.instance, f.id}); g != graftAt.end()) {
            const PartTreePtr& t = nested[f.id];
            if (t && size_t(en.k) < t->nodeOf.size() && t->nodeOf[size_t(en.k)] >= 0)
                node = g->second + t->nodeOf[size_t(en.k)];
        }
        tree->nodeOf[e] = node;
        if (node >= 0)
            tree->nodes[size_t(node)].bodies.push_back(int(e));
    }
    for (size_t n = 0; n < tree->nodes.size(); ++n) {
        const int p = tree->nodes[n].parent;
        if (p < 0)
            tree->roots.push_back(int(n));
        else
            tree->nodes[size_t(p)].children.push_back(int(n));
    }
    return tree;
}

PartTreePtr knownPartTree(const FeatureDef& insert, const fs::path&)
{
    if (!mayHavePartTree(insert))
        return nullptr;
    std::lock_guard lock(g_treesMutex);
    const auto it = g_trees.find(treeKey(insert));
    return it == g_trees.end() ? nullptr : it->second;
}

bool partTreeKnown(const FeatureDef& insert, const fs::path&)
{
    if (!mayHavePartTree(insert))
        return true;
    std::lock_guard lock(g_treesMutex);
    return g_trees.count(treeKey(insert)) > 0;
}

PartTreePtr partTreeOf(const FeatureDef& insert, const fs::path& docPath)
{
    if (!mayHavePartTree(insert))
        return nullptr;
    const std::string key = treeKey(insert);
    {
        std::lock_guard lock(g_treesMutex);
        if (const auto it = g_trees.find(key); it != g_trees.end())
            return it->second;
    }
    if (t_depth > 8)
        return nullptr;   // (a design can't hold itself; this deep, something's wrong)
    ++t_depth;
    struct Leave {
        ~Leave() { --t_depth; }
    } leave;
    PartTreePtr tree;
    try {
        const fs::path source = referenceSourcePath(insert.data, docPath);
        std::error_code ec;
        if (fs::exists(source, ec)) {
            const auto def = Document::readDefinition(source);
            std::vector<std::string> names;
            for (const Json& b : insert.data["bodies"])
                names.push_back(b.is_object() ? b.value("name", std::string()) : std::string());
            tree = buildPartTree(*def, source, names);
            if (!tree)
                spdlog::info("parts of {}: its file doesn't match the {} bodies held (changed since it was brought in?): listed flat",
                             source.filename().string(), names.size());
        }
    } catch (const std::exception& e) {
        spdlog::info("parts of {}: {}", insert.name, e.what());
        tree = nullptr;
    }
    std::lock_guard lock(g_treesMutex);
    g_trees[key] = tree;
    return tree;
}

} // namespace cc::doc
