#include "cc/doc/Document.h"
#include "cc/doc/Section.h"
#include "cc/kernel/DemoParts.h"
#include "cc/kernel/Mesh.h"
#include "cc/kernel/MeshCache.h"
#include "cc/kernel/Slice.h"

#include <BRepAlgoAPI_Cut.hxx>
#include <BRepAlgoAPI_Fuse.hxx>
#include <BRepBuilderAPI_NurbsConvert.hxx>
#include <BRepPrimAPI_MakeBox.hxx>
#include <BRepPrimAPI_MakeCylinder.hxx>
#include <gp_Ax2.hxx>
#include <BRep_Tool.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS.hxx>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <filesystem>
#include <numbers>
#include <fstream>
#include <chrono>
#include <cstdlib>
#include <thread>

using namespace cc::kernel;
using Catch::Approx;
namespace fs = std::filesystem;

TEST_CASE("silhouette candidates come from curved faces only")
{
    const MeshData box = tessellate(BRepPrimAPI_MakeBox(10, 20, 30).Shape());
    CHECK(box.silhouetteCount() == 0);

    const MeshData bracket = tessellate(makeDemoBracket());
    REQUIRE(bracket.silhouetteCount() > 50);
    REQUIRE(bracket.silhouettes.size() % 12 == 0);
    for (size_t i = 0; i < bracket.silhouettes.size(); i += 12) {
        const float* r = &bracket.silhouettes[i];
        const float l0 = std::sqrt(r[6] * r[6] + r[7] * r[7] + r[8] * r[8]);
        const float l1 = std::sqrt(r[9] * r[9] + r[10] * r[10] + r[11] * r[11]);
        REQUIRE(l0 == Approx(1.f).margin(1e-3));
        REQUIRE(l1 == Approx(1.f).margin(1e-3));
    }
    CHECK(bracket.deflection > 0);
}

TEST_CASE("tangent spline patches keep the shared ring but hide each cylinder's closing seam")
{
    const auto lower = BRepPrimAPI_MakeCylinder(7, 4).Shape();
    const auto upper = BRepPrimAPI_MakeCylinder(gp_Ax2(gp_Pnt(0, 0, 4), gp::DZ()), 7, 5).Shape();
    const auto joined = BRepAlgoAPI_Fuse(lower, upper).Shape();
    const auto splines = BRepBuilderAPI_NurbsConvert(joined).Shape();
    const auto mesh = tessellate(splines);
    REQUIRE(mesh.faces.size() == 4);
    REQUIRE(mesh.edges.size() == 3);
    std::vector<float> heights;
    for (const auto& edge : mesh.edges) {
        REQUIRE(edge.segmentCount > 2);
        heights.push_back(mesh.edgeLines[6 * edge.firstSegment + 2]);
    }
    std::sort(heights.begin(), heights.end());
    CHECK(heights[0] == Approx(0).margin(1e-5));
    CHECK(heights[1] == Approx(4));
    CHECK(heights[2] == Approx(9));
}

TEST_CASE("finer tolerance, more triangles; the copy leaves the shape alone")
{
    const TopoDS_Shape s = makeDemoBracket();
    TessellationParams coarse, fine;
    coarse.linearDeflection = 0.2;
    fine.linearDeflection = 0.02;
    fine.angularDeflection = 0.1;
    const MeshData a = tessellateCopy(s, coarse);
    const MeshData b = tessellateCopy(s, fine);
    CHECK(b.triangleCount() > a.triangleCount() * 2);
    CHECK(a.faces.size() == b.faces.size());   // same faces, same indices: selections carry over
    CHECK(b.deflection == Approx(0.02));
    for (TopExp_Explorer ex(s, TopAbs_FACE); ex.More(); ex.Next()) {
        TopLoc_Location loc;
        CHECK(BRep_Tool::Triangulation(TopoDS::Face(ex.Current()), loc).IsNull());
    }
}

