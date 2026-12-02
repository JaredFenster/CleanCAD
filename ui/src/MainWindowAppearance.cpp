#include "cc/ui/MainWindow.h"
#include "cc/ui/Browser.h"
#include "cc/doc/Appearance.h"
#include "cc/render/Viewport.h"
#include "cc/render/ViewWindow.h"
#include <QImage>
#include <spdlog/spdlog.h>
#include <cmath>
#include <set>

namespace cc::ui {
namespace {
using cc::doc::Json;
QImage finishImage(const cc::doc::Appearance& look)
{
    QImage image;
    if (look.surface.contains("texture")) {
        const std::string& encoded = look.surface["texture"].at("image").get_ref<const std::string&>();
        image = QImage::fromData(QByteArray::fromBase64(QByteArray::fromStdString(encoded)));
        if (image.isNull()) throw std::runtime_error("Cannot decode appearance texture");
    } else if (look.surface.value("pattern", "") == "carbon_fiber") {
        image = QImage(256, 256, QImage::Format_RGBA8888);
        for (int y = 0; y < 256; ++y) for (int x = 0; x < 256; ++x) {
            const bool over = ((x / 64 + y / 64) % 2) == 0;
            const double along = (over ? y : x) % 64 / 63.0;
            const double fiber = .5 + .5 * std::cos((over ? x : y) * 3.141592653589793 / 3);
            const int shade = int(20 + 40 * std::sin(along * 3.141592653589793) + 13 * fiber);
            image.setPixelColor(x, y, QColor(shade, shade + 1, shade + 3));
        }
    } else {
        image = QImage(1, 1, QImage::Format_RGBA8888);
        image.fill(Qt::white);
    }
    image = image.convertToFormat(QImage::Format_RGBA8888);
    const QColor tint(QString::fromStdString(look.color.empty() ? "#ffffff" : look.color));
    for (int y = 0; y < image.height(); ++y) {
        auto* row = image.scanLine(y);
        for (int x = 0; x < image.width(); ++x) {
            row[x*4] = uchar(row[x*4] * tint.red() / 255);
            row[x*4+1] = uchar(row[x*4+1] * tint.green() / 255);
            row[x*4+2] = uchar(row[x*4+2] * tint.blue() / 255);
        }
    }
    return image.convertToFormat(QImage::Format_RGBA8888_Premultiplied);
}
void append(cc::render::ModelImage& image, cc::doc::SurfaceTriangles triangles)
{
    image.vertices.insert(image.vertices.end(), triangles.vertices.begin(), triangles.vertices.end());
    image.normals.insert(image.normals.end(), triangles.normals.begin(), triangles.normals.end());
}
}

void MainWindow::updatePictures(const cc::doc::RegenResultPtr& r)
{
    std::vector<cc::render::ModelImage> items;
    if (!r || !r->finalState || !r->definition) { m_viewport->view()->setImages({}); return; }
    std::set<std::string> used;
    const auto& objects = m_viewport->scene().objects();
    bool hasFinishes = false;
    for (const auto& [id, a] : r->definition->bodyAppearance) hasFinishes |= !a.surface.empty();
    for (const auto& a : r->definition->faceAppearance) hasFinishes |= !a.look.surface.empty();
    for (const auto& [id, name] : r->definition->bodyMaterial)
        if (const auto* m = cc::doc::findMaterial(*r->definition, name)) hasFinishes |= !m->surface.empty();
    for (const auto& body : r->finalState->bodies) if (body) hasFinishes |= !body->surface.empty() || !body->faceSurfaces.empty();
    std::map<std::string, std::map<int, cc::doc::Appearance>> ownFaces;
    if (!m_componentColors && hasFinishes) for (const auto& f : r->definition->faceAppearance) {
        const auto at = cc::doc::resolveReference(*r->finalState, f.face);
        for (int topo : at.topo) ownFaces[at.body][topo] = f.look;
    }
    if (!m_componentColors && hasFinishes) for (const auto& object : objects) {
        const auto* body = r->finalState->body(object.id);
        if (!body || !object.mesh || object.id.rfind("preview:", 0) == 0) continue;
        auto base = cc::doc::bodyAppearance(*r->definition, *body);
        if (base.surface.empty() && body->faceSurfaces.empty() && !ownFaces.count(body->id)) continue;
        std::map<int, cc::doc::Appearance> faces;
        if (!base.surface.contains("skin"))
            for (const auto& [topo, color] : body->faceLooks) faces[topo] = {color, {}, body->faceSurfaces.count(topo) ? body->faceSurfaces.at(topo) : Json::object()};
        if (const auto found = ownFaces.find(body->id); found != ownFaces.end())
            for (const auto& [face, look] : found->second) faces[face] = look;
        std::map<std::string, size_t> groups;
        try {
            if (base.surface.contains("skin")) cc::doc::validateSkin(*body, base.surface["skin"]);
            for (const auto& face : object.mesh->faces) {
                const auto& look = faces.count(int(face.topoIndex)) ? faces.at(int(face.topoIndex)) : base;
                if (look.surface.empty()) continue;
                const std::string key = look.color + look.surface.dump();
                auto group = groups.find(key);
                if (group == groups.end()) {
                    const size_t hash = std::hash<std::string>{}(key);
                    cc::render::ModelImage image;
                    image.id = "surface:" + object.id + ":" + std::to_string(hash);
                    used.insert(image.id);
                    auto& cache = m_pictureImages[image.id];
                    if (cache.first != hash || cache.second.isNull()) cache = {hash, finishImage(look)};
                    image.image = cache.second; image.imageKey = qint64(hash);
                    image.object = object.id; image.surface = true; image.layer = -1;
                    image.roughness = float(look.surface.value("roughness", .45));
                    image.metallic = float(look.surface.value("metallic", 0.0));
                    image.repeat = !look.surface.contains("skin");
                    group = groups.emplace(key, items.size()).first;
                    items.push_back(std::move(image));
                }
                append(items[group->second], cc::doc::appearanceTriangles(*body, *object.mesh, int(face.topoIndex), look.surface));
            }
        } catch (const std::exception& error) {
            showStatus(QString::fromUtf8(error.what()), 8000);
            spdlog::warn("Appearance {}: {}", body->id, error.what());
        }
    }
    int layer = 0;
    // Saved linked parts carry their stickers with their bodies. Locally added
    // decals are drawn afterward, so they can cover an inherited label.
    for (const auto& object : objects) {
        const auto* body = r->finalState->body(object.id);
        if (!body || !object.mesh || body->decals.empty()) continue;
        int index = 0;
        for (const auto& decal : body->decals) {
            cc::render::ModelImage image;
            image.id = "decal:" + object.id + ":" + std::to_string(index++);
            const std::string& encoded = decal.at("image").get_ref<const std::string&>();
            const size_t hash = std::hash<std::string>{}(encoded);
            used.insert(image.id);
            auto& cache = m_pictureImages[image.id];
            if (cache.first != hash || cache.second.isNull())
                cache = {hash, QImage::fromData(QByteArray::fromBase64(QByteArray::fromStdString(encoded))).convertToFormat(QImage::Format_RGBA8888_Premultiplied)};
            image.image = cache.second; image.imageKey = qint64(hash); image.object = object.id;
            image.opacity = decal.value("opacity", 1.f); image.layer = ++layer;
            try {
                const auto frame = cc::doc::decalFrame(decal.at("frame"));
                for (const auto& face : decal.at("faces"))
                    append(image, cc::doc::decalTriangles(*body, *object.mesh, face.get<int>(), frame, decal.at("width"), decal.at("height"), decal.value("mapping", "planar")));
                items.push_back(std::move(image));
            } catch (const std::exception& error) { showStatus(QString::fromUtf8(error.what()), 6000); }
        }
    }
    // Timeline order is intentional: a later sticker covers an earlier one.
    for (const auto& feature : r->definition->features) {
        ++layer;
        auto found = r->finalState->pictures.find(feature->id);
        if (found == r->finalState->pictures.end() || !m_browser->isShown("picture:" + feature->id)) continue;
        const auto& p = found->second;
        const auto& id = feature->id;
        const std::string encoded = feature->data.value("image", "");
        const size_t hash = std::hash<std::string>{}(encoded);
        used.insert(id);
        auto& cached = m_pictureImages[id];
        if (cached.first != hash || cached.second.isNull())
            cached = {hash, QImage::fromData(QByteArray::fromBase64(QByteArray::fromStdString(encoded))).convertToFormat(QImage::Format_RGBA8888_Premultiplied)};
        cc::render::ModelImage image;
        image.id = id; image.image = cached.second; image.imageKey = qint64(hash); image.opacity = float(p.opacity); image.layer = layer;
        if (!p.isDecal) {
            const gp_Vec x(p.frame.XDirection()), y(p.frame.YDirection());
            const auto o = p.frame.Location();
            const double w = p.width / 2, h = p.height / 2;
            const gp_Pnt corners[] = {o.Translated(-x*w-y*h), o.Translated(x*w-y*h), o.Translated(x*w+y*h), o.Translated(-x*w+y*h)};
            for (int k : {0,1,2,0,2,3}) image.vertices.insert(image.vertices.end(), {float(corners[k].X()), float(corners[k].Y()), float(corners[k].Z()),
                                                                                 k == 1 || k == 2 ? 1.f : 0.f, k >= 2 ? 0.f : 1.f});
            items.push_back(std::move(image));
        } else for (const auto& object : objects) {
            const auto* body = r->finalState->body(object.id);
            if (!body || body->id != p.body || !object.mesh) continue;
            auto placed = image; placed.id += "@" + object.id; placed.object = object.id;
            try {
                for (int face : p.faceTopo) append(placed, cc::doc::decalTriangles(*body, *object.mesh, face, p.frame, p.width, p.height, feature->data.value("mapping", "planar")));
                items.push_back(std::move(placed));
            } catch (const std::exception& error) { showStatus(QString::fromUtf8(error.what()), 6000); }
        }
    }
    std::erase_if(m_pictureImages, [&](const auto& item) { return !used.count(item.first); });
    m_viewport->view()->setImages(std::move(items));
}
} // namespace cc::ui
