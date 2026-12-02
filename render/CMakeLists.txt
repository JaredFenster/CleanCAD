add_library(cc_render
  src/Camera.cpp
  src/Scene.cpp
  src/ViewWindow.cpp
  src/Viewport.cpp
  include/cc/render/ViewWindow.h
  include/cc/render/Viewport.h
  include/cc/render/Overlay.h
)
add_library(cc::render ALIAS cc_render)
target_include_directories(cc_render PUBLIC include)
target_link_libraries(cc_render PUBLIC Qt6::Gui Qt6::GuiPrivate Qt6::Widgets cc::kernel PRIVATE spdlog::spdlog)
