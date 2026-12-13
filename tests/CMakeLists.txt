cmake_minimum_required(VERSION 3.20)
project(SnapmapAuthorityTests LANGUAGES C)
enable_testing()

set(script_dir "${CMAKE_CURRENT_SOURCE_DIR}/../src/backend/script")
add_executable(script_authority_test script_authority_test.c "${script_dir}/script_api_table.gen.c")
add_test(NAME script_authority COMMAND script_authority_test "${script_dir}")
add_executable(weapon_sync_test weapon_sync_test.c)
add_test(NAME weapon_sync COMMAND weapon_sync_test)
