// A face's outer wire (cc::kernel::outerWire, which every feature takes now) against OCCT's BRepTools::OuterWire, which keeps
// the face's first wire unless a later one's box in the face's parameters holds it: a hole first, the outer wire's box not
// holding it, and OCCT hands back the hole.

#include "cc/doc/Document.h"
#include "cc/doc/Regen.h"
#include "cc/kernel/Bounds.h"

#include <BRepAlgoAPI_Cut.hxx>
#include <BRepBndLib.hxx>
#include <BRepBuilderAPI_MakeEdge.hxx>
#include <BRepBuilderAPI_MakeWire.hxx>
#include <BRepBuilderAPI_Transform.hxx>
#include <BRepLib.hxx>
#include <BRepPrimAPI_MakeBox.hxx>
#include <BRepPrimAPI_MakeCylinder.hxx>
#include <BRepTools.hxx>
#include <BRep_Builder.hxx>
#include <Bnd_Box.hxx>
#include <Geom2d_Line.hxx>
#include <Geom_CylindricalSurface.hxx>
#include <TopExp_Explorer.hxx>
#include <TopLoc_Location.hxx>
#include <TopoDS.hxx>
#include <gp_Ax2.hxx>
#include <gp_Ax3.hxx>
#include <gp_Trsf.hxx>

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

namespace {

constexpr double kPi = 3.14159265358979323846;

double extent(const TopoDS_Shape& s)
{
    Bnd_Box b;
    BRepBndLib::Add(s, b);
    return b.IsVoid() ? 0 : std::sqrt(b.SquareExtent());
}

// A wire on a surface through (u, v) corners, each side a line in the parameters.
TopoDS_Wire uvWire(const Handle(Geom_Surface)& s, const std::vector<gp_Pnt2d>& corners)
{
    BRepBuilderAPI_MakeWire w;
    for (size_t i = 0; i < corners.size(); ++i) {
        const gp_Pnt2d a = corners[i], b = corners[(i + 1) % corners.size()];
        Handle(Geom2d_Line) l = new Geom2d_Line(a, gp_Dir2d(gp_Vec2d(a, b)));
        TopoDS_Edge e = BRepBuilderAPI_MakeEdge(l, s, 0, a.Distance(b)).Edge();
        BRepLib::BuildCurves3d(e, 1e-7);
        w.Add(e);
    }
    return w.Wire();
}

} // namespace

TEST_CASE("a face's outer wire is the one round the others, where OCCT's OuterWire hands back a hole")
{
    // A quarter of a tube's wall (u 0 .. pi/2, v 0 .. 20) with a window in it, the window's parameters a turn on (u + 2 pi:
    // the same place, as a boolean on a periodic surface can leave them) and the window the face's first wire.
    Handle(Geom_CylindricalSurface) cyl = new Geom_CylindricalSurface(gp_Ax3(gp_Pnt(0, 0, 0), gp_Dir(0, 0, 1)), 10);
    const double t = 2 * kPi;
    const TopoDS_Wire outer = uvWire(cyl, {{0, 0}, {kPi / 2, 0}, {kPi / 2, 20}, {0, 20}});
    const TopoDS_Wire hole = uvWire(cyl, {{t + 0.5, 8}, {t + 0.5, 12}, {t + 0.9, 12}, {t + 0.9, 8}});
    BRep_Builder b;
    TopoDS_Face face;
    b.MakeFace(face, cyl, 1e-7);
    b.Add(face, hole);
    b.Add(face, outer);

    const TopoDS_Wire occ = BRepTools::OuterWire(face);
    const TopoDS_Wire ours = cc::kernel::outerWire(face);
    CHECK(occ.IsSame(hole));   // (OCCT's answer: the window, its box outside the outer wire's in the parameters)
    CHECK(ours.IsSame(outer));
    CHECK(extent(ours) > 2 * extent(occ));
    // Reversed, or moved: the same.
    CHECK(cc::kernel::outerWire(TopoDS::Face(face.Reversed())).IsSame(outer));
    gp_Trsf m;
    m.SetMirror(gp_Ax2(gp_Pnt(0, 0, 0), gp_Dir(1, 0, 0)));
    const TopoDS_Face moved = TopoDS::Face(face.Moved(TopLoc_Location(m)));
    CHECK(std::abs(extent(cc::kernel::outerWire(moved)) - extent(outer)) < 1e-6);
    // (tests/parts/window_face.brep is this face: CC_WRITE_WINDOW_FACE=<path> writes it; test_outer_wire_paths.py untrims it.)
    if (const char* out = std::getenv("CC_WRITE_WINDOW_FACE"))
        BRepTools::Write(face, out);
#ifdef CC_SOURCE_DIR
    // The fixture, read back as an import reads it: OCCT still says the window.
    TopoDS_Shape read;
    BRep_Builder rb;
    REQUIRE(BRepTools::Read(read, CC_SOURCE_DIR "/tests/parts/window_face.brep", rb));
    TopExp_Explorer rf(read, TopAbs_FACE);
    REQUIRE(rf.More());
    const TopoDS_Face fixture = TopoDS::Face(rf.Current());
    CHECK(extent(BRepTools::OuterWire(fixture)) < 0.5 * extent(cc::kernel::outerWire(fixture)));
#endif
}

