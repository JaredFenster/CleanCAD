#include "cc/doc/Exchange.h"

#include "cc/doc/Assembly.h"
#include "cc/doc/Definition.h"
#include "cc/doc/Materials.h"
#include "cc/doc/Appearance.h"
#include "cc/doc/Naming.h"
#include "cc/doc/Project.h"
#include "cc/doc/Regen.h"

#include <TopLoc_Location.hxx>
#include <gp_Trsf.hxx>

#include <algorithm>
#include <array>
#include <fstream>
#include <functional>
#include <map>
#include <set>
#include <unordered_map>
#include <string_view>

namespace fs = std::filesystem;

namespace cc::doc {

cc::kernel::SimplifyOptions simplifyOptions(const Json& spec)
{
    cc::kernel::SimplifyOptions o;
    if (spec.is_null() || (spec.is_boolean() && spec.get<bool>()) || (spec.is_string() && spec == "default"))
        return o;
    if (spec.is_string() && spec == "hidden") {
        o.detail = false;
        return o;
    }
    if (!spec.is_object())
        throw OpError("'simplify': true, \"default\", \"hidden\" or {\"hidden\", \"detail\", \"fillet_max\", \"hole_max\", \"threads\", "
                      "\"face_area\", \"max_volume_change\", \"thread_volume_max\", \"seconds\", \"total_seconds\"}");
    for (auto it = spec.begin(); it != spec.end(); ++it) {
        const std::string& k = it.key();
        const Json& v = it.value();
        const auto number = [&]() {
            if (!v.is_number() || v.get<double>() < 0)
                throw OpError("'simplify': '" + k + "' is a number, 0 or more");
            return v.get<double>();
        };
        const auto flag = [&]() {
            if (!v.is_boolean())
                throw OpError("'simplify': '" + k + "' is true or false");
            return v.get<bool>();
        };
        if (k == "hidden")
            o.hidden = flag();
        else if (k == "detail")
            o.detail = flag();
        else if (k == "threads")
            o.threads = flag();
        else if (k == "fillet_max")
            o.filletMax = number();
        else if (k == "hole_max")
            o.holeMax = number();
        else if (k == "face_area")
            o.faceArea = number();
        else if (k == "max_volume_change")
            o.maxVolumeChange = number();
        else if (k == "thread_volume_max")
            o.threadVolumeMax = number();
        else if (k == "seconds")
            o.seconds = number();
        else if (k == "total_seconds")
            o.totalSeconds = number();
        else
            throw OpError("'simplify': no option '" + k + "'");
    }
    return o;
}

Json simplifyReportJson(const cc::kernel::SimplifyReport& r)
{
    return {{"bodies_in", r.bodiesIn},
            {"bodies_out", r.bodiesOut},
            {"hidden", r.hidden},
            {"faces_in", r.facesIn},
            {"faces_out", r.facesOut},
            {"removed", {{"fillets", r.removedFillets}, {"holes", r.removedHoles}, {"threads", r.removedThreads}, {"small", r.removedSmall}}},
            {"groups_failed", r.groupsFailed},
            {"ms", r.ms},
            {"notes", r.notes}};
}

Json simplifyStoredBodies(const Json& bodies, const Json& spec, Json& report)
{
    const cc::kernel::SimplifyOptions o = simplifyOptions(spec);
    std::vector<TopoDS_Shape> shapes;
    for (const Json& b : bodies)
        shapes.push_back(cc::kernel::shapeFromBlob(b.at("shape").get<std::string>()));
    const std::vector<TopoDS_Shape> before = shapes;
    std::vector<char> keep;
    const cc::kernel::SimplifyReport r = cc::kernel::simplifyBodies(shapes, keep, o);
    report = simplifyReportJson(r);
    Json out = Json::array();
    for (size_t i = 0; i < shapes.size(); ++i) {
        if (!keep[i])
            continue;
        Json b = bodies[i];
        if (!shapes[i].IsSame(before[i])) {
            b["shape"] = cc::kernel::shapeToBlob(shapes[i]);
            b.erase("face_names");   // (its faces aren't the ones named any more)
            b.erase("faces");
            b.erase("face_surfaces");
            b.erase("decals");
        }
        out.push_back(std::move(b));
    }
    return out;
}

Json prepareImport(const fs::path& path, double scale, const Json& opts)
{
    cc::kernel::ImportOptions options;
    options.scale = scale;
    options.colors = opts.value("colors", true);
    const auto imported = cc::kernel::importFile(path, options);
    Json bodies = Json::array();
    for (const cc::kernel::ImportedBody& b : imported) {
        Json j = {{"shape", cc::kernel::shapeToBlob(b.shape)}};
        if (!b.name.empty())
            j["name"] = b.name;
        if (b.color)
            j["color"] = *b.color;
        bodies.push_back(std::move(j));
    }
    Json out{{"bodies", std::move(bodies)}, {"source", path.filename().string()}};
    if (opts.contains("simplify") && !opts["simplify"].is_null() && opts["simplify"] != false) {
        Json report;
        Json light = simplifyStoredBodies(out["bodies"], opts["simplify"], report);
        out["full"] = std::move(out["bodies"]);
        out["bodies"] = std::move(light);
        out["simplified"] = std::move(report);
    }
    return out;
}

namespace {
// The light bodies and the file's own: "<name> (full)" suppressed (never built here), then the light one. {light, full} ids.
std::pair<std::string, std::string> addLightAndFull(Document& doc, const std::string& name, const Json& light, const Json& full,
                                                    const Json& source, const Json& report, const std::string& component)
{
    std::string fullName = name + " (full)";
    for (int n = 2; doc.definition()->sameName(fullName, false); ++n)
        fullName = name + " (full) " + std::to_string(n);
    Json fullAdd{{"type", "base_feature"}, {"name", fullName}, {"data", {{"bodies", full}, {"source", source}}}, {"name_bodies", true}};
    Json lightAdd{{"type", "base_feature"}, {"name", name}, {"data", {{"bodies", light}, {"source", source}, {"simplified", report}}},
                  {"name_bodies", true}};
    if (!component.empty()) {
        fullAdd["component"] = component;
        lightAdd["component"] = component;
    }
    const std::string fullId = doc.apply("feature.add", fullAdd).at("id").get<std::string>();
    doc.apply("feature.suppress", {{"feature", fullId}, {"suppressed", true}});
    const std::string lightId = doc.apply("feature.add", lightAdd).at("id").get<std::string>();
    return {lightId, fullId};
}
// "Default" (the light ones, active) and "Full" (the files' own), when the design has no configurations yet.
void addFullConfigurations(Document& doc, const std::vector<std::pair<std::string, std::string>>& pairs)
{
    if (pairs.empty() || !doc.definition()->configurations.empty())
        return;
    Json light = Json::object(), full = Json::object();
    for (const auto& [l, f] : pairs) {
        light[l] = false;
        light[f] = true;
        full[l] = true;
        full[f] = false;
    }
    doc.apply("config.add", {{"name", "Default"}, {"suppress", light}, {"description", "Simplified for assemblies"}});
    doc.apply("config.add", {{"name", "Full"}, {"suppress", full}, {"description", "As the file has it"}});
}
} // namespace

Json applyImport(Document& doc, const Json& prepared, const std::string& name)
{
    std::string featureName = name;
    if (featureName.empty()) {
        featureName = fs::path(prepared.value("source", std::string("Imported"))).stem().string();
        // A name the design doesn't have yet (the same file brought in twice).
        const auto taken = [&](const std::string& n) {
            for (const FeaturePtr& f : doc.definition()->features)
                if (f->name == n)
                    return true;
            return false;
        };
        std::string candidate = featureName;
        for (int k = 2; taken(candidate); ++k)
            candidate = featureName + " " + std::to_string(k);
        featureName = candidate;
    }
    Json ids = Json::array();
    if (prepared.contains("full")) {
        const Document::RegenHold hold(doc);
        doc.beginTransaction("Import " + prepared.value("source", std::string("file")) + " simplified");
        try {
            const auto [light, full] = addLightAndFull(doc, featureName, prepared["bodies"], prepared["full"], prepared.value("source", Json()),
                                                       prepared.value("simplified", Json()), {});
            addFullConfigurations(doc, {{light, full}});
            for (size_t k = 0; k < prepared["bodies"].size(); ++k)
                ids.push_back(light + ".b" + std::to_string(k));
            doc.commitTransaction();
            const FeaturePtr ff = doc.definition()->feature(full);
            return {{"feature", featureName}, {"bodies", ids}, {"full_feature", ff ? ff->name : full},
                    {"simplified", prepared.value("simplified", Json())}};
        } catch (...) {
            doc.abortTransaction();
            throw;
        }
    }
    doc.beginTransaction("Import " + prepared.value("source", std::string("file")));
    try {
        // (its bodies' names and colours in the same op: an op a body, each waiting for a rebuild, took a STEP of a thousand
        // bodies minutes to come in)
        const Json added = doc.apply("feature.add", {{"type", "base_feature"}, {"name", featureName}, {"data", prepared}, {"name_bodies", true}});
        const std::string id = added.at("id").get<std::string>();
        for (size_t k = 0; k < prepared["bodies"].size(); ++k)
            ids.push_back(id + ".b" + std::to_string(k));
        doc.commitTransaction();
    } catch (...) {
        doc.abortTransaction();
        throw;
    }
    return {{"feature", featureName}, {"bodies", ids}};
}

// ---- A STEP's product tree as components (applyImportAssembly)

Json prepareImportAssembly(const fs::path& path, const Json& opts)
{
    const cc::kernel::StepAssembly a = cc::kernel::readStepAssembly(path, opts.value("colors", true));
    const bool simplify = opts.contains("simplify") && !opts["simplify"].is_null() && opts["simplify"] != false;
    Json reports = Json::array();
    const auto instance = [](const cc::kernel::StepInstance& i) {
        Json j{{"product", i.product}, {"transform", i.transform}};
        if (!i.name.empty())
            j["name"] = i.name;
        return j;
    };
    Json products = Json::array();
    for (const cc::kernel::StepProduct& p : a.products) {
        Json bodies = Json::array(), children = Json::array();
        for (const cc::kernel::ImportedBody& b : p.bodies) {
            Json j{{"shape", cc::kernel::shapeToBlob(b.shape)}};
            if (!b.name.empty())
                j["name"] = b.name;
            if (b.color)
                j["color"] = *b.color;
            bodies.push_back(std::move(j));
        }
        for (const cc::kernel::StepInstance& c : p.children)
            children.push_back(instance(c));
        Json product{{"name", p.name}, {"assembly", p.assembly}, {"bodies", std::move(bodies)}, {"children", std::move(children)}};
        if (simplify && !product["bodies"].empty()) {
            Json report;
            Json light = simplifyStoredBodies(product["bodies"], opts["simplify"], report);
            product["full_bodies"] = std::move(product["bodies"]);
            product["bodies"] = std::move(light);
            product["simplified"] = report;
            reports.push_back(std::move(report));
        }
        products.push_back(std::move(product));
    }
    Json roots = Json::array();
    for (const cc::kernel::StepInstance& r : a.roots)
        roots.push_back(instance(r));
    Json out{{"source", path.filename().string()}, {"source_path", path.generic_string()}, {"products", std::move(products)},
             {"roots", std::move(roots)}};
    if (simplify) {
        Json total{{"faces_in", 0.0}, {"faces_out", 0.0}, {"bodies_in", 0.0}, {"bodies_out", 0.0}, {"hidden", 0.0}, {"ms", 0.0}};
        for (const Json& r : reports)
            for (auto it = total.begin(); it != total.end(); ++it)
                it.value() = it.value().get<double>() + r.value(it.key(), 0.0);
        out["simplified"] = std::move(total);
    }
    return out;
}

bool stepHasAssembly(const fs::path& path)
{
    std::ifstream in(path, std::ios::binary);
    static const std::string kWord = "NEXT_ASSEMBLY_USAGE_OCCURRENCE";
    std::string carry;
    std::vector<char> buffer(1 << 20);
    while (in) {
        in.read(buffer.data(), std::streamsize(buffer.size()));
        const std::string chunk = carry + std::string(buffer.data(), size_t(in.gcount()));
        if (chunk.find(kWord) != std::string::npos)
            return true;
        carry = chunk.size() > kWord.size() ? chunk.substr(chunk.size() - kWord.size()) : chunk;
    }
    return false;
}

namespace {

using Matrix = std::array<double, 12>;
Matrix compose(const Matrix& a, const Matrix& b)   // a * b, row-major 3x4
{
    Matrix m{};
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 4; ++c) {
            double v = 0;
            for (int k = 0; k < 3; ++k)
                v += a[size_t(r * 4 + k)] * b[size_t(k * 4 + c)];
            m[size_t(r * 4 + c)] = v + (c == 3 ? a[size_t(r * 4 + 3)] : 0.0);
        }
    }
    return m;
}

