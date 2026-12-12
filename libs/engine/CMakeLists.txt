add_library(cppsh_engine STATIC
  src/http_curl.cpp
  src/ws_curl.cpp
  src/engine.cpp
)

add_library(cppsh::engine ALIAS cppsh_engine)

target_include_directories(cppsh_engine PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(cppsh_engine
  PUBLIC
    cppsh::core
    cppsh::js
    cppsh_project_options
  PRIVATE
    PkgConfig::CURL
)
