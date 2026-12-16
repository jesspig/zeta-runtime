function(zeta_runtime_add_test name source)
  add_executable(zr_${name} ${source})
  target_link_libraries(zr_${name} PRIVATE zeta_runtime)
  target_include_directories(zr_${name} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
  add_test(NAME ${name} COMMAND zr_${name})
  if(ZETA_RUNTIME_SANITIZERS AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    execute_process(COMMAND ${CMAKE_CXX_COMPILER} -print-resource-dir OUTPUT_VARIABLE _zr_resdir OUTPUT_STRIP_TRAILING_WHITESPACE)
    if(EXISTS "${_zr_resdir}/lib/windows")
      set_tests_properties(${name} PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_append:${_zr_resdir}/lib/windows")
    endif()
  endif()
endfunction()

zeta_runtime_add_test(value value_test.cpp)
zeta_runtime_add_test(json json_test.cpp)
zeta_runtime_add_test(width width_test.cpp)
zeta_runtime_add_test(fuzz_roundtrip fuzz_roundtrip_test.cpp)
zeta_runtime_add_test(json_corpus json_corpus_test.cpp)
zeta_runtime_add_test(fiber fiber_test.cpp)
zeta_runtime_add_test(executor executor_test.cpp)
zeta_runtime_add_test(log log_test.cpp)
zeta_runtime_add_test(effect effect_test.cpp)
zeta_runtime_add_test(reflect reflect_test.cpp)
zeta_runtime_add_test(events events_test.cpp)

add_test(NAME downstream_smoke COMMAND ${CMAKE_COMMAND}
  -DSOURCE_DIR=${CMAKE_SOURCE_DIR}
  -DBUILD_ROOT=${CMAKE_BINARY_DIR}/downstream-smoke
  -DGENERATOR=${CMAKE_GENERATOR}
  -DCXX_COMPILER=${CMAKE_CXX_COMPILER}
  -DSANITIZERS=${ZETA_RUNTIME_SANITIZERS}
  -DBUILD_TYPE=${CMAKE_BUILD_TYPE}
  -P ${CMAKE_CURRENT_SOURCE_DIR}/downstream_smoke.cmake)
set_tests_properties(downstream_smoke PROPERTIES TIMEOUT 900)

add_test(NAME count_gate COMMAND ${CMAKE_COMMAND}
  -DTEST_FILE=${CMAKE_BINARY_DIR}/tests/CTestTestfile.cmake
  -DBUILD_DIR=${CMAKE_BINARY_DIR}
  -DBASELINE_FILE=${CMAKE_CURRENT_SOURCE_DIR}/baseline_count.txt
  -P ${CMAKE_CURRENT_SOURCE_DIR}/count_gate.cmake)

if(ZETA_RUNTIME_SANITIZERS AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")
  execute_process(COMMAND ${CMAKE_CXX_COMPILER} -print-resource-dir OUTPUT_VARIABLE _zr_resdir2 OUTPUT_STRIP_TRAILING_WHITESPACE)
  if(EXISTS "${_zr_resdir2}/lib/windows")
    set_tests_properties(downstream_smoke PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_append:${_zr_resdir2}/lib/windows")
  endif()
endif()
target_compile_definitions(zr_json_corpus PRIVATE ZETA_RUNTIME_TEST_CORPUS_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}/corpus\")

