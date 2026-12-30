#include "cc/render/ViewWindow.h"

#include <QOpenGLContext>
#include <QCoreApplication>
#include <QCursor>
#include <QElapsedTimer>
#include <QGuiApplication>
#include <QExposeEvent>
#include <QFile>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QFont>
#include <QFontMetrics>
#include <QOffscreenSurface>
#include <QPainter>
#include <QPlatformSurfaceEvent>
#include <QPointer>
#include <QSemaphore>
#include <QThread>
#include <QThreadPool>
#include <QTimer>
#include <QRandomGenerator>
#include <QStyleHints>
#include <QWheelEvent>

// Vulkan where Qt was built with it and its headers exist (Linux); D3D on Windows.
#if QT_CONFIG(vulkan) && __has_include(<vulkan/vulkan.h>)
#define CC_HAVE_VULKAN 1
#include <QVulkanInstance>
#else
#define CC_HAVE_VULKAN 0
#endif

#include <spdlog/spdlog.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <atomic>
#include <limits>
#include <map>
#include <unordered_map>
#include <unordered_set>

namespace cc::render {

using cc::kernel::MeshData;

namespace {

// Must match the std140 `Frame` block in the shaders.
struct FrameUniforms {
    float viewProj[16];
    float view[16];
    float params[4];   // x: ortho, y: NDC y-up sign, zw: viewport size in pixels
    float bgTop[4];    // the background gradient (only background.frag reads these)
    float bgBottom[4];
    float analysis[4];     // mesh.frag: x its mode, y and z its values
    float analysisDir[4];  // the direction it looks along, in view space
};
static_assert(sizeof(FrameUniforms) == 208);

// One instance: a rigid transform (rows of a 3x4 matrix), a colour, parameters. Matches the
// per-instance attributes (locations 2-6 for faces, 3-7 for edges).
struct Instance {
    float row[3][4];
    float color[4];
    float params[4];   // x: edge width in pixels
};
static_assert(sizeof(Instance) == 80);

// A face drawn as threaded (thread.vert).
struct ThreadInstance {
    Instance base;
    float axisAt[4];    // xyz: on the axis, w: pitch
    float axisDir[4];   // xyz: along it, w: +1 right handed, -1 left
    float range[4];     // x, y: along the axis from axisAt; z: 1 for a hole's
};
static_assert(sizeof(ThreadInstance) == 128);

struct EdgeVertex {
    float p0[3];
    float p1[3];
    float corner[2];
};
static_assert(sizeof(EdgeVertex) == 32);

// A batch's vertex (batch.vert): a mesh vertex with its body's or face's colour.
struct BatchVertex {
    float p[3];
    float n[3];
    uint8_t c[4];
};
static_assert(sizeof(BatchVertex) == 28);

struct OverlayVertex {
    float pos[2];
    float color[4];
};

// Colours (0..1): the renderer's own until the theme sets them (setHighlightStyle).
float kEdge[4] = {0.10f, 0.10f, 0.12f, 1.f};
// The highlights, set by the theme (setHighlightColors).
float kHoverFace[4] = {0.47f, 0.72f, 1.00f, 1.f};
float kSelectFace[4] = {0.20f, 0.50f, 0.98f, 1.f};
float kHoverEdge[4] = {0.25f, 0.62f, 1.00f, 1.f};
float kSelectEdge[4] = {0.05f, 0.38f, 0.95f, 1.f};
float kWindowBox[4] = {0.15f, 0.45f, 0.95f, 1.f};     // left to right: entirely inside
float kCrossingBox[4] = {0.15f, 0.65f, 0.30f, 1.f};   // right to left: touching
constexpr float kEdgeWidth = 1.25f;       // logical pixels
constexpr float kHighlightEdgeWidth = 3.f;
constexpr float kPickTolerance = 5.f;     // logical pixels

QShader loadShader(const QString& path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        spdlog::error("missing shader {}", path.toStdString());
        return {};
    }
    return QShader::fromSerialized(f.readAll());
}

Instance makeInstance(const QMatrix4x4& m, const float color[4], float width)
{
    Instance in{};
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 4; ++c)
            in.row[r][c] = m(r, c);
    std::memcpy(in.color, color, sizeof(in.color));
    in.params[0] = width;
    return in;
}

void mix(float out[4], const QColor& base, const float tint[4], float t)
{
    const float b[3] = {float(base.redF()), float(base.greenF()), float(base.blueF())};
    for (int i = 0; i < 3; ++i)
        out[i] = b[i] * (1.f - t) + tint[i] * t;
    out[3] = 1.f;
}

// Frustum planes (a, b, c, d) of an OpenGL-convention clip matrix; inside: a*x + b*y + c*z + d >= 0.
std::array<QVector4D, 6> frustumPlanes(const QMatrix4x4& m)
{
    const QVector4D r0 = m.row(0), r1 = m.row(1), r2 = m.row(2), r3 = m.row(3);
    return {r3 + r0, r3 - r0, r3 + r1, r3 - r1, r3 + r2, r3 - r2};
}

bool boxVisible(const std::array<QVector4D, 6>& planes, const cc::kernel::Aabb& b)
{
    if (b.empty())
        return false;
    for (const QVector4D& p : planes) {
        const float x = p.x() >= 0 ? b.hi.x : b.lo.x;
        const float y = p.y() >= 0 ? b.hi.y : b.lo.y;
        const float z = p.z() >= 0 ? b.hi.z : b.lo.z;
        if (p.x() * x + p.y() * y + p.z() * z + p.w() < 0)
            return false;
    }
    return true;
}

// A piece of a grid line: its ends, colour (alpha included) and width in device pixels.
struct GridPiece {
    QVector3D a, b;
    QColor color;
    float width;
};

float smoothstep(float e0, float e1, float x)
{
    const float t = std::clamp((x - e0) / (e1 - e0), 0.f, 1.f);
    return t * t * (3.f - 2.f * t);
}

// The grid of `g` as the camera sees it (theme.md 5.2; SolidCraft's GridFade): decade levels whose alpha follows how far
// apart their lines are on screen there (nothing at 4 px, the minor colour's from 14, the major's from 150), times a fade
// with distance from the middle of the view and one as the plane turns edge on. `drawn` gets the minor and major spacing.
std::vector<GridPiece> gridPieces(const ViewWindow::GridSpec& g, const Camera& cam, QSize px, float dpr,
                                  std::pair<double, double>& drawn, float nearDepth = -1e30f, float farDepth = 1e30f)
{
    std::vector<GridPiece> out;
    drawn = {0, 0};
    if (!g.on || px.isEmpty())
        return out;
    const QVector3D u = g.u.normalized(), v = g.v.normalized(), n = QVector3D::crossProduct(u, v).normalized();
    if (n.lengthSquared() < 0.5f)
        return out;
    QVector3D ro, rd;
    cam.rayAt(QPointF(px.width() / 2.0, px.height() / 2.0), ro, rd);
    const QVector3D fwd = cam.forward(), eye = cam.eye();
    // Edge on: faded out between |cos| 0.35 and 0.12, so a sketch seen edge on isn't a moire band.
    const float cosSlant = std::abs(QVector3D::dotProduct(rd.normalized(), n));
    const float grazing = smoothstep(0.12f, 0.35f, cosSlant);
    if (grazing <= 0.f)
        return out;
    // The middle: where the view's centre ray meets the plane (else the target, dropped onto it).
    QVector3D c;
    const float den = QVector3D::dotProduct(n, rd);
    const float t = std::abs(den) > 1e-6f ? QVector3D::dotProduct(g.origin - ro, n) / den : -1.f;
    if (t > 0)
        c = ro + rd * t;
    else
        c = cam.target() - n * QVector3D::dotProduct(cam.target() - g.origin, n);
    const auto [perPixel, perDepth] = cam.worldPerPixel();   // world units per device pixel
    auto unitAt = [&](const QVector3D& p) {
        return perPixel + perDepth * std::max(QVector3D::dotProduct(p - eye, fwd), 1e-3f);
    };
    const float unit = unitAt(c);
    if (!(unit > 0))
        return out;
    const float halfDiag = unit * 0.5f * float(std::hypot(px.width(), px.height()));
    const float reach = halfDiag / std::max(0.25f, cosSlant);
    float fadeFrom = 0.8f * reach, fadeTo = 2.2f * reach;
    // Gone before the near or far plane cuts it (depth-tested, it would end there in a hard edge).
    {
        const float depthC = QVector3D::dotProduct(c - eye, fwd);
        const float fn = QVector3D::dotProduct(fwd, n), rate = std::sqrt(std::max(0.f, 1.f - fn * fn));
        if (rate > 1e-6f) {
            const float limit = std::min((farDepth - depthC) / rate, (depthC - nearDepth) / rate) * 0.97f;
            if (limit <= 0)
                return out;
            fadeTo = std::min(fadeTo, limit);
            fadeFrom = std::min(fadeFrom, 0.45f * fadeTo);
        }
    }
    // The finest level: the first decade at least 4 logical px apart in the middle (it fades in from there).
    const double s0 = std::pow(10.0, std::ceil(std::log10(std::max(1e-9, 4.0 * dpr * double(unit)))));
    drawn = {s0, s0 * 10};
    const float minorA = float(g.minor.alphaF()), majorA = float(g.major.alphaF());
    auto levelAlpha = [&](double spacing, const QVector3D& at) {
        const float p = float(spacing / (double(unitAt(at)) * dpr));   // logical px apart, there
        // Nothing at 4 px, the minor colour's from 14, rising to the major's between 30 and 150: continuous in the
        // spacing, so a line keeps its strength as the levels shift under a zoom.
        return minorA * smoothstep(4.f, 14.f, p) + (majorA - minorA) * smoothstep(30.f, 150.f, p);
    };
    auto fadeAt = [&](const QVector3D& at) {
        const float d = (at - c).length();
        return d <= fadeFrom ? 1.f : std::max(0.f, 1.f - (d - fadeFrom) / (fadeTo - fadeFrom));
    };
    const QVector3D rel = c - g.origin;
    const double cu = QVector3D::dotProduct(rel, u), cv = QVector3D::dotProduct(rel, v);
    constexpr int kPieces = 12;
    // Lines across `dir` at `across` (a value along `step`): from -half to half about the middle, in pieces.
    auto addLine = [&](const QVector3D& step, const QVector3D& dir, double across, double along0, double half, double spacing,
                       const QColor& rgb, float width, bool axis) {
        const QVector3D base = g.origin + step * float(across);
        for (int k = 0; k < kPieces; ++k) {
            const double t0 = along0 - half + 2 * half * k / kPieces, t1 = along0 - half + 2 * half * (k + 1) / kPieces;
            const QVector3D a = base + dir * float(t0), b = base + dir * float(t1), m = (a + b) * 0.5f;
            const float alpha = (axis ? float(rgb.alphaF()) : levelAlpha(spacing, m) * fadeAt(m)) * grazing * g.strength;
            if (alpha < 0.004f)
                continue;
            QColor col = rgb;
            col.setAlphaF(std::min(1.f, alpha));
            out.push_back({a, b, col, width});
        }
    };
    for (int axis = 0; axis < 2; ++axis) {
        // axis 0: lines of constant u (along v); axis 1: lines of constant v (along u).
        const QVector3D step = axis == 0 ? u : v, dir = axis == 0 ? v : u;
        const double centre = axis == 0 ? cu : cv, along = axis == 0 ? cv : cu;
        const bool hasAxis = (axis == 0 ? g.axisV : g.axisU).alpha() > 0;
        for (int level = 0; level < 3; ++level) {
            const double s = s0 * std::pow(10.0, level);
            // Each level's own lines (those of the next level up are its), no more than 150 a side.
            const double reachHere = std::min(double(fadeTo), 150 * s);
            const long i0 = long(std::floor((centre - reachHere) / s)), i1 = long(std::ceil((centre + reachHere) / s));
            for (long i = i0; i <= i1; ++i) {
                if (level < 2 && i % 10 == 0)
                    continue;
                if (i == 0 && hasAxis)
                    continue;   // the axis is drawn there
                const double x = double(i) * s, off = x - centre;
                if (std::abs(off) >= fadeTo)
                    continue;
                const double half = std::sqrt(double(fadeTo) * fadeTo - off * off);
                addLine(step, dir, x, along, half, s, level == 0 ? g.minor : g.major, level == 0 ? 1.f : dpr, false);
            }
        }
    }
    // The plane's own axes, full length.
    if (g.axisU.alpha() > 0)
        addLine(v, u, 0, cu, fadeTo, s0, g.axisU, dpr, true);
    if (g.axisV.alpha() > 0)
        addLine(u, v, 0, cv, fadeTo, s0, g.axisV, dpr, true);
    return out;
}

#if CC_HAVE_VULKAN
QVulkanInstance* sharedVulkanInstance()
{
    static QVulkanInstance* inst = [] {
        auto* i = new QVulkanInstance;
        i->setApiVersion(QVersionNumber(1, 0));
        i->setExtensions(QRhiVulkanInitParams::preferredInstanceExtensions());
        if (!i->create()) {
            spdlog::error("Vulkan: can't create an instance ({})", int(i->errorCode()));
            delete i;
            return static_cast<QVulkanInstance*>(nullptr);
        }
        return i;
    }();
    return inst;
}
#endif

} // namespace

// ---- Window and swap chain ------------------------------------------------------------

ViewWindow::ViewWindow(GraphicsApi api, QWindow* parent, std::shared_ptr<Scene> sharedScene)
    : QWindow(parent), m_api(api), m_sceneStorage(sharedScene ? sharedScene : std::make_shared<Scene>()),
      m_scene(*m_sceneStorage), m_secondary(bool(sharedScene))
{
#if defined(Q_OS_WIN)
    m_offscreen = QGuiApplication::platformName() == QLatin1String("offscreen");
#endif
    // Choose a usable surface before the native window exists. A Linux build without
    // Vulkan headers, or a machine without a Vulkan ICD, must still open a viewport.
    if (api == GraphicsApi::Vulkan) {
#if CC_HAVE_VULKAN
        const bool available = sharedVulkanInstance() != nullptr;
#else
        const bool available = false;
#endif
        if (!available) {
            spdlog::warn("viewport: Vulkan is unavailable; using OpenGL");
            m_api = api = GraphicsApi::OpenGL;
        }
    }
    // Anti-aliasing samples (1, 2, 4, 8); a preference later. CLEANCAD_MSAA overrides.
    m_samples = qEnvironmentVariableIsSet("CLEANCAD_MSAA") ? std::max(1, qEnvironmentVariableIntValue("CLEANCAD_MSAA")) : 4;
    m_drawEdges = !qEnvironmentVariableIsSet("CLEANCAD_NO_EDGES");
    m_drawSilhouettes = m_drawEdges && !qEnvironmentVariableIsSet("CLEANCAD_NO_SILHOUETTES");
    m_cullPool.setMaxThreadCount(m_secondary ? std::min(2, std::max(1, QThread::idealThreadCount() - 1))
                                           : std::max(1, QThread::idealThreadCount() - 1));
    m_cullPool.setExpiryTimeout(-1);   // keep the helpers: they are wanted every frame
    switch (api) {
    case GraphicsApi::OpenGL: {
        setSurfaceType(QSurface::OpenGLSurface);
        QSurfaceFormat fmt = QSurfaceFormat::defaultFormat();
        // Desktop GL: a 3.3 core context. Mesa (Linux, WSLg, headless) otherwise gives a
        // compatibility one, for which Qt picks the shaders' GLSL 1.20 variants, and several of
        // ours need more than 1.20 has (flat, gl_VertexIndex, bit operations): the view drew a
        // stray triangle and a black block.
        if (QOpenGLContext::openGLModuleType() == QOpenGLContext::LibGL) {
            fmt.setVersion(3, 3);
            fmt.setProfile(QSurfaceFormat::CoreProfile);
        }
        fmt.setDepthBufferSize(24);
        fmt.setStencilBufferSize(8);
        fmt.setSamples(m_samples > 1 ? m_samples : -1);
        setFormat(fmt);
        break;
    }
    case GraphicsApi::Vulkan:
#if CC_HAVE_VULKAN
        setSurfaceType(QSurface::VulkanSurface);
        if (QVulkanInstance* inst = sharedVulkanInstance())
            setVulkanInstance(inst);
#else
        spdlog::error("viewport: this build has no Vulkan");
#endif
        break;
    case GraphicsApi::Direct3D11:
    case GraphicsApi::Direct3D12:
        setSurfaceType(QSurface::Direct3DSurface);
        break;
    }
    m_clock.start();
    // Held still on something: Select Other there (SolidCraft's 0.5 s).
    m_holdTimer = new QTimer(this);
    m_holdTimer->setSingleShot(true);
    m_holdTimer->setInterval(kHoldMs);
    connect(m_holdTimer, &QTimer::timeout, this, [this] {
        if (m_input && !m_input->allowsSelectOther())
            return;
        if (selectOtherList(m_holdAt).empty())
            return;
        // The press is spent: no box, no click, nobody's release.
        if (m_input)
            m_input->cancelPress();
        m_leftDown = m_boxing = false;
        m_refPressed.clear();
        m_holdFired = true;
        emit selectOtherRequested(m_holdGlobal, m_holdAt);
    });
}

ViewWindow::~ViewWindow()
{
    releaseGpu();
}

void ViewWindow::releaseGpu()
{
    m_grabPipelines.clear();
    m_grabSize = {};
    m_grabRt.reset();
    m_grabRp.reset();
    m_grabColor.reset();
    m_grabDs.reset();
    m_grabTex.reset();
    releaseSwapChain();
    m_batches.clear();
    m_batchList = m_batchContent = ~0ull;
    m_batchPipeline.reset();
    m_meshes.clear();
    m_meshPipeline.reset();
    m_highlightPipeline.reset();
    m_threadPipeline.reset();
    m_threadInstances.reset();
    m_edgePipeline.reset();
    m_hlEdgePipeline.reset();
    m_hlEdgeHiddenPipeline.reset();
    m_bgPipeline.reset();
    m_overlayPipeline.reset();
    m_transparentPipeline.reset();
    m_edgeTransparentPipeline.reset();
    m_onTopPipeline.reset();
    m_onTopDepthPipeline.reset();
    m_edgeOnTopPipeline.reset();
    m_previewHiddenPipeline.reset();
    m_previewHiddenEdgePipeline.reset();
    m_silPipeline.reset();
    m_silSrb.reset();
    m_silClusterPipeline.reset();
    m_silClusterLayout.reset();
    m_silDummy.reset();
    m_silSampler.reset();
    m_silInstances.reset();
    m_objectUbuf.reset();
    m_srb.reset();
    m_ubuf.reset();
    m_instances.reset();
    m_outlineIndices.reset();
    m_overlay.reset();
    m_textPipeline.reset();
    m_textSrb.reset();
    m_textAtlas.reset();
    m_textSampler.reset();
    m_imageSampler.reset();
    m_repeatImageSampler.reset();
    m_textVbuf.reset();
    m_atlasDirty = !m_atlasImage.isNull();
    for (auto& [id, h] : m_huds) {
        h.srb.reset();
        h.tex.reset();
        h.dirty = true;
    }
    m_hudPipeline.reset();
    for (auto& [id, g] : m_images) {
        g.srb.reset();
        g.tex.reset();
        g.vertices.reset();
        g.uniforms.reset();
        g.geometryDirty = true;
        g.dirty = true;
    }
    m_imagePipeline.reset();
    m_imageLayoutSrb.reset();
    m_refPipeline.reset();
    m_refVbuf.reset();
    m_hudLayoutSrb.reset();
    m_hudDummy.reset();
    m_hudVbuf.reset();
    // The swap chain and its buffers belong to the QRhi: delete them before it (the members would
    // go only after the explicit reset below, deleting into a destroyed QRhi).
    m_rp.reset();
    m_ds.reset();
    m_sc.reset();
    m_rhi.reset();
}

bool ViewWindow::restartGraphics(const char* why)
{
    spdlog::warn("viewport: restarting the graphics device ({})", why);
    ++m_graphicsRestarts;
    releaseGpu();
    if (isExposed()) {
        initRhi();
        if (m_rhi)
            resizeSwapChain();
    }
    if (!frameReady()) {
        // The driver may still be coming back: again in a second, till it does.
        if (!m_restartPending) {
            m_restartPending = true;
            QTimer::singleShot(1000, this, [this] {
                m_restartPending = false;
                if (!frameReady())
                    restartGraphics("the device wasn't back yet");
            });
        }
        return false;
    }
    spdlog::info("viewport: graphics device back ({})", m_rhi->backendName());
    requestFrame();
    return true;
}

QString ViewWindow::backendName() const
{
    return m_rhi ? QString::fromLatin1(m_rhi->backendName()) : QStringLiteral("(not initialised)");
}

void ViewWindow::setVSync(bool on)
{
    if (m_vsync == on)
        return;
    m_vsync = on;
    if (m_hasSwapChain) {
        // Swap chain flags apply on (re)creation.
        m_sc->setFlags(on ? QRhiSwapChain::Flags() : QRhiSwapChain::NoVSync);
        m_sc->createOrResize();
    }
}

void ViewWindow::initRhi()
{
    switch (m_api) {
    case GraphicsApi::OpenGL: {
        m_fallbackSurface.reset(QRhiGles2InitParams::newFallbackSurface(format()));
        QRhiGles2InitParams p;
        p.fallbackSurface = m_fallbackSurface.get();
        p.window = this;
        p.format = format();
        m_rhi.reset(QRhi::create(QRhi::OpenGLES2, &p));
        break;
    }
    case GraphicsApi::Vulkan: {
#if CC_HAVE_VULKAN
        QRhiVulkanInitParams p;
        p.inst = vulkanInstance();
        p.window = this;
        m_rhi.reset(QRhi::create(QRhi::Vulkan, &p));
#endif
        break;
    }
    case GraphicsApi::Direct3D11: {
#if defined(Q_OS_WIN)
        QRhiD3D11InitParams p;
        m_rhi.reset(QRhi::create(QRhi::D3D11, &p));
#endif
        break;
    }
    case GraphicsApi::Direct3D12: {
#if defined(Q_OS_WIN)
        QRhiD3D12InitParams p;
        m_rhi.reset(QRhi::create(QRhi::D3D12, &p));
#endif
        break;
    }
    }
    if (!m_rhi) {
        spdlog::error("viewport: can't create the graphics device");
        return;
    }
    spdlog::info("viewport: {} backend, driver: {}", m_rhi->backendName(), m_rhi->driverInfo().deviceName.toStdString());

    const QList<int> supported = m_rhi->supportedSampleCounts();
    if (!supported.contains(m_samples))
        m_samples = 1;

    m_sc.reset(m_rhi->newSwapChain());
    m_ds.reset(m_rhi->newRenderBuffer(QRhiRenderBuffer::DepthStencil, QSize(), m_samples,
                                      QRhiRenderBuffer::UsedWithSwapChainOnly));
    m_sc->setWindow(this);
    m_sc->setDepthStencil(m_ds.get());
    m_sc->setSampleCount(m_samples);
    m_sc->setFlags(m_vsync ? QRhiSwapChain::Flags() : QRhiSwapChain::NoVSync);
    m_rp.reset(m_sc->newCompatibleRenderPassDescriptor());
    m_sc->setRenderPassDescriptor(m_rp.get());

    m_ubuf.reset(m_rhi->newBuffer(QRhiBuffer::Dynamic, QRhiBuffer::UniformBuffer, sizeof(FrameUniforms)));
    m_ubuf->create();
    m_srb.reset(m_rhi->newShaderResourceBindings());
    m_srb->setBindings({QRhiShaderResourceBinding::uniformBuffer(
        0, QRhiShaderResourceBinding::VertexStage | QRhiShaderResourceBinding::FragmentStage, m_ubuf.get())});
    m_srb->create();
    createPipelines();
}

void ViewWindow::resizeSwapChain()
{
    if (m_offscreen) {
        const QSize size = frameSize();
        if (!size.isEmpty() && (!m_grabRt || m_grabSize != size))
            createGrabTarget(size);
        return;
    }
    m_hasSwapChain = m_sc->createOrResize();
}

QSize ViewWindow::frameSize() const
{
    return m_offscreen ? size() * devicePixelRatio() : m_sc ? m_sc->surfacePixelSize() : QSize();
}

bool ViewWindow::frameReady() const
{
    return m_rhi && (m_offscreen ? bool(m_grabRt) : m_hasSwapChain);
}

void ViewWindow::releaseSwapChain()
{
    if (m_hasSwapChain) {
        m_hasSwapChain = false;
        m_sc->destroy();
    }
}

void ViewWindow::exposeEvent(QExposeEvent*)
{
    if (isExposed() && !m_initialized) {
        initRhi();
        m_initialized = true;
        if (m_rhi)
            resizeSwapChain();
    }
    const QSize surface = frameSize();
    const bool resized = !frameReady() || surface.isEmpty() ||
        (m_offscreen ? m_grabSize != surface : m_sc && m_sc->currentPixelSize() != surface);
    if (isExposed() && m_rhi && resized)
        resizeSwapChain();
    // An offscreen view retains its texture. Raising/expanding a widget over it does not invalidate the model image.
    // Native swap chains still redraw on exposure; explicit updates and changed geometry/camera always render.
    if (isExposed() && frameReady() && (!m_offscreen || m_frameRequested || resized || !m_firstFrameDone))
        renderFrame();
}

bool ViewWindow::event(QEvent* e)
{
    switch (e->type()) {
    case QEvent::UpdateRequest:
        renderFrame();
        break;
    case QEvent::PlatformSurface:
        // The native window is about to go: the swap chain must go first.
        if (static_cast<QPlatformSurfaceEvent*>(e)->surfaceEventType() == QPlatformSurfaceEvent::SurfaceAboutToBeDestroyed)
            releaseSwapChain();
        break;
    case QEvent::ShortcutOverride:
        if (m_input && m_input->wantsKey(static_cast<QKeyEvent*>(e))) {
            e->accept();
            return true;
        }
        break;
    case QEvent::Leave:
        clearHover();
        if (m_hudHover && !m_hudCapture) {
            m_hudHover->hudLeave();
            m_hudHover = nullptr;
        }
        break;
    default:
        break;
    }
    return QWindow::event(e);
}

bool ViewWindow::createGrabTarget(QSize size)
{
    m_grabPipelines.clear();
    m_grabRt.reset();
    m_grabRp.reset();
    m_grabColor.reset();
    m_grabDs.reset();
    m_grabTex.reset();
    // Prefer reusing the window's pipelines. Vulkan's presentation and texture passes
    // have different final layouts, so Qt requires a separate set for screenshots.
    for (QRhiTexture::Format fmt : {QRhiTexture::BGRA8, QRhiTexture::RGBA8}) {
        if (!m_rhi->isTextureFormatSupported(fmt))
            continue;
        m_grabTex.reset(m_rhi->newTexture(fmt, size, 1, QRhiTexture::RenderTarget | QRhiTexture::UsedAsTransferSource));
        if (!m_grabTex->create())
            continue;
        QRhiTextureRenderTargetDescription desc;
        if (m_samples > 1) {
            m_grabColor.reset(m_rhi->newRenderBuffer(QRhiRenderBuffer::Color, size, m_samples, {}, fmt));
            if (!m_grabColor->create())
                continue;
            QRhiColorAttachment att(m_grabColor.get());
            att.setResolveTexture(m_grabTex.get());
            desc.setColorAttachments({att});
        } else {
            desc.setColorAttachments({QRhiColorAttachment(m_grabTex.get())});
        }
        m_grabDs.reset(m_rhi->newRenderBuffer(QRhiRenderBuffer::DepthStencil, size, m_samples));
        if (!m_grabDs->create())
            continue;
        desc.setDepthStencilBuffer(m_grabDs.get());
        m_grabRt.reset(m_rhi->newTextureRenderTarget(desc));
        m_grabRp.reset(m_grabRt->newCompatibleRenderPassDescriptor());
        m_grabRt->setRenderPassDescriptor(m_grabRp.get());
        if (m_grabRp && m_grabRt->create() && (m_grabRp->isCompatible(m_rp.get()) || createGrabPipelines())) {
            m_grabSize = size;
            return true;
        }
        m_grabRt.reset();
        m_grabRp.reset();
        m_grabColor.reset();
        m_grabDs.reset();
        m_grabTex.reset();
    }
    spdlog::error("viewport: can't create the screenshot target and pipelines");
    m_grabSize = {};
    return false;
}

bool ViewWindow::createGrabPipelines()
{
    m_grabPipelines.clear();
    for (QRhiGraphicsPipeline* source : {m_batchPipeline.get(), m_imagePipeline.get(), m_refPipeline.get(),
             m_hudPipeline.get(), m_textPipeline.get(), m_meshPipeline.get(), m_highlightPipeline.get(),
             m_threadPipeline.get(), m_edgePipeline.get(), m_hlEdgePipeline.get(), m_hlEdgeHiddenPipeline.get(),
             m_bgPipeline.get(), m_overlayPipeline.get(), m_transparentPipeline.get(), m_edgeTransparentPipeline.get(),
             m_onTopPipeline.get(), m_onTopDepthPipeline.get(), m_edgeOnTopPipeline.get(), m_silPipeline.get(),
             m_silClusterPipeline.get(), m_previewHiddenPipeline.get(), m_previewHiddenEdgePipeline.get()}) {
        if (!source)
            continue;
        auto pipeline = std::unique_ptr<QRhiGraphicsPipeline>(m_rhi->newGraphicsPipeline());
        pipeline->setFlags(source->flags());
        pipeline->setTopology(source->topology());
        pipeline->setCullMode(source->cullMode());
        pipeline->setFrontFace(source->frontFace());
        pipeline->setTargetBlends(source->cbeginTargetBlends(), source->cendTargetBlends());
        pipeline->setDepthTest(source->hasDepthTest());
        pipeline->setDepthWrite(source->hasDepthWrite());
        pipeline->setDepthClamp(source->hasDepthClamp());
        pipeline->setDepthOp(source->depthOp());
        pipeline->setStencilTest(source->hasStencilTest());
        pipeline->setStencilFront(source->stencilFront());
        pipeline->setStencilBack(source->stencilBack());
        pipeline->setStencilReadMask(source->stencilReadMask());
        pipeline->setStencilWriteMask(source->stencilWriteMask());
        pipeline->setSampleCount(source->sampleCount());
        pipeline->setLineWidth(source->lineWidth());
        pipeline->setDepthBias(source->depthBias());
        pipeline->setSlopeScaledDepthBias(source->slopeScaledDepthBias());
        pipeline->setShaderStages(source->cbeginShaderStages(), source->cendShaderStages());
        pipeline->setVertexInputLayout(source->vertexInputLayout());
        pipeline->setShaderResourceBindings(source->shaderResourceBindings());
        pipeline->setPatchControlPointCount(source->patchControlPointCount());
        pipeline->setPolygonMode(source->polygonMode());
        pipeline->setMultiViewCount(source->multiViewCount());
        pipeline->setRenderPassDescriptor(m_grabRp.get());
        if (!pipeline->create()) {
            m_grabPipelines.clear();
            return false;
        }
        m_grabPipelines.emplace(source, std::move(pipeline));
    }
    return true;
}

QImage ViewWindow::grabFramebuffer(bool settle)
{
    return grabFramebuffer(CaptureOptions{}, settle);
}

QImage ViewWindow::grabFramebuffer(const CaptureOptions& options, bool settle)
{
    // A script may ask before the window is on screen (WSLg exposes it late): wait for that.
    QElapsedTimer waited;
    waited.start();
    while (settle && (!frameReady() || frameSize().isEmpty()) && waited.elapsed() < 5000)
        QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents | QEventLoop::ExcludeSocketNotifiers, 20);
    if (!frameReady()) {
        spdlog::warn("grab: the view is not on screen");
        return {};
    }
    const QSize size = frameSize();
    if (size.isEmpty()) {
        spdlog::warn("grab: the view has no size");
        return {};
    }
    if (settle && m_refineEnabled)
        waitForRefinements(5000);
    if (settle)
        emit capturePreparing();
    if ((!m_grabRt || m_grabSize != size) && !createGrabTarget(size)) {
        spdlog::warn("grab: no offscreen target compatible with the view");
        return {};
    }
    QRhiCommandBuffer* cb = nullptr;
    if (m_rhi->beginOffscreenFrame(&cb) != QRhi::FrameOpSuccess) {
        spdlog::warn("grab: no offscreen frame");
        return {};
    }
    QRhiReadbackResult rb;
    QRhiResourceUpdateBatch* after = m_rhi->nextResourceUpdateBatch();
    after->readBackTexture(QRhiReadbackDescription(m_grabTex.get()), &rb);
    recordFrame(cb, m_grabRt.get(), after, &options);
    m_rhi->endOffscreenFrame();   // waits for the GPU: the readback is complete
    if (rb.data.isEmpty()) {
        spdlog::warn("grab: the readback came back empty");
        return {};
    }
    const QImage::Format fmt = rb.format == QRhiTexture::BGRA8 ? QImage::Format_ARGB32 : QImage::Format_RGBA8888;
    QImage img(reinterpret_cast<const uchar*>(rb.data.constData()), rb.pixelSize.width(), rb.pixelSize.height(), fmt);
    img = img.convertToFormat(QImage::Format_RGB32);   // a detached copy
    if (m_rhi->isYUpInFramebuffer())
        img.mirror();
    return img;
}