// A name a file can have on every system.
std::string fileSafe(std::string s)
{
    for (char& c : s)
        if (std::string_view("<>:\"/\\|?*").find(c) != std::string_view::npos || static_cast<unsigned char>(c) < 32)
            c = '_';
    while (!s.empty() && (s.back() == ' ' || s.back() == '.'))
        s.pop_back();
    return s.empty() ? std::string("Part") : s;
}

std::string productName(const Json& products, int p)
{
    const std::string n = products.at(size_t(p)).value("name", std::string());
    return n.empty() ? std::string("Part") : n;
}

} // namespace

fs::path importPartsFolder(const Document& doc, const Json& options)
{
    const fs::path folder = options.contains("folder") ? fs::path(options["folder"].get<std::string>()) : doc.path().parent_path();
    if (folder.empty())
        throw OpError("an assembly's parts are written as files beside it: save it first, or give 'folder'");
    return folder;
}

Json writeImportParts(Json prepared, const fs::path& folder)
{
    std::error_code ec;
    fs::create_directories(folder, ec);
    if (!fs::is_directory(folder, ec))
        throw OpError("'folder': can't write to " + folder.string());
    Json& products = prepared.at("products");
    std::set<std::string> written;
    for (size_t p = 0; p < products.size(); ++p) {
        Json& product = products[p];
        if (product.value("assembly", false) || product.contains("insert") || product.value("bodies", Json::array()).empty())
            continue;
        const std::string name = productName(products, int(p));
        const std::string base = fileSafe(name);
        fs::path file = folder / (base + ".ccd");
        for (int n = 2; written.count(file.generic_string()) || fs::exists(file, ec); ++n)
            file = folder / (base + " (" + std::to_string(n) + ").ccd");   // (what's there already is never overwritten)
        written.insert(file.generic_string());
        // Its bodies as a base feature, its state kept in the file, so the insert reads it as built.
        Document part(name, "part");
        if (product.contains("full_bodies")) {
            const auto pair = addLightAndFull(part, name, product.at("bodies"), product.at("full_bodies"), prepared.value("source", std::string()),
                                              product.value("simplified", Json()), {});
            addFullConfigurations(part, {pair});
            product.erase("full_bodies");
        } else {
            part.apply("feature.add", {{"type", "base_feature"},
                                       {"name", name},
                                       {"data", {{"bodies", product.at("bodies")}, {"source", prepared.value("source", std::string())}}},
                                       {"name_bodies", true}});
        }
        (void)part.result(true);
        part.save(file);
        product["file"] = file.generic_string();
        product["insert"] = prepareExternal(file);   // (read from what the save kept: nothing built again)
        product.erase("bodies");   // (in its file now)
    }
    prepared["parts_written"] = true;
    return prepared;
}

