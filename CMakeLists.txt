cmake_minimum_required(VERSION 3.20)
project(jsengine VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(JSENGINE_BUILD_TESTS "Build tests" ON)
option(JSENGINE_BACKEND_QUICKJS "Enable QuickJS backend" ON)
option(JSENGINE_BACKEND_V8 "Enable V8 backend (mutually exclusive with QuickJS/JSC)" OFF)
option(JSENGINE_BACKEND_JSC "Enable JavaScriptCore backend (Apple only)" OFF)

# Mutual exclusivity: V8 > JSC > QuickJS
if(JSENGINE_BACKEND_V8)
    set(JSENGINE_BACKEND_JSC OFF CACHE BOOL "" FORCE)
    set(JSENGINE_BACKEND_QUICKJS OFF CACHE BOOL "" FORCE)
    message(STATUS "jsengine: Using V8 backend (JSC/QuickJS disabled)")
elseif(JSENGINE_BACKEND_JSC)
    set(JSENGINE_BACKEND_QUICKJS OFF CACHE BOOL "" FORCE)
    message(STATUS "jsengine: Using JavaScriptCore backend (QuickJS disabled)")
endif()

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

# jsengine library - start with empty sources
set(JSENGINE_SOURCES "")

# QuickJS sources - compiled separately to avoid include path conflicts
if(JSENGINE_BACKEND_QUICKJS)
    # Create object library for QuickJS backend with isolated include paths
    add_library(jsengine_quickjs OBJECT
        src/quickjs/quickjs_engine.cpp
        src/quickjs/quickjs_context.cpp
        src/quickjs/quickjs_value.cpp
    )
    target_include_directories(jsengine_quickjs PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
    # QuickJS directory contains a 'version' file that conflicts with C++ <version> header
    # Using SYSTEM and placing BEFORE public includes to minimize conflicts
    target_include_directories(jsengine_quickjs SYSTEM BEFORE PRIVATE ${QUICKJS_DIR})
    target_compile_features(jsengine_quickjs PUBLIC cxx_std_20)
    target_compile_definitions(jsengine_quickjs PUBLIC JSENGINE_QUICKJS)
    target_link_libraries(jsengine_quickjs PRIVATE quickjs)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(jsengine_quickjs PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endif()

add_library(jsengine STATIC ${JSENGINE_SOURCES})
target_include_directories(jsengine PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_features(jsengine PUBLIC cxx_std_20)

if(JSENGINE_BACKEND_QUICKJS)
    target_sources(jsengine PRIVATE $<TARGET_OBJECTS:jsengine_quickjs>)
    target_link_libraries(jsengine PRIVATE quickjs)
    target_compile_definitions(jsengine PUBLIC JSENGINE_QUICKJS)
endif()

# V8 backend
if(JSENGINE_BACKEND_V8)
    set(V8_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/v8")
    set(V8_LIB "${V8_DIR}/libv8_monolith.a")

    if(EXISTS ${V8_LIB})
        add_library(v8_monolith STATIC IMPORTED)
        set_target_properties(v8_monolith PROPERTIES
            IMPORTED_LOCATION ${V8_LIB}
            INTERFACE_INCLUDE_DIRECTORIES ${V8_DIR}/include
        )

        target_sources(jsengine PRIVATE src/v8/v8_engine.cpp)
        target_compile_definitions(jsengine PUBLIC JSENGINE_V8)
        # V8 include directories (for v8.h, etc.)
        target_include_directories(jsengine PRIVATE ${V8_DIR}/include)

        if(APPLE)
            # Use -force_load to load V8's abseil symbols first, before Dawn's
            # This resolves duplicate symbol conflicts when using V8 + Skia Graphite (Dawn)
            target_link_libraries(jsengine PUBLIC "-Wl,-force_load,${V8_LIB}")
            target_link_libraries(jsengine PRIVATE "-framework CoreFoundation")
            # Dead strip to remove unused duplicate symbols
            target_link_options(jsengine PUBLIC "LINKER:-dead_strip")
        elseif(WIN32)
            target_link_libraries(jsengine PRIVATE v8_monolith)
            # Allow duplicate symbol definitions on Windows
            target_link_options(jsengine PUBLIC "LINKER:/FORCE:MULTIPLE")
        else()
            target_link_libraries(jsengine PRIVATE v8_monolith)
            target_link_libraries(jsengine PRIVATE pthread dl)
            # Allow multiple definitions on Linux
            target_link_options(jsengine PUBLIC "LINKER:--allow-multiple-definition")
        endif()
    else()
        message(WARNING "V8 library not found at ${V8_LIB}. V8 backend disabled.")
    endif()
endif()

# JSC backend (Apple only)
if(JSENGINE_BACKEND_JSC)
    if(APPLE)
        find_library(JAVASCRIPTCORE_FRAMEWORK JavaScriptCore REQUIRED)
        target_sources(jsengine PRIVATE src/jsc/jsc_engine.mm)
        target_compile_definitions(jsengine PUBLIC JSENGINE_JSC)
        target_link_libraries(jsengine PRIVATE ${JAVASCRIPTCORE_FRAMEWORK})
        # Enable Objective-C++ for JSC
        set_source_files_properties(src/jsc/jsc_engine.mm PROPERTIES
            COMPILE_FLAGS "-x objective-c++"
        )
    else()
        message(FATAL_ERROR "JavaScriptCore is only available on Apple platforms")
    endif()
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
