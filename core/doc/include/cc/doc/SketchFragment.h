#pragma once
#include "cc/doc/Feature.h"
#include "cc/sketch/Sketch.h"

namespace cc::doc::features {

// A clipboard fragment is a self-contained sketch.edit addition. Validate
// its local references before previewing it or passing it to the document.
sketch::Sketch parseSketchFragment(const Json& add);

} // namespace cc::doc::features
