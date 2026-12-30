#pragma once

#include "cc/kernel/Mesh.h"
#include "cc/render/Camera.h"
#include "cc/render/Overlay.h"
#include "cc/render/Scene.h"

#include <QElapsedTimer>
#include <QCursor>
#include <QImage>
#include <QThreadPool>
#include <QWindow>
#include <rhi/qrhi.h>

#include <algorithm>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <unordered_map>

class QOffscreenSurface;
class QTimer;

namespace cc::render {

struct FrameStats {
    double cpuMs = 0;          // time spent recording this frame
    double frameMs = 0;        // smoothed time between frames (only meaningful while animating)
    size_t triangles = 0;      // drawn this frame (after culling)
    size_t objects = 0;        // drawn this frame
    size_t totalObjects = 0;
    size_t drawCalls = 0;
    size_t silhouettes = 0;    // silhouette candidates drawn (of silhouettesTotal in drawn objects)
    size_t silhouettesTotal = 0;
    size_t gpuMeshes = 0;      // unique meshes on the GPU
    size_t batches = 0;        // batches drawn (each a draw for faces, edges and silhouettes) and the objects in them
    size_t batchedObjects = 0;
    size_t streaming = 0;      // objects not drawn yet: their batch still to be sent to the GPU
    size_t batchUploads = 0;   // batches sent to the GPU since the view started (what orbiting must not add to)
    size_t batchUploadBytes = 0;   // and their bytes
    size_t streamingFrames = 0;    // frames since the view started with bodies left undrawn, their batch not sent yet
    size_t ownDraws = 0;       // batch members drawn on their own this frame (moved, selected, a close-up's finer mesh)
    size_t batchMoves = 0;     // rigid batches moved without re-uploading their geometry
};

// Mouse navigation presets.
//   SolidWorks (default): middle drag = orbit, Ctrl + middle = pan, Shift + middle = zoom
//   Fusion:               middle drag = pan,   Shift + middle = orbit
// Both: wheel = zoom at cursor, double-click middle or F6 = fit, Home = home view.
enum class NavigationStyle { SolidWorks, Fusion };

enum class GraphicsApi { OpenGL, Vulkan, Direct3D11, Direct3D12 };
enum class VisualStyle { Shaded, HiddenEdges, VisibleEdges, Wireframe };

// The 3D view: a native window with its own swap chain (no widget composition between the
// renderer and the screen), drawing a Scene through Qt RHI. Each unique mesh is uploaded once
// and kept while any object uses it; objects are instances (a transform and a colour), so
// moving or animating them never touches their meshes. Selection follows Fusion: click picks
// (an edge near the cursor beats the face under it), Ctrl/Shift toggles, dragging left-to-right
// selects what is entirely inside the box, right-to-left what it touches, Esc clears.
class ViewWindow : public QWindow {
    Q_OBJECT
public:
    explicit ViewWindow(GraphicsApi api, QWindow* parent = nullptr, std::shared_ptr<Scene> sharedScene = {});
    ~ViewWindow() override;

    GraphicsApi api() const { return m_api; }
    // The model's hover where an input handler that takes the mouse picks from the model too
    // (the sketch's Project / Intersect): as the view's own, or none.
    void hoverAt(QPointF logicalPos) { updateHover(logicalPos); }
    void hoverNone() { clearHover(); }
    // Benchmarks: present as fast as possible instead of at the display's refresh rate.
    void setVSync(bool on);

    Scene& scene() { return m_scene; }
    std::shared_ptr<Scene> sharedScene() const { return m_sceneStorage; }
    // Secondary panes share geometry but own their camera and graphics resources. Only the active window handles tools.
    void mirrorPresentation(const ViewWindow& source);
    void setScene(std::vector<SceneObject> objects, bool fit);
    void setMesh(cc::kernel::MeshData mesh, bool fit = true);
    void sceneChanged();
    void setAnimation(std::function<void(Scene&, double seconds)> animate);

