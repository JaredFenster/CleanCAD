#include "cc/doc/Document.h"
#include "cc/doc/Assembly.h"
#include "cc/doc/Regen.h"

#include <BRepGProp.hxx>
#include <BRepClass3d_SolidClassifier.hxx>
#include <GProp_GProps.hxx>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/reporters/catch_reporter_event_listener.hpp>
#include <catch2/reporters/catch_reporter_registrars.hpp>

#include <chrono>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <thread>

using namespace cc::doc;
using Catch::Approx;
namespace fs = std::filesystem;

namespace {

// A document's rebuild still going when it's destroyed goes on, detached, to its next feature: waited for after each test
// case, as the app waits at exit (app/main.cpp), else the process ended under it (heap corruption, a crash after the test
// had passed: ctest runs each case on its own).
class DrainRegenerators : public Catch::EventListenerBase {
public:
    using Catch::EventListenerBase::EventListenerBase;
    void testCaseEnded(const Catch::TestCaseStats&) override { Regenerator::drainDetached(20000); }
};
CATCH_REGISTER_LISTENER(DrainRegenerators)

double volume(const RegenResultPtr& r)
{
    double v = 0;
    for (const auto& b : r->finalState->bodies) {
        GProp_GProps p;
        BRepGProp::VolumeProperties(b->shape, p);
        v += p.Mass();
    }
    return v;
}

Json line(std::string x0, std::string y0, std::string x1, std::string y1, std::string id)
{
    return {{"id", id}, {"type", "line"}, {"p0", {x0, y0}}, {"p1", {x1, y1}}};
}

Json circle(std::string id, std::string cx, std::string cy, std::string r)
{
    Json c = Json::object();
    c["id"] = id;
    c["type"] = "circle";
    c["center"] = Json::array({cx, cy});
    c["radius"] = r;
    return c;
}

Json sketchOp(Json curves, std::string plane = "XY")
{
    Json data = Json::object();
    data["plane"] = plane;
    data["curves"] = std::move(curves);
    Json args = Json::object();
    args["type"] = "sketch";
    args["data"] = std::move(data);
    return args;
}

// Extrude op args; `extra` is merged into the data.
Json extrudeOp(std::string sketch, Json extra)
{
    Json profiles = Json::object();
    profiles["sketch"] = sketch;
    Json data = Json::object();
    data["profiles"] = std::move(profiles);
    for (auto it = extra.begin(); it != extra.end(); ++it)
        data[it.key()] = it.value();
    Json args = Json::object();
    args["type"] = "extrude";
    args["data"] = std::move(data);
    return args;
}

// A plate w x h x t with a hole of diameter hd, all parametric.
void buildPlate(Document& doc)
{
    doc.apply("param.add", {{"name", "w"}, {"expression", "40 mm"}});
    doc.apply("param.add", {{"name", "h"}, {"expression", "24 mm"}});
    doc.apply("param.add", {{"name", "t"}, {"expression", "5 mm"}});
    doc.apply("param.add", {{"name", "hd"}, {"expression", "8 mm"}});
    Json curves = Json::array({
        line("-w/2", "-h/2", "w/2", "-h/2", "c1"),
        line("w/2", "-h/2", "w/2", "h/2", "c2"),
        line("w/2", "h/2", "-w/2", "h/2", "c3"),
        line("-w/2", "h/2", "-w/2", "-h/2", "c4"),
        circle("c5", "0", "0", "hd/2"),
    });
    doc.apply("feature.add", sketchOp(curves));
    doc.apply("feature.add", extrudeOp("Sketch1", {{"distance", "t"}}));
}

constexpr double kPi = 3.14159265358979323846;
double plateVolume(double w, double h, double t, double hd) { return (w * h - kPi * hd * hd / 4) * t; }

} // namespace

TEST_CASE("inspection snapshots share completed geometry and refuse document writes")
{
    Document source("Shared");
    buildPlate(source);
    const auto built = source.result(true);
    const auto before = source.undoDepth();
    auto snapshot = source.snapshot();
    REQUIRE(snapshot->readOnly());
    REQUIRE(snapshot->result(true) == built);
    REQUIRE(snapshot->definition() == built->definition);
    REQUIRE(snapshot->snapshotInfo()["pending_rebuild"] == false);
    REQUIRE(snapshot->buildStats()["features_built"] == 0);
    REQUIRE(source.undoDepth() == before);
    REQUIRE_FALSE(snapshot->canUndo());
    REQUIRE_THROWS_AS(snapshot->apply("param.set", {{"name", "w"}, {"expression", "100 mm"}}), OpError);
    REQUIRE_THROWS_AS(snapshot->preview("param.set", {{"name", "w"}, {"expression", "100 mm"}}), OpError);
    REQUIRE_THROWS_AS(snapshot->beginTransaction("edit"), OpError);
    REQUIRE_THROWS_AS(snapshot->holdRegen(), OpError);
    REQUIRE_THROWS_AS(snapshot->undo(), OpError);
    REQUIRE_THROWS_AS(snapshot->redo(), OpError);
    REQUIRE_THROWS_AS(snapshot->save(fs::temp_directory_path() / "readonly.ccd"), OpError);
    REQUIRE_THROWS_AS(snapshot->setMainOwned(), OpError);
    REQUIRE_THROWS_AS(snapshot->setViewMarker(""), OpError);
    REQUIRE_THROWS_AS(snapshot->capturePosition(), OpError);
    REQUIRE_THROWS_AS(snapshot->revertPosition(), OpError);
    REQUIRE_THROWS_AS(snapshot->setTessellate(true), OpError);
    REQUIRE_THROWS_AS(snapshot->fork(), OpError);
    REQUIRE(source.undoDepth() == before);
    source.apply("param.set", {{"name", "w"}, {"expression", "60 mm"}});
    REQUIRE(volume(source.result(true)) > volume(snapshot->result(true)));
    REQUIRE(volume(snapshot->result(true)) == Approx(plateVolume(40, 24, 5, 8)));
    REQUIRE(source.snapshot()->generation() > snapshot->generation());
}

