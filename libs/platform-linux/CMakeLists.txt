pkg_check_modules(FONTCONFIG REQUIRED IMPORTED_TARGET fontconfig)
pkg_check_modules(PANGOFT2 REQUIRED IMPORTED_TARGET pangoft2)

add_library(cppsh_platform_linux STATIC
  src/devtools.cpp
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
    PkgConfig::FONTCONFIG
    PkgConfig::PANGOFT2
    cppsh_project_options
)

# Optional X11 backend support for best-effort initial <Window x/y> positioning.
# Wayland intentionally ignores global window coordinates (compositor-owned placement).
pkg_check_modules(X11 IMPORTED_TARGET x11)
if(X11_FOUND)
  target_compile_definitions(cppsh_platform_linux PRIVATE CPPSH_HAVE_X11=1)
  target_link_libraries(cppsh_platform_linux PRIVATE PkgConfig::X11)
endif()
