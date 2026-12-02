// The standard parts library: screws, nuts, washers, inserts, clinch nuts, standoffs, bearings and pins, and the holes they
// cut. The feature (Picture.cpp registers it):
//
// standard_part {"family": <below>, "size": "M6" | "608" | "MF63ZZ" | "6.5" | "4", "length"?: <length> (screws, standoffs, pins),
//                "sheet"?: <length> (a clinch nut's sheet thickness: picks the shank), "op"?: "component" | "new",
//                "plane"?: <plane>, "center"?: [u, v] (in the plane), "at"?: <point> (taken square onto the plane),
//                "rotation"?: <angle> (about the plane's normal),
//                "cut"?: true | {"bodies"?: [...] (default: every solid of the component it's placed in but its own),
//                                "depth"?: <length> | "all", "fit"?: "close" | "normal" | "loose" (screw clearance, ISO 273),
//                                "hole"?: "clearance" | "tapped" (a screw's), "counterbore"?: bool (a socket head sunk in
//                                ISO 4762's counterbore, a button head in one as much bigger than its head:
//                                buttonCounterbore), "clearance"?: <length> (added to a seat / bore diameter)}}
//
// Families, each in its own frame: the plane z = 0, +z its normal.
//   socket_head_screw   ISO 4762, M1.6-M20: head on the plane, shank down (length: under the head)
//   button_head_screw   ISO 7380-1, M3-M16 (M2, M2.5: suppliers' extension of it)
//   flat_head_screw     ISO 10642 (90 degree countersunk, hex socket), M3-M20 (M1.6-M2.5: ISO 2009's heads): the head's top
//                       on the plane, flush (length: overall, as the standard has it)
//   hex_bolt            ISO 4017, M1.6-M20; hex_nut ISO 4032; washer ISO 7089: on the plane
//   shoulder_screw      ISO 7379, size the shoulder diameter (6.5, 8, 10, 13, 16, 20, 25; 4, 5, 6 and 12 suppliers' sizes): head on
//                       the plane, the shoulder (length) then the thread down
//   heat_set_insert     brass knurled inserts for plastics (CNC Kitchen's standard series), M2-M8: seated, top flush
//   clinch_nut          PEM S / CLS self-clinching nut, M2-M8: head on the plane, shank down into the sheet
//   flush_clinch_nut    PEM F (PEMSERT flush), M2-M6: seated, flush
//   standoff            hex standoff, female-female, M2-M4: standing up from the plane (length its body)
//   male_female_standoff  the same with a male stud down into the plane
//   ball_bearing        deep groove: miniature (68x, 69x, 62x, MR), 60x, 6000, 6200, 6700 / 6800 thin section; "ZZ" / "2RS"
//                       after the number: shielded (the wider width where the series has one). Standing on the plane; with a
//                       cut, sunk in its seat, top flush
//   flanged_bearing     MF and F6xx miniature flanged: the flange's underside on the plane, the body below it
//   dowel_pin           ISO 8734 diameters: below the plane
//
// The cut is the Hole feature {"part": <this feature's id>} the document adds right after this one (Document.cpp), in the
// component the part was placed from: standardPartHole gives its sizes, its place is the part's frame (it follows edits of
// the part: plane, place, size, length). Its occurrence moved (a move, a drive, a
// captured drag), the regeneration rebuilds the hole where it stands now (cc::doc::followPartCut: "_placement").
//
// Sources: ISO 4762, 4017, 4032, 7089, 7380-1, 10642, 2009, 7379 (fasten.it's tables), 273 (clearance holes, Hole.cpp); PEM
// bulletins CL (types S / CLS: catalog.pemnet.com, "self clinching nuts types s ss cls clss sp metric") and F (PEMSERT flush,
// "self clinching flush fasteners type f metric"); CNC Kitchen threaded inserts (standard series: L, D1, hole D3 as sold);
// NSK / NMB-Minebea miniature bearing catalogues (MR, MF, 68x / 69x / 62x, F-series flanges); Würth WA-SSTII / WA-SSTIE and
// Harwin hex standoffs (across flats, male stud). Suppliers' sizes outside a standard are marked where they're listed.

#include "StandardParts.h"

#include "cc/doc/Definition.h"
#include "cc/doc/StandardParts.h"
#include "cc/kernel/Mesh.h"

#include <BRepAlgoAPI_Common.hxx>
#include <BRepAlgoAPI_Cut.hxx>
#include <BRepAlgoAPI_Fuse.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepBuilderAPI_MakePolygon.hxx>
#include <BRepBuilderAPI_Transform.hxx>
#include <BRepPrimAPI_MakeCone.hxx>
#include <BRepPrimAPI_MakeCylinder.hxx>
#include <BRepPrimAPI_MakePrism.hxx>
#include <BRepPrimAPI_MakeSphere.hxx>
#include <ShapeUpgrade_UnifySameDomain.hxx>
#include <gp_Ax2.hxx>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <map>
#include <vector>

