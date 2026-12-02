// cleancad-guard: runs fragile kernel ops (fillet, chamfer, shell, booleans) for CleanCAD, so an
// OCCT crash kills this process instead of the app (see cc/kernel/Ops.h).
#include "cc/kernel/Ops.h"

int main() { return cc::kernel::guardMain(); }