// ---- Scene -----------------------------------------------------------------------------

void ViewWindow::setScene(std::vector<SceneObject> objects, bool fit)
{
    if (fit)
        ++m_fitRevision;
    m_scene.setObjects(std::move(objects));
    m_silCache.clear();
    // Finer meshes made for shapes that are still here carry over; the rest are forgotten.
    std::unordered_set<size_t> shapes;
    for (const auto& o : m_scene.objects())
        if (!o.shape.IsNull())
            shapes.insert(std::hash<TopoDS_Shape>{}(o.shape));
    for (auto it = m_refined.begin(); it != m_refined.end();)
        it = shapes.count(it->first) ? std::next(it) : m_refined.erase(it);
    useRefinedMeshes();
    dropUnusedMeshes();
    m_fitPending = m_fitPending || fit;
    // Frame it now if the view has a size (scripts may pick before the next frame is drawn).
    if (m_fitPending && !frameSize().isEmpty() && !m_scene.bounds().empty()) {
        m_fitPending = false;
        fitAll(false);
    }
    requestFrame();
}

void ViewWindow::setMesh(MeshData mesh, bool fit)
{
    auto m = std::make_shared<MeshData>(std::move(mesh));
    if (!m->pick)
        m->buildPickData();
    SceneObject o;
    o.id = "mesh";
    o.mesh = m;
    setScene({o}, fit);
}

void ViewWindow::sceneChanged()
{
    requestFrame();
}

void ViewWindow::mirrorPresentation(const ViewWindow& source)
{
    m_bgTop = source.m_bgTop;
    m_bgBottom = source.m_bgBottom;
    m_style = source.m_style;
    m_visualStyle = source.m_visualStyle;
    m_analysis = source.m_analysis;
    m_grids[0] = source.m_grids[0];
    m_grids[1] = source.m_grids[1];
    m_refHover = source.m_refHover;
    m_refSelection = source.m_refSelection;
    if (m_mirroredReference != source.m_referenceRevision) {
        setReference(source.m_reference);
        m_mirroredReference = source.m_referenceRevision;
    }
    if (m_mirroredOverlay != source.m_overlayRevision) {
        m_baseOverlay = source.m_baseOverlay;
        m_toolOverlay = source.m_toolOverlay;
        m_jogOverlay = source.m_jogOverlay;
        m_annotations = source.m_annotations;
        mergeOverlays();
        m_mirroredOverlay = source.m_overlayRevision;
    }
    if (m_mirroredImages != source.m_imageRevision) {
        for (auto it = m_images.begin(); it != m_images.end();)
            it = source.m_images.count(it->first) ? std::next(it) : m_images.erase(it);
        for (const auto& [id, image] : source.m_images) {
            auto& target = m_images[id];
            if (target.item.imageKey != image.item.imageKey || target.item.repeat != image.item.repeat || target.item.image.isNull())
                target.dirty = true;
            target.geometryDirty = target.geometryDirty || target.item.geometry != image.item.geometry ||
                (!image.item.geometry && (target.item.vertices != image.item.vertices || target.item.normals != image.item.normals));
            target.item = image.item;
        }
        m_mirroredImages = source.m_imageRevision;
    }
    if (m_mirroredList != m_scene.listVersion()) {
        m_silCache.clear();
        dropUnusedMeshes();
        m_mirroredList = m_scene.listVersion();
    }
    if (m_mirroredFit != source.m_fitRevision) {
        fitAll(false);
        m_mirroredFit = source.m_fitRevision;
    }
    requestFrame();
}

void ViewWindow::setAnimation(std::function<void(Scene&, double)> animate)
{
    m_animate = std::move(animate);
    m_animClock.start();
    requestFrame();
}

void ViewWindow::dropUnusedMeshes()
{
    std::unordered_set<const MeshData*> used;
    for (const auto& o : m_scene.objects())
        used.insert(o.mesh.get());
    for (auto it = m_meshes.begin(); it != m_meshes.end();)
        it = used.count(it->first) ? std::next(it) : m_meshes.erase(it);   // QRhi defers the GPU release
}

cc::kernel::Aabb ViewWindow::viewBounds() const
{
    cc::kernel::Aabb b = m_scene.bounds();
    if (!m_referenceBox.empty())
        b.add(m_referenceBox);
    return b;
}

float ViewWindow::sceneRadius() const
{
    // Visible bodies and the reference geometry (sketches shown while their body is hidden).
    const auto b = viewBounds();
    if (b.empty())
        return 1.f;
    const QVector3D lo(b.lo.x, b.lo.y, b.lo.z), hi(b.hi.x, b.hi.y, b.hi.z);
    const QVector3D centre = 0.5f * (lo + hi);
    // Everything must fit between near and far: distance from target to the farthest box point.
    return std::max(1.f, (centre - m_camera.target()).length() + 0.5f * (hi - lo).length()) * 1.05f;
}

void ViewWindow::fitAll(bool animate)
{
    const auto b = viewBounds();
    if (b.empty())
        return;
    if (!frameSize().isEmpty())
        m_camera.setViewport(frameSize());
    Camera goal = viewGoal();
    goal.setViewport(m_camera.viewport());
    goal.fit({b.lo.x, b.lo.y, b.lo.z}, {b.hi.x, b.hi.y, b.hi.z});
    if (animate) {
        flyTo(goal);
    } else {
        m_flying = false;
        m_camera = goal;
    }
    requestFrame();
}

void ViewWindow::flyTo(const Camera& goal, int ms, bool shortestOrientation)
{
    m_flyStart = m_camera;
    m_flyGoal = goal;
    m_flyMs = std::max(1, ms);
    m_flyShortestOrientation = shortestOrientation;
    m_flying = true;
    m_flyClock.start();
    requestFrame();
}

void ViewWindow::finishFlight()
{
    if (!m_flying)
        return;
    m_flying = false;
    const QSize vp = m_camera.viewport();
    m_camera = m_flyGoal;
    m_camera.setViewport(vp);
    requestFrame();
}

void ViewWindow::setViewDirection(float yawDeg, float pitchDeg)
{
    const auto b = viewBounds();
    if (!frameSize().isEmpty())
        m_camera.setViewport(frameSize());
    Camera goal = viewGoal();
    goal.setViewport(m_camera.viewport());
    goal.setStandardView(yawDeg, pitchDeg);
    if (!b.empty())
        goal.fit({b.lo.x, b.lo.y, b.lo.z}, {b.hi.x, b.hi.y, b.hi.z});
    flyTo(goal);
}

void ViewWindow::setHighlightColors(const QColor& selectFace, const QColor& hoverFace, const QColor& selectEdge, const QColor& hoverEdge)
{
    auto set = [](float* to, const QColor& c) {
        to[0] = float(c.redF());
        to[1] = float(c.greenF());
        to[2] = float(c.blueF());
        to[3] = 1.f;
    };
    set(kSelectFace, selectFace);
    set(kHoverFace, hoverFace);
    set(kSelectEdge, selectEdge);
    set(kHoverEdge, hoverEdge);
    // (The older four: selection's blues; the hover's no longer tints, it lightens the body's own colour.)
    HighlightStyle s = m_style;
    s.selectFace = selectFace;
    s.selectEdge = selectEdge;
    s.selectRim = QColor((selectEdge.red() + 255) / 2, (selectEdge.green() + 255) / 2, (selectEdge.blue() + 255) / 2);
    s.referenceHover = hoverEdge;
    s.referenceSelect = selectEdge;
    setHighlightStyle(s);
}

void ViewWindow::setHighlightStyle(const HighlightStyle& style)
{
    m_style = style;
    auto set = [](float* to, const QColor& c) {
        to[0] = float(c.redF());
        to[1] = float(c.greenF());
        to[2] = float(c.blueF());
        to[3] = 1.f;
    };
    set(kSelectFace, style.selectFace);
    set(kSelectEdge, style.selectEdge);
    set(kHoverEdge, style.referenceHover);
    set(kEdge, style.edge);
    set(kWindowBox, style.windowBox);
    set(kCrossingBox, style.crossingBox);
    requestFrame();
}

void ViewWindow::setGrid(int slot, const GridSpec& grid)
{
    m_grids[size_t(std::clamp(slot, 0, 1))] = grid;
    if (!grid.on)
        m_gridDrawn[size_t(std::clamp(slot, 0, 1))] = {0, 0};
    requestFrame();
}

QColor ViewWindow::canvasAtRow(double y, double height) const
{
    const double t = std::clamp(height > 0 ? y / height : 0.0, 0.0, 1.0);
    auto mix = [&](int a, int b) { return int(std::lround(a + (b - a) * t)); };
    return QColor(mix(m_bgTop.red(), m_bgBottom.red()), mix(m_bgTop.green(), m_bgBottom.green()), mix(m_bgTop.blue(), m_bgBottom.blue()));
}

void ViewWindow::setAnalysis(int mode, const QVector3D& direction, float a, float b)
{
    m_analysis = {mode, direction.normalized(), a, b};
    requestFrame();
}

void ViewWindow::setBackground(const QColor& top, const QColor& bottom)
{
    m_bgTop = top;
    m_bgBottom = bottom;
    requestFrame();
}

void ViewWindow::homeView()
{
    setViewDirection(-45.f, 30.f);
}

bool ViewWindow::setView(const QString& name, double zoom)
{
    // (yaw, pitch) of the eye in the Z-up world: front looks along +Y, right along -X.
    static const std::map<QString, std::pair<float, float>> views = {
        {"home", {-45.f, 35.264f}}, {"iso", {-45.f, 35.264f}}, {"top", {-90.f, 89.9f}}, {"bottom", {-90.f, -89.9f}},
        {"front", {-90.f, 0.f}}, {"back", {90.f, 0.f}}, {"left", {180.f, 0.f}}, {"right", {0.f, 0.f}},
    };
    auto it = views.find(name.toLower());
    if (it == views.end())
        return false;
    setViewDirection(it->second.first, it->second.second);
    if (zoom > 0 && std::abs(zoom - 1.0) > 1e-6) {
        Camera goal = m_flyGoal;
        const QSize vp = goal.viewport();
        // zoomAt scales the distance by 0.85^steps.
        const float steps = float(std::log(1.0 / zoom) / std::log(0.85));
        goal.zoomAt(QPointF(vp.width() / 2.0, vp.height() / 2.0), steps);
        m_flyGoal = goal;
    }
    requestFrame();
    return true;
}

void ViewWindow::waitForRefinements(int timeoutMs)
{
    // Grabs show the best mesh: render (which asks for close-up meshes), then let the queued
    // results land. Sockets and input stay out, so no script (Python worker, bridge) runs meanwhile.
    QElapsedTimer t;
    t.start();
    auto pending = [this] {
        for (const auto& [key, r] : m_refined)
            if (r.pending > 0)
                return true;
        return false;
    };
    for (int round = 0; round < 8 && t.elapsed() < timeoutMs; ++round) {
        renderFrame();
        if (!pending())
            return;
        while (pending() && t.elapsed() < timeoutMs)
            QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents | QEventLoop::ExcludeSocketNotifiers, 20);
    }
}

void ViewWindow::setOrthographic(bool ortho)
{
    m_camera.setProjection(ortho ? Camera::Projection::Orthographic : Camera::Projection::Perspective);
    requestFrame();
}

void ViewWindow::startBenchmark(int frames)
{
    m_benchTotal = m_benchRemaining = frames;
    m_benchSumMs = m_benchWorstMs = m_benchCpuSumMs = 0;
    m_lastFrameNs = 0;
    requestFrame();
}

PickResult ViewWindow::pickAt(QPointF devicePixel) const
{
    return m_scene.pick(m_camera, devicePixel, kPickTolerance * float(devicePixelRatio()), m_filter);
}

double ViewWindow::measurePicking(int count) const
{
    const QSize vp = m_camera.viewport();
    auto* rng = QRandomGenerator::global();
    QElapsedTimer t;
    t.start();
    int hits = 0;
    for (int i = 0; i < count; ++i)
        hits += pickAt(QPointF(rng->bounded(vp.width()), rng->bounded(vp.height()))).hit();
    const double us = double(t.nsecsElapsed()) / 1e3 / std::max(1, count);
    spdlog::info("picking: {} picks, {} hits, {:.1f} us each", count, hits, us);
    return us;
}

// ---- GPU resources ---------------------------------------------------------------------

void ViewWindow::createPipelines()
{
    QRhiRenderPassDescriptor* rp = m_rp.get();
    const int samples = m_samples;

    auto instanceAttributes = [](int firstLocation) {
        QList<QRhiVertexInputAttribute> a;
        for (int i = 0; i < 5; ++i)
            a.append({1, firstLocation + i, QRhiVertexInputAttribute::Float4, quint32(16 * i)});
        return a;
    };

    QRhiVertexInputLayout meshLayout;
    meshLayout.setBindings({{6 * sizeof(float)}, {sizeof(Instance), QRhiVertexInputBinding::PerInstance}});
    QList<QRhiVertexInputAttribute> meshAttrs{{0, 0, QRhiVertexInputAttribute::Float3, 0},
                                              {0, 1, QRhiVertexInputAttribute::Float3, 3 * sizeof(float)}};
    meshAttrs.append(instanceAttributes(2));
    meshLayout.setAttributes(meshAttrs.begin(), meshAttrs.end());

    auto makeMeshPipeline = [&](bool highlight) {
        std::unique_ptr<QRhiGraphicsPipeline> p(m_rhi->newGraphicsPipeline());
        p->setShaderStages({{QRhiShaderStage::Vertex, loadShader(":/shaders/mesh.vert.qsb")},
                            {QRhiShaderStage::Fragment, loadShader(":/shaders/mesh.frag.qsb")}});
        p->setVertexInputLayout(meshLayout);
        p->setDepthTest(true);
        p->setDepthOp(QRhiGraphicsPipeline::LessOrEqual);
        // Faces sit a little behind their edges so the edges win the depth test. A highlight
        // is drawn over the face it highlights with the same bias (so at the face's own depth,
        // not in front of its edges: unbiased, it covered half of each edge line, and tied with
        // them in dashes), and writes no depth.
        p->setDepthWrite(!highlight);
        p->setDepthBias(1);
        p->setSlopeScaledDepthBias(1.0f);
        p->setSampleCount(samples);
        p->setShaderResourceBindings(m_srb.get());
        p->setRenderPassDescriptor(rp);
        p->create();
        return p;
    };
    m_meshPipeline = makeMeshPipeline(false);
    m_highlightPipeline = makeMeshPipeline(true);
    {   // Batches: the faces of many bodies at once, a colour a vertex (batch.vert), drawn as mesh.vert's are.
        QRhiVertexInputLayout batchLayout;
        batchLayout.setBindings({{sizeof(BatchVertex)}, {sizeof(Instance), QRhiVertexInputBinding::PerInstance}});
        QList<QRhiVertexInputAttribute> attrs{{0, 0, QRhiVertexInputAttribute::Float3, 0},
                                              {0, 1, QRhiVertexInputAttribute::Float3, 3 * sizeof(float)},
                                              {0, 2, QRhiVertexInputAttribute::UNormByte4, 6 * sizeof(float)}};
        attrs.append(instanceAttributes(3));
        batchLayout.setAttributes(attrs.begin(), attrs.end());
        const QShader vs = loadShader(":/shaders/batch.vert.qsb");
        m_batchPipeline.reset();
        if (vs.isValid()) {
            m_batchPipeline.reset(m_rhi->newGraphicsPipeline());
            m_batchPipeline->setShaderStages({{QRhiShaderStage::Vertex, vs},
                                              {QRhiShaderStage::Fragment, loadShader(":/shaders/mesh.frag.qsb")}});
            m_batchPipeline->setVertexInputLayout(batchLayout);
            m_batchPipeline->setDepthTest(true);
            m_batchPipeline->setDepthOp(QRhiGraphicsPipeline::LessOrEqual);
            m_batchPipeline->setDepthWrite(true);
            m_batchPipeline->setDepthBias(1);
            m_batchPipeline->setSlopeScaledDepthBias(1.0f);
            m_batchPipeline->setSampleCount(samples);
            m_batchPipeline->setShaderResourceBindings(m_srb.get());
            m_batchPipeline->setRenderPassDescriptor(rp);
            if (!m_batchPipeline->create())
                m_batchPipeline.reset();
        }
        m_batching = m_batchPipeline && !qEnvironmentVariableIsSet("CLEANCAD_NO_BATCHES");
        if (!m_batching)
            spdlog::info("viewport: every body a draw of its own (no batches)");
    }

    // A face drawn as threaded: as a highlight's drawn, over the body's own shading, with what it needs per instance.
    {
        QRhiVertexInputLayout threadLayout;
        threadLayout.setBindings({{6 * sizeof(float)}, {sizeof(ThreadInstance), QRhiVertexInputBinding::PerInstance}});
        QList<QRhiVertexInputAttribute> attrs{{0, 0, QRhiVertexInputAttribute::Float3, 0},
                                              {0, 1, QRhiVertexInputAttribute::Float3, 3 * sizeof(float)}};
        attrs.append(instanceAttributes(2));
        for (int k = 0; k < 3; ++k)
            attrs.append({1, 7 + k, QRhiVertexInputAttribute::Float4, quint32(sizeof(Instance) + 16 * k)});
        threadLayout.setAttributes(attrs.begin(), attrs.end());
        m_threadPipeline.reset(m_rhi->newGraphicsPipeline());
        m_threadPipeline->setShaderStages({{QRhiShaderStage::Vertex, loadShader(":/shaders/thread.vert.qsb")},
                                           {QRhiShaderStage::Fragment, loadShader(":/shaders/thread.frag.qsb")}});
        m_threadPipeline->setVertexInputLayout(threadLayout);
        m_threadPipeline->setDepthTest(true);
        m_threadPipeline->setDepthOp(QRhiGraphicsPipeline::LessOrEqual);
        m_threadPipeline->setDepthWrite(false);
        m_threadPipeline->setDepthBias(1);
        m_threadPipeline->setSlopeScaledDepthBias(1.0f);
        m_threadPipeline->setSampleCount(samples);
        m_threadPipeline->setShaderResourceBindings(m_srb.get());
        m_threadPipeline->setRenderPassDescriptor(rp);
        m_threadPipeline->create();
    }

    // See-through bodies: premultiplied blending, depth tested but not written.
    QRhiGraphicsPipeline::TargetBlend premul;
    premul.enable = true;
    premul.srcColor = QRhiGraphicsPipeline::One;
    premul.dstColor = QRhiGraphicsPipeline::OneMinusSrcAlpha;
    premul.srcAlpha = QRhiGraphicsPipeline::One;
    premul.dstAlpha = QRhiGraphicsPipeline::OneMinusSrcAlpha;
    m_transparentPipeline.reset(m_rhi->newGraphicsPipeline());
    m_transparentPipeline->setShaderStages({{QRhiShaderStage::Vertex, loadShader(":/shaders/mesh.vert.qsb")},
                                            {QRhiShaderStage::Fragment, loadShader(":/shaders/mesh.frag.qsb")}});
    m_transparentPipeline->setVertexInputLayout(meshLayout);
    m_transparentPipeline->setTargetBlends({premul});
    m_transparentPipeline->setDepthTest(true);
    m_transparentPipeline->setDepthWrite(false);
    m_transparentPipeline->setDepthOp(QRhiGraphicsPipeline::LessOrEqual);
    m_transparentPipeline->setDepthBias(1);
    m_transparentPipeline->setSlopeScaledDepthBias(1.0f);
    m_transparentPipeline->setSampleCount(samples);
    m_transparentPipeline->setShaderResourceBindings(m_srb.get());
    m_transparentPipeline->setRenderPassDescriptor(rp);
    m_transparentPipeline->create();
    // A feature's preview, see-through: its nearest surface only (its depth first, then its colour
    // where that is: else its far faces, drawn after its near ones, would cover them in patches),
    // hidden where the model stands in front of it, and drawn after the highlights pulled a little
    // towards the eye (over a face it starts on, a selected one included).
    m_onTopDepthPipeline.reset(m_rhi->newGraphicsPipeline());
    m_onTopDepthPipeline->setShaderStages({{QRhiShaderStage::Vertex, loadShader(":/shaders/mesh.vert.qsb")},
                                           {QRhiShaderStage::Fragment, loadShader(":/shaders/mesh.frag.qsb")}});
    m_onTopDepthPipeline->setVertexInputLayout(meshLayout);
    {
        QRhiGraphicsPipeline::TargetBlend none;
        none.colorWrite = {};
        m_onTopDepthPipeline->setTargetBlends({none});
    }
    m_onTopDepthPipeline->setDepthTest(true);
    m_onTopDepthPipeline->setDepthWrite(true);
    m_onTopDepthPipeline->setDepthOp(QRhiGraphicsPipeline::Less);
    // Bit 2 marks pixels with visible preview material. Hidden back faces must not
    // add a second wash on top of a visible front surface at the same pixel.
    m_onTopDepthPipeline->setFlags(QRhiGraphicsPipeline::UsesStencilRef);
    m_onTopDepthPipeline->setStencilTest(true);
    const QRhiGraphicsPipeline::StencilOpState visiblePreview{
        QRhiGraphicsPipeline::Keep, QRhiGraphicsPipeline::Keep, QRhiGraphicsPipeline::Replace, QRhiGraphicsPipeline::Always};
    m_onTopDepthPipeline->setStencilFront(visiblePreview);
    m_onTopDepthPipeline->setStencilBack(visiblePreview);
    m_onTopDepthPipeline->setStencilWriteMask(2);
    m_onTopDepthPipeline->setDepthBias(-2);
    m_onTopDepthPipeline->setSlopeScaledDepthBias(-1.5f);
    m_onTopDepthPipeline->setSampleCount(samples);
    m_onTopDepthPipeline->setShaderResourceBindings(m_srb.get());
    m_onTopDepthPipeline->setRenderPassDescriptor(rp);
    m_onTopDepthPipeline->create();
    m_onTopPipeline.reset(m_rhi->newGraphicsPipeline());
    m_onTopPipeline->setShaderStages({{QRhiShaderStage::Vertex, loadShader(":/shaders/mesh.vert.qsb")},
                                      {QRhiShaderStage::Fragment, loadShader(":/shaders/mesh.frag.qsb")}});
    m_onTopPipeline->setVertexInputLayout(meshLayout);
    m_onTopPipeline->setTargetBlends({premul});
    m_onTopPipeline->setDepthTest(true);
    m_onTopPipeline->setDepthWrite(false);
    m_onTopPipeline->setDepthOp(QRhiGraphicsPipeline::LessOrEqual);
    m_onTopPipeline->setDepthBias(-2);
    m_onTopPipeline->setSlopeScaledDepthBias(-1.5f);
    m_onTopPipeline->setSampleCount(samples);
    m_onTopPipeline->setShaderResourceBindings(m_srb.get());
    m_onTopPipeline->setRenderPassDescriptor(rp);
    m_onTopPipeline->create();

    // Hidden material is a flat wash, once per covered sample regardless of how many
    // faces/solids lie along the ray. Bit 1 records coverage; bit 2 excludes visible tools.
    // Keep the shared mesh shader interface across backends; a negative analysis flag
    // selects its unlit output without another mesh or per-triangle overlay.
    m_previewHiddenPipeline.reset(m_rhi->newGraphicsPipeline());
    m_previewHiddenPipeline->setShaderStages({{QRhiShaderStage::Vertex, loadShader(":/shaders/mesh.vert.qsb")},
                                             {QRhiShaderStage::Fragment, loadShader(":/shaders/mesh.frag.qsb")}});
    m_previewHiddenPipeline->setVertexInputLayout(meshLayout);
    m_previewHiddenPipeline->setTargetBlends({premul});
    m_previewHiddenPipeline->setDepthTest(true);
    m_previewHiddenPipeline->setDepthWrite(false);
    m_previewHiddenPipeline->setDepthOp(QRhiGraphicsPipeline::Greater);
    m_previewHiddenPipeline->setFlags(QRhiGraphicsPipeline::UsesStencilRef);
    m_previewHiddenPipeline->setStencilTest(true);
    const QRhiGraphicsPipeline::StencilOpState hiddenPreview{
        QRhiGraphicsPipeline::Keep, QRhiGraphicsPipeline::Keep, QRhiGraphicsPipeline::Invert, QRhiGraphicsPipeline::Equal};
    m_previewHiddenPipeline->setStencilFront(hiddenPreview);
    m_previewHiddenPipeline->setStencilBack(hiddenPreview);
    m_previewHiddenPipeline->setStencilReadMask(3);
    m_previewHiddenPipeline->setStencilWriteMask(1);
    m_previewHiddenPipeline->setSampleCount(samples);
    m_previewHiddenPipeline->setShaderResourceBindings(m_srb.get());
    m_previewHiddenPipeline->setRenderPassDescriptor(rp);
    m_previewHiddenPipeline->create();

    QRhiVertexInputLayout edgeLayout;
    edgeLayout.setBindings({{sizeof(EdgeVertex)}, {sizeof(Instance), QRhiVertexInputBinding::PerInstance}});
    QList<QRhiVertexInputAttribute> edgeAttrs{{0, 0, QRhiVertexInputAttribute::Float3, 0},
                                              {0, 1, QRhiVertexInputAttribute::Float3, 3 * sizeof(float)},
                                              {0, 2, QRhiVertexInputAttribute::Float2, 6 * sizeof(float)}};
    edgeAttrs.append(instanceAttributes(3));
    edgeLayout.setAttributes(edgeAttrs.begin(), edgeAttrs.end());
    m_edgePipeline.reset(m_rhi->newGraphicsPipeline());
    m_edgePipeline->setShaderStages({{QRhiShaderStage::Vertex, loadShader(":/shaders/edge.vert.qsb")},
                                     {QRhiShaderStage::Fragment, loadShader(":/shaders/edge.frag.qsb")}});
    m_edgePipeline->setVertexInputLayout(edgeLayout);
    m_edgePipeline->setTargetBlends({premul});   // (lines fade at their sides: edge.frag)
    m_edgePipeline->setDepthTest(true);
    m_edgePipeline->setDepthWrite(true);
    m_edgePipeline->setDepthOp(QRhiGraphicsPipeline::LessOrEqual);
    m_edgePipeline->setSampleCount(samples);
    m_edgePipeline->setShaderResourceBindings(m_srb.get());
    m_edgePipeline->setRenderPassDescriptor(rp);
    m_edgePipeline->create();
    // Highlighted edges: the halo then the core, blended, neither writing depth (the core goes over its own halo); and
    // their hidden parts, drawn where the model is in front (the depth test turned round), faint.
    using PipePtr = std::unique_ptr<QRhiGraphicsPipeline>*;
    for (const auto& [pipe, hidden] : {std::pair<PipePtr, bool>{&m_hlEdgePipeline, false}, std::pair<PipePtr, bool>{&m_hlEdgeHiddenPipeline, true}}) {
        pipe->reset(m_rhi->newGraphicsPipeline());
        (*pipe)->setShaderStages({{QRhiShaderStage::Vertex, loadShader(":/shaders/edge.vert.qsb")},
                                  {QRhiShaderStage::Fragment, loadShader(":/shaders/edge.frag.qsb")}});
        (*pipe)->setVertexInputLayout(edgeLayout);
        (*pipe)->setTargetBlends({premul});
        (*pipe)->setDepthTest(true);
        (*pipe)->setDepthWrite(false);
        (*pipe)->setDepthOp(hidden ? QRhiGraphicsPipeline::Greater : QRhiGraphicsPipeline::LessOrEqual);
        (*pipe)->setSampleCount(samples);
        (*pipe)->setShaderResourceBindings(m_srb.get());
        (*pipe)->setRenderPassDescriptor(rp);
        (*pipe)->create();
    }

    m_edgeTransparentPipeline.reset(m_rhi->newGraphicsPipeline());
    m_edgeTransparentPipeline->setShaderStages({{QRhiShaderStage::Vertex, loadShader(":/shaders/edge.vert.qsb")},
                                                {QRhiShaderStage::Fragment, loadShader(":/shaders/edge.frag.qsb")}});
    m_edgeTransparentPipeline->setVertexInputLayout(edgeLayout);
    m_edgeTransparentPipeline->setTargetBlends({premul});
    m_edgeTransparentPipeline->setDepthTest(true);
    m_edgeTransparentPipeline->setDepthWrite(false);
    m_edgeTransparentPipeline->setDepthOp(QRhiGraphicsPipeline::LessOrEqual);
    m_edgeTransparentPipeline->setSampleCount(samples);
    m_edgeTransparentPipeline->setShaderResourceBindings(m_srb.get());
    m_edgeTransparentPipeline->setRenderPassDescriptor(rp);
    m_edgeTransparentPipeline->create();
    m_edgeOnTopPipeline.reset(m_rhi->newGraphicsPipeline());
    m_edgeOnTopPipeline->setShaderStages({{QRhiShaderStage::Vertex, loadShader(":/shaders/edge.vert.qsb")},
                                          {QRhiShaderStage::Fragment, loadShader(":/shaders/edge.frag.qsb")}});
    m_edgeOnTopPipeline->setVertexInputLayout(edgeLayout);
    m_edgeOnTopPipeline->setTargetBlends({premul});
    m_edgeOnTopPipeline->setDepthTest(true);   // (its own hidden edges, and those behind the model, hidden)
    m_edgeOnTopPipeline->setDepthOp(QRhiGraphicsPipeline::LessOrEqual);
    m_edgeOnTopPipeline->setDepthWrite(false);
    m_edgeOnTopPipeline->setSampleCount(samples);
    m_edgeOnTopPipeline->setShaderResourceBindings(m_srb.get());
    m_edgeOnTopPipeline->setRenderPassDescriptor(rp);
    m_edgeOnTopPipeline->create();

    m_previewHiddenEdgePipeline.reset(m_rhi->newGraphicsPipeline());
    m_previewHiddenEdgePipeline->setShaderStages({{QRhiShaderStage::Vertex, loadShader(":/shaders/edge.vert.qsb")},
                                                 {QRhiShaderStage::Fragment, loadShader(":/shaders/edge.frag.qsb")}});
    m_previewHiddenEdgePipeline->setVertexInputLayout(edgeLayout);
    m_previewHiddenEdgePipeline->setTargetBlends({premul});
    m_previewHiddenEdgePipeline->setDepthTest(true);
    m_previewHiddenEdgePipeline->setDepthWrite(false);
    m_previewHiddenEdgePipeline->setDepthOp(QRhiGraphicsPipeline::Greater);
    m_previewHiddenEdgePipeline->setFlags(QRhiGraphicsPipeline::UsesStencilRef);
    m_previewHiddenEdgePipeline->setStencilTest(true);
    const QRhiGraphicsPipeline::StencilOpState hiddenEdge{
        QRhiGraphicsPipeline::Keep, QRhiGraphicsPipeline::Keep, QRhiGraphicsPipeline::Keep, QRhiGraphicsPipeline::Equal};
    m_previewHiddenEdgePipeline->setStencilFront(hiddenEdge);
    m_previewHiddenEdgePipeline->setStencilBack(hiddenEdge);
    m_previewHiddenEdgePipeline->setStencilReadMask(2);
    m_previewHiddenEdgePipeline->setStencilWriteMask(0);
    m_previewHiddenEdgePipeline->setSampleCount(samples);
    m_previewHiddenEdgePipeline->setShaderResourceBindings(m_srb.get());
    m_previewHiddenEdgePipeline->setRenderPassDescriptor(rp);
    m_previewHiddenEdgePipeline->create();

    // Silhouettes: candidates are instances (6 vertices each); the object's transform and colour
    // come from a per-object uniform record, picked by a dynamic offset per draw.
    const quint32 objStride = quint32(m_rhi->ubufAligned(sizeof(Instance)));
    m_objectUbuf.reset(m_rhi->newBuffer(QRhiBuffer::Dynamic, QRhiBuffer::UniformBuffer, objStride * 64));
    m_objectUbuf->create();
    m_silSrb.reset(m_rhi->newShaderResourceBindings());
    m_silSrb->setBindings({QRhiShaderResourceBinding::uniformBuffer(
                               0, QRhiShaderResourceBinding::VertexStage | QRhiShaderResourceBinding::FragmentStage, m_ubuf.get()),
                           QRhiShaderResourceBinding::uniformBufferWithDynamicOffset(
                               1, QRhiShaderResourceBinding::VertexStage, m_objectUbuf.get(), sizeof(Instance))});
    m_silSrb->create();
    QRhiVertexInputLayout silLayout;
    silLayout.setBindings({{12 * sizeof(float), QRhiVertexInputBinding::PerInstance}});
    silLayout.setAttributes({{0, 0, QRhiVertexInputAttribute::Float3, 0},
                             {0, 1, QRhiVertexInputAttribute::Float3, 3 * sizeof(float)},
                             {0, 2, QRhiVertexInputAttribute::Float3, 6 * sizeof(float)},
                             {0, 3, QRhiVertexInputAttribute::Float3, 9 * sizeof(float)}});
    m_silPipeline.reset(m_rhi->newGraphicsPipeline());
    m_silPipeline->setShaderStages({{QRhiShaderStage::Vertex, loadShader(":/shaders/silhouette.vert.qsb")},
                                    {QRhiShaderStage::Fragment, loadShader(":/shaders/edge.frag.qsb")}});
    m_silPipeline->setVertexInputLayout(silLayout);
    m_silPipeline->setTargetBlends({premul});
    m_silPipeline->setTopology(QRhiGraphicsPipeline::TriangleStrip);   // 4 vertices a candidate
    m_silPipeline->setDepthTest(true);
    m_silPipeline->setDepthWrite(true);
    m_silPipeline->setDepthOp(QRhiGraphicsPipeline::LessOrEqual);
    m_silPipeline->setSampleCount(samples);
    m_silPipeline->setShaderResourceBindings(m_silSrb.get());
    m_silPipeline->setRenderPassDescriptor(rp);
    m_silPipeline->create();
    ++m_objectUbufGen;

    // Culled silhouettes cost a texture bind per object: cheap on D3D, Vulkan and Metal, but
    // dearer than drawing every candidate through WSLg's GL-on-D3D12. CLEANCAD_SIL_ALL /
    // CLEANCAD_SIL_CLUSTERS force either way.
    m_silClusters = m_rhi->isFeatureSupported(QRhi::TexelFetch) &&
                    m_rhi->isTextureFormatSupported(QRhiTexture::RGBA32F) &&
                    !qEnvironmentVariableIsSet("CLEANCAD_SIL_ALL") &&
                    (m_rhi->backend() != QRhi::OpenGLES2 || qEnvironmentVariableIsSet("CLEANCAD_SIL_CLUSTERS"));
    if (m_silClusters) {
        m_silDummy.reset(m_rhi->newTexture(QRhiTexture::RGBA32F, QSize(1, 1)));
        m_silDummy->create();
        m_silSampler.reset(m_rhi->newSampler(QRhiSampler::Nearest, QRhiSampler::Nearest, QRhiSampler::None,
                                             QRhiSampler::ClampToEdge, QRhiSampler::ClampToEdge));
        m_silSampler->create();
        m_silClusterLayout.reset(m_rhi->newShaderResourceBindings());
        m_silClusterLayout->setBindings(
            {QRhiShaderResourceBinding::uniformBuffer(
                 0, QRhiShaderResourceBinding::VertexStage | QRhiShaderResourceBinding::FragmentStage, m_ubuf.get()),
             QRhiShaderResourceBinding::uniformBufferWithDynamicOffset(
                 1, QRhiShaderResourceBinding::VertexStage, m_objectUbuf.get(), sizeof(Instance)),
             QRhiShaderResourceBinding::sampledTexture(2, QRhiShaderResourceBinding::VertexStage, m_silDummy.get(),
                                                       m_silSampler.get())});
        m_silClusterLayout->create();
        QRhiVertexInputLayout clusterLayout;
        clusterLayout.setBindings({{2 * sizeof(quint32), QRhiVertexInputBinding::PerInstance}});
        clusterLayout.setAttributes({{0, 0, QRhiVertexInputAttribute::UInt2, 0}});
        m_silClusterPipeline.reset(m_rhi->newGraphicsPipeline());
        m_silClusterPipeline->setShaderStages(
            {{QRhiShaderStage::Vertex, loadShader(":/shaders/silhouette_clusters.vert.qsb")},
             {QRhiShaderStage::Fragment, loadShader(":/shaders/edge.frag.qsb")}});
        m_silClusterPipeline->setVertexInputLayout(clusterLayout);
        m_silClusterPipeline->setTargetBlends({premul});
        m_silClusterPipeline->setDepthTest(true);
        m_silClusterPipeline->setDepthWrite(true);
        m_silClusterPipeline->setDepthOp(QRhiGraphicsPipeline::LessOrEqual);
        m_silClusterPipeline->setSampleCount(samples);
        m_silClusterPipeline->setShaderResourceBindings(m_silClusterLayout.get());
        m_silClusterPipeline->setRenderPassDescriptor(rp);
        if (!m_silClusterPipeline->create()) {
            spdlog::warn("viewport: silhouettes without culling");
            m_silClusters = false;
            m_silClusterPipeline.reset();
        }
        m_silInstances.reset(m_rhi->newBuffer(QRhiBuffer::Dynamic, QRhiBuffer::VertexBuffer, 8 * 4096));
        m_silInstances->create();
    }

    m_bgPipeline.reset(m_rhi->newGraphicsPipeline());
    m_bgPipeline->setShaderStages({{QRhiShaderStage::Vertex, loadShader(":/shaders/background.vert.qsb")},
                                   {QRhiShaderStage::Fragment, loadShader(":/shaders/background.frag.qsb")}});
    m_bgPipeline->setVertexInputLayout({});
    m_bgPipeline->setDepthTest(false);
    m_bgPipeline->setDepthWrite(false);
    m_bgPipeline->setSampleCount(samples);
    m_bgPipeline->setShaderResourceBindings(m_srb.get());
    m_bgPipeline->setRenderPassDescriptor(rp);
    m_bgPipeline->create();

    // The selection box: 2D triangles in device coordinates, blended over everything.
    QRhiVertexInputLayout overlayLayout;
    overlayLayout.setBindings({{sizeof(OverlayVertex)}});
    overlayLayout.setAttributes({{0, 0, QRhiVertexInputAttribute::Float2, 0},
                                 {0, 1, QRhiVertexInputAttribute::Float4, 2 * sizeof(float)}});
    m_overlayPipeline.reset(m_rhi->newGraphicsPipeline());
    m_overlayPipeline->setShaderStages({{QRhiShaderStage::Vertex, loadShader(":/shaders/overlay.vert.qsb")},
                                        {QRhiShaderStage::Fragment, loadShader(":/shaders/overlay.frag.qsb")}});
    m_overlayPipeline->setVertexInputLayout(overlayLayout);
    QRhiGraphicsPipeline::TargetBlend blend;
    blend.enable = true;
    blend.srcColor = QRhiGraphicsPipeline::One;
    blend.dstColor = QRhiGraphicsPipeline::OneMinusSrcAlpha;
    blend.srcAlpha = QRhiGraphicsPipeline::One;
    blend.dstAlpha = QRhiGraphicsPipeline::OneMinusSrcAlpha;
    m_overlayPipeline->setTargetBlends({blend});
    m_overlayPipeline->setDepthTest(false);
    m_overlayPipeline->setDepthWrite(false);
    m_overlayPipeline->setSampleCount(samples);
    m_overlayPipeline->setShaderResourceBindings(m_srb.get());
    m_overlayPipeline->setRenderPassDescriptor(rp);
    m_overlayPipeline->create();

    // Overlay texts: quads sampling a glyph atlas (white coverage, tinted per vertex).
    m_textSampler.reset(m_rhi->newSampler(QRhiSampler::Linear, QRhiSampler::Linear, QRhiSampler::None,
                                          QRhiSampler::ClampToEdge, QRhiSampler::ClampToEdge));
    m_textSampler->create();
    m_imageSampler.reset(m_rhi->newSampler(QRhiSampler::Linear, QRhiSampler::Linear, QRhiSampler::Linear,
                                          QRhiSampler::ClampToEdge, QRhiSampler::ClampToEdge));
    m_imageSampler->create();
    m_repeatImageSampler.reset(m_rhi->newSampler(QRhiSampler::Linear, QRhiSampler::Linear, QRhiSampler::Linear,
                                                QRhiSampler::Repeat, QRhiSampler::Repeat));
    m_repeatImageSampler->create();
    if (!m_textAtlas) {
        m_textAtlas.reset(m_rhi->newTexture(QRhiTexture::RGBA8, QSize(4, 4)));
        m_textAtlas->create();
    }
    m_textSrb.reset(m_rhi->newShaderResourceBindings());
    m_textSrb->setBindings({QRhiShaderResourceBinding::sampledTexture(0, QRhiShaderResourceBinding::FragmentStage,
                                                                      m_textAtlas.get(), m_textSampler.get())});
    m_textSrb->create();
    QRhiVertexInputLayout textLayout;
    textLayout.setBindings({{8 * sizeof(float)}});
    textLayout.setAttributes({{0, 0, QRhiVertexInputAttribute::Float2, 0},
                              {0, 1, QRhiVertexInputAttribute::Float2, 2 * sizeof(float)},
                              {0, 2, QRhiVertexInputAttribute::Float4, 4 * sizeof(float)}});
    m_textPipeline.reset(m_rhi->newGraphicsPipeline());
    m_textPipeline->setShaderStages({{QRhiShaderStage::Vertex, loadShader(":/shaders/text.vert.qsb")},
                                     {QRhiShaderStage::Fragment, loadShader(":/shaders/text.frag.qsb")}});
    m_textPipeline->setVertexInputLayout(textLayout);
    m_textPipeline->setTargetBlends({blend});
    m_textPipeline->setDepthTest(false);
    m_textPipeline->setDepthWrite(false);
    m_textPipeline->setSampleCount(samples);
    m_textPipeline->setShaderResourceBindings(m_textSrb.get());
    m_textPipeline->setRenderPassDescriptor(rp);
    m_textPipeline->create();

    // Reference geometry: triangles in clip space (projected and widened on the CPU), tested
    // against the model's depth but not writing it.
    QRhiVertexInputLayout refLayout;
    refLayout.setBindings({{8 * sizeof(float)}});
    refLayout.setAttributes({{0, 0, QRhiVertexInputAttribute::Float4, 0},
                             {0, 1, QRhiVertexInputAttribute::Float4, 4 * sizeof(float)}});
    m_refPipeline.reset(m_rhi->newGraphicsPipeline());
    m_refPipeline->setShaderStages({{QRhiShaderStage::Vertex, loadShader(":/shaders/reference.vert.qsb")},
                                    {QRhiShaderStage::Fragment, loadShader(":/shaders/overlay.frag.qsb")}});
    m_refPipeline->setVertexInputLayout(refLayout);
    m_refPipeline->setTargetBlends({blend});
    m_refPipeline->setDepthTest(true);
    m_refPipeline->setDepthWrite(false);
    m_refPipeline->setDepthOp(QRhiGraphicsPipeline::LessOrEqual);
    m_refPipeline->setSampleCount(samples);
    m_refPipeline->setShaderResourceBindings(m_srb.get());
    m_refPipeline->setRenderPassDescriptor(rp);
    m_refPipeline->create();

    // HUD images: textured quads, one texture each (the layout from a placeholder).
    if (!m_hudDummy) {
        m_hudDummy.reset(m_rhi->newTexture(QRhiTexture::RGBA8, QSize(4, 4)));
        m_hudDummy->create();
    }
    m_hudLayoutSrb.reset(m_rhi->newShaderResourceBindings());
    m_hudLayoutSrb->setBindings({QRhiShaderResourceBinding::sampledTexture(0, QRhiShaderResourceBinding::FragmentStage,
                                                                           m_hudDummy.get(), m_textSampler.get())});
    m_hudLayoutSrb->create();
    for (auto& [id, h] : m_huds)
        h.dirty = true;   // their bindings name the sampler just made
    for (auto& [id, g] : m_images)
        g.dirty = true;
    // Pictures in the model: behind what's in front of them, drawn over what they lie on.
    QRhiVertexInputLayout imageLayout;
    imageLayout.setBindings({{8 * sizeof(float)}});
    imageLayout.setAttributes({{0, 0, QRhiVertexInputAttribute::Float3, 0},
                               {0, 1, QRhiVertexInputAttribute::Float2, 3 * sizeof(float)},
                               {0, 2, QRhiVertexInputAttribute::Float3, 5 * sizeof(float)}});
    m_imageLayoutSrb.reset(m_rhi->newShaderResourceBindings());
    m_imageLayoutSrb->setBindings({QRhiShaderResourceBinding::sampledTexture(0, QRhiShaderResourceBinding::FragmentStage, m_hudDummy.get(), m_textSampler.get()),
                                  QRhiShaderResourceBinding::uniformBuffer(1, QRhiShaderResourceBinding::VertexStage, m_ubuf.get())});
    m_imageLayoutSrb->create();
    m_imagePipeline.reset(m_rhi->newGraphicsPipeline());
    m_imagePipeline->setShaderStages({{QRhiShaderStage::Vertex, loadShader(":/shaders/image.vert.qsb")},
                                      {QRhiShaderStage::Fragment, loadShader(":/shaders/image.frag.qsb")}});
    m_imagePipeline->setVertexInputLayout(imageLayout);
    m_imagePipeline->setTargetBlends({blend});
    m_imagePipeline->setDepthTest(true);
    m_imagePipeline->setDepthWrite(false);
    m_imagePipeline->setDepthOp(QRhiGraphicsPipeline::LessOrEqual);
    m_imagePipeline->setSampleCount(samples);
    m_imagePipeline->setShaderResourceBindings(m_imageLayoutSrb.get());
    m_imagePipeline->setRenderPassDescriptor(rp);
    m_imagePipeline->create();
    m_hudPipeline.reset(m_rhi->newGraphicsPipeline());
    m_hudPipeline->setShaderStages({{QRhiShaderStage::Vertex, loadShader(":/shaders/text.vert.qsb")},
                                    {QRhiShaderStage::Fragment, loadShader(":/shaders/hud.frag.qsb")}});
    m_hudPipeline->setVertexInputLayout(textLayout);
    m_hudPipeline->setTargetBlends({blend});
    m_hudPipeline->setDepthTest(false);
    m_hudPipeline->setDepthWrite(false);
    m_hudPipeline->setSampleCount(samples);
    m_hudPipeline->setShaderResourceBindings(m_hudLayoutSrb.get());
    m_hudPipeline->setRenderPassDescriptor(rp);
    m_hudPipeline->create();
}

