cmake_minimum_required(VERSION 3.22)

project(mcp_client
    VERSION 0.1.0
    DESCRIPTION "Model Context Protocol client SDK in pure C23"
    LANGUAGES C)

# ---------------------------------------------------------------------------
# Options
# ---------------------------------------------------------------------------
option(MCP_WITH_TLS        "Enable HTTPS transport via OpenSSL"            ON)
option(MCP_BUILD_EXAMPLES  "Build example binaries"                        ON)
option(MCP_BUILD_TESTS     "Build tests"                                   ON)
option(MCP_DEV_WARNINGS    "Enable strict warnings for library development" OFF)
option(MCP_SANITIZERS      "Enable ASan+UBSan in Debug builds"             OFF)
# BUILD_SHARED_LIBS is a standard CMake option; respected below.

# Only pin the compiler when nothing else chose one. Downstream projects that
# embed us via add_subdirectory() must be free to use their own compiler.
if(NOT CMAKE_C_COMPILER AND NOT CMAKE_C_COMPILER_FORCED)
    # noop — leave CMake to detect
endif()

# We need C23 for this project, but if the consumer already set a higher
# standard we won't downgrade them.
if(NOT DEFINED CMAKE_C_STANDARD OR CMAKE_C_STANDARD LESS 23)
    set(CMAKE_C_STANDARD 23)
endif()
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Debug)
endif()

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

# ---------------------------------------------------------------------------
# Library
# ---------------------------------------------------------------------------
set(MCP_SOURCES
    src/mcp_json.c
    src/mcp_transport_stdio.c
    src/mcp_transport_http.c
    src/mcp_client.c)

if(MCP_WITH_TLS)
    list(APPEND MCP_SOURCES src/mcp_tls_openssl.c)
endif()

add_library(mcp_client ${MCP_SOURCES})
add_library(mcp_client::mcp_client ALIAS mcp_client)

target_include_directories(mcp_client
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src)

set_target_properties(mcp_client PROPERTIES
    VERSION   ${PROJECT_VERSION}
    SOVERSION ${PROJECT_VERSION_MAJOR}
    C_VISIBILITY_PRESET hidden
    POSITION_INDEPENDENT_CODE ON
    OUTPUT_NAME mcp_client)

# POSIX APIs (pipe, fork, execvp, getaddrinfo, nanosleep, etc.)
target_compile_definitions(mcp_client PRIVATE _POSIX_C_SOURCE=200809L)

# TLS wiring
if(MCP_WITH_TLS)
    find_package(OpenSSL QUIET)
    if(NOT OpenSSL_FOUND)
        message(FATAL_ERROR
            "MCP_WITH_TLS=ON but OpenSSL was not found. "
            "Install libssl-dev (Debian/Ubuntu) or disable with -DMCP_WITH_TLS=OFF.")
    endif()
    target_link_libraries(mcp_client PRIVATE OpenSSL::SSL OpenSSL::Crypto)
    target_compile_definitions(mcp_client PRIVATE MCP_WITH_TLS=1)
endif()

# Optional strict warnings — only when developing the library itself.
if(MCP_DEV_WARNINGS)
    target_compile_options(mcp_client PRIVATE
        -Wall -Wextra -Wpedantic -Wshadow
        -Wconversion -Wsign-conversion
        -Wstrict-prototypes -Wmissing-prototypes
        -Wnull-dereference -Wdouble-promotion
        -Wformat=2 -Wcast-align -Wcast-qual
        -fno-common)
endif()

if(MCP_SANITIZERS)
    target_compile_options(mcp_client PRIVATE
        $<$<CONFIG:Debug>:-g3 -O0 -fsanitize=address,undefined>)
    target_link_options(mcp_client PUBLIC
        $<$<CONFIG:Debug>:-fsanitize=address,undefined>)
endif()

