cmake_minimum_required(VERSION 4.3)
project(beam VERSION 0.1.2 LANGUAGES C CXX)

if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    message(FATAL_ERROR "beam builds with Clang; found ${CMAKE_CXX_COMPILER_ID}.")
endif()
set(CMAKE_CXX_EXTENSIONS OFF)
# One self-contained executable.
set(CMAKE_MSVC_RUNTIME_LIBRARY MultiThreaded)

# beam reads what other PCs send, so mistakes with memory must end the program instead of being usable: checked access in
# the standard library, stack and call guards, for the libraries too.
add_compile_definitions($<$<COMPILE_LANGUAGE:CXX>:_MSVC_STL_HARDENING=1>)
add_compile_options(-fstack-protector-strong "SHELL:-Xclang -cfguard")
add_link_options(-Wl,/GUARD:CF -Wl,/CETCOMPAT)
option(BEAM_CHECKED "Find memory errors while running (AddressSanitizer): for the tests and the fuzzer" OFF)
if(BEAM_CHECKED)
    add_compile_options(-fsanitize=address -fno-omit-frame-pointer -gline-tables-only)
    add_link_options(-fsanitize=address)
    add_compile_definitions(_DISABLE_STRING_ANNOTATION _DISABLE_VECTOR_ANNOTATION)  # As the fuzzer's own library.
endif()

# The libraries: `dev.ps1 -Task deps` gets them into deps. A folder repos two levels up works too.
set(BEAM_DEPS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/deps")
if(NOT EXISTS "${BEAM_DEPS_DIR}")
    cmake_path(SET BEAM_DEPS_DIR NORMALIZE "${CMAKE_CURRENT_SOURCE_DIR}/../../repos")
endif()
set(BEAM_HYPERDHT_DIR "${BEAM_DEPS_DIR}/hyperdht-cpp" CACHE PATH "hyperdht-cpp with cmake/hyperdht-cpp.patch")
block()
    set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)
    set(HYPERDHT_BUILD_TESTS OFF)
    set(BUILD_SHARED_LIBS OFF)
    add_subdirectory("${BEAM_HYPERDHT_DIR}" hyperdht EXCLUDE_FROM_ALL)
endblock()

# WebRTC for links that a browser opens: libdatachannel, with Mbed TLS for its encryption.
set(BEAM_DATACHANNEL_DIR "${BEAM_DEPS_DIR}/libdatachannel" CACHE PATH "libdatachannel 0.25 with its submodules")
set(BEAM_MBEDTLS_DIR "${BEAM_DEPS_DIR}/mbedtls" CACHE PATH "Mbed TLS 3.6 with its submodule")
block()
    set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)
    set(CMAKE_POLICY_DEFAULT_CMP0091 NEW)
    set(CMAKE_POLICY_DEFAULT_CMP0126 NEW)
    set(BUILD_SHARED_LIBS OFF)
    set(CMAKE_C_SIMULATE_ID "")  # Both take "simulates MSVC" to mean cl.exe options like /W4.
    set(ENABLE_PROGRAMS OFF)
    set(ENABLE_TESTING OFF)
    set(MBEDTLS_FATAL_WARNINGS OFF)
    set(MBEDTLS_USER_CONFIG_FILE "${CMAKE_CURRENT_SOURCE_DIR}/cmake/mbedtls_config.h")
    add_subdirectory("${BEAM_MBEDTLS_DIR}" mbedtls EXCLUDE_FROM_ALL)
    add_library(MbedTLS::MbedTLS INTERFACE IMPORTED GLOBAL)
    target_link_libraries(MbedTLS::MbedTLS INTERFACE mbedtls mbedx509 mbedcrypto)
    set(USE_MBEDTLS ON)
    set(NO_WEBSOCKET ON)
    set(NO_MEDIA ON)
    set(NO_EXAMPLES ON)
    set(NO_TESTS ON)
    add_subdirectory("${BEAM_DATACHANNEL_DIR}" libdatachannel EXCLUDE_FROM_ALL)
    target_compile_options(usrsctp PRIVATE -w)
endblock()

add_compile_definitions(BEAM_VERSION="${PROJECT_VERSION}")