TEST_CASE("inspection during a held rebuild returns a stable completed model without flushing the batch")
{
    auto source = std::make_unique<Document>("Shared");
    buildPlate(*source);
    const auto built = source->result(true);
    source->holdRegen();
    source->apply("param.set", {{"name", "w"}, {"expression", "80 mm"}});
    auto snapshot = source->snapshot();
    REQUIRE(snapshot->result(true) == built);
    REQUIRE(snapshot->snapshotInfo()["pending_rebuild"] == true);
    REQUIRE(snapshot->snapshotInfo()["source_generation"] == source->generation());
    REQUIRE(source->result(false) == built);
    source->releaseRegen();
    REQUIRE(volume(source->result(true)) > volume(snapshot->result(true)));
    source.reset();
    REQUIRE(volume(snapshot->result(true)) == Approx(plateVolume(40, 24, 5, 8)));
    REQUIRE(snapshot->snapshot()->result(true) == built);
}

TEST_CASE("editing through a view marker reconstructs only the part history needed for references")
{
    const fs::path file = fs::temp_directory_path() / "cleancad_prefix_marker.ccd";
    {
        Document source;
        buildPlate(source);
        for (int i = 0; i < 10; ++i)
            source.apply("feature.add", {{"type", "primitive"}, {"data", {{"kind", "box"}, {"length", "1 mm"},
                {"width", "1 mm"}, {"height", "1 mm"}, {"center", {100 + i * 3, 0}}}}});
        source.save(file);
    }
    auto doc = Document::open(file);
    REQUIRE(doc->result()->built == 0);
    const std::string sketch = doc->definition()->feature("Sketch1")->id;
    doc->setViewMarker(sketch);
    doc->result();
    const double before = doc->buildStats()["features_built"].get<double>();
    doc->apply("feature.edit", {{"feature", "Extrude1"}, {"data", {{"profiles", {{"sketch", sketch}, {"select", "all"}}}}}});
    doc->result();
    CHECK(doc->buildStats()["features_built"].get<double>() == before);
    CHECK(doc->definition()->rollback == -1);
    doc->setViewMarker("");
    const auto result = doc->result();
    REQUIRE(result->errorCount() == 0);
    CHECK(volume(result) == Approx(40 * 24 * 5 + 10).epsilon(1e-6));
    fs::remove(file);
}

TEST_CASE("a parametric plate regenerates when a parameter changes")
{
    Document doc("plate");
    buildPlate(doc);
    auto r = doc.result();
    REQUIRE(r->errorCount() == 0);
    REQUIRE(r->finalState->bodies.size() == 1);
    CHECK(volume(r) == Approx(plateVolume(40, 24, 5, 8)).epsilon(1e-6));
    CHECK(r->meshes.empty());   // (no window shows it: not meshed as it's built)
    CHECK(r->meshFor(r->finalState->bodies[0]->id) != nullptr);   // (made when asked)

    // The extrude's distance became a model parameter d1 = "t".
    const auto def = doc.definition();
    REQUIRE(def->params.find("d1"));
    CHECK(def->params.find("d1")->expression == "t");
    CHECK(def->features[1]->data["distance"] == "d1");

    doc.apply("param.set", {{"name", "w"}, {"expression", "60 mm"}});
    r = doc.result();
    CHECK(volume(r) == Approx(plateVolume(60, 24, 5, 8)).epsilon(1e-6));

    // Editing only the extrude reuses the sketch from the cache.
    doc.apply("feature.edit", {{"feature", "Extrude1"}, {"data", {{"distance", "t * 2"}}}});
    r = doc.result();
    CHECK(volume(r) == Approx(plateVolume(60, 24, 10, 8)).epsilon(1e-6));
    CHECK(r->records[0].cached);
    CHECK_FALSE(r->records[1].cached);
    CHECK(doc.definition()->params.find("d1")->expression == "t * 2");   // same parameter, new expression
}

TEST_CASE("undo, redo and transactions")
{
    Document doc;
    buildPlate(doc);
    const double v0 = volume(doc.result());
    doc.apply("param.set", {{"name", "t"}, {"expression", "10 mm"}});
    CHECK(volume(doc.result()) == Approx(2 * v0));
    REQUIRE(doc.undo());
    CHECK(volume(doc.result()) == Approx(v0));
    REQUIRE(doc.redo());
    CHECK(volume(doc.result()) == Approx(2 * v0));

    const size_t before = doc.definition()->params.all().size();
    doc.beginTransaction("two params");
    doc.apply("param.add", {{"name", "a"}, {"expression", "1 mm"}});
    doc.apply("param.add", {{"name", "b"}, {"expression", "a * 2"}});
    doc.commitTransaction();
    CHECK(doc.definition()->params.all().size() == before + 2);
    REQUIRE(doc.undo());   // one step undoes both
    CHECK(doc.definition()->params.all().size() == before);

    doc.beginTransaction("aborted");
    doc.apply("param.add", {{"name", "c"}, {"expression", "1 mm"}});
    doc.abortTransaction();
    CHECK_FALSE(doc.definition()->params.contains("c"));
}