ViewWindow::GpuMesh* ViewWindow::gpuMesh(const std::shared_ptr<const MeshData>& mesh, QRhiResourceUpdateBatch* rub)
{
    auto it = m_meshes.find(mesh.get());
    if (it != m_meshes.end())
        return &it->second;

    GpuMesh g;
    g.mesh = mesh;
    const MeshData& m = *mesh;
    const quint32 vbytes = quint32(m.vertices.size() * sizeof(MeshData::Vertex));
    g.vbuf.reset(m_rhi->newBuffer(QRhiBuffer::Immutable, QRhiBuffer::VertexBuffer, vbytes));
    g.vbuf->create();
    rub->uploadStaticBuffer(g.vbuf.get(), m.vertices.data());
    g.ibuf.reset(m_rhi->newBuffer(QRhiBuffer::Immutable, QRhiBuffer::IndexBuffer, quint32(m.indices.size() * 4)));
    g.ibuf->create();
    rub->uploadStaticBuffer(g.ibuf.get(), m.indices.data());
    g.indexCount = quint32(m.indices.size());

    // Edges: each segment becomes a quad (4 vertices, 6 indices) expanded on the GPU.
    const size_t segs = m.edgeSegmentCount();
    if (segs) {
        std::vector<EdgeVertex> ev(segs * 4);
        std::vector<uint32_t> ei(segs * 6);
        const float corners[4][2] = {{0, -1}, {0, 1}, {1, -1}, {1, 1}};
        for (size_t s = 0; s < segs; ++s) {
            const float* p = &m.edgeLines[s * 6];
            for (int c = 0; c < 4; ++c) {
                EdgeVertex& v = ev[s * 4 + size_t(c)];
                std::memcpy(v.p0, p, 3 * sizeof(float));
                std::memcpy(v.p1, p + 3, 3 * sizeof(float));
                v.corner[0] = corners[c][0];
                v.corner[1] = corners[c][1];
            }
            const uint32_t b = uint32_t(s * 4);
            const uint32_t idx[6] = {b, b + 1, b + 2, b + 2, b + 1, b + 3};
            std::memcpy(&ei[s * 6], idx, sizeof(idx));
        }
        g.edgeVbuf.reset(m_rhi->newBuffer(QRhiBuffer::Immutable, QRhiBuffer::VertexBuffer,
                                          quint32(ev.size() * sizeof(EdgeVertex))));
        g.edgeVbuf->create();
        rub->uploadStaticBuffer(g.edgeVbuf.get(), ev.data());
        g.edgeIbuf.reset(m_rhi->newBuffer(QRhiBuffer::Immutable, QRhiBuffer::IndexBuffer, quint32(ei.size() * 4)));
        g.edgeIbuf->create();
        rub->uploadStaticBuffer(g.edgeIbuf.get(), ei.data());
        g.edgeIndexCount = quint32(ei.size());
    }
    if (m.silhouetteCount()) {
        g.silCount = quint32(m.silhouetteCount());
        if (m_silClusters) {
            // Three RGBA32F texels a candidate, 4096 a row (the shader's addressing).
            constexpr quint32 kRow = 4096;
            const quint32 texels = g.silCount * 3;
            const quint32 rows = (texels + kRow - 1) / kRow;
            std::vector<float> data(size_t(rows) * kRow * 4, 0.f);
            std::memcpy(data.data(), m.silhouettes.data(), m.silhouettes.size() * sizeof(float));
            g.silTex.reset(m_rhi->newTexture(QRhiTexture::RGBA32F, QSize(int(kRow), int(rows))));
            g.silTex->create();
            QRhiTextureSubresourceUploadDescription sub(data.data(), quint32(data.size() * sizeof(float)));
            rub->uploadTexture(g.silTex.get(), QRhiTextureUploadDescription({0, 0, sub}));
        } else {
            g.silBuf.reset(m_rhi->newBuffer(QRhiBuffer::Immutable, QRhiBuffer::VertexBuffer,
                                            quint32(m.silhouettes.size() * sizeof(float))));
            g.silBuf->create();
            rub->uploadStaticBuffer(g.silBuf.get(), m.silhouettes.data());
        }
    }
    return &m_meshes.emplace(mesh.get(), std::move(g)).first->second;
}

// ---- Batches ---------------------------------------------------------------------------

void ViewWindow::regroupBatches()
{
    const auto& objects = m_scene.objects();
    m_batchList = m_scene.listVersion();
    m_batchContent = m_scene.contentVersion();
    // What's on the GPU already is kept for a batch made of the very same meshes, colours and placement.
    std::unordered_multimap<size_t, std::unique_ptr<Batch>> kept;
    for (auto& b : m_batches)
        if (b && b->uploaded) {
            const size_t sig = b->signature;
            kept.emplace(sig, std::move(b));
        }
    m_batches.clear();
    // (Up to 256 bodies or a million vertices a batch: one body's change sends that much again, and a batch is culled whole.)
    constexpr size_t kMaxMembers = 256, kMaxVertices = size_t(1) << 20;
    // (The meshes the objects came with: a close-up's finer one is drawn on its own, its batch kept as it was sent.)
    const auto base = [this](uint32_t i) -> const std::shared_ptr<const MeshData>& { return m_scene.baseMesh(i); };
    const auto eligible = [&](uint32_t i) {
        const SceneObject& o = objects[i];
        const auto& m = base(i);
        return o.visible && m && !m->empty() && o.opacity >= 0.999f && o.overlay == SceneOverlay::None && o.shownBy.empty();
    };
    const auto mix = [](size_t h, size_t v) { return h ^ (v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2)); };
    // A mesh placed many times (a screw) stays instanced (a draw for all its copies); one placed once or twice is batched.
    std::unordered_map<const MeshData*, int> uses;
    for (uint32_t i = 0; i < uint32_t(objects.size()); ++i)
        if (eligible(i))
            ++uses[base(i).get()];
    std::vector<uint32_t> group;
    const auto close = [&] {
        if (group.size() >= 2) {
            auto b = std::make_unique<Batch>();
            b->members = group;
            b->transform = objects[group[0]].transform;
            size_t sig = 0;
            // Buffers contain local coordinates; placement changes only the instance, never their contents.
            for (uint32_t m : group) {
                const SceneObject& o = objects[m];
                b->meshes.push_back(base(m));
                sig = mix(sig, std::hash<const void*>{}(base(m).get()));
                sig = mix(sig, o.color.rgba());
                for (const auto& [face, color] : o.faceColors)
                    sig = mix(mix(sig, face), color.rgba());
                b->box.add(m_scene.worldBox(m));
            }
            b->signature = sig;
            auto [lo, hi] = kept.equal_range(sig);
            for (auto it = lo; it != hi; ++it)
                if (it->second->meshes == b->meshes) {
                    std::unique_ptr<Batch> same = std::move(it->second);
                    kept.erase(it);
                    same->members = group;
                    same->box = b->box;
                    same->transform = b->transform;
                    b = std::move(same);
                    break;
                }
            m_batches.push_back(std::move(b));
        }
        group.clear();
    };
    // Bodies placed alike, in scene order (an occurrence's bodies, wherever they come in the list: a part placed twice lists
    // each body's copies together), up to the limits a batch.
    struct Open {
        std::vector<uint32_t> members;
        size_t vertices = 0;
    };
    std::map<std::array<uint32_t, 16>, size_t> openFor;   // placement -> its group in `open`
    std::vector<Open> open;
    for (uint32_t i = 0; i < uint32_t(objects.size()); ++i) {
        const SceneObject& o = objects[i];
        if (!eligible(i) || uses[base(i).get()] > 2)
            continue;
        const size_t nv = base(i)->vertices.size();
        std::array<uint32_t, 16> bits;
        std::memcpy(bits.data(), o.transform.constData(), sizeof(bits));
        auto [at, fresh] = openFor.emplace(bits, open.size());
        if (fresh)
            open.emplace_back();
        Open& g = open[at->second];
        if (!g.members.empty() && (g.members.size() >= kMaxMembers || g.vertices + nv > kMaxVertices)) {
            group = std::move(g.members);
            close();
            g = Open();
        }
        g.members.push_back(i);
        g.vertices += nv;
    }
    for (Open& g : open) {
        group = std::move(g.members);
        close();
    }
}

void ViewWindow::uploadBatch(Batch& b, QRhiResourceUpdateBatch* rub)
{
    const auto& objects = m_scene.objects();
    size_t nv = 0, ni = 0, segs = 0, ns = 0;
    for (const auto& m : b.meshes) {
        nv += m->vertices.size();
        ni += m->indices.size();
        segs += m->edgeSegmentCount();
        ns += m->silhouetteCount();
    }
    std::vector<BatchVertex> verts;
    std::vector<uint32_t> idx, ei;
    std::vector<EdgeVertex> ev;
    std::vector<float> sil;
    verts.reserve(nv);
    idx.reserve(ni);
    ev.reserve(segs * 4);
    ei.reserve(segs * 6);
    sil.reserve(ns * 12);
    b.silFirst.assign(b.members.size(), 0);
    b.faceFirst.assign(b.members.size() + 1, 0);
    b.edgeFirst.assign(b.members.size() + 1, 0);
    const float corners[4][2] = {{0, -1}, {0, 1}, {1, -1}, {1, 1}};
    for (size_t k = 0; k < b.members.size(); ++k) {
        const MeshData& m = *b.meshes[k];
        const SceneObject& o = objects[b.members[k]];
        const uint32_t base = uint32_t(verts.size());
        b.faceFirst[k] = uint32_t(idx.size());
        b.edgeFirst[k] = uint32_t(ei.size());
        const uint8_t body[4] = {uint8_t(o.color.red()), uint8_t(o.color.green()), uint8_t(o.color.blue()), 255};
        for (const MeshData::Vertex& v : m.vertices)
            verts.push_back({{v.px, v.py, v.pz}, {v.nx, v.ny, v.nz}, {body[0], body[1], body[2], body[3]}});
        for (const auto& [face, color] : o.faceColors) {   // (a face in a colour of its own: its vertices)
            if (face >= m.faces.size())
                continue;
            const auto& f = m.faces[face];
            for (uint32_t j = f.firstIndex; j < f.firstIndex + f.indexCount && j < m.indices.size(); ++j) {
                BatchVertex& v = verts[base + m.indices[j]];
                v.c[0] = uint8_t(color.red());
                v.c[1] = uint8_t(color.green());
                v.c[2] = uint8_t(color.blue());
            }
        }
        for (uint32_t i : m.indices)
            idx.push_back(base + i);
        const size_t n = m.edgeSegmentCount();
        for (size_t s = 0; s < n; ++s) {
            const float* p = &m.edgeLines[s * 6];
            const uint32_t eb = uint32_t(ev.size());
            for (int c = 0; c < 4; ++c) {
                EdgeVertex v;
                std::memcpy(v.p0, p, 3 * sizeof(float));
                std::memcpy(v.p1, p + 3, 3 * sizeof(float));
                v.corner[0] = corners[c][0];
                v.corner[1] = corners[c][1];
                ev.push_back(v);
            }
            for (uint32_t q : {eb, eb + 1, eb + 2, eb + 2, eb + 1, eb + 3})
                ei.push_back(q);
        }
        b.silFirst[k] = uint32_t(sil.size() / 12);
        sil.insert(sil.end(), m.silhouettes.begin(), m.silhouettes.end());
    }
    b.faceFirst[b.members.size()] = uint32_t(idx.size());
    b.edgeFirst[b.members.size()] = uint32_t(ei.size());
    b.bytes = verts.size() * sizeof(BatchVertex) + idx.size() * 4 + ev.size() * sizeof(EdgeVertex) + ei.size() * 4 + sil.size() * 4;
    b.vbuf.reset(m_rhi->newBuffer(QRhiBuffer::Immutable, QRhiBuffer::VertexBuffer, quint32(verts.size() * sizeof(BatchVertex))));
    b.vbuf->create();
    rub->uploadStaticBuffer(b.vbuf.get(), verts.data());
    b.ibuf.reset(m_rhi->newBuffer(QRhiBuffer::Immutable, QRhiBuffer::IndexBuffer, quint32(idx.size() * 4)));
    b.ibuf->create();
    rub->uploadStaticBuffer(b.ibuf.get(), idx.data());
    b.indexCount = quint32(idx.size());
    b.edgeIndexCount = 0;
    b.edgeVbuf.reset();
    b.edgeIbuf.reset();
    if (!ev.empty()) {
        b.edgeVbuf.reset(m_rhi->newBuffer(QRhiBuffer::Immutable, QRhiBuffer::VertexBuffer, quint32(ev.size() * sizeof(EdgeVertex))));
        b.edgeVbuf->create();
        rub->uploadStaticBuffer(b.edgeVbuf.get(), ev.data());
        b.edgeIbuf.reset(m_rhi->newBuffer(QRhiBuffer::Immutable, QRhiBuffer::IndexBuffer, quint32(ei.size() * 4)));
        b.edgeIbuf->create();
        rub->uploadStaticBuffer(b.edgeIbuf.get(), ei.data());
        b.edgeIndexCount = quint32(ei.size());
    }
    b.silCount = quint32(sil.size() / 12);
    b.silTex.reset();
    b.silBuf.reset();
    b.silSrb.reset();
    if (b.silCount) {
        if (m_silClusters) {
            constexpr quint32 kRow = 4096;   // (three RGBA32F texels a candidate, 4096 a row: the shader's addressing)
            const quint32 texels = b.silCount * 3;
            const quint32 rows = (texels + kRow - 1) / kRow;
            sil.resize(size_t(rows) * kRow * 4, 0.f);
            b.silTex.reset(m_rhi->newTexture(QRhiTexture::RGBA32F, QSize(int(kRow), int(rows))));
            b.silTex->create();
            QRhiTextureSubresourceUploadDescription sub(sil.data(), quint32(sil.size() * sizeof(float)));
            rub->uploadTexture(b.silTex.get(), QRhiTextureUploadDescription({0, 0, sub}));
        } else {
            b.silBuf.reset(m_rhi->newBuffer(QRhiBuffer::Immutable, QRhiBuffer::VertexBuffer, quint32(sil.size() * sizeof(float))));
            b.silBuf->create();
            rub->uploadStaticBuffer(b.silBuf.get(), sil.data());
        }
    }
    b.uploaded = true;
    ++m_stats.batchUploads;
    m_stats.batchUploadBytes += b.bytes;
}

// ---- Frame -----------------------------------------------------------------------------

void ViewWindow::renderFrame()
{
    m_frameRequested = false; // requests made during this frame (streaming/animation) remain pending
    // Timed: a frame that holds the main thread long is logged (beside the stall watchdog's line), the slowest kept.
    QElapsedTimer took;
    took.start();
    drawFrame();
    const double ms = double(took.nsecsElapsed()) / 1e6;
    m_slowestFrameMs = std::max(m_slowestFrameMs, ms);
    if (ms > 250)
        spdlog::warn("view: a frame took {:.0f} ms ({} objects)", ms, m_scene.objects().size());
}

void ViewWindow::drawFrame()
{
    if (!frameReady() || !isExposed())
        return;
    if (m_offscreen ? m_grabSize != frameSize() : m_sc->currentPixelSize() != frameSize())
        resizeSwapChain();
    if (!frameReady())
        return;
    ++m_framesRendered;
    const qint64 frameStart = m_clock.nsecsElapsed();
    QRhiCommandBuffer* cb = nullptr;
    QRhi::FrameOpResult fr = m_offscreen ? m_rhi->beginOffscreenFrame(&cb) : m_rhi->beginFrame(m_sc.get());
    if (!m_offscreen && fr == QRhi::FrameOpSwapChainOutOfDate) {
        resizeSwapChain();
        if (!m_hasSwapChain)
            return;
        fr = m_rhi->beginFrame(m_sc.get());
    }
    if (fr == QRhi::FrameOpDeviceLost || (fr != QRhi::FrameOpSuccess && m_rhi->isDeviceLost())) {
        // A driver reset (TDR): nothing drawn by this device again. Start it over (the view had stayed white for good).
        restartGraphics("the device was lost");
        return;
    }
    if (fr != QRhi::FrameOpSuccess) {
        requestFrame();
        return;
    }

    if (!m_offscreen)
        cb = m_sc->currentFrameCommandBuffer();
    QRhiRenderTarget* rt = m_offscreen ? m_grabRt.get() : m_sc->currentFrameRenderTarget();
    const qint64 cpuStart = m_clock.nsecsElapsed();
    const QSize px = rt->pixelSize();
    if (m_animate)
        m_animate(m_scene, double(m_animClock.nsecsElapsed()) / 1e9);
    if (m_benchRemaining > 0)
        m_camera.orbit(QPointF(2.0, 0.0));
    recordFrame(cb, rt, nullptr);
    const qint64 recorded = m_clock.nsecsElapsed();
    if ((m_offscreen ? m_rhi->endOffscreenFrame() : m_rhi->endFrame(m_sc.get())) == QRhi::FrameOpDeviceLost) {
        restartGraphics("the device was lost presenting");
        return;
    }

    // Stats and timing
    const qint64 now = m_clock.nsecsElapsed();
    const double cpuMs = double(now - cpuStart) / 1e6;
    double frameMs = 0;
    if (m_lastFrameNs) {
        frameMs = double(now - m_lastFrameNs) / 1e6;
        m_frameMsSmoothed = m_frameMsSmoothed == 0 ? frameMs : 0.9 * m_frameMsSmoothed + 0.1 * frameMs;
    }
    m_lastFrameNs = now;
    static const bool timing = qEnvironmentVariableIntValue("CLEANCAD_TIMING") != 0;
    if (timing && now - frameStart > 12000000)
        spdlog::info("TIMING frame: {:.1f} ms total (begin {:.1f}, record {:.1f}, submit/wait {:.1f}; {} triangles, {} draws)",
                     double(now - frameStart) / 1e6, double(cpuStart - frameStart) / 1e6,
                     double(recorded - cpuStart) / 1e6, double(now - recorded) / 1e6, m_stats.triangles, m_stats.drawCalls);
    m_stats.cpuMs = cpuMs;
    m_stats.frameMs = m_frameMsSmoothed;
    emit statsChanged(m_stats);

    if (!m_firstFrameDone) {
        m_firstFrameDone = true;
        spdlog::info("viewport: first frame {}x{} after {:.0f} ms", px.width(), px.height(), double(now) / 1e6);
        emit firstFrameRendered();
    }

    if (m_benchRemaining > 0) {
        // Skip the first frame's interval (it includes setup).
        if (m_benchRemaining < m_benchTotal) {
            m_benchSumMs += frameMs;
            m_benchWorstMs = std::max(m_benchWorstMs, frameMs);
        }
        m_benchCpuSumMs += cpuMs;
        if (--m_benchRemaining == 0) {
            const int n = std::max(1, m_benchTotal - 1);
            emit benchmarkFinished(m_benchSumMs / n, m_benchWorstMs, m_benchCpuSumMs / m_benchTotal);
        }
    }
    if (m_benchRemaining > 0 || m_animate || m_flying)
        requestFrame();   // next frame, paced by the swap chain
}

