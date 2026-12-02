// Persistent naming and the guard process.

#include "cc/doc/Document.h"
#include "cc/doc/Naming.h"
#include "cc/kernel/Ops.h"

#include <BRepGProp.hxx>
#include <BRepPrimAPI_MakeBox.hxx>
#include <GProp_GProps.hxx>
#include <TopExp.hxx>
#include <TopTools_IndexedMapOfShape.hxx>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <filesystem>

using namespace cc::doc;
using Catch::Approx;

namespace {

Json rectSketch(const std::string& w, const std::string& h)
{
    // A centred w x h rectangle (Phase 1 inline-coordinate form) and a hole.
    auto L = [](const char* id, Json a, Json b) { return Json{{"id", id}, {"type", "line"}, {"p0", a}, {"p1", b}}; };
    const std::string x0 = "-(" + w + ")/2", x1 = "(" + w + ")/2", y0 = "-(" + h + ")/2", y1 = "(" + h + ")/2";
    Json curves = Json::array({L("c1", {x0, y0}, {x1, y0}), L("c2", {x1, y0}, {x1, y1}), L("c3", {x1, y1}, {x0, y1}),
                               L("c4", {x0, y1}, {x0, y0})});
    Json circle = Json::object();
    circle["id"] = "c5";
    circle["type"] = "circle";
    circle["center"] = Json::array({"0 mm", "0 mm"});
    circle["radius"] = "4 mm";
    curves.push_back(circle);
    return {{"plane", "XY"}, {"curves", curves}};
}

const Body& onlyBody(const RegenResultPtr& r)
{
    REQUIRE(r->finalState->bodies.size() == 1);
    return *r->finalState->bodies[0];
}

int edgeAt(const Body& b, double x, double y)
{
    const auto t = b.topology();
    const Json topo = describeTopology(b);
    for (const Json& e : topo["edges"])
        if (e["type"] == "line" && std::abs(e["c"][0].get<double>() - x) < 1e-6 &&
            std::abs(e["c"][1].get<double>() - y) < 1e-6)
            return e["topo"].get<int>();
    return -1;
}

} // namespace

TEST_CASE("guard: a kernel crash is contained and the next op works", "[guard]")
{
    if (cc::kernel::guardExecutable().empty())
        SKIP("no cleancad-guard built");
    cc::kernel::setGuardEnabled(true);
    const TopoDS_Shape box = BRepPrimAPI_MakeBox(10, 10, 10).Shape();
    cc::kernel::OpRequest crash{"crash", {}, {box}};
    const auto before = cc::kernel::guardStats();
    REQUIRE_THROWS_AS(cc::kernel::runGuarded(crash), cc::kernel::KernelError);
    CHECK(cc::kernel::guardStats().crashed == before.crashed + 1);
    // In this process "crash" is refused (it must never run here).
    REQUIRE_THROWS_AS(cc::kernel::runOp(crash), cc::kernel::KernelError);

    TopTools_IndexedMapOfShape edges;
    TopExp::MapShapes(box, TopAbs_EDGE, edges);
    cc::kernel::OpRequest fillet{"fillet", {{"edges", Json::array({{{"index", 0}, {"r", 2.0}}})}}, {box}};
    const auto r = cc::kernel::runGuarded(fillet);
    CHECK(!r.shape.IsNull());
    // The history crossed the process boundary: the filleted edge generated a face.
    CHECK(r.history->Generated(edges(1)).Extent() == 1);
    CHECK(cc::kernel::guardStats().started >= before.started + 1);
}

