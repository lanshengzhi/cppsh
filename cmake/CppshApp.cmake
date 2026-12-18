# Embeds a compiled TSX app as a cppsh Bundle TAR C++ array on the given host target.
#
# cppsh_embed_app(
#   TARGET <target>
#   ENTRY <App.tsx>
#   [NAMESPACE <cpp_namespace>]     # default: cppsh::embedded
#   [SYMBOL <array_name>]           # default: kEmbeddedBundle (size symbol: <SYMBOL>Size)
#   [WORKING_DIRECTORY <dir>]       # root for relative fonts/assets
#   [FONTS <font files...>]
#   [ASSETS <asset files...>]
# )
function(cppsh_embed_app)
  cmake_parse_arguments(ARG "" "TARGET;ENTRY;NAMESPACE;SYMBOL;WORKING_DIRECTORY" "FONTS;ASSETS" ${ARGN})
  if(NOT ARG_TARGET OR NOT ARG_ENTRY)
    message(FATAL_ERROR "cppsh_embed_app requires TARGET and ENTRY")
  endif()
  if(NOT ARG_NAMESPACE)
    set(ARG_NAMESPACE "cppsh::embedded")
  endif()
  if(NOT ARG_SYMBOL)
    set(ARG_SYMBOL "kEmbeddedBundle")
  endif()
  if(NOT ARG_WORKING_DIRECTORY)
    get_filename_component(ARG_WORKING_DIRECTORY "${ARG_ENTRY}" DIRECTORY)
  endif()

  find_program(CPPSH_BUN_EXECUTABLE bun REQUIRED)
  set(host_arg "")
  if(TARGET cppsh-host)
    # Generator expression resolves the freshly built host even in clean/custom build trees.
    set(host_arg "--host" "$<TARGET_FILE:cppsh-host>")
  else()
    find_program(CPPSH_HOST_BINARY NAMES cppsh-host REQUIRED)
    set(host_arg "--host" "${CPPSH_HOST_BINARY}")
  endif()

  file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/generated")
  set(out_cpp "${CMAKE_CURRENT_BINARY_DIR}/generated/embedded_bundle_${ARG_SYMBOL}.cpp")
  set(extra_args "--tag" "${ARG_TARGET}_${ARG_SYMBOL}")
  set(dep_files "${ARG_ENTRY}")
  if(ARG_FONTS)
    list(JOIN ARG_FONTS ";" fonts_joined)
    list(APPEND extra_args "--fonts" "${fonts_joined}")
    list(APPEND dep_files ${ARG_FONTS})
  endif()
  if(ARG_ASSETS)
    list(JOIN ARG_ASSETS ";" assets_joined)
    list(APPEND extra_args "--assets" "${assets_joined}")
    list(APPEND dep_files ${ARG_ASSETS})
  endif()

  add_custom_command(
    OUTPUT "${out_cpp}"
    COMMAND "${CPPSH_BUN_EXECUTABLE}" run "${CMAKE_SOURCE_DIR}/tools/cli/pack_bundle.ts"
      --entry "${ARG_ENTRY}"
      --out "${out_cpp}"
      --namespace "${ARG_NAMESPACE}"
      --symbol "${ARG_SYMBOL}"
      --cwd "${ARG_WORKING_DIRECTORY}"
      ${host_arg}
      ${extra_args}
    DEPENDS
      ${dep_files}
      "${CMAKE_SOURCE_DIR}/tools/cli/pack_bundle.ts"
      "${CMAKE_SOURCE_DIR}/tools/cli/bundle.ts"
      "${CMAKE_SOURCE_DIR}/tools/compiler/compile.ts"
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
    COMMENT "Embedding cppsh Bundle for ${ARG_TARGET}"
    VERBATIM
  )
  target_sources(${ARG_TARGET} PRIVATE "${out_cpp}")
  if(TARGET cppsh-host)
    add_dependencies(${ARG_TARGET} cppsh-host)
  endif()
endfunction()
