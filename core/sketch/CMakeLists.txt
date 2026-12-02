add_library(cc_sketch
  src/Sketch.cpp
  src/CurveLength.cpp
  src/Solver.cpp
)
add_library(cc::sketch ALIAS cc_sketch)
target_include_directories(cc_sketch PUBLIC include)
target_link_libraries(cc_sketch PUBLIC Eigen3::Eigen)
