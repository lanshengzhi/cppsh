add_executable(cppsh-host
  src/main.cpp
)

target_link_libraries(cppsh-host
  PRIVATE
    cppsh::platform_linux
    cppsh_project_options
)
