# SPDX-License-Identifier: BSD-3-Clause
cmake_minimum_required(VERSION 3.25)
project(s2-casckit VERSION 0.1.0 LANGUAGES CXX C)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(CASCKIT_BUILD_TESTS "Build the unit tests (downloads Catch2)" ON)
option(CASCKIT_WARNINGS_AS_ERRORS "Treat compiler warnings in casckit's own code as errors" OFF)
option(CASCKIT_STANDALONE "Build a program that needs no compiler runtime on the computer it runs on" OFF)

if(CASCKIT_STANDALONE)
    # https://cmake.org/cmake/help/latest/variable/CMAKE_MSVC_RUNTIME_LIBRARY.html
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    # libcurl is loaded when it is needed, whichever build of it the system has.
    set(WHITEOUT_CURL_DLOPEN ON)
endif()

# --- WhiteoutLib ------------------------------------------------------------
if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/external/WhiteoutLib/CMakeLists.txt")
    message(FATAL_ERROR "external/WhiteoutLib is empty. Run: git submodule update --init --recursive")
endif()

# option() keeps these: https://cmake.org/cmake/help/latest/policy/CMP0077.html
set(WHITEOUT_ENABLE_CASC ON)
set(WHITEOUT_ENABLE_TEXTURES OFF)
set(WHITEOUT_ENABLE_MODELS OFF)
set(WHITEOUT_WEM_CONVERT OFF)
set(WHITEOUT_WEM_EDIT OFF)
set(WHITEOUT_BUILD_TESTS OFF)
set(WHITEOUT_BUILD_EXAMPLES OFF)
set(WHITEOUT_INSTALL OFF)
# Only the modules casckit links are compiled.
add_subdirectory(external/WhiteoutLib EXCLUDE_FROM_ALL)

# --- Pinned builds ----------------------------------------------------------
include(cmake/EmbedPins.cmake)
casckit_embed_pins("${CMAKE_CURRENT_BINARY_DIR}/generated/pins_data.inc"
                   "${CMAKE_CURRENT_SOURCE_DIR}/pins/sc2.json"
                   "${CMAKE_CURRENT_SOURCE_DIR}/pins/hero.json")

# --- casckit ----------------------------------------------------------------
find_package(Threads REQUIRED)

add_library(casckit_core STATIC
    src/archive_index.cpp
    src/blob_check.cpp
    src/build_files.cpp
    src/builds.cpp
    src/client_files.cpp
    src/folder_lock.cpp
    src/game_api.cpp
    src/http.cpp
    src/install.cpp
    src/install_folder.cpp
    src/launch.cpp
    src/launcher_ipc.cpp
    src/md5.cpp
    src/mirror.cpp
    src/ngdp_text.cpp
    src/output.cpp
    src/overlay.cpp
    src/pins.cpp
    src/product.cpp
    src/required_set.cpp
    src/resolve.cpp
    src/store_fill.cpp
    src/store_read.cpp
    src/update.cpp
    src/verify.cpp
)
target_include_directories(casckit_core
    PUBLIC src
    PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_link_libraries(casckit_core PUBLIC whiteout_casc whiteout_core Threads::Threads)
if(WIN32)
    target_link_libraries(casckit_core PUBLIC winhttp ws2_32) # launch --map
endif()

add_executable(casckit src/main.cpp)
if(MSVC)
    # Merged into the program: https://cmake.org/cmake/help/latest/release/3.4.html#other
    target_sources(casckit PRIVATE src/casckit.manifest)
endif()
target_link_libraries(casckit PRIVATE casckit_core)
target_compile_definitions(casckit PRIVATE CASCKIT_VERSION="${PROJECT_VERSION}")
if(CASCKIT_STANDALONE AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_options(casckit PRIVATE -static-libstdc++ -static-libgcc)
    target_compile_definitions(casckit PRIVATE CASCKIT_LOADS_CURL)
    target_link_libraries(casckit PRIVATE ${CMAKE_DL_LIBS})
endif()

# The program with everything its licenses ask for.
install(TARGETS casckit RUNTIME DESTINATION .)
install(FILES LICENSE README.md THIRD-PARTY-NOTICES.md DESTINATION .)
install(FILES external/WhiteoutLib/THIRD-PARTY-NOTICES.md DESTINATION .
        RENAME THIRD-PARTY-NOTICES-WhiteoutLib.md)

function(casckit_warnings target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /utf-8)
        if(CASCKIT_WARNINGS_AS_ERRORS)
            target_compile_options(${target} PRIVATE /WX)
        endif()
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
        if(CASCKIT_WARNINGS_AS_ERRORS)
            target_compile_options(${target} PRIVATE -Werror)
        endif()
    endif()
endfunction()
casckit_warnings(casckit_core)
casckit_warnings(casckit)

if(CASCKIT_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
