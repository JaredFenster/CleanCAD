#pragma once
#include "cc/doc/Regen.h"
namespace cc::doc {
Json compareDefinitions(const Definition& before, const Definition& after);
// Geometry and definitions at captured poses; no live movement or document writes.
Json compareModels(const RegenResult& before, const RegenResult& after);
}
