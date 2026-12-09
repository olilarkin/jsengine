cmake_minimum_required(VERSION 3.20)
project(jsengine VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(JSENGINE_BUILD_TESTS "Build tests" ON)
option(JSENGINE_BUILD_EXAMPLES "Build examples" OFF)
option(JSENGINE_BACKEND_QUICKJS "Enable QuickJS backend" ON)
option(JSENGINE_BACKEND_V8 "Enable V8 backend (mutually exclusive with QuickJS/JSC)" OFF)
option(JSENGINE_BACKEND_JSC "Enable JavaScriptCore backend (Apple only)" OFF)

# Where the prebuilt V8 is: its headers in include/, and the library. A
# project that includes jsengine can point this at a V8 of its own, and then
# nothing has to be put in this folder.
set(JSENGINE_V8_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/v8" CACHE PATH "Folder with the prebuilt V8")

# Mutual exclusivity: V8 > JSC > QuickJS
if(JSENGINE_BACKEND_V8)
    set(JSENGINE_BACKEND_JSC OFF CACHE BOOL "" FORCE)
    set(JSENGINE_BACKEND_QUICKJS OFF CACHE BOOL "" FORCE)
    message(STATUS "jsengine: Using V8 backend (JSC/QuickJS disabled)")
elseif(JSENGINE_BACKEND_JSC)
    set(JSENGINE_BACKEND_QUICKJS OFF CACHE BOOL "" FORCE)
    message(STATUS "jsengine: Using JavaScriptCore backend (QuickJS disabled)")
endif()

# QuickJS backend (quickjs-ng)
if(JSENGINE_BACKEND_QUICKJS)
    set(QUICKJS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/quickjs-ng")

    if(NOT EXISTS "${QUICKJS_DIR}/quickjs.h")
        message(FATAL_ERROR "quickjs-ng not found. Run: git submodule update --init")
    endif()

    # Disable quickjs-ng CLI/test/example targets we don't need
    set(QJS_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    add_subdirectory(third_party/quickjs-ng EXCLUDE_FROM_ALL)
endif()

# The static V8 for Windows (v8_monolith.lib) is built with the static release
# C runtime, and the linker refuses to mix it with another one (LNK2038), so
# the targets made from here on use it. It is the release runtime in debug
# configurations too. A project that includes jsengine has to build its own
# targets the same way.
if(JSENGINE_BACKEND_V8 AND WIN32 AND EXISTS "${JSENGINE_V8_DIR}/v8_monolith.lib")
    if(NOT DEFINED CMAKE_MSVC_RUNTIME_LIBRARY)
        set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded")
    endif()
    message(STATUS "jsengine: v8_monolith.lib needs CMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded for the whole program (it is ${CMAKE_MSVC_RUNTIME_LIBRARY})")
endif()

# Collect backend sources
set(JSENGINE_SOURCES "")

if(JSENGINE_BACKEND_QUICKJS)
    list(APPEND JSENGINE_SOURCES
        src/quickjs/quickjs_engine.cpp
        src/quickjs/quickjs_context.cpp
        src/quickjs/quickjs_value.cpp
    )
endif()

add_library(jsengine STATIC ${JSENGINE_SOURCES})
target_include_directories(jsengine PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_features(jsengine PUBLIC cxx_std_20)

if(JSENGINE_BACKEND_QUICKJS)
    target_include_directories(jsengine PRIVATE ${QUICKJS_DIR})
    target_link_libraries(jsengine PRIVATE qjs)
    target_compile_definitions(jsengine PUBLIC JSENGINE_QUICKJS)
endif()

# V8 backend
if(JSENGINE_BACKEND_V8)
    set(V8_DIR "${JSENGINE_V8_DIR}")
    set(V8_INCLUDE_DIR "${V8_DIR}/include")
    set(V8_STATIC_MONOLITH OFF)
    set(V8_SHARED_LIBRARY OFF)
    set(V8_LIB "")
    set(V8_IMPLIB "")
    set(JSENGINE_V8_RUNTIME_LIBRARY "")

    if(WIN32 AND EXISTS "${V8_DIR}/v8_monolith.lib")
        set(V8_STATIC_MONOLITH ON)
        set(V8_LIB "${V8_DIR}/v8_monolith.lib")
    elseif(NOT WIN32 AND EXISTS "${V8_DIR}/libv8_monolith.a")
        set(V8_STATIC_MONOLITH ON)
        set(V8_LIB "${V8_DIR}/libv8_monolith.a")
    elseif(WIN32 AND EXISTS "${V8_DIR}/lib/v8.dll.lib")
        set(V8_SHARED_LIBRARY ON)
        set(V8_IMPLIB "${V8_DIR}/lib/v8.dll.lib")
        set(V8_LIB "${V8_DIR}/lib/v8.dll")
        set(JSENGINE_V8_RUNTIME_LIBRARY "${V8_LIB}")
    elseif(APPLE AND EXISTS "${V8_DIR}/lib/libv8.dylib")
        set(V8_SHARED_LIBRARY ON)
        set(V8_LIB "${V8_DIR}/lib/libv8.dylib")
        set(JSENGINE_V8_RUNTIME_LIBRARY "${V8_LIB}")
    elseif(UNIX AND EXISTS "${V8_DIR}/lib/libv8.so")
        set(V8_SHARED_LIBRARY ON)
        set(V8_LIB "${V8_DIR}/lib/libv8.so")
        set(JSENGINE_V8_RUNTIME_LIBRARY "${V8_LIB}")
    endif()

    if(V8_LIB AND EXISTS "${V8_INCLUDE_DIR}/v8.h")
        if(V8_SHARED_LIBRARY)
            add_library(v8_backend SHARED IMPORTED)
            if(WIN32)
                set_target_properties(v8_backend PROPERTIES
                    IMPORTED_LOCATION "${V8_LIB}"
                    IMPORTED_IMPLIB "${V8_IMPLIB}"
                    INTERFACE_INCLUDE_DIRECTORIES "${V8_INCLUDE_DIR}"
                )
            else()
                set_target_properties(v8_backend PROPERTIES
                    IMPORTED_LOCATION "${V8_LIB}"
                    INTERFACE_INCLUDE_DIRECTORIES "${V8_INCLUDE_DIR}"
                )
            endif()
        else()
            add_library(v8_backend STATIC IMPORTED)
            set_target_properties(v8_backend PROPERTIES
                IMPORTED_LOCATION "${V8_LIB}"
                INTERFACE_INCLUDE_DIRECTORIES "${V8_INCLUDE_DIR}"
            )
        endif()

        target_sources(jsengine PRIVATE src/v8/v8_engine.cpp)
        target_compile_definitions(jsengine PUBLIC JSENGINE_V8)

        if(V8_STATIC_MONOLITH)
            # jsengine has to be compiled with the settings V8 was built with,
            # or V8 stops when it starts. The static libraries have pointer
            # compression. Whether they have the sandbox depends on the build:
            # the archives from olilarkin/v8-builder come with the arguments
            # V8 was built with, which say. Without that file the sandbox is
            # taken to be on, V8's default. Set JSENGINE_V8_SANDBOX to say so
            # yourself.
            if(NOT DEFINED JSENGINE_V8_SANDBOX)
                set(JSENGINE_V8_SANDBOX ON)
                file(GLOB V8_GN_ARGS_FILES "${V8_DIR}/gn-args_*.txt")
                if(V8_GN_ARGS_FILES)
                    list(GET V8_GN_ARGS_FILES 0 V8_GN_ARGS_FILE)
                    file(READ "${V8_GN_ARGS_FILE}" V8_GN_ARGS)
                    if(V8_GN_ARGS MATCHES "v8_enable_sandbox[\r\n]+ +Current value = false")
                        set(JSENGINE_V8_SANDBOX OFF)
                    endif()
                endif()
            endif()
            message(STATUS "jsengine: V8 sandbox: ${JSENGINE_V8_SANDBOX}")

            target_compile_definitions(jsengine PUBLIC V8_COMPRESS_POINTERS)
            if(JSENGINE_V8_SANDBOX)
                # A sandboxed V8 cannot make an ArrayBuffer from memory that
                # is not its own, so an external ArrayBuffer is a copy
                target_compile_definitions(jsengine PUBLIC
                    V8_ENABLE_SANDBOX
                    JSENGINE_V8_SANDBOXED_ARRAYBUFFERS
                )
            endif()
        elseif(WIN32)
            # The sealed shared Windows V8 artifact is built with pointer compression.
            target_compile_definitions(jsengine PUBLIC V8_COMPRESS_POINTERS)
        endif()

        # V8 include directories (for v8.h, etc.)
        target_include_directories(jsengine PRIVATE "${V8_INCLUDE_DIR}")

        # MSVC needs /Zc:__cplusplus to report correct C++ version (V8 headers check it)
        if(MSVC)
            target_compile_options(jsengine PUBLIC /Zc:__cplusplus)
        endif()

        if(V8_SHARED_LIBRARY)
            target_link_libraries(jsengine PRIVATE v8_backend)
            if(APPLE)
                target_link_options(jsengine PUBLIC "LINKER:-rpath,@loader_path")
            elseif(UNIX AND NOT WIN32)
                target_link_options(jsengine PUBLIC "LINKER:-rpath,\$ORIGIN")
                target_link_libraries(jsengine PRIVATE pthread dl)
            endif()
        elseif(APPLE)
            # Use -force_load to load V8's abseil symbols first, before Dawn's
            # This resolves duplicate symbol conflicts when using V8 + Skia Graphite (Dawn)
            target_link_libraries(jsengine PUBLIC "-Wl,-force_load,${V8_LIB}")
            target_link_libraries(jsengine PRIVATE "-framework CoreFoundation" "-framework Foundation" "-framework Security")
            # Dead strip to remove unused duplicate symbols
            target_link_options(jsengine PUBLIC "LINKER:-dead_strip")
        elseif(WIN32)
            # The system libraries are the ones V8 uses. Nothing is needed to
            # link next to Skia and Dawn: the library is built without zlib
            # and with its abseil in a namespace of its own.
            target_link_libraries(jsengine PRIVATE v8_backend winmm dbghelp ws2_32 advapi32)
        else()
            # The static library for Linux (olilarkin/v8-builder) is built with
            # GCC against libstdc++, which GCC and Clang both use there unless
            # they are told otherwise, so nothing is said about the standard
            # library or the linker.
            target_link_libraries(jsengine PRIVATE v8_backend)
            target_link_libraries(jsengine PRIVATE pthread dl)
            # V8's abseil and zlib are hidden in that library, so nothing
            # should be defined twice next to Dawn and Skia. This stays until
            # that has been tried.
            target_link_options(jsengine PUBLIC "LINKER:--allow-multiple-definition")
        endif()
    else()
        message(FATAL_ERROR "V8 backend requested but no supported V8 artifact was found under ${V8_DIR}")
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

function(jsengine_copy_v8_runtime target_name)
    if(JSENGINE_V8_RUNTIME_LIBRARY)
        add_custom_command(TARGET ${target_name} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${JSENGINE_V8_RUNTIME_LIBRARY}"
                "$<TARGET_FILE_DIR:${target_name}>"
            VERBATIM
        )
    endif()
endfunction()

if(JSENGINE_BUILD_EXAMPLES)
    add_subdirectory(examples)
endif()

# Tests
if(JSENGINE_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
