cmake_minimum_required(VERSION 3.25)

project(ArkPack VERSION 0.1.0 LANGUAGES C CXX)

include(CTest)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(ARKPACK_BUILD_CLI "Build the arkpack_tool command line utility" ON)
option(ARKPACK_BUILD_TESTS "Build unit tests" ON)
option(ARKPACK_BUILD_GUI "Build the WinUI 3 GUI (Windows only)" ON)
option(ARKPACK_BUILD_SFX "Build the self-extracting executable and packer" ON)

if(NOT WIN32)
  if(ARKPACK_BUILD_GUI)
    message(STATUS "ArkPack: GUI is Windows-only, disabling ARKPACK_BUILD_GUI")
  endif()
  set(ARKPACK_BUILD_GUI OFF)
endif()

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_LIST_DIR}/cmake")
include(ArkPackOptions)

add_subdirectory(core)

if(ARKPACK_BUILD_SFX)
  add_subdirectory(sfx)
endif()

if(ARKPACK_BUILD_CLI)
  add_subdirectory(cli)
endif()

if(ARKPACK_BUILD_TESTS AND BUILD_TESTING)
  add_subdirectory(tests)
endif()
