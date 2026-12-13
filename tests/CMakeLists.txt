add_executable(cppsh_tests
  test_main.cpp
  test_reactive.cpp
  test_animation.cpp
  test_core.cpp
  test_engine.cpp
  test_pointer_cursor.cpp
  test_web_globals.cpp
  test_rich_text_borders.cpp
  test_keyboard_focus.cpp
  test_websocket.cpp
  test_variable_list.cpp
  test_svg_icons.cpp
  test_desktop_services.cpp
  test_streaming_fetch.cpp
  test_multiline_input.cpp
  test_text_selection.cpp
  test_multi_engine_isolation.cpp
  test_host_events.cpp
  test_input_paste_window.cpp
  test_state_styles.cpp
  test_popover_menu.cpp
  test_selection_and_span.cpp
  test_scroll_and_measure.cpp
  test_visual_polish.cpp
  test_ade_host.cpp
  test_pike_host.cpp
)

target_link_libraries(cppsh_tests
  PRIVATE
    cppsh::platform_linux
    cppsh::ade_host
    doctest::doctest
    cppsh_project_options
)

add_test(NAME cppsh_tests COMMAND cppsh_tests)
