#pragma once

#include <TopoDS_Shape.hxx>

namespace cc::kernel {

// A filleted bracket with a boss and holes: exercises booleans, fillets, curved and planar faces.
// Built directly with OCCT; replaced by real documents in Phase 1.
TopoDS_Shape makeDemoBracket();

// Bracket variants for benchmarks: `variant` changes the plate size, boss, holes and fillets,
// so every variant is a genuinely different mesh.
TopoDS_Shape makeDemoBracketVariant(int variant);

} // namespace cc::kernel
