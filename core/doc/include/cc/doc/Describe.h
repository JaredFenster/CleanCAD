#pragma once

// JSON summaries of a regeneration result, for the Python API, tests and UI panels.

#include "cc/doc/Regen.h"

namespace cc::doc {

// Parameter reads do not need a rebuild or body measurements. Also used by describe(), keeping its schema identical.
Json describeParameters(const Definition& def, const ParameterValues& values);
Json describeTimeline(const RegenResult& result);

// {"generation", "ms", "built", "errors",
//  "timeline": [{"id", "name", "type", "status", "messages", "ms", "cached", "suppressed"}],
//  "parameters": [{"name", "expression", "unit", "value", "text", "error", "comment", "user", "owner"}],
//  "bodies": [{"id", "name", "createdBy", "volume", "area", "bbox": [[x,y,z],[x,y,z]],
//              "solids", "faces", "edges"}],
//  "sketches": [{"id", "name", "curves", "profiles": [{"at": [u, v], "area", "depth"}]}],
//  "planes": [{"id", "name", "origin", "normal"}]}
Json describe(const RegenResult& r);

// describe(r).dump(), worked out once per result (kept on it): s.points, d.info() and every feature call's summary ask for it,
// often several times a change, and on a big part it's 100s of kB.
std::shared_ptr<const std::string> describeText(const RegenResult& r);
// What describe works out of a body's shape (volume, area, tight box, counts: worked out once a shape), as JSON to keep with
// it (cc/doc/StateFile.h), and put back for a shape read with it: an opened Mounts spent 16 s working them out again.
Json shapeFactsJson(const TopoDS_Shape& shape);
void seedShapeFacts(const TopoDS_Shape& shape, const Json& facts);

} // namespace cc::doc
