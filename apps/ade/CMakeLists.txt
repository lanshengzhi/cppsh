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

# Embed precompiled QJSB ADE bundle when present at build time; otherwise fall back
# to loading examples/ade/dist/{app.qjsb,app.js} from disk at runtime.
set(CPPSH_ADE_BUNDLE_QJSB "${CMAKE_SOURCE_DIR}/examples/ade/dist/app.qjsb")
set(CPPSH_ADE_EMBEDDED_CPP "${CMAKE_CURRENT_BINARY_DIR}/generated/embedded_bundle.cpp")
if(EXISTS "${CPPSH_ADE_BUNDLE_QJSB}")
  add_custom_command(
    OUTPUT "${CPPSH_ADE_EMBEDDED_CPP}"
    COMMAND "${CMAKE_COMMAND}"
      -DINPUT_FILE=${CPPSH_ADE_BUNDLE_QJSB}
      -DOUTPUT_FILE=${CPPSH_ADE_EMBEDDED_CPP}
      -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_qjsb.cmake"
    DEPENDS "${CPPSH_ADE_BUNDLE_QJSB}" "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_qjsb.cmake"
    VERBATIM
  )
  set(CPPSH_ADE_HAS_EMBEDDED_BUNDLE 1)
else()
  file(WRITE "${CPPSH_ADE_EMBEDDED_CPP}"
    "// No QJSB bundle present at configure time.\n"
    "#include <cstddef>\n#include <cstdint>\n"
    "namespace cppsh::ade {\n"
    "extern const uint8_t kEmbeddedAdeBundle[];\n"
    "extern const std::size_t kEmbeddedAdeBundleSize;\n"
    "const uint8_t kEmbeddedAdeBundle[] = {};\n"
    "const std::size_t kEmbeddedAdeBundleSize = 0;\n"
    "}  // namespace cppsh::ade\n")
  set(CPPSH_ADE_HAS_EMBEDDED_BUNDLE 0)
endif()

set(CPPSH_ADE_APP_SOURCES
  src/main.cpp
  "${CPPSH_ADE_EMBEDDED_CPP}"
)
if(VTERM_FOUND)
  list(APPEND CPPSH_ADE_APP_SOURCES src/terminal_widget.cpp)
endif()

add_executable(cppsh-ade
  ${CPPSH_ADE_APP_SOURCES}
)

target_compile_definitions(cppsh-ade PRIVATE
  CPPSH_ADE_HAS_EMBEDDED_BUNDLE=${CPPSH_ADE_HAS_EMBEDDED_BUNDLE}
)

target_link_libraries(cppsh-ade
  PRIVATE
    cppsh::ade_host
    cppsh::platform_linux
    cppsh_project_options
)
