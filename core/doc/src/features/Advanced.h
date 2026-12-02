#pragma once

#include "Common.h"
#include "cc/doc/Assembly.h"
#include "cc/doc/Definition.h"
#include <BRepBuilderAPI_Transform.hxx>
#include <BRep_Builder.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Compound.hxx>
#include <cmath>

namespace cc::doc::features::advanced {
inline gp_Trsf placement(const BuildContext& ctx, const Json& ref, const std::string& owner)
{
    if (ref.contains("context"))
        return contextTrsf(ref["context"]);
    if (ref.contains("occurrence") || owner == ctx.feature.component)
        return {};
    auto placed = storedPlacement(ctx.def);
    return componentPlacement(ctx.def, placed.get(), ctx.feature.component).Inverted() *
           componentPlacement(ctx.def, placed.get(), owner);
}
inline std::vector<TopoDS_Face> faces(BuildContext& ctx, const Json& refs, const char* field)
{
    const Json list = refs.is_array() ? refs : Json::array({refs});
    std::vector<TopoDS_Face> out;
    for (const auto& hit : ctx.resolve(refs, field)) {
        if (!hit.body || hit.kind != RefKind::Face)
            throw FeatureError(std::string(field) + ": select faces");
        for (int index : hit.topo) {
            const auto source = TopoDS::Face(hit.body->topology()->faces(index + 1));
            const auto tr = placement(ctx, list.at(hit.source), hit.body->owner);
            out.push_back(tr.Form() == gp_Identity ? source
                                                   : TopoDS::Face(BRepBuilderAPI_Transform(source, tr, true).Shape()));
        }
    }
    if (out.empty())
        throw FeatureError(std::string(field) + ": select at least one face");
    return out;
}
inline TopoDS_Face face(BuildContext& ctx, const Json& ref, const char* field = "face")
{
    auto fs = faces(ctx, ref, field);
    if (fs.size() != 1)
        throw FeatureError(std::string(field) + ": select exactly one face");
    return fs.front();
}
inline TopoDS_Shape compound(const std::vector<TopoDS_Shape>& shapes)
{
    BRep_Builder b;
    TopoDS_Compound c;
    b.MakeCompound(c);
    for (const auto& s : shapes)
        b.Add(c, s);
    return c;
}
inline double positive(BuildContext& ctx, const Json& d, const char* key, double fallback)
{
    double v = d.contains(key) ? ctx.length(d[key]) : fallback;
    if (!std::isfinite(v) || v <= 0)
        throw FeatureError(std::string(key) + " must be positive");
    return v;
}
inline int count(BuildContext& ctx, const Json& d, const char* key, int fallback, int lo, int hi)
{
    double v = d.contains(key) ? ctx.number(d[key]) : fallback;
    if (!std::isfinite(v) || v < lo || v > hi || v != std::floor(v))
        throw FeatureError(std::string(key) + " must be a whole number from " + std::to_string(lo) + " to " +
                           std::to_string(hi));
    return int(v);
}
inline std::vector<std::string> references(const Json& d)
{
    std::vector<std::string> out;
    std::function<void(const Json&)> walk = [&](const Json& j) {
        if (j.is_object())
            for (auto it = j.begin(); it != j.end(); ++it) {
                if (it.key() == "sketch" && it.value().is_string())
                    out.push_back(it.value().get<std::string>());
                else
                    walk(it.value());
            }
        else if (j.is_array())
            for (const auto& item : j)
                walk(item);
    };
    walk(d);
    for (const char* key : {"plane", "axis", "direction"})
        if (d.contains(key) && d[key].is_string()) {
            const auto value = d[key].get<std::string>();
            if (value != "XY" && value != "XZ" && value != "YZ" && value != "X" && value != "Y" && value != "Z" &&
                value != "O")
                out.push_back(value);
        }
    return out;
}
} // namespace cc::doc::features::advanced
