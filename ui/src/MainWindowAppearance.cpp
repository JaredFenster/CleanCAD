#include "cc/ui/MainWindow.h"
#include "cc/ui/Browser.h"
#include "cc/ui/Theme.h"
#include "cc/doc/Appearance.h"
#include "cc/render/Viewport.h"
#include "cc/render/ViewWindow.h"
#include <QImage>
#include <QCoreApplication>
#include <QEventLoop>
#include <QElapsedTimer>
#include <QThreadPool>
#include <QThread>
#include <spdlog/spdlog.h>
#include <cmath>
#include <set>

namespace cc::ui {
struct PictureRequest {
    cc::doc::RegenResultPtr result;
    std::vector<cc::render::SceneObject> objects;
    std::set<std::string> visiblePictures;
    bool componentColors = false;
    uint64_t revision = 0;
};
struct PictureState {
    struct CachedSurface {
        std::shared_ptr<const cc::doc::Body> body;
        std::shared_ptr<const cc::kernel::MeshData> mesh;
        std::string signature;
        std::vector<cc::render::ModelImage> items;
    };
    // Requests/counters are GUI-thread-only. Caches belong to the single worker.
    std::optional<PictureRequest> next;
    bool running = false;
    uint64_t revision = 0, builds = 0, published = 0, discarded = 0;
    double lastMs = 0;
    std::map<std::string, std::pair<size_t, QImage>> images;
    std::map<std::string, CachedSurface> surfaces;
};
namespace {
using cc::doc::Json;
struct PictureResult {
    std::vector<cc::render::ModelImage> items;
    std::vector<QString> errors;
    double ms = 0;
};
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
        image.fill(theme::kCoverage);
    }
    image = image.convertToFormat(QImage::Format_RGBA8888);
    const QColor tint = look.color.empty() ? theme::kCoverage : QColor(QString::fromStdString(look.color));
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
void freeze(cc::render::ModelImage& image, const std::shared_ptr<const cc::kernel::MeshData>& mesh)
{
    if (!image.geometry) image.geometry = std::make_shared<cc::render::ModelImageGeometry>(
        cc::render::ModelImageGeometry{std::move(image.vertices), std::move(image.normals)});
    image.sourceMesh = mesh;
}

PictureResult buildPictures(const PictureRequest& request, PictureState& cache)
{
    const auto& r = request.result;
    PictureResult result;
    std::vector<cc::render::ModelImage> items;
    if (!r || !r->finalState || !r->definition) { cache.images.clear(); cache.surfaces.clear(); return result; }
    std::set<std::string> used;
    std::set<std::string> usedSurfaces;
    const auto& objects = request.objects;
    std::map<std::string, std::shared_ptr<const cc::doc::Body>> bodies;
    for (const auto& body : r->finalState->bodies) if (body) bodies[body->id] = body;
    bool hasFinishes = false;
    for (const auto& [id, a] : r->definition->bodyAppearance) hasFinishes |= !a.surface.empty();
    for (const auto& a : r->definition->faceAppearance) hasFinishes |= !a.look.surface.empty();
    for (const auto& [id, name] : r->definition->bodyMaterial)
        if (const auto* m = cc::doc::findMaterial(*r->definition, name)) hasFinishes |= !m->surface.empty();
    for (const auto& body : r->finalState->bodies) if (body) hasFinishes |= !body->surface.empty() || !body->faceSurfaces.empty();
    std::map<std::string, std::map<int, cc::doc::Appearance>> ownFaces;
    if (!request.componentColors && hasFinishes) for (const auto& f : r->definition->faceAppearance) {
        const auto at = cc::doc::resolveReference(*r->finalState, f.face);
        for (int topo : at.topo) ownFaces[at.body][topo] = f.look;
    }
    if (!request.componentColors && hasFinishes) for (const auto& object : objects) {
        const auto* body = r->finalState->body(object.id);
        if (!body || !object.mesh || object.id.rfind("preview:", 0) == 0) continue;
        auto base = cc::doc::bodyAppearance(*r->definition, *body);
        if (base.surface.empty() && body->faceSurfaces.empty() && !ownFaces.count(body->id)) continue;
        std::map<int, cc::doc::Appearance> faces;
        if (!base.surface.contains("skin"))
            for (const auto& [topo, color] : body->faceLooks) faces[topo] = {color, {}, body->faceSurfaces.count(topo) ? body->faceSurfaces.at(topo) : Json::object()};
        if (const auto found = ownFaces.find(body->id); found != ownFaces.end())
            for (const auto& [face, look] : found->second) faces[face] = look;
        std::string signature = base.color + base.surface.dump();
        for (const auto& [face, look] : faces) signature += std::to_string(face) + look.color + look.surface.dump();
        usedSurfaces.insert(object.id);
        auto& retained = cache.surfaces[object.id];
        if (retained.body.get() == body && retained.mesh == object.mesh && retained.signature == signature) {
            for (const auto& image : retained.items) used.insert(image.id);
            items.insert(items.end(), retained.items.begin(), retained.items.end());
            continue;
        }
        const size_t firstItem = items.size();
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
                    auto& decoded = cache.images[image.id];
                    if (decoded.first != hash || decoded.second.isNull()) decoded = {hash, finishImage(look)};
                    image.image = decoded.second; image.imageKey = qint64(hash);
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
            result.errors.push_back(QString::fromUtf8(error.what()));
            spdlog::warn("Appearance {}: {}", body->id, error.what());
        }
        for (size_t i = firstItem; i < items.size(); ++i) freeze(items[i], object.mesh);
        retained = {bodies.at(body->id), object.mesh, std::move(signature),
                    std::vector<cc::render::ModelImage>(items.begin() + firstItem, items.end())};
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
            auto& decoded = cache.images[image.id];
            if (decoded.first != hash || decoded.second.isNull())
                decoded = {hash, QImage::fromData(QByteArray::fromBase64(QByteArray::fromStdString(encoded))).convertToFormat(QImage::Format_RGBA8888_Premultiplied)};
            image.image = decoded.second; image.imageKey = qint64(hash); image.object = object.id;
            image.opacity = decal.value("opacity", 1.f); image.layer = ++layer;
            try {
                const auto frame = cc::doc::decalFrame(decal.at("frame"));
                for (const auto& face : decal.at("faces"))
                    append(image, cc::doc::decalTriangles(*body, *object.mesh, face.get<int>(), frame, decal.at("width"), decal.at("height"), decal.value("mapping", "planar")));
                freeze(image, object.mesh);
                items.push_back(std::move(image));
            } catch (const std::exception& error) { result.errors.push_back(QString::fromUtf8(error.what())); }
        }
    }
    // Timeline order is intentional: a later sticker covers an earlier one.
    for (const auto& feature : r->definition->features) {
        ++layer;
        auto found = r->finalState->pictures.find(feature->id);
        if (found == r->finalState->pictures.end() || !request.visiblePictures.count(feature->id)) continue;
        const auto& p = found->second;
        const auto& id = feature->id;
        const std::string encoded = feature->data.value("image", "");
        const size_t hash = std::hash<std::string>{}(encoded);
        used.insert(id);
        auto& cached = cache.images[id];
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
                freeze(placed, object.mesh);
                items.push_back(std::move(placed));
            } catch (const std::exception& error) { result.errors.push_back(QString::fromUtf8(error.what())); }
        }
    }
    std::erase_if(cache.images, [&](const auto& item) { return !used.count(item.first); });
    std::erase_if(cache.surfaces, [&](const auto& item) { return !usedSurfaces.count(item.first); });
    result.items = std::move(items);
    return result;
}
} // namespace