TEST_CASE("bad ops are refused and change nothing")
{
    Document doc;
    buildPlate(doc);
    const auto def = doc.definition();
    CHECK_THROWS_AS(doc.apply("param.set", {{"name", "w"}, {"expression", "h +"}}), OpError);
    CHECK_THROWS_AS(doc.apply("param.remove", {{"name", "t"}}), OpError);        // used by d1
    CHECK_THROWS_AS(doc.apply("param.remove", {{"name", "d1"}}), OpError);       // owned by Extrude1
    CHECK_THROWS_AS(doc.apply("feature.add", {{"type", "nope"}}), OpError);
    CHECK_THROWS_AS(doc.apply("feature.add", extrudeOp("Sketch1", {{"distance", "zz"}})), OpError);   // unknown parameter
    CHECK_THROWS_AS(doc.apply("feature.move", {{"feature", "Sketch1"}, {"after", "Extrude1"}}), OpError);
    CHECK(doc.definition() == def);
}

TEST_CASE("feature errors don't stop the timeline")
{
    Document doc;
    buildPlate(doc);
    // A cut whose sketch region is outside the plate: a warning, not an error.
    doc.apply("feature.add", sketchOp(Json::array({circle("c1", "100", "0", "3")})));
    doc.apply("feature.add", extrudeOp("Sketch2", {{"op", "cut"}, {"extent", "all"}}));
    auto r = doc.result();
    CHECK(r->records[3].status == FeatureRecord::Status::Warning);

    // Collapse the plate's sketch (zero-length lines): the sketch warns (they're left out, it
    // still edits); the extrude takes what is still closed (the hole's circle) and the timeline
    // goes on.
    doc.apply("param.set", {{"name", "w"}, {"expression", "0 mm"}});
    r = doc.result();
    CHECK(r->records[0].status == FeatureRecord::Status::Warning);
    CHECK(r->records[1].status != FeatureRecord::Status::Error);
    doc.undo();
    CHECK(doc.result()->errorCount() == 0);
}

TEST_CASE("cut through a plate, rollback and suppress")
{
    Document doc;
    buildPlate(doc);
    const double v0 = volume(doc.result());
    doc.apply("feature.add", sketchOp(Json::array({circle("c1", "12", "0", "2")})));
    doc.apply("feature.add", extrudeOp("Sketch2", {{"op", "cut"}, {"extent", "all"}, {"direction", "symmetric"}}));
    const double cut = kPi * 4 * 5;
    CHECK(volume(doc.result()) == Approx(v0 - cut).epsilon(1e-6));

    doc.apply("timeline.rollback", {{"to", "Extrude1"}});
    CHECK(volume(doc.result()) == Approx(v0).epsilon(1e-6));
    CHECK(doc.result()->records[3].status == FeatureRecord::Status::RolledBack);
    doc.apply("timeline.rollback", {{"to", nullptr}});

    doc.apply("feature.suppress", {{"feature", "Extrude2"}});
    CHECK(volume(doc.result()) == Approx(v0).epsilon(1e-6));
    doc.apply("feature.suppress", {{"feature", "Extrude2"}, {"suppressed", false}});
    CHECK(volume(doc.result()) == Approx(v0 - cut).epsilon(1e-6));
}

TEST_CASE("crossing curves make separate regions")
{
    Document doc;
    // Two overlapping circles: two crescents and a lens, all at depth 0 (one group of curves).
    doc.apply("feature.add", sketchOp(Json::array({circle("c1", "0", "0", "10"), circle("c2", "10", "0", "10")})));
    Json all = extrudeOp("Sketch1", {{"distance", "1"}});
    all["data"]["profiles"]["select"] = "all";
    doc.apply("feature.add", all);
    auto r = doc.result();
    REQUIRE(r->errorCount() == 0);
    const auto& sk = r->finalState->sketches.begin()->second;
    CHECK(sk->profiles.size() == 3);
    // All three regions fused: the union of two circles.
    const double lens = 2 * 100 * std::acos(0.5) - 5 * std::sqrt(400 - 100);
    CHECK(volume(r) == Approx(2 * kPi * 100 - lens).epsilon(1e-4));

    // Just the lens, picked by a point inside it.
    Json edit = Json::object();
    edit["feature"] = "Extrude1";
    edit["data"]["profiles"]["sketch"] = "Sketch1";
    edit["data"]["profiles"]["at"] = Json::array({Json::array({"5", "0"})});
    doc.apply("feature.edit", edit);
    CHECK(volume(doc.result()) == Approx(lens).epsilon(1e-4));
}

TEST_CASE("save and open round-trip")
{
    const fs::path path = fs::temp_directory_path() / "cleancad_test_roundtrip.ccd";
    Document doc("round trip");
    buildPlate(doc);
    const double v0 = volume(doc.result());
    doc.save(path);
    CHECK_FALSE(doc.modified());

    auto back = Document::open(path);
    CHECK(back->definition()->name == "round trip");
    CHECK(volume(back->result()) == Approx(v0));
    CHECK(back->definition()->toJson() == doc.definition()->toJson());
    fs::remove(path);
}

