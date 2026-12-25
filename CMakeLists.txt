cmake_minimum_required(VERSION 4.3)
project(beam VERSION 0.1.0 LANGUAGES C CXX)

if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    message(FATAL_ERROR "beam builds with Clang; found ${CMAKE_CXX_COMPILER_ID}.")
endif()
set(CMAKE_CXX_EXTENSIONS OFF)
# One self-contained executable.
set(CMAKE_MSVC_RUNTIME_LIBRARY MultiThreaded)

set(BEAM_HYPERDHT_DIR "C:/custom/repos/hyperdht-cpp" CACHE PATH "Our hyperdht-cpp checkout")
block()
    set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)
    set(HYPERDHT_BUILD_TESTS OFF)
    set(BUILD_SHARED_LIBS OFF)
    add_subdirectory("${BEAM_HYPERDHT_DIR}" hyperdht EXCLUDE_FROM_ALL)
endblock()

# Everything but the command line itself.
add_library(beam_core STATIC src/config.cpp src/discovery.cpp src/files.cpp src/node.cpp src/transfers.cpp)
target_compile_features(beam_core PUBLIC cxx_std_23)
target_include_directories(beam_core PUBLIC src)
target_compile_definitions(beam_core PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(beam_core PRIVATE -Wall -Wextra)
target_link_libraries(beam_core PRIVATE hyperdht crypt32 dnsapi shell32 ole32)

add_executable(beam src/main.cpp)
target_compile_options(beam PRIVATE -Wall -Wextra)
target_link_libraries(beam PRIVATE beam_core shell32)

add_executable(beam-tests EXCLUDE_FROM_ALL tests/files_test.cpp)
target_link_libraries(beam-tests PRIVATE beam_core)
add_executable(beam-discovery-test EXCLUDE_FROM_ALL tests/discovery_test.cpp)
target_link_libraries(beam-discovery-test PRIVATE beam_core hyperdht)
