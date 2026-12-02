# Python: the `cleancad` package (pure Python, in py/cleancad) on top of `_cleancad`
# (py/src/module.cpp), built two ways from one source:
#   - _cleancad extension module, for `import cleancad` in any Python 3.12 (headless)
#   - cc_pyembed static library, linked into the app and registered as a builtin module
#
# Python comes from CC_PYTHON (a 3.12 interpreter or venv with nanobind installed), e.g.
#   -DCC_PYTHON=~/dev/cleancad-py/bin/python

set(Python_FIND_VIRTUALENV FIRST)
if(CC_PYTHON)
  set(Python_EXECUTABLE "${CC_PYTHON}")
endif()
find_package(Python 3.12 EXACT REQUIRED COMPONENTS Interpreter Development.Module Development.Embed)

execute_process(
  COMMAND "${Python_EXECUTABLE}" -m nanobind --cmake_dir
  OUTPUT_STRIP_TRAILING_WHITESPACE OUTPUT_VARIABLE nanobind_ROOT
  RESULT_VARIABLE nb_res)
if(NOT nb_res EQUAL 0)
  message(FATAL_ERROR "nanobind not found for ${Python_EXECUTABLE}: pip install nanobind")
endif()
find_package(nanobind CONFIG REQUIRED)

# Where the embedded interpreter finds its standard library, and the venv's packages (numpy, ...).
execute_process(
  COMMAND "${Python_EXECUTABLE}" -c "import sys, sysconfig; print(sys.base_prefix); print(sysconfig.get_paths()['purelib'])"
  OUTPUT_VARIABLE _py_paths OUTPUT_STRIP_TRAILING_WHITESPACE)
string(REPLACE "\n" ";" _py_paths "${_py_paths}")
list(GET _py_paths 0 CC_PYTHON_HOME)
list(GET _py_paths 1 CC_PYTHON_SITE)
file(TO_CMAKE_PATH "${CC_PYTHON_HOME}" CC_PYTHON_HOME)
file(TO_CMAKE_PATH "${CC_PYTHON_SITE}" CC_PYTHON_SITE)
message(STATUS "Embedded Python home: ${CC_PYTHON_HOME}")
message(STATUS "Embedded Python site-packages: ${CC_PYTHON_SITE}")

# Headless extension module, written next to the package so `cleancad` finds it.
nanobind_add_module(_cleancad NB_STATIC src/module.cpp)
target_include_directories(_cleancad PRIVATE include)
target_link_libraries(_cleancad PRIVATE cc::doc)
set_target_properties(_cleancad PROPERTIES LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/cleancad")

# Embedded: the same module compiled into a static library for the app.
nanobind_build_library(nanobind-static)
add_library(cc_pyembed STATIC src/module.cpp src/Embed.cpp)
add_library(cc::pyembed ALIAS cc_pyembed)
target_include_directories(cc_pyembed PUBLIC include)
target_link_libraries(cc_pyembed PUBLIC cc::doc Python::Python PRIVATE nanobind-static spdlog::spdlog)
nanobind_compile_options(cc_pyembed)
nanobind_link_options(cc_pyembed)
target_compile_definitions(cc_pyembed PRIVATE
  CC_PYTHON_HOME="${CC_PYTHON_HOME}"
  CC_PYTHON_SITE="${CC_PYTHON_SITE}"
  CC_PACKAGE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")

# Copy the pure-Python package next to the built extension, so the build dir is importable.
add_custom_target(cc_pypackage ALL
  COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/cleancad" "${CMAKE_CURRENT_BINARY_DIR}/cleancad"
  COMMAND ${CMAKE_COMMAND} -E copy_directory "${PROJECT_SOURCE_DIR}/addins" "${CMAKE_BINARY_DIR}/addins"
  COMMENT "Copying the cleancad package")
add_dependencies(_cleancad cc_pypackage)

set(CC_PYTHON_EXECUTABLE "${Python_EXECUTABLE}" PARENT_SCOPE)
set(CC_PYTHON_PATH "${CMAKE_CURRENT_BINARY_DIR}" PARENT_SCOPE)
set(CC_PYTHON_HOME "${CC_PYTHON_HOME}" PARENT_SCOPE)
