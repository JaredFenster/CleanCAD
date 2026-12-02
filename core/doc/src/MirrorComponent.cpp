// Fusion's assembly Mirror / SolidWorks' Mirror Components, for the window (Python's d.mirror_component does the same):
// an inserted design's occurrence mirrored across a plane of this design, as a component of its own linked to the same file.
// Placed M_P T M_YZ with the part mirrored across its own YZ when built (features/BaseFeature.cpp), so its world geometry is
// M_P T G; a mirrored one mirrored again (M_P T M_had) is the plain part, one more occurrence of it.

#include "cc/doc/Project.h"

#include "cc/doc/Assembly.h"
#include "cc/doc/Definition.h"
#include "features/Common.h"

#include <gp_Ax2.hxx>
#include <gp_Trsf.hxx>

namespace cc::doc {

namespace {

gp_Trsf trsfOf(const Json& m)
{
    if (!m.is_array() || m.size() != 12)
        throw OpError("an occurrence's transform is 12 numbers");
    gp_Trsf t;
    t.SetValues(m[0].get<double>(), m[1].get<double>(), m[2].get<double>(), m[3].get<double>(), m[4].get<double>(), m[5].get<double>(),
                m[6].get<double>(), m[7].get<double>(), m[8].get<double>(), m[9].get<double>(), m[10].get<double>(), m[11].get<double>());
    return t;
}

Json numbersOf(const gp_Trsf& t)
{
    Json out = Json::array();
    for (int r = 1; r <= 3; ++r)
        for (int c = 1; c <= 4; ++c)
            out.push_back(t.Value(r, c));
    return out;
}

gp_Trsf mirrorTrsf(const Json& spec)
{
    std::optional<gp_Ax2> ax;
    try {
        ax = features::mirrorPlaneOf(spec);
    } catch (const FeatureError& e) {
        throw OpError(e.what());
    }
    if (!ax)
        throw OpError("'plane': the plane to mirror across");
    gp_Trsf t;
    t.SetMirror(*ax);
    return t;
}

} // namespace

Json planMirrorOccurrence(Document& doc, const std::string& occurrence, const Json& plane)
{
    LiveAssembly* live = doc.assembly();
    if (!live)
        throw OpError("nothing is placed here to mirror");
    const auto def = doc.definition();
    const Json info = live->describe(*def);
    const Json occurrences = info.value("occurrences", Json::array());   // (kept: occ points into it)
    const Json* occ = nullptr;
    for (const Json& o : occurrences)
        if (o.value("path", std::string()) == occurrence || o.value("id", std::string()) == occurrence ||
            o.value("name", std::string()) == occurrence)
            occ = &o;
    if (!occ)
        throw OpError("no occurrence '" + occurrence + "'");
    FeaturePtr feature;
    for (const FeaturePtr& f : def->features)
        if (f->type == "external_design" && f->component == occ->value("component", std::string()))
            feature = f;
    if (!feature || feature->data.value("source", std::string()).empty())
        throw OpError(occ->value("name", occurrence) + " isn't an inserted design: mirror its bodies with Mirror instead");
    const gp_Trsf across = mirrorTrsf(plane), world = trsfOf(occ->at("transform"));
    const Json had = feature->data.value("mirror", Json());
    Json local;   // the part's own mirror in the new component: none when it had one (mirrored twice: the plain part)
    gp_Trsf own;
    if (!had.is_null()) {
        own = mirrorTrsf(had);
    } else {
        local = "YZ";
        own = mirrorTrsf(local);
    }
    const gp_Trsf placed = across * world * own;
    Json options{{"transform", numbersOf(placed)}};
    if (!local.is_null())
        options["mirror"] = local;
    const Json simplify = feature->data.value("simplify", Json());
    if (!simplify.is_null())
        options["simplify"] = simplify;
    const std::string source = feature->data.value("source", std::string());
    const std::string configuration = feature->data.value("configuration", std::string());
    // Read the file only if that (mirrored or plain) insert isn't here already.
    bool here = false;
    for (const FeaturePtr& f : def->features)
        if (f->type == "external_design" && !f->component.empty() && f->data.value("source", std::string()) == source &&
            f->data.value("configuration", std::string()) == configuration && f->data.value("simplify", Json()) == simplify &&
            f->data.value("mirror", Json()) == local)
            here = true;
    return {{"source", source}, {"configuration", configuration}, {"options", options}, {"read", !here},
            {"name", occ->value("name", occurrence)}};
}

Json applyMirrorOccurrence(Document& doc, const Json& plan, Json prepared)
{
    const std::string source = plan.at("source").get<std::string>();
    Json options = plan.at("options");
    if (auto again = placeAgain(doc, source, plan.value("configuration", std::string()), options))
        return *again;
    if (prepared.is_null())
        throw OpError(std::filesystem::path(source).filename().string() + " wasn't read");
    prepared = simplifyPrepared(std::move(prepared), options.value("simplify", Json()));
    if (options.contains("mirror"))
        prepared["mirror"] = options["mirror"];
    else
        prepared.erase("mirror");
    Json placeOptions{{"transform", options["transform"]}};
    return applyInsert(doc, prepared, placeOptions);
}

Json mirrorOccurrence(Document& doc, const std::string& occurrence, const Json& plane)
{
    const Json plan = planMirrorOccurrence(doc, occurrence, plane);
    Json prepared;
    if (plan.value("read", true))
        prepared = prepareExternal(plan.at("source").get<std::string>(), plan.value("configuration", std::string()));
    return applyMirrorOccurrence(doc, plan, std::move(prepared));
}

} // namespace cc::doc
