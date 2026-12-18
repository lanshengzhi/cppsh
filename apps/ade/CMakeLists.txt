# Domain-specific native modules for the Pike ADE host (kept out of cppsh core per ADR-0001).
find_package(PkgConfig QUIET)
if(PkgConfig_FOUND)
  pkg_check_modules(VTERM QUIET IMPORTED_TARGET vterm)
endif()

set(CPPSH_ADE_HOST_SOURCES
  src/host_pike.cpp
  src/host_git.cpp
  src/host_fs.cpp
  src/proc_runner.cpp
  src/worker_pool.cpp
)
if(VTERM_FOUND)
  list(APPEND CPPSH_ADE_HOST_SOURCES src/terminal_session.cpp)
endif()

add_library(cppsh_ade_host STATIC
  ${CPPSH_ADE_HOST_SOURCES}
)

add_library(cppsh::ade_host ALIAS cppsh_ade_host)

target_include_directories(cppsh_ade_host PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}/src"
)

target_link_libraries(cppsh_ade_host
  PUBLIC
    cppsh::engine
    cppsh_project_options
)
if(VTERM_FOUND)
  target_link_libraries(cppsh_ade_host PUBLIC PkgConfig::VTERM util)
  target_compile_definitions(cppsh_ade_host PUBLIC CPPSH_ADE_HAS_TERMINAL=1)
else()
  target_compile_definitions(cppsh_ade_host PUBLIC CPPSH_ADE_HAS_TERMINAL=0)
endif()

# Compile examples/ade/App.tsx -> QJSB Bundle and embed it as a C++ TAR array.
include("${CMAKE_SOURCE_DIR}/cmake/CppshApp.cmake")

add_executable(cppsh-ade
  src/main.cpp
)
cppsh_embed_app(
  TARGET cppsh-ade
  ENTRY "${CMAKE_SOURCE_DIR}/examples/ade/App.tsx"
  NAMESPACE "cppsh::ade"
  SYMBOL "kEmbeddedAdeBundle"
  WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}/examples/ade"
)
if(VTERM_FOUND)
  target_sources(cppsh-ade PRIVATE src/terminal_widget.cpp)
endif()

target_compile_definitions(cppsh-ade PRIVATE
  CPPSH_ADE_HAS_EMBEDDED_BUNDLE=1
)

target_link_libraries(cppsh-ade
  PRIVATE
    cppsh::ade_host
    cppsh::platform_linux
    cppsh::testing
    cppsh_project_options
)
