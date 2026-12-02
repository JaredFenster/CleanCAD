find_package(nlohmann_json CONFIG REQUIRED)
find_package(miniz CONFIG REQUIRED)

add_library(cc_doc
  src/Expression.cpp
  src/Parameters.cpp
  src/Model.cpp
  src/Feature.cpp
  src/Definition.cpp
  src/Regen.cpp
  src/Progress.cpp
  src/Document.cpp
  src/ChangeReview.cpp
  src/RepairGuide.cpp
  src/DesignChecks.cpp
  src/AssemblyOverview.cpp
  src/Dependencies.cpp
  src/MainThread.cpp
  src/AgentReservations.cpp
  src/Describe.cpp
  src/Interference.cpp
  src/Measure.cpp
  src/Materials.cpp
  src/Appearance.cpp
  src/Contact.cpp
  src/Section.cpp
  src/Naming.cpp
  src/Assembly.cpp
  src/AssemblyOps.cpp
  src/Drawing2D.cpp
  src/Exchange.cpp
  src/Project.cpp
  src/StateFile.cpp
  src/PartTree.cpp
  src/Sheet.cpp
  src/features/BaseFeature.cpp
  src/features/MeshFeatures.cpp
  src/features/Surface.cpp
  src/features/SheetMetal.cpp
  src/features/SheetCheck.cpp
  src/features/Weldment.cpp
  src/features/Picture.cpp
  src/features/StandardParts.cpp
  src/features/Primitive.cpp
  src/features/Enclosure.cpp
  src/features/AdvancedSurfaces.cpp
  src/features/ShapeTools.cpp
  src/features/AdvancedPatterns.cpp
  src/features/Curves.cpp
  src/features/SketchPierce.cpp
  src/features/ProjectedCurve.cpp
  src/features/Tendon.cpp
  src/features/Deformation.cpp
  src/features/Gear.cpp
  src/MirrorComponent.cpp
  src/features/Common.cpp
  src/features/Plane.cpp
  src/features/Sketch.cpp
  src/features/SketchData.cpp
  src/features/SketchMake.cpp
  src/features/SketchProject.cpp
  src/features/SketchProjectLegacy.cpp
  src/features/ProjectCurves.cpp
  src/features/Extrude.cpp
  src/features/Fillet.cpp
  src/features/Hole.cpp
  src/features/Sweep.cpp
  src/features/GuidedLoft.cpp
  src/features/LoftNetwork.cpp
  src/features/Body.cpp
  src/features/Face.cpp
  src/features/Rib.cpp
  src/features/AssemblyFeatures.cpp
)
add_library(cc::doc ALIAS cc_doc)
if(MSVC)
  # Where a kernel fault is caught (cc/kernel/Faults.h): the catching frame must see structured exceptions, which only /EHa code
  # does. Regen catches feature builds, Sweep tries another face sweep, and Interference reports a failed pair.
  set_source_files_properties(src/Regen.cpp src/features/Sweep.cpp src/Interference.cpp PROPERTIES COMPILE_OPTIONS "/EHa")
endif()
add_dependencies(cc_doc cleancad-guard)   # features run fragile ops in it
target_include_directories(cc_doc PUBLIC include PRIVATE src)
target_link_libraries(cc_doc
  PUBLIC cc::kernel cc::sketch cc::assembly cc::occt nlohmann_json::nlohmann_json
  PRIVATE miniz::miniz spdlog::spdlog)
if(NOT WIN32)
  find_package(Threads REQUIRED)
  target_link_libraries(cc_doc PUBLIC Threads::Threads)
endif()
