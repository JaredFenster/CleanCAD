#include "cc/ui/FeatureDialog.h"
#include "DragArrow.h"
#include "cc/ui/MainWindow.h"
#include "cc/ui/DocumentUnits.h"

#include <cc/sketch/Sketch.h>
#include <map>
#include <QStandardItemModel>
#include <set>

#include "cc/ui/SketchStyle.h"
#include "cc/ui/Theme.h"

#include "cc/doc/Assembly.h"
#include "cc/doc/Progress.h"
#include "cc/doc/SheetMetal.h"
#include "cc/doc/StandardParts.h"
#include "cc/doc/Naming.h"
#include "cc/doc/ExtrudeProfiles.h"
#include "cc/render/Viewport.h"
#include "cc/ui/Canvas.h"

#include <BRepAdaptor_Curve.hxx>
#include <BRepAdaptor_Surface.hxx>
#include <BRepAlgoAPI_Common.hxx>
#include <BRepBndLib.hxx>
#include <BRepBuilderAPI_Copy.hxx>
#include <BRepTools.hxx>
#include <BRepAdaptor_Curve2d.hxx>
#include <BRepClass3d_SolidClassifier.hxx>
#include <BRepClass_FaceClassifier.hxx>
#include <TopExp_Explorer.hxx>
#include <BRepIntCurveSurface_Inter.hxx>
#include <BRepBuilderAPI_MakeVertex.hxx>
#include <BRepExtrema_DistShapeShape.hxx>
#include <BRepPrimAPI_MakePrism.hxx>
#include <BRep_Builder.hxx>
#include <BRep_Tool.hxx>
#include <Bnd_Box.hxx>
#include <GCPnts_AbscissaPoint.hxx>
#include <GeomAPI_ProjectPointOnSurf.hxx>
#include <Geom_Surface.hxx>
#include <Standard_Failure.hxx>
#include <TopoDS_Compound.hxx>
#include <gp_Trsf.hxx>
#include <gp_Lin.hxx>
#include <BRepGProp.hxx>
#include <GProp_GProps.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Face.hxx>
#include <gp_Ax3.hxx>
#include <gp_Pnt2d.hxx>

#include <QAbstractButton>
#include <QAbstractSpinBox>
#include <QApplication>
#include <QPlainTextEdit>
#include <QTableWidget>
#include <QHeaderView>
#include <QClipboard>
#include <QFileDialog>
#include <QFile>
#include <QTextEdit>
#include <QMenu>
#include <QAbstractItemView>
#include <QCheckBox>
#include <QPushButton>
#include <QComboBox>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QToolButton>
#include <QVBoxLayout>
#include <QLineEdit>
#include <QMouseEvent>
#include <QRegularExpression>
#include <QSettings>
#include <QSpinBox>
#include <QCoreApplication>
#include <QPointer>
#include <QPainter>
#include <QThreadPool>
#include <QTimer>

#include <algorithm>
#include <cmath>
#include <cstdlib>

#include <spdlog/spdlog.h>

#include <QElapsedTimer>
#include <TopTools_ListOfShape.hxx>
#include <QEventLoop>

namespace {

// A value box in the view (theme.md 7): a field's white (the panel's in dark) with its border, the value selected in the
// accent at 25%, the text in the text's own colour.
QString valueBoxStyle(const QColor& border)
{
    const QColor sel = cc::ui::theme::withAlpha(cc::ui::theme::pal().accentFill, 0.25);
    return QStringLiteral("QLineEdit { background: %1; color: %2; border: 2px solid %3; border-radius: 3px;"
                          " font-size: 13px; font-weight: 600; padding: 3px 6px;"
                          " selection-background-color: rgba(%4, %5); selection-color: %2; }")
        .arg(cc::ui::theme::pal().field.name(), cc::ui::theme::pal().text.name(), border.name(),
             QStringLiteral("%1, %2, %3").arg(sel.red()).arg(sel.green()).arg(sel.blue()), QString::number(sel.alpha()));
}

// Keys anywhere in the window (but text fields): to a callback first.
class KeyRouter : public QObject {
public:
    KeyRouter(QObject* parent, std::function<bool(QObject*, QKeyEvent*)> fn) : QObject(parent), m_fn(std::move(fn)) {}
    bool eventFilter(QObject* o, QEvent* e) override
    {
        return e->type() == QEvent::KeyPress && m_fn(o, static_cast<QKeyEvent*>(e));
    }

private:
    std::function<bool(QObject*, QKeyEvent*)> m_fn;
};

// CLEANCAD_TIMING=1: how long previews take, in the log.
bool timingLog()
{
    static const bool on = qEnvironmentVariableIntValue("CLEANCAD_TIMING") != 0;
    return on;
}
} // namespace

namespace cc::ui {

using cc::doc::Json;
using Values = std::map<std::string, Json>;

namespace {

// ---- Field helpers -----------------------------------------------------------------------------

// A path or boundary: a sketch curve clicked brings those joined to it end to end (Fusion's chain selection).
FieldSpec chained(FieldSpec f)
{
    f.chain = true;
    return f;
}

FieldSpec groupedPaths(FieldSpec f)
{
    f.pathGroups = true;
    return f;
}

FieldSpec sel(std::string key, QString label, PickKind k, bool multi = true, bool optional = false)
{
    FieldSpec f;
    f.kind = FieldSpec::Select;
    f.key = std::move(key);
    f.label = std::move(label);
    f.pick = k;
    f.multi = multi;
    f.optional = optional;
    return f;
}
FieldSpec val(std::string key, QString label, QString text, const char* unit = "mm")
{
    FieldSpec f;
    f.kind = FieldSpec::Value;
    f.key = std::move(key);
    f.label = std::move(label);
    f.text = std::move(text);
    f.unit = unit;
    return f;
}
FieldSpec choice(std::string key, QString label, std::vector<std::pair<QString, std::string>> c, QString def = {})
{
    FieldSpec f;
    f.kind = FieldSpec::Choice;
    f.key = std::move(key);
    f.label = std::move(label);
    f.choices = std::move(c);
    f.text = std::move(def);
    return f;
}
FieldSpec check(std::string key, QString label, bool on = false)
{
    FieldSpec f;
    f.kind = FieldSpec::Check;
    f.key = std::move(key);
    f.label = std::move(label);
    f.on = on;
    return f;
}
// The extrude's Flip: a button (SolidWorks' Reverse Direction), pressed in while flipped.
FieldSpec flipButton()
{
    FieldSpec f = check("flip", QObject::tr("Flip"));
    f.text = QStringLiteral("\u21C5  ") + QObject::tr("Flip Direction");
    return f;
}
FieldSpec count(std::string key, QString label, int v, int lo = 1, int hi = 500)
{
    FieldSpec f;
    f.kind = FieldSpec::Count;
    f.key = std::move(key);
    f.label = std::move(label);
    f.count = v;
    f.lo = lo;
    f.hi = hi;
    return f;
}
// In the dialog's Advanced section.
FieldSpec adv(FieldSpec f)
{
    f.advanced = true;
    return f;
}
// A selection that needs at least n picks.
FieldSpec atLeast(FieldSpec f, int n)
{
    f.minPicks = n;
    return f;
}
// Shown while `key` is one of `vals`.
FieldSpec when(FieldSpec f, std::string key, std::vector<std::string> vals)
{
    f.shown = [key, vals](const Values& v) {
        auto it = v.find(key);
        return it != v.end() && it->second.is_string() &&
               std::find(vals.begin(), vals.end(), it->second.get<std::string>()) != vals.end();
    };
    return f;
}
// Shown while every key is one of its values.
FieldSpec whenAll(FieldSpec f, std::vector<std::pair<std::string, std::vector<std::string>>> conds)
{
    f.shown = [conds](const Values& v) {
        for (const auto& [key, vals] : conds) {
            auto it = v.find(key);
            if (it == v.end() || !it->second.is_string() ||
                std::find(vals.begin(), vals.end(), it->second.get<std::string>()) == vals.end())
                return false;
        }
        return true;
    };
    return f;
}
FieldSpec whenOn(FieldSpec f, std::string key, bool on = true)
{
    f.shown = [key, on](const Values& v) {
        auto it = v.find(key);
        return it != v.end() && it->second.is_boolean() && it->second.get<bool>() == on;
    };
    return f;
}

const std::vector<std::pair<QString, std::string>> kOps = {
    {QObject::tr("Join"), "join"}, {QObject::tr("Cut"), "cut"}, {QObject::tr("Intersect"), "intersect"},
    {QObject::tr("New Body"), "new"}, {QObject::tr("New Component"), "component"}};

// Echo the tool in the Operation field. The sign and the full label remain
// legible without having to tell the two preview colours apart.
QIcon operationIcon(const std::string& op)
{
    if (op != "join" && op != "cut" && op != "intersect")
        return {};
    const auto& pal = theme::pal();
    const QColor fill = theme::withAlpha(op == "join" ? pal.modelBody : pal.previewCut, 1);
    QPixmap pm(32, 32);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing);
    p.setBrush(fill);
    p.setPen(QPen(fill.darker(135), 2));
    if (op == "intersect") {
        p.setBrush(Qt::NoBrush);
        p.drawEllipse(QPointF(11, 16), 9, 9);
        p.drawEllipse(QPointF(21, 16), 9, 9);
        p.setBrush(fill);
        p.drawEllipse(QPointF(16, 16), 3, 6);
    } else {
        p.drawRoundedRect(QRectF(3, 3, 26, 26), 6, 6);
        p.setPen(QPen(theme::inkOn(fill), 3.5, Qt::SolidLine, Qt::RoundCap));
        p.drawLine(9, 16, 23, 16);
        if (op == "join")
            p.drawLine(16, 9, 16, 23);
    }
    return QIcon(pm);
}

const std::vector<std::pair<QString, std::string>> kDirections = {
    {QObject::tr("One Side"), "one"}, {QObject::tr("Two Sides"), "two"}, {QObject::tr("Symmetric"), "symmetric"}};
std::vector<std::pair<QString, std::string>> isoSizes()
{
    std::vector<std::pair<QString, std::string>> out;
    for (const char* s : {"M2", "M2.5", "M3", "M4", "M5", "M6", "M8", "M10", "M12", "M14", "M16", "M20", "M24"})
        out.push_back({s, s});
    return out;
}

std::string& pendingImage()
{
    static std::string s;
    return s;
}
std::pair<int, int>& pendingImageSize()
{
    static std::pair<int, int> s{0, 0};
    return s;
}

const Json& get(const Values& v, const std::string& k)
{
    static const Json none;
    auto it = v.find(k);
    return it == v.end() ? none : it->second;
}
bool has(const Values& v, const std::string& k)
{
    const Json& j = get(v, k);
    return !j.is_null() && !(j.is_array() && j.empty()) && !(j.is_string() && j.get<std::string>().empty());
}
// Shown while the selection `key` has a pick (a hole's Distance 1 under Reference 1).
FieldSpec whenPicked(FieldSpec f, std::string key)
{
    f.shown = [key](const Values& v) { return has(v, key); };
    return f;
}
// May it stay empty, as the values are?
bool optionalNow(const FieldSpec& f, const Values& v)
{
    return f.optional || (f.optionalWhen && f.optionalWhen(v));
}

// ---- A joint's place (Joint, As-built Joint, Joint Origin, Mate) ----

// An <origin> as a field holds it already (the origin's planes, a joint origin, a Ctrl-held face's snap point, ...)?
bool isOriginPick(const Json& p)
{
    if (!p.is_object())
        return false;
    for (const char* k : {"joint_origin", "geometry", "ref", "between", "edges", "at"})
        if (p.contains(k))
            return true;
    return false;
}
// A pick as an <origin>: a face / edge / vertex snapped (no snap given: none stored), or one that's an origin already.
Json originOfPick(const Json& pick, const std::string& snap)
{
    if (isOriginPick(pick))
        return pick;
    Json o{{"ref", pick}};
    if (!snap.empty())
        o["snap"] = snap;
    return o;
}
std::string textOf(const Values& v, const std::string& key)
{
    const Json& j = get(v, key);
    return j.is_string() ? j.get<std::string>() : std::string();
}
std::vector<Json> picksOf(const Values& v, const std::string& key)
{
    const Json& j = get(v, key);
    if (j.is_array())
        return std::vector<Json>(j.begin(), j.end());
    if (j.is_null())
        return {};
    return {j};
}
// The keys of one side's place: its pick, snap, mode (Fusion's Simple | Between Two Faces | Two Edge Intersection) and the
// mode's faces / edges. Empty: the dialog hasn't that one.
// `normal`: its Normal Axis (which of the origin's axes takes the snap's direction: x | y | z, the origin's "normal").
struct PlaceKeys {
    std::string pick, snap, mode, planes, edges, normal;
};
PlaceKeys placeKeys(const std::string& pick)
{
    if (pick == "_b" || pick == "_a") {
        const std::string s = pick.substr(1);
        return {pick, "_snap_" + s, "_mode_" + s, "_planes_" + s, "_edges_" + s, "_normal_" + s};
    }
    if (pick == "_at")
        return {pick, "_snap", "_mode", "_planes", "_edges", "_normal"};
    if (pick == "_origin")
        return {pick, "", "", "", "", "_normal_origin"};   // (As-built's Position)
    return {pick, "", "", "", "", ""};
}
// The place's Normal Axis as its origin says it: "x" | "y", "" for z (the default, said by nothing).
std::string normalOfPlace(const Values& v, const PlaceKeys& k)
{
    if (k.normal.empty())
        return {};
    const auto it = v.find(k.normal);
    const std::string n = it != v.end() && it->second.is_string() ? it->second.get<std::string>() : std::string();
    return n == "x" || n == "y" ? n : std::string();
}
Json jointPlaceAsPicked(const Values& v, const PlaceKeys& k, const Json* over);
// Its origin; `over` in place of the pick (a hovered one), turned by its Normal Axis. Null till it's complete.
Json jointPlace(const Values& v, const PlaceKeys& k, const Json* over = nullptr)
{
    Json o = jointPlaceAsPicked(v, k, over);
    if (o.is_null() || k.normal.empty() || !o.is_object())
        return o;
    o.erase("normal");   // (the field says it: loaded into it when editing)
    if (const std::string n = normalOfPlace(v, k); !n.empty())
        o["normal"] = n;
    return o;
}
Json jointPlaceAsPicked(const Values& v, const PlaceKeys& k, const Json* over)
{
    const std::string mode = k.mode.empty() ? std::string() : textOf(v, k.mode);
    Json pick = over ? *over : (picksOf(v, k.pick).empty() ? Json() : picksOf(v, k.pick).front());
    if (pick.is_string())
        pick = Json();   // (a body: As-built's components, not a place)
    std::string snap = k.snap.empty() ? std::string() : textOf(v, k.snap);
    if (!k.snap.empty() && snap.empty())
        snap = "center";
    if (mode == "between") {
        const auto faces = picksOf(v, k.planes);
        if (faces.size() < 2)
            return Json();
        Json o{{"between", Json::array({faces[0], faces[1]})}};
        if (!pick.is_null())
            o["at"] = originOfPick(pick, snap);
        return o;
    }
    if (mode == "edges") {
        const auto edges = picksOf(v, k.edges);
        if (edges.size() < 2)
            return Json();
        return Json{{"edges", Json::array({edges[0], edges[1]})}};
    }
    return pick.is_null() ? Json() : originOfPick(pick, snap);
}
// Back into the fields (editing).
void jointPlaceBack(const Json& o0, Json& out, const PlaceKeys& k)
{
    if (!o0.is_object())
        return;
    // Its Normal Axis into its field (z when it says none); the rest as before.
    Json o = o0;
    if (!k.normal.empty()) {
        const std::string n = o.contains("normal") && o["normal"].is_string() ? o["normal"].get<std::string>() : std::string("z");
        out[k.normal] = n == "x" || n == "y" ? n : std::string("z");
        o.erase("normal");
    }
    const auto place = [&](const Json& p) {
        if (p.contains("ref") && !p.contains("at") && p.size() <= 2 && (p.size() == 1 || p.contains("snap"))) {
            out[k.pick] = p["ref"];
            if (!k.snap.empty())
                out[k.snap] = p.value("snap", "center");
        } else if (isOriginPick(p)) {
            out[k.pick] = p;
        }
    };
    if (!k.mode.empty() && o.contains("between") && o["between"].is_array()) {
        out[k.mode] = "between";
        out[k.planes] = o["between"];
        if (o.contains("at") && o["at"].is_object())
            place(o["at"]);
        return;
    }
    if (!k.mode.empty() && o.contains("edges") && o["edges"].is_array()) {
        out[k.mode] = "edges";
        out[k.edges] = o["edges"];
        return;
    }
    place(o);
}
const std::vector<std::pair<QString, std::string>>& placeModes()
{
    static const std::vector<std::pair<QString, std::string>> m = {
        {QObject::tr("Simple"), "simple"}, {QObject::tr("Between Two Faces"), "between"}, {QObject::tr("Two Edge Intersection"), "edges"}};
    return m;
}
// Which of a face's snap points an origin is (cc::doc::JointSnap's kinds), "" if it isn't one.
std::string snapKindOf(const Json& o)
{
    if (!o.is_object() || !o.contains("ref"))
        return {};
    if (!o.contains("at")) {
        const std::string s = o.value("snap", std::string("center"));
        return s == "start" ? "axis_start" : s == "end" ? "axis_end" : "center";
    }
    const Json& at = o["at"];
    if (!at.is_object() || !at.contains("ref") || !at["ref"].is_object())
        return {};
    const Json& r = at["ref"];
    const bool vertex = r.value("kind", std::string()) == "vertex" || r.contains("vertex");
    if (vertex)
        return "corner";
    const std::string s = at.value("snap", std::string("center"));
    return s == "middle" ? "midpoint" : s == "loop" ? "loop_center" : "circle_center";
}
QString snapWord(const std::string& kind)
{
    if (kind == "axis_start")
        return QObject::tr("axis start");
    if (kind == "axis_end")
        return QObject::tr("axis end");
    if (kind == "circle_center")
        return QObject::tr("circle centre");
    if (kind == "corner")
        return QObject::tr("corner");
    if (kind == "midpoint")
        return QObject::tr("edge middle");
    if (kind == "loop_center")
        return QObject::tr("outline centre");
    return QObject::tr("centre");
}
// Between two faces, the place itself may stay empty (the first face's centre).
FieldSpec betweenOptional(FieldSpec f, const std::string& mode)
{
    f.optionalWhen = [mode](const Values& v) { return textOf(v, mode) == "between"; };
    return f;
}
// One side's mode and its faces / edges fields (shown in that mode), before its pick.
std::vector<FieldSpec> placeModeFields(const PlaceKeys& k, const QString& n)
{
    FieldSpec planes = when(sel(k.planes, QObject::tr("Faces %1").arg(n).trimmed(), PickKind::Faces), k.mode, {"between"});
    planes.minPicks = planes.maxPicks = 2;
    FieldSpec edges = when(sel(k.edges, QObject::tr("Edges %1").arg(n).trimmed(), PickKind::Edges), k.mode, {"edges"});
    edges.minPicks = edges.maxPicks = 2;
    return {choice(k.mode, QObject::tr("Mode %1").arg(n).trimmed(), placeModes()), planes, edges};
}
// A place's Normal Axis: which of its origin's axes takes the pick's normal (a face's, a hole's axis, an edge's way): X / Y /
// Z buttons in the triad's colours (Z, today's, the default). The keys X / Y / Z set the active place's (dialogKey).
FieldSpec normalAxisField(const PlaceKeys& k, const QString& n)
{
    FieldSpec f = choice(k.normal, QObject::tr("Normal Axis %1").arg(n).trimmed(), {{QStringLiteral("X"), "x"}, {QStringLiteral("Y"), "y"}, {QStringLiteral("Z"), "z"}},
                         QStringLiteral("z"));
    f.buttons = true;
    f.columns = 3;
    f.axisColours = true;
    return f;
}

// Straight edges only (a hole's reference edges).
FieldSpec straight(FieldSpec f)
{
    f.linesOnly = true;
    return f;
}
// The default: each value under its key ("_" keys are the dialog's own).
Json plain(const Values& v)
{
    Json d = Json::object();
    for (const auto& [k, j] : v)
        if (!k.empty() && k[0] != '_' && has(v, k))
            d[k] = j;
    return d;
}
// Profile picks ({"sketch", "at": [u, v]} each) as the feature's "profiles" (one sketch's).
// Only sketches attached to this exact face and currently visible divide it.
// Store their ids so subsequent edits and file reopen use the same boundaries.
Json faceProfile(const Json& face, const cc::doc::RegenResultPtr& last,
                 const std::function<bool(const std::string&)>& shown)
{
    Json pick = {{"face", face}};
    if (!last || !last->definition || !last->finalState)
        return pick;
    for (const auto& [sid, geometry] : last->finalState->sketches) {
        if (!geometry || geometry->profiles.empty() || (shown && !shown(sid)))
            continue;
        const auto feature = last->definition->feature(sid);
        if (!feature)
            continue;
        const Json support = feature->data.value("plane", Json());
        if (!support.is_object() || !support.contains("face") || support.value("body", "") != face.value("body", ""))
            continue;
        const auto resolved = cc::doc::resolveReference(*last->finalState, support);
        if (resolved.ok() && std::find(resolved.topo.begin(),resolved.topo.end(),face.value("topo",-1)) != resolved.topo.end())
            pick["outside"].push_back(sid);
    }
    return pick;
}

Json profilesOf(const Json& picks)
{
    if (picks.is_object())
        return picks;   // as the feature has it (editing, not picked anew)
    Json out = Json::object();
    Json at = Json::array(), faces = Json::array();
    for (const Json& p : picks) {
        if (p.is_object() && p.contains("face")) {
            if (p.contains("outside")) {
                auto& groups = out["outside"];
                while (groups.size() < faces.size())
                    groups.push_back(Json::array());
                groups.push_back(p["outside"]);
            }
            faces.push_back(p["face"]);   // a planar face of a body (extrude)
            continue;
        }
        if (!p.is_object() || !p.contains("sketch"))
            continue;
        if (!out.contains("sketch"))
            out["sketch"] = p["sketch"];
        if (p["sketch"] == out["sketch"])
            at.push_back(p["at"]);
    }
    if (!out.contains("sketch") && faces.empty())
        return nullptr;
    if (out.contains("sketch"))
        out["at"] = at;
    if (!faces.empty())
        out["faces"] = faces;
    return out;
}
// Edge / face picks of an "edges or faces" field split for the feature.
void splitEdgesFaces(Json& d, const Json& picks)
{
    Json edges = Json::array(), faces = Json::array();
    for (const Json& p : picks)
        (p.value("kind", "") == "face" ? faces : edges).push_back(p);
    d.erase("edges");
    if (!edges.empty())
        d["edges"] = edges;
    if (!faces.empty())
        d["faces"] = faces;
}

std::map<std::string, FeatureSpec> buildSpecs()
{
    std::map<std::string, FeatureSpec> m;
    auto add = [&](const std::string& cmd, FeatureSpec s) { m[cmd] = std::move(s); };

    // ---- Create
    {
        // Fusion's dialog with SolidWorks' end conditions, a second side with its own end, a
        // direction of its own and thin walls.
        FeatureSpec s{"extrude", QObject::tr("Extrude"), {}, {}};
        const std::vector<std::pair<QString, std::string>> ends = {
            {QObject::tr("Distance"), "distance"}, {QObject::tr("Through All"), "all"},
            {QObject::tr("Up To Object"), "to"}, {QObject::tr("Up To Next"), "next"},
            {QObject::tr("Up To Body"), "body"}};
        const std::vector<std::string> walls = {"one", "symmetric", "two"};
        FieldSpec cap = val("thin_cap", QObject::tr("Cap Thickness"), "1 mm");
        cap.shown = [walls](const Values& v) {
            const Json& t = get(v, "thin");
            const Json& c = get(v, "_cap");
            return t.is_string() && std::find(walls.begin(), walls.end(), t.get<std::string>()) != walls.end() &&
                   c.is_boolean() && c.get<bool>();
        };
        // Fusion's rows first; the rest (other planes' profiles, where it starts, its own
        // direction, thin walls) folded under Advanced.
        s.fields = {
            sel("profiles", QObject::tr("Profiles / Faces"), PickKind::Profiles),
            choice("extent", QObject::tr("Extent Type"), ends),
            flipButton(),
            choice("direction", QObject::tr("Direction"), kDirections),
            // Symmetric: the distance per side or the whole (Fusion's Measurement, under Direction).
            whenAll(choice("measure", QObject::tr("Measurement"),
                           {{QObject::tr("Half Length"), "half"}, {QObject::tr("Whole Length"), "whole"}}),
                    {{"direction", {"symmetric"}}, {"extent", {"distance"}}}),
            when(val("distance", QObject::tr("Distance"), "10 mm"), "extent", {"distance"}),
            val("taper", QObject::tr("Taper Angle"), "0 deg", "deg"),
            when(sel("to", QObject::tr("Object"), PickKind::Target, false), "extent", {"to"}),
            when(val("to_offset", QObject::tr("Object Offset"), "0 mm"), "extent", {"to"}),
            when(sel("to_body", QObject::tr("Body"), PickKind::Bodies, false), "extent", {"body"}),
            when(choice("extent2", QObject::tr("Extent Type (Side 2)"), ends), "direction", {"two"}),
            whenAll(val("distance2", QObject::tr("Distance (Side 2)"), "10 mm"), {{"direction", {"two"}}, {"extent2", {"distance"}}}),
            whenAll(sel("to2", QObject::tr("Object (Side 2)"), PickKind::Target, false), {{"direction", {"two"}}, {"extent2", {"to"}}}),
            whenAll(val("to_offset2", QObject::tr("Object Offset (Side 2)"), "0 mm"), {{"direction", {"two"}}, {"extent2", {"to"}}}),
            whenAll(sel("to_body2", QObject::tr("Body (Side 2)"), PickKind::Bodies, false), {{"direction", {"two"}}, {"extent2", {"body"}}}),
            when(val("taper2", QObject::tr("Taper Angle (Side 2)"), "0 deg", "deg"), "direction", {"two"}),
            choice("op", QObject::tr("Operation"), kOps),
            adv(sel("_profiles2", QObject::tr("Secondary Profiles"), PickKind::Profiles, true, true)),
            adv(choice("start", QObject::tr("Start"),
                       {{QObject::tr("Profile Plane"), "profile"}, {QObject::tr("Offset"), "offset"},
                        {QObject::tr("From Object"), "surface"}, {QObject::tr("From Vertex"), "vertex"}})),
            adv(when(val("start_offset", QObject::tr("Start Offset"), "0 mm"), "start", {"offset"})),
            adv(when(sel("start_ref", QObject::tr("Start Object"), PickKind::Target, false), "start", {"surface", "vertex"})),
            adv(sel("along", QObject::tr("Direction of Extrusion"), PickKind::Axis, false, true)),
            adv(choice("thin", QObject::tr("Thin Feature"),
                       {{QObject::tr("None"), ""}, {QObject::tr("One Side"), "one"}, {QObject::tr("Symmetric"), "symmetric"},
                        {QObject::tr("Two Sides"), "two"}})),
            adv(when(val("thin_thickness", QObject::tr("Wall Thickness"), "1 mm"), "thin", walls)),
            adv(when(val("thin_thickness2", QObject::tr("Wall Thickness (Inside)"), "1 mm"), "thin", {"two"})),
            adv(when(check("thin_flip", QObject::tr("Wall Inside")), "thin", {"one"})),
            adv(when(check("_cap", QObject::tr("Cap Ends")), "thin", walls)),
            adv(cap),
        };
        s.build = [](const Values& v) {
            Json d = plain(v);
            d["profiles"] = profilesOf(get(v, "profiles"));
            if (get(v, "start") == "profile")
                d.erase("start");   // (the default)
            // Secondary profiles (other planes): one entry per sketch, one for the faces.
            const Json& sec = get(v, "_profiles2");
            const bool stored = sec.is_array() && std::any_of(sec.begin(), sec.end(), [](const Json& p) {
                return p.contains("faces") || p.contains("select") || p.contains("regions") ||
                       (p.contains("at") && p["at"].is_array() && !p["at"].empty() && p["at"][0].is_array());
            });
            if (stored) {
                d["profiles2"] = sec;   // (editing: as the feature has them)
            } else if (sec.is_array() && !sec.empty()) {
                Json out = Json::array(), faces = Json::array();
                std::map<std::string, Json> bySketch;
                for (const Json& p : sec) {
                    if (p.contains("face"))
                        faces.push_back(p["face"]);
                    else if (p.contains("sketch") && p.contains("at"))
                        bySketch[p["sketch"].get<std::string>()].push_back(p["at"]);
                }
                for (auto& [sk, at] : bySketch)
                    out.push_back({{"sketch", sk}, {"at", at}});
                if (!faces.empty())
                    out.push_back({{"faces", faces}});
                d["profiles2"] = out;
            }
            return d;
        };
        s.arrow = "distance";
        s.arrow2 = "distance2";
        s.compact = true;
        s.toolPreview = true;
        add("extrude", s);
        // Press Pull (Q) on a flat face, a profile or nothing: Extrude, titled so (SolidCraft's); its first pick an edge, a
        // curved face or a blend face goes where Q sends it.
        s.title = QObject::tr("Press Pull");
        s.pressPull = true;
        add("press_pull", s);
    }
    {
        FeatureSpec s{"revolve", QObject::tr("Revolve"), {}, {}};
        s.fields = {
            sel("profiles", QObject::tr("Profiles"), PickKind::Profiles),
            sel("axis", QObject::tr("Axis"), PickKind::Axis, false),
            choice("extent", QObject::tr("Type"), {{QObject::tr("Full"), "full"}, {QObject::tr("Angle"), "angle"}}),
            when(choice("direction", QObject::tr("Direction"), kDirections), "extent", {"angle"}),
            when(val("angle", QObject::tr("Angle"), "180 deg", "deg"), "extent", {"angle"}),
            when(val("angle2", QObject::tr("Angle (Side 2)"), "90 deg", "deg"), "direction", {"two"}),
            choice("op", QObject::tr("Operation"), kOps),
        };
        s.build = [](const Values& v) {
            Json d = plain(v);
            d["profiles"] = profilesOf(get(v, "profiles"));
            if (get(v, "extent") == "full")
                d.erase("direction");
            return d;
        };
        // SolidCraft's arc through the profile, its handle (a second for Symmetric / Two Sides) snapping to 5 degrees.
        s.arrow = "angle";
        s.arrow2 = "angle2";
        s.dial = true;
        s.dialStep = 5;
        s.toolPreview = true;
        add("revolve", s);
    }
    {
        FeatureSpec s{"sweep", QObject::tr("Sweep"), {}, {}};
        s.fields = {
            sel("profiles", QObject::tr("Profile"), PickKind::Profiles),
            chained(sel("path", QObject::tr("Path"), PickKind::Path)),
            chained(sel("guide", QObject::tr("Guide Rail"), PickKind::Path, true, true)),
            choice("orientation", QObject::tr("Orientation"),
                   {{QObject::tr("Perpendicular"), "perpendicular"}, {QObject::tr("Parallel"), "parallel"}}),
            val("twist", QObject::tr("Twist Angle"), "0 deg", "deg"),
            choice("op", QObject::tr("Operation"), kOps),
        };
        s.build = [](const Values& v) {
            Json d = plain(v);
            d["profiles"] = profilesOf(get(v, "profiles"));
            return d;
        };
        s.toolPreview = true;
        add("sweep", s);
    }
    {
        FeatureSpec s{"loft", QObject::tr("Loft"), {}, {}};
        s.fields = {
            atLeast(sel("_sections", QObject::tr("Profiles / Faces"), PickKind::Profiles), 2),
            groupedPaths(sel("guides", QObject::tr("Guide Curves"), PickKind::Path, true, true)),
            chained(sel("centerline", QObject::tr("Centerline"), PickKind::Path, true, true)),
            adv(val("guide_tolerance", QObject::tr("Guide Tolerance"), "0.01 mm")),
            check("ruled", QObject::tr("Ruled")),
            check("closed", QObject::tr("Closed")),
            choice("op", QObject::tr("Operation"), kOps),
        };
        s.build = [](const Values& v) {
            Json d = plain(v);
            Json sections = Json::array();   // one per pick, in order
            for (const Json& p : get(v, "_sections")) {
                const bool picked = p.is_object() && p.contains("at") && p["at"].is_array() && !p["at"].empty() &&
                                    p["at"][0].is_number();
                sections.push_back(picked ? Json{{"sketch", p["sketch"]}, {"at", Json::array({p["at"]})}} : p);
            }
            d["sections"] = sections;
            d["common_knots"] = true;   // (spline sections on one knot vector: Common.h commonKnotSections)
            return d;
        };
        s.load = [](const Json& d) {
            Json out = d;
            if (!out.contains("guides") && out.contains("rails"))
                out["guides"] = out["rails"];
            return out;
        };
        s.toolPreview = true;
        add("loft", s);
    }
    auto ribWeb = [](const std::string& type, const QString& title, bool web) {
        FeatureSpec s{type, title, {}, {}};
        s.fields = {sel("_curves", QObject::tr("Curves"), PickKind::SketchCurves),
                    val("thickness", QObject::tr("Thickness"), web ? "2 mm" : "3 mm")};
        if (web) {
            s.fields.push_back(val("depth", QObject::tr("Depth"), ""));
        } else {
            s.fields.push_back(choice("direction", QObject::tr("Thickness Options"),
                                      {{QObject::tr("Symmetric"), "symmetric"}, {QObject::tr("One Direction"), "one"}}));
            s.fields.push_back(check("flip_depth", QObject::tr("Flip Depth")));
        }
        s.fields.push_back(flipButton());
        s.fields.push_back(check("extend", QObject::tr("Extend"), true));
        s.build = [](const Values& v) {
            Json d = plain(v);
            Json curves = Json::array();
            for (const Json& p : get(v, "_curves")) {
                if (!d.contains("sketch"))
                    d["sketch"] = p["sketch"];
                if (p["sketch"] == d["sketch"])
                    curves.push_back(p["curve"]);
            }
            d["curves"] = curves;
            return d;
        };
        s.toolPreview = true;
        return s;
    };
    add("rib", ribWeb("rib", QObject::tr("Rib"), false));
    add("web", ribWeb("web", QObject::tr("Web"), true));
    {
        FeatureSpec s{"hole", QObject::tr("Hole"), {}, {}};
        s.fields = {
            // Fusion's single hole first: a click on a face puts it there. (Sketch points selected
            // first, or the command started from a sketch: at those.)
            choice("_placement", QObject::tr("Placement"),
                   {{QObject::tr("On Face"), "face"}, {QObject::tr("At Sketch Points"), "sketch"}}),
            when(sel("_points", QObject::tr("Sketch Points"), PickKind::SketchPoints), "_placement", {"sketch"}),
            when(sel("_facepts", QObject::tr("Face"), PickKind::Faces), "_placement", {"face"}),
            // SolidCraft's reference edges: the one place held at a distance from each (click into Reference 1 first).
            when(straight(sel("_ref1", QObject::tr("Reference 1"), PickKind::Edges, false, true)), "_placement", {"face"}),
            whenPicked(val("_dist1", QObject::tr("Distance 1"), QString()), "_ref1"),
            when(straight(sel("_ref2", QObject::tr("Reference 2"), PickKind::Edges, false, true)), "_placement", {"face"}),
            whenPicked(val("_dist2", QObject::tr("Distance 2"), QString()), "_ref2"),
            choice("type", QObject::tr("Hole Type"),
                   {{QObject::tr("Simple"), "simple"}, {QObject::tr("Counterbore"), "counterbore"},
                    {QObject::tr("Countersink"), "countersink"}}),
            choice("tap", QObject::tr("Hole Tap Type"),
                   {{QObject::tr("Simple"), "simple"}, {QObject::tr("Clearance"), "clearance"}, {QObject::tr("Tapped"), "tapped"}}),
            when(choice("size", QObject::tr("Size"), isoSizes(), "M6"), "tap", {"clearance", "tapped"}),
            when(choice("fit", QObject::tr("Fit"),
                        {{QObject::tr("Normal"), "normal"}, {QObject::tr("Close"), "close"}, {QObject::tr("Loose"), "loose"}}),
                 "tap", {"clearance"}),
            when(val("diameter", QObject::tr("Diameter"), "6 mm"), "tap", {"simple"}),
            choice("extent", QObject::tr("Extents"),
                   {{QObject::tr("Distance"), "distance"}, {QObject::tr("All"), "all"},
                    {QObject::tr("To Next"), "next"}, {QObject::tr("To Object"), "to"}}),
            when(val("depth", QObject::tr("Depth"), "10 mm"), "extent", {"distance"}),
            when(sel("to", QObject::tr("Depth Target"), PickKind::Target, false), "extent", {"to"}),
            when(choice("tip", QObject::tr("Drill Point"), {{QObject::tr("Angle"), "angle"}, {QObject::tr("Flat"), "flat"}}),
                 "extent", {"distance", "all"}),
            when(val("cbore_diameter", QObject::tr("Counterbore Diameter"), "10 mm"), "type", {"counterbore"}),
            when(val("cbore_depth", QObject::tr("Counterbore Depth"), "5 mm"), "type", {"counterbore"}),
            when(val("csink_diameter", QObject::tr("Countersink Diameter"), "12 mm"), "type", {"countersink"}),
            when(val("csink_angle", QObject::tr("Countersink Angle"), "90 deg", "deg"), "type", {"countersink"}),
            when(check("modeled", QObject::tr("Modeled")), "tap", {"tapped"}),
            flipButton(),
        };
        s.build = [](const Values& v) {
            Json d = plain(v);
            if (get(v, "_placement") == "face") {
                Json at = Json::array();
                for (const Json& p : get(v, "_facepts")) {
                    if (!d.contains("face"))
                        d["face"] = p["ref"];
                    at.push_back(p["at"]);
                }
                d["at"] = at;
                Json refs = Json::array();
                for (const char* k : {"1", "2"})
                    if (has(v, std::string("_ref") + k) && has(v, std::string("_dist") + k))
                        refs.push_back({{"edge", get(v, std::string("_ref") + k)}, {"distance", get(v, std::string("_dist") + k)}});
                if (!refs.empty())
                    d["references"] = refs;
            } else {
                Json pts = Json::array();
                for (const Json& p : get(v, "_points")) {
                    if (!d.contains("sketch"))
                        d["sketch"] = p["sketch"];
                    if (p["sketch"] == d["sketch"])
                        pts.push_back(p["point"]);
                }
                d["points"] = pts;
            }
            return d;
        };
        s.load = [](const Json& d) {
            // Its reference edges into Reference 1 / 2 (picked again where they are now) and their distances.
            Json out = d;
            if (d.contains("references") && d["references"].is_array())
                for (size_t k = 0; k < d["references"].size() && k < 2; ++k) {
                    const Json& r = d["references"][k];
                    out["_ref" + std::to_string(k + 1)] = r.value("edge", Json());
                    out["_dist" + std::to_string(k + 1)] = r.value("distance", Json());
                }
            return out;
        };
        s.arrow = "depth";
        s.positive = true;
        s.toolPreview = true;   // (its cut: the drill alone, red, over the body as it is)
        add("hole", s);
    }
    {
        FeatureSpec s{"thread", QObject::tr("Thread"), {}, {}};
        s.fields = {
            [] {
                FieldSpec faces = sel("faces", QObject::tr("Faces"), PickKind::Faces);
                faces.cylindersOnly = true;
                return faces;
            }(),
            choice("size", QObject::tr("Size"), isoSizes(), "M8"),
            check("_full", QObject::tr("Full Length"), true),
            whenOn(val("length", QObject::tr("Length"), "10 mm"), "_full", false),
            whenOn(val("offset", QObject::tr("Offset"), "0 mm"), "_full", false),
            check("modeled", QObject::tr("Modeled")),
            check("right_handed", QObject::tr("Right Handed"), true),
        };
        s.newFlags = {"resize"};   // (the face to the thread's size, Fusion's)
        add("thread", s);
    }
    {
        FeatureSpec s{"thicken", QObject::tr("Thicken"), {}, {}};
        s.fields = {sel("faces", QObject::tr("Faces"), PickKind::Faces), val("thickness", QObject::tr("Thickness"), "2 mm"),
                    choice("direction", QObject::tr("Direction"),
                           {{QObject::tr("One Side"), "one"}, {QObject::tr("Symmetric"), "symmetric"}}),
                    flipButton(),
                    choice("op", QObject::tr("Operation"),
                           {{QObject::tr("New Body"), "new"}, {QObject::tr("Join"), "join"}, {QObject::tr("Cut"), "cut"}})};
        s.arrow = "thickness";
        s.positive = true;
        s.toolPreview = true;
        add("thicken", s);
    }
    {
        FeatureSpec s{"boundary_fill", QObject::tr("Boundary Fill"), {}, {}};
        s.fields = {sel("tools", QObject::tr("Tools"), PickKind::Plane),
                    choice("op", QObject::tr("Operation"),
                           {{QObject::tr("New Body"), "new"}, {QObject::tr("Join"), "join"}, {QObject::tr("Cut"), "cut"}})};
        s.build = [](const Values& v) {
            Json d = plain(v);
            d["cells"] = "all";
            return d;
        };
        add("boundary_fill", s);
    }
    // ---- Solids made whole: a plane to stand on, their sizes, the operation.
    const std::vector<std::pair<QString, std::string>> kBodyOps = {{QObject::tr("New Body"), "new"}, {QObject::tr("Join"), "join"},
                                                                   {QObject::tr("Cut"), "cut"}, {QObject::tr("Intersect"), "intersect"}};
    auto primitive = [&](const char* id, const char* kind, const QString& title, std::vector<FieldSpec> sizes) {
        FeatureSpec s{"primitive", title, {}, {}};
        s.fields = {sel("plane", QObject::tr("Plane"), PickKind::Plane, false, true), val("_cx", QObject::tr("Center X"), "0 mm"),
                    val("_cy", QObject::tr("Center Y"), "0 mm")};
        for (FieldSpec& f : sizes)
            s.fields.push_back(std::move(f));
        s.fields.push_back(choice("op", QObject::tr("Operation"), kBodyOps));
        const std::string k = kind;
        s.build = [k](const Values& v) {
            Json d = plain(v);
            d["kind"] = k;
            d.erase("_cx");
            d.erase("_cy");
            d["center"] = Json::array({get(v, "_cx"), get(v, "_cy")});
            return d;
        };
        s.load = [](const Json& data) {
            Json d = data;
            if (d.contains("center") && d["center"].is_array() && d["center"].size() == 2) {
                d["_cx"] = d["center"][0];
                d["_cy"] = d["center"][1];
            }
            // (A coil made with a height from a script: the dialog's Pitch and Revolutions from it.)
            auto text = [](const Json& j) { return j.is_string() ? j.get<std::string>() : j.dump(); };
            if (d.contains("height") && d.contains("pitch") && d.contains("diameter") && !d.contains("revolutions"))
                d["revolutions"] = "(" + text(d["height"]) + ") / (" + text(d["pitch"]) + ")";
            else if (d.contains("height") && d.contains("revolutions") && !d.contains("pitch"))
                d["pitch"] = "(" + text(d["height"]) + ") / (" + text(d["revolutions"]) + ")";
            if (d.contains("revolutions") && d.contains("pitch"))
                d.erase("height");
            return d;
        };
        s.toolPreview = true;
        if (k == "coil")
            s.newFlags = {"exact"};   // (a square or triangular one built face by face, its sides true cylinders)
        add(id, s);
    };
    primitive("box", "box", QObject::tr("Box"), {val("length", QObject::tr("Length"), "40 mm"), val("width", QObject::tr("Width"), "30 mm"),
                                                  val("height", QObject::tr("Height"), "10 mm")});
    primitive("cylinder", "cylinder", QObject::tr("Cylinder"), {val("diameter", QObject::tr("Diameter"), "20 mm"), val("height", QObject::tr("Height"), "20 mm")});
    primitive("sphere", "sphere", QObject::tr("Sphere"), {val("diameter", QObject::tr("Diameter"), "20 mm")});
    primitive("torus", "torus", QObject::tr("Torus"), {val("diameter", QObject::tr("Ring Diameter"), "40 mm"), val("section", QObject::tr("Section Diameter"), "10 mm")});
    primitive("coil", "coil", QObject::tr("Coil"), {val("diameter", QObject::tr("Diameter"), "30 mm"), val("pitch", QObject::tr("Pitch"), "6 mm"),
                                                    val("revolutions", QObject::tr("Revolutions"), "4", ""),
                                                    choice("section_shape", QObject::tr("Section"),
                                                           {{QObject::tr("Circular"), "circular"}, {QObject::tr("Square"), "square"},
                                                            {QObject::tr("Triangular (External)"), "triangle_external"},
                                                            {QObject::tr("Triangular (Internal)"), "triangle_internal"}}),
                                                    choice("section_position", QObject::tr("Section Position"),
                                                           {{QObject::tr("On Center"), "center"}, {QObject::tr("Inside"), "inside"},
                                                            {QObject::tr("Outside"), "outside"}}),
                                                    val("section", QObject::tr("Section Size"), "2 mm"),
                                                    val("taper", QObject::tr("Taper Angle"), "0 deg", "deg"),
                                                    check("left_handed", QObject::tr("Left Handed"))});
    {
        // Gear (Create > Gear; Fusion's Spur Gear script's fields, with helical and internal gears): standing on a plane, its
        // width on the arrow up the plane's normal (features/Gear.cpp).
        FeatureSpec s{"gear", QObject::tr("Gear"), {}, {}};
        s.fields = {sel("plane", QObject::tr("Plane"), PickKind::Plane, false, true), val("_cx", QObject::tr("Center X"), "0 mm"),
                    val("_cy", QObject::tr("Center Y"), "0 mm"),
                    choice("kind", QObject::tr("Type"),
                           {{QObject::tr("Spur"), "spur"}, {QObject::tr("Helical"), "helical"}, {QObject::tr("Internal"), "internal"},
                            {QObject::tr("Internal Helical"), "internal_helical"}}),
                    val("module", QObject::tr("Module"), "2 mm"), val("teeth", QObject::tr("Number of Teeth"), "24", ""),
                    val("pressure_angle", QObject::tr("Pressure Angle"), "20 deg", "deg"), val("width", QObject::tr("Gear Thickness"), "10 mm"),
                    when(val("helix_angle", QObject::tr("Helix Angle"), "15 deg", "deg"), "kind", {"helical", "internal_helical"}),
                    when(check("herringbone", QObject::tr("Herringbone")), "kind", {"helical", "internal_helical"}),
                    when(check("left_handed", QObject::tr("Left Handed")), "kind", {"helical", "internal_helical"}),
                    val("backlash", QObject::tr("Backlash"), "0 mm"), val("root_fillet", QObject::tr("Root Fillet Radius"), "0.76 mm"),
                    val("bore", QObject::tr("Hole Diameter"), "0 mm"),
                    when(val("rim", QObject::tr("Rim Diameter"), "80 mm"), "kind", {"internal", "internal_helical"}),
                    adv(val("profile_shift", QObject::tr("Profile Shift"), "0", "")),
                    adv(val("rotation", QObject::tr("Rotation"), "0 deg", "deg")),
                    adv(choice("root", QObject::tr("Root"), {{QObject::tr("Fillet"), "fillet"}, {QObject::tr("Trochoid (hobbed)"), "trochoid"}})),
                    choice("op", QObject::tr("Operation"), kBodyOps)};
        s.build = [](const Values& v) {
            Json d = plain(v);
            d.erase("_cx");
            d.erase("_cy");
            d["center"] = Json::array({get(v, "_cx"), get(v, "_cy")});
            // Spur and Internal have no helix; only an internal gear has a rim. ("internal_helical" is the dialog's: an
            // internal gear with a helix angle.)
            const std::string kind = d.value("kind", std::string("spur"));
            if (kind == "spur" || kind == "internal") {
                d["helix_angle"] = nullptr;   // (null: taken out, also when an edit had one: a dimension, its parameter freed)
                d["herringbone"] = false;
                d.erase("left_handed");       // (no hand without a helix: whatever it was stays, read by nothing)
            }
            if (kind != "internal" && kind != "internal_helical")
                d["rim"] = nullptr;
            if (kind == "internal_helical")
                d["kind"] = "internal";
            // (a gear placed by another (mesh_with) takes its module, pressure angle and helix angle from it)
            return d;
        };
        s.load = [](const Json& data) {
            Json d = data;
            if (d.contains("center") && d["center"].is_array() && d["center"].size() == 2) {
                d["_cx"] = d["center"][0];
                d["_cy"] = d["center"][1];
            }
            // (made in a script with a helix angle on a "spur": the dialog says helical)
            const std::string kind = d.value("kind", std::string("spur"));
            if (kind == "spur" && d.contains("helix_angle"))
                d["kind"] = "helical";
            if (kind == "internal" && d.contains("helix_angle"))
                d["kind"] = "internal_helical";
            return d;
        };
        s.arrow = "width";
        s.positive = true;
        s.toolPreview = true;
        add("gear", s);
    }
    {
        auto curveSpec = [&](const char* command, const char* kind, QString title, std::vector<FieldSpec> fields) {
            FeatureSpec spec{"curve", title, std::move(fields), [kind](const Values& v) {
                                 Json d = plain(v);
                                 d["kind"] = kind;
                                 return d;
                             }};
            add(command, spec);
        };
        auto formula = [&](const char* key, QString label, QString value) {
            auto f = val(key, label, value, "");
            f.rawText = true;
            return f;
        };
        FieldSpec uv;
        uv.kind = FieldSpec::Table;
        uv.key = "points";
        uv.label = QObject::tr("Surface points");
        uv.tableHeaders = {QObject::tr("U (0..1)"), QObject::tr("V (0..1)")};
        uv.tableDefault = {{0.1, 0.2}, {0.5, 0.8}, {0.9, 0.2}};
        FieldSpec xyz;
        xyz.kind = FieldSpec::Table;
        xyz.key = "points";
        xyz.label = QObject::tr("XYZ Points");
        xyz.tableHeaders = {QObject::tr("X"), QObject::tr("Y"), QObject::tr("Z")};
        xyz.tableUnits = {"mm", "mm", "mm"};
        xyz.tableDefault = {{0, 0, 0}, {10, 5, 10}, {0, 0, 20}};
        auto interpolation = choice("interpolation", QObject::tr("Interpolation"),
                                    {{QObject::tr("Spline"), "spline"}, {QObject::tr("Polyline"), "polyline"}});
        curveSpec("composite_curve", "composite", QObject::tr("Composite Curve"),
                  {chained(sel("curves", QObject::tr("Connected Curves"), PickKind::Path))});
        curveSpec("curve_through_xyz", "xyz", QObject::tr("Curve Through XYZ Points"),
                  {sel("plane", QObject::tr("Coordinate Plane"), PickKind::Plane, false, true), xyz, interpolation,
                   check("closed", QObject::tr("Closed"))});
        curveSpec("curve_through_points", "reference_points", QObject::tr("Curve Through Reference Points"),
                  {atLeast(sel("points", QObject::tr("Ordered Points"), PickKind::Point), 2), interpolation,
                   check("closed", QObject::tr("Closed"))});
        curveSpec("equation_curve", "equation", QObject::tr("Equation Driven Curve"),
                  {sel("plane", QObject::tr("Coordinate Plane"), PickKind::Plane, false, true),
                   formula("x", QObject::tr("X(t), mm"), "10*cos(t)"),
                   formula("y", QObject::tr("Y(t), mm"), "10*sin(t)"), formula("z", QObject::tr("Z(t), mm"), "t"),
                   val("start", QObject::tr("Start t"), "0", ""), val("end", QObject::tr("End t"), "6.283185307", ""),
                   adv(val("tolerance", QObject::tr("Tolerance"), "0.01 mm"))});
        curveSpec("intersection_curve", "intersection", QObject::tr("Intersection Curve"),
                  {sel("faces", QObject::tr("First Faces"), PickKind::Faces),
                   sel("tools", QObject::tr("Second Faces"), PickKind::Faces)});
        curveSpec("face_curves", "face", QObject::tr("Face Curves"),
                  {sel("face", QObject::tr("Face"), PickKind::Faces, false),
                   count("u_count", QObject::tr("U Curves"), 4, 0, 100),
                   count("v_count", QObject::tr("V Curves"), 4, 0, 100)});
        curveSpec("spline_on_surface", "spline_on_surface", QObject::tr("Spline on Surface"),
                  {sel("face", QObject::tr("Face"), PickKind::Faces, false), uv,
                   adv(val("tolerance", QObject::tr("Tolerance"), "0.01 mm"))});
        curveSpec("offset_on_surface", "offset_on_surface", QObject::tr("Offset on Surface"),
                  {sel("face", QObject::tr("Support Face"), PickKind::Faces, false),
                   sel("curves", QObject::tr("Curves"), PickKind::Path),
                   val("distance", QObject::tr("Signed Distance"), "1 mm"),
                   adv(val("tolerance", QObject::tr("Tolerance"), "0.01 mm"))});
    }
    {
        auto grid = [](const char* key, std::vector<QString> headers, Json defaults, std::vector<std::string> units) {
            FieldSpec f;
            f.kind = FieldSpec::Table;
            f.key = key;
            f.label = std::string(key) == "positions" ? QObject::tr("Positions") : QObject::tr("Instances");
            f.tableHeaders = std::move(headers);
            f.tableDefault = std::move(defaults);
            f.tableUnits = std::move(units);
            return f;
        };
        for (const std::string kind : {"table", "sketch", "fill"}) {
            FeatureSpec spec{"pattern",
                             kind == "table"    ? QObject::tr("Table Driven Pattern")
                             : kind == "sketch" ? QObject::tr("Sketch Driven Pattern")
                                                : QObject::tr("Fill Pattern"),
                             {},
                             {}};
            spec.fields = {
                choice("type", QObject::tr("Pattern"),
                       {{QObject::tr("Bodies"), "bodies"}, {QObject::tr("Features"), "features"}}),
                when(sel("bodies", QObject::tr("Seed Bodies"), PickKind::Bodies), "type", {"bodies"}),
                when(sel("features", QObject::tr("Seed Features"), PickKind::Features), "type", {"features"}),
                sel("anchor", QObject::tr("Seed Anchor"), PickKind::Point, false, true)};
            if (kind == "table") {
                spec.fields.push_back(sel("plane", QObject::tr("Coordinate Plane"), PickKind::Plane, false, true));
                spec.fields.push_back(grid("positions", {QObject::tr("X"), QObject::tr("Y"), QObject::tr("Z")},
                                           {{20, 0, 0}, {40, 0, 0}}, {"mm", "mm", "mm"}));
            } else if (kind == "sketch")
                spec.fields.push_back(sel("source", QObject::tr("Point Sketch"), PickKind::Sketch, false));
            else {
                spec.fields.push_back(sel("boundary", QObject::tr("Boundary Face"), PickKind::Faces, false));
                spec.fields.push_back(val("spacing", QObject::tr("Column Spacing"), "10 mm"));
                spec.fields.push_back(val("spacing2", QObject::tr("Row Spacing"), "10 mm"));
                spec.fields.push_back(val("margin", QObject::tr("Edge Margin"), "1 mm"));
                spec.fields.push_back(check("stagger", QObject::tr("Stagger Rows")));
            }
            spec.fields.push_back(when(choice("op", QObject::tr("Operation"),
                                              {{QObject::tr("New Bodies"), "new"}, {QObject::tr("Join"), "join"}}),
                                       "type", {"bodies"}));
            spec.build = [kind](const Values& v) {
                Json d = plain(v);
                d["kind"] = kind;
                return d;
            };
            add(kind + "_pattern", spec);
        }
        FeatureSpec variable{"pattern", QObject::tr("Variable Pattern"), {}, {}};
        auto key = val("parameter", QObject::tr("Seed Dimension"), "distance", "");
        key.rawText = true;
        variable.fields = {sel("feature", QObject::tr("Seed Feature"), PickKind::Features, false), key,
                           grid("instances",
                                {QObject::tr("dX"), QObject::tr("dY"), QObject::tr("dZ"), QObject::tr("Value")},
                                {{20, 0, 0, 10}, {40, 0, 0, 15}}, {"mm", "mm", "mm", ""})};
        variable.build = [](const Values& v) {
            Json d = plain(v);
            d["kind"] = "variable";
            return d;
        };
        add("variable_pattern", variable);
    }
    {
        auto tool = [&](const char* command, const char* type, const char* kind, QString title,
                        std::vector<FieldSpec> fields) {
            FeatureSpec spec{type, title, std::move(fields), [kind](const Values& v) {
                                 auto d = plain(v);
                                 d["kind"] = kind;
                                 return d;
                             }};
            add(command, spec);
        };
        auto smooth = choice("continuity", QObject::tr("Boundary Continuity"),
                             {{QObject::tr("Position"), "position"},
                              {QObject::tr("Tangent"), "tangent"},
                              {QObject::tr("Curvature"), "curvature"}});
        tool("boundary_surface", "surface_advanced", "boundary", QObject::tr("Boundary Surface"),
             {sel("direction1", QObject::tr("Direction 1 Curves"), PickKind::Path),
              sel("direction2", QObject::tr("Direction 2 Curves"), PickKind::Path), smooth,
              when(sel("supports", QObject::tr("Boundary Support Faces"), PickKind::Faces), "continuity",
                   {"tangent", "curvature"}),
              adv(val("tolerance", QObject::tr("Tolerance"), "0.01 mm"))});
        tool("ruled_surface", "surface_advanced", "ruled", QObject::tr("Ruled Surface"),
             {sel("curves", QObject::tr("Edges"), PickKind::Path),
              choice("mode", QObject::tr("Direction Mode"),
                     {{QObject::tr("Normal to Face"), "normal"},
                      {QObject::tr("Tangent to Face"), "tangent"},
                      {QObject::tr("Tapered"), "tapered"},
                      {QObject::tr("Fixed Vector"), "vector"}}),
              when(sel("face", QObject::tr("Support Face"), PickKind::Faces, false), "mode",
                   {"normal", "tangent", "tapered"}),
              when(sel("direction", QObject::tr("Direction"), PickKind::Direction, false), "mode",
                   {"vector", "tapered"}),
              val("distance", QObject::tr("Length"), "10 mm"),
              when(val("angle", QObject::tr("Angle"), "10 deg", "deg"), "mode", {"tapered"}),
              check("reverse", QObject::tr("Reverse"))});
        tool("surface_flatten", "surface_advanced", "flatten", QObject::tr("Surface Flatten"),
             {sel("face", QObject::tr("Face"), PickKind::Faces, false),
              val("tolerance", QObject::tr("Boundary Accuracy"), "0.1 mm"),
              adv(count("iterations", QObject::tr("Relaxation Steps"), 600, 1, 4000))});
        FieldSpec controls;
        controls.kind = FieldSpec::Table;
        controls.key = "controls";
        controls.label = QObject::tr("Control Points");
        controls.tableHeaders = {QObject::tr("U"), QObject::tr("V"), QObject::tr("dX"), QObject::tr("dY"),
                                 QObject::tr("dZ")};
        controls.tableUnits = {"", "", "mm", "mm", "mm"};
        controls.tableDefault = {{0.5, 0.5, 0, 0, 2}};
        tool("freeform", "surface_advanced", "freeform", QObject::tr("Freeform"),
             {sel("face", QObject::tr("Face"), PickKind::Faces, false), controls, smooth,
              adv(val("tolerance", QObject::tr("Tolerance"), "0.01 mm"))});
        tool("dome", "shape_tools", "dome", QObject::tr("Dome"),
             {sel("face", QObject::tr("Face"), PickKind::Faces, false), val("height", QObject::tr("Height"), "2 mm"),
              adv(val("tolerance", QObject::tr("Tolerance"), "0.01 mm"))});
        tool("indent", "shape_tools", "indent", QObject::tr("Indent"),
             {sel("target", QObject::tr("Target Body"), PickKind::Bodies, false),
              sel("tools", QObject::tr("Tool Bodies"), PickKind::Bodies),
              choice("mode", QObject::tr("Result"),
                     {{QObject::tr("Cut Recess"), "cut"}, {QObject::tr("Pocket with Wall"), "pocket"}}),
              val("clearance", QObject::tr("Clearance"), "0.2 mm"),
              when(val("thickness", QObject::tr("Wall Thickness"), "1 mm"), "mode", {"pocket"})});
        tool("flex", "shape_tools", "flex", QObject::tr("Flex"),
             {sel("bodies", QObject::tr("Bodies"), PickKind::Bodies),
              sel("plane", QObject::tr("Coordinate Plane"), PickKind::Plane, false, true),
              choice("mode", QObject::tr("Mode"),
                     {{QObject::tr("Bend"), "bend"},
                      {QObject::tr("Twist"), "twist"},
                      {QObject::tr("Taper"), "taper"},
                      {QObject::tr("Stretch"), "stretch"}}),
              val("start", QObject::tr("Start Z"), "0 mm"), val("end", QObject::tr("End Z"), "20 mm"),
              when(val("angle", QObject::tr("Angle"), "45 deg", "deg"), "mode", {"bend", "twist"}),
              when(val("amount", QObject::tr("Added Length"), "5 mm"), "mode", {"stretch"}),
              when(val("factor", QObject::tr("End Scale"), "0.75", ""), "mode", {"taper"}),
              adv(val("tolerance", QObject::tr("Tolerance"), "0.01 mm"))});
        for (const std::string kind : {"mounting_boss", "snap_hook"}) {
            FeatureSpec spec{
                "enclosure", kind == "mounting_boss" ? QObject::tr("Mounting Boss") : QObject::tr("Snap Hook"), {}, {}};
            spec.fields = {sel("plane", QObject::tr("Support Plane / Face"), PickKind::Plane, false, true),
                           val("_cx", QObject::tr("Center X"), "0 mm"), val("_cy", QObject::tr("Center Y"), "0 mm"),
                           val("height", QObject::tr("Height"), "10 mm")};
            if (kind == "mounting_boss") {
                spec.fields.push_back(val("diameter", QObject::tr("Diameter"), "8 mm"));
                spec.fields.push_back(val("bore", QObject::tr("Bore Diameter"), "3 mm"));
                spec.fields.push_back(count("ribs", QObject::tr("Reinforcing Ribs"), 4, 0, 32));
                spec.fields.push_back(val("rib_width", QObject::tr("Rib Width"), "1.2 mm"));
                spec.fields.push_back(val("rib_length", QObject::tr("Rib Reach"), "5 mm"));
            } else {
                spec.fields.push_back(val("width", QObject::tr("Width"), "6 mm"));
                spec.fields.push_back(val("thickness", QObject::tr("Stem Thickness"), "1.5 mm"));
                spec.fields.push_back(val("overhang", QObject::tr("Hook Overhang"), "1 mm"));
                spec.fields.push_back(val("head_height", QObject::tr("Lead-in Height"), "3 mm"));
                spec.fields.push_back(sel("receiver", QObject::tr("Receiving Body"), PickKind::Bodies, false, true));
                spec.fields.push_back(val("clearance", QObject::tr("Receiver Clearance"), "0.2 mm"));
            }
            spec.fields.push_back(val("draft", QObject::tr("Draft"), "0 deg", "deg"));
            spec.fields.push_back(choice("op", QObject::tr("Operation"),
                                         {{QObject::tr("Join"), "join"}, {QObject::tr("New Body"), "new"}}));
            spec.build = [kind](const Values& v) {
                auto d = plain(v);
                d["kind"] = kind;
                d["center"] = {get(v, "_cx"), get(v, "_cy")};
                d.erase("_cx");
                d.erase("_cy");
                return d;
            };
            spec.load = [](const Json& data) {
                auto d = data;
                if (d.contains("center")) {
                    d["_cx"] = d["center"][0];
                    d["_cy"] = d["center"][1];
                }
                return d;
            };
            add(kind, spec);
        }
        tool("lip_groove", "enclosure", "lip_groove", QObject::tr("Lip and Groove"),
             {chained(sel("curves", QObject::tr("Closed Rim"), PickKind::Path)),
              sel("lip_body", QObject::tr("Lip Body"), PickKind::Bodies, false, true),
              sel("groove_body", QObject::tr("Groove Body"), PickKind::Bodies, false, true),
              val("width", QObject::tr("Lip Width"), "1.5 mm"), val("height", QObject::tr("Lip Height"), "2 mm"),
              val("clearance", QObject::tr("Clearance"), "0.2 mm"), val("draft", QObject::tr("Draft"), "0 deg", "deg"),
              check("reverse", QObject::tr("Reverse"))});
        tool("vent", "enclosure", "vent", QObject::tr("Vent"),
             {sel("boundary", QObject::tr("Boundary Face"), PickKind::Faces, false),
              val("depth", QObject::tr("Cut Depth"), "3 mm"), val("frame_width", QObject::tr("Frame Width"), "2 mm"),
              count("ribs", QObject::tr("Ribs"), 4, 0, 100), val("rib_width", QObject::tr("Rib Width"), "1.5 mm"),
              count("spars", QObject::tr("Cross Supports"), 2, 0, 100),
              val("spar_width", QObject::tr("Support Width"), "1.5 mm"), check("reverse", QObject::tr("Reverse"))});
    }
    {
        FeatureSpec s{"projected_curve", QObject::tr("Projected Curve"), {}, {}};
        s.fields = {
            choice("mode", QObject::tr("Projection Type"), {{QObject::tr("Sketch on Faces"), "faces"}, {QObject::tr("Sketch on Sketch"), "sketches"}}),
            sel("source", QObject::tr("Source Sketch"), PickKind::Sketch, false),
            when(sel("faces", QObject::tr("Projection Faces"), PickKind::Faces), "mode", {"faces"}),
            when(sel("target", QObject::tr("Second Sketch"), PickKind::Sketch, false), "mode", {"sketches"}),
            when(sel("direction", QObject::tr("Direction of Projection"), PickKind::Direction, false, true), "mode", {"faces"}),
            when(check("reverse", QObject::tr("Reverse Projection")), "mode", {"faces"}),
            when(check("both_directions", QObject::tr("Both Directions")), "mode", {"faces"})};
        s.build = [](const Values& v) {
            Json data = plain(v);
            if (data.value("mode", std::string("faces")) == "faces") {
                data["target"] = nullptr;
            } else {
                for (const char* key : {"faces", "direction", "reverse", "both_directions"})
                    data[key] = nullptr;
            }
            return data;
        };
        add("projected_curve", s);
    }
    {
        // Helix: an exact helical curve on a plane (a path to sweep along), its height on the arrow (Create > Helix).
        FeatureSpec s{"helix", QObject::tr("Helix"), {}, {}};
        s.fields = {sel("plane", QObject::tr("Plane"), PickKind::Plane, false, true), val("_cx", QObject::tr("Center X"), "0 mm"),
                    val("_cy", QObject::tr("Center Y"), "0 mm"), val("diameter", QObject::tr("Diameter"), "20 mm"),
                    val("pitch", QObject::tr("Pitch"), "5 mm"), val("height", QObject::tr("Height"), "20 mm"),
                    val("taper", QObject::tr("Taper Angle"), "0 deg", "deg"), check("left_handed", QObject::tr("Left Handed"))};
        FieldSpec start = val("start_angle", QObject::tr("Start Angle"), "0 deg", "deg");
        start.advanced = true;
        s.fields.push_back(start);
        s.build = [](const Values& v) {
            Json d = plain(v);
            d.erase("_cx");
            d.erase("_cy");
            d["center"] = Json::array({get(v, "_cx"), get(v, "_cy")});
            return d;
        };
        s.load = [](const Json& data) {
            Json d = data;
            if (d.contains("center") && d["center"].is_array() && d["center"].size() == 2) {
                d["_cx"] = d["center"][0];
                d["_cy"] = d["center"][1];
            }
            // (Made with revolutions from a script: the dialog's height is pitch times them; its pitch, height over them.)
            auto text = [](const Json& j) { return j.is_string() ? j.get<std::string>() : j.dump(); };
            if (d.contains("revolutions") && !d.contains("height") && d.contains("pitch"))
                d["height"] = "(" + text(d["pitch"]) + ") * (" + text(d["revolutions"]) + ")";
            else if (d.contains("revolutions") && d.contains("height") && !d.contains("pitch"))
                d["pitch"] = "(" + text(d["height"]) + ") / (" + text(d["revolutions"]) + ")";
            d.erase("revolutions");
            return d;
        };
        s.arrow = "height";
        s.positive = true;
        add("helix", s);
    }
    {
        FeatureSpec s{"primitive", QObject::tr("Pipe"), {}, {}};
        s.fields = {chained(sel("path", QObject::tr("Path"), PickKind::Path)), val("diameter", QObject::tr("Diameter"), "10 mm"),
                    val("wall", QObject::tr("Wall Thickness (0: solid)"), "0 mm"), choice("op", QObject::tr("Operation"), kBodyOps)};
        s.build = [](const Values& v) {
            Json d = plain(v);
            d["kind"] = "pipe";
            return d;
        };
        s.toolPreview = true;
        add("pipe", s);
    }
    {
        FeatureSpec s{"emboss", QObject::tr("Emboss"), {}, {}};
        s.fields = {sel("profiles", QObject::tr("Sketch Profiles"), PickKind::Profiles), sel("face", QObject::tr("Face"), PickKind::Faces, false),
                    val("depth", QObject::tr("Depth"), "1 mm"),
                    choice("mode", QObject::tr("Effect"), {{QObject::tr("Emboss"), "emboss"}, {QObject::tr("Deboss"), "deboss"}}),
                    flipButton()};
        s.build = [](const Values& v) {
            Json d = plain(v);
            d["profiles"] = profilesOf(get(v, "profiles"));
            return d;
        };
        s.toolPreview = true;
        add("emboss", s);
    }
    {
        FeatureSpec s{"align", QObject::tr("Align"), {}, {}};
        s.fields = {sel("bodies", QObject::tr("Objects"), PickKind::Bodies), sel("from", QObject::tr("From"), PickKind::JointOrigin, false),
                    sel("to", QObject::tr("To"), PickKind::JointOrigin, false), flipButton(), check("copy", QObject::tr("Create Copy"))};
        add("align", s);
    }
    // ---- Pictures in the model, and standard parts (features/Picture.cpp)
    {
        static const auto text = [](const Values& v, const std::string& k) {
            const Json& j = get(v, k);
            return j.is_string() ? j.get<std::string>() : std::string();
        };
        const auto picture = [](Json d) {
            if (!pendingImage().empty()) {
                d["image"] = pendingImage();
                d["size"] = Json::array({pendingImageSize().first, pendingImageSize().second});
            }
            for (const char* k : {"_x", "_y"})
                d.erase(k);
            return d;
        };
        const auto centred = [](const Values& v, Json& d) {
            if (!text(v, "_x").empty() || !text(v, "_y").empty())
                d["center"] = Json::array({text(v, "_x").empty() ? std::string("0 mm") : text(v, "_x"), text(v, "_y").empty() ? std::string("0 mm") : text(v, "_y")});
        };
        const auto centreBack = [](const Json& d) {
            Json out = d;
            if (d.contains("center") && d["center"].is_array() && d["center"].size() == 2) {
                out["_x"] = d["center"][0];
                out["_y"] = d["center"][1];
            }
            return out;
        };
        {
            FeatureSpec s{"canvas", QObject::tr("Canvas"), {}, {}};
            s.fields = {sel("plane", QObject::tr("Plane"), PickKind::Plane, false), val("width", QObject::tr("Width"), "100 mm"),
                        val("_x", QObject::tr("X"), "0 mm"), val("_y", QObject::tr("Y"), "0 mm"), val("rotation", QObject::tr("Rotation"), "0 deg", "deg"),
                        val("opacity", QObject::tr("Opacity"), "0.5", ""), check("flip", QObject::tr("Flip Horizontally"))};
            s.build = [picture, centred](const Values& v) {
                Json d = plain(v);
                centred(v, d);
                return picture(d);
            };
            s.load = centreBack;
            add("canvas", s);
        }
        {
            FeatureSpec s{"decal", QObject::tr("Decal"), {}, {}};
            s.fields = {sel("face", QObject::tr("Face"), PickKind::Faces, false), val("width", QObject::tr("Width"), "30 mm"),
                        choice("mapping", QObject::tr("Mapping"), {{QObject::tr("Wrap Surface"), "surface"}, {QObject::tr("Planar Projection"), "planar"}}),
                        val("_x", QObject::tr("X"), "0 mm"), val("_y", QObject::tr("Y"), "0 mm"), val("rotation", QObject::tr("Rotation"), "0 deg", "deg"),
                        val("opacity", QObject::tr("Opacity"), "1", ""), check("flip", QObject::tr("Flip Horizontally"))};
            s.build = [picture, centred](const Values& v) {
                Json d = plain(v);
                centred(v, d);
                return picture(d);
            };
            s.load = centreBack;
            add("decal", s);
        }
        {
            // Insert Standard Part: the library's families and sizes (core features/StandardParts.cpp), where it goes, and
            // whether it cuts its own hole (a Hole feature beside it, made with it in one undo step).
            FeatureSpec s{"standard_part", QObject::tr("Insert Standard Part"), {}, {}};
            static const Json catalog = cc::doc::standardPartCatalog();
            std::vector<std::pair<QString, std::string>> families;
            std::vector<std::string> lengths, sheets, shielded;
            for (auto it = catalog.begin(); it != catalog.end(); ++it) {
                families.push_back({QObject::tr(it.value().value("label", it.key()).c_str()), it.key()});
                if (it.value().value("length", false))
                    lengths.push_back(it.key());
                if (it.value().value("sheet", false))
                    sheets.push_back(it.key());
                if (it.value().value("shielded", false))
                    shielded.push_back(it.key());
            }
            s.fields.push_back(choice("family", QObject::tr("Family"), families, QStringLiteral("socket_head_screw")));
            // A size list each (shown with its family): "command:size", a bearing's "command:bearing_number", a pin's
            // "command:diameter", a shoulder screw's "command:shoulder_diameter".
            for (auto it = catalog.begin(); it != catalog.end(); ++it) {
                const std::string& fam = it.key();
                std::vector<std::pair<QString, std::string>> sizes;
                for (const Json& z : it.value()["sizes"])
                    sizes.push_back({QString::fromStdString(z.get<std::string>()), z.get<std::string>()});
                const QString label = fam == "ball_bearing" || fam == "flanged_bearing" ? QObject::tr("Bearing Number")
                                    : fam == "dowel_pin"                                ? QObject::tr("Diameter")
                                    : fam == "shoulder_screw"                           ? QObject::tr("Shoulder Diameter")
                                                                                        : QObject::tr("Size");
                QString def;
                for (const char* pref : {"M3", "608", "MF63", "6", "8"})
                    for (const auto& z : sizes)
                        if (def.isEmpty() && z.second == pref)
                            def = z.first;
                s.fields.push_back(when(choice("_size:" + fam, label, sizes, def), "family", {fam}));
            }
            s.fields.push_back(when(check("_zz", QObject::tr("Shielded ZZ")), "family", shielded));
            s.fields.push_back(when(val("length", QObject::tr("Length"), "10 mm"), "family", lengths));
            s.fields.push_back(when(val("sheet", QObject::tr("Sheet Thickness"), "1 mm"), "family", sheets));
            s.fields.push_back(sel("plane", QObject::tr("Plane"), PickKind::Plane, false, true));
            s.fields.push_back(sel("at", QObject::tr("Point"), PickKind::Point, false, true));
            s.fields.push_back(choice("op", QObject::tr("Into"), {{QObject::tr("New Component"), "component"}, {QObject::tr("New Body"), "new"}}));
            s.fields.push_back(check("_cut", QObject::tr("Cut Its Hole")));
            s.fields.push_back(whenOn(sel("_cut_bodies", QObject::tr("Into Bodies"), PickKind::Bodies, true, true), "_cut"));
            s.fields.push_back(whenOn(choice("_cut_fit", QObject::tr("Fit"), {{QObject::tr("Normal"), "normal"}, {QObject::tr("Close"), "close"},
                                                                              {QObject::tr("Loose"), "loose"}}), "_cut"));
            {
                FieldSpec cb = check("_cbore", QObject::tr("Counterbore"));
                cb.shown = [](const Values& v) {
                    const Json& fam = get(v, "family");
                    const Json& on = get(v, "_cut");
                    return fam.is_string() && (fam == "socket_head_screw" || fam == "button_head_screw") && on.is_boolean() && on.get<bool>();
                };
                s.fields.push_back(cb);
            }
            s.build = [lengths, sheets, shielded](const Values& v) {
                Json d = plain(v);
                const std::string family = text(v, "family");
                std::string size = text(v, "_size:" + family);
                const Json& zz = get(v, "_zz");
                if (std::find(shielded.begin(), shielded.end(), family) != shielded.end() && zz.is_boolean() && zz.get<bool>())
                    size += "ZZ";
                d["size"] = size;
                if (std::find(lengths.begin(), lengths.end(), family) == lengths.end())
                    d.erase("length");
                if (std::find(sheets.begin(), sheets.end(), family) == sheets.end())
                    d.erase("sheet");
                const Json& cut = get(v, "_cut");
                if (cut.is_boolean() && cut.get<bool>()) {
                    Json c = Json::object();
                    if (has(v, "_cut_bodies")) {
                        const Json& b = get(v, "_cut_bodies");
                        c["bodies"] = b.is_array() ? b : Json::array({b});
                    }
                    const std::string fit = text(v, "_cut_fit");
                    if (!fit.empty() && fit != "normal")
                        c["fit"] = fit;
                    const Json& cb = get(v, "_cbore");
                    if ((family == "socket_head_screw" || family == "button_head_screw") && cb.is_boolean() && cb.get<bool>())
                        c["counterbore"] = true;
                    d["cut"] = c.empty() ? Json(true) : c;
                } else {
                    d["cut"] = false;   // (none; edited: taken off. Not null: an edit erases a null, and the same dialog OK'd again must change nothing)
                }
                return d;
            };
            s.load = [](const Json& d) {
                Json out = d;
                const std::string family = d.value("family", std::string());
                std::string size = d.value("size", std::string());
                if (family == "ball_bearing" || family == "flanged_bearing") {
                    for (const char* sfx : {"-2RS", "-2Z", "-ZZ", "2RS", "ZZ", "2Z"}) {
                        const std::string x(sfx);
                        if (size.size() > x.size() && size.compare(size.size() - x.size(), x.size(), x) == 0) {
                            size = size.substr(0, size.size() - x.size());
                            out["_zz"] = true;
                            break;
                        }
                    }
                }
                out["_size:" + family] = size;
                const Json cut = d.value("cut", Json());
                out["_cut"] = !cut.is_null() && !(cut.is_boolean() && !cut.get<bool>());
                if (cut.is_object()) {
                    if (cut.contains("bodies"))
                        out["_cut_bodies"] = cut["bodies"];
                    out["_cut_fit"] = cut.value("fit", std::string("normal"));
                    out["_cbore"] = cut.value("counterbore", false);
                }
                out.erase("cut");
                return out;
            };
            add("insert_standard_part", s);
        }
    }
    // ---- The Sheet Metal tab (features/SheetMetal.cpp)
    {
        static const auto text = [](const Values& v, const std::string& k) {
            const Json& j = get(v, k);
            return j.is_string() ? j.get<std::string>() : std::string();
        };
        {
            FeatureSpec s{"sheet_rule", QObject::tr("Sheet Metal Rule"), {}, {}};
            s.fields = {val("thickness", QObject::tr("Thickness"), "1 mm"), val("bend_radius", QObject::tr("Bend Radius"), "1 mm"),
                        val("k_factor", QObject::tr("K Factor"), "0.44", "")};
            add("sheet_metal_rules", s);
        }
        {
            FeatureSpec s{"sheet_flange", QObject::tr("Flange"), {}, {}};
            // The wall's height: a distance, or up to a plane / face (Fusion's To Object); or its outline from a profile.
            FieldSpec height = val("height", QObject::tr("Height"), "20 mm");
            height.shown = [](const Values& v) { return text(v, "_height_type") != "to" && !has(v, "profile"); };
            FieldSpec upTo = sel("to", QObject::tr("Up To"), PickKind::Plane, false);
            upTo.shown = [](const Values& v) { return text(v, "_height_type") == "to" && !has(v, "profile"); };
            FieldSpec heightType = choice("_height_type", QObject::tr("Height Type"), {{QObject::tr("Distance"), "distance"}, {QObject::tr("To Object"), "to"}});
            heightType.shown = [](const Values& v) { return !has(v, "profile"); };
            s.fields = {sel("_picks", QObject::tr("Edges or Profile"), PickKind::EdgesProfiles),
                        // A wall's own outline (Fusion's flange from a profile): a sketch on the sheet's plane, the wall folded
                        // down flat over its edge, or on a plane parallel to the wall (features/SheetMetal.cpp's "profile").
                        sel("profile", QObject::tr("Wall Profile"), PickKind::Profiles, true, true),
                        heightType, height, upTo,
                        val("angle", QObject::tr("Angle"), "90 deg", "deg"),
                        choice("datum", QObject::tr("Height Datum"), {{QObject::tr("Past the Bend"), "tangent"}, {QObject::tr("From the Inside"), "inside"}, {QObject::tr("From the Outside"), "outside"}}),
                        // Where the wall stands against its edge (Fusion's Bend Position), or a face of it on a plane.
                        choice("position", QObject::tr("Bend Position"), {{QObject::tr("Adjacent"), "adjacent"}, {QObject::tr("Inside"), "inside"},
                                                                         {QObject::tr("Outside"), "outside"}, {QObject::tr("Align a Face"), "_align"}}),
                        when(sel("align_to", QObject::tr("Align To"), PickKind::Plane, false), "position", {"_align"}),
                        when(choice("align", QObject::tr("Aligned Face"), {{QObject::tr("Outside Face"), "outside"}, {QObject::tr("Inside Face"), "inside"}}), "position", {"_align"}),
                        // Fusion's bend relief where a bend stops short of its edge's end: a notch T wide, R + T past the bend.
                        choice("relief", QObject::tr("Bend Relief"), {{QObject::tr("None"), "none"}, {QObject::tr("Rectangular"), "rectangular"}}),
                        // How much of each edge (Fusion's / Inventor's width extents): features/SheetMetal.cpp's "extent"
                        choice("extent", QObject::tr("Extent"), {{QObject::tr("Full Edge"), "full"}, {QObject::tr("Symmetric"), "symmetric"},
                                                                  {QObject::tr("Two Offsets"), "offsets"}, {QObject::tr("Width from an End"), "from_end"}}),
                        when(val("width", QObject::tr("Width"), "20 mm"), "extent", {"symmetric", "from_end"}),
                        when(val("offset1", QObject::tr("Offset 1"), "0 mm"), "extent", {"offsets", "from_end"}),
                        when(val("offset2", QObject::tr("Offset 2"), "0 mm"), "extent", {"offsets"}),
                        when(check("other_end", QObject::tr("From the Other End")), "extent", {"offsets", "from_end"}),
                        flipButton()};
            s.build = [](const Values& v) {
                Json d = plain(v);
                d.erase("_picks");
                Json regions = Json::array(), edges = Json::array();
                const Json& picks = get(v, "_picks");
                if (picks.is_array())
                    for (const Json& p : picks)
                        (p.is_object() && p.contains("sketch") ? regions : edges).push_back(p);
                if (!regions.empty()) {
                    d["profiles"] = profilesOf(regions);
                    for (const char* k : {"edges", "height", "angle", "datum", "extent", "width", "offset1", "offset2", "other_end", "profile", "to",
                                          "position", "align_to", "align", "relief"})
                        d.erase(k);
                } else {
                    d["edges"] = std::move(edges);
                    if (d.value("extent", std::string("full")) == "full")
                        d.erase("extent");
                    if (!d.value("other_end", false))
                        d.erase("other_end");
                    const Json wall = has(v, "profile") ? profilesOf(get(v, "profile")) : Json();
                    if (!wall.is_null()) {
                        d["profile"] = wall;
                        for (const char* k : {"height", "to", "extent", "width", "offset1", "offset2", "other_end"})
                            d.erase(k);
                    } else {
                        d.erase("profile");
                        d.erase(text(v, "_height_type") == "to" ? "height" : "to");
                    }
                    if (d.value("relief", std::string("none")) == "none")
                        d.erase("relief");
                    const std::string position = d.value("position", std::string("adjacent"));
                    if (position == "_align") {
                        d.erase("position");
                    } else {
                        d.erase("align_to");
                        d.erase("align");
                        if (position == "adjacent")
                            d.erase("position");
                    }
                }
                return d;
            };
            s.load = [](const Json& d) {
                Json out = d;
                out["_picks"] = d.value("edges", Json::array());
                out["_height_type"] = d.contains("to") ? "to" : "distance";
                if (d.contains("align_to"))
                    out["position"] = "_align";
                return out;
            };
            add("flange", s);
        }
        {
            FeatureSpec s{"structural_member", QObject::tr("Structural Member"), {}, {}};
            s.fields = {sel("curves", QObject::tr("Lines"), PickKind::Path),
                        choice("profile", QObject::tr("Section"), {{QObject::tr("Square Tube"), "square_tube"}, {QObject::tr("Rectangular Tube"), "rect_tube"}, {QObject::tr("Pipe"), "pipe"},
                                                                   {QObject::tr("Round Bar"), "round_bar"}, {QObject::tr("Flat Bar"), "flat_bar"}, {QObject::tr("Angle"), "angle"},
                                                                   {QObject::tr("Channel"), "channel"}, {QObject::tr("I Beam"), "i_beam"}}),
                        val("width", QObject::tr("Width"), "40 mm")};
            FieldSpec height = val("height", QObject::tr("Height"), "40 mm");
            height.shown = [](const Values& v) {
                const auto it = v.find("profile");
                const std::string kind = it != v.end() && it->second.is_string() ? it->second.get<std::string>() : std::string("square_tube");
                return kind != "square_tube" && kind != "pipe" && kind != "round_bar";
            };
            FieldSpec wall = val("thickness", QObject::tr("Wall"), "3 mm");
            wall.shown = [](const Values& v) {
                const auto it = v.find("profile");
                const std::string kind = it != v.end() && it->second.is_string() ? it->second.get<std::string>() : std::string("square_tube");
                return kind != "round_bar" && kind != "flat_bar";
            };
            s.fields.push_back(height);
            s.fields.push_back(wall);
            s.fields.push_back(choice("corner", QObject::tr("Corners"), {{QObject::tr("Miter"), "miter"}, {QObject::tr("Butt"), "butt"}, {QObject::tr("None"), "none"}}));
            s.fields.push_back(val("rotation", QObject::tr("Rotation"), "0 deg", "deg"));
            add("structural_member", s);
        }
        {
            FeatureSpec s{"weld_gusset", QObject::tr("Gusset"), {}, {}};
            s.fields = {sel("a", QObject::tr("Face 1"), PickKind::Faces, false), sel("b", QObject::tr("Face 2"), PickKind::Faces, false),
                        val("leg1", QObject::tr("Leg"), "30 mm"), val("thickness", QObject::tr("Thickness"), "5 mm")};
            add("gusset", s);
        }
        {
            FeatureSpec s{"weld_end_cap", QObject::tr("End Cap"), {}, {}};
            s.fields = {sel("face", QObject::tr("End Face"), PickKind::Faces, false), val("thickness", QObject::tr("Thickness"), "4 mm")};
            add("end_cap", s);
        }
        {
            FeatureSpec s{"mold_tool", QObject::tr("Mold Tool"), {}, {}};
            s.fields = {sel("_body", QObject::tr("Part"), PickKind::Bodies, false), val("margin", QObject::tr("Margin"), "20 mm"),
                        val("shrink", QObject::tr("Shrink Factor"), "1", "")};
            s.build = [](const Values& v) {
                Json d = plain(v);
                const auto it = v.find("_body");
                d.erase("_body");
                if (it != v.end()) {
                    const Json& picks = it->second;
                    if (picks.is_object() && picks.contains("body"))
                        d["body"] = picks["body"];
                    else if (picks.is_array() && !picks.empty() && picks[0].contains("body"))
                        d["body"] = picks[0]["body"];
                    else if (picks.is_string())
                        d["body"] = picks;
                }
                return d;
            };
            s.load = [](const Json& d) {
                Json out = d;
                if (d.contains("body"))
                    out["_body"] = d["body"];
                return out;
            };
            add("mold_tool", s);
        }
        {
            FeatureSpec s{"sheet_contour", QObject::tr("Contour Flange"), {}, {}};
            s.fields = {sel("curves", QObject::tr("Lines"), PickKind::Path), val("width", QObject::tr("Width"), "20 mm"), flipButton()};
            add("contour_flange", s);
        }
        {
            FeatureSpec s{"sheet_bend", QObject::tr("Bend"), {}, {}};
            s.fields = {sel("face", QObject::tr("Face"), PickKind::Faces, false), sel("line", QObject::tr("Bend Line"), PickKind::Path),
                        val("angle", QObject::tr("Angle"), "90 deg", "deg"),
                        choice("at", QObject::tr("Bend Position"), {{QObject::tr("Bend Start"), "start"}, {QObject::tr("Bend Center"), "center"}, {QObject::tr("Bend End"), "end"}}),
                        flipButton(), check("other_side", QObject::tr("Move the Other Side"))};
            s.build = [](const Values& v) {
                Json d = plain(v);
                if (d.value("at", std::string("start")) == "start")
                    d.erase("at");   // (as before it had one)
                return d;
            };
            add("bend", s);
        }
        {
            FeatureSpec s{"sheet_unfold", QObject::tr("Unfold"), {}, {}};
            s.fields = {sel("face", QObject::tr("Stationary Face"), PickKind::Faces, false, true)};
            add("unfold", s);
        }
        {
            FeatureSpec s{"sheet_refold", QObject::tr("Refold Faces"), {}, {}};
            s.fields = {sel("bodies", QObject::tr("Bodies"), PickKind::Bodies, true, true)};
            add("refold_faces", s);
        }
        {
            FeatureSpec s{"sheet_flat_pattern", QObject::tr("Create Flat Pattern"), {}, {}};
            s.fields = {sel("face", QObject::tr("Stationary Face"), PickKind::Faces, false, true)};
            add("create_flat_pattern", s);
        }
    }
    // ---- The Surface tab (features/Surface.cpp)
    {
        const auto kinded = [](const char* kind) {
            return [kind = std::string(kind)](const Values& v) {
                Json d = plain(v);
                d["kind"] = kind;
                return d;
            };
        };
        {
            FeatureSpec s{"surface", QObject::tr("Surface Extrude"), {}, {}};
            s.fields = {chained(sel("curves", QObject::tr("Curves"), PickKind::Path)), val("distance", QObject::tr("Distance"), "10 mm"),
                        choice("direction", QObject::tr("Direction"), kDirections),
                        when(val("distance2", QObject::tr("Side 2 Distance"), "10 mm"), "direction", {"two"}), flipButton()};
            s.build = kinded("extrude");
            add("surface_extrude", s);
        }
        {
            FeatureSpec s{"surface", QObject::tr("Surface Revolve"), {}, {}};
            s.fields = {chained(sel("curves", QObject::tr("Curves"), PickKind::Path)), sel("axis", QObject::tr("Axis"), PickKind::Axis, false),
                        val("angle", QObject::tr("Angle"), "360 deg", "deg"), flipButton()};
            s.build = kinded("revolve");
            add("surface_revolve", s);
        }
        {
            FeatureSpec s{"surface", QObject::tr("Surface Sweep"), {}, {}};
            s.fields = {chained(sel("curves", QObject::tr("Curves"), PickKind::Path)), chained(sel("path", QObject::tr("Path"), PickKind::Path))};
            s.build = kinded("sweep");
            add("surface_sweep", s);
        }
        {
            FeatureSpec s{"surface", QObject::tr("Surface Loft"), {}, {}};
            // Fit Tolerance (0: the exact loft): refitted with few control points, passing that close to the sections' points
            // (a loft through scan sections: every cut through the exact one slow; Surface.cpp fitSurface).
            s.fields = {atLeast(groupedPaths(sel("_sections", QObject::tr("Sections"), PickKind::Path)), 2),
                        groupedPaths(sel("guides", QObject::tr("Guide Curves"), PickKind::Path, true, true)),
                        chained(sel("centerline", QObject::tr("Centerline"), PickKind::Path, true, true)),
                        check("ruled", QObject::tr("Straight Between Sections")), check("closed", QObject::tr("Closed")),
                        adv(val("guide_tolerance", QObject::tr("Guide Tolerance"), "0.01 mm")),
                        adv(val("fit", QObject::tr("Fit Tolerance"), "0 mm"))};
            s.build = [](const Values& v) {
                Json d = plain(v);
                d["kind"] = "loft";
                d["common_knots"] = true;   // (sections on one knot vector: Common.h commonKnotSections)
                if (d.contains("fit") && d["fit"].is_string()) {
                    const std::string f = d["fit"].get<std::string>();
                    char* end = nullptr;
                    const double n = std::strtod(f.c_str(), &end);
                    if (end != f.c_str() && n == 0 && f.find_first_not_of("0. m", end - f.c_str()) == std::string::npos)
                        d.erase("fit");   // (0 mm: the exact loft)
                } else if (d.contains("fit") && d["fit"].is_number() && d["fit"].get<double>() == 0) {
                    d.erase("fit");
                }
                // (Its picks from the field itself: plain() leaves out "_" keys, so the loft had no sections from the panel,
                // new or edited: "'sections': at least two".)
                Json sections = Json::array();
                const Json picks = has(v, "_sections") ? get(v, "_sections") : Json::array();
                if (picks.is_array())
                    for (const Json& one : picks)
                        sections.push_back(one.is_array() ? one : Json::array({one}));
                d["sections"] = std::move(sections);
                return d;
            };
            s.load = [](const Json& d) {
                Json out = d;
                if (!out.contains("guides") && out.contains("rails"))
                    out["guides"] = out["rails"];
                Json picks = Json::array();
                for (const Json& section : d.value("sections", Json::array()))
                    if (section.is_array() && !section.empty())
                        picks.push_back(section.size() == 1 ? section[0] : section);
                out["_sections"] = std::move(picks);
                return out;
            };
            add("surface_loft", s);
        }
        {
            FeatureSpec s{"surface", QObject::tr("Patch"), {}, {}};
            s.fields = {chained(sel("curves", QObject::tr("Boundary"), PickKind::Path))};
            s.build = kinded("patch");
            add("surface_patch", s);
        }
        {
            FeatureSpec s{"surface", QObject::tr("Surface Offset"), {}, {}};
            s.fields = {sel("faces", QObject::tr("Faces"), PickKind::Faces), val("distance", QObject::tr("Distance"), "5 mm")};
            s.build = kinded("offset");
            add("surface_offset", s);
        }
        {
            FeatureSpec s{"surface_trim", QObject::tr("Trim"), {}, {}};
            s.fields = {sel("bodies", QObject::tr("Surfaces"), PickKind::Bodies), sel("tool", QObject::tr("Trim Tool"), PickKind::Plane, false, true),
                        sel("tool_bodies", QObject::tr("Trim Bodies"), PickKind::Bodies, true, true),
                        chained(sel("curves", QObject::tr("Trim Curves"), PickKind::Path, true, true)),
                        choice("keep", QObject::tr("Keep"), {{QObject::tr("Larger Piece"), "larger"}, {QObject::tr("Smaller Piece"), "smaller"}})};
            add("surface_trim", s);
        }
        {
            FeatureSpec s{"surface_untrim", QObject::tr("Untrim"), {}, {}};
            s.fields = {sel("faces", QObject::tr("Faces"), PickKind::Faces),
                        choice("mode", QObject::tr("Type"), {{QObject::tr("Fill Holes"), "holes"}, {QObject::tr("Back to the Whole Surface"), "all"}})};
            add("surface_untrim", s);
        }
        {
            FeatureSpec s{"surface_extend", QObject::tr("Extend"), {}, {}};
            s.fields = {sel("edges", QObject::tr("Edges"), PickKind::Edges), val("distance", QObject::tr("Distance"), "5 mm")};
            add("surface_extend", s);
        }
        {
            FeatureSpec s{"surface_stitch", QObject::tr("Stitch"), {}, {}};
            s.fields = {sel("bodies", QObject::tr("Surfaces"), PickKind::Bodies), val("tolerance", QObject::tr("Tolerance"), "0.001 mm")};
            add("surface_stitch", s);
        }
        {
            FeatureSpec s{"surface_unstitch", QObject::tr("Unstitch"), {}, {}};
            s.fields = {sel("bodies", QObject::tr("Bodies"), PickKind::Bodies)};
            add("surface_unstitch", s);
        }
    }
    // ---- The Mesh tab (features/MeshFeatures.cpp)
    {
        const auto meshBodies = [] { return sel("bodies", QObject::tr("Bodies"), PickKind::Bodies, true, true); };
        {
            FeatureSpec s{"mesh_tessellate", QObject::tr("Tessellate"), {}, {}};
            s.fields = {meshBodies(), val("deflection", QObject::tr("Chord Error"), "0.1 mm"), val("angle", QObject::tr("Angle"), "20 deg", "deg")};
            add("tessellate", s);
        }
        {
            FeatureSpec s{"mesh_repair", QObject::tr("Repair"), {}, {}};
            s.fields = {meshBodies(), check("fill_holes", QObject::tr("Fill Holes"), true), check("orient", QObject::tr("Wind Triangles Outward"), true),
                        val("remove_small", QObject::tr("Smallest Piece Kept"), "0", "")};
            add("repair", s);
        }
        {
            FeatureSpec s{"mesh_face_groups", QObject::tr("Generate Face Groups"), {}, {}};
            s.fields = {meshBodies(), val("angle", QObject::tr("Angle"), "20 deg", "deg")};
            add("generate_face_groups", s);
        }
        {
            FeatureSpec s{"mesh_remesh", QObject::tr("Remesh"), {}, {}};
            s.fields = {meshBodies(), val("edge_length", QObject::tr("Edge Length"), "2 mm"), val("iterations", QObject::tr("Passes"), "5", "")};
            add("remesh", s);
        }
        {
            FeatureSpec s{"mesh_reduce", QObject::tr("Reduce"), {}, {}};
            s.fields = {meshBodies(),
                        choice("_by", QObject::tr("Target"), {{QObject::tr("Proportion"), "ratio"}, {QObject::tr("Triangle Count"), "count"}}),
                        when(val("ratio", QObject::tr("Proportion"), "0.5", ""), "_by", {"ratio"}),
                        when(val("triangles", QObject::tr("Triangles"), "1000", ""), "_by", {"count"})};
            s.build = [](const Values& v) {
                Json d = plain(v);
                const bool count = get(v, "_by").is_string() && get(v, "_by").get<std::string>() == "count";
                d.erase(count ? "ratio" : "triangles");
                d.erase("_by");
                return d;
            };
            s.load = [](const Json& d) {
                Json out = d;
                out["_by"] = d.contains("triangles") ? "count" : "ratio";
                return out;
            };
            add("reduce", s);
        }
        {
            FeatureSpec s{"mesh_plane_cut", QObject::tr("Plane Cut"), {}, {}};
            s.fields = {sel("plane", QObject::tr("Plane"), PickKind::Plane, false), meshBodies(), val("offset", QObject::tr("Offset"), "0 mm"),
                        choice("mode", QObject::tr("Type"), {{QObject::tr("Trim"), "trim"}, {QObject::tr("Split Body"), "split"}}),
                        flipButton(), check("cap", QObject::tr("Fill the Cut"), true)};
            add("plane_cut", s);
        }
        {
            FeatureSpec s{"mesh_convert", QObject::tr("Convert Mesh"), {}, {}};
            s.fields = {meshBodies(), choice("mode", QObject::tr("Method"), {{QObject::tr("Prismatic"), "prismatic"}, {QObject::tr("Faceted"), "faceted"}})};
            add("convert_mesh", s);
        }
    }
    {
        FeatureSpec s{"silhouette_split", QObject::tr("Silhouette Split"), {}, {}};
        s.fields = {sel("direction", QObject::tr("View Direction"), PickKind::Plane, false), sel("bodies", QObject::tr("Bodies"), PickKind::Bodies, true, true)};
        add("silhouette_split", s);
    }
    // ---- Patterns and mirror: bodies, faces, or features (clicked on the timeline, or a face of what they made)
    auto copies = [](Json& d, const Values& v) {
        const std::string t = get(v, "type").is_string() ? get(v, "type").get<std::string>() : "bodies";
        d["type"] = t;
        d[t] = get(v, t == "faces" ? "_faces" : t == "features" ? "_features" : "_bodies");
        d.erase("_faces");
        d.erase("_bodies");
        d.erase("_features");
    };
    // Fusion's order, Faces first: a face of a hole clicked patterns the hole (with Bodies first
    // it took the whole body). A body selected first: Bodies (takePreselection).
    // Bodies first: what a pattern or mirror is for, most often (a feature clicked on the timeline turns it to Features).
    const std::vector<std::pair<QString, std::string>> kTypes = {{QObject::tr("Bodies"), "bodies"},
                                                                 {QObject::tr("Features"), "features"},
                                                                 {QObject::tr("Faces"), "faces"}};
    {
        FeatureSpec s{"pattern", QObject::tr("Rectangular Pattern"), {}, {}};
        s.fields = {choice("type", QObject::tr("Pattern Type"), kTypes),
                    when(sel("_bodies", QObject::tr("Objects"), PickKind::Bodies), "type", {"bodies"}),
                    when(sel("_faces", QObject::tr("Objects"), PickKind::Faces), "type", {"faces"}),
                    when(sel("_features", QObject::tr("Features"), PickKind::Features), "type", {"features"}),
                    sel("direction", QObject::tr("Direction"), PickKind::Axis, false),
                    flipButton(),
                    choice("distribution", QObject::tr("Distance Type"),
                           {{QObject::tr("Spacing"), "spacing"}, {QObject::tr("Extent"), "extent"}}),
                    count("count", QObject::tr("Quantity"), 3, 1),
                    val("spacing", QObject::tr("Distance"), "20 mm"),
                    sel("direction2", QObject::tr("Direction 2"), PickKind::Axis, false, true),
                    check("flip2", QObject::tr("Flip Direction 2")),
                    count("count2", QObject::tr("Quantity 2"), 1, 1),
                    val("spacing2", QObject::tr("Distance 2"), "20 mm"),
                    check("symmetric", QObject::tr("Symmetric"))};
        s.build = [copies](const Values& v) {
            Json d = plain(v);
            d["kind"] = "rectangular";
            copies(d, v);
            if (!has(v, "direction2")) {
                d.erase("count2");
                d.erase("spacing2");
            }
            return d;
        };
        // SolidCraft's: an arrow from the objects along Direction for the spacing (signed: through zero, the other way), a
        // second along Direction 2 once there's one.
        s.arrow = "spacing";
        s.arrow2 = "spacing2";
        add("rectangular_pattern", s);
    }
    {
        FeatureSpec s{"pattern", QObject::tr("Circular Pattern"), {}, {}};
        s.fields = {choice("type", QObject::tr("Pattern Type"), kTypes),
                    when(sel("_bodies", QObject::tr("Objects"), PickKind::Bodies), "type", {"bodies"}),
                    when(sel("_faces", QObject::tr("Objects"), PickKind::Faces), "type", {"faces"}),
                    when(sel("_features", QObject::tr("Features"), PickKind::Features), "type", {"features"}),
                    sel("axis", QObject::tr("Axis"), PickKind::Axis, false),
                    flipButton(),
                    choice("_extent", QObject::tr("Type"), {{QObject::tr("Full"), "full"}, {QObject::tr("Angle"), "angle"}}),
                    count("count", QObject::tr("Quantity"), 4, 1),
                    when(val("angle", QObject::tr("Total Angle"), "180 deg", "deg"), "_extent", {"angle"}),
                    check("symmetric", QObject::tr("Symmetric"))};
        s.build = [copies](const Values& v) {
            Json d = plain(v);
            d["kind"] = "circular";
            copies(d, v);
            return d;
        };
        s.newFlags = {"count_total"};   // (Symmetric: the Quantity in all, Fusion's)
        s.arrow = "angle";
        s.dial = true;
        s.dialStep = 5;
        add("circular_pattern", s);
    }
    {
        FeatureSpec s{"pattern", QObject::tr("Pattern on Path"), {}, {}};
        s.fields = {choice("type", QObject::tr("Pattern Type"), kTypes),
                    when(sel("_bodies", QObject::tr("Objects"), PickKind::Bodies), "type", {"bodies"}),
                    when(sel("_faces", QObject::tr("Objects"), PickKind::Faces), "type", {"faces"}),
                    when(sel("_features", QObject::tr("Features"), PickKind::Features), "type", {"features"}),
                    chained(sel("path", QObject::tr("Path"), PickKind::Path)),
                    count("count", QObject::tr("Quantity"), 3, 1),
                    choice("distribution", QObject::tr("Distance Type"),
                           {{QObject::tr("Spacing"), "spacing"}, {QObject::tr("Extent"), "extent"}}),
                    val("spacing", QObject::tr("Distance"), "20 mm"),
                    choice("orientation", QObject::tr("Orientation"),
                           {{QObject::tr("Identical"), "identical"}, {QObject::tr("Path Direction"), "path"}})};
        s.build = [copies](const Values& v) {
            Json d = plain(v);
            d["kind"] = "path";
            copies(d, v);
            return d;
        };
        add("pattern_on_path", s);
    }
    {
        FeatureSpec s{"mirror", QObject::tr("Mirror"), {}, {}};
        auto secondary = sel("plane2", QObject::tr("Secondary Mirror Plane"), PickKind::Plane, false, true);
        secondary.shown = [](const Values& v) {
            const auto type = v.find("type"), op = v.find("op");
            return type == v.end() || type->second != "bodies" || op == v.end() || op->second != "replace";
        };
        s.fields = {choice("type", QObject::tr("Pattern Type"), kTypes),
                    when(sel("_bodies", QObject::tr("Objects"), PickKind::Bodies), "type", {"bodies"}),
                    when(sel("_faces", QObject::tr("Objects"), PickKind::Faces), "type", {"faces"}),
                    when(sel("_features", QObject::tr("Features"), PickKind::Features), "type", {"features"}),
                    sel("plane", QObject::tr("Mirror Plane"), PickKind::Plane, false),
                    // SolidWorks': mirrored across this one too, the first copy with it (three copies)
                    secondary,
                    when(choice("op", QObject::tr("Operation"), {{QObject::tr("New Body"), "new"}, {QObject::tr("Join"), "join"},
                                                              {QObject::tr("Replace Body"), "replace"}}),
                         "type", {"bodies"})};
        s.build = [copies](const Values& v) {
            Json d = plain(v);
            copies(d, v);
            if (d.value("op", "") == "replace")
                d.erase("plane2");
            return d;
        };
        add("mirror", s);
    }
    // ---- Modify
    {
        FeatureSpec s{"offset_face", QObject::tr("Press Pull"), {}, {}};
        s.fields = {sel("faces", QObject::tr("Faces"), PickKind::Faces), val("distance", QObject::tr("Distance"), "2 mm")};
        s.arrow = "distance";   // (signed: past the face it cuts)
        s.title = QObject::tr("Offset Face");
        add("offset_face", s);
    }
    {
        FeatureSpec s{"fillet", QObject::tr("Fillet"), {}, {}};
        s.fields = {sel("edges", QObject::tr("Edges / Faces"), PickKind::EdgesFaces),
                    choice("kind", QObject::tr("Radius Type"),
                           {{QObject::tr("Constant"), "constant"}, {QObject::tr("Chord Length"), "chord"},
                            {QObject::tr("Variable"), "variable"}, {QObject::tr("Spline"), "spline"}}),
                    val("radius", QObject::tr("Radius"), "2 mm"),
                    // Spline (SolidCraft's): Swap Ends, three Control Radius rows, then End Radius.
                    when(check("swap_ends", QObject::tr("Swap Ends")), "kind", {"spline"}),
                    when(val("_c1", QObject::tr("Control Radius 1"), "2.5 mm"), "kind", {"spline"}),
                    when(val("_c2", QObject::tr("Control Radius 2"), "3 mm"), "kind", {"spline"}),
                    when(val("_c3", QObject::tr("Control Radius 3"), "3.5 mm"), "kind", {"spline"}),
                    when(val("radius2", QObject::tr("End Radius"), "4 mm"), "kind", {"variable", "spline"}),
                    check("tangent_chain", QObject::tr("Tangent Chain"), true),
                    choice("corners", QObject::tr("Corner Type"),
                           {{QObject::tr("Rolling Ball"), "rolling_ball"}, {QObject::tr("Setback"), "setback"}})};
        s.build = [](const Values& v) {
            Json d = plain(v);
            splitEdgesFaces(d, get(v, "edges"));
            if (get(v, "kind") == "spline") {
                Json radii = Json::array();
                for (const char* k : {"_c1", "_c2", "_c3"})
                    if (has(v, k))
                        radii.push_back(get(v, k));
                d["radii"] = radii;
            }
            return d;
        };
        s.load = [](const Json& d) {
            // A spline's control radii into their rows.
            Json out = d;
            if (d.contains("radii") && d["radii"].is_array())
                for (size_t k = 0; k < d["radii"].size() && k < 3; ++k)
                    out["_c" + std::to_string(k + 1)] = d["radii"][k];
            return out;
        };
        s.arrow = "radius";
        s.arrow2 = "radius2";   // (Variable / Spline: the start's radius at one end of the first edge, the end's at the other)
        s.positive = true;
        s.similar = true;
        add("fillet", s);
    }
    {
        FeatureSpec s{"chamfer", QObject::tr("Chamfer"), {}, {}};
        s.fields = {sel("edges", QObject::tr("Edges / Faces"), PickKind::EdgesFaces),
                    choice("type", QObject::tr("Chamfer Type"),
                           {{QObject::tr("Equal Distance"), "equal"}, {QObject::tr("Two Distances"), "two_distances"},
                            {QObject::tr("Distance and Angle"), "distance_angle"}}),
                    val("distance", QObject::tr("Distance"), "1 mm"),
                    when(val("distance2", QObject::tr("Distance 2"), "2 mm"), "type", {"two_distances"}),
                    when(val("angle", QObject::tr("Angle"), "45 deg", "deg"), "type", {"distance_angle"}),
                    when(flipButton(), "type", {"two_distances", "distance_angle"}),
                    check("tangent_chain", QObject::tr("Tangent Chain"), true)};
        s.build = [](const Values& v) {
            Json d = plain(v);
            splitEdgesFaces(d, get(v, "edges"));
            d.erase("tangent_chain");
            return d;
        };
        // One arrow out of the corner; Two Distances: along the face distance 1 is on, and a second along the other face.
        s.arrow = "distance";
        s.arrow2 = "distance2";
        s.positive = true;
        s.similar = true;
        add("chamfer", s);
    }
    {
        FeatureSpec s{"shell", QObject::tr("Shell"), {}, {}};
        s.fields = {sel("faces", QObject::tr("Faces to Remove"), PickKind::Faces, true, true),
                    sel("bodies", QObject::tr("Bodies (Hollow)"), PickKind::Bodies, true, true),
                    val("thickness", QObject::tr("Inside Thickness"), "2 mm"),
                    choice("direction", QObject::tr("Direction"), {{QObject::tr("Inside"), "inside"}, {QObject::tr("Outside"), "outside"}})};
        s.arrow = "thickness";
        s.positive = true;
        add("shell", s);
    }
    {
        FeatureSpec s{"draft", QObject::tr("Draft"), {}, {}};
        s.fields = {sel("plane", QObject::tr("Pull Direction"), PickKind::Plane, false),
                    sel("faces", QObject::tr("Faces"), PickKind::Faces), val("angle", QObject::tr("Angle"), "3 deg", "deg"),
                    check("flip", QObject::tr("Flip Pull Direction"))};
        s.arrow = "angle";
        s.dial = true;
        s.dialStep = 1;   // (drafts are a few degrees: whole ones)
        add("draft", s);
    }
    // ---- Assembly: joints are features. (b is placed on a: Fusion's first selection moves.)
    static const auto text = [](const Values& v, const char* key) -> std::string {
        const auto it = v.find(key);
        return it != v.end() && it->second.is_string() ? it->second.get<std::string>() : std::string();
    };
    const std::vector<std::pair<QString, std::string>> motions = {
        {QObject::tr("Rigid"), "rigid"},       {QObject::tr("Revolute"), "revolute"}, {QObject::tr("Slider"), "slider"},
        {QObject::tr("Cylindrical"), "cylindrical"}, {QObject::tr("Pin-Slot"), "pin_slot"},
        {QObject::tr("Planar"), "planar"},     {QObject::tr("Ball"), "ball"}};
    const std::vector<std::pair<QString, std::string>> snaps = {
        {QObject::tr("Center"), "center"}, {QObject::tr("Middle"), "middle"}, {QObject::tr("Start"), "start"}, {QObject::tr("End"), "end"}};
    const std::vector<std::pair<QString, std::string>> axes = {{QObject::tr("Z Axis"), "z"}, {QObject::tr("X Axis"), "x"}, {QObject::tr("Y Axis"), "y"}};
    const std::vector<std::string> turning = {"revolute", "cylindrical", "pin_slot"};
    const std::vector<std::string> sliding = {"slider", "cylindrical", "pin_slot"};
    const auto firstPick = [](const Values& v, const char* key) {
        const auto it = v.find(key);
        if (it == v.end() || it->second.is_null())
            return Json();
        if (it->second.is_array())
            return it->second.empty() ? Json() : it->second.front();
        return it->second;
    };
    // The joint's limits: only those given.
    const auto limitsOf = [](const Values& v, Json& d) {
        Json limits = Json::object();
        const auto limit = [&](const char* name, const char* lo, const char* hi) {
            Json l = Json::object();
            if (!text(v, lo).empty())
                l["min"] = text(v, lo);
            if (!text(v, hi).empty())
                l["max"] = text(v, hi);
            if (!l.empty())
                limits[name] = std::move(l);
        };
        const std::string type = text(v, "type");
        if (type == "revolute" || type == "cylindrical" || type == "pin_slot")
            limit("rotation", "_rmin", "_rmax");
        if (type == "slider" || type == "cylindrical" || type == "pin_slot")
            limit("slide", "_smin", "_smax");
        if (!limits.empty())
            d["limits"] = std::move(limits);
    };
    const auto limitsBack = [](const Json& d, Json& out) {
        const Json limits = d.value("limits", Json::object());
        const auto back = [&](const char* name, const char* lo, const char* hi) {
            if (!limits.contains(name))
                return;
            if (limits[name].contains("min"))
                out[lo] = limits[name]["min"];
            if (limits[name].contains("max"))
                out[hi] = limits[name]["max"];
        };
        back("rotation", "_rmin", "_rmax");
        back("slide", "_smin", "_smax");
    };
    {
        FeatureSpec s{"joint", QObject::tr("Joint"), {}, {}};
        // Each component's place: Simple (a face, edge or corner; Ctrl held over a face: its snap points), Between Two Faces
        // (two flat faces, then the place, taken onto the plane midway), Two Edge Intersection (Fusion's modes).
        for (const char* side : {"_b", "_a"}) {
            const QString n = side == std::string("_b") ? QStringLiteral("1") : QStringLiteral("2");
            for (FieldSpec& m : placeModeFields(placeKeys(side), n))
                s.fields.push_back(std::move(m));
            s.fields.push_back(betweenOptional(when(sel(side, QObject::tr("Component %1").arg(n), PickKind::JointOrigin, false), placeKeys(side).mode, {"simple", "between"}), placeKeys(side).mode));
        }
        for (FieldSpec& f : std::vector<FieldSpec>{
                    choice("type", QObject::tr("Motion"), motions),
                    when(choice("axis", QObject::tr("Axis"), axes), "type", {"revolute", "slider", "cylindrical", "pin_slot"}),
                    val("_offset", QObject::tr("Offset"), "0 mm"),
                    val("angle", QObject::tr("Angle"), "0 deg", "deg"),
                    normalAxisField(placeKeys("_b"), QStringLiteral("1")),
                    normalAxisField(placeKeys("_a"), QStringLiteral("2")),
                    flipButton(),
                    adv(when(val("_rmin", QObject::tr("Minimum Rotation"), "", "deg"), "type", turning)),
                    adv(when(val("_rmax", QObject::tr("Maximum Rotation"), "", "deg"), "type", turning)),
                    adv(when(val("_smin", QObject::tr("Minimum Slide"), ""), "type", sliding)),
                    adv(when(val("_smax", QObject::tr("Maximum Slide"), ""), "type", sliding)),
                    adv(choice("_snap_b", QObject::tr("Snap 1"), snaps)),
                    adv(choice("_snap_a", QObject::tr("Snap 2"), snaps))})
            s.fields.push_back(std::move(f));
        s.build = [limitsOf](const Values& v) {
            Json d = Json::object();
            d["type"] = text(v, "type");
            for (const auto& [key, side] : {std::pair{"_b", "b"}, std::pair{"_a", "a"}})
                if (Json o = jointPlace(v, placeKeys(key)); !o.is_null())
                    d[side] = {{"origin", std::move(o)}};
            if (!text(v, "axis").empty())
                d["axis"] = text(v, "axis");
            if (!text(v, "_offset").empty())
                d["offset"] = text(v, "_offset");
            if (!text(v, "angle").empty())
                d["angle"] = text(v, "angle");
            if (v.count("flip") && v.at("flip").is_boolean())
                d["flip"] = v.at("flip");
            limitsOf(v, d);
            return d;
        };
        s.load = [limitsBack](const Json& d) {
            Json out = d;
            for (const auto& [key, side] : {std::pair{"_b", "b"}, std::pair{"_a", "a"}})
                if (d.contains(side) && d[side].is_object() && d[side].contains("origin"))
                    jointPlaceBack(d[side]["origin"], out, placeKeys(key));
            if (d.contains("offset"))
                out["_offset"] = d["offset"];
            limitsBack(d, out);
            return out;
        };
        add("joint", s);
    }
    {
        // SolidWorks' Mate, all in one: the two things to mate, then which mate (suggested from them), its value, which way.
        // Each comes to a joint (as d.mate): the first pick's part moves onto the second's.
        FeatureSpec s{"joint", QObject::tr("Mate"), {}, {}};
        FieldSpec entities = sel("_entities", QObject::tr("Entities to Mate"), PickKind::JointOrigin);
        entities.minPicks = 2;
        FieldSpec kinds = choice("kind", QObject::tr("Standard Mates"),
                                 {{QObject::tr("Coincident"), "coincident"}, {QObject::tr("Parallel"), "parallel"},
                                  {QObject::tr("Perpendicular"), "perpendicular"}, {QObject::tr("Tangent"), "tangent"},
                                  {QObject::tr("Concentric"), "concentric"}, {QObject::tr("Lock"), "lock"},
                                  {QObject::tr("Distance"), "distance"}, {QObject::tr("Angle"), "angle"}});
        kinds.buttons = true;
        kinds.columns = 2;
        s.fields = {entities, kinds,
                    when(val("_distance", QObject::tr("Distance"), "10 mm"), "kind", {"distance"}),
                    when(val("_angle", QObject::tr("Angle"), "30 deg", "deg"), "kind", {"angle"}),
                    when(choice("_align", QObject::tr("Mate Alignment"), {{QObject::tr("Anti-Aligned"), "anti"}, {QObject::tr("Aligned"), "aligned"}}),
                         "kind", {"coincident", "parallel", "perpendicular", "tangent", "concentric", "distance", "angle"})};
        s.solidworksMate = true;
        s.build = [](const Values& v) {
            Json d = Json::object();
            const auto it = v.find("_entities");
            std::vector<Json> picks;
            if (it != v.end() && it->second.is_array())
                for (const Json& p : it->second)
                    picks.push_back(p);
            else if (it != v.end() && !it->second.is_null())
                picks.push_back(it->second);
            const auto side = [](const Json& p) -> Json { return {{"origin", originOfPick(p, "center")}}; };
            if (picks.size() >= 1)
                d["b"] = side(picks[0]);   // (moves)
            if (picks.size() >= 2)
                d["a"] = side(picks[1]);
            const std::string kind = text(v, "kind").empty() ? std::string("coincident") : text(v, "kind");
            const bool aligned = text(v, "_align") == "aligned";
            d["mate_kind"] = kind;
            d["mate_aligned"] = aligned;
            if (kind == "coincident" || kind == "distance") {
                d["type"] = "planar";
                d["flip"] = !aligned;   // anti-aligned: the faces face each other
                if (kind == "distance")
                    d["offset"] = text(v, "_distance").empty() ? std::string("10 mm") : text(v, "_distance");
            } else if (kind == "concentric") {
                d["type"] = "cylindrical";
                d["flip"] = !aligned;   // aligned: the axes the same way (b's z on a's)
            } else if (kind == "lock") {
                d["type"] = "rigid";
                d["as_built"] = true;
                d["on"] = "a";
                d["origin"] = {{"point", Json::array({"0 mm", "0 mm", "0 mm"})}};
            } else if (kind == "parallel") {
                d["type"] = "parallel";
                if (aligned)
                    d["flip"] = true;
            } else if (kind == "perpendicular" || kind == "angle") {
                d["type"] = "angle";
                d["tilt"] = kind == "perpendicular" ? std::string("90 deg") : (text(v, "_angle").empty() ? std::string("30 deg") : text(v, "_angle"));
                d["flip"] = !aligned;
            } else if (kind == "tangent") {
                d["type"] = "tangent";   // (the round one's radius: found by the joint)
                d["flip"] = aligned;
            }
            return d;
        };
        s.load = [](const Json& d) {
            Json out = d;
            Json picks = Json::array();
            for (const char* side : {"b", "a"})
                if (d.contains(side) && d[side].contains("origin")) {
                    const Json& o = d[side]["origin"];
                    picks.push_back(o.contains("ref") && !o.contains("at") ? o["ref"] : o);
                }
            out["_entities"] = picks;
            out["kind"] = d.value("mate_kind", std::string("coincident"));
            out["_align"] = d.value("mate_aligned", false) ? "aligned" : "anti";
            if (d.contains("offset"))
                out["_distance"] = d["offset"];
            if (d.value("mate_kind", std::string()) == "angle" && d.contains("tilt"))
                out["_angle"] = d["tilt"];
            return out;
        };
        add("mate", s);
    }
    {
        // A named place on a part for joints to use: drawn as a triad, and pickable in the Joint dialog.
        FeatureSpec s{"joint_origin", QObject::tr("Joint Origin"), {}, {}};
        // Fusion's modes: Simple, Between Two Faces, Two Edge Intersection (placeModeFields).
        s.fields = placeModeFields(placeKeys("_at"), {});
        for (FieldSpec& f : std::vector<FieldSpec>{
                    betweenOptional(when(sel("_at", QObject::tr("Position"), PickKind::JointOrigin, false), "_mode", {"simple", "between"}), "_mode"),
                    when(choice("_snap", QObject::tr("Snap"), snaps), "_mode", {"simple", "between"}),
                    val("_x", QObject::tr("Offset X"), "0 mm"),
                    val("_y", QObject::tr("Offset Y"), "0 mm"),
                    val("_z", QObject::tr("Offset Z"), "0 mm"),
                    val("angle", QObject::tr("Angle"), "0 deg", "deg"),
                    normalAxisField(placeKeys("_at"), {}),
                    flipButton()})
            s.fields.push_back(std::move(f));
        s.build = [](const Values& v) {
            Json d = Json::object();
            if (Json o = jointPlace(v, placeKeys("_at")); !o.is_null())
                d["origin"] = std::move(o);
            d["offset"] = Json::array({text(v, "_x").empty() ? std::string("0 mm") : text(v, "_x"), text(v, "_y").empty() ? std::string("0 mm") : text(v, "_y"),
                                       text(v, "_z").empty() ? std::string("0 mm") : text(v, "_z")});
            if (!text(v, "angle").empty())
                d["angle"] = text(v, "angle");
            if (v.count("flip") && v.at("flip").is_boolean())
                d["flip"] = v.at("flip");
            return d;
        };
        s.load = [](const Json& d) {
            Json out = d;
            if (d.contains("origin"))
                jointPlaceBack(d["origin"], out, placeKeys("_at"));
            if (d.contains("offset") && d["offset"].is_array() && d["offset"].size() == 3) {
                out["_x"] = d["offset"][0];
                out["_y"] = d["offset"][1];
                out["_z"] = d["offset"][2];
            }
            return out;
        };
        add("joint_origin", s);
    }
    {
        // Nothing moves: about where they are now.
        FeatureSpec s{"joint", QObject::tr("As-built Joint"), {}, {}};
        s.fields = {sel("_b", QObject::tr("Component 1"), PickKind::Bodies, false),
                    sel("_a", QObject::tr("Component 2"), PickKind::Bodies, false),
                    choice("type", QObject::tr("Motion"), motions),
                    when(sel("_origin", QObject::tr("Position"), PickKind::JointOrigin, false), "type", {"revolute", "slider", "cylindrical", "pin_slot", "planar", "ball", "rigid"}),
                    normalAxisField(placeKeys("_origin"), {}),
                    when(choice("axis", QObject::tr("Axis"), axes), "type", {"revolute", "slider", "cylindrical", "pin_slot"}),
                    adv(when(val("_rmin", QObject::tr("Minimum Rotation"), "", "deg"), "type", turning)),
                    adv(when(val("_rmax", QObject::tr("Maximum Rotation"), "", "deg"), "type", turning)),
                    adv(when(val("_smin", QObject::tr("Minimum Slide"), ""), "type", sliding)),
                    adv(when(val("_smax", QObject::tr("Maximum Slide"), ""), "type", sliding))};
        s.build = [firstPick, limitsOf](const Values& v) {
            Json d = Json::object();
            d["type"] = text(v, "type");
            d["as_built"] = true;
            d["on"] = "a";
            for (const auto& [key, side] : {std::pair{"_b", "b"}, std::pair{"_a", "a"}}) {
                const Json pick = firstPick(v, key);
                if (pick.is_string()) {
                    const std::string object = pick.get<std::string>();
                    const size_t at = object.find('@');
                    d[side] = {{"occurrence", at == std::string::npos ? std::string() : object.substr(at + 1)}};
                }
            }
            if (Json o = jointPlace(v, placeKeys("_origin")); !o.is_null())
                d["origin"] = std::move(o);
            if (!text(v, "axis").empty())
                d["axis"] = text(v, "axis");
            limitsOf(v, d);
            return d;
        };
        s.load = [](const Json& d) {
            Json out = d;   // (its Normal Axis into its field)
            const Json& o = d.contains("origin") ? d["origin"] : Json();
            const std::string n = o.is_object() && o.contains("normal") && o["normal"].is_string() ? o["normal"].get<std::string>() : std::string();
            out["_normal_origin"] = n == "x" || n == "y" ? n : std::string("z");
            return out;
        };
        add("as_built_joint", s);
    }
    {
        FeatureSpec s{"rigid_group", QObject::tr("Rigid Group"), {}, {}};
        s.fields = {sel("_parts", QObject::tr("Components"), PickKind::Bodies)};
        s.build = [](const Values& v) {
            Json paths = Json::array();
            const auto it = v.find("_parts");
            if (it != v.end() && it->second.is_array())
                for (const Json& pick : it->second)
                    if (pick.is_string()) {
                        const std::string object = pick.get<std::string>();
                        const size_t at = object.find('@');
                        const Json path = at == std::string::npos ? std::string() : object.substr(at + 1);
                        if (std::find(paths.begin(), paths.end(), path) == paths.end())
                            paths.push_back(path);
                    }
            return Json{{"occurrences", paths}};
        };
        add("rigid_group", s);
    }
    {
        FeatureSpec s{"remove", QObject::tr("Remove"), {}, {}};
        s.fields = {sel("bodies", QObject::tr("Bodies"), PickKind::Bodies)};
        s.build = [](const Values& v) { return plain(v); };
        add("remove", s);
    }
    {
        FeatureSpec s{"scale", QObject::tr("Scale"), {}, {}};
        s.fields = {sel("bodies", QObject::tr("Entities"), PickKind::Bodies), sel("point", QObject::tr("Point"), PickKind::Point, false, true),
                    choice("_type", QObject::tr("Scale Type"), {{QObject::tr("Uniform"), "uniform"}, {QObject::tr("Non Uniform"), "non"}}),
                    when(val("factor", QObject::tr("Scale Factor"), "2", ""), "_type", {"uniform"}),
                    when(val("_x", QObject::tr("X Scale"), "1", ""), "_type", {"non"}),
                    when(val("_y", QObject::tr("Y Scale"), "1", ""), "_type", {"non"}),
                    when(val("_z", QObject::tr("Z Scale"), "1", ""), "_type", {"non"})};
        s.build = [](const Values& v) {
            Json d = plain(v);
            if (get(v, "_type") == "non")
                d["factors"] = Json::array({get(v, "_x"), get(v, "_y"), get(v, "_z")});
            return d;
        };
        add("scale", s);
    }
    {
        FeatureSpec s{"combine", QObject::tr("Combine"), {}, {}};
        s.fields = {sel("target", QObject::tr("Target Body"), PickKind::Bodies, false),
                    sel("tools", QObject::tr("Tool Bodies"), PickKind::Bodies),
                    choice("op", QObject::tr("Operation"),
                           {{QObject::tr("Join"), "join"}, {QObject::tr("Cut"), "cut"}, {QObject::tr("Intersect"), "intersect"}}),
                    check("new_body", QObject::tr("New Body")), check("keep_tools", QObject::tr("Keep Tools"))};
        add("combine", s);
    }
    {
        FeatureSpec s{"replace_face", QObject::tr("Replace Face"), {}, {}};
        s.fields = {sel("faces", QObject::tr("Source Faces"), PickKind::Faces), sel("target", QObject::tr("Target Faces"), PickKind::Plane, false)};
        add("replace_face", s);
    }
    {
        FeatureSpec s{"split_face", QObject::tr("Split Face"), {}, {}};
        s.fields = {sel("faces", QObject::tr("Faces to Split"), PickKind::Faces), sel("tool", QObject::tr("Splitting Tool"), PickKind::Plane, false),
                    check("extend", QObject::tr("Extend Splitting Tool"), true)};
        add("split_face", s);
    }
    {
        FeatureSpec s{"split_body", QObject::tr("Split Body"), {}, {}};
        s.fields = {sel("bodies", QObject::tr("Body to Split"), PickKind::Bodies), sel("tool", QObject::tr("Splitting Tool"), PickKind::Plane, false),
                    check("extend", QObject::tr("Extend Splitting Tool"), true)};
        add("split_body", s);
    }
    {
        FeatureSpec s{"move", QObject::tr("Move/Copy"), {}, {}};
        s.fields = {sel("bodies", QObject::tr("Objects"), PickKind::Bodies),
                    choice("type", QObject::tr("Move Type"),
                           {{QObject::tr("Free Move"), "free"}, {QObject::tr("Translate"), "translate"},
                            {QObject::tr("Rotate"), "rotate"}, {QObject::tr("Point to Point"), "point_to_point"}}),
                    when(val("x", QObject::tr("X Distance"), "0 mm"), "type", {"free", "translate"}),
                    when(val("y", QObject::tr("Y Distance"), "0 mm"), "type", {"free", "translate"}),
                    when(val("z", QObject::tr("Z Distance"), "0 mm"), "type", {"free", "translate"}),
                    when(val("rx", QObject::tr("X Angle"), "0 deg", "deg"), "type", {"free"}),
                    when(val("ry", QObject::tr("Y Angle"), "0 deg", "deg"), "type", {"free"}),
                    when(val("rz", QObject::tr("Z Angle"), "0 deg", "deg"), "type", {"free"}),
                    when(sel("axis", QObject::tr("Axis"), PickKind::Axis, false), "type", {"rotate"}),
                    when(val("angle", QObject::tr("Angle"), "90 deg", "deg"), "type", {"rotate"}),
                    when(sel("from_point", QObject::tr("Origin Point"), PickKind::Point, false), "type", {"point_to_point"}),
                    when(sel("to_point", QObject::tr("Target Point"), PickKind::Point, false), "type", {"point_to_point"}),
                    check("copy", QObject::tr("Create Copy"))};
        s.arrow = "angle";   // (rotate: shown with its angle)
        s.dial = true;
        add("move_copy", s);
    }
    // ---- Construct
    auto construct = [&](const std::string& cmd, const std::string& type, const std::string& kind, const QString& title,
                         std::vector<FieldSpec> fields) {
        FeatureSpec s{type, title, std::move(fields), {}};
        s.build = [kind](const Values& v) {
            Json d = plain(v);
            d["type"] = kind;
            return d;
        };
        add(cmd, s);
    };
    construct("offset_plane", "plane", "offset", QObject::tr("Offset Plane"),
              {sel("base", QObject::tr("Plane"), PickKind::Plane, false), val("offset", QObject::tr("Distance"), "10 mm"),
               flipButton()});
    m["offset_plane"].arrow = "offset";
    construct("plane_at_angle", "plane", "angle", QObject::tr("Plane at Angle"),
              {sel("axis", QObject::tr("Line"), PickKind::Axis, false), val("angle", QObject::tr("Angle"), "45 deg", "deg")});
    m["plane_at_angle"].arrow = "angle";
    m["plane_at_angle"].dial = true;
    construct("tangent_plane", "plane", "tangent", QObject::tr("Tangent Plane"),
              {sel("face", QObject::tr("Face"), PickKind::Faces, false), val("angle", QObject::tr("Angle"), "0 deg", "deg"),
               sel("base", QObject::tr("Reference Plane"), PickKind::Plane, false, true)});
    construct("midplane", "plane", "midplane", QObject::tr("Midplane"),
              {sel("a", QObject::tr("Plane 1"), PickKind::Plane, false), sel("b", QObject::tr("Plane 2"), PickKind::Plane, false)});
    construct("plane_through_two_edges", "plane", "two_edges", QObject::tr("Plane Through Two Edges"),
              {sel("a", QObject::tr("Line 1"), PickKind::Axis, false), sel("b", QObject::tr("Line 2"), PickKind::Axis, false)});
    {
        FeatureSpec s{"plane", QObject::tr("Plane Through Three Points"),
                      {sel("_pts", QObject::tr("Points"), PickKind::Point)}, {}};
        s.build = [](const Values& v) { return Json{{"type", "three_points"}, {"points", get(v, "_pts")}}; };
        add("plane_through_three_points", s);
    }
    construct("plane_tangent_to_face_at_point", "plane", "tangent_at_point", QObject::tr("Plane Tangent to Face at Point"),
              {sel("face", QObject::tr("Face"), PickKind::Faces, false), sel("point", QObject::tr("Point"), PickKind::Point, false)});
    construct("plane_along_path", "plane", "along_path", QObject::tr("Plane Along Path"),
              {sel("path", QObject::tr("Path"), PickKind::Path, false), val("at", QObject::tr("Distance"), "0.5", "")});
    construct("axis_through_cylinder_cone_torus", "axis", "cylinder", QObject::tr("Axis Through Cylinder/Cone/Torus"),
              {sel("face", QObject::tr("Face"), PickKind::Faces, false)});
    construct("axis_perpendicular_at_point", "axis", "perpendicular_at_point", QObject::tr("Axis Perpendicular at Point"),
              {sel("face", QObject::tr("Face"), PickKind::Faces, false), sel("point", QObject::tr("Point"), PickKind::Point, false)});
    construct("axis_perpendicular_to_face_at_point", "axis", "perpendicular_at_point",
              QObject::tr("Axis Perpendicular to Face at Point"),
              {sel("face", QObject::tr("Face"), PickKind::Faces, false), sel("point", QObject::tr("Point"), PickKind::Point, false)});
    construct("axis_through_two_planes", "axis", "two_planes", QObject::tr("Axis Through Two Planes"),
              {sel("a", QObject::tr("Plane 1"), PickKind::Plane, false), sel("b", QObject::tr("Plane 2"), PickKind::Plane, false)});
    construct("axis_through_two_points", "axis", "two_points", QObject::tr("Axis Through Two Points"),
              {sel("a", QObject::tr("Point 1"), PickKind::Point, false), sel("b", QObject::tr("Point 2"), PickKind::Point, false)});
    construct("axis_through_edge", "axis", "edge", QObject::tr("Axis Through Edge"),
              {sel("edge", QObject::tr("Edge"), PickKind::Axis, false)});
    construct("point_at_vertex", "point", "vertex", QObject::tr("Point at Vertex"),
              {sel("point", QObject::tr("Vertex"), PickKind::Point, false)});
    construct("point_through_two_edges", "point", "two_edges", QObject::tr("Point Through Two Edges"),
              {sel("a", QObject::tr("Line 1"), PickKind::Axis, false), sel("b", QObject::tr("Line 2"), PickKind::Axis, false)});
    {
        FeatureSpec s{"point", QObject::tr("Point Through Three Planes"), {sel("_planes", QObject::tr("Planes"), PickKind::Plane)}, {}};
        s.build = [](const Values& v) { return Json{{"type", "three_planes"}, {"planes", get(v, "_planes")}}; };
        add("point_through_three_planes", s);
    }
    construct("point_at_center_of_circle_sphere_torus", "point", "center", QObject::tr("Point at Center of Circle/Sphere/Torus"),
              {sel("of", QObject::tr("Circle / Face"), PickKind::EdgesFaces, false)});
    construct("point_at_edge_and_plane", "point", "edge_plane", QObject::tr("Point at Edge and Plane"),
              {sel("edge", QObject::tr("Edge"), PickKind::Axis, false), sel("plane", QObject::tr("Plane"), PickKind::Plane, false)});
    construct("point_along_path", "point", "along_path", QObject::tr("Point Along Path"),
              {sel("path", QObject::tr("Path"), PickKind::Path, false), val("at", QObject::tr("Distance"), "0.5", "")});
    // SolidCraft's compact selection fields for every tool (the assembly's joints and the Mate keep SolidWorks' boxes).
    for (auto& [cmd, s] : m)
        if (s.type != "joint" && s.type != "joint_origin" && s.type != "rigid_group")
            s.compact = true;
    return m;
}

const std::map<std::string, FeatureSpec>& specs()
{
    static const std::map<std::string, FeatureSpec> s = buildSpecs();
    return s;
}

} // namespace

QString FeatureCommand::withUnit(const QString& text, const char* unit) const
{
    return units::input(text, unit, *m_doc->definition());
}

const FeatureSpec* featureSpec(const std::string& command)
{
    auto it = specs().find(command);
    if (it != specs().end()) return &it->second;
    if (command.rfind("surface_", 0) == 0) {
        it = specs().find(command.substr(8));
        if (it != specs().end()) return &it->second;
    }
    return nullptr;
}

void setPendingFeatureImage(std::string base64, int width, int height)
{
    pendingImage() = std::move(base64);
    pendingImageSize() = {width, height};
}

const FeatureSpec* featureSpecFor(const std::string& type, const Json& data)
{
    if(type=="enclosure"||type=="shape_tools")return featureSpec(data.value("kind",std::string()));
    if(type=="surface_advanced") {
        auto kind=data.value("kind",std::string());
        return featureSpec(kind=="boundary"?"boundary_surface":kind=="ruled"?"ruled_surface":kind=="flatten"?"surface_flatten":kind);
    }
    if (type == "curve") {
        const auto kind=data.value("kind", "equation");
        if (kind == "xyz")
            return featureSpec("curve_through_xyz");
        if (kind == "reference_points")
            return featureSpec("curve_through_points");
        if (kind == "composite")
            return featureSpec("composite_curve");
        return featureSpec(kind=="face" ? "face_curves" : kind=="equation" || kind=="intersection" ? kind+"_curve" : kind);
    }
    if (type == "primitive")
        return featureSpec(data.value("kind", std::string("box")));
    if (type == "surface") {
        const std::string k = data.value("kind", std::string("extrude"));
        return featureSpec(k == "patch" ? std::string("surface_patch") : "surface_" + k);
    }
    if (type == "pattern") {
        const std::string k = data.value("kind", "rectangular");
        if(k=="table"||k=="sketch"||k=="fill"||k=="variable")return featureSpec(k+"_pattern");
        return featureSpec(k == "circular" ? "circular_pattern" : k == "path" ? "pattern_on_path" : "rectangular_pattern");
    }
    if (type == "plane" || type == "axis" || type == "point") {
        const std::string k = data.value("type", type == "plane" ? "offset" : type == "axis" ? "edge" : "vertex");
        for (const auto& [cmd, s] : specs())
            if (s.type == type && s.build) {
                const Json d = s.build({});
                if (d.value("type", "") == k)
                    return &s;
            }
        return nullptr;
    }
    if (type == "joint")
        return featureSpec(data.contains("mate_kind") ? "mate" : data.value("as_built", false) ? "as_built_joint" : "joint");
    if (type == "offset_face")
        return featureSpec("offset_face");
    if (type == "move")
        return featureSpec("move_copy");
    for (const auto& [cmd, s] : specs())
        if (s.type == type)
            return &s;
    return nullptr;
}

std::string featureCommandFor(const std::string& type, const Json& data)
{
    const FeatureSpec* s = featureSpecFor(type, data);
    if (s)
        for (const auto& [cmd, spec] : specs())
            if (&spec == s)
                return cmd;
    return {};
}

// ---- The command -------------------------------------------------------------------------------

FeatureCommand::FeatureCommand(const FeatureSpec& spec, std::shared_ptr<cc::doc::Document> doc, cc::render::Viewport* viewport,
                               Host host, const std::string& editing)
    : m_spec(spec), m_doc(std::move(doc)), m_viewport(viewport), m_host(std::move(host)), m_editing(editing)
{
    m_filterBefore = m_viewport->selectionFilter();
    if (spec.type == "joint" || spec.type == "joint_origin")   // its triads keep their size on screen
        connect(m_viewport->view(), &cc::render::ViewWindow::cameraChanged, this, [this] { updateJointTriads(); });
    m_panel = new CommandPanel(m_viewport, spec.title);
    m_panel->setFixedWidth(310);   // (the solid dialogs' labels are longer than the sketch's)
    // Editing: "Edit Fillet" (SolidCraft's header; the icon still the command's).
    if (!editing.empty())
        if (auto* t = m_panel->findChild<QLabel*>(QStringLiteral("panelTitle")))
            t->setText(tr("Edit %1").arg(spec.title));
    const auto last = m_host.last();
    const bool haveBodies = last && last->finalState && !last->finalState->bodies.empty();
    m_fields.reserve(spec.fields.size());
    if (spec.type == "hole")
        setupPresets();   // (first, folded away: SolidCraft's Personal Presets)
    bool inSection = false;
    for (const FieldSpec& f : spec.fields) {
        Field fl;
        fl.spec = &f;
        if (f.advanced && !inSection) {
            m_panel->beginSection(tr("Advanced"), QString::fromStdString(spec.type + "/advanced"));
            inSection = true;
        }
        switch (f.kind) {
        case FieldSpec::Select:
            fl.select = m_panel->addSelection(f.label, spec.compact);
            if (f.pathGroups) {
                fl.group = new QComboBox;
                fl.group->setObjectName(QString::fromStdString("command:group_" + f.key));
                fl.group->setToolTip(tr("Connected segments join automatically. Choose a section or guide to add segments to it, or start a new one."));
                fl.groupRow = m_panel->addWidgets({fl.group});
                connect(fl.group, qOverload<int>(&QComboBox::currentIndexChanged), this, [this, key = f.key](int) {
                    if (auto* g = field(key)) {
                        g->groupTarget = g->group->currentData().toInt();
                        m_panel->setActive(g->select);
                        setFilter(g->spec->pick);
                    }
                });
            }
            fl.list = m_panel->addList();   // its picks, each with an x (a single one's too: SolidWorks' boxes)
            break;
        case FieldSpec::Value:
            fl.value = m_panel->addValue(f.label, f.text);
            if (spec.type == "fillet" && f.key == "radius2") {
                // Variable Radius: the mid radii under End Radius, [position][radius][x], and Add Mid Radius.
                for (int i = 0; i < 20; ++i) {
                    MidRow r;
                    auto* label = new QLabel(tr("Mid %1").arg(i + 1));
                    r.at = new QLineEdit;
                    r.at->setObjectName(QStringLiteral("command:mid_at_%1").arg(i));
                    r.at->setToolTip(tr("Where along the edge (0 to 1)"));
                    r.at->setFixedWidth(52);
                    r.radius = new QLineEdit;
                    r.radius->setObjectName(QStringLiteral("command:mid_radius_%1").arg(i));
                    r.radius->setToolTip(tr("The radius there"));
                    r.radius->setFixedWidth(80);
                    auto* x = new QToolButton;
                    x->setObjectName(QStringLiteral("command:mid_remove_%1").arg(i));
                    x->setText(QStringLiteral("×"));
                    x->setAutoRaise(true);
                    x->setToolTip(tr("Remove this mid radius"));
                    r.row = m_panel->addWidgets({label, r.at, r.radius, x});
                    r.row->hide();
                    for (QLineEdit* e : {r.at, r.radius}) {
                        connect(e, &QLineEdit::textChanged, this, [this] {
                            refresh();
                            schedulePreview();
                        });
                        connect(e, &QLineEdit::returnPressed, this, [this] { ok(); });
                    }
                    connect(x, &QToolButton::clicked, this, [this, i] { removeMidRadius(i); });
                    m_mids.push_back(r);
                }
                m_addMid = m_panel->addButtonRow(QString(), tr("Add Mid Radius"));
                m_addMid->setObjectName("command:add_mid_radius");
                connect(m_addMid, &QPushButton::clicked, this, [this] { addMidRadius(); });
            }
            break;
        case FieldSpec::Choice: {
            QStringList labels;
            for (const auto& [l, v] : f.choices)
                labels << l;
            if (f.buttons) {
                fl.choice = m_panel->addChoiceButtons(f.label, labels, f.columns);
                // Pressed by hand: chosen (before its change reaches the suggestion, which would put it back).
                if (!f.axisColours)
                    for (QToolButton* b : fl.choice->parentWidget()->findChildren<QToolButton*>())
                        connect(b, &QToolButton::pressed, this, [this] { m_kindTouched = true; });
                if (f.axisColours) {
                    // X / Y / Z in the triad's colours: the letter in it, pressed in, filled with it.
                    const auto& pal = theme::pal();
                    const auto& tk = theme::tokens();
                    for (const auto& [label, value] : f.choices) {
                        const QColor axis = value == "x" ? tk.axisX : value == "y" ? tk.axisY : tk.axisZ;
                        auto* b = fl.choice->parentWidget()->findChild<QToolButton*>(fl.choice->objectName() + ":" + QString::fromStdString(value));
                        if (!b)
                            continue;
                        const QColor ink = theme::ensureContrast(axis, pal.field, 3.0);
                        const QColor on = theme::contrast(pal.onAccent, axis) >= theme::contrast(pal.text, axis) ? pal.onAccent : pal.text;
                        b->setStyleSheet(QStringLiteral("QToolButton { padding: 3px 6px; border: 1px solid %2; border-radius: 4px; background: %3; color: %1; font-weight: 600; }"
                                                        "QToolButton:hover { border-color: %1; }"
                                                        "QToolButton:checked { background: %1; color: %4; border-color: %1; }")
                                             .arg(ink.name(), pal.fieldBorder.name(), pal.field.name(), on.name()));
                        b->setToolTip(QObject::tr("The %1 axis takes the pick's normal (key %2)").arg(label, label));
                    }
                }
            } else {
                fl.choice = m_panel->addChoice(f.label, labels);
                if (m_spec.toolPreview && f.key == "op") {
                    fl.choice->setIconSize(QSize(16, 16));
                    for (int i = 0; i < int(f.choices.size()); ++i)
                        fl.choice->setItemIcon(i, operationIcon(f.choices[size_t(i)].second));
                }
                if (f.key == "_align")
                    connect(fl.choice, &QComboBox::activated, this, [this] { m_alignTouched = true; });   // (by hand only)
            }
            for (int i = 0; i < int(f.choices.size()); ++i)
                if (!f.text.isEmpty() && f.choices[size_t(i)].second == f.text.toStdString())
                    fl.choice->setCurrentIndex(i);
            // Fusion's first extrude makes a body; once there are bodies, it joins.
            if (f.key == "op" && !haveBodies && m_spec.type != "standard_part")
                for (int i = 0; i < int(f.choices.size()); ++i)
                    if (f.choices[size_t(i)].second == "new")
                        fl.choice->setCurrentIndex(i);
            break;
        }
        case FieldSpec::Check:
            if (!f.text.isEmpty())
                fl.check = m_panel->addToggle(f.label, f.text, f.on);
            else
                fl.check = m_panel->addCheck(f.label, f.on);
            break;
        case FieldSpec::Table: {
            auto* table = new QTableWidget(0, int(f.tableHeaders.size()));
            fl.table = table;
            table->setObjectName(QString::fromStdString("command:" + f.key));
            QStringList headers;
            for (const auto& h : f.tableHeaders)
                headers << h;
            table->setHorizontalHeaderLabels(headers);
            table->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
            table->setMinimumHeight(150);
            table->setMaximumHeight(240);
            auto fill = [table](const Json& rows) {
                table->setRowCount(int(rows.size()));
                for (int r = 0; r < table->rowCount(); ++r)
                    for (int c = 0; c < table->columnCount(); ++c) {
                        const auto& value = rows[r][c];
                        table->setItem(r, c,
                                       new QTableWidgetItem(QString::fromStdString(
                                           value.is_string() ? value.get<std::string>() : value.dump())));
                    }
            };
            fill(f.tableDefault);
            fl.tableRow = m_panel->addWidgets({table});
            auto* addRow = new QPushButton(tr("Add row"));
            auto* removeRow = new QPushButton(tr("Remove"));
            auto* paste = new QPushButton(tr("Paste"));
            auto* load = new QPushButton(tr("Import"));
            const QString tableName = QString::fromStdString("command:" + f.key);
            addRow->setObjectName(tableName + "_add");
            removeRow->setObjectName(tableName + "_remove");
            paste->setObjectName(tableName + "_paste");
            load->setObjectName(tableName + "_import");
            table->setToolTip(
                f.label + tr(": double-click a cell to edit. Paste or import comma/tab-separated rows; no header."));
            fl.tableActions = m_panel->addWidgets({addRow, removeRow, paste, load});
            for (auto* button : {addRow, removeRow, paste, load}) {
                button->setAutoDefault(false);
                button->setMinimumWidth(0);
                button->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
                button->setStyleSheet("QPushButton { padding-left: 2px; padding-right: 2px; }");
            }
            connect(table, &QTableWidget::cellChanged, this, [this] {
                if (!m_loading) {
                    refresh();
                    schedulePreview();
                }
            });
            connect(addRow, &QPushButton::clicked, this, [this, table] {
                if (table->rowCount() >= 500) {
                    m_host.status(tr("A table is limited to 500 rows"));
                    return;
                }
                QSignalBlocker block(table);
                int r = table->rowCount();
                table->insertRow(r);
                for (int c = 0; c < table->columnCount(); ++c)
                    table->setItem(r, c, new QTableWidgetItem("0"));
                table->setCurrentCell(r, 0);
                refresh();
                schedulePreview();
            });
            connect(removeRow, &QPushButton::clicked, this, [this, table] {
                table->removeRow(table->currentRow());
                refresh();
                schedulePreview();
            });
            auto importText = [this, table](const QString& input) {
                const auto lines = input.trimmed().split(QRegularExpression("[\\r\\n]+"), Qt::SkipEmptyParts);
                if (lines.isEmpty() || lines.size() > 500) {
                    m_host.status(tr("Import between 1 and 500 rows"));
                    return;
                }
                QList<QStringList> rows;
                for (const auto& line : lines) {
                    const auto cells = line.split(QRegularExpression(
                        line.contains(',') || line.contains(';') || line.contains('\t') ? "[,;\\t]" : "\\s+"));
                    if (cells.size() != table->columnCount()) {
                        m_host.status(tr("Each row needs %1 columns, without a header").arg(table->columnCount()));
                        return;
                    }
                    rows.push_back(cells);
                }
                table->blockSignals(true);
                table->setRowCount(lines.size());
                for (int r = 0; r < lines.size(); ++r) {
                    for (int c = 0; c < table->columnCount(); ++c)
                        table->setItem(r, c, new QTableWidgetItem(rows[r][c].trimmed()));
                }
                table->blockSignals(false);
                refresh();
                schedulePreview();
            };
            connect(paste, &QPushButton::clicked, this,
                    [importText] { importText(QApplication::clipboard()->text()); });
            connect(load, &QPushButton::clicked, this, [this, importText] {
                auto name = QFileDialog::getOpenFileName(m_panel, tr("Import coordinate table"), {},
                                                         tr("Tables (*.csv *.tsv *.txt);;All files (*)"));
                if (name.isEmpty())
                    return;
                QFile file(name);
                if (file.open(QIODevice::ReadOnly))
                    importText(QString::fromUtf8(file.readAll()));
                else
                    m_host.status(tr("Could not read %1: %2").arg(name, file.errorString()));
            });
            break;
        }
        case FieldSpec::Count: fl.count = m_panel->addCount(f.label, f.count, f.lo, f.hi); break;
        }
        m_fields.push_back(std::move(fl));
    }
    if (m_spec.solidworksMate) {
        // SolidWorks' Mate: Flip (the alignment the other way), then Add Mate, which keeps the dialog open for the next mate
        // between the same parts; the Mates group lists them, and says how free the moving part still is.
        m_flip = m_panel->addButtonRow(tr("Flip"), tr("Flip Alignment"));
        m_flip->setObjectName("command:flip");
        m_flip->setToolTip(tr("The alignment the other way (F)"));
        connect(m_flip, &QPushButton::clicked, this, [this] {
            if (Field* a = field("_align"); a && a->choice) {
                m_alignTouched = true;
                a->choice->setCurrentIndex(a->choice->currentIndex() == 0 ? 1 : 0);
                refresh();
                schedulePreview();
            }
        });
        QPushButton* add = m_panel->addButtonRow(QString(), tr("Add Mate (and set up another)"));
        add->setObjectName("command:add_mate");
        add->setToolTip(tr("Keep this mate and pick the next two entities: one Mate feature holds them all"));
        connect(add, &QPushButton::clicked, this, [this] { addMate(); });
        m_panel->beginGroup(tr("Mates"));
        m_mateList = m_panel->addList();
        m_mateList->setObjectName("command:mates");
        m_mateDof = m_panel->addReadout();
        m_mateDof->setObjectName("command:mate_dof");
    }
    m_arrowKey = m_spec.arrow;
    if (m_spec.similar) {
        // SolidWorks-like: the edges like the picked ones, at once (Tab does it too).
        QPushButton* b = m_panel->addButtonRow(tr("Similar Edges"), tr("Select Similar"));
        m_similarButton = b;
        b->installEventFilter(this);   // (hovered: the edges it'd add, previewed)
        connect(b, &QPushButton::clicked, this, [this] {
            if (m_similarHover) {
                m_similarHover = false;   // what the hover showed: kept
                m_host.status(tr("Similar edges added"));
                return;
            }
            selectSimilar();
        });
    }
    m_panel->addButtons();
    for (QWidget* w : m_panel->findChildren<QWidget*>())
        if (w->focusPolicy() & Qt::TabFocus)
            w->installEventFilter(this);   // (Tab: the next selection)
    if (Field* op = field("op"); op && op->choice)
        connect(op->choice, &QComboBox::activated, this, [this] { m_opTouched = true; });   // by hand: kept
    if (Field* sz = field("size"); sz && sz->choice && m_spec.type == "thread")
        connect(sz->choice, &QComboBox::activated, this, [this] { m_sizeTouched = true; });   // by hand: no more automatic size
    // The way set by hand (Flip, Direction): new picks keep it (SolidCraft's Smart Extrude).
    if (Field* fl = field("flip"); fl && fl->check && m_spec.type == "extrude")
        connect(fl->check, &QAbstractButton::clicked, this, [this] { m_dirTouched = true; });
    if (Field* dr = field("direction"); dr && dr->choice && m_spec.type == "extrude")
        connect(dr->choice, &QComboBox::activated, this, [this] { m_dirTouched = true; });
    if (!m_arrowKey.empty()) {
        // Fusion's value box by the arrow: its value, typed or dragged.
        m_valueBox = new QLineEdit(m_viewport);
        m_valueBox->setAttribute(Qt::WA_NativeWindow);
        m_valueBox->setAttribute(Qt::WA_DontCreateNativeAncestors);
        m_valueBox->setObjectName("command:value_box");
        m_valueBox->setFixedWidth(96);
        m_valueBox->setAlignment(Qt::AlignCenter);
        m_valueBox->setStyleSheet(valueBoxStyle(theme::pal().accent));
        m_valueBox->hide();
        connect(m_valueBox, &QLineEdit::textChanged, this, [this](const QString& t) {
            if (t.trimmed().isEmpty()) {
                // Emptied: zero, selected (the arrow stays at the face; typing replaces it).
                if (Field* f = field(m_arrowKey); f && f->value)
                    f->value->setText(QStringLiteral("0.00"));
                QTimer::singleShot(0, this, [this] {
                    if (m_valueBox && m_valueBox->text().trimmed().isEmpty()) {
                        m_valueBox->setText(QStringLiteral("0.00"));
                        armValueBox();
                    }
                });
                return;
            }
            // Revolve at Full: an angle typed by its handle makes it an Angle (one side).
            if (m_spec.type == "revolve" && revolveFull() && t.trimmed() != QStringLiteral("360 deg") && (m_typing || m_valueBox->hasFocus()))
                if (Field* ef = field("extent"); ef && ef->choice)
                    for (int i = 0; i < int(ef->spec->choices.size()); ++i)
                        if (ef->spec->choices[size_t(i)].second == "angle")
                            ef->choice->setCurrentIndex(i);
            if (Field* f = field(m_arrowKey); f && f->value && f->value->text() != t)
                f->value->setText(t);
        });
        // Its selection drawn the same whether it has the focus or not (typing in the view goes
        // into it, so it's the target either way).
        QPalette pal = m_valueBox->palette();
        for (auto g : {QPalette::Active, QPalette::Inactive})
            pal.setColor(g, QPalette::Highlight, theme::pal().accent), pal.setColor(g, QPalette::HighlightedText, theme::pal().onAccent);
        m_valueBox->setPalette(pal);
        connect(m_valueBox, &QLineEdit::returnPressed, this, [this] { ok(); });
        m_valueBox->installEventFilter(this);   // (Escape cancels)
        // Fusion: a number typed goes into the value box, wherever the focus is in the window
        // (a dialog's button or list, the browser), not just in the view; text fields keep theirs.
        qApp->installEventFilter(new KeyRouter(this, [this](QObject* o, QKeyEvent* k) {
            if (auto* pane = MainWindow::paneForObject(m_viewport); pane && !pane->ownsInput(o, k)) return false;
            if (!m_valueBox || o == m_valueBox || o == m_valueBox2 || !o->isWidgetType() || !m_valueBox->isVisible())
                return false;
            auto* w = static_cast<QWidget*>(o);
            if (w->window() != m_viewport->window() || qobject_cast<QLineEdit*>(w) || qobject_cast<QAbstractSpinBox*>(w) ||
                qobject_cast<QAbstractItemView*>(w) || qobject_cast<QMenu*>(w) || qobject_cast<QTextEdit*>(w) ||
                qobject_cast<QPlainTextEdit*>(w) || (qobject_cast<QComboBox*>(w) && static_cast<QComboBox*>(w)->isEditable()))
                return false;
            if (k->modifiers() & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier))
                return false;
            static const QRegularExpression typed(QStringLiteral("^[0-9.,+*/()-]$"));
            if (k->key() != Qt::Key_Backspace && !typed.match(k->text()).hasMatch())
                return false;
            return keyPress(k);
        }));
        connect(m_viewport->view(), &cc::render::ViewWindow::cameraChanged, this, [this] { updateArrow(); });
        // Side 2's (Two Sides), by its arrow.
        m_valueBox2 = new QLineEdit(m_viewport);
        m_valueBox2->setAttribute(Qt::WA_NativeWindow);
        m_valueBox2->setAttribute(Qt::WA_DontCreateNativeAncestors);
        m_valueBox2->setObjectName("command:value_box_2");
        m_valueBox2->setFixedWidth(96);
        m_valueBox2->setAlignment(Qt::AlignCenter);
        m_valueBox2->setStyleSheet(m_valueBox->styleSheet());
        m_valueBox2->hide();
        connect(m_valueBox2, &QLineEdit::textChanged, this, [this](const QString& t) {
            if (Field* f = field(m_spec.arrow2); f && f->value && f->value->text() != t && !t.trimmed().isEmpty())
                f->value->setText(t);
        });
        connect(m_valueBox2, &QLineEdit::returnPressed, this, [this] { ok(); });
        m_valueBox2->installEventFilter(this);
        if (m_spec.type == "hole")
            for (int k = 0; k < 2; ++k) {
                // A reference edge's distance, by its dimension line (SolidCraft's).
                auto* box = new QLineEdit(m_viewport);
                box->setAttribute(Qt::WA_NativeWindow);
                box->setAttribute(Qt::WA_DontCreateNativeAncestors);
                box->setObjectName(QStringLiteral("command:ref_box_%1").arg(k + 1));
                box->setFixedWidth(96);
                box->setAlignment(Qt::AlignCenter);
                box->setStyleSheet(m_valueBox->styleSheet());
                box->hide();
                connect(box, &QLineEdit::textChanged, this, [this, k](const QString& t) {
                    if (Field* f = field("_dist" + std::to_string(k + 1)); f && f->value && !t.trimmed().isEmpty() && f->value->text() != t)
                        f->value->setText(t);
                });
                connect(box, &QLineEdit::returnPressed, this, [this] { ok(); });
                box->installEventFilter(this);
                m_refBox[k] = box;
            }
    }
    // Sample non-stretchable geometry at most once per interval. Do not
    // restart this timer on every move: a long drag must still show progress.
    m_dragPreviewTimer = new QTimer(this);
    m_dragPreviewTimer->setSingleShot(true);
    connect(m_dragPreviewTimer, &QTimer::timeout, this, [this] {
        if (m_dragging)
            requestAsyncPreview();
    });
    m_previewTimer = new QTimer(this);
    m_previewTimer->setSingleShot(true);
    m_previewTimer->setInterval(60);   // (a pause in the typing; the preview itself is built in the background)
    connect(m_previewTimer, &QTimer::timeout, this, [this] { runPreview(); });
    m_panel->setObjectName("command:panel");
    m_problem = m_panel->addReadout();
    m_problem->setObjectName("command:problem");
    m_problem->setWordWrap(true);
    // What a field is for, when a click after choosing it isn't one it takes (SolidCraft's note under the form).
    m_note = m_panel->addNote(QString());
    m_note->setObjectName("command:note");
    m_note->hide();
    connect(m_panel, &CommandPanel::cleared, this, [this](int which) {
        for (Field& f : m_fields)
            if (f.select == which) {
                f.picks.clear();
                f.stored = Json();
                f.repicked = true;
                f.groupTarget = -1;
                if (f.spec->key == "profiles")
                    m_defaultTaken = false;
            }
        refresh();
        schedulePreview();
    });
    connect(m_panel, &CommandPanel::accepted, this, [this] { ok(); });
    connect(m_panel, &CommandPanel::cancelled, this, [this] { cancel(); });
    connect(m_panel, &CommandPanel::changed, this, [this] {
        refresh();
        schedulePreview();
    });
    if (m_spec.type == "hole") {
        auto* depth = field("depth")->value;
        depth->installEventFilter(this);
        depth->setToolTip(tr("Type a distance or click here and pick a face, plane or vertex."));
        connect(field("extent")->choice, &QComboBox::currentIndexChanged, this, [this](int) {
            if (!m_loading && get(values(), "extent") == "to") {
                Field* target = field("to");
                m_panel->setActive(target->select);
                setFilter(target->spec->pick);
            }
        });
    }
    connect(m_panel, &CommandPanel::activated, this, [this](int) {
        m_awaiting = true;   // (a field chosen: a click it doesn't take says what it's for)
        showNote({});
        if (Field* f = activeSelect()) {
            // Profiles clicked into: off-plane picks are more profiles until another field is (SolidCraft's).
            m_profilesChosen = f->spec->key == "profiles";
            setFilter(f->spec->pick);
        }
    });
    // F: its flip, wherever the focus is (the value box too, while its value is only shown selected), but in a field typed in.
    // The operation's keys in any dialog with one (C cut, J join, I intersect, B new body, N new component or else new body), and
    // Extrude's own: Up / Down the Extent Type, S Symmetric, O One / Two Sides, H half / whole.
    m_panel->setPanelKeys([this](int key, bool apply) { return key == Qt::Key_F ? flipKey(apply) : dialogKey(key, apply); },
                          [this](QWidget* w) {
        return m_valueBox && w == m_valueBox && !m_typing && m_valueBox->selectedText() == m_valueBox->text();
    });
    // A joint's X / Y / Z with Ctrl held while it's locked onto a face's snap points: the Normal Axis of the place that click
    // will make, seen on the lit point's triad before it (and not Ctrl+Z's undo meanwhile).
    m_panel->setCtrlPanelKeys([this](int key, bool apply) { return m_snapLock && normalKey(key, apply); });
    // Tab: the next pick field (Mirror: Objects to Mirror Plane; a pattern's to its Axis, Direction, Path), wherever the focus
    // is; with only one (a fillet's edges): Select Similar.
    m_panel->setTabKey([this](bool back) {
        if (nextSelection(back))
            return true;
        if (!m_spec.similar)
            return false;
        selectSimilar();
        return true;
    });
    if (!m_editing.empty()) {
        m_loading = true;   // (its fields being filled: no automatic operation meanwhile)
        loadEditing();
        m_loading = false;
        // An advanced option it uses: its section open (else it's set where it can't be seen).
        for (const Field& f : m_fields) {
            if (!f.spec->advanced)
                continue;
            const bool used = (f.select >= 0 && (!f.picks.empty() || !f.stored.is_null())) ||
                              (f.choice && f.choice->currentIndex() > 0) || (f.check && f.check->isChecked() != f.spec->on) ||
                              (f.value && f.value->text() != f.spec->text);
            if (used && (!f.spec->shown || f.spec->shown(values())))
                m_panel->setSectionOpen(true);
        }
    } else {
        takePreselection();
        // A hole with sketch points selected first, or started from a sketch: at sketch points.
        for (Field& f : m_fields)
            if (f.spec->key == "_points" && (!f.picks.empty() || !m_host.fromSketch.empty()))
                for (Field& c : m_fields)
                    if (c.choice && c.spec->key == "_placement")
                        for (int i = 0; i < int(c.spec->choices.size()); ++i)
                            if (c.spec->choices[size_t(i)].second == "sketch")
                                c.choice->setCurrentIndex(i);
    }
    // SolidWorks: a new feature starts at the value last used (an extrude's depth, a fillet's
    // radius, ...; the first time: the dialog's own).
    if (!m_arrowKey.empty() && m_editing.empty())
        if (Field* f = field(m_arrowKey); f && f->value) {
            const QString key = m_spec.type == "extrude" ? QStringLiteral("extrude/lastDistance")
                                                        : QString::fromStdString(m_spec.type + "/last_" + m_arrowKey);
            const QString lastValue = QSettings().value(key).toString();
            if (!lastValue.isEmpty())
                f->value->setText(lastValue);
        }
    // The first shown selection still empty takes the clicks; all filled (a sketch's profiles
    // taken), the first shown one: a click on a pick of it takes it out again.
    {
        const Values v = values();
        Field* first = nullptr;
        Field* empty = nullptr;
        for (Field& f : m_fields) {
            if (f.select < 0 || (f.spec->shown && !f.spec->shown(v)))
                continue;
            if (!first)
                first = &f;
            if (!empty && !f.spec->optional && f.picks.empty() && f.stored.is_null())
                empty = &f;
        }
        if (Field* f = empty ? empty : first)
            m_panel->setActive(f->select);
    }
    if (Field* f = activeSelect())
        setFilter(f->spec->pick);
    else   // no field taking picks: nothing is hovered as if a click would take it
        m_viewport->view()->setPickContext([](cc::render::PickHit&) { return false; });
    m_viewport->view()->setInputHandler(this);
    refresh();
    m_panel->show();
    m_panel->reposition();
    // From a sketch looked at square on, the extrusion would come straight at the eye (its arrow
    // a dot): the view turns to show it in depth (SolidWorks' trimetric on Extrude).
    // And framed on the profiles and as far as they'll go, however small the sketch was in the view: what's made is seen
    // without setting the camera by hand.
    if (m_spec.type == "extrude" && m_editing.empty() && (!m_host.fromSketch.empty() || m_profilesPreselected)) {
        QVector3D b, dir;
        if (arrowFrame(b, dir)) {
            const cc::render::Camera& cam = m_viewport->camera();
            cc::render::Camera goal = cam;
            if (std::abs(QVector3D::dotProduct(dir.normalized(), cam.forward())) > 0.85f)
                goal.setStandardView(cam.yaw() - 35.f, cam.pitch() > 45.f ? cam.pitch() - 30.f : cam.pitch() + 25.f);
            const TopoDS_Shape faces = profileFaces();
            Bnd_Box box;
            if (!faces.IsNull())
                BRepBndLib::Add(faces, box);
            if (!box.IsVoid()) {
                double x0, y0, z0, x1, y1, z1;
                box.Get(x0, y0, z0, x1, y1, z1);
                const QVector3D shift = dir.normalized() * float(distanceValue().value_or(10.0));
                QVector3D lo{float(x0), float(y0), float(z0)}, hi{float(x1), float(y1), float(z1)};
                for (const QVector3D& c : {lo + shift, hi + shift}) {
                    lo = QVector3D(std::min(lo.x(), c.x()), std::min(lo.y(), c.y()), std::min(lo.z(), c.z()));
                    hi = QVector3D(std::max(hi.x(), c.x()), std::max(hi.y(), c.y()), std::max(hi.z(), c.z()));
                }
                goal.fit(lo, hi);
                // (Not closer than it was when the sketch already filled the view: only a small one is brought up.)
                if (goal.distance() > cam.distance() && std::abs(QVector3D::dotProduct(dir.normalized(), cam.forward())) <= 0.85f)
                    goal = cam;
            }
            m_viewport->flyTo(goal);
        }
    }
    schedulePreview();
    // Ready to type, as a dimension's value box: the distance, selected.
    QTimer::singleShot(0, this, [this] {
        if (m_valueBox && m_valueBox->isVisible() && !m_typing) {
            m_valueBox->setFocus();
            armValueBox();
        }
    });
    QString editingName = spec.title;   // by its name on the timeline ("Editing Box")
    if (!m_editing.empty())
        if (const auto def = m_doc->definition())
            if (const auto fd = def->feature(m_editing))
                editingName = QString::fromStdString(fd->name);
    m_host.status(m_editing.empty() ? tr("%1: pick in the view, set the values, OK").arg(spec.title)
                                    : tr("Editing %1").arg(editingName));
}

FeatureCommand::~FeatureCommand()
{
    if (m_viewport->view()->inputHandler() == this)
        m_viewport->view()->setInputHandler(nullptr);
    m_viewport->selectionFilter() = m_filterBefore;
    m_viewport->view()->setReferenceFilter({});
    m_viewport->view()->setPickContext({});
    if (m_host.showOrigin)
        m_host.showOrigin(0);
    if (!m_spec.arrow.empty() || m_spec.type == "joint" || m_spec.type == "joint_origin" || m_spec.toolPreview)
        m_viewport->view()->setOverlay({});
    for (QLineEdit* box : {m_valueBox, m_valueBox2, m_refBox[0], m_refBox[1]})
        if (box) {
            box->hide();
            box->setParent(nullptr);
            box->deleteLater();
        }
    if (m_panel) {
        m_panel->hide();
        m_panel->setParent(nullptr);   // gone at once from the window (its fields' names too)
        m_panel->deleteLater();
    }
}

void FeatureCommand::setFilter(PickKind kind)
{
    // Only what the field takes is hovered and picked on the model (the rest is reference).
    auto& f = m_viewport->selectionFilter();
    f = cc::render::SelectionFilter{};
    f.bodies = kind == PickKind::Bodies;
    f.faces = kind == PickKind::Direction || kind == PickKind::Features || kind == PickKind::JointOrigin || kind == PickKind::Faces || kind == PickKind::EdgesFaces || kind == PickKind::Plane || kind == PickKind::Target ||
              (kind == PickKind::Profiles && (m_spec.type == "extrude" || m_spec.type == "loft"));
    f.edges = kind == PickKind::JointOrigin || kind == PickKind::Edges || kind == PickKind::EdgesProfiles || kind == PickKind::EdgesFaces ||
              kind == PickKind::Direction || kind == PickKind::Axis || kind == PickKind::Path || kind == PickKind::Point;   // (a point's: a round edge's centre)
    f.vertices = kind == PickKind::Point || kind == PickKind::Target || kind == PickKind::JointOrigin;
    m_viewport->view()->setReferenceFilter([this, kind](const std::string& id) { return fromReference(kind, id).has_value(); });
    // The one rule for hover and click: what the active field takes of what's under the mouse, shown as it would be
    // taken (a face as its body, a profile on a face rather than the face, ...).
    // Press Pull with nothing picked: an edge too (a click there goes on to Fillet). A hole's face: a round edge too (its centre).
    if (m_spec.pressPull && kind == PickKind::Profiles)
        f.edges = true;
    if (const Field* a = activeSelect(); a && a->spec->key == "_facepts")
        f.edges = true;
    m_viewport->view()->setPickContext([this, kind](cc::render::PickHit& h) {
        const Field* a = activeSelect();
        const auto p = pickFromHit(kind, h, a ? a->spec : nullptr);
        if (!p) {
            return m_spec.pressPull && kind == PickKind::Profiles && a && (a->picks.empty() || m_defaultTaken) &&
                   h.model() && h.kind == cc::render::HitKind::Edge;
        }
        if (p->item) {
            h.item = *p->item;
        } else if (!p->ref.empty() && p->ref != h.ref) {
            h.ref = p->ref;   // (shown as the reference it is: a profile found under a face, a text's letter)
            h.kind = cc::render::HitKind::Profile;
        }
        return true;
    });
    if (m_host.showOrigin)
        m_host.showOrigin(kind == PickKind::Plane ? 1 : kind == PickKind::Target ? 1 | 4 : kind == PickKind::Axis ? 2
                          : kind == PickKind::Point ? 4 : kind == PickKind::JointOrigin && m_spec.type == "joint" ? 2 | 4 : 0);
    // (A joint's or mate's place: the origin's point and axes come up; its planes would stand across the model, in front of
    // the faces meant, a hole's wall, so they're picked when shown in the browser.)
}

FeatureCommand::Field* FeatureCommand::activeSelect()
{
    const int a = m_panel->active();
    for (Field& f : m_fields)
        if (f.select >= 0 && f.select == a)
            return &f;
    return nullptr;
}

std::map<std::string, Json> FeatureCommand::values() const
{
    Values v;
    // Choices and checks first (what's shown depends on them), then the rest.
    for (const Field& f : m_fields) {
        if (f.choice)
            v[f.spec->key] = f.spec->choices[size_t(std::max(0, f.choice->currentIndex()))].second;
        else if (f.check)
            v[f.spec->key] = f.check->isChecked();
        else if (f.count)
            v[f.spec->key] = f.count->value();
    }
    for (const Field& f : m_fields) {
        if (f.spec->shown && !f.spec->shown(v))
            continue;
        if (f.table) {
            Json rows = Json::array();
            for (int r = 0; r < f.table->rowCount(); ++r) {
                Json row = Json::array();
                for (int c = 0; c < f.table->columnCount(); ++c) {
                    auto* item = f.table->item(r, c);
                    const QString value = item ? item->text().trimmed() : QString("0");
                    const std::string unit = c < int(f.spec->tableUnits.size()) ? f.spec->tableUnits[c] : "";
                    row.push_back(withUnit(value, unit.c_str()).toStdString());
                }
                rows.push_back(row);
            }
            v[f.spec->key] = rows;
        } else if (f.value) {
            const QString t = f.value->text().trimmed();
            // A measured value (a hole's reference distance) shown rounded: the exact one goes, until it's edited.
            const QString exact = f.value->property("exact").toString();
            if (!t.isEmpty() && !exact.isEmpty() && f.value->property("exactShown").toString() == t)
                v[f.spec->key] = exact.toStdString();
            else if (!t.isEmpty())
                v[f.spec->key] = (f.spec->rawText ? t : withUnit(t, f.spec->unit)).toStdString();
        } else if (f.select >= 0) {
            if (!f.repicked && !f.stored.is_null()) {
                v[f.spec->key] = f.stored;
            } else if (f.spec->multi) {
                Json a = Json::array();
                for (const Pick& p : f.picks)
                    a.push_back(p.value);
                v[f.spec->key] = a;
            } else if (!f.picks.empty()) {
                v[f.spec->key] = f.picks.front().value;
            }
        }
    }
    // Hidden choices / checks / counts go too (their shown rule).
    for (const Field& f : m_fields)
        if ((f.choice || f.check || f.count) && f.spec->shown && !f.spec->shown(v))
            v.erase(f.spec->key);
    return v;
}

Json FeatureCommand::data() const
{
    const Values v = values();
    Json d = m_spec.build ? m_spec.build(v) : plain(v);
    // Edits patch the old feature. Remove the inactive depth input so its reference or
    // parameter can't keep driving a hole after switching extents.
    if (m_spec.type == "hole" && !m_editing.empty()) {
        if (get(v, "extent") != "to")
            d["to"] = nullptr;
        if (get(v, "extent") != "distance")
            d["depth"] = nullptr;
    }
    if (m_spec.type == "mirror" && d.is_object()) {
        if (d.contains("plane2") && (d["plane2"].is_null() || (d["plane2"].is_array() && d["plane2"].empty())))
            d.erase("plane2");
        // Join when the mirrored copy touches the body, unless the operation was chosen by hand (the core decides).
        if (!m_opTouched && d.value("type", std::string("bodies")) == "bodies" && (m_editing.empty() || m_mirrorAuto))
            d["op"] = "auto";
    }
    if (m_spec.type == "fillet" && d.is_object()) {
        // Variable: the mid radii, along the edge in order.
        d.erase("points");
        if (variableFillet()) {
            std::vector<std::pair<double, std::string>> pts;
            for (int i = 0; i < m_midCount && size_t(i) < m_mids.size(); ++i) {
                const auto at = midAt(i);
                const QString r = m_mids[size_t(i)].radius->text().trimmed();
                if (at && !r.isEmpty())
                    pts.push_back({*at, withUnit(r, "mm").toStdString()});
            }
            std::stable_sort(pts.begin(), pts.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
            Json a = Json::array();
            for (const auto& [at, r] : pts)
                a.push_back({{"at", at}, {"radius", r}});
            if (!a.empty())
                d["points"] = a;
        }
    }
    if (m_spec.solidworksMate && !m_mates.empty()) {
        // One feature: the first mate its own data, the others in "more" (editing: the one in the fields stays first).
        std::vector<Json> all;
        for (const MateRow& m : m_mates)
            all.push_back(m.data);
        if (currentMateComplete(v))
            all.push_back(d);
        Json first = all.front();
        first.erase("more");
        Json more = Json::array();
        for (size_t i = 1; i < all.size(); ++i) {
            Json m = all[i];
            m.erase("more");
            more.push_back(std::move(m));
        }
        if (!more.empty())
            first["more"] = std::move(more);
        d = std::move(first);
    }
    // A joint made here meets face to face (Fusion's: a part's underside picked onto a top sits on
    // it). One made before that, edited, keeps how it was placed.
    if (m_spec.type == "joint" && !m_spec.solidworksMate && d.is_object() && !d.value("as_built", false)) {
        bool keepOld = false;
        if (!m_editing.empty())
            if (const auto def = m_doc->definition())
                if (const auto fd = def->feature(m_editing))
                    keepOld = !fd->data.contains("mate");
        if (!keepOld)
            d["mate"] = true;
    }
    if (!m_spec.newFlags.empty() && d.is_object()) {
        cc::doc::FeaturePtr old;
        if (!m_editing.empty())
            if (const auto def = m_doc->definition())
                old = def->feature(m_editing);
        for (const std::string& flag : m_spec.newFlags) {
            if (!old)
                d[flag] = true;
            else if (old->data.contains(flag))
                d[flag] = old->data[flag];
            else
                d.erase(flag);
        }
    }
    return d;
}

void FeatureCommand::refresh()
{
    m_dragFrame.reset();
    smartAfterPicks();   // (a new first profile: the way it goes, from the side it was picked from)
    const Values v = values();
    std::vector<cc::render::SelectionItem> items;
    std::vector<std::string> refs;
    for (Field& f : m_fields) {
        const bool shown = !f.spec->shown || f.spec->shown(v);
        if (f.select >= 0) {
            m_panel->setFieldVisible(f.select, shown);
            const size_t n = f.repicked || f.stored.is_null() || !f.picks.empty() ? f.picks.size()
                                                                                  : (f.stored.is_array() ? f.stored.size() : 1);
            QString text = n == 0 ? tr("Select") : tr("%n selected", nullptr, int(n));
            if (m_spec.compact && !f.spec->multi && n == 1)   // (a single pick's chip: its name)
                text = pickName(f.picks.empty() ? Pick{f.stored.is_array() ? f.stored[0] : f.stored} : f.picks.front());
            m_panel->setSelection(f.select, text, n > 0);
            if (shown)
                for (const Pick& p : f.picks) {
                    highlightPick(p, items, refs);
                }
            if (shown && f.spec->pathGroups && f.picks.empty() && !f.repicked && !f.stored.is_null())
                highlightPick(Pick{f.stored}, items, refs);
        } else if (f.table) {
            m_panel->showRow(f.tableRow, shown);
            m_panel->showRow(f.tableActions, shown);
        } else {
            QWidget* w = f.value ? static_cast<QWidget*>(f.value) : f.choice ? static_cast<QWidget*>(f.choice)
                                                                   : f.check  ? static_cast<QWidget*>(f.check)
                                                                              : static_cast<QWidget*>(f.count);
            m_panel->setRowVisible(w, shown);
        }
    }
    // A selection begun that needs more (a loft's second profile): says so.
    for (const Field& f : m_fields)
        if (f.select >= 0 && f.spec->minPicks > 1 && !f.picks.empty() && int(f.picks.size()) < f.spec->minPicks &&
            (!f.spec->shown || f.spec->shown(v)))
            m_host.status(tr("Pick another: %1 takes %2 or more").arg(f.spec->label).arg(f.spec->minPicks));
    // The selection taking clicks hidden by a choice (Pattern Type Faces to Bodies): the one
    // shown in its place takes them (the first shown still empty, else the first shown); before,
    // clicks went on to the hidden one and a body clicked was refused.
    if (Field* a = activeSelect(); a && a->spec->shown && !a->spec->shown(v)) {
        Field* first = nullptr;
        Field* empty = nullptr;
        for (Field& f : m_fields) {
            if (f.select < 0 || (f.spec->shown && !f.spec->shown(v)))
                continue;
            if (!first)
                first = &f;
            if (!empty && !f.spec->optional && f.picks.empty() && f.stored.is_null())
                empty = &f;
        }
        if (Field* f = empty ? empty : first) {
            m_panel->setActive(f->select);
            setFilter(f->spec->pick);
        }
    }
    // A joint's place turned to Between Two Faces or Two Edge Intersection: its faces / edges take the clicks next.
    for (const char* k : {"_b", "_a", "_at"}) {
        const PlaceKeys pk = placeKeys(k);
        if (!field(pk.mode))
            continue;
        const std::string mode = textOf(v, pk.mode);
        std::string& was = m_placeModes[pk.mode];
        if (!was.empty() && mode != was && (mode == "between" || mode == "edges"))
            if (Field* f = field(mode == "between" ? pk.planes : pk.edges); f && f->select >= 0 && int(f->picks.size()) < 2) {
                m_panel->setActive(f->select);
                setFilter(f->spec->pick);
            }
        was = mode;
    }
    auto& scene = m_viewport->scene();
    scene.selection = items;
    m_viewport->view()->setReferenceSelection(refs);
    m_viewport->sceneChanged();
    updateArrow();
    updateJointTriads();
    suggestMate();
    updateLists();
    updateMates();
    updateFlipTip();
    if (m_spec.type == "hole")
        updatePresets();
    if (m_spec.type == "fillet") {
        updateMidRows();
        if (!m_splineSeeded && splineFillet())
            seedSplineControls();
    }
}

std::string FeatureCommand::pickGeometry(const Json& pick) const
{
    const auto last = m_host.last();
    if (!pick.is_object() || !last || !last->finalState)
        return "other";
    if (pick.contains("geometry")) {
        const Json& g = pick["geometry"];
        if (g.is_string()) {
            const std::string s = g.get<std::string>();
            if (s == "XY" || s == "XZ" || s == "YZ")
                return "plane";
            if (s == "X" || s == "Y" || s == "Z")
                return "line";
            if (s == "O")
                return "point";
            if (const auto fd = last->definition->feature(s))
                return fd->type == "plane" ? "plane" : fd->type == "axis" ? "line" : fd->type == "point" ? "point" : "other";
        }
        if (g.is_object() && g.contains("point"))
            return "point";
        if (g.is_object() && g.contains("curve"))
            return "line";
        return "other";
    }
    if (!pick.contains("body") || !pick["body"].is_string() || !pick.contains("topo"))
        return "other";
    std::string body = pick["body"].get<std::string>();
    body = body.substr(0, body.find('@'));
    const cc::doc::Body* b = last->finalState->body(body);
    if (!b)
        return "other";
    const auto t = b->topology();
    const int i = pick["topo"].get<int>();
    const std::string kind = pick.value("kind", std::string());
    try {
        if (kind == "face" && i >= 0 && i < t->faces.Extent()) {
            BRepAdaptor_Surface s(TopoDS::Face(t->faces(i + 1)));
            switch (s.GetType()) {
            case GeomAbs_Plane: return "plane";
            case GeomAbs_Cylinder:
            case GeomAbs_Cone: return "cylinder";
            case GeomAbs_Sphere: return "sphere";
            default: return "other";
            }
        }
        if (kind == "edge" && i >= 0 && i < t->edges.Extent()) {
            BRepAdaptor_Curve c(TopoDS::Edge(t->edges(i + 1)));
            return c.GetType() == GeomAbs_Line ? "line" : c.GetType() == GeomAbs_Circle ? "circle" : "other";
        }
        if (kind == "vertex")
            return "point";
    } catch (const Standard_Failure&) {
    }
    return "other";
}

bool FeatureCommand::currentMateComplete(const Values& v) const
{
    const auto it = v.find("_entities");
    return it != v.end() && it->second.is_array() && it->second.size() >= 2;
}

QString FeatureCommand::mateLabel(const Json& d) const
{
    QString kind = QString::fromStdString(d.value("mate_kind", std::string("coincident")));
    if (!kind.isEmpty())
        kind[0] = kind[0].toUpper();
    QStringList names;
    for (const char* side : {"b", "a"})
        if (d.contains(side) && d[side].is_object() && d[side].contains("origin")) {
            const Json& o = d[side]["origin"];
            Pick p;
            p.value = o.contains("ref") ? o["ref"] : o;
            names << pickName(p);
        }
    return names.isEmpty() ? kind : kind + QStringLiteral(": ") + names.join(QStringLiteral(", "));
}

bool FeatureCommand::addMate(bool drop)
{
    // SolidWorks' green check with the PropertyManager pinned: this mate kept, the entities cleared for the next.
    const Values v = values();
    auto clearPicks = [this] {
        if (Field* e = field("_entities")) {
            e->picks.clear();
            e->stored = Json();
            e->repicked = true;
            m_panel->setActive(e->select);
            setFilter(e->spec->pick);
        }
        m_kindTouched = false;
        m_alignTouched = false;
    };
    if (!currentMateComplete(v)) {
        m_host.status(tr("Pick the two entities to mate first"));
        if (Field* e = field("_entities")) {
            m_panel->setActive(e->select);
            setFilter(e->spec->pick);
        }
        return false;
    }
    // What it comes to with the others, worked out now: one that over-constrains isn't added (it'd only be refused at OK).
    QPointer<FeatureCommand> self(this);
    m_previewTimer->stop();
    requestAsyncPreview();
    waitForPreview();
    if (!self)
        return false;
    if (!m_previewProblem.isEmpty()) {
        m_host.status(tr("That mate isn't added: %1").arg(m_previewProblem));
        if (drop) {
            clearPicks();
            refresh();
            schedulePreview();
        }
        return false;
    }
    const Json d = m_spec.build(v);
    m_mates.push_back({d, mateLabel(d)});
    if (Field* e = field("_entities")) {
        e->picks.clear();
        e->stored = Json();
        e->repicked = true;
        m_panel->setActive(e->select);
        setFilter(e->spec->pick);
    }
    m_kindTouched = false;   // (the next pair gets its own suggestion)
    m_alignTouched = false;
    refresh();
    schedulePreview();
    m_host.status(tr("%1 added: pick the next two entities, or OK").arg(m_mates.back().label));
    return true;
}

void FeatureCommand::takeBackMate(size_t i)
{
    // A listed mate back in the fields (its picks, its type, alignment, value), out of the list: changed, it's added again
    // (Add Mate, a next pick, or OK).
    if (i >= m_mates.size() || !m_spec.load)
        return;
    const Values v = values();
    if (currentMateComplete(v) && !addMate(false))
        return;   // (what's set up now goes in first; one that can't stays, said)
    const Json d = m_mates[i].data;
    m_mates.erase(m_mates.begin() + long(i));
    const Json f = m_spec.load(d);
    if (Field* e = field("_entities")) {
        e->picks.clear();
        e->stored = f.value("_entities", Json());
        e->repicked = false;
    }
    if (Field* k = field("kind"); k && k->choice)
        for (int c = 0; c < int(k->spec->choices.size()); ++c)
            if (k->spec->choices[size_t(c)].second == f.value("kind", std::string()))
                k->choice->setCurrentIndex(c);
    if (Field* a = field("_align"); a && a->choice)
        a->choice->setCurrentIndex(f.value("_align", std::string()) == "aligned" ? 1 : 0);
    for (const char* key : {"_distance", "_angle"})
        if (Field* x = field(key); x && x->value && f.contains(key) && f[key].is_string())
            x->value->setText(QString::fromStdString(f[key].get<std::string>()));
    m_kindTouched = true;   // (as it was made)
    m_alignTouched = true;
    refresh();
    schedulePreview();
    m_host.status(tr("%1: change it, then Add Mate (or pick on, or OK)").arg(QString::fromStdString(d.value("mate_kind", std::string("mate")))));
}

void FeatureCommand::updateMates()
{
    if (!m_mateList)
        return;
    if (m_flip)
        if (Field* a = field("_align"))
            m_panel->setRowVisible(m_flip, !a->spec->shown || a->spec->shown(values()));
    std::string sig;
    for (const MateRow& m : m_mates)
        sig += m.data.dump();
    if (sig == m_matesListed && !(m_mates.empty() && m_matesListed.empty() && m_mateList->isVisible()))
        return;
    m_matesListed = sig;
    for (QObject* o : m_mateList->children())
        if (auto* w = qobject_cast<QWidget*>(o)) {
            w->hide();
            w->deleteLater();   // (an x being clicked is one of them)
        }
    for (size_t i = 0; i < m_mates.size(); ++i) {
        QToolButton* x = CommandPanel::addItemRow(m_mateList, m_mates[i].label, QStringLiteral("command:remove_mate_%1").arg(i));
        x->setToolTip(tr("Delete this mate"));
        if (auto* name = x->parentWidget()->findChild<QLabel*>()) {
            name->setObjectName(QStringLiteral("command:mate_%1").arg(i));
            name->setToolTip(tr("%1 (click to change it)").arg(m_mates[i].label));
            name->setCursor(Qt::PointingHandCursor);
            name->setProperty("mateRow", int(i));
            name->installEventFilter(this);
        }
        connect(x, &QToolButton::clicked, this, [this, i] {
            QTimer::singleShot(0, this, [this, i] {
                if (i < m_mates.size())
                    m_mates.erase(m_mates.begin() + long(i));
                refresh();
                schedulePreview();
            });
        });
    }
    m_mateList->setVisible(!m_mates.empty());
    m_panel->adjustSize();
    m_panel->reposition();
}

void FeatureCommand::updateMateDof()
{
    // How free the moving part (the first pick's) still is with these mates, from the preview: SolidWorks' fully defined.
    if (!m_mateDof)
        return;
    QString html;
    const auto r = m_lastPreview;
    std::string occurrence;
    try {
        const Json d = data();
        if (d.contains("b") && d["b"].is_object() && d["b"].contains("origin")) {
            const Json& o = d["b"]["origin"];
            for (const Json* p : {o.contains("ref") ? &o["ref"] : &o, &o})
                if (occurrence.empty() && p->is_object()) {
                    if (p->contains("occurrence") && (*p)["occurrence"].is_string())
                        occurrence = (*p)["occurrence"].get<std::string>();
                    else if (p->contains("body") && (*p)["body"].is_string()) {
                        const std::string b = (*p)["body"].get<std::string>();
                        if (const size_t at = b.find('@'); at != std::string::npos)
                            occurrence = b.substr(at + 1);
                    }
                }
        }
    } catch (const std::exception&) {
    }
    if (r && r->assembly && !occurrence.empty())
        if (const int i = r->assembly->instanceOf(occurrence); i >= 0 && size_t(i) < r->assembly->freeDofs.size()) {
            const int free = r->assembly->freeDofs[size_t(i)];
            if (free == 0)
                html = tr("Degrees of freedom left: <b>0</b>  <span style='color:%1'>\u2714 fully constrained</span>").arg(theme::dark() ? theme::ensureContrast(theme::pal().success, theme::pal().card, 4.5).name() : theme::pal().success.name());
            else if (free > 0)
                html = tr("Degrees of freedom left: <b>%1</b>").arg(free);
        }
    if (html.isEmpty())
        html = occurrence.empty() ? tr("Degrees of freedom left: pick two entities") : tr("Degrees of freedom left: working it out\u2026");
    m_panel->setReadout(m_mateDof, html);
}

void FeatureCommand::suggestMate()
{
    // SolidWorks' guess at the mate from what's picked, until one's chosen by hand.
    if (!m_spec.solidworksMate)
        return;
    Field* ents = field("_entities");
    Field* kind = field("kind");
    if (!ents || !kind || !kind->choice || ents->picks.size() < 2)
        return;
    // Its alignment as they stand (SolidWorks'): the two faces' normals (axes) the same way, Aligned; else Anti-Aligned.
    if (Field* align = field("_align"); align && align->choice && !m_alignTouched)
        if (const auto last = m_host.last()) {
            const auto f0 = cc::doc::jointPickWorld(*last, ents->picks[0].value), f1 = cc::doc::jointPickWorld(*last, ents->picks[1].value);
            if (f0 && f1) {
                const double dot = f0->r.col(2).dot(f1->r.col(2));
                const std::string want = dot > 0 ? "aligned" : "anti";
                for (int i = 0; i < int(align->spec->choices.size()); ++i)
                    if (align->spec->choices[size_t(i)].second == want && align->choice->currentIndex() != i) {
                        m_suggesting = true;
                        align->choice->setCurrentIndex(i);
                        m_suggesting = false;
                    }
            }
        }
    const std::string g0 = pickGeometry(ents->picks[0].value), g1 = pickGeometry(ents->picks[1].value);
    auto round = [](const std::string& g) { return g == "cylinder" || g == "circle"; };
    std::string want = "coincident";
    if ((round(g0) && (round(g1) || g1 == "line")) || (round(g1) && g0 == "line"))
        want = "concentric";
    else if ((g0 == "plane" && g1 == "cylinder") || (g0 == "cylinder" && g1 == "plane"))
        want = "tangent";
    if (!m_kindTouched)
        for (int i = 0; i < int(kind->spec->choices.size()); ++i)
            if (kind->spec->choices[size_t(i)].second == want && kind->choice->currentIndex() != i) {
                m_suggesting = true;
                kind->choice->setCurrentIndex(i);
                m_suggesting = false;
            }
}

bool FeatureCommand::jointPlacePicking()
{
    if ((m_spec.type != "joint" && m_spec.type != "joint_origin") || !m_arrowKey.empty())
        return false;
    const Field* a = activeSelect();
    return a && a->spec->pick == PickKind::JointOrigin;
}

Json FeatureCommand::sideOrigin(const std::string& key, const Json* snapPick) const
{
    return jointPlace(values(), placeKeys(key), snapPick);
}

bool FeatureCommand::lockSnaps(QPointF logical)
{
    // The face under the mouse (the nearest, past any edge or corner over it): all its snap points.
    const auto last = m_host.last();
    if (!last || !last->finalState)
        return false;
    for (const cc::render::PickHit& h : m_viewport->view()->pickList(logical)) {
        if (h.hidden)
            continue;
        auto p = pickFromHit(PickKind::JointOrigin, h, nullptr);
        if (!p || !p->value.is_object() || p->value.value("kind", std::string()) != "face")
            continue;
        auto snaps = cc::doc::jointFaceSnaps(*last, p->value);
        if (snaps.empty())
            return false;
        m_snapLock = SnapLock{*p, std::move(snaps), -1};
        hotSnap(logical);
        return true;
    }
    return false;
}

void FeatureCommand::hotSnap(QPointF logical)
{
    // The nearest of them on screen (Fusion's: one is always lit while Ctrl is held).
    if (!m_snapLock)
        return;
    double best = 1e300;
    m_snapLock->hot = -1;
    for (size_t i = 0; i < m_snapLock->snaps.size(); ++i) {
        const auto& w = m_snapLock->snaps[i].world.p;
        QPointF px;
        if (!m_viewport->view()->toPixels(QVector3D(float(w.x()), float(w.y()), float(w.z())), px))
            continue;
        const double d = std::hypot(px.x() - logical.x(), px.y() - logical.y());
        if (d < best)
            best = d, m_snapLock->hot = int(i);
    }
}

void FeatureCommand::updateJointTriads()
{
    if ((m_spec.type != "joint" && m_spec.type != "joint_origin") || !m_arrowKey.empty())
        return;
    auto* view = m_viewport->view();
    cc::render::Overlay o;
    // (A Mate's: where its parts are shown, the preview's places, once it has one: its first mates move the part.)
    const auto last = m_spec.solidworksMate && m_previewing && m_lastPreview && m_lastPreview->assembly ? m_lastPreview : m_host.last();
    const auto& tk = theme::tokens();
    m_triadsShown = Json::array();
    auto triadAt = [&](const std::optional<cc::assembly::Xform>& w, bool faint) {
        if (!w)
            return;
        m_triadsShown.push_back({{"at", {w->p.x(), w->p.y(), w->p.z()}}, {"x", {w->r(0, 0), w->r(1, 0), w->r(2, 0)}},
                                 {"y", {w->r(0, 1), w->r(1, 1), w->r(2, 1)}}, {"z", {w->r(0, 2), w->r(1, 2), w->r(2, 2)}}, {"faint", faint}});
        const QVector3D c(float(w->p.x()), float(w->p.y()), float(w->p.z()));
        const auto axis = [&](int k) { return QVector3D(float(w->r(0, k)), float(w->r(1, k)), float(w->r(2, k))); };
        // The same size on screen however near: 56 px along the longest-looking axis.
        QPointF pc;
        if (!view->toPixels(c, pc))
            return;
        double s = 0;
        for (int k = 0; k < 3; ++k) {
            QPointF pk;
            if (view->toPixels(c + axis(k), pk))
                s = std::max(s, std::hypot(pk.x() - pc.x(), pk.y() - pc.y()));
        }
        if (s <= 1e-9)
            return;
        const float len = float((faint ? 44 : 56) / s), width = faint ? 2.f : 3.f;
        const double alpha = faint ? 150 / 255.0 : 1.0;
        const QColor colours[3] = {theme::withAlpha(tk.axisX, alpha), theme::withAlpha(tk.axisY, alpha), theme::withAlpha(tk.axisZ, alpha)};
        for (int k = 0; k < 3; ++k) {
            o.lines.push_back({c, c + axis(k) * len, theme::withAlpha(tk.triadRim, tk.triadRim.alphaF() * (faint ? 0.6 : 1.0)), width + 2.f});   // a dark rim: seen on any face
            o.lines.push_back({c, c + axis(k) * len, colours[k], width});
        }
        o.points.push_back({c, theme::withAlpha(tk.originFill, alpha), faint ? 7.f : 9.f, true, true, theme::withAlpha(tk.originRing, alpha)});
    };
    auto triad = [&](const Json& origin, bool faint) {
        if (!origin.is_null() && last)
            triadAt(cc::doc::jointPickWorld(*last, origin), faint);
    };
    const Field* active = activeSelect();
    const std::string activeKey = active ? active->spec->key : std::string();
    // The side whose pick a hovered one stands in for: the active field's (its faces / edges fields count as the side's).
    std::string hoverSide = activeKey;
    for (const char* k : {"_a", "_b", "_at", "_origin"}) {
        const PlaceKeys pk = placeKeys(k);
        if (activeKey == pk.planes || activeKey == pk.edges)
            hoverSide = k;
    }
    const bool hoverIsPick = hoverSide == activeKey;   // (picking faces / edges: the hovered one shown alone)
    // A hovered pick shown alone: turned by its side's Normal Axis all the same (what the click would give).
    const Values shownValues = values();
    const auto turned = [&](Json pick) {
        const std::string n = normalOfPlace(shownValues, placeKeys(hoverSide));
        if (pick.is_object() && !n.empty())
            pick["normal"] = n;
        return pick;
    };
    if (m_spec.type == "joint_origin") {
        triad(sideOrigin("_at"), false);
    } else {
        triad(sideOrigin("_origin"), false);   // As-built: the one place
        const Json a = sideOrigin("_a");
        if (!a.is_null())
            triad(a, false);   // where Component 1 has gone to meet it
        else
            triad(sideOrigin("_b"), false);
    }
    if (m_snapLock) {
        // Ctrl held over a face (Fusion's): every snap point on it, the nearest lit, its triad where a click would put it.
        // (Centres round, corners and middles square; the lit one larger, in `hot`, over its triad.)
        const auto glyph = [&](size_t i) {
            const auto& w = m_snapLock->snaps[i].world.p;
            const bool hot = int(i) == m_snapLock->hot;
            const bool round = m_snapLock->snaps[i].kind.find("center") != std::string::npos || m_snapLock->snaps[i].kind.rfind("axis", 0) == 0;
            o.points.push_back({QVector3D(float(w.x()), float(w.y()), float(w.z())), hot ? tk.hot : tk.snap, hot ? 11.f : 7.f, true, round,
                                tk.triadRim, {}, hot ? 1.6f : 1.1f, true});
        };
        for (size_t i = 0; i < m_snapLock->snaps.size(); ++i)
            if (int(i) != m_snapLock->hot)
                glyph(i);
        if (m_snapLock->hot >= 0) {
            const Json& pick = m_snapLock->snaps[size_t(m_snapLock->hot)].origin;
            const Json composed = hoverIsPick ? sideOrigin(hoverSide, &pick) : Json();
            triad(composed.is_null() ? turned(pick) : composed, true);
            glyph(size_t(m_snapLock->hot));
        }
    } else if (m_triadHover) {
        const Json composed = hoverIsPick ? sideOrigin(hoverSide, &*m_triadHover) : Json();
        if (!composed.is_null())
            triad(composed, true);
        else if (last)
            triadAt(cc::doc::jointPickWorld(*last, turned(*m_triadHover), "center"), true);
    }
    view->setOverlay(std::move(o));
}

void FeatureCommand::takePreselection()
{
    // What was selected before the command: into the first field that takes it.
    const auto last = m_host.last();
    const auto sel = m_viewport->scene().selection;
    if (!last || !last->finalState)
        return;
    // Selected reference geometry (profiles, planes, sketch curves, ...): each to the first
    // field that takes it.
    bool tookRef = false;
    const Values shownNow = values();
    const bool takesProfiles = std::any_of(m_fields.begin(), m_fields.end(), [](const Field& f) {
        return f.select >= 0 && (f.spec->pick == PickKind::Profiles || f.spec->pick == PickKind::EdgesProfiles);
    });
    std::string sketchSelected;   // a sketch whose curve or point was selected: its profiles, for an extrude
    for (const std::string& ref : m_viewport->view()->referenceSelection())
        for (Field& f : m_fields) {
            // From sketch mode, the sketch's own curves and points selected there aren't picks
            // (a line selected would become the extrusion's direction); its profiles are.
            if (!m_host.fromSketch.empty() && ref.rfind("sketch:" + m_host.fromSketch + "/", 0) == 0)
                break;
            // A sketch's curve selected in the model, for a command that takes profiles (Extrude, Revolve): that sketch
            // is what's meant, its profiles taken below, not the line as the extrusion's direction.
            if (takesProfiles && ref.rfind("sketch:", 0) == 0 && ref.find('/') != std::string::npos &&
                ref.find("/curve:") != std::string::npos) {
                sketchSelected = ref.substr(7, ref.find('/') - 7);
                break;
            }
            // Only into a field that's showing: not one folded under Advanced, nor one a choice hides (what went there
            // couldn't be seen, nor taken out).
            if (f.select < 0 || (!f.spec->multi && !f.picks.empty()) || f.spec->advanced || (f.spec->shown && !f.spec->shown(shownNow)))
                continue;
            if (auto p = fromReference(f.spec->pick, ref)) {
                // (A text's letter: the whole text, as a click in the dialog takes it.)
                std::vector<Pick> letters = f.spec->multi ? textLetters(*p) : std::vector<Pick>{};
                if (letters.empty())
                    letters.push_back(*p);
                for (const Pick& c : letters)
                    if (f.spec->pathGroups)
                        groupPick(f, c, false);
                    else if (std::none_of(f.picks.begin(), f.picks.end(), [&](const Pick& q) { return q.value == c.value; }))
                        f.picks.push_back(c);
                tookRef = true;
                break;
            }
        }
    // Started from a sketch (the command clicked while editing it): its profiles are taken, the
    // regions an extrude means (outer ones and islands: a circle in a rectangle stays a hole),
    // unless what was selected went into the profiles (a curve selected, a face: whatever
    // else, the profiles still). From the model: nothing till picked.
    (void)tookRef;
    for (Field& f : m_fields)
        if (f.select >= 0 && f.spec->pick == PickKind::Profiles && !f.picks.empty())
            m_profilesPreselected = true;
    const std::string sketchMeant = !m_host.fromSketch.empty() ? m_host.fromSketch : sketchSelected;
    if (!m_profilesPreselected && !sketchMeant.empty())
        for (Field& f : m_fields) {
            if (f.select < 0 || f.spec->pick != PickKind::Profiles || !f.picks.empty())
                continue;
            f.picks = sketchProfiles(sketchMeant);
            break;
        }
    // SolidCraft: nothing selected, an extrude (a revolve too) takes the lone profile of the last sketch nothing builds from yet.
    if ((m_spec.type == "extrude" || m_spec.type == "revolve") && sel.empty() && m_host.fromSketch.empty() &&
        m_viewport->view()->referenceSelection().empty())
        if (Field* pf = field("profiles"); pf && pf->picks.empty()) {
            const std::string sk = lastUnusedSketch();
            const auto it = sk.empty() ? last->finalState->sketches.end() : last->finalState->sketches.find(sk);
            if (it != last->finalState->sketches.end() && it->second && it->second->profiles.size() == 1)
                if (auto p = fromReference(PickKind::Profiles, "profile:" + sk + ":0")) {
                    pf->picks.push_back(*p);
                    m_defaultTaken = true;
                }
        }
    smartAfterPicks();
    if (sel.empty())
        return;
    // Bodies selected first (in the browser, or with the body filter) and a Pattern Type: Bodies.
    if (std::all_of(sel.begin(), sel.end(), [](const auto& it) { return it.kind == cc::render::PickKind::Body; }))
        for (Field& c : m_fields)
            if (c.choice && c.spec->key == "type")
                for (int i = 0; i < int(c.spec->choices.size()); ++i)
                    if (c.spec->choices[size_t(i)].second == "bodies")
                        c.choice->setCurrentIndex(i);
    const Values shownBy = values();
    // Each selected item into the first field that takes it and has room (SolidCraft's): a single field takes one, and the
    // rest go on (Combine's first body the target, the others its tools).
    std::vector<bool> used(sel.size(), false);
    for (Field& f : m_fields) {
        // Into a field that's showing (a face isn't taken as its body by a hidden Bodies field).
        if (f.select < 0 || (f.spec->shown && !f.spec->shown(shownBy)))
            continue;
        const PickKind k = f.spec->pick;
        bool took = false;
        for (size_t si = 0; si < sel.size(); ++si) {
            if (used[si])
                continue;
            const auto& it = sel[si];
            const int oi = m_viewport->scene().indexOf(it.object);
            const auto* mesh = oi >= 0 ? m_viewport->scene().objects()[size_t(oi)].mesh.get() : nullptr;
            Pick p;
            p.item = it;
            if (k == PickKind::Bodies) {
                p.value = it.object;
                p.item = cc::render::SelectionItem{it.object, cc::render::PickKind::Body, -1};
            } else if (mesh && it.kind == cc::render::PickKind::Face && it.index >= 0 && size_t(it.index) < mesh->faces.size() &&
                       (k == PickKind::Faces || k == PickKind::EdgesFaces)) {
                p.value = {{"body", it.object}, {"kind", "face"}, {"topo", int(mesh->faces[size_t(it.index)].topoIndex)}};
                // Clicked just before (selected, then the command): where (an offset face's arrow stands there).
                if (const auto lh = m_viewport->view()->lastClickHit();
                    lh && lh->item.object == it.object && lh->item.kind == it.kind && lh->item.index == it.index)
                    p.at = lh->point;
            } else if (mesh && it.kind == cc::render::PickKind::Face && it.index >= 0 && size_t(it.index) < mesh->faces.size() &&
                       k == PickKind::Profiles && m_spec.type == "extrude" && !f.spec->advanced) {
                // A body's flat face selected first: Extrude's (Press Pull's) profile (SolidCraft's).
                const Json face = {{"body", it.object}, {"kind", "face"}, {"topo", int(mesh->faces[size_t(it.index)].topoIndex)}};
                if (!planeOf({{"face", face}}))
                    continue;
                p.value = faceProfile(face, last, m_host.sketchShown);
                m_profilesPreselected = true;
            } else if (mesh && it.kind == cc::render::PickKind::Edge && it.index >= 0 && size_t(it.index) < mesh->edges.size() &&
                       (k == PickKind::Edges || k == PickKind::EdgesFaces || k == PickKind::Path)) {
                p.value = {{"body", it.object}, {"kind", "edge"}, {"topo", int(mesh->edges[size_t(it.index)].topoIndex)}};
            } else {
                continue;
            }
            if (f.spec->pathGroups)
                groupPick(f, p, false);
            else if (std::none_of(f.picks.begin(), f.picks.end(), [&](const Pick& q) { return q.value == p.value; }))
                f.picks.push_back(p);
            took = true;
            used[si] = true;
            if (!f.spec->multi)
                break;
        }
        if (took && (f.spec->multi || std::all_of(used.begin(), used.end(), [](bool u) { return u; })))
            break;
    }
    if (m_spec.type == "thread")
        if (Field* tf = field("faces"); tf && !tf->picks.empty())
            threadSizeFromPick(tf->picks.front());
    smartAfterPicks();
}

static Json asTopo(const cc::doc::ModelState& st, const Json& j);

std::vector<FeatureCommand::Pick> FeatureCommand::sketchProfiles(const std::string& sketch) const
{
    std::vector<Pick> out;
    const auto last = m_host.last();
    if (!last || !last->finalState)
        return out;
    auto it = last->finalState->sketches.find(sketch);
    if (it == last->finalState->sketches.end() || !it->second)
        return out;
    const auto& profs = it->second->profiles;
    bool curves = false;
    for (const auto& pr : profs)
        curves = curves || pr.text.empty();
    for (size_t i = 0; i < profs.size(); ++i)
        if (profs[i].text.empty() ? profs[i].depth % 2 == 0 : !curves)
            if (auto p = fromReference(PickKind::Profiles, "profile:" + sketch + ":" + std::to_string(i)))
                out.push_back(*p);
    return out;
}

namespace {
bool mentionsId(const Json& j, const std::string& id)
{
    if (j.is_string())
        return j.get_ref<const std::string&>() == id;
    if (j.is_array() || j.is_object())
        for (const auto& v : j)
            if (mentionsId(v, id))
                return true;
    return false;
}
} // namespace

std::string FeatureCommand::lastUnusedSketch() const
{
    // The last sketch on the timeline as it's built (rolled back: before the marker), if nothing after it builds from it.
    const auto last = m_host.last();
    if (!last || !last->finalState || !last->definition)
        return {};
    const auto& feats = last->definition->features;
    for (size_t i = feats.size(); i-- > 0;) {
        if (feats[i]->type != "sketch")
            continue;
        if (feats[i]->suppressed || !last->finalState->sketches.count(feats[i]->id))
            continue;   // (not built: suppressed, rolled back, another branch)
        for (size_t k = i + 1; k < feats.size(); ++k)
            if (feats[k]->type != "sketch" && mentionsId(feats[k]->data, feats[i]->id))
                return {};
        return feats[i]->id;
    }
    return {};
}

void FeatureCommand::smartAfterPicks()
{
    // SolidCraft's Smart Extrude: a new first profile sets the way it goes, from the side it was picked from (looked at from
    // behind, a sketch's profile comes towards the eye; a body's face goes out), until the way is set by hand.
    if (m_spec.type != "extrude" || !m_editing.empty())
        return;
    Field* pf = field("profiles");
    Field* flip = field("flip");
    if (!pf || !flip || !flip->check)
        return;
    const std::string first = pf->picks.empty() ? std::string() : pf->picks.front().value.dump();
    if (first == m_firstPick)
        return;
    m_firstPick = first;
    if (first.empty() || m_dirTouched)
        return;
    bool back = false;
    const Json& v = pf->picks.front().value;
    if (v.is_object() && v.contains("sketch")) {
        if (const auto pl = planeOf(v)) {
            QVector3D at(float(pl->p[0]), float(pl->p[1]), float(pl->p[2])), n(float(pl->n[0]), float(pl->n[1]), float(pl->n[2]));
            toPlaced(&at, &n);
            QPointF px;
            QVector3D o, r;
            if (m_viewport->view()->toPixels(at, px)) {
                m_viewport->camera().rayAt(px * m_viewport->view()->devicePixelRatio(), o, r);
                back = QVector3D::dotProduct(r, n) > 1e-6f;
            } else {
                back = QVector3D::dotProduct(m_viewport->camera().forward(), n) > 1e-6f;
            }
        }
    }
    if (flip->check->isChecked() != back) {
        const QSignalBlocker quiet(flip->check);   // (not a change by hand; the caller refreshes)
        flip->check->setChecked(back);
        if (back)
            m_host.status(tr("Picked from behind: it extrudes towards you (Flip turns it)"));
    }
}

bool FeatureCommand::autoTargetOn() const
{
    if (m_spec.type != "extrude" || m_profilesChosen)
        return false;
    const Field* pf = nullptr;
    for (const Field& f : m_fields)
        if (f.spec->key == "profiles")
            pf = &f;
    if (!pf || pf->select != m_panel->active() || (pf->picks.empty() && pf->stored.is_null()))
        return false;
    for (const Field& f : m_fields)
        if (f.spec->key == "thin" && f.choice && f.choice->currentIndex() > 0)
            return false;   // (a thin feature: as SolidCraft's, its picks stay profiles)
    return true;
}

std::optional<FeatureCommand::PickPlane> FeatureCommand::profilePlane() const
{
    for (const Field& f : m_fields) {
        if (f.spec->key != "profiles")
            continue;
        if (!f.picks.empty())
            return planeOf(f.picks.front().value);
        // Editing, as stored: its first region, or its first face.
        const Json& s = f.stored;
        if (s.is_object() && s.contains("sketch")) {
            Json at;
            if (s.contains("regions") && s["regions"].is_array() && !s["regions"].empty())
                at = s["regions"][0].value("at", Json());
            else if (s.contains("at") && s["at"].is_array() && !s["at"].empty())
                at = s["at"][0];
            if (at.is_array())
                return planeOf({{"sketch", s["sketch"]}, {"at", at}});
        }
        if (s.is_object() && s.contains("faces") && s["faces"].is_array() && !s["faces"].empty())
            if (const auto base = baseState())
                return planeOf({{"face", asTopo(*base, s["faces"][0])}});
    }
    return std::nullopt;
}

void FeatureCommand::takeTarget(const Pick& p)
{
    // Up To Object, to what was picked: the extent turns to it, it fills the Object field (which then takes the clicks), and
    // the distance and the way follow its height over the profiles' plane (kept for going back to Distance).
    Field* to = field("to");
    Field* ext = field("extent");
    if (!to || !ext || !ext->choice)
        return;
    for (int i = 0; i < int(ext->spec->choices.size()); ++i)
        if (ext->spec->choices[size_t(i)].second == "to")
            ext->choice->setCurrentIndex(i);
    if (Field* dirf = field("direction"); dirf && dirf->choice && get(values(), "direction") == "symmetric")
        dirf->choice->setCurrentIndex(0);   // (symmetric goes a distance: up to an object is one side)
    Pick t = p;
    t.target = false;
    to->picks = {t};
    to->stored = Json();
    to->repicked = true;
    if (m_spec.type == "hole") {
        m_panel->setActive(to->select);
        setFilter(to->spec->pick);
        m_host.status(tr("Hole depth follows %1. Choose Distance to type a depth.").arg(pickName(t)));
        refresh();
        schedulePreview();
        return;
    }
    const auto plane = profilePlane();
    const Values v = values();
    const bool plain = m_editing.empty() && get(v, "start") == "profile" &&
                       distanceValue().has_value() && (!has(v, "to_offset") || get(v, "to_offset") == "0 mm");
    if (plane && plain) {
        const gp_Pnt o(plane->p[0], plane->p[1], plane->p[2]);
        const gp_Dir n(plane->n[0], plane->n[1], plane->n[2]);
        gp_Pnt at(m_pickPoint.x(), m_pickPoint.y(), m_pickPoint.z());
        if (t.value.is_string()) {   // a plane: any point of it
            gp_Ax3 frame;
            const std::string name = t.value.get<std::string>();
            if (cc::doc::standardPlane(name, frame))
                at = frame.Location();
            else if (const auto base = baseState(); base && base->planes.count(name))
                at = base->planes.at(name).frame.Location();
        }
        const double reach = gp_Vec(o, at).Dot(gp_Vec(n));
        if (std::isfinite(reach) && std::abs(reach) > 1e-9) {
            if (Field* df = field("distance"); df && df->value)
                df->value->setText(draggedText(std::abs(reach), 1e-6, "mm"));
            if (Field* flip = field("flip"); flip && flip->check && get(v, "direction") != "symmetric") {
                const QSignalBlocker quiet(flip->check);
                flip->check->setChecked(reach < 0);
            }
        }
    }
    m_panel->setActive(to->select);
    setFilter(to->spec->pick);
    m_host.status(tr("Up To Object: %1 (the extent follows it; click into Profiles / Faces to pick more profiles)").arg(pickName(t)));
    refresh();
    schedulePreview();
}

void FeatureCommand::loadEditing()
{
    struct MateEntitiesClear {   // (Mate: its mates are listed; the picks start empty, for the next pair)
        FeatureCommand* self;
        ~MateEntitiesClear()
        {
            if (self->m_spec.solidworksMate)
                if (Field* e = self->field("_entities")) {
                    e->stored = Json();
                    e->picks.clear();
                }
        }
    } mateClear{this};
    const auto def = m_doc->definition();
    const auto fd = def ? def->feature(m_editing) : nullptr;
    if (!fd)
        return;
    const Json d = m_spec.load ? m_spec.load(fd->data) : fd->data;
    m_mirrorAuto = m_spec.type == "mirror" && fd->data.value("op", std::string()) == "auto";
    if (m_spec.type == "fillet" && d.contains("radii"))
        m_splineSeeded = true;   // (a spline's control radii as it had them: not seeded afresh)
    if (m_spec.solidworksMate) {
        Json first = fd->data;
        first.erase("more");
        m_mates.push_back({first, mateLabel(first)});
        if (fd->data.contains("more") && fd->data["more"].is_array())
            for (const Json& m : fd->data["more"])
                m_mates.push_back({m, mateLabel(m)});
    }
    // A value's text: the parameter's expression (feature dimensions are parameters).
    auto text = [&](const Json& j) -> QString {
        if (j.is_number())
            return QString::number(j.get<double>());
        if (!j.is_string())
            return {};
        const std::string s = j.get<std::string>();
        if (const auto* p = def->params.find(s))
            return QString::fromStdString(p->expression);
        return QString::fromStdString(s);
    };
    for (Field& f : m_fields) {
        const std::string& k = f.spec->key;
        if (f.table && d.contains(k) && d[k].is_array()) {
            f.table->blockSignals(true);
            f.table->setRowCount(int(d[k].size()));
            for (int r = 0; r < f.table->rowCount(); ++r)
                for (int c = 0; c < f.table->columnCount(); ++c)
                    f.table->setItem(r, c,
                                     new QTableWidgetItem(c < int(d[k][r].size()) ? text(d[k][r][c]) : QString("0")));
            f.table->blockSignals(false);
        }
        if (f.value && d.contains(k)) {
            f.value->setText(text(d[k]));
        } else if (f.choice && d.contains(k) && d[k].is_string()) {
            for (int i = 0; i < int(f.spec->choices.size()); ++i)
                if (f.spec->choices[size_t(i)].second == d[k].get<std::string>())
                    f.choice->setCurrentIndex(i);
        } else if (f.check && d.contains(k) && d[k].is_boolean()) {
            f.check->setChecked(d[k].get<bool>());
        } else if (f.count && d.contains(k)) {
            f.count->setValue(d[k].is_number() ? d[k].get<int>() : text(d[k]).toInt());
        } else if (f.select >= 0) {
            // What it had stays unless picked anew (fields the builder renamed: their source).
            // (In the form the builder takes its picks.)
            const std::string sk = d.value("sketch", "");
            auto each = [&](const char* from, auto fn) {
                Json a = Json::array();
                if (d.contains(from) && d[from].is_array())
                    for (const Json& x : d[from])
                        a.push_back(fn(x));
                return a;
            };
            if (k == "edges") {
                Json a = d.value("edges", Json::array());
                for (const Json& x : d.value("faces", Json::array()))
                    a.push_back(x);
                f.stored = a;
            } else if (k == "_bodies" && d.contains("bodies")) {
                f.stored = d["bodies"];
            } else if (k == "_faces" && d.contains("faces")) {
                f.stored = d["faces"];
            } else if (k == "_features" && d.contains("features")) {
                f.stored = d["features"];
            } else if (k == "_sections") {
                // (A surface loft's load lists its sections' curves as picks; a solid loft's sections are its picks.)
                f.stored = d.contains("_sections") ? d["_sections"] : d.value("sections", Json());
            } else if (k == "_curves" && d.contains("curves")) {
                f.stored = each("curves", [&](const Json& c) { return Json{{"sketch", sk}, {"curve", c}}; });
            } else if (k == "_points" && d.contains("points") && d["points"].is_array()) {
                f.stored = each("points", [&](const Json& p) { return Json{{"sketch", sk}, {"point", p}}; });
            } else if (k == "_facepts" && d.contains("face")) {
                f.stored = each("at", [&](const Json& a) { return Json{{"ref", d["face"]}, {"at", a}}; });
            } else if (k == "_profiles2") {
                f.stored = d.value("profiles2", Json());
            } else if (k == "_pts") {
                f.stored = d.value("points", Json());
            } else if (k == "_planes") {
                f.stored = d.value("planes", Json());
            } else if (d.contains(k)) {
                f.stored = d[k];
            }
            if (f.stored.is_array() && f.stored.empty())
                f.stored = nullptr;
        }
    }
    // Profiles kept as the regions they were ({"sketch", "regions": [...]}): shown as picks too,
    // so they're listed and highlighted, and a click on one takes just that one out (the rest
    // stay). Unchanged, the stored form is what's committed.
    if (const auto last = m_host.last(); last && last->finalState)
        for (Field& f : m_fields) {
            if (f.select < 0 || f.spec->pick != PickKind::Profiles || !f.stored.is_object() || !f.stored.contains("sketch") ||
                !f.stored["sketch"].is_string())
                continue;
            const std::string sk = f.stored["sketch"].get<std::string>();
            auto it = last->finalState->sketches.find(sk);
            if (it == last->finalState->sketches.end() || !it->second)
                continue;
            const auto& g = *it->second;
            std::vector<Json> wants;
            if (f.stored.contains("regions") && f.stored["regions"].is_array())
                for (const Json& r : f.stored["regions"])
                    wants.push_back(r);
            else if (f.stored.contains("at") && f.stored["at"].is_array())
                for (const Json& a : f.stored["at"])
                    wants.push_back(Json{{"at", a}});
            std::vector<Pick> picks;
            std::vector<size_t> used;
            for (const Json& w : wants) {
                const Json at = w.is_object() ? w.value("at", Json()) : Json();
                if (!at.is_array() || at.size() != 2 || !at[0].is_number() || !at[1].is_number())
                    break;
                const double u = at[0].get<double>(), vv = at[1].get<double>();
                const std::string text = w.value("text", std::string());
                const gp_Pnt wp = g.frame.Location().Translated(gp_Vec(g.frame.XDirection()) * u + gp_Vec(g.frame.YDirection()) * vv);
                // The profile holding its point (of its kind: a glyph's own), else the nearest.
                size_t best = g.profiles.size();
                double bestDist = 1e300;
                for (size_t i = 0; i < g.profiles.size(); ++i) {
                    const auto& pr = g.profiles[i];
                    if ((text.empty() != pr.text.empty()) || (!text.empty() && pr.text != text) ||
                        std::find(used.begin(), used.end(), i) != used.end())
                        continue;
                    BRepClass_FaceClassifier c(pr.face, wp, 1e-6);
                    const double dist = c.State() == TopAbs_IN || c.State() == TopAbs_ON
                                            ? -1.0
                                            : std::hypot(pr.sample.X() - u, pr.sample.Y() - vv);
                    if (dist < bestDist) {
                        bestDist = dist;
                        best = i;
                    }
                }
                if (best == g.profiles.size())
                    break;
                auto p = fromReference(PickKind::Profiles, "profile:" + sk + ":" + std::to_string(best));
                if (!p)
                    break;
                used.push_back(best);
                picks.push_back(*p);
            }
            if (!wants.empty() && picks.size() == wants.size())
                f.picks = std::move(picks);
        }
    // The dialog's own choices, from what the feature has.
    auto set = [&](const char* key, const std::string& value) {
        for (Field& f : m_fields)
            if (f.choice && f.spec->key == key)
                for (int i = 0; i < int(f.spec->choices.size()); ++i)
                    if (f.spec->choices[size_t(i)].second == value)
                        f.choice->setCurrentIndex(i);
    };
    auto setCheck = [&](const char* key, bool on) {
        for (Field& f : m_fields)
            if (f.check && f.spec->key == key)
                f.check->setChecked(on);
    };
    set("start", d.contains("start") && d["start"].is_string() ? d["start"].get<std::string>()
                 : d.contains("start_offset")                    ? "offset"
                                                                 : "profile");
    setCheck("_cap", d.contains("thin_cap"));
    set("_placement", d.contains("face") ? "face" : "sketch");
    set("_type", d.contains("factors") ? "non" : "uniform");
    if (d.contains("factors") && d["factors"].is_array() && d["factors"].size() == 3)
        for (Field& f : m_fields)
            for (int a = 0; a < 3; ++a)
                if (f.value && f.spec->key == std::string("_") + "xyz"[a])
                    f.value->setText(text(d["factors"][size_t(a)]));
    set("_extent", d.contains("angle") ? "angle" : "full");
    setCheck("_full", !d.contains("length") || d["length"].is_null());
    // A variable fillet's mid radii, each in its row (a dimension's parameter as its expression).
    if (m_spec.type == "fillet" && d.contains("points") && d["points"].is_array())
        for (const Json& p : d["points"]) {
            if (m_midCount >= int(m_mids.size()) || !p.is_object())
                break;
            const MidRow& r = m_mids[size_t(m_midCount++)];
            r.at->setText(p.contains("at") ? text(p["at"]) : QStringLiteral("0.5"));
            r.radius->setText(p.contains("radius") ? text(p["radius"]) : QString());
        }
    // A hole's reference distances: shown as they are; measured afresh only if its place moves.
    if (m_spec.type == "hole")
        if (const Field* f = field("_facepts"); f && f->stored.is_array() && !f->stored.empty())
            m_holePlaceKey = f->stored[0].dump();
}

std::optional<FeatureCommand::Pick> FeatureCommand::fromReference(PickKind kind, const std::string& ref) const
{
    if (kind == PickKind::Direction) {
        if (auto p = fromReference(PickKind::Axis, ref))
            return p;
        return fromReference(PickKind::Plane, ref);
    }
    const auto last = m_host.last();
    if (ref.empty() || !last || !last->finalState)
        return std::nullopt;
    const auto& st = *last->finalState;
    auto starts = [&](const char* p) { return ref.rfind(p, 0) == 0; };
    Pick p;
    p.ref = ref;
    if (kind == PickKind::Sketch && (starts("sketch:") || starts("profile:"))) {
        const size_t begin = starts("sketch:") ? 7 : 8;
        const size_t end = starts("sketch:") ? ref.find('/') : ref.rfind(':');
        const std::string id = ref.substr(begin, end == std::string::npos ? end : end - begin);
        const auto it = st.sketches.find(id);
        if (it != st.sketches.end() && it->second && it->second->solved) {
            p.value = {{"sketch", id}};
            return p;
        }
    }
    if ((kind == PickKind::Profiles || kind == PickKind::EdgesProfiles) && starts("profile:")) {
        const size_t c = ref.rfind(':');
        const std::string sk = ref.substr(8, c - 8);
        const int i = std::atoi(ref.c_str() + c + 1);
        auto it = st.sketches.find(sk);
        if (it != st.sketches.end() && it->second && i >= 0 && size_t(i) < it->second->profiles.size()) {
            const auto& s = it->second->profiles[size_t(i)].sample;
            p.value = {{"sketch", sk}, {"at", Json::array({s.X(), s.Y()})}};
            return p;
        }
    }
    // A text's outline clicked: its first letter (pickAt takes the rest of the text with it).
    if ((kind == PickKind::Profiles || kind == PickKind::EdgesProfiles) && starts("sketch:") &&
        ref.find("/text:") != std::string::npos) {
        const size_t slash = ref.find('/');
        const std::string sk = ref.substr(7, slash - 7), text = ref.substr(ref.find("/text:") + 6);
        if (auto it = st.sketches.find(sk); it != st.sketches.end() && it->second)
            for (size_t i = 0; i < it->second->profiles.size(); ++i)
                if (it->second->profiles[i].text == text)
                    return fromReference(kind, "profile:" + sk + ":" + std::to_string(i));
        return std::nullopt;
    }
    if (starts("sketch:") && ref.find('/') != std::string::npos) {
        const size_t slash = ref.find('/');
        const std::string sk = ref.substr(7, slash - 7), what = ref.substr(slash + 1);
        const bool curve = what.rfind("curve:", 0) == 0, point = what.rfind("point:", 0) == 0;
        const std::string id = what.substr(what.find(':') + 1);
        if (curve && (kind == PickKind::Axis || kind == PickKind::Path || kind == PickKind::SketchCurves)) {
            p.value = {{"sketch", sk}, {"curve", id}};
            return p;
        }
        if (point && (kind == PickKind::Point || kind == PickKind::SketchPoints || kind == PickKind::Target)) {
            p.value = {{"sketch", sk}, {"point", id}};
            return p;
        }
    }
    if (starts("origin:")) {
        const std::string o = ref.substr(7);
        const bool plane = o.size() == 2, axis = o.size() == 1 && o != "O", point = o == "O";
        const bool target = kind == PickKind::Target && (plane || point);
        if (target || (plane && kind == PickKind::Plane) || (axis && kind == PickKind::Axis) || (point && kind == PickKind::Point)) {
            p.value = o;
            return p;
        }
    }
    if (starts("jointorigin:") && kind == PickKind::JointOrigin) {
        p.value = {{"joint_origin", ref.substr(ref.find(':') + 1)}};
        return p;
    }
    // A joint's place may be the origin (its point, axes, planes: the ground), a construction plane / axis / point,
    // or a sketch's point or curve (a line: along it; a circle: its centre, on its axis), as Fusion's.
    if (kind == PickKind::JointOrigin && m_spec.type == "joint") {
        if (starts("origin:")) {
            p.value = {{"geometry", ref.substr(7)}};
            return p;
        }
        if (starts("plane:") || starts("axis:") || starts("point:")) {
            p.value = {{"geometry", ref.substr(ref.find(':') + 1)}};
            return p;
        }
        if (starts("sketch:") && ref.find('/') != std::string::npos) {
            const size_t slash = ref.find('/');
            const std::string sk = ref.substr(7, slash - 7), what = ref.substr(slash + 1);
            const std::string id = what.substr(what.find(':') + 1);
            if (what.rfind("curve:", 0) == 0 || what.rfind("point:", 0) == 0) {
                p.value = {{"geometry", {{"sketch", sk}, {what.rfind("curve:", 0) == 0 ? "curve" : "point", id}}}};
                return p;
            }
        }
    }
    if ((starts("plane:") && (kind == PickKind::Plane || kind == PickKind::Target)) ||
        (starts("axis:") && kind == PickKind::Axis) ||
        (starts("point:") && (kind == PickKind::Point || kind == PickKind::Target))) {
        p.value = ref.substr(ref.find(':') + 1);
        return p;
    }
    return std::nullopt;
}

std::optional<FeatureCommand::Pick> FeatureCommand::pickFor(PickKind kind, QPointF logical, const FieldSpec* spec) const
{
    // What's under the mouse, in the view's order (sketch points and curves, the model's vertices and edges, axes, then by
    // depth profiles, faces, planes): the first this takes. The view's hover goes by the same rule (setFilter's context).
    const std::vector<cc::render::PickHit> hits = m_viewport->view()->pickList(logical);
    for (const cc::render::PickHit& h : hits) {
        if (h.hidden)
            continue;
        if (auto p = pickFromHit(kind, h, spec)) {
            m_pickPoint = h.point;
            return p;
        }
    }
    return std::nullopt;
}

std::optional<FeatureCommand::Pick> FeatureCommand::pickFromHit(PickKind kind, const cc::render::PickHit& hit, const FieldSpec* spec) const
{
    if (kind == PickKind::Direction) {
        if (auto p = pickFromHit(PickKind::Axis, hit, nullptr))
            return p;
        return pickFromHit(PickKind::Plane, hit, nullptr);
    }
    const auto last = m_host.last();
    if (!last || !last->finalState)
        return std::nullopt;
    if (spec && spec->cylindersOnly) {
        // Only a round face (a thread's): anything else isn't taken, hovered or clicked.
        auto p = pickFromHit(kind, hit, nullptr);
        if (!p || !p->value.is_object() || !p->value.contains("topo"))
            return std::nullopt;
        std::string id = p->value.value("body", std::string());
        id = id.substr(0, id.find('@'));
        const cc::doc::Body* body = last->finalState->body(id);
        if (!body)
            return std::nullopt;
        const int topo = p->value["topo"].get<int>();
        const auto topology = body->topology();
        if (topo < 0 || topo >= topology->faces.Extent() ||
            BRepAdaptor_Surface(TopoDS::Face(topology->faces(topo + 1)), false).GetType() != GeomAbs_Cylinder)
            return std::nullopt;
        return p;
    }
    if (spec && spec->linesOnly) {
        // Only a straight edge (a hole's reference): anything else isn't taken, hovered or clicked.
        FieldSpec plainSpec = *spec;
        plainSpec.linesOnly = false;
        auto p = pickFromHit(kind, hit, &plainSpec);
        if (!p || !p->value.is_object() || p->value.value("kind", std::string()) != "edge" || !p->value.contains("topo"))
            return std::nullopt;
        std::string id = p->value.value("body", std::string());
        id = id.substr(0, id.find('@'));
        const cc::doc::Body* body = last->finalState->body(id);
        const int topo = p->value["topo"].get<int>();
        if (!body || topo < 0 || topo >= body->topology()->edges.Extent())
            return std::nullopt;
        try {
            if (BRepAdaptor_Curve(TopoDS::Edge(body->topology()->edges(topo + 1))).GetType() != GeomAbs_Line)
                return std::nullopt;
        } catch (const Standard_Failure&) {
            return std::nullopt;
        }
        return p;
    }
    const QVector3D world = hit.point;
    // Extrude's automatic To Object: a pick off the profiles' plane is where it goes up to (a face or a vertex off it, a
    // plane parallel to it), once there are profiles.
    const bool autoTarget = kind == PickKind::Profiles && autoTargetOn();
    const auto offPlane = [&](const gp_Pnt& q) {
        const auto pl = profilePlane();
        return pl && std::abs(gp_Vec(gp_Pnt(pl->p[0], pl->p[1], pl->p[2]), q).Dot(gp_Vec(pl->n[0], pl->n[1], pl->n[2]))) > 1e-6;
    };
    if (autoTarget && !hit.model() && ((hit.ref.rfind("origin:", 0) == 0 && hit.ref.size() == 9) || hit.ref.rfind("plane:", 0) == 0)) {
        auto t = fromReference(PickKind::Target, hit.ref);
        const auto pl = profilePlane();
        if (t && t->value.is_string() && pl) {
            gp_Ax3 frame;
            const std::string name = t->value.get<std::string>();
            bool known = cc::doc::standardPlane(name, frame);
            if (!known && last->finalState->planes.count(name)) {
                frame = last->finalState->planes.at(name).frame;
                known = true;
            }
            if (known && std::abs(frame.Direction().Dot(gp_Dir(pl->n[0], pl->n[1], pl->n[2]))) >= 1.0 - 1e-9 && offPlane(frame.Location())) {
                t->target = true;
                return t;
            }
        }
        return std::nullopt;   // (a plane isn't a profile)
    }
    // Reference geometry (sketches, the origin, construction).
    if (!hit.model()) {
        auto p = fromReference(kind, hit.ref);
        if (!p)
            return std::nullopt;
        // A region of curves round a text (a rectangle, a face's outline): the letter under the click, if there's one
        // (the letters lie over the region; they don't split it).
        if (p->ref.rfind("profile:", 0) == 0) {
            const std::string sk = p->ref.substr(8, p->ref.rfind(':') - 8);
            const size_t was = size_t(std::atoi(p->ref.c_str() + p->ref.rfind(':') + 1));
            const auto it = last->finalState->sketches.find(sk);
            if (it != last->finalState->sketches.end() && it->second && was < it->second->profiles.size() &&
                it->second->profiles[was].text.empty()) {
                const TopoDS_Vertex hv = BRepBuilderAPI_MakeVertex(gp_Pnt(world.x(), world.y(), world.z()));
                for (size_t pi = 0; pi < it->second->profiles.size(); ++pi) {
                    if (it->second->profiles[pi].text.empty())
                        continue;
                    BRepExtrema_DistShapeShape dss(hv, it->second->profiles[pi].face);
                    if (dss.IsDone() && dss.Value() < 1e-2)
                        if (auto q = fromReference(kind, "profile:" + sk + ":" + std::to_string(pi)))
                            return q;
                }
            }
        }
        return p;
    }
    // The model.
    cc::render::PickResult r;
    r.item = hit.item;
    r.objectIndex = hit.objectIndex;
    r.point = hit.point;
    r.distance = hit.depth;
    if (!r.hit())
        return std::nullopt;
    Pick p;
    if (kind == PickKind::Bodies) {
        if (hit.kind != cc::render::HitKind::Face)   // (a face stands for its body; its edges and corners don't)
            return std::nullopt;
        p.value = r.item.object;
        p.item = cc::render::SelectionItem{r.item.object, cc::render::PickKind::Body, -1};
        return p;
    }
    const int oi = m_viewport->scene().indexOf(r.item.object);
    const auto* mesh = oi >= 0 ? m_viewport->scene().objects()[size_t(oi)].mesh.get() : nullptr;
    if (!mesh)
        return std::nullopt;
    p.item = r.item;
    const size_t mi = size_t(r.item.index);
    if (kind == PickKind::Features) {
        // The feature that made that face.
        if (r.item.kind != cc::render::PickKind::Face || mi >= mesh->faces.size())
            return std::nullopt;
        const std::string body = r.item.object.substr(0, r.item.object.find('@'));
        const cc::doc::Body* b = last->finalState->body(body);
        if (!b)
            return std::nullopt;
        const auto topology = b->topology();
        const size_t topo = mesh->faces[mi].topoIndex;
        if (topo >= topology->faceNames.size() || topology->faceNames[topo].empty())
            return std::nullopt;
        const std::string& name = topology->faceNames[topo].front();
        const auto feature = m_doc->definition()->feature(name.substr(0, name.find(':')));
        if (!feature)
            return std::nullopt;
        p.value = feature->id;
        return p;
    }
    if (r.item.kind == cc::render::PickKind::Face && mi < mesh->faces.size()) {
        const Json face = {{"body", r.item.object}, {"kind", "face"}, {"topo", int(mesh->faces[mi].topoIndex)}};
        if (kind == PickKind::Profiles && (m_spec.type == "extrude" || m_spec.type == "loft")) {
            // A shown sketch's profile there, on the face: the profile, not the face it lies on
            // (it's drawn on it; the face would win the depth test).
            const gp_Pnt hit(r.point.x(), r.point.y(), r.point.z());
            const TopoDS_Vertex hv = BRepBuilderAPI_MakeVertex(hit);
            for (const auto& [sid, g] : last->finalState->sketches) {
                if (!g || (m_host.sketchShown && !m_host.sketchShown(sid)))
                    continue;
                if (std::abs(gp_Vec(g->frame.Location(), hit).Dot(gp_Vec(g->frame.Direction()))) > 1e-2)
                    continue;   // not on this sketch's plane
                // A text's letters first: they lie over the regions of curves (a rectangle round the text), which they don't split.
                for (const bool letters : {true, false})
                    for (size_t pi = 0; pi < g->profiles.size(); ++pi) {
                        if (g->profiles[pi].text.empty() == letters)
                            continue;
                        BRepExtrema_DistShapeShape dss(hv, g->profiles[pi].face);
                        if (dss.IsDone() && dss.Value() < 1e-2)
                            if (auto q = fromReference(kind, "profile:" + sid + ":" + std::to_string(pi)))
                                return q;
                    }
            }
            // A face off the profiles' plane (curved, tilted, or flat elsewhere): where it goes up to. (Not while a default
            // profile waits to be confirmed: a face clicked then is the profile meant.)
            if (autoTarget && !m_defaultTaken) {
                const auto own = planeOf({{"face", face}});
                const auto pl = profilePlane();
                const bool coplanar = own && pl &&
                                      std::abs(gp_Dir(own->n[0], own->n[1], own->n[2]).Dot(gp_Dir(pl->n[0], pl->n[1], pl->n[2]))) >= 1.0 - 1e-9 &&
                                      !offPlane(gp_Pnt(own->p[0], own->p[1], own->p[2]));
                if (pl && !coplanar) {
                    p.value = face;
                    p.target = true;
                    return p;
                }
            }
            p.value = m_spec.type == "extrude" && (!spec || spec->key == "profiles")
                        ? faceProfile(face, last, m_host.sketchShown) : Json{{"face", face}};
            return p;
        }
        if (kind == PickKind::JointOrigin || kind == PickKind::Faces || kind == PickKind::EdgesFaces || kind == PickKind::Plane || kind == PickKind::Target) {
            p.value = face;
            return p;
        }
    }
    // A hole's place: a round edge is its centre, on the flat face beside it (SolidCraft's).
    if (r.item.kind == cc::render::PickKind::Edge && mi < mesh->edges.size() && spec && spec->key == "_facepts") {
        const std::string body = r.item.object.substr(0, r.item.object.find('@'));
        const cc::doc::Body* b = last->finalState->body(body);
        const auto topology = b ? b->topology() : nullptr;
        const size_t ei = mesh->edges[mi].topoIndex;
        if (!topology || ei >= size_t(topology->edges.Extent()) || ei >= topology->edgeFaces.size())
            return std::nullopt;
        try {
            BRepAdaptor_Curve cu(TopoDS::Edge(topology->edges(int(ei) + 1)));
            if (cu.GetType() != GeomAbs_Circle)
                return std::nullopt;
            for (int fi : topology->edgeFaces[ei])
                if (BRepAdaptor_Surface(TopoDS::Face(topology->faces(fi + 1)), false).GetType() == GeomAbs_Plane) {
                    p.value = {{"body", r.item.object}, {"kind", "face"}, {"topo", fi}};
                    const gp_Pnt c = cu.Circle().Location();
                    p.at = QVector3D(float(c.X()), float(c.Y()), float(c.Z()));
                    return p;
                }
        } catch (const Standard_Failure&) {
        }
        return std::nullopt;
    }
    // A point's field: a round edge is its centre (SolidCraft's; the core takes a circle's axis as its centre), kept as the
    // edge so the centre follows the model.
    if (r.item.kind == cc::render::PickKind::Edge && mi < mesh->edges.size() && kind == PickKind::Point) {
        const cc::doc::Body* b = last->finalState->body(r.item.object.substr(0, r.item.object.find('@')));
        const auto topology = b ? b->topology() : nullptr;
        const int ei = int(mesh->edges[mi].topoIndex);
        try {
            if (!topology || ei >= topology->edges.Extent() ||
                BRepAdaptor_Curve(TopoDS::Edge(topology->edges(ei + 1))).GetType() != GeomAbs_Circle)
                return std::nullopt;
        } catch (const Standard_Failure&) {
            return std::nullopt;
        }
        p.value = {{"body", r.item.object}, {"kind", "edge"}, {"topo", ei}};
        return p;
    }
    if (r.item.kind == cc::render::PickKind::Edge && mi < mesh->edges.size() &&
        (kind == PickKind::JointOrigin || kind == PickKind::Edges || kind == PickKind::EdgesProfiles || kind == PickKind::EdgesFaces || kind == PickKind::Axis || kind == PickKind::Path)) {
        p.value = {{"body", r.item.object}, {"kind", "edge"}, {"topo", int(mesh->edges[mi].topoIndex)}};
        return p;
    }
    if (r.item.kind == cc::render::PickKind::Vertex && (kind == PickKind::Point || kind == PickKind::Target || kind == PickKind::JointOrigin)) {
        p.value = {{"body", r.item.object}, {"kind", "vertex"}, {"topo", r.item.index}};
        return p;
    }
    if (r.item.kind == cc::render::PickKind::Vertex && autoTarget && offPlane(gp_Pnt(world.x(), world.y(), world.z()))) {
        p.value = {{"body", r.item.object}, {"kind", "vertex"}, {"topo", r.item.index}};
        p.target = true;
        return p;
    }
    return std::nullopt;
}

bool FeatureCommand::timelinePicked(const std::vector<std::string>& ids, bool switchToFeatures)
{
    // Reusable curves (and complete sketch chains) are selectable from the
    // browser as well as the viewport. Keep a multi-edge section/guide grouped.
    if (Field* f = activeSelect(); f && f->spec->pick == PickKind::Path && ids.size() == 1 && ids.front() != m_editing) {
        const auto last = m_host.last();
        if (last && last->finalState)
            if (const auto at = last->finalState->sketches.find(ids.front()); at != last->finalState->sketches.end() && at->second) {
                Json refs = Json::array();
                std::set<std::string> seen;
                for (const auto& curve : at->second->edgeCurves)
                    if (!curve.empty() && seen.insert(curve).second)
                        refs.push_back({{"sketch", ids.front()}, {"curve", curve}});
                if (!refs.empty()) {
                    if (f->spec->pathGroups)
                        usePick(f, Pick{refs.size() == 1 ? refs.front() : refs});
                    else
                        for (const auto& ref : refs)
                            usePick(f, Pick{ref});
                    return true;
                }
            }
    }
    if (Field* f = activeSelect(); f && f->spec->pick == PickKind::Sketch && ids.size() == 1) {
        if (auto p = fromReference(PickKind::Sketch, "sketch:" + ids.front())) {
            usePick(f, std::move(p));
            return true;
        }
    }
    // A sketch clicked on the timeline while Extrude is open (SolidCraft's, from its History): its profiles, as an extrude
    // means them (outer ones and islands), in place of what Profiles had.
    if (m_spec.type == "extrude" && ids.size() == 1)
        if (const auto def = m_doc->definition(); def)
            if (const auto ft = def->feature(ids.front()); ft && ft->type == "sketch")
                if (Field* pf = field("profiles"); pf && pf->select >= 0) {
                    std::vector<Pick> picks = sketchProfiles(ft->id);
                    if (picks.empty())
                        return false;
                    pf->picks = std::move(picks);
                    pf->stored = Json();
                    pf->repicked = true;
                    m_defaultTaken = false;
                    m_panel->setActive(pf->select);
                    setFilter(pf->spec->pick);
                    m_host.status(tr("%1: its profiles taken").arg(QString::fromStdString(ft->name)));
                    refresh();
                    schedulePreview();
                    return true;
                }
    Field* f = field("_features");
    if (!f)
        return false;
    // Only for a feature it could copy (not a sketch or a datum, nor the one being edited): a click elsewhere on the
    // timeline doesn't turn the dialog over.
    const auto def0 = m_doc->definition();
    const bool copyable = std::any_of(ids.begin(), ids.end(), [&](const std::string& id) {
        const auto ft = def0 ? def0->feature(id) : nullptr;
        return ft && id != m_editing && ft->type != "sketch" && ft->type != "plane" && ft->type != "axis" && ft->type != "point";
    });
    if (switchToFeatures && copyable) {
        if (Field* type = field("type"); type && type->choice)
            for (int i = 0; i < int(type->spec->choices.size()); ++i)
                if (type->spec->choices[size_t(i)].second == "features")
                    type->choice->setCurrentIndex(i);
        refresh();
    }
    const Values v = values();
    if (f->spec->shown && !f->spec->shown(v))
        return false;   // (it's picking bodies or faces just now)
    const auto def = m_doc->definition();
    bool added = false;
    for (const std::string& id : ids) {
        const auto feature = def ? def->feature(id) : nullptr;
        if (!feature)
            continue;
        if (feature->type == "sketch" || feature->type == "plane" || feature->type == "axis" || feature->type == "point") {
            m_host.status(tr("%1 makes no geometry to repeat").arg(QString::fromStdString(feature->name)));
            continue;
        }
        if (feature->id == m_editing)
            continue;   // (the pattern being edited isn't one of its own)
        adoptStored(*f);   // editing: added to what it had
        if (std::none_of(f->picks.begin(), f->picks.end(), [&](const Pick& q) { return q.value == Json(feature->id); })) {
            Pick p;
            p.value = feature->id;
            f->picks.push_back(p);
            added = true;
        }
    }
    if (added) {
        f->repicked = true;
        refresh();
        schedulePreview();
    }
    return true;
}

std::vector<FeatureCommand::Pick> FeatureCommand::textLetters(const Pick& letter) const
{
    // As Fusion's: a click on one letter takes the whole text (each letter a profile, its holes kept).
    std::vector<Pick> out;
    const auto last = m_host.last();
    if (!last || !last->finalState || letter.ref.rfind("profile:", 0) != 0)
        return out;
    const size_t c = letter.ref.rfind(':');
    const std::string sk = letter.ref.substr(8, c - 8);
    const size_t i = size_t(std::atoi(letter.ref.c_str() + c + 1));
    const auto it = last->finalState->sketches.find(sk);
    if (it == last->finalState->sketches.end() || !it->second || i >= it->second->profiles.size() ||
        it->second->profiles[i].text.empty())
        return out;
    const auto& profiles = it->second->profiles;
    for (size_t k = 0; k < profiles.size(); ++k)
        if (profiles[k].text == profiles[i].text)
            if (auto p = fromReference(PickKind::Profiles, "profile:" + sk + ":" + std::to_string(k)))
                out.push_back(*p);
    return out;
}

std::vector<FeatureCommand::Pick> FeatureCommand::curveChain(const Pick& start) const
{
    std::vector<Pick> out{start};
    const auto last = m_host.last();
    if (!last || !last->finalState)
        return out;
    const std::string sk = start.value.value("sketch", std::string()), first = start.value.value("curve", std::string());
    const auto it = last->finalState->sketches.find(sk);
    if (it == last->finalState->sketches.end() || !it->second || !it->second->solved)
        return out;
    const cc::sketch::Sketch& s = *it->second->solved;
    // Ends by where they are (joined curves may share a point or only be made coincident).
    auto where = [&](const std::string& id) -> std::optional<std::pair<long long, long long>> {
        const cc::sketch::Point* q = s.point(id);
        if (!q)
            return std::nullopt;
        return std::make_pair(std::llround(q->x * 1e5), std::llround(q->y * 1e5));
    };
    auto ends = [&](const cc::sketch::Curve& c) {
        std::vector<std::pair<long long, long long>> e;
        if (c.type == cc::sketch::CurveType::Circle || c.type == cc::sketch::CurveType::Ellipse || c.a.empty() || c.b.empty())
            return e;
        for (const std::string& id : {c.a, c.b})
            if (auto w = where(id))
                e.push_back(*w);
        return e;
    };
    std::map<std::pair<long long, long long>, std::vector<const cc::sketch::Curve*>> at;
    for (const cc::sketch::Curve& c : s.curves)
        if (!c.construction)
            for (const auto& e : ends(c))
                at[e].push_back(&c);
    std::set<std::string> taken{first};
    std::vector<const cc::sketch::Curve*> todo;
    if (const cc::sketch::Curve* c = s.curve(first))
        todo.push_back(c);
    while (!todo.empty()) {
        const cc::sketch::Curve* c = todo.back();
        todo.pop_back();
        for (const auto& e : ends(*c)) {
            const auto& there = at[e];
            if (there.size() != 2)
                continue;   // a branch or a free end: the chain stops
            for (const cc::sketch::Curve* n : there)
                if (taken.insert(n->id).second) {
                    if (auto pick = fromReference(PickKind::Path, "sketch:" + sk + "/curve:" + n->id)) {
                        out.push_back(*pick);
                        todo.push_back(n);
                    }
                }
        }
    }
    return out;
}

void FeatureCommand::pickAt(QPointF logical, bool add)
{
    Field* f = activeSelect();
    if (!f)
        return;
    if (pressPullReroute(logical))
        return;   // (an edge, a curved or blend face: where Q sends it; this dialog closes)
    std::optional<Pick> p = pickFor(f->spec->pick, logical, f->spec);
    if (!p && (m_spec.type == "pattern" || m_spec.type == "mirror") && f->spec->key.rfind("_", 0) == 0 && f->spec->key != "_extent") {
        // A sketch clicked for a pattern's or mirror's objects (SolidCraft's): why not, and what to do instead.
        for (const cc::render::PickHit& h : m_viewport->view()->pickList(logical)) {
            if (h.hidden)
                continue;
            if (!h.model() && (h.ref.rfind("sketch:", 0) == 0 || h.ref.rfind("profile:", 0) == 0)) {
                const QString why = tr("Pick bodies or features: a sketch is neither. Repeat its curves with the sketch's own "
                                       "Pattern or Mirror, or extrude it first.");
                showNote(why);
                m_note->setProperty("guide", false);
                m_host.status(why);
                return;
            }
            break;
        }
    }
    if (!p && f->spec->cylindersOnly) {
        m_host.status(tr("Pick a round face"));
        return;
    }
    if (!p && f->spec->linesOnly) {
        m_host.status(tr("Pick a straight edge"));
        return;
    }
    m_pickAdds = add;   // (Shift / Ctrl: a hole's place added, not instead)
    QPointer<FeatureCommand> self(this);
    usePick(f, std::move(p));
    if (self)
        m_pickAdds = false;
}

bool FeatureCommand::pickBody(const std::string& object)
{
    Field* f = activeSelect();
    if (!f || f->spec->pick != PickKind::Bodies || m_viewport->scene().indexOf(object) < 0)
        return false;
    Pick p;
    p.value = object;
    p.item = cc::render::SelectionItem{object, cc::render::PickKind::Body, -1};
    m_pickPoint = {};
    usePick(f, std::move(p));
    return true;
}

bool FeatureCommand::pickHit(const cc::render::PickHit& hit)
{
    // (Select Other's row chosen: as a click on it.)
    Field* f = activeSelect();
    if (!f)
        return false;
    std::optional<Pick> p = pickFromHit(f->spec->pick, hit, f->spec);
    if (!p)
        return false;
    m_pickPoint = hit.point;
    usePick(f, std::move(p));
    return true;
}

void FeatureCommand::groupPick(Field& f, const Pick& p, bool toggle)
{
    adoptStored(f);
    f.repicked = true;
    auto list = [](const Json& v) { return v.is_array() ? v : Json::array({v}); };
    auto same = [&](Json a, Json b) {
        if (const auto st = baseState()) {
            try {
                cc::doc::bindReferences(a, *st);
                cc::doc::bindReferences(b, *st);
            } catch (const std::exception&) {
            }
        }
        return a == b;
    };
    // Toggle only the clicked segments, retaining the rest of their chain.
    Json incoming = list(p.value);
    bool allPresent = true;
    for (const auto& v : incoming) {
        bool found = false;
        for (const auto& group : f.picks)
            for (const auto& q : list(group.value))
                found |= same(v, q);
        allPresent &= found;
    }
    if (allPresent) {
        if (!toggle)
            return;
        for (size_t i = f.picks.size(); i-- > 0;) {
            Json remaining = Json::array();
            for (const auto& q : list(f.picks[i].value))
                if (std::none_of(incoming.begin(), incoming.end(), [&](const Json& v) { return same(q, v); }))
                    remaining.push_back(q);
            if (remaining.empty()) {
                f.picks.erase(f.picks.begin() + i);
                if (f.groupTarget == int(i))
                    f.groupTarget = -1;
                else if (f.groupTarget > int(i))
                    --f.groupTarget;
            } else {
                f.picks[i] = Pick{remaining.size() == 1 ? remaining.front() : remaining};
            }
        }
        return;
    }
    // A browser chain can contain segments already selected individually.
    Json added = Json::array();
    for (const auto& v : incoming) {
        bool found = false;
        for (const auto& group : f.picks)
            for (const auto& q : list(group.value))
                found |= same(v, q);
        if (!found)
            added.push_back(v);
    }
    std::vector<size_t> targets;
    if (f.groupTarget >= 0 && size_t(f.groupTarget) < f.picks.size()) {
        targets.push_back(size_t(f.groupTarget));
    } else if (f.groupTarget == -1) {
        const auto ends = pathEnds(added);
        for (size_t i = 0; i < f.picks.size(); ++i) {
            const auto other = pathEnds(f.picks[i].value);
            if (std::any_of(ends.begin(), ends.end(), [&](const gp_Pnt& a) {
                    return std::any_of(other.begin(), other.end(), [&](const gp_Pnt& b) { return a.Distance(b) < 1e-5; });
                }))
                targets.push_back(i);
        }
    }
    if (targets.empty()) {
        f.picks.push_back(Pick{added.size() == 1 ? added.front() : added});
        if (f.groupTarget == -2)
            f.groupTarget = int(f.picks.size()) - 1;
    } else {
        const size_t first = targets.front();
        Json chain = list(f.picks[first].value);
        for (const auto& v : added)
            chain.push_back(v);
        for (size_t n = 1; n < targets.size(); ++n)
            for (const auto& v : list(f.picks[targets[n]].value))
                chain.push_back(v);
        f.picks[first] = Pick{chain};
        for (size_t n = targets.size(); n-- > 1;)
            f.picks.erase(f.picks.begin() + targets[n]);
    }
}

void FeatureCommand::usePick(Field* f, std::optional<Pick> p)
{
    if (p && !p->at)
        p->at = m_pickPoint;   // (where it was clicked: an offset face's arrow stands there)
    // A hole on a face: the face and where on it (a round edge: its centre). A shown sketch point on the face within 8 px of
    // the click: there, exactly (SolidCraft's sketch-point snap).
    if (p && f->spec->key == "_facepts") {
        QVector3D at = *p->at;
        if (const auto last = m_host.last(); last && last->finalState) {
            QPointF clicked;
            const bool seen = m_viewport->view()->toPixels(at, clicked);
            const auto pl = planeOf({{"face", p->value}});
            double best = 8.0;
            if (seen && pl)
                for (const auto& [sid, g] : last->finalState->sketches) {
                    if (!g || !g->solved || (m_host.sketchShown && !m_host.sketchShown(sid)))
                        continue;
                    for (const auto& sp : g->solved->points) {
                        const gp_Pnt w = g->frame.Location().Translated(gp_Vec(g->frame.XDirection()) * sp.x +
                                                                        gp_Vec(g->frame.YDirection()) * sp.y);
                        if (std::abs(gp_Vec(gp_Pnt(pl->p[0], pl->p[1], pl->p[2]), w).Dot(gp_Vec(pl->n[0], pl->n[1], pl->n[2]))) > 1e-4)
                            continue;   // (not on the face's plane)
                        QVector3D wq(float(w.X()), float(w.Y()), float(w.Z()));
                        toPlaced(&wq, nullptr);
                        QPointF px;
                        if (!m_viewport->view()->toPixels(wq, px))
                            continue;
                        const double dpx = std::hypot(px.x() - clicked.x(), px.y() - clicked.y());
                        if (dpx <= best) {
                            best = dpx;
                            at = QVector3D(float(w.X()), float(w.Y()), float(w.Z()));
                        }
                    }
                }
        }
        p->value = {{"ref", p->value}, {"at", Json::array({at.x(), at.y(), at.z()})}};
        p->item.reset();   // (many points on one face)
    }
    if (!p) {
        m_host.status(tr("Pick what %1 takes").arg(f->spec->label));
        if (m_spec.compact && m_awaiting) {
            showNote(fieldTip(*f->spec));
            m_note->setProperty("guide", false);
        }
        return;
    }
    // Combine: the target isn't one of its own tools (SolidCraft's).
    if (m_spec.type == "combine" && f->spec->key == "tools")
        if (const Field* t = field("target"); t && !t->picks.empty() && t->picks.front().value == p->value) {
            const QString why = tr("A body can't be combined with itself: pick another body as a tool.");
            showNote(why);
            m_note->setProperty("guide", false);
            m_host.status(why);
            return;
        }
    m_awaiting = false;
    showNote({});
    if (f->spec->pathGroups) {
        groupPick(*f, *p);
        refresh();
        schedulePreview();
        return;
    }
    // A profile taken by default (the last sketch's lone one): a first click on it keeps it, one on another of its sketch's
    // profiles adds to it, one off the profiles' plane (a vertex, a plane) is where it goes up to; anything else starts again.
    if (m_defaultTaken && f->spec->key == "profiles") {
        m_defaultTaken = false;
        const bool same = std::any_of(f->picks.begin(), f->picks.end(), [&](const Pick& q) { return q.value == p->value; });
        if (same) {
            m_host.status(tr("%1 taken").arg(pickName(*p)));
            refresh();
            schedulePreview();
            return;
        }
        const bool sameSketch = !f->picks.empty() && f->picks.front().value.is_object() && p->value.is_object() &&
                                p->value.contains("sketch") && f->picks.front().value.value("sketch", Json()) == p->value["sketch"];
        if (!sameSketch && !p->target)
            f->picks.clear();
        smartAfterPicks();
    }
    if ((p->target && f->spec->key == "profiles") ||
        (m_spec.type == "hole" && f->spec->key == "to" && get(values(), "extent") == "distance")) {
        takeTarget(*p);
        return;
    }
    // Extrude's profiles are on one plane (the first's). One on another plane isn't added: the
    // extrude's distance becomes the distance to it, along the extrude (the Secondary field takes
    // profiles on other planes).
    if (m_spec.type == "extrude" && f->spec->key == "profiles" && !f->picks.empty() &&
        std::none_of(f->picks.begin(), f->picks.end(), [&](const Pick& q) { return q.value == p->value; })) {
        const auto first = planeOf(f->picks.front().value), cand = planeOf(p->value);
        if (first && cand) {
            const gp_Dir n1(first->n[0], first->n[1], first->n[2]), n2(cand->n[0], cand->n[1], cand->n[2]);
            const gp_Vec off(gp_Pnt(first->p[0], first->p[1], first->p[2]), gp_Pnt(cand->p[0], cand->p[1], cand->p[2]));
            const bool coplanar = n1.IsParallel(n2, 1e-6) && std::abs(off.Dot(gp_Vec(n1))) < 1e-4;
            if (!coplanar) {
                QVector3D base, dir;
                if (arrowFrame(base, dir)) {
                    const QVector3D c(float(cand->p[0]), float(cand->p[1]), float(cand->p[2]));
                    const double dist = std::round(QVector3D::dotProduct(c - base, dir) * 1000) / 1000;
                    if (Field* df = field("distance"); df && df->value) {
                        QString text = QString::number(dist, 'f', 3);
                        while (text.contains('.') && (text.endsWith('0') || text.endsWith('.')))
                            text.chop(1);
                        df->value->setText(text + QStringLiteral(" mm"));
                    }
                    m_host.status(tr("Not on the profiles' plane: the distance to it (Secondary Profiles takes it as a profile)"));
                }
                refresh();
                schedulePreview();
                return;
            }
        }
    }
    // Fusion's chain selection: a sketch curve picked for a path or boundary brings the curves joined to it end to end, as far
    // as a place where three meet; picked again, they come out together.
    if (f->spec->chain && f->spec->pick == PickKind::Path && p->value.is_object() && p->value.contains("curve")) {
        const std::vector<Pick> chain = curveChain(*p);
        if (chain.size() > 1) {
            adoptStored(*f);
            f->repicked = true;
            auto has = [&](const Pick& c) {
                return std::find_if(f->picks.begin(), f->picks.end(), [&](const Pick& q) { return q.value == c.value; });
            };
            if (has(*p) != f->picks.end()) {
                for (const Pick& c : chain)
                    if (auto at = has(c); at != f->picks.end())
                        f->picks.erase(at);
            } else {
                for (const Pick& c : chain)
                    if (has(c) == f->picks.end())
                        f->picks.push_back(c);
            }
            refresh();
            schedulePreview();
            return;
        }
    }
    // A letter of a sketch text: the whole text comes in (or, any of it picked already, goes out) together.
    if (f->spec->multi && (f->spec->pick == PickKind::Profiles || f->spec->pick == PickKind::EdgesProfiles)) {
        const std::vector<Pick> letters = textLetters(*p);
        if (letters.size() > 1) {
            adoptStored(*f);
            f->repicked = true;
            auto has = [&](const Pick& c) {
                return std::find_if(f->picks.begin(), f->picks.end(), [&](const Pick& q) { return q.value == c.value; });
            };
            const bool any = std::any_of(letters.begin(), letters.end(), [&](const Pick& c) { return has(c) != f->picks.end(); });
            for (const Pick& c : letters)
                if (auto at = has(c); any && at != f->picks.end())
                    f->picks.erase(at);
                else if (!any)
                    f->picks.push_back(c);
            refresh();
            schedulePreview();
            return;
        }
    }
    if (m_spec.solidworksMate && f->spec->key == "_entities" && f->picks.size() >= 2 &&
        std::none_of(f->picks.begin(), f->picks.end(), [&](const Pick& q) { return q.value == p->value; })) {
        // SolidWorks' pinned PropertyManager: the two picked are a mate; a third pick starts the next one.
        const Pick next = *p;
        QPointer<FeatureCommand> self(this);
        const bool added = addMate(true);
        if (!self)
            return;
        const QString why = m_previewProblem;
        if (Field* e = field("_entities")) {
            e->picks.push_back(next);
            e->repicked = true;
        }
        refresh();
        schedulePreview();
        if (!added && !why.isEmpty())
            m_host.status(tr("That mate isn't added: %1").arg(why));   // (said again: the pick just made says "pick another")
        return;
    }
    adoptStored(*f);      // editing: a pick adds to what it had (a single pick's field: replaces it)
    f->repicked = true;
    auto it = std::find_if(f->picks.begin(), f->picks.end(), [&](const Pick& q) { return q.value == p->value; });
    if (it != f->picks.end()) {
        f->picks.erase(it);   // picked again: out
    } else {
        // A hole's place (SolidCraft's single placement): a new click puts the hole there instead; Shift / Ctrl adds one.
        const bool holePlace = m_spec.type == "hole" && f->spec->key == "_facepts";
        const bool replaced = holePlace && !m_pickAdds && !f->picks.empty();
        if (!f->spec->multi || (holePlace && !m_pickAdds))
            f->picks.clear();
        if (f->spec->maxPicks > 0 && int(f->picks.size()) >= f->spec->maxPicks)
            f->picks.erase(f->picks.begin());
        if (holePlace)
            m_host.status(replaced ? tr("The hole moved there (Shift-click adds another place)")
                          : m_pickAdds && !f->picks.empty() ? tr("Another place: %1 holes (Shift-click adds more)").arg(f->picks.size() + 1)
                                                            : tr("The hole goes there (Shift-click adds another place)"));
        f->picks.push_back(*p);
        if (m_spec.type == "thread" && f->spec->key == "faces" && f->picks.size() == 1)
            threadSizeFromPick(*p);
        advanceSelection(f);
    }
    if (m_spec.type == "hole")
        holeAfterPick(f);
    refresh();
    schedulePreview();
}

void FeatureCommand::advanceSelection(Field* f)
{
    // A single pick done (or a selection full): on to the next selection still empty (Fusion's order).
    if (!f->spec->multi || (f->spec->maxPicks > 0 && int(f->picks.size()) >= f->spec->maxPicks)) {
        const Values v = values();
        bool after = false;
        for (Field& g : m_fields) {
            if (&g == f) {
                after = true;
                continue;
            }
            if (after && g.select >= 0 && g.picks.empty() && g.stored.is_null() && !g.spec->optional &&
                (!g.spec->shown || g.spec->shown(v))) {
                m_panel->setActive(g.select);
                setFilter(g.spec->pick);
                break;
            }
        }
    }
}

bool FeatureCommand::canBoxSelect()
{
    const Field* f = activeSelect();
    // A placement on a face needs a precise click location.
    return m_pressed && !m_dragging && f && f->spec->key != "_facepts";
}

void FeatureCommand::selectBox(const cc::render::SelectionBox& box)
{
    Field* f = activeSelect();
    if (!f)
        return;
    auto* view = m_viewport->view();
    const auto kind = f->spec->pick;
    const bool toggle = box.modifiers.testFlag(Qt::ControlModifier);
    std::vector<Pick> picks;
    std::set<std::string> seen;
    auto collect = [&](Pick p) {
        if (!p.target && seen.insert(p.value.dump()).second)
            picks.push_back(std::move(p));
    };
    // Keep the identity of each region, even where a sketch lies on a body.
    if (kind != PickKind::Edges && kind != PickKind::EdgesFaces && kind != PickKind::Faces &&
        kind != PickKind::Bodies && kind != PickKind::Features)
        for (const auto& ref : view->boxReferences(box))
            if (auto p = fromReference(kind, ref))
                collect(std::move(*p));

    auto filter = m_viewport->selectionFilter();
    // A face click in Fillet means its whole perimeter. Crossing the middle
    // of a face must never pull in unrelated edges outside the box.
    if (kind == PickKind::EdgesFaces)
        filter.faces = false;
    if (kind == PickKind::Point || kind == PickKind::JointOrigin)
        filter.faces = filter.edges = false;
    if (kind == PickKind::Profiles)
        filter.vertices = filter.edges = false;
    if (kind == PickKind::Direction)
        filter.faces = false;
    if (picks.empty() || kind == PickKind::Path || kind == PickKind::EdgesProfiles) {
        for (const auto& item : view->boxItems(box, filter)) {
            cc::render::PickHit h;
            h.item = item;
            h.objectIndex = m_viewport->scene().indexOf(item.object);
            h.kind = item.kind == cc::render::PickKind::Edge ? cc::render::HitKind::Edge :
                     item.kind == cc::render::PickKind::Vertex ? cc::render::HitKind::Vertex : cc::render::HitKind::Face;
            if (kind == PickKind::Profiles && item.kind == cc::render::PickKind::Face) {
                // There is no click point at which to resolve a particular subregion.
                auto p = pickFromHit(PickKind::Faces, h);
                if (!p || !planeOf({{"face", p->value}}))
                    continue;
                p->value = m_spec.type == "extrude" && f->spec->key == "profiles"
                               ? faceProfile(p->value, m_host.last(), m_host.sketchShown) : Json{{"face", p->value}};
                collect(std::move(*p));
            } else if (auto p = pickFromHit(kind, h, f->spec)) {
                if (m_spec.type == "combine" && f->spec->key == "tools")
                    if (const Field* t = field("target"); t && !t->picks.empty() && t->picks.front().value == p->value)
                        continue;
                collect(std::move(*p));
            }
        }
    }
    if (picks.empty()) {
        m_host.status(tr("No matching items for %1").arg(f->spec->label));
        return;
    }
    if (!f->spec->multi) {
        if (picks.size() != 1) {
            m_host.status(tr("Select just one item for %1").arg(f->spec->label));
            return;
        }
        if (toggle || f->picks.empty() || f->picks.front().value != picks.front().value) {
            m_pickPoint = {};
            usePick(f, std::move(picks.front()));
        }
        return;
    }
    // Update the field as a set. Generate just one preview, irrespective of
    // how many edges, regions or bodies the user enclosed.
    adoptStored(*f);
    const bool initial = m_defaultTaken && f->spec->key == "profiles";
    const bool grouped = f->spec->pathGroups;
    if (grouped) {
        for (const auto& p : picks)
            groupPick(*f, p, toggle);
    } else {
        std::vector<Pick> result = initial && !toggle && !(box.modifiers & Qt::ShiftModifier) ? std::vector<Pick>{} : f->picks;
        std::set<std::string> present;
        for (const auto& p : result)
            present.insert(p.value.dump());
        if (toggle)
            std::erase_if(result, [&](const Pick& p) { return seen.count(p.value.dump()); });
        for (auto& p : picks) {
            if (present.count(p.value.dump()))
                continue;
            if (m_spec.type == "extrude" && f->spec->key == "profiles" && !result.empty()) {
                const auto a = planeOf(result.front().value), b = planeOf(p.value);
                if (!a || !b)
                    continue;
                const gp_Dir n(a->n[0], a->n[1], a->n[2]);
                const gp_Vec delta(b->p[0] - a->p[0], b->p[1] - a->p[1], b->p[2] - a->p[2]);
                if (!n.IsParallel(gp_Dir(b->n[0], b->n[1], b->n[2]), 1e-6) || std::abs(delta.Dot(gp_Vec(n))) >= 1e-4)
                    continue;
            }
            result.push_back(std::move(p));
        }
        const int limit = m_spec.solidworksMate && f->spec->key == "_entities" ? 2 : f->spec->maxPicks;
        if (limit > 0 && int(result.size()) > limit) {
            m_host.status(tr("%1 takes at most %2 items").arg(f->spec->label).arg(limit));
            return;
        }
        const bool first = f->picks.empty();
        f->picks = std::move(result);
        if (first && m_spec.type == "thread" && f->spec->key == "faces" && !f->picks.empty())
            threadSizeFromPick(f->picks.front());
    }
    if (initial)
        m_defaultTaken = false;
    m_awaiting = false;
    f->repicked = true;
    showNote({});
    advanceSelection(f);
    if (m_spec.type == "hole")
        holeAfterPick(f);
    refresh();
    schedulePreview();
}

bool FeatureCommand::mousePress(QMouseEvent* e)
{
    if (e->button() != Qt::LeftButton)
        return false;
    m_typing = false;   // (typing after a click starts afresh)
    m_refArmed = -1;    // (a hole's reference box: only right after its pick)
    if (m_valueBox && m_valueBox->isVisible())
        m_valueBox->selectAll();
    if (m_spec.type == "fillet") {
        // A variable fillet's mid point: its dot slides along the edge, its arrow sets its radius.
        bool slide = false;
        const int i = midHandleAt(e->position(), &slide);
        if (i >= 0 && handleRadius(i)) {
            m_midDrag = i;
            m_midDragSlide = slide;
            m_dragging = true;
            m_dragSide = 4;
            QLineEdit* radius = handleRadius(i);   // (a mid point's, or a spline's control radius)
            m_dragStartText = slide ? m_mids[size_t(i)].at->text() : radius->text();
            m_dragGrab = slide ? 0.0 : midLineParam(e->position(), i) - lengthOf(radius->text()).value_or(0);
            m_previewTimer->setInterval(180);
            m_viewport->view()->setCursor(Qt::ClosedHandCursor);
            return true;
        }
    }
    if (const int side = arrowAt(e->position())) {
        // An arrow: dragged along its line, its side's distance following.
        auto dist = side == 2 ? distance2Value() : distanceValue();
        m_dragReach = false;
        if (side == 1 && m_spec.type == "extrude" && get(values(), "extent") != "distance") {
            QVector3D b, d;
            if (arrowFrame(b, d))
                dist = toolReach(b, d);
            m_dragReach = dist.has_value();   // (a distance once it moves)
        }
        // Revolve at Full: its handle at a whole turn; dragged, it's an angle (one side) from there.
        if (m_spec.type == "revolve" && revolveFull()) {
            if (Field* ef = field("extent"); ef && ef->choice)
                for (int i = 0; i < int(ef->spec->choices.size()); ++i)
                    if (ef->spec->choices[size_t(i)].second == "angle")
                        ef->choice->setCurrentIndex(i);
            if (Field* dr = field("direction"); dr && dr->choice)
                dr->choice->setCurrentIndex(0);
            if (Field* af = field("angle"); af && af->value)
                af->value->setText(QStringLiteral("360 deg"));
            dist = 360.0;
        }
        m_dragging = true;
        m_dragSide = side;
        // These handles depend on the selection, not the distance or radius.
        // Reuse the model-space frame for picking, stops, stretch and drawing.
        if (m_spec.type == "extrude" || m_spec.type == "fillet" || m_spec.type == "chamfer") {
            QVector3D base, dir;
            if (arrowFrame(base, dir))
                m_dragFrame = std::make_pair(base, dir);
        }
        if (m_spec.dial)
            m_dialPrev = dialAngle(e->position());
        if (const Field* df = field(dragKey()); df && df->value)
            m_dragStartText = df->value->text();
        // Symmetric, the whole length: the arrow stands at half of it (as it's grabbed and dragged).
        double shown = dist ? *dist : 0.0;
        if (side == 1 && !m_spec.dial && get(values(), "direction") == "symmetric" && get(values(), "measure") == "whole")
            shown /= 2;
        // Revolve's handles stand where their angle puts them on the arc: Symmetric at half the angle either way, Two Sides'
        // second at minus Angle 2.
        if (m_spec.type == "revolve") {
            const bool sym = get(values(), "direction") == "symmetric";
            shown = side == 2 ? -(sym ? distanceValue().value_or(0) / 2 : shown) : (sym ? shown / 2 : shown);
        }
        m_dragGrab = (m_spec.dial ? m_dialPrev : lineParam(e->position(), side)) - shown;
        // The faces this side's arrow can stop at.
        m_stops.clear();
        m_stopAt = -1;
        QVector3D b, d;
        if (m_spec.type == "extrude" && !m_spec.dial && arrowFrame(b, d))
            m_stops = faceStops(b, side == 2 ? -d : d);
        m_previewTimer->setInterval(180);   // the exact preview when the mouse pauses; till then stretched
        m_viewport->view()->setCursor(Qt::ClosedHandCursor);
        return true;
    }
    m_pressed = true;
    m_pressAt = e->position();
    return true;   // a click picks (the view's own selection stays as it was)
}

bool FeatureCommand::mouseMove(QMouseEvent* e)
{
    if (m_dragging && m_dragSide == 4 && m_midDrag >= 0 && size_t(m_midDrag) < m_mids.size() && handleRadius(m_midDrag)) {
        const bool free = freeDrag(e->modifiers());
        const MidRow& r = m_mids[size_t(m_midDrag)];
        QLineEdit* radius = handleRadius(m_midDrag);
        if (m_midDragSlide) {
            // Along the edge: hundredths (Alt or Ctrl: thousandths), inside the ends.
            const double step = free ? 0.001 : 0.01;
            const double t = std::clamp(std::round(edgeParamAt(e->position()) / step) * step, step, 1.0 - step);
            const QString text = draggedText(t, step, "");
            if (r.at->text() != text)
                r.at->setText(text);
        } else {
            // Its radius: the zoom's steps, above zero (as the other arrows').
            const double step = free ? 0.0 : dragStep(halfViewHeight());
            double t = midLineParam(e->position(), m_midDrag) - m_dragGrab;
            if (!free)
                t = std::round(t / step) * step;
            t = std::max(t, free ? 0.001 : step);
            const QString text = draggedText(t, step, "mm");
            if (radius->text() != text)
                radius->setText(text);
        }
        return true;
    }
    if (m_dragging) {
        double t = 0;
        double step = 0.5;
        const bool free = freeDrag(e->modifiers());
        if (m_spec.dial) {
            // Round the dial: the mouse's angle, kept continuous past a half turn.
            double a = dialAngle(e->position());
            while (a - m_dialPrev > 180)
                a -= 360;
            while (a - m_dialPrev < -180)
                a += 360;
            m_dialPrev = a;
            // In the spec's steps (Revolve's 5 degrees, a draft's 1; SolidCraft's), Alt or Ctrl free (tenths).
            step = free ? 0.1 : std::max(0.1, m_spec.dialStep);
            t = std::round((a - m_dragGrab) / step) * step;
            if (std::abs(t) < 0.05)
                t = 0;
            if (m_spec.type == "revolve") {
                // The handle's angle on the arc to the value: Symmetric, twice it (either handle); Two Sides' second, minus it.
                // No more than a whole turn; at 0 it's refused, the handle left there to drag back.
                const bool sym = get(values(), "direction") == "symmetric";
                if (m_dragSide == 2)
                    t = -t;
                if (sym)
                    t *= 2;
                t = std::clamp(t, 0.0, 360.0);
            }
        } else {
            t = lineParam(e->position(), m_dragSide) - m_dragGrab;
            if (m_dragReach) {
                // Up to next (...) dragged: a distance from here on.
                m_dragReach = false;
                if (Field* ef = field("extent"); ef && ef->choice)
                    for (int i = 0; i < int(ef->spec->choices.size()); ++i)
                        if (ef->spec->choices[size_t(i)].second == "distance")
                            ef->choice->setCurrentIndex(i);
            }
            // A flat face the tip comes within 8 px of: its distance exactly. Else round steps that follow the zoom (Alt
            // or Ctrl: neither, the value where the mouse is).
            step = free ? 0.0 : dragStep(halfViewHeight());
            m_stopAt = -1;
            if (!free && !m_stops.empty()) {
                QVector3D b, d;
                QPointF tip;
                if (arrowFrame(b, d) && (toPlaced(&b, &d), true) && m_viewport->view()->toPixels(b + (m_dragSide == 2 ? -d : d) * float(t), tip)) {
                    const QVector3D sd = m_dragSide == 2 ? -d : d;
                    double best = 8.0;
                    for (size_t i = 0; i < m_stops.size(); ++i) {
                        QPointF at;
                        if (!m_viewport->view()->toPixels(b + sd * float(m_stops[i].distance), at))
                            continue;
                        const double px = std::hypot(at.x() - tip.x(), at.y() - tip.y());
                        if (px <= best)
                            best = px, m_stopAt = int(i);
                    }
                }
            }
            if (m_stopAt >= 0)
                t = m_stops[size_t(m_stopAt)].distance, step = 1e-6;
            else if (!free)
                t = std::round(t / step) * step;
            // A radius, a wall, a depth: above zero, at least a step (free: a thousandth).
            if (m_spec.positive)
                t = std::max(t, free ? 0.001 : step);
            const Values v = values();
            if (m_dragSide == 1 && get(v, "direction") == "symmetric" && get(v, "measure") == "whole")
                t *= 2;
        }
        Field* df = field(dragKey());
        const QString text = draggedText(t, step, df ? df->spec->unit : "mm");
        if (Field* f = df; f && f->value && f->value->text() != text) {
            if (m_spec.type == "extrude" || m_spec.type == "fillet" || m_spec.type == "chamfer") {
                // The scalar changed, not the selection. Avoid rebuilding the
                // pick lists, visibility, highlights and dialog layout per pixel.
                const QSignalBlocker quiet(f->value);
                f->value->setText(text);
                updateArrow();
                schedulePreview();
            } else {
                f->value->setText(text);
            }
            autoOperation();
            stretchPreview();
            // A straight extrusion already follows the cursor on the GPU.
            // Rebuild on a direction change, pause or release. Other tools
            // share a bounded stream of exact worker previews while dragging.
            const bool stretching = m_spec.type == "extrude" && m_previewing && m_previewStretchable &&
                                    m_previewDist * t > 0 && m_dragSide == 1 && !m_probeBusy &&
                                    m_previewProblem.isEmpty();
            if (!stretching && !m_dragPreviewTimer->isActive())
                m_dragPreviewTimer->start(32);
        } else {
            updateArrow();   // (the stop's outline, as the mouse comes and goes)
        }
        return true;
    }
    m_lastMouse = e->position();
    if (jointPlacePicking()) {
        // Ctrl held over a face (Fusion's): locked onto it, its snap points shown, the nearest lit; let go, the hover again.
        if (e->modifiers() & Qt::ControlModifier) {
            if (m_snapLock || lockSnaps(e->position())) {
                const int was = m_snapLock->hot;
                hotSnap(e->position());
                if (m_snapLock->hot != was || m_triadHover) {
                    m_triadHover.reset();
                    updateJointTriads();
                }
                return true;   // (the face stays hovered)
            }
        } else if (m_snapLock) {
            m_snapLock.reset();
            updateJointTriads();
        }
        // The triad where a click would put the joint's place.
        std::optional<Json> under;
        if (auto p = pickFor(PickKind::JointOrigin, e->position()))
            under = p->value;
        if (under != m_triadHover) {
            m_triadHover = std::move(under);
            updateJointTriads();
        }
    } else if (m_snapLock) {
        m_snapLock.reset();
        updateJointTriads();
    }
    const int hover = arrowAt(e->position());
    if (hover != m_arrowHover) {
        m_arrowHover = hover;
        updateArrow();
        if (hover)
            m_viewport->view()->setCursor(Qt::OpenHandCursor);   // (a grab, SolidCraft's; closed while dragged)
        else
            m_viewport->view()->unsetCursor();
    }
    return hover != 0;   // else the view hovers (by the field's filter)
}

bool FeatureCommand::mouseRelease(QMouseEvent* e)
{
    if (e->button() == Qt::LeftButton && m_dragging) {
        m_dragging = false;
        m_dragPreviewTimer->stop();
        m_dragFrame.reset();
        m_midDrag = -1;
        m_stops.clear();
        m_stopAt = -1;
        if (arrowAt(e->position()))
            m_viewport->view()->setCursor(Qt::OpenHandCursor);
        else
            m_viewport->view()->unsetCursor();
        m_previewTimer->setInterval(60);
        m_previewTimer->stop();
        runPreview();   // (the exact result, built in the background)
        updateArrow();
        armValueBox();
        return true;
    }
    if (e->button() != Qt::LeftButton || !m_pressed)
        return false;
    m_pressed = false;
    if ((e->position() - m_pressAt).manhattanLength() <= 4) {
        if (m_snapLock && m_snapLock->hot >= 0 && jointPlacePicking()) {
            // Ctrl held: the lit snap point, kept as the face and where on it (persistent references, turned as the face is).
            const cc::doc::JointSnap& snap = m_snapLock->snaps[size_t(m_snapLock->hot)];
            Pick p = m_snapLock->face;
            p.value = snap.origin;
            p.at = QVector3D(float(snap.world.p.x()), float(snap.world.p.y()), float(snap.world.p.z()));
            m_snapLock.reset();
            m_triadHover.reset();
            m_host.status(tr("Snapped to the face's %1").arg(snapWord(snap.kind)));
            usePick(activeSelect(), std::move(p));
            return true;
        }
        pickAt(e->position(), e->modifiers() & (Qt::ControlModifier | Qt::ShiftModifier));
    }
    return true;
}

bool FeatureCommand::wantsKey(QKeyEvent* e)
{
    // A number typed in the view is the distance's (as a dimension's value box), not a shortcut's.
    const QString t = e->text();
    return m_valueBox && m_valueBox->isVisible() && t.size() == 1 && !(e->modifiers() & (Qt::ControlModifier | Qt::AltModifier)) &&
           (t[0].isDigit() || t[0] == '.' || t[0] == '-' || t[0] == '+');
}

bool FeatureCommand::eventFilter(QObject* o, QEvent* e)
{
    // Arm picking only on an explicit click. Auto-focus must leave placement alone. Keep Distance
    // until a pick succeeds: typing in the field runs refresh(), restoring the visible pick field.
    if (m_spec.type == "hole" && e->type() == QEvent::MouseButtonPress &&
        static_cast<QMouseEvent*>(e)->button() == Qt::LeftButton && (o == field("depth")->value || o == m_valueBox)) {
        const Values v = values();
        const Json& places = get(v, get(v, "_placement") == "face" ? "_facepts" : "_points");
        if (get(v, "extent") == "distance" && places.is_array() && !places.empty()) {
            Field* target = field("to");
            m_panel->setActive(target->select);
            setFilter(target->spec->pick);
            m_host.status(tr("Type a hole depth or pick a face, plane or vertex."));
        }
    }
    if (e->type() == QEvent::MouseButtonRelease && o->property("mateRow").isValid()) {
        const size_t i = size_t(o->property("mateRow").toInt());
        QTimer::singleShot(0, this, [this, i] { takeBackMate(i); });   // (its row is rebuilt)
        return true;
    }
    if (e->type() == QEvent::KeyPress) {
        auto* k = static_cast<QKeyEvent*>(e);
        if (k->key() == Qt::Key_Tab || k->key() == Qt::Key_Backtab) {
            if (nextSelection(k->key() == Qt::Key_Backtab || (k->modifiers() & Qt::ShiftModifier)))
                return true;
            if (m_spec.similar) {
                selectSimilar();
                return true;
            }
        }
    }
    if ((o == m_valueBox || (o == m_valueBox2 && m_valueBox2) || (m_refBox[0] && (o == m_refBox[0] || o == m_refBox[1]))) &&
        e->type() == QEvent::KeyPress &&
        static_cast<QKeyEvent*>(e)->key() == Qt::Key_Escape) {
        if (!abortDrag())
            cancel();
        return true;
    }
    if (o == m_similarButton && e->type() == QEvent::Enter && !m_similarHover) {
        if (Field* f = field("edges")) {
            m_similarSaved = f->picks;
            m_similarHover = true;
            selectSimilar();   // shown and previewed; kept if clicked, else back on leaving
        }
    }
    if (o == m_similarButton && e->type() == QEvent::Leave && m_similarHover) {
        m_similarHover = false;
        if (Field* f = field("edges")) {
            f->picks = m_similarSaved;
            refresh();
            schedulePreview();
        }
    }
    if (e->type() == QEvent::Enter && o->property("pickKey").isValid()) {
        // A pick's row hovered: it alone shown, so it's known before it's taken out.
        const std::string key = o->property("pickKey").toString().toStdString();
        const Json value = Json::parse(o->property("pickValue").toString().toStdString(), nullptr, false);
        if (Field* f = field(key))
            for (const Pick& pk : f->picks)
                if (pk.value == value)
                    showOnly(pk);
    }
    if (e->type() == QEvent::Leave && o->property("pickKey").isValid())
        refresh();   // (all shown again)
    if (o == m_valueBox && e->type() == QEvent::FocusOut && !m_typing)
        QTimer::singleShot(0, this, [this] {   // (Qt drops the selection on focus out)
            if (m_valueBox && !m_typing)
                m_valueBox->selectAll();
        });
    if (o == m_valueBox && e->type() == QEvent::KeyPress) {
        const auto* k = static_cast<QKeyEvent*>(e);
        if (!k->text().isEmpty() || k->key() == Qt::Key_Backspace || k->key() == Qt::Key_Delete)
            m_typing = true;   // typed into: no longer armed
    }
    return QObject::eventFilter(o, e);
}

namespace {
// A check that turns something the other way: "flip", "flip2", "flip_depth", "thin_flip", ...
bool isFlipField(const FieldSpec& f)
{
    return f.kind == FieldSpec::Check && (f.key.rfind("flip", 0) == 0 || f.key.find("_flip") != std::string::npos);
}
// What it's called: the button's text ("Flip Direction"), else its label.
QString flipName(const FieldSpec& f)
{
    QString t = f.text.isEmpty() ? f.label : f.text;
    t.remove(QChar(0x21C5));
    return t.trimmed();
}
} // namespace

QAbstractButton* FeatureCommand::flipTarget() const
{
    if (!m_panel)
        return nullptr;
    if (m_flip && m_flip->isVisibleTo(m_panel) && m_flip->isEnabled())
        return m_flip;
    for (const Field& f : m_fields)
        if (f.check && isFlipField(*f.spec) && f.check->isVisibleTo(m_panel) && f.check->isEnabled())
            return f.check;
    return nullptr;
}

void FeatureCommand::updateFlipTip()
{
    const QAbstractButton* target = flipTarget();
    for (const Field& f : m_fields)
        if (f.check && isFlipField(*f.spec)) {
            const QString tip = f.check == target ? tr("%1 (F)").arg(flipName(*f.spec)) : QString();
            if (f.check->toolTip() != tip)
                f.check->setToolTip(tip);
        }
}

bool FeatureCommand::flipKey(bool apply)
{
    if (m_committed || m_okRunning)
        return false;
    if (m_valueBox && m_valueBox->isVisible() && m_typing)
        return false;   // (a value being typed, from the view too: the F is its)
    QAbstractButton* b = flipTarget();
    if (!b)
        return false;
    if (!apply)
        return true;
    if (b == m_flip) {
        m_flip->click();   // (the alignment the other way, previewed)
        if (Field* a = field("_align"); a && a->choice)
            m_host.status(tr("Mate Alignment: %1 (F flips it again)").arg(a->choice->currentText()));
        return true;
    }
    b->toggle();   // (the panel's change: refreshed and previewed)
    if (const Field* fl = field("flip"); fl && fl->check == b)
        m_dirTouched = true;   // (the way set by hand)
    for (const Field& f : m_fields)
        if (f.check == b)
            m_host.status((b->isChecked() ? tr("%1: on (F turns it back)") : tr("%1: off (F flips it)")).arg(flipName(*f.spec)));
    return true;
}

std::string FeatureCommand::normalKeyNow()
{
    if ((m_spec.type != "joint" && m_spec.type != "joint_origin") || m_spec.solidworksMate)
        return {};
    static const char* sides[] = {"_b", "_a", "_at", "_origin"};
    if (const Field* a = activeSelect())
        for (const char* s : sides) {
            const PlaceKeys pk = placeKeys(s);
            if (a->spec->key == pk.pick || (!pk.planes.empty() && a->spec->key == pk.planes) || (!pk.edges.empty() && a->spec->key == pk.edges))
                return field(pk.normal) ? pk.normal : std::string();
        }
    // None taking picks (all picked): the last side that has its pick.
    std::string found;
    for (const char* s : sides) {
        const PlaceKeys pk = placeKeys(s);
        const Field* f = field(pk.pick);
        if (f && !pk.normal.empty() && field(pk.normal) && (found.empty() || !f->picks.empty()))
            found = pk.normal;
    }
    return found;
}

bool FeatureCommand::normalKey(int key, bool apply)
{
    if (m_committed || m_okRunning || (key != Qt::Key_X && key != Qt::Key_Y && key != Qt::Key_Z))
        return false;
    Field* f = field(normalKeyNow());
    if (!f || !f->choice || !f->choice->isEnabled())
        return false;
    if (!apply)
        return true;
    const std::string want = key == Qt::Key_X ? "x" : key == Qt::Key_Y ? "y" : "z";
    for (size_t i = 0; i < f->spec->choices.size(); ++i)
        if (f->spec->choices[i].second == want)
            f->choice->setCurrentIndex(int(i));   // (the panel's change: refreshed, the triads turned, previewed)
    updateJointTriads();
    m_host.status(tr("%1: %2 takes the pick's normal (X / Y / Z)").arg(f->spec->label, QString::fromStdString(want).toUpper()));
    return true;
}

bool FeatureCommand::dialogKey(int key, bool apply)
{
    // The operation's keys in every dialog that has one (Mirror, patterns, Revolve, Sweep, ...); the rest are Extrude's.
    if (m_committed || m_okRunning)
        return false;
    const bool extrude = m_spec.type == "extrude";
    if (m_valueBox && m_valueBox->isVisible() && m_typing)
        return false;   // (a value being typed: the key is its)
    // A joint's place: X / Y / Z its Normal Axis.
    if ((key == Qt::Key_X || key == Qt::Key_Y || key == Qt::Key_Z) && normalKey(key, false)) {
        if (apply)
            normalKey(key, true);
        return true;
    }
    auto shown = [&](const Field* f) {
        return f && f->choice && f->choice->isEnabled() && (!f->spec->shown || f->spec->shown(values()));
    };
    // A choice to the next / previous of its entries that can be chosen (round at the ends).
    auto step = [&](Field* f, int by) {
        const int n = f->choice->count();
        auto* model = qobject_cast<QStandardItemModel*>(f->choice->model());
        for (int i = 1; i < n; ++i) {
            const int j = ((f->choice->currentIndex() + by * i) % n + n) % n;
            if (model && model->item(j) && !model->item(j)->isEnabled())
                continue;
            f->choice->setCurrentIndex(j);
            return;
        }
    };
    auto say = [&](const Field* f, const QString& keys) {
        m_host.status(tr("%1: %2 (%3)").arg(f->spec->label, f->choice->currentText(), keys));
    };
    if (extrude && (key == Qt::Key_Up || key == Qt::Key_Down)) {
        Field* f = field("extent");
        if (!shown(f))
            return false;
        if (apply) {
            step(f, key == Qt::Key_Down ? 1 : -1);
            say(f, tr("Up / Down"));
        }
        return true;
    }
    static const std::map<int, std::string> extents = {{Qt::Key_A, "all"}, {Qt::Key_N, "next"}, {Qt::Key_B, "body"},
                                                       {Qt::Key_O, "to"}, {Qt::Key_D, "distance"}};
    if ((extrude || m_spec.type == "hole") && (key & int(Qt::ShiftModifier)))
        if (auto it = extents.find(key & ~int(Qt::ShiftModifier)); it != extents.end() && (extrude || it->second != "body")) {
            Field* f = field("extent");
            if (!shown(f))
                return false;
            if (apply) {
                for (size_t i = 0; i < f->spec->choices.size(); ++i)
                    if (f->spec->choices[i].second == it->second && int(i) < f->choice->count())
                        f->choice->setCurrentIndex(int(i));
                say(f, extrude ? tr("Shift+A through all, N up to next, B up to body, O up to object, D distance")
                               : tr("Shift+A all, N to next, O to object, D distance"));
            }
            return true;
        }
    if (extrude && (key == Qt::Key_S || key == Qt::Key_O)) {
        // S: Symmetric (again: back to One Side). O: One Side <-> Two Sides (from Symmetric: One Side).
        Field* f = field("direction");
        if (!shown(f))
            return false;
        if (apply) {
            const std::string now = f->spec->choices[size_t(std::max(0, f->choice->currentIndex()))].second;
            std::string want;
            if (key == Qt::Key_S)
                want = now == "symmetric" ? "one" : "symmetric";
            else
                want = now == "one" ? "two" : "one";
            for (size_t i = 0; i < f->spec->choices.size(); ++i)
                if (f->spec->choices[i].second == want)
                    f->choice->setCurrentIndex(int(i));
            m_dirTouched = true;   // (the way set by hand)
            say(f, tr("S symmetric, O one / two sides"));
        }
        return true;
    }
    if (extrude && key == Qt::Key_H) {
        Field* f = field("measure");
        if (!shown(f)) {
            // (Only while Symmetric, by a distance; still Extrude's key, not Hole's, while it's open.)
            if (apply)
                m_host.status(tr("H: Half / Whole Length, while the Direction is Symmetric (S)"));
            return true;
        }
        if (apply) {
            step(f, 1);
            say(f, tr("H"));
        }
        return true;
    }
    // C cut, J join, I intersect, B new body; N New Component where the dialog offers one (Extrude), else New Body (Mirror's
    // J / N). A letter whose operation the dialog hasn't goes on to the app.
    static const std::map<int, std::string> ops = {
        {Qt::Key_C, "cut"}, {Qt::Key_J, "join"}, {Qt::Key_B, "new"}, {Qt::Key_I, "intersect"}, {Qt::Key_N, "component"}};
    if (auto it = ops.find(key); it != ops.end()) {
        Field* f = field("op");
        if (!shown(f))
            return false;
        auto indexOf = [&](const std::string& op) {
            for (size_t i = 0; i < f->spec->choices.size(); ++i)
                if (f->spec->choices[i].second == op && int(i) < f->choice->count())
                    return int(i);
            return -1;
        };
        int at = indexOf(it->second);
        if (at < 0 && key == Qt::Key_N)
            at = indexOf("new");
        if (at < 0)
            return false;
        if (apply) {
            f->choice->setCurrentIndex(at);
            m_opTouched = true;   // (chosen by hand: kept)
            QStringList keys;
            for (const auto& [k, label] : std::vector<std::pair<std::string, QString>>{
                     {"cut", tr("C cut")}, {"join", tr("J join")}, {"intersect", tr("I intersect")}, {"new", tr("B new body")}})
                if (indexOf(k) >= 0)
                    keys << label;
            keys << (indexOf("component") >= 0 ? tr("N new component") : tr("N new body"));
            say(f, keys.join(QStringLiteral(", ")));
        }
        return true;
    }
    return false;
}

bool FeatureCommand::abortDrag()
{
    // Esc peels a layer (SolidCraft's): a drag first, the value back as it was; the next Esc cancels.
    if (!m_dragging)
        return false;
    m_dragging = false;
    m_dragPreviewTimer->stop();
    m_dragFrame.reset();
    m_stops.clear();
    m_stopAt = -1;
    if (m_dragSide == 4 && m_midDrag >= 0 && size_t(m_midDrag) < m_mids.size() && handleRadius(m_midDrag))
        (m_midDragSlide ? m_mids[size_t(m_midDrag)].at : handleRadius(m_midDrag))->setText(m_dragStartText);
    else if (Field* f = field(dragKey()); f && f->value)
        f->value->setText(m_dragStartText);
    m_midDrag = -1;
    m_viewport->view()->unsetCursor();
    m_previewTimer->setInterval(60);
    schedulePreview();
    updateArrow();
    armValueBox();
    m_host.status(tr("Drag cancelled"));
    return true;
}

bool FeatureCommand::keyRelease(QKeyEvent* e)
{
    if (e->key() == Qt::Key_Control && m_snapLock) {
        m_snapLock.reset();
        updateJointTriads();
        return true;
    }
    return false;
}

bool FeatureCommand::keyPress(QKeyEvent* e)
{
    if (e->key() == Qt::Key_Control && jointPlacePicking()) {
        if (!m_snapLock && lockSnaps(m_lastMouse))
            updateJointTriads();
        return m_snapLock.has_value();
    }
    if (e->key() == Qt::Key_Escape && m_snapLock) {
        m_snapLock.reset();
        updateJointTriads();
        return true;
    }
    if (e->key() == Qt::Key_Escape) {
        if (!abortDrag())
            cancel();
        return true;
    }
    if (e->key() == Qt::Key_Tab || e->key() == Qt::Key_Backtab) {
        // The next selection; with only one (a fillet's edges): Select Similar.
        if (!nextSelection(e->key() == Qt::Key_Backtab || (e->modifiers() & Qt::ShiftModifier)) && m_spec.similar)
            selectSimilar();
        return true;
    }
    // Typing in the view goes to the value box (it starts afresh, as a dimension's). Right after a hole's reference edge is
    // picked: into that edge's distance box instead (SolidCraft's).
    const QString t = e->text();
    if (m_refArmed >= 0 && m_refArmed < 2 && m_refBox[m_refArmed] && m_refBox[m_refArmed]->isVisible() &&
        !(e->modifiers() & (Qt::ControlModifier | Qt::AltModifier))) {
        QLineEdit* box = m_refBox[m_refArmed];
        if (t.size() == 1 && t[0].isPrint() && !t[0].isSpace()) {
            if (!m_refTyped)
                box->setText(t);
            else
                box->insert(t);
            m_refTyped = true;
            return true;
        }
        if (m_refTyped && e->key() == Qt::Key_Backspace) {
            box->backspace();
            return true;
        }
    }
    if (m_valueBox && m_valueBox->isVisible() && t.size() == 1 && t[0].isPrint() && !t[0].isSpace() &&
        !(e->modifiers() & (Qt::ControlModifier | Qt::AltModifier))) {
        m_valueBox->setFocus();
        const bool fresh = !m_typing;
        m_typing = true;   // (first: its change mustn't select it again)
        if (fresh)
            m_valueBox->setText(t);   // the first key: afresh
        else
            m_valueBox->insert(t);
        return true;
    }
    if (m_valueBox && m_typing && e->key() == Qt::Key_Backspace) {
        m_valueBox->backspace();
        return true;
    }
    if (e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter) {
        ok();
        return true;
    }
    return false;
}

void FeatureCommand::schedulePreview()
{
    m_previewTimer->start();
}

void FeatureCommand::previewNow(bool sceneReset)
{
    // Scripted input synchronizes the document before each event. A current
    // preview is already in the scene unless that synchronization replaced it.
    if (!sceneReset && !m_previewTimer->isActive() && !m_asyncBusy && !m_asyncPending)
        return;
    if (m_dragging) {
        // The arrow held: the last preview again (the scene was rebuilt), stretched to the
        // distance now, as the user sees it; the exact one when the mouse pauses.
        if (sceneReset && m_previewing && m_lastPreview) {
            m_host.showPreview(m_lastPreview, m_previewFeature);
            stretchPreview();
        }
        return;
    }
    m_previewTimer->stop();
    runPreview();
    waitForPreview();
}

void FeatureCommand::runPreview()
{
    // Everything it needs picked: the feature as it would be, built off the main thread (the
    // view and the dialog keep up meanwhile; what it showed stays until the new one is there).
    autoOperation();   // (once the typing pauses, not on every key)
    const Values v = values();
    if (!readyToPreview(v)) {
        if (m_previewing)
            m_host.endPreview();   // (nothing picked yet, or zero long: nothing to show)
        m_previewing = false;
        m_lastPreview.reset();
        updateMateDof();
        m_previewKey.clear();   // (OK asks again: the answer to this isn't known)
        // Why OK refused stays till something changes. (There's no preview here to say so again.)
        std::string now;
        try {
            now = data().dump();
        } catch (const std::exception&) {
        }
        if (now != m_refusedData)
            showProblem({});
        // What's still to pick, plainly (not as an error), unless a click's note says more.
        if (m_spec.compact && (m_note->text().isEmpty() || m_note->property("guide").toBool())) {
            QString guide;
            for (const Field& f : m_fields)
                if (guide.isEmpty() && f.select >= 0 && !optionalNow(*f.spec, v) && (!f.spec->shown || f.spec->shown(v)) && !has(v, f.spec->key)) {
                    const std::string& t = m_spec.type;
                    guide = m_spec.pressPull && f.spec->key == "profiles"
                                ? tr("Pick a flat face or a profile to pull (an edge rounds it; a curved face offsets it).")
                            : f.spec->key == "profiles" && t == "extrude" ? tr("Pick a profile of a sketch, or a flat face of a body, to extrude.")
                            : f.spec->key == "profiles" && t == "revolve" ? tr("Pick a profile of a sketch to revolve.")
                            : f.spec->key == "profiles" && t == "sweep"   ? tr("Pick a profile of a sketch to sweep.")
                            : f.spec->key == "_facepts"                   ? tr("Click a face where the hole goes (a sketch point on it, or a round edge's centre, is taken exactly). "
                                                                                   "Another click moves it there; Shift-click adds another place.")
                            : f.spec->key == "_ref1" || f.spec->key == "_ref2" ? tr("Click here, then click the edge: a straight edge the hole is held a distance from.")
                            : f.spec->key == "edges" && t == "fillet"     ? tr("Pick edges to round (a face rounds all its edges).")
                            : f.spec->key == "edges" && t == "chamfer"    ? tr("Pick edges to chamfer (a face chamfers all its edges).")
                            : f.spec->pick == PickKind::Profiles          ? tr("Pick %1: click inside a sketch's profiles.").arg(f.spec->label)
                                                                          : tr("Pick %1").arg(fieldTip(*f.spec));
                    if (guide.endsWith(QStringLiteral("..")))
                        guide.chop(1);
                }
            showNote(guide);
            m_note->setProperty("guide", !guide.isEmpty());
        }
        return;
    }
    if (m_spec.compact && m_note->property("guide").toBool()) {
        showNote({});
        m_note->setProperty("guide", false);
    }
    requestAsyncPreview();
}

void FeatureCommand::previewArrived(const cc::doc::RegenResultPtr& r, const std::string& key, double dist)
{
    const Values v = values();
    m_lastPreview = r;
    m_previewKey = key;
    m_previewDef = m_doc->definition();
    // Its own status: the new feature's (or the edited one's) record.
    QString problem, warning;
    if (r && r->definition)
        for (size_t i = 0; i < r->definition->features.size() && i < r->records.size(); ++i) {
            const auto& fd = r->definition->features[i];
            const bool mine = m_editing.empty() ? !m_doc->definition()->feature(fd->id) : fd->id == m_editing;
            if (mine)
                m_previewFeature = fd->id;
            if (mine && r->records[i].status == cc::doc::FeatureRecord::Status::Error && !r->records[i].messages.empty())
                problem = plainProblem(QString::fromStdString(r->records[i].messages.front()));
            if (mine && r->records[i].status == cc::doc::FeatureRecord::Status::Warning && !r->records[i].messages.empty())
                warning = plainProblem(QString::fromStdString(r->records[i].messages.front()));
        }
    QElapsedTimer timing;
    timing.start();
    m_host.showPreview(r, m_previewFeature);
    if (timingLog())
        spdlog::info("TIMING preview shown: {} ms", timing.elapsed());
    m_previewing = true;
    {
        // What a drag may stretch: a one-sided or symmetric distance, along the profile.
        QVector3D b, dvec;
        const Json& sec = get(v, "_profiles2");
        // A hole's drill too (its depth along the arrow, from the face): stretched at once as Extrude's tool is, the exact one
        // (its tip and counterbore as they are) when it's built.
        m_previewStretchable = arrowFrame(b, dvec) && get(v, "extent") == "distance" &&
                               (m_spec.type == "hole" || get(v, "direction") == "one" || get(v, "direction") == "symmetric") &&
                               !(sec.is_array() && !sec.empty());
        if (m_previewStretchable && m_spec.type == "extrude" && r && r->finalState) {
            const auto it = r->finalState->tools.find(m_previewFeature);
            if (it != r->finalState->tools.end() && it->second.op == "cut") {
                TopExp_Explorer solids(it->second.shape.shape, TopAbs_SOLID);
                if (solids.More())
                    solids.Next();
                // Stretching separated spans would move a wall into the gap.
                m_previewStretchable = !solids.More();
            }
        }
        m_previewDist = dist;
    }
    if (m_dragging)
        stretchPreview();   // (to the distance now: the mouse went on meanwhile)
    updateArrow();   // (at where this tool reaches; its X-ray)
    // A refused OK's reason stays while nothing's changed (a tool-only preview of the same can't know it).
    if (problem.isEmpty() && !m_refusedData.empty()) {
        std::string now;
        try {
            now = data().dump();
        } catch (const std::exception&) {
        }
        if (now == m_refusedData)
            problem = m_previewProblem;
    }
    showProblem(problem, warning);
    updateMateDof();
    // Fusion's: what meets no body is a new body. Extrude works that out exactly beforehand
    // (autoOperation); the others (sweep, revolve, loft, ...) from their preview: a Join with
    // nothing to join turns to New Body, unless the operation was chosen by hand.
    autoCutFromPreview(r);   // (Revolve's material inside a body: Cut)
    autoMirrorFromPreview(r);   // (Mirror's Join when the copy touches)
    if (!m_opTouched && !m_loading && m_editing.empty() && m_spec.type != "extrude" &&
        (warning.startsWith(QStringLiteral("nothing to join with")) || warning.startsWith(QStringLiteral("Nothing to join with"))))
        if (Field* op = field("op"); op && op->choice)
            for (int i = 0; i < int(op->spec->choices.size()); ++i)
                if (op->spec->choices[size_t(i)].second == "new" && op->choice->currentIndex() != i) {
                    op->choice->setCurrentIndex(i);
                    schedulePreview();
                    break;
                }
    if (!m_dragging)
        m_host.status(problem.isEmpty() ? QString() : problem);
}

void FeatureCommand::showProblem(const QString& problem, const QString& warning)
{
    m_previewProblem = problem;
    m_previewWarning = warning;
    if (!m_problem || !m_panel)
        return;
    // Red stops OK; amber it would build, but you'd want to know.
    const QString& text = problem.isEmpty() ? warning : problem;
    m_panel->setReadout(m_problem, text.isEmpty() ? QString() : QStringLiteral("<span style=\"color:%1\">%2</span>").arg(problem.isEmpty() ? theme::pal().warning.name() : theme::pal().danger.name(), text.toHtmlEscaped()));
}

void FeatureCommand::showNote(const QString& text)
{
    if (!m_note || !m_panel || m_note->text() == text)
        return;
    m_note->setText(text);
    m_note->setVisible(!text.isEmpty());
    m_note->setMinimumHeight(text.isEmpty() ? 0 : m_note->heightForWidth(std::max(120, m_panel->width() - 2 * (8 + 10) - 4)));
    if (m_panel->layout())
        m_panel->layout()->activate();
    m_panel->adjustSize();
    m_panel->reposition();
}

QString FeatureCommand::fieldTip(const FieldSpec& f) const
{
    if (f.pathGroups)
        return f.key == "guides"
            ? tr("Connected segments form one guide. Choose New guide or an existing guide in the list to control grouping. Every guide must cross every section.")
            : tr("Connected segments form one section. Choose New section or an existing section in the list to control grouping. Select at least two sections.");
    if (f.key == "guides")
        return tr("Every guide must intersect every section. Select a curve or a complete sketch chain; Composite Curve joins "
                  "several segments into one reusable guide. Guided patches meet with position continuity.");
    // What the field takes, plainly (SolidCraft's tips).
    switch (f.pick) {
    case PickKind::Profiles:
        return m_spec.type == "extrude"
                   ? tr("%1 takes a sketch's profiles and the flat faces of bodies: click inside one. (Once there's one, a face "
                        "or corner elsewhere, or a parallel plane, is where it goes up to.)").arg(f.label)
                   : tr("%1 takes a sketch's profiles: click inside one.").arg(f.label);
    case PickKind::Target: return tr("%1: a face, a corner (vertex) or a plane to go up to.").arg(f.label);
    case PickKind::Bodies: return tr("%1: a body (click any face of it).").arg(f.label);
    case PickKind::Axis: return tr("%1: a straight edge, a sketch line or an axis.").arg(f.label);
    case PickKind::Faces: return tr("%1: faces of a body.").arg(f.label);
    case PickKind::Edges: return tr("%1: edges of a body.").arg(f.label);
    case PickKind::Plane: return tr("%1: a plane or a flat face.").arg(f.label);
    case PickKind::Point: return tr("%1: a point, a corner (vertex), a round edge (its centre) or the origin.").arg(f.label);
    case PickKind::EdgesFaces:
        return m_spec.type == "point" ? tr("%1: a circular edge or a round face.").arg(f.label)
                                      : tr("%1: edges of a body (a tangent chain comes with each), or a face for all its edges.").arg(f.label);
    case PickKind::EdgesProfiles: return tr("%1: edges of a sheet's body, or a sketch's profiles.").arg(f.label);
    case PickKind::Path: return tr("%1: sketch curves or edges (a curve brings those joined to it end to end).").arg(f.label);
    case PickKind::SketchPoints: return tr("%1: points of a sketch.").arg(f.label);
    case PickKind::SketchCurves: return tr("%1: curves of a sketch.").arg(f.label);
    case PickKind::Sketch: return tr("%1: pick a sketch in the view, browser or timeline.").arg(f.label);
    case PickKind::Direction: return tr("%1: an axis, straight edge, sketch line or plane normal.").arg(f.label);
    case PickKind::Features:
        return tr("%1: features, clicked on the timeline or by a face they made. (A sketch is neither a body nor a feature: repeat "
                  "its curves with the sketch's own Pattern or Mirror, or extrude it first.)").arg(f.label);
    case PickKind::JointOrigin: return tr("%1: a face, an edge or a corner of a part.").arg(f.label);
    default: return tr("%1 doesn't take that: pick what it's named for.").arg(f.label);
    }
}

QString FeatureCommand::plainProblem(const QString& problem) const
{
    if (!m_spec.compact || problem.isEmpty())
        return problem;
    // "'key': what" -> "Label: what", the field's own name for it.
    static const QRegularExpression keyed(QStringLiteral("^'([a-z_0-9]+)':\\s*(.*)$"));
    static const QRegularExpression named(QStringLiteral("^'([a-z_0-9]+)' (.*)$"));   // ("'target' is perpendicular to ...")
    QString out = problem;
    if (const auto m = named.match(problem); m.hasMatch() && !keyed.match(problem).hasMatch()) {
        QString label;
        for (const FieldSpec& f : m_spec.fields)
            if (f.key == m.captured(1).toStdString())
                label = f.label;
        if (!label.isEmpty())
            out = label + QStringLiteral(" ") + m.captured(2);
    } else if (const auto m = keyed.match(problem); m.hasMatch()) {
        QString label;
        for (const FieldSpec& f : m_spec.fields)
            if (f.key == m.captured(1).toStdString() || (m.captured(1) == "profiles" && f.key == "profiles"))
                label = f.label;
        if (label.isEmpty() && m.captured(1) == "extent")
            label = tr("Extent");
        out = (label.isEmpty() ? m.captured(1) : label) + QStringLiteral(": ") + m.captured(2);
    }
    // The kernel's refusals as what to change (SolidCraft's fillet words, and the like for the others).
    const struct {
        const char* type;   // (empty: any)
        const char* says;
        const char* plain;
    } rewrites[] = {
        {"fillet", "fillet can't be built", QT_TR_NOOP("The radius is too large for the faces beside these edges. Try a smaller radius, or round fewer edges at once.")},
        {"fillet", "fillet gave", QT_TR_NOOP("This fillet could not be built on these edges. Try another radius, or round fewer edges at once.")},
        {"chamfer", "chamfer can't be built", QT_TR_NOOP("The distance is too large for the faces beside these edges. Try a smaller distance, or chamfer fewer edges at once.")},
        {"chamfer", "chamfer gave", QT_TR_NOOP("This chamfer could not be built on these edges. Try another distance, or chamfer fewer edges at once.")},
        {"shell", "too thick", QT_TR_NOOP("The wall is too thick for this body: try a thinner one, or open fewer faces.")},
        {"shell", "shell left nothing", QT_TR_NOOP("The shell removed everything: try a thinner wall.")},
        {"shell", "tangentially", QT_TR_NOOP("A curved face that meets its neighbours smoothly can't be opened on its own: pick its neighbours too, or another face.")},
        {"revolve", "revolve angle is zero", QT_TR_NOOP("Angle: the revolve angle must be more than 0 and at most 360°.")},
        {"+new", "doesn't touch any body", QT_TR_NOOP("It doesn't touch a body: move it onto one, or choose New Body for the Operation.")},
    };
    // ("+new": a tool whose Operation offers New Body.)
    const bool offersNew = std::any_of(m_spec.fields.begin(), m_spec.fields.end(), [](const FieldSpec& f) {
        return f.key == "op" && std::any_of(f.choices.begin(), f.choices.end(), [](const auto& c) { return c.second == "new"; });
    });
    for (const auto& r : rewrites)
        if ((!*r.type || m_spec.type == r.type || (!strcmp(r.type, "+new") && offersNew)) &&
            out.contains(QString::fromLatin1(r.says), Qt::CaseInsensitive)) {
            out = tr(r.plain);
            break;
        }
    if (out.contains(QStringLiteral("failed in the kernel"))) {
        const std::string& t = m_spec.type;
        out += t == "extrude" ? tr(" (try a smaller taper, another end, or fewer profiles at once)")
               : t == "revolve" ? tr(" (the profile mustn't cross the axis: try another axis, or a smaller angle)")
               : t == "sweep"   ? tr(" (try a gentler path, or the Parallel orientation)")
               : t == "loft"    ? tr(" (try fewer sections, or Ruled)")
               : t == "hole"    ? tr(" (try another place, or a smaller size)")
                                : tr(" (try other values, or fewer picks at once)");
    }
    if (!out.isEmpty())
        out[0] = out[0].toUpper();
    return out;
}

void FeatureCommand::waitForPreview()
{
    // (Scripts: what they look at next is the preview of what they set.)
    QPointer<FeatureCommand> self(this);
    QElapsedTimer t;
    t.start();
    QEventLoop loop;
    while (self && (m_asyncBusy || m_asyncPending || m_previewTimer->isActive()) && t.elapsed() < 20000) {
        if (m_previewTimer->isActive()) {
            m_previewTimer->stop();
            runPreview();
            continue;
        }
        loop.processEvents(QEventLoop::WaitForMoreEvents | QEventLoop::ExcludeUserInputEvents);
    }
}

FeatureCommand::Field* FeatureCommand::field(const std::string& key)
{
    for (Field& f : m_fields)
        if (f.spec->key == key)
            return &f;
    return nullptr;
}

std::optional<double> FeatureCommand::distanceValue() const
{
    // Empty, or a number begun ("-", "+", ".", "-."): 0 while it's typed (the arrow and its box
    // stay, the box keeps the keyboard).
    static const QRegularExpression begun(QStringLiteral("^\\s*[-+]?\\.?\\s*$"));
    for (const Field& f : m_fields)
        if (f.spec->key == m_arrowKey && f.value && begun.match(f.value->text()).hasMatch())
            return 0.0;
    for (const Field& f : m_fields)
        if (f.spec->key == m_arrowKey && f.value) {
            static const QRegularExpression num(QStringLiteral("^\\s*([-+]?(\\d+\\.?\\d*|\\.\\d+))\\s*(mm|deg|\u00b0)?\\s*$"));
            const auto m = num.match(f.value->text());
            if (m.hasMatch())
                return m.captured(1).toDouble() * (m.captured(3).isEmpty() && QString::fromLatin1(f.spec->unit) == "mm"
                                                     ? units::factor(units::length(*m_doc->definition())) : 1.0);
            // An expression ("5+3", "d1*2"): its value, in the field's unit.
            try {
                const auto def = m_doc->definition();
                const bool angle = f.spec->unit && std::string(f.spec->unit) == "deg";
                const double v = cc::doc::evaluateExpression(withUnit(f.value->text().trimmed(), f.spec->unit).toStdString(),
                                                             angle ? cc::doc::UnitKind::Angle : cc::doc::UnitKind::Length,
                                                             def->params, def->params.evaluate());
                return angle ? v * 180.0 / 3.14159265358979323846 : v;
            } catch (const std::exception&) {
            }
        }
    return std::nullopt;
}

bool FeatureCommand::arrowFrame(QVector3D& base, QVector3D& dir) const
{
    if (m_dragFrame) {
        base = m_dragFrame->first;
        dir = m_dragFrame->second;
        return true;
    }
    if (m_spec.type != "extrude")
        return !m_arrowKey.empty() && toolFrame(base, dir);
    const auto before = baseState();
    if (!before)
        return false;
    const auto& st = *before;
    const Values v = values();
    if (has(v, "along") || get(v, "start") == "surface" || get(v, "start") == "vertex")
        return false;
    // The first profile: a sketch region's point, or a face.
    Json first;
    const Json& pr = get(v, "profiles");
    if (pr.is_array() && !pr.empty()) {
        first = pr[0];
        // The kernel takes the sketch normal whenever regions and faces mix.
        for (const auto& pick : pr)
            if (pick.contains("sketch")) {
                first = pick;
                break;
            }
    } else if (pr.is_object() && pr.contains("sketch")) {
        if (pr.contains("regions") && pr["regions"].is_array() && !pr["regions"].empty())
            first = {{"sketch", pr["sketch"]}, {"at", pr["regions"][0].value("at", Json())}};
        else if (pr.contains("at") && pr["at"].is_array() && !pr["at"].empty())
            first = {{"sketch", pr["sketch"]}, {"at", pr["at"][0]}};
    }
    if (!first.is_object() && pr.is_object() && pr.contains("faces") && !pr["faces"].empty())
        first = {{"face", asTopo(st, pr["faces"][0])}};
    if (!first.is_object())
        return false;
    gp_Pnt p;
    gp_Dir n;
    if (first.contains("sketch")) {
        auto it = st.sketches.find(first["sketch"].get<std::string>());
        const Json& at = first["at"];
        if (it == st.sketches.end() || !it->second || !at.is_array() || at.size() != 2 || !at[0].is_number() ||
            !at[1].is_number())
            return false;
        const gp_Ax3& f = it->second->frame;
        p = f.Location().Translated(gp_Vec(f.XDirection()) * at[0].get<double>() + gp_Vec(f.YDirection()) * at[1].get<double>());
        n = f.Direction();
    } else if (first.contains("face") && first["face"].contains("topo")) {
        const Json& ref = first["face"];
        const cc::doc::Body* b = st.body(ref["body"].get<std::string>());
        if (!b)
            return false;
        const auto topo = b->topology();
        const int i = ref["topo"].get<int>();
        if (!topo || i < 0 || i >= topo->faces.Extent())
            return false;
        const TopoDS_Face face = TopoDS::Face(topo->faces(i + 1));
        BRepAdaptor_Surface su(face, false);
        if (su.GetType() != GeomAbs_Plane)
            return false;
        GProp_GProps g;
        BRepGProp::SurfaceProperties(face, g);
        p = g.CentreOfMass();
        n = cc::doc::extrudeFaceNormal(face);
    } else {
        return false;
    }
    // At the profiles' centre of area, all of them together (SolidCraft's), on their plane.
    if (const auto c = profilesCentroid())
        p = c->Translated(gp_Vec(n) * gp_Vec(*c, p).Dot(gp_Vec(n)));
    if (get(v, "flip") == true)
        n.Reverse();
    if (get(v, "start") == "offset")
        for (const Field& f : m_fields)
            if (f.spec->key == "start_offset" && f.value) {
                bool ok = false;
                const double off = f.value->text().remove("mm").trimmed().toDouble(&ok);
                if (ok)
                    p.Translate(gp_Vec(n) * off);
            }
    base = QVector3D(float(p.X()), float(p.Y()), float(p.Z()));
    dir = QVector3D(float(n.X()), float(n.Y()), float(n.Z()));
    return true;
}

namespace {

// A face's outward normal at the point of it nearest p.
gp_Dir faceNormalAt(const TopoDS_Face& f, const gp_Pnt& p)
{
    BRepAdaptor_Surface su(f, true);
    Handle(Geom_Surface) surf = BRep_Tool::Surface(f);
    GeomAPI_ProjectPointOnSurf proj(p, surf);
    double u = 0, v = 0;
    if (proj.NbPoints() > 0)
        proj.LowerDistanceParameters(u, v);
    gp_Pnt q;
    gp_Vec du, dv;
    surf->D1(u, v, q, du, dv);
    gp_Vec n = du.Crossed(dv);
    if (n.Magnitude() < 1e-12)
        return gp_Dir(0, 0, 1);
    gp_Dir d(n);
    if (f.Orientation() == TopAbs_REVERSED)
        d.Reverse();
    return d;
}

QVector3D qv(const gp_XYZ& p) { return QVector3D(float(p.X()), float(p.Y()), float(p.Z())); }

// An axis or direction pick as the core takes it (BuildContext::axis / direction): a point on it and its way. X / Y / Z, a
// construction axis, a sketch line (from its first point to its second), a straight edge (as the edge runs), a circular edge or
// a round face (its axis), a plane or a flat face (its normal). sketchNormal: a sketch line's sketch's.
bool axisOfPick(const cc::doc::ModelState& st, const Json& a, gp_Pnt& p, gp_Dir& d, gp_Dir* sketchNormal = nullptr)
{
    if (a.is_string()) {
        const std::string s = a.get<std::string>();
        if (s == "X" || s == "Y" || s == "Z") {
            p = gp_Pnt(0, 0, 0);
            d = s == "X" ? gp_Dir(1, 0, 0) : s == "Y" ? gp_Dir(0, 1, 0) : gp_Dir(0, 0, 1);
            return true;
        }
        gp_Ax3 frame;
        if (cc::doc::standardPlane(s, frame)) {
            p = frame.Location();
            d = frame.Direction();
            return true;
        }
        if (auto it = st.axes.find(s); it != st.axes.end()) {
            p = it->second.axis.Location();
            d = it->second.axis.Direction();
            return true;
        }
        if (auto it = st.planes.find(s); it != st.planes.end()) {
            p = it->second.frame.Location();
            d = it->second.frame.Direction();
            return true;
        }
        return false;
    }
    if (!a.is_object())
        return false;
    try {
        if (a.contains("sketch") && a.contains("curve")) {
            auto it = st.sketches.find(a["sketch"].get<std::string>());
            if (it == st.sketches.end() || !it->second || !it->second->solved)
                return false;
            const auto& sk = *it->second->solved;
            const auto* c = sk.curve(a["curve"].get<std::string>());
            const auto* pa = c ? sk.point(c->a) : nullptr;
            const auto* pb = c ? sk.point(c->b) : nullptr;
            if (!pa || !pb)
                return false;
            const gp_Ax3& f = it->second->frame;
            auto w = [&](double x, double y) { return f.Location().Translated(gp_Vec(f.XDirection()) * x + gp_Vec(f.YDirection()) * y); };
            const gp_Pnt A = w(pa->x, pa->y), B = w(pb->x, pb->y);
            if (A.Distance(B) < 1e-9)
                return false;
            p = gp_Pnt((A.XYZ() + B.XYZ()) / 2);
            d = gp_Dir(gp_Vec(A, B));
            if (sketchNormal)
                *sketchNormal = f.Direction();
            return true;
        }
        if (!a.contains("body") || !a["body"].is_string() || !a.contains("topo"))
            return false;
        std::string id = a["body"].get<std::string>();
        id = id.substr(0, id.find('@'));
        const cc::doc::Body* b = st.body(id);
        const auto topo = b ? b->topology() : nullptr;
        const int i = a["topo"].get<int>();
        const std::string kind = a.value("kind", std::string());
        if (!topo || i < 0)
            return false;
        if (kind == "edge" && i < topo->edges.Extent()) {
            const TopoDS_Edge e = TopoDS::Edge(topo->edges(i + 1));
            BRepAdaptor_Curve cu(e);
            if (cu.GetType() == GeomAbs_Circle) {
                p = cu.Circle().Location();
                d = cu.Circle().Axis().Direction();
                return true;
            }
            gp_Pnt s = cu.Value(cu.FirstParameter()), t = cu.Value(cu.LastParameter());
            if (e.Orientation() == TopAbs_REVERSED)
                std::swap(s, t);
            if (s.Distance(t) < 1e-9)
                return false;
            p = gp_Pnt((s.XYZ() + t.XYZ()) / 2);
            d = gp_Dir(gp_Vec(s, t));
            return true;
        }
        if (kind == "face" && i < topo->faces.Extent()) {
            const TopoDS_Face f = TopoDS::Face(topo->faces(i + 1));
            BRepAdaptor_Surface su(f, false);
            if (su.GetType() == GeomAbs_Cylinder || su.GetType() == GeomAbs_Cone) {
                const gp_Ax1 ax = su.GetType() == GeomAbs_Cylinder ? su.Cylinder().Axis() : su.Cone().Axis();
                p = ax.Location();
                d = ax.Direction();
                return true;
            }
            if (su.GetType() == GeomAbs_Plane) {
                GProp_GProps g;
                BRepGProp::SurfaceProperties(f, g);
                p = g.CentreOfMass();
                d = faceNormalAt(f, p);
                return true;
            }
        }
    } catch (const Standard_Failure&) {
    }
    return false;
}

// From the middle of an edge, the way across it into one of its faces (along the face, square to the edge).
std::optional<gp_Dir> intoFace(const TopoDS_Face& f, const gp_Pnt& p, const gp_Dir& along, double eps)
{
    try {
        gp_Vec into = gp_Vec(faceNormalAt(f, p)).Crossed(gp_Vec(along));
        if (into.Magnitude() < 1e-12)
            return std::nullopt;
        into.Normalize();
        // The side the face is on: a step that way lands on it (else the other way).
        Handle(Geom_Surface) surf = BRep_Tool::Surface(f);
        GeomAPI_ProjectPointOnSurf proj(p.Translated(into * eps), surf);
        bool on = false;
        if (proj.NbPoints() > 0) {
            double u = 0, v = 0;
            proj.LowerDistanceParameters(u, v);
            BRepClass_FaceClassifier cls(f, gp_Pnt2d(u, v), 1e-7);
            on = cls.State() == TopAbs_IN || cls.State() == TopAbs_ON;
        }
        return gp_Dir(on ? into : -into);
    } catch (const Standard_Failure&) {
        return std::nullopt;
    }
}

} // namespace

std::string pressPullRoute(const cc::doc::ModelState& model, const cc::doc::Definition& def, const std::string& body, bool edge,
                           int topo, std::string* feature, std::string* command)
{
    // SolidCraft's Q: an edge rounds; a fillet's or chamfer's face reopens it; another curved face is offset; anything else
    // (a flat face, a profile, nothing) extrudes.
    if (body.empty())
        return "press_pull";
    if (edge)
        return "fillet";
    const cc::doc::Body* b = model.body(body.substr(0, body.find('@')));
    const auto t = b ? b->topology() : nullptr;
    if (!t || topo < 0 || topo >= t->faces.Extent())
        return "press_pull";
    if (size_t(topo) < t->faceNames.size() && !t->faceNames[size_t(topo)].empty())
        for (const std::string& name : {t->faceNames[size_t(topo)].front()}) {   // (what made it: its first name)
            const auto fd = def.feature(name.substr(0, name.find(':')));
            if (fd && (fd->type == "fillet" || fd->type == "chamfer") && !fd->suppressed) {
                if (feature)
                    *feature = fd->id;
                if (command)
                    *command = fd->type;
                return "edit";
            }
        }
    try {
        if (BRepAdaptor_Surface(TopoDS::Face(t->faces(topo + 1)), false).GetType() != GeomAbs_Plane)
            return "offset_face";
    } catch (const Standard_Failure&) {
    }
    return "press_pull";
}

// A stored reference ({"body", "face" | "edge" | "vertex": {...}}, as an edited feature has
// them) as a pick's {"body", "kind", "topo"} in `st`; anything else as it is.
static Json asTopo(const cc::doc::ModelState& st, const Json& j)
{
    if (!j.is_object() || j.contains("topo") || !j.contains("body") ||
        !(j.contains("face") || j.contains("edge") || j.contains("vertex")))
        return j;
    try {
        const auto r = cc::doc::resolveReference(st, j);
        if (r.ok())
            return Json{{"body", r.body}, {"kind", cc::doc::refKindName(r.kind)}, {"topo", r.topo.front()}};
    } catch (const std::exception&) {
    }
    return j;
}

std::shared_ptr<const cc::doc::ModelState> FeatureCommand::baseState() const
{
    const auto last = m_host.last();
    if (!last || !last->finalState)
        return nullptr;
    if (!m_editing.empty() && last->definition)
        for (size_t i = 0; i < last->definition->features.size() && i < last->states.size(); ++i)
            if (last->definition->features[i]->id == m_editing)
                return i > 0 ? last->states[i - 1] : last->finalState;
    return last->finalState;
}

std::vector<gp_Pnt> FeatureCommand::pathEnds(const Json& refs) const
{
    const auto st = baseState();
    const auto last = m_host.last();
    if (!st || !last || !last->definition)
        return {};
    std::vector<std::pair<gp_Pnt, int>> vertices;
    auto add = [&](const gp_Pnt& p) {
        for (auto& [q, count] : vertices)
            if (q.Distance(p) < 1e-5) {
                ++count;
                return;
            }
        vertices.emplace_back(p, 1);
    };
    try {
        Json placed = refs;
        const auto edited = last->definition->feature(m_editing);
        cc::doc::captureContext(placed, edited ? edited->component : last->definition->activeComponent,
                                *last->definition, last->assembly.get());
        cc::doc::bindReferences(placed, *st);
        for (const auto& ref : placed.is_array() ? placed : Json::array({placed})) {
            std::vector<TopoDS_Edge> edges;
            if (ref.is_object() && ref.contains("sketch") && ref.contains("curve")) {
                const auto at = st->sketches.find(ref["sketch"].get<std::string>());
                if (at != st->sketches.end() && at->second)
                    for (size_t i = 0; i < at->second->edges.size(); ++i)
                        if (i < at->second->edgeCurves.size() && at->second->edgeCurves[i] == ref["curve"].get<std::string>())
                            edges.push_back(at->second->edges[i]);
            } else if (ref.is_object() && ref.contains("body")) {
                const auto resolved = cc::doc::resolveReference(*st, ref);
                const auto* body = st->body(resolved.body);
                if (body && resolved.kind == cc::doc::RefKind::Edge)
                    for (int i : resolved.topo)
                        edges.push_back(TopoDS::Edge(body->topology()->edges(i + 1)));
            }
            if (edges.empty())
                return {};
            for (const auto& edge : edges) {
                BRepAdaptor_Curve curve(edge);
                auto a = curve.Value(curve.FirstParameter()), b = curve.Value(curve.LastParameter());
                if (ref.contains("context")) {
                    const auto transform = cc::doc::contextTrsf(ref["context"]);
                    a.Transform(transform);
                    b.Transform(transform);
                }
                add(a);
                add(b);
            }
        }
    } catch (const Standard_Failure&) {
        return {};
    } catch (const std::exception&) {
        return {};
    }
    std::vector<gp_Pnt> ends;
    for (const auto& [p, count] : vertices) {
        if (count > 2)
            return {}; // Do not automatically extend a branched chain.
        if (count == 1)
            ends.push_back(p);
    }
    return ends.size() == 2 ? ends : std::vector<gp_Pnt>{};
}

void FeatureCommand::highlightPick(const Pick& p, std::vector<cc::render::SelectionItem>& items,
                                   std::vector<std::string>& refs) const
{
    if (p.value.is_array()) {
        for (const auto& v : p.value)
            highlightPick(Pick{v}, items, refs);
    } else if (p.item) {
        items.push_back(*p.item);
    } else if (!p.ref.empty()) {
        refs.push_back(p.ref);
    } else if (p.value.is_object() && p.value.contains("sketch") && p.value.contains("curve")) {
        refs.push_back("sketch:" + p.value["sketch"].get<std::string>() + "/curve:" + p.value["curve"].get<std::string>());
    } else if (const auto st = baseState(); st && p.value.is_object() && p.value.contains("body")) {
        const auto v = asTopo(*st, p.value);
        if (!v.contains("topo") || v.value("kind", "") != "edge")
            return;
        std::string object = v.value("body", "");
        if (p.value.contains("occurrence") && object.find('@') == std::string::npos)
            object += "@" + p.value["occurrence"].get<std::string>();
        const int oi = m_viewport->scene().indexOf(object);
        const auto* mesh = oi >= 0 ? m_viewport->scene().objects()[size_t(oi)].mesh.get() : nullptr;
        if (mesh)
            for (size_t i = 0; i < mesh->edges.size(); ++i)
                if (int(mesh->edges[i].topoIndex) == v["topo"].get<int>())
                    items.push_back({object, cc::render::PickKind::Edge, int(i)});
    }
}

bool FeatureCommand::nextSelection(bool back)
{
    // Tab: the next shown selection takes the clicks (Shift+Tab: the one before).
    const Values v = values();
    std::vector<Field*> sels;
    for (Field& f : m_fields)
        if (f.select >= 0 && (!f.spec->shown || f.spec->shown(v)))
            sels.push_back(&f);
    if (sels.size() < 2)
        return false;
    int at = -1;
    for (size_t i = 0; i < sels.size(); ++i)
        if (sels[i]->select == m_panel->active())
            at = int(i);
    const int n = int(sels.size());
    const int next = at < 0 ? 0 : (at + (back ? n - 1 : 1)) % n;
    m_panel->setActive(sels[size_t(next)]->select);
    setFilter(sels[size_t(next)]->spec->pick);
    refresh();
    return true;
}

bool FeatureCommand::toolFrame(QVector3D& base, QVector3D& dir) const
{
    // The model the feature is built on (editing: as it was before it), its stored references
    // resolved there.
    const auto base0 = baseState();
    if (!base0)
        return false;
    const auto& st = *base0;
    const Values v = values();
    auto firstOf = [&](const char* key) -> Json {
        const Json& j = get(v, key);
        if (j.is_array() && !j.empty())
            return asTopo(st, j[0]);
        return j.is_object() || j.is_string() ? asTopo(st, j) : Json();
    };
    auto topoOf = [&](const Json& ref) -> std::shared_ptr<const cc::doc::Topology> {
        if (!ref.is_object() || !ref.contains("body") || !ref.contains("topo"))
            return nullptr;
        const cc::doc::Body* b = st.body(ref["body"].get<std::string>());
        return b ? b->topology() : nullptr;
    };
    // A face reference: its centre and outward normal.
    auto faceFrame = [&](const Json& ref, gp_Pnt& p, gp_Dir& n) {
        const auto topo = topoOf(ref);
        const int i = ref.is_object() ? ref.value("topo", -1) : -1;
        if (!topo || i < 0 || i >= topo->faces.Extent())
            return false;
        const TopoDS_Face face = TopoDS::Face(topo->faces(i + 1));
        GProp_GProps g;
        BRepGProp::SurfaceProperties(face, g);
        p = g.CentreOfMass();
        n = faceNormalAt(face, p);
        return true;
    };
    gp_Pnt p;
    gp_Dir n;
    const std::string& t = m_spec.type;
    if (t == "chamfer" && get(v, "type") == "two_distances")
        return chamferFaceFrame(1, base, dir);   // (along the face distance 1 is on; the second arrow along the other)
    if (t == "pattern")
        return patternFrame("direction", base, dir);
    if (t == "fillet" || t == "chamfer") {
        // The first edge: its middle, pointing into the corner (between its faces' normals).
        const Json e = firstOf("edges");
        if (!e.is_object())
            return false;
        if (t == "fillet" && taperedFillet() &&
            filletFrameAt(splineFillet() && get(v, "swap_ends") == true ? 1.0 : 0.0, base, dir))
            return true;   // (Variable / Spline: the start's radius at the first edge's start; Swap Ends: its far end)
        if (e.value("kind", "") == "face")
            return faceFrame(e, p, n) && (base = qv(p.XYZ()), dir = qv(n.XYZ()), true);
        const auto topo = topoOf(e);
        const int i = e.is_object() ? e.value("topo", -1) : -1;
        if (!topo || i < 0 || i >= topo->edges.Extent() || size_t(i) >= topo->edgeFaces.size())
            return false;
        BRepAdaptor_Curve cu(TopoDS::Edge(topo->edges(i + 1)));
        const double tm = (cu.FirstParameter() + cu.LastParameter()) / 2;
        gp_Vec tangent;
        cu.D1(tm, p, tangent);
        if (tangent.Magnitude() < 1e-12)
            return false;
        const gp_Dir T(tangent);
        // Towards the round it makes: from the edge, the way into each face (along it, across the
        // edge), summed. That's into the corner's narrower side, where the round goes: the
        // material at an outer edge, the gap at an inner one. (Not the faces' normals: their
        // orientation as stored can be either way, and the arrow went backwards with it.)
        const double eps = std::max(1e-4, 1e-3 * GCPnts_AbscissaPoint::Length(cu));
        gp_Vec sum(0, 0, 0);
        for (int fi : topo->edgeFaces[size_t(i)]) {
            const TopoDS_Face f = TopoDS::Face(topo->faces(fi + 1));
            gp_Vec into = gp_Vec(faceNormalAt(f, p)).Crossed(gp_Vec(T));
            if (into.Magnitude() < 1e-12)
                continue;
            into.Normalize();
            // The side the face is on: a step that way lands on it (else the other way).
            Handle(Geom_Surface) surf = BRep_Tool::Surface(f);
            GeomAPI_ProjectPointOnSurf proj(p.Translated(into * eps), surf);
            bool on = false;
            if (proj.NbPoints() > 0) {
                double u = 0, v = 0;
                proj.LowerDistanceParameters(u, v);
                BRepClass_FaceClassifier cls(f, gp_Pnt2d(u, v), 1e-7);
                on = cls.State() == TopAbs_IN || cls.State() == TopAbs_ON;
            }
            sum += on ? into : -into;
        }
        if (sum.Magnitude() < 1e-9)
            return false;
        base = qv(p.XYZ());
        dir = qv(gp_Dir(sum).XYZ());
        return true;
    }
    if (t == "shell" || t == "offset_face" || t == "thicken") {
        // The first face: where it was clicked (else its centre), along its normal there; a shell's wall goes in, an offset
        // face out (SolidCraft's: on a round face, out from it at the click).
        if (!faceFrame(firstOf("faces"), p, n))
            return false;
        for (const Field& f : m_fields)
            if (f.spec->key == "faces" && !f.picks.empty() && f.picks.front().at) {
                const QVector3D a = *f.picks.front().at;
                const auto topo = topoOf(asTopo(st, f.picks.front().value));
                const int i = f.picks.front().value.value("topo", -1);
                if (topo && i >= 0 && i < topo->faces.Extent()) {
                    p = gp_Pnt(a.x(), a.y(), a.z());
                    n = faceNormalAt(TopoDS::Face(topo->faces(i + 1)), p);
                }
            }
        base = qv(p.XYZ());
        dir = t == "shell" ? -qv(n.XYZ()) : qv(n.XYZ());
        if (t == "thicken" && get(v, "flip") == true)
            dir = -dir;
        return true;
    }
    if (t == "hole") {
        // The first centre, drilling against the sketch's normal (into the material), or into
        // the face it's on.
        if (get(v, "_placement") == "face") {
            const Json q = firstOf("_facepts");
            if (!q.is_object() || !q.contains("at") || !faceFrame(q["ref"], p, n))
                return false;
            p = gp_Pnt(q["at"][0].get<double>(), q["at"][1].get<double>(), q["at"][2].get<double>());
            if (const HoleRefs h = holeRefs(); h.ok && (h.refs[0].has || h.refs[1].has))
                p = h.place;   // (held at its reference distances)
            n.Reverse();
        } else {
            const Json q = firstOf("_points");
            if (!q.is_object() || !q.contains("sketch") || !q.contains("point"))
                return false;
            auto it = st.sketches.find(q["sketch"].get<std::string>());
            if (it == st.sketches.end() || !it->second || !it->second->solved)
                return false;
            const auto* sp = it->second->solved->point(q["point"].get<std::string>());
            if (!sp)
                return false;
            const gp_Ax3& f = it->second->frame;
            p = f.Location().Translated(gp_Vec(f.XDirection()) * sp->x + gp_Vec(f.YDirection()) * sp->y);
            n = f.Direction().Reversed();
        }
        if (get(v, "flip") == true)
            n.Reverse();
        base = qv(p.XYZ());
        dir = qv(n.XYZ());
        return true;
    }
    if (t == "helix" || t == "gear") {
        // From the helix's base (its plane's origin, moved to its centre) up its axis.
        const Json b = firstOf("plane");
        gp_Ax3 frame;
        const std::string name = b.is_string() ? b.get<std::string>() : std::string(b.is_null() ? "XY" : "");
        if (!name.empty()) {
            if (!cc::doc::standardPlane(name, frame)) {
                auto it = st.planes.find(name);
                if (it == st.planes.end())
                    return false;
                frame = it->second.frame;
            }
            p = frame.Location();
            n = frame.Direction();
        } else if (faceFrame(b, p, n)) {
            frame = gp_Ax3(p, n);
        } else {
            return false;
        }
        auto len = [&](const char* key) {
            const Json& j = get(v, key);
            const auto x = j.is_string() ? lengthOf(QString::fromStdString(j.get<std::string>())) : std::nullopt;
            return x ? *x : 0.0;
        };
        if (!name.empty())
            p.Translate(gp_Vec(frame.XDirection()) * len("_cx") + gp_Vec(frame.YDirection()) * len("_cy"));
        base = qv(p.XYZ());
        dir = qv(n.XYZ());
        return true;
    }
    if (t == "plane") {
        // An offset plane: from its base plane, along its normal.
        const Json b = firstOf("base");
        gp_Ax3 frame;
        if (b.is_string()) {
            const std::string name = b.get<std::string>();
            if (!cc::doc::standardPlane(name, frame)) {
                auto it = st.planes.find(name);
                if (it == st.planes.end())
                    return false;
                frame = it->second.frame;
            }
            p = frame.Location();
            n = frame.Direction();
        } else if (!faceFrame(b, p, n)) {
            return false;
        }
        if (get(v, "flip") == true)
            n.Reverse();
        base = qv(p.XYZ());
        dir = qv(n.XYZ());
        return true;
    }
    return false;
}

void FeatureCommand::showOnly(const Pick& p)
{
    auto& scene = m_viewport->scene();
    scene.selection.clear();
    std::vector<std::string> refs;
    highlightPick(p, scene.selection, refs);
    m_viewport->view()->setReferenceSelection(refs);
    m_viewport->sceneChanged();
}

bool FeatureCommand::dialFrame(QVector3D& centre, QVector3D& axis, QVector3D& zero) const
{
    // The model the feature is built on (editing: as it was before it), its stored references
    // resolved there.
    const auto base0 = baseState();
    if (!base0)
        return false;
    const auto& st = *base0;
    const Values v = values();
    auto firstOf = [&](const char* key) -> Json {
        const Json& j = get(v, key);
        if (j.is_array() && !j.empty())
            return asTopo(st, j[0]);
        return j.is_object() || j.is_string() ? asTopo(st, j) : Json();
    };
    // An axis pick: a point on it and its direction (sketch line, edge, construction axis, X/Y/Z).
    // (As the core takes it: a straight edge as it runs, so the dial turns the way the feature does.)
    auto axisOf = [&](const Json& a, gp_Pnt& p, gp_Dir& d, gp_Dir* sketchNormal) { return axisOfPick(st, a, p, d, sketchNormal); };
    auto across = [](const gp_Dir& a) {
        gp_Vec z(0, 0, 1);
        gp_Vec u = z - gp_Vec(a) * z.Dot(gp_Vec(a));
        if (u.Magnitude() < 1e-6) {
            gp_Vec x(1, 0, 0);
            u = x - gp_Vec(a) * x.Dot(gp_Vec(a));
        }
        return gp_Dir(u);
    };
    gp_Pnt c;
    gp_Dir a, u;
    const std::string& t = m_spec.type;
    if (t == "plane" || t == "move" || t == "pattern") {
        // Plane at angle: from its base plane (the sketch's for a sketch line, else the plane
        // through the axis and Z); rotate / circular pattern: about the axis.
        gp_Dir sn;
        const bool hasSketch = firstOf("axis").is_object() && firstOf("axis").contains("sketch");
        if (!axisOf(firstOf("axis"), c, a, hasSketch ? &sn : nullptr))
            return false;
        if (t == "plane" && hasSketch && !sn.IsParallel(a, 1e-6))
            u = gp_Dir(gp_Vec(sn).Crossed(gp_Vec(a)));
        else
            u = across(a);
    } else if (t == "revolve") {
        // About the axis, from the profile: zero where the profile is.
        if (!axisOf(firstOf("axis"), c, a, nullptr))
            return false;
        const Json pr = firstOf("profiles");
        if (pr.is_object() && pr.contains("sketch") && pr.contains("at")) {
            if (const auto pl = planeOf(pr)) {
                const gp_Pnt q(pl->p[0], pl->p[1], pl->p[2]);
                const gp_Vec cq(c, q);
                const gp_Vec off = cq - gp_Vec(a) * cq.Dot(gp_Vec(a));
                c = c.Translated(gp_Vec(a) * cq.Dot(gp_Vec(a)));
                u = off.Magnitude() > 1e-9 ? gp_Dir(off) : across(a);
            } else {
                u = across(a);
            }
        } else {
            u = across(a);
        }
    } else if (t == "draft") {
        // On the first face: about the hinge across the pull direction, zero along the pull.
        const Json f = firstOf("faces");
        const Json pl = firstOf("plane");
        gp_Pnt fp;
        gp_Dir fn, pull;
        {
            auto topoFace = [&](const Json& ref, gp_Pnt& p, gp_Dir& n) {
                if (!ref.is_object() || !ref.contains("body"))
                    return false;
                const cc::doc::Body* b = st.body(ref["body"].get<std::string>());
                const auto topo = b ? b->topology() : nullptr;
                const int i = ref.value("topo", -1);
                if (!topo || i < 0 || i >= topo->faces.Extent())
                    return false;
                const TopoDS_Face face = TopoDS::Face(topo->faces(i + 1));
                GProp_GProps g;
                BRepGProp::SurfaceProperties(face, g);
                p = g.CentreOfMass();
                n = faceNormalAt(face, p);
                return true;
            };
            if (!topoFace(f, fp, fn))
                return false;
            gp_Ax3 frame;
            gp_Pnt pp;
            if (pl.is_string() && cc::doc::standardPlane(pl.get<std::string>(), frame))
                pull = frame.Direction();
            else if (pl.is_string() && st.planes.count(pl.get<std::string>()))
                pull = st.planes.at(pl.get<std::string>()).frame.Direction();
            else if (!topoFace(pl, pp, pull))
                return false;
        }
        // OCCT's positive draft leans the face in (against its normal) going along the pull: the
        // dial turns from the pull towards -n, so the handle goes the way the face does.
        if (get(v, "flip") == true)
            pull.Reverse();
        const gp_Vec hinge = gp_Vec(fn).Crossed(gp_Vec(pull));
        if (hinge.Magnitude() < 1e-6)
            return false;
        c = fp;
        a = gp_Dir(hinge);
        u = pull;
    } else {
        return false;
    }
    centre = qv(c.XYZ());
    axis = qv(a.XYZ());
    zero = qv(u.XYZ());
    return true;
}

bool FeatureCommand::arrow2Frame(QVector3D& base, QVector3D& dir) const
{
    if (m_spec.arrow2.empty())
        return false;
    const Values v = values();
    if (m_spec.type == "extrude") {
        // Two Sides: side 2 the other way from the profiles, its own distance.
        if (get(v, "direction") != "two" || get(v, "extent2") != "distance" || !arrowFrame(base, dir))
            return false;
        dir = -dir;
        return true;
    }
    if (m_spec.type == "pattern")
        return has(v, "direction2") && patternFrame("direction2", base, dir);
    if (m_spec.type == "chamfer")
        return get(v, "type") == "two_distances" && chamferFaceFrame(2, base, dir);
    if (m_spec.type == "fillet")
        return taperedFillet() && filletFrameAt(splineFillet() && get(values(), "swap_ends") == true ? 0.0 : 1.0, base, dir);   // (End Radius: at the first edge's far end)
    return false;
}

bool FeatureCommand::patternFrame(const char* key, QVector3D& base, QVector3D& dir) const
{
    const auto b0 = baseState();
    if (!b0)
        return false;
    const auto& st = *b0;
    const Values v = values();
    Json a = get(v, key);
    if (a.is_array())
        a = a.empty() ? Json() : a[0];
    gp_Pnt p;
    gp_Dir d;
    if (!axisOfPick(st, asTopo(st, a), p, d))
        return false;
    if (get(v, std::string(key) == "direction" ? "flip" : "flip2") == true)
        d.Reverse();
    // From the middle of what's patterned: its bodies, the features' tools, the faces.
    const std::string type = get(v, "type").is_string() ? get(v, "type").get<std::string>() : std::string("bodies");
    const Json& objects = get(v, type == "faces" ? "_faces" : type == "features" ? "_features" : "_bodies");
    Bnd_Box box;
    for (const Json& o : objects.is_array() ? objects : Json::array({objects})) {
        try {
            if (type == "bodies" && o.is_string()) {
                const std::string id = o.get<std::string>().substr(0, o.get<std::string>().find('@'));
                if (const cc::doc::Body* b = st.body(id); b && !b->shape.IsNull())
                    BRepBndLib::Add(b->shape, box);
            } else if (type == "features" && o.is_string()) {
                const auto t = st.tools.find(o.get<std::string>());
                if (t != st.tools.end() && !t->second.shape.shape.IsNull())
                    BRepBndLib::Add(t->second.shape.shape, box);
                else if (t != st.tools.end())
                    for (const std::string& id : t->second.bodies)
                        if (const cc::doc::Body* b = st.body(id); b && !b->shape.IsNull())
                            BRepBndLib::Add(b->shape, box);
            } else if (type == "faces") {
                const Json f = asTopo(st, o);
                if (!f.is_object() || !f.contains("body") || !f.contains("topo"))
                    continue;
                const cc::doc::Body* b = st.body(f["body"].get<std::string>().substr(0, f["body"].get<std::string>().find('@')));
                const auto topo = b ? b->topology() : nullptr;
                const int i = f["topo"].get<int>();
                if (topo && i >= 0 && i < topo->faces.Extent())
                    BRepBndLib::Add(topo->faces(i + 1), box);
            }
        } catch (const Standard_Failure&) {
        }
    }
    if (box.IsVoid())
        return false;
    double x0, y0, z0, x1, y1, z1;
    box.Get(x0, y0, z0, x1, y1, z1);
    base = QVector3D(float((x0 + x1) / 2), float((y0 + y1) / 2), float((z0 + z1) / 2));
    dir = qv(d.XYZ());
    return true;
}

bool FeatureCommand::chamferFaceFrame(int side, QVector3D& base, QVector3D& dir) const
{
    // The first edge's middle, across it into the face distance 1 is on (the core's: the face whose name sorts first; Flip,
    // the other), or (side 2) into the other face.
    const auto b0 = baseState();
    if (!b0)
        return false;
    const auto& st = *b0;
    const Values v = values();
    Json e = get(v, "edges");
    if (e.is_array())
        e = e.empty() ? Json() : e[0];
    e = asTopo(st, e);
    if (!e.is_object() || e.value("kind", "") != "edge" || !e.contains("body") || !e.contains("topo"))
        return false;
    const cc::doc::Body* b = st.body(e["body"].get<std::string>().substr(0, e["body"].get<std::string>().find('@')));
    const auto topo = b ? b->topology() : nullptr;
    const int i = e["topo"].get<int>();
    if (!topo || i < 0 || i >= topo->edges.Extent() || size_t(i) >= topo->edgeFaces.size() || topo->edgeFaces[size_t(i)].size() != 2)
        return false;
    const int fa = topo->edgeFaces[size_t(i)][0], fb = topo->edgeFaces[size_t(i)][1];
    int first = topo->primary(fa) <= topo->primary(fb) ? fa : fb;
    if (get(v, "flip") == true)
        first = first == fa ? fb : fa;
    const int face = side == 1 ? first : (first == fa ? fb : fa);
    try {
        BRepAdaptor_Curve cu(TopoDS::Edge(topo->edges(i + 1)));
        gp_Pnt p;
        gp_Vec tangent;
        cu.D1((cu.FirstParameter() + cu.LastParameter()) / 2, p, tangent);
        if (tangent.Magnitude() < 1e-12)
            return false;
        const double eps = std::max(1e-4, 1e-3 * GCPnts_AbscissaPoint::Length(cu));
        const auto into = intoFace(TopoDS::Face(topo->faces(face + 1)), p, gp_Dir(tangent), eps);
        if (!into)
            return false;
        base = qv(p.XYZ());
        dir = qv(into->XYZ());
        return true;
    } catch (const Standard_Failure&) {
        return false;
    }
}

std::string FeatureCommand::dragKey() const
{
    if (m_dragSide != 2 || m_spec.arrow2.empty() || (m_spec.type == "revolve" && get(values(), "direction") == "symmetric"))
        return m_arrowKey;
    return m_spec.arrow2;
}

bool FeatureCommand::revolveFull() const
{
    return m_spec.type == "revolve" && get(values(), "extent") == "full";
}

bool FeatureCommand::revolveArc(QVector3D& centre, QVector3D& axis, QVector3D& zero, double& radius) const
{
    // About the axis, through the profiles' centre (SolidCraft's anchor): its zero there, its radius the distance out to it.
    if (!dialFrame(centre, axis, zero))
        return false;
    QVector3D anchor;
    if (const auto c = profilesCentroid()) {
        anchor = qv(c->XYZ());
    } else {
        const Values v = values();
        const Json& pr = get(v, "profiles");
        const Json first = pr.is_array() && !pr.empty() ? pr[0] : Json();
        const auto pl = first.is_object() ? planeOf(first) : std::nullopt;
        if (!pl)
            return false;
        anchor = QVector3D(float(pl->p[0]), float(pl->p[1]), float(pl->p[2]));
    }
    const QVector3D a = axis.normalized();
    const QVector3D off = anchor - centre;
    centre += a * QVector3D::dotProduct(off, a);
    const QVector3D across = anchor - centre;
    if (across.length() < 1e-6f)
        return false;   // (the profile's middle on the axis: no arc to draw)
    zero = across.normalized();
    radius = double(across.length());
    return true;
}

void FeatureCommand::updateRevolveArc()
{
    auto* view = m_viewport->view();
    const Values v = values();
    m_arrowShown = m_arrow2Shown = false;
    QVector3D c, a, u;
    double R = 0;
    const bool full = revolveFull();
    const auto value = full ? std::optional<double>(360.0) : distanceValue();
    if (!value || !revolveArc(c, a, u, R)) {
        view->setOverlay({});
        for (QLineEdit* box : {m_valueBox, m_valueBox2})
            if (box)
                box->hide();
        return;
    }
    toPlaced(&c, &a, &u);
    a.normalize();
    const QVector3D w = QVector3D::crossProduct(a, u);
    const double kPi = 3.14159265358979323846;
    // From where to where it turns: one side 0 to the angle; Symmetric half either way; Two Sides minus Angle 2 to the angle.
    const std::string dir = full ? "one" : (get(v, "direction").is_string() ? get(v, "direction").get<std::string>() : "one");
    double t1 = *value, t0 = 0;
    if (dir == "symmetric")
        t1 = *value / 2, t0 = -*value / 2;
    else if (dir == "two")
        t0 = -distance2Value().value_or(0);
    auto at = [&](double deg) {
        const double r = deg * kPi / 180;
        return c + (u * float(std::cos(r)) + w * float(std::sin(r))) * float(R);
    };
    cc::render::Overlay o;
    const QColor line = theme::pal().manipulator;
    // The arc (49 points, SolidCraft's), the spokes to its ends faint, the axis dashed through the centre.
    constexpr int n = 48;
    for (int k = 0; k < n; ++k)
        o.lines.push_back({at(t0 + (t1 - t0) * k / n), at(t0 + (t1 - t0) * (k + 1) / n), line, 2.f});
    const QColor faint(line.red(), line.green(), line.blue(), 120);
    o.lines.push_back({c, at(t0), faint, 1.f, true});
    o.lines.push_back({c, at(t1), faint, 1.f, true});
    // A handle: a filled dot, white rimmed, the hot colour (and larger) hovered or held.
    auto handle = [&](double deg, int side, QPointF& px) {
        const bool hot = m_arrowHover == side || (m_dragging && m_dragSide == side);
        const QColor col = hot ? theme::pal().hot : theme::pal().manipulator;
        o.points.push_back({at(deg), col, hot ? 14.f : 11.f, true, true, theme::pal().pointFill, {}, 1.5f});
        return view->toPixels(at(deg), px);
    };
    QPointF h1, h2;
    if (handle(t1, 1, h1)) {
        m_arrowFrom = m_arrowTo = h1;
        m_arrowShown = true;
    }
    if (dir == "symmetric" || dir == "two") {
        if (handle(t0, 2, h2)) {
            m_arrow2From = m_arrow2To = h2;
            m_arrow2Shown = true;
        }
    }
    view->setOverlay(std::move(o));
    // The value box by its handle, 14 px right of it and 12 above (SolidCraft's), kept off the dialog and in the view.
    auto place = [&](QLineEdit* box, const QPointF& px, const std::string& key) {
        if (!box)
            return;
        const Field* f = field(key);
        if (key == m_arrowKey && full) {
            if (box->text() != QStringLiteral("360 deg") && (!box->hasFocus() || !m_typing))
                box->setText(QStringLiteral("360 deg"));
        } else if ((!box->hasFocus() || !m_typing) && f && f->value && box->text() != f->value->text() &&
                   !f->value->text().trimmed().isEmpty()) {
            box->setText(f->value->text());
        }
        if (box == m_valueBox && !m_typing && !m_dragging && box->selectedText() != box->text())
            box->selectAll();
        const int h = box->sizeHint().height();
        QPoint pos = (px + QPointF(14, -12 - h)).toPoint();
        if (m_panel && m_panel->isVisible() && QRect(pos, QSize(box->width(), h)).intersects(m_panel->geometry().translated(-m_viewport->activeRect().topLeft()).adjusted(-4, -4, 4, 4)))
            pos = (px + QPointF(-14 - box->width(), -12 - h)).toPoint();
        pos.setX(std::clamp(pos.x(), 4, std::max(4, m_viewport->view()->width() - box->width() - 4)));
        pos.setY(std::clamp(pos.y(), 4, std::max(4, m_viewport->view()->height() - h - 4)));
        box->move(m_viewport->activeRect().topLeft() + pos);
        box->setProperty("arrowFrom", px);
        box->setProperty("arrowTo", px);
        if (!box->isVisible()) {
            box->show();
            box->raise();
        }
    };
    if (m_arrowShown)
        place(m_valueBox, h1, m_arrowKey);
    else if (m_valueBox)
        m_valueBox->hide();
    if (m_arrow2Shown && dir == "two")
        place(m_valueBox2, h2, m_spec.arrow2);
    else if (m_valueBox2)
        m_valueBox2->hide();
}

std::string FeatureCommand::toolOp(const Json& d) const
{
    if (m_spec.type == "hole")
        return "cut";
    if (m_spec.type == "emboss")
        return d.value("mode", std::string("emboss")) == "deboss" ? "cut" : "join";
    if (m_spec.type == "rib" || m_spec.type == "web")
        return "join";
    return d.is_object() ? d.value("op", std::string()) : std::string();
}

void FeatureCommand::autoMirrorFromPreview(const cc::doc::RegenResultPtr& r)
{
    // The core took "auto" its way: the bodies as many as before (joined) or more (new). The choice shows which.
    if (m_spec.type != "mirror" || m_opTouched || m_loading || !r || !r->finalState)
        return;
    const Json d = data();
    if (d.value("op", std::string()) != "auto")
        return;
    const auto before = baseState();
    if (!before)
        return;
    applyOperation(r->finalState->bodies.size() > before->bodies.size() ? "new" : "join");
}

void FeatureCommand::autoCutFromPreview(const cc::doc::RegenResultPtr& r)
{
    // SolidCraft's automatic operation for Revolve and the solids made whole: material that lies inside a body cuts it. From
    // the preview's tool (it's built alone): its centre and points of its faces, most of them inside one body shown.
    if (m_opTouched || m_loading || !m_editing.empty() || m_dragging || !(m_spec.type == "revolve" || m_spec.type == "primitive"))
        return;
    Field* op = field("op");
    if (!op || !op->choice || !r || !r->finalState || m_previewFeature.empty())
        return;
    const std::string now = get(values(), "op").is_string() ? get(values(), "op").get<std::string>() : std::string();
    if (now == "cut" || now == "intersect" || now == "component")
        return;
    const auto tool = r->finalState->tools.find(m_previewFeature);
    const auto before = baseState();
    if (tool == r->finalState->tools.end() || tool->second.shape.shape.IsNull() || !before)
        return;
    if (m_spec.type == "primitive" && data().value("kind", std::string()) == "coil")
        return;   // (a helix: costly to sample, and a coil inside a body is rarely meant)
    // Cheap first: some body shown whose box holds the tool's box, else nothing to look at.
    {
        Bnd_Box tb;
        BRepBndLib::Add(tool->second.shape.shape, tb);
        bool any = false;
        for (const auto& body : before->bodies) {
            if (!body || body->shape.IsNull() || tb.IsVoid())
                continue;
            Bnd_Box bb;
            BRepBndLib::Add(body->shape, bb);
            double x0, y0, z0, x1, y1, z1;
            tb.Get(x0, y0, z0, x1, y1, z1);
            any = any || (!bb.IsOut(gp_Pnt(x0, y0, z0)) && !bb.IsOut(gp_Pnt(x1, y1, z1)));
        }
        if (!any)
            return;
    }
    std::vector<gp_Pnt> samples;
    try {
        GProp_GProps g;
        BRepGProp::VolumeProperties(tool->second.shape.shape, g);
        samples.push_back(g.CentreOfMass());
        for (TopExp_Explorer ex(tool->second.shape.shape, TopAbs_FACE); ex.More() && samples.size() < 40; ex.Next()) {
            GProp_GProps fg;
            BRepGProp::SurfaceProperties(ex.Current(), fg);
            samples.push_back(fg.CentreOfMass());
        }
    } catch (const Standard_Failure&) {
        return;
    }
    const auto& scene = m_viewport->scene();
    bool inside = false;
    for (const auto& body : before->bodies) {
        if (!body || body->shape.IsNull() || body->shape.ShapeType() > TopAbs_SOLID)
            continue;
        const int oi = scene.indexOf(body->id);
        if (oi < 0 || !scene.objects()[size_t(oi)].visible)
            continue;
        int in = 0;
        try {
            Bnd_Box box;   // (cheap first: the tool's middle in the body's box, else it can't lie inside it)
            BRepBndLib::Add(body->shape, box);
            if (box.IsOut(samples.front()))
                continue;
            BRepClass3d_SolidClassifier cls(body->shape);
            for (const gp_Pnt& q : samples) {
                cls.Perform(q, 1e-6);
                in += cls.State() == TopAbs_IN || cls.State() == TopAbs_ON;
            }
        } catch (const Standard_Failure&) {
            continue;
        }
        if (in * 4 >= int(samples.size()) * 3) {   // (three quarters or more in)
            inside = true;
            break;
        }
    }
    if (!inside)
        return;
    for (int i = 0; i < int(op->spec->choices.size()); ++i)
        if (op->spec->choices[size_t(i)].second == "cut" && op->choice->currentIndex() != i) {
            op->choice->setCurrentIndex(i);
            m_host.status(tr("%1 lies inside the body: Cut (choose the operation to change it)").arg(m_spec.title));
            schedulePreview();
            return;
        }
}

void FeatureCommand::threadSizeFromPick(const Pick& p)
{
    if (m_sizeTouched || !m_editing.empty())
        return;
    Field* sz = field("size");
    const auto st = baseState();
    if (!sz || !sz->choice || !st || !p.value.is_object() || !p.value.contains("body") || !p.value.contains("topo"))
        return;
    const cc::doc::Body* b = st->body(p.value["body"].get<std::string>().substr(0, p.value["body"].get<std::string>().find('@')));
    const auto topo = b ? b->topology() : nullptr;
    const int i = p.value["topo"].get<int>();
    if (!topo || i < 0 || i >= topo->faces.Extent())
        return;
    double diameter = 0;
    bool hole = false;
    try {
        const TopoDS_Face face = TopoDS::Face(topo->faces(i + 1));
        BRepAdaptor_Surface su(face, false);
        if (su.GetType() != GeomAbs_Cylinder)
            return;
        const gp_Cylinder cyl = su.Cylinder();
        diameter = 2 * cyl.Radius();
        GProp_GProps g;
        BRepGProp::SurfaceProperties(face, g);
        const gp_Pnt c = g.CentreOfMass();
        gp_Vec out(gp_Pnt(cyl.Axis().Location()), c);
        out -= gp_Vec(cyl.Axis().Direction()) * out.Dot(gp_Vec(cyl.Axis().Direction()));
        // A hole's wall faces its axis; a shaft's faces away. (Its normal at a point of it, against the way out from the axis.)
        const gp_Pnt on = cyl.Axis().Location().Translated(gp_Vec(cyl.Axis().Direction()) * gp_Vec(cyl.Axis().Location(), c).Dot(gp_Vec(cyl.Axis().Direction())))
                              .Translated(out.Magnitude() > 1e-9 ? out.Normalized() * cyl.Radius() : gp_Vec(0, 0, 0));
        hole = out.Magnitude() > 1e-9 && gp_Vec(faceNormalAt(face, on)).Dot(out) < 0;
    } catch (const Standard_Failure&) {
        return;
    }
    // ISO 261 coarse: nominal diameter and the tap maker's drill.
    static const struct {
        const char* size;
        double nominal, drill;
    } iso[] = {{"M2", 2, 1.6}, {"M2.5", 2.5, 2.05}, {"M3", 3, 2.5}, {"M4", 4, 3.3}, {"M5", 5, 4.2}, {"M6", 6, 5.0}, {"M8", 8, 6.8},
               {"M10", 10, 8.5}, {"M12", 12, 10.2}, {"M14", 14, 12.0}, {"M16", 16, 14.0}, {"M20", 20, 17.5}, {"M24", 24, 21.0}};
    const char* best = nullptr;
    double err = 1e300;
    for (const auto& s : iso) {
        const double e = hole ? std::min(std::abs(s.nominal - diameter), std::abs(s.drill - diameter)) : std::abs(s.nominal - diameter);
        if (e < err)
            err = e, best = s.size;
    }
    if (!best || err > std::max(0.3, 0.04 * diameter))
        return;   // (nothing fits: Size as it is)
    for (int k = 0; k < int(sz->spec->choices.size()); ++k)
        if (sz->spec->choices[size_t(k)].second == best && sz->choice->currentIndex() != k) {
            sz->choice->setCurrentIndex(k);
            m_host.status(tr("Size %1: what fits that %2 (choose another by hand)").arg(QString::fromLatin1(best), hole ? tr("hole") : tr("shaft")));
        }
}

bool FeatureCommand::pressPullReroute(QPointF logical)
{
    // Press Pull with nothing taken yet: an edge, a curved face or a fillet's / chamfer's face under the click isn't a profile;
    // it goes where Q would send it (a fillet, that fillet reopened, an offset face). SolidCraft's.
    if (!m_spec.pressPull || !m_host.reroute || !m_editing.empty())
        return false;
    const Field* pf = nullptr;
    for (const Field& f : m_fields)
        if (f.spec->key == "profiles")
            pf = &f;
    if (!pf || pf->select != m_panel->active() || (!pf->picks.empty() && !m_defaultTaken))
        return false;   // (a lone profile taken by default is provisional: a click elsewhere starts again)
    const auto last = m_host.last();
    const auto def = m_doc->definition();
    if (!last || !last->finalState || !def)
        return false;
    for (const cc::render::PickHit& h : m_viewport->view()->pickList(logical)) {
        if (h.hidden)
            continue;
        if (!h.model())
            return false;   // (a profile, a plane: Extrude's)
        const int oi = m_viewport->scene().indexOf(h.item.object);
        const auto* mesh = oi >= 0 ? m_viewport->scene().objects()[size_t(oi)].mesh.get() : nullptr;
        if (!mesh)
            return false;
        const bool edge = h.item.kind == cc::render::PickKind::Edge && size_t(h.item.index) < mesh->edges.size();
        const bool face = h.item.kind == cc::render::PickKind::Face && size_t(h.item.index) < mesh->faces.size();
        if (!edge && !face)
            continue;   // (a vertex: on to what's behind it)
        const int topo = int(edge ? mesh->edges[size_t(h.item.index)].topoIndex : mesh->faces[size_t(h.item.index)].topoIndex);
        const std::string route = pressPullRoute(*last->finalState, *def, h.item.object, edge, topo);
        if (route == "press_pull")
            return false;
        const cc::render::SelectionItem item = h.item;
        auto reroute = m_host.reroute;
        QTimer::singleShot(0, qApp, [reroute, item] { reroute(item); });   // (this dialog closes on it)
        return true;
    }
    return false;
}

double FeatureCommand::dialAngle(QPointF logical) const
{
    QVector3D c, a, u;
    double radius = 0;
    if (m_spec.type == "revolve" ? !revolveArc(c, a, u, radius) : !dialFrame(c, a, u))
        return m_dialPrev;
    toPlaced(&c, &a, &u);
    QVector3D o, r;
    m_viewport->camera().rayAt(logical * m_viewport->view()->devicePixelRatio(), o, r);
    const float den = QVector3D::dotProduct(r, a);
    if (std::abs(den) < 1e-6f)
        return m_dialPrev;
    const float s = QVector3D::dotProduct(c - o, a) / den;
    const QVector3D q = o + r * s - c;
    const QVector3D w = QVector3D::crossProduct(a, u);
    return std::atan2(QVector3D::dotProduct(q, w), QVector3D::dotProduct(q, u)) * 180.0 / 3.14159265358979323846;
}

void FeatureCommand::updateDial()
{
    auto* view = m_viewport->view();
    const Values v = values();
    QVector3D c, a, u;
    const auto value = distanceValue();
    m_arrowShown = m_arrow2Shown = false;
    const bool shownField = [&] {
        for (const Field& f : m_fields)
            if (f.spec->key == m_arrowKey)
                return !f.spec->shown || f.spec->shown(v);
        return false;
    }();
    if (!dialFrame(c, a, u) || !value || !shownField) {
        view->setOverlay({});
        if (m_valueBox)
            m_valueBox->hide();
        return;
    }
    toPlaced(&c, &a, &u);
    const QVector3D w = QVector3D::crossProduct(a, u);
    QPointF pc, pu;
    if (!view->toPixels(c, pc) || !view->toPixels(c + u, pu))
        return;
    QPointF pw;
    view->toPixels(c + w, pw);
    const double s = std::max(std::hypot(pu.x() - pc.x(), pu.y() - pc.y()), std::hypot(pw.x() - pc.x(), pw.y() - pc.y()));
    if (s <= 1e-6)
        return;
    const float R = float(72 / s);
    const double th = *value * 3.14159265358979323846 / 180.0;
    auto at = [&](double ang) { return c + (u * float(std::cos(ang)) + w * float(std::sin(ang))) * R; };
    const bool hot = m_arrowHover == 1 || m_dragging;
    const QColor ring = theme::withAlpha(theme::mixed(theme::pal().cubeGrip, theme::pal().manipulator, 0.15), 0.9),
                 backing = theme::withAlpha(theme::pal().triadRim, 0.6), sweep = hot ? theme::pal().hot : theme::pal().manipulator;
    cc::render::Overlay o;
    // The dial: its ring (light on a dark backing, seen on bodies and on the background alike),
    // zero's spoke, the swept arc and the handle (Fusion's).
    for (int pass = 0; pass < 2; ++pass)
        for (int k = 0; k < 72; ++k)
            o.lines.push_back({at(k * 3.14159265358979323846 / 36), at((k + 1) * 3.14159265358979323846 / 36),
                               pass ? ring : backing, pass ? 1.f : 3.f});
    o.lines.push_back({c, at(0), ring, 1.f, true});
    const int n = std::max(2, int(std::abs(th) / (3.14159265358979323846 / 48)) + 1);
    for (int k = 0; k < n; ++k)
        o.lines.push_back({at(th * k / n), at(th * (k + 1) / n), sweep, 2.5f});
    o.lines.push_back({c, at(th), sweep, 1.5f});
    o.points.push_back({c, ring, 5.f, true, true});
    // (The handle as Revolve's: a dot, white rimmed, larger held or hovered.)
    o.points.push_back({at(th), sweep, hot ? 14.f : 11.f, true, true, theme::pal().pointFill, {}, 1.5f});
    view->setOverlay(std::move(o));
    QPointF handle;
    if (view->toPixels(at(th), handle)) {
        m_arrowFrom = m_arrowTo = handle;   // (hit within a few pixels of it)
        m_arrowShown = true;
        if (m_valueBox) {
            if (!m_valueBox->hasFocus() || !m_typing)
                if (const Field* f = field(m_arrowKey); f && f->value && m_valueBox->text() != f->value->text() &&
                                                          !f->value->text().trimmed().isEmpty())
                    m_valueBox->setText(f->value->text());
            if (!m_typing && m_valueBox->selectedText() != m_valueBox->text())
                m_valueBox->selectAll();
            const int h = m_valueBox->sizeHint().height();
            QPoint pos = (handle + QPointF(16, -h / 2.0)).toPoint();
            if (m_panel && m_panel->isVisible() && QRect(pos, QSize(m_valueBox->width(), h)).intersects(m_panel->geometry().translated(-m_viewport->activeRect().topLeft())))
                pos = (handle + QPointF(-16 - m_valueBox->width(), -h / 2.0)).toPoint();
            m_valueBox->move(m_viewport->activeRect().topLeft() + pos);
            m_valueBox->show();
            m_valueBox->raise();
        }
    }
}

void FeatureCommand::adoptStored(Field& f)
{
    if (!f.picks.empty() || f.repicked || f.stored.is_null() || !f.spec->multi)
        return;
    const auto last = m_host.last();
    const Json list = f.stored.is_array() ? f.stored : Json::array({f.stored});
    for (const Json& s : list) {
        Pick p;
        p.value = s;
        // A stored face / edge / vertex: where it lands now, as a click there would give it (so a click on it again takes it out).
        for (const char* k : {"face", "edge", "vertex"})
            if (s.is_object() && s.contains(k) && s[k].is_object() && s.contains("body") && last && last->finalState) {
                const cc::doc::Resolved r = cc::doc::resolveReference(*last->finalState, s);
                if (!r.ok())
                    break;
                std::string object = r.body;
                if (s.contains("occurrence") && s["occurrence"].is_string() && !s["occurrence"].get<std::string>().empty())
                    object += "@" + s["occurrence"].get<std::string>();
                const int oi = m_viewport->scene().indexOf(object);
                const auto* mesh = oi >= 0 ? m_viewport->scene().objects()[size_t(oi)].mesh.get() : nullptr;
                for (size_t n = 0; n < r.topo.size(); ++n) {
                    Pick q;
                    q.value = {{"body", object}, {"kind", k}, {"topo", r.topo[n]}};
                    if (mesh && !strcmp(k, "edge")) {
                        for (size_t m = 0; m < mesh->edges.size(); ++m)
                            if (int(mesh->edges[m].topoIndex) == r.topo[n])
                                q.item = cc::render::SelectionItem{object, cc::render::PickKind::Edge, int(m)};
                    } else if (mesh && !strcmp(k, "face")) {
                        for (size_t m = 0; m < mesh->faces.size(); ++m)
                            if (int(mesh->faces[m].topoIndex) == r.topo[n])
                                q.item = cc::render::SelectionItem{object, cc::render::PickKind::Face, int(m)};
                    }
                    if (n + 1 < r.topo.size())
                        f.picks.push_back(q);
                    else
                        p = q;
                }
                break;
            }
        f.picks.push_back(p);
    }
    f.stored = Json();
    f.repicked = true;
}

void FeatureCommand::selectSimilar()
{
    // The edges like each picked one, in its body: the same kind of curve, the same length (and
    // radius), the same corner (convex or concave, the same angle between its faces).
    Field* f = field("edges");
    const auto last = m_host.last();
    if (!f || !last || !last->finalState)
        return;
    adoptStored(*f);   // (editing: like what it had, too)
    // Compared cheapest first (it ran a point-in-solid test on every edge of the body, seconds on a real part): the
    // curve's kind, length and radius for every edge, then the corner (the angle between its faces, convex or concave)
    // only for those still alike, from each face's normal where the edge runs on it.
    struct Key {
        int type = -1;
        double length = 0, radius = 0, angle = 0;
        bool convex = false;
        bool corner = false;   // angle and convex worked out
    };
    auto basicKey = [&](const cc::doc::Topology& topo, int i, Key& k) {
        if (i < 0 || i >= topo.edges.Extent() || size_t(i) >= topo.edgeFaces.size() || topo.edgeFaces[size_t(i)].size() != 2)
            return false;
        const TopoDS_Edge e = TopoDS::Edge(topo.edges(i + 1));
        if (BRep_Tool::Degenerated(e))
            return false;
        BRepAdaptor_Curve cu(e);
        k.type = int(cu.GetType());
        k.length = cu.GetType() == GeomAbs_Line ? cu.Value(cu.FirstParameter()).Distance(cu.Value(cu.LastParameter()))
                   : cu.GetType() == GeomAbs_Circle ? cu.Circle().Radius() * std::abs(cu.LastParameter() - cu.FirstParameter())
                                                    : GCPnts_AbscissaPoint::Length(cu);
        k.radius = cu.GetType() == GeomAbs_Circle ? cu.Circle().Radius() : 0.0;
        return true;
    };
    auto cornerKey = [&](const cc::doc::Topology& topo, int i, Key& k) {
        if (k.corner)
            return;
        k.corner = true;
        const TopoDS_Edge e = TopoDS::Edge(topo.edges(i + 1));
        // Each face's outward normal where the edge runs on it (its curve on the face: no projecting), and the edge's
        // direction as the first face has it: convex when n1 x n2 runs along it.
        gp_Vec n[2], along;
        for (int s = 0; s < 2; ++s) {
            const TopoDS_Face face = TopoDS::Face(topo.faces(topo.edgeFaces[size_t(i)][size_t(s)] + 1));
            TopoDS_Edge onFace = e;
            for (TopExp_Explorer x(face, TopAbs_EDGE); x.More(); x.Next())
                if (x.Current().IsSame(e)) {
                    onFace = TopoDS::Edge(x.Current());
                    break;
                }
            try {
                BRepAdaptor_Curve cu(onFace);
                const double tm = (cu.FirstParameter() + cu.LastParameter()) / 2;
                BRepAdaptor_Curve2d c2(onFace, face);
                const gp_Pnt2d uv = c2.Value(tm);
                BRepAdaptor_Surface su(face, false);
                gp_Pnt q;
                gp_Vec du, dv;
                su.D1(uv.X(), uv.Y(), q, du, dv);
                n[s] = du.Crossed(dv);
                if (face.Orientation() == TopAbs_REVERSED)
                    n[s].Reverse();
                if (s == 0) {
                    gp_Pnt q3;
                    cu.D1(tm, q3, along);
                    if (onFace.Orientation() == TopAbs_REVERSED)
                        along.Reverse();
                }
            } catch (const Standard_Failure&) {
                return;
            }
        }
        if (n[0].Magnitude() < 1e-12 || n[1].Magnitude() < 1e-12)
            return;
        k.angle = n[0].Angle(n[1]);
        k.convex = along.Magnitude() > 1e-12 && n[0].Normalized().Crossed(n[1].Normalized()).Dot(along.Normalized()) > 1e-9;
    };
    auto sameBasic = [](const Key& a, const Key& b) {
        const double tol = 1e-6 * std::max(1.0, std::max(a.length, b.length));
        return a.type == b.type && std::abs(a.length - b.length) <= tol && std::abs(a.radius - b.radius) <= tol;
    };
    auto sameCorner = [](const Key& a, const Key& b) { return std::abs(a.angle - b.angle) < 1e-4 && a.convex == b.convex; };
    std::vector<Pick> picked = f->picks;
    int added = 0;
    for (const Pick& pk : picked) {
        const Json& v = pk.value;
        if (v.value("kind", "") != "edge")
            continue;
        const std::string bodyId = v.value("body", "");
        const cc::doc::Body* body = last->finalState->body(bodyId);
        const auto topo = body ? body->topology() : nullptr;
        Key k0;
        const int i0 = v.value("topo", -1);
        if (!topo || !basicKey(*topo, i0, k0))
            continue;
        cornerKey(*topo, i0, k0);
        const int oi = m_viewport->scene().indexOf(bodyId);
        const auto* mesh = oi >= 0 ? m_viewport->scene().objects()[size_t(oi)].mesh.get() : nullptr;
        for (int i = 0; i < topo->edges.Extent(); ++i) {
            Key k;
            if (!basicKey(*topo, i, k) || !sameBasic(k0, k))
                continue;
            cornerKey(*topo, i, k);
            if (!sameCorner(k0, k))
                continue;
            const Json value = {{"body", bodyId}, {"kind", "edge"}, {"topo", i}};
            if (std::any_of(f->picks.begin(), f->picks.end(), [&](const Pick& q) { return q.value == value; }))
                continue;
            Pick np;
            np.value = value;
            if (mesh)
                for (size_t m = 0; m < mesh->edges.size(); ++m)
                    if (int(mesh->edges[m].topoIndex) == i)
                        np.item = cc::render::SelectionItem{bodyId, cc::render::PickKind::Edge, int(m)};
            f->picks.push_back(np);
            ++added;
        }
    }
    f->repicked = true;
    if (!m_similarHover)
        m_host.status(added ? tr("%n similar edge(s) added", nullptr, added) : tr("No other edges like these"));
    else
        m_host.status(added ? tr("Click to add %n similar edge(s)", nullptr, added) : tr("No other edges like these"));
    refresh();
    schedulePreview();
}

void FeatureCommand::toPlaced(QVector3D* point, QVector3D* direction, QVector3D* direction2) const
{
    const auto r = m_host.last ? m_host.last() : nullptr;
    if (!r || !r->assembly || !r->definition || r->definition->activeComponent.empty())
        return;
    const auto it = r->assembly->ofComponent.find(r->definition->activeComponent);
    if (it == r->assembly->ofComponent.end() || it->second.empty())
        return;
    const auto& x = r->assembly->poses[size_t(r->assembly->instances[size_t(it->second.front())].part)];
    const auto turn = [&](const QVector3D& v) {
        return QVector3D(float(x.r(0, 0) * v.x() + x.r(0, 1) * v.y() + x.r(0, 2) * v.z()), float(x.r(1, 0) * v.x() + x.r(1, 1) * v.y() + x.r(1, 2) * v.z()),
                         float(x.r(2, 0) * v.x() + x.r(2, 1) * v.y() + x.r(2, 2) * v.z()));
    };
    if (point)
        *point = turn(*point) + QVector3D(float(x.p[0]), float(x.p[1]), float(x.p[2]));
    if (direction)
        *direction = turn(*direction);
    if (direction2)
        *direction2 = turn(*direction2);
}

void FeatureCommand::updateArrow()
{
    if (m_arrowKey.empty()) {
        // No handles (a sweep, a loft): the renderer owns the tool preview; clear old handles.
        if (m_spec.toolPreview) {
            cc::render::Overlay o;
            m_viewport->view()->setOverlay(std::move(o));
        }
        return;
    }
    if (m_spec.type == "revolve") {
        updateRevolveArc();
        return;
    }
    if (m_spec.dial) {
        updateDial();
        return;
    }
    auto* view = m_viewport->view();
    QVector3D base, dir;
    const Values v = values();
    auto dist = distanceValue();
    m_arrowShown = m_arrow2Shown = false;
    const bool shownField = [&] {
        for (const Field& f : m_fields)
            if (f.spec->key == m_arrowKey)
                return !f.spec->shown || f.spec->shown(v);
        return false;
    }();
    // Up to next / through all / up to a face or body: the arrow at where the tool reaches (its
    // direction; dragged, it's a distance again, as Fusion's).
    const bool framed = arrowFrame(base, dir);
    const bool reachOnly = m_spec.type == "extrude" && get(v, "extent") != "distance";
    if (reachOnly)
        dist = framed ? toolReach(base, dir) : std::nullopt;
    // A value that isn't one yet ("-5-", typed by mistake): the arrow and its box stay where the
    // last good one put them (the box framed red), so it can be put right where it's typed.
    bool unfinished = false;
    if (!reachOnly && shownField) {
        if (dist)
            m_lastArrowDist = dist;
        else if (m_lastArrowDist)
            dist = m_lastArrowDist, unfinished = true;
    }
    if (m_valueBox && m_valueBox->property("unfinished").toBool() != unfinished) {
        m_valueBox->setProperty("unfinished", unfinished);
        m_valueBox->setStyleSheet(valueBoxStyle(unfinished ? theme::pal().danger : theme::pal().accent));
    }
    if (!framed || !dist || (!shownField && !reachOnly)) {
        view->setOverlay({});
        for (QLineEdit* box : {m_valueBox, m_valueBox2, m_refBox[0], m_refBox[1]})
            if (box)
                box->hide();
        m_midHandles.clear();
        return;
    }
    toPlaced(&base, &dir);
    cc::render::Overlay o;
    // One arrow: at its side's end, pointing on; its screen line (for hits) out.
    auto arrow = [&](const QVector3D& at, double dd, const QVector3D& sideDir, bool hot, QPointF& from, QPointF& to) {
        const QVector3D tip = at + sideDir * float(dd);
        const QVector3D adir = dd < 0 ? -sideDir : sideDir;
        const QColor c = hot ? theme::pal().hot : theme::pal().manipulator;
        if (!dragarrow::draw(*view, &o, tip, adir, c, from, to))
            return false;
        o.lines.push_back({at, tip, theme::withAlpha(c, 150 / 255.0), 1.2f, true});
        return true;
    };
    // A value box by an arrow's head (Fusion's): just beyond it along the arrow, so it covers
    // neither the arrow nor the model it points from; else beside the head, else by the start;
    // never over the dialog, never out of the view.
    auto place = [&](QLineEdit* box, const QPointF& from, const QPointF& to, const char* key, bool armed) {
        if (!box)
            return;
        if (!box->hasFocus() || armed)
            if (const Field* f = field(key); f && f->value && box->text() != f->value->text() &&
                                              !f->value->text().trimmed().isEmpty())
                box->setText(f->value->text());
        if (m_dragging)
            box->deselect();   // (plain while dragged; selected again, to type over, after)
        else if (armed && box->selectedText() != box->text())
            box->selectAll();
        const double w = box->width(), h = box->sizeHint().height();
        QPointF dir = to - from;
        const double dl = std::hypot(dir.x(), dir.y());
        dir = dl > 1e-6 ? dir / dl : QPointF(1, 0);
        const QPointF side(-dir.y(), dir.x());
        auto reach = [&](const QPointF& u, double gap) { return gap + std::abs(u.x()) * w / 2 + std::abs(u.y()) * h / 2; };
        const QRectF panel = m_panel && m_panel->isVisible() ? QRectF(m_panel->geometry().translated(-m_viewport->activeRect().topLeft())).adjusted(-6, -6, 6, 6) : QRectF();
        const QRectF view(0, 0, m_viewport->view()->width(), m_viewport->view()->height());
        const QPointF centres[] = {to + dir * reach(dir, 8), to + side * reach(side, 12), to - side * reach(side, 12),
                                   from - dir * reach(dir, 10)};
        QRectF at(centres[0] - QPointF(w / 2, h / 2), QSizeF(w, h));
        for (const QPointF& c : centres) {
            const QRectF r(c - QPointF(w / 2, h / 2), QSizeF(w, h));
            if (!r.intersects(panel) && view.contains(r)) {
                at = r;
                break;
            }
        }
        // Whatever the arrow does (off the view, under the dialog): the box stays in the view.
        at.moveLeft(std::clamp(at.left(), 4.0, std::max(4.0, view.width() - w - 4)));
        at.moveTop(std::clamp(at.top(), 4.0, std::max(4.0, view.height() - h - 4)));
        box->move(m_viewport->activeRect().topLeft() + at.topLeft().toPoint());
        box->setProperty("arrowFrom", from);   // (for scripts: where to take the arrow)
        box->setProperty("arrowTo", to);
        if (!box->isVisible()) {
            box->show();
            box->raise();
        }
    };
    double dd = *dist;
    if (get(v, "direction") == "symmetric" && get(v, "measure") == "whole")
        dd /= 2;
    QPointF from, to;
    if (arrow(base, dd, dir, m_arrowHover == 1 || (m_dragging && m_dragSide == 1), from, to)) {
        m_arrowFrom = from;
        m_arrowTo = to;
        m_arrowShown = true;
        if (reachOnly) {
            if (m_valueBox)
                m_valueBox->hide();   // (no distance to type)
        } else {
            place(m_valueBox, from, to, m_arrowKey.c_str(), !m_typing);
        }
    }
    // A second arrow (Extrude's Two Sides the other way, a pattern's Direction 2, a two-distance chamfer's other face): its
    // own value and box.
    const auto d2 = distance2Value();
    QVector3D base2, dir2;
    if (d2 && arrow2Frame(base2, dir2) && (toPlaced(&base2, &dir2), true) &&
        arrow(base2, *d2, dir2, m_arrowHover == 2 || (m_dragging && m_dragSide == 2), from, to)) {
        m_arrow2From = from;
        m_arrow2To = to;
        m_arrow2Shown = true;
        place(m_valueBox2, from, to, m_spec.arrow2.c_str(), false);
    } else if (m_valueBox2) {
        m_valueBox2->hide();
    }
    // The face the dragged arrow stops at: outlined as a hovered face's edges are (a halo, a core).
    if (m_dragging && m_stopAt >= 0 && size_t(m_stopAt) < m_stops.size()) {
        const auto& seg = m_stops[size_t(m_stopAt)].outline;
        for (const bool core : {false, true})
            for (const auto& [a0, b0] : seg) {
                QVector3D a = a0, b = b0;
                toPlaced(&a, nullptr);
                toPlaced(&b, nullptr);
                o.lines.push_back({a, b, core ? theme::pal().hoverCore : theme::pal().hoverHalo, core ? 2.5f : 5.f});
            }
    }
    if (m_spec.type == "hole")
        addHoleRefs(o);
    if (m_spec.type == "fillet")
        addFilletMids(o);
    view->setOverlay(std::move(o));
}

std::optional<double> FeatureCommand::toolReach(const QVector3D& base, const QVector3D& dir) const
{
    // How far along the extrude the previewed tool goes (the farther way from its start).
    if (!m_previewing || !m_lastPreview || !m_lastPreview->finalState)
        return std::nullopt;
    const auto it = m_lastPreview->finalState->tools.find(m_previewFeature);
    if (it == m_lastPreview->finalState->tools.end() || it->second.shape.shape.IsNull())
        return std::nullopt;
    double lo = 0, hi = 0;
    for (TopExp_Explorer x(it->second.shape.shape, TopAbs_VERTEX); x.More(); x.Next()) {
        const gp_Pnt p = BRep_Tool::Pnt(TopoDS::Vertex(x.Current()));
        const double t = QVector3D::dotProduct(QVector3D(float(p.X()), float(p.Y()), float(p.Z())) - base, dir);
        lo = std::min(lo, t);
        hi = std::max(hi, t);
    }
    const double r = hi >= -lo ? hi : lo;
    if (std::abs(r) < 1e-6)
        return std::nullopt;
    return r;
}

Json FeatureCommand::inspect() const
{
    Json j;
    j["type"] = m_spec.type;
    j["dragging"] = m_dragging;
    j["drag_side"] = m_dragging ? m_dragSide : 0;
    j["drag_step"] = dragStep(halfViewHeight());
    j["stops"] = Json::array();
    for (const FaceStop& s : m_stops)
        j["stops"].push_back(s.distance);
    j["stop"] = m_stopAt >= 0 && size_t(m_stopAt) < m_stops.size() ? Json(m_stops[size_t(m_stopAt)].distance) : Json();
    j["arrow"] = m_arrowShown ? Json::array({m_arrowFrom.x(), m_arrowFrom.y(), m_arrowTo.x(), m_arrowTo.y()}) : Json();
    j["arrow2"] = m_arrow2Shown ? Json::array({m_arrow2From.x(), m_arrow2From.y(), m_arrow2To.x(), m_arrow2To.y()}) : Json();
    {
        QVector3D b, d;
        if (const_cast<FeatureCommand*>(this)->arrowFrame(b, d))
            j["frame"] = Json::array({b.x(), b.y(), b.z(), d.x(), d.y(), d.z()});
        j["distance"] = distanceValue() ? Json(*distanceValue()) : Json();
        j["values"] = Json::object();
        for (const auto& [k, x] : values())
            if (!x.is_array() && !x.is_object())
                j["values"][k] = x;
        // Coordinate and control tables are bounded inputs, useful when inspecting an edit.
        const Values v = values();
        for (const Field& f : m_fields)
            if (f.table && v.contains(f.spec->key))
                j["values"][f.spec->key] = v.at(f.spec->key);
    }
    j["op_touched"] = m_opTouched;
    j["latch"] = m_latchSide ? Json{{"side", m_latchSide}, {"op", m_latchOp}} : Json();
    j["side"] = m_spec.type == "extrude" ? extrudeSide() : 0;
    j["dir_touched"] = m_dirTouched;
    j["default_taken"] = m_defaultTaken;
    j["profiles_chosen"] = m_profilesChosen;
    j["auto_target"] = autoTargetOn();
    j["title"] = m_panel ? (m_panel->findChild<QLabel*>(QStringLiteral("panelTitle")) ? m_panel->findChild<QLabel*>(QStringLiteral("panelTitle"))->text().toStdString() : std::string()) : std::string();
    j["arrow_key"] = m_arrowKey;
    j["arrow2_key"] = m_spec.arrow2;
    j["dial_step"] = m_spec.dial ? m_spec.dialStep : 0.0;
    j["positive"] = m_spec.positive;
    j["compact"] = m_spec.compact;
    {
        // The pick fields shown, in order, and the one taking the clicks (Tab steps through them).
        const Field* a = const_cast<FeatureCommand*>(this)->activeSelect();
        j["active_field"] = a ? Json(a->spec->key) : Json();
        j["pick_fields"] = Json::array();
        j["path_groups"] = Json::object();
        const Values v = values();
        for (const Field& f : m_fields)
            if (f.select >= 0 && (!f.spec->shown || f.spec->shown(v))) {
                j["pick_fields"].push_back(f.spec->key);
                if (f.spec->pathGroups)
                    j["path_groups"][f.spec->key] = {{"target", f.groupTarget}, {"chains", get(v, f.spec->key)}};
            }
    }
    // Ctrl held over a face while a joint's place is picked: the face, each snap point (kind, world, px, its origin), the lit one.
    if (m_snapLock) {
        Json pts = Json::array();
        for (const cc::doc::JointSnap& s : m_snapLock->snaps) {
            QPointF px;
            const bool seen = m_viewport->view()->toPixels(QVector3D(float(s.world.p.x()), float(s.world.p.y()), float(s.world.p.z())), px);
            pts.push_back({{"kind", s.kind}, {"at", {s.world.p.x(), s.world.p.y(), s.world.p.z()}},
                           {"z", {s.world.r(0, 2), s.world.r(1, 2), s.world.r(2, 2)}},
                           {"px", seen ? Json::array({px.x(), px.y()}) : Json()}, {"origin", s.origin}});
        }
        j["joint_snaps"] = {{"face", m_snapLock->face.value}, {"hot", m_snapLock->hot}, {"points", std::move(pts)}};
    } else {
        j["joint_snaps"] = Json();
    }
    // A joint's / joint origin's places: each one's Normal Axis (x | y | z) by its pick field, the one X / Y / Z set now,
    // and the triads drawn (each {at, x, y, z, faint}: faint the one under the mouse, where a click would put it).
    if (m_spec.type == "joint" || m_spec.type == "joint_origin") {
        auto* self = const_cast<FeatureCommand*>(this);
        Json normals = Json::object();
        const Values v = values();
        for (const char* s : {"_b", "_a", "_at", "_origin"}) {
            const PlaceKeys pk = placeKeys(s);
            if (!pk.normal.empty() && self->field(pk.pick) && self->field(pk.normal)) {
                const std::string n = normalOfPlace(v, pk);
                normals[s] = n.empty() ? std::string("z") : n;
            }
        }
        j["normals"] = std::move(normals);
        j["normal_key"] = self->normalKeyNow();
        j["triads"] = m_triadsShown;
        // Where the preview puts each occurrence (12 numbers, row-major 3x4, by path): what the joint would do.
        Json poses = Json::object();
        if (m_previewing && m_lastPreview && m_lastPreview->assembly) {
            const auto& as = *m_lastPreview->assembly;
            for (size_t i = 0; i < as.instances.size() && i < as.poses.size(); ++i) {
                const auto& x = as.poses[i];
                Json m = Json::array();
                for (int r = 0; r < 3; ++r) {
                    for (int c = 0; c < 3; ++c)
                        m.push_back(x.r(r, c));
                    m.push_back(x.p(r));
                }
                poses[as.instances[i].path] = std::move(m);
            }
        }
        j["preview_poses"] = std::move(poses);
    }
    if (m_spec.type == "hole") {
        // Reference edges: where the hole goes, each one's distance and its box.
        const HoleRefs h = holeRefs();
        j["hole_place"] = h.ok ? Json::array({h.place.X(), h.place.Y(), h.place.Z()}) : Json();
        j["hole_refs"] = Json::array();
        for (int k = 0; k < 2; ++k) {
            Json r{{"picked", h.refs[k].has}};
            if (h.refs[k].distance)
                r["distance"] = *h.refs[k].distance;
            if (m_refBox[k] && m_refBox[k]->isVisible()) {
                r["box"] = Json::array({m_refBox[k]->x() + m_refBox[k]->width() / 2, m_refBox[k]->y() + m_refBox[k]->height() / 2});
                const QPointF f = m_refBox[k]->property("foot").toPointF();
                r["foot"] = Json::array({f.x(), f.y()});
                r["focus"] = m_refBox[k]->hasFocus();
                r["armed"] = m_refArmed == k;   // (typing goes into it)
            }
            j["hole_refs"].push_back(r);
        }
        if (m_preset) {
            j["preset"] = m_preset->currentText().toStdString();
            j["preset_save"] = m_presetSave->isEnabled();
            j["presets_open"] = m_preset->isVisibleTo(m_panel);
            j["preset_items"] = Json::array();
            for (int i = 0; i < m_preset->count(); ++i)
                j["preset_items"].push_back(m_preset->itemText(i).toStdString());
        }
    }
    if (m_spec.type == "fillet" && splineFillet()) {
        // The spline's control handles: where each stands on the first edge, its radius, its arrow on screen.
        Json hs = Json::array();
        for (int i = 0; i < handleCount(); ++i) {
            Json h{{"at", handleAt(i) ? Json(*handleAt(i)) : Json()},
                   {"radius", handleRadius(i) ? handleRadius(i)->text().toStdString() : std::string()}};
            if (size_t(i) < m_midHandles.size() && m_midHandles[size_t(i)].shown) {
                const MidHandle& mh = m_midHandles[size_t(i)];
                h["arrow"] = Json::array({mh.arrowFrom.x(), mh.arrowFrom.y(), mh.arrowTo.x(), mh.arrowTo.y()});
            }
            QVector3D b, d;
            if (handleAt(i) && filletFrameAt(*handleAt(i), b, d))
                h["frame"] = Json::array({b.x(), b.y(), b.z(), d.x(), d.y(), d.z()});
            hs.push_back(h);
        }
        j["spline_handles"] = hs;
        Json rs = Json::array();
        for (int k = 0; k <= 8; ++k)
            if (const auto r = splineRadiusAt(k / 8.0))
                rs.push_back(*r);
        j["spline_radii"] = rs;   // (the radius at 0, 1/8, ..., 1 of the first edge)
    }
    if (m_spec.type == "fillet") {
        j["mid_count"] = m_midCount;
        j["mids"] = Json::array();
        for (int i = 0; i < m_midCount; ++i) {
            Json m{{"at", midAt(i) ? Json(*midAt(i)) : Json()}, {"radius", m_mids[size_t(i)].radius->text().toStdString()}};
            if (size_t(i) < m_midHandles.size() && m_midHandles[size_t(i)].shown) {
                const MidHandle& h = m_midHandles[size_t(i)];
                m["slide"] = Json::array({h.slide.x(), h.slide.y()});
                m["arrow"] = Json::array({h.arrowFrom.x(), h.arrowFrom.y(), h.arrowTo.x(), h.arrowTo.y()});
            }
            QVector3D b, d;
            if (midAt(i) && filletFrameAt(*midAt(i), b, d))
                m["frame"] = Json::array({b.x(), b.y(), b.z(), d.x(), d.y(), d.z()});
            j["mids"].push_back(m);
        }
    }
    j["tool_only"] = m_previewKey.find("_preview_tool_only") != std::string::npos;
    j["previewing"] = m_previewing;
    j["tool_edges"] = m_toolEdgeCount;
    j["preview_style"] = "depth-aware";
    {
        QVector3D c, a, u;
        double R = 0;
        if (m_spec.type == "revolve" && revolveArc(c, a, u, R))
            j["arc"] = {{"centre", {c.x(), c.y(), c.z()}}, {"axis", {a.x(), a.y(), a.z()}}, {"zero", {u.x(), u.y(), u.z()}}, {"radius", R}};
        QVector3D b2, d2;
        if (arrow2Frame(b2, d2))
            j["frame2"] = Json::array({b2.x(), b2.y(), b2.z(), d2.x(), d2.y(), d2.z()});
    }
    return j;
}

double FeatureCommand::halfViewHeight() const
{
    const cc::render::Camera& cam = m_viewport->camera();
    const auto [constant, perDepth] = cam.worldPerPixel();
    const double perPixel = double(constant) + double(perDepth) * double(cam.distance());   // (device px, at the target)
    return std::max(1e-3, perPixel * double(cam.viewport().height()) / 2);
}

std::vector<FeatureCommand::FaceStop> FeatureCommand::faceStops(const QVector3D& base, const QVector3D& dir) const
{
    // The flat faces of the bodies shown, parallel to the arrow, off the base's own plane, over the profiles' footprint
    // (their bounds in the plane across the arrow overlap): SolidCraft's extrude face stops.
    std::vector<FaceStop> out;
    const auto before = baseState();
    TopoDS_Shape footprint = const_cast<FeatureCommand*>(this)->profileFaces();
    if (!before || footprint.IsNull() || dir.lengthSquared() < 1e-12)
        return out;
    const gp_Dir n(dir.x(), dir.y(), dir.z());
    const gp_Pnt b0(base.x(), base.y(), base.z());
    const gp_Ax3 frame(b0, n);
    const gp_Dir ux = frame.XDirection(), uy = frame.YDirection();
    // An edge's points: its ends and some between (a curve's shape).
    auto samples = [](const TopoDS_Edge& e, int k) {
        std::vector<gp_Pnt> pts;
        try {
            BRepAdaptor_Curve cu(e);
            const int m = cu.GetType() == GeomAbs_Line ? 1 : k;
            for (int i = 0; i <= m; ++i)
                pts.push_back(cu.Value(cu.FirstParameter() + (cu.LastParameter() - cu.FirstParameter()) * i / m));
        } catch (const Standard_Failure&) {
        }
        return pts;
    };
    struct Bounds {
        double x0 = 1e300, y0 = 1e300, x1 = -1e300, y1 = -1e300;
        void add(const gp_Pnt& p, const gp_Pnt& o, const gp_Dir& ux, const gp_Dir& uy)
        {
            const gp_Vec v(o, p);
            const double x = v.Dot(gp_Vec(ux)), y = v.Dot(gp_Vec(uy));
            x0 = std::min(x0, x), x1 = std::max(x1, x), y0 = std::min(y0, y), y1 = std::max(y1, y);
        }
    } foot;
    for (TopExp_Explorer ex(footprint, TopAbs_EDGE); ex.More(); ex.Next())
        for (const gp_Pnt& p : samples(TopoDS::Edge(ex.Current()), 16))
            foot.add(p, b0, ux, uy);
    if (foot.x0 > foot.x1)
        return out;
    const double tol = std::max(1e-6, 1e-6 * std::hypot(foot.x1 - foot.x0, foot.y1 - foot.y0));
    const auto& scene = m_viewport->scene();
    for (const auto& body : before->bodies) {
        if (!body || body->shape.IsNull())
            continue;
        const int oi = scene.indexOf(body->id);
        if (oi < 0 || !scene.objects()[size_t(oi)].visible)
            continue;   // (only what's shown)
        const auto topo = body->topology();
        if (!topo)
            continue;
        for (int i = 1; i <= topo->faces.Extent(); ++i) {
            const TopoDS_Face face = TopoDS::Face(topo->faces(i));
            BRepAdaptor_Surface su(face, false);
            if (su.GetType() != GeomAbs_Plane)
                continue;
            const gp_Pln pl = su.Plane();
            if (std::abs(pl.Axis().Direction().Dot(n)) < 1.0 - 1e-6)
                continue;
            const double distance = gp_Vec(b0, pl.Location()).Dot(gp_Vec(n));
            if (!std::isfinite(distance) || std::abs(distance) <= tol)
                continue;
            Bounds fb;
            FaceStop stop;
            stop.distance = distance;
            for (TopExp_Explorer ex(face, TopAbs_EDGE); ex.More(); ex.Next()) {
                const std::vector<gp_Pnt> pts = samples(TopoDS::Edge(ex.Current()), 24);
                for (size_t k = 0; k < pts.size(); ++k) {
                    fb.add(pts[k], b0, ux, uy);
                    if (k > 0)
                        stop.outline.push_back({qv(pts[k - 1].XYZ()), qv(pts[k].XYZ())});
                }
            }
            if (fb.x0 <= foot.x1 + tol && fb.x1 >= foot.x0 - tol && fb.y0 <= foot.y1 + tol && fb.y1 >= foot.y0 - tol)
                out.push_back(std::move(stop));
        }
    }
    std::sort(out.begin(), out.end(), [](const FaceStop& a, const FaceStop& b) { return a.distance < b.distance; });
    return out;
}

double dragStep(double halfHeight)
{
    const double raw = std::max(halfHeight / 40.0, 1e-4);
    const double p = std::pow(10.0, std::floor(std::log10(raw)));
    return raw / p < 2.0 ? p : raw / p < 5.0 ? 2.0 * p : 5.0 * p;
}

bool freeDrag(Qt::KeyboardModifiers modifiers)
{
    return modifiers & (Qt::AltModifier | Qt::ControlModifier);
}

QString draggedText(double value, double step, const char* unit)
{
    const int decimals = step > 0 ? std::clamp(int(std::ceil(-std::log10(step) - 1e-9)), 0, 6) : 2;
    QString t = QString::number(value, 'f', decimals);
    if (t.contains('.')) {
        while (t.endsWith('0'))
            t.chop(1);
        if (t.endsWith('.'))
            t.chop(1);
    }
    if (t == QStringLiteral("-0"))
        t = QStringLiteral("0");
    return unit && *unit ? t + QStringLiteral(" ") + QString::fromUtf8(unit) : t;
}

std::optional<double> FeatureCommand::distance2Value() const
{
    if (m_spec.arrow2.empty())
        return std::nullopt;
    for (const Field& f : m_fields)
        if (f.spec->key == m_spec.arrow2 && f.value) {
            const QString t = f.value->text().trimmed();
            static const QRegularExpression begun(QStringLiteral("^[-+]?\\.?$"));
            if (begun.match(t).hasMatch())
                return 0.0;   // (empty, or a number begun)
            static const QRegularExpression num(QStringLiteral("^\\s*([-+]?(\\d+\\.?\\d*|\\.\\d+))\\s*(mm|deg|°)?\\s*$"));
            const auto m = num.match(t);
            if (m.hasMatch())
                return m.captured(1).toDouble() * (m.captured(3).isEmpty() && QString::fromLatin1(f.spec->unit) == "mm"
                                                     ? units::factor(units::length(*m_doc->definition())) : 1.0);
            // An expression: its value, in the field's unit.
            try {
                const auto def = m_doc->definition();
                const bool angle = f.spec->unit && std::string(f.spec->unit) == "deg";
                const double v = cc::doc::evaluateExpression(withUnit(t, f.spec->unit).toStdString(),
                                                             angle ? cc::doc::UnitKind::Angle : cc::doc::UnitKind::Length,
                                                             def->params, def->params.evaluate());
                return angle ? v * 180.0 / 3.14159265358979323846 : v;
            } catch (const std::exception&) {
            }
        }
    return std::nullopt;
}

void FeatureCommand::stretchPreview()
{
    if (!m_host.transformPreview || !m_previewing || !m_previewStretchable || std::abs(m_previewDist) < 1e-9)
        return;
    QVector3D base, d;
    const auto dist = distanceValue();
    if (!dist || !arrowFrame(base, d))
        return;
    const double k = *dist / m_previewDist;
    if (std::abs(k) < 1e-3)
        return;
    // p' = p + (k - 1) ((p - base) . d) d: lengths along the extrude scaled about its start.
    const float c = float(k - 1), bd = QVector3D::dotProduct(base, d);
    QMatrix4x4 m;
    for (int r = 0; r < 3; ++r) {
        for (int col = 0; col < 3; ++col)
            m(r, col) = (r == col ? 1.f : 0.f) + c * d[r] * d[col];
        m(r, 3) = -c * bd * d[r];
    }
    const Json op = get(values(), "op");
    m_host.transformPreview(m, op == "cut" || op == "intersect");
}

void FeatureCommand::armValueBox()
{
    if (!m_valueBox)
        return;
    m_typing = false;
    m_valueBox->selectAll();
}

int FeatureCommand::arrowAt(QPointF p) const
{
    auto near = [&](const QPointF& from, const QPointF& to) {
        if (m_spec.dial)
            return std::hypot(p.x() - from.x(), p.y() - from.y()) <= 11;
        return dragarrow::hit(p, from, to);
    };
    if (bool slide = false; midHandleAt(p, &slide) >= 0)
        return 4;   // (a variable fillet's mid point)
    if (m_arrowShown && near(m_arrowFrom, m_arrowTo))
        return 1;
    if (m_arrow2Shown && near(m_arrow2From, m_arrow2To))
        return 2;
    return 0;
}

double FeatureCommand::lineParam(QPointF logical, int side) const
{
    // The point of the arrow's line nearest the mouse's ray: its distance from the start (side
    // 2: along the other way).
    QVector3D base, dir;
    if (side == 2 ? !arrow2Frame(base, dir) : !arrowFrame(base, dir))
        return 0;
    QVector3D o, r;
    m_viewport->camera().rayAt(logical * m_viewport->view()->devicePixelRatio(), o, r);
    r.normalize();
    const QVector3D w0 = base - o;
    const double b = QVector3D::dotProduct(dir, r), d = QVector3D::dotProduct(dir, w0), e = QVector3D::dotProduct(r, w0);
    const double den = 1 - b * b;
    if (std::abs(den) < 1e-6)
        return (side == 2 ? distance2Value() : distanceValue()).value_or(0);
    return (b * e - d) / den;
}

QString FeatureCommand::pickName(const Pick& p) const
{
    const auto last = m_host.last();
    const auto def = m_doc->definition();
    auto featureName = [&](const std::string& id) {
        const auto f = def ? def->feature(id) : nullptr;
        return QString::fromStdString(f ? f->name : id);
    };
    auto bodyName = [&](const std::string& id) {
        return QString::fromStdString(last ? last->bodyName(id) : id);
    };
    const Json& v = p.value;
    if (v.is_array()) {
        if (v.empty())
            return tr("Empty chain");
        const QString first = pickName(Pick{v.front()});
        return v.size() == 1 ? first : tr("%1 (%2 segments)").arg(first).arg(v.size());
    }
    if (v.is_string()) {
        const std::string s = v.get<std::string>();
        if (last && last->finalState && last->finalState->body(s))
            return bodyName(s);
        if (s == "O")
            return tr("Origin");
        if (s == "X" || s == "Y" || s == "Z")
            return tr("%1 Axis").arg(QString::fromStdString(s));
        if (s == "XY" || s == "XZ" || s == "YZ")
            return tr("%1 Plane").arg(QString::fromStdString(s));
        return featureName(s);
    }
    if (!v.is_object())
        return QString::fromStdString(v.dump());
    // A joint's or mate's place on the origin, construction geometry or a sketch.
    if (v.contains("joint_origin") && v["joint_origin"].is_string())
        return featureName(v["joint_origin"].get<std::string>());
    if (v.contains("geometry")) {
        const Json& g = v["geometry"];
        if (g.is_string()) {
            const std::string s = g.get<std::string>();
            if (s == "O")
                return tr("Origin");
            if (s == "X" || s == "Y" || s == "Z")
                return tr("%1 Axis").arg(QString::fromStdString(s));
            if (s == "XY" || s == "XZ" || s == "YZ")
                return tr("%1 Plane").arg(QString::fromStdString(s));
            return featureName(s);
        }
        if (g.is_object() && g.contains("sketch")) {
            Pick inner = p;
            inner.value = g;
            return pickName(inner);
        }
    }
    // Between two faces, two edges, a Ctrl-held face's snap point.
    if (v.contains("between"))
        return tr("Between two faces");
    if (v.contains("edges"))
        return tr("Two edge intersection");
    if (v.contains("ref") && v["ref"].is_object()) {
        Pick face = p;
        face.value = v["ref"];
        const std::string kind = snapKindOf(v);
        const QString word = snapWord(kind);
        return v.contains("at") || kind != "center" ? QStringLiteral("%1 · %2").arg(word.left(1).toUpper() + word.mid(1), pickName(face))
                                                    : pickName(face);
    }
    // A stored (persistent) reference, an edited feature's: where it lands now.
    for (const char* k : {"face", "edge", "vertex"})
        if (v.contains(k) && v[k].is_object() && !v[k].contains("topo") && v.contains("body") && last && last->finalState) {
            const cc::doc::Resolved r = cc::doc::resolveReference(*last->finalState, v);
            const QString word = !strcmp(k, "edge") ? tr("Edge") : !strcmp(k, "vertex") ? tr("Vertex") : tr("Face");
            if (r.ok() && !r.topo.empty())
                return QStringLiteral("%1 %2 \u00b7 %3").arg(word).arg(r.topo.front() + 1).arg(bodyName(r.body));
            return tr("%1 (not found) \u00b7 %2").arg(word, bodyName(v.value("body", "")));
        }
    if (v.contains("outside") && !v["outside"].empty())
        return tr("Face outside sketch · %1").arg(bodyName(v["face"].value("body", "")));
    if (v.contains("face") && v["face"].is_object())
        return tr("Face %1 \u00b7 %2").arg(v["face"].value("topo", 0) + 1).arg(bodyName(v["face"].value("body", "")));
    if (v.contains("kind") && v.contains("body")) {
        const std::string k = v.value("kind", "face");
        const QString kind = k == "edge" ? tr("Edge") : k == "vertex" ? tr("Vertex") : tr("Face");
        return QStringLiteral("%1 %2 \u00b7 %3").arg(kind).arg(v.value("topo", 0) + 1).arg(bodyName(v.value("body", "")));
    }
    if (v.contains("sketch")) {
        const std::string sk = v["sketch"].get<std::string>();
        if (v.contains("at") && last && last->finalState) {
            // Its region's number in the sketch.
            int index = 0;
            auto it = last->finalState->sketches.find(sk);
            if (it != last->finalState->sketches.end() && it->second && v["at"].is_array() && v["at"].size() == 2) {
                double best = 1e300;
                for (size_t i = 0; i < it->second->profiles.size(); ++i) {
                    const auto& s = it->second->profiles[i].sample;
                    const double dd = std::hypot(s.X() - v["at"][0].get<double>(), s.Y() - v["at"][1].get<double>());
                    if (dd < best)
                        best = dd, index = int(i);
                }
                // A text's letter: which of its letters.
                const auto& profiles = it->second->profiles;
                if (size_t(index) < profiles.size() && !profiles[size_t(index)].text.empty()) {
                    int letter = 1;
                    for (int i = 0; i < index; ++i)
                        letter += profiles[size_t(i)].text == profiles[size_t(index)].text;
                    return tr("Text %1, letter %2 \u00b7 %3")
                        .arg(QString::fromStdString(profiles[size_t(index)].text))
                        .arg(letter)
                        .arg(featureName(sk));
                }
            }
            return tr("Profile %1 \u00b7 %2").arg(index + 1).arg(featureName(sk));
        }
        if (v.contains("curve"))
            return tr("Curve %1 \u00b7 %2").arg(QString::fromStdString(v["curve"].get<std::string>()), featureName(sk));
        if (v.contains("point"))
            return tr("Point %1 \u00b7 %2").arg(QString::fromStdString(v["point"].get<std::string>()), featureName(sk));
    }
    if (v.contains("ref"))
        return tr("Point on a face");
    return QString::fromStdString(v.dump());
}

void FeatureCommand::updateLists()
{
    // Each selection's picks, named, each with an x that takes it out (SolidWorks' selection boxes); an edited
    // feature's as it has them, till picked anew.
    if (m_similarHover)
        return;   // (Select Similar hovered: the dialog keeps its size, the button under the mouse)
    const Values v = values();
    bool resized = false;
    for (Field& f : m_fields) {
        if (!f.list)
            continue;
        const bool storedOnly = f.picks.empty() && !f.repicked && !f.stored.is_null();
        std::vector<Pick> rows = f.picks;
        if (storedOnly)
            for (const Json& s : f.stored.is_array() ? f.stored : Json::array({f.stored})) {
                Pick p;
                p.value = s;
                rows.push_back(p);
            }
        if (f.group) {
            QSignalBlocker block(f.group);
            f.group->clear();
            f.group->addItem(tr("Automatic: join connected"), -1);
            f.group->addItem(f.spec->key == "guides" ? tr("New guide") : tr("New section"), -2);
            for (size_t i = 0; i < rows.size(); ++i) {
                const int count = rows[i].value.is_array() ? int(rows[i].value.size()) : 1;
                const auto label = f.spec->key == "guides" ? tr("Guide %1 — %2 segments") : tr("Section %1 — %2 segments");
                f.group->addItem(label.arg(i + 1).arg(count), int(i));
            }
            int index = f.group->findData(f.groupTarget);
            if (index < 0)
                f.groupTarget = -1, index = 0;
            f.group->setCurrentIndex(index);
            m_panel->showRow(f.groupRow, !f.spec->shown || f.spec->shown(v));
        }
        const bool shown = (!f.spec->shown || f.spec->shown(v)) && !rows.empty();
        std::string sig = shown ? (storedOnly ? "s" : "1") : "0";
        for (const Pick& pk : rows)
            sig += pk.value.dump();
        if (sig == f.listed)
            continue;
        f.listed = sig;
        resized = true;
        // Rebuilt (the old rows go later: an x being clicked is one of them).
        for (QObject* c : f.list->children())
            if (auto* w = qobject_cast<QWidget*>(c)) {
                w->hide();
                w->deleteLater();
            }
        auto* lay = static_cast<QVBoxLayout*>(f.list->layout());
        for (size_t i = 0; i < rows.size() && shown; ++i) {
            QString name = pickName(rows[i]);
            if (f.spec->pathGroups)
                name = (f.spec->key == "guides" ? tr("Guide %1: %2") : tr("Section %1: %2")).arg(i + 1).arg(name);
            QToolButton* x = CommandPanel::addItemRow(f.list, name,
                                                      QStringLiteral("command:remove_%1_%2").arg(QString::fromStdString(f.spec->key)).arg(i));
            QWidget* row = x->parentWidget();
            row->setObjectName(QStringLiteral("command:row_%1_%2").arg(QString::fromStdString(f.spec->key)).arg(i));   // (hovered: just it shown)
            row->setProperty("pickKey", QString::fromStdString(f.spec->key));
            row->setProperty("pickValue", QString::fromStdString(rows[i].value.dump()));
            row->installEventFilter(this);
            const Json value = rows[i].value;
            const std::string key = f.spec->key;
            connect(x, &QToolButton::clicked, this, [this, key, value, storedOnly, index = int(i)] {
                QTimer::singleShot(0, this, [this, key, value, storedOnly, index] {
                    for (Field& g : m_fields)
                        if (g.spec->key == key) {
                            if (storedOnly) {
                                // (What the edited feature had: the rest of it kept, as picks, this one out.)
                                for (const Json& s : g.stored.is_array() ? g.stored : Json::array({g.stored}))
                                    if (s != value) {
                                        Pick p;
                                        p.value = s;
                                        g.picks.push_back(p);
                                    }
                                g.stored = Json();
                            }
                            auto it = std::find_if(g.picks.begin(), g.picks.end(), [&](const Pick& q) { return q.value == value; });
                            if (it != g.picks.end())
                                g.picks.erase(it);
                            if (g.groupTarget == index)
                                g.groupTarget = -1;
                            else if (g.groupTarget > index)
                                --g.groupTarget;
                            g.repicked = true;
                        }
                    refresh();
                    schedulePreview();
                });
            });
            if (f.spec->pathGroups && rows[i].value.is_array())
                for (size_t segment = 0; segment < rows[i].value.size(); ++segment) {
                    const Json part = rows[i].value[segment];
                    auto* remove = CommandPanel::addItemRow(f.list, tr("  %1").arg(pickName(Pick{part})),
                        QStringLiteral("command:remove_segment_%1_%2_%3").arg(QString::fromStdString(key)).arg(i).arg(segment));
                    connect(remove, &QToolButton::clicked, this, [this, key, part] {
                        QTimer::singleShot(0, this, [this, key, part] {
                            if (auto* g = field(key))
                                groupPick(*g, Pick{part});
                            refresh();
                            schedulePreview();
                        });
                    });
                }
        }
        f.list->setVisible(shown);
        lay->activate();
    }
    if (resized && m_panel) {
        if (m_panel->layout())
            m_panel->layout()->activate();
        m_panel->adjustSize();
        m_panel->reposition();
    }
}

TopoDS_Shape FeatureCommand::profileFaces()
{
    std::string key;
    TopoDS_Shape s = picksFaces(true, &key);
    if (key == m_probeKey)
        return m_probes;
    m_probeKey = key;
    m_probes = s;
    return m_probes;
}

std::optional<gp_Pnt> FeatureCommand::profilesCentroid() const
{
    // The picked profiles' (the primary ones') centre of area, all of them together (SolidCraft's arrow stands there).
    std::string key;
    picksFaces(false, &key, true);
    if (key.empty())
        return std::nullopt;
    if (key == m_centroidKey)
        return m_centroid;
    m_centroidKey = key;
    m_centroid.reset();
    const TopoDS_Shape built = picksFaces(false, nullptr);
    if (built.IsNull())
        return m_centroid;
    GProp_GProps g;
    BRepGProp::SurfaceProperties(built, g);
    if (g.Mass() > 1e-12)
        m_centroid = g.CentreOfMass();
    return m_centroid;
}

TopoDS_Shape FeatureCommand::picksFaces(bool secondary, std::string* keyOut, bool keyOnly) const
{
    const auto last = m_host.last();
    const Values v = values();
    // Picks ([{"sketch", "at": [u, v]}, {"face": ...}]) or, editing, the stored form
    // ({"sketch", "regions": [{"at"}, ...]} / {"sketch", "at": [[u, v], ...]}): one per profile.
    Json pr = Json::array();
    auto take = [&](const Json& o) {
        if (o.is_object() && o.contains("faces")) {
            const auto groups = o.value("outside", Json::array());
            for (size_t i = 0; i < o["faces"].size(); ++i)
                pr.push_back({{"face", o["faces"][i]}, {"outside", i < groups.size() ? groups[i] : Json::array()}});
            if (!o.contains("sketch"))
                return;
        }
        if (o.is_object() && o.contains("sketch") && o.contains("regions") && o["regions"].is_array()) {
            for (const Json& r : o["regions"])
                pr.push_back({{"sketch", o["sketch"]}, {"at", r.value("at", Json())}});
        } else if (o.is_object() && o.contains("sketch") && o.contains("at") && o["at"].is_array() && !o["at"].empty() &&
                   o["at"][0].is_array()) {
            for (const Json& at : o["at"])
                pr.push_back({{"sketch", o["sketch"]}, {"at", at}});
        } else if (o.is_object()) {
            pr.push_back(o);
        }
    };
    for (const char* key : {"profiles", "_profiles2"}) {
        if (!secondary && std::string(key) == "_profiles2")
            continue;
        const Json& j = get(v, key);
        if (j.is_array())
            for (const Json& o : j)
                take(o);
        else
            take(j);
    }
    if (!last || !last->finalState || pr.empty()) {
        if (keyOut)
            keyOut->clear();
        return {};
    }
    const std::string key = pr.dump() + "@" + std::to_string(reinterpret_cast<uintptr_t>(last.get()));
    if (keyOut)
        *keyOut = key;
    if (keyOnly)
        return {};   // (the key's enough)
    const auto before = baseState();
    if (!before)
        return {};
    const auto& st = *before;
    BRep_Builder bb;
    TopoDS_Compound out;
    bb.MakeCompound(out);
    bool any = false;
    for (const Json& p : pr) {
        TopoDS_Face face;
        if (p.contains("sketch") && p.contains("at") && p["at"].is_array() && p["at"].size() == 2) {
            auto it = st.sketches.find(p["sketch"].get<std::string>());
            if (it == st.sketches.end() || !it->second)
                continue;
            const double u = p["at"][0].get<double>(), w = p["at"][1].get<double>();
            double best = 1e300;
            for (const auto& prof : it->second->profiles) {
                const double dd = std::hypot(prof.sample.X() - u, prof.sample.Y() - w);
                if (dd < best) {
                    best = dd;
                    face = prof.face;
                }
            }
        } else if (const Json fr = p.contains("face") ? asTopo(st, p["face"]) : Json();
                   fr.is_object() && fr.contains("topo") && fr.contains("body")) {
            const cc::doc::Body* body = st.body(fr["body"].get<std::string>());
            const auto topo = body ? body->topology() : nullptr;
            const int i = fr["topo"].get<int>();
            if (topo && i >= 0 && i < topo->faces.Extent())
                face = TopoDS::Face(topo->faces(i + 1));
        }
        if (face.IsNull())
            continue;
        try {
            for (const auto& region : cc::doc::outsideProfiles(st, face, p.value("outside", Json::array())))
                bb.Add(out, BRepBuilderAPI_Copy(region).Shape());
        } catch (const Standard_Failure&) {
            return {};
        } catch (const std::exception&) {
            return {};
        }
        any = true;
    }
    return any ? TopoDS_Shape(out) : TopoDS_Shape();
}

int FeatureCommand::extrudeSide() const
{
    const Values v = values();
    if (get(v, "direction") != "one")
        return 1;
    const auto dist = distanceValue();
    if (!dist || !std::isfinite(*dist) || std::abs(*dist) < 1e-9)
        return 0;
    const int s = *dist > 0 ? 1 : -1;
    return get(v, "flip") == true ? -s : s;
}

std::string FeatureCommand::latchContext()
{
    // What the latched operation was decided for: the picks (and the model they're on), where it starts, how it goes, and
    // the bodies shown.
    const Values v = values();
    profileFaces();   // (m_probeKey: the picks and the model)
    std::string c = m_probeKey;
    for (const char* k : {"start", "start_offset", "start_ref", "direction", "measure", "along", "thin", "extent", "to"})
        c += std::string("|") + k + "=" + get(v, k).dump();
    for (const auto& o : m_viewport->scene().objects())
        if (o.visible && o.id.rfind("preview:", 0) != 0)
            c += "|" + o.id;
    return c;
}

void FeatureCommand::autoOperation()
{
    // SolidCraft's Smart Extrude on Fusion's test: Cut when the extrusion goes into a body (the one it starts on, or
    // another it reaches), Join when it only touches one, New Body when it meets none; the test is exact (the profiles'
    // prism over the extrude's span, intersected with each body). The first answer for the side it goes to is latched
    // there (extrudeSide, latchContext). Editing: what it has is the latch for the side it's on, as opened. Chosen by
    // hand: kept.
    if (m_spec.type != "extrude" || m_opTouched || m_loading)
        return;
    Field* op = field("op");
    const auto last = m_host.last();
    const auto before = baseState();
    if (!op || !op->choice || !last || !last->finalState || !before)
        return;
    QVector3D base, dir;
    if (!arrowFrame(base, dir))
        return;
    const Values v = values();
    if (get(v, "extent") != "distance" && get(v, "extent") != "to")
        return;   // (through all, up to next / a body: kept as it is)
    const auto dist = distanceValue();
    if (!dist || std::abs(*dist) < 1e-9)
        return;   // (a zero distance changes nothing)
    const int side = extrudeSide();
    if (side == 0)
        return;
    const std::string ctx = latchContext();
    if (ctx != m_latchCtx) {
        const bool first = m_latchCtx.empty();
        m_latchCtx = ctx;
        m_latchSide = 0;
        m_latchOp.clear();
        if (first && !m_editing.empty()) {
            // Editing, as opened: its operation is the side's.
            m_latchSide = side;
            m_latchOp = op->spec->choices[size_t(std::max(0, op->choice->currentIndex()))].second;
        }
    }
    if (m_latchSide == side && !m_latchOp.empty()) {
        applyOperation(m_latchOp);
        return;
    }
    // The span along the extrude: [t0, t1] from the profile.
    double t0 = std::min(0.0, *dist), t1 = std::max(0.0, *dist);
    const std::string direction = get(v, "direction").is_string() ? get(v, "direction").get<std::string>() : "one";
    if (direction == "symmetric") {
        const double h = std::abs(*dist) / (get(v, "measure") == "whole" ? 2 : 1);
        t0 = -h, t1 = h;
    } else if (direction == "two") {
        for (const Field& f : m_fields)
            if (f.spec->key == "distance2" && f.value) {
                bool okNum = false;
                const double d2 = f.value->text().remove("mm").trimmed().toDouble(&okNum);
                if (okNum)
                    t0 = std::min(t0, -d2), t1 = std::max(t1, -d2);
            }
    }
    double startOff = 0;
    if (get(v, "start") == "offset")
        for (const Field& f : m_fields)
            if (f.spec->key == "start_offset" && f.value) {
                bool okNum = false;
                const double o = f.value->text().remove("mm").trimmed().toDouble(&okNum);
                if (okNum)
                    startOff = o;
            }
    const TopoDS_Shape faces = profileFaces();
    if (faces.IsNull())
        return;
    const gp_Dir d(dir.x(), dir.y(), dir.z());
    const std::string key = m_probeKey + QString(" %1 %2 %3 %4 %5 %6")
                                             .arg(t0, 0, 'g', 10).arg(t1, 0, 'g', 10).arg(startOff, 0, 'g', 10)
                                             .arg(d.X(), 0, 'g', 10).arg(d.Y(), 0, 'g', 10).arg(d.Z(), 0, 'g', 10)
                                             .toStdString();
    if (key == m_autoKey && !m_autoWant.empty() && !m_probeBusy && !m_probeNext) {
        // (Asked already, the same span on the same model: the same answer, latched for this side now.)
        m_latchSide = side;
        m_latchOp = m_autoWant;
        applyOperation(m_latchOp);
        return;
    }
    if (key == m_autoKey)
        return;   // (being asked)
    m_autoKey = key;
    OperationProbe probe{key, before, faces, d.X(), d.Y(), d.Z(), t0, t1, startOff, ctx, side};
    if (m_probeBusy)
        m_probeNext = std::move(probe);   // (the latest; those between don't matter)
    else
        startProbe(std::move(probe));
}

namespace {

// What an extrude's prism does to the bodies: "cut" if it goes into one, "join" if it only touches one, "new" if
// it meets none, "" if the kernel couldn't say. `wasCut`: it was going in. Getting in takes a real overlap and
// getting out takes none at all, so a span that ends right at a face (the mouse resting on the boundary, and the
// numbers wobbling either side of it) doesn't flicker between the two.
std::string probeOperation(const cc::doc::ModelState& before, const TopoDS_Shape& faces, const gp_Dir& d, double t0, double t1, double startOffset, bool wasCut)
{
    gp_Trsf at;
    at.SetTranslation(gp_Vec(d) * (startOffset + t0));
    const TopoDS_Shape tool = BRepPrimAPI_MakePrism(faces.Moved(TopLoc_Location(at)), gp_Vec(d) * (t1 - t0)).Shape();
    GProp_GProps tg;
    BRepGProp::VolumeProperties(tool, tg);
    const double toolVol = std::abs(tg.Mass());
    const double threshold = wasCut ? 1e-6 : std::max(1e-4, 1e-3 * toolVol);
    Bnd_Box tbox;
    BRepBndLib::Add(tool, tbox);
    bool touching = false;
    for (const auto& body : before.bodies) {
        if (!body || body->shape.IsNull())
            continue;
        Bnd_Box box;
        BRepBndLib::Add(body->shape, box);
        box.Enlarge(1e-3);
        if (box.IsOut(tbox))
            continue;
        // Boxes that only meet at a face share no volume: no boolean needed to say so (a drag up off a flat face, the usual thing).
        {
            double ax0, ay0, az0, ax1, ay1, az1, bx0, by0, bz0, bx1, by1, bz1;
            box.Get(ax0, ay0, az0, ax1, ay1, az1);
            tbox.Get(bx0, by0, bz0, bx1, by1, bz1);
            const double thin = 3e-3;   // (the box's own slack, 1e-3 each side, and a bit)
            if (std::min(ax1, bx1) - std::max(ax0, bx0) < thin || std::min(ay1, by1) - std::max(ay0, by0) < thin || std::min(az1, bz1) - std::max(az0, bz0) < thin) {
                // Touching? A profile lying on a face of it, the usual way, says so quickest.
                if (!touching) {
                    try {
                        BRepClass3d_SolidClassifier onBody(body->shape);
                        for (TopExp_Explorer ex(faces, TopAbs_FACE); ex.More() && !touching; ex.Next()) {
                            const TopoDS_Face face = TopoDS::Face(ex.Current());
                            double u0, u1, v0, v1;
                            BRepTools::UVBounds(face, u0, u1, v0, v1);
                            BRepAdaptor_Surface surface(face);
                            BRepClass_FaceClassifier inFace;
                            for (int i = 1; i <= 4 && !touching; ++i)
                                for (int j = 1; j <= 4 && !touching; ++j) {
                                    const gp_Pnt2d uv(u0 + (u1 - u0) * i / 5, v0 + (v1 - v0) * j / 5);
                                    inFace.Perform(face, uv, 1e-7);
                                    if (inFace.State() != TopAbs_IN)
                                        continue;
                                    const gp_Pnt p = surface.Value(uv.X(), uv.Y());
                                    for (const double along : {startOffset + t0, startOffset + t1}) {
                                        onBody.Perform(p.Translated(gp_Vec(d) * along), 1e-5);
                                        if (onBody.State() == TopAbs_ON)
                                            touching = true;
                                    }
                                }
                        }
                    } catch (const Standard_Failure&) {
                    }
                }
                if (!touching) {
                    BRepExtrema_DistShapeShape dss(tool, body->shape);
                    touching = dss.IsDone() && dss.Value() < 1e-4;
                }
                continue;
            }
        }
        // A plain case first, where a boolean's seconds on a heavy body aren't needed: a good part of the prism's points inside it is an answer.
        try {
            int inside = 0, tried = 0;
            BRepClass3d_SolidClassifier classifier(body->shape);
            for (TopExp_Explorer ex(faces, TopAbs_FACE); ex.More() && tried < 36; ex.Next()) {
                const TopoDS_Face face = TopoDS::Face(ex.Current());
                double u0, u1, v0, v1;
                BRepTools::UVBounds(face, u0, u1, v0, v1);
                BRepAdaptor_Surface surface(face);
                BRepClass_FaceClassifier inFace;
                for (int i = 1; i <= 5 && tried < 36; ++i)
                    for (int j = 1; j <= 5 && tried < 36; ++j) {
                        const gp_Pnt2d uv(u0 + (u1 - u0) * i / 6, v0 + (v1 - v0) * j / 6);
                        inFace.Perform(face, uv, 1e-7);
                        if (inFace.State() != TopAbs_IN)
                            continue;
                        const double along = startOffset + t0 + (t1 - t0) * (1 + (i + j) % 3) / 4;
                        classifier.Perform(surface.Value(uv.X(), uv.Y()).Translated(gp_Vec(d) * along), 1e-7);
                        ++tried;
                        if (classifier.State() == TopAbs_IN)
                            ++inside;
                    }
            }
            if (tried >= 4 && inside * 5 >= tried)
                return "cut";
        } catch (const Standard_Failure&) {
        }
        // Shared volume: the extrusion goes into it. (Non-destructive: the model's shapes are shared with
        // the view, and with the preview being built beside this.)
        try {
            BRepAlgoAPI_Common common;
            TopTools_ListOfShape args, tools;
            args.Append(body->shape);
            tools.Append(tool);
            common.SetArguments(args);
            common.SetTools(tools);
            common.SetNonDestructive(Standard_True);
            common.Build();
            if (common.IsDone() && !common.HasErrors()) {
                GProp_GProps g;
                BRepGProp::VolumeProperties(common.Shape(), g);
                if (std::abs(g.Mass()) > threshold)
                    return "cut";
            }
        } catch (const Standard_Failure&) {
        }
        // Else touching it (on a face of it, or against it)?
        if (!touching) {
            BRepExtrema_DistShapeShape dss(tool, body->shape);
            touching = dss.IsDone() && dss.Value() < 1e-4;
        }
    }
    return touching ? "join" : "new";
}

} // namespace

void FeatureCommand::startProbe(OperationProbe probe)
{
    m_probeBusy = true;
    const bool wasCut = m_autoWant == "cut";
    QPointer<FeatureCommand> self(this);
    QThreadPool::globalInstance()->start([probe = std::move(probe), wasCut, self] {
        std::string want;
        try {
            want = probeOperation(*probe.before, probe.faces, gp_Dir(probe.dx, probe.dy, probe.dz), probe.t0, probe.t1, probe.startOffset, wasCut);
        } catch (...) {   // (the kernel couldn't say: what it is now stays)
        }
        QMetaObject::invokeMethod(QCoreApplication::instance(), [self, done = OperationProbe{probe.key, nullptr, {}, 0, 0, 0, 0, 0, 0, probe.context, probe.side}, want] {
            if (self)
                self->probeDone(done, want);
        }, Qt::QueuedConnection);
    });
}

void FeatureCommand::probeDone(const OperationProbe& probe, const std::string& want)
{
    m_probeBusy = false;
    // The first answer for a side is latched there (asked for the context as it still is, the extrude still on that side):
    // shown at once, and what that side keeps.
    if (!want.empty()) {
        m_autoWant = want;
        if (probe.context == m_latchCtx && probe.side == extrudeSide() && m_latchSide != probe.side) {
            m_latchSide = probe.side;
            m_latchOp = want;
        }
        if (probe.context == m_latchCtx && m_latchSide == extrudeSide() && !m_latchOp.empty())
            applyOperation(m_latchOp);
    }
    if (m_probeNext) {
        OperationProbe next = std::move(*m_probeNext);
        m_probeNext.reset();
        startProbe(std::move(next));
    }
}

void FeatureCommand::applyOperation(const std::string& want)
{
    Field* op = field("op");
    if (!op || !op->choice || m_opTouched || m_loading)
        return;
    for (int i = 0; i < int(op->spec->choices.size()); ++i)
        if (op->spec->choices[size_t(i)].second == want && op->choice->currentIndex() != i) {
            op->choice->setCurrentIndex(i);
            break;
        }
}

void FeatureCommand::waitForProbe()
{
    // OK just after a change: the operation it commits is the one these values give. The window keeps drawing
    // meanwhile, but takes no input; a kernel that won't answer doesn't hold the commit for long.
    if (!m_probeBusy)
        return;
    QElapsedTimer waited;
    waited.start();
    while ((m_probeBusy || m_probeNext) && waited.elapsed() < 4000)
        QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents | QEventLoop::WaitForMoreEvents, 20);
}

std::optional<FeatureCommand::PickPlane> FeatureCommand::planeOf(const Json& pick) const
{
    const auto last = m_host.last();
    if (!last || !last->finalState || !pick.is_object())
        return std::nullopt;
    const auto before = baseState();
    if (!before)
        return std::nullopt;
    const auto& st = *before;
    gp_Pnt p;
    gp_Dir n;
    if (pick.contains("sketch") && pick.contains("at")) {
        auto it = st.sketches.find(pick["sketch"].get<std::string>());
        const Json& at = pick["at"];
        if (it == st.sketches.end() || !it->second || !at.is_array() || at.size() != 2 || !at[0].is_number())
            return std::nullopt;
        const gp_Ax3& f = it->second->frame;
        p = f.Location().Translated(gp_Vec(f.XDirection()) * at[0].get<double>() + gp_Vec(f.YDirection()) * at[1].get<double>());
        n = f.Direction();
    } else if (pick.contains("face") && pick["face"].contains("topo")) {
        const cc::doc::Body* b = st.body(pick["face"]["body"].get<std::string>());
        const auto topo = b ? b->topology() : nullptr;
        const int i = pick["face"]["topo"].get<int>();
        if (!topo || i < 0 || i >= topo->faces.Extent())
            return std::nullopt;
        const TopoDS_Face face = TopoDS::Face(topo->faces(i + 1));
        BRepAdaptor_Surface su(face, false);
        if (su.GetType() != GeomAbs_Plane)
            return std::nullopt;
        GProp_GProps g;
        BRepGProp::SurfaceProperties(face, g);
        p = g.CentreOfMass();
        n = cc::doc::extrudeFaceNormal(face);
    } else {
        return std::nullopt;
    }
    return PickPlane{{p.X(), p.Y(), p.Z()}, {n.X(), n.Y(), n.Z()}};
}

bool FeatureCommand::readyToPreview(const Values& v) const
{
    if (m_spec.solidworksMate && !m_mates.empty())
        return true;   // (the mates added so far, with the one being set up once it's picked)
    bool anyPicked = false, anySelect = false;
    for (const Field& f : m_fields) {
        const bool shown = !f.spec->shown || f.spec->shown(v);
        if (f.select >= 0 && shown) {
            anySelect = true;
            anyPicked = anyPicked || has(v, f.spec->key);
            if (!optionalNow(*f.spec, v) && !has(v, f.spec->key))
                return false;
            // Not enough yet (a loft's first profile): nothing to preview, nothing wrong.
            if (f.spec->minPicks > 1 && int(f.picks.size()) < f.spec->minPicks && f.stored.is_null())
                return false;
        }
    }
    if (anySelect && !anyPicked && m_spec.type != "helix" && m_spec.type != "gear" && m_spec.type != "curve" && m_spec.type != "enclosure")   // (a helix or gear stands on XY till a plane is picked: shown at once)
        return false;
    if (!m_arrowKey.empty() && (m_spec.type != "hole" || get(v, "extent") == "distance") &&
        (m_spec.type != "extrude" || (get(v, "extent") == "distance" && get(v, "direction") != "two")) &&
        distanceValue().value_or(1.0) == 0.0)
        return false;
    return true;
}

std::string FeatureCommand::featureOf(const cc::doc::RegenResultPtr& r) const
{
    if (!m_editing.empty())
        return m_editing;
    if (r && r->definition)
        for (const auto& fd : r->definition->features)
            if (!m_doc->definition()->feature(fd->id))
                return fd->id;
    return {};
}

std::shared_ptr<cc::kernel::MeshData> toolPreviewMesh(const TopoDS_Shape& tool)
{
    auto mesh = std::make_shared<cc::kernel::MeshData>(cc::kernel::tessellateCopy(tool, {}));
    // Right side out (a face's prism can come inside out): by the mesh's signed volume.
    double vol = 0;
    for (size_t i = 0; i + 2 < mesh->indices.size(); i += 3) {
        const auto& a = mesh->vertices[mesh->indices[i]];
        const auto& b = mesh->vertices[mesh->indices[i + 1]];
        const auto& c = mesh->vertices[mesh->indices[i + 2]];
        vol += double(a.px) * (double(b.py) * c.pz - double(b.pz) * c.py) -
               double(a.py) * (double(b.px) * c.pz - double(b.pz) * c.px) +
               double(a.pz) * (double(b.px) * c.py - double(b.py) * c.px);
    }
    if (vol < 0) {
        for (size_t i = 0; i + 2 < mesh->indices.size(); i += 3)
            std::swap(mesh->indices[i + 1], mesh->indices[i + 2]);
        for (auto& v : mesh->vertices) {
            v.nx = -v.nx;
            v.ny = -v.ny;
            v.nz = -v.nz;
        }
    }
    mesh->computeBounds();
    return mesh;
}

void FeatureCommand::requestAsyncPreview()
{
    if (m_dragging)
        autoOperation();   // (a drag into the body: Cut as it goes)
    if (m_asyncBusy) {
        m_asyncPending = true;   // (the latest, when this one is done)
        return;
    }
    const Values v = values();
    if (!readyToPreview(v) && !m_checkingForOk)
        return;
    cc::doc::DefinitionPtr def;
    Json d;
    try {
        d = data();
        // Extrude's join / cut / intersect previewed as its tool alone over the bodies as they are (SolidCraft's): the boolean
        // runs once, for OK's check, which builds it whole.
        if (const std::string op = toolOp(d);
            m_spec.toolPreview && !m_checkingForOk && d.is_object() && (op == "join" || op == "cut" || op == "intersect"))
            d["_preview_tool_only"] = true;
        // The same feature on the same model: the preview it gave, shown again.
        if (m_previewing && m_lastPreview && d.dump() == m_previewKey && m_doc->definition() == m_previewDef) {
            m_host.showPreview(m_lastPreview, m_previewFeature);
            if (m_dragging)
                stretchPreview();
            return;
        }
        def = m_editing.empty() ? m_doc->previewDefinition("feature.add", {{"type", m_spec.type}, {"data", d}})
                                : m_doc->previewDefinition("feature.edit", {{"feature", m_editing}, {"data", d}});
    } catch (const std::exception& e) {
        // (While its value is being typed, the last good preview stays: "5-" on the way to "5-2".)
        const bool typing = m_valueBox && (m_valueBox->hasFocus() || m_typing);
        if (!m_dragging) {
            if (m_previewing && !typing) {
                m_host.endPreview();
                m_previewing = false;
            }
            m_host.status(plainProblem(QString::fromUtf8(e.what())));
        }
        return;
    }
    m_asyncBusy = true;
    const double dist = distanceValue().value_or(0.0);
    const uint64_t generation = m_doc->generation();
    auto doc = m_doc;
    QPointer<FeatureCommand> self(this);
    const std::string key = d.dump();
    const std::string editing = m_editing;
    const std::string label = (m_editing.empty() ? "Previewing " : "Previewing the change to ") + m_spec.title.toStdString();
    QThreadPool::globalInstance()->start([doc, def, generation, self, dist, key, editing, label] {
        const cc::doc::ProgressLabel labelled(label);
        cc::doc::RegenResultPtr r;
        std::string error;
        const void* toolKey = nullptr;
        std::shared_ptr<cc::kernel::MeshData> toolMesh;
        QElapsedTimer timing;
        timing.start();
        try {
            r = doc->regeneratePreview(def, generation);
            if (timingLog())
                spdlog::info("TIMING preview (worker): regen {} ms", timing.elapsed());
            // The tool's mesh too, here: a heavy profile's takes the main thread a good fraction of a second.
            if (r && r->finalState && def && !def->features.empty()) {
                const std::string feature = editing.empty() ? def->features.back()->id : editing;
                const auto tool = r->finalState->tools.find(feature);
                if (tool != r->finalState->tools.end() && !tool->second.shape.shape.IsNull()) {
                    toolKey = tool->second.shape.shape.TShape().get();
                    toolMesh = toolPreviewMesh(tool->second.shape.shape);
                }
            }
        } catch (const std::exception& e) {
            error = e.what();
        } catch (...) {   // (an OCCT failure: else the dialog would wait for this one for ever)
            error = "the preview failed in the kernel";
        }
        QMetaObject::invokeMethod(QCoreApplication::instance(), [self, r, dist, key, error, toolKey, toolMesh] {
            if (self)
                self->asyncPreviewDone(r, dist, key, error, toolKey, toolMesh);
        }, Qt::QueuedConnection);
    });
}

void FeatureCommand::asyncPreviewDone(cc::doc::RegenResultPtr r, double dist, std::string key, std::string error, const void* toolKey, std::shared_ptr<cc::kernel::MeshData> toolMesh)
{
    m_asyncBusy = false;
    m_toolEdgeCount = toolMesh ? toolMesh->edgeSegmentCount() : 0;
    if (toolMesh && m_host.prepareTool)
        m_host.prepareTool(toolKey, std::move(toolMesh));
    if (r && error.empty()) {
        m_previewFeature = featureOf(r);
        previewArrived(r, key, dist);
    } else if (!error.empty() && !m_dragging) {
        m_host.status(QString::fromStdString(error));
    }
    if (m_asyncPending) {
        m_asyncPending = false;
        requestAsyncPreview();
    }
    // OK was waiting on this check: now it can go on (unless another one's already on its way).
    if (m_okWaiting && !m_asyncBusy && !m_asyncPending)
        commit();
}

void FeatureCommand::ok()
{
    // It waits on the event loop (the probe, the preview): meanwhile this dialog may be finished and deleted (a
    // first OK's end, queued), or OK pressed again. Once, then, and nothing on a dialog that's gone.
    if (m_okRunning || m_committed || m_okWaiting)
        return;
    QPointer<FeatureCommand> self(this);
    m_okRunning = true;
    struct Running {
        QPointer<FeatureCommand> self;
        ~Running()
        {
            if (self)
                self->m_okRunning = false;
        }
    } running{self};
    autoOperation();   // (as the values are now: the preview may not have caught up)
    waitForProbe();
    if (!self)
        return;
    const Values v = values();
    for (const Field& f : m_fields)
        if (f.select >= 0 && (!f.spec->shown || f.spec->shown(v)) &&
            !(m_spec.solidworksMate && !m_mates.empty() && f.picks.size() < 2) &&   // (a pair half picked: left out)
            ((!optionalNow(*f.spec, v) && !has(v, f.spec->key)) ||
             (f.spec->minPicks > 1 && !f.picks.empty() && int(f.picks.size()) < f.spec->minPicks))) {
            m_host.status(f.picks.empty() ? tr("Pick the %1").arg(f.spec->label)
                                          : tr("Pick another: %1 takes %2 or more").arg(f.spec->label).arg(f.spec->minPicks));
            m_panel->setActive(f.select);
            setFilter(f.spec->pick);
            return;
        }
    // What can't be built isn't added and left red on the timeline: the dialog stays, saying why, as Fusion's does. (Built by the preview already, so no time's lost.)
    m_previewTimer->stop();
    autoOperation();
    m_checkingForOk = true;   // (even if nothing's picked yet to preview: what has no required pick, a Shell's or a Repair's, is checked here)
    requestAsyncPreview();
    if (!self)
        return;
    // Still being worked out (a heavy fillet): OK when it's done, in the background. The dialog stays and says so, and the
    // view goes on moving meanwhile; Esc cancels it.
    if (m_asyncBusy || m_asyncPending) {
        m_okWaiting = true;
        m_host.status(tr("Checking %1 before it's added: OK when that's done (Esc cancels)").arg(m_spec.title));
        return;
    }
    commit();
}

void FeatureCommand::commit()
{
    QPointer<FeatureCommand> self(this);
    m_okWaiting = false;
    m_checkingForOk = false;
    if (!m_previewProblem.isEmpty()) {
        m_refusedData = data().dump();
        spdlog::info("{} refused: {}: {}", m_spec.type, m_previewProblem.toStdString(), data().dump());
        m_host.status(m_previewProblem);
        return;
    }
    try {
        const Json d = data();
        spdlog::info("{} {}: {}", m_editing.empty() ? "feature.add" : "feature.edit", m_spec.type, d.dump());
        if (m_editing.empty()) {
            const Json made = m_doc->apply("feature.add", {{"type", m_spec.type}, {"data", d}});
            const QString name = QString::fromStdString(made.value("name", m_spec.type));
            // Built, but with a warning (amber in the dialog): said here too, not just "added".
            m_host.status(m_previewWarning.isEmpty()
                              ? tr("%1 added  (Ctrl+Z undoes; double-click it on the timeline to change it)").arg(name)
                              : tr("%1 added, with a warning: %2  (double-click it on the timeline to change it)").arg(name, m_previewWarning));
            // The depth for the next extrude (SolidWorks'): this one's size (its direction is
            // the flip's, and a cut's depth goes into the material by itself).
            if (!m_arrowKey.empty() && ((m_spec.type != "extrude" && m_spec.type != "hole") || get(values(), "extent") == "distance")) {
                if (const auto dist = distanceValue(); dist && std::abs(*dist) > 1e-9)
                    QSettings().setValue(m_spec.type == "extrude" ? QStringLiteral("extrude/lastDistance")
                                                                 : QString::fromStdString(m_spec.type + "/last_" + m_arrowKey),
                                         QString::number(std::abs(*dist), 'f', 2) + QStringLiteral(" ") +
                                             QString::fromUtf8(field(m_arrowKey) && field(m_arrowKey)->spec->unit
                                                                   ? field(m_arrowKey)->spec->unit : "mm"));
            }
        } else {
            m_doc->apply("feature.edit", {{"feature", m_editing}, {"data", d}});
            // By its name on the timeline ("Box changed"), not the command's.
            QString name = m_spec.title;
            if (const auto def = m_doc->definition())
                if (const auto fd = def->feature(m_editing))
                    name = QString::fromStdString(fd->name);
            m_host.status(m_previewWarning.isEmpty() ? tr("%1 changed  (Ctrl+Z undoes)").arg(name)
                                                     : tr("%1 changed, with a warning: %2").arg(name, m_previewWarning));
        }
    } catch (const std::exception& e) {
        if (self)
            m_host.status(QString::fromUtf8(e.what()));
        return;
    }
    if (!self)
        return;
    m_committed = true;
    m_previewTimer->stop();
    m_viewport->scene().selection.clear();
    m_viewport->view()->setReferenceSelection({});
    m_host.endPreview();
    emit finished();
}

void FeatureCommand::cancel()
{
    m_previewTimer->stop();
    m_viewport->scene().selection.clear();
    m_viewport->view()->setReferenceSelection({});
    if (m_previewing)
        m_host.endPreview();
    emit finished();
}

std::optional<double> FeatureCommand::lengthOf(const QString& text) const
{
    const QString t = text.trimmed();
    if (t.isEmpty())
        return std::nullopt;
    static const QRegularExpression num(QStringLiteral("^\\s*([-+]?(\\d+\\.?\\d*(e[-+]?\\d+)?|\\.\\d+))\\s*(mm)?\\s*$"),
                                        QRegularExpression::CaseInsensitiveOption);
    if (const auto m = num.match(t); m.hasMatch())
        return m.captured(1).toDouble() * (m.captured(4).isEmpty() ? units::factor(units::length(*m_doc->definition())) : 1.0);
    try {
        const auto def = m_doc->definition();
        return cc::doc::evaluateExpression(withUnit(t, "mm").toStdString(), cc::doc::UnitKind::Length, def->params,
                                           def->params.evaluate());
    } catch (const std::exception&) {
    }
    return std::nullopt;
}

// ---- Hole: reference edges -------------------------------------------------------------------------------------------

namespace {
// A pick's body id without its occurrence path.
std::string plainBody(const Json& ref)
{
    const std::string b = ref.is_object() ? ref.value("body", std::string()) : std::string();
    return b.substr(0, b.find('@'));
}
} // namespace

FeatureCommand::HoleRefs FeatureCommand::holeRefs() const
{
    HoleRefs h;
    if (m_spec.type != "hole")
        return h;
    const auto base0 = baseState();
    if (!base0)
        return h;
    const auto& st = *base0;
    const Values v = values();
    if (get(v, "_placement") != "face")
        return h;
    const Json& pts = get(v, "_facepts");
    if (!pts.is_array() || pts.empty() || !pts[0].is_object() || !pts[0].contains("at") || !pts[0]["at"].is_array() ||
        pts[0]["at"].size() != 3)
        return h;
    h.places = int(pts.size());
    try {
        const Json face = asTopo(st, pts[0].value("ref", Json()));
        const cc::doc::Body* b = st.body(plainBody(face));
        const int fi = face.is_object() ? face.value("topo", -1) : -1;
        if (!b || fi < 0 || fi >= b->topology()->faces.Extent())
            return h;
        BRepAdaptor_Surface sa(TopoDS::Face(b->topology()->faces(fi + 1)), false);
        if (sa.GetType() != GeomAbs_Plane)
            return h;
        h.origin = sa.Plane().Location();
        h.normal = sa.Plane().Axis().Direction();
        const Json& a = pts[0]["at"];
        h.at = gp_Pnt(a[0].get<double>(), a[1].get<double>(), a[2].get<double>());
        h.ok = true;
        std::vector<std::pair<gp_Pnt, gp_Dir>> lines;
        std::vector<double> dists;
        for (int k = 0; k < 2; ++k) {
            const Json e = asTopo(st, get(v, "_ref" + std::to_string(k + 1)));
            const cc::doc::Body* eb = st.body(plainBody(e));
            const int ei = e.is_object() ? e.value("topo", -1) : -1;
            if (!eb || ei < 0 || ei >= eb->topology()->edges.Extent() || e.value("kind", std::string()) != "edge")
                continue;
            BRepAdaptor_Curve cu(TopoDS::Edge(eb->topology()->edges(ei + 1)));
            if (cu.GetType() != GeomAbs_Line)
                continue;
            HoleRefs::Ref& r = h.refs[k];
            r.has = true;
            r.p = cu.Line().Location();
            r.d = cu.Line().Direction();
            const Json& dj = get(v, "_dist" + std::to_string(k + 1));
            if (dj.is_string())
                r.distance = lengthOf(QString::fromStdString(dj.get<std::string>()));
            if (r.distance) {
                lines.emplace_back(r.p, r.d);
                dists.push_back(*r.distance);
            }
        }
        h.place = h.at;
        gp_Pnt placed;
        if (!lines.empty() && cc::doc::holeReferencePlace(h.at, h.origin, h.normal, lines, dists, placed))
            h.place = placed;
    } catch (const Standard_Failure&) {
        h.ok = false;
    }
    return h;
}

void FeatureCommand::measureHoleRef(int k, bool fromPick)
{
    const HoleRefs h = holeRefs();
    Field* f = field("_dist" + std::to_string(k + 1));
    if (!f || !f->value || !h.ok || !h.refs[k].has)
        return;
    // Where the hole is now: as picked, held only by the other reference (if it has a distance).
    gp_Pnt now = h.at;
    const HoleRefs::Ref& other = h.refs[1 - k];
    if (!fromPick && other.has && other.distance) {
        gp_Pnt placed;
        if (cc::doc::holeReferencePlace(h.at, h.origin, h.normal, {{other.p, other.d}}, {*other.distance}, placed))
            now = placed;
    }
    const gp_Vec n(h.normal);
    gp_Vec dv(h.refs[k].d);
    dv -= n * dv.Dot(n);
    if (dv.Magnitude() < 1e-9)
        return;
    dv.Normalize();
    const double dist = std::abs(gp_Vec(h.refs[k].p, now).Dot(n.Crossed(dv)));
    // Shown at the design's precision; sent exact unless it's edited.
    const QString shown = draggedText(dist, 0.01, "mm");
    f->value->setProperty("exact", QString::number(dist, 'g', 15) + QStringLiteral(" mm"));
    f->value->setProperty("exactShown", shown);
    f->value->setText(shown);
    if (QLineEdit* box = m_refBox[k])
        box->setText(shown);
}

void FeatureCommand::holeAfterPick(const Field* f)
{
    const std::string& key = f->spec->key;
    if (key == "_ref1" || key == "_ref2") {
        const int k = key == "_ref1" ? 0 : 1;
        if (f->picks.empty())
            return;
        measureHoleRef(k);
        // After the first edge the next click goes to Reference 2 (it's optional: the general rule wouldn't).
        if (k == 0)
            if (Field* r2 = field("_ref2"); r2 && r2->picks.empty() && r2->stored.is_null()) {
                m_panel->setActive(r2->select);
                setFilter(r2->spec->pick);
            }
        // Typing now sets this distance, not the depth: its box takes the keys.
        m_refArmed = k;
        m_refTyped = false;
        QTimer::singleShot(0, this, [this, k] {
            if (QLineEdit* box = m_refBox[k]; box && box->isVisible()) {
                box->setFocus();
                box->selectAll();
            }
        });
        return;
    }
    if (key == "_facepts") {
        // The hole moved (a new place): its distances measured again from there.
        const Values v = values();
        const Json& pts = get(v, "_facepts");
        const std::string now = pts.is_array() && !pts.empty() ? pts[0].dump() : std::string();
        if (now == m_holePlaceKey)
            return;
        m_holePlaceKey = now;
        const HoleRefs h = holeRefs();
        for (int k = 0; k < 2; ++k)
            if (h.refs[k].has)
                measureHoleRef(k, true);
    }
}

void FeatureCommand::addHoleRefs(cc::render::Overlay& o)
{
    const HoleRefs h = holeRefs();
    auto* view = m_viewport->view();
    for (int k = 0; k < 2; ++k) {
        QLineEdit* box = m_refBox[k];
        if (!box)
            continue;
        const HoleRefs::Ref& r = h.refs[k];
        const gp_Vec n(h.normal);
        gp_Vec dv(r.d);
        if (h.ok && r.has)
            dv -= n * dv.Dot(n);
        if (!h.ok || !r.has || dv.Magnitude() < 1e-9) {
            box->hide();
            continue;
        }
        dv.Normalize();
        // The edge's line in the face's plane; its foot square from the hole.
        const gp_Pnt p = r.p.Translated(-n * gp_Vec(h.origin, r.p).Dot(n));
        const gp_Pnt foot = p.Translated(dv * gp_Vec(p, h.place).Dot(dv));
        QVector3D F = qv(foot.XYZ()), C = qv(h.place.XYZ()), D = qv(dv.XYZ());
        toPlaced(&F, &D);
        toPlaced(&C, nullptr);
        QPointF fpx, cpx, dpx;
        if (!view->toPixels(F, fpx) || !view->toPixels(C, cpx) || !view->toPixels(F + D, dpx)) {
            box->hide();
            continue;
        }
        const double pxPerMm = std::hypot(dpx.x() - fpx.x(), dpx.y() - fpx.y());
        const QColor line = sketchstyle::dimLine(), head = sketchstyle::dimArrow();
        o.lines.push_back({F, C, line, 1.2f});
        if (pxPerMm > 1e-6) {
            const float L = float(14 / pxPerMm);   // (14 px of the edge's line either side of the foot)
            o.lines.push_back({F - D * L, F + D * L, line, 1.2f});
            const QVector3D along = C - F;
            const float len = along.length();
            if (len > 1e-6) {
                const QVector3D u = along / len;
                QVector3D w = QVector3D::crossProduct(u, m_viewport->camera().forward());
                if (w.lengthSquared() > 1e-10) {
                    w.normalize();
                    const float H = float(std::min(8.0, len * pxPerMm / 3) / pxPerMm), W = H * 0.35f;
                    o.triangles.push_back({F, F + u * H + w * W, F + u * H - w * W, head});
                    o.triangles.push_back({C, C - u * H + w * W, C - u * H - w * W, head});
                }
            }
        }
        // Its value box 10 px past the edge, on the side away from the hole.
        if (!box->hasFocus())
            if (const Field* f = field("_dist" + std::to_string(k + 1)); f && f->value && box->text() != f->value->text())
                box->setText(f->value->text());
        QPointF away = fpx - cpx;
        const double al = std::hypot(away.x(), away.y());
        away = al > 1e-6 ? away / al : QPointF(0, -1);
        const double w = box->width(), hh = box->sizeHint().height();
        const double reach = 10 + std::abs(away.x()) * w / 2 + std::abs(away.y()) * hh / 2;
        QPointF centre = fpx + away * reach;
        QRectF at(centre - QPointF(w / 2, hh / 2), QSizeF(w, hh));
        at.moveLeft(std::clamp(at.left(), 4.0, std::max(4.0, m_viewport->view()->width() - w - 4)));
        at.moveTop(std::clamp(at.top(), 4.0, std::max(4.0, m_viewport->view()->height() - hh - 4)));
        box->move(m_viewport->activeRect().topLeft() + at.topLeft().toPoint());
        box->setProperty("foot", fpx);
        if (!box->isVisible()) {
            box->show();
            box->raise();
        }
    }
}

// ---- Hole: personal presets ------------------------------------------------------------------------------------------

namespace {
const char* const kPresetKey = "hole/presets";
constexpr int kMaxPresets = 64;
constexpr int kMaxPresetName = 96;     // bytes
constexpr int kMaxPresetExpr = 512;    // bytes
// What a preset holds: the hole's kind and sizes, never where it is.
const char* const kPresetFields[] = {"type", "tap", "size", "fit", "diameter", "extent", "depth", "tip",
                                     "cbore_diameter", "cbore_depth", "csink_diameter", "csink_angle", "modeled"};
Json loadPresets()
{
    const Json j = Json::parse(QSettings().value(kPresetKey).toString().toStdString(), nullptr, false);
    Json out = Json::array();
    if (j.is_array())
        for (const Json& p : j)
            if (p.is_object() && p.contains("name") && p["name"].is_string() && p.contains("form") && p["form"].is_object())
                out.push_back(p);
    return out;
}
void storePresets(const Json& presets)
{
    QSettings().setValue(kPresetKey, QString::fromStdString(presets.dump()));
}
} // namespace

void FeatureCommand::setupPresets()
{
    m_panel->beginSection(tr("Personal Presets"), QStringLiteral("hole/presets_open"));
    m_panel->addNote(tr("Saved in your profile for all projects."));
    m_preset = m_panel->addChoice(tr("Preset"), {tr("Select a preset")});
    m_preset->setObjectName("command:preset");
    m_preset->setFixedWidth(160);
    m_presetSave = m_panel->makeButton(tr("Save"));
    m_presetSave->setObjectName("command:preset_save");
    m_presetSave->setToolTip(tr("The preset as the form is now"));
    m_presetNew = m_panel->makeButton(tr("Save New"));
    m_presetNew->setObjectName("command:preset_new");
    m_presetNew->setToolTip(tr("A new preset of the form as it is"));
    m_presetRename = m_panel->makeButton(tr("Rename"));
    m_presetRename->setObjectName("command:preset_rename");
    m_presetDelete = m_panel->makeButton(tr("Delete"));
    m_presetDelete->setObjectName("command:preset_delete");
    m_panel->addWidgets({m_presetSave, m_presetNew, m_presetRename, m_presetDelete});
    m_panel->beginGroup(QString());   // (the hole's own fields: out of the section)
    m_panel->makeMainGroup();
    connect(m_preset, &QComboBox::activated, this, [this](int i) {
        const Json all = loadPresets();
        if (i >= 1 && size_t(i - 1) < all.size()) {
            applyPreset(all[size_t(i - 1)]["form"]);
            m_host.status(tr("Preset %1: the form filled (the design is unchanged)").arg(QString::fromStdString(all[size_t(i - 1)]["name"].get<std::string>())));
        }
        updatePresets();
    });
    connect(m_presetSave, &QPushButton::clicked, this, [this] { savePreset(false); });
    connect(m_presetNew, &QPushButton::clicked, this, [this] { savePreset(true); });
    connect(m_presetRename, &QPushButton::clicked, this, [this] { renamePreset(); });
    connect(m_presetDelete, &QPushButton::clicked, this, [this] { deletePreset(); });
}

Json FeatureCommand::presetForm() const
{
    Json form = Json::object();
    for (const char* key : kPresetFields)
        for (const Field& f : m_fields) {
            if (f.spec->key != key)
                continue;
            if (f.choice)
                form[key] = f.spec->choices[size_t(std::max(0, f.choice->currentIndex()))].second;
            else if (f.check)
                form[key] = f.check->isChecked();
            else if (f.value)
                form[key] = withUnit(f.value->text().trimmed(), f.spec->unit).toStdString();
        }
    return form;
}

void FeatureCommand::applyPreset(const Json& form)
{
    m_presetFilling = true;
    for (Field& f : m_fields) {
        if (!form.contains(f.spec->key))
            continue;
        const Json& x = form[f.spec->key];
        if (f.choice && x.is_string()) {
            for (int i = 0; i < int(f.spec->choices.size()); ++i)
                if (f.spec->choices[size_t(i)].second == x.get<std::string>())
                    f.choice->setCurrentIndex(i);
        } else if (f.check && x.is_boolean()) {
            f.check->setChecked(x.get<bool>());
        } else if (f.value && x.is_string()) {
            f.value->setText(QString::fromStdString(x.get<std::string>()));
        }
    }
    m_presetFilling = false;
    refresh();
    schedulePreview();
}

void FeatureCommand::updatePresets()
{
    if (!m_preset || m_presetFilling)
        return;
    const Json all = loadPresets();
    const int sel = m_preset->currentIndex();
    const bool chosen = sel >= 1 && size_t(sel - 1) < all.size();
    const bool modified = chosen && all[size_t(sel - 1)]["form"] != presetForm();
    QStringList items{tr("Select a preset")};
    for (size_t i = 0; i < all.size(); ++i) {
        const QString name = QString::fromStdString(all[i]["name"].get<std::string>());
        items << ((chosen && int(i) + 1 == sel && modified) ? QStringLiteral("* ") + name : name);
    }
    QStringList now;
    for (int i = 0; i < m_preset->count(); ++i)
        now << m_preset->itemText(i);
    if (now != items) {
        const QSignalBlocker block(m_preset);
        if (now.size() != items.size()) {
            m_preset->clear();
            m_preset->addItems(items);
            m_preset->setCurrentIndex(chosen ? sel : 0);
        } else {
            for (int i = 0; i < int(items.size()); ++i)
                m_preset->setItemText(i, items[i]);
        }
    }
    m_presetSave->setEnabled(chosen && modified);
    m_presetRename->setEnabled(chosen);
    m_presetDelete->setEnabled(chosen);
    m_presetNew->setEnabled(int(all.size()) < kMaxPresets);
}

namespace {
// Why a preset's name won't do (empty: it will).
QString presetNameProblem(const QString& name, const Json& all, int except)
{
    if (name.trimmed().isEmpty())
        return QObject::tr("A preset needs a name");
    if (name.toUtf8().size() > kMaxPresetName)
        return QObject::tr("A preset's name is %1 bytes at most").arg(kMaxPresetName);
    for (size_t i = 0; i < all.size(); ++i)
        if (int(i) != except && QString::fromStdString(all[i]["name"].get<std::string>()).compare(name.trimmed(), Qt::CaseInsensitive) == 0)
            return QObject::tr("There's a preset called %1 already").arg(name.trimmed());
    return {};
}
} // namespace

void FeatureCommand::savePreset(bool asNew)
{
    Json all = loadPresets();
    const Json form = presetForm();
    for (const auto& [k, x] : form.items())
        if (x.is_string() && x.get<std::string>().size() > size_t(kMaxPresetExpr)) {
            m_host.status(tr("%1 is too long for a preset (%2 bytes at most)").arg(QString::fromStdString(k)).arg(kMaxPresetExpr));
            return;
        }
    const int sel = m_preset->currentIndex();
    if (!asNew) {
        if (sel < 1 || size_t(sel - 1) >= all.size())
            return;
        all[size_t(sel - 1)]["form"] = form;
        storePresets(all);
        m_host.status(tr("Preset %1 saved").arg(QString::fromStdString(all[size_t(sel - 1)]["name"].get<std::string>())));
        updatePresets();
        return;
    }
    if (int(all.size()) >= kMaxPresets) {
        m_host.status(tr("%1 presets at most: delete one first").arg(kMaxPresets));
        return;
    }
    QString name;
    if (!m_host.askText || !m_host.askText(tr("Save Preset"), tr("Preset name"), name))
        return;
    if (const QString why = presetNameProblem(name, all, -1); !why.isEmpty()) {
        m_host.status(why);
        return;
    }
    all.push_back({{"name", name.trimmed().toStdString()}, {"form", form}});
    storePresets(all);
    updatePresets();   // (one more item)
    {
        const QSignalBlocker block(m_preset);
        m_preset->setCurrentIndex(int(all.size()));
    }
    updatePresets();
    m_host.status(tr("Preset %1 saved in your profile").arg(name.trimmed()));
}

void FeatureCommand::renamePreset()
{
    Json all = loadPresets();
    const int sel = m_preset->currentIndex();
    if (sel < 1 || size_t(sel - 1) >= all.size())
        return;
    QString name = QString::fromStdString(all[size_t(sel - 1)]["name"].get<std::string>());
    if (!m_host.askText || !m_host.askText(tr("Rename Preset"), tr("Preset name"), name))
        return;
    if (const QString why = presetNameProblem(name, all, sel - 1); !why.isEmpty()) {
        m_host.status(why);
        return;
    }
    all[size_t(sel - 1)]["name"] = name.trimmed().toStdString();
    storePresets(all);
    updatePresets();
    m_host.status(tr("Preset renamed %1").arg(name.trimmed()));
}

void FeatureCommand::deletePreset()
{
    Json all = loadPresets();
    const int sel = m_preset->currentIndex();
    if (sel < 1 || size_t(sel - 1) >= all.size())
        return;
    if (!m_host.confirm || !m_host.confirm(tr("Delete Preset"), tr("Delete this personal preset? Existing holes are unchanged.")))
        return;
    const QString name = QString::fromStdString(all[size_t(sel - 1)]["name"].get<std::string>());
    all.erase(all.begin() + (sel - 1));
    storePresets(all);
    {
        const QSignalBlocker block(m_preset);
        m_preset->setCurrentIndex(0);
    }
    updatePresets();
    m_host.status(tr("Preset %1 deleted").arg(name));
}

// ---- Fillet: Variable Radius -----------------------------------------------------------------------------------------

bool FeatureCommand::variableFillet() const
{
    return m_spec.type == "fillet" && get(values(), "kind") == "variable";
}

std::optional<double> FeatureCommand::midAt(int i) const
{
    if (i < 0 || size_t(i) >= m_mids.size())
        return std::nullopt;
    bool ok = false;
    const double t = m_mids[size_t(i)].at->text().trimmed().toDouble(&ok);
    if (!ok || !(t > 0) || !(t < 1))
        return std::nullopt;
    return t;
}

void FeatureCommand::updateMidRows()
{
    const bool shown = variableFillet();
    for (size_t i = 0; i < m_mids.size(); ++i)
        m_panel->showRow(m_mids[i].row, shown && int(i) < m_midCount);
    if (m_addMid) {
        m_panel->setRowVisible(m_addMid, shown);
        m_addMid->setEnabled(m_midCount < int(m_mids.size()));
    }
}

void FeatureCommand::addMidRadius()
{
    if (m_midCount >= int(m_mids.size()))
        return;
    // SolidCraft's: the first at the middle, the next halfway from the furthest to the end (0.99 at most).
    double at = 0.5;
    if (m_midCount > 0) {
        double most = 0;
        for (int i = 0; i < m_midCount; ++i)
            most = std::max(most, midAt(i).value_or(0));
        at = std::min(0.99, (most + 1) / 2);
    }
    const Field* r = field("radius");
    const MidRow& row = m_mids[size_t(m_midCount++)];
    {
        const QSignalBlocker b1(row.at), b2(row.radius);
        row.at->setText(draggedText(at, 0.01, ""));
        row.radius->setText(r && r->value ? r->value->text() : QStringLiteral("2 mm"));
    }
    refresh();
    schedulePreview();
}

void FeatureCommand::removeMidRadius(int i)
{
    if (i < 0 || i >= m_midCount)
        return;
    for (int j = i; j + 1 < m_midCount; ++j) {
        const QSignalBlocker b1(m_mids[size_t(j)].at), b2(m_mids[size_t(j)].radius);
        m_mids[size_t(j)].at->setText(m_mids[size_t(j + 1)].at->text());
        m_mids[size_t(j)].radius->setText(m_mids[size_t(j + 1)].radius->text());
    }
    --m_midCount;
    {
        const QSignalBlocker b1(m_mids[size_t(m_midCount)].at), b2(m_mids[size_t(m_midCount)].radius);
        m_mids[size_t(m_midCount)].at->clear();
        m_mids[size_t(m_midCount)].radius->clear();
    }
    refresh();
    schedulePreview();
}

namespace {
// The first picked edge of a fillet (its "edges" value: picks, or what the feature had), in `st`.
bool firstEdge(const cc::doc::ModelState& st, const Json& edges, TopoDS_Edge& edge, std::shared_ptr<const cc::doc::Topology>& topo, int& index)
{
    const Json first = edges.is_array() ? (edges.empty() ? Json() : edges[0]) : edges;
    const Json e = asTopo(st, first);
    if (!e.is_object() || e.value("kind", std::string()) != "edge")
        return false;
    const cc::doc::Body* b = st.body(plainBody(e));
    index = e.value("topo", -1);
    if (!b || index < 0 || index >= b->topology()->edges.Extent())
        return false;
    topo = b->topology();
    edge = TopoDS::Edge(topo->edges(index + 1));
    return true;
}
} // namespace

bool FeatureCommand::filletFrameAt(double t, QVector3D& base, QVector3D& dir) const
{
    const auto base0 = baseState();
    if (!base0)
        return false;
    TopoDS_Edge edge;
    std::shared_ptr<const cc::doc::Topology> topo;
    int ei = -1;
    if (!firstEdge(*base0, get(values(), "edges"), edge, topo, ei) || size_t(ei) >= topo->edgeFaces.size())
        return false;
    try {
        BRepAdaptor_Curve cu(edge);
        const double f0 = cu.FirstParameter(), f1 = cu.LastParameter();
        gp_Pnt p, q;
        gp_Vec tangent;
        cu.D0(f0 + (f1 - f0) * t, p);
        // (The way out of the corner a little inside the ends, where the faces' sides are clear.)
        cu.D1(f0 + (f1 - f0) * std::clamp(t, 0.02, 0.98), q, tangent);
        if (tangent.Magnitude() < 1e-12)
            return false;
        const gp_Dir T(tangent);
        const double eps = std::max(1e-4, 1e-3 * GCPnts_AbscissaPoint::Length(cu));
        gp_Vec sum(0, 0, 0);
        for (int fi : topo->edgeFaces[size_t(ei)]) {
            const TopoDS_Face f = TopoDS::Face(topo->faces(fi + 1));
            gp_Vec into = gp_Vec(faceNormalAt(f, q)).Crossed(gp_Vec(T));
            if (into.Magnitude() < 1e-12)
                continue;
            into.Normalize();
            Handle(Geom_Surface) surf = BRep_Tool::Surface(f);
            GeomAPI_ProjectPointOnSurf proj(q.Translated(into * eps), surf);
            bool on = false;
            if (proj.NbPoints() > 0) {
                double u = 0, v = 0;
                proj.LowerDistanceParameters(u, v);
                BRepClass_FaceClassifier cls(f, gp_Pnt2d(u, v), 1e-7);
                on = cls.State() == TopAbs_IN || cls.State() == TopAbs_ON;
            }
            sum += on ? into : -into;
        }
        if (sum.Magnitude() < 1e-9)
            return false;
        base = qv(p.XYZ());
        dir = qv(gp_Dir(sum).XYZ());
        return true;
    } catch (const Standard_Failure&) {
        return false;
    }
}

bool FeatureCommand::splineFillet() const
{
    return m_spec.type == "fillet" && get(values(), "kind") == "spline";
}

int FeatureCommand::handleCount() const
{
    return splineFillet() ? 3 : variableFillet() ? m_midCount : 0;
}

std::optional<double> FeatureCommand::handleAt(int i) const
{
    if (!splineFillet())
        return midAt(i);
    if (i < 0 || i > 2)
        return std::nullopt;
    // Each control's Greville place (the average of its knots: 0 0 0 0 .5 1 1 1 1), from the far end when swapped.
    constexpr double g[3] = {1.0 / 6, 0.5, 5.0 / 6};
    return get(values(), "swap_ends") == true ? 1 - g[i] : g[i];
}

QLineEdit* FeatureCommand::handleRadius(int i) const
{
    if (splineFillet()) {
        const std::string key = "_c" + std::to_string(i + 1);
        for (const Field& f : m_fields)
            if (f.spec->key == key)
                return f.value;
        return nullptr;
    }
    return i >= 0 && size_t(i) < m_mids.size() ? m_mids[size_t(i)].radius : nullptr;
}

std::optional<double> FeatureCommand::splineRadiusAt(double t) const
{
    std::vector<double> c;
    auto text = [&](const std::string& key) -> QString {
        for (const Field& f : m_fields)
            if (f.spec->key == key && f.value)
                return f.value->text();
        return {};
    };
    for (const char* k : {"radius", "_c1", "_c2", "_c3", "radius2"}) {
        const auto r = lengthOf(text(k));
        if (!r)
            return std::nullopt;
        c.push_back(*r);
    }
    return cc::doc::filletSplineRadius(c, get(values(), "swap_ends") == true ? 1 - t : t);
}

void FeatureCommand::seedSplineControls()
{
    // A new spline: its controls on the straight line from Radius to End Radius (the radius changing evenly), to drag from.
    m_splineSeeded = true;
    const Field* r0 = field("radius");
    const Field* r1 = field("radius2");
    const auto a = r0 && r0->value ? lengthOf(r0->value->text()) : std::nullopt;
    const auto b = r1 && r1->value ? lengthOf(r1->value->text()) : std::nullopt;
    if (!a || !b)
        return;
    constexpr double g[3] = {1.0 / 6, 0.5, 5.0 / 6};
    for (int i = 0; i < 3; ++i)
        if (QLineEdit* e = handleRadius(i)) {
            const QSignalBlocker block(e);
            e->setText(draggedText(*a + (*b - *a) * g[i], 0.001, "mm"));
        }
}

void FeatureCommand::addFilletMids(cc::render::Overlay& o)
{
    m_midHandles.assign(std::max<size_t>(m_mids.size(), 3), MidHandle{});
    if (!taperedFillet())
        return;
    auto* view = m_viewport->view();
    const bool spline = splineFillet();
    if (spline) {
        // The radius along the edge (49 samples), drawn out of the corner; the dashed control polygon through the handles.
        std::vector<QVector3D> curve;
        for (int k = 0; k <= 48; ++k) {
            const double t = k / 48.0;
            QVector3D b, d;
            const auto r = splineRadiusAt(t);
            if (!r || !filletFrameAt(t, b, d))
                continue;
            toPlaced(&b, &d);
            curve.push_back(b + d * float(*r));
        }
        for (size_t k = 1; k < curve.size(); ++k)
            o.lines.push_back({curve[k - 1], curve[k], theme::pal().manipulator, 1.5f});
        std::vector<QVector3D> poly;
        auto ctrl = [&](double t, std::optional<double> r) {
            QVector3D b, d;
            if (r && filletFrameAt(t, b, d)) {
                toPlaced(&b, &d);
                poly.push_back(b + d * float(*r));
            }
        };
        const bool swap = get(values(), "swap_ends") == true;
        const Field* r0 = field("radius");
        const Field* r1 = field("radius2");
        ctrl(swap ? 1.0 : 0.0, r0 && r0->value ? lengthOf(r0->value->text()) : std::nullopt);
        for (int i = 0; i < 3; ++i)
            if (const auto at = handleAt(i); at && handleRadius(i))
                ctrl(*at, lengthOf(handleRadius(i)->text()));
        ctrl(swap ? 0.0 : 1.0, r1 && r1->value ? lengthOf(r1->value->text()) : std::nullopt);
        for (size_t k = 1; k < poly.size(); ++k)
            o.lines.push_back({poly[k - 1], poly[k], theme::withAlpha(theme::pal().manipulator, 150 / 255.0), 1.f, true});
    }
    for (int i = 0; i < handleCount(); ++i) {
        const auto at = handleAt(i);
        const auto r = handleRadius(i) ? lengthOf(handleRadius(i)->text()) : std::nullopt;
        QVector3D b, d;
        if (!at || !r || !filletFrameAt(*at, b, d))
            continue;
        toPlaced(&b, &d);
        const QVector3D tip = b + d * float(*r);
        const bool hot = m_midDrag == i;
        const QColor col = hot ? theme::pal().hot : theme::pal().manipulator;
        MidHandle& h = m_midHandles[size_t(i)];
        h.shown = view->toPixels(b, h.slide) &&
                  dragarrow::draw(*view, &o, tip, d, col, h.arrowFrom, h.arrowTo, 0.8f);
        if (!h.shown)
            continue;
        o.lines.push_back({b, tip, theme::withAlpha(col, 150 / 255.0), 1.2f, true});
        // Its place on the edge: a dot that slides along it (a spline's control: where it stands, fixed).
        o.points.push_back({b, theme::pal().appBar, spline ? 7.f : hot && m_midDragSlide ? 12.f : 10.f, true, true, col});
    }
}

int FeatureCommand::midHandleAt(QPointF p, bool* slide) const
{
    const bool spline = splineFillet();   // (its controls don't slide)
    for (size_t i = 0; i < m_midHandles.size() && !spline; ++i)
        if (m_midHandles[i].shown && std::hypot(p.x() - m_midHandles[i].slide.x(), p.y() - m_midHandles[i].slide.y()) <= 8) {
            *slide = true;
            return int(i);
        }
    for (size_t i = 0; i < m_midHandles.size(); ++i) {
        const MidHandle& h = m_midHandles[i];
        if (!h.shown)
            continue;
        if (dragarrow::hit(p, h.arrowFrom, h.arrowTo, 0.8f)) {
            *slide = false;
            return int(i);
        }
    }
    return -1;
}

double FeatureCommand::midLineParam(QPointF logical, int i) const
{
    QVector3D base, dir;
    const auto at = handleAt(i);
    if (!at || !filletFrameAt(*at, base, dir))
        return 0;
    toPlaced(&base, &dir);
    QVector3D o, r;
    m_viewport->camera().rayAt(logical * m_viewport->view()->devicePixelRatio(), o, r);
    r.normalize();
    const QVector3D w0 = base - o;
    const double b = QVector3D::dotProduct(dir, r), d = QVector3D::dotProduct(dir, w0), e = QVector3D::dotProduct(r, w0);
    const double den = 1 - b * b;
    if (std::abs(den) < 1e-6)
        return handleRadius(i) ? lengthOf(handleRadius(i)->text()).value_or(0) : 0;
    return (b * e - d) / den;
}

double FeatureCommand::edgeParamAt(QPointF logical) const
{
    // The first edge sampled on screen; the fraction of its parameter nearest the mouse.
    const auto base0 = baseState();
    TopoDS_Edge edge;
    std::shared_ptr<const cc::doc::Topology> topo;
    int ei = -1;
    if (!base0 || !firstEdge(*base0, get(values(), "edges"), edge, topo, ei))
        return 0.5;
    try {
        BRepAdaptor_Curve cu(edge);
        const double f0 = cu.FirstParameter(), f1 = cu.LastParameter();
        constexpr int n = 96;
        std::vector<QPointF> px;
        for (int k = 0; k <= n; ++k) {
            QVector3D q = qv(cu.Value(f0 + (f1 - f0) * k / n).XYZ());
            toPlaced(&q, nullptr);
            QPointF s;
            if (!m_viewport->view()->toPixels(q, s))
                return 0.5;
            px.push_back(s);
        }
        double best = 1e300, frac = 0.5;
        for (int k = 0; k < n; ++k) {
            const QPointF a = px[size_t(k)], ab = px[size_t(k + 1)] - a;
            const double len2 = ab.x() * ab.x() + ab.y() * ab.y();
            const double s = std::clamp(len2 > 0 ? ((logical.x() - a.x()) * ab.x() + (logical.y() - a.y()) * ab.y()) / len2 : 0.0, 0.0, 1.0);
            const QPointF q = a + ab * s;
            const double dd = std::hypot(q.x() - logical.x(), q.y() - logical.y());
            if (dd < best) {
                best = dd;
                frac = (k + s) / n;
            }
        }
        return frac;
    } catch (const Standard_Failure&) {
        return 0.5;
    }
}

} // namespace cc::ui