    Camera& camera() { return m_camera; }
    const Camera& camera() const { return m_camera; }
    // View changes (named views, fit, home, the view cube, a sketch's look-at) fly there: the
    // camera eases from where it is to `goal` (Fusion's camera transitions). Orbiting, panning
    // or zooming meanwhile stops it where it is.
    void flyTo(const Camera& goal, int ms = 450, bool shortestOrientation = false);
    // Where the camera is going (itself when still): compose a view change from this.
    Camera viewGoal() const { return m_flying ? m_flyGoal : m_camera; }
    void finishFlight();   // now at the goal (scripts: the view they asked for, at once)
    void stopFlight() { m_flying = false; }
    // The eye's direction as yaw / pitch (degrees, as Camera::setStandardView), fitted.
    void setViewDirection(float yawDeg, float pitchDeg);
    void fitAll(bool animate = true);
    // Starts the graphics device again: every GPU resource released, a new QRhi made, the scene uploaded again as it's drawn.
    // Done by itself when a frame finds the device lost (a driver reset: NVIDIA's TDR left the view white for good); scripts:
    // cc.app.reset_graphics(). False: no device yet (retried every second).
    bool restartGraphics(const char* why = "asked");
    int graphicsRestarts() const { return m_graphicsRestarts; }
    // The background: a vertical gradient (Fusion's look; the theme sets it).
    void setBackground(const QColor& top, const QColor& bottom);
    void setVisualStyle(VisualStyle style) { m_visualStyle = style; requestFrame(); }
    VisualStyle visualStyle() const { return m_visualStyle; }
    void setHighlightColors(const QColor& selectFace, const QColor& hoverFace, const QColor& selectEdge, const QColor& hoverEdge);
    // The highlights' look (SolidCraft's): hover is quiet (a face in its body's own colour lightened by `hoverLift` per
    // channel, outlined; an edge black with a grey halo), only selection is blue (a face filled, an edge a blue core with
    // a light rim). Every highlighted edge is a halo 3 px wider than its core, lifted over faces seen edge-on, and drawn
    // faint (45 %) where the model hides it. Reference geometry (sketches, planes, axes) hovers and selects in its own pair.
    // (The defaults are the renderer's own until the theme sets them: cc/ui/Theme.h's tokens.)
    struct HighlightStyle {
        QColor selectFace{76, 127, 203}, selectEdge{0, 127, 255}, selectRim{127, 191, 255}, bodySelected{110, 170, 235};   // colour-ok: renderer default
        QColor hoverEdge{0, 0, 0}, hoverHalo{203, 203, 203};   // colour-ok: renderer default
        int hoverLift = 40;
        QColor previewCut, previewCutEdge;
        QColor referenceHover{75, 129, 253}, referenceSelect{0, 127, 255};   // colour-ok: renderer default
        QColor edge{26, 29, 34}, windowBox{11, 107, 203}, crossingBox{43, 125, 58};   // colour-ok: renderer default
        QColor orbitPivot{34, 160, 58}, orbitPivotRim{255, 255, 255};   // colour-ok: renderer default (the orbit's pivot marker)
    };
    void setHighlightStyle(const HighlightStyle& style);
    // A grid on a plane (docs/solidcraft/theme.md 5.2), worked out each frame from the camera: decade spacing (minor 10^n,
    // major 10^(n+1)) whose finer lines fade in as they open up on screen, so zooming never pops; full strength out from the
    // middle of the view and fading to nothing further off (SolidCraft's GridFade), and fading as the plane turns edge on.
    // Minor lines one device pixel, the rest one logical pixel. Slot 0: the sketch's (over the model, under the sketch);
    // slot 1: the ground's (Fusion's layout grid: depth-tested, under the model).
    struct GridSpec {
        bool on = false;
        QVector3D origin, u{1, 0, 0}, v{0, 1, 0};   // the plane: its origin (lines go through it) and unit axes
        QColor minor, major;                        // with their alpha: over whatever is under them
        QColor axisU = Qt::transparent, axisV = Qt::transparent;   // the plane's own axes, when not transparent
        float strength = 1;                         // all the alphas times this
        bool overModel = true;                      // slot 0's: drawn over the model
    };
    void setGrid(int slot, const GridSpec& grid);
    const GridSpec& grid(int slot) const { return m_grids[size_t(std::clamp(slot, 0, 1))]; }
    // The spacing of the grid's minor and major lines as last drawn (0 when it isn't), for tests.
    std::pair<double, double> gridSpacing(int slot) const { return m_gridDrawn[size_t(std::clamp(slot, 0, 1))]; }
    const HighlightStyle& highlightStyle() const { return m_style; }
    // The bodies' faces coloured by what they are (mesh.frag): 0 none, 1 zebra (a: stripes), 2 draft (a: degrees),
    // 3 curvature (a: the radius that shows red), 4 accessibility, 5 minimum radius (a: the radius). `direction`: world.
    void setAnalysis(int mode, const QVector3D& direction = {0, 0, 1}, float a = 0, float b = 0);
    int analysisMode() const { return m_analysis.mode; }
    // An orbit by the mouse going on now, and the world point it turns about (the last one, after it).
    bool orbiting() const { return m_orbiting; }
    bool hasOrbitPivot() const { return m_hasPivot; }
    QVector3D orbitPivot() const { return m_pivot; }
    void homeView();
    // A standard view ("home"/"iso", "top", "bottom", "front", "back", "left", "right"), fitted,
    // then magnified `zoom` times about the centre. False for an unknown name.
    bool setView(const QString& name, double zoom = 1.0);
    void setOrthographic(bool ortho);
    void setInvertZoom(bool invert) { m_invertZoom = invert; }
    void setNavigationStyle(NavigationStyle style) { m_navStyle = style; }
    NavigationStyle navigationStyle() const { return m_navStyle; }
    // The navigation bar's left-button tools. Middle-button gestures remain available in every mode.
    enum class NavigationTool { Select, Orbit, Pan, Zoom };
    void setNavigationTool(NavigationTool tool);
    NavigationTool navigationTool() const { return m_navTool; }
    void setCursorFactory(std::function<QCursor(const QString&, qreal)> factory) { m_cursorFactory = std::move(factory); refreshCursor(); }
    void refreshCursor();
    SelectionFilter& selectionFilter() { return m_filter; }
    // What a left-drag on empty space does: a box (left to right inside, right to left touching), a
    // freehand outline (what it touches) or a brush (everything it passes over).
    enum class SelectMode { Window, Freeform, Paint };
    void setSelectMode(SelectMode mode) { m_selectMode = mode; }
    SelectMode selectMode() const { return m_selectMode; }
    // While the app's main thread waits on long work (a script's rebuild: cc::ui::MainWindow::setScriptBusy), the view only
    // navigates: the wheel zooms, the middle button orbits / pans / zooms, moving the mouse hovers. Nothing reaches what has
    // the view (a sketch, a dialog), its HUDs or the selection; nothing else is taken. Turned off, a button the view still
    // pressed before and let go while it only navigated gets its release then.
    // Only the user's input is held to navigation (userInput): a script's own clicks and keys (cc.app.mouse, key) go through
    // while its entry runs.
    void setNavigationOnly(bool on);
    bool navigationOnly() const { return m_navOnly; }
    // Input the user gave (the platform delivered it), or a script's that stands for the user's (cc.app.post_input, given
    // while setSimulatingUser is on): what the busy window holds off. A script's synthetic input (sent, not spontaneous) isn't.
    static bool userInput(const QEvent* e);
    static void setSimulatingUser(bool on);
    void forwardInput(QEvent* event, const QEvent* source);
    int navigationEvents() const { return m_navEvents; }   // (counted while navigation only: tests)
    int framesRendered() const { return m_framesRendered; }
    double slowestFrameMs() const { return m_slowestFrameMs; }