# Everything but the interface: the command line, the app and the tests use it.
add_library(beam_core STATIC src/config.cpp src/discovery.cpp src/files.cpp src/folder_files.cpp src/folders.cpp src/node.cpp src/tunnel.cpp src/web_link.cpp src/transfers.cpp src/update.cpp)
target_compile_features(beam_core PUBLIC cxx_std_23)
target_include_directories(beam_core PUBLIC src)
target_compile_definitions(beam_core PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(beam_core PRIVATE -Wall -Wextra)
target_link_libraries(beam_core PUBLIC hyperdht PRIVATE datachannel-static crypt32 dnsapi shell32 ole32 winhttp)
target_include_directories(beam_core PRIVATE "${BEAM_DATACHANNEL_DIR}/deps/json/include")

add_executable(beam src/main.cpp)
target_compile_options(beam PRIVATE -Wall -Wextra)
target_link_libraries(beam PRIVATE beam_core shell32)

# The app: plain Win32, because it runs all day. No interface library, no graphics card.
add_executable(beam-app src/app/main.cpp src/app/model.cpp src/app/shell.cpp src/app/menus.cpp src/app/install.cpp src/app/tray.cpp src/app/window.cpp src/app/drop.cpp)
target_compile_options(beam-app PRIVATE -Wall -Wextra)
target_link_libraries(beam-app PRIVATE beam_core shell32 ole32 advapi32 gdi32 user32 dwmapi uxtheme uuid)
target_link_options(beam-app PRIVATE -Wl,/SUBSYSTEM:WINDOWS -Wl,/ENTRY:mainCRTStartup)

# The icon of both programs.
set(BEAM_ICON "${CMAKE_CURRENT_SOURCE_DIR}/assets/beam.ico")
if(EXISTS "${BEAM_ICON}")
    file(CONFIGURE OUTPUT "${CMAKE_BINARY_DIR}/generated/beam.rc" CONTENT "IDI_ICON1 ICON \"${BEAM_ICON}\"
1 VERSIONINFO
FILEVERSION ${PROJECT_VERSION_MAJOR},${PROJECT_VERSION_MINOR},${PROJECT_VERSION_PATCH},0
{ BLOCK \"StringFileInfo\" { BLOCK \"040904b0\" { VALUE \"FileDescription\", \"beam\" VALUE \"ProductName\", \"beam\" } }
  BLOCK \"VarFileInfo\" { VALUE \"Translation\", 0x409, 1200 } }
")
    set_property(SOURCE "${CMAKE_BINARY_DIR}/generated/beam.rc" APPEND PROPERTY OBJECT_DEPENDS "${BEAM_ICON}")
    target_sources(beam PRIVATE "${CMAKE_BINARY_DIR}/generated/beam.rc")
    # The font of throwtop.dev; assets/barlow-license.txt.
    file(CONFIGURE OUTPUT "${CMAKE_BINARY_DIR}/generated/font.rc" CONTENT "BEAM_FONT RCDATA \"${CMAKE_CURRENT_SOURCE_DIR}/assets/barlow.ttf\"\n")
    target_sources(beam-app PRIVATE "${CMAKE_BINARY_DIR}/generated/beam.rc" "${CMAKE_BINARY_DIR}/generated/font.rc")
endif()

add_executable(beam-sign EXCLUDE_FROM_ALL tools/sign.cpp)
target_link_libraries(beam-sign PRIVATE beam_core)
target_link_options(beam-sign PRIVATE -municode)
add_executable(beam-drag EXCLUDE_FROM_ALL tests/drag.cpp)
target_compile_features(beam-drag PRIVATE cxx_std_23)
target_link_libraries(beam-drag PRIVATE shell32 ole32 user32 uuid)
target_link_options(beam-drag PRIVATE -municode)
add_executable(beam-tests EXCLUDE_FROM_ALL tests/files_test.cpp src/app/menus.cpp src/app/shell.cpp src/app/drop.cpp)
target_link_libraries(beam-tests PRIVATE beam_core shell32 ole32 advapi32 user32 uuid)
add_executable(beam-menu-test EXCLUDE_FROM_ALL tests/menu_test.cpp src/app/menus.cpp src/app/install.cpp src/app/shell.cpp)
target_link_libraries(beam-menu-test PRIVATE beam_core shell32 ole32 advapi32 user32 uuid)
target_link_options(beam-menu-test PRIVATE -municode)
add_executable(beam-discovery-test EXCLUDE_FROM_ALL tests/discovery_test.cpp)
target_link_libraries(beam-discovery-test PRIVATE beam_core hyperdht)
add_executable(beam-tunnel-test EXCLUDE_FROM_ALL tests/tunnel_test.cpp)
target_link_libraries(beam-tunnel-test PRIVATE beam_core ws2_32)
add_executable(beam-folder-test EXCLUDE_FROM_ALL tests/folder_test.cpp)
target_link_libraries(beam-folder-test PRIVATE beam_core)
if(BEAM_CHECKED)
    add_executable(beam-fuzz EXCLUDE_FROM_ALL tests/fuzz.cpp)
    target_compile_options(beam-fuzz PRIVATE -fsanitize=fuzzer)
    target_link_options(beam-fuzz PRIVATE -fsanitize=fuzzer)
    target_link_libraries(beam-fuzz PRIVATE beam_core)
endif()
