qt_add_executable(cleancad main.cpp)
target_compile_definitions(cleancad PRIVATE CC_APP_VERSION="${PROJECT_VERSION}")
set_target_properties(cleancad PROPERTIES WIN32_EXECUTABLE OFF)  # keep a console for logs (for now)
target_link_libraries(cleancad PRIVATE cc::ui cc::render cc::kernel cc::doc cc::pyembed spdlog::spdlog)

# The logo (app/logo, drawn by scripts/make_logo.py): the windows' icon from the resources, the .exe's from the .rc.
qt_add_resources(cleancad "cc_logo"
  PREFIX "/logo"
  BASE "${CMAKE_CURRENT_SOURCE_DIR}/logo"
  FILES
    logo/cleancad-16.png logo/cleancad-20.png logo/cleancad-24.png logo/cleancad-32.png logo/cleancad-40.png
    logo/cleancad-48.png logo/cleancad-64.png logo/cleancad-128.png logo/cleancad-256.png logo/cleancad-512.png
)
if(WIN32)
  target_sources(cleancad PRIVATE cleancad.rc)
endif()

# Shaders are compiled to .qsb (SPIR-V + GLSL + HLSL + MSL) and embedded as :/shaders/*.qsb
qt_add_shaders(cleancad "cc_shaders"
  PREFIX "/shaders"
  BASE "${PROJECT_SOURCE_DIR}/render/shaders"
  FILES
    ${PROJECT_SOURCE_DIR}/render/shaders/mesh.vert
    ${PROJECT_SOURCE_DIR}/render/shaders/batch.vert
    ${PROJECT_SOURCE_DIR}/render/shaders/mesh.frag
    ${PROJECT_SOURCE_DIR}/render/shaders/thread.vert
    ${PROJECT_SOURCE_DIR}/render/shaders/thread.frag
    ${PROJECT_SOURCE_DIR}/render/shaders/edge.vert
    ${PROJECT_SOURCE_DIR}/render/shaders/edge.frag
    ${PROJECT_SOURCE_DIR}/render/shaders/silhouette.vert
    ${PROJECT_SOURCE_DIR}/render/shaders/overlay.vert
    ${PROJECT_SOURCE_DIR}/render/shaders/overlay.frag
    ${PROJECT_SOURCE_DIR}/render/shaders/background.vert
    ${PROJECT_SOURCE_DIR}/render/shaders/background.frag
    ${PROJECT_SOURCE_DIR}/render/shaders/text.vert
    ${PROJECT_SOURCE_DIR}/render/shaders/text.frag
    ${PROJECT_SOURCE_DIR}/render/shaders/hud.frag
    ${PROJECT_SOURCE_DIR}/render/shaders/image.vert
    ${PROJECT_SOURCE_DIR}/render/shaders/image.frag
    ${PROJECT_SOURCE_DIR}/render/shaders/reference.vert
)
# texelFetch and integer attributes: GLSL 150 / ES 300 and up.
qt_add_shaders(cleancad "cc_shaders_texel"
  PREFIX "/shaders"
  BASE "${PROJECT_SOURCE_DIR}/render/shaders"
  GLSL "300es,150"
  HLSL 50
  MSL 12
  FILES
    ${PROJECT_SOURCE_DIR}/render/shaders/silhouette_clusters.vert
)

# Windows: the embedded interpreter's DLLs go next to the executable.
if(WIN32 AND CC_PYTHON_HOME)
  file(GLOB _py_dlls "${CC_PYTHON_HOME}/python3*.dll")
  foreach(_dll ${_py_dlls})
    add_custom_command(TARGET cleancad POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_if_different "${_dll}" "$<TARGET_FILE_DIR:cleancad>")
  endforeach()
endif()

# Windows: Qt's DLLs and plugins next to the executable, so it runs from anywhere (Explorer, WSL).
if(WIN32)
  get_target_property(_qmake Qt6::qmake IMPORTED_LOCATION)
  get_filename_component(_qt_bin "${_qmake}" DIRECTORY)
  add_custom_command(TARGET cleancad POST_BUILD
    COMMAND "${_qt_bin}/windeployqt.exe" --no-translations --no-system-d3d-compiler --no-opengl-sw
            --no-compiler-runtime "$<TARGET_FILE:cleancad>" > NUL
    # windeployqt brings only the platform plugin the app links (qwindows); headless runs (QT_QPA_PLATFORM=offscreen:
    # cc_icon_tests, UI tests) need qoffscreen too. Without it Qt stops on a "could not find the platform plugin" box,
    # which nobody sees from a remote or service session, and the run hangs.
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "${_qt_bin}/../plugins/platforms/qoffscreen$<$<CONFIG:Debug>:d>.dll"
            "$<TARGET_FILE_DIR:cleancad>/platforms/"
    COMMENT "Deploying Qt next to cleancad.exe")
endif()
