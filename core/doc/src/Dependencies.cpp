#include "cc/doc/Dependencies.h"
#include "cc/doc/Project.h"
#include "cc/doc/MainThread.h"
#include "cc/doc/Assembly.h"

#include <algorithm>
#include <chrono>
#include <cctype>
#include <fstream>
#include <map>
#include <set>

namespace fs = std::filesystem;
namespace cc::doc {
namespace {
std::string pathKey(const fs::path& path)
{
    std::error_code ec;
    const auto absolute = fs::absolute(path);
    const auto key = fs::weakly_canonical(absolute, ec);
    return (ec ? absolute.lexically_normal() : key).generic_string();
}
std::string lower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return s;
}
bool designFile(const fs::path& p)
{
    const auto ext = lower(p.extension().string());
    return ext == ".ccd" || ext == ".cca";
}
// Keep back references too: a part's projected assembly sketch must still be updateable after copying.
template<class Fn> void links(Json& definition, Fn fn)
{
    for (auto& f : definition["features"]) {
        auto& data = f["data"];
        const auto type = f.value("type", std::string());
        if ((type == "external_design" || type == "derive") && !data.value("source", std::string()).empty()) fn(f, data);
        if (type == "sketch" && data.contains("from_assembly") && data["from_assembly"].is_object()) fn(f, data["from_assembly"]);
    }
    // A flexible insert has both the individual part links above and a source assembly used by Update All.
    auto extras = definition.find("extras");
    if (extras == definition.end() || !extras->contains("flexible_sources")) return;
    auto& sources = (*extras)["flexible_sources"];
    std::set<std::string> active;
    for (const auto& component : definition["components"]) {
        const auto it = sources.find(component.at("id").get<std::string>());
        if (it != sources.end() && it->is_object()) {
            active.insert(it.key());
            fn(component, *it);
        }
    }
    // A deleted flexible component can leave a path in extras. Do not publish its former location.
    for (auto it = sources.begin(); it != sources.end();)
        if (!active.count(it.key())) it = sources.erase(it);
        else ++it;
}
struct Graph {
    std::map<std::string, Json> files;
    std::map<std::string, std::string> versions;
    Json rows = Json::array();
    void visit(Json definition, const fs::path& path, int depth)
    {
        const std::string owner = pathKey(path);
        if (files.count(owner)) return;
        files.emplace(owner, definition); // before recursing: assembly sketches can link back to the root
        links(definition, [&](const Json& feature, Json& data) {
            const fs::path source = referenceSourcePath(data, path);
            std::error_code ec;
            const bool exists = fs::is_regular_file(source, ec);
            Json row{{"owner", owner}, {"id", feature["id"]}, {"name", feature.value("name", std::string())},
                     {"path", pathKey(source)}, {"depth", depth}, {"state", exists ? "found" : "missing"}};
            if (exists && !files.count(pathKey(source))) {
                try {
                    waitForPendingWrite(source);
                    const auto text = Document::readDesignText(source);
                    versions[pathKey(source)] = designVersion(text);
                    visit(Json::parse(text), source, depth + 1);
                }
                catch (const std::exception& e) { row["state"] = "unreadable"; row["error"] = e.what(); }
            }
            rows.push_back(std::move(row));
        });
    }
};

constexpr auto projectFileName = "cleancad.project.json";

void writeText(const fs::path& path, const std::string& text)
{
    std::ofstream out(path, std::ios::binary);
    out << text;
    out.close();
    if (!out) throw OpError("Could not write " + path.string());
}
}

fs::path gitProjectRoot(const fs::path& file, bool validate)
{
    std::error_code ec;
    for (auto dir = fs::absolute(file).parent_path(); !dir.empty(); dir = dir.parent_path()) {
        const auto marker = dir / projectFileName;
        if (fs::is_regular_file(marker, ec)) {
            if (!validate) return dir;
            std::ifstream in(marker);
            const Json manifest = Json::parse(in, nullptr, false);
            if (!manifest.is_object() || manifest.value("format", "") != "cleancad-git" || manifest.value("version", 0) != 1)
                throw OpError("Invalid or unsupported CleanCAD project: " + marker.string());
            return fs::weakly_canonical(dir);
        }
        if (dir == dir.root_path()) break;
    }
    return {};
}

void openProjectLinks(Json& definition, const fs::path& owner)
{
    if (gitProjectRoot(owner, false).empty()) return;
    links(definition, [&](const Json&, Json& data) {
        if (data.contains("relative") && data.at("source") == data["relative"]) {
            data["source"] = fs::absolute(referenceSourcePath(data, owner)).lexically_normal().generic_string();
            data.erase("relative");
        }
    });
}

