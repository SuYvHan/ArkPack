add_executable(arkpack_test_format test_format.cpp)
target_link_libraries(arkpack_test_format PRIVATE arkpack_core)
arkpack_apply_common_options(arkpack_test_format)
add_test(NAME format COMMAND arkpack_test_format)

add_executable(arkpack_test_compressor test_compressor.cpp)
target_link_libraries(arkpack_test_compressor PRIVATE arkpack_core)
arkpack_apply_common_options(arkpack_test_compressor)
add_test(NAME compressor COMMAND arkpack_test_compressor)

add_executable(arkpack_test_ecc test_ecc.cpp)
target_link_libraries(arkpack_test_ecc PRIVATE arkpack_core)
arkpack_apply_common_options(arkpack_test_ecc)
add_test(NAME ecc COMMAND arkpack_test_ecc)

add_executable(arkpack_test_roundtrip test_roundtrip.cpp)
target_link_libraries(arkpack_test_roundtrip PRIVATE arkpack_core)
target_include_directories(arkpack_test_roundtrip PRIVATE
  "${CMAKE_SOURCE_DIR}/core/src")
arkpack_apply_common_options(arkpack_test_roundtrip)
add_test(NAME roundtrip COMMAND arkpack_test_roundtrip)

if(TARGET arkpack_sfx)
  add_executable(arkpack_test_sfx test_sfx.cpp)
  target_link_libraries(arkpack_test_sfx PRIVATE arkpack_core)
  arkpack_apply_common_options(arkpack_test_sfx)
  add_test(NAME sfx COMMAND arkpack_test_sfx $<TARGET_FILE:arkpack_sfx>)
endif()
