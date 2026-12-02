#include "cc/ui/MainWindow.h"
#include "cc/ui/DocumentUnits.h"
#include "cc/ui/Browser.h"
#include "cc/ui/Canvas.h"
#include "cc/ui/FeatureDialog.h"
#include "cc/ui/JointJog.h"
#include "cc/ui/KeyBindings.h"
#include "cc/ui/MarkingMenu.h"
#include "cc/ui/SketchEditor.h"
#include "cc/ui/ViewTools.h"
#include "cc/ui/Theme.h"
#include "cc/render/Viewport.h"
#include "cc/doc/Measure.h"
#include "cc/doc/Project.h"
#include <QAction>
#include <QApplication>
#include <QKeyEvent>
#include <QListWidget>
#include <QMenu>
#include <QPointer>
#include <QRegularExpression>
#include <QSettings>
#include <QThreadPool>
#include <QTimer>
#include <algorithm>
#include <cstring>
#include <tuple>

namespace cc::ui {
using Tool = SketchEditor::Tool;

void MainWindow::updateQuickMeasure()
{
    updateJog();
    if (!m_quickMeasure)
        return;
    const unsigned long long gen = ++m_quickGen;   // invalidate old answers even when a tool opens or selection is cleared
    const auto r = m_last;
    if (m_sketch && !m_feature && !m_tool) {
        m_quickMeasure->setText(m_sketch->quickMeasure());   // (its picks: sketch points and curves, in the sketch's plane)
        return;
    }
    if (m_feature || m_tool || m_sketch || m_pickingSketchPlane || !r || !r->finalState) {
        m_quickMeasure->setText({});
        return;
    }
    // What's selected, as Measure takes it: model picks, then construction / sketch picks.
    auto* view = m_viewport->view();
    const auto parts = view->selectedParts();
    if (view->partPickPending() || std::any_of(parts.begin(), parts.end(), [](const auto& p) { return p.bodies.size() > 1; }) ||
        m_viewport->scene().selection.size() + view->referenceSelection().size() > 2) {
        m_quickMeasure->setText({});
        return;   // selecting a part's many bodies is not a request to measure between them (even a two-body part)
    }
    std::vector<cc::doc::Json> items;
    for (const auto& s : m_viewport->scene().selection) {
        const int oi = m_viewport->scene().indexOf(s.object);
        if (oi < 0)
            continue;
        const auto& object = m_viewport->scene().objects()[size_t(oi)];
        std::string body, path;
        cc::doc::splitObjectId(s.object, body, path);
        cc::doc::Json item{{"body", body}};
        if (!path.empty()) {
            cc::doc::Json m = cc::doc::Json::array();
            for (int row = 0; row < 3; ++row)
                for (int col = 0; col < 4; ++col)
                    m.push_back(object.transform(row, col));
            item["transform"] = std::move(m);
        }
        const auto& mesh = object.mesh;
        if (s.kind == cc::render::PickKind::Face && mesh && size_t(s.index) < mesh->faces.size()) {
            item["kind"] = "face";
            item["topo"] = mesh->faces[size_t(s.index)].topoIndex;
        } else if (s.kind == cc::render::PickKind::Edge && mesh && size_t(s.index) < mesh->edges.size()) {
            item["kind"] = "edge";
            item["topo"] = mesh->edges[size_t(s.index)].topoIndex;
        } else if (s.kind == cc::render::PickKind::Vertex) {
            item["kind"] = "vertex";
            item["topo"] = s.index;
        }
        items.push_back(std::move(item));
    }
    for (const std::string& ref : view->referenceSelection())
        if (ref.rfind("profile:", 0) != 0)
            items.push_back({{"reference", ref}});
    if (items.empty() || items.size() > 2) {
        m_quickMeasure->setText({});
        return;
    }
    // Exact measures, including free-form face distances, may take seconds. Never do them on the window's thread.
    // Coalesce rapid clicks instead of queuing one expensive kernel calculation for every intermediate selection.
    m_quickMeasure->setText(tr("Measuring…"));
    if (m_quickBusy)
        return;
    m_quickBusy = true;
    QPointer<MainWindow> self(this);
    const QString unit = units::length(*r->definition);
    QThreadPool::globalInstance()->start([self, r, items, gen, unit] {
        QString text;
        try {
            text = quickMeasureText(*r->finalState, items, unit);
        } catch (...) {
        }
        QMetaObject::invokeMethod(qApp, [self, gen, text] {
            if (!self)
                return;
            self->m_quickBusy = false;
            if (self->m_quickGen == gen)
                self->m_quickMeasure->setText(text);
            else
                self->updateQuickMeasure();
        }, Qt::QueuedConnection);
    });
}

QString MainWindow::quickMeasureText(const cc::doc::ModelState& st, const std::vector<cc::doc::Json>& items, const QString& unit)
{
    auto mm = [&](double v) { return units::format(v, unit); };
    auto num = [](const cc::doc::Json& j, const char* k) { return j.contains(k) && j[k].is_number() ? j[k].get<double>() : 0.0; };
    QStringList parts;
    {
        if (items.size() == 1) {
            const cc::doc::Json m = cc::doc::measureItem(st, items[0]);
            const std::string type = m.value("type", "");
            if (m.contains("volume"))
                parts << tr("Volume %1").arg(units::format(num(m, "volume"), unit, 3));
            if (m.contains("area"))
                parts << tr("Area %1").arg(units::format(num(m, "area"), unit, 2));
            if (m.contains("length"))
                parts << tr("Length %1").arg(mm(num(m, "length")));
            if (m.contains("diameter"))
                parts << tr("\u00d8 %1").arg(mm(num(m, "diameter")));
            else if (m.contains("radius"))
                parts << tr("Radius %1").arg(mm(num(m, "radius")));
            if (type == "point" && m.contains("position") && m["position"].is_array() && m["position"].size() == 3)
                parts << tr("X %1  Y %2  Z %3").arg(m["position"][0].get<double>(), 0, 'f', 3).arg(m["position"][1].get<double>(), 0, 'f', 3)
                             .arg(m["position"][2].get<double>(), 0, 'f', 3);
        } else {
            const cc::doc::Json a = cc::doc::measureItem(st, items[0]), b = cc::doc::measureItem(st, items[1]);
            const cc::doc::Json m = cc::doc::measureBetween(st, items[0], items[1]);
            const std::string ta = a.value("type", ""), tb = b.value("type", "");
            const bool planes = ta == "plane" && tb == "plane";
            const bool parallel = m.contains("angle") && std::abs(num(m, "angle")) < 1e-6;
            if (planes && parallel && a.contains("normal") && a.contains("centroid") && b.contains("centroid")) {
                // Parallel planes: the distance between them (not between the faces' nearest points).
                const auto& n = a["normal"];
                const auto& pa = a["centroid"];
                const auto& pb = b["centroid"];
                double d = 0;
                for (int k = 0; k < 3; ++k)
                    d += (pb[size_t(k)].get<double>() - pa[size_t(k)].get<double>()) * n[size_t(k)].get<double>();
                parts << tr("Distance %1 (between the planes)").arg(mm(std::abs(d)));
            } else if (ta == "point" && tb == "point") {
                parts << tr("Distance %1").arg(mm(num(m, "distance")));
                parts << tr("\u0394X %1  \u0394Y %2  \u0394Z %3").arg(num(m, "dx"), 0, 'f', 3).arg(num(m, "dy"), 0, 'f', 3).arg(num(m, "dz"), 0, 'f', 3);
            } else {
                parts << tr("Minimum distance %1").arg(mm(num(m, "distance")));
                if (m.contains("center_distance"))
                    parts << tr("Center distance %1").arg(mm(num(m, "center_distance")));
            }
            if (m.contains("angle"))
                parts << tr("Angle %1\u00b0").arg(num(m, "angle"), 0, 'f', 2);
        }
    }
    return parts.join(QStringLiteral("   \u00b7   "));
}

} // namespace cc::ui