void projectLinks(Json& definition, const fs::path& owner, const fs::path& destination, const fs::path& project)
{
    const auto folder = fs::weakly_canonical(fs::absolute(destination).parent_path());
    links(definition, [&](const Json&, Json& data) {
        // Resolve against the old location on Save As. Before the first save inserts have absolute sources.
        const fs::path source = pathKey(referenceSourcePath(data, owner));
        const auto inside = source.lexically_relative(project);
        if (inside.empty() || *inside.begin() == ".." || !designFile(source))
            throw OpError("Linked design outside this Git project: " + source.string() +
                          ". Copy it into the project and relink it, or save a new Git project copy.");
        const auto relative = source.lexically_relative(folder).generic_string();
        data["source"] = relative;
        data["relative"] = relative;
    });
}

std::shared_ptr<const Definition> portableSnapshot(Document& doc)
{
    return onMain([&]() -> std::shared_ptr<const Definition> {
        if (!doc.positionPending()) return doc.definition();
        auto copy = std::make_shared<Definition>(*doc.definition());
        FeatureDef position;
        position.id = "f" + std::to_string(++copy->featureCounter);
        position.name = "Portable Position";
        for (int n = 2; copy->feature(position.name); ++n) position.name = "Portable Position " + std::to_string(n);
        position.type = "position";
        position.data = doc.assembly()->pending();
        const auto at = copy->rollback < 0 ? copy->features.end() : copy->features.begin() + copy->rollback++;
        copy->features.insert(at, std::make_shared<const FeatureDef>(std::move(position)));
        return copy;
    }, "snapshot portable position");
}

Json dependencyTree(const Definition& root, const fs::path& rootPath)
{
    Graph graph;
    graph.visit(root.toJson(), rootPath.empty() ? fs::current_path() / "Untitled.cca" : rootPath, 0);
    return graph.rows;
}

Json findMissingReferences(const Definition& root, const fs::path& rootPath, const fs::path& folder)
{
    if (!fs::is_directory(folder)) throw OpError("Choose a folder to search for the missing designs");
    Json definition = root.toJson(), missing = Json::array();
    links(definition, [&](const Json& feature, Json& data) {
        const auto source = referenceSourcePath(data, rootPath);
        std::error_code ec;
        if (!fs::is_regular_file(source, ec))
            missing.push_back({{"id", feature["id"]}, {"name", feature.value("name", std::string())}, {"path", pathKey(source)}});
    });
    std::map<std::string, std::set<std::string>> candidates;
    for (const auto& row : missing) candidates[lower(fs::path(row["path"].get<std::string>()).filename().string())];
    std::error_code ec;
    if (!missing.empty())
        for (auto it = fs::recursive_directory_iterator(folder, fs::directory_options::skip_permission_denied, ec);
             !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
            if (it->is_directory(ec) && it->path().filename().string().starts_with('.')) { it.disable_recursion_pending(); continue; }
            const auto name = lower(it->path().filename().string());
            if (it->is_regular_file(ec) && designFile(it->path()) && candidates.count(name))
                candidates[name].insert(pathKey(it->path()));
        }
    if (ec) throw OpError("Could not finish searching " + folder.string() + ": " + ec.message());
    Json replacements = Json::object();
    for (auto& row : missing) {
        const auto& matches = candidates[lower(fs::path(row["path"].get<std::string>()).filename().string())];
        row["candidates"] = matches;
        if (matches.size() == 1) replacements[row["path"].get<std::string>()] = *matches.begin();
    }
    return {{"replacements", replacements}, {"missing", missing}};
}

int repairReferences(Document& doc, const Json& replacements)
{
    if (!replacements.is_object()) throw OpError("replacements must map old file paths to new file paths");
    if (replacements.empty()) return 0;
    const auto expected = doc.definition();
    for (const auto& [from, to] : replacements.items()) {
        if (!to.is_string() || !fs::is_regular_file(to.get<std::string>())) throw OpError("Can't find replacement for " + from);
        Document::readDefinition(to.get<std::string>()); // validate every file before changing anything
    }
    // relinkReferences carries individual document changes to the window; keep this whole transaction there too.
    return onMain([&] {
        if (doc.definition() != expected) throw OpError("The design changed while checking replacement files; try again");
        doc.beginTransaction("Locate missing references");
        int count = 0;
        try {
            Document::RegenHold hold(doc);
            for (const auto& [from, to] : replacements.items()) count += relinkReferences(doc, from, to.get<std::string>());
            doc.commitTransaction();
        } catch (...) { doc.abortTransaction(); throw; }
        return count;
    }, "repair references");
}