// Records one frame of the scene into `rt` (the swap chain's or an offscreen target).
void ViewWindow::recordFrame(QRhiCommandBuffer* cb, QRhiRenderTarget* rt, QRhiResourceUpdateBatch* afterPass,
                             const CaptureOptions* capture)
{
    // Capture overrides are frame-local: no theme changes, document edits or UI flicker.
    const bool solidBackground = capture && capture->background.isValid();
    const QColor bgTop = solidBackground ? capture->background : m_bgTop;
    const QColor bgBottom = solidBackground ? capture->background : m_bgBottom;
    const GridSpec noGrid{};
    const bool includeGrid = !capture || capture->includeGrid;
    const auto& sketchGrid = includeGrid ? m_grids[0] : noGrid;
    const auto& groundGrid = includeGrid ? m_grids[1] : noGrid;
    std::pair<double, double> captureSpacing[2];
    auto* gridDrawn = capture ? captureSpacing : m_gridDrawn;
    const QSize px = rt->pixelSize();
    const float dpr = float(devicePixelRatio());
    if (m_flying) {
        const float t = std::min(1.f, float(m_flyClock.nsecsElapsed()) / 1e6f / float(m_flyMs));
        // Eased in and out (cubic): leaves gently, sweeps, settles.
        const float s = t < 0.5f ? 4.f * t * t * t : 1.f - std::pow(-2.f * t + 2.f, 3.f) / 2.f;
        const QSize vp = m_camera.viewport();
        m_camera = t >= 1.f ? m_flyGoal : Camera::blend(m_flyStart, m_flyGoal, s, m_flyShortestOrientation);
        m_camera.setViewport(vp);
        if (t >= 1.f)
            m_flying = false;
    }
    m_camera.setViewport(px);
    if (m_fitPending && !m_scene.bounds().empty()) {
        m_fitPending = false;
        const auto b = m_scene.bounds();
        m_camera.fit({b.lo.x, b.lo.y, b.lo.z}, {b.hi.x, b.hi.y, b.hi.z});
    }

    const bool onScreen = (m_offscreen || rt != m_grabRt.get()) && (!capture || capture->includeHud);
    {
        const QMatrix4x4 v = m_camera.view();
        const float pixel = m_camera.worldPerPixel().first + m_camera.worldPerPixel().second;
        const bool ortho = m_camera.projection() == Camera::Projection::Orthographic;
        if (v != m_lastView || px != m_lastViewport || pixel != m_lastPixel || ortho != m_lastOrtho) {
            m_lastView = v;
            m_lastViewport = px;
            m_lastPixel = pixel;
            m_lastOrtho = ortho;
            emit cameraChanged();
        }
    }
    if (onScreen && m_beforeFrame)
        m_beforeFrame();

    QRhiResourceUpdateBatch* rub = m_rhi->nextResourceUpdateBatch();
    float radius = sceneRadius();
    // The ground grid reaches past the model: in an orthographic view the depth range takes it in (its precision is even);
    // in perspective it fades out before the planes instead (gridPieces).
    if (groundGrid.on && m_camera.projection() == Camera::Projection::Orthographic)
        radius = std::max(radius, m_camera.worldPerPixel().first * float(std::hypot(px.width(), px.height())) * 0.5f * 2.2f * 4.f);
    const QMatrix4x4 proj = m_camera.projectionMatrix(radius);
    const QMatrix4x4 view = m_camera.view();
    const auto planes = frustumPlanes(proj * view);

    const auto& objects = m_scene.objects();
    // Batches (regroupBatches): sent to the GPU a budget a frame (opening, the model streams in); those whose members are as
    // they were made (placed alike, opaque, shown, not selected or hovered as bodies) drawn whole, the rest object by object.
    const bool drawFaces = m_visualStyle != VisualStyle::Wireframe;
    const bool drawEdges = m_drawEdges && m_visualStyle != VisualStyle::Shaded;
    const bool hiddenEdges = drawEdges && m_visualStyle == VisualStyle::HiddenEdges;
    std::vector<char> batched(objects.size(), 0);   // 1: drawn by its batch; 2: its batch not sent yet (streaming in)
    struct BatchUse {
        Batch* batch;
        // Member ranges [first, end): drawn plainly, drawn tinted, and both (their edges and silhouettes).
        std::vector<std::pair<uint32_t, uint32_t>> runs, tinted, edgeRuns;
        uint32_t drawn = 0;   // members in them
    };
    std::vector<BatchUse> batchUses;
    size_t batchedObjects = 0, streaming = 0, ownDraws = 0;
    if (m_batching) {
        if (m_scene.listVersion() != m_batchList || m_scene.contentVersion() != m_batchContent)
            regroupBatches();
        std::unordered_set<std::string> selectedBodies;
        for (const auto& s : m_scene.selection)
            if (s.kind == PickKind::Body)
                selectedBodies.insert(s.object);
        const std::string* hoveredBody =
            m_scene.hover && m_scene.hover->kind == PickKind::Body ? &m_scene.hover->object : nullptr;
        // Bytes sent a frame (at least one batch): a frame stays well under 250 ms. (CLEANCAD_TEST_BATCH_BUDGET: that many
        // bytes instead, so a test's small model streams as a big one does.)
        bool budgetSet = false;
        const int budgetEnv = qEnvironmentVariableIntValue("CLEANCAD_TEST_BATCH_BUDGET", &budgetSet);
        size_t budget = budgetSet && budgetEnv > 0 ? size_t(budgetEnv) : size_t(16) << 20;
        // Members as they were sent are drawn by the batch, in runs (selected ones tinted); the rest (moved, hovered as
        // bodies, see-through, hidden, a close-up's finer mesh) on their own, as unbatched objects are.
        const auto asSent = [&](const Batch& b, uint32_t k) {
            const SceneObject& o = objects[b.members[k]];
            return o.visible && o.mesh == b.meshes[k] && o.opacity >= 0.999f && o.overlay == SceneOverlay::None && o.transform == b.transform &&
                   !(hoveredBody && *hoveredBody == o.id);
        };
        const auto extend = [](std::vector<std::pair<uint32_t, uint32_t>>& runs, uint32_t k) {
            if (!runs.empty() && runs.back().second == k)
                ++runs.back().second;
            else
                runs.push_back({k, k + 1});
        };
        for (auto& bp : m_batches) {
            Batch& b = *bp;
            // Every body in a rigid occurrence gets the same new placement when a joint is driven. Keep drawing the
            // existing local-coordinate buffers as a batch, instead of falling back to thousands of individual draws.
            if (!b.members.empty()) {
                const auto& placed = objects[b.members.front()].transform;
                if (placed != b.transform && std::all_of(b.members.begin(), b.members.end(),
                        [&](uint32_t i) { return objects[i].transform == placed; })) {
                    b.transform = placed;
                    b.box = {};
                    for (uint32_t i : b.members) b.box.add(m_scene.worldBox(i));
                    ++m_stats.batchMoves;
                }
            }
            if (!b.uploaded) {
                if (budget == 0) {
                    // Not sent yet: its members wait for it, but those drawn on their own anyway (not as it has them) or
                    // already on the GPU by themselves are drawn so meanwhile.
                    for (uint32_t k = 0; k < uint32_t(b.members.size()); ++k)
                        if (asSent(b, k) && !m_meshes.count(b.meshes[k].get())) {
                            batched[b.members[k]] = 2;
                            ++streaming;
                        }
                    continue;
                }
                uploadBatch(b, rub);
                budget = b.bytes >= budget ? 0 : budget - b.bytes;
            }
            BatchUse use{&b, {}, {}, {}, 0};
            for (uint32_t k = 0; k < uint32_t(b.members.size()); ++k) {
                if (!asSent(b, k)) {
                    ownDraws += objects[b.members[k]].visible;
                    continue;
                }
                batched[b.members[k]] = 1;
                if (!boxVisible(planes, m_scene.worldBox(b.members[k]))) continue;
                extend(selectedBodies.count(objects[b.members[k]].id) ? use.tinted : use.runs, k);
                extend(use.edgeRuns, k);
                ++use.drawn;
            }
            if (use.drawn && boxVisible(planes, b.box)) {
                batchedObjects += use.drawn;
                batchUses.push_back(std::move(use));
            }
        }
        if (streaming) {
            ++m_stats.streamingFrames;
            requestFrame();   // (the rest next frame)
        }
    }
    // Visible objects, grouped by mesh so each group is one instanced draw, and drawn front to
    // back (groups by their nearest instance, instances within a group by depth) so the GPU's
    // early depth test skips most hidden pixels.
    const QVector3D eye = m_camera.eye(), fwd = m_camera.forward();
    struct Item {
        const MeshData* mesh;
        float depth;
        uint32_t index;
    };
    std::vector<Item> items, transparent, onTop;
    items.reserve(objects.size());
    std::unordered_map<const MeshData*, float> groupDepth;
    for (size_t i = 0; i < objects.size(); ++i) {
        const SceneObject& o = objects[i];
        const auto& wb = m_scene.worldBox(i);
        if (batched[i] || !o.visible || !o.mesh || o.mesh->empty() || !boxVisible(planes, wb))
            continue;
        const QVector3D c(0.5f * (wb.lo.x + wb.hi.x), 0.5f * (wb.lo.y + wb.hi.y), 0.5f * (wb.lo.z + wb.hi.z));
        const float depth = QVector3D::dotProduct(c - eye, fwd);
        if (o.overlay != SceneOverlay::None) {
            onTop.push_back({o.mesh.get(), depth, uint32_t(i)});
            continue;
        }
        if (o.opacity < 0.999f) {
            transparent.push_back({o.mesh.get(), depth, uint32_t(i)});
            continue;
        }
        items.push_back({o.mesh.get(), depth, uint32_t(i)});
        auto [it, fresh] = groupDepth.emplace(o.mesh.get(), depth);
        if (!fresh)
            it->second = std::min(it->second, depth);
    }
    std::sort(items.begin(), items.end(), [&](const Item& a, const Item& b) {
        if (a.mesh != b.mesh) {
            const float da = groupDepth[a.mesh], db = groupDepth[b.mesh];
            return da != db ? da < db : a.mesh < b.mesh;
        }
        return a.depth < b.depth;
    });

    std::unordered_set<std::string> bodySelected, bodyHovered;
    for (const auto& s : m_scene.selection)
        if (s.kind == PickKind::Body)
            bodySelected.insert(s.object);
    if (m_scene.hover && m_scene.hover->kind == PickKind::Body)
        bodyHovered.insert(m_scene.hover->object);
    // A body's colour as drawn: selected, the selection's body colour; hovered, its own lightened (SolidCraft's: hover
    // never reads as selected).
    const int lift = m_style.hoverLift;
    auto lifted = [lift](float out[4], const QColor& base) {
        // Let the framebuffer clamp after lighting. Clipping the lightest channels here
        // makes a cream face hover grey and loses most of the highlight on shaded sides.
        out[0] = float(base.red() + lift) / 255.f;
        out[1] = float(base.green() + lift) / 255.f;
        out[2] = float(base.blue() + lift) / 255.f;
        out[3] = 1.f;
    };
    const float bodySel[4] = {float(m_style.bodySelected.redF()), float(m_style.bodySelected.greenF()), float(m_style.bodySelected.blueF()), 1.f};
    auto bodyColour = [&](float out[4], const SceneObject& o) {
        if (bodySelected.count(o.id))
            mix(out, o.color, bodySel, 0.85f);
        else if (bodyHovered.count(o.id))
            lifted(out, o.color);
        else
            mix(out, o.color, bodySel, 0.f);
    };

    struct Draw {
        GpuMesh* mesh;
        uint32_t firstInstance, instanceCount, firstIndex, indexCount;
        bool outline = false;
    };
    std::vector<Instance> instances;
    instances.reserve(items.size() * 2 + 16);
    std::vector<Draw> faceDraws, edgeDraws, faceHighlights, edgeHighlights;
    size_t triangles = 0;

    for (size_t a = 0; a < items.size();) {
        size_t b = a;
        while (b < items.size() && items[b].mesh == items[a].mesh)
            ++b;
        GpuMesh* g = gpuMesh(objects[items[a].index].mesh, rub);
        const uint32_t first = uint32_t(instances.size());
        for (size_t k = a; k < b; ++k) {
            const SceneObject& o = objects[items[k].index];
            float c[4];
            bodyColour(c, o);
            instances.push_back(makeInstance(o.transform, c, 0.f));
            if (m_analysis.mode)
                instances.back().params[1] = 1.f;   // (highlights over it stay highlights)
        }
        faceDraws.push_back({g, first, uint32_t(b - a), 0, g->indexCount});
        triangles += size_t(g->indexCount / 3) * (b - a);
        if (g->edgeIndexCount) {
            const uint32_t efirst = uint32_t(instances.size());
            for (size_t k = a; k < b; ++k)
                instances.push_back(makeInstance(objects[items[k].index].transform, kEdge, kEdgeWidth * dpr));
            edgeDraws.push_back({g, efirst, uint32_t(b - a), 0, g->edgeIndexCount});
        }
        a = b;
    }

    // The batches drawn whole, front to back: an instance for their faces (the vertices carry the colours), one for their edges.
    struct BatchDraw {
        Batch* batch;
        const BatchUse* use;
        uint32_t faceInstance, edgeInstance, tintInstance = 0, hiddenInstance = 0;
        // (first, count) index runs: its plain members' faces, its selected members' faces (tinted), all their edges
        std::vector<std::pair<uint32_t, uint32_t>> faces, tinted, edges;
    };
    std::vector<BatchDraw> batchFaceDraws;
    {
        std::vector<std::pair<float, const BatchUse*>> byDepth;
        for (const BatchUse& u : batchUses) {
            const auto c = u.batch->box.centre();
            byDepth.push_back({QVector3D::dotProduct(QVector3D(c.x, c.y, c.z) - eye, fwd), &u});
        }
        std::sort(byDepth.begin(), byDepth.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        const float white[4] = {1.f, 1.f, 1.f, 1.f};
        for (const auto& [depth, u] : byDepth) {
            Batch* b = u->batch;
            BatchDraw d{b, u, uint32_t(instances.size()), 0};
            instances.push_back(makeInstance(b->transform, white, 0.f));
            if (m_analysis.mode)
                instances.back().params[1] = 1.f;
            d.edgeInstance = uint32_t(instances.size());
            instances.push_back(makeInstance(b->transform, kEdge, kEdgeWidth * dpr));
            if (hiddenEdges) {
                d.hiddenInstance = uint32_t(instances.size());
                const float faint[4] = {kEdge[0], kEdge[1], kEdge[2], 0.35f};
                instances.push_back(makeInstance(b->transform, faint, kEdgeWidth * dpr));
            }
            // Member runs as index runs.
            const auto indexRuns = [](const std::vector<uint32_t>& first, const std::vector<std::pair<uint32_t, uint32_t>>& runs,
                                      std::vector<std::pair<uint32_t, uint32_t>>& to) {
                for (const auto& [r0, r1] : runs)
                    if (first[r1] > first[r0])
                        to.push_back({first[r0], first[r1] - first[r0]});
            };
            indexRuns(b->faceFirst, u->runs, d.faces);
            indexRuns(b->faceFirst, u->tinted, d.tinted);
            indexRuns(b->edgeFirst, u->edgeRuns, d.edges);
            if (!d.tinted.empty()) {   // (batch.vert: the vertices' colours mixed 85 % towards the selection's, as bodyColour)
                d.tintInstance = uint32_t(instances.size());
                instances.push_back(makeInstance(b->transform, bodySel, 0.f));
                instances.back().params[2] = 0.85f;
                if (m_analysis.mode)
                    instances.back().params[1] = 1.f;
            }
            for (const auto& runs : {&d.faces, &d.tinted})
                for (const auto& [first, count] : *runs)
                    triangles += count / 3;
            batchFaceDraws.push_back(std::move(d));
        }
    }

    // See-through objects, back to front, one draw each (their faces, then their edges).
    std::vector<Draw> transparentDraws, transparentEdgeDraws, onTopDraws, onTopEdgeDraws;
    std::vector<Draw> previewHiddenDraws, previewHiddenEdgeDraws;
    std::sort(onTop.begin(), onTop.end(), [](const Item& a, const Item& b) { return a.depth > b.depth; });
    for (const Item& it : onTop) {
        const SceneObject& o = objects[it.index];
        GpuMesh* g = gpuMesh(o.mesh, rub);
        const bool cut = o.overlay == SceneOverlay::Cut;
        const QColor& fill = cut ? m_style.previewCut : o.color;
        const QColor& edge = cut ? m_style.previewCutEdge : o.color;
        float c[4];
        mix(c, fill, kSelectFace, 0.f);
        c[3] = cut ? float(fill.alphaF()) : std::clamp(o.opacity, 0.f, 1.f);
        onTopDraws.push_back({g, uint32_t(instances.size()), 1, 0, g->indexCount});
        instances.push_back(makeInstance(o.transform, c, 0.f));
        if (cut)
            instances.back().params[1] = -2.f;   // translucent tool lighting
        triangles += g->indexCount / 3;
        if (g->edgeIndexCount) {
            float e[4];
            mix(e, edge, kSelectFace, 0.f);
            e[3] = cut ? float(edge.alphaF()) : std::min(1.f, c[3] + 0.45f);
            onTopEdgeDraws.push_back({g, uint32_t(instances.size()), 1, 0, g->edgeIndexCount});
            instances.push_back(makeInstance(o.transform, e, (cut ? 1.6f : kEdgeWidth) * dpr));
            instances.back().params[1] = 4e-4f;   // over its own faces (pulled to the eye too)
        }
        if (cut) {
            c[3] = 0.22f;
            previewHiddenDraws.push_back({g, uint32_t(instances.size()), 1, 0, g->indexCount});
            instances.push_back(makeInstance(o.transform, c, 0.f));
            instances.back().params[1] = -1.f;   // flat colour in the shared mesh shader
            if (g->edgeIndexCount) {
                c[3] = 0.64f;
                previewHiddenEdgeDraws.push_back({g, uint32_t(instances.size()), 1, 0, g->edgeIndexCount});
                instances.push_back(makeInstance(o.transform, c, kEdgeWidth * dpr));
                instances.back().params[1] = 4e-4f;
            }
        }
    }
    std::sort(transparent.begin(), transparent.end(), [](const Item& a, const Item& b) { return a.depth > b.depth; });
    for (const Item& it : transparent) {
        const SceneObject& o = objects[it.index];
        GpuMesh* g = gpuMesh(o.mesh, rub);
        float c[4];
        bodyColour(c, o);
        c[3] = std::clamp(o.opacity, 0.f, 1.f);
        transparentDraws.push_back({g, uint32_t(instances.size()), 1, 0, g->indexCount});
        instances.push_back(makeInstance(o.transform, c, 0.f));
        triangles += g->indexCount / 3;
        if (g->edgeIndexCount) {
            float e[4] = {kEdge[0], kEdge[1], kEdge[2], c[3]};
            transparentEdgeDraws.push_back({g, uint32_t(instances.size()), 1, 0, g->edgeIndexCount});
            instances.push_back(makeInstance(o.transform, e, kEdgeWidth * dpr));
        }
    }

    std::vector<Draw> hiddenModelEdges;
    if (hiddenEdges) {
        for (const auto* draws : {&edgeDraws, &transparentEdgeDraws})
            for (const Draw& original : *draws) {
                Draw faded = original;
                faded.firstInstance = uint32_t(instances.size());
                for (uint32_t k = 0; k < original.instanceCount; ++k) {
                    Instance instance = instances[original.firstInstance + k];
                    instance.color[3] *= 0.35f;
                    instances.push_back(instance);
                }
                hiddenModelEdges.push_back(faded);
            }
    }

    // Silhouettes of the opaque objects' curved faces: one per-object record each.
    struct SilDraw {
        GpuMesh* mesh;
        quint32 offset;     // the object's record in m_objectUbuf
        quint32 first;      // first candidate; cluster path: first instance in m_silInstances
        quint32 count;      // candidates; cluster path: clusters
        Batch* batch = nullptr;   // a batch's (mesh null): its candidates, its texture
    };
    std::vector<SilDraw> silDraws;
    m_stats.silhouettes = m_stats.silhouettesTotal = 0;
    std::vector<quint32> clusterRecords;   // cluster path: (first, count) per visible cluster
    std::vector<char> objectRecords;
    const quint32 objStride = quint32(m_rhi->ubufAligned(sizeof(Instance)));
    if (m_drawSilhouettes && m_visualStyle != VisualStyle::Shaded) {
        // Only clusters whose normal cone can turn edge-on to the eye: on a cylinder seen from
        // the side, the two strips along its outline. Found per object with a margin and kept
        // while the view, in the object's frame, turns less than that; the objects that need a
        // fresh look are done in parallel.
        constexpr float kMargin = 0.08f;   // radians (~4.6 degrees)
        static const float kCosMargin = std::cos(kMargin);
        const bool ortho = m_camera.projection() == Camera::Projection::Orthographic;
        const QVector3D eyeW = m_camera.eye(), toEyeW = -m_camera.forward();
        m_silCache.resize(objects.size());
        m_stats.silhouettes = m_stats.silhouettesTotal = 0;

        struct Look {
            uint32_t object;
            GpuMesh* gpu;
            QVector3D eye, dir;   // object-local
            Batch* batch = nullptr;   // a batch member's (gpu null): its clusters go in the batch's draw
            uint32_t member = 0;
        };
        std::vector<Look> looks, stale;
        looks.reserve(items.size());
        // (A batch member's, culled by cluster as an object's: only where clusters are; else its batch draws all its candidates.)
        std::vector<std::pair<uint32_t, std::pair<Batch*, uint32_t>>> lookAt;
        lookAt.reserve(items.size());
        for (const Item& it : items)
            lookAt.push_back({it.index, {nullptr, 0}});
        for (const BatchUse& u : batchUses) {
            Batch* b = u.batch;
            for (const auto& [r0, r1] : u.edgeRuns) {   // (the members drawn with the batch, tinted or not)
                m_stats.silhouettesTotal += (r1 < b->members.size() ? b->silFirst[r1] : b->silCount) - b->silFirst[r0];
                // (Only members in view: a batch is culled whole, and close up most of its 256 bodies are off the screen,
                // each looked at afresh as the view turns; one out of view has no outline to draw.)
                if (m_silClusters)
                    for (uint32_t k = r0; k < r1; ++k)
                        if (b->meshes[k]->silhouetteCount() && boxVisible(planes, m_scene.worldBox(b->members[k])))
                            lookAt.push_back({b->members[k], {b, k}});
            }
        }
        for (const auto& [index, inBatch] : lookAt) {
            const SceneObject& o = objects[index];
            GpuMesh* g = inBatch.first ? nullptr : gpuMesh(o.mesh, rub);
            if (g && !g->silCount)
                continue;
            if (g)
                m_stats.silhouettesTotal += g->silCount;
            const QMatrix4x4& T = o.transform;   // rigid: local = R^T (world - t)
            auto toLocal = [&T](const QVector3D& v) {
                return QVector3D(T(0, 0) * v.x() + T(1, 0) * v.y() + T(2, 0) * v.z(),
                                 T(0, 1) * v.x() + T(1, 1) * v.y() + T(2, 1) * v.z(),
                                 T(0, 2) * v.x() + T(1, 2) * v.y() + T(2, 2) * v.z());
            };
            const Look look{index, g, toLocal(eyeW - QVector3D(T(0, 3), T(1, 3), T(2, 3))), toLocal(toEyeW), inBatch.first, inBatch.second};
            looks.push_back(look);
            if (!m_silClusters)
                continue;
            const SilCache& cache = m_silCache[index];
            bool valid = cache.mesh == o.mesh && cache.ortho == ortho;
            if (valid && ortho)
                valid = QVector3D::dotProduct(look.dir, cache.dir) >= kCosMargin;
            else if (valid)
                valid = (look.eye - cache.eye).lengthSquared() <= cache.reach * cache.reach;
            if (!valid)
                stale.push_back(look);
        }

        auto refresh = [&](const Look& look, std::vector<uint32_t>& visible) {
            const auto& mesh = objects[look.object].mesh;
            const cc::kernel::MeshData& m = *mesh;
            const float eye[3] = {look.eye.x(), look.eye.y(), look.eye.z()};
            const float toEye[3] = {look.dir.x(), look.dir.y(), look.dir.z()};
            cc::kernel::visibleSilhouetteClusters(m, eye, toEye, ortho, visible, kMargin);
            SilCache& cache = m_silCache[look.object];
            cache.mesh = mesh;
            cache.ortho = ortho;
            cache.eye = look.eye;
            cache.dir = look.dir;
            // Moving the eye by d turns the view of a point at distance r by at most about d / r
            // (and the clusters' spheres grow by less): keep that within the margin.
            const QVector3D lo(m.boundsMin[0], m.boundsMin[1], m.boundsMin[2]);
            const QVector3D hi(m.boundsMax[0], m.boundsMax[1], m.boundsMax[2]);
            const float gap = (look.eye - 0.5f * (lo + hi)).length() - 0.5f * (hi - lo).length();
            cache.reach = std::max(0.f, 0.45f * kMargin * gap);
            cache.records.clear();
            cache.candidates = 0;
            for (uint32_t i : visible) {
                cache.records.push_back(m.silClusters[i].first);
                cache.records.push_back(m.silClusters[i].count);
                cache.candidates += m.silClusters[i].count;
            }
        };
        if (stale.size() < 16) {
            std::vector<uint32_t> visible;
            for (const Look& look : stale)
                refresh(look, visible);
        } else {
            // Workers take objects off a shared counter; this thread works too.
            std::atomic<size_t> next{0};
            auto work = [&] {
                std::vector<uint32_t> visible;
                for (size_t i; (i = next.fetch_add(1, std::memory_order_relaxed)) < stale.size();)
                    refresh(stale[i], visible);
            };
            const int helpers = std::min(m_cullPool.maxThreadCount(), int(stale.size() / 16));
            QSemaphore done;
            for (int h = 0; h < helpers; ++h)
                m_cullPool.start([&] {
                    work();
                    done.release();
                });
            work();
            done.acquire(helpers);
        }

        std::unordered_map<Batch*, std::vector<quint32>> batchRecords;   // cluster path: each batch's visible clusters
        for (const Look& look : looks) {
            const SceneObject& o = objects[look.object];
            const SilCache* cache = m_silClusters ? &m_silCache[look.object] : nullptr;
            if (cache && cache->records.empty())
                continue;
            if (look.batch) {
                std::vector<quint32>& to = batchRecords[look.batch];
                const quint32 first = look.batch->silFirst[look.member];
                for (size_t r = 0; r + 1 < cache->records.size(); r += 2) {
                    to.push_back(cache->records[r] + first);
                    to.push_back(cache->records[r + 1]);
                }
                m_stats.silhouettes += cache->candidates;
                continue;
            }
            const quint32 offset = quint32(objectRecords.size());
            objectRecords.resize(objectRecords.size() + objStride);
            const Instance rec = makeInstance(o.transform, kEdge, kEdgeWidth * dpr);
            std::memcpy(objectRecords.data() + offset, &rec, sizeof(rec));
            if (!cache) {
                silDraws.push_back({look.gpu, offset, 0, look.gpu->silCount});
                m_stats.silhouettes += look.gpu->silCount;
                continue;
            }
            silDraws.push_back({look.gpu, offset, quint32(clusterRecords.size() / 2), quint32(cache->records.size() / 2)});
            clusterRecords.insert(clusterRecords.end(), cache->records.begin(), cache->records.end());
            m_stats.silhouettes += cache->candidates;
        }
        // The batches': one draw each, under the batch's placement.
        for (const BatchUse& u : batchUses) {
            Batch* b = u.batch;
            if (!b->silCount)
                continue;
            const auto records = batchRecords.find(b);
            if (m_silClusters && (records == batchRecords.end() || records->second.empty()))
                continue;
            const quint32 offset = quint32(objectRecords.size());
            objectRecords.resize(objectRecords.size() + objStride);
            const Instance rec = makeInstance(b->transform, kEdge, kEdgeWidth * dpr);
            std::memcpy(objectRecords.data() + offset, &rec, sizeof(rec));
            if (!m_silClusters) {
                // (Each run's candidates: its members' are in order, one after the other.)
                for (const auto& [r0, r1] : u.edgeRuns) {
                    const quint32 first = b->silFirst[r0];
                    const quint32 end = r1 < b->members.size() ? b->silFirst[r1] : b->silCount;
                    if (end > first) {
                        silDraws.push_back({nullptr, offset, first, end - first, b});
                        m_stats.silhouettes += end - first;
                    }
                }
                continue;
            }
            silDraws.push_back({nullptr, offset, quint32(clusterRecords.size() / 2), quint32(records->second.size() / 2), b});
            clusterRecords.insert(clusterRecords.end(), records->second.begin(), records->second.end());
        }
    }
    if (!objectRecords.empty()) {
        if (m_objectUbuf->size() < objectRecords.size()) {
            m_objectUbuf.reset(m_rhi->newBuffer(QRhiBuffer::Dynamic, QRhiBuffer::UniformBuffer,
                                                quint32(objectRecords.size() * 2)));
            m_objectUbuf->create();
            m_silSrb->setBindings({QRhiShaderResourceBinding::uniformBuffer(
                                       0, QRhiShaderResourceBinding::VertexStage | QRhiShaderResourceBinding::FragmentStage, m_ubuf.get()),
                                   QRhiShaderResourceBinding::uniformBufferWithDynamicOffset(
                                       1, QRhiShaderResourceBinding::VertexStage, m_objectUbuf.get(), sizeof(Instance))});
            m_silSrb->create();
            ++m_objectUbufGen;
        }
        rub->updateDynamicBuffer(m_objectUbuf.get(), 0, quint32(objectRecords.size()), objectRecords.data());
    }
    if (m_silClusters && !clusterRecords.empty()) {
        const quint32 bytes = quint32(clusterRecords.size() * sizeof(quint32));
        if (m_silInstances->size() < bytes) {
            m_silInstances.reset(m_rhi->newBuffer(QRhiBuffer::Dynamic, QRhiBuffer::VertexBuffer, bytes * 2));
            m_silInstances->create();
        }
        rub->updateDynamicBuffer(m_silInstances.get(), 0, bytes, clusterRecords.data());
        for (const SilDraw& d : silDraws) {
            auto& srb = d.batch ? d.batch->silSrb : d.mesh->silSrb;
            quint64& gen = d.batch ? d.batch->silSrbGen : d.mesh->silSrbGen;
            QRhiTexture* tex = d.batch ? d.batch->silTex.get() : d.mesh->silTex.get();
            if (srb && gen == m_objectUbufGen)
                continue;
            srb.reset(m_rhi->newShaderResourceBindings());
            srb->setBindings(
                {QRhiShaderResourceBinding::uniformBuffer(
                     0, QRhiShaderResourceBinding::VertexStage | QRhiShaderResourceBinding::FragmentStage, m_ubuf.get()),
                 QRhiShaderResourceBinding::uniformBufferWithDynamicOffset(
                     1, QRhiShaderResourceBinding::VertexStage, m_objectUbuf.get(), sizeof(Instance)),
                 QRhiShaderResourceBinding::sampledTexture(2, QRhiShaderResourceBinding::VertexStage, tex, m_silSampler.get())});
            srb->create();
            gen = m_objectUbufGen;
        }
    }

    // Face and edge highlights: the hovered item, then the selection (drawn last, so on top).
    std::vector<Draw> pulledHighlights, edgeHalos, edgeHidden;
    std::vector<uint32_t> outlineIndices;
    const auto [pxWorld, pxPerDepth] = m_camera.worldPerPixel();
    // An edge's highlight (SolidCraft's): a halo 3 px wider than the core under it, the band lifted towards the eye by
    // three times its half width (so a face beside it seen at a grazing angle, down to about 18 degrees, doesn't bury
    // half of it), and where the model hides it drawn faint (45 %) and thinner (0.7x). `seen`: false for only the hidden
    // part (a selected face's outline).
    auto edgeBands = [&](const SceneObject& o, GpuMesh* g, uint32_t first, uint32_t count, const QColor& core,
                         const QColor* halo, float width, bool seen, bool outline) {
        const float liftPx = 3.f * 0.5f * (width + 3.f) * dpr;
        auto push = [&](std::vector<Draw>& to, const QColor& c, float alpha, float w) {
            const float col[4] = {float(c.redF()), float(c.greenF()), float(c.blueF()), alpha};
            to.push_back({g, uint32_t(instances.size()), 1, first, count, outline});
            instances.push_back(makeInstance(o.transform, col, w * dpr));
            instances.back().params[1] = 4e-4f;   // a hair towards the eye: over its own edge line
            instances.back().params[2] = liftPx * pxPerDepth;
            instances.back().params[3] = liftPx * pxWorld;
        };
        push(edgeHidden, core, 0.45f, std::max(1.f, 0.7f * width));
        if (!seen)
            return;
        if (halo)
            push(edgeHalos, *halo, 1.f, width + 3.f);
        push(edgeHighlights, core, 1.f, width);
    };
    auto edgeBand = [&](const SceneObject& o, GpuMesh* g, const MeshData::EdgeRange& e, const QColor& core, const QColor* halo,
                        float width, bool seen) {
        edgeBands(o, g, e.firstSegment * 6, e.segmentCount * 6, core, halo, width, seen, false);
    };
    auto highlightOn = [&](const SceneObject& o, PickKind kind, size_t index, bool selected, bool pulled) {
        const MeshData& m = *o.mesh;
        GpuMesh* g = gpuMesh(o.mesh, rub);
        if (kind == PickKind::Face && index < m.faces.size()) {
            const auto& f = m.faces[index];
            (pulled ? pulledHighlights : faceHighlights).push_back({g, uint32_t(instances.size()), 1, f.firstIndex, f.indexCount});
            // Hovered: the face in its own colour (or its body's) lightened; selected: the selection's blue. Both lit.
            float c[4];
            if (selected) {
                std::copy(kSelectFace, kSelectFace + 4, c);
            } else {
                QColor own = o.color;
                for (const auto& [face, color] : o.faceColors)
                    if (face == index)
                        own = color;
                lifted(c, own);
            }
            instances.push_back(makeInstance(o.transform, c, 0.f));
            if (pulled) {
                // Over a surface that isn't its own (another mesh in the same place): a pixel and a half towards the eye wins
                // every time, where a tie wins in patches. Drawn before the edges, which stay over it.
                instances.back().params[2] = 1.5f * pxPerDepth;
                instances.back().params[3] = 1.5f * pxWorld;
            }
            // Its outline: hovered, the hover's band (1.5 px); selected, only where the model hides it (1.4 px, faint).
            if (g->edgeIndexCount && index < m.faces.size()) {
                const auto& adj = m_scene.adjacency(size_t(&o - objects.data()));
                if (index < adj.faceEdges.size() && adj.faceEdges[index].size() > 1 &&
                    !qEnvironmentVariableIsSet("CLEANCAD_TEST_SEPARATE_FACE_EDGES")) {
                    // The same transform, colour and line style for every edge of this face. Gather their existing
                    // quad indices in the same order, so a perforated plate needs one outline draw rather than 125.
                    const uint32_t first = uint32_t(outlineIndices.size());
                    for (uint32_t ei : adj.faceEdges[index])
                        if (ei < m.edges.size()) {
                            const auto& e = m.edges[ei];
                            for (uint32_t s = e.firstSegment; s < e.firstSegment + e.segmentCount; ++s) {
                                const uint32_t b = s * 4;
                                outlineIndices.insert(outlineIndices.end(), {b, b + 1, b + 2, b + 2, b + 1, b + 3});
                            }
                        }
                    const uint32_t count = uint32_t(outlineIndices.size()) - first;
                    if (count)
                        edgeBands(o, g, first, count, selected ? m_style.selectEdge : m_style.hoverEdge,
                                  selected ? nullptr : &m_style.hoverHalo, selected ? 1.4f / 0.7f : 1.5f, !selected, true);
                } else if (index < adj.faceEdges.size())
                    for (uint32_t ei : adj.faceEdges[index])
                        if (ei < m.edges.size()) {
                            if (selected)
                                edgeBand(o, g, m.edges[ei], m_style.selectEdge, nullptr, 1.4f / 0.7f, false);
                            else
                                edgeBand(o, g, m.edges[ei], m_style.hoverEdge, &m_style.hoverHalo, 1.5f, true);
                        }
            }
        } else if (kind == PickKind::Edge && index < m.edges.size() && g->edgeIndexCount) {
            // Hovered: a 2 px black core in a grey halo; selected: a 3 px blue core in a light blue rim.
            if (selected)
                edgeBand(o, g, m.edges[index], m_style.selectEdge, &m_style.selectRim, 3.f, true);
            else
                edgeBand(o, g, m.edges[index], m_style.hoverEdge, &m_style.hoverHalo, 2.f, true);
        }
    };
    auto highlight = [&](const SelectionItem& item, bool selected) {
        const int idx = m_scene.indexOf(item.object);
        if (idx < 0 || !objects[size_t(idx)].visible || !objects[size_t(idx)].mesh || item.index < 0)
            return;
        if (item.kind != PickKind::Face && item.kind != PickKind::Edge)
            return;
        const SceneObject& o = objects[size_t(idx)];
        const size_t index = size_t(item.index);
        // Shown by a feature's preview: on the faces / edges it became there, the shape that's seen.
        if (!o.shownBy.empty()) {
            const int other = m_scene.indexOf(o.shownBy);
            const auto& map = item.kind == PickKind::Face ? o.facesShownBy : o.edgesShownBy;
            if (other >= 0 && objects[size_t(other)].visible && objects[size_t(other)].mesh && index < map.size() && !map[index].empty()) {
                for (uint32_t j : map[index])
                    highlightOn(objects[size_t(other)], item.kind, j, selected, false);
                return;
            }
        }
        // (A body hidden behind a feature's preview, a face it hasn't there: hovered it shows, as what a click would take is
        // the model's; selected it doesn't, it'd cover the preview. Its edges show either way.)
        if (item.kind == PickKind::Face && o.opacity <= 0.01f && selected)
            return;
        highlightOn(o, item.kind, index, selected, item.kind == PickKind::Face && o.opacity <= 0.01f);
    };
    // Faces with colours of their own: over the body's, under what's hovered or selected.
    std::vector<Draw> faceColorDraws, threadDraws;
    std::vector<ThreadInstance> threadInstances;
    for (const SceneObject& o : objects) {
        if (!o.visible || !o.mesh || o.opacity <= 0.01f)
            continue;
        if (!o.faceColors.empty() && !batched[size_t(&o - objects.data())]) {   // (a batch's: in its vertices)
            GpuMesh* g = gpuMesh(o.mesh, rub);
            for (const auto& [face, color] : o.faceColors) {
                if (face >= o.mesh->faces.size() || !o.mesh->faces[face].indexCount)
                    continue;
                const auto& f = o.mesh->faces[face];
                const float c[4] = {color.redF(), color.greenF(), color.blueF(), o.opacity};
                faceColorDraws.push_back({g, uint32_t(instances.size()), 1, f.firstIndex, f.indexCount});
                instances.push_back(makeInstance(o.transform, c, 0.f));
            }
        }
        // Faces drawn as threaded: over those, in their colour. Not while an analysis paints the model, nor see-through.
        if (o.threads.empty() || m_analysis.mode || o.opacity < 0.99f)
            continue;
        GpuMesh* g = gpuMesh(o.mesh, rub);
        for (const FaceThread& th : o.threads) {
            size_t index = th.face;
            if (index >= o.mesh->faces.size() || o.mesh->faces[index].topoIndex != th.topo) {
                index = 0;
                while (index < o.mesh->faces.size() && o.mesh->faces[index].topoIndex != th.topo)
                    ++index;
                if (index == o.mesh->faces.size())
                    continue;
            }
            const auto& f = o.mesh->faces[index];
            if (!f.indexCount)
                continue;
            float c[4];
            bodyColour(c, o);
            QColor own = o.color;
            for (const auto& [face, color] : o.faceColors)
                if (face == index) {
                    own = color;
                    c[0] = color.redF();
                    c[1] = color.greenF();
                    c[2] = color.blueF();
                }
            // Hovered or selected, it stays a thread, in that colour.
            const auto highlighted = [&](const SelectionItem& item) {
                return item.kind == PickKind::Face && item.object == o.id && item.index == int(index);
            };
            if (m_scene.hover && highlighted(*m_scene.hover))
                lifted(c, own);
            for (const auto& s : m_scene.selection)
                if (highlighted(s))
                    std::copy(kSelectFace, kSelectFace + 3, c);
            ThreadInstance ti{};
            ti.base = makeInstance(o.transform, c, 0.f);
            for (int k = 0; k < 3; ++k) {
                ti.axisAt[k] = th.origin[k];
                ti.axisDir[k] = th.direction[k];
            }
            ti.axisAt[3] = th.pitch;
            ti.axisDir[3] = th.rightHanded ? 1.f : -1.f;
            ti.range[0] = th.start;
            ti.range[1] = th.end;
            ti.range[2] = th.internal ? 1.f : 0.f;
            threadDraws.push_back({g, uint32_t(threadInstances.size()), 1, f.firstIndex, f.indexCount});
            threadInstances.push_back(ti);
        }
    }
    if (m_scene.hover &&
        std::find(m_scene.selection.begin(), m_scene.selection.end(), *m_scene.hover) == m_scene.selection.end())
        highlight(*m_scene.hover, false);
    for (const auto& s : m_scene.selection)
        highlight(s, true);
    // Vertices: dots over everything (hovered, then selected).
    std::vector<OverlayPoint> vertexMarks;
    auto vertexMark = [&](const SelectionItem& item, bool selected) {
        if (item.kind != PickKind::Vertex)
            return;
        const int idx = m_scene.indexOf(item.object);
        if (idx < 0 || !objects[size_t(idx)].visible)
            return;
        const auto& vs = m_scene.vertices(size_t(idx));
        if (item.index < 0 || size_t(item.index) >= vs.size())
            return;
        const QVector3D p = objects[size_t(idx)].transform.map(vs[size_t(item.index)]);
        // As an edge's: a core in its halo (hovered black in grey, selected blue in its light rim).
        vertexMarks.push_back({p, selected ? m_style.selectRim : m_style.hoverHalo, 11.f, true, true});
        vertexMarks.push_back({p, selected ? m_style.selectEdge : m_style.hoverEdge, 7.f, true, true});
    };
    if (m_scene.hover &&
        std::find(m_scene.selection.begin(), m_scene.selection.end(), *m_scene.hover) == m_scene.selection.end())
        vertexMark(*m_scene.hover, false);
    for (const auto& s : m_scene.selection)
        vertexMark(s, true);

    if (!instances.empty()) {
        const quint32 bytes = quint32(instances.size() * sizeof(Instance));
        if (!m_instances || m_instances->size() < bytes) {
            m_instances.reset(m_rhi->newBuffer(QRhiBuffer::Dynamic, QRhiBuffer::VertexBuffer,
                                               std::max<quint32>(bytes * 2, 64 * 1024)));
            m_instances->create();
        }
        rub->updateDynamicBuffer(m_instances.get(), 0, bytes, instances.data());
    }
    if (!threadInstances.empty()) {
        const quint32 bytes = quint32(threadInstances.size() * sizeof(ThreadInstance));
        if (!m_threadInstances || m_threadInstances->size() < bytes) {
            m_threadInstances.reset(m_rhi->newBuffer(QRhiBuffer::Dynamic, QRhiBuffer::VertexBuffer, std::max<quint32>(bytes * 2, 16 * 1024)));
            m_threadInstances->create();
        }
        rub->updateDynamicBuffer(m_threadInstances.get(), 0, bytes, threadInstances.data());
    }

    // 2D overlays, in normalised device coordinates: the overlay's shapes, then the selection
    // box (a light fill and a 1.5 px border).
    std::vector<OverlayVertex> overlay;
    std::vector<float> textVerts;   // pos(2), uv(2), colour(4) per vertex
    const float ySignNdc = m_rhi->isYUpInNDC() ? 1.f : -1.f;
    auto toNdc = [&](float x, float y) {
        return std::array<float, 2>{2.f * x / float(px.width()) - 1.f, ySignNdc * (1.f - 2.f * y / float(px.height()))};
    };
    auto pushQuad = [&](QPointF a, QPointF b, QPointF c, QPointF d, const QColor& col) {
        // Straight colour: overlay.frag premultiplies (doing it here too darkened see-through
        // fills and label boxes).
        const float rgba[4] = {float(col.redF()), float(col.greenF()), float(col.blueF()), float(col.alphaF())};
        const QPointF q[6] = {a, b, c, a, c, d};
        for (const QPointF& p : q) {
            const auto n = toNdc(float(p.x()), float(p.y()));
            overlay.push_back({{n[0], n[1]}, {rgba[0], rgba[1], rgba[2], rgba[3]}});
        }
    };
    auto segment = [&](QPointF a, QPointF b, float width, const QColor& col) {
        QPointF d = b - a;
        const double len = std::hypot(d.x(), d.y());
        if (len < 1e-6)
            return;
        d /= len;
        const QPointF nrm(-d.y() * width / 2, d.x() * width / 2);
        const QPointF ext = d * (width / 2);
        pushQuad(a - ext - nrm, b + ext - nrm, b + ext + nrm, a - ext + nrm, col);
    };
    m_textRects.assign(m_userOverlay.texts.size(), QRectF());
    // The sketch's grid: under everything else in the overlay.
    for (const GridPiece& g : gridPieces(sketchGrid, m_camera, px, dpr, gridDrawn[0])) {
        QPointF a, b;
        if (m_camera.project(g.a, a) && m_camera.project(g.b, b))
            segment(a, b, g.width, g.color);
    }
    // A knockout's colour: the canvas where it is, at that alpha.
    auto knocked = [&](float alpha, double y) {
        QColor k = solidBackground ? bgBottom : canvasAtRow(y, px.height());
        k.setAlphaF(std::clamp(alpha, 0.f, 1.f));
        return k;
    };
    if (!m_userOverlay.empty() || !vertexMarks.empty()) {
        auto project = [&](const QVector3D& w, QPointF& out) { return m_camera.project(w, out); };
        for (const OverlayTriangle& t : m_userOverlay.triangles) {
            QPointF a, b, c;
            if (project(t.a, a) && project(t.b, b) && project(t.c, c))
                pushQuad(a, b, c, c, t.color);
        }
        // Dashes run on along joined segments (a circle drawn as many short pieces dashes as one
        // curve, not as pieces too short for a gap).
        double phase = 0;
        QVector3D prevEnd;
        bool joined = false;
        for (const OverlayLine& l : m_userOverlay.lines) {
            QPointF a, b;
            if (!project(l.a, a) || !project(l.b, b)) {
                joined = false;
                continue;
            }
            const float width = l.width * float(dpr);
            const QColor lineColor = l.knockout > 0 ? knocked(l.knockout, (a.y() + b.y()) / 2) : l.color;
            if (!l.dashed) {
                segment(a, b, width, lineColor);
                joined = false;
                continue;
            }
            if (!joined || (l.a - prevEnd).lengthSquared() > 1e-10f)
                phase = 0;
            const double len = std::hypot(b.x() - a.x(), b.y() - a.y());
            const double on = 6.0 * dpr, off = 4.0 * dpr, period = on + off;   // dashes on screen: 6 on, 4 off
            for (double t = 0; t < len && len > 1e-9;) {
                const double at = std::fmod(phase + t, period);
                if (at < on) {
                    const double t1 = std::min(len, t + (on - at));
                    segment(a + (b - a) * (t / len), a + (b - a) * (t1 / len), width, lineColor);
                    t = t1 + 1e-9;
                } else {
                    t += period - at;
                }
            }
            phase = std::fmod(phase + len, period);
            prevEnd = l.b;
            joined = true;
        }
        std::vector<OverlayPoint> points = m_userOverlay.points;
        points.insert(points.end(), vertexMarks.begin(), vertexMarks.end());
        for (const OverlayPoint& p : points) {
            QPointF c;
            if (!project(p.p, c))
                continue;
            const double h = p.size * dpr / 2;
            if (p.round) {
                constexpr int kSides = 20;
                QPointF ring[kSides];
                for (int k = 0; k < kSides; ++k)
                    ring[k] = c + QPointF(h * std::cos(k * 6.2831853 / kSides), h * std::sin(k * 6.2831853 / kSides));
                if (p.filled)
                    for (int k = 0; k < kSides; ++k)
                        pushQuad(c, ring[k], ring[(k + 1) % kSides], ring[(k + 1) % kSides], p.color);
                if (p.outline.alpha() > 0) {
                    // The rim inside the disc's edge, so the point keeps its size.
                    const double rw = p.outlineWidth * dpr, rr = std::max(0.5, h - rw / 2);
                    QPointF rim[kSides];
                    for (int k = 0; k < kSides; ++k)
                        rim[k] = c + QPointF(rr * std::cos(k * 6.2831853 / kSides), rr * std::sin(k * 6.2831853 / kSides));
                    for (int k = 0; k < kSides; ++k)
                        segment(rim[k], rim[(k + 1) % kSides], float(rw), p.outline);
                }
                continue;
            }
            const QPointF a = c + QPointF(-h, -h), b = c + QPointF(h, -h), e = c + QPointF(h, h), f = c + QPointF(-h, h);
            if (p.filled) {
                pushQuad(a, b, e, f, p.color);
            } else {
                const float w = float(1.5 * dpr);
                segment(a, b, w, p.color);
                segment(b, e, w, p.color);
                segment(e, f, w, p.color);
                segment(f, a, w, p.color);
            }
        }
        // Texts: a background box (shape pass) and glyph quads (text pass).
        if (m_atlasDirty || m_textGlyphs.size() != m_userOverlay.texts.size())
            rebuildTextAtlas();
        const float aw = float(std::max(1, m_atlasImage.width())), ah = float(std::max(1, m_atlasImage.height()));
        // Stacking (theme.md 7): a value whose patch would land on another's steps a row at a time along its own line, the
        // way away from the one it hits first, then the other way, till it's clear; the pinned ones first, then in order, so
        // the same picture gives the same places every frame.
        std::vector<QPointF> stackShift(m_userOverlay.texts.size());
        {
            std::vector<QRectF> placed;
            auto patchOf = [&](size_t i, QPointF& c) {
                const OverlayText& t = m_userOverlay.texts[i];
                if (t.stackDir.isNull() || i >= m_textGlyphs.size() || !project(t.at, c))
                    return QRectF();
                c += t.offset * dpr;
                const QRectF g = m_textGlyphs[i].atlas;
                const double pad = t.pad * dpr, padY = t.padY >= 0 ? t.padY * dpr : pad / 2;
                return QRectF(c.x() - g.width() / 2 - pad, c.y() - g.height() / 2 - padY, g.width() + 2 * pad,
                              g.height() + 2 * padY);
            };
            auto clear = [&](const QRectF& r, const QRectF** hit) {
                for (const QRectF& q : placed)
                    if (q.adjusted(-dpr, -dpr, dpr, dpr).intersects(r)) {
                        if (hit)
                            *hit = &q;
                        return false;
                    }
                return true;
            };
            for (int pass = 0; pass < 2; ++pass)
                for (size_t i = 0; i < m_userOverlay.texts.size(); ++i) {
                    const OverlayText& t = m_userOverlay.texts[i];
                    if (t.stackPinned != (pass == 0))
                        continue;
                    QPointF c;
                    const QRectF r = patchOf(i, c);
                    if (r.isNull())
                        continue;
                    const QRectF* hit = nullptr;
                    if (pass == 0 || clear(r, &hit)) {
                        placed.push_back(r);
                        continue;
                    }
                    const double dl = std::hypot(t.stackDir.x(), t.stackDir.y());
                    const QPointF dir = t.stackDir / dl;
                    const double away = QPointF::dotProduct(r.center() - hit->center(), dir);
                    const double first = away < 0 ? -1 : 1;
                    const double row = r.height() + 2 * dpr;   // one row: the patch's height and 2 px
                    QPointF shift;
                    bool found = false;
                    for (int k = 1; k <= 24 && !found; ++k)
                        for (double sgn : {first, -first}) {
                            const QPointF d = dir * (sgn * k * row);
                            if (clear(r.translated(d), nullptr)) {
                                shift = d;
                                found = true;
                                break;
                            }
                        }
                    stackShift[i] = shift;
                    placed.push_back(r.translated(shift));
                    // Its line drawn on out to it, under every value's patch.
                    if (found && t.stackLine.alpha() > 0)
                        segment(c, c + shift, float(dpr), t.stackLine);
                }
        }
        for (size_t i = 0; i < m_userOverlay.texts.size(); ++i) {
            const OverlayText& t = m_userOverlay.texts[i];
            QPointF c;
            if (!project(t.at, c) || i >= m_textGlyphs.size())
                continue;
            c += t.offset * dpr + stackShift[i];
            const QRectF g = m_textGlyphs[i].atlas;
            const QRectF r(c.x() - g.width() / 2, c.y() - g.height() / 2, g.width(), g.height());
            // Turned about its centre (a dimension's value along its line).
            const double ca = std::cos(t.angle), sa = std::sin(t.angle);
            auto turn = [&](QPointF q) {
                const QPointF d = q - c;
                if (!t.planeRight.isNull()) {
                    QPointF p;
                    const auto world = t.at + t.planeRight * float(d.x() / dpr) + t.planeDown * float(d.y() / dpr);
                    if (project(world, p))
                        return p;
                }
                return c + QPointF(ca * d.x() - sa * d.y(), sa * d.x() + ca * d.y());
            };
            {
                QRectF box;
                for (QPointF q : {r.topLeft(), r.topRight(), r.bottomRight(), r.bottomLeft()}) {
                    const QPointF tq = turn(q);
                    box = box.isNull() ? QRectF(tq, QSizeF(0.001, 0.001)) : box.united(QRectF(tq, QSizeF(0.001, 0.001)));
                }
                m_textRects[i] = QRectF(box.topLeft() / dpr, box.size() / dpr);
            }
            if (t.background.alpha() > 0 || t.knockout > 0) {
                const double pad = t.pad * dpr, padY = t.padY >= 0 ? t.padY * dpr : pad / 2;
                const QRectF bg = r.adjusted(-pad, -padY, pad, padY);
                QColor fill = t.knockout > 0 ? knocked(t.knockout, c.y()) : t.background;
                if (t.knockout > 0 && t.knockoutTint.alpha() > 0) {
                    const double a = fill.alphaF();
                    const double m = t.knockoutTint.alphaF();
                    fill.setRgbF(float(fill.redF() + (t.knockoutTint.redF() - fill.redF()) * m),
                                 float(fill.greenF() + (t.knockoutTint.greenF() - fill.greenF()) * m),
                                 float(fill.blueF() + (t.knockoutTint.blueF() - fill.blueF()) * m), float(a));
                }
                pushQuad(turn(bg.topLeft()), turn(bg.topRight()), turn(bg.bottomRight()), turn(bg.bottomLeft()), fill);
                if (t.frame.alpha() > 0) {
                    const float fw = float(dpr);
                    segment(turn(bg.topLeft()), turn(bg.topRight()), fw, t.frame);
                    segment(turn(bg.topRight()), turn(bg.bottomRight()), fw, t.frame);
                    segment(turn(bg.bottomRight()), turn(bg.bottomLeft()), fw, t.frame);
                    segment(turn(bg.bottomLeft()), turn(bg.topLeft()), fw, t.frame);
                }
            }
            if (t.underline) {
                const double y = r.bottom() - 1 * dpr;
                segment(turn(QPointF(r.left(), y)), turn(QPointF(r.right(), y)), float(1.0 * dpr), t.color);
            }
            // The glyphs: one quad, or two side by side when the text is in two tones (split where the first part ends).
            auto glyphs = [&](double x0, double x1, const QColor& colour) {
                const float al = float(colour.alphaF());
                const float col[4] = {float(colour.redF()) * al, float(colour.greenF()) * al, float(colour.blueF()) * al, al};
                const float u0 = float(g.left() + x0) / aw, u1 = float(g.left() + x1) / aw, v0 = float(g.top()) / ah,
                            v1 = float(g.bottom()) / ah;
                const QPointF corners[4] = {turn(QPointF(r.left() + x0, r.top())), turn(QPointF(r.left() + x1, r.top())),
                                            turn(QPointF(r.left() + x1, r.bottom())), turn(QPointF(r.left() + x0, r.bottom()))};
                const float uv[4][2] = {{u0, v0}, {u1, v0}, {u1, v1}, {u0, v1}};
                for (int k : {0, 1, 2, 0, 2, 3}) {
                    const auto n = toNdc(float(corners[k].x()), float(corners[k].y()));
                    textVerts.insert(textVerts.end(), {n[0], n[1], uv[k][0], uv[k][1], col[0], col[1], col[2], col[3]});
                }
            };
            const double split = std::clamp(m_textGlyphs[i].toneSplit, 0.0, g.width());
            if (split > 0 && t.toneColor.alpha() > 0) {
                glyphs(0, split, t.toneColor);
                glyphs(split, g.width(), t.color);
            } else {
                glyphs(0, g.width(), t.color);
            }
        }
        if (m_atlasDirty && m_textAtlas) {
            // A new atlas: a new texture (its size changed) and bindings.
            m_textAtlas.reset(m_rhi->newTexture(QRhiTexture::RGBA8, m_atlasImage.size()));
            m_textAtlas->create();
            rub->uploadTexture(m_textAtlas.get(), m_atlasImage);
            m_textSrb->setBindings({QRhiShaderResourceBinding::sampledTexture(
                0, QRhiShaderResourceBinding::FragmentStage, m_textAtlas.get(), m_textSampler.get())});
            m_textSrb->create();
            m_atlasDirty = false;
        }
    }
    if (m_boxing && m_selectMode == SelectMode::Freeform && m_lasso.size() > 1) {
        const float ySign = m_rhi->isYUpInNDC() ? 1.f : -1.f;
        auto ndc = [&](const QPointF& p) {
            return std::array<float, 2>{2.f * float(p.x()) / float(px.width()) - 1.f, ySign * (1.f - 2.f * float(p.y()) / float(px.height()))};
        };
        const float half = 0.75f * dpr;
        auto segment = [&](QPointF a, QPointF b, float alpha) {
            a *= dpr;
            b *= dpr;
            const QPointF d = b - a;
            const double len = std::hypot(d.x(), d.y());
            if (len < 1e-3)
                return;
            const QPointF n(-d.y() / len * half, d.x() / len * half);
            const auto p0 = ndc(a + n), p1 = ndc(b + n), p2 = ndc(b - n), p3 = ndc(a - n);
            for (const auto& p : {p0, p1, p2, p0, p2, p3})
                overlay.push_back({{p[0], p[1]}, {kCrossingBox[0], kCrossingBox[1], kCrossingBox[2], alpha}});
        };
        for (int i = 1; i < m_lasso.size(); ++i)
            segment(m_lasso[i - 1], m_lasso[i], 1.f);
        segment(m_lasso.back(), m_lasso.front(), 0.45f);
    } else if (m_toolBox || (m_boxing && m_selectMode == SelectMode::Window)) {
        const bool crossing = m_leftNow.x() < m_leftStart.x();
        const float* col = crossing ? kCrossingBox : kWindowBox;
        const QRectF r = QRectF(m_leftStart * dpr, m_leftNow * dpr).normalized();
        const float ySign = m_rhi->isYUpInNDC() ? 1.f : -1.f;
        auto ndc = [&](float x, float y) {
            return std::array<float, 2>{2.f * x / float(px.width()) - 1.f, ySign * (1.f - 2.f * y / float(px.height()))};
        };
        auto quad = [&](float x0, float y0, float x1, float y1, float alpha) {
            const auto a = ndc(x0, y0), b = ndc(x1, y0), c = ndc(x1, y1), d = ndc(x0, y1);
            for (const auto& p : {a, b, c, a, c, d})
                overlay.push_back({{p[0], p[1]}, {col[0], col[1], col[2], alpha}});
        };
        const float l = float(r.left()), t = float(r.top()), rr = float(r.right()), bb = float(r.bottom());
        const float w = 1.5f * dpr;
        quad(l, t, rr, bb, 0.12f);
        quad(l, t, rr, t + w, 1.f);
        quad(l, bb - w, rr, bb, 1.f);
        quad(l, t, l + w, bb, 1.f);
        quad(rr - w, t, rr, bb, 1.f);
    }
    if (m_userOverlay.editingSketch) {
        // Keep this inside the viewport so split views indicate precisely which pane is editing.
        const double w = px.width(), h = px.height(), edge = std::round(2.5 * dpr);
        const QColor green(26, 168, 108, 226);
        const QSize dock = property("sketchLeftDock").toSize();
        const double left = std::max(0, dock.width()) * dpr;
        const double right = w - property("sketchRightDock").toInt() * dpr;
        const double bottom = dock.height() < 0 ? h : std::min(h, double(dock.height() * dpr));
        auto strip = [&](double x0, double y0, double x1, double y1) {
            if (x1 > x0 && y1 > y0)
                pushQuad({x0,y0}, {x1,y0}, {x1,y1}, {x0,y1}, green);
        };
        strip(left, 0, right, edge);
        strip(right - edge, edge, right, h - edge);
        strip(left, edge, left + edge, std::min(bottom, h - edge));
        if (bottom < h - edge) {
            // Follow the folded header back to the exposed left edge.
            strip(0, bottom, left + edge, bottom + edge);
            strip(0, bottom + edge, edge, h - edge);
        }
        strip(bottom < h - edge ? 0 : left, h - edge, right, h);
    }
    if (!overlay.empty()) {
        const quint32 bytes = quint32(overlay.size() * sizeof(OverlayVertex));
        if (!m_overlay || m_overlay->size() < bytes) {
            m_overlay.reset(m_rhi->newBuffer(QRhiBuffer::Dynamic, QRhiBuffer::VertexBuffer, std::max<quint32>(bytes * 2, 4096)));
            m_overlay->create();
        }
        rub->updateDynamicBuffer(m_overlay.get(), 0, bytes, overlay.data());
    }
    if (!textVerts.empty()) {
        const quint32 bytes = quint32(textVerts.size() * sizeof(float));
        if (!m_textVbuf || m_textVbuf->size() < bytes) {
            m_textVbuf.reset(m_rhi->newBuffer(QRhiBuffer::Dynamic, QRhiBuffer::VertexBuffer, std::max<quint32>(bytes * 2, 4096)));
            m_textVbuf->create();
        }
        rub->updateDynamicBuffer(m_textVbuf.get(), 0, bytes, textVerts.data());
    }

    // HUD images (on screen only): upload what changed, one quad each.
    std::vector<float> hudVerts;
    std::vector<Hud*> hudDraws;
    if (onScreen && m_hudPipeline) {
        for (auto& [id, h] : m_huds) {
            if (h.image.isNull() || h.rect.isEmpty())
                continue;
            if (h.dirty || !h.tex) {
                const QSize isz = h.image.size();
                if (!h.tex || h.tex->pixelSize() != isz) {
                    h.tex.reset(m_rhi->newTexture(QRhiTexture::RGBA8, isz));
                    h.tex->create();
                }
                rub->uploadTexture(h.tex.get(), h.image.convertToFormat(QImage::Format_RGBA8888_Premultiplied));
                h.srb.reset(m_rhi->newShaderResourceBindings());
                h.srb->setBindings({QRhiShaderResourceBinding::sampledTexture(
                    0, QRhiShaderResourceBinding::FragmentStage, h.tex.get(), m_textSampler.get())});
                h.srb->create();
                h.dirty = false;
            }
            const QRectF r(QPointF(h.rect.topLeft()) * dpr, QSizeF(h.rect.size()) * dpr);
            const QPointF corners[4] = {r.topLeft(), r.topRight(), r.bottomRight(), r.bottomLeft()};
            const float uv[4][2] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
            for (int k : {0, 1, 2, 0, 2, 3}) {
                const auto n = toNdc(float(corners[k].x()), float(corners[k].y()));
                hudVerts.insert(hudVerts.end(), {n[0], n[1], uv[k][0], uv[k][1], 1.f, 1.f, 1.f, 1.f});
            }
            hudDraws.push_back(&h);
        }
        if (!hudVerts.empty()) {
            const quint32 bytes = quint32(hudVerts.size() * sizeof(float));
            if (!m_hudVbuf || m_hudVbuf->size() < bytes) {
                m_hudVbuf.reset(m_rhi->newBuffer(QRhiBuffer::Dynamic, QRhiBuffer::VertexBuffer, std::max<quint32>(bytes * 2, 1024)));
                m_hudVbuf->create();
            }
            rub->updateDynamicBuffer(m_hudVbuf.get(), 0, bytes, hudVerts.data());
        }
    }

    FrameUniforms u{};
    const QMatrix4x4 viewProj = m_rhi->clipSpaceCorrMatrix() * proj * view;
    std::memcpy(u.viewProj, viewProj.constData(), sizeof(u.viewProj));
    std::memcpy(u.view, view.constData(), sizeof(u.view));
    u.params[0] = m_camera.projection() == Camera::Projection::Orthographic ? 1.f : 0.f;
    u.params[1] = m_rhi->isYUpInNDC() ? 1.f : -1.f;
    u.params[2] = float(px.width());
    u.params[3] = float(px.height());
    const float top[4] = {float(bgTop.redF()), float(bgTop.greenF()), float(bgTop.blueF()), 1.f};
    const float bottom[4] = {float(bgBottom.redF()), float(bgBottom.greenF()), float(bgBottom.blueF()), 1.f};
    std::memcpy(u.bgTop, top, sizeof(top));
    std::memcpy(u.bgBottom, bottom, sizeof(bottom));
    u.analysis[0] = float(m_analysis.mode);
    u.analysis[1] = m_analysis.a;
    u.analysis[2] = m_analysis.b;
    {
        const QVector3D along = view.mapVector(m_analysis.direction);
        u.analysisDir[0] = along.x();
        u.analysisDir[1] = along.y();
        u.analysisDir[2] = along.z();
    }
    rub->updateDynamicBuffer(m_ubuf.get(), 0, sizeof(u), &u);

    // Reference geometry: lines widened to quads in pixels, points as squares, planes as two
    // triangles, all at their depth (lines a hair towards the eye, so edges they lie on don't
    // hide them).
    // Retained image/skin geometry: camera and assembly movement only upload
    // small uniforms, never re-project or upload body triangles on the CPU.
    bool haveImages = false;
    struct ImageUniforms {
        float viewProj[16], view[16], model[16], style[4], params[4];
    };
    if (m_imagePipeline) for (auto& [id, g] : m_images) {
        g.count = 0;
        if (g.item.image.isNull() || g.item.vertexData().empty() || (!drawFaces && !g.item.object.empty()) || (g.item.surface && m_analysis.mode)) continue;
        QMatrix4x4 placement;
        float opacity = g.item.opacity;
        if (!g.item.object.empty()) {
            int index = m_scene.indexOf(g.item.object);
            if (index < 0) continue;
            const auto& object = m_scene.objects()[size_t(index)];
            if (g.item.sourceMesh && g.item.sourceMesh != object.mesh) continue;
            if (!object.visible || !object.shownBy.empty() || object.opacity <= 0) continue;
            placement = object.transform;
            opacity *= object.opacity;
            if (g.item.surface && bodySelected.count(object.id)) continue;
        }
        if (!g.uniforms) {
            g.uniforms.reset(m_rhi->newBuffer(QRhiBuffer::Dynamic, QRhiBuffer::UniformBuffer, sizeof(ImageUniforms)));
            g.uniforms->create(); g.dirty = true;
        }
        if (g.dirty || !g.tex) {
            if (!g.tex || g.tex->pixelSize() != g.item.image.size()) {
                g.tex.reset(m_rhi->newTexture(QRhiTexture::RGBA8, g.item.image.size(), 1,
                    QRhiTexture::MipMapped | QRhiTexture::UsedWithGenerateMips)); g.tex->create();
            }
            rub->uploadTexture(g.tex.get(), g.item.image.convertToFormat(QImage::Format_RGBA8888_Premultiplied));
            rub->generateMips(g.tex.get());
            g.srb.reset(m_rhi->newShaderResourceBindings());
            g.srb->setBindings({QRhiShaderResourceBinding::sampledTexture(0, QRhiShaderResourceBinding::FragmentStage, g.tex.get(),
                                   g.item.repeat ? m_repeatImageSampler.get() : m_imageSampler.get()),
                               QRhiShaderResourceBinding::uniformBuffer(1, QRhiShaderResourceBinding::VertexStage, g.uniforms.get())});
            g.srb->create(); g.dirty = false;
        }
        g.count = int(g.item.vertexData().size() / 5);
        if (g.geometryDirty || !g.vertices) {
            std::vector<float> vertices; vertices.reserve(size_t(g.count) * 8);
            for (int k = 0; k < g.count; ++k) {
                const auto* p = g.item.vertexData().data() + k * 5;
                const float* n = size_t(k*3+2) < g.item.normalData().size() ? g.item.normalData().data() + k*3 : nullptr;
                vertices.insert(vertices.end(), {p[0], p[1], p[2], p[3], p[4], n ? n[0] : 0.f, n ? n[1] : 0.f, n ? n[2] : 1.f});
            }
            g.vertices.reset(m_rhi->newBuffer(QRhiBuffer::Immutable, QRhiBuffer::VertexBuffer, quint32(vertices.size() * sizeof(float))));
            g.vertices->create(); rub->uploadStaticBuffer(g.vertices.get(), vertices.data());
            g.geometryDirty = false;
        }
        ImageUniforms uniform{};
        std::memcpy(uniform.viewProj, viewProj.constData(), 64);
        std::memcpy(uniform.view, view.constData(), 64);
        std::memcpy(uniform.model, placement.constData(), 64);
        uniform.style[0] = g.item.roughness; uniform.style[1] = g.item.metallic;
        uniform.style[2] = g.item.normalData().empty() ? 0.f : 1.f; uniform.style[3] = g.item.repeat ? 1.f : 0.f;
        uniform.params[0] = opacity; uniform.params[1] = m_camera.projection() == Camera::Projection::Orthographic ? 1.f : 0.f;
        uniform.params[2] = .000002f;
        rub->updateDynamicBuffer(g.uniforms.get(), 0, sizeof(uniform), &uniform);
        haveImages = true;
    }

    std::vector<float> refVerts;
    if ((!m_reference.empty() || groundGrid.on) && m_refPipeline) {
        const float W = float(px.width()), H = float(px.height());
        auto clip = [&](const QVector3D& p) { return viewProj.map(QVector4D(p, 1.f)); };
        // What's flagged `through` (the origin's point and planes) is seen through the model: drawn at the near plane, so
        // nothing hides it. The rest (the origin's axes too) is hidden behind the model.
        const float nearZ = (m_rhi->isClipDepthZeroToOne() ? 0.f : -1.f) + 1e-5f;
        bool through = false;
        auto push = [&](float x, float y, float z, const float* c) {
            refVerts.insert(refVerts.end(), {x, y, through ? nearZ : z, 1.f, c[0], c[1], c[2], c[3]});
        };
        auto rgba = [](const QColor& col, float* c) {
            c[0] = float(col.redF());
            c[1] = float(col.greenF());
            c[2] = float(col.blueF());
            c[3] = float(col.alphaF());
        };
        constexpr float kBias = 2e-4f;
        // Hovered and selected elements in Fusion's highlight blues, a little wider.
        auto state = [&](const std::string& id) {
            if (id.empty())
                return 0;
            if (std::find(m_refSelection.begin(), m_refSelection.end(), id) != m_refSelection.end())
                return 2;
            return id == m_refHover ? 1 : 0;
        };
        const QColor refHover = m_style.referenceHover;
        const QColor refSelect = m_style.referenceSelect;
        auto segment = [&](QVector4D a, QVector4D b, float widthPx, const float* c) {
            const float ax = a.x() / a.w(), ay = a.y() / a.w(), az = a.z() / a.w() - kBias;
            const float bx = b.x() / b.w(), by = b.y() / b.w(), bz = b.z() / b.w() - kBias;
            float dx = (bx - ax) * W / 2, dy = (by - ay) * H / 2;
            const float len = std::hypot(dx, dy);
            if (len < 1e-6f)
                return;
            const float hw = widthPx * dpr / 2;
            const float nx = -dy / len * hw * 2 / W, ny = dx / len * hw * 2 / H;
            push(ax - nx, ay - ny, az, c);
            push(bx - nx, by - ny, bz, c);
            push(bx + nx, by + ny, bz, c);
            push(ax - nx, ay - ny, az, c);
            push(bx + nx, by + ny, bz, c);
            push(ax + nx, ay + ny, az, c);
        };
        // The ground grid first, under the rest.
        const float camD = m_camera.distance(), sceneR = std::max(radius, 1.f);
        const bool persp = m_camera.projection() == Camera::Projection::Perspective;
        const float nearD = persp ? std::max(camD - sceneR, camD * 0.002f) : -(camD + sceneR), farD = camD + sceneR;
        for (const GridPiece& g : gridPieces(groundGrid, m_camera, px, dpr, gridDrawn[1], nearD, farD)) {
            const QVector4D a = clip(g.a), b = clip(g.b);
            if (a.w() <= 1e-6f || b.w() <= 1e-6f)
                continue;
            float c[4];
            rgba(g.color, c);
            segment(a, b, g.width / dpr, c);
        }
        for (const ReferenceQuad& q : m_reference.quads) {
            QVector4D v[4];
            bool ok = true;
            for (int k = 0; k < 4; ++k) {
                v[k] = clip(q.p[k]);
                ok = ok && v[k].w() > 1e-6f;
            }
            if (!ok)
                continue;
            float c[4];
            const int st = state(q.id);
            through = q.through;
            QColor fill = q.fill;
            if (st)
                fill = QColor((st == 2 ? refSelect : refHover).red(), (st == 2 ? refSelect : refHover).green(),
                              (st == 2 ? refSelect : refHover).blue(), std::max(q.fill.alpha(), 70));
            rgba(fill, c);
            for (int k : {0, 1, 2, 0, 2, 3})
                push(v[k].x() / v[k].w(), v[k].y() / v[k].w(), v[k].z() / v[k].w(), c);
        }
        float refPhase = 0;
        QVector3D refPrevEnd;
        bool refJoined = false;
        for (const OverlayLine& l : m_reference.lines) {
            const QVector4D a = clip(l.a), b = clip(l.b);
            if (a.w() <= 1e-6f || b.w() <= 1e-6f)
                continue;
            float c[4];
            const int st = state(l.id);
            through = l.through;
            if (l.knockout > 0 && !st) {
                const float ndcY = (a.y() / a.w() + b.y() / b.w()) / 2, ySign = m_rhi->isYUpInNDC() ? 1.f : -1.f;
                QColor k = canvasAtRow((1.f - ndcY * ySign) * H / 2, H);
                k.setAlphaF(std::clamp(l.knockout, 0.f, 1.f));
                rgba(k, c);
            } else
                rgba(st ? (st == 2 ? refSelect : refHover) : l.color, c);
            const float lw = st ? l.width + 1.f : l.width;
            if (!l.dashed) {
                segment(a, b, lw, c);
                continue;
            }
            // Dashes of 6 px with 4 px gaps, along the projected line, running on from the segment before when they join
            // (circles, arcs, splines as many pieces).
            const float sx = (b.x() / b.w() - a.x() / a.w()) * W / 2, sy = (b.y() / b.w() - a.y() / a.w()) * H / 2;
            const float lenPx = std::hypot(sx, sy) / dpr;
            if (!refJoined || (l.a - refPrevEnd).lengthSquared() > 1e-10f)
                refPhase = 0;
            for (float t = 0; t < lenPx && lenPx > 1e-6f;) {
                const float at = std::fmod(refPhase + t, 10.f);
                if (at < 6.f) {
                    const float t1 = std::min(lenPx, t + (6.f - at));
                    segment(a + (b - a) * (t / lenPx), a + (b - a) * (t1 / lenPx), lw, c);
                    t = t1 + 1e-4f;
                } else {
                    t += 10.f - at;
                }
            }
            refPhase = std::fmod(refPhase + lenPx, 10.f);
            refPrevEnd = l.b;
            refJoined = true;
        }
        for (const OverlayPoint& pt : m_reference.points) {
            const QVector4D v = clip(pt.p);
            if (v.w() <= 1e-6f)
                continue;
            float c[4];
            const int st = state(pt.id);
            through = pt.through;
            rgba(st && pt.outline.alpha() == 0 ? (st == 2 ? refSelect : refHover) : pt.color, c);
            // Lifted towards the eye by a few times its radius, so a point on a face isn't cut in half by it (seen at a
            // slant, the face comes nearer the eye across the disc than its centre is).
            float z = v.z() / v.w() - kBias * 2;
            {
                const QVector3D toEye = m_camera.projection() == Camera::Projection::Orthographic
                                            ? -m_camera.forward()
                                            : (m_camera.eye() - pt.p).normalized();
                const auto [perPixel, perDepth] = m_camera.worldPerPixel();
                const float depth = std::max(QVector3D::dotProduct(pt.p - m_camera.eye(), m_camera.forward()), 1e-3f);
                const float lift = (pt.size * 0.5f + 1.f) * dpr * (perPixel + perDepth * depth) * 4.f;
                const QVector4D lifted = clip(pt.p + toEye * lift);
                if (lifted.w() > 1e-6f)
                    z = std::min(z, lifted.z() / lifted.w());
            }
            const float x = v.x() / v.w(), y = v.y() / v.w();
            const float hx = pt.size * dpr / W, hy = pt.size * dpr / H;
            if (pt.padlock) {
                // Screen-space strokes keep the lock upright and legible at every orbit and zoom.
                const float ySign = m_rhi->isYUpInNDC() ? -1.f : 1.f;
                auto at = [&](float px, float py) { return QVector4D(x + hx * px, y + ySign * hy * py, z, 1.f); };
                auto line = [&](float ax, float ay, float bx, float by) { segment(at(ax, ay), at(bx, by), 1.8f, c); };
                line(-0.65f, -0.05f, 0.65f, -0.05f);
                line(0.65f, -0.05f, 0.65f, 0.9f);
                line(0.65f, 0.9f, -0.65f, 0.9f);
                line(-0.65f, 0.9f, -0.65f, -0.05f);
                line(-0.43f, -0.05f, -0.43f, -0.42f);
                line(0.43f, -0.05f, 0.43f, -0.42f);
                for (int k = 0; k < 12; ++k) {
                    const float a = float(k) * 3.14159265f / 12, b = float(k + 1) * 3.14159265f / 12;
                    line(0.43f * std::cos(a), -0.42f - 0.43f * std::sin(a),
                         0.43f * std::cos(b), -0.42f - 0.43f * std::sin(b));
                }
                line(0, 0.27f, 0, 0.60f);
                continue;
            }
            if (pt.round) {
                constexpr int kSides = 20;
                for (int k = 0; k < kSides; ++k) {
                    const float a0 = float(k) * 6.2831853f / kSides, a1 = float(k + 1) * 6.2831853f / kSides;
                    push(x, y, z, c);
                    push(x + hx * std::cos(a0), y + hy * std::sin(a0), z, c);
                    push(x + hx * std::cos(a1), y + hy * std::sin(a1), z, c);
                }
                continue;
            }
            push(x - hx, y - hy, z, c);
            push(x + hx, y - hy, z, c);
            push(x + hx, y + hy, z, c);
            push(x - hx, y - hy, z, c);
            push(x + hx, y + hy, z, c);
            push(x - hx, y + hy, z, c);
        }
        if (!refVerts.empty()) {
            const quint32 bytes = quint32(refVerts.size() * sizeof(float));
            if (!m_refVbuf || m_refVbuf->size() < bytes) {
                m_refVbuf.reset(m_rhi->newBuffer(QRhiBuffer::Dynamic, QRhiBuffer::VertexBuffer, std::max<quint32>(bytes * 2, 4096)));
                m_refVbuf->create();
            }
            rub->updateDynamicBuffer(m_refVbuf.get(), 0, bytes, refVerts.data());
        }
    }

    if (!outlineIndices.empty()) {
        const quint32 bytes = quint32(outlineIndices.size() * sizeof(uint32_t));
        if (!m_outlineIndices || m_outlineIndices->size() < bytes) {
            m_outlineIndices.reset(m_rhi->newBuffer(QRhiBuffer::Dynamic, QRhiBuffer::IndexBuffer,
                                                   std::max<quint32>(bytes * 2, 4096)));
            m_outlineIndices->create();
        }
        rub->updateDynamicBuffer(m_outlineIndices.get(), 0, bytes, outlineIndices.data());
    }

    auto setPipeline = [&](QRhiGraphicsPipeline* pipeline) {
        cb->setGraphicsPipeline(rt == m_grabRt.get() && !m_grabPipelines.empty()
                                    ? m_grabPipelines.at(pipeline).get() : pipeline);
    };
    cb->beginPass(rt, bgBottom, {1.0f, 0}, rub);
    const QRhiViewport vp(0, 0, float(px.width()), float(px.height()));

    setPipeline(m_bgPipeline.get());
    cb->setViewport(vp);
    cb->setShaderResources();
    cb->draw(3);

    auto drawAll = [&](QRhiGraphicsPipeline* pipeline, const std::vector<Draw>& draws, bool edges, quint32 stencilRef = 0) {
        if (draws.empty())
            return;
        setPipeline(pipeline);
        if (pipeline->flags().testFlag(QRhiGraphicsPipeline::UsesStencilRef))
            cb->setStencilRef(stencilRef);
        cb->setViewport(vp);
        cb->setShaderResources();
        for (const Draw& d : draws) {
            const QRhiCommandBuffer::VertexInput vin[2] = {
                {edges ? d.mesh->edgeVbuf.get() : d.mesh->vbuf.get(), 0},
                {m_instances.get(), quint32(d.firstInstance * sizeof(Instance))}};
            cb->setVertexInput(0, 2, vin, d.outline ? m_outlineIndices.get() : edges ? d.mesh->edgeIbuf.get() : d.mesh->ibuf.get(), 0,
                               QRhiCommandBuffer::IndexUInt32);
            cb->drawIndexed(d.indexCount, d.instanceCount, d.firstIndex);
        }
    };
    size_t batchDrawCalls = 0;   // (each run of a batch a draw: frame_stats' draw_calls counts each)
    if (drawFaces && !batchFaceDraws.empty()) {
        setPipeline(m_batchPipeline.get());
        cb->setViewport(vp);
        cb->setShaderResources();
        for (const BatchDraw& d : batchFaceDraws) {
            const QRhiCommandBuffer::VertexInput vin[2] = {{d.batch->vbuf.get(), 0},
                                                           {m_instances.get(), quint32(d.faceInstance * sizeof(Instance))}};
            cb->setVertexInput(0, 2, vin, d.batch->ibuf.get(), 0, QRhiCommandBuffer::IndexUInt32);
            for (const auto& [first, count] : d.faces)
                cb->drawIndexed(count, 1, first);
            batchDrawCalls += d.faces.size();
            if (!d.tinted.empty()) {
                const QRhiCommandBuffer::VertexInput tint[2] = {{d.batch->vbuf.get(), 0},
                                                                {m_instances.get(), quint32(d.tintInstance * sizeof(Instance))}};
                cb->setVertexInput(0, 2, tint, d.batch->ibuf.get(), 0, QRhiCommandBuffer::IndexUInt32);
                for (const auto& [first, count] : d.tinted)
                    cb->drawIndexed(count, 1, first);
                batchDrawCalls += d.tinted.size();
            }
        }
    }
    if (drawFaces)
        drawAll(m_meshPipeline.get(), faceDraws, false);
    drawAll(m_highlightPipeline.get(), pulledHighlights, false);   // (before the edges: they stay over it)
    if (drawFaces)
        drawAll(m_transparentPipeline.get(), transparentDraws, false);
    if (drawFaces)
        drawAll(m_highlightPipeline.get(), faceColorDraws, false);
    // Finish the surfaces before blending their anti-aliased edges. Edge depth
    // writes used to mask materials across the whole fringe, leaving the plain
    // body color underneath it and turning sloping dark edges into pale steps.
    if (haveImages) {
        setPipeline(m_imagePipeline.get());
        cb->setViewport(vp);
        std::vector<GpuImage*> layers;
        for (auto& [id, g] : m_images) if (g.count && g.srb) layers.push_back(&g);
        std::stable_sort(layers.begin(), layers.end(), [](const auto* a, const auto* b) { return a->item.layer < b->item.layer; });
        for (auto* g : layers) {
            const QRhiCommandBuffer::VertexInput vin(g->vertices.get(), 0);
            cb->setVertexInput(0, 1, &vin);
            cb->setShaderResources(g->srb.get());
            cb->draw(quint32(g->count));
        }
    }
    if (drawEdges) {
        drawAll(m_edgePipeline.get(), edgeDraws, true);
        bool bound = false;
        for (const BatchDraw& d : batchFaceDraws) {
            if (!d.batch->edgeIndexCount)
                continue;
            if (!bound) {
                setPipeline(m_edgePipeline.get());
                cb->setViewport(vp);
                cb->setShaderResources();
                bound = true;
            }
            const QRhiCommandBuffer::VertexInput vin[2] = {{d.batch->edgeVbuf.get(), 0},
                                                           {m_instances.get(), quint32(d.edgeInstance * sizeof(Instance))}};
            cb->setVertexInput(0, 2, vin, d.batch->edgeIbuf.get(), 0, QRhiCommandBuffer::IndexUInt32);
            for (const auto& [first, count] : d.edges)
                cb->drawIndexed(count, 1, first);
            batchDrawCalls += d.edges.size();
        }
    }
    if (!silDraws.empty() && m_silClusters) {
        setPipeline(m_silClusterPipeline.get());
        cb->setViewport(vp);
        for (const SilDraw& d : silDraws) {
            const QRhiCommandBuffer::DynamicOffset dyn(1, d.offset);
            cb->setShaderResources(d.batch ? d.batch->silSrb.get() : d.mesh->silSrb.get(), 1, &dyn);
            const QRhiCommandBuffer::VertexInput vin(m_silInstances.get(), d.first * quint32(2 * sizeof(quint32)));
            cb->setVertexInput(0, 1, &vin);
            cb->draw(6 * cc::kernel::MeshData::kSilClusterMax, d.count);
        }
    } else if (!silDraws.empty()) {
        setPipeline(m_silPipeline.get());
        cb->setViewport(vp);
        quint32 boundOffset = ~0u;
        for (const SilDraw& d : silDraws) {
            if (d.offset != boundOffset) {
                const QRhiCommandBuffer::DynamicOffset dyn(1, d.offset);
                cb->setShaderResources(m_silSrb.get(), 1, &dyn);
                boundOffset = d.offset;
            }
            const QRhiCommandBuffer::VertexInput vin(d.batch ? d.batch->silBuf.get() : d.mesh->silBuf.get(),
                                                     d.first * quint32(12 * sizeof(float)));
            cb->setVertexInput(0, 1, &vin);
            cb->draw(4, d.count);
        }
    }
    if (drawEdges)
        drawAll(m_edgeTransparentPipeline.get(), transparentEdgeDraws, true);
    if (hiddenEdges) {
        drawAll(m_hlEdgeHiddenPipeline.get(), hiddenModelEdges, true);
        setPipeline(m_hlEdgeHiddenPipeline.get());
        cb->setViewport(vp);
        cb->setShaderResources();
        for (const BatchDraw& d : batchFaceDraws) {
            if (!d.batch->edgeIndexCount) continue;
            const QRhiCommandBuffer::VertexInput vin[2] = {{d.batch->edgeVbuf.get(), 0},
                {m_instances.get(), quint32(d.hiddenInstance * sizeof(Instance))}};
            cb->setVertexInput(0, 2, vin, d.batch->edgeIbuf.get(), 0, QRhiCommandBuffer::IndexUInt32);
            for (const auto& [first, count] : d.edges) cb->drawIndexed(count, 1, first);
            batchDrawCalls += d.edges.size();
        }
    }
    drawAll(m_highlightPipeline.get(), faceHighlights, false);
    if (drawFaces && !threadDraws.empty() && m_threadPipeline) {
        setPipeline(m_threadPipeline.get());
        cb->setViewport(vp);
        cb->setShaderResources();
        for (const Draw& d : threadDraws) {
            const QRhiCommandBuffer::VertexInput vin[2] = {{d.mesh->vbuf.get(), 0},
                                                           {m_threadInstances.get(), quint32(d.firstInstance * sizeof(ThreadInstance))}};
            cb->setVertexInput(0, 2, vin, d.mesh->ibuf.get(), 0, QRhiCommandBuffer::IndexUInt32);
            cb->drawIndexed(d.indexCount, d.instanceCount, d.firstIndex);
        }
    }
    // Highlighted edges: where the model hides them (faint), then the halos, then the cores over them.
    drawAll(m_hlEdgeHiddenPipeline.get(), edgeHidden, true);
    drawAll(m_hlEdgePipeline.get(), edgeHalos, true);
    drawAll(m_hlEdgePipeline.get(), edgeHighlights, true);
    // Reference geometry after the highlights: a sketch on a hovered (or selected) face stays
    // seen, its lines and profiles over the face's tint (still hidden behind the model).
    if (!refVerts.empty()) {
        setPipeline(m_refPipeline.get());
        cb->setViewport(vp);
        cb->setShaderResources();
        const QRhiCommandBuffer::VertexInput vin(m_refVbuf.get(), 0);
        cb->setVertexInput(0, 1, &vin);
        cb->draw(quint32(refVerts.size() / 8));
    }
    drawAll(m_onTopDepthPipeline.get(), onTopDraws, false, 2);  // nearest visible surface, and visible coverage
    drawAll(m_previewHiddenPipeline.get(), previewHiddenDraws, false);
    if (drawEdges)
        drawAll(m_previewHiddenEdgePipeline.get(), previewHiddenEdgeDraws, true);
    drawAll(m_onTopPipeline.get(), onTopDraws, false);       // then its nearest surface's colour
    if (drawEdges)
        drawAll(m_edgeOnTopPipeline.get(), onTopEdgeDraws, true);
    if (!overlay.empty()) {
        setPipeline(m_overlayPipeline.get());
        cb->setViewport(vp);
        cb->setShaderResources();
        const QRhiCommandBuffer::VertexInput vin(m_overlay.get(), 0);
        cb->setVertexInput(0, 1, &vin);
        cb->draw(quint32(overlay.size()));
    }
    if (!textVerts.empty()) {
        setPipeline(m_textPipeline.get());
        cb->setViewport(vp);
        cb->setShaderResources();
        const QRhiCommandBuffer::VertexInput vin(m_textVbuf.get(), 0);
        cb->setVertexInput(0, 1, &vin);
        cb->draw(quint32(textVerts.size() / 8));
    }
    if (!hudDraws.empty()) {
        setPipeline(m_hudPipeline.get());
        cb->setViewport(vp);
        const QRhiCommandBuffer::VertexInput vin(m_hudVbuf.get(), 0);
        cb->setVertexInput(0, 1, &vin);
        for (size_t i = 0; i < hudDraws.size(); ++i) {
            cb->setShaderResources(hudDraws[i]->srb.get());
            cb->draw(6, 1, quint32(i * 6), 0);
        }
    }

    cb->endPass(afterPass);

    if (m_refineEnabled && m_benchRemaining == 0) {
        std::vector<uint32_t> visible;
        visible.reserve(items.size() + transparent.size() + batchedObjects);
        for (const Item& it : items) visible.push_back(it.index);
        for (const Item& it : transparent) visible.push_back(it.index);
        for (const BatchUse& u : batchUses)
            for (const auto& [r0, r1] : u.edgeRuns)
                for (uint32_t k = r0; k < r1; ++k)
                    if (const uint32_t m = u.batch->members[k]; boxVisible(planes, m_scene.worldBox(m)))
                        visible.push_back(m);
        requestRefinements(visible);
    }

    m_stats.triangles = drawFaces ? triangles : 0;
    m_stats.objects = items.size() + transparent.size() + batchedObjects;
    m_stats.totalObjects = objects.size();
    m_stats.drawCalls = (drawFaces ? faceDraws.size() + transparentDraws.size() + faceColorDraws.size() + threadDraws.size() : 0) +
                        (drawEdges ? edgeDraws.size() + transparentEdgeDraws.size() + onTopEdgeDraws.size() : 0) +
                        hiddenModelEdges.size() + faceHighlights.size() + edgeHighlights.size() + silDraws.size() + 1 + batchDrawCalls +
                        pulledHighlights.size() + edgeHalos.size() + edgeHidden.size() + onTopDraws.size() * 2 +
                        previewHiddenDraws.size() + (drawEdges ? previewHiddenEdgeDraws.size() : 0);
    m_stats.batches = batchFaceDraws.size();
    m_stats.batchedObjects = batchedObjects;
    m_stats.streaming = streaming;
    m_stats.ownDraws = ownDraws;
    m_stats.gpuMeshes = m_meshes.size();
}

// ---- Close-ups --------------------------------------------------------------------------

void ViewWindow::requestRefinements(const std::vector<uint32_t>& visible)
{
    if (m_secondary)
        return;   // shared scene: the active camera owns refinement requests
    // A mesh looks faceted when its tolerance is more than about half a pixel where it is seen.
    constexpr double kPixels = 0.5;
    constexpr int kMaxJobs = 4;
    const auto [perPixel, perPixelPerDepth] = m_camera.worldPerPixel();
    const QVector3D eye = m_camera.eye(), fwd = m_camera.forward();
    // Finer meshes multiply the triangles: about have / next times as many where a surface curves both ways. A body's not
    // past kBodyTriangles, all of them together not past kAllTriangles (zoomed in close, an orthographic view's column
    // through an assembly had every body in it remeshed down to a micron, millions of triangles each, every frame slower).
    constexpr double kBodyTriangles = 1.5e6, kAllTriangles = 12e6;
    int pending = 0;
    double refinedTriangles = 0;
    for (const auto& [key, r] : m_refined) {
        pending += r.pending > 0;
        if (r.mesh)
            refinedTriangles += double(r.mesh->indices.size() / 3);
    }
    if (refinedTriangles >= kAllTriangles) {
        // Over: the finer meshes of what isn't in view now go (their bodies back to the meshes they came with).
        std::unordered_set<size_t> seen;
        for (uint32_t i : visible)
            if (!m_scene.objects()[i].shape.IsNull())
                seen.insert(std::hash<TopoDS_Shape>{}(m_scene.objects()[i].shape));
        bool dropped = false;
        for (auto it = m_refined.begin(); it != m_refined.end();)
            if (!seen.count(it->first) && it->second.pending <= 0) {
                it = m_refined.erase(it);
                dropped = true;
            } else {
                ++it;
            }
        if (!dropped)
            return;
        useRefinedMeshes(); // textured bodies return to base geometry with their matching finish
        // (Their GPU buffers after this frame's gone: it may still use them.)
        QPointer<ViewWindow> self(this);
        QMetaObject::invokeMethod(this, [self] {
            if (self) {
                self->dropUnusedMeshes();
                emit self->meshesRefined();
                self->requestFrame();
            }
        }, Qt::QueuedConnection);
        return;
    }
    for (uint32_t i : visible) {
        if (pending >= kMaxJobs)
            return;
        const SceneObject& o = m_scene.objects()[i];
        if (o.shape.IsNull() || !o.mesh || o.mesh->deflection <= 0)
            continue;
        const auto& wb = m_scene.worldBox(i);
        const QVector3D c(0.5f * (wb.lo.x + wb.hi.x), 0.5f * (wb.lo.y + wb.hi.y), 0.5f * (wb.lo.z + wb.hi.z));
        const float radius = 0.5f * cc::kernel::length(wb.hi - wb.lo);
        const float nearest = std::max(QVector3D::dotProduct(c - eye, fwd) - radius, 1e-3f);
        const double wanted = kPixels * (perPixel + perPixelPerDepth * nearest);
        const double have = o.mesh->deflection;
        if (have <= 2.0 * wanted)
            continue;
        // Halve the tolerance (up to 3 times per step), but never below a micron.
        const int steps = std::clamp(int(std::ceil(std::log2(have / wanted))), 1, 3);
        const double triangles = double(o.mesh->indices.size() / 3);
        const double next = std::max({have / double(1 << steps), 1e-3, have * triangles / kBodyTriangles});
        if (next >= have * 0.99)
            continue;
        const size_t key = std::hash<TopoDS_Shape>{}(o.shape);
        Refined& r = m_refined[key];
        if (r.pending > 0 || (r.mesh && r.mesh->deflection <= next * 1.01))
            continue;
        r.shape = o.shape;
        r.pending = next;
        ++pending;
        QPointer<ViewWindow> self(this);
        const TopoDS_Shape shape = o.shape;
        QThreadPool::globalInstance()->start([self, key, shape, next] {
            cc::kernel::TessellationParams tp;
            tp.linearDeflection = next;
            tp.angularDeflection = 0.2;
            auto mesh = std::make_shared<cc::kernel::MeshData>(cc::kernel::tessellateCopy(shape, tp));
            mesh->buildPickData();
            std::shared_ptr<const cc::kernel::MeshData> done = std::move(mesh);
            QMetaObject::invokeMethod(self, [self, key, next, done] {
                if (self)
                    self->applyRefined(key, next, done);
            }, Qt::QueuedConnection);
        });
    }
}

void ViewWindow::applyRefined(size_t key, double deflection, std::shared_ptr<const cc::kernel::MeshData> mesh)
{
    auto it = m_refined.find(key);
    if (it == m_refined.end())
        return;   // the shape left the scene meanwhile
    Refined& r = it->second;
    if (r.pending == deflection)
        r.pending = 0;
    if (mesh && !mesh->empty() && (!r.mesh || mesh->deflection < r.mesh->deflection))
        r.mesh = std::move(mesh);
    useRefinedMeshes();
    emit meshesRefined();
    dropUnusedMeshes();
    requestFrame();
}

std::vector<SceneObject> ViewWindow::pictureObjects() const
{
    auto objects = m_scene.objects();
    for (size_t i = 0; i < objects.size(); ++i) {
        SceneObject& o = objects[i];
        if (o.shape.IsNull() || !o.mesh)
            continue;
        if (m_scene.baseMesh(i)) o.mesh = m_scene.baseMesh(i);
        auto it = m_refined.find(std::hash<TopoDS_Shape>{}(o.shape));
        if (it == m_refined.end() || !it->second.mesh || !it->second.shape.IsEqual(o.shape))
            continue;
        if (it->second.mesh->deflection < o.mesh->deflection)
            o.mesh = it->second.mesh;
    }
    return objects;
}

void ViewWindow::useRefinedMeshes()
{
    const auto desired = pictureObjects();
    for (size_t i = 0; i < desired.size(); ++i) {
        const auto& o = desired[i];
        auto mesh = o.mesh;
        // Only retain a prepared pair for the SAME B-rep. Geometry edits must
        // never display an old shape merely because its body ID was reused.
        const auto prepared = m_preparedImageMeshes.find(o.id);
        if (!o.shape.IsNull() && prepared != m_preparedImageMeshes.end() &&
            prepared->second.shape.IsEqual(o.shape))
            mesh = prepared->second.mesh;
        if (mesh && mesh != m_scene.objects()[i].mesh)
            m_scene.setMesh(i, std::move(mesh));
    }
}

// ---- Selection -------------------------------------------------------------------------

namespace {

// The point of a screen segment nearest to p, and how far (all in one space).
double toSegment(QPointF p, QPointF a, QPointF b, double& t)
{
    const QPointF ab = b - a;
    const double len2 = ab.x() * ab.x() + ab.y() * ab.y();
    t = len2 > 0 ? std::clamp(((p.x() - a.x()) * ab.x() + (p.y() - a.y()) * ab.y()) / len2, 0.0, 1.0) : 0.0;
    const QPointF q = a + ab * t;
    return std::hypot(q.x() - p.x(), q.y() - p.y());
}

bool startsWith(const std::string& s, const char* p) { return s.rfind(p, 0) == 0; }

} // namespace

const std::vector<PickHit>& ViewWindow::pickList(QPointF logical) const
{
    const qreal dpr = devicePixelRatio();
    PickCache& c = m_pickCache;
    const QMatrix4x4 view = m_camera.view(), proj = m_camera.projectionMatrix(1.f);
    if (c.valid && c.at == logical && c.view == view && c.proj == proj && c.viewport == m_camera.viewport() &&
        c.scene == m_scene.version() && c.reference == m_refVersion && c.dpr == dpr)
        return c.hits;
    c.at = logical;
    c.view = view;
    c.proj = proj;
    c.viewport = m_camera.viewport();
    c.scene = m_scene.version();
    c.reference = m_refVersion;
    c.dpr = dpr;
    c.valid = true;
    c.hits.clear();

    const QPointF at = logical * dpr;
    QVector3D origin, dir;
    m_camera.rayAt(at, origin, dir);
    float front = std::numeric_limits<float>::infinity();
    std::vector<PickHit> model = m_scene.pickAll(m_camera, at, float(dpr), &front);
    // Reference geometry belongs to no one body: the scene's slack (a sketch on a face, a plane through one).
    const auto box = m_scene.bounds();
    const float diag = box.empty() ? 100.f : cc::kernel::length(box.hi - box.lo);
    const float slack = 4.f * 0.0015f * diag;
    // What's drawn through the model (the origin's point and planes) picks through it too; the rest is hidden behind it.
    std::unordered_set<std::string> seenThrough;
    for (const OverlayPoint& p : m_reference.points)
        if (p.through)
            seenThrough.insert(p.id);
    for (const OverlayLine& l : m_reference.lines)
        if (l.through)
            seenThrough.insert(l.id);
    for (const ReferenceQuad& q : m_reference.quads)
        if (q.through)
            seenThrough.insert(q.id);
    auto through = [&](const std::string& id) { return seenThrough.count(id) > 0; };
    auto screen = [&](const QVector3D& p, QPointF& s) {
        if (!m_camera.project(p, s))
            return false;
        s /= dpr;
        return true;
    };
    struct Scored {
        PickHit hit;
        double key;
        double area = 0;
    };
    // Each id once, at its best.
    auto offer = [](std::vector<Scored>& to, Scored s) {
        for (Scored& o : to)
            if (o.hit.ref == s.hit.ref) {
                if (s.key < o.key)
                    o = std::move(s);
                return;
            }
        to.push_back(std::move(s));
    };
    std::vector<Scored> handles, sketchPoints, points, originPoint, curves, axes, profiles, planes;
    std::unordered_map<std::string, double> profileArea;
    for (const OverlayPoint& p : m_reference.points) {
        QPointF s;
        if (p.id.empty() || !screen(p.p, s))
            continue;
        const double d = std::hypot(s.x() - logical.x(), s.y() - logical.y());
        if (d > std::max<double>(kPickPointPx, p.size / 2 + 2))
            continue;
        PickHit h;
        h.ref = p.id;
        h.point = p.p;
        h.depth = QVector3D::dotProduct(p.p - origin, dir);
        h.pixels = float(d);
        h.kind = startsWith(p.id, "handle:") ? HitKind::Handle : startsWith(p.id, "sketch:") ? HitKind::SketchPoint : HitKind::Point;
        offer(h.kind == HitKind::Handle ? handles : h.kind == HitKind::SketchPoint ? sketchPoints : p.id == "origin:O" ? originPoint : points,
              {h, d});
    }
    for (const OverlayLine& l : m_reference.lines) {
        QPointF a, b;
        if (l.id.empty() || !screen(l.a, a) || !screen(l.b, b))
            continue;
        double t = 0;
        const double d = toSegment(logical, a, b, t);
        const bool sketch = startsWith(l.id, "sketch:");
        if (d > (sketch ? kPickCurvePx : kPickAxisPx))
            continue;
        PickHit h;
        h.ref = l.id;
        h.kind = sketch ? HitKind::SketchCurve : HitKind::Axis;
        h.point = l.a + (l.b - l.a) * float(t);
        h.depth = QVector3D::dotProduct(h.point - origin, dir);
        h.pixels = float(d);
        // A plane seen edge-on has no interior hit. Its boundary still
        // belongs to the plane, including in plane-only selection fields.
        if (l.id == "origin:XY" || l.id == "origin:XZ" || l.id == "origin:YZ" || startsWith(l.id, "plane:")) {
            h.kind = HitKind::Plane;
            offer(planes, {h, h.depth + slack});
            continue;
        }
        // Prefer a solid line over a construction line at the same pixel.
        offer(sketch ? curves : axes, {h, d - 0.75 * double(l.width) + (l.dashed ? 0.5 : 0.0)});
    }
    for (const ReferenceQuad& q : m_reference.quads) {
        if (q.id.empty())
            continue;
        const QVector3D n = QVector3D::crossProduct(q.p[1] - q.p[0], q.p[3] - q.p[0]).lengthSquared() > 0
                                ? QVector3D::crossProduct(q.p[1] - q.p[0], q.p[3] - q.p[0])
                                : QVector3D::crossProduct(q.p[1] - q.p[0], q.p[2] - q.p[0]);
        const float den = QVector3D::dotProduct(n, dir);
        if (std::abs(den) < 1e-12f)
            continue;
        const float t = QVector3D::dotProduct(q.p[0] - origin, n) / den;
        if (t < 0)
            continue;
        const QVector3D hit = origin + dir * t;
        bool inside = true;
        for (int k = 0; k < 4 && inside; ++k) {
            const QVector3D e = q.p[(k + 1) % 4] - q.p[k];
            inside = QVector3D::dotProduct(QVector3D::crossProduct(e, hit - q.p[k]), n) >= 0;
        }
        const bool profile = startsWith(q.id, "profile:");
        if (profile)   // (each a triangle: its area, to put the smallest region first)
            profileArea[q.id] += 0.5 * double(QVector3D::crossProduct(q.p[1] - q.p[0], q.p[2] - q.p[0]).length());
        if (!inside)
            continue;
        PickHit h;
        h.ref = q.id;
        h.kind = profile ? HitKind::Profile : HitKind::Plane;
        h.point = hit;
        h.depth = t;
        // A profile is pulled towards the eye (it beats the face it lies on), a plane pushed back (a face on it beats it).
        const float depth = profile && q.through ? std::min(t, front) : t;
        offer(profile ? profiles : planes, {h, profile ? depth - slack : depth + slack});
    }
    for (Scored& s : profiles)
        s.area = profileArea[s.hit.ref];
    // Plane-only fields expose reference planes through solids. Otherwise their actual depth,
    // including the origin planes, determines whether a model face hides them.
    for (auto* group : {&handles, &sketchPoints, &points, &originPoint, &curves, &axes})
        for (Scored& s : *group)
            s.hit.hidden = !through(s.hit.ref) && !m_scene.seen(m_camera, s.hit.point, slack);
    for (Scored& s : profiles)
        s.hit.hidden = !through(s.hit.ref) && s.hit.depth > front + slack;
    for (Scored& s : planes)
        s.hit.hidden = !m_referencePlanesFirst && s.hit.depth > front + slack;
    for (auto* group : {&handles, &sketchPoints, &points, &originPoint, &curves, &axes})
        std::stable_sort(group->begin(), group->end(), [](const Scored& a, const Scored& b) {
            return a.hit.hidden != b.hit.hidden ? !a.hit.hidden : a.key < b.key;
        });

    // Surfaces by depth: profiles (smallest first), faces, planes.
    std::sort(profiles.begin(), profiles.end(), [](const Scored& a, const Scored& b) { return a.area < b.area; });
    std::vector<Scored> surfaces = profiles;
    for (const PickHit& h : model)
        if (h.kind == HitKind::Face)
            surfaces.push_back({h, h.depth});
    if (!m_referencePlanesFirst)
        surfaces.insert(surfaces.end(), planes.begin(), planes.end());
    // (Keys of one plane differ by rounding only: they're the same depth, the smallest region first.)
    const double grain = std::max(1e-9, double(slack) * 1e-3);
    std::stable_sort(surfaces.begin(), surfaces.end(), [grain](const Scored& a, const Scored& b) {
        if (a.hit.hidden != b.hit.hidden)
            return !a.hit.hidden;
        return std::llround(a.key / grain) < std::llround(b.key / grain);
    });

    auto take = [&](const std::vector<Scored>& g) {
        for (const Scored& s : g)
            c.hits.push_back(s.hit);
    };
    if (m_referencePlanesFirst) {
        std::stable_sort(planes.begin(), planes.end(), [](const Scored& a, const Scored& b) { return a.hit.depth < b.hit.depth; });
        take(planes);
    }
    take(handles);
    take(sketchPoints);
    take(points);
    take(curves);
    for (const PickHit& h : model)
        if (h.kind == HitKind::Vertex)
            c.hits.push_back(h);
    for (const PickHit& h : model)
        if (h.kind == HitKind::Edge)
            c.hits.push_back(h);
    take(originPoint);
    take(axes);
    take(surfaces);
    return c.hits;
}

void ViewWindow::setReferencePlanePriority(bool enabled)
{
    if (m_referencePlanesFirst == enabled)
        return;
    m_referencePlanesFirst = enabled;
    m_pickCache.valid = false;
    m_lastClick.hit.reset();
}

void ViewWindow::setPickContext(PickContext accept)
{
    m_pickContext = std::move(accept);
    m_lastClick.hit.reset();
    m_pendingPartPick.reset();
    m_clickTime.invalidate();
}

bool ViewWindow::defaultAccept(PickHit& hit) const
{
    if (!hit.model())
        return !m_referenceFilter || m_referenceFilter(hit.ref);
    switch (hit.kind) {
    case HitKind::Vertex: return m_filter.vertices;
    case HitKind::Edge: return m_filter.edges;
    case HitKind::Face:
        if (m_bodiesFirst && m_filter.bodies && hit.item.kind == PickKind::Face) {   // (an assembly's: the part's body)
            hit.item = {hit.item.object, PickKind::Body, -1};
            return true;
        }
        if (m_filter.faces && hit.item.kind == PickKind::Face)
            return true;
        if (m_filter.bodies) {   // (a face stands for its body)
            hit.item = {hit.item.object, PickKind::Body, -1};
            return true;
        }
        return false;
    default: return false;
    }
}

bool ViewWindow::accepts(PickHit& hit) const
{
    return m_pickContext ? m_pickContext(hit) : defaultAccept(hit);
}

std::optional<PickHit> ViewWindow::candidateAt(QPointF logical) const
{
    const std::vector<PickHit> hits = pickList(logical);   // (a copy: a context may pick elsewhere meanwhile)
    for (const PickHit& h : hits) {
        if (h.hidden)
            continue;
        PickHit c = h;
        if (accepts(c))
            return c;
    }
    return std::nullopt;
}

PickResult ViewWindow::modelCandidateAt(QPointF logical) const
{
    PickResult r;
    const std::vector<PickHit> hits = pickList(logical);
    for (const PickHit& h : hits) {
        if (h.hidden || !h.model())
            continue;
        PickHit c = h;
        if (!accepts(c) || !c.model())
            continue;
        r.item = c.item;
        r.objectIndex = c.objectIndex;
        r.point = c.point;
        r.distance = c.depth;
        break;
    }
    return r;
}

std::vector<PickHit> ViewWindow::selectOtherList(QPointF logical) const
{
    const std::vector<PickHit> hits = pickList(logical);
    std::vector<PickHit> sketch, profiles, planes, axes;
    struct Group {
        int object;
        float depth;
        std::vector<PickHit> items;
    };
    std::vector<Group> bodies;
    std::vector<PickHit> all;
    auto taken = [&](const PickHit& h) {
        return std::any_of(all.begin(), all.end(), [&](const PickHit& o) { return o.sameTarget(h); });
    };
    std::map<HitKind, int> count;
    auto add = [&](std::vector<PickHit>& to, const PickHit& h) {
        if (taken(h) || ++count[h.kind] > 20)
            return false;
        all.push_back(h);
        to.push_back(h);
        return true;
    };
    for (const PickHit& h : hits) {
        PickHit c = h;
        if (!accepts(c))
            continue;
        switch (c.kind) {
        case HitKind::Handle:
        case HitKind::SketchPoint:
        case HitKind::Point:
        case HitKind::SketchCurve: add(sketch, c); break;
        case HitKind::Profile: add(profiles, c); break;
        case HitKind::Plane: add(planes, c); break;
        case HitKind::Axis: add(axes, c); break;
        default: {
            auto g = std::find_if(bodies.begin(), bodies.end(), [&](const Group& x) { return x.object == c.objectIndex; });
            if (g == bodies.end()) {
                bodies.push_back({c.objectIndex, c.depth, {}});
                g = bodies.end() - 1;
            }
            g->depth = std::min(g->depth, c.depth);
            add(g->items, c);
        }
        }
    }
    // Each body nearest first: its vertices, edges, face, then the body (when the context takes one).
    std::stable_sort(bodies.begin(), bodies.end(), [](const Group& a, const Group& b) { return a.depth < b.depth; });
    std::vector<PickHit> out = sketch;
    for (Group& g : bodies) {
        std::stable_sort(g.items.begin(), g.items.end(), [](const PickHit& a, const PickHit& b) { return int(a.kind) < int(b.kind); });
        out.insert(out.end(), g.items.begin(), g.items.end());
        if (g.items.empty() || std::any_of(g.items.begin(), g.items.end(), [](const PickHit& h) { return h.item.kind == PickKind::Body; }))
            continue;
        PickHit body = g.items.back();
        body.kind = HitKind::Face;
        body.item = {body.item.object, PickKind::Body, -1};
        if (accepts(body) && body.item.kind == PickKind::Body && !taken(body)) {
            all.push_back(body);
            out.push_back(body);
        }
    }
    out.insert(out.end(), profiles.begin(), profiles.end());
    out.insert(out.end(), planes.begin(), planes.end());
    out.insert(out.end(), axes.begin(), axes.end());
    return out;
}

void ViewWindow::selectHit(const std::optional<PickHit>& hit, Qt::KeyboardModifiers modifiers)
{
    m_pendingPartPick.reset();
    if (!(modifiers & (Qt::ControlModifier | Qt::ShiftModifier)))
        m_selectedParts.clear();
    const bool ctrl = modifiers & Qt::ControlModifier, shift = modifiers & Qt::ShiftModifier;
    bool refChanged = false;
    if (!hit) {
        if (!ctrl && !shift) {
            m_scene.selection.clear();
            refChanged = !m_refSelection.empty();
            m_refSelection.clear();
        }
    } else if (hit->model()) {
        auto& sel = m_scene.selection;
        auto it = std::find(sel.begin(), sel.end(), hit->item);
        if (ctrl) {   // toggles
            if (it != sel.end())
                sel.erase(it);
            else
                sel.push_back(hit->item);
        } else if (shift) {   // adds
            if (it == sel.end())
                sel.push_back(hit->item);
        } else {
            sel = {hit->item};
            refChanged = !m_refSelection.empty();
            m_refSelection.clear();
        }
    } else {
        auto it = std::find(m_refSelection.begin(), m_refSelection.end(), hit->ref);
        refChanged = true;
        if (ctrl) {
            if (it != m_refSelection.end())
                m_refSelection.erase(it);
            else
                m_refSelection.push_back(hit->ref);
        } else if (shift) {
            if (it == m_refSelection.end())
                m_refSelection.push_back(hit->ref);
        } else {
            m_refSelection = {hit->ref};
            m_scene.selection.clear();
        }
    }
    if (refChanged && m_refInput)
        m_refInput->referenceSelectionChanged();
    emit selectionChanged();
    requestFrame();
}

std::vector<ViewWindow::PartSelection> ViewWindow::selectedParts() const
{
    std::unordered_set<std::string> bodies;
    for (const auto& item : m_scene.selection)
        if (item.kind == PickKind::Body)
            bodies.insert(item.object);
    std::vector<PartSelection> out;
    for (const auto& part : m_selectedParts)
        if (!part.bodies.empty() && std::all_of(part.bodies.begin(), part.bodies.end(), [&](const auto& b) { return bodies.count(b); }))
            out.push_back(part);
    return out;
}

ViewWindow::SelectionSnapshot ViewWindow::selectionSnapshot() const
{
    return {m_scene.selection, m_refSelection, selectedParts()};
}

void ViewWindow::restoreSelection(const SelectionSnapshot& snapshot)
{
    const bool refsChanged = m_refSelection != snapshot.references;
    m_scene.selection = snapshot.model;
    m_refSelection = snapshot.references;
    m_selectedParts = snapshot.parts;
    if (refsChanged && m_refInput)
        m_refInput->referenceSelectionChanged();
}

void ViewWindow::selectItems(const std::vector<SelectionItem>& items, Qt::KeyboardModifiers modifiers)
{
    const bool ctrl = modifiers & Qt::ControlModifier, shift = modifiers & Qt::ShiftModifier;
    auto& selection = m_scene.selection;
    const bool remove = ctrl && std::all_of(items.begin(), items.end(), [&](const auto& item) {
        return std::find(selection.begin(), selection.end(), item) != selection.end();
    });
    if (!ctrl && !shift) {
        selection.clear();
        m_selectedParts.clear();
        const bool refsChanged = !m_refSelection.empty();
        m_refSelection.clear();
        if (refsChanged && m_refInput)
            m_refInput->referenceSelectionChanged();
    }
    for (const auto& item : items) {
        const auto it = std::find(selection.begin(), selection.end(), item);
        if (remove) {
            if (it != selection.end())
                selection.erase(it);
        } else if (it == selection.end()) {
            selection.push_back(item);
        }
    }
    m_selectedParts = selectedParts();
}

void ViewWindow::selectPart(const PartSelection& part, Qt::KeyboardModifiers modifiers)
{
    m_pendingPartPick.reset();
    std::vector<SelectionItem> items;
    for (const auto& object : part.bodies)
        if (m_scene.indexOf(object) >= 0)
            items.push_back({object, PickKind::Body, -1});
    selectItems(items, modifiers);
    std::erase_if(m_selectedParts, [&](const auto& p) { return p.key == part.key; });
    m_selectedParts.push_back(part);
    m_selectedParts = selectedParts();
    emit selectionChanged();
    requestFrame();
}

void ViewWindow::resetPicking(bool keepParts)
{
    m_pendingPartPick.reset();
    m_clickTime.invalidate();
    m_lastClick.hit.reset();
    if (!keepParts)
        m_selectedParts.clear();
    m_doubleRelease = false;
}

void ViewWindow::retryPartPick()
{
    if (!m_pendingPartPick || !m_partPicker)
        return;
    const auto pending = *m_pendingPartPick;
    if (!m_bodiesFirst || m_input || m_pickContext || pending.expected != m_scene.selection || pending.references != m_refSelection) {
        m_pendingPartPick.reset();
        return;
    }
    const auto part = m_partPicker(pending.object);
    if (part.pending)
        return;
    m_pendingPartPick.reset();
    if (part.bodies.empty())
        return;
    restoreSelection(pending.before);
    selectPart(part, pending.modifiers);
    m_afterClick = m_scene.selection;
    m_afterClickRefs = m_refSelection;
}

void ViewWindow::clickSelect(QPointF logical, Qt::KeyboardModifiers mods)
{
    m_beforeClick = selectionSnapshot();
    m_clickAt = logical;
    m_clickView = m_camera.view();
    m_clickTime.start();
    m_pendingPartPick.reset();
    std::optional<PickHit> hit = candidateAt(logical);
    // Part clicks are stable at the front body: cycling through individual bodies here defeats part selection and the
    // first half of a double-click. Select Other still gives deliberate access to geometry behind it.
    if (hit && hit->model() && hit->item.kind == PickKind::Body && m_bodiesFirst && !m_input && !m_pickContext && m_partPicker) {
        const auto part = m_partPicker(hit->item.object);
        if (!part.bodies.empty() && !part.pending)
            selectPart(part, mods);
        else {
            if (part.pending) {
                selectItems({hit->item}, mods);
                m_pendingPartPick = PendingPartPick{hit->item.object, mods, m_beforeClick, m_scene.selection, m_refSelection};
                emit selectionChanged();
                requestFrame();
            } else {
                selectHit(hit, mods);
            }
        }
        m_afterClick = m_scene.selection;
        m_afterClickRefs = m_refSelection;
        m_lastClick.hit.reset();
        return;
    }
    const bool plain = !m_referencePlanesFirst && !(mods & (Qt::ControlModifier | Qt::ShiftModifier));
    const std::vector<PickHit> list = plain ? selectOtherList(logical) : std::vector<PickHit>{};
    // Clicked again on the spot (SolidCraft's 4 px), nothing changed (the view, what's there), what it took still the
    // selection: the next thing there, in Select Other's order.
    auto same = [](const std::vector<PickHit>& a, const std::vector<PickHit>& b) {
        return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](const PickHit& x, const PickHit& y) { return x.sameTarget(y); });
    };
    if (plain && m_lastClick.hit && std::hypot(logical.x() - m_lastClick.at.x(), logical.y() - m_lastClick.at.y()) <= kCycleSlopPx &&
        m_lastClick.view == m_camera.view() && same(list, m_lastClick.list)) {
        const PickHit& was = *m_lastClick.hit;
        const bool still = was.model() ? (m_scene.selection.size() == 1 && m_scene.selection[0] == was.item && m_refSelection.empty())
                                       : (m_refSelection.size() == 1 && m_refSelection[0] == was.ref && m_scene.selection.empty());
        if (still) {
            auto it = std::find_if(list.begin(), list.end(), [&](const PickHit& h) { return h.sameTarget(was); });
            if (it != list.end() && list.size() > 1)
                hit = (std::next(it) == list.end()) ? list.front() : *std::next(it);
        }
    }
    selectHit(hit, mods);
    m_lastClick.at = logical;
    m_lastClick.list = list;
    m_lastClick.view = m_camera.view();
    m_lastClick.hit = plain ? hit : std::nullopt;
    m_afterClick = m_scene.selection;
    m_afterClickRefs = m_refSelection;
}

