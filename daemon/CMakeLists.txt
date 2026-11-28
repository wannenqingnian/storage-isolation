# SPDX-License-Identifier: Apache-2.0
#
# Storage Isolation root daemon.
#
# The daemon is compiled as a standalone executable. It is packaged into the
# app as jniLibs/<abi>/libdaemon.so (the .so suffix is only a packaging
# convention; the file is a normal ELF executable) and copied out at runtime.
#
# Build dependencies:
#   * protobuf-lite 21.12  (fetched with FetchContent, pinned to a tag)
#
# The generated protobuf sources are committed under src/proto/ so that no
# protoc binary is required at build time.

cmake_minimum_required(VERSION 3.22.1)
project(yg_isolation_daemon CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

option(SISOLATION_BUILD_TESTS "Build the host side unit tests" OFF)
option(SISOLATION_USE_SYSTEM_PROTOBUF "Use a protobuf installation found on the system" OFF)

# --------------------------------------------------------------------------
# protobuf-lite
# --------------------------------------------------------------------------
if(SISOLATION_USE_SYSTEM_PROTOBUF)
    find_package(Protobuf CONFIG REQUIRED)
    set(SISOLATION_PROTOBUF_TARGET protobuf::libprotobuf-lite)
else()
    include(FetchContent)
    set(protobuf_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(protobuf_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(protobuf_BUILD_PROTOC_BINARIES OFF CACHE BOOL "" FORCE)
    set(protobuf_BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
    set(protobuf_WITH_ZLIB OFF CACHE BOOL "" FORCE)
    set(protobuf_INSTALL OFF CACHE BOOL "" FORCE)
    set(protobuf_ABSL_PROVIDER none CACHE STRING "" FORCE)
    FetchContent_Declare(
        protobuf
        GIT_REPOSITORY https://github.com/protocolbuffers/protobuf.git
        GIT_TAG v21.12
        GIT_SHALLOW TRUE
    )
    FetchContent_MakeAvailable(protobuf)
    set(SISOLATION_PROTOBUF_TARGET protobuf::libprotobuf-lite)
endif()

# --------------------------------------------------------------------------
# core library (portable, no OS specific code)
# --------------------------------------------------------------------------
add_library(yg_isolation_core STATIC
    src/core/framing.cpp
    src/core/procfs.cpp
    src/core/policy.cpp
    src/core/mount_planner.cpp
    src/core/transaction.cpp
    src/core/protocol.cpp
    src/core/dispatcher.cpp
    src/core/export_rules.cpp
    src/core/monitor.cpp
    src/proto/isolation.pb.cc
)

target_include_directories(yg_isolation_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_link_libraries(yg_isolation_core PUBLIC
    ${SISOLATION_PROTOBUF_TARGET}
)

target_compile_options(yg_isolation_core PRIVATE
    -Wall
    -Wextra
    -Werror
    -fvisibility=hidden
)

# The protobuf headers are third party code. Including them as SYSTEM headers
# keeps their warnings out of our -Werror build.
get_target_property(SISOLATION_PROTOBUF_INCLUDE_DIRS
    ${SISOLATION_PROTOBUF_TARGET} INTERFACE_INCLUDE_DIRECTORIES)
if(SISOLATION_PROTOBUF_INCLUDE_DIRS)
    target_include_directories(yg_isolation_core SYSTEM PUBLIC
        ${SISOLATION_PROTOBUF_INCLUDE_DIRS})
endif()

# --------------------------------------------------------------------------
# daemon executable
# --------------------------------------------------------------------------
add_executable(daemon
    src/main.cpp
    src/posix/server.cpp
    src/posix/paths.cpp
    src/posix/mount_ops.cpp
    src/posix/mount_service.cpp
    src/posix/export_engine.cpp
    src/posix/monitor_service.cpp
    src/posix/manager_service.cpp
    src/posix/file_service.cpp
)

target_link_libraries(daemon PRIVATE
    yg_isolation_core
    ${SISOLATION_PROTOBUF_TARGET}
)

target_compile_options(daemon PRIVATE
    -Wall
    -Wextra
    -Werror
    -fvisibility=hidden
)

# The executable is shipped inside the APK. AGP only picks up files that end
# in .so, so the output name carries the .so suffix while remaining an
# executable.
set_target_properties(daemon PROPERTIES
    OUTPUT_NAME "libdaemon"
    SUFFIX ".so"
)

# Strip debug symbols from the shipped binary. The daemon is started by the
# root shell, so a small binary keeps the app package small and reduces the
# number of pages that have to be faulted in at startup.
if(NOT CMAKE_BUILD_TYPE STREQUAL "Debug")
    find_program(SISOLATION_STRIP llvm-strip strip)
    if(SISOLATION_STRIP)
        add_custom_command(TARGET daemon POST_BUILD
            COMMAND ${SISOLATION_STRIP} --strip-unneeded
                    $<TARGET_FILE:daemon>
            COMMENT "Stripping daemon binary"
        )
    endif()
endif()

# --------------------------------------------------------------------------
# mount worker (separate executable, one process per mount task)
# --------------------------------------------------------------------------
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../mount-worker
                 ${CMAKE_BINARY_DIR}/mount-worker-build)
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../zygisk/CMakeLists.txt")
    add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../zygisk ${CMAKE_BINARY_DIR}/zygisk-build)
endif()

# --------------------------------------------------------------------------
# host unit tests
# --------------------------------------------------------------------------
if(SISOLATION_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

