cmake_minimum_required(VERSION 3.24)
project(zeta-runtime VERSION 0.1.0 LANGUAGES CXX)

include(CTest)
include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

option(ZETA_RUNTIME_SANITIZERS "Build with AddressSanitizer and UndefinedBehaviorSanitizer" OFF)
option(ZETA_RUNTIME_FUZZ "Build libFuzzer target (Clang only, off by default)" OFF)

if(ZETA_RUNTIME_SANITIZERS)
  add_compile_options(-fsanitize=address,undefined -fno-sanitize-recover=all)
  add_link_options(-fsanitize=address,undefined)
endif()

add_library(zeta_runtime
  src/value.cpp
  src/json.cpp
  src/unicode_width.cpp
  src/fiber.cpp
  src/executor.cpp
  src/log.cpp
  src/effect.cpp
  src/reflect.cpp
  src/events.cpp
)
if(ZETA_RUNTIME_SANITIZERS)
  add_compile_options(-fsanitize=address,undefined -fno-sanitize-recover=all)
  add_link_options(-fsanitize=address,undefined)
endif()

add_library(zeta_runtime::zeta_runtime ALIAS zeta_runtime)
target_include_directories(zeta_runtime PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)
target_compile_features(zeta_runtime PUBLIC cxx_std_20)
set_target_properties(zeta_runtime PROPERTIES CXX_EXTENSIONS OFF POSITION_INDEPENDENT_CODE ON OUTPUT_NAME zeta_runtime)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(zeta_runtime PRIVATE -Wall -Wextra -Wpedantic)
elseif(MSVC)
  target_compile_options(zeta_runtime PRIVATE /W4)
endif()

find_package(Threads REQUIRED)
target_link_libraries(zeta_runtime PUBLIC Threads::Threads)

if(ZETA_RUNTIME_FUZZ)
  if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    message(FATAL_ERROR "ZETA_RUNTIME_FUZZ requires Clang")
  endif()
  add_executable(zeta_runtime_fuzz fuzz/fuzz_json.cpp)
  target_link_libraries(zeta_runtime_fuzz PRIVATE zeta_runtime)
  if(WIN32)
    target_link_libraries(zeta_runtime_fuzz PRIVATE dbghelp)
  endif()
  # Known platform limit (windows-msvc, VS LLVM clang): the libFuzzer
  # runtime cannot link here (STL annotate_string mismatch under ASan,
  # static-CRT RuntimeLibrary mismatch, missing COE symbols). The
  # harness is therefore an optional guard; deterministic seeded
  # round-trip fuzzing runs in ctest (also under the asan preset).
  # fuzzer only (no address): MSVC STL string annotations mismatch the
  # fuzzer runtime under ASan on windows-msvc; the asan preset covers
  # memory-error detection for the same parser code paths.
  target_compile_options(zeta_runtime_fuzz PRIVATE -fsanitize=fuzzer)
  target_link_options(zeta_runtime_fuzz PRIVATE -fsanitize=fuzzer)
  # libFuzzer runtime is built against the static CRT; match it here.
  set_target_properties(zeta_runtime_fuzz PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

install(TARGETS zeta_runtime EXPORT zeta-runtime-targets
  ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
  LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
  RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
  INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT zeta-runtime-targets FILE zeta-runtime-targets.cmake DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/zeta-runtime)
configure_package_config_file(${CMAKE_CURRENT_SOURCE_DIR}/cmake/zeta-runtime-config.cmake.in ${CMAKE_CURRENT_BINARY_DIR}/zeta-runtime-config.cmake INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/zeta-runtime)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/zeta-runtime-config.cmake DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/zeta-runtime)

if(BUILD_TESTING)
  add_subdirectory(tests)
endif()

