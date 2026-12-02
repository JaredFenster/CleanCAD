// The ops on components, occurrences and poses. As every op: one undo step, journaled, and a
// regeneration (which finds every feature in its cache: nothing here touches geometry, except
// component.from_bodies, which adds a feature). Errors name the field.
//
//   component.create {name?, parent?: component (default: the active one), activate?: false, transform?, grounded?: false}
//       -> {id, name, occurrence, path}     a new empty component, placed once
//   component.activate {component: id | name | "" | null}     new features build into it ("" / null: the root)
//   component.rename {component, name}
//   component.delete {component}     with its features, its occurrences everywhere, and joints on them
//   component.from_bodies {bodies: [id | name, ...], names?: [...]}
//       -> {components: [{id, name, occurrence, body}], feature}     Fusion's Create Components from Bodies:
//                                    each body into a component of its own, under the component it was in
//   occurrence.add {component, parent?: component (default: active), name?, grounded?: false, transform?}
//       -> {id, name, path}          the component placed once more; copies share its geometry
//   occurrence.copy {occurrence, transform?, name?}     the same, beside an existing one (default: on it); on the
//                                    timeline as a copy_component feature (rolled back or suppressed: not there;
//                                    deleted: the copy goes too, and deleting the copy deletes it)
//   occurrence.move {occurrence: path, transform | x, y, z, rx, ry, rz | axis, angle, about, relative?: false}
//                                    in its parent's coordinates; relative: on top of where it is
//   occurrence.rename {occurrence: path, name}
//   occurrence.replace {occurrence: path, component}     it shows that component instead, its name, place and grounding
//                                    kept (Fusion's Replace Component; the old component stays, placed or not)
//   occurrence.delete {occurrence: path}     and joints on it; the last occurrence of a component takes the component too
//   occurrence.ground {occurrence: path, grounded?: true}     top level: fixed in the world; nested: to its parent
//   assembly.pose {poses?: {path: transform}, values?: {joint key: [radians / mm, ...]}, label?}
//                                    what a drag or a drive reached (LiveAssembly::pending()). Capture Position isn't
//                                    this op any more: it adds a Position feature (Document::capturePosition)
//   (Every op that places something, this one, occurrence.move / ground, joint.drive, pose.activate, writes it where the design
//    has the last word on it as the timeline stands: the latest built Position feature holding that path or joint, else the
//    stored placement: setLocalPose / setJointValues.)
//   joint.lock {joint, locked?: true, values?}    fix all current values, by instance key; unrelated live moves stay pending
//   joint.drive {joint, values: {name: value} | value, prefix?}     a joint to a value (degrees / mm / expression);
//                                    the rest follows at the regeneration
//   pose.save {name, poses?, values?}     a named pose (Definition's NamedPose): every joint's values, and placements only of
//                                    the parts no joint or ground places; given, or (Document) as everything stands now,
//                                    moves not captured included; the same name again: replaced
//   pose.activate {name, reached?} -> {missing: [paths / joint keys no longer here], ok, limited, message?}     the pose
//                                    reached through the joints (Document: LiveAssembly::goToPose from where things stand,
//                                    every value stepped and solved, loops closed all the way; what it moved goes in as
//                                    "reached" {poses, values}, journaled). A pose saved before with every part's placement:
//                                    its values used, jointed parts' placements left to the joints. Without an assembly:
//                                    the pose's placements and values written as they are
//   pose.rename {name, to}           pose.delete {name}
//
// Transforms: 12 numbers (row-major 3x4), {x, y, z, rx, ry, rz} (mm, degrees), or {axis, angle, about, x, y, z}.
//
// Joints, rigid groups and motion links are features (feature.add; see features/AssemblyFeatures.cpp).
// A motion study: LiveAssembly::motion / planMotion, spec:
//   {"joint", "value"?, "from"?, "to"?, "values"?: [[seconds, value], ...], "prefix"?,   // or "drives": [{...}, ...]
//    "duration": 2 (seconds), "fps": 60, "mode": "once" | "ping_pong" | "loop", "sample"?: [path, ...]}
// from / to default to the joint's limits (a full turn from where it is if it has none).

#include "cc/doc/Assembly.h"

#include "features/Common.h"

#include <algorithm>
#include <functional>
#include <set>

