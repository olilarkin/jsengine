# AGENTS.md

This file provides guidance to coding agents working with code in this repository.

## Project Overview

jsengine is a C++20 JavaScript engine abstraction library supporting three backends: QuickJS (default), V8, and JavaScriptCore (Apple-only). Only one backend is compiled at a time.

## Build Commands

```bash
# Configure and build (Ninja recommended)
cmake -B build -G Ninja
cmake --build build

# Run all tests
ctest --test-dir build

# Run some of the tests: a suite, or one test (the names in TEST and TEST_F)
ctest --test-dir build -R ValueTest
ctest --test-dir build -R PromiseTest.CallRunsPromiseJobs --output-on-failure

# Select backend at configure time (mutually exclusive)
cmake -B build -G Ninja -DJSENGINE_BACKEND_QUICKJS=ON   # default
cmake -B build -G Ninja -DJSENGINE_BACKEND_V8=ON
cmake -B build -G Ninja -DJSENGINE_BACKEND_JSC=ON       # Apple only
```

### Building with MSVC on Windows

MSVC's `cl.exe` is not on PATH by default. Use PowerShell to enter the VS Developer Shell before running CMake:

```powershell
Import-Module "C:\Program Files\Microsoft Visual Studio\2022\Community\Common7\Tools\Microsoft.VisualStudio.DevShell.dll"
Enter-VsDevShell -VsInstallPath "C:\Program Files\Microsoft Visual Studio\2022\Community" -DevCmdArguments '-arch=amd64' -SkipAutomaticLocation

cmake -B build-msvc -G Ninja -DCMAKE_C_COMPILER=cl -DCMAKE_CXX_COMPILER=cl
cmake --build build-msvc
ctest --test-dir build-msvc
```

Use a separate build directory (`build-msvc`) to avoid conflicts with Clang builds. The VS Developer Shell must be active for both configure and build steps (Ninja needs `cl.exe` on PATH).

## Architecture

**Public API** (`include/jsengine/`): Three abstract interfaces — `Engine` (creates contexts, manages GC/memory), `Context` (eval, value creation, class registration, globals), and `Value` (RAII wrapper with automatic refcounting, type checks, property access, function calls).

**Backend implementations** (`src/`): Each backend (`quickjs/`, `v8/`, `jsc/`) implements Engine and Context. Value is backend-agnostic — it holds a Context pointer and an opaque `void*` handle. Backend selection is compile-time via CMake options, exposed as `JSENGINE_QUICKJS`, `JSENGINE_V8`, or `JSENGINE_JSC` defines.

**Key design decisions:**
- `createEngine()` uses constexpr to pick the compiled-in backend
- Private data uses engine-specific mechanisms (QuickJS opaque pointers, V8 private properties, JSC private data on the object)
- A `Value` owns its handle, and must not outlive its context
- An exception that is pending when a native function returns is thrown into the script
- Separate engines can be used on separate threads; one engine cannot
- External ArrayBuffers are zero-copy (a copy if V8 has its sandbox), with user-provided free callbacks

**Dependencies:** quickjs-ng via git submodule (`third_party/quickjs-ng`), V8 needs a prebuilt library in `third_party/v8` or `JSENGINE_V8_DIR` (see `README.md`), JSC uses system framework. Google Test is auto-fetched via CMake FetchContent.

## Tests

Eight test files in `tests/`: `test_basic.cpp`, `test_values.cpp`, `test_functions.cpp`, `test_classes.cpp`, `test_arraybuffer.cpp`, `test_modules.cpp`, `test_promises.cpp`, and `test_memory.cpp`, which is an executable of its own because it replaces `operator new`. All use Google Test, and all pass on every backend. Tests of what JSC does not support are compiled out there.

CI (`.github/workflows/ci.yml`) also runs them with ASan + UBSan and TSan. To do that locally, set `CFLAGS` and `CXXFLAGS` to `-fsanitize=address,undefined` when configuring a new build directory, and `UBSAN_OPTIONS=halt_on_error=1` when running, as UBSan only prints otherwise. On Linux, also configure with `-DJSENGINE_BUILD_MEMORY_TESTS=OFF`.

## Backend Notes

- **V8** has platform-specific linker flags to handle abseil duplicate symbols (see `CMakeLists.txt` and the V8 section of `README.md`)
- **JSC** is Objective-C++ (`.mm` file), Apple-only, no ES module support, no memory limit API, and never calls the unhandled-rejection handler (its C API does not report rejections)
- **QuickJS** uses quickjs-ng (`third_party/quickjs-ng`), an actively maintained fork with native CMake and MSVC support. Built via `add_subdirectory` with `EXCLUDE_FROM_ALL` to skip its CLI/test targets
