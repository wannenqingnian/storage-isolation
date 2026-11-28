# SPDX-License-Identifier: Apache-2.0
#
# Host side unit tests for the daemon core.
#
# These tests cover the portable parts only (framing, protobuf envelope,
# dispatcher). The POSIX server is exercised on a device.

add_executable(daemon_tests
    main.cpp
    framing_test.cpp
    dispatcher_test.cpp
    mount_test.cpp
    restore_test.cpp
    rule_reload_test.cpp
    export_test.cpp
    monitor_test.cpp
)

target_include_directories(daemon_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../src
    ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(daemon_tests PRIVATE
    yg_isolation_core
    ${SISOLATION_PROTOBUF_TARGET}
)

target_compile_options(daemon_tests PRIVATE
    -Wall
    -Wextra
    -Werror
)

add_test(NAME daemon_unit_tests COMMAND daemon_tests)

# End to end test: runs the real POSIX server in a child process and talks to
# it over a real AF_UNIX socket. This target needs the POSIX server, so it is
# only meaningful on Android (or Linux).
if(ANDROID)
    add_executable(root_fallback_test root_fallback_test.cpp)
    target_compile_options(root_fallback_test PRIVATE -Wall -Wextra -Werror)
    add_executable(audit_failure_test audit_failure_test.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/../src/posix/mount_service.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/../src/posix/mount_ops.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/../src/posix/paths.cpp)
    target_include_directories(audit_failure_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(audit_failure_test PRIVATE yg_isolation_core)
    target_compile_options(audit_failure_test PRIVATE -Wall -Wextra -Werror)
    add_executable(isolation_stats_test isolation_stats_test.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/../src/posix/mount_ops.cpp)
    target_link_libraries(isolation_stats_test PRIVATE yg_isolation_core)
    target_compile_options(isolation_stats_test PRIVATE -Wall -Wextra -Werror)
    add_executable(mapping_integration_test mapping_integration_test.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/../src/posix/mount_service.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/../src/posix/mount_ops.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/../src/posix/paths.cpp)
    target_link_libraries(mapping_integration_test PRIVATE yg_isolation_core)
    target_compile_options(mapping_integration_test PRIVATE -Wall -Wextra -Werror)
    add_executable(file_integration_test file_integration_test.cpp ${CMAKE_CURRENT_SOURCE_DIR}/../src/posix/file_service.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/../src/posix/paths.cpp)
    target_include_directories(file_integration_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(file_integration_test PRIVATE yg_isolation_core)
    target_compile_options(file_integration_test PRIVATE -Wall -Wextra -Werror)
    add_executable(manager_integration_test manager_integration_test.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/../src/posix/file_service.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/../src/posix/manager_service.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/../src/posix/mount_ops.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/../src/posix/paths.cpp)
    target_include_directories(manager_integration_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(manager_integration_test PRIVATE yg_isolation_core)
    target_compile_options(manager_integration_test PRIVATE -Wall -Wextra -Werror)

    add_executable(monitor_integration_test
        monitor_integration_test.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/../src/posix/monitor_service.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/../src/posix/mount_ops.cpp
    )
    target_include_directories(monitor_integration_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(monitor_integration_test PRIVATE yg_isolation_core)
    target_compile_options(monitor_integration_test PRIVATE -Wall -Wextra -Werror)

    add_executable(export_integration_test
        export_integration_test.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/../src/posix/export_engine.cpp
    )
    target_include_directories(export_integration_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(export_integration_test PRIVATE yg_isolation_core)
    target_compile_options(export_integration_test PRIVATE -Wall -Wextra -Werror)

    add_executable(daemon_e2e
        e2e_test.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/../src/posix/server.cpp
    )

    target_include_directories(daemon_e2e PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/../src
        ${CMAKE_CURRENT_SOURCE_DIR}
    )

    target_link_libraries(daemon_e2e PRIVATE
        yg_isolation_core
        ${SISOLATION_PROTOBUF_TARGET}
    )

    target_compile_options(daemon_e2e PRIVATE
        -Wall
        -Wextra
        -Werror
    )

    # Mount engine integration test. Needs root and a real mount namespace,
    # so it only runs on a rooted device. It also drives the real daemon over
    # its socket, which is why the framing/protocol sources come along.
    add_executable(mount_integration_test
        mount_integration_test.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/../src/posix/mount_ops.cpp
    )

    target_include_directories(mount_integration_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/../src
        ${CMAKE_CURRENT_SOURCE_DIR}
    )

    target_link_libraries(mount_integration_test PRIVATE
        yg_isolation_core
        ${SISOLATION_PROTOBUF_TARGET}
    )

    target_compile_options(mount_integration_test PRIVATE
        -Wall
        -Wextra
        -Werror
    )
endif()
