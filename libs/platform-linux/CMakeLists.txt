add_library(cppsh_platform_linux STATIC
  src/pango_text.cpp
  src/svg_raster.cpp
  src/cppsh_view.cpp
  src/linux_desktop_services.cpp
  src/linux_app.cpp
)

add_library(cppsh::platform_linux ALIAS cppsh_platform_linux)

target_include_directories(cppsh_platform_linux PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(cppsh_platform_linux
  PUBLIC
    cppsh::engine
    PkgConfig::GTK4
    PkgConfig::PANGOCAIRO
    PkgConfig::RSVG
    cppsh_project_options
)
