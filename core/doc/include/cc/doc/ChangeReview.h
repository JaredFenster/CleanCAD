#pragma once
#include "cc/doc/Regen.h"
namespace cc::doc {
// Geometry and definitions at captured poses; no live movement or document writes.
Json compareModels(const RegenResult& before, const RegenResult& after);
}