    // The model under a device pixel as the selection filter takes it (the first hit it allows; reference geometry left
    // out): for what wants the model alone. What the mouse would take is candidateAt's.
    PickResult pickAt(QPointF devicePixel) const;

    // Everything under a point (logical pixels), in SolidCraft's order (see HitKind): reference geometry and the model in
    // one list, hidden things too (flagged). Kept while the cursor, the camera, the scene and the reference stay put.
    const std::vector<PickHit>& pickList(QPointF logical) const;
    // What the last plain click selected, and where (a dialog opened on it puts its handle there: an offset face's arrow).
    std::optional<PickHit> lastClickHit() const { return m_lastClick.hit; }
    // What the context takes of a hit: the open dialog's active field (setPickContext) or, with none, the selection
    // filter (and the reference filter). It may make the hit what is meant (a face for its body). Hover and click both
    // go through it, so what lights up is what a click takes.
    using PickContext = std::function<bool(PickHit&)>;
    void setPickContext(PickContext accept);
    bool hasPickContext() const { return bool(m_pickContext); }
    // An assembly's view with nothing open (MainWindow::updateJog): a click on a face takes its body (the part's body, as its
    // lowest-level file has it), the Bodies filter on. Dialogs and tools still take faces (their pick context); edges and
    // vertices are taken as ever.
    void setBodiesFirst(bool on) { m_bodiesFirst = on; }
    bool bodiesFirst() const { return m_bodiesFirst; }
    // An assembly click takes the lowest-level part file. A double-click takes its body. Resolving a rigid insert's
    // part tree may be pending; retryPartPick completes that click when ready, unless the selection has since changed.
    struct PartSelection {
        std::string key;
        std::vector<std::string> bodies;
        bool pending = false;
    };
    using PartPicker = std::function<PartSelection(const std::string& object)>;
    void setPartPicker(PartPicker picker) { m_partPicker = std::move(picker); }
    void selectPart(const PartSelection& part, Qt::KeyboardModifiers modifiers = Qt::NoModifier);
    std::vector<PartSelection> selectedParts() const;
    bool partPickPending() const { return m_pendingPartPick.has_value(); }
    void retryPartPick();
    void resetPicking(bool keepParts = false);   // switching documents: object IDs may coincide; pane changes retain selected parts
    bool accepts(PickHit& hit) const;
    // The first hit under a point the context takes (not hidden), as it takes it.
    std::optional<PickHit> candidateAt(QPointF logical) const;
    // The same of the model alone (reference geometry passed over), as a PickResult (logical pixels): for a tool that
    // takes only the model and hides reference geometry from the hover (setReferenceFilter), so the two agree.
    PickResult modelCandidateAt(QPointF logical) const;
    // Select Other's list: what the context takes there, hidden things within reach too, each once and at most 20 of a kind,
    // sketch geometry first, then each body nearest first (its vertices, edges, face, the body), then profiles, planes, axes.
    std::vector<PickHit> selectOtherList(QPointF logical) const;
    // A hit made the selection as a click with these modifiers would (Shift adds, Ctrl toggles, none replaces; nothing
    // and no modifiers clears it).
    void selectHit(const std::optional<PickHit>& hit, Qt::KeyboardModifiers modifiers);
    // Shown as hovered (Select Other's row under the mouse), or the hover under the cursor again (nullopt).
    void showHover(const std::optional<PickHit>& hit);
    // Hold still this long on something (left button) and Select Other comes up.
    static constexpr int kHoldMs = 500;
    static constexpr float kCycleSlopPx = 4.f;
    bool selectOtherOpen() const { return m_selectOtherOpen; }
    void setSelectOtherOpen(bool open) { m_selectOtherOpen = open; }

