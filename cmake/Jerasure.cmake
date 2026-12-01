# Provides the static target `arkpack_jerasure` (which links gf-complete).
# Prefers system jerasure/gf-complete; otherwise fetches pinned sources.

function(arkpack_provide_jerasure)
  if(TARGET arkpack_jerasure)
    return()
  endif()

  find_path(JERASURE_INCLUDE_DIR jerasure.h)
  find_path(GF_COMPLETE_INCLUDE_DIR gf_complete.h)
  find_library(JERASURE_LIBRARY NAMES jerasure)
  find_library(GF_COMPLETE_LIBRARY NAMES gf_complete)

  if(JERASURE_INCLUDE_DIR AND JERASURE_LIBRARY AND
     GF_COMPLETE_INCLUDE_DIR AND GF_COMPLETE_LIBRARY)
    message(STATUS "ArkPack: using system jerasure and gf-complete")
    add_library(arkpack_gf_complete UNKNOWN IMPORTED)
    set_target_properties(arkpack_gf_complete PROPERTIES
      IMPORTED_LOCATION "${GF_COMPLETE_LIBRARY}"
      INTERFACE_INCLUDE_DIRECTORIES "${GF_COMPLETE_INCLUDE_DIR}"
    )
    add_library(arkpack_jerasure UNKNOWN IMPORTED)
    set_target_properties(arkpack_jerasure PROPERTIES
      IMPORTED_LOCATION "${JERASURE_LIBRARY}"
      INTERFACE_INCLUDE_DIRECTORIES "${JERASURE_INCLUDE_DIR}"
      INTERFACE_LINK_LIBRARIES arkpack_gf_complete
    )
    return()
  endif()

  message(STATUS "ArkPack: jerasure not found, fetching jerasure + gf-complete")
  include(FetchContent)

  FetchContent_Declare(gf_complete
    GIT_REPOSITORY https://github.com/ceph/gf-complete.git
    GIT_TAG a6862d10c9db467148f20eef2c6445ac9afd94d8
  )
  FetchContent_Declare(jerasure
    GIT_REPOSITORY https://github.com/ceph/jerasure.git
    GIT_TAG de1739cc8483696506829b52e7fda4f6bb195e6a
  )
  FetchContent_MakeAvailable(gf_complete jerasure)

  add_library(arkpack_gf_complete STATIC
    "${gf_complete_SOURCE_DIR}/src/gf.c"
    "${gf_complete_SOURCE_DIR}/src/gf_cpu.c"
    "${gf_complete_SOURCE_DIR}/src/gf_method.c"
    "${gf_complete_SOURCE_DIR}/src/gf_rand.c"
    "${gf_complete_SOURCE_DIR}/src/gf_w4.c"
    "${gf_complete_SOURCE_DIR}/src/gf_w8.c"
    "${gf_complete_SOURCE_DIR}/src/gf_w16.c"
    "${gf_complete_SOURCE_DIR}/src/gf_w32.c"
    "${gf_complete_SOURCE_DIR}/src/gf_w64.c"
    "${gf_complete_SOURCE_DIR}/src/gf_w128.c"
    "${gf_complete_SOURCE_DIR}/src/gf_wgen.c"
  )
  set_target_properties(arkpack_gf_complete PROPERTIES
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")
  target_include_directories(arkpack_gf_complete PUBLIC
    "${gf_complete_SOURCE_DIR}/include"
  )
  set_target_properties(arkpack_gf_complete PROPERTIES
    C_STANDARD 99
    C_STANDARD_REQUIRED ON
  )

  add_library(arkpack_jerasure STATIC
    "${jerasure_SOURCE_DIR}/src/jerasure.c"
    "${jerasure_SOURCE_DIR}/src/cauchy.c"
    "${jerasure_SOURCE_DIR}/src/galois.c"
    "${jerasure_SOURCE_DIR}/src/liberation.c"
    "${jerasure_SOURCE_DIR}/src/reed_sol.c"
  )
  set_target_properties(arkpack_jerasure PROPERTIES
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")
  target_include_directories(arkpack_jerasure PUBLIC
    "${jerasure_SOURCE_DIR}/include"
  )
  target_link_libraries(arkpack_jerasure PUBLIC arkpack_gf_complete)
  set_target_properties(arkpack_jerasure PROPERTIES
    C_STANDARD 99
    C_STANDARD_REQUIRED ON
  )

  if(MSVC)
    # gf-complete and jerasure use the POSIX bzero(); MSVC has no such symbol.
    target_compile_definitions(arkpack_gf_complete PRIVATE
      _CRT_SECURE_NO_WARNINGS _CRT_NONSTDC_NO_DEPRECATE)
    target_compile_definitions(arkpack_jerasure PRIVATE
      _CRT_SECURE_NO_WARNINGS _CRT_NONSTDC_NO_DEPRECATE)
    target_compile_options(arkpack_gf_complete PRIVATE
      "/Dbzero(s,n)=memset((s),0,(n))")
    target_compile_options(arkpack_jerasure PRIVATE
      "/Dbzero(s,n)=memset((s),0,(n))")
  endif()
endfunction()
