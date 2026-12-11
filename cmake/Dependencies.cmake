include(FetchContent)

# Keep FetchContent downloads out of build/* so multiple presets share sources.
set(FETCHCONTENT_BASE_DIR "${CMAKE_SOURCE_DIR}/.cache/deps" CACHE PATH "")

# 1. QuickJS-ng
set(QJS_BUILD_CLI OFF CACHE BOOL "" FORCE)
set(QJS_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(QJS_BUILD_LIBC OFF CACHE BOOL "" FORCE)
set(QJS_ENABLE_ASAN OFF CACHE BOOL "" FORCE)
set(QJS_ENABLE_UBSAN OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
  quickjs_ng
  GIT_REPOSITORY https://github.com/quickjs-ng/quickjs.git
  GIT_TAG v0.18.0
  GIT_SHALLOW TRUE
)

# 2. Meta Yoga (Flexbox layout engine)
set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
  yoga
  GIT_REPOSITORY https://github.com/facebook/yoga.git
  GIT_TAG v3.2.2
  GIT_SHALLOW TRUE
  SOURCE_SUBDIR yoga
)

# 3. doctest (C++ testing framework)
set(DOCTEST_WITH_TESTS OFF CACHE BOOL "" FORCE)
set(DOCTEST_WITH_MAIN_IN_STATIC_LIB OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
  doctest
  GIT_REPOSITORY https://github.com/doctest/doctest.git
  GIT_TAG v2.5.3
  GIT_SHALLOW TRUE
)

FetchContent_MakeAvailable(quickjs_ng yoga doctest)
target_include_directories(yogacore PUBLIC "${yoga_SOURCE_DIR}")

# Suppress warnings from third-party headers/sources
if(TARGET qjs)
  target_compile_options(qjs PRIVATE -w)
endif()
if(TARGET yogacore)
  target_compile_options(yogacore PRIVATE -w)
endif()
