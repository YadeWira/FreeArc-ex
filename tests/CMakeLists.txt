# Shell tests run arc-ex as a plain command. A cross-built binary goes through
# the toolchain's emulator (wine for mingw; binfmt may not be set up for it).
if(CMAKE_CROSSCOMPILING_EMULATOR AND TARGET arc-ex)
    list(JOIN CMAKE_CROSSCOMPILING_EMULATOR " " FA_EMULATOR_CMD)
    file(GENERATE OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/arc-ex-run
         CONTENT "#!/bin/sh\nexec ${FA_EMULATOR_CMD} \"$<TARGET_FILE:arc-ex>\" \"$@\"\n"
         FILE_PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE GROUP_READ GROUP_EXECUTE
                          WORLD_READ WORLD_EXECUTE)
    set(FA_ARC_EX ${CMAKE_CURRENT_BINARY_DIR}/arc-ex-run)
else()
    set(FA_ARC_EX $<TARGET_FILE:arc-ex>)
endif()

add_executable(crc32_test unit/crc32_test.cpp)
target_link_libraries(crc32_test PRIVATE fa::core)
add_test(NAME crc32 COMMAND crc32_test)

add_executable(format_test unit/format_test.cpp)
target_link_libraries(format_test PRIVATE fa::core)
add_test(NAME format COMMAND format_test)

if(TARGET arc-ex)
    add_test(NAME cli_version COMMAND arc-ex --version)
    set_tests_properties(cli_version PROPERTIES
        PASS_REGULAR_EXPRESSION "FreeArc-ex 0\\.1\\.0 \\(compatible with FreeArc 0\\.67\\.1\\)")
endif()

add_executable(vint_test unit/vint_test.cpp)
target_link_libraries(vint_test PRIVATE fa::core)
add_test(NAME vint COMMAND vint_test)

# Fixture produced by Arc.exe 0.67.1 (`a -m1 -dm0`): proves the reader works on a
# real archive without needing wine at test time.
add_test(NAME fixture_list
         COMMAND arc-ex l ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/oracle-m1.arc)
set_tests_properties(fixture_list PROPERTIES
    PASS_REGULAR_EXPRESSION "4 file\\(s\\), 28000 byte\\(s\\)")

# Fixtures produced by Arc.exe 0.67.1 with the methods M1 supports. `t` verifies
# every per-file CRC; `x` output is compared against the source tree hashes.
foreach(fixture m0 lzma lzmadir)
    add_test(NAME test_${fixture} COMMAND arc-ex t ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/${fixture}.arc)
    add_test(NAME extract_${fixture}
             COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/integration/extract.sh
                     ${FA_ARC_EX}
                     ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/${fixture}.arc
                     ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/src.sha256)
endforeach()

# Chain methods (rep+4x4+tor) decode through the legacy engine.
add_test(NAME chain_decode COMMAND arc-ex t ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/oracle-m1.arc)

# Creation round trip (no external tools needed) for the methods M1 supports.
foreach(method 0 lzma rep+lzma 4x4+lzma ppmd:8:32mb)
    add_test(NAME create_${method}
             COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/integration/create.sh
                     ${FA_ARC_EX} ${method})
endforeach()

# Differential test against the original binary, when wine and the oracle are
# available on the build machine (docs/COMPAT.md).
find_program(FA_WINE NAMES wine)
set(FA_ARC_ORACLE_DEFAULT "/mnt/IA_LAB/agentes/arc/bin/Arc.exe")
if(FA_WINE AND EXISTS "${FA_ARC_ORACLE_DEFAULT}")
    foreach(method 0 lzma rep+lzma 4x4+lzma ppmd:8:32mb)
        add_test(NAME oracle_reads_ours_${method}
                 COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/integration/oracle.sh
                         ${FA_ARC_EX} ${FA_ARC_ORACLE_DEFAULT}
                         ${FA_WINE} ${method})
    endforeach()
endif()