Json applyImportAssembly(Document& doc, const Json& given, const Json& options)
{
    const bool assembly = doc.definition()->isAssembly();
    // An assembly holds no bodies: each part is a file of its own beside it, inserted (written here unless written already,
    // off the window's thread, by writeImportParts).
    Json written;
    if (assembly && !given.value("parts_written", false))
        written = writeImportParts(given, importPartsFolder(doc, options));
    const Json& prepared = written.is_null() ? given : written;
    const Json& products = prepared.at("products");
    const Json& roots = prepared.at("roots");
    const auto productName = [&](int p) { return cc::doc::productName(products, p); };
    const auto uniqueComponent = [&](const std::string& wanted) {
        std::string name = wanted;
        for (int n = 2; doc.definition()->component(name); ++n)
            name = wanted + " (" + std::to_string(n) + ")";
        return name;
    };
    const auto uniqueFeature = [&](const std::string& wanted) {
        std::string name = wanted;
        for (int n = 2; doc.definition()->sameName(name, false); ++n)
            name = wanted + " " + std::to_string(n);
        return name;
    };
    std::map<int, std::string> componentOf;   // a product -> its component here (its instances share it)
    std::vector<std::pair<std::string, std::string>> pairs;   // simplified: {light, full} base features
    Json files = Json::array();
    for (const Json& product : products)
        if (product.contains("file"))
            files.push_back(product["file"]);
    // An instance of a product under a component here: the product's component made the first time, placed again after.
    std::function<Json(const Json&, const std::string&, const Matrix&, const std::string&, bool)> place =
        [&](const Json& inst, const std::string& parent, const Matrix& at, const std::string& nameOverride, bool grounded) -> Json {
        const int p = inst.at("product").get<int>();
        const Json& product = products.at(size_t(p));
        const std::string occName = !nameOverride.empty() ? nameOverride : inst.value("name", std::string());
        Json transform = Json::array();
        for (double v : at)
            transform.push_back(v);
        if (const auto it = componentOf.find(p); it != componentOf.end()) {
            Json args{{"component", it->second}, {"parent", parent}, {"transform", transform}, {"grounded", grounded}};
            if (!occName.empty())
                args["name"] = occName;
            const Json placed = doc.apply("occurrence.add", args);
            return {{"component", it->second}, {"occurrence", placed.at("id")}, {"path", placed.at("path")}};
        }
        const bool sub = product.value("assembly", false);
        const bool empty = !product.contains("insert") && product.value("bodies", Json::array()).empty();
        if (assembly && !sub && !empty) {
            // A part: its file, inserted (the next instances are more occurrences of it).
            Json opts{{"name", occName.empty() ? productName(p) : occName}, {"parent", parent}, {"transform", transform}, {"grounded", grounded}};
            const Json r = applyInsert(doc, product.at("insert"), opts);
            componentOf[p] = r.at("component").get<std::string>();
            return {{"component", r.at("component")}, {"occurrence", r.at("occurrence")}, {"path", r.at("path")}};
        }
        Json create{{"name", uniqueComponent(productName(p))}, {"parent", parent}, {"transform", transform}, {"grounded", grounded}};
        if (!occName.empty())
            create["occurrence_name"] = occName;
        const Json made = doc.apply("component.create", create);
        const std::string id = made.at("id").get<std::string>();
        componentOf[p] = id;
        if (sub) {
            for (const Json& child : product.at("children")) {
                Matrix m{};
                for (size_t k = 0; k < 12; ++k)
                    m[k] = child.at("transform").at(k).get<double>();
                place(child, id, m, {}, false);
            }
        } else if (!empty && product.contains("full_bodies")) {
            pairs.push_back(addLightAndFull(doc, uniqueFeature(productName(p)), product.at("bodies"), product.at("full_bodies"),
                                            prepared.value("source", std::string()), product.value("simplified", Json()), id));
        } else if (!empty) {
            doc.apply("feature.add", {{"type", "base_feature"},
                                      {"name", uniqueFeature(productName(p))},
                                      {"component", id},
                                      {"data", {{"bodies", product.at("bodies")}, {"source", prepared.value("source", std::string())}}},
                                      {"name_bodies", true}});
        }
        return {{"component", id}, {"occurrence", made.at("occurrence")}, {"path", made.at("path")}};
    };
    Matrix at{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
    if (options.contains("transform")) {
        try {
            at = toTransform(parseTransform(options["transform"], "transform"));   // (any form an occurrence takes)
        } catch (const std::exception& e) {
            throw OpError(e.what());
        }
    }
    const std::string active = doc.definition()->activeComponent;
    const std::string label = "Import " + prepared.value("source", std::string("STEP")) + " as an assembly";
    const std::string name = options.value("name", std::string());
    const bool grounded = options.value("grounded", false);
    const Document::RegenHold hold(doc);
    doc.beginTransaction(label);
    try {
        Json top;
        if (roots.size() == 1) {
            // Its one top product is the component that comes in.
            const Json& root = roots[0];
            Matrix m{};
            for (size_t k = 0; k < 12; ++k)
                m[k] = root.at("transform").at(k).get<double>();
            top = place(root, active, compose(at, m), name, grounded);
        } else {
            // Several: under one component named for the file.
            const std::string wrapper = !name.empty() ? name : fs::path(prepared.value("source", std::string("Import"))).stem().string();
            Json transform = Json::array();
            for (double v : at)
                transform.push_back(v);
            const Json made = doc.apply("component.create",
                                        {{"name", uniqueComponent(wrapper)}, {"parent", active}, {"transform", transform}, {"grounded", grounded}});
            const std::string id = made.at("id").get<std::string>();
            for (const Json& root : roots) {
                Matrix m{};
                for (size_t k = 0; k < 12; ++k)
                    m[k] = root.at("transform").at(k).get<double>();
                place(root, id, m, {}, false);
            }
            top = {{"component", id}, {"occurrence", made.at("occurrence")}, {"path", made.at("path")}};
        }
        if (doc.definition()->activeComponent != active)
            doc.apply("component.activate", {{"component", active}});
        addFullConfigurations(doc, pairs);
        doc.commitTransaction();
        Json components = Json::object();
        for (const auto& [p, c] : componentOf)
            components[c] = productName(p);
        top["components"] = std::move(components);
        top["products"] = products.size();
        top["files"] = std::move(files);
        if (prepared.contains("simplified"))
            top["simplified"] = prepared["simplified"];
        return top;
    } catch (...) {
        doc.abortTransaction();
        throw;
    }
}

cc::kernel::StepAssembly stepAssemblyOf(const RegenResult& r)
{
    if (!r.finalState || !r.definition)
        throw OpError("the design hasn't built yet");
    const Definition& def = *r.definition;
    cc::kernel::StepAssembly out;
    std::map<std::string, int> productOf;   // component id ("" the root) -> its product
    const auto lookOf = [&](const Body& b) -> std::optional<std::string> {
        if (const auto look = def.bodyAppearance.find(b.id); look != def.bodyAppearance.end())
            return look->second.color;
        if (!b.look.empty())
            return b.look;
        return std::nullopt;
    };
    std::function<int(const std::string&)> product = [&](const std::string& comp) -> int {
        if (const auto it = productOf.find(comp); it != productOf.end())
            return it->second;
        const int index = int(out.products.size());
        productOf[comp] = index;
        out.products.emplace_back();
        const Component* c = comp.empty() ? nullptr : def.component(comp);
        const std::string name = c ? c->name : def.name;
        std::vector<cc::kernel::ImportedBody> bodies;
        for (const auto& b : r.finalState->bodies) {
            if (!b || b->shape.IsNull() || b->owner != comp)
                continue;
            cc::kernel::ImportedBody e;
            const auto named = def.bodyNames.find(b->id);
            e.name = named != def.bodyNames.end() ? named->second : b->name;
            e.shape = b->shape;
            e.color = lookOf(*b);
            bodies.push_back(std::move(e));
        }
        std::vector<cc::kernel::StepInstance> children;
        if (r.assembly) {
            const auto placed = r.assembly->ofComponent.find(comp);
            const int at = placed == r.assembly->ofComponent.end() || placed->second.empty() ? -1 : placed->second.front();
            for (const Occurrence& o : def.occurrences) {
                if (o.parent != comp || at < 0)
                    continue;
                const std::string& base = r.assembly->instances[size_t(at)].path;
                const int i = r.assembly->instanceOf(base.empty() ? o.id : base + "/" + o.id);
                if (i < 0)
                    continue;
                cc::kernel::StepInstance inst;
                inst.product = product(o.component);
                inst.name = o.name;
                inst.transform = toTransform(r.assembly->poses[size_t(at)].inverse() * r.assembly->poses[size_t(i)]);   // (as solved)
                children.push_back(std::move(inst));
            }
        }
        cc::kernel::StepProduct& p = out.products[size_t(index)];   // (after the recursion: the vector may have grown)
        p.name = name;
        if (children.empty()) {
            p.bodies = std::move(bodies);
            return index;
        }
        // A STEP product is a part or an assembly: a component with bodies and occurrences holds its bodies as a part of its own.
        p.assembly = true;
        if (!bodies.empty()) {
            cc::kernel::StepProduct own;
            own.name = name + " bodies";
            own.bodies = std::move(bodies);
            out.products.push_back(std::move(own));
            cc::kernel::StepInstance inst;
            inst.product = int(out.products.size()) - 1;
            inst.name = name + " bodies:1";
            children.insert(children.begin(), std::move(inst));
        }
        out.products[size_t(index)].children = std::move(children);
        return index;
    };
    cc::kernel::StepInstance root;
    root.product = product("");
    root.name = def.name;
    out.roots.push_back(root);
    return out;
}

Json freezeBodies(Document& doc, const RegenResult& r, const std::vector<std::string>& bodies, const std::string& name)
{
    if (!r.finalState)
        throw OpError("the design hasn't built yet");
    if (bodies.empty())
        throw OpError("no bodies to freeze");
    Json stored = Json::array();
    for (const std::string& id : bodies) {
        const Body* b = r.finalState->body(id);
        if (!b)
            throw OpError("no body '" + id + "'");
        Json j = {{"shape", cc::kernel::shapeToBlob(b->shape)}};
        const auto named = r.definition->bodyNames.find(id);
        j["name"] = named != r.definition->bodyNames.end() ? named->second : b->name;
        if (const auto look = r.definition->bodyAppearance.find(id); look != r.definition->bodyAppearance.end())
            j["color"] = look->second.color;
        stored.push_back(std::move(j));
    }
    doc.beginTransaction("Create Base Feature");
    try {
        Json added = doc.apply("feature.add", {{"type", "base_feature"}, {"data", {{"bodies", stored}}}, {"name_bodies", true}});
        if (!name.empty())
            doc.apply("feature.rename", {{"feature", added.at("id")}, {"name", name}});
        const std::string id = added.at("id").get<std::string>();
        Json ids = Json::array(), originals = Json::array();
        for (size_t k = 0; k < stored.size(); ++k)
            ids.push_back(id + ".b" + std::to_string(k));
        for (const std::string& o : bodies)
            originals.push_back(o);
        doc.apply("feature.add", {{"type", "remove"}, {"data", {{"bodies", originals}}}});
        doc.commitTransaction();
        return {{"feature", added.at("id")}, {"bodies", ids}};
    } catch (...) {
        doc.abortTransaction();
        throw;
    }
}

std::vector<cc::kernel::ExportBody> exportBodies(const RegenResult& r, const std::vector<std::string>& only)
{
    std::vector<cc::kernel::ExportBody> out;
    if (!r.finalState)
        return out;
    // (Each body found by its id once, and each face appearance resolved once: looked up a body at a time, an assembly of
    // thousands of bodies took ~150 ms here on every save and every update of it.)
    std::unordered_map<std::string, const Body*> byId;
    byId.reserve(r.finalState->bodies.size());
    for (const auto& b : r.finalState->bodies)
        if (b)
            byId.emplace(b->id, b.get());
    std::unordered_map<std::string, std::vector<std::pair<int, std::string>>> faceLooks;   // body -> (face, colour)
    std::unordered_map<std::string, std::map<int, Json>> faceFinishes;
    for (const FaceAppearance& f : r.definition->faceAppearance) {
        const Resolved at = resolveReference(*r.finalState, f.face);
        for (const int t : at.topo) {
            faceLooks[at.body].emplace_back(t, f.look.color);
            faceFinishes[at.body][t] = f.look.surface;
        }
    }
    std::unordered_map<std::string, Json> ownDecals;
    for (const auto& feature : r.definition->features) {
        const auto found = r.finalState->pictures.find(feature->id);
        if (found == r.finalState->pictures.end() || !found->second.isDecal) continue;
        const auto& picture = found->second;
        auto& decals = ownDecals[picture.body];
        if (decals.is_null()) decals = Json::array();
        decals.push_back({{"image", feature->data.at("image")}, {"frame", decalFrame(picture.frame)},
                          {"width", picture.width}, {"height", picture.height}, {"opacity", picture.opacity},
                          {"faces", picture.faceTopo}, {"mapping", feature->data.value("mapping", "planar")}});
    }
    const std::set<std::string> wanted(only.begin(), only.end());
    for (const PlacedBody& p : placedBodies(r)) {
        const auto found = byId.find(p.body);
        const Body* b = found == byId.end() ? nullptr : found->second;
        if (!b || b->shape.IsNull())
            continue;
        if (!wanted.empty() && !wanted.count(b->id))
            continue;
        cc::kernel::ExportBody e;
        const auto named = r.definition->bodyNames.find(b->id);
        e.name = named != r.definition->bodyNames.end() ? named->second : b->name;
        e.id = b->id;
        e.shape = b->shape;
        gp_Trsf placement;
        if (!p.path.empty() && r.assembly) {
            const cc::assembly::Xform x = r.assembly->poses[size_t(p.part)];
            gp_Trsf t;
            t.SetValues(x.r(0, 0), x.r(0, 1), x.r(0, 2), x.p[0], x.r(1, 0), x.r(1, 1), x.r(1, 2), x.p[1], x.r(2, 0), x.r(2, 1),
                        x.r(2, 2), x.p[2]);
            e.shape = b->shape.Moved(TopLoc_Location(t));
            placement = t;
        }
        // Its look as the view shows it: its Appearance, else what it came with, else its material's colour.
        if (const auto look = r.definition->bodyAppearance.find(b->id); look != r.definition->bodyAppearance.end())
            e.color = look->second.color;
        else if (!b->look.empty())
            e.color = b->look;
        else if (const auto mat = r.definition->bodyMaterial.find(b->id); mat != r.definition->bodyMaterial.end())
            if (const Material* m = findMaterial(*r.definition, mat->second))
                e.color = m->color;
        std::map<int, std::string> faces(b->faceLooks.begin(), b->faceLooks.end());
        if (const auto looks = faceLooks.find(b->id); looks != faceLooks.end())
            for (const auto& [t, color] : looks->second)
                faces[t] = color;
        e.faceColors.assign(faces.begin(), faces.end());
        auto appearance = bodyAppearance(*r.definition, *b);
        if (!appearance.color.empty()) e.color = appearance.color;
        if (appearance.surface.contains("skin") && !e.shape.IsEqual(b->shape)) {
            Body placed(*b); placed.shape = e.shape;
            appearance.surface["skin"]["signature"] = skinSignature(placed);
        }
        if (!appearance.surface.empty()) e.surfaceJson = appearance.surface.dump();
        std::map<int, Json> surfaces = b->faceSurfaces;
        if (const auto finish = faceFinishes.find(b->id); finish != faceFinishes.end())
            for (const auto& [face, surface] : finish->second) surfaces[face] = surface;
        for (const auto& [face, surface] : surfaces) e.faceSurfaceJson.emplace_back(face, surface.dump());
        Json decals = b->decals;
        if (const auto labels = ownDecals.find(b->id); labels != ownDecals.end())
            for (const auto& decal : labels->second) decals.push_back(decal);
        if (!decals.empty()) { transformDecals(decals, placement); e.decalsJson = decals.dump(); }
        e.faceNames = b->topology()->faceNames;
        out.push_back(std::move(e));
    }
    return out;
}

} // namespace cc::doc
