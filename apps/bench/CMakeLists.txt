add_executable(cppsh-bench
  src/main.cpp
)

target_link_libraries(cppsh-bench
  PRIVATE
    cppsh::platform_linux
    cppsh_project_options
)