namespace cc::doc::features {

namespace {

constexpr double kPi = 3.14159265358979323846;

// ---- Catalogue

struct Screw {
    double d, headD, headH, socket;   // socket: across flats (a socket's hex key; a hex head's spanner)
};
using Table = std::vector<std::pair<std::string, Screw>>;   // (in size order)

const Table& socketScrews()
{
    static const Table t = {   // ISO 4762: d, dk, k, s
        {"M1.6", {1.6, 3.0, 1.6, 1.5}}, {"M2", {2, 3.8, 2, 1.5}}, {"M2.5", {2.5, 4.5, 2.5, 2}}, {"M3", {3, 5.5, 3, 2.5}},
        {"M4", {4, 7, 4, 3}},           {"M5", {5, 8.5, 5, 4}},   {"M6", {6, 10, 6, 5}},         {"M8", {8, 13, 8, 6}},
        {"M10", {10, 16, 10, 8}},       {"M12", {12, 18, 12, 10}}, {"M16", {16, 24, 16, 14}},   {"M20", {20, 30, 20, 17}}};
    return t;
}
const Table& buttonScrews()
{
    static const Table t = {   // ISO 7380-1: d, dk, k, s (M2, M2.5: suppliers' extension)
        {"M2", {2, 3.5, 1.3, 1.3}},   {"M2.5", {2.5, 4.7, 1.5, 1.5}}, {"M3", {3, 5.7, 1.65, 2}},   {"M4", {4, 7.6, 2.2, 2.5}},
        {"M5", {5, 9.5, 2.75, 3}},    {"M6", {6, 10.5, 3.3, 4}},      {"M8", {8, 14, 4.4, 5}},     {"M10", {10, 17.5, 5.5, 6}},
        {"M12", {12, 21, 6.6, 8}},    {"M16", {16, 28, 8.8, 10}}};
    return t;
}
// A button head's counterbore (ISO 7380 has none of its own): as ISO 4762's is to a socket head, the head's diameter and
// height and a little more: 1 mm wider and 0.4 deeper up to M6, 2 and 0.6 from M8 (a socket head's M3 6.5 x 3.4 for 5.5 x 3,
// M8 15 x 8.6 for 13 x 8). The screw rests on its floor. (diameter, depth)
std::pair<double, double> buttonCounterbore(const Screw& s)
{
    const bool big = s.d >= 8 - 1e-9;
    return {s.headD + (big ? 2.0 : 1.0), s.headH + (big ? 0.6 : 0.4)};
}
const Table& flatScrews()
{
    // ISO 10642 (dk theoretical max; k = (dk - d) / 2, the 90 degree cone exactly); M1.6-M2.5 heads as ISO 2009's.
    static const Table t = {
        {"M1.6", {1.6, 3.0, 0.7, 0.9}},  {"M2", {2, 4.4, 1.2, 1.3}},     {"M2.5", {2.5, 5.5, 1.5, 1.5}}, {"M3", {3, 6.72, 1.86, 2}},
        {"M4", {4, 8.96, 2.48, 2.5}},    {"M5", {5, 11.2, 3.1, 3}},       {"M6", {6, 13.44, 3.72, 4}},     {"M8", {8, 17.92, 4.96, 5}},
        {"M10", {10, 22.4, 6.2, 6}},     {"M12", {12, 26.88, 7.44, 8}},   {"M16", {16, 33.6, 8.8, 10}},    {"M20", {20, 40.32, 10.16, 12}}};
    return t;
}
const Table& hexBolts()
{
    static const Table t = {   // ISO 4017: d, -, k, s
        {"M1.6", {1.6, 0, 1.1, 3.2}}, {"M2", {2, 0, 1.4, 4}},     {"M2.5", {2.5, 0, 1.7, 5}}, {"M3", {3, 0, 2, 5.5}},
        {"M4", {4, 0, 2.8, 7}},       {"M5", {5, 0, 3.5, 8}},     {"M6", {6, 0, 4, 10}},      {"M8", {8, 0, 5.3, 13}},
        {"M10", {10, 0, 6.4, 16}},    {"M12", {12, 0, 7.5, 18}},  {"M16", {16, 0, 10, 24}},   {"M20", {20, 0, 12.5, 30}}};
    return t;
}
const std::vector<std::pair<std::string, std::pair<double, double>>>& hexNuts()
{
    static const std::vector<std::pair<std::string, std::pair<double, double>>> t = {   // ISO 4032: s, m
        {"M1.6", {3.2, 1.3}}, {"M2", {4, 1.6}},   {"M2.5", {5, 2}},     {"M3", {5.5, 2.4}},   {"M4", {7, 3.2}},
        {"M5", {8, 4.7}},     {"M6", {10, 5.2}},  {"M8", {13, 6.8}},    {"M10", {16, 8.4}},   {"M12", {18, 10.8}},
        {"M16", {24, 14.8}},  {"M20", {30, 18}}};
    return t;
}
const std::vector<std::pair<std::string, std::array<double, 3>>>& washers()
{
    static const std::vector<std::pair<std::string, std::array<double, 3>>> t = {   // ISO 7089: d1, d2, h
        {"M1.6", {1.7, 4, 0.3}},  {"M2", {2.2, 5, 0.3}},    {"M2.5", {2.7, 6, 0.5}},  {"M3", {3.2, 7, 0.5}},
        {"M4", {4.3, 9, 0.8}},    {"M5", {5.3, 10, 1}},     {"M6", {6.4, 12, 1.6}},   {"M8", {8.4, 16, 1.6}},
        {"M10", {10.5, 20, 2}},   {"M12", {13, 24, 2.5}},   {"M16", {17, 30, 3}},     {"M20", {21, 37, 3}}};
    return t;
}

struct Shoulder {
    double ds;
    std::string thread;
    double b, dk, k, s;   // thread length, head diameter, head height, socket
};
const std::vector<std::pair<std::string, Shoulder>>& shoulderScrews()
{
    // ISO 7379 (6.5, 8, 10, 13, 16, 20, 25); 4, 5, 6, 12: suppliers' sizes (Misumi / McMaster), 6 and 12 with ISO's 6.5 / 13 heads.
    static const std::vector<std::pair<std::string, Shoulder>> t = {
        {"4", {4, "M3", 5, 7, 3, 2}},          {"5", {5, "M4", 6.5, 8.5, 3.5, 2.5}}, {"6", {6, "M5", 9.75, 10, 4.5, 3}},
        {"6.5", {6.5, "M5", 9.75, 10, 4.5, 3}}, {"8", {8, "M6", 11.25, 13, 5.5, 4}},  {"10", {10, "M8", 13.25, 16, 7, 5}},
        {"12", {12, "M10", 16.4, 18, 9, 6}},   {"13", {13, "M10", 16.4, 18, 9, 6}},  {"16", {16, "M12", 18.4, 24, 11, 8}},
        {"20", {20, "M16", 22.4, 30, 14, 10}}, {"25", {25, "M20", 27.4, 36, 16, 12}}};
    return t;
}

struct Insert {
    double length, outer, hole;
};
const std::vector<std::pair<std::string, Insert>>& inserts()
{
    static const std::vector<std::pair<std::string, Insert>> t = {   // CNC Kitchen standard: L, D1, hole D3
        {"M2", {3.0, 3.6, 3.2}},  {"M2.5", {4.0, 4.6, 4.0}}, {"M3", {5.7, 4.6, 4.0}}, {"M4", {8.1, 6.3, 5.6}},
        {"M5", {9.5, 7.1, 6.4}},  {"M6", {12.7, 8.7, 8.0}},  {"M8", {12.7, 10.2, 9.7}}};
    return t;
}

struct Shank {
    int code;
    double length, minSheet;
};
struct Clinch {
    double hole, shank, head, height;   // hole in the sheet, shank Ø (C), head Ø (E; a flush nut's collar H), head height (T)
    std::vector<Shank> shanks;
};
const std::vector<std::pair<std::string, Clinch>>& clinchNuts()
{
    // PEM S / CLS (metric): hole + 0.08, C max, E, T; shank codes 0 / 1 / 2: A max and the thinnest sheet each takes.
    static const std::vector<Shank> small = {{0, 0.77, 0.8}, {1, 0.97, 1.0}, {2, 1.38, 1.4}};
    static const std::vector<Shank> big = {{1, 1.38, 1.4}, {2, 2.21, 2.3}};
    static const std::vector<std::pair<std::string, Clinch>> t = {
        {"M2", {4.22, 4.20, 6.35, 1.5, small}},  {"M2.5", {4.22, 4.20, 6.35, 1.5, small}}, {"M3", {4.22, 4.20, 6.35, 1.5, small}},
        {"M3.5", {4.75, 4.73, 7.11, 1.5, small}}, {"M4", {5.41, 5.38, 7.87, 2.0, small}},  {"M5", {6.35, 6.33, 8.64, 2.0, small}},
        {"M6", {8.75, 8.73, 11.05, 4.08, big}},   {"M8", {10.5, 10.47, 12.65, 5.47, big}}};
    return t;
}
const std::vector<std::pair<std::string, Clinch>>& flushClinchNuts()
{
    // PEM F (PEMSERT flush): hole + 0.08, C max, H; shank codes with A max and the thinnest sheet. Flush: the nut's length
    // is its shank's.
    static const std::vector<Shank> thin = {{1, 1.53, 1.53}, {2, 2.30, 2.32}};
    static const std::vector<Shank> m6 = {{3, 3.05, 3.18}, {4, 3.84, 3.96}, {5, 4.63, 4.75}};
    static const std::vector<std::pair<std::string, Clinch>> t = {
        {"M2", {4.37, 4.35, 4.8, 0, thin}}, {"M2.5", {4.37, 4.35, 4.8, 0, thin}}, {"M3", {4.37, 4.35, 4.8, 0, thin}},
        {"M4", {7.37, 7.35, 7.9, 0, thin}}, {"M5", {7.92, 7.9, 8.7, 0, thin}},    {"M6", {8.74, 8.72, 9.5, 0, m6}}};
    return t;
}

struct Standoff {
    double acrossFlats, stud;   // the hex, a male one's stud length
};
const std::vector<std::pair<std::string, Standoff>>& standoffs()
{
    static const std::vector<std::pair<std::string, Standoff>> t = {   // Würth WA-SSTII / WA-SSTIE, Harwin
        {"M2", {4, 4}}, {"M2.5", {5, 5}}, {"M3", {5.5, 6}}, {"M4", {7, 8}}};
    return t;
}

struct Bearing {
    double d, D, B, Bshielded, flangeD = 0, flangeW = 0, flangeWshielded = 0;
};
const std::vector<std::pair<std::string, Bearing>>& ballBearings()
{
    // d, D, B open, B shielded (ZZ / 2RS).
    static const std::vector<std::pair<std::string, Bearing>> t = {
        // MR miniature (NMB / NSK)
        {"MR52", {2, 5, 1.5, 2.5}},  {"MR62", {2, 6, 2.5, 2.5}},  {"MR63", {3, 6, 2, 2.5}},     {"MR74", {4, 7, 2, 2.5}},
        {"MR83", {3, 8, 2.5, 3}},    {"MR84", {4, 8, 2, 3}},      {"MR85", {5, 8, 2, 2.5}},     {"MR95", {5, 9, 2.5, 3}},
        {"MR104", {4, 10, 3, 4}},    {"MR105", {5, 10, 3, 4}},    {"MR106", {6, 10, 2.5, 3}},   {"MR115", {5, 11, 4, 4}},
        {"MR117", {7, 11, 2.5, 3}},  {"MR126", {6, 12, 3, 4}},    {"MR128", {8, 12, 2.5, 3.5}}, {"MR137", {7, 13, 3, 4}},
        {"MR148", {8, 14, 3.5, 4}},
        // 68x, 69x, 62x
        {"681", {1, 3, 1, 1.5}},     {"682", {2, 5, 1.5, 2.3}},   {"683", {3, 7, 2, 3}},        {"684", {4, 9, 2.5, 4}},
        {"685", {5, 11, 3, 5}},      {"686", {6, 13, 3.5, 5}},    {"687", {7, 14, 3.5, 5}},     {"688", {8, 16, 4, 5}},
        {"689", {9, 17, 4, 5}},      {"692", {2, 6, 2.3, 3}},     {"693", {3, 8, 3, 4}},        {"694", {4, 11, 4, 4}},
        {"695", {5, 13, 4, 4}},      {"696", {6, 15, 5, 5}},      {"697", {7, 17, 5, 5}},       {"698", {8, 19, 6, 6}},
        {"623", {3, 10, 4, 4}},      {"624", {4, 13, 5, 5}},      {"625", {5, 16, 5, 5}},       {"626", {6, 19, 6, 6}},
        {"627", {7, 22, 7, 7}},      {"628", {8, 24, 8, 8}},      {"629", {9, 26, 8, 8}},
        // 60x, 6000, 6200
        {"607", {7, 19, 6, 6}},      {"608", {8, 22, 7, 7}},      {"609", {9, 24, 7, 7}},
        {"6000", {10, 26, 8, 8}},    {"6001", {12, 28, 8, 8}},    {"6002", {15, 32, 9, 9}},     {"6003", {17, 35, 10, 10}},
        {"6200", {10, 30, 9, 9}},    {"6201", {12, 32, 10, 10}},  {"6202", {15, 35, 11, 11}},   {"6203", {17, 40, 12, 12}},
        {"6204", {20, 47, 14, 14}},
        // thin section
        {"6700", {10, 15, 4, 4}},    {"6701", {12, 18, 4, 4}},    {"6800", {10, 19, 5, 5}},     {"6801", {12, 21, 5, 5}},
        {"6802", {15, 24, 5, 5}},    {"6803", {17, 26, 5, 5}},    {"6804", {20, 32, 7, 7}}};
    return t;
}
const std::vector<std::pair<std::string, Bearing>>& flangedBearings()
{
    // d, D, B open, B shielded, flange Ø, flange width open, flange width shielded.
    static const std::vector<std::pair<std::string, Bearing>> t = {
        {"MF52", {2, 5, 1.5, 2.5, 6.1, 0.5, 0.6}},   {"MF63", {3, 6, 2, 2.5, 7.2, 0.6, 0.6}},    {"MF74", {4, 7, 2, 2.5, 8.2, 0.6, 0.6}},
        {"MF83", {3, 8, 2.5, 3, 9.2, 0.6, 0.8}},     {"MF84", {4, 8, 2, 3, 9.2, 0.6, 0.6}},      {"MF85", {5, 8, 2, 2.5, 9.2, 0.6, 0.6}},
        {"MF95", {5, 9, 2.5, 3, 10.2, 0.6, 0.6}},    {"MF104", {4, 10, 3, 4, 11.2, 0.6, 0.8}},   {"MF105", {5, 10, 3, 4, 11.2, 0.6, 0.8}},
        {"MF106", {6, 10, 2.5, 3, 11.2, 0.6, 0.6}},  {"MF115", {5, 11, 4, 4, 12.5, 0.8, 0.8}},   {"MF117", {7, 11, 2.5, 3, 12.2, 0.6, 0.6}},
        {"MF126", {6, 12, 3, 4, 13.2, 0.6, 0.8}},    {"MF128", {8, 12, 2.5, 3.5, 13.6, 0.6, 0.8}}, {"MF137", {7, 13, 3, 4, 15, 0.8, 0.8}},
        {"MF148", {8, 14, 3.5, 4, 15.6, 0.8, 0.8}},
        {"F682", {2, 5, 1.5, 2.3, 6.1, 0.5, 0.6}},   {"F683", {3, 7, 2, 3, 8.1, 0.5, 0.8}},      {"F684", {4, 9, 2.5, 4, 10.3, 0.6, 1.0}},
        {"F685", {5, 11, 3, 5, 12.5, 0.8, 1.0}},     {"F686", {6, 13, 3.5, 5, 15, 1.0, 1.1}},    {"F687", {7, 14, 3.5, 5, 16, 1.0, 1.1}},
        {"F688", {8, 16, 4, 5, 18, 1.0, 1.1}},       {"F692", {2, 6, 2.3, 3, 7.5, 0.6, 0.8}},    {"F693", {3, 8, 3, 4, 9.5, 0.7, 0.9}},
        {"F694", {4, 11, 4, 4, 12.5, 1.0, 1.0}},     {"F695", {5, 13, 4, 4, 15, 1.0, 1.0}},      {"F623", {3, 10, 4, 4, 11.5, 1.0, 1.0}},
        {"F624", {4, 13, 5, 5, 15, 1.0, 1.0}},       {"F625", {5, 16, 5, 5, 18, 1.0, 1.0}},      {"F626", {6, 19, 6, 6, 22, 1.5, 1.5}},
        {"F608", {8, 22, 7, 7, 25, 1.5, 1.5}}};
    return t;
}

const std::vector<std::string>& dowelSizes()
{
    static const std::vector<std::string> t = {"1", "1.5", "2", "2.5", "3", "4", "5", "6", "8", "10", "12"};
    return t;
}

template <class T>
const T* lookup(const std::vector<std::pair<std::string, T>>& table, const std::string& size)
{
    for (const auto& [k, v] : table)
        if (k == size)
            return &v;
    return nullptr;
}
template <class T>
std::vector<std::string> sizesOf(const std::vector<std::pair<std::string, T>>& table)
{
    std::vector<std::string> out;
    for (const auto& kv : table)
        out.push_back(kv.first);
    return out;
}

// ISO 261 coarse pitches.
double pitchOf(double d)
{
    static const std::array<std::pair<double, double>, 13> t = {{{1.6, 0.35}, {2, 0.4}, {2.5, 0.45}, {3, 0.5}, {3.5, 0.6},
                                                                 {4, 0.7}, {5, 0.8}, {6, 1}, {8, 1.25}, {10, 1.5}, {12, 1.75},
                                                                 {16, 2}, {20, 2.5}}};
    for (const auto& [k, p] : t)
        if (std::abs(k - d) < 1e-9)
            return p;
    return 0.15 * d;
}
double metricD(const std::string& size)
{
    return size.size() > 1 && size[0] == 'M' ? std::atof(size.c_str() + 1) : 0;
}

// A bearing's size with its shield: "MF63ZZ" -> ("MF63", true).
std::pair<std::string, bool> bearingSize(std::string size)
{
    std::string up;
    for (char c : size)
        up += char(std::toupper(static_cast<unsigned char>(c)));
    for (const char* sfx : {"-2RS", "-2Z", "-ZZ", "2RS", "ZZ", "2Z", "RS", "Z"}) {
        const std::string s(sfx);
        if (up.size() > s.size() && up.compare(up.size() - s.size(), s.size(), s) == 0)
            return {up.substr(0, up.size() - s.size()), true};
    }
    return {up, false};
}

// ---- Shapes

TopoDS_Shape cylinder(double d, double from, double to)
{
    return BRepPrimAPI_MakeCylinder(gp_Ax2(gp_Pnt(0, 0, from), gp_Dir(0, 0, 1)), d / 2, to - from).Shape();
}

TopoDS_Shape hexPrism(double acrossFlats, double from, double to)
{
    const double r = acrossFlats / std::sqrt(3.0);
    BRepBuilderAPI_MakePolygon poly;
    for (int i = 0; i < 6; ++i) {
        const double a = kPi / 3 * i;
        poly.Add(gp_Pnt(r * std::cos(a), r * std::sin(a), from));
    }
    poly.Close();
    return BRepPrimAPI_MakePrism(BRepBuilderAPI_MakeFace(poly.Wire(), true).Face(), gp_Vec(0, 0, to - from)).Shape();
}

TopoDS_Shape unified(const TopoDS_Shape& s)
{
    ShapeUpgrade_UnifySameDomain u(s, true, true, false);
    u.Build();
    return u.Shape();
}

TopoDS_Shape fuse(const TopoDS_Shape& a, const TopoDS_Shape& b)
{
    return BRepAlgoAPI_Fuse(a, b).Shape();
}
TopoDS_Shape cut(const TopoDS_Shape& a, const TopoDS_Shape& b)
{
    return BRepAlgoAPI_Cut(a, b).Shape();
}
TopoDS_Shape moved(const TopoDS_Shape& s, double dz)
{
    gp_Trsf t;
    t.SetTranslation(gp_Vec(0, 0, dz));
    return BRepBuilderAPI_Transform(s, t, true).Shape();
}

// A bearing's rings as one solid from z0 to z0 + B, a groove each side showing where the balls are.
TopoDS_Shape bearingRings(double d, double D, double B, double z0)
{
    const double wall = (D - d) / 2;
    const double grooveFrom = d + wall * 0.7, grooveTo = D - wall * 0.7;
    TopoDS_Shape ring = cut(cylinder(D, z0, z0 + B), cylinder(d, z0 - 1, z0 + B + 1));
    ring = cut(ring, cut(cylinder(grooveTo, z0 + B * 0.92, z0 + B + 1), cylinder(grooveFrom, z0 + B * 0.9, z0 + B + 2)));
    return cut(ring, cut(cylinder(grooveTo, z0 - 1, z0 + B * 0.08), cylinder(grooveFrom, z0 - 2, z0 + B * 0.1)));
}

bool hasCut(const Json& d)
{
    return d.contains("cut") && !d["cut"].is_null() && !(d["cut"].is_boolean() && !d["cut"].get<bool>());
}
Json cutOptions(const Json& d)
{
    if (!hasCut(d))
        return Json::object();
    const Json& c = d["cut"];
    if (c.is_object())
        return c;
    if (c.is_array())
        return Json{{"bodies", c}};
    if (c.is_string())
        return Json{{"bodies", Json::array({c})}};
    return Json::object();
}

const Shank& shankFor(BuildContext& ctx, const Json& d, const std::vector<Shank>& shanks, size_t fallback)
{
    if (!d.contains("sheet") || d["sheet"].is_null())
        return shanks[std::min(fallback, shanks.size() - 1)];
    const double t = ctx.length(d["sheet"]);
    const Shank* best = nullptr;
    for (const Shank& s : shanks)
        if (s.minSheet <= t + 1e-9)
            best = &s;
    if (!best) {
        char buf[160];
        std::snprintf(buf, sizeof buf, "'sheet': %.3g mm is thinner than this nut takes (%.3g mm at least)", t, shanks[0].minSheet);
        throw FeatureError(buf);
    }
    return *best;
}

std::string familyList()
{
    std::string out;
    const Json catalog = standardPartCatalog();
    for (auto it = catalog.begin(); it != catalog.end(); ++it)
        out += (out.empty() ? "" : ", ") + it.key();
    return out;
}

} // namespace

TopoDS_Shape standardPartShape(BuildContext& ctx, const Json& d)
{
    const std::string family = required(d, "family").get<std::string>();
    const Json& sizeField = required(d, "size");
    const std::string size = sizeField.is_string() ? sizeField.get<std::string>() : sizeField.dump();
    const auto sizeError = [&](const std::vector<std::string>& sizes) {
        std::string list;
        for (const auto& s : sizes)
            list += (list.empty() ? "" : ", ") + s;
        return FeatureError("'size': no " + family + " in size " + size + " (" + list + ")");
    };
    const auto lengthOf = [&] {
        const double l = ctx.length(required(d, "length"));
        if (l <= 0)
            throw FeatureError("'length' must be above zero");
        return l;
    };
    const bool cutting = hasCut(d);
    const Json opts = cutOptions(d);

    if (family == "socket_head_screw" || family == "button_head_screw" || family == "flat_head_screw" || family == "hex_bolt") {
        const Table& table = family == "socket_head_screw" ? socketScrews() : family == "button_head_screw" ? buttonScrews()
                           : family == "flat_head_screw"   ? flatScrews()   : hexBolts();
        const Screw* s = lookup(table, size);
        if (!s)
            throw sizeError(sizesOf(table));
        const double L = lengthOf();
        if (family == "socket_head_screw") {
            const TopoDS_Shape head = cut(cylinder(s->headD, 0, s->headH), hexPrism(s->socket, s->headH * 0.5, s->headH + 1));
            TopoDS_Shape part = unified(fuse(head, cylinder(s->d, -L, 0)));
            // In ISO 4762's counterbore: resting on its floor.
            double dd, p, cl, cbD, cbH;
            if (cutting && opts.value("counterbore", false) && metricHoleSize(size, dd, p, cl, cbD, cbH))
                part = moved(part, -cbH);
            return part;
        }
        if (family == "button_head_screw") {
            // A spherical cap: the sphere through the head's rim and its top.
            const double r = s->headD / 2, k = s->headH;
            const double R = (r * r + k * k) / (2 * k);
            const TopoDS_Shape sphere = BRepPrimAPI_MakeSphere(gp_Pnt(0, 0, k - R), R).Shape();
            TopoDS_Shape head = BRepAlgoAPI_Common(sphere, cylinder(s->headD, 0, k)).Shape();
            head = cut(head, hexPrism(s->socket, k * 0.4, k + 1));
            TopoDS_Shape part = unified(fuse(head, cylinder(s->d, -L, 0)));
            // In its counterbore (buttonCounterbore): resting on its floor, as a socket head in ISO 4762's.
            if (cutting && opts.value("counterbore", false))
                part = moved(part, -buttonCounterbore(*s).second);
            return part;
        }
        if (family == "flat_head_screw") {
            const double k = (s->headD - s->d) / 2;   // a 90 degree head
            if (L <= k)
                {
                char buf[160];
                std::snprintf(buf, sizeof buf, "'length': a flat head screw's length is overall, its head included: longer than the head's %g mm", k);
                throw FeatureError(buf);
            }
            TopoDS_Shape head = BRepPrimAPI_MakeCone(gp_Ax2(gp_Pnt(0, 0, -k), gp_Dir(0, 0, 1)), s->d / 2, s->headD / 2, k).Shape();
            head = cut(head, hexPrism(s->socket, -k * 0.7, 1));
            return unified(fuse(head, cylinder(s->d, -L, -k)));
        }
        return unified(fuse(hexPrism(s->socket, 0, s->headH), cylinder(s->d, -L, 0)));
    }
    if (family == "shoulder_screw") {
        const Shoulder* s = lookup(shoulderScrews(), size);
        if (!s)
            throw sizeError(sizesOf(shoulderScrews()));
        const double L = lengthOf();
        const double d = metricD(s->thread);
        const TopoDS_Shape head = cut(cylinder(s->dk, 0, s->k), hexPrism(s->s, s->k * 0.4, s->k + 1));
        return unified(fuse(fuse(head, cylinder(s->ds, -L, 0)), cylinder(d, -L - s->b, -L)));
    }
    if (family == "hex_nut") {
        const auto* n = lookup(hexNuts(), size);
        if (!n)
            throw sizeError(sizesOf(hexNuts()));
        const double d = metricD(size);
        return cut(hexPrism(n->first, 0, n->second), cylinder(d - pitchOf(d), -1, n->second + 1));
    }
    if (family == "washer") {
        const auto* w = lookup(washers(), size);
        if (!w)
            throw sizeError(sizesOf(washers()));
        return cut(cylinder((*w)[1], 0, (*w)[2]), cylinder((*w)[0], -1, (*w)[2] + 1));
    }
    if (family == "heat_set_insert") {
        const Insert* in = lookup(inserts(), size);
        if (!in)
            throw sizeError(sizesOf(inserts()));
        const double d = metricD(size);
        return cut(cylinder(in->outer, -in->length, 0), cylinder(d - pitchOf(d), -in->length - 1, 1));
    }
    if (family == "clinch_nut") {
        const Clinch* c = lookup(clinchNuts(), size);
        if (!c)
            throw sizeError(sizesOf(clinchNuts()));
        const Shank& sh = shankFor(ctx, d, c->shanks, 1);
        const double dd = metricD(size);
        return unified(cut(fuse(cylinder(c->head, 0, c->height), cylinder(c->shank, -sh.length, 0)),
                           cylinder(dd - pitchOf(dd), -sh.length - 1, c->height + 1)));
    }
    if (family == "flush_clinch_nut") {
        const Clinch* c = lookup(flushClinchNuts(), size);
        if (!c)
            throw sizeError(sizesOf(flushClinchNuts()));
        const Shank& sh = shankFor(ctx, d, c->shanks, 0);
        const double dd = metricD(size);
        return cut(cylinder(c->shank, -sh.length, 0), cylinder(dd - pitchOf(dd), -sh.length - 1, 1));
    }
    if (family == "standoff" || family == "male_female_standoff") {
        const Standoff* s = lookup(standoffs(), size);
        if (!s)
            throw sizeError(sizesOf(standoffs()));
        const double L = lengthOf();
        const double dd = metricD(size), minor = dd - pitchOf(dd);
        if (family == "standoff")
            return cut(hexPrism(s->acrossFlats, 0, L), cylinder(minor, -1, L + 1));
        const double depth = std::min(L - 0.5, 2.5 * dd);   // its female thread, from the top
        TopoDS_Shape body = hexPrism(s->acrossFlats, 0, L);
        if (depth > 0)
            body = cut(body, cylinder(minor, L - depth, L + 1));
        return unified(fuse(body, cylinder(dd, -s->stud, 0)));
    }
    if (family == "ball_bearing" || family == "flanged_bearing") {
        const auto [base, shielded] = bearingSize(size);
        const auto& table = family == "ball_bearing" ? ballBearings() : flangedBearings();
        const Bearing* b = lookup(table, base);
        if (!b)
            throw sizeError(sizesOf(table));
        const double B = shielded ? b->Bshielded : b->B;
        if (family == "ball_bearing")
            return bearingRings(b->d, b->D, B, cutting ? -B : 0);
        // The flange's underside on the plane, the body below it.
        const double fw = shielded ? b->flangeWshielded : b->flangeW;
        const TopoDS_Shape flange = cut(cylinder(b->flangeD, B - fw, B), cylinder(b->D - 0.01, B - fw - 1, B + 1));
        return moved(unified(fuse(bearingRings(b->d, b->D, B, 0), flange)), -(B - fw));
    }
    if (family == "dowel_pin") {
        const double dia = std::atof(size.c_str() + (size[0] == 'M' ? 1 : 0));
        if (!(dia > 0))
            throw sizeError(dowelSizes());
        return cylinder(dia, -lengthOf(), 0);
    }
    throw FeatureError("'family' must be one of " + familyList());
}

gp_Ax3 standardPartFrame(BuildContext& ctx, const Json& d)
{
    gp_Ax3 frame(gp_Pnt(0, 0, 0), gp_Dir(0, 0, 1), gp_Dir(1, 0, 0));
    if (d.contains("plane") && !d["plane"].is_null())
        frame = ctx.plane(d["plane"]);
    if (d.contains("center") && d["center"].is_array() && d["center"].size() == 2)
        frame.Translate(gp_Vec(frame.XDirection()) * ctx.length(d["center"][0]) + gp_Vec(frame.YDirection()) * ctx.length(d["center"][1]));
    if (d.contains("at") && !d["at"].is_null()) {
        const gp_Pnt p = ctx.point(d["at"], "at");
        const gp_Vec n(frame.Direction());
        const gp_Vec v(frame.Location(), p);
        frame.SetLocation(frame.Location().Translated(v - n * v.Dot(n)));
    }
    if (d.contains("rotation") && !d["rotation"].is_null())
        frame.Rotate(gp_Ax1(frame.Location(), frame.Direction()), ctx.angle(d["rotation"]));
    return frame;
}

Json standardPartHole(BuildContext& ctx, const Json& d, const std::string& partId)
{
    if (!hasCut(d))
        return Json();
    const Json c = cutOptions(d);
    const std::string family = required(d, "family").get<std::string>();
    const Json& sizeField = required(d, "size");
    const std::string size = sizeField.is_string() ? sizeField.get<std::string>() : sizeField.dump();
    const std::string fit = c.value("fit", std::string("normal"));
    if (fit != "close" && fit != "normal" && fit != "loose")
        throw FeatureError("'cut': 'fit' must be close, normal or loose");
    const double extra = c.contains("clearance") && !c["clearance"].is_null() ? ctx.length(c["clearance"]) : 0.0;
    const auto lengthOf = [&] { return ctx.length(required(d, "length")); };

    Json h = {{"tip", "flat"}, {"fit", fit}};
    double depth = 0;   // 0: through all
    const auto clearance = [&](const std::string& metric) {
        const std::string hole = c.value("hole", std::string("clearance"));
        if (hole != "clearance" && hole != "tapped")
            throw FeatureError("'cut': 'hole' must be clearance or tapped");
        h["size"] = metric;
        h["tap"] = hole;
        h["type"] = "simple";
    };
    if (family == "socket_head_screw" || family == "button_head_screw" || family == "hex_bolt") {
        clearance(size);
        depth = lengthOf();
        double dd, p, cl, cbD, cbH;
        if (family == "socket_head_screw" && c.value("counterbore", false)) {
            if (!metricHoleSize(size, dd, p, cl, cbD, cbH))
                throw FeatureError("'cut': no counterbore for " + size);
            h["type"] = "counterbore";
            depth += cbH;
        } else if (family == "button_head_screw" && c.value("counterbore", false)) {
            const Screw* s = lookup(buttonScrews(), size);
            if (!s)
                return Json();
            const auto [cd, ch] = buttonCounterbore(*s);
            h["type"] = "counterbore";
            h["cbore_diameter"] = cd + extra;
            h["cbore_depth"] = ch;
            depth += ch;
        }
    } else if (family == "flat_head_screw") {
        const Screw* s = lookup(flatScrews(), size);
        if (!s)
            return Json();
        clearance(size);
        h["type"] = "countersink";
        h["csink_diameter"] = s->headD + extra;
        h["csink_angle"] = "90 deg";
        depth = lengthOf();
    } else if (family == "shoulder_screw") {
        const Shoulder* s = lookup(shoulderScrews(), size);
        if (!s)
            return Json();
        const std::string hole = c.value("hole", std::string("tapped"));
        h["size"] = s->thread;
        h["tap"] = hole;
        h["type"] = "counterbore";
        const double slip = fit == "close" ? 0.05 : fit == "loose" ? 0.2 : 0.1;
        h["cbore_diameter"] = s->ds + slip + extra;
        h["cbore_depth"] = lengthOf();
        depth = lengthOf() + s->b;
    } else if (family == "hex_nut" || family == "washer" || family == "standoff") {
        clearance(size);
    } else if (family == "male_female_standoff") {
        const Standoff* s = lookup(standoffs(), size);
        if (!s)
            return Json();
        clearance(size);
        depth = s->stud;
    } else if (family == "heat_set_insert") {
        const Insert* in = lookup(inserts(), size);
        if (!in)
            return Json();
        h["type"] = "simple";
        h["diameter"] = in->hole + extra;
        depth = in->length + 1.0;   // room below it for what melts in
    } else if (family == "clinch_nut" || family == "flush_clinch_nut") {
        const Clinch* cn = lookup(family == "clinch_nut" ? clinchNuts() : flushClinchNuts(), size);
        if (!cn)
            return Json();
        h["type"] = "simple";
        h["diameter"] = cn->hole + extra;
        if (d.contains("sheet") && !d["sheet"].is_null())
            depth = ctx.length(d["sheet"]);
    } else if (family == "ball_bearing" || family == "flanged_bearing") {
        const auto [base, shielded] = bearingSize(size);
        const Bearing* b = lookup(family == "ball_bearing" ? ballBearings() : flangedBearings(), base);
        if (!b)
            return Json();
        const double B = shielded ? b->Bshielded : b->B;
        h["type"] = "simple";
        h["diameter"] = b->D + extra;
        depth = family == "ball_bearing" ? B : B - (shielded ? b->flangeWshielded : b->flangeW);
    } else if (family == "dowel_pin") {
        h["type"] = "simple";
        h["diameter"] = std::atof(size.c_str() + (size[0] == 'M' ? 1 : 0)) + extra;
        depth = lengthOf();
    } else {
        return Json();
    }
    if (h.contains("diameter"))
        h.erase("fit");
    if (c.contains("depth") && !c["depth"].is_null()) {
        if (c["depth"].is_string() && c["depth"] == "all")
            depth = 0;
        else
            depth = ctx.length(c["depth"]);
    }
    if (depth > 0)
        h["depth"] = depth;
    else
        h["extent"] = "all";

    // Into: what it's given, else every solid of the component it's in but the part's own.
    if (c.contains("bodies") && c["bodies"].is_array() && !c["bodies"].empty()) {
        h["bodies"] = c["bodies"];
    } else {
        Json ids = Json::array();
        for (const auto& b : ctx.state.bodies)
            if (ctx.owns(*b) && b->createdBy != partId && !cc::kernel::isMeshShape(b->shape) && !b->isSurface())
                ids.push_back(b->id);
        h["bodies"] = ids;
    }
    return h;
}

} // namespace cc::doc::features

