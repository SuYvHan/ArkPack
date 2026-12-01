option(ARKPACK_STATIC_CRT "Link the MSVC runtime statically (/MT, required for a portable SFX)" OFF)

# Must run before any target is created, hence this include lives at the top
# level. Applies to zstd, jerasure, arkpack_core and the executables alike.
if(ARKPACK_STATIC_CRT AND MSVC)
  set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

function(arkpack_apply_common_options target)
  target_compile_features(${target} PUBLIC cxx_std_20)

  if(MSVC)
    target_compile_options(${target} PRIVATE
      /W4
      /permissive-
      /utf-8
      /Zc:__cplusplus
    )
    target_compile_definitions(${target} PRIVATE
      _CRT_SECURE_NO_WARNINGS
      NOMINMAX
      WIN32_LEAN_AND_MEAN
    )
  else()
    target_compile_options(${target} PRIVATE
      -Wall
      -Wextra
      -Wpedantic
      -Wshadow
    )
  endif()
endfunction()
