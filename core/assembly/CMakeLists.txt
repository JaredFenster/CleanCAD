add_library(cc_assembly
  src/Solver.cpp
)
add_library(cc::assembly ALIAS cc_assembly)
target_include_directories(cc_assembly PUBLIC include)
target_link_libraries(cc_assembly PUBLIC Eigen3::Eigen)
