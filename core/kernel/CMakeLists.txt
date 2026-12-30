find_package(nlohmann_json CONFIG REQUIRED)
find_package(miniz CONFIG REQUIRED)

add_library(cc_kernel
  src/Exchange.cpp
  src/MeshOps.cpp
  src/SoftRender.cpp
  src/Tessellate.cpp
  src/DemoParts.cpp
  src/Pick.cpp
  src/Slice.cpp
  src/MeshCache.cpp
  src/Ops.cpp
  src/KnifeFillet.cpp
  src/JunctionFillet.cpp
  src/Guard.cpp
  src/Bounds.cpp
  src/Faults.cpp
  src/Query.cpp
  src/Simplify.cpp
  src/Proximity.cpp
)
add_library(cc::kernel ALIAS cc_kernel)
target_include_directories(cc_kernel PUBLIC include)
target_link_libraries(cc_kernel PUBLIC cc::occt nlohmann_json::nlohmann_json PRIVATE spdlog::spdlog miniz::miniz)

if(MSVC)
  # CMake's RelWithDebInfo defaults to /Ob1 (only explicitly inline functions). The numerical kernels use small local
  # vector helpers throughout their inner loops; allow the same automatic inlining as Release while retaining symbols.
  target_compile_options(cc_kernel PRIVATE $<$<CONFIG:RelWithDebInfo>:/Ob2>)
endif()

# The guard process (cc/kernel/Ops.h). The build tree's copy is found by its path; an installed
# one sits next to the executable.
add_executable(cleancad-guard guard/main.cpp)
target_link_libraries(cleancad-guard PRIVATE cc_kernel)
target_compile_definitions(cc_kernel PRIVATE CC_GUARD_EXE="$<TARGET_FILE:cleancad-guard>")
