add_library(cppsh_core STATIC
  src/types.cpp
  src/text.cpp
  src/reactive.cpp
  src/animation.cpp
  src/transition.cpp
  src/keymap.cpp
  src/input_editor.cpp
  src/core.cpp
)

add_library(cppsh::core ALIAS cppsh_core)

target_include_directories(cppsh_core PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(cppsh_core
  PUBLIC
    cppsh_project_options
  PRIVATE
    yogacore
)
