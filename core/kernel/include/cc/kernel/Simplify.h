#pragma once

// A bought part made light for an assembly (import_file / insert_design / an assembly STEP's simplify=): what can't be seen
// from outside goes, and the small detail on what's left. A detailed vendor model (a servo: a thousand faces, modelled M2
// threads, the motor inside its case) makes every rebuild, mesh and clash check of the assembly it sits in slow, for detail
// nobody looks at there. The full model is kept elsewhere (the part's "Full" configuration, or the inserted file itself).
//
//   Hidden bodies: a body no ray from outside reaches (cast from points on it in 26 directions, past it, against the other
//   bodies' triangles): the rotor in its can, the board in its case. A body seen through a gap stays.
//   Modelled threads (first): each run found whole (cylinder strips with winding edges, and the narrow faces next to them
//   within ~30% of that radius) and filled by one fuse of the ring between its roots and crests: a screw's at its major
//   diameter, a nut's / insert's at its minor; kept as it was if that isn't one valid solid, or takes material away, or adds
//   more than its ring holds or threadVolumeMax of the body (the grooves' own volume isn't held to maxVolumeChange: filling
//   them always adds: an M2 x 4 screw 7 %)
//   Small detail (OCCT's defeaturing, BRepAlgoAPI_Defeaturing: the faces taken out, their neighbours extended to close the
//   gap): rounds of radius up to filletMax (cylinder / torus / sphere faces that aren't a whole turn), holes of diameter up
//   to holeMax (a whole turn, concave), modelled threads (helical faces: free-form faces whose normals turn about one axis,
//   or many narrow faces round one), faces under faceArea. Tried all at once, then a connected group at a time; a group
//   whose removal fails, leaves no single valid solid, or changes the volume by more than maxVolumeChange is left as it was.
//   Each body has `seconds` at most in each pass (OCCT's progress break), then is kept as far as it got. Each pass has its own
//   `totalSeconds` (the threads, then the detail; the hidden bodies' rays aren't counted against either): past it, the bodies
//   left keep their threads / their rounds and small faces (said in the notes).

#include <TopoDS_Shape.hxx>

#include <string>
#include <vector>

namespace cc::kernel {

struct SimplifyOptions {
    bool hidden = true;              // bodies not seen from outside dropped
    bool detail = true;              // the faces below taken out (false: hidden bodies only)
    double filletMax = 1.0;          // mm: rounds up to this radius (0: none)
    double holeMax = 0;              // mm: holes up to this diameter (0: none)
    bool threads = true;             // modelled threads
    double faceArea = 0.05;          // mm²: faces smaller than this (0: none)
    double maxVolumeChange = 0.05;   // a removal that changes a body's volume more than this fraction is refused
    double threadVolumeMax = 0.15;   // a thread run's fill (grooves always add) adding more than this fraction of the body: refused
    double seconds = 5;              // per body (a vendor case's hundreds of failing groups ate 20 s each)
    double totalSeconds = 60;        // each pass's (threads, detail): past it, the bodies left keep what that pass takes
};

struct SimplifyReport {
    int bodiesIn = 0, bodiesOut = 0, hidden = 0;   // hidden: dropped as unseen
    int facesIn = 0, facesOut = 0;                  // over every body in / out
    int removedFillets = 0, removedHoles = 0, removedThreads = 0, removedSmall = 0;   // faces taken out, by why
    int groupsFailed = 0;                           // groups left as they were
    double ms = 0;
    std::vector<std::string> notes;
};

// The bodies simplified in place; keep[i] false for a body dropped (hidden). Meshes and open shells are kept as they are.
SimplifyReport simplifyBodies(std::vector<TopoDS_Shape>& bodies, std::vector<char>& keep, const SimplifyOptions& options = {});

// One body's faces taken out (as above, no hidden test): the body after. `report` adds up what was done.
TopoDS_Shape simplifyBody(const TopoDS_Shape& body, const SimplifyOptions& options, SimplifyReport& report);

} // namespace cc::kernel
