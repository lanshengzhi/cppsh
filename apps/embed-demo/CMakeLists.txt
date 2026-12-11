add_executable(cppsh-embed-demo
  src/main.cpp
)

target_link_libraries(cppsh-embed-demo
  PRIVATE
    cppsh::platform_linux
    cppsh_project_options
)