namespace cc::doc {

Json standardPartCatalog()
{
    using namespace features;
    const auto entry = [](const char* label, std::vector<std::string> sizes, bool length, const char* cut, const char* seat,
                          const char* source) {
        return Json{{"label", label}, {"sizes", sizes}, {"length", length}, {"cut", cut}, {"seat", seat}, {"source", source}};
    };
    const auto names = [](const Table& t) {
        std::vector<std::string> out;
        for (const auto& kv : t)
            out.push_back(kv.first);
        return out;
    };
    Json out = Json::object();
    out["socket_head_screw"] = entry("Socket Head Screw", names(socketScrews()), true,
                                     "clearance hole (ISO 273), or counterbored (ISO 4762's) with cut={'counterbore': True}",
                                     "head on the plane", "ISO 4762");
    out["button_head_screw"] = entry("Button Head Screw", names(buttonScrews()), true,
                                     "clearance hole (ISO 273), or counterbored (head + 1 mm, k + 0.4) with cut={'counterbore': True}",
                                     "head on the plane",
                                     "ISO 7380-1 (M2, M2.5: suppliers')");
    out["flat_head_screw"] = entry("Flat Head Screw", names(flatScrews()), true, "90 degree countersink and clearance hole",
                                   "head flush with the plane", "ISO 10642 (M1.6-M2.5: ISO 2009 heads)");
    out["hex_bolt"] = entry("Hex Bolt", names(hexBolts()), true, "clearance hole (ISO 273)", "head on the plane", "ISO 4017");
    out["shoulder_screw"] = entry("Shoulder Screw", sizesOf(shoulderScrews()), true,
                                  "shoulder bore (d + 0.1) the shoulder's length, tapped (cosmetic thread) for the thread",
                                  "head on the plane", "ISO 7379 (4, 5, 6, 12: suppliers')");
    out["shoulder_screw"]["length_label"] = "Shoulder Length";
    out["hex_nut"] = entry("Hex Nut", sizesOf(hexNuts()), false, "clearance hole (ISO 273), through", "on the plane", "ISO 4032");
    out["washer"] = entry("Washer", sizesOf(washers()), false, "clearance hole (ISO 273), through", "on the plane", "ISO 7089");
    out["heat_set_insert"] = entry("Heat-Set Insert", sizesOf(inserts()), false, "its bore (catalogue hole), its length + 1 mm deep",
                                   "seated, top flush", "CNC Kitchen standard series");
    out["clinch_nut"] = entry("Clinch Nut (S / CLS)", sizesOf(clinchNuts()), false, "the mounting hole (e.g. M3: 4.22), through the sheet",
                              "head on the sheet", "PEM bulletin CL, types S / CLS");
    out["clinch_nut"]["sheet"] = true;
    out["flush_clinch_nut"] = entry("Flush Clinch Nut (F)", sizesOf(flushClinchNuts()), false, "the mounting hole (e.g. M3: 4.37), through the sheet",
                                    "seated, flush", "PEM PEMSERT type F");
    out["flush_clinch_nut"]["sheet"] = true;
    out["standoff"] = entry("Standoff (F-F)", sizesOf(standoffs()), true, "clearance hole (ISO 273), through", "standing on the plane",
                            "Würth WA-SSTII, Harwin");
    out["male_female_standoff"] = entry("Standoff (M-F)", sizesOf(standoffs()), true, "clearance hole for its stud", "standing on the plane, stud down",
                                        "Würth WA-SSTIE, Harwin");
    out["ball_bearing"] = entry("Ball Bearing", sizesOf(ballBearings()), false, "its seat: the outer diameter, its width deep",
                                "on the plane; with a cut, sunk in its seat", "NSK / NMB-Minebea");
    out["ball_bearing"]["shielded"] = true;
    out["flanged_bearing"] = entry("Flanged Bearing", sizesOf(flangedBearings()), false, "its seat: the outer diameter, to the flange",
                                   "flange on the plane, body below", "NSK / NMB-Minebea");
    out["flanged_bearing"]["shielded"] = true;
    out["dowel_pin"] = entry("Dowel Pin", dowelSizes(), true, "its bore, its length deep", "below the plane", "ISO 8734");
    for (auto it = out.begin(); it != out.end(); ++it)
        if (!it->contains("length_label"))
            (*it)["length_label"] = "Length";
    return out;
}

} // namespace cc::doc