TEST_CASE("meshes round-trip through their binary form")
{
    const MeshData m = tessellate(makeDemoBracket());
    const std::vector<char> bytes = serialize(m);
    MeshData back;
    REQUIRE(deserialize(bytes.data(), bytes.size(), back));
    CHECK(back.vertices.size() == m.vertices.size());
    CHECK(back.indices == m.indices);
    CHECK(back.edgeLines == m.edgeLines);
    CHECK(back.silhouettes == m.silhouettes);
    CHECK(back.faces.size() == m.faces.size());
    CHECK(back.surfaceUV == m.surfaceUV);
    CHECK(back.edges.size() == m.edges.size());
    CHECK(back.deflection == m.deflection);
    CHECK(back.boundsMax == m.boundsMax);

    // Release 1.0 caches end before the UV array. They remain usable and map
    // materials through the legacy vertex-projection fallback.
    auto legacy = bytes;
    legacy[4] = 6;
    legacy.resize(legacy.size() - sizeof(uint64_t) - m.surfaceUV.size() * sizeof(m.surfaceUV.front()));
    MeshData old;
    REQUIRE(deserialize(legacy.data(), legacy.size(), old));
    CHECK(old.surfaceUV.empty());
    CHECK(old.indices == m.indices);

    MeshData bad;
    CHECK_FALSE(deserialize(bytes.data(), bytes.size() / 2, bad));   // cut short
    std::vector<char> wrong = bytes;
    wrong[0] ^= 0x55;
    CHECK_FALSE(deserialize(wrong.data(), wrong.size(), bad));       // not a mesh
    auto previous = bytes;
    previous[4] = 5;   // older meshes omitted spline fillet boundaries, including meshes inside document packs
    CHECK_FALSE(deserialize(previous.data(), previous.size(), bad));
}

TEST_CASE("appending mesh-only geometry preserves the native UV indices")
{
    MeshData native = tessellate(BRepPrimAPI_MakeCylinder(10, 20).Shape());
    REQUIRE(native.surfaceUV.size() == native.vertices.size());
    auto meshOnly = native;
    meshOnly.surfaceUV.clear();
    MeshData combined = native;
    combined.append(meshOnly);
    REQUIRE(combined.surfaceUV.size() == combined.vertices.size());
    CHECK(std::equal(native.surfaceUV.begin(), native.surfaceUV.end(), combined.surfaceUV.begin()));
    CHECK(std::isnan(combined.surfaceUV[native.vertices.size()][0]));
    meshOnly.append(native);
    REQUIRE(meshOnly.surfaceUV.size() == meshOnly.vertices.size());
    CHECK(std::isnan(meshOnly.surfaceUV[0][0]));
    CHECK(std::equal(native.surfaceUV.begin(), native.surfaceUV.end(), meshOnly.surfaceUV.begin() + native.vertices.size()));
}

TEST_CASE("the disk cache keys on the B-rep and survives damage")
{
    const fs::path dir = fs::temp_directory_path() / "cleancad_test_meshcache";
    fs::remove_all(dir);
    MeshDiskCache cache(dir);
    const TopoDS_Shape a = makeDemoBracket();
    const TopoDS_Shape a2 = makeDemoBracket();      // built again: the same B-rep
    const TopoDS_Shape b = makeDemoBracketVariant(3);
    const uint64_t ka = MeshDiskCache::key(a, {});
    CHECK(ka == MeshDiskCache::key(a2, {}));
    CHECK(ka != MeshDiskCache::key(b, {}));
    TessellationParams other;
    other.linearDeflection = 0.05;
    CHECK(ka != MeshDiskCache::key(a, other));

    CHECK_FALSE(cache.load(ka));
    const MeshData m = tessellate(a);
    cache.store(ka, m);
    auto hit = cache.load(ka);
    REQUIRE(hit);
    CHECK(hit->indices == m.indices);
    CHECK(cache.stats().hits == 1);

    // A damaged file is a miss (and goes away), never a crash.
    for (const auto& e : fs::directory_iterator(dir)) {
        std::ofstream(e.path(), std::ios::binary | std::ios::trunc) << "garbage";
    }
    CHECK_FALSE(cache.load(ka));
    fs::remove_all(dir);
}

namespace {
struct SlowMeshWrite {
    static constexpr const char* name = "CLEANCAD_TEST_MESH_WRITE_DELAY_MS";
    std::string previous = std::getenv(name) ? std::getenv(name) : "";
    static void set(const std::string& value) {
#ifdef _WIN32
        _putenv_s(name, value.c_str());
#else
        if (value.empty()) unsetenv(name);
        else setenv(name, value.c_str(), 1);
#endif
    }
    SlowMeshWrite() { set("1000"); }
    ~SlowMeshWrite() { set(previous); }
};
}

