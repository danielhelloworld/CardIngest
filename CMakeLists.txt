cmake_minimum_required(VERSION 3.25)

project(CardIngest VERSION 0.2.0 LANGUAGES C CXX)

if(MSVC)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(CARDINGEST_BUILD_TESTS "Build CardIngest tests" ON)
option(CARDINGEST_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" ON)

set(BUILD_SHARED_LIBS OFF CACHE BOOL "Build vendored dependencies as static libraries" FORCE)
set(BLAKE3_USE_TBB OFF CACHE BOOL "Disable TBB in the embedded BLAKE3 build" FORCE)
add_subdirectory(third_party/BLAKE3-1.8.6/c EXCLUDE_FROM_ALL)

add_library(sqlite3-embedded STATIC
    third_party/sqlite-amalgamation-3530300/sqlite3.c
)
target_include_directories(sqlite3-embedded PUBLIC
    third_party/sqlite-amalgamation-3530300
)
target_compile_definitions(sqlite3-embedded PRIVATE
    SQLITE_DQS=0
    SQLITE_DEFAULT_FOREIGN_KEYS=1
    SQLITE_ENABLE_API_ARMOR=1
    SQLITE_ENABLE_FTS5=1
    SQLITE_OMIT_DEPRECATED=1
    SQLITE_THREADSAFE=1
)
if(MSVC)
    target_compile_options(sqlite3-embedded PRIVATE /W0 /utf-8)
endif()

function(cardingest_set_warnings target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /permissive- /utf-8)
        if(CARDINGEST_WARNINGS_AS_ERRORS)
            target_compile_options(${target} PRIVATE /WX)
        endif()
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
        if(CARDINGEST_WARNINGS_AS_ERRORS)
            target_compile_options(${target} PRIVATE -Werror)
        endif()
    endif()
endfunction()

add_library(cardingest-domain INTERFACE)
target_include_directories(cardingest-domain INTERFACE src/domain/include)

add_library(cardingest-classifier STATIC
    src/classifier/device_classifier.cpp
)
target_include_directories(cardingest-classifier PUBLIC src/classifier/include)
target_link_libraries(cardingest-classifier PUBLIC cardingest-domain)
cardingest_set_warnings(cardingest-classifier)

add_library(cardingest-scanner STATIC
    src/scanner/media_scanner.cpp
)
target_include_directories(cardingest-scanner PUBLIC src/scanner/include)
target_link_libraries(cardingest-scanner PUBLIC cardingest-domain)
cardingest_set_warnings(cardingest-scanner)

if(WIN32)
    add_library(cardingest-metadata STATIC
        src/metadata/windows_shell_metadata_provider.cpp
    )
    target_include_directories(cardingest-metadata PUBLIC src/metadata/include)
    target_link_libraries(cardingest-metadata PUBLIC cardingest-domain PRIVATE propsys ole32 shell32)
    cardingest_set_warnings(cardingest-metadata)

    add_library(cardingest-device STATIC
        src/device/windows_device_monitor.cpp
        src/device/windows_volume_inspector.cpp
    )
    target_include_directories(cardingest-device PUBLIC src/device/include)
    target_link_libraries(cardingest-device PUBLIC cardingest-domain PRIVATE setupapi)
    cardingest_set_warnings(cardingest-device)
endif()

add_library(cardingest-planner STATIC
    src/planner/directory_template.cpp
    src/planner/import_planner.cpp
)
target_include_directories(cardingest-planner PUBLIC src/planner/include)
target_link_libraries(cardingest-planner PUBLIC cardingest-domain)
cardingest_set_warnings(cardingest-planner)

add_library(cardingest-transfer STATIC
    src/transfer/copy_state_machine.cpp
    src/transfer/safe_transfer_engine.cpp
)
target_include_directories(cardingest-transfer PUBLIC src/transfer/include)
target_link_libraries(cardingest-transfer PUBLIC cardingest-domain)
cardingest_set_warnings(cardingest-transfer)

add_library(cardingest-verification STATIC
    src/verification/blake3_hash_provider.cpp
)
target_include_directories(cardingest-verification PUBLIC src/verification/include)
target_link_libraries(cardingest-verification PUBLIC cardingest-domain PRIVATE BLAKE3::blake3)
cardingest_set_warnings(cardingest-verification)

add_library(cardingest-catalog STATIC
    src/catalog/sqlite_catalog.cpp
)
target_include_directories(cardingest-catalog PUBLIC src/catalog/include)
target_link_libraries(cardingest-catalog PUBLIC cardingest-domain PRIVATE sqlite3-embedded)
cardingest_set_warnings(cardingest-catalog)
add_custom_command(TARGET cardingest-catalog POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        "${CMAKE_CURRENT_SOURCE_DIR}/database/migrations"
        "${CMAKE_CURRENT_BINARY_DIR}/database/migrations"
    COMMENT "Copying database migrations beside development executables"
    VERBATIM)

add_library(cardingest-recovery STATIC
    src/recovery/recovery_manager.cpp
)
target_include_directories(cardingest-recovery PUBLIC src/recovery/include)
target_link_libraries(cardingest-recovery PUBLIC cardingest-catalog cardingest-domain)
cardingest_set_warnings(cardingest-recovery)

if(WIN32)
    add_library(cardingest-processing STATIC
        src/processing/processing_pipeline.cpp
    )
    target_include_directories(cardingest-processing PUBLIC src/processing/include)
    target_link_libraries(cardingest-processing PUBLIC cardingest-domain cardingest-catalog)
    cardingest_set_warnings(cardingest-processing)
endif()

add_library(cardingest-scheduler STATIC
    src/scheduler/import_scheduler.cpp
)
target_include_directories(cardingest-scheduler PUBLIC src/scheduler/include)
cardingest_set_warnings(cardingest-scheduler)

if(WIN32)
    add_library(cardingest-application STATIC
        src/application/import_service.cpp
    )
    target_include_directories(cardingest-application PUBLIC src/application/include)
    target_link_libraries(cardingest-application PUBLIC cardingest-domain PRIVATE
        cardingest-device cardingest-metadata cardingest-scanner cardingest-classifier
        cardingest-planner cardingest-transfer cardingest-verification cardingest-catalog
        cardingest-recovery)
    cardingest_set_warnings(cardingest-application)
endif()

if(WIN32)
    add_executable(cardingest-cli apps/cli/main.cpp)
    target_link_libraries(cardingest-cli PRIVATE
        cardingest-device
        cardingest-metadata
        cardingest-scanner
        cardingest-classifier
        cardingest-planner
        cardingest-transfer
        cardingest-verification
        cardingest-catalog
        cardingest-recovery
        cardingest-scheduler
        cardingest-application
        cardingest-processing
    )
    cardingest_set_warnings(cardingest-cli)

    add_executable(cardingest-gui WIN32 apps/gui/main.cpp)
    target_link_libraries(cardingest-gui PRIVATE
        cardingest-device
        cardingest-application
        cardingest-catalog
        cardingest-classifier
        cardingest-metadata
        cardingest-scanner
        cardingest-transfer
        cardingest-processing
        d2d1
        dwrite
        ole32
        shell32
    )
    cardingest_set_warnings(cardingest-gui)

    add_executable(cardingest-benchmark apps/benchmark/main.cpp)
    target_link_libraries(cardingest-benchmark PRIVATE
        cardingest-scheduler cardingest-transfer cardingest-verification)
    cardingest_set_warnings(cardingest-benchmark)

    foreach(cardingest_executable cardingest-cli cardingest-gui cardingest-benchmark)
        target_sources(${cardingest_executable} PRIVATE apps/cardingest.manifest)
    endforeach()
endif()

if(CARDINGEST_BUILD_TESTS)
    enable_testing()
    add_executable(cardingest-tests tests/test_main.cpp)
    target_link_libraries(cardingest-tests PRIVATE
        cardingest-classifier
        cardingest-scanner
        cardingest-planner
        cardingest-transfer
        cardingest-verification
        cardingest-catalog
        cardingest-recovery
        cardingest-scheduler
    )
    if(WIN32)
        target_link_libraries(cardingest-tests PRIVATE
            cardingest-device cardingest-metadata cardingest-application cardingest-processing)
    endif()
    cardingest_set_warnings(cardingest-tests)
    add_test(NAME cardingest-core COMMAND cardingest-tests)
endif()

if(WIN32)
    install(TARGETS cardingest-gui cardingest-cli cardingest-benchmark RUNTIME DESTINATION .)
    install(FILES README.md BUILDING.md ARCHITECTURE.md USER_GUIDE.md TESTING.md
        THIRD_PARTY_NOTICES.md DESTINATION .)
    install(FILES third_party/BLAKE3-1.8.6/LICENSE_A2
        third_party/BLAKE3-1.8.6/LICENSE_A2LLVM
        third_party/BLAKE3-1.8.6/LICENSE_CC0
        licenses/SQLite-PUBLIC-DOMAIN.txt DESTINATION licenses)
    install(DIRECTORY docs DESTINATION .)
    install(DIRECTORY database/migrations DESTINATION database)
    install(DIRECTORY fixtures DESTINATION .)
    if(CMAKE_BUILD_TYPE STREQUAL "Release")
        add_custom_target(cardingest-release-sync ALL
            COMMAND ${CMAKE_COMMAND} --install "${CMAKE_BINARY_DIR}"
                --prefix "${CMAKE_SOURCE_DIR}/release/CardIngest" --config Release
            DEPENDS cardingest-gui cardingest-cli cardingest-benchmark
            COMMENT "Synchronizing unpacked Release application to release/CardIngest"
            VERBATIM)
    endif()
    set(CPACK_GENERATOR ZIP)
    set(CPACK_PACKAGE_NAME "CardIngest")
    set(CPACK_PACKAGE_VERSION ${PROJECT_VERSION})
    set(CPACK_PACKAGE_FILE_NAME "CardIngest-${PROJECT_VERSION}-windows-x64")
    include(CPack)
endif()
