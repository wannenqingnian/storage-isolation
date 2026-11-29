# SPDX-License-Identifier: Apache-2.0
cmake_minimum_required(VERSION 3.22.1)
set(SISOLATION_DOBBY_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/dobby" CACHE PATH
    "Dobby source tree used by the FuseFixer inline hooks")
if(NOT EXISTS "${SISOLATION_DOBBY_ROOT}/CMakeLists.txt")
    message(FATAL_ERROR "Dobby is required to build the Zygisk module: ${SISOLATION_DOBBY_ROOT}")
endif()
add_subdirectory("${SISOLATION_DOBBY_ROOT}" "${CMAKE_BINARY_DIR}/dobby-build" EXCLUDE_FROM_ALL)
add_library(yg_zygisk SHARED src/module.cpp src/monitor_hooks.cpp src/hidden_redirect.cpp
    src/provider_hooks.cpp src/provider_policy.cpp src/fuse_policy.cpp src/fuse_hooks.cpp
    ../daemon/src/posix/mount_service.cpp
    ../daemon/src/posix/mount_ops.cpp
    ../daemon/src/posix/paths.cpp)
target_include_directories(yg_zygisk PRIVATE include ../daemon/src "${SISOLATION_DOBBY_ROOT}/include")
target_link_libraries(yg_zygisk PRIVATE yg_isolation_core dobby_static log dl)
target_link_options(yg_zygisk PRIVATE "-Wl,--exclude-libs,ALL" "-Wl,-Bsymbolic")
# Native TLSDESC access faults in NyaZygisk callbacks on ColorOS 16.
# Compiler emulated TLS preserves thread isolation through pthread keys.
target_compile_options(yg_zygisk PRIVATE -Wall -Wextra -Werror -fvisibility=hidden -femulated-tls)
set_target_properties(yg_zygisk PROPERTIES OUTPUT_NAME storage_isolation)
if(SISOLATION_BUILD_TESTS)
    add_library(fuse_loader_fixture SHARED tests/fuse_loader_fixture.cpp)
    set_target_properties(fuse_loader_fixture PROPERTIES OUTPUT_NAME fuse_jni)
    add_executable(fuse_runtime_test tests/fuse_runtime_test.cpp src/fuse_policy.cpp)
    target_include_directories(fuse_runtime_test PRIVATE include ../daemon/src ../daemon/tests "${SISOLATION_DOBBY_ROOT}/include")
    target_link_libraries(fuse_runtime_test PRIVATE yg_isolation_core dobby_static log dl)
    target_compile_options(fuse_runtime_test PRIVATE -Wall -Wextra -Werror -femulated-tls)
    add_test(NAME fuse_runtime COMMAND fuse_runtime_test $<TARGET_FILE:fuse_loader_fixture> $<TARGET_FILE:fuse_loader_fixture>)
    add_executable(zygisk_tests tests/main.cpp tests/fuse_policy_test.cpp
        src/provider_policy.cpp src/fuse_policy.cpp src/hidden_redirect.cpp
        ../daemon/src/posix/mount_service.cpp ../daemon/src/posix/mount_ops.cpp ../daemon/src/posix/paths.cpp)
    target_include_directories(zygisk_tests PRIVATE src ../daemon/tests)
    target_link_libraries(zygisk_tests PRIVATE yg_isolation_core log)
    target_compile_options(zygisk_tests PRIVATE -Wall -Wextra -Werror)
endif()
