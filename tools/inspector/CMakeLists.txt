cmake_minimum_required(VERSION 3.23)
project(RoninInspector LANGUAGES C CXX)

include(FetchContent)

# CPPFX normally prefers a system raylib. Use the pinned source instead.
set(CMAKE_DISABLE_FIND_PACKAGE_raylib TRUE)
FetchContent_Declare(raylib # 6.0
    GIT_REPOSITORY https://github.com/raysan5/raylib.git
    GIT_TAG dbc56a87da87d973a9c5baa4e7438a9d20121d28)
FetchContent_Declare(CPPFX # 0.38.0
    GIT_REPOSITORY https://github.com/OryginalnaNazwa/CPPFX.git
    GIT_TAG 8dd4a31b7022ec4b03dfb08fd31de5dfad11b6b5)
FetchContent_Declare(nlohmann_json # 3.12.0
    GIT_REPOSITORY https://github.com/nlohmann/json.git
    GIT_TAG 55f93686c01528224f448c19128836e7df245f72)
set(CPPFX_BUILD_TESTS OFF CACHE BOOL "")
set(CPPFX_BUILD_EXAMPLES OFF CACHE BOOL "")
set(JSON_BuildTests OFF CACHE BOOL "")
FetchContent_MakeAvailable(CPPFX nlohmann_json)

add_executable(ronin-inspector main.cpp connection.cpp)
target_compile_features(ronin-inspector PRIVATE cxx_std_23)
set_target_properties(ronin-inspector PROPERTIES CXX_EXTENSIONS OFF)
target_compile_options(ronin-inspector PRIVATE -Wall -Wextra -Wpedantic)
target_link_libraries(ronin-inspector PRIVATE CPPFX::CPPFX nlohmann_json::nlohmann_json)

# Turn the checked-in font subset into bytes at configure time.
set(inspector_font "${CMAKE_CURRENT_SOURCE_DIR}/fonts/inspector-mono.ttf")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${inspector_font}")
file(READ "${inspector_font}" font_hex HEX)
string(REGEX REPLACE "(..)" "0x\\1," font_bytes "${font_hex}")
file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/inspector_font.hpp"
    CONTENT "inline constexpr unsigned char inspectorFontBytes[] = {@font_bytes@};
" @ONLY)
target_include_directories(ronin-inspector PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