# ---------------------------------------------------------------------------
# Examples
# ---------------------------------------------------------------------------
if(MCP_BUILD_EXAMPLES)
    add_executable(mcp_demo examples/demo.c)
    target_link_libraries(mcp_demo PRIVATE mcp_client)

    add_executable(mcp_demo_http examples/demo_http.c)
    target_link_libraries(mcp_demo_http PRIVATE mcp_client)

    foreach(tgt mcp_demo mcp_demo_http)
        target_compile_options(${tgt} PRIVATE -Wall -Wextra -Wpedantic)
        if(MCP_SANITIZERS)
            target_compile_options(${tgt} PRIVATE
                $<$<CONFIG:Debug>:-g3 -O0 -fsanitize=address,undefined>)
            target_link_options(${tgt} PRIVATE
                $<$<CONFIG:Debug>:-fsanitize=address,undefined>)
        endif()
    endforeach()
endif()

# ---------------------------------------------------------------------------
# Tests
# ---------------------------------------------------------------------------
if(MCP_BUILD_TESTS)
    enable_testing()

    add_executable(mcp_test_mock_server tests/mock_server.c)
    target_link_libraries(mcp_test_mock_server PRIVATE mcp_client)

    add_executable(mcp_test_json tests/test_json.c)
    target_link_libraries(mcp_test_json PRIVATE mcp_client)
    target_include_directories(mcp_test_json PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    add_test(NAME json COMMAND mcp_test_json)

    add_executable(mcp_test_client tests/test_client.c)
    add_dependencies(mcp_test_client mcp_test_mock_server)
    target_link_libraries(mcp_test_client PRIVATE mcp_client)
    target_include_directories(mcp_test_client PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_compile_definitions(mcp_test_client PRIVATE
        "MCP_MOCK_SERVER_PATH=\"$<TARGET_FILE:mcp_test_mock_server>\"")
    add_test(NAME client COMMAND mcp_test_client)

    foreach(tgt mcp_test_mock_server mcp_test_json mcp_test_client)
        target_compile_options(${tgt} PRIVATE -Wall -Wextra -Wpedantic)
        if(MCP_SANITIZERS)
            target_compile_options(${tgt} PRIVATE
                $<$<CONFIG:Debug>:-g3 -O0 -fsanitize=address,undefined>)
            target_link_options(${tgt} PRIVATE
                $<$<CONFIG:Debug>:-fsanitize=address,undefined>)
        endif()
    endforeach()
endif()

# ---------------------------------------------------------------------------
# Install / export (skipped when embedded as a subproject)
# ---------------------------------------------------------------------------
if(PROJECT_IS_TOP_LEVEL OR MCP_FORCE_INSTALL)
    install(TARGETS mcp_client
        EXPORT  mcp_clientTargets
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
        LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

    install(DIRECTORY include/mcp
        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})

    if(MCP_BUILD_EXAMPLES)
        install(TARGETS mcp_demo mcp_demo_http
            RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
    endif()

    # CMake package config
    install(EXPORT mcp_clientTargets
        FILE        mcp_clientTargets.cmake
        NAMESPACE   mcp_client::
        DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/mcp_client)

    configure_package_config_file(
        ${CMAKE_CURRENT_SOURCE_DIR}/cmake/mcp_clientConfig.cmake.in
        ${CMAKE_CURRENT_BINARY_DIR}/mcp_clientConfig.cmake
        INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/mcp_client)

    write_basic_package_version_file(
        ${CMAKE_CURRENT_BINARY_DIR}/mcp_clientConfigVersion.cmake
        VERSION       ${PROJECT_VERSION}
        COMPATIBILITY SameMajorVersion)

    install(FILES
        ${CMAKE_CURRENT_BINARY_DIR}/mcp_clientConfig.cmake
        ${CMAKE_CURRENT_BINARY_DIR}/mcp_clientConfigVersion.cmake
        DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/mcp_client)

    # pkg-config
    set(MCP_PC_REQUIRES "")
    set(MCP_PC_LIBS_PRIVATE "")
    if(MCP_WITH_TLS)
        set(MCP_PC_REQUIRES "openssl")
    endif()
    configure_file(
        ${CMAKE_CURRENT_SOURCE_DIR}/cmake/mcp_client.pc.in
        ${CMAKE_CURRENT_BINARY_DIR}/mcp_client.pc
        @ONLY)
    install(FILES ${CMAKE_CURRENT_BINARY_DIR}/mcp_client.pc
        DESTINATION ${CMAKE_INSTALL_LIBDIR}/pkgconfig)
endif()
