# SPDX-License-Identifier: BSD-3-Clause
# https://github.com/catchorg/Catch2/blob/devel/docs/cmake-integration.md
include(FetchContent)
FetchContent_Declare(
    Catch2
    GIT_REPOSITORY https://github.com/catchorg/Catch2.git
    GIT_TAG        v3.7.1
    GIT_SHALLOW    TRUE
)
FetchContent_MakeAvailable(Catch2)
list(APPEND CMAKE_MODULE_PATH "${catch2_SOURCE_DIR}/extras")
include(Catch)

add_executable(casckit_tests
    archive_index_test.cpp
    blob_check_test.cpp
    build_files_test.cpp
    builds_test.cpp
    client_files_test.cpp
    folder_lock_test.cpp
    game_api_test.cpp
    http_test.cpp
    install_folder_test.cpp
    install_test.cpp
    launch_test.cpp
    launcher_ipc_test.cpp
    md5_test.cpp
    mirror_test.cpp
    ngdp_text_test.cpp
    output_test.cpp
    overlay_test.cpp
    pins_test.cpp
    product_test.cpp
    required_set_test.cpp
    resolve_test.cpp
    store_read_test.cpp
    update_test.cpp
    verify_test.cpp
)
target_link_libraries(casckit_tests PRIVATE casckit_core Catch2::Catch2WithMain)
# A made-up root manifest.
target_compile_definitions(casckit_tests PRIVATE
    CASCKIT_TEST_ROOT="${PROJECT_SOURCE_DIR}/external/WhiteoutLib/tests/data/mndx/synthetic_mndx.mndx")
casckit_warnings(casckit_tests)
catch_discover_tests(casckit_tests)

# A name that no code page of Windows has as a whole. The missing folder is named in the message.
add_test(NAME "the program takes names in any script" COMMAND casckit verify "missing-Łódź-星际")
set_tests_properties("the program takes names in any script" PROPERTIES
    PASS_REGULAR_EXPRESSION "missing-Łódź-星际")
