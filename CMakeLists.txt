cmake_minimum_required(VERSION 3.20)
project(jsengine VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(JSENGINE_BUILD_TESTS "Build tests" ON)
option(JSENGINE_BACKEND_QUICKJS "Enable QuickJS backend" ON)

# QuickJS backend
if(JSENGINE_BACKEND_QUICKJS)
    set(QUICKJS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/quickjs")

    if(NOT EXISTS "${QUICKJS_DIR}/quickjs.h")
        message(FATAL_ERROR "QuickJS not found. Run: git submodule update --init")
    endif()

    # Build QuickJS as a static library
    set(QUICKJS_SOURCES
        ${QUICKJS_DIR}/quickjs.c
        ${QUICKJS_DIR}/libregexp.c
        ${QUICKJS_DIR}/libunicode.c
        ${QUICKJS_DIR}/cutils.c
        ${QUICKJS_DIR}/dtoa.c
    )

    add_library(quickjs STATIC ${QUICKJS_SOURCES})
    # Use SYSTEM to avoid conflicts with C++ headers (QuickJS has a 'version' file)
    target_include_directories(quickjs SYSTEM PUBLIC ${QUICKJS_DIR})
    target_compile_definitions(quickjs PRIVATE
        CONFIG_VERSION="2024-02-14"
        CONFIG_BIGNUM
    )

    # Suppress warnings in QuickJS (third-party code)
    if(CMAKE_C_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(quickjs PRIVATE -w)
    endif()
endif()

# jsengine library
set(JSENGINE_SOURCES
    src/quickjs/quickjs_engine.cpp
    src/quickjs/quickjs_context.cpp
    src/quickjs/quickjs_value.cpp
)

add_library(jsengine STATIC ${JSENGINE_SOURCES})
target_include_directories(jsengine PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_features(jsengine PUBLIC cxx_std_20)

if(JSENGINE_BACKEND_QUICKJS)
    target_link_libraries(jsengine PRIVATE quickjs)
    target_compile_definitions(jsengine PUBLIC JSENGINE_QUICKJS)
    # Use SYSTEM to avoid conflicts with C++ headers (QuickJS has a 'version' file)
    target_include_directories(jsengine SYSTEM PRIVATE ${QUICKJS_DIR})
endif()

# Compiler warnings for our code
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(jsengine PRIVATE -Wall -Wextra -Wpedantic)
endif()

# Tests
if(JSENGINE_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