TEST_CASE("journal recovers everything after a crash")
{
    const fs::path journal = fs::temp_directory_path() / "cleancad_test.journal";
    Json expected;
    double v = 0;
    {
        Document doc("crashy");
        doc.startJournal(journal);
        buildPlate(doc);
        doc.apply("param.set", {{"name", "w"}, {"expression", "50 mm"}});
        doc.apply("param.set", {{"name", "h"}, {"expression", "30 mm"}});
        doc.undo();   // h back to 24
        doc.beginTransaction("tx");
        doc.apply("param.add", {{"name", "extra"}, {"expression", "1 mm"}});
        // No commit, no close(): the process "dies" here.
        expected = doc.definition()->toJson();
        v = volume(doc.result());
    }
    auto rec = Document::recover(journal);
    CHECK(rec->definition()->toJson() == expected);
    CHECK(volume(rec->result()) == Approx(v));
    CHECK(rec->canUndo());   // the undo history came back too
    fs::remove(journal);
}

TEST_CASE("checkpoint restore is journaled without its session history")
{
    const fs::path journal = fs::temp_directory_path() / "cleancad_checkpoint_restore.journal";
    Json expected;
    double expectedVolume = 0;
    {
        Document doc("review");
        buildPlate(doc);
        const auto checkpoint = doc.checkpoint("Original plate");
        expectedVolume = volume(doc.result());
        doc.startJournal(journal);
        doc.apply("param.set", {{"name", "w"}, {"expression", "70 mm"}});
        doc.restoreCheckpoint(checkpoint);
        expected = doc.definition()->toJson();
    }
    auto recovered = Document::recover(journal);
    CHECK(recovered->definition()->toJson() == expected);
    CHECK(volume(recovered->result()) == Approx(expectedVolume));
    CHECK(recovered->checkpoints().empty());
    CHECK(recovered->undo());
    CHECK(volume(recovered->result()) > expectedVolume);
    fs::remove(journal);
}

TEST_CASE("a failed recovery operation preserves the journal instead of returning an incomplete document")
{
    const fs::path journal = fs::temp_directory_path() / "cleancad_failed_recovery.journal";
    {
        Document doc("failed replay");
        doc.startJournal(journal);
    }
    {
        std::ofstream append(journal, std::ios::app);
        append << "{\"op\":\"unsupported.operation\",\"args\":{},\"seq\":1}\n";
    }
    const auto size = fs::file_size(journal);
    CHECK_THROWS_AS(Document::recover(journal), OpError);
    CHECK(fs::exists(journal));
    CHECK(fs::file_size(journal) == size);
    fs::remove(journal);
}

TEST_CASE("a design saved and left alone comes back from its journal unmodified; closed, its journal goes")
{
    // The app killed with saved designs open (a REPL's app ended with it) left their journals, the header only: they came
    // back as unsaved work, modified, and so kept coming back every start. Closed with "discard": nothing comes back.
    const fs::path journal = fs::temp_directory_path() / "cleancad_saved.journal";
    const fs::path file = fs::temp_directory_path() / "cleancad_saved.ccd";
    {
        Document doc("saved");
        doc.startJournal(journal);
        buildPlate(doc);
        doc.save(file);   // (the journal restarts: the file is its base)
    }                     // (killed with it open)
    {
        auto rec = Document::recover(journal);
        REQUIRE(rec);
        CHECK_FALSE(rec->modified());
        CHECK(rec->path() == file);
    }
    {   // Changed after the save: that's unsaved work.
        auto doc = Document::open(file);
        doc->startJournal(journal);
        doc->apply("param.set", {{"name", "w"}, {"expression", "50 mm"}});
    }
    CHECK(Document::recover(journal)->modified());
    {   // Kept for next start (the app closed with it unsaved): the header only, but modified.
        auto doc = Document::open(file);
        doc->startJournal(journal);
        doc->apply("param.set", {{"name", "w"}, {"expression", "55 mm"}});
        doc->result();
        doc->keepForNextStart();
        doc->close();   // (after that, a close mustn't take what was kept)
    }
    REQUIRE(fs::exists(journal));
    {
        auto rec = Document::recover(journal);
        CHECK(rec->modified());
        CHECK(rec->definition()->params.find("w")->expression == "55 mm");
    }
    {   // Closed on purpose: the journal goes, and shown again it would start afresh.
        auto doc = Document::open(file);
        doc->startJournal(journal);
        doc->apply("param.set", {{"name", "w"}, {"expression", "60 mm"}});
        doc->close();
        CHECK_FALSE(fs::exists(journal));
        CHECK(doc->journalPath().empty());
    }
    fs::remove(file);
    fs::remove(fs::path(journal.string() + ".state"));
}

TEST_CASE("an opened design's journal names its file as its base, not its whole definition")
{
    const fs::path journal = fs::temp_directory_path() / "cleancad_byfile.journal";
    const fs::path file = fs::temp_directory_path() / "cleancad_byfile.ccd";
    {
        Document doc("byfile");
        buildPlate(doc);
        doc.result();
        doc.save(file);
    }
    {
        auto doc = Document::open(file);
        doc->startJournal(journal);
        doc->apply("param.set", {{"name", "w"}, {"expression", "50 mm"}});
    }   // (killed with it open)
    std::ifstream in(journal, std::ios::binary);
    std::string header;
    std::getline(in, header);
    in.close();   // (Windows can't remove a file that's open)
    INFO(header.substr(0, 300));
    CHECK(header.size() < 2000);
    CHECK(header.find("\"definition\"") == std::string::npos);
    {
        auto rec = Document::recover(journal);
        REQUIRE(rec);
        CHECK(rec->modified());
        CHECK(rec->definition()->params.find("w")->expression == "50 mm");
        CHECK(rec->definition()->features.size() >= 2);
    }
    fs::remove(journal);
    fs::remove(file);
    fs::remove(fs::path(journal.string() + ".state"));
}

