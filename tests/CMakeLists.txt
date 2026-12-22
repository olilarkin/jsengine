# Download and build GoogleTest
include(FetchContent)
FetchContent_Declare(googletest
    GIT_REPOSITORY https://github.com/google/googletest.git
    GIT_TAG v1.14.0
    GIT_SHALLOW TRUE
)

# Prevent GoogleTest from overriding our compiler/linker options
set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)

FetchContent_MakeAvailable(googletest)

# Test executable
add_executable(jsengine_tests
    test_basic.cpp
    test_values.cpp
    test_functions.cpp
    test_classes.cpp
    test_arraybuffer.cpp
    test_modules.cpp
    test_promises.cpp
)

target_link_libraries(jsengine_tests PRIVATE
    jsengine
    GTest::gtest
    GTest::gtest_main
)

jsengine_copy_v8_runtime(jsengine_tests)

# Replaces the global operator new to count allocations, so it is kept apart
# from the other tests
add_executable(jsengine_memory_tests
    test_memory.cpp
)

target_link_libraries(jsengine_memory_tests PRIVATE
    jsengine
    GTest::gtest
    GTest::gtest_main
)

jsengine_copy_v8_runtime(jsengine_memory_tests)

# Register tests with CTest
include(GoogleTest)
gtest_discover_tests(jsengine_tests)
gtest_discover_tests(jsengine_memory_tests)
