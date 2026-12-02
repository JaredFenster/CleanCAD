# One interface target for the OCCT toolkits CleanCAD uses.
add_library(cc_occt INTERFACE)
add_library(cc::occt ALIAS cc_occt)
target_link_libraries(cc_occt INTERFACE ${OpenCASCADE_LIBRARIES})
target_include_directories(cc_occt SYSTEM INTERFACE ${OpenCASCADE_INCLUDE_DIR})