    // Drawn over the model (an active sketch, tool previews); replaces the previous one.
    void setOverlay(Overlay overlay);
    // And a tool's beside it (Measure's line and value), drawn after it: neither replaces the other.
    void setToolOverlay(Overlay overlay);
    // The jog handles at a selected joint's origin (cc/ui/JointJog.h): over the tool's overlay, under the annotations.
    void setJogOverlay(Overlay overlay);
    // A script's call-outs (cc.view.annotate), over everything until it clears them.
    void setAnnotations(Overlay overlay);
    // Where a text of the current overlay was drawn (logical pixels; empty before a frame).
    QRectF overlayTextRect(size_t index) const;
    // A tool that takes the left button, hover and keys (nullptr: back to selection).
    void setInputHandler(ViewInputHandler* handler);
    ViewInputHandler* inputHandler() const { return m_input; }
    // Sketches, the origin, construction geometry: in the scene, behind the model where it is.
    void setReference(Reference reference);
    // Some of it moved where it stands (joint glyphs riding a live drag): edited in place, drawn and picked anew; its box is
    // kept (nothing else is sent again).
    void editReference(const std::function<void(Reference&)>& edit);
    void addBoxItems(const SelectionBox& box, std::vector<SelectionItem>& selection) const;
    std::vector<std::string> boxReferences(const SelectionBox& box) const;
    std::vector<SelectionItem> boxItems(const SelectionBox& box, const SelectionFilter& filter) const;
    const Reference& reference() const { return m_reference; }
    // Pictures in the model's space: a texture and triangles (x, y, z, u, v). Kept by id; an image unchanged isn't sent again.
    void setImages(std::vector<ModelImage> images);
    // Desired tessellations for asynchronous material preparation. Display and
    // picking keep the preceding complete mesh/finish pair until publication.
    std::vector<SceneObject> pictureObjects() const;
    // What a tool paints on the model while it's open (ids of their own, kept apart from the document's pictures).
    void setToolImages(std::vector<ModelImage> images);
    // Hovering and picking it (Fusion lets you hover and select all of it); presses that drag it
    // go to the handler.
    void setReferenceInput(ReferenceInput* input) { m_refInput = input; }
    const std::string& referenceHover() const { return m_refHover; }
    const std::vector<std::string>& referenceSelection() const { return m_refSelection; }
    void setReferenceSelection(std::vector<std::string> ids);
    // The reference element under a point (logical pixels) not hidden by the model: its id and
    // the world point on it; empty id if none.
    std::string pickReference(QPointF logical, QVector3D* world = nullptr) const;
    // Only what this takes is hovered and picked among the reference geometry (a dialog's field: a sketch's profile
    // lying on a construction plane is what's wanted, not the plane). Empty: everything.
    void setReferenceFilter(std::function<bool(const std::string&)> accept) { m_referenceFilter = std::move(accept); }
    // A plane-only field: reference planes remain accessible through solids, nearest first.
    // Mixed object/face fields retain ordinary depth ordering.
    void setReferencePlanePriority(bool enabled);
    // A left drag starting on the model, with nothing else having the view's input: `start` (from
    // where it was pressed) may take it (an occurrence dragged), instead of a selection box. Then
    // `move` per move and `end` on release (logical pixels).
    void setBodyDrag(std::function<bool(QPointF)> start, std::function<void(QPointF)> move, std::function<void()> end)
    {
        m_bodyDragStart = std::move(start);
        m_bodyDragMove = std::move(move);
        m_bodyDragEnd = std::move(end);
    }
    // HUD images over everything (premultiplied, their own device pixel ratio), at a rect in
    // logical pixels; a null image removes one. Not in grabFramebuffer's pictures.
    void setHud(int id, const QImage& image, const QRect& logical, bool request = true);
    void addHudInput(HudInput* input);
    void removeHudInput(HudInput* input);
    // Called before each frame on screen is recorded (a HUD following the camera redraws here).
    void setBeforeFrame(std::function<void()> f) { m_beforeFrame = std::move(f); }
    // A world point in logical pixels; false if it is behind the camera.
    bool toPixels(const QVector3D& world, QPointF& logical) const;
    double measurePicking(int count) const;