TEST_CASE("guard and in-process runs give the same names", "[guard][naming]")
{
    for (bool guarded : {false, true}) {
        if (guarded && cc::kernel::guardExecutable().empty())
            continue;
        cc::kernel::setGuardEnabled(guarded);
        Document doc;
        doc.apply("feature.add", {{"type", "sketch"}, {"name", "s"}, {"data", rectSketch("40 mm", "24 mm")}});
        doc.apply("feature.add", {{"type", "extrude"}, {"name", "e"},
                                  {"data", {{"profiles", {{"sketch", "s"}}}, {"distance", "5 mm"}}}});
        const Body& b = onlyBody(doc.result());
        const int corner = edgeAt(b, 20, 12);
        REQUIRE(corner >= 0);
        doc.apply("feature.add", {{"type", "fillet"}, {"name", "f"},
                                  {"data", {{"edges", Json::array({{{"body", b.id}, {"edge", corner}}})},
                                            {"radius", "2 mm"}}}});
        const auto r = doc.result();
        CHECK(r->errorCount() == 0);
        const auto t = onlyBody(r).topology();
        int filletFaces = 0, unnamed = 0;
        for (const auto& names : t->faceNames) {
            filletFaces += names.front().find(":fillet(") != std::string::npos;
            unnamed += names.front().find(":face") != std::string::npos;
        }
        CHECK(filletFaces == 1);
        CHECK(unnamed == 0);   // every face kept or got a real name
    }
    cc::kernel::setGuardEnabled(true);
}

TEST_CASE("references are bound by the op and journaled in their stored form", "[naming]")
{
    namespace fs = std::filesystem;
    const fs::path journal = fs::temp_directory_path() / "cleancad_naming_test.journal";
    fs::remove(journal);
    double volume = 0;
    {
        Document doc;
        doc.startJournal(journal);
        doc.apply("param.add", {{"name", "w"}, {"expression", "40 mm"}});
        doc.apply("feature.add", {{"type", "sketch"}, {"name", "s"}, {"data", rectSketch("w", "24 mm")}});
        doc.apply("feature.add", {{"type", "extrude"}, {"name", "e"},
                                  {"data", {{"profiles", {{"sketch", "s"}}}, {"distance", "5 mm"}}}});
        const Body& b = onlyBody(doc.result());
        const int corner = edgeAt(b, 20, -12);
        REQUIRE(corner >= 0);
        doc.apply("feature.add", {{"type", "fillet"}, {"name", "f"},
                                  {"data", {{"edges", Json::array({{{"body", b.id}, {"kind", "edge"}, {"topo", corner}}})},
                                            {"radius", "3 mm"}}}});
        // The stored data has a persistent reference, not the index.
        const Json data = doc.definition()->feature("f")->data;
        REQUIRE(data["edges"][0].contains("edge"));
        CHECK(data["edges"][0]["edge"].is_object());
        CHECK(data["edges"][0]["edge"]["faces"].size() == 2);
        doc.apply("param.set", {{"name", "w"}, {"expression", "70 mm"}});
        const auto r = doc.result();
        CHECK(r->errorCount() == 0);
        CHECK(r->records.back().refs[0]["how"] == "name");
        for (const auto& bb : r->finalState->bodies) {
            GProp_GProps p;
            BRepGProp::VolumeProperties(bb->shape, p);
            volume += p.Mass();
        }
        // Not closed: the journal stays, as after a crash.
    }
    auto rec = Document::recover(journal);
    const auto r = rec->result();
    CHECK(r->errorCount() == 0);
    double v = 0;
    for (const auto& bb : r->finalState->bodies) {
        GProp_GProps p;
        BRepGProp::VolumeProperties(bb->shape, p);
        v += p.Mass();
    }
    CHECK(v == Approx(volume));
    rec->close();
}

TEST_CASE("preview builds without committing", "[naming]")
{
    Document doc;
    doc.apply("feature.add", {{"type", "sketch"}, {"name", "s"}, {"data", rectSketch("40 mm", "24 mm")}});
    doc.apply("feature.add", {{"type", "extrude"}, {"name", "e"},
                              {"data", {{"profiles", {{"sketch", "s"}}}, {"distance", "5 mm"}}}});
    const uint64_t gen = doc.generation();
    const size_t undo = doc.canUndo();
    const Body& b = onlyBody(doc.result());
    const auto r = doc.preview("feature.add", {{"type", "fillet"},
                                               {"data", {{"edges", Json::array({{{"body", b.id}, {"edge", edgeAt(b, 20, 12)}}})},
                                                         {"radius", "2 mm"}}}});
    REQUIRE(r);
    CHECK(r->records.size() == 3);
    CHECK(r->records.back().status == FeatureRecord::Status::Ok);
    CHECK(doc.generation() == gen);
    CHECK(doc.definition()->features.size() == 2);
    CHECK(size_t(doc.canUndo()) == undo);
}
