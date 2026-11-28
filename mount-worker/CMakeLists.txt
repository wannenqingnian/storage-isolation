# SPDX-License-Identifier: Apache-2.0
#
# Storage Isolation mount worker.
#
# One process per mount task. The worker receives a WorkerRequest protobuf
# from a file, joins the target's mount namespace, executes the plan, verifies
# the result against mountinfo and rolls its own mounts back on failure. It
# exits afterwards, releasing every resource it held.
#
# See docs/architecture.md section 5 for why the mounts run in a dedicated
# process rather than inside the daemon: setns changes the namespace of the
# calling *thread*, so a multithreaded caller would scatter its threads across
# namespaces. This file is included from daemon/CMakeLists.txt, which provides
# yg_isolation_core and ${SISOLATION_PROTOBUF_TARGET}.

add_executable(mount-worker
    src/main.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../daemon/src/posix/mount_ops.cpp
)

target_include_directories(mount-worker PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../daemon/src
)

target_link_libraries(mount-worker PRIVATE
    yg_isolation_core
    ${SISOLATION_PROTOBUF_TARGET}
)

target_compile_options(mount-worker PRIVATE
    -Wall
    -Wextra
    -Werror
    -fvisibility=hidden
)

# Packaged inside the APK under the .so naming convention.
set_target_properties(mount-worker PROPERTIES
    OUTPUT_NAME "libmountworker"
    SUFFIX ".so"
)

if(NOT CMAKE_BUILD_TYPE STREQUAL "Debug")
    find_program(MW_STRIP llvm-strip strip)
    if(MW_STRIP)
        add_custom_command(TARGET mount-worker POST_BUILD
            COMMAND ${MW_STRIP} --strip-unneeded $<TARGET_FILE:mount-worker>
            COMMENT "Stripping mount worker binary"
        )
    endif()
endif()
