find_package(zstd CONFIG QUIET)

if(TARGET zstd::libzstd_static)
  set(ARKPACK_ZSTD_TARGET zstd::libzstd_static)
elseif(TARGET zstd::libzstd_shared)
  set(ARKPACK_ZSTD_TARGET zstd::libzstd_shared)
else()
  find_path(ZSTD_INCLUDE_DIR zstd.h)
  find_library(ZSTD_LIBRARY NAMES zstd libzstd)

  if(ZSTD_INCLUDE_DIR AND ZSTD_LIBRARY)
    add_library(arkpack_zstd UNKNOWN IMPORTED)
    set_target_properties(arkpack_zstd PROPERTIES
      IMPORTED_LOCATION "${ZSTD_LIBRARY}"
      INTERFACE_INCLUDE_DIRECTORIES "${ZSTD_INCLUDE_DIR}"
    )
    set(ARKPACK_ZSTD_TARGET arkpack_zstd)
  else()
    message(STATUS "ArkPack: zstd not found locally, fetching from GitHub")
    include(FetchContent)
    set(ZSTD_BUILD_PROGRAMS OFF CACHE BOOL "" FORCE)
    set(ZSTD_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(ZSTD_BUILD_SHARED OFF CACHE BOOL "" FORCE)
    set(ZSTD_BUILD_STATIC ON CACHE BOOL "" FORCE)
    FetchContent_Declare(zstd
      GIT_REPOSITORY https://github.com/facebook/zstd.git
      GIT_TAG v1.5.6
      GIT_SHALLOW TRUE
      SOURCE_SUBDIR build/cmake
    )
    FetchContent_MakeAvailable(zstd)

    if(TARGET libzstd_static)
      set(ARKPACK_ZSTD_TARGET libzstd_static)
    elseif(TARGET zstd::libzstd_static)
      set(ARKPACK_ZSTD_TARGET zstd::libzstd_static)
    else()
      message(FATAL_ERROR "zstd was fetched but no static target was produced")
    endif()
  endif()
endif()

include(Jerasure)
arkpack_provide_jerasure()

# Keep every static library in one predictable directory so the WinUI project
# (gui/ArkPack.vcxproj) can link them without knowing the CMake internals.
if(TARGET ${ARKPACK_ZSTD_TARGET})
  get_target_property(ARKPACK_ZSTD_IMPORTED ${ARKPACK_ZSTD_TARGET} IMPORTED)
  if(NOT ARKPACK_ZSTD_IMPORTED)
    set_target_properties(${ARKPACK_ZSTD_TARGET} PROPERTIES
      ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")
  endif()
endif()

add_library(arkpack_core STATIC
  src/crc32.cpp
  src/format.cpp
  src/compressor.cpp
  src/ecc.cpp
  src/encoder.cpp
  src/decoder.cpp
  src/shard_io.cpp
  src/sfx.cpp
)

set_target_properties(arkpack_core PROPERTIES
  ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")

target_include_directories(arkpack_core PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(arkpack_core PRIVATE ${ARKPACK_ZSTD_TARGET} arkpack_jerasure)

find_package(Threads REQUIRED)
target_link_libraries(arkpack_core PRIVATE Threads::Threads)

target_compile_definitions(arkpack_core PUBLIC
  ARKPACK_VERSION_STRING="${PROJECT_VERSION}"
)

arkpack_apply_common_options(arkpack_core)
