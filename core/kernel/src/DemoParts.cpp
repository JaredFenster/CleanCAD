#include "cc/kernel/DemoParts.h"

#include <BRepAdaptor_Curve.hxx>
#include <BRepAlgoAPI_Cut.hxx>
#include <BRepAlgoAPI_Fuse.hxx>
#include <BRepFilletAPI_MakeFillet.hxx>
#include <BRepPrimAPI_MakeBox.hxx>
#include <BRepPrimAPI_MakeCylinder.hxx>
#include <BRep_Tool.hxx>
#include <Standard_Failure.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS.hxx>
#include <gp.hxx>
#include <gp_Ax2.hxx>
#include <gp_Circ.hxx>
#include <gp_Lin.hxx>

#include <cmath>
#include <stdexcept>
#include <string>

namespace cc::kernel {

namespace {

template <typename Pred>
TopoDS_Shape filletEdges(const TopoDS_Shape& shape, double radius, Pred pred)
{
    BRepFilletAPI_MakeFillet fillet(shape);
    int count = 0;
    for (TopExp_Explorer ex(shape, TopAbs_EDGE); ex.More(); ex.Next()) {
        const TopoDS_Edge& e = TopoDS::Edge(ex.Current());
        if (pred(BRepAdaptor_Curve(e))) {
            fillet.Add(radius, e);
            ++count;
        }
    }
    if (count == 0)
        return shape;
    fillet.Build();
    if (!fillet.IsDone())
        throw std::runtime_error("demo bracket: fillet failed");
    return fillet.Shape();
}

TopoDS_Shape cut(const TopoDS_Shape& a, const TopoDS_Shape& b)
{
    BRepAlgoAPI_Cut op(a, b);
    if (!op.IsDone())
        throw std::runtime_error("demo bracket: cut failed");
    return op.Shape();
}

} // namespace

namespace {

struct BracketParams {
    double w = 80, h = 50, t = 10;       // plate
    double cornerR = 6;
    double bossR = 14, bossH = 20, blendR = 3, rimR = 1.5;
    double boreR = 7;
    double holeR = 3.5;
    int holesX = 2, holesY = 2;
};

TopoDS_Shape makeBracket(const BracketParams& p)
{
    TopoDS_Shape body = BRepPrimAPI_MakeBox(gp_Pnt(-p.w / 2, -p.h / 2, 0), p.w, p.h, p.t).Shape();
    body = filletEdges(body, p.cornerR, [](const BRepAdaptor_Curve& c) {
        return c.GetType() == GeomAbs_Line && c.Line().Direction().IsParallel(gp::DZ(), 1e-6);
    });

    TopoDS_Shape boss = BRepPrimAPI_MakeCylinder(gp_Ax2(gp_Pnt(0, 0, p.t), gp::DZ()), p.bossR, p.bossH).Shape();
    BRepAlgoAPI_Fuse fuse(body, boss);
    if (!fuse.IsDone())
        throw std::runtime_error("demo bracket: fuse failed");
    body = fuse.Shape();
    const double bossR = p.bossR, t = p.t, top = p.t + p.bossH;
    body = filletEdges(body, p.blendR, [&](const BRepAdaptor_Curve& c) {
        if (c.GetType() != GeomAbs_Circle)
            return false;
        const gp_Circ circ = c.Circle();
        return std::abs(circ.Radius() - bossR) < 1e-6 && std::abs(circ.Location().Z() - t) < 1e-6;
    });
    body = filletEdges(body, p.rimR, [&](const BRepAdaptor_Curve& c) {
        if (c.GetType() != GeomAbs_Circle)
            return false;
        const gp_Circ circ = c.Circle();
        return std::abs(circ.Radius() - bossR) < 1e-6 && std::abs(circ.Location().Z() - top) < 1e-6;
    });

    body = cut(body, BRepPrimAPI_MakeCylinder(gp_Ax2(gp_Pnt(0, 0, -1), gp::DZ()), p.boreR, top + 2).Shape());
    const double mx = p.w / 2 - p.holeR - 6, my = p.h / 2 - p.holeR - 6;
    for (int i = 0; i < p.holesX; ++i) {
        for (int j = 0; j < p.holesY; ++j) {
            const double x = p.holesX == 1 ? 0 : -mx + 2 * mx * i / (p.holesX - 1);
            const double y = p.holesY == 1 ? 0 : -my + 2 * my * j / (p.holesY - 1);
            if (std::hypot(x, y) < p.bossR + p.blendR + p.holeR + 1)
                continue;   // under the boss
            body = cut(body, BRepPrimAPI_MakeCylinder(gp_Ax2(gp_Pnt(x, y, -1), gp::DZ()), p.holeR, p.t + 2).Shape());
        }
    }
    return body;
}

} // namespace

TopoDS_Shape makeDemoBracket()
{
    return makeBracket(BracketParams{});
}

TopoDS_Shape makeDemoBracketVariant(int v)
{
    BracketParams p;
    p.w = 60 + (v * 7) % 50;
    p.h = 40 + (v * 11) % 30;
    p.t = 6 + (v % 5) * 2;
    p.cornerR = 3 + (v % 4) * 1.5;
    p.bossR = 9 + (v % 6);
    p.bossH = 12 + (v * 3) % 20;
    p.blendR = 1.5 + (v % 3);
    p.rimR = 0.8 + (v % 4) * 0.4;
    p.boreR = p.bossR * (0.35 + 0.1 * (v % 3));
    p.holeR = 2 + (v % 3) * 0.75;
    p.holesX = 2 + v % 3;
    p.holesY = 2 + (v / 3) % 2;
    return makeBracket(p);
}

} // namespace cc::kernel
