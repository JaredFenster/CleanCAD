#include "cc/ui/ViewTools.h"
#include "cc/ui/Canvas.h"
#include "cc/render/Viewport.h"
#include "cc/render/ViewWindow.h"
#include "cc/doc/Appearance.h"
#include "cc/doc/Assembly.h"
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QLineEdit>
#include <algorithm>
#include <thread>

namespace cc::ui {
using cc::doc::Json;

AppearanceTool::Brush AppearanceTool::currentBrush() const
{
    if (m_brush && !m_brush->color.isEmpty()) return *m_brush;
    auto r = m_host.last();
    if (r && !m_picks.empty()) if (const auto* body = r->finalState->body(m_picks.front().object)) {
        auto look = cc::doc::bodyAppearance(*r->definition, *body);
        const auto& pick = m_picks.front();
        const auto& scene = m_host.viewport->scene();
        const int index = scene.indexOf(pick.object);
        if (pick.kind == cc::render::PickKind::Face && index >= 0 && pick.index >= 0) {
            const auto& mesh = scene.objects()[size_t(index)].mesh;
            if (mesh && size_t(pick.index) < mesh->faces.size()) {
                const int topo = int(mesh->faces[size_t(pick.index)].topoIndex);
                if (!look.surface.contains("skin")) {
                    for (const auto& [face, color] : body->faceLooks) if (face == topo) look.color = color;
                    if (auto surface = body->faceSurfaces.find(topo); surface != body->faceSurfaces.end()) look.surface = surface->second;
                }
                for (const auto& f : r->definition->faceAppearance) {
                    const auto resolved = cc::doc::resolveReference(*r->finalState, f.face);
                    if (resolved.body == body->id && std::find(resolved.topo.begin(), resolved.topo.end(), topo) != resolved.topo.end()) look = f.look;
                }
                // A whole-body atlas cannot become a face override.
                if (look.surface.contains("skin")) { look.surface.erase("skin"); look.surface.erase("texture"); }
            }
        }
        return {QString::fromStdString(look.color.empty() ? kDefaultPaint : look.color), tr("Custom"), look.surface};
    }
    return {kDefaultPaint, tr("Custom")};
}
void AppearanceTool::finishChanged()
{
    auto b = currentBrush();
    bool a, c, d, e;
    const double roughness = m_roughness->text().toDouble(&a), metallic = m_metallic->text().toDouble(&c);
    const double scale = m_textureScale->text().toDouble(&d), rotation = m_textureRotation->text().toDouble(&e);
    if (!a || !c || !d || !e) { m_host.status(tr("Enter numeric finish values")); return; }
    b.surface["roughness"] = roughness; b.surface["metallic"] = metallic;
    b.surface["scale"] = {scale, scale}; b.surface["rotation"] = rotation;
    try { cc::doc::validateSurface(b.surface); choose(b); }
    catch (const std::exception& error) { m_host.status(QString::fromUtf8(error.what())); }
}
void AppearanceTool::exportSkin()
{
    if (m_picks.size() != 1 || m_picks[0].kind != cc::render::PickKind::Body) { m_host.status(tr("Select one body to export its skin")); return; }
    const auto path = m_host.askFile(true, tr("Export Skin Template"), tr("PNG paint template (*.png)"), "skin.png");
    if (path.isEmpty()) return;
    const auto result = m_host.last();
    const std::string body = m_picks[0].object;
    QPointer<AppearanceTool> guard(this);
    m_host.status(tr("Exporting skin template…"));
    std::thread([guard, result, body, path] {
        QString status;
        try {
            cc::doc::exportSkin(*result, body, path.toStdString(), 2048);
            status = tr("Skin exported: paint PNG, guide PNG, UV OBJ and .skin.json atlas");
        } catch (const std::exception& error) { status = QString::fromUtf8(error.what()); }
        if (guard) QMetaObject::invokeMethod(guard, [guard, status] { if (guard) guard->m_host.status(status); }, Qt::QueuedConnection);
    }).detach();
}
void AppearanceTool::importSkin()
{
    if (m_picks.size() != 1 || m_picks[0].kind != cc::render::PickKind::Body) { m_host.status(tr("Select one body to import its skin")); return; }
    const auto imagePath = m_host.askFile(false, tr("Painted Skin"), tr("Images (*.png *.jpg *.jpeg)"), {});
    if (imagePath.isEmpty()) return;
    const QString sidecar = QFileInfo(imagePath).path() + "/" + QFileInfo(imagePath).completeBaseName() + ".skin.json";
    const auto atlasPath = QFileInfo::exists(sidecar) ? sidecar : m_host.askFile(false, tr("Original Skin Atlas"), tr("Skin atlas (*.skin.json)"), sidecar);
    if (atlasPath.isEmpty()) return;
    try {
        QFile file(imagePath), metadata(atlasPath);
        if (!file.open(QIODevice::ReadOnly) || !metadata.open(QIODevice::ReadOnly)) throw std::runtime_error("Cannot read skin files");
        const auto bytes = file.readAll(); const QImage image = QImage::fromData(bytes);
        const Json atlas = Json::parse(metadata.readAll().toStdString());
        if (image.isNull() || image.width() != atlas.at("resolution").get<int>() || image.height() != image.width()) throw std::runtime_error("Skin image size does not match its atlas");
        std::string body, occurrence; cc::doc::splitObjectId(m_picks[0].object, body, occurrence);
        Json surface{{"roughness", .45}, {"metallic", 0.}, {"skin", atlas}, {"texture", {{"image", bytes.toBase64().toStdString()}, {"size", {image.width(), image.height()}}}}};
        m_host.document()->apply("appearance.set", {{"bodies", {body}}, {"color", kUntinted}, {"name", "Body skin"}, {"clear_faces", true}, {"surface", surface}});
        m_brush = Brush{kUntinted, tr("Body skin"), surface};
        m_host.status(tr("Painted skin applied. Ctrl+Z undoes."));
    } catch (const std::exception& error) { m_host.status(QString::fromUtf8(error.what())); }
}
} // namespace cc::ui
