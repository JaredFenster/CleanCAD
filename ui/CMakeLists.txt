add_library(cc_ui
  src/SpaceMouse.cpp
  src/AgentTabBar.cpp
  src/AgentMarkup.cpp
  src/AppUpdate.cpp
  src/RecoveryManager.cpp
  src/ChangeReviewPanel.cpp
  src/GitPanel.cpp
  src/RepairGuidePanel.cpp
  src/DesignChecksPanel.cpp
  src/AssemblyOverviewPanel.cpp
  src/ActivityPanel.cpp
  src/AddinForm.cpp
  src/Browser.cpp
  src/Canvas.cpp
  src/CommandSearch.cpp
  src/KeyBindings.cpp
  src/KeyBindingsCatalog.cpp
  src/KeyBindingsPage.cpp
  src/MainWindow.cpp
  src/MainWindowAppearance.cpp
  src/MainWindowWorkspace.cpp
  src/MainWindowCommands.cpp
  src/MainWindowSelection.cpp
  src/MainWindowMeasure.cpp
  src/MainWindowScreenshot.cpp
  src/MarkingMenu.cpp
  src/ParametersDialog.cpp
  src/PreferencesDialog.cpp
  src/ViewTools.cpp
  src/AppearanceTools.cpp
  src/InspectTools.cpp
  src/JointJog.cpp
  src/ProjectPanel.cpp
  src/DrawingPanel.cpp
  src/Ribbon.cpp
  src/SketchEditor.cpp
  src/SketchClipboard.cpp
  src/SketchEditorInput.cpp
  src/SketchEditorMeasure.cpp
  src/FeatureDialog.cpp
  src/Theme.cpp
  src/Icons.cpp
  src/SketchStyle.cpp
  src/Timeline.cpp
  include/cc/ui/ActivityPanel.h
  include/cc/ui/AgentTabBar.h
  include/cc/ui/AgentMarkup.h
  include/cc/ui/AppUpdate.h
  include/cc/ui/RecoveryManager.h
  include/cc/ui/Browser.h
  include/cc/ui/Canvas.h
  include/cc/ui/CommandSearch.h
  include/cc/ui/KeyBindings.h
  include/cc/ui/MainWindow.h
  include/cc/ui/MarkingMenu.h
  include/cc/ui/ParametersDialog.h
  include/cc/ui/PreferencesDialog.h
  include/cc/ui/ViewTools.h
  include/cc/ui/InspectTools.h
  include/cc/ui/JointJog.h
  include/cc/ui/ProjectPanel.h
  include/cc/ui/DrawingPanel.h
  include/cc/ui/Plugin.h
  include/cc/ui/Ribbon.h
  include/cc/ui/SketchEditor.h
  include/cc/ui/FeatureDialog.h
  include/cc/ui/Theme.h
  include/cc/ui/Timeline.h
)
add_library(cc::ui ALIAS cc_ui)
# (MainWindow.cpp and FeatureDialog.cpp have more sections than an MSVC object holds by default)
if(MSVC)
  target_compile_options(cc_ui PRIVATE /bigobj)
endif()
target_include_directories(cc_ui PUBLIC include)
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/generated")
add_custom_target(cc_build_info
  COMMAND "${CMAKE_COMMAND}" "-DSOURCE_DIR=${PROJECT_SOURCE_DIR}" "-DBUILD_DIR=${CMAKE_BINARY_DIR}"
          "-DOUTPUT=${CMAKE_CURRENT_BINARY_DIR}/generated/BuildInfo.h" -P "${PROJECT_SOURCE_DIR}/cmake/build-info.cmake"
  BYPRODUCTS "${CMAKE_CURRENT_BINARY_DIR}/generated/BuildInfo.h")
add_dependencies(cc_ui cc_build_info)
target_include_directories(cc_ui PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_link_libraries(cc_ui PUBLIC Qt6::Widgets cc::render cc::kernel cc::doc PRIVATE spdlog::spdlog)

if(WIN32)
  file(TO_CMAKE_PATH "${CC_PYTHON_EXECUTABLE}" _input_python)
  target_compile_definitions(cc_ui PRIVATE CC_INPUT_PYTHON="${_input_python}")
endif()
qt_add_resources(cc_ui cc_spacemouse_input
  PREFIX "/spacemouse" BASE "${CMAKE_CURRENT_SOURCE_DIR}/input"
  FILES input/logitech_native.py input/logitech_worker.py input/LICENSE-spacemouse.txt)
