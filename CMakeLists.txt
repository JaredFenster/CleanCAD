cmake_minimum_required(VERSION 3.25)

project(CleanCAD VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)   # our static libs also go into the Python extension

option(CC_BUILD_TESTS "Build tests" ON)
option(CC_BUILD_APP "Build the Qt application" ON)

if(MSVC)
  add_compile_options(/W4 /permissive- /utf-8 /Zc:__cplusplus /MP
                      /wd4100 /wd4244 /wd4267 /wd4458)  # OCCT headers are noisy
  add_compile_definitions(NOMINMAX WIN32_LEAN_AND_MEAN _USE_MATH_DEFINES)
else()
  add_compile_options(-Wall -Wextra -Wno-unused-parameter)
endif()

find_package(OpenCASCADE CONFIG REQUIRED)
find_package(Eigen3 CONFIG REQUIRED)
find_package(spdlog CONFIG REQUIRED)

include(cmake/occt.cmake)

add_subdirectory(core/kernel)
add_subdirectory(core/sketch)
add_subdirectory(core/assembly)
add_subdirectory(core/doc)

option(CC_BUILD_PYTHON "Build the Python module and embed Python in the app" ON)
if(CC_BUILD_PYTHON)
  add_subdirectory(py)
endif()

if(CC_BUILD_APP)
  find_package(Qt6 6.8 REQUIRED COMPONENTS Core Gui GuiPrivate Widgets ShaderTools)
  qt_standard_project_setup()
  add_subdirectory(render)
  add_subdirectory(ui)
  add_subdirectory(app)
endif()

if(CC_BUILD_TESTS)
  find_package(Catch2 3 CONFIG REQUIRED)
  enable_testing()
  add_subdirectory(tests)
endif()