    void startBenchmark(int frames);
    const FrameStats& stats() const { return m_stats; }
    QString backendName() const;
    // Renders a frame now and returns it (the window must be exposed).
    QImage grabFramebuffer(bool settle = true);
    struct CaptureOptions {
        QColor background;   // invalid: keep the workspace background
        bool includeGrid = true;
        bool includeHud = true;   // preserve legacy script captures; clean exports omit view controls
    };
    QImage grabFramebuffer(const CaptureOptions& options, bool settle = true);

signals:
    void meshesRefined(); // UV attachments must use the same surface triangles
    void capturePreparing(); // after mesh refinement, before the offscreen frame
    void imagesChanged();    // synchronize secondary panes with an atomic mesh/finish swap
    void statsChanged(const cc::render::FrameStats& stats);
    void benchmarkFinished(double avgFrameMs, double worstFrameMs, double avgCpuMs);
    void firstFrameRendered();
    void selectionChanged();
    void hoverChanged();
    // Held still on something, or asked for (the right-click menu's Select Other...): the list wanted there.
    void selectOtherRequested(QPoint global, QPointF logical);
    // Esc with nothing of the view's own to back out of (no drag, no list, no handler's): the window's turn (a dialog
    // closes, else the selection clears; the view clears it itself when nothing takes this).
    void escapePressed();
    // The right button, when what has the view's input had no use for it (the marking menu):
    // the press, then its moves and its release, all still coming here (global positions).
    void contextPressed(QPoint global, QPointF logical);
    void contextMoved(QPoint global);
    void contextReleased(QPoint global);
    // The camera moved (orbit, pan, zoom, a resize): emitted as the frame that shows it starts,
    // so what is sized in pixels (a sketch's dimensions, its grid) can be rebuilt for it.
    void cameraChanged();
    void navigationToolChanged();

protected:
    void exposeEvent(QExposeEvent* e) override;
    bool event(QEvent* e) override;
    void mousePressEvent(QMouseEvent* e) override;
    void mouseMoveEvent(QMouseEvent* e) override;
    void mouseReleaseEvent(QMouseEvent* e) override;
    void mouseDoubleClickEvent(QMouseEvent* e) override;
    void wheelEvent(QWheelEvent* e) override;
    void keyPressEvent(QKeyEvent* e) override;
    void keyReleaseEvent(QKeyEvent* e) override;

private:
    struct GpuMesh {
        std::shared_ptr<const cc::kernel::MeshData> mesh;   // keeps the key alive
        std::unique_ptr<QRhiBuffer> vbuf, ibuf, edgeVbuf, edgeIbuf, silBuf;
        uint32_t indexCount = 0, edgeIndexCount = 0, silCount = 0;
        std::unique_ptr<QRhiTexture> silTex;                   // candidates as texels (cluster path)
        std::unique_ptr<QRhiShaderResourceBindings> silSrb;   // cluster path: frame, object, candidates
        quint64 silSrbGen = 0;                                 // m_objectUbufGen it was made for
    };
    struct Batch {
        std::vector<uint32_t> members;                                      // scene indices, in order
        std::vector<std::shared_ptr<const cc::kernel::MeshData>> meshes;   // as made
        std::vector<uint32_t> silFirst;                                     // each member's first silhouette candidate here
        // Each member's first face / edge index here (and the end: members + 1): a batch with members drawn on their own
        // (hovered, moved, a close-up's finer mesh) or tinted (selected) draws the rest in runs from the same buffers.
        std::vector<uint32_t> faceFirst, edgeFirst;
        QMatrix4x4 transform;                                               // the placement they share
        cc::kernel::Aabb box;                                               // world
        size_t signature = 0, bytes = 0;
        std::unique_ptr<QRhiBuffer> vbuf, ibuf, edgeVbuf, edgeIbuf, silBuf;
        uint32_t indexCount = 0, edgeIndexCount = 0, silCount = 0;
        std::unique_ptr<QRhiTexture> silTex;                   // candidates as texels (cluster path)
        std::unique_ptr<QRhiShaderResourceBindings> silSrb;
        quint64 silSrbGen = 0;
        bool uploaded = false;
    };
    std::vector<std::unique_ptr<Batch>> m_batches;
    uint64_t m_batchList = ~0ull, m_batchContent = ~0ull;
    bool m_batching = true;                           // CLEANCAD_NO_BATCHES: every object a draw of its own
    std::unique_ptr<QRhiGraphicsPipeline> m_batchPipeline;
    void regroupBatches();
    void uploadBatch(Batch& b, QRhiResourceUpdateBatch* rub);
    // Finer meshes made for close-ups, per shape (instances share them).
    struct Refined {
        TopoDS_Shape shape;
        std::shared_ptr<const cc::kernel::MeshData> mesh;   // the finest so far (nullptr: none yet)
        double pending = 0;                                 // deflection being made, 0 = none
    };

