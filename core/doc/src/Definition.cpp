#include "cc/doc/Definition.h"

#include <cstdio>
#include <random>

namespace cc::doc {

// Names are unique within each kind, sketches and the rest (Fusion's: a sketch and an extrude may both be "Base"): an id
// first, then a name of the kind wanted, then of the other.
std::optional<size_t> Definition::indexOf(std::string_view idOrName, bool sketch) const
{
    for (size_t i = 0; i < features.size(); ++i)
        if (features[i]->id == idOrName)
            return i;
    for (const bool wanted : {true, false})
        for (size_t i = 0; i < features.size(); ++i)
            if (features[i]->name == idOrName && ((features[i]->type == "sketch") == sketch) == wanted)
                return i;
    return std::nullopt;
}

std::optional<size_t> Definition::indexOf(std::string_view idOrName) const
{
    return indexOf(idOrName, false);
}

FeaturePtr Definition::feature(std::string_view idOrName) const
{
    auto i = indexOf(idOrName);
    return i ? features[*i] : nullptr;
}

FeaturePtr Definition::sketchFeature(std::string_view idOrName) const
{
    auto i = indexOf(idOrName, true);
    return i ? features[*i] : nullptr;
}

const FeatureDef* Definition::sameName(std::string_view name, bool sketch, std::string_view except) const
{
    for (const FeaturePtr& f : features)
        if (f->name == name && (f->type == "sketch") == sketch && f->id != except)
            return f.get();
    return nullptr;
}

std::string Definition::uniqueFeatureName(const std::string& prefix)
{
    std::string name;
    do {
        name = prefix + std::to_string(++typeCounters[prefix]);
    } while (indexOf(name));
    return name;
}

const Branch* Definition::branch(std::string_view idOrName) const
{
    for (const Branch& b : branches)
        if (b.id == idOrName)
            return &b;
    for (const Branch& b : branches)
        if (b.name == idOrName)
            return &b;
    return nullptr;
}

std::string Definition::activeBranch() const
{
    if (const Configuration* c = configuration(activeConfiguration); c && branch(c->branch))
        return c->branch;
    return {};
}

std::vector<char> Definition::branchMask() const
{
    std::vector<char> in(features.size(), 1);
    if (branches.empty())
        return in;
    const std::string active = activeBranch();
    size_t upTo = features.size();   // main features [0, upTo) are in
    if (!active.empty()) {
        const Branch* b = branch(active);
        upTo = 0;
        if (b && !b->after.empty())
            if (const auto at = indexOf(b->after))
                upTo = *at + 1;
    }
    for (size_t i = 0; i < features.size(); ++i) {
        const std::string& fb = features[i]->branch;
        in[i] = fb.empty() ? (i < upTo ? 1 : 0) : (fb == active ? 1 : 0);
    }
    return in;
}

const Configuration* Definition::configuration(std::string_view name) const
{
    for (const Configuration& c : configurations)
        if (c.name == name)
            return &c;
    return nullptr;
}

Json featureJson(const FeatureDef& f, bool data)
{
    Json j{{"id", f.id}, {"type", f.type}, {"name", f.name}};
    if (!f.component.empty()) j["component"] = f.component;
    if (f.suppressed) j["suppressed"] = true;
    if (!f.branch.empty()) j["branch"] = f.branch;
    if (data) {
        j["data"] = f.data;
    } else {
        Json keys = Json::array();
        if (f.data.is_object())
            for (auto it = f.data.begin(); it != f.data.end(); ++it)
                keys.push_back(it.key());
        j["data_keys"] = std::move(keys);
        if (f.data.is_object() && f.data.contains("kind") && f.data["kind"].is_string())
            j["data_kind"] = f.data["kind"];
    }
    return j;
}

Json Definition::toJson(bool featureData) const
{
    Json j;
    j["format"] = kFormat;
    j["uuid"] = uuid;
    j["name"] = name;
    if (isAssembly())
        j["kind"] = kind;
    Json params = Json::array();
    for (const Parameter& p : this->params.all()) {
        Json pj{{"name", p.name}, {"expression", p.expression}, {"unit", unitKindName(p.unit)}};
        if (!p.comment.empty()) pj["comment"] = p.comment;
        if (!p.user) pj["owner"] = p.owner;
        if (p.favorite) pj["favorite"] = true;
        params.push_back(std::move(pj));
    }
    j["parameters"] = std::move(params);
    j["modelCounter"] = this->params.modelCounter();
    Json feats = Json::array();
    for (const FeaturePtr& f : features)
        feats.push_back(featureJson(*f, featureData));
    j["features"] = std::move(feats);
    j["rollback"] = rollback;
    j["featureCounter"] = featureCounter;
    j["typeCounters"] = typeCounters;
    j["bodyNames"] = bodyNames;
    if (!bodyOpacity.empty())
        j["bodyOpacity"] = bodyOpacity;
    if (!bodyAppearance.empty()) {
        Json looks = Json::object();
        for (const auto& [id, a] : bodyAppearance)
            looks[id] = {{"color", a.color}, {"name", a.name}, {"surface", a.surface}};
        j["bodyAppearance"] = std::move(looks);
    }
    if (!bodyMaterial.empty())
        j["bodyMaterial"] = bodyMaterial;
    if (contactEnabled) {
        j["contactEnabled"] = true;
        j["contactOccurrences"] = contactOccurrences;
    }
    if (!namedViews.empty()) {
        Json rows = Json::array();
        for (const NamedView& v : namedViews)
            rows.push_back({{"name", v.name}, {"target", v.target}, {"yaw", v.yaw}, {"pitch", v.pitch}, {"distance", v.distance}});
        j["namedViews"] = std::move(rows);
    }
    if (!namedPoses.empty()) {
        Json rows = Json::array();
        for (const NamedPose& p : namedPoses)
            rows.push_back({{"name", p.name}, {"poses", p.poses}, {"values", p.values}});
        j["namedPoses"] = std::move(rows);
    }
    if (!timelineGroups.empty()) {
        Json rows = Json::array();
        for (const TimelineGroup& g : timelineGroups)
            rows.push_back({{"id", g.id}, {"name", g.name}, {"features", g.features}, {"collapsed", g.collapsed}});
        j["timelineGroups"] = std::move(rows);
        j["groupCounter"] = groupCounter;
    }
    if (!drawings.empty()) {
        Json sheets = Json::array();
        for (const DrawingSheet& s : drawings)
            sheets.push_back({{"id", s.id}, {"name", s.name}, {"data", s.data}});
        j["drawings"] = std::move(sheets);
        j["drawingCounter"] = drawingCounter;
    }
    if (!configurations.empty()) {
        Json rows = Json::array();
        for (const Configuration& c : configurations) {
            Json row{{"name", c.name}, {"description", c.description}, {"params", c.params}, {"suppressed", c.suppressed}};
            if (!c.branch.empty())
                row["branch"] = c.branch;
            rows.push_back(std::move(row));
        }
        j["configurations"] = std::move(rows);
        j["activeConfiguration"] = activeConfiguration;
    }
    if (!branches.empty() || branchCounter) {
        Json bs = Json::array();
        for (const Branch& b : branches)
            bs.push_back({{"id", b.id}, {"name", b.name}, {"after", b.after}});
        j["branches"] = std::move(bs);
        j["branchCounter"] = branchCounter;
    }
    if (!selectionSets.empty()) {
        Json sets = Json::array();
        for (const SelectionSet& s : selectionSets)
            sets.push_back({{"name", s.name}, {"items", s.items}});
        j["selectionSets"] = std::move(sets);
    }
    if (!customMaterials.empty()) {
        Json own = Json::array();
        for (const Material& m : customMaterials)
            own.push_back({{"name", m.name}, {"density", m.density}, {"color", m.color}, {"surface", m.surface}});
        j["customMaterials"] = std::move(own);
    }
    if (!faceAppearance.empty()) {
        Json looks = Json::array();
        for (const FaceAppearance& a : faceAppearance)
            looks.push_back({{"face", a.face}, {"color", a.look.color}, {"name", a.look.name}, {"surface", a.look.surface}});
        j["faceAppearance"] = std::move(looks);
    }
    if (!sections.empty() || sectionCounter) {
        Json list = Json::array();
        for (const SectionAnalysis& s : sections) {
            Json e{{"id", s.id}, {"name", s.name}, {"plane", s.plane}, {"offset", s.offset}, {"flip", s.flip}};
            if (s.zonal()) {
                e["method"] = s.method;
                Json planes = Json::array();
                for (const SectionZonePlane& p : s.planes)
                    planes.push_back({{"plane", p.plane}, {"offset", p.offset}});
                e["planes"] = std::move(planes);
                e["removed"] = s.removed;
            }
            list.push_back(std::move(e));
        }
        j["sections"] = std::move(list);
        j["sectionCounter"] = sectionCounter;
    }
    if (!datumExtents.empty())
        j["datumExtents"] = datumExtents;
    if (!disregardedWarnings.empty())
        j["disregardedWarnings"] = disregardedWarnings;
    if (extras.is_object() && !extras.empty())
        j["extras"] = extras;
    if (!components.empty() || !occurrences.empty() || componentCounter || occurrenceCounter) {
        Json cs = Json::array();
        for (const Component& c : components)
            cs.push_back({{"id", c.id}, {"name", c.name}});
        j["components"] = std::move(cs);
        Json os = Json::array();
        for (const Occurrence& o : occurrences) {
            Json oj{{"id", o.id}, {"name", o.name}, {"component", o.component}, {"parent", o.parent},
                    {"transform", o.transform}};
            if (o.grounded) oj["grounded"] = true;
            os.push_back(std::move(oj));
        }
        j["occurrences"] = std::move(os);
        j["activeComponent"] = activeComponent;
        j["componentCounter"] = componentCounter;
        j["occurrenceCounter"] = occurrenceCounter;
    }
    if (!instancePoses.empty())
        j["instancePoses"] = instancePoses;
    if (!jointValues.empty())
        j["jointValues"] = jointValues;
    if (!folders.empty() || folderCounter) {
        Json fs = Json::array();
        for (const BrowserFolder& f : folders)
            fs.push_back({{"id", f.id}, {"name", f.name}, {"kind", f.kind}, {"parent", f.parent}});
        j["folders"] = std::move(fs);
        j["folderOf"] = folderOf;
        j["folderCounter"] = folderCounter;
    }
    return j;
}

Definition Definition::fromJson(const Json& j)
{
    if (j.value("format", "") != kFormat)
        throw std::runtime_error("not a CleanCAD design (format '" + j.value("format", "") + "')");
    Definition d;
    d.uuid = j.value("uuid", newUuid());
    d.name = j.value("name", "Untitled");
    d.kind = j.value("kind", std::string("part"));
    if (d.kind != "part" && d.kind != "assembly")
        throw std::runtime_error("'kind' must be part or assembly (got '" + d.kind + "')");
    // Parameters may reference each other in any order: add them without validation first.
    std::vector<Parameter> params;
    for (const Json& pj : j.at("parameters")) {
        Parameter p;
        p.name = pj.at("name").get<std::string>();
        p.expression = pj.at("expression").get<std::string>();
        p.unit = unitKindFromName(pj.value("unit", "length")).value_or(UnitKind::Length);
        p.comment = pj.value("comment", "");
        p.owner = pj.value("owner", "");
        p.user = p.owner.empty();
        p.favorite = pj.value("favorite", false);
        params.push_back(std::move(p));
    }
    // Insert in dependency order (repeat passes until everything is in).
    std::vector<bool> added(params.size(), false);
    size_t remaining = params.size();
    while (remaining) {
        size_t before = remaining;
        for (size_t i = 0; i < params.size(); ++i) {
            if (added[i]) continue;
            try {
                d.params.add(params[i]);
                added[i] = true;
                --remaining;
            } catch (const ParameterError&) {
            }
        }
        if (remaining == before) {
            for (size_t i = 0; i < params.size(); ++i)
                if (!added[i])
                    throw std::runtime_error("bad parameter '" + params[i].name + "' = '" + params[i].expression + "'");
        }
    }
    d.params.setModelCounter(j.value("modelCounter", 0));
    for (const Json& fj : j.at("features")) {
        auto f = std::make_shared<FeatureDef>();
        f->id = fj.at("id").get<std::string>();
        f->type = fj.at("type").get<std::string>();
        f->name = fj.at("name").get<std::string>();
        f->component = fj.value("component", "");
        f->suppressed = fj.value("suppressed", false);
        f->branch = fj.value("branch", "");
        f->data = fj.value("data", Json::object());
        d.features.push_back(std::move(f));
    }
    d.rollback = j.value("rollback", -1);
    if (d.rollback > int(d.features.size()))
        d.rollback = -1;
    d.featureCounter = j.value("featureCounter", int(d.features.size()));
    d.typeCounters = j.value("typeCounters", std::map<std::string, int>{});
    d.bodyNames = j.value("bodyNames", std::map<std::string, std::string>{});
    d.bodyOpacity = j.value("bodyOpacity", std::map<std::string, double>{});
    if (j.contains("bodyAppearance"))
        for (const auto& [id, a] : j["bodyAppearance"].items())
            d.bodyAppearance[id] = {a.value("color", ""), a.value("name", ""), a.value("surface", Json::object())};
    d.bodyMaterial = j.value("bodyMaterial", std::map<std::string, std::string>{});
    d.contactEnabled = j.value("contactEnabled", false);
    d.contactOccurrences = j.value("contactOccurrences", std::vector<std::string>{});
    for (const Json& v : j.value("namedViews", Json::array())) {
        NamedView row;
        row.name = v.value("name", "");
        if (v.contains("target"))
            row.target = v["target"].get<std::array<double, 3>>();
        row.yaw = v.value("yaw", -45.0);
        row.pitch = v.value("pitch", 30.0);
        row.distance = v.value("distance", 100.0);
        d.namedViews.push_back(std::move(row));
    }
    for (const Json& p : j.value("namedPoses", Json::array())) {
        NamedPose row;
        row.name = p.value("name", "");
        row.poses = p.value("poses", Json::object());
        row.values = p.value("values", Json::object());
        d.namedPoses.push_back(std::move(row));
    }
    for (const Json& g : j.value("timelineGroups", Json::array())) {
        TimelineGroup row;
        row.id = g.value("id", "");
        row.name = g.value("name", "");
        if (g.contains("features"))
            row.features = g["features"].get<std::vector<std::string>>();
        row.collapsed = g.value("collapsed", false);
        d.timelineGroups.push_back(std::move(row));
    }
    d.groupCounter = j.value("groupCounter", 0);
    for (const Json& s : j.value("drawings", Json::array()))
        d.drawings.push_back({s.value("id", ""), s.value("name", ""), s.value("data", Json::object())});
    d.drawingCounter = j.value("drawingCounter", 0);
    for (const Json& c : j.value("configurations", Json::array())) {
        Configuration row;
        row.name = c.value("name", "");
        row.description = c.value("description", "");
        if (c.contains("params"))
            row.params = c["params"].get<std::map<std::string, std::string>>();
        if (c.contains("suppressed"))
            row.suppressed = c["suppressed"].get<std::map<std::string, bool>>();
        row.branch = c.value("branch", "");
        d.configurations.push_back(std::move(row));
    }
    d.activeConfiguration = j.value("activeConfiguration", "");
    for (const Json& b : j.value("branches", Json::array()))
        d.branches.push_back({b.value("id", ""), b.value("name", ""), b.value("after", "")});
    d.branchCounter = j.value("branchCounter", int(d.branches.size()));
    for (const Json& s : j.value("selectionSets", Json::array()))
        d.selectionSets.push_back({s.value("name", ""), s.value("items", Json::array())});
    for (const Json& m : j.value("customMaterials", Json::array()))
        d.customMaterials.push_back({m.value("name", ""), m.value("density", 1.0), m.value("color", ""), m.value("surface", Json::object())});
    for (const Json& a : j.value("faceAppearance", Json::array()))
        d.faceAppearance.push_back({a.value("face", Json()), {a.value("color", ""), a.value("name", ""), a.value("surface", Json::object())}});
    for (const Json& s : j.value("sections", Json::array())) {
        SectionAnalysis a;
        a.id = s.value("id", "");
        a.name = s.value("name", "");
        a.plane = s.value("plane", Json());
        a.offset = s.value("offset", 0.0);
        a.flip = s.value("flip", false);
        a.method = s.value("method", std::string("planar"));
        for (const Json& p : s.value("planes", Json::array()))
            a.planes.push_back({p.value("plane", Json()), p.value("offset", 0.0)});
        for (const Json& z : s.value("removed", Json::array()))
            if (z.is_string())
                a.removed.push_back(z.get<std::string>());
        if (a.zonal() && a.planes.empty())
            a.method = "planar";   // (nothing to divide by: the plane it has)
        d.sections.push_back(std::move(a));
    }
    d.sectionCounter = j.value("sectionCounter", 0);
    for (const Json& f : j.value("folders", Json::array()))
        d.folders.push_back({f.value("id", ""), f.value("name", ""), f.value("kind", ""), f.value("parent", "")});
    d.folderOf = j.value("folderOf", std::map<std::string, std::string>{});
    d.datumExtents = j.value("datumExtents", std::map<std::string, std::vector<double>>{});
    d.disregardedWarnings = j.value("disregardedWarnings", std::map<std::string, std::vector<std::string>>{});
    d.extras = j.value("extras", Json::object());
    if (!d.extras.is_object())
        d.extras = Json::object();
    d.folderCounter = j.value("folderCounter", int(d.folders.size()));
    // Components: a design from before them has none, and everything is in the root.
    for (const Json& c : j.value("components", Json::array()))
        d.components.push_back({c.value("id", ""), c.value("name", "")});
    for (const Json& o : j.value("occurrences", Json::array())) {
        Occurrence oc;
        oc.id = o.value("id", "");
        oc.name = o.value("name", "");
        oc.component = o.value("component", "");
        oc.parent = o.value("parent", "");
        oc.transform = o.value("transform", kIdentityTransform);
        oc.grounded = o.value("grounded", false);
        d.occurrences.push_back(std::move(oc));
    }
    d.activeComponent = j.value("activeComponent", "");
    d.componentCounter = j.value("componentCounter", int(d.components.size()));
    d.occurrenceCounter = j.value("occurrenceCounter", int(d.occurrences.size()));
    d.instancePoses = j.value("instancePoses", std::map<std::string, Transform>{});
    d.jointValues = j.value("jointValues", std::map<std::string, std::vector<double>>{});
    return d;
}

const BrowserFolder* Definition::folder(std::string_view idOrName) const
{
    for (const BrowserFolder& f : folders)
        if (f.id == idOrName)
            return &f;
    for (const BrowserFolder& f : folders)
        if (f.name == idOrName)
            return &f;
    return nullptr;
}

const Component* Definition::component(std::string_view idOrName) const
{
    for (const Component& c : components)
        if (c.id == idOrName)
            return &c;
    for (const Component& c : components)
        if (c.name == idOrName)
            return &c;
    return nullptr;
}

const Occurrence* Definition::occurrence(std::string_view idOrName) const
{
    for (const Occurrence& o : occurrences)
        if (o.id == idOrName)
            return &o;
    for (const Occurrence& o : occurrences)
        if (o.name == idOrName)
            return &o;
    return nullptr;
}

std::string newUuid()
{
    static thread_local std::mt19937_64 rng{std::random_device{}()};
    const uint64_t a = rng(), b = rng();
    char buf[40];
    std::snprintf(buf, sizeof buf, "%08x-%04x-4%03x-%04x-%012llx", unsigned(a >> 32), unsigned((a >> 16) & 0xffff),
                  unsigned(a & 0x0fff), unsigned(((b >> 48) & 0x3fff) | 0x8000),
                  static_cast<unsigned long long>(b & 0xffffffffffffULL));
    return buf;
}

} // namespace cc::doc