void ViewWindow::setHoverTo(const std::optional<PickHit>& c)
{
    const std::string ref = c && !c->model() ? c->ref : std::string();
    if (ref != m_refHover) {
        m_refHover = ref;
        if (m_refInput)
            m_refInput->referenceHoverChanged(ref);
        requestFrame();
    }
    std::optional<SelectionItem> next;
    if (c && c->model())
        next = c->item;
    if (next != m_scene.hover) {
        m_scene.hover = next;
        emit hoverChanged();
        requestFrame();
    }
    refreshCursor();
}

void ViewWindow::showHover(const std::optional<PickHit>& hit)
{
    if (hit)
        setHoverTo(hit);
    else
        clearHover();
}

void ViewWindow::updateHover(QPointF logicalPos)
{
    // What a click would take there, as it would take it (the one rule: hover never lies).
    setHoverTo(candidateAt(logicalPos));
}

void ViewWindow::clearHover()
{
    if (!m_refHover.empty()) {
        m_refHover.clear();
        if (m_refInput)
            m_refInput->referenceHoverChanged({});
        requestFrame();
    }
    if (m_scene.hover) {
        m_scene.hover.reset();
        emit hoverChanged();
        requestFrame();
    }
    refreshCursor();
}

// ---- Navigation and mouse --------------------------------------------------------------