namespace cc::doc {

namespace as = cc::assembly;
using as::Xform;

namespace {

std::string required(const Json& args, const char* key)
{
    auto it = args.find(key);
    if (it == args.end() || !it->is_string())
        throw FeatureError(std::string("missing '") + key + "' (text)");
    return it->get<std::string>();
}

// "" / "root" / null: the root; else an id or name. Throws naming the field.
std::string componentId(const Definition& d, const Json& v, const char* field)
{
    if (v.is_null())
        return "";
    if (!v.is_string())
        throw FeatureError(std::string("'") + field + "' must be a component's id or name");
    const std::string s = v.get<std::string>();
    if (s.empty() || s == "root" || s == "Root")
        return "";
    const Component* c = d.component(s);
    if (!c)
        throw FeatureError(std::string("'") + field + "': no component '" + s + "'");
    return c->id;
}

std::string uniqueComponentName(const Definition& d, const std::string& base)
{
    for (int n = 1;; ++n) {
        const std::string name = base + std::to_string(n);
        if (!d.component(name))
            return name;
    }
}

std::string nextOccurrenceName(const Definition& d, const std::string& componentName)
{
    for (int n = 1;; ++n) {
        const std::string name = componentName + ":" + std::to_string(n);
        if (std::none_of(d.occurrences.begin(), d.occurrences.end(), [&](const Occurrence& o) { return o.name == name; }))
            return name;
    }
}

// Does `a` (or anything placed in it) hold component `b`? (Placing a in b would be a cycle.)
bool holds(const Definition& d, const std::string& a, const std::string& b)
{
    if (a == b)
        return true;
    for (const Occurrence& o : d.occurrences)
        if (o.parent == a && holds(d, o.component, b))
            return true;
    return false;
}

Occurrence& placeComponent(Definition& d, const std::string& component, const std::string& parent, const Xform& at,
                           const std::string& name)
{
    if (holds(d, component, parent) && !(component.empty() && parent.empty()))
        throw FeatureError("'component': it can't go inside itself");
    const Component* c = d.component(component);
    Occurrence o;
    o.id = "o" + std::to_string(++d.occurrenceCounter);
    o.component = component;
    o.parent = parent;
    o.name = name.empty() ? nextOccurrenceName(d, c ? c->name : component) : name;
    o.transform = toTransform(at);
    d.occurrences.push_back(std::move(o));
    return d.occurrences.back();
}

// An occurrence's path by walking down from the root to its parent (the first instance).
std::string firstPathOf(const Definition& d, const Occurrence& o)
{
    if (o.parent.empty())
        return o.id;
    for (const Occurrence& p : d.occurrences)
        if (p.component == o.parent)
            return firstPathOf(d, p) + "/" + o.id;
    return o.id;
}

std::string lastStep(const std::string& path)
{
    const size_t at = path.rfind('/');
    return at == std::string::npos ? path : path.substr(at + 1);
}

bool usesOccurrence(const Json& data, const std::set<std::string>& gone)
{
    auto pathHit = [&](const std::string& p) {
        size_t at = 0;
        while (at <= p.size()) {
            const size_t next = p.find('/', at);
            if (gone.count(p.substr(at, next == std::string::npos ? std::string::npos : next - at)))
                return true;
            if (next == std::string::npos)
                break;
            at = next + 1;
        }
        return false;
    };
    for (const char* side : {"a", "b"})
        if (data.contains(side) && data[side].is_object() && data[side].contains("occurrence") && data[side]["occurrence"].is_string() &&
            pathHit(data[side]["occurrence"].get<std::string>()))
            return true;
    if (data.contains("occurrences") && data["occurrences"].is_array())
        for (const Json& p : data["occurrences"])
            if (p.is_string() && pathHit(p.get<std::string>()))
                return true;
    return false;
}

void dropFeatures(Definition& d, const std::function<bool(const FeatureDef&)>& gone)
{
    std::set<std::string> removed;
    for (size_t i = 0; i < d.features.size();) {
        const FeaturePtr f = d.features[i];
        if (!gone(*f)) {
            ++i;
            continue;
        }
        removed.insert(f->id);
        const ParameterValues values = d.params.evaluate();
        for (const Parameter& p : std::vector<Parameter>(d.params.all())) {
            if (p.user || p.owner != f->id)
                continue;
            auto v = values.find(p.name);
            const std::string literal = (v != values.end() && v->second.ok())
                ? "(" + formatValue(v->second.value, p.unit) + ")" : "(" + p.expression + ")";
            // Parameters using it keep the value it had.
            for (const Parameter& q : std::vector<Parameter>(d.params.all())) {
                try {
                    const Expression e = Expression::parse(q.expression);
                    if (q.name != p.name && e.names().count(p.name))
                        d.params.setExpression(q.name, e.renamed(p.name, literal));
                } catch (const ExprError&) {
                }
            }
            d.params.remove(p.name);
        }
        d.features.erase(d.features.begin() + long(i));
        if (d.rollback >= 0 && int(i) < d.rollback)
            --d.rollback;
    }
    // Motion links on what went.
    for (size_t i = 0; i < d.features.size();) {
        const FeatureDef& f = *d.features[i];
        if (f.type == "motion_link" && (removed.count(f.data.value("a", std::string())) || removed.count(f.data.value("b", std::string())))) {
            d.features.erase(d.features.begin() + long(i));
            if (d.rollback >= 0 && int(i) < d.rollback)
                --d.rollback;
        } else {
            ++i;
        }
    }
}

void removeOccurrences(Definition& d, std::set<std::string> gone)
{
    // Everything inside a component that's no longer placed anywhere goes with it.
    std::set<std::string> goneComponents;
    for (bool again = true; again;) {
        again = false;
        for (const Occurrence& o : d.occurrences) {
            if (gone.count(o.id))
                continue;
            if (goneComponents.count(o.parent)) {
                gone.insert(o.id);
                again = true;
            }
        }
        for (const Component& c : d.components) {
            if (goneComponents.count(c.id))
                continue;
            bool placed = false, wasPlaced = false;
            for (const Occurrence& o : d.occurrences)
                if (o.component == c.id) {
                    wasPlaced = true;
                    placed = placed || !gone.count(o.id);
                }
            if (wasPlaced && !placed) {
                goneComponents.insert(c.id);
                again = true;
            }
        }
    }
    dropFeatures(d, [&](const FeatureDef& f) {
        if (goneComponents.count(f.component))
            return true;
        if (f.type == "copy_component")
            return gone.count(f.data.value("occurrence", std::string())) > 0;
        return (f.type == "joint" || f.type == "rigid_group") && usesOccurrence(f.data, gone);
    });
    std::erase_if(d.occurrences, [&](const Occurrence& o) { return gone.count(o.id) > 0; });
    std::erase_if(d.components, [&](const Component& c) { return goneComponents.count(c.id) > 0; });
    if (goneComponents.count(d.activeComponent))
        d.activeComponent.clear();
    for (auto it = d.instancePoses.begin(); it != d.instancePoses.end();) {
        bool hit = false;
        // (By whole steps: deleting o1 left o12's poses alone, not every path with "o1" in it.)
        const std::string steps = "/" + it->first + "/";
        for (const std::string& g : gone)
            hit = hit || steps.find("/" + g + "/") != std::string::npos;
        it = hit ? d.instancePoses.erase(it) : std::next(it);
    }
    // Values of joints that went (by key: "<feature>" or "<feature>@<path>").
    for (auto it = d.jointValues.begin(); it != d.jointValues.end();) {
        const std::string id = it->first.substr(0, it->first.find('@'));
        it = d.indexOf(id) ? std::next(it) : d.jointValues.erase(it);
    }
    // Captured positions: what went out of them too (an undo brings it back with the occurrence).
    for (FeaturePtr& fp : d.features) {
        if (fp->type != "position" || !fp->data.is_object())
            continue;
        Json data = fp->data;
        bool changed = false;
        if (data.contains("poses") && data["poses"].is_object())
            for (auto it = data["poses"].begin(); it != data["poses"].end();) {
                const std::string steps = "/" + it.key() + "/";
                bool hit = false;
                for (const std::string& g : gone)
                    hit = hit || steps.find("/" + g + "/") != std::string::npos;
                if (hit) {
                    it = data["poses"].erase(it);
                    changed = true;
                } else {
                    ++it;
                }
            }
        if (data.contains("values") && data["values"].is_object())
            for (auto it = data["values"].begin(); it != data["values"].end();) {
                if (!d.indexOf(it.key().substr(0, it.key().find('@')))) {
                    it = data["values"].erase(it);
                    changed = true;
                } else {
                    ++it;
                }
            }
        if (changed) {
            auto f = std::make_shared<FeatureDef>(*fp);
            f->data = std::move(data);
            fp = std::move(f);
        }
    }
}

Occurrence& occurrenceAt(Definition& d, const std::string& path, std::string& normalized)
{
    normalized = normalizePath(d, "", path, "occurrence");
    if (normalized.empty())
        throw FeatureError("'occurrence': that's the root, which isn't placed");
    const std::string id = lastStep(normalized);
    for (Occurrence& o : d.occurrences)
        if (o.id == id)
            return o;
    throw FeatureError("'occurrence': no occurrence '" + path + "'");
}

// A Position feature's entry rewritten (its data a copy: features are shared between definitions).
void writePosition(Definition& d, int index, const char* field, const std::string& key, Json value)
{
    auto f = std::make_shared<FeatureDef>(*d.features[size_t(index)]);
    f->data[field][key] = std::move(value);
    d.features[size_t(index)] = std::move(f);
}

// Where something is placed is written where the design has the last word on it as the timeline stands: the latest built
// Position feature holding it (Capture Position's), else the stored placement. So a move, a drive kept or a pose switched
// to shows as it's told to, and rolling back past a Position still puts the parts back as they were before it.
void setLocalPose(Definition& d, Occurrence& o, const std::string& normalized, const Xform& local)
{
    if (const int i = positionHolding(d, "poses", normalized); i >= 0) {
        writePosition(d, i, "poses", normalized, toTransform(local));
        return;
    }
    if (normalized.find('/') == std::string::npos)
        o.transform = toTransform(local);
    else
        d.instancePoses[normalized] = toTransform(local);
}

void setJointValues(Definition& d, const std::string& key, const std::vector<double>& q)
{
    if (const int i = positionHolding(d, "values", key); i >= 0)
        writePosition(d, i, "values", key, q);
    else
        d.jointValues[key] = q;
}

// A joint's values as the design has them (a Position's over the stored ones); none: empty.
std::vector<double> storedJointValues(const Definition& d, const std::string& key)
{
    if (const int i = positionHolding(d, "values", key); i >= 0)
        return d.features[size_t(i)]->data.at("values").at(key).get<std::vector<double>>();
    if (auto v = d.jointValues.find(key); v != d.jointValues.end())
        return v->second;
    return {};
}

} // namespace

void deleteOccurrences(Definition& d, const std::set<std::string>& ids)
{
    std::set<std::string> gone;
    for (const Occurrence& o : d.occurrences)
        if (ids.count(o.id))
            gone.insert(o.id);
    if (!gone.empty())
        removeOccurrences(d, gone);
}

std::string addComponentFor(Definition& d, const std::string& name)
{
    Component c;
    c.id = "c" + std::to_string(++d.componentCounter);
    c.name = name.empty() ? uniqueComponentName(d, "Component") : name;
    if (d.component(c.name))
        throw FeatureError("a component named '" + c.name + "' already exists");
    const std::string id = c.id;
    d.components.push_back(std::move(c));
    placeComponent(d, id, d.activeComponent, Xform(), "");
    return id;
}

bool applyAssemblyOp(std::string_view op, Json& args, Definition& d, Json& result, std::string& label,
                     const Assembly* current, const ModelState* finalState)
{
    if (op == "component.create") {
        Component c;
        c.id = "c" + std::to_string(++d.componentCounter);
        c.name = args.value("name", std::string());
        if (c.name.empty())
            c.name = uniqueComponentName(d, "Component");
        if (d.component(c.name))
            throw FeatureError("'name': a component named '" + c.name + "' already exists");
        const std::string parent = args.contains("parent") ? componentId(d, args["parent"], "parent") : d.activeComponent;
        const std::string id = c.id, name = c.name;
        d.components.push_back(std::move(c));
        const Xform at = args.contains("transform") ? parseTransform(args["transform"], "transform") : Xform();
        // (its occurrence named as given, else "<component>:<n>": an inserted design named "Shaft:1" is the occurrence Shaft:1)
        Occurrence& o = placeComponent(d, id, parent, at, args.value("occurrence_name", std::string()));
        o.grounded = args.value("grounded", false);   // (fixed where it's placed: no solve to read, as occurrence.ground needs)
        result["id"] = id;
        result["name"] = name;
        result["occurrence"] = o.id;
        result["occurrence_name"] = o.name;
        result["path"] = firstPathOf(d, o);
        if (args.value("activate", false))
            d.activeComponent = id;
        label = "New component " + name;
        return true;
    }
    if (op == "component.activate") {
        if (!args.contains("component"))
            throw FeatureError("missing 'component' (its id or name; null: the root)");
        d.activeComponent = componentId(d, args["component"], "component");
        const Component* c = d.component(d.activeComponent);
        label = "Activate " + (c ? c->name : std::string("the root"));
        result["active"] = d.activeComponent;
        return true;
    }
    if (op == "component.rename") {
        const std::string id = componentId(d, args.value("component", Json()), "component");
        const std::string name = required(args, "name");
        if (id.empty())
            throw FeatureError("'component': the root takes the design's name (doc.rename)");
        if (name.empty())
            throw FeatureError("'name': a component's name can't be empty");
        if (const Component* other = d.component(name); other && other->id != id)
            throw FeatureError("'name': a component named '" + name + "' already exists");
        for (Component& c : d.components)
            if (c.id == id)
                c.name = name;
        label = "Rename component to " + name;
        return true;
    }
    if (op == "component.delete") {
        const std::string id = componentId(d, args.value("component", Json()), "component");
        if (id.empty())
            throw FeatureError("'component': the root can't be deleted");
        std::set<std::string> gone;
        for (const Occurrence& o : d.occurrences)
            if (o.component == id)
                gone.insert(o.id);
        const Component* c = d.component(id);
        label = "Delete component " + (c ? c->name : id);
        if (gone.empty()) {
            dropFeatures(d, [&](const FeatureDef& f) { return f.component == id; });
            std::erase_if(d.components, [&](const Component& x) { return x.id == id; });
            if (d.activeComponent == id)
                d.activeComponent.clear();
        } else {
            removeOccurrences(d, gone);
        }
        return true;
    }
    if (op == "component.from_bodies") {
        if (!args.contains("bodies") || !args["bodies"].is_array() || args["bodies"].empty())
            throw FeatureError("missing 'bodies' (a list of bodies)");
        if (!finalState)
            throw FeatureError("'bodies': nothing built yet");
        Json items = Json::array(), made = Json::array();
        size_t k = 0;
        for (const Json& ref : args["bodies"]) {
            const std::string r = ref.is_string() ? ref.get<std::string>() : "";
            const Body* b = finalState->body(r);
            if (!b)
                for (const auto& [id, name] : d.bodyNames)
                    if (name == r)
                        b = finalState->body(id);
            if (!b)
                for (const auto& x : finalState->bodies)
                    if (x->name == r && !d.bodyNames.count(x->id))
                        b = x.get();
            if (!b)
                throw FeatureError("'bodies': no body " + ref.dump());
            const auto nm = d.bodyNames.find(b->id);
            std::string name = nm != d.bodyNames.end() ? nm->second : b->name;
            if (args.contains("names") && args["names"].is_array() && k < args["names"].size())
                name = args["names"][k].get<std::string>();
            if (d.component(name))
                name = uniqueComponentName(d, name + "_");
            Component c;
            c.id = "c" + std::to_string(++d.componentCounter);
            c.name = name;
            const std::string id = c.id;
            d.components.push_back(std::move(c));
            const Occurrence& o = placeComponent(d, id, b->owner, Xform(), "");
            items.push_back({{"body", b->id}, {"component", id}});
            made.push_back({{"id", id}, {"name", name}, {"occurrence", o.id}, {"path", firstPathOf(d, o)}, {"body", b->id}});
            ++k;
        }
        auto f = std::make_shared<FeatureDef>();
        f->type = "to_component";
        f->id = "f" + std::to_string(++d.featureCounter);
        f->name = d.uniqueFeatureName("ComponentFromBody");
        f->component = d.activeComponent;
        f->data = {{"items", items}};
        const size_t at = size_t(d.activeCount());
        d.features.insert(d.features.begin() + long(at), f);
        if (d.rollback >= 0)
            ++d.rollback;
        result["components"] = std::move(made);
        result["feature"] = f->id;
        label = "Components from bodies";
        return true;
    }
    if (op == "occurrence.add" || op == "occurrence.copy") {
        std::string component, parent;
        Xform at;
        if (op == "occurrence.add") {
            component = componentId(d, args.value("component", Json()), "component");
            if (component.empty())
                throw FeatureError("'component': the root can't be placed");
            parent = args.contains("parent") ? componentId(d, args["parent"], "parent") : d.activeComponent;
        } else {
            std::string path;
            const Occurrence& o = occurrenceAt(d, required(args, "occurrence"), path);
            component = o.component;
            parent = o.parent;
            at = fromTransform(o.transform);
        }
        if (args.contains("transform"))
            at = parseTransform(args["transform"], "transform");
        std::string source;
        if (op == "occurrence.copy") {
            std::string path;
            source = occurrenceAt(d, required(args, "occurrence"), path).id;
        }
        Occurrence& o = placeComponent(d, component, parent, at, args.value("name", std::string()));
        o.grounded = args.value("grounded", false);
        result["id"] = o.id;
        result["name"] = o.name;
        result["path"] = firstPathOf(d, o);
        label = "Place " + o.name;
        if (op == "occurrence.copy") {
            // On the timeline (Fusion's paste of a component), where the marker is.
            auto f = std::make_shared<FeatureDef>();
            f->type = "copy_component";
            f->id = "f" + std::to_string(++d.featureCounter);
            f->name = d.uniqueFeatureName("CopyComponent");
            f->component = parent;
            f->data = {{"occurrence", o.id}, {"source", source}};
            const size_t where = size_t(d.activeCount());
            d.features.insert(d.features.begin() + long(where), f);
            if (d.rollback >= 0)
                ++d.rollback;
            result["feature"] = f->id;
            label = "Copy " + o.name;
        }
        return true;
    }
    if (op == "occurrence.move") {
        std::string path;
        Occurrence& o = occurrenceAt(d, required(args, "occurrence"), path);
        const Xform x = parseTransform(args.contains("transform") ? args["transform"] : args, "transform");
        Xform now = fromTransform(o.transform);
        if (auto it = d.instancePoses.find(path); it != d.instancePoses.end())
            now = fromTransform(it->second);
        setLocalPose(d, o, path, args.value("relative", false) ? x * now : x);
        label = "Move " + o.name;
        return true;
    }
    if (op == "occurrence.replace") {
        // Fusion's Replace Component, for one occurrence: it shows another component from here on, its name, place and
        // grounding kept (the joints on it find what they can on the new one at the regeneration).
        std::string path;
        Occurrence& o = occurrenceAt(d, required(args, "occurrence"), path);
        const std::string component = componentId(d, args.value("component", Json()), "component");
        if (component.empty())
            throw FeatureError("'component': the root can't be placed");
        // Not inside itself: the new component may not hold, at any depth, the one this occurrence is in.
        std::function<bool(const std::string&)> holds = [&](const std::string& c) {
            if (c == o.parent)
                return true;
            for (const Occurrence& x : d.occurrences)
                if (x.parent == c && holds(x.component))
                    return true;
            return false;
        };
        if (component == o.parent || holds(component))
            throw FeatureError("'component': it holds the component this occurrence is in");
        const std::string old = o.component;
        o.component = component;
        // What was kept per instance inside the old component no longer applies.
        for (auto it = d.instancePoses.begin(); it != d.instancePoses.end();)
            it = it->first.rfind(path + "/", 0) == 0 ? d.instancePoses.erase(it) : std::next(it);
        for (auto it = d.jointValues.begin(); it != d.jointValues.end();) {
            const size_t at = it->first.find('@');
            const bool inside = at != std::string::npos &&
                                (it->first.substr(at + 1) == path || it->first.compare(at + 1, path.size() + 1, path + "/") == 0);
            it = inside ? d.jointValues.erase(it) : std::next(it);
        }
        result["path"] = path;
        result["from"] = old;
        label = "Replace " + o.name;
        return true;
    }
    if (op == "occurrence.rename") {
        std::string path;
        Occurrence& o = occurrenceAt(d, required(args, "occurrence"), path);
        const std::string name = required(args, "name");
        if (name.empty())
            throw FeatureError("'name': an occurrence's name can't be empty");
        o.name = name;
        label = "Rename occurrence to " + name;
        return true;
    }
    if (op == "occurrence.delete") {
        std::string path;
        const Occurrence& o = occurrenceAt(d, required(args, "occurrence"), path);
        label = "Delete " + o.name;
        removeOccurrences(d, {o.id});
        return true;
    }
    if (op == "occurrence.ground") {
        std::string path;
        Occurrence& o = occurrenceAt(d, required(args, "occurrence"), path);
        o.grounded = args.value("grounded", true);
        // Where it stands now is where it stays.
        if (current)
            if (const int i = current->instanceOf(path); i > 0)
                setLocalPose(d, o, path, current->poses[size_t(current->instances[size_t(i)].parent)].inverse() * current->poses[size_t(i)]);
        label = std::string(o.grounded ? "Ground " : "Unground ") + o.name;
        return true;
    }
    if (op == "assembly.pose") {
        if (args.contains("poses"))
            for (auto it = args["poses"].begin(); it != args["poses"].end(); ++it) {
                std::string path;
                Occurrence& o = occurrenceAt(d, it.key(), path);
                setLocalPose(d, o, path, parseTransform(it.value(), "poses"));
            }
        if (args.contains("values"))
            for (auto it = args["values"].begin(); it != args["values"].end(); ++it)
                setJointValues(d, it.key(), it.value().get<std::vector<double>>());
        label = args.value("label", std::string("Move"));
        return true;
    }
    if (op == "joint.lock") {
        const std::string ref = required(args, "joint");
        const FeaturePtr f = d.feature(ref);
        if (!f || f->type != "joint")
            throw FeatureError("'joint': no joint '" + ref + "'");
        const bool locked = args.value("locked", true);
        auto changed = std::make_shared<FeatureDef>(*d.feature(ref));
        changed->data["locked"] = locked;
        if (locked)
            changed->data["locked_values"] = args.value("values", Json::object());
        for (auto& feature : d.features)
            if (feature->id == f->id) {
                feature = std::move(changed);
                break;
            }
        result["locked"] = locked;
        label = std::string(locked ? "Lock " : "Unlock ") + f->name;
        return true;
    }
    if (op == "joint.drive") {
        const std::string ref = required(args, "joint");
        const FeaturePtr f = d.feature(ref);
        if (!f || f->type != "joint")
            throw FeatureError("'joint': no joint '" + ref + "'");
        if (f->data.value("locked", false))
            throw FeatureError(f->name + " is locked: unlock it to move it");
        const auto type = as::jointTypeFromName(f->data.value("type", std::string()));
        const auto names = type ? jointValueNames(*type) : std::vector<std::string>{};
        if (names.empty())
            throw FeatureError("'joint': " + f->name + " doesn't move");
        const std::string prefix = args.value("prefix", std::string());
        const std::string key = prefix.empty() ? f->id : f->id + "@" + prefix;
        std::vector<double> q;
        if (std::vector<double> v = storedJointValues(d, key); !v.empty())
            q = std::move(v);
        else if (current)
            for (size_t j = 0; j < current->joints.size(); ++j)
                if (current->joints[j].key == key)
                    q.assign(current->values[j].begin(), current->values[j].begin() + long(names.size()));
        q.resize(names.size(), 0.0);
        const Json values = args.contains("values") ? args["values"] : args.value("value", Json());
        const auto evalValue = [&](const Json& v, const std::string& name) {
            const bool angle = name != "slide" && name != "slide1" && name != "slide2" && name != "slide3";
            if (v.is_number())
                return v.get<double>() * (angle ? 3.14159265358979323846 / 180.0 : 1.0);
            if (!v.is_string())
                throw FeatureError("'values': '" + name + "' must be a number or an expression");
            try {
                return evaluateExpression(v.get<std::string>(), angle ? UnitKind::Angle : UnitKind::Length, d.params, d.params.evaluate());
            } catch (const ExprError& e) {
                throw FeatureError("'values': '" + v.get<std::string>() + "': " + e.what());
            }
        };
        if (values.is_object()) {
            for (auto it = values.begin(); it != values.end(); ++it) {
                const auto n = std::find(names.begin(), names.end(), it.key());
                if (n == names.end())
                    throw FeatureError("'values': " + f->name + " has no '" + it.key() + "'");
                q[size_t(n - names.begin())] = evalValue(it.value(), it.key());
            }
        } else if (!values.is_null()) {
            q[0] = evalValue(values, names[0]);
        } else {
            throw FeatureError("missing 'values'");
        }
        setJointValues(d, key, q);
        label = "Drive " + f->name;
        return true;
    }
    if (op == "pose.save" || op == "pose.activate" || op == "pose.rename" || op == "pose.delete") {
        const std::string name = required(args, "name");
        auto it = std::find_if(d.namedPoses.begin(), d.namedPoses.end(), [&](const NamedPose& p) { return p.name == name; });
        if (op == "pose.save") {
            if (name.empty())
                throw FeatureError("'name': a pose needs a name");
            if (!args.contains("poses") || !args["poses"].is_object())
                throw FeatureError("'poses': nothing placed to keep (an assembly's occurrences)");
            NamedPose p;
            p.name = name;
            p.poses = args["poses"];
            p.values = args.value("values", Json::object());
            if (it != d.namedPoses.end())
                *it = std::move(p);
            else
                d.namedPoses.push_back(std::move(p));
            label = "Save pose " + name;
            return true;
        }
        if (it == d.namedPoses.end())
            throw FeatureError("'name': no pose '" + name + "'");
        if (op == "pose.delete") {
            d.namedPoses.erase(it);
            label = "Delete pose " + name;
            return true;
        }
        if (op == "pose.rename") {
            const std::string to = required(args, "to");
            if (to.empty())
                throw FeatureError("'to': a pose needs a name");
            if (to != name && std::any_of(d.namedPoses.begin(), d.namedPoses.end(), [&](const NamedPose& p) { return p.name == to; }))
                throw FeatureError("'to': there's a pose '" + to + "' already");
            it->name = to;
            label = "Rename pose " + name + " to " + to;
            return true;
        }
        // Activate. Reached through the joints (Document: LiveAssembly::goToPose from where things stand, what it moved in
        // "reached", as assembly.pose takes it): written as it came out, so the regeneration finds every loop closed there.
        if (args.contains("reached") && args["reached"].is_object()) {
            const Json& reached = args["reached"];
            if (reached.contains("poses") && reached["poses"].is_object())
                for (auto e = reached["poses"].begin(); e != reached["poses"].end(); ++e) {
                    std::string path;
                    try {
                        Occurrence& o = occurrenceAt(d, e.key(), path);
                        setLocalPose(d, o, path, parseTransform(e.value(), "reached"));
                    } catch (const FeatureError&) {
                    }
                }
            if (reached.contains("values") && reached["values"].is_object())
                for (auto e = reached["values"].begin(); e != reached["values"].end(); ++e)
                    if (e.value().is_array())
                        setJointValues(d, e.key(), e.value().get<std::vector<double>>());
            result["missing"] = args.value("missing", Json::array());
            label = "Pose " + name;
            return true;
        }
        // Nothing placed to go through (no assembly yet): every occurrence still here where the pose has it, every joint
        // still here at its values.
        const NamedPose p = *it;
        Json missing = Json::array();
        for (auto e = p.poses.begin(); e != p.poses.end(); ++e) {
            std::string path;
            Occurrence* o = nullptr;
            try {
                o = &occurrenceAt(d, e.key(), path);
            } catch (const FeatureError&) {
                missing.push_back(e.key());
                continue;
            }
            setLocalPose(d, *o, path, parseTransform(e.value(), "poses"));
        }
        for (auto e = p.values.begin(); e != p.values.end(); ++e) {
            const std::string id = e.key().substr(0, e.key().find('@'));
            if (!d.feature(id) || !e.value().is_array()) {
                missing.push_back(e.key());
                continue;
            }
            setJointValues(d, e.key(), e.value().get<std::vector<double>>());
        }
        result["missing"] = std::move(missing);
        label = "Pose " + name;
        return true;
    }
    return false;
}

} // namespace cc::doc
