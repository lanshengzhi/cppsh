add_library(cppsh_js STATIC
  src/animated.cpp
  src/desktop_js.cpp
  src/dom.cpp
  src/fetch.cpp
  src/list.cpp
  src/protocol.cpp
  src/reactive_js.cpp
  src/runtime.cpp
  src/testing_js.cpp
  src/web_api.cpp
  src/web_globals.cpp
  src/websocket.cpp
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