TEST_CASE("overlapping mesh cache writers publish whole files and survive trimming")
{
    const auto first = std::make_shared<MeshData>(tessellate(BRepPrimAPI_MakeBox(10, 20, 30).Shape()));
    const auto second = std::make_shared<MeshData>(tessellate(makeDemoBracket()));
    for (bool pack : {false, true}) {
        CAPTURE(pack);
        const fs::path dir = fs::temp_directory_path() / (pack ? "cleancad_test_pack_race" : "cleancad_test_mesh_race");
        fs::remove_all(dir);
        MeshDiskCache cache(dir);
        const std::vector<std::string> ids{"body"};
        const auto store = [&](const std::shared_ptr<MeshData>& mesh) {
            if (pack) cache.storePack(1, ids, {mesh});
            else cache.store(1, *mesh);
        };
        const auto load = [&]() -> std::shared_ptr<MeshData> {
            if (!pack) return cache.load(1);
            const auto meshes = cache.loadPack(1, ids);
            return meshes.size() == 1 ? meshes.front() : nullptr;
        };
        SlowMeshWrite delay;
        std::jthread writer([&] { store(first); });
        // Wait for the slow writer to have opened its private temporary file before starting its competitor.
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        bool started = false;
        while (!started && std::chrono::steady_clock::now() < deadline) {
            for (const auto& e : fs::directory_iterator(dir))
                started = started || e.path().filename().string().find(".tmp") != std::string::npos;
            if (!started) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        REQUIRE(started);
        SlowMeshWrite::set("");
        MeshDiskCache trimmer(dir, 1);   // unfinished work must not be evicted by another cache instance
        store(second);
        auto middle = load();
        REQUIRE(middle);
        CHECK((serialize(*middle) == serialize(*second)));
        writer.join();
        auto last = load();
        REQUIRE(last);
        CHECK((serialize(*last) == serialize(*first)));   // the last completed writer publishes its own bytes
        if (!pack) CHECK(cache.stats().writes == 2);
        for (const auto& e : fs::directory_iterator(dir))
            CHECK((e.path().extension() == ".mesh" || e.path().extension() == ".pack"));
        fs::remove_all(dir);
    }
}

TEST_CASE("a failed mesh cache publication cleans its temporary file and is not counted")
{
    const fs::path dir = fs::temp_directory_path() / "cleancad_test_cache_publish_failure";
    fs::remove_all(dir);
    MeshDiskCache cache(dir);
    fs::create_directory(dir / "0000000000000001.mesh");   // blocks publication without relying on platform permissions
    const MeshData mesh = tessellate(BRepPrimAPI_MakeBox(1, 2, 3).Shape());
    cache.store(1, mesh);
    CHECK(cache.stats().writes == 0);
    fs::create_directory(dir / "0000000000000002.pack");
    cache.storePack(2, {"body"}, {std::make_shared<MeshData>(mesh)});
    CHECK(std::distance(fs::directory_iterator(dir), fs::directory_iterator()) == 2);
    fs::remove_all(dir);
}

TEST_CASE("body opacity is an op: undoable and saved")
{
    using namespace cc::doc;
    Document doc;
    Json circle = Json::object();
    circle["id"] = "c1";
    circle["type"] = "circle";
    circle["center"] = Json::array({"0", "0"});
    circle["radius"] = "5";
    Json sk = Json::object();
    sk["type"] = "sketch";
    sk["data"]["plane"] = "XY";
    sk["data"]["curves"] = Json::array({circle});
    doc.apply("feature.add", sk);
    Json ex = Json::object();
    ex["type"] = "extrude";
    ex["data"]["profiles"]["sketch"] = "Sketch1";
    ex["data"]["distance"] = "3";
    doc.apply("feature.add", ex);
    const std::string body = doc.result()->finalState->bodies.at(0)->id;
    doc.apply("body.opacity", {{"body", body}, {"opacity", 0.3}});
    CHECK(doc.definition()->bodyOpacity.at(body) == Approx(0.3));
    CHECK_THROWS_AS(doc.apply("body.opacity", {{"body", body}, {"opacity", 1.5}}), OpError);
    const Definition back = Definition::fromJson(doc.definition()->toJson());
    CHECK(back.bodyOpacity.at(body) == Approx(0.3));
    doc.undo();
    CHECK(doc.definition()->bodyOpacity.empty());
}

TEST_CASE("silhouette clusters cover the candidates and cull most of them")
{
    TessellationParams fine;
    fine.linearDeflection = 0.002;
    fine.angularDeflection = 0.05;
    const MeshData m = tessellate(makeDemoBracket(), fine);
    REQUIRE(!m.silClusters.empty());
    auto byFirst = m.silClusters;
    std::sort(byFirst.begin(), byFirst.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    uint32_t next = 0;
    for (const auto& c : byFirst) {
        REQUIRE(c.first == next);   // every candidate in exactly one cluster
        REQUIRE(c.count > 0);
        REQUIRE(c.count <= MeshData::kSilClusterMax);
        next += c.count;
    }
    CHECK(next == m.silhouetteCount());
    REQUIRE(!m.silGroups.empty());

    // Every candidate that is an outline from some view is in a cluster that view draws, both
    // looking along a direction and from an eye near the part (where perspective matters).
    const float views[][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}, {0.6f, -0.48f, 0.64f}, {-0.36f, 0.48f, -0.8f}};
    std::vector<uint32_t> visible;
    for (const auto& dir : views) {
        for (bool ortho : {true, false}) {
            const float eye[3] = {dir[0] * 150.f + 10.f, dir[1] * 150.f, dir[2] * 150.f};
            visibleSilhouetteClusters(m, eye, dir, ortho, visible);
            std::vector<char> drawn(m.silhouetteCount(), 0);
            size_t drawnCount = 0, outlines = 0;
            for (uint32_t ci : visible) {
                const auto& c = m.silClusters[ci];
                std::fill(drawn.begin() + c.first, drawn.begin() + c.first + c.count, 1);
                drawnCount += c.count;
            }
            for (uint32_t i = 0; i < m.silhouetteCount(); ++i) {
                const float* r = &m.silhouettes[size_t(i) * 12];
                float v[3] = {dir[0], dir[1], dir[2]};
                if (!ortho)
                    for (int k = 0; k < 3; ++k)
                        v[k] = eye[k] - 0.5f * (r[k] + r[3 + k]);
                const float f0 = r[6] * v[0] + r[7] * v[1] + r[8] * v[2];
                const float f1 = r[9] * v[0] + r[10] * v[1] + r[11] * v[2];
                if (f0 * f1 > 0)
                    continue;
                ++outlines;
                REQUIRE(drawn[i]);
            }
            CHECK(outlines > 0);
            CHECK(drawnCount < m.silhouetteCount() / 4);   // most clusters are skipped
        }
    }

    // An eye inside a cluster's sphere draws it.
    const auto& c0 = m.silClusters.front();
    const float dir[3] = {1, 0, 0};
    CHECK(silhouetteClusterVisible(c0, c0.center, dir, false));
}

TEST_CASE("a margin keeps a cluster set valid while the view turns less than it")
{
    const MeshData m = tessellate(makeDemoBracket());
    const float margin = 0.06f;
    const float base[3] = {0.6f, -0.48f, 0.64f};
    std::vector<uint32_t> visible;
    visibleSilhouetteClusters(m, base, base, true, visible, margin);
    std::vector<char> drawn(m.silhouetteCount(), 0);
    for (uint32_t ci : visible) {
        const auto& c = m.silClusters[ci];
        std::fill(drawn.begin() + c.first, drawn.begin() + c.first + c.count, 1);
    }
    // Turn the view by up to margin / 2 about a few axes: every outline is still drawn.
    const float axes[][3] = {{0, 0, 1}, {0.8f, 0.6f, 0}, {0, 0.8f, 0.6f}};
    for (const auto& ax : axes) {
        for (float angle : {-0.03f, -0.015f, 0.015f, 0.03f}) {
            // Rodrigues: v' = v cos + (k x v) sin + k (k.v)(1 - cos)
            const float c = std::cos(angle), s = std::sin(angle);
            const float kv = ax[0] * base[0] + ax[1] * base[1] + ax[2] * base[2];
            const float kx[3] = {ax[1] * base[2] - ax[2] * base[1], ax[2] * base[0] - ax[0] * base[2],
                                 ax[0] * base[1] - ax[1] * base[0]};
            float v[3];
            for (int k = 0; k < 3; ++k)
                v[k] = base[k] * c + kx[k] * s + ax[k] * kv * (1 - c);
            for (uint32_t i = 0; i < m.silhouetteCount(); ++i) {
                const float* r = &m.silhouettes[size_t(i) * 12];
                const float f0 = r[6] * v[0] + r[7] * v[1] + r[8] * v[2];
                const float f1 = r[9] * v[0] + r[10] * v[1] + r[11] * v[2];
                if (f0 * f1 <= 0)
                    REQUIRE(drawn[i]);
            }
        }
    }
}

// A closed mesh's volume, by its triangles (each a tetrahedron to the origin).
static double enclosedVolume(const MeshData& m)
{
    double v = 0;
    for (size_t t = 0; t + 2 < m.indices.size(); t += 3) {
        const auto& a = m.vertices[m.indices[t]];
        const auto& b = m.vertices[m.indices[t + 1]];
        const auto& c = m.vertices[m.indices[t + 2]];
        v += (double(a.px) * (double(b.py) * c.pz - double(b.pz) * c.py) - double(a.py) * (double(b.px) * c.pz - double(b.pz) * c.px) +
              double(a.pz) * (double(b.px) * c.py - double(b.py) * c.px)) / 6.0;
    }
    return v;
}

TEST_CASE("a mesh cut by a plane keeps its numbering and closes with its cap")
{
    const TopoDS_Shape box = BRepPrimAPI_MakeBox(10, 20, 30).Shape();
    const MeshData mesh = tessellate(box);

    // Clear of it.
    CHECK(sliceMesh(mesh, {0, 0, 40}, {0, 0, 1}).state == SliceResult::State::Whole);
    CHECK(sliceMesh(mesh, {0, 0, -5}, {0, 0, 1}).state == SliceResult::State::Removed);
    // Touching the kept side's face from outside is still whole.
    CHECK(sliceMesh(mesh, {0, 0, 30}, {0, 0, 1}).state == SliceResult::State::Whole);

    const SliceResult cut = sliceMesh(mesh, {0, 0, 12}, {0, 0, 1});
    REQUIRE(cut.state == SliceResult::State::Cut);
    REQUIRE(cut.cap);
    CHECK(cut.kept->faces.size() == mesh.faces.size());
    CHECK(cut.kept->edges.size() == mesh.edges.size());
    for (size_t i = 0; i < mesh.faces.size(); ++i)
        CHECK(cut.kept->faces[i].topoIndex == mesh.faces[i].topoIndex);
    CHECK(cut.kept->boundsMax[2] == Approx(12).margin(1e-4));
    CHECK(cut.kept->pick != nullptr);
    CHECK(enclosedVolume(*cut.kept) + enclosedVolume(*cut.cap) == Approx(10.0 * 20 * 12).margin(1e-2));
    // Its cap faces the way the plane's normal does.
    for (const auto& v : cut.cap->vertices)
        CHECK(v.nz == Approx(1));
    CHECK(cut.cap->edgeSegmentCount() >= 4);
    // A slanted cut through a corner: still closed. The volume taken is a known corner tetrahedron.
    const SliceResult corner = sliceMesh(mesh, {10, 0, 0}, {1, 1, 1});
    REQUIRE(corner.state == SliceResult::State::Cut);
    REQUIRE(corner.cap);
    // Keeps x + y + z <= 10: the corner at the origin, legs of 10. (Through a vertex and along edges.)
    CHECK(enclosedVolume(*corner.kept) + enclosedVolume(*corner.cap) == Approx(10.0 * 10 * 10 / 6).margin(1e-2));
}

TEST_CASE("a cut through a hole leaves a hole in the cap, and pieces get their own loops")
{
    // A plate with two holes through it, cut across them: the cap has its holes.
    TopoDS_Shape part = BRepPrimAPI_MakeBox(gp_Pnt(-30, -20, 0), 60, 40, 10).Shape();
    for (const double x : {-15.0, 15.0})
        part = BRepAlgoAPI_Cut(part, BRepPrimAPI_MakeCylinder(gp_Ax2(gp_Pnt(x, 0, -1), gp_Dir(0, 0, 1)), 6, 12).Shape()).Shape();
    TessellationParams fine;
    fine.linearDeflection = 0.001;
    fine.angularDeflection = 0.02;
    const MeshData mesh = tessellate(part, fine);
    const double exact = (60.0 * 40 - 2 * std::numbers::pi * 36) * 5;
    const SliceResult cut = sliceMesh(mesh, {0, 0, 5}, {0, 0, 1});
    REQUIRE(cut.state == SliceResult::State::Cut);
    REQUIRE(cut.cap);
    CHECK(enclosedVolume(*cut.kept) + enclosedVolume(*cut.cap) == Approx(exact).margin(exact * 1e-4));
    // Three loops of edges: the outline and the two holes.
    double capArea = 0;
    for (size_t t = 0; t + 2 < cut.cap->indices.size(); t += 3) {
        const auto& a = cut.cap->vertices[cut.cap->indices[t]];
        const auto& b = cut.cap->vertices[cut.cap->indices[t + 1]];
        const auto& c = cut.cap->vertices[cut.cap->indices[t + 2]];
        capArea += ((double(b.px) - a.px) * (double(c.py) - a.py) - (double(b.py) - a.py) * (double(c.px) - a.px)) / 2;
    }
    CHECK(capArea == Approx(60.0 * 40 - 2 * std::numbers::pi * 36).margin(0.5));
    // Across the holes' centres, along X: a cut through both makes separate pieces of cap.
    const SliceResult across = sliceMesh(mesh, {0, 0, 0}, {0, 1, 0});
    REQUIRE(across.state == SliceResult::State::Cut);
    REQUIRE(across.cap);
    const double half = (60.0 * 40 - 2 * std::numbers::pi * 36) * 10 / 2;
    CHECK(enclosedVolume(*across.kept) + enclosedVolume(*across.cap) == Approx(half).margin(half * 1e-3));
}

TEST_CASE("coincident section planes share a cut and preserve each analysis's zone signs")
{
    using cc::doc::SectionCells;
    using cc::doc::SectionPlane;
    const SectionPlane x{{0, 0, 0}, {1, 0, 0}}, y{{0, 0, 0}, {0, 1, 0}};
    const SectionPlane same{{0, 7, 8}, {1, 0, 0}}, opposite{{0, -2, 0}, {-1, 0, 0}};
    SectionCells cells;
    REQUIRE(cells.add(SectionCells::planar(x)));
    for (size_t i = 0; i < kMaxSlicePlanes; ++i)
        REQUIRE(cells.add(SectionCells::planar(same)));
    CHECK(cells.planes.size() == 1);
    CHECK(cells.kept == std::vector<char>{1, 0});

    // Keep x <= 0, then remove the zone y > 0, -x > 0.
    REQUIRE(cells.add(SectionCells::zonal({y, opposite}, {"++"})));
    CHECK(cells.planes.size() == 2);
    CHECK(cells.kept == std::vector<char>{1, 0, 0, 0});
    REQUIRE(cells.add(SectionCells::planar(opposite)));
    CHECK(cells.kept == std::vector<char>{0, 0, 0, 0});

    // A pair of different offsets still encloses a slab.
    SectionCells slab = SectionCells::planar(x);
    REQUIRE(slab.add(SectionCells::planar({{-2, 0, 0}, {-1, 0, 0}})));
    CHECK(slab.planes.size() == 2);
    CHECK(slab.kept == std::vector<char>{1, 0, 0, 0});

    // A single zonal analysis can also reference the same plane more than once.
    const auto mesh = std::make_shared<MeshData>(tessellate(BRepPrimAPI_MakeBox(gp_Pnt(-5, -5, 0), 10, 10, 10).Shape()));
    const std::vector<SectionPlane> repeated{x, same, opposite};
    const auto zones = cc::doc::sectionZones(repeated, {"--+"}, {{mesh}});
    REQUIRE(zones.size() == 2);
    CHECK(zones[0].signs == "++-");
    CHECK_FALSE(zones[0].removed);
    CHECK(zones[1].signs == "--+");
    CHECK(zones[1].removed);
    CHECK(zones[1].volume == Approx(500));
    SectionCells single;
    REQUIRE(single.add(SectionCells::zonal(repeated, {"--+"})));
    CHECK(single.planes.size() == 1);
    CHECK(single.kept == std::vector<char>{0, 1});
}

TEST_CASE("a mesh cut into zones: cells taken away, caps only where kept meets removed")
{
    // 40 x 20 x 10 about the origin in X and Y, cut by x = 0 and y = 0 (and z = 5).
    const TopoDS_Shape box = BRepPrimAPI_MakeBox(gp_Pnt(-20, -10, 0), 40, 20, 10).Shape();
    const MeshData mesh = tessellate(box);
    const std::vector<SlicePlane> two{{{0, 0, 0}, {1, 0, 0}}, {{0, 0, 0}, {0, 1, 0}}};
    const auto closedVolume = [](const SectionMesh& s) {
        double v = enclosedVolume(*s.kept);
        for (const auto& c : s.caps)
            v += enclosedVolume(*c);
        return v;
    };
    const auto capArea = [](const MeshData& m) {
        double a = 0;
        for (size_t t = 0; t + 2 < m.indices.size(); t += 3) {
            const auto& p = m.vertices[m.indices[t]];
            const auto& q = m.vertices[m.indices[t + 1]];
            const auto& r = m.vertices[m.indices[t + 2]];
            const double ux = q.px - p.px, uy = q.py - p.py, uz = q.pz - p.pz, vx = r.px - p.px, vy = r.py - p.py, vz = r.pz - p.pz;
            a += 0.5 * std::sqrt(std::pow(uy * vz - uz * vy, 2) + std::pow(uz * vx - ux * vz, 2) + std::pow(ux * vy - uy * vx, 2));
        }
        return a;
    };

    // One quadrant out (cell 3: past both planes): three quarters left, an L of two caps.
    const SectionMesh quarter = sectionMesh(mesh, two, {1, 1, 1, 0});
    REQUIRE(quarter.state == SliceResult::State::Cut);
    REQUIRE(quarter.kept);
    CHECK(quarter.kept->faces.size() == mesh.faces.size());   // (numbered as it was: picks keep their meaning)
    CHECK(quarter.kept->pick != nullptr);
    REQUIRE(quarter.caps.size() == 2);
    CHECK(closedVolume(quarter) == Approx(8000.0 * 3 / 4).margin(1e-2));
    double areas[2] = {capArea(*quarter.caps[0]), capArea(*quarter.caps[1])};
    std::sort(areas, areas + 2);
    CHECK(areas[0] == Approx(10.0 * 10).margin(1e-3));   // on x = 0, y from 0 to 10
    CHECK(areas[1] == Approx(20.0 * 10).margin(1e-3));   // on y = 0, x from 0 to 20
    // Two quadrants side by side: a half, one cap across both (none between them).
    const SectionMesh half = sectionMesh(mesh, two, {1, 1, 0, 0});
    CHECK(closedVolume(half) == Approx(4000).margin(1e-2));
    double total = 0;
    for (const auto& c : half.caps)
        total += capArea(*c);
    CHECK(total == Approx(40.0 * 10).margin(1e-3));
    // Nothing kept / all of it.
    CHECK(sectionMesh(mesh, two, {0, 0, 0, 0}).state == SliceResult::State::Removed);
    CHECK(sectionMesh(mesh, two, {1, 1, 1, 1}).state == SliceResult::State::Whole);
    // One plane is a planar section: as sliceMesh cuts it.
    const SectionMesh planar = sectionMesh(mesh, {{{0, 0, 4}, {0, 0, 1}}}, {1, 0});
    REQUIRE(planar.caps.size() == 1);
    CHECK(closedVolume(planar) == Approx(40.0 * 20 * 4).margin(1e-2));
    // Three planes, an octant out: seven eighths.
    std::vector<SlicePlane> three = two;
    three.push_back({{0, 0, 5}, {0, 0, 1}});
    std::vector<char> kept(8, 1);
    kept[7] = 0;
    const SectionMesh octant = sectionMesh(mesh, three, kept);
    CHECK(octant.caps.size() == 3);
    CHECK(closedVolume(octant) == Approx(8000.0 * 7 / 8).margin(1e-2));
    // The cells: each closed with its caps, a quarter each; meshVolume's moment puts its middle in it.
    const auto cells = sliceCells(mesh, two);
    REQUIRE(cells.size() == 4);
    for (const CellPiece& c : cells) {
        std::array<double, 3> m{}, mc{};
        double v = meshVolume(*c.piece, &m);
        for (const auto& cap : c.caps) {
            v += meshVolume(*cap.second, &mc);
            for (int i = 0; i < 3; ++i)
                m[size_t(i)] += mc[size_t(i)];
        }
        CHECK(v == Approx(2000).margin(1e-2));
        CHECK(m[0] / v == Approx((c.cell & 1) ? 10 : -10).margin(1e-3));
        CHECK(m[1] / v == Approx((c.cell & 2) ? 5 : -5).margin(1e-3));
        CHECK(m[2] / v == Approx(5).margin(1e-3));
    }
}
