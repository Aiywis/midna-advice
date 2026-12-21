cmake_minimum_required(VERSION 3.26)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if (NOT DEFINED CMAKE_BUILD_TYPE AND NOT DEFINED ENV{CMAKE_BUILD_TYPE})
    set(CMAKE_BUILD_TYPE "RelWithDebInfo" CACHE STRING "Build type")
endif ()

project(midna_advice VERSION 0.1.0 LANGUAGES CXX)

# The Dusklight version to build against: a release tag (e.g. "v2.0.0") or a commit SHA.
if (NOT DUSKLIGHT_VERSION)
    set(DUSKLIGHT_VERSION "v2.0.2")
endif ()
# Fetches the Dusklight sources into ./dusklight and provides DUSKLIGHT_DIR.
# Use -DDUSKLIGHT_DIR= to point at an existing Dusklight checkout.
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/FetchDusklight.cmake")
add_subdirectory("${DUSKLIGHT_DIR}/sdk" dusklight-sdk EXCLUDE_FROM_ALL)

# Midna's Advice: "Ask for advice" in Midna's menu (mods/midna_advice)
configure_file(mods/midna_advice/mod.json.in "${CMAKE_CURRENT_BINARY_DIR}/midna_advice/mod.json" @ONLY NEWLINE_STYLE LF)

add_mod(midna_advice
        FEATURES game fmt
        SOURCES mods/midna_advice/src/mod.cpp mods/midna_advice/src/advice.cpp
        MOD_JSON "${CMAKE_CURRENT_BINARY_DIR}/midna_advice/mod.json"
        RES_DIR mods/midna_advice/res
)
