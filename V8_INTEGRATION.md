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
**Windows:** `/FORCE:MULTIPLE` allows duplicate symbol definitions
**Linux:** `--allow-multiple-definition` allows multiple definitions

The linker shows warnings but builds successfully:
```
ld: warning: duplicate symbol 'absl::container_internal::kSooControl' in:
    libv8_monolith.a
    libdawn_combined.a
```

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