ViewWindow::Drag ViewWindow::dragFor(Qt::KeyboardModifiers mods) const
{
    if (m_navStyle == NavigationStyle::SolidWorks) {
        if (mods & Qt::ControlModifier) return Drag::Pan;
        if (mods & Qt::ShiftModifier) return Drag::Zoom;
        return Drag::Orbit;
    }
    return (mods & Qt::ShiftModifier) ? Drag::Orbit : Drag::Pan;
}

QVector3D ViewWindow::orbitPivotAt(QPointF logical) const
{
    // Fusion's: the model's surface under the cursor (what hides, a section's cap, included: it's what's seen there).
    const float dpr = float(devicePixelRatio());
    const QPointF device = logical * dpr;
    float front = std::numeric_limits<float>::infinity();
    (void)m_scene.pickAll(m_camera, device, dpr, &front);
    if (std::isfinite(front)) {
        QVector3D o, d;
        m_camera.rayAt(device, o, d);
        return o + d * front;
    }
    // Off the model: the middle of what's shown (never empty space far behind it); with nothing shown, where it last was.
    const auto b = viewBounds();
    if (!b.empty()) {
        const QVector3D centre = 0.5f * (QVector3D(b.lo.x, b.lo.y, b.lo.z) + QVector3D(b.hi.x, b.hi.y, b.hi.z));
        QPointF at;
        const QSize vp = m_camera.viewport();
        if (m_camera.project(centre, at) && QRectF(0, 0, vp.width(), vp.height()).contains(at))
            return centre;
        // Zoomed in past it (the model's middle off the screen or behind the eye: orbiting about it swung the close-up
        // away): about the model under the middle of the view, else the target.
        const QPointF mid(0.5 * vp.width(), 0.5 * vp.height());
        const float t = m_scene.frontDepth(m_camera, mid);
        if (std::isfinite(t)) {
            QVector3D o, d;
            m_camera.rayAt(mid, o, d);
            return o + d * t;
        }
        return m_camera.target();
    }
    return m_hasPivot ? m_pivot : m_camera.target();
}

