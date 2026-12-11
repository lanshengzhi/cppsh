add_library(cppsh_js STATIC
  src/protocol.cpp
  src/runtime.cpp
)

add_library(cppsh::js ALIAS cppsh_js)

target_include_directories(cppsh_js PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(cppsh_js
  PUBLIC
    cppsh::core
    cppsh_project_options
  PRIVATE
    qjs
)