TEST_CASE("a plate's holed faces: the outer wire as OCCT says, moved, mirrored or reversed")
{
    const TopoDS_Shape plate = BRepAlgoAPI_Cut(BRepPrimAPI_MakeBox(gp_Pnt(-20, -10, 0), 40, 20, 2).Shape(),
                                               BRepPrimAPI_MakeCylinder(gp_Ax2(gp_Pnt(5, 0, -1), gp_Dir(0, 0, 1)), 3, 4).Shape())
                                   .Shape();
    std::vector<gp_Trsf> moves(4);
    moves[1].SetMirror(gp_Ax2(gp_Pnt(0, 0, 0), gp_Dir(1, 0, 0)));
    moves[2].SetRotation(gp_Ax1(gp_Pnt(0, 0, 0), gp_Dir(1, 0, 0)), kPi / 2);
    moves[3].SetMirror(gp_Pnt(1, 2, 3));
    int holed = 0;
    for (TopExp_Explorer fx(plate, TopAbs_FACE); fx.More(); fx.Next()) {
        int wires = 0;
        for (TopExp_Explorer wx(fx.Current(), TopAbs_WIRE); wx.More(); wx.Next())
            ++wires;
        if (wires < 2)
            continue;
        ++holed;
        for (const gp_Trsf& tr : moves)
            for (int how = 0; how < 2; ++how)
                for (int rev = 0; rev < 2; ++rev) {
                    const TopoDS_Shape s = how == 0 ? fx.Current().Moved(TopLoc_Location(tr))
                                                    : BRepBuilderAPI_Transform(fx.Current(), tr, true).Shape();
                    const TopoDS_Face f = TopoDS::Face(rev ? s.Reversed() : s);
                    const TopoDS_Wire w = cc::kernel::outerWire(f);
                    CHECK(w.IsSame(BRepTools::OuterWire(f)));
                    CHECK(std::abs(extent(w) - extent(f)) < 1e-6);
                }
    }
    CHECK(holed == 2);
}

TEST_CASE("explore: where OCCT's OuterWire hands back a hole in a design", "[.explore]")
{
    // CC_OUTER_WIRE_FILE=<a .ccd> cc_tests "[.explore]": every holed face of its bodies, OCCT's answer against ours.
    const char* path = std::getenv("CC_OUTER_WIRE_FILE");
    if (!path)
        return;
    auto doc = cc::doc::Document::open(path);
    const auto r = doc->result();
    REQUIRE(r);
    int faces = 0, wrong = 0;
    for (const auto& body : r->finalState->bodies)
        for (TopExp_Explorer fx(body->shape, TopAbs_FACE); fx.More(); fx.Next()) {
            const TopoDS_Face f = TopoDS::Face(fx.Current());
            int wires = 0;
            for (TopExp_Explorer wx(f, TopAbs_WIRE); wx.More(); wx.Next())
                ++wires;
            if (wires < 2)
                continue;
            ++faces;
            if (!BRepTools::OuterWire(f).IsSame(cc::kernel::outerWire(f))) {
                ++wrong;
                std::printf("%s: a %s face of %d wires\n", body->name.c_str(), f.Orientation() == TopAbs_REVERSED ? "reversed" : "forward",
                            wires);
            }
        }
    std::printf("%d faces with holes, %d where OCCT's outer wire is a hole\n", faces, wrong);
}