add_executable(preset_test unit/preset_test.cpp)
target_link_libraries(preset_test PRIVATE fa::core)
add_test(NAME preset COMMAND preset_test)
set_tests_properties(preset PROPERTIES WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

# PPMd: 32-bit layout emulated on 64-bit (low heap + 32-bit references).
add_test(NAME ppmd_decode COMMAND arc-ex t ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/oracle-ppmd.arc)
add_test(NAME create_ppmd
         COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/integration/create.sh
                 ${FA_ARC_EX} ppmd:8:32mb)

# LZ4 is still pending its 1.10 update: creation must fail cleanly.
add_test(NAME lz4_rejected
         COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/integration/expect_unsupported.sh
                 ${FA_ARC_EX} lz4)

foreach(method lzma rep+lzma)
    add_test(NAME update_${method}
             COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/integration/update.sh
                     ${FA_ARC_EX} ${method})
endforeach()

find_program(FA_WINE_SOLID NAMES wine)
set(FA_ARC_ORACLE_SOLID "/mnt/IA_LAB/agentes/arc/bin/Arc.exe")
if(FA_WINE_SOLID AND EXISTS "${FA_ARC_ORACLE_SOLID}")
    add_test(NAME solid_blocks
             COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/integration/solid.sh
                     ${FA_ARC_EX} ${FA_ARC_ORACLE_SOLID} ${FA_WINE_SOLID})
else()
    add_test(NAME solid_blocks
             COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/integration/solid.sh
                     ${FA_ARC_EX})
endif()

add_test(NAME block_reuse
         COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/integration/reuse.sh ${FA_ARC_EX})

if(FA_WINE_SOLID AND EXISTS "${FA_ARC_ORACLE_SOLID}")
    add_test(NAME crypt
             COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/integration/crypt.sh
                     ${FA_ARC_EX} ${FA_ARC_ORACLE_SOLID} ${FA_WINE_SOLID})
else()
    add_test(NAME crypt
             COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/integration/crypt.sh ${FA_ARC_EX})
endif()

if(FA_WINE_SOLID AND EXISTS "${FA_ARC_ORACLE_SOLID}")
    add_test(NAME recovery
             COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/integration/recovery.sh
                     ${FA_ARC_EX} ${FA_ARC_ORACLE_SOLID} ${FA_WINE_SOLID})
else()
    add_test(NAME recovery
             COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/integration/recovery.sh ${FA_ARC_EX})
endif()

add_test(NAME cli_features
         COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/integration/cli.sh ${FA_ARC_EX})

add_test(NAME lua_events
         COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/integration/lua.sh ${FA_ARC_EX})

if(FA_WINE_SOLID AND EXISTS "${FA_ARC_ORACLE_SOLID}")
    add_test(NAME update_parity
             COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/integration/update_parity.sh
                     ${FA_ARC_EX} ${FA_ARC_ORACLE_SOLID} ${FA_WINE_SOLID})
endif()

# COMPAT #1: a failed update keeps the original archive intact.
add_test(NAME atomic_update
         COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/integration/atomic_update.sh ${FA_ARC_EX})
if(WIN32)
    set_tests_properties(atomic_update PROPERTIES ENVIRONMENT FA_TARGET_WINDOWS=1)
endif()

# Presets resolve, detect file types and form solid blocks as arc.exe 0.67.1
# does: same blocks and method chains for every level, per file type.
if(FA_WINE AND EXISTS "${FA_ARC_ORACLE_DEFAULT}")
    add_test(NAME preset_parity
             COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/integration/preset_parity.sh
                     ${FA_ARC_EX} ${FA_ARC_ORACLE_DEFAULT} ${FA_WINE}
                     ${PROJECT_SOURCE_DIR}/data/arc.groups)
endif()

# File arguments: masks, -r and folders expand as in arc.exe (FileInfo.hs).
add_test(NAME wildcards
         COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/integration/wildcards.sh ${FA_ARC_EX})
if(WIN32)
    set_tests_properties(wildcards PROPERTIES ENVIRONMENT FA_TARGET_WINDOWS=1)
endif()
