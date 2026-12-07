cmake_minimum_required(VERSION 3.23)
project(RoninInspector LANGUAGES C CXX)

include(FetchContent)
FetchContent_Declare(CPPFX
    GIT_REPOSITORY https://github.com/OryginalnaNazwa/CPPFX.git
    GIT_TAG 1f80177321c060c48652eafa21008b29822e15ba)
FetchContent_Declare(nlohmann_json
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

find_package(Fontconfig QUIET)
if(Fontconfig_FOUND)
    target_compile_definitions(ronin-inspector PRIVATE RONIN_INSPECTOR_FONTCONFIG)
    target_link_libraries(ronin-inspector PRIVATE Fontconfig::Fontconfig)
endif()