TEST_CASE("a journal restarted by a save inside a transaction replays it as one")
{
    // Update All saves the parts it brings up to date inside its transaction; the save restarts the journal (its header the
    // design as it is then). The transaction goes on in the new journal: its commit replays (it had failed: "no
    // transaction to commit"), the rest of it one undo step.
    const fs::path journal = fs::temp_directory_path() / "cleancad_tx_save.journal";
    const fs::path file = fs::temp_directory_path() / "cleancad_tx_save.ccd";
    Json expected, atSave;
    {
        Document doc("tx save");
        doc.startJournal(journal);
        buildPlate(doc);
        doc.beginTransaction("update");
        doc.apply("param.set", {{"name", "w"}, {"expression", "50 mm"}});
        doc.save(file);
        atSave = doc.definition()->toJson();
        doc.apply("param.set", {{"name", "h"}, {"expression", "30 mm"}});
        doc.commitTransaction();
        expected = doc.definition()->toJson();
    }
    auto rec = Document::recover(journal);
    CHECK(rec->definition()->toJson() == expected);
    REQUIRE(rec->canUndo());
    rec->undo();
    CHECK(rec->definition()->toJson() == atSave);
    fs::remove(journal);
    fs::remove(file);
}

TEST_CASE("a recovered journal builds nothing the state kept beside it holds")
{
    // cc/doc/StateFile.h: what was built is kept beside the journal (Document::keepStateForRecovery); a recovery after a crash
    // or a restart starts from it, and builds only what came after.
    const fs::path journal = fs::temp_directory_path() / "cleancad_kept.journal";
    const fs::path kept = fs::path(journal.string() + ".state");
    fs::remove(kept);
    double v = 0;
    {
        Document doc("kept");
        doc.startJournal(journal);
        buildPlate(doc);
        v = volume(doc.result());
        doc.keepStateForRecovery();
        for (int i = 0; i < 100 && !fs::exists(kept); ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        REQUIRE(fs::exists(kept));
        // The process "dies" here.
    }
    auto rec = Document::recover(journal);
    const auto r = rec->result();
    REQUIRE(r);
    CHECK(r->built == 0);
    CHECK(r->skippedTo == r->records.size());
    CHECK(volume(r) == Approx(v));
    // An edit after it builds what it changes, the states before it built when asked for.
    rec->apply("param.set", {{"name", "w"}, {"expression", "50 mm"}});
    const auto r2 = rec->result();
    CHECK(r2->built > 0);
    CHECK(volume(r2) > v);
    fs::remove(journal);
    fs::remove(kept);
}

TEST_CASE("a standard part's cut, its part moved: opened and recovered from the kept state, nothing built")
{
    // The cut follows its part's occurrence (followPartCut); the chain keys take that placement in, so the state kept in the
    // file and beside the journal is found again (it had been built once on every opening: "never rebuild on open").
    const fs::path journal = fs::temp_directory_path() / "cleancad_cut.journal";
    const fs::path kept = fs::path(journal.string() + ".state");
    const fs::path file = fs::temp_directory_path() / "cleancad_cut.ccd";
    fs::remove(kept);
    // Is (x, y) inside the plate's material half way through it?
    const auto solidAt = [](const RegenResultPtr& r, double x, double y) {
        for (const auto& b : r->finalState->bodies)
            if (b->owner.empty()) {
                BRepClass3d_SolidClassifier c(b->shape, gp_Pnt(x, y, 2.5), 1e-7);
                return c.State() == TopAbs_IN;
            }
        return false;
    };
    double v = 0;
    {
        Document doc("cut");
        doc.startJournal(journal);
        buildPlate(doc);   // 40 x 24 x 5, z 0 .. 5
        const Json plane = doc.apply("feature.add", {{"type", "plane"}, {"data", {{"base", "XY"}, {"offset", "5 mm"}}}});
        const Json part = doc.apply("feature.add", {{"type", "standard_part"},
                                                    {"data", {{"family", "socket_head_screw"}, {"size", "M3"}, {"length", "4 mm"},
                                                              {"op", "component"}, {"plane", plane.at("id")},
                                                              {"center", {"12 mm", "6 mm"}}, {"cut", true}}}});
        REQUIRE(part.contains("cut"));
        auto r = doc.result();
        CHECK_FALSE(solidAt(r, 12, 6));
        doc.save(file);   // (before the move: the journal replays it, from the state kept beside it)
        doc.apply("occurrence.move", {{"occurrence", part.at("occurrence")}, {"x", -24}});
        r = doc.result();
        CHECK(solidAt(r, 12, 6));
        CHECK_FALSE(solidAt(r, -12, 6));
        v = volume(r);
        doc.keepStateForRecovery();
        for (int i = 0; i < 100 && !fs::exists(kept); ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        REQUIRE(fs::exists(kept));
        // The process "dies" here.
    }
    {
        auto rec = Document::recover(journal);
        const auto r = rec->result();
        REQUIRE(r);
        CHECK(r->built == 0);
        CHECK(volume(r) == Approx(v));
        CHECK(solidAt(r, 12, 6));
        CHECK_FALSE(solidAt(r, -12, 6));
        rec->save(file);   // (saved moved)
    }
    {
        auto opened = Document::open(file);
        const auto r = opened->result();
        REQUIRE(r);
        CHECK(r->built == 0);
        CHECK(volume(r) == Approx(v));
        CHECK_FALSE(solidAt(r, -12, 6));
    }
    fs::remove(journal);
    fs::remove(kept);
    fs::remove(file);
}

TEST_CASE("a recovery replays its journal without building the design feature by feature")
{
    // Each extrude's profile choice is fixed when it's added (freezeProfiles, against the state before it); the journal has
    // it fixed, so the replay needn't build anything to fix it again. It had: every feature added, the design built up to it.
    const fs::path journal = fs::temp_directory_path() / "cleancad_replay.journal";
    const fs::path kept = fs::path(journal.string() + ".state");
    fs::remove(kept);
    {
        Document doc("replay");
        doc.startJournal(journal);
        buildPlate(doc);
        doc.apply("param.set", {{"name", "t"}, {"expression", "6 mm"}});
        doc.apply("feature.add", extrudeOp("Sketch1", {{"distance", "3 mm"}, {"op", "new"}}));
        doc.result();
        doc.keepStateForRecovery();
        for (int i = 0; i < 100 && !fs::exists(kept); ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        REQUIRE(fs::exists(kept));
    }
    const uint64_t before = cc::doc::featuresBuiltEver();
    auto rec = Document::recover(journal);
    CHECK(cc::doc::featuresBuiltEver() - before == 0);   // (the replay)
    const auto r = rec->result();
    REQUIRE(r);
    CHECK(r->built == 0);   // (the result: from the kept state)
    CHECK(r->errorCount() == 0);
    CHECK(rec->canUndo());
    rec->close();
    fs::remove(kept);
}

TEST_CASE("a design left unsaved when the app closes comes back next start as it was, nothing replayed or built")
{
    const fs::path journal = fs::temp_directory_path() / "cleancad_next_start.journal";
    const fs::path kept = fs::path(journal.string() + ".state");
    fs::remove(kept);
    Json expected;
    double v = 0;
    {
        Document doc("next start");
        doc.startJournal(journal);
        buildPlate(doc);
        for (int i = 0; i < 20; ++i)
            doc.apply("param.set", {{"name", "w"}, {"expression", std::to_string(40 + i) + " mm"}});
        v = volume(doc.result());
        expected = doc.definition()->toJson();
        doc.keepForNextStart();   // (the app's close: no background write had it yet)
    }
    REQUIRE(fs::exists(kept));
    {
        std::ifstream in(journal);
        std::string line;
        int lines = 0;
        while (std::getline(in, line))
            lines += !line.empty();
        CHECK(lines == 1);   // the header alone: the definition as it was
    }
    const uint64_t before = cc::doc::featuresBuiltEver();
    auto rec = Document::recover(journal);
    CHECK(rec->definition()->toJson() == expected);
    const auto r = rec->result();
    REQUIRE(r);
    CHECK(cc::doc::featuresBuiltEver() - before == 0);
    CHECK(volume(r) == Approx(v));
    CHECK(rec->modified());   // (still unsaved)
    // (The app removes the journal once the design's shown, which starts a fresh one: Recovery::show.)
    fs::remove(journal);
    fs::remove(kept);
}

namespace {
struct SlowRecoveryWrite {
    static constexpr const char* name = "CLEANCAD_TEST_RECOVERY_WRITE_DELAY_MS";
    std::string previous = std::getenv(name) ? std::getenv(name) : "";
    static void set(const std::string& value) {
#ifdef _WIN32
        _putenv_s(name, value.c_str());
#else
        if (value.empty()) unsetenv(name);
        else setenv(name, value.c_str(), 1);
#endif
    }
    SlowRecoveryWrite() { set("250"); }
    ~SlowRecoveryWrite() { set(previous); }
};
}

TEST_CASE("overlapping recovery requests keep the latest state and close drains the writer")
{
    SlowRecoveryWrite delay;
    int waitBeats = 0;
    Regenerator::setWaitHook([&](int phase) { if (phase == 1) ++waitBeats; });
    struct ClearWaitHook { ~ClearWaitHook() { Regenerator::setWaitHook({}); } } clearWaitHook;
    const fs::path journal = fs::temp_directory_path() / "cleancad_recovery_overlap.journal";
    const fs::path kept = journal.string() + ".state", temporary = kept.string() + ".tmp";
    fs::remove(kept);
    fs::remove(temporary);
    Json expected;
    double wanted = 0;
    {
        Document doc("overlap");
        doc.startJournal(journal);
        buildPlate(doc);
        doc.result();
        doc.keepStateForRecovery();
        for (int width = 41; width < 45; ++width) {
            doc.apply("param.set", {{"name", "w"}, {"expression", std::to_string(width) + " mm"}});
            doc.result();
            doc.keepStateForRecovery();
        }
        wanted = volume(doc.result());
        expected = doc.definition()->toJson();
        doc.keepForNextStart();
    }
    REQUIRE(fs::exists(kept));
    REQUIRE_FALSE(fs::exists(temporary));
    auto recovered = Document::recover(journal);
    CHECK(recovered->definition()->toJson() == expected);
    CHECK(recovered->result()->built == 0);
    CHECK(volume(recovered->result()) == Approx(wanted));
    recovered->close();

    {
        Document doc("close during write");
        doc.startJournal(journal);
        buildPlate(doc);
        doc.result();
        doc.keepStateForRecovery();
        waitBeats = 0;
        doc.close();
        CHECK(waitBeats > 0);   // closing waits with the same event-pumping hook as a long rebuild
        CHECK_FALSE(fs::exists(journal));
        CHECK_FALSE(fs::exists(kept));
        CHECK_FALSE(fs::exists(temporary));
        // Showing the very same unchanged document again must create its recovery snapshot anew.
        doc.startJournal(journal);
        doc.keepStateForRecovery();
        doc.keepForNextStart();
    }
    REQUIRE(fs::exists(kept));
    recovered = Document::recover(journal);
    CHECK(recovered->result()->built == 0);
    recovered->close();
    // recover() leaves ownership of its source journal with Recovery::show, which removes it after showing the design.
    fs::remove(journal);
    fs::remove(kept);
}

TEST_CASE("deleting a feature keeps references to its dimensions as values")
{
    Document doc;
    buildPlate(doc);
    doc.apply("param.add", {{"name", "depth"}, {"expression", "d1 * 2"}});
    doc.apply("feature.delete", {{"feature", "Extrude1"}});
    const Parameter* p = doc.definition()->params.find("depth");
    REQUIRE(p);
    CHECK(p->expression == "(5 mm) * 2");
    CHECK_FALSE(doc.definition()->params.contains("d1"));
}

TEST_CASE("renaming a parameter updates feature expressions")
{
    Document doc;
    buildPlate(doc);
    doc.apply("param.rename", {{"from", "w"}, {"to", "width"}});
    const auto& sk = doc.definition()->features[0]->data;
    CHECK(sk["curves"][0]["p0"][0] == "-width/2");
    CHECK(doc.result()->errorCount() == 0);
}

TEST_CASE("joint locks retain geometry through deferred regeneration and transaction undo", "[document][assembly][lock]")
{
    Document d("lock hold");
    buildPlate(d);
    const Json a = d.apply("component.create", {{"name", "A"}, {"activate", false}});
    const Json b = d.apply("component.create", {{"name", "B"}, {"activate", false}});
    d.apply("occurrence.ground", {{"occurrence", a["path"]}});
    const Json origin{{"point", Json::array({0, 0, 0})}};
    d.apply("feature.add", {{"type", "joint"}, {"name", "J"},
                            {"data", {{"type", "revolute"},
                                      {"a", {{"occurrence", a["path"]}, {"origin", origin}}},
                                      {"b", {{"occurrence", b["path"]}, {"origin", origin}}}}}});
    const auto before = d.result(true);
    const auto built = featuresBuiltEver();
    d.beginTransaction("Locks");
    {
        const Document::RegenHold hold(d);
        d.apply("joint.lock", {{"joint", "J"}, {"locked", true}});
    }
    d.commitTransaction();
    auto result = d.result(true);
    REQUIRE(result->geometryDeferred);
    REQUIRE(result->finalState == before->finalState);
    REQUIRE(result->assembly->model.joints[0].locked);
    REQUIRE(featuresBuiltEver() == built);
    d.undo();
    REQUIRE_FALSE(d.result(true)->assembly->model.joints[0].locked);
    REQUIRE(featuresBuiltEver() == built);
    d.redo();
    REQUIRE(d.result(true)->assembly->model.joints[0].locked);
    REQUIRE(featuresBuiltEver() == built);
}

TEST_CASE("carried bodies retain their identity unless timeline numbering changes", "[document][cache]")
{
    Document d("Body carry");
    const Json first = d.apply("feature.add", {{"type", "primitive"}, {"name", "First"},
        {"data", {{"kind", "box"}, {"length", 10}, {"width", 8}, {"height", 3}}}});
    d.apply("feature.add", {{"type", "primitive"}, {"name", "Second"},
        {"data", {{"kind", "cylinder"}, {"diameter", 4}, {"height", 5}, {"center", Json::array({20, 0})}}}});
    const auto before = d.result(true);
    REQUIRE(before->finalState->bodies.size() == 2);
    const auto body = before->finalState->bodies[1];
    const auto topology = body->topology();
    d.apply("feature.edit", {{"feature", first["id"]}, {"data", {{"height", 7}}}});
    const auto changed = d.result(true);
    REQUIRE(changed->built == 1);
    REQUIRE(changed->carried == 1);
    CHECK(changed->finalState->bodies[1] == body);
    CHECK(changed->finalState->bodies[1]->topology() == topology);
    d.apply("feature.suppress", {{"feature", first["id"]}, {"suppressed", true}});
    const auto fewer = d.result(true);
    REQUIRE(fewer->finalState->bodies.size() == 1);
    CHECK(fewer->finalState->bodies[0]->name == "Body1");
    CHECK(fewer->finalState->bodies[0]->id == body->id);
    CHECK(fewer->finalState->bodies[0] != body);
    CHECK(fewer->finalState->bodies[0]->shape.IsSame(body->shape));
    CHECK(body->name == "Body2");
    d.undo();
    CHECK(d.result(true)->finalState->bodies[1] == body);
}

TEST_CASE("body copies snapshot topology safely while another thread queries it", "[document][cache][threads]")
{
    Document d("Topology snapshots");
    d.apply("feature.add", {{"type", "primitive"}, {"name", "Box"},
        {"data", {{"kind", "box"}, {"length", 10}, {"width", 8}, {"height", 3}}}});
    const auto source = d.result(true)->finalState->bodies.front();
    std::vector<Body> bodies(300, *source);
    std::atomic<bool> start{false}, correct{true};
    const auto query = [&] {
        while (!start.load())
            std::this_thread::yield();
        for (const Body& body : bodies)
            if (body.topology()->faces.Extent() != 6)
                correct = false;
    };
    const auto copy = [&] {
        while (!start.load())
            std::this_thread::yield();
        for (const Body& body : bodies) {
            const Body snapshot(body);
            Body assigned;
            assigned = body;
            if (snapshot.topology()->faces.Extent() != 6 || assigned.topology()->edges.Extent() != 12 ||
                snapshot.id != body.id || !assigned.shape.IsSame(body.shape))
                correct = false;
        }
    };
    std::thread reader(query), copier(copy);
    start = true;
    reader.join();
    copier.join();
    CHECK(correct.load());
    const Body cached(bodies.front());
    CHECK(cached.topology() == bodies.front().topology());
    d.apply("feature.add", {{"type", "primitive"}, {"name", "Sphere"},
        {"data", {{"kind", "sphere"}, {"diameter", 4}}}});
    Body reshaped(cached);
    reshaped.shape = d.result(true)->finalState->bodies.back()->shape;
    reshaped.names.reset();
    CHECK(reshaped.topology()->faces.Extent() == 1);
    CHECK(cached.topology()->faces.Extent() == 6);
}

TEST_CASE("large body diffs retain only changed shapes after removal and movement", "[document][cache]")
{
    Document d("Large body diff");
    {
        Document::RegenHold hold(d);
        for (int i = 0; i < 96; ++i)
            d.apply("feature.add", {{"type", "primitive"}, {"name", "Box" + std::to_string(i)},
                {"data", {{"kind", "box"}, {"length", 4}, {"width", 3}, {"height", 2}, {"center", Json::array({i * 10, 0})}}}});
    }
    const auto original = d.result(true);
    REQUIRE(original->errorCount() == 0);
    REQUIRE(original->finalState->bodies.size() == 96);
    const auto first = original->finalState->bodies.front(), last = original->finalState->bodies.back();
    d.apply("feature.add", {{"type", "remove"}, {"data", {{"bodies", Json::array({first->id})}}}});
    const auto removed = d.result(true);
    REQUIRE(removed->errorCount() == 0);
    REQUIRE(removed->finalState->bodies.size() == 95);
    const Json move = d.apply("feature.add", {{"type", "move"}, {"data", {
        {"type", "translate"}, {"bodies", Json::array({last->id})}, {"z", 7}, {"copy", false}}}});
    const auto moved = d.result(true);
    REQUIRE(moved->errorCount() == 0);
    const auto tool = moved->finalState->tools.find(move.at("id").get<std::string>());
    REQUIRE(tool != moved->finalState->tools.end());
    REQUIRE(tool->second.changes.size() == 1);
    CHECK(tool->second.bodies == std::vector<std::string>{last->id});
    CHECK(tool->second.changes.front().first.IsSame(last->shape));
    CHECK(tool->second.changes.front().second.IsSame(moved->finalState->body(last->id)->shape));
    for (size_t i = 0; i + 1 < moved->finalState->bodies.size(); ++i)
        CHECK(moved->finalState->bodies[i] == removed->finalState->bodies[i]);
    d.undo();
    CHECK(d.result(true)->finalState->body(last->id)->shape.IsSame(last->shape));
    d.redo();
    CHECK(d.result(true)->finalState->body(last->id)->shape.IsSame(tool->second.changes.front().second));
}

TEST_CASE("assembly ops survive a crash: the journal replays them", "[document][assembly]")
{
    namespace fs = std::filesystem;
    const fs::path journal = fs::temp_directory_path() / ("cc_assembly_journal_" + cc::doc::newUuid() + ".journal");
    Json before;
    {
        cc::doc::Document d("a");
        d.startJournal(journal);
        const Json a = d.apply("component.create", {{"name", "A"}, {"activate", false}});
        const Json b = d.apply("component.create", {{"name", "B"}, {"activate", false}});
        d.apply("occurrence.ground", {{"occurrence", a["path"]}});
        const auto origin = Json{{"point", Json::array({0, 0, 0})}};
        d.apply("feature.add", {{"type", "joint"}, {"name", "J"},
                                {"data", {{"type", "revolute"},
                                          {"a", {{"occurrence", a["path"]}, {"origin", origin}}},
                                          {"b", {{"occurrence", b["path"]}, {"origin", origin}}},
                                          {"limits", {{"rotation", {{"max", "90 deg"}}}}}}}});
        d.apply("feature.add", {{"type", "joint"}, {"name", "AB"},
                                {"data", {{"type", "slider"}, {"as_built", true}, {"on", "a"}, {"origin", origin},
                                          {"a", {{"occurrence", a["path"]}}},
                                          {"b", {{"occurrence", d.apply("occurrence.add", {{"component", b["id"]},
                                                                        {"transform", {{"x", 25}}}})["path"]}}}}}});
        // A drive, committed from the live solver; an undo and a redo in the middle.
        REQUIRE(d.assembly());
        const Json r = d.assembly()->drive(*d.definition(), "J", 45);
        REQUIRE(r["ok"].get<bool>());
        REQUIRE(d.commitAssembly("Drive"));
        d.apply("occurrence.rename", {{"occurrence", b["path"]}, {"name", "Renamed"}});
        d.undo();
        d.redo();
        before = d.definition()->toJson();
        // No close(): as if it crashed here.
    }
    auto back = cc::doc::Document::recover(journal);
    REQUIRE(back->definition()->toJson() == before);
    auto r = back->result(true);
    REQUIRE(r->errorCount() == 0);
    REQUIRE(r->assembly);
    REQUIRE(r->assembly->model.parts.size() == 4);
    const double q = r->assembly->values[0][0];
    REQUIRE(q == Catch::Approx(3.14159265358979323846 / 4));
    back->close();
    std::error_code ec;
    fs::remove(journal, ec);
}
