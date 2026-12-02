if(TARGET cc_ui)
  # A C++ plugin for tests/app/addins_ui.py: nothing but the plugin header.
  add_library(hello_plugin MODULE plugin/hello_plugin.cpp)
  target_include_directories(hello_plugin PRIVATE ${PROJECT_SOURCE_DIR}/ui/include)
endif()

add_executable(cc_tests
  test_kernel.cpp
  test_expression.cpp
  test_parameters.cpp
  test_document.cpp
  test_pick.cpp
  test_camera.cpp
  test_mesh.cpp
  test_sketch.cpp
  test_naming.cpp
  test_assembly.cpp
  test_project.cpp
  test_proximity.cpp
  test_outer_wire.cpp
  test_appearance.cpp
  test_loft_network.cpp
  test_fillet_shell.cpp
)
target_link_libraries(cc_tests PRIVATE cc::kernel cc::sketch cc::assembly cc::doc Catch2::Catch2WithMain)
# (test_project.cpp: the projection's own header, inside the doc library)
target_include_directories(cc_tests PRIVATE ${PROJECT_SOURCE_DIR}/core/doc/src)
# (Fixtures under tests/parts: test_outer_wire.cpp reads one.)
target_compile_definitions(cc_tests PRIVATE CC_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
if(CC_BUILD_APP)
  target_link_libraries(cc_tests PRIVATE cc::render)   # Scene picking (no GPU needed)
  # Test discovery runs the tests: on Windows the Qt DLLs must be deployed (by the app) first.
  add_dependencies(cc_tests cleancad)
endif()
include(Catch)
catch_discover_tests(cc_tests)

if(WIN32)
  # A kernel fault caught (cc/kernel/Faults.h): its own program, Catch2 takes hardware faults first.
  add_executable(cc_fault_check fault_check.cpp)
  target_link_libraries(cc_fault_check PRIVATE cc::kernel cc::doc)
  target_compile_options(cc_fault_check PRIVATE /EHa)   # (it catches the fault itself too)
  if(CC_BUILD_APP)
    add_dependencies(cc_fault_check cleancad)
  endif()
  add_test(NAME "a kernel fault turns the feature red, not the app off" COMMAND cc_fault_check)
endif()

if(TARGET cc_ui)
  # The drawn icons: offscreen, no window.
  add_executable(cc_keybinding_tests test_keybindings.cpp)
  target_link_libraries(cc_keybinding_tests PRIVATE cc::ui Catch2::Catch2WithMain)
  add_dependencies(cc_keybinding_tests cleancad)
  catch_discover_tests(cc_keybinding_tests PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
  add_executable(cc_icon_tests test_icons.cpp)
  target_link_libraries(cc_icon_tests PRIVATE cc::ui Catch2::Catch2WithMain)
  add_dependencies(cc_icon_tests cleancad)
  catch_discover_tests(cc_icon_tests PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
  # The theme's tokens against each other (WCAG contrast; the view's meanings fixed): tests/test_theme.cpp.
  add_executable(cc_theme_tests test_theme.cpp)
  target_link_libraries(cc_theme_tests PRIVATE cc::ui Catch2::Catch2WithMain)
  if(CC_BUILD_APP)
    add_dependencies(cc_theme_tests cleancad)
  endif()
  catch_discover_tests(cc_theme_tests)
endif()

if(WIN32 AND CC_PYTHON_EXECUTABLE)
  add_test(NAME spacemouse_logitech_reports
    COMMAND "${CC_PYTHON_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/test_spacemouse_logitech.py")
endif()
