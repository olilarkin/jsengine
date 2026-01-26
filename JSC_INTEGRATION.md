# JavaScriptCore Backend for jsengine

## Overview

JavaScriptCore (JSC) is a third JavaScript engine backend option for the jsengine module. JSC is Apple's built-in JavaScript engine, available as a free system framework on macOS and iOS. This makes it a zero-cost option for Apple platform deployments.

## Usage

### Build Configuration

Enable JSC backend in CMake:

```bash
# For jsengine standalone
cmake -B build -DJSENGINE_BACKEND_JSC=ON
cmake --build build

# For MGFX
cmake -B build/release -DMGFX_ENABLE_JS_JSC=ON
cmake --build build/release
```

### Runtime Selection

When using MGFX's js_canvas_demo:

```bash
./build/release/js_canvas_demo --engine jsc script.js
```

Programmatically:

```cpp
#include "mgfx_js.h"

// Set default engine type before creating JsContext
mgfx::JsContext::setDefaultEngineType(mgfx::JsEngineType::JavaScriptCore);

auto jsCtx = std::make_unique<mgfx::JsContext>(window);
```

## Backend Comparison

| Feature | QuickJS | V8 | JSC |
|---------|---------|-----|-----|
| Size | ~300KB | ~10MB | 0 (system) |
| Performance | Interpreter | JIT | JIT |
| ES Modules | Yes | Yes | No |
| Memory Limit API | Yes | Yes | No |
| Platforms | All | All | Apple only |
| Cost | LGPL | BSD-3 | Free (system) |

## Known Limitations

1. **ES Modules**: JSC's C API doesn't support ES modules. `evalModule()` evaluates code as a regular script with a warning.

2. **Memory Limit**: `setMemoryLimit()` is a no-op as JSC doesn't expose this API.

3. **Filename in Errors**: Error messages may not include the source filename in the same format as QuickJS.

4. **Apple Platforms Only**: JSC is only available on macOS and iOS.

## Implementation Details

### Value Handling

JSC values are wrapped in `JSCValueHandle` which uses `JSValueProtect`/`JSValueUnprotect` for GC protection:

```cpp
struct JSCValueHandle {
    JSValueRef value;
    JSGlobalContextRef context;
    bool protected_ = false;
};
```

### Native Function Callbacks

Native functions are registered via `JSObjectMakeFunctionWithCallback`. Context lookup uses a global map since JSC doesn't support private data on function objects created this way:

```cpp
static std::unordered_map<JSGlobalContextRef, JSCContext*> g_contextMap;
```

### Class Finalizers

Finalizers are called:
1. Automatically by JSC's GC when objects become unreachable
2. Manually during context destruction to ensure cleanup

This ensures deterministic cleanup even with JSC's non-deterministic GC timing.

## Test Results

84/85 unit tests pass (98.8%):
- **EvalTest.FilenameInError**: Fails due to JSC's different error message format (expected)

## Files

- `src/jsc/jsc_engine.mm` - JSC backend implementation
- `JSC_INTEGRATION.md` - This documentation