    void initRhi();
    void releaseGpu();   // everything the QRhi owns, then the QRhi
    void resizeSwapChain();
    void releaseSwapChain();
    QSize frameSize() const;
    bool frameReady() const;
    bool m_offscreen = false;   // Windows' offscreen platform has no native swap-chain surface.
    void renderFrame();
    void drawFrame();
    void recordFrame(QRhiCommandBuffer* cb, QRhiRenderTarget* rt, QRhiResourceUpdateBatch* afterPass,
                     const CaptureOptions* capture = nullptr);
    bool createGrabTarget(QSize size);
    void waitForRefinements(int timeoutMs);
    void requestFrame() { m_frameRequested = true; requestUpdate(); }
    bool m_frameRequested = true;
    QColor m_bgTop{179, 194, 214}, m_bgBottom{250, 250, 252};   // colour-ok: renderer default
    GridSpec m_grids[2];
    VisualStyle m_visualStyle = VisualStyle::VisibleEdges;
    mutable std::pair<double, double> m_gridDrawn[2];
    // The canvas's colour at a device pixel row.
    QColor canvasAtRow(double y, double height) const;
    std::function<bool(const std::string&)> m_referenceFilter;
    bool m_referencePlanesFirst = false;
    struct Analysis {
        int mode = 0;
        QVector3D direction{0, 0, 1};
        float a = 0, b = 0;
    } m_analysis;
    void createPipelines();
    bool createGrabPipelines();
    GpuMesh* gpuMesh(const std::shared_ptr<const cc::kernel::MeshData>& mesh, QRhiResourceUpdateBatch* rub);
    void dropUnusedMeshes();
    float sceneRadius() const;
    void updateHover(QPointF logicalPos);
    void clearHover();
    void setHoverTo(const std::optional<PickHit>& hit);
    bool defaultAccept(PickHit& hit) const;
    PickContext m_pickContext;
    bool m_bodiesFirst = false;
    PartPicker m_partPicker;
    std::vector<PartSelection> m_selectedParts;
    struct SelectionSnapshot {
        std::vector<SelectionItem> model;
        std::vector<std::string> references;
        std::vector<PartSelection> parts;
    };
    SelectionSnapshot selectionSnapshot() const;
    void restoreSelection(const SelectionSnapshot& snapshot);
    void selectItems(const std::vector<SelectionItem>& items, Qt::KeyboardModifiers modifiers);
    struct PendingPartPick {
        std::string object;
        Qt::KeyboardModifiers modifiers;
        SelectionSnapshot before;
        std::vector<SelectionItem> expected;
        std::vector<std::string> references;
    };
    std::optional<PendingPartPick> m_pendingPartPick;
    SelectionSnapshot m_beforeClick;
    QElapsedTimer m_clickTime;
    QPointF m_clickAt;
    QMatrix4x4 m_clickView;
    std::vector<SelectionItem> m_afterClick;
    std::vector<std::string> m_afterClickRefs;
    bool m_doubleRelease = false;
    struct PickCache {
        QPointF at;
        QMatrix4x4 view, proj;
        QSize viewport;
        uint64_t scene = 0, reference = 0;
        qreal dpr = 0;
        bool valid = false;
        std::vector<PickHit> hits;
    };
    mutable PickCache m_pickCache;
    uint64_t m_refVersion = 0;
    HighlightStyle m_style;
    // Click cycling: the last plain click, where and on what (a click again within kCycleSlopPx takes the next).
    struct LastClick {
        QPointF at;
        std::vector<PickHit> list;   // what was there (Select Other's list): the same again, nothing has changed
        QMatrix4x4 view;
        std::optional<PickHit> hit;
    } m_lastClick;
    QTimer* m_holdTimer = nullptr;
    QPointF m_holdAt;
    QPoint m_holdGlobal;
    bool m_holdFired = false;      // Select Other came up: the release that follows is nobody's
    bool m_selectOtherOpen = false;
    void clickSelect(QPointF logical, Qt::KeyboardModifiers mods);
    // Close-ups: objects whose mesh is coarser than the pixels they cover get a finer one, made
    // on a worker thread and swapped in when ready.
    void requestRefinements(const std::vector<uint32_t>& visible);
    void applyRefined(size_t key, double deflection, std::shared_ptr<const cc::kernel::MeshData> mesh);
    void useRefinedMeshes();

    enum class Drag { None, Pan, Orbit, Zoom };
    Drag dragFor(Qt::KeyboardModifiers mods) const;

    GraphicsApi m_api;
    std::shared_ptr<Scene> m_sceneStorage;
    Scene& m_scene;
    bool m_secondary = false;
    uint64_t m_referenceRevision = 0, m_overlayRevision = 0, m_imageRevision = 0, m_fitRevision = 0;
    uint64_t m_mirroredReference = ~uint64_t(0), m_mirroredOverlay = ~uint64_t(0), m_mirroredImages = ~uint64_t(0);
    uint64_t m_mirroredList = ~uint64_t(0), m_mirroredFit = 0;
    Camera m_camera;
    SelectionFilter m_filter;
    bool m_fitPending = false;
    bool m_invertZoom = false;
    bool m_drawEdges = true;
    int m_samples = 4;
    bool m_vsync = true;
    QVector3D m_refPressWorld;   // a press on reference geometry: where, until it's a click or a drag
    QPointF m_refPressAt;
    std::function<void(Scene&, double)> m_animate;
    QElapsedTimer m_animClock;
    bool m_flying = false;
    bool m_flyShortestOrientation = false;
    Camera m_flyStart, m_flyGoal;
    QElapsedTimer m_flyClock;
    int m_flyMs = 450;

