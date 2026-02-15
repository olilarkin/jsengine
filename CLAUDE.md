# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## Project Overview

jsengine is a C++20 JavaScript engine abstraction library supporting three backends: QuickJS (default), V8, and JavaScriptCore (Apple-only). Only one backend is compiled at a time.

## Build Commands

```bash
# Configure and build (Ninja recommended)
cmake -B build -G Ninja
cmake --build build

# Run all tests
ctest --test-dir build

# Run a single test (by test executable name)
ctest --test-dir build -R test_basic

# Select backend at configure time (mutually exclusive)
cmake -B build -G Ninja -DJSENGINE_BACKEND_QUICKJS=ON   # default
cmake -B build -G Ninja -DJSENGINE_BACKEND_V8=ON
cmake -B build -G Ninja -DJSENGINE_BACKEND_JSC=ON       # Apple only
```

## Architecture

**Public API** (`include/jsengine/`): Three abstract interfaces — `Engine` (creates contexts, manages GC/memory), `Context` (eval, value creation, class registration, globals), and `Value` (RAII wrapper with automatic refcounting, type checks, property access, function calls).

**Backend implementations** (`src/`): Each backend (`quickjs/`, `v8/`, `jsc/`) implements Engine and Context. Value is backend-agnostic — it holds a Context pointer and an opaque `void*` handle. Backend selection is compile-time via CMake options, exposed as `JSENGINE_QUICKJS`, `JSENGINE_V8`, or `JSENGINE_JSC` defines.

**Key design decisions:**
- `createEngine()` uses constexpr to pick the compiled-in backend
- Private data uses engine-specific mechanisms (QuickJS opaque pointers, V8 private properties, JSC global maps)
- External ArrayBuffers are zero-copy with user-provided free callbacks
- QuickJS is built as a separate CMake object library to avoid its `version` file conflicting with the C++ `<version>` header

**Dependencies:** QuickJS via git submodule (`third_party/quickjs`), V8 requires prebuilt monolith at `third_party/v8/libv8_monolith.a`, JSC uses system framework. Google Test is auto-fetched via CMake FetchContent.

## Tests

Five test files in `tests/`: `test_basic.cpp`, `test_values.cpp`, `test_functions.cpp`, `test_classes.cpp`, `test_arraybuffer.cpp`. All use Google Test. Known backend-specific failures: V8 has one finalizer timing test that may fail (GC non-determinism), JSC has one filename-in-error test that fails (different error format).

## Backend Notes

- **V8** has platform-specific linker flags to handle abseil duplicate symbols (see `CMakeLists.txt` and `V8_INTEGRATION.md`)
- **JSC** is Objective-C++ (`.mm` file), Apple-only, no ES module support, no memory limit API
- **QuickJS** has BigNum enabled and suppresses compiler warnings on third-party C code
