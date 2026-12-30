#include "cc/ui/SketchEditor.h"
#include "cc/doc/SketchFragment.h"
#include "cc/render/Viewport.h"
#include "SketchEditorUtils.h"

#include <QApplication>
#include <QClipboard>
#include <QCursor>
#include <QMimeData>
#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <string_view>

namespace cc::ui {
namespace sk = cc::sketch;
using Json = cc::doc::Json;

namespace {
constexpr auto mime = "application/x-cleancad-sketch-v1";
constexpr auto maxBytes = 16 * 1024 * 1024;
constexpr double degrees = 180. / sketchdetail::kPi;
}

void SketchEditor::copySelection()
{
    if (m_selection.empty() || !shown()) {
        emit status(tr("Select sketch geometry to copy"));
        return;
    }
    try {
        const auto& s = *shown();
        Json add = Json::object(), outlines = Json::array();
        std::map<std::string, std::string> ids;
        auto fresh = [&](const std::string& id) {
            const auto name = "$" + std::to_string(ids.size());
            ids.emplace(id, name);
            return name;
        };
        // Share one new point for each original handle, even at the origin
        // or on a linked edge. Nothing in the copy references the old file.
        auto point = [&](const std::string& name) {
            const auto* p = s.point(name);
            if (!p)
                throw std::invalid_argument("Missing sketch point");
            if (!ids.count(p->id))
                add["points"][fresh(p->id)] = {p->x, p->y};
            return ids.at(p->id);
        };
        for (const auto& id : m_selection) {
            if (s.isBuiltin(id))
                continue;
            if (s.point(id)) {
                point(id);
                continue;
            }
            const auto* c = s.curve(id);
            if (!c)
                continue;
            Json curve = {{"id", fresh(id)}, {"construction", c->construction}};
            if (c->centerline) curve["centerline"] = true;
            if (c->infinite) curve["infinite"] = true;
            if (!c->center.empty()) curve["center"] = point(c->center);
            switch (c->type) {
            case sk::CurveType::Line:
                curve["type"] = "line";
                curve["p0"] = point(c->a);
                curve["p1"] = point(c->b);
                break;
            case sk::CurveType::Circle:
                curve["type"] = "circle";
                curve["radius"] = c->radius;
                break;
            case sk::CurveType::Ellipse:
                curve["type"] = "ellipse";
                curve["major"] = point(c->a);
                curve["minor"] = c->radius;
                break;
            case sk::CurveType::Arc:
            case sk::CurveType::Conic:
                curve["start"] = point(c->a);
                curve["end"] = point(c->b);
                if (c->type == sk::CurveType::Arc) {
                    curve["type"] = "arc";
                } else {
                    curve["type"] = "conic";
                    curve["apex"] = point(c->apex);
                    curve["rho"] = c->rho;
                }
                break;
            case sk::CurveType::Spline:
            case sk::CurveType::FitSpline:
                curve["type"] = c->type == sk::CurveType::Spline ? "spline" : "fit_spline";
                for (const auto& p : c->poles)
                    curve["points"].push_back(point(p));
                if (!c->handle0.empty()) curve["handle0"] = point(c->handle0);
                if (!c->handle1.empty()) curve["handle1"] = point(c->handle1);
                if (!c->knots.empty()) {
                    curve["degree"] = c->degree;
                    curve["knots"] = c->knots;
                    curve["weights"] = c->weights;
                }
                break;
            }
            add["curves"].push_back(std::move(curve));
        }
        for (auto tx : m_data.value("texts", Json::array())) {
            const std::string id = tx.at("id");
            const auto* t = textOf(id);
            if (!m_selection.count(id) || !t)
                continue;
            tx["id"] = fresh(id);
            tx["at"] = point(t->anchor);
            for (const char* key : {"height", "angle"})
                if (tx.contains(key) && tx[key].is_string()) {
                    const bool angle = std::string_view(key) == "angle";
                    tx[key] = evaluate(QString::fromStdString(tx[key].get<std::string>()), 0,
                                      angle ? cc::doc::UnitKind::Angle : cc::doc::UnitKind::Length) * (angle ? degrees : 1);
                }
            if (tx.contains("path")) {
                const std::string path = tx.at("path");
                if (!ids.count(path)) {
                    emit status(tr("Select the text path too before copying"));
                    return;
                }
                tx["path"] = ids.at(path);
            }
            if (tx.contains("box_points"))
                for (auto& corner : tx["box_points"])
                    corner = point(corner.get<std::string>());
            const auto* anchor = s.point(t->anchor);
            for (auto path : t->outlines) {
                for (auto& q : path) {
                    q[0] += anchor->x;
                    q[1] += anchor->y;
                }
                outlines.push_back(path);
            }
            add["texts"].push_back(std::move(tx));
        }
        if (!add.contains("points")) {
            emit status(tr("Select sketch geometry to copy"));
            return;
        }

        // Keep only complete relationships. Dimensions snapshot the solved
        // size and receive independent parameters in the destination.
        auto refs = [&](const std::vector<std::string>& source, bool angle = false) {
            std::vector<std::string> local;
            for (const auto& id : source) {
                if (angle && (id == sk::kAxisX || id == sk::kAxisY)) {
                    local.push_back(id);   // directed angle in the destination plane
                    continue;
                }
                const auto* p = s.point(id);
                const auto it = ids.find(p ? p->id : id);
                if (it == ids.end())
                    return std::vector<std::string>{};
                local.push_back(it->second);
            }
            return local;
        };
        int serial = 0;
        for (const auto& k : s.constraints) {
            if (k.type == sk::ConstraintType::Fix || k.type == sk::ConstraintType::Pierce ||
                (k.type == sk::ConstraintType::Translated && k.id.find(".box") != std::string::npos))
                continue;
            const auto local = refs(k.refs);
            if (local.empty())
                continue;
            Json c = {{"id", "$k" + std::to_string(++serial)}, {"type", sk::constraintTypeName(k.type)}, {"refs", local}};
            if (k.flip) c["flip"] = k.flip;
            if (k.half) c["half"] = k.half == 2 ? "middle" : "across";
            if (k.type == sk::ConstraintType::Rotated) c["value"] = k.value * degrees;
            if (k.type == sk::ConstraintType::Translated) {
                c["value"] = k.value;
                c["value2"] = k.value2;
            }
            add["constraints"].push_back(std::move(c));
        }
        std::map<std::string, const sk::Dimension*> sizes;
        for (const auto& d : s.dimensions)
            sizes.emplace(d.id, &d);
        for (auto item : m_data.value("dimensions", Json::array())) {
            const auto it = sizes.find(item.at("id").get<std::string>());
            if (it == sizes.end())
                continue;
            const auto& dim = *it->second;
            const auto local = refs(dim.refs, dim.type == sk::DimensionType::Angle);
            if (local.empty())
                continue;
            item["id"] = "$d" + std::to_string(++serial);
            item["refs"] = local;
            if (!dim.driven)
                item["value"] = dim.value * (dim.type == sk::DimensionType::Angle ? degrees : 1);
            else
                item.erase("value");
            if (ids.count(dim.vertex))
                item["vertex"] = ids.at(dim.vertex);
            else
                item.erase("vertex");
            add["dimensions"].push_back(std::move(item));
        }
        const auto bytes = Json{{"add", add}, {"outlines", outlines}}.dump();
        if (bytes.size() > maxBytes) {
            emit status(tr("Selection too large to copy"));
            return;
        }
        auto* content = new QMimeData;
        content->setData(mime, QByteArray::fromStdString(bytes));
        QApplication::clipboard()->setMimeData(content);
        emit status(tr("Copied sketch geometry. Paste in any sketch with Ctrl+V"));
    } catch (const std::exception&) {
        emit status(tr("Couldn't copy this selection"));
    }
}

void SketchEditor::beginPaste()
{
    const auto* data = QApplication::clipboard()->mimeData();
    if (!data || !data->hasFormat(mime)) {
        emit status(tr("Copy sketch geometry first"));
        return;
    }
    try {
        const auto bytes = data->data(mime);
        if (bytes.size() > maxBytes)
            throw std::invalid_argument("Oversized sketch fragment");
        auto packet = Json::parse(bytes.constData(), bytes.constData() + bytes.size());
        Paste preview;
        preview.add = std::move(packet.at("add"));
        const auto s = cc::doc::features::parseSketchFragment(preview.add);
        // Sample once. Mouse movement only translates the overlay.
        for (const auto& c : s.curves)
            if (!s.isBuiltin(c.id))
                preview.strokes.push_back({sk::sampleCurve(s, c, 96), c.construction, c.centerline});
        for (const auto& path : packet.at("outlines"))
            preview.strokes.push_back({path.get<std::vector<std::array<double, 2>>>(), false, false});
        for (const auto& p : s.points)
            if (!s.isBuiltin(p.id))
                preview.points.push_back({p.x, p.y});
        if (preview.points.empty())
            return;
        auto lo = preview.points.front(), hi = lo;
        auto grow = [&](const auto& p) {
            for (int k = 0; k < 2; ++k) {
                lo[k] = std::min(lo[k], p[k]);
                hi[k] = std::max(hi[k], p[k]);
            }
        };
        for (const auto& p : preview.points) grow(p);
        for (const auto& stroke : preview.strokes)
            for (const auto& p : stroke.path) grow(p);
        preview.u = (lo[0] + hi[0]) / 2;
        preview.v = (lo[1] + hi[1]) / 2;
        setTool(Tool::Select);
        m_paste = std::move(preview);
        if (!m_haveCursor) {
            auto* view = m_viewport->view();
            m_cursor = view->mapFromGlobal(QCursor::pos());
            if (!QRectF(QPointF(), view->size()).contains(m_cursor))
                m_cursor = QPointF(view->width() / 2., view->height() / 2.);
            m_haveCursor = true;
        }
        m_hoverSnap = snapAt(m_cursor);
        rebuildOverlay();
        emit status(tr("Move the copy and click to place it. Esc cancels."));
    } catch (const std::exception&) {
        emit status(tr("The clipboard does not contain a valid sketch selection"));
    }
}

void SketchEditor::placePaste()
{
    if (!m_paste || !m_hoverSnap)
        return;
    Json add = m_paste->add;
    auto translate = [&](Json& xy) {
        xy[0] = xy[0].get<double>() + (m_hoverSnap->u - m_paste->u);
        xy[1] = xy[1].get<double>() + (m_hoverSnap->v - m_paste->v);
    };
    for (auto& xy : add["points"])
        translate(xy);
    if (add.contains("dimensions"))
        for (auto& d : add["dimensions"])
            if (d.contains("at"))
                translate(d["at"]);
    Json result;
    if (!apply({{"add", add}}, tr("Paste sketch geometry"), &result))
        return;
    m_selection.clear();
    const auto& ids = result.at("ids");
    for (const auto& [name, xy] : add["points"].items())
        m_selection.insert(ids.at(name).get<std::string>());
    for (const char* key : {"curves", "texts"})
        if (add.contains(key))
            for (const auto& item : add[key])
                m_selection.insert(ids.at(item.at("id").get<std::string>()).get<std::string>());
    cancelPaste();
}

void SketchEditor::cancelPaste()
{
    m_paste.reset();
    m_hoverSnap.reset();
    m_pressed = false;
    m_idleEsc.invalidate();
    rebuildOverlay();
}

} // namespace cc::ui