void ViewWindow::targetSurfaceAt(QPointF logical)
{
    if (m_camera.projection() != Camera::Projection::Perspective)
        return;   // (orthographic: the depth changes nothing a wheel or pan does)
    const QPointF device = logical * devicePixelRatio();
    const float t = m_scene.frontDepth(m_camera, device);
    if (!std::isfinite(t))
        return;
    QVector3D o, d;
    m_camera.rayAt(device, o, d);
    m_camera.setTargetDepth(t * QVector3D::dotProduct(d, m_camera.forward()));
}

void ViewWindow::startOrbit(QPointF logical)
{
    m_pivot = orbitPivotAt(logical);
    m_hasPivot = m_orbiting = true;
    // A small marker on it while orbiting: a dot in a light rim, over everything.
    m_pivotOverlay = {};
    OverlayPoint p;
    p.p = m_pivot;
    p.color = m_style.orbitPivot;
    p.outline = m_style.orbitPivotRim;
    p.outlineWidth = 1.5f;
    p.size = 9.f;
    p.round = true;
    p.through = true;
    m_pivotOverlay.points.push_back(p);
    mergeOverlays();
}

void ViewWindow::endOrbit()
{
    if (!m_orbiting)
        return;
    m_orbiting = false;
    m_pivotOverlay = {};
    mergeOverlays();
}

namespace {
std::atomic<bool> g_simulatingUser{false};
} // namespace

bool ViewWindow::userInput(const QEvent* e)
{
    return e && (e->spontaneous() || g_simulatingUser.load(std::memory_order_relaxed));
}

void ViewWindow::setSimulatingUser(bool on)
{
    g_simulatingUser = on;
}

void ViewWindow::forwardInput(QEvent* event, const QEvent* source)
{
    const bool before = g_simulatingUser.exchange(userInput(source));
    QCoreApplication::sendEvent(this, event);
    g_simulatingUser = before;
}

void ViewWindow::setNavigationOnly(bool on)
{
    if (on == m_navOnly)
        return;
    m_navOnly = on;
    if (on) {
        m_holdTimer->stop();   // (no Select Other coming up for a press from before)
        return;
    }
    // A button pressed before and let go while the view only navigated: its release, now, where it was let go.
    const Qt::MouseButtons dropped = m_releasesDropped;
    m_releasesDropped = {};
    for (const Qt::MouseButton b : {Qt::LeftButton, Qt::RightButton}) {
        if (!(dropped & b))
            continue;
        QMouseEvent ev(QEvent::MouseButtonRelease, m_droppedAt, m_droppedAt, mapToGlobal(m_droppedAt), b, Qt::NoButton, m_droppedMods);
        mouseReleaseEvent(&ev);
    }
}

void ViewWindow::navigate(QPointF pos, Qt::KeyboardModifiers mods, bool tellInput)
{
    const qreal dpr = devicePixelRatio();
    // Pressing or releasing a modifier mid-drag switches mode, as in Fusion and SolidWorks.
    if (!m_navLeft)
        m_drag = dragFor(mods);
    if (m_drag == Drag::Orbit && !m_orbiting)
        startOrbit(m_lastMouse);   // (orbiting from here: about what's under the cursor now)
    else if (m_drag != Drag::Orbit && m_orbiting)
        endOrbit();
    switch (m_drag) {
    case Drag::Orbit: m_camera.orbitAbout(m_pivot, pos - m_lastMouse); break;
    case Drag::Pan: m_camera.pan(m_lastMouse * dpr, pos * dpr); break;
    case Drag::Zoom: {
        // Drag up = zoom in (wheel-forward equivalent), about where the drag started.
        float steps = float(m_lastMouse.y() - pos.y()) / 40.f;
        if (m_invertZoom) steps = -steps;
        m_camera.zoomAt(m_dragAnchor, steps);
        break;
    }
    case Drag::None: break;
    }
    m_lastMouse = pos;
    refreshCursor();
    if (tellInput && m_input)
        m_input->cursorMoved(pos);
    requestFrame();
}