    NavigationStyle m_navStyle = NavigationStyle::SolidWorks;
    Drag m_drag = Drag::None;
    NavigationTool m_navTool = NavigationTool::Select;
    std::function<QCursor(const QString&, qreal)> m_cursorFactory;
    bool m_navLeft = false;
    // Orbiting (Fusion's): about the point on the model under the cursor where the orbit started, else the middle of
    // what's shown (else the last pivot); fixed for the drag, a marker on it meanwhile (m_pivotOverlay).
    QVector3D orbitPivotAt(QPointF logical) const;
    // The camera's target moved onto the model's surface under a view point (perspective; nothing seen changes): a wheel or a
    // pan from there goes by that point, as Fusion's (nothing under it: as it was).
    void targetSurfaceAt(QPointF logical);
    void startOrbit(QPointF logical);
    void endOrbit();
    bool m_orbiting = false;
    bool m_hasPivot = false;
    QVector3D m_pivot;
    Overlay m_pivotOverlay;
    QPointF m_lastMouse;
    QPointF m_dragAnchor;   // zoom-drag centre (device pixels)
    void navigate(QPointF pos, Qt::KeyboardModifiers mods, bool tellInput);
    bool m_navOnly = false;
    bool navOnly(const QEvent* e) const { return m_navOnly && userInput(e); }
    int m_navEvents = 0;
    int m_framesRendered = 0;
    double m_slowestFrameMs = 0;
    Qt::MouseButtons m_pressed;            // what this view saw pressed and not yet released
    Qt::MouseButtons m_releasesDropped;
    QPointF m_droppedAt;
    Qt::KeyboardModifiers m_droppedMods;
    bool m_leftDown = false;
    bool m_rightHeld = false;
    bool m_bodyDragging = false;
    std::function<bool(QPointF)> m_bodyDragStart;
    std::function<void(QPointF)> m_bodyDragMove;
    std::function<void()> m_bodyDragEnd;
    bool m_boxing = false;
    bool m_toolBox = false;
    SelectMode m_selectMode = SelectMode::Window;
    QPolygonF m_lasso;        // logical pixels
    QPointF m_paintLast;
    void paintAt(QPointF logical);
    QPointF m_leftStart, m_leftNow;   // logical pixels

    // RHI
    std::unique_ptr<QOffscreenSurface> m_fallbackSurface;
    std::unique_ptr<QRhi> m_rhi;
    std::unique_ptr<QRhiSwapChain> m_sc;
    std::unique_ptr<QRhiRenderBuffer> m_ds;
    std::unique_ptr<QRhiRenderPassDescriptor> m_rp;
    bool m_initialized = false;
    int m_graphicsRestarts = 0;
    bool m_restartPending = false;
    bool m_hasSwapChain = false;
    // Offscreen target for grabs (screenshots, scripts): same passes, any backend.
    std::unique_ptr<QRhiTexture> m_grabTex;
    std::unique_ptr<QRhiRenderBuffer> m_grabColor, m_grabDs;
    std::unique_ptr<QRhiTextureRenderTarget> m_grabRt;
    std::unique_ptr<QRhiRenderPassDescriptor> m_grabRp;
    std::unordered_map<QRhiGraphicsPipeline*, std::unique_ptr<QRhiGraphicsPipeline>> m_grabPipelines;
    QSize m_grabSize;