Json portableCopy(const Definition& root, const fs::path& rootPath, const fs::path& folder, bool gitProject)
{
    if (folder.empty() || fs::exists(folder)) throw OpError("Choose a new folder for the portable copy (it must not already exist)");
    Graph graph;
    const fs::path original = rootPath.empty() ? fs::current_path() / (root.isAssembly() ? "Assembly.cca" : "Part.ccd") : rootPath;
    graph.visit(root.toJson(), original, 0);
    std::string errors;
    for (const auto& row : graph.rows)
        if (row["state"] != "found") errors += "\n" + row["path"].get<std::string>() + " (used by " + row["owner"].get<std::string>() + ")";
    if (!errors.empty()) throw OpError("Locate these references before making a portable copy:" + errors);
    const std::string rootKey = pathKey(original);
    std::map<std::string, fs::path> names;
    if (gitProject) {
        std::set<std::string> used;
        auto assign = [&](const std::string& file) {
            const bool assembly = graph.files.at(file).value("kind", "part") == "assembly";
            const fs::path base = fs::path(file).filename().replace_extension(assembly ? ".cca" : ".ccd");
            const fs::path dir = assembly ? "assemblies" : "parts";
            auto path = dir / base;
            for (int n = 2; !used.insert(lower(path.generic_string())).second; ++n)
                path = dir / (base.stem().string() + "-" + std::to_string(n) + base.extension().string());
            names[file] = path;
        };
        assign(rootKey);
        for (const auto& [file, _] : graph.files)
            if (file != rootKey) assign(file);
    } else {
        names[rootKey] = original.filename();
        size_t n = 0;
        for (const auto& [file, _] : graph.files)
            if (file != rootKey) names[file] = fs::path("files") / std::to_string(++n) / fs::path(file).filename();
    }
    // Unique sibling staging directory; the destination appears only after every file is complete.
    const fs::path stage = folder.string() + ".packing-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    if (!fs::create_directories(stage)) throw OpError("Could not create a new staging folder");
    try {
        Json manifest{{"format", "cleancad-portable"}, {"version", 1}, {"entry", names[rootKey].generic_string()}, {"files", Json::array()}};
        auto& oldVersions = graph.versions;
        std::map<std::string, std::string> newVersions;
        std::set<std::string> visiting;
        // A sketch can link back to an assembly that inserts this part. An unsaved root edit must
        // leave that insert stale, even if it matched the previous contents of the root on disk.
        for (const auto& row : graph.rows)
            if (row.at("path") == rootKey && fs::is_regular_file(original)) {
                if (Document::readDefinition(original)->toJson() == graph.files.at(rootKey))
                    oldVersions[rootKey] = fileVersion(original);
                break;
            }
        std::function<void(const std::string&)> write = [&](const std::string& file) {
            if (newVersions.count(file) || !visiting.insert(file).second) return;
            auto& definition = graph.files.at(file);
            const fs::path target = stage / names[file];
            fs::create_directories(target.parent_path());
            bool hasLinks = false;
            links(definition, [&](const Json& feature, Json& data) {
                hasLinks = true;
                const std::string source = pathKey(referenceSourcePath(data, file));
                const auto found = names.find(source);
                if (found == names.end()) throw OpError("A reference changed while packing: " + source);
                if (feature.value("type", std::string()) != "sketch") {
                    write(source);
                    // Preserve existing out-of-date/pinned snapshots; only an already-current link gets its copied version.
                    if (newVersions.count(source) && data.contains("version")) {
                        if (data["version"] == oldVersions[source]) data["version"] = newVersions[source];
                        if (definition.contains("extras") && definition["extras"].contains("reference_versions")) {
                            auto& versions = definition["extras"]["reference_versions"];
                            const auto it = versions.find(feature.at("id").get<std::string>());
                            if (it != versions.end() && *it == oldVersions[source]) *it = newVersions[source];
                        }
                    }
                }
                const auto relative = (stage / found->second).lexically_relative(target.parent_path()).generic_string();
                data["relative"] = relative;
                data["source"] = relative; // no dependency can silently fall back to an original file on this PC
            });
            if (!gitProject && !hasLinks && file != rootKey) {
                fs::copy_file(file, target); // leaf parts retain their saved geometry/mesh caches byte for byte
                newVersions[file] = oldVersions[file];
            } else {
                const auto text = definition.dump(1);
                Document::writeDesignText(target, text);
                newVersions[file] = designVersion(text);
            }
            if (!gitProject) manifest["files"].push_back({{"path", names[file].generic_string()}, {"original", file}});
            visiting.erase(file);
        };
        write(rootKey);
        for (const auto& [file, _] : graph.files) write(file);
        if (gitProject) {
            const Json project{{"format", "cleancad-git"}, {"version", 1}, {"entries", Json::array({names[rootKey].generic_string()})}};
            writeText(stage / projectFileName, project.dump(2) + "\n");
            writeText(stage / ".gitignore", ".versions/\n.thumbnails/\n*.ccd.tmp\n*.cca.tmp\n");
            writeText(stage / ".gitattributes", "*.ccd -text -merge diff=cleancad\n*.cca -text -merge diff=cleancad\n");
        } else {
            writeText(stage / "manifest.json", manifest.dump(2));
        }
        fs::rename(stage, folder);
        return {{"folder", fs::absolute(folder).generic_string()}, {"entry", (fs::absolute(folder) / names[rootKey]).generic_string()},
                {"files", graph.files.size()}};
    } catch (...) {
        std::error_code ec;
        fs::remove_all(stage, ec); // only this call's unique staging directory
        throw;
    }
}
}
