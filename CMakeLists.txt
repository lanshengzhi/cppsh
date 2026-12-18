cmake_minimum_required(VERSION 3.28)
project(cppsh VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(CPPSH_ENABLE_ASAN "Enable AddressSanitizer and UndefinedBehaviorSanitizer" OFF)
option(CPPSH_ENABLE_CLANG_TIDY "Run clang-tidy static analysis during compilation" OFF)
option(CPPSH_BUILD_TESTS "Build doctest test suite" ON)

if(CPPSH_ENABLE_CLANG_TIDY)
  find_program(CLANG_TIDY_EXE NAMES clang-tidy REQUIRED)
  set(CMAKE_CXX_CLANG_TIDY "${CLANG_TIDY_EXE};-p=${CMAKE_BINARY_DIR}")
endif()

find_program(CCACHE_PROGRAM ccache)
if(CCACHE_PROGRAM)
  set(CMAKE_C_COMPILER_LAUNCHER "${CCACHE_PROGRAM}")
  set(CMAKE_CXX_COMPILER_LAUNCHER "${CCACHE_PROGRAM}")
endif()

find_package(PkgConfig REQUIRED)
pkg_check_modules(GTK4 REQUIRED IMPORTED_TARGET gtk4>=4.14)
pkg_check_modules(PANGOCAIRO REQUIRED IMPORTED_TARGET pangocairo)
pkg_check_modules(RSVG REQUIRED IMPORTED_TARGET librsvg-2.0)
pkg_check_modules(CURL REQUIRED IMPORTED_TARGET libcurl)

# Common compiler options for our own targets (not applied to third-party libs)
add_library(cppsh_project_options INTERFACE)
target_compile_options(cppsh_project_options INTERFACE
  -Wall -Wextra -Wpedantic -Wno-unused-parameter
  $<$<CONFIG:Release>:-flto=thin -fvisibility=hidden>
)
target_link_options(cppsh_project_options INTERFACE
  $<$<CONFIG:Release>:-flto=thin>
)
if(CPPSH_ENABLE_ASAN)
  target_compile_options(cppsh_project_options INTERFACE
    -fsanitize=address,undefined -fno-omit-frame-pointer
  )
  target_link_options(cppsh_project_options INTERFACE
    -fsanitize=address,undefined
  )
endif()

include(cmake/Dependencies.cmake)

add_subdirectory(libs/core)
add_subdirectory(libs/js)
add_subdirectory(libs/engine)
add_subdirectory(libs/platform-linux)
add_subdirectory(apps/host)
add_subdirectory(apps/embed-demo)
add_subdirectory(apps/ade)
add_subdirectory(apps/bench)

if(CPPSH_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
