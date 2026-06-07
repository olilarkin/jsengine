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
)

target_link_libraries(jsengine_tests PRIVATE
    jsengine
    GTest::gtest
    GTest::gtest_main
)

if(JSENGINE_V8_RUNTIME_LIBRARY)
    add_custom_command(TARGET jsengine_tests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${JSENGINE_V8_RUNTIME_LIBRARY}"
            "$<TARGET_FILE_DIR:jsengine_tests>"
        VERBATIM
    )
endif()

# Register tests with CTest
include(GoogleTest)
gtest_discover_tests(jsengine_tests)