void ViewWindow::mousePressEvent(QMouseEvent* e)
{
    if (e->button() == Qt::LeftButton)
        m_doubleRelease = false;
    if (navOnly(e) && e->button() != Qt::MiddleButton) {
        e->accept();   // (only navigating: nothing else is taken)
        return;
    }
    if (navOnly(e))
        ++m_navEvents;
    m_pressed |= e->button();
    requestActivate();   // keyboard (Esc, F6, Home) follows the mouse into the view
    // (The middle button always pans / orbits, even started on a HUD: a jog's ring, the cube.)
    if (m_drag == Drag::None && !m_leftDown && (m_hudCapture || e->button() != Qt::MiddleButton)) {
        if (HudInput* h = m_hudCapture ? m_hudCapture : hudAt(e->position())) {
            m_hudCapture = h;
            h->hudPress(e);
            e->accept();
            return;
        }
    }
    if (e->button() == Qt::MiddleButton || (e->button() == Qt::LeftButton && m_navTool != NavigationTool::Select)) {
        m_flying = false;   // grabbing the view stops a transition where it is
        m_navLeft = e->button() == Qt::LeftButton;
        m_drag = !m_navLeft ? dragFor(e->modifiers()) : m_navTool == NavigationTool::Orbit ? Drag::Orbit
                                             : m_navTool == NavigationTool::Pan ? Drag::Pan : Drag::Zoom;
        m_lastMouse = e->position();
        m_dragAnchor = e->position() * devicePixelRatio();
        clearHover();
        if (m_drag == Drag::Orbit)
            startOrbit(e->position());
        else
            targetSurfaceAt(e->position());   // (a pan keeps the point grabbed under the cursor; a zoom drag goes to it)
        e->accept();
        return;
    }
    if (e->button() == Qt::LeftButton) {
        // Held still, Select Other comes up there (unless what has the view is dragging something).
        m_holdFired = false;
        m_holdAt = e->position();
        m_holdGlobal = e->globalPosition().toPoint();
        if (!m_input || m_input->allowsSelectOther())
            m_holdTimer->start();
    }
    if (m_input && m_input->mousePress(e)) {
        if (e->button() == Qt::LeftButton)
            m_leftStart = m_leftNow = e->position();
        e->accept();
        return;
    }
    m_holdTimer->stop();   // (nothing to hold for below unless a click is starting)
    if (e->button() == Qt::RightButton) {
        m_rightHeld = true;
        clearHover();
        // Right-clicking something not selected selects it first, so the menu is about what's under the cursor (one
        // already in a multi-selection keeps it). Only with nothing else having the view: a sketch's, a dialog's own.
        if (!m_input) {
            if (const auto hit = candidateAt(e->position())) {
                const bool in = hit->model() ? std::find(m_scene.selection.begin(), m_scene.selection.end(), hit->item) != m_scene.selection.end()
                                             : std::find(m_refSelection.begin(), m_refSelection.end(), hit->ref) != m_refSelection.end();
                if (!in)
                    selectHit(hit, Qt::NoModifier);
            }
        }
        e->accept();
        emit contextPressed(e->globalPosition().toPoint(), e->position());
        return;
    }
    if (e->button() == Qt::LeftButton) {
        if (const auto hit = candidateAt(e->position()); hit && !hit->model()) {
            // On reference geometry: its handler may drag it; else it is selected on release.
            m_refPressed = hit->ref;
            m_refPressWorld = hit->point;
            m_refPressAt = e->position();
            m_holdTimer->start();
            e->accept();
            return;
        }
    }
    if (e->button() == Qt::LeftButton) {
        m_holdTimer->start();
        m_leftDown = true;
        m_boxing = false;
        m_leftStart = m_leftNow = e->position();
        e->accept();
        return;
    }
    QWindow::mousePressEvent(e);
}

std::vector<SelectionItem> ViewWindow::boxItems(const SelectionBox& box, const SelectionFilter& filter) const
{
    const auto dpr = devicePixelRatio();
    const QRectF pixels(box.rect.topLeft() * dpr, box.rect.bottomRight() * dpr);
    // Prefer whole bodies, then faces, edges and vertices. A window that
    // encloses only an edge still works with the default mixed filter.
    SelectionFilter remaining = filter;
    while (remaining.bodies || remaining.faces || remaining.edges || remaining.vertices) {
        auto items = m_scene.boxSelect(m_camera, pixels, box.crossing, remaining);
        if (!items.empty())
            return items;
        if (remaining.bodies)
            remaining.bodies = false;
        else if (remaining.faces)
            remaining.faces = false;
        else if (remaining.edges)
            remaining.edges = false;
        else
            break;
    }
    return {};
}

template <typename Item>
static void mergeBox(std::vector<Item>& selection, std::vector<Item> hits, bool toggle)
{
    if (selection.empty()) {
        selection = std::move(hits);
        return;
    }
    for (auto& item : hits) {
        auto it = std::find(selection.begin(), selection.end(), item);
        if (it == selection.end())
            selection.push_back(std::move(item));
        else if (toggle)
            selection.erase(it);
    }
}

void ViewWindow::addBoxItems(const SelectionBox& box, std::vector<SelectionItem>& selection) const
{
    mergeBox(selection, boxItems(box, m_filter), box.modifiers.testFlag(Qt::ControlModifier));
}

std::vector<std::string> ViewWindow::boxReferences(const SelectionBox& box) const
{
    // A curve or filled sketch region can span many draw primitives. A window
    // has to contain every one of them, a crossing needs only one intersection.
    std::vector<std::string> order;
    std::unordered_map<std::string, bool> matches;
    auto record = [&](const std::string& id, bool hit) {
        if (id.empty())
            return;
        auto [it, inserted] = matches.emplace(id, hit);
        if (inserted)
            order.push_back(id);
        else if (hit == box.crossing)
            it->second = hit;
    };
    QPointF a, b, c, d;
    for (const auto& p : m_reference.points)
        record(p.id, toPixels(p.p, a) && box.rect.contains(a));
    for (const auto& l : m_reference.lines)
        record(l.id, toPixels(l.a, a) && toPixels(l.b, b) && box.segment(a, b));
    for (const auto& q : m_reference.quads) {
        const bool projected = toPixels(q.p[0], a) && toPixels(q.p[1], b) && toPixels(q.p[2], c) && toPixels(q.p[3], d);
        record(q.id, projected && box.triangle(a, b, c));
        record(q.id, projected && box.triangle(a, c, d));
    }
    std::erase_if(order, [&](const auto& id) { return !matches.at(id); });
    return order;
}

void ViewWindow::paintAt(QPointF logical)
{
    const auto hit = candidateAt(logical);
    if (hit && hit->model() && std::find(m_scene.selection.begin(), m_scene.selection.end(), hit->item) == m_scene.selection.end()) {
        m_scene.selection.push_back(hit->item);
        emit selectionChanged();
    }
}

void ViewWindow::mouseMoveEvent(QMouseEvent* e)
{
    // Handlers may replace this with a drag/resize cursor for their handles below.
    refreshCursor();
    const QPointF pos = e->position();
    if (navOnly(e)) {
        // Only navigating: a middle drag moves the camera, a move with no button hovers (as a click would take it).
        if (m_drag != Drag::None) {
            ++m_navEvents;
            navigate(pos, e->modifiers(), false);
        } else if (!(e->buttons() & ~Qt::MouseButtons(Qt::MiddleButton)) && !m_hudCapture && !m_leftDown && !m_rightHeld &&
                   !m_bodyDragging && !m_refDragging) {
            ++m_navEvents;
            updateHover(pos);
        }
        return;
    }
    if (m_holdTimer->isActive() && std::hypot(pos.x() - m_holdAt.x(), pos.y() - m_holdAt.y()) > kCycleSlopPx)
        m_holdTimer->stop();
    if (m_rightHeld) {
        emit contextMoved(e->globalPosition().toPoint());
        return;
    }
    if (m_bodyDragging) {
        m_bodyDragMove(pos);
        return;
    }
    if (m_leftDown && !m_boxing && !m_input && m_selectMode == SelectMode::Window && m_bodyDragStart && (pos - m_leftStart).manhattanLength() > 5 &&
        m_bodyDragStart(m_leftStart)) {
        m_leftDown = false;
        m_bodyDragging = true;
        clearHover();
        m_bodyDragMove(pos);
        return;
    }
    if (m_hudCapture) {
        m_hudCapture->hudMove(e);
        return;
    }
    if (m_refDragging) {
        if (m_refInput)
            m_refInput->referenceDrag(e);
        return;
    }
    if (!m_refPressed.empty()) {
        // Pressed on reference geometry: moved far enough, it's a drag (if its handler takes it).
        if ((e->buttons() & Qt::LeftButton) && (pos - m_refPressAt).manhattanLength() > 4 && m_refInput &&
            m_refInput->referencePress(m_refPressed, m_refPressWorld, e)) {
            m_refPressed.clear();
            m_refDragging = true;
            clearHover();
            m_refInput->referenceDrag(e);
        }
        return;   // else a click, until its release
    }
    if (m_drag == Drag::None && m_input && (m_toolBox ||
        ((e->buttons() & Qt::LeftButton) && (pos - m_leftStart).manhattanLength() > 4 && m_input->canBoxSelect()))) {
        if (!m_toolBox) {
            m_holdTimer->stop();
            m_input->cancelPress();
            clearHover();
        }
        m_toolBox = e->buttons().testFlag(Qt::LeftButton);
        m_leftNow = pos;
        requestFrame();
        return;
    }
    if (m_drag == Drag::None && !m_leftDown) {
        HudInput* h = hudAt(pos);
        if (h != m_hudHover) {
            if (m_hudHover)
                m_hudHover->hudLeave();
            m_hudHover = h;
            if (h)
                clearHover();
        }
        if (h) {
            h->hudMove(e);
            return;
        }
    }
    if (m_drag == Drag::None && m_input && m_input->mouseMove(e))
        return;
    if (m_leftDown) {
        m_leftNow = pos;
        if (!m_boxing && (pos - m_leftStart).manhattanLength() > 5) {
            m_boxing = true;
            clearHover();
            m_lasso.clear();
            if (m_selectMode == SelectMode::Freeform)
                m_lasso.push_back(m_leftStart);
            if (m_selectMode == SelectMode::Paint) {
                if (!(e->modifiers() & (Qt::ControlModifier | Qt::ShiftModifier)))
                    m_scene.selection.clear();
                m_paintLast = m_leftStart;
                paintAt(m_leftStart);
            }
        }
        if (m_boxing) {
            if (m_selectMode == SelectMode::Freeform && (m_lasso.isEmpty() || (pos - m_lasso.back()).manhattanLength() >= 3))
                m_lasso.push_back(pos);
            if (m_selectMode == SelectMode::Paint) {
                // Everything along the way, however fast the mouse went.
                const QPointF d = pos - m_paintLast;
                const int n = std::clamp(int(std::hypot(d.x(), d.y()) / 6.0), 1, 256);
                for (int i = 1; i <= n; ++i)
                    paintAt(m_paintLast + d * (double(i) / n));
                m_paintLast = pos;
            }
            requestFrame();
        }
        return;
    }
    if (m_drag == Drag::None) {
        updateHover(pos);
        return;
    }
    navigate(pos, e->modifiers(), true);
}

void ViewWindow::mouseReleaseEvent(QMouseEvent* e)
{
    if (navOnly(e)) {
        if (e->button() == Qt::MiddleButton) {
            m_pressed &= ~Qt::MouseButtons(Qt::MiddleButton);
            if (m_drag != Drag::None) {
                ++m_navEvents;
                m_drag = Drag::None;
                endOrbit();
                refreshCursor();
            }
        } else if (e->button() != Qt::MiddleButton && (m_pressed & e->button())) {
            m_releasesDropped |= e->button();   // (its press came before: let go once navigation only ends)
            m_droppedAt = e->position();
            m_droppedMods = e->modifiers();
        }
        e->accept();
        return;
    }
    m_pressed &= ~Qt::MouseButtons(e->button());
    if (e->button() == Qt::LeftButton && m_doubleRelease) {
        m_doubleRelease = false;
        e->accept();
        return;
    }
    if (e->button() == Qt::LeftButton) {
        m_holdTimer->stop();
        if (m_holdFired) {   // Select Other took the press: its release is nobody's
            m_holdFired = false;
            return;
        }
    }
    if (m_bodyDragging && e->button() == Qt::LeftButton) {
        m_bodyDragging = false;
        m_bodyDragEnd();
        return;
    }
    if (m_rightHeld && e->button() == Qt::RightButton) {
        m_rightHeld = false;
        emit contextReleased(e->globalPosition().toPoint());
        return;
    }
    if (m_hudCapture) {
        HudInput* h = m_hudCapture;
        m_hudCapture = nullptr;
        h->hudRelease(e);
        if (!h->hudContains(e->position()) && m_hudHover == h) {
            m_hudHover = nullptr;
            h->hudLeave();
        }
        return;
    }
    if (e->button() == Qt::MiddleButton || (e->button() == Qt::LeftButton && m_navLeft)) {
        m_drag = Drag::None;
        m_navLeft = false;
        endOrbit();
        refreshCursor();
        return;
    }
    if (m_refDragging && e->button() == Qt::LeftButton) {
        m_refDragging = false;
        if (m_refInput)
            m_refInput->referenceRelease(e);
        updateHover(e->position());
        return;
    }
    if (!m_refPressed.empty() && e->button() == Qt::LeftButton) {
        // A click on reference geometry: selected as anything is (Shift adds, Ctrl toggles; again on the spot, the next).
        m_refPressed.clear();
        clickSelect(e->position(), e->modifiers());
        return;
    }
    if (m_toolBox && e->button() == Qt::LeftButton) {
        m_toolBox = false;
        requestFrame();
        if (m_input && (e->position() - m_leftStart).manhattanLength() > 4)
            m_input->selectBox({m_leftStart, e->position(), e->modifiers()});
        return;
    }
    if (m_input && m_input->mouseRelease(e))
        return;
    if (e->button() == Qt::LeftButton && m_leftDown) {
        m_leftDown = false;
        const bool add = e->modifiers() & (Qt::ControlModifier | Qt::ShiftModifier);
        const qreal dpr = devicePixelRatio();
        if (m_boxing) {
            m_boxing = false;
            if (m_selectMode == SelectMode::Paint) {
                emit selectionChanged();
                requestFrame();
                return;
            }
            if (m_selectMode == SelectMode::Freeform) {
                QPolygonF outline;
                for (const QPointF& p : m_lasso)
                    outline.push_back(p * dpr);
                m_lasso.clear();
                auto items = m_scene.lassoSelect(m_camera, outline, m_filter);
                if (!add)
                    m_scene.selection.clear();
                for (auto& it : items)
                    if (std::find(m_scene.selection.begin(), m_scene.selection.end(), it) == m_scene.selection.end())
                        m_scene.selection.push_back(std::move(it));
                emit selectionChanged();
                requestFrame();
                return;
            }
            // Left to right: entirely inside (window). Right to left: touching (crossing).
            const SelectionBox box(m_leftStart, e->position(), e->modifiers());
            auto items = boxItems(box, m_filter);
            std::vector<std::string> refs;
            if (items.empty()) {
                refs = boxReferences(box);
                std::erase_if(refs, [&](const std::string& id) {
                    return m_referenceFilter ? !m_referenceFilter(id)
                        : id.rfind("sketch:", 0) != 0 && id.rfind("profile:", 0) != 0;
                });
            }
            const bool refsChanged = !refs.empty() || (!add && !m_refSelection.empty());
            m_pendingPartPick.reset();
            if (!add) {
                m_selectedParts.clear();
                m_scene.selection.clear();
                m_refSelection.clear();
            }
            const bool toggle = e->modifiers().testFlag(Qt::ControlModifier);
            mergeBox(m_scene.selection, std::move(items), toggle);
            mergeBox(m_refSelection, std::move(refs), toggle);
            if (refsChanged && m_refInput)
                m_refInput->referenceSelectionChanged();
        } else {
            // A click: what's under it as the context takes it (the hover shows it); again on the spot, the next.
            clickSelect(e->position(), e->modifiers());
            return;
        }
        emit selectionChanged();
        requestFrame();
        return;
    }
    QWindow::mouseReleaseEvent(e);
}

void ViewWindow::mouseDoubleClickEvent(QMouseEvent* e)
{
    if (e->button() == Qt::LeftButton && m_navTool != NavigationTool::Select) {
        mousePressEvent(e);
        return;
    }
    if (e->button() == Qt::MiddleButton) {
        fitAll();
        return;
    }
    if (navOnly(e))
        return;
    if (HudInput* h = hudAt(e->position())) {
        h->hudDoubleClick(e);
        return;
    }
    if (m_input && m_input->mouseDoubleClick(e))
        return;
    if (!m_input && !m_pickContext && e->button() == Qt::LeftButton) {
        // A native QWindow double-click may follow a second press as well as the first press/release. Consume its
        // release, and undo the first click's selection before applying modifiers at the double-click's level.
        const auto hit = candidateAt(e->position());
        const auto beginDouble = [&] {
            if (m_clickTime.isValid() && m_clickTime.elapsed() <= QGuiApplication::styleHints()->mouseDoubleClickInterval() &&
                std::hypot(e->position().x() - m_clickAt.x(), e->position().y() - m_clickAt.y()) <= kCycleSlopPx &&
                m_clickView == m_camera.view() && m_afterClick == m_scene.selection && m_afterClickRefs == m_refSelection)
                restoreSelection(m_beforeClick);
            m_holdTimer->stop();
            m_holdFired = false;
            m_leftDown = m_boxing = false;
            m_refPressed.clear();
            m_doubleRelease = true;
            m_pendingPartPick.reset();
            m_clickTime.invalidate();
            m_lastClick.hit.reset();
        };
        // A model edge: its tangent chain (SolidCraft's 2 degrees). Shift adds, Ctrl toggles the chain.
        if (hit && hit->model() && hit->item.kind == PickKind::Edge && hit->objectIndex >= 0) {
            const std::vector<int> chain = m_scene.tangentChain(size_t(hit->objectIndex), hit->item.index);
            beginDouble();
            std::vector<SelectionItem> items;
            for (int edge : chain)
                items.push_back({hit->item.object, PickKind::Edge, edge});
            selectItems(items, e->modifiers());
            emit selectionChanged();
            requestFrame();
            return;
        }
        // An assembly body: just this body, independent of the part tree (including while it's still being read).
        if (hit && hit->model() && hit->item.kind == PickKind::Body && m_bodiesFirst) {
            beginDouble();
            std::erase_if(m_selectedParts, [&](const auto& part) {
                return std::find(part.bodies.begin(), part.bodies.end(), hit->item.object) != part.bodies.end();
            });
            selectItems({hit->item}, e->modifiers());
            emit selectionChanged();
            requestFrame();
            return;
        }
    }
    QWindow::mouseDoubleClickEvent(e);
}

void ViewWindow::wheelEvent(QWheelEvent* e)
{
    m_flying = false;
    float steps = float(e->angleDelta().y()) / 120.f;
    if (m_invertZoom)
        steps = -steps;
    targetSurfaceAt(e->position());   // towards the model's surface under the cursor, never through it
    m_camera.zoomAt(e->position() * devicePixelRatio(), steps);
    if (navOnly(e))
        ++m_navEvents;
    else if (m_input)
        m_input->cursorMoved(e->position());
    requestFrame();
    e->accept();
}

void ViewWindow::keyReleaseEvent(QKeyEvent* e)
{
    if (navOnly(e))
        return;
    if (m_input && m_input->keyRelease(e))
        return;
    QWindow::keyReleaseEvent(e);
}

void ViewWindow::keyPressEvent(QKeyEvent* e)
{
    // Esc backs out one layer at a time (SolidCraft's): a drag first (a box, a lasso, a paint), then what has the view
    // (a tool's points, the tool, a dialog: theirs), then the selection. A HUD holding the mouse (a jog's drag) first of all.
    if (navOnly(e))
        return;   // (only navigating)
    if (e->key() == Qt::Key_Escape && m_navTool != NavigationTool::Select) {
        setNavigationTool(NavigationTool::Select);
        return;
    }
    if (m_hudCapture && m_hudCapture->hudKey(e))
        return;
    if (e->key() == Qt::Key_Escape && (m_toolBox || m_boxing || m_leftDown || m_holdTimer->isActive())) {
        m_toolBox = false;
        if (m_input)
            m_input->cancelPress();
        m_holdTimer->stop();
        m_boxing = m_leftDown = false;
        m_lasso.clear();
        requestFrame();
        return;
    }
    if (m_input && m_input->keyPress(e))
        return;
    switch (e->key()) {
    case Qt::Key_F6: fitAll(); return;
    case Qt::Key_Home: homeView(); return;
    case Qt::Key_Escape:
        if (!m_scene.selection.empty() || !m_refSelection.empty()) {
            m_scene.selection.clear();
            if (!m_refSelection.empty()) {
                m_refSelection.clear();
                if (m_refInput)
                    m_refInput->referenceSelectionChanged();
            }
            m_lastClick.hit.reset();
            emit selectionChanged();
            requestFrame();
        }
        emit escapePressed();
        return;
    default: QWindow::keyPressEvent(e);
    }
}

// ---- Overlay ----------------------------------------------------------------------------

void ViewWindow::setNavigationTool(NavigationTool tool)
{
    if (m_navTool == tool)
        return;
    m_navTool = tool;
    m_navLeft = false;
    m_drag = Drag::None;
    m_holdTimer->stop();
    m_toolBox = m_leftDown = m_boxing = false;
    endOrbit();
    clearHover();
    setCursor(tool == NavigationTool::Select ? Qt::ArrowCursor : tool == NavigationTool::Zoom ? Qt::SizeVerCursor : Qt::OpenHandCursor);
    refreshCursor();
    emit navigationToolChanged();
    requestFrame();
}

void ViewWindow::setOverlay(Overlay overlay)
{
    m_baseOverlay = std::move(overlay);
    mergeOverlays();
}

void ViewWindow::setToolOverlay(Overlay overlay)
{
    m_toolOverlay = std::move(overlay);
    mergeOverlays();
}

void ViewWindow::setJogOverlay(Overlay overlay)
{
    m_jogOverlay = std::move(overlay);
    mergeOverlays();
}

void ViewWindow::setAnnotations(Overlay overlay)
{
    m_annotations = std::move(overlay);
    mergeOverlays();
}

void ViewWindow::mergeOverlays()
{
    ++m_overlayRevision;
    Overlay overlay = m_baseOverlay;
    for (const Overlay* more : {&m_toolOverlay, &m_jogOverlay, &m_annotations, &m_pivotOverlay}) {
        overlay.triangles.insert(overlay.triangles.end(), more->triangles.begin(), more->triangles.end());
        overlay.lines.insert(overlay.lines.end(), more->lines.begin(), more->lines.end());
        overlay.points.insert(overlay.points.end(), more->points.begin(), more->points.end());
        overlay.texts.insert(overlay.texts.end(), more->texts.begin(), more->texts.end());
    }
    overlay.texts.insert(overlay.texts.end(), m_reference.texts.begin(), m_reference.texts.end());
    QString key;
    for (const OverlayText& t : overlay.texts)
        key += t.text + QChar(0x1f) + QString::number(t.pointSize) + QChar(0x1f) + QString::number(t.pixelSize) + QChar(t.bold ? 'b' : 'r') +
               (t.mask.isNull() ? QString() : QString::number(t.mask.cacheKey())) + QChar(0x1f) + QString::number(t.toneChars) +
               QChar(0x1e);
    if (key != m_atlasKey) {
        m_atlasKey = key;
        m_atlasDirty = true;
    }
    m_userOverlay = std::move(overlay);
    requestFrame();
}

QRectF ViewWindow::overlayTextRect(size_t index) const
{
    return index < m_textRects.size() ? m_textRects[index] : QRectF();
}

void ViewWindow::setInputHandler(ViewInputHandler* handler)
{
    if (handler != m_input)
        setNavigationTool(NavigationTool::Select);
    m_toolBox = false;
    m_input = handler;
    if (handler)
        clearHover();
    refreshCursor();
    requestFrame();
}

void ViewWindow::refreshCursor()
{
    if (!m_cursorFactory)
        return;
    QString hint;
    if (m_drag == Drag::Orbit || (m_drag == Drag::None && m_navTool == NavigationTool::Orbit)) hint = QStringLiteral("orbit");
    else if (m_drag == Drag::Pan || (m_drag == Drag::None && m_navTool == NavigationTool::Pan)) hint = QStringLiteral("pan");
    else if (m_drag == Drag::Zoom || (m_drag == Drag::None && m_navTool == NavigationTool::Zoom)) hint = QStringLiteral("zoom");
    else if (m_input) hint = m_input->cursorHint();
    else if (!m_refHover.empty()) hint = QStringLiteral("reference");
    else if (m_scene.hover) {
        switch (m_scene.hover->kind) {
        case PickKind::Face: hint = QStringLiteral("face"); break;
        case PickKind::Edge: hint = QStringLiteral("edge"); break;
        case PickKind::Vertex: hint = QStringLiteral("vertex"); break;
        default: hint = QStringLiteral("body"); break;
        }
    }
    setProperty("cursorHint", hint);
    const QCursor next = m_cursorFactory(hint, devicePixelRatio());
    if (cursor().shape() != next.shape() || cursor().pixmap().cacheKey() != next.pixmap().cacheKey() || cursor().hotSpot() != next.hotSpot())
        setCursor(next);
}

bool ViewWindow::toPixels(const QVector3D& world, QPointF& logical) const
{
    QPointF device;
    if (!m_camera.project(world, device))
        return false;
    logical = device / devicePixelRatio();
    return true;
}

void ViewWindow::rebuildTextAtlas()
{
    // Every text once, white on transparent, in rows; tinted when drawn.
    const qreal dpr = devicePixelRatio();
    m_textGlyphs.clear();
    std::vector<QFont> fonts;
    std::vector<QSize> sizes;
    int rowW = 0, rowH = 0, atlasW = 1, atlasH = 0;
    constexpr int kMaxW = 2048;
    std::vector<QPoint> at;
    for (const OverlayText& t : m_userOverlay.texts) {
        QFont f;
        f.setFamilies({QStringLiteral("Segoe UI"), QStringLiteral("Noto Sans"), QStringLiteral("DejaVu Sans")});
        f.setPixelSize(std::max(6, int(std::lround((t.pixelSize > 0 ? t.pixelSize : t.pointSize * 4.0 / 3.0) * dpr))));
        f.setBold(t.bold);
        f.setFeature(QFont::Tag("tnum"), 1);   // figures all one width: a value doesn't jitter as it changes
        const QFontMetrics fm(f);
        const QSize sz = t.mask.isNull() ? QSize(fm.horizontalAdvance(t.text) + 2, fm.height() + 2) : t.mask.size();
        if (rowW + sz.width() > kMaxW && rowW > 0) {
            atlasH += rowH;
            rowW = rowH = 0;
        }
        at.emplace_back(rowW, atlasH);
        rowW += sz.width() + 2;
        rowH = std::max(rowH, sz.height() + 2);
        atlasW = std::max(atlasW, rowW);
        fonts.push_back(f);
        sizes.push_back(sz);
    }
    atlasH += rowH;
    m_atlasImage = QImage(std::max(4, atlasW), std::max(4, atlasH), QImage::Format_RGBA8888_Premultiplied);
    m_atlasImage.fill(Qt::transparent);
    {
        QPainter p(&m_atlasImage);
        p.setRenderHint(QPainter::TextAntialiasing);
        p.setPen(QColor(255, 255, 255));   // colour-ok: the atlas is white coverage, tinted when drawn
        for (size_t i = 0; i < m_userOverlay.texts.size(); ++i) {
            p.setFont(fonts[i]);
            const QRect r(at[i], sizes[i]);
            if (!m_userOverlay.texts[i].mask.isNull()) {
                QImage m = m_userOverlay.texts[i].mask;
                m.setDevicePixelRatio(1);
                p.drawImage(r.topLeft(), m);
            } else {
                p.drawText(r, Qt::AlignCenter, m_userOverlay.texts[i].text);
            }
            const OverlayText& t = m_userOverlay.texts[i];
            double split = 0;
            if (t.mask.isNull() && t.toneChars > 0) {
                const QFontMetricsF fm(fonts[i]);
                split = (r.width() - fm.horizontalAdvance(t.text)) / 2 + fm.horizontalAdvance(t.text.left(t.toneChars));
            }
            m_textGlyphs.push_back({QRectF(r), split});
        }
    }
    m_atlasDirty = true;
}


// ---- Reference geometry ---------------------------------------------------------------------

void ViewWindow::setImages(std::vector<ModelImage> images)
{
    ++m_imageRevision;
    m_preparedImageMeshes.clear();
    std::set<std::string> present;
    for (ModelImage& item : images) {
        if (item.sourceMesh) {
            const int object = m_scene.indexOf(item.object);
            if (object >= 0)
                m_preparedImageMeshes[item.object] = {m_scene.objects()[size_t(object)].shape, item.sourceMesh};
        }
        present.insert(item.id);
        GpuImage& g = m_images[item.id];
        if (g.item.imageKey != item.imageKey || g.item.repeat != item.repeat || g.item.image.isNull())
            g.dirty = true;
        g.geometryDirty = g.geometryDirty || (g.item.geometry != item.geometry) ||
            (!item.geometry && (g.item.vertices != item.vertices || g.item.normals != item.normals));
        g.item = std::move(item);
    }
    for (auto it = m_images.begin(); it != m_images.end();)
        it = present.count(it->first) || it->first.rfind("tool:", 0) == 0 ? std::next(it) : m_images.erase(it);
    useRefinedMeshes();
    dropUnusedMeshes();
    emit imagesChanged();
    requestFrame();
}

void ViewWindow::setToolImages(std::vector<ModelImage> images)
{
    ++m_imageRevision;
    std::set<std::string> present;
    for (ModelImage& item : images) {
        item.id = "tool:" + item.id;
        present.insert(item.id);
        GpuImage& g = m_images[item.id];
        if (g.item.imageKey != item.imageKey || g.item.repeat != item.repeat || g.item.image.isNull())
            g.dirty = true;
        g.geometryDirty = g.geometryDirty || (g.item.geometry != item.geometry) ||
            (!item.geometry && (g.item.vertices != item.vertices || g.item.normals != item.normals));
        g.item = std::move(item);
    }
    for (auto it = m_images.begin(); it != m_images.end();)
        it = it->first.rfind("tool:", 0) != 0 || present.count(it->first) ? std::next(it) : m_images.erase(it);
    emit imagesChanged();
    requestFrame();
}

void ViewWindow::setReference(Reference reference)
{
    ++m_referenceRevision;
    const bool labels = !reference.texts.empty() || !m_reference.texts.empty();
    m_reference = std::move(reference);
    ++m_refVersion;
    if (labels)
        mergeOverlays();   // (its labels go with the overlay's texts)
    m_referenceBox = {};
    auto add = [&](const QVector3D& p) { m_referenceBox.add(cc::kernel::Vec3{p.x(), p.y(), p.z()}); };
    for (const auto& l : m_reference.lines) {
        add(l.a);
        add(l.b);
    }
    for (const auto& p : m_reference.points)
        add(p.p);
    for (const auto& q : m_reference.quads)
        for (const auto& p : q.p)
            add(p);
    requestFrame();
}

void ViewWindow::editReference(const std::function<void(Reference&)>& edit)
{
    ++m_referenceRevision;
    edit(m_reference);
    ++m_refVersion;
    requestFrame();
}

void ViewWindow::setReferenceSelection(std::vector<std::string> ids)
{
    m_refSelection = std::move(ids);
    requestFrame();
}

std::string ViewWindow::pickReference(QPointF logical, QVector3D* world) const
{
    // The first reference element in the pick list (they're in its order: points, curves, axes, then by depth profiles and
    // planes), not hidden, that the reference filter takes.
    for (const PickHit& h : pickList(logical)) {
        if (h.hidden || h.model() || (m_referenceFilter && !m_referenceFilter(h.ref)))
            continue;
        if (world)
            *world = h.point;
        return h.ref;
    }
    return {};
}

// ---- HUD ------------------------------------------------------------------------------------

void ViewWindow::setHud(int id, const QImage& image, const QRect& logical, bool request)
{
    if (image.isNull()) {
        m_huds.erase(id);
    } else {
        Hud& h = m_huds[id];
        h.image = image;
        h.rect = logical;
        h.dirty = true;
    }
    if (request)
        requestFrame();
}

void ViewWindow::addHudInput(HudInput* input)
{
    if (std::find(m_hudInputs.begin(), m_hudInputs.end(), input) == m_hudInputs.end())
        m_hudInputs.push_back(input);
}

void ViewWindow::removeHudInput(HudInput* input)
{
    m_hudInputs.erase(std::remove(m_hudInputs.begin(), m_hudInputs.end(), input), m_hudInputs.end());
    if (m_hudCapture == input)
        m_hudCapture = nullptr;
    if (m_hudHover == input)
        m_hudHover = nullptr;
}

HudInput* ViewWindow::hudAt(QPointF logical) const
{
    for (auto it = m_hudInputs.rbegin(); it != m_hudInputs.rend(); ++it)
        if ((*it)->hudContains(logical))
            return *it;
    return nullptr;
}

} // namespace cc::render
