cmake_minimum_required(VERSION 3.16)
project(duck_eviltransform VERSION 0.2.1 LANGUAGES CXX)

option(DUCKDB_WASM_EXTENSION "Build static archive for DuckDB-Wasm" OFF)

find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(DUCKDB_PLATFORM "" CACHE STRING "DuckDB platform from PRAGMA platform")
if(NOT DUCKDB_PLATFORM)
  if(EMSCRIPTEN OR DUCKDB_WASM_EXTENSION)
    set(DUCKDB_PLATFORM wasm_eh)
  elseif(APPLE)
    if(CMAKE_OSX_ARCHITECTURES STREQUAL "x86_64")
      set(DUCKDB_PLATFORM osx_amd64)
    elseif(CMAKE_OSX_ARCHITECTURES STREQUAL "arm64")
      set(DUCKDB_PLATFORM osx_arm64)
    elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "arm64|aarch64")
      set(DUCKDB_PLATFORM osx_arm64)
    else()
      set(DUCKDB_PLATFORM osx_amd64)
    endif()
  elseif(WIN32)
    if(CMAKE_GENERATOR_PLATFORM MATCHES "ARM64|arm64" OR CMAKE_SYSTEM_PROCESSOR MATCHES "ARM64|arm64|aarch64")
      set(DUCKDB_PLATFORM windows_arm64)
    else()
      set(DUCKDB_PLATFORM windows_amd64)
    endif()
  elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "arm64|aarch64")
    set(DUCKDB_PLATFORM linux_arm64)
  else()
    set(DUCKDB_PLATFORM linux_amd64)
  endif()
endif()

if(DUCKDB_WASM_EXTENSION OR EMSCRIPTEN)
  add_library(eviltransform STATIC src/extension.cpp src/jenks.cpp)
  set_target_properties(eviltransform PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
  foreach(CONFIG IN ITEMS DEBUG RELEASE RELWITHDEBINFO MINSIZEREL)
    set_target_properties(eviltransform PROPERTIES
      ARCHIVE_OUTPUT_DIRECTORY_${CONFIG} "${CMAKE_CURRENT_BINARY_DIR}")
  endforeach()
else()
  add_library(eviltransform SHARED src/extension.cpp src/jenks.cpp)
  set_target_properties(eviltransform PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
  # Community build scripts copy the shared library directly from cmake_build/<type>.
  # Visual Studio and other multi-configuration generators otherwise add Release/Debug.
  foreach(CONFIG IN ITEMS DEBUG RELEASE RELWITHDEBINFO MINSIZEREL)
    set_target_properties(eviltransform PROPERTIES
      RUNTIME_OUTPUT_DIRECTORY_${CONFIG} "${CMAKE_CURRENT_BINARY_DIR}"
      LIBRARY_OUTPUT_DIRECTORY_${CONFIG} "${CMAKE_CURRENT_BINARY_DIR}")
  endforeach()
endif()

target_compile_features(eviltransform PRIVATE cxx_std_17)
target_compile_definitions(eviltransform PRIVATE DUCKDB_EXTENSION_NAME=eviltransform)
target_include_directories(eviltransform PRIVATE third_party/duckdb src "${CMAKE_CURRENT_BINARY_DIR}")
set_target_properties(eviltransform PROPERTIES
  CXX_VISIBILITY_PRESET hidden
  VISIBILITY_INLINES_HIDDEN ON)
if(MSVC)
  target_compile_options(eviltransform PRIVATE /W4)
else()
  target_compile_options(eviltransform PRIVATE -Wall -Wextra -Wpedantic -fno-math-errno -ffp-contract=off)
  if(DUCKDB_WASM_EXTENSION OR EMSCRIPTEN)
    target_compile_options(eviltransform PRIVATE -fwasm-exceptions)
    if(DUCKDB_PLATFORM STREQUAL "wasm_threads")
      target_compile_options(eviltransform PRIVATE -pthread)
    endif()
  endif()
endif()

set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/sql/eviltransform.sql")
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/sql/eviltransform.sql" EVILTRANSFORM_SQL)
configure_file(src/sql.hpp.in sql.hpp @ONLY)
if(NOT (DUCKDB_WASM_EXTENSION OR EMSCRIPTEN))
  add_custom_command(TARGET eviltransform POST_BUILD
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/scripts/append_metadata.py"
      "$<TARGET_FILE:eviltransform>" "${CMAKE_CURRENT_BINARY_DIR}/eviltransform.duckdb_extension"
      "${DUCKDB_PLATFORM}" "${PROJECT_VERSION}"
    VERBATIM)

  install(FILES "${CMAKE_CURRENT_BINARY_DIR}/eviltransform.duckdb_extension" DESTINATION lib)
endif()

option(EVILTRANSFORM_BUILD_TESTS "Build standalone core tests" OFF)
if(EVILTRANSFORM_BUILD_TESTS)
  enable_testing()
  add_executable(eviltransform_core_test test/core.cpp)
  target_compile_features(eviltransform_core_test PRIVATE cxx_std_17)
  target_include_directories(eviltransform_core_test PRIVATE src)
  if(NOT MSVC)
    target_compile_options(eviltransform_core_test PRIVATE -fno-math-errno -ffp-contract=off)
  endif()
  add_test(NAME eviltransform_core COMMAND eviltransform_core_test)
endif()
