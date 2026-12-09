# V8 Integration for jsengine

## Status

V8 backend implementation is complete and working with MGFX + Skia Graphite.

- jsengine unit tests: **85/86 pass**
- MGFX JS examples: **51/51 pass**
  - 33 Canvas 2D examples (games, demos, effects)
  - 15 WebGPU examples (compute, 3D, rendering)
  - 3 Litegraph examples (node graph UI)

## Build Options

```cmake
# Enable V8 backend (disables QuickJS)
-DJSENGINE_BACKEND_V8=ON

# For MGFX integration
-DMGFX_ENABLE_JS_V8=ON
```

## Usage

```bash
# Build with V8
cmake -B build -G Ninja -DMGFX_ENABLE_JS_V8=ON
cmake --build build

# Run with V8 engine
./build/js_canvas_demo --engine v8 scripts/tetris.js
```

## Abseil Symbol Conflict Resolution

Both V8 and Dawn (Skia's Graphite backend) statically link abseil, causing duplicate symbol warnings. This is resolved using:

**macOS:** `-Wl,-force_load` loads V8's abseil symbols first, then Dawn's duplicates are ignored
**Windows:** nothing is needed. The static library from olilarkin/v8-builder is built without zlib and with its abseil in a namespace of its own (`absl::v8_monolith`), so it has no symbols in common with Dawn or Skia
**Linux:** `--allow-multiple-definition` allows multiple definitions

The linker shows warnings but builds successfully:
```
ld: warning: duplicate symbol 'absl::container_internal::kSooControl' in:
    libv8_monolith.a
    libdawn_combined.a
```

## Where the Library Is

CMake looks for V8 in `third_party/v8`: the headers in `include/`, and the library beside them (`libv8_monolith.a` or `v8_monolith.lib`) or, for a shared package, in `lib/`. `-DJSENGINE_V8_DIR=<folder>` names another folder, so a project that includes jsengine can use a V8 it fetches itself.

## The Sandbox

A V8 built with its sandbox cannot make an `ArrayBuffer` from memory that is not its own, so with such a library an external `ArrayBuffer` is a copy (`JSENGINE_V8_SANDBOXED_ARRAYBUFFERS`), and the tests that expect it to share the memory fail. The static libraries from olilarkin/v8-builder are built without the sandbox from `v14.5.201.7-1` on; the ones before that have it.

jsengine has to be compiled the way V8 was built, or V8 stops when it starts. `CMakeLists.txt` reads `third_party/v8/gn-args_<OS>.txt`, which comes in those archives, to see whether the sandbox is on, and takes it to be on when the file is not there. `-DJSENGINE_V8_SANDBOX=ON` or `OFF` says so directly.

## Windows

The static library (`third_party/v8/v8_monolith.lib`, from olilarkin/v8-builder) is built with clang-cl against Microsoft's C++ standard library, so MSVC can link it. The shared package from danielraffel/v8-builder is built against Chromium's libc++ and cannot be linked by MSVC: V8's API passes standard library types.

The library uses the static release C runtime, and the whole program has to use the same one. `CMakeLists.txt` sets `CMAKE_MSVC_RUNTIME_LIBRARY` to `MultiThreaded` when it finds the library and the variable is not set, for debug configurations as well. A project that includes jsengine has to build its own targets that way.

## Known Issues

### 1. Finalizer Timing

V8 finalizers (weak callbacks) are triggered by garbage collection, which doesn't run immediately when objects go out of scope. This differs from QuickJS behavior where finalizers run more promptly.

The `ClassTest.FinalizerCalled` test fails because it expects immediate finalization. This is a behavioral difference, not a bug.

## Implementation Notes

### Files Added/Modified

- `src/v8/v8_engine.cpp` - V8 backend implementation
- `include/jsengine/engine.h` - Added V8 factory function and conditional compilation
- `CMakeLists.txt` - V8 build option and library linking

### V8 Prebuilts

V8 prebuilt library copied from Mystral:
- `third_party/v8/libv8_monolith.a` (~62MB)
- `third_party/v8/include/` - V8 headers

### Architecture

The V8 backend follows the same patterns as QuickJS:
- `V8Engine` class implements `Engine` interface
- `V8Context` class implements `Context` interface
- Values wrap `v8::Persistent<v8::Value>*` handles
- Native functions use `v8::External` to pass callback pointers
- Private data uses `v8::Private` properties
- Finalizers use weak callbacks with GC hints

### Backend Selection

Backends are mutually exclusive at compile time:
- When `JSENGINE_BACKEND_V8=ON`, QuickJS is automatically disabled
- Runtime engine selection available via `createEngine(EngineType)`
- Default engine determined by `defaultEngineType()` based on what's compiled in