    std::unordered_map<const cc::kernel::MeshData*, GpuMesh> m_meshes;
    std::unique_ptr<QRhiBuffer> m_ubuf;
    std::unique_ptr<QRhiBuffer> m_instances;
    std::unique_ptr<QRhiBuffer> m_outlineIndices;   // one index run for all edges of each highlighted face
    std::unique_ptr<QRhiBuffer> m_threadInstances;
    std::unique_ptr<QRhiBuffer> m_overlay;     // the selection box and the overlay's shapes
    // The overlay (setOverlay), its texts' atlas and where they were last drawn.
    Overlay m_userOverlay;
    Overlay m_baseOverlay, m_toolOverlay, m_jogOverlay, m_annotations;   // (m_userOverlay is them together)
    void mergeOverlays();
    std::vector<QRectF> m_textRects;
    ViewInputHandler* m_input = nullptr;
    struct TextGlyph {
        QRectF atlas;        // pixels in the atlas
        double toneSplit = 0;   // where a two-tone text's first colour ends, from the atlas rect's left (pixels)
    };
    std::vector<TextGlyph> m_textGlyphs;
    QImage m_atlasImage;
    QString m_atlasKey;
    bool m_atlasDirty = false;
    std::unique_ptr<QRhiTexture> m_textAtlas;
    std::unique_ptr<QRhiSampler> m_textSampler;
    std::unique_ptr<QRhiSampler> m_imageSampler, m_repeatImageSampler;
    std::unique_ptr<QRhiShaderResourceBindings> m_textSrb;
    struct Hud {
        QImage image;
        QRect rect;
        bool dirty = true;
        std::unique_ptr<QRhiTexture> tex;
        std::unique_ptr<QRhiShaderResourceBindings> srb;
    };
    std::map<int, Hud> m_huds;
    struct GpuImage {
        ModelImage item;
        std::unique_ptr<QRhiTexture> tex;
        std::unique_ptr<QRhiShaderResourceBindings> srb;
        std::unique_ptr<QRhiBuffer> vertices, uniforms;
        bool dirty = true;
        bool geometryDirty = true;
        int first = 0, count = 0;
    };
    std::map<std::string, GpuImage> m_images;
    struct PreparedImageMesh {
        TopoDS_Shape shape;
        std::shared_ptr<const cc::kernel::MeshData> mesh;
    };
    std::unordered_map<std::string, PreparedImageMesh> m_preparedImageMeshes;
    std::unique_ptr<QRhiGraphicsPipeline> m_imagePipeline;
    std::unique_ptr<QRhiShaderResourceBindings> m_imageLayoutSrb;
    Reference m_reference;
    ReferenceInput* m_refInput = nullptr;
    std::string m_refHover;
    std::vector<std::string> m_refSelection;
    std::string m_refPressed;      // pressed on, not dragging: selected on release
    bool m_refDragging = false;
    cc::kernel::Aabb m_referenceBox;   // its world bounds: near / far must hold it too
    cc::kernel::Aabb viewBounds() const;   // the scene's visible bounds and the reference's
    std::unique_ptr<QRhiGraphicsPipeline> m_refPipeline;
    std::unique_ptr<QRhiBuffer> m_refVbuf;
    std::unique_ptr<QRhiGraphicsPipeline> m_hudPipeline;
    std::unique_ptr<QRhiShaderResourceBindings> m_hudLayoutSrb;   // the pipeline's layout
    std::unique_ptr<QRhiTexture> m_hudDummy;
    std::unique_ptr<QRhiBuffer> m_hudVbuf;
    std::vector<HudInput*> m_hudInputs;
    HudInput* m_hudCapture = nullptr;   // pressed in a HUD: it gets the drag
    HudInput* m_hudHover = nullptr;
    std::function<void()> m_beforeFrame;
    QMatrix4x4 m_lastView;
    QSize m_lastViewport;
    float m_lastPixel = 0;
    bool m_lastOrtho = false;
    HudInput* hudAt(QPointF logical) const;
    std::unique_ptr<QRhiGraphicsPipeline> m_textPipeline;
    std::unique_ptr<QRhiBuffer> m_textVbuf;
    void rebuildTextAtlas();
    std::unique_ptr<QRhiShaderResourceBindings> m_srb;
    std::unique_ptr<QRhiGraphicsPipeline> m_meshPipeline;
    std::unique_ptr<QRhiGraphicsPipeline> m_highlightPipeline;
    std::unique_ptr<QRhiGraphicsPipeline> m_threadPipeline;
    std::unique_ptr<QRhiGraphicsPipeline> m_edgePipeline;
    std::unique_ptr<QRhiGraphicsPipeline> m_hlEdgePipeline;        // highlighted edges: depth tested, not written
    std::unique_ptr<QRhiGraphicsPipeline> m_hlEdgeHiddenPipeline;  // their parts the model hides (the depth test turned round)
    std::unique_ptr<QRhiGraphicsPipeline> m_bgPipeline;
    std::unique_ptr<QRhiGraphicsPipeline> m_overlayPipeline;
    std::unique_ptr<QRhiGraphicsPipeline> m_transparentPipeline;
    std::unique_ptr<QRhiGraphicsPipeline> m_edgeTransparentPipeline;
    std::unique_ptr<QRhiGraphicsPipeline> m_onTopPipeline;       // see-through, over everything (its own front)
    std::unique_ptr<QRhiGraphicsPipeline> m_onTopDepthPipeline;  // its depth first (no colour)
    std::unique_ptr<QRhiGraphicsPipeline> m_edgeOnTopPipeline;
    std::unique_ptr<QRhiGraphicsPipeline> m_previewHiddenPipeline, m_previewHiddenEdgePipeline;
    std::unique_ptr<QRhiGraphicsPipeline> m_silPipeline;
    std::unique_ptr<QRhiBuffer> m_objectUbuf;                  // per-object records (silhouettes)
    std::unique_ptr<QRhiShaderResourceBindings> m_silSrb;
    // Silhouettes: one instance per visible cluster, candidates fetched from a float texture
    // (needs texelFetch and RGBA32F; otherwise every candidate is drawn, as vertex input).
    bool m_silClusters = false;
    quint64 m_objectUbufGen = 0;                                 // bumped when m_objectUbuf is replaced
    std::unique_ptr<QRhiGraphicsPipeline> m_silClusterPipeline;
    std::unique_ptr<QRhiShaderResourceBindings> m_silClusterLayout;
    std::unique_ptr<QRhiTexture> m_silDummy;                     // for m_silClusterLayout
    std::unique_ptr<QRhiSampler> m_silSampler;
    std::unique_ptr<QRhiBuffer> m_silInstances;                  // (first, count) per visible cluster
    // Per object, the clusters a view showed, found with a margin and kept while the view (in the
    // object's frame) turns less than that: orbiting re-tests each object every few frames.
    struct SilCache {
        std::shared_ptr<const cc::kernel::MeshData> mesh;
        bool ortho = false;
        QVector3D eye, dir;          // the object-local eye / view direction it was found for
        float reach = 0;             // perspective: how far the eye may move
        std::vector<quint32> records;   // (first, count) per cluster
        size_t candidates = 0;
    };
    std::vector<SilCache> m_silCache;
    QThreadPool m_cullPool;                                      // helpers for the above
    std::unordered_map<size_t, Refined> m_refined;
    bool m_refineEnabled = true;
    bool m_drawSilhouettes = true;

    FrameStats m_stats;
    QElapsedTimer m_clock;
    qint64 m_lastFrameNs = 0;
    double m_frameMsSmoothed = 0;
    bool m_firstFrameDone = false;
    int m_benchRemaining = 0;
    int m_benchTotal = 0;
    double m_benchSumMs = 0, m_benchWorstMs = 0, m_benchCpuSumMs = 0;
};

} // namespace cc::render