void MainWindow::updatePictures(const cc::doc::RegenResultPtr& r)
{
    if (!m_pictureState) m_pictureState = std::make_shared<PictureState>();
    auto& state = *m_pictureState;
    PictureRequest request;
    request.result = r;
    request.objects = m_viewport->view()->pictureObjects();
    request.componentColors = m_componentColors;
    request.revision = ++state.revision;
    if (r && r->finalState) for (const auto& [id, picture] : r->finalState->pictures)
        if (m_browser->isShown("picture:" + id)) request.visiblePictures.insert(id);
    if (!r) m_viewport->view()->setImages({});
    state.next = std::move(request);
    QTimer::singleShot(0, this, [this] { startPictureBuild(); });
}

void MainWindow::startPictureBuild()
{
    const auto state = m_pictureState;
    if (!state || state->running || !state->next) return;
    auto request = std::move(*state->next);
    state->next.reset(); state->running = true; ++state->builds;
    QPointer<MainWindow> self(this);
    QThreadPool::globalInstance()->start([self, state, request = std::move(request)] {
        QElapsedTimer timer; timer.start();
        PictureResult result;
        try { result = buildPictures(request, *state); }
        catch (const std::exception& e) { result.errors.push_back(QString::fromUtf8(e.what())); }
        result.ms = double(timer.nsecsElapsed()) / 1e6;
        QMetaObject::invokeMethod(QCoreApplication::instance(), [self, state, revision = request.revision, result = std::move(result)]() mutable {
            if (!self) return;
            state->running = false; state->lastMs = result.ms;
            if (revision == state->revision) {
                ++state->published;
                self->m_viewport->view()->setImages(std::move(result.items));
                for (const auto& error : result.errors) self->showStatus(error, 6000);
            } else ++state->discarded;
            self->startPictureBuild();
        }, Qt::QueuedConnection);
    });
}

bool MainWindow::picturesPending() const
{
    return m_pictureState && (m_pictureState->running || m_pictureState->next.has_value());
}

nlohmann::json MainWindow::pictureStats() const
{
    if (!m_pictureState) return {{"pending", false}, {"builds", 0}, {"published", 0}, {"discarded", 0}, {"last_ms", 0}};
    const auto& s = *m_pictureState;
    return {{"pending", picturesPending()}, {"builds", s.builds}, {"published", s.published}, {"discarded", s.discarded}, {"last_ms", s.lastMs}};
}

void MainWindow::finishPictures()
{
    QElapsedTimer deadline; deadline.start();
    while (picturesPending()) {
        if (deadline.elapsed() > 30000)
            throw std::runtime_error("Materials are still being prepared; try the capture again shortly");
        QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents, 5);
        QThread::msleep(1);
    }
}
} // namespace cc::ui
