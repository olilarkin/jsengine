# jsengine

A minimal C++ JavaScript engine abstraction library with zero-copy data sharing and private data support.

## Features

- **Private Data** - Attach native C++ data to JS objects (`setPrivateData`/`getPrivateData`)
- **Zero-Copy ArrayBuffer** - Share memory between C++ and JS without copying
- **Clean API** - Modern C++20 API with automatic reference counting
- **Multiple Backends** - QuickJS (default), V8 or JavaScriptCore, chosen when you build

## Building

```bash
# Clone with submodules
git clone --recursive https://github.com/olilarkin/jsengine.git
cd jsengine

# Build
cmake -B build -G Ninja
cmake --build build

# Run tests
ctest --test-dir build
```

To use it in a CMake project:

```cmake
set(JSENGINE_BUILD_TESTS OFF CACHE BOOL "" FORCE)
add_subdirectory(jsengine)
target_link_libraries(my_app PRIVATE jsengine)
```

## Backends

One backend is compiled in at a time:

```bash
cmake -B build -G Ninja                              # QuickJS
cmake -B build -G Ninja -DJSENGINE_BACKEND_V8=ON     # V8
cmake -B build -G Ninja -DJSENGINE_BACKEND_JSC=ON    # JavaScriptCore
```

| | QuickJS | V8 | JavaScriptCore |
|---|---|---|---|
| Library | [quickjs-ng](https://github.com/quickjs-ng/quickjs) submodule | Prebuilt, see below | System framework |
| Tested in CI on | Linux, macOS, Windows | Linux, macOS, Windows | macOS (iOS is build only) |
| ES modules | Yes | Yes | No: `evalModule()` runs the code as a plain script |
| `Engine::gc()` | Yes | Does nothing | Does nothing |
| `Engine::setMemoryLimit()` | Yes | Does nothing | Does nothing |
| Unhandled rejection handler | Yes | Yes | Never called |
| Zero-copy ArrayBuffer | Yes | Unless V8 has its sandbox | Yes |

Separate engines can be used on separate threads. Do not use one engine, or its
contexts and values, from several threads at once. A `Value` must not outlive
its context, nor a context its engine.

### Setting up V8

Prebuilt static libraries are published by
[olilarkin/v8-builder](https://github.com/olilarkin/v8-builder/releases).
CMake looks in `third_party/v8`, or in the folder given with
`-DJSENGINE_V8_DIR=<folder>`, for the headers in `include/` and, beside that
folder, `libv8_monolith.a` or `v8_monolith.lib`. The library of a shared build
goes in `lib/`. `.github/workflows/ci.yml` shows how to unpack the archives.

- **Sandbox:** a V8 built with its sandbox cannot use outside memory, so
  external ArrayBuffers are copies. jsengine has to be compiled to match, or V8
  stops when it starts. For a static library, CMake reads the setting from the
  `gn-args_<OS>.txt` file in the archive and takes the sandbox to be on if there
  is no such file. Set `-DJSENGINE_V8_SANDBOX=ON` or `OFF` to say so directly.
- **Windows:** the static library uses the static release C runtime, and so must
  the whole program, in debug builds too: set `CMAKE_MSVC_RUNTIME_LIBRARY` to
  `MultiThreaded` in a project that includes jsengine.
- **Skia and Dawn:** they contain abseil, as V8 does. On macOS and Linux
  `CMakeLists.txt` sets linker flags that allow the duplicates; macOS may still
  print warnings about them.

## Quick Start

```cpp
#include <jsengine/jsengine.h>
#include <cstdio>
#include <vector>

int main() {
    // Memory shared with JS has to stay valid for as long as JS can use it
    std::vector<float> data = {1.0f, 2.0f, 3.0f};

    // Create engine and context
    auto engine = jsengine::createEngine();
    auto ctx = engine->createContext();

    // Evaluate JavaScript
    auto result = ctx->eval("1 + 2");
    printf("Result: %f\n", result.toNumber());  // 3.0

    // Create native function
    auto add = ctx->function("add", [](auto& c, auto thisVal, auto args) {
        if (args.size() < 2) return c.throwTypeError("add needs two numbers");
        return c.number(args[0].toNumber() + args[1].toNumber());
    });
    ctx->setGlobal("add", add);
    ctx->eval("add(10, 20)");  // 30.0

    // Private data on objects
    struct Point { double x, y; };
    auto pointClass = ctx->registerClass("Point", [](void* data) {
        delete static_cast<Point*>(data);
    });

    auto point = ctx->newInstance(pointClass);
    point.setPrivateData(new Point{10, 20});

    auto* p = point.getPrivateData<Point>();
    printf("Point: %f, %f\n", p->x, p->y);

    // Zero-copy ArrayBuffer
    auto arr = ctx->newFloat32Array(data.data(), data.size());
    ctx->setGlobal("floats", arr);

    // JS sees the same memory
    ctx->eval("floats[0] = 100");
    printf("data[0]: %f\n", data[0]);  // 100.0

    return 0;
}
```

## API Overview

### Engine & Context

```cpp
auto engine = jsengine::createEngine();       // Create engine (the backend compiled in)
auto ctx = engine->createContext();           // Create execution context
engine->gc();                                  // Collect garbage (QuickJS only)
```

### Value Creation

```cpp
ctx->undefined();                             // undefined
ctx->null();                                  // null
ctx->boolean(true);                           // true/false
ctx->number(42.5);                            // number
ctx->string("hello");                         // string
ctx->object();                                // {}
ctx->array();                                 // []
```

### Object Properties

```cpp
obj.setProperty("name", value);               // obj.name = value
auto val = obj.getProperty("name");           // obj.name
obj.hasProperty("name");                      // "name" in obj
obj.setProperty(0u, value);                   // obj[0] = value
obj.getProperty(0u);                          // obj[0]
```

### Native Functions

```cpp
auto fn = ctx->function("myFunc", [](Context& c, Value thisVal, std::span<const Value> args) {
    if (args.empty()) return c.throwTypeError("myFunc needs a number");
    return c.number(args[0].toNumber() * 2);
});
ctx->setGlobal("myFunc", fn);
ctx->eval("myFunc(21)");  // 42
```

An exception that is pending when a native function returns is thrown into the
script, which can catch it. It can come from `throwError()` or
`throwTypeError()`, or from a call the function made: use `clearException()` to
handle it in C++ instead. A C++ exception that leaves the function becomes a
JavaScript `Error`.

### Errors

```cpp
ctx->eval("throw new Error('oops')", "script.js");
if (ctx->hasException()) {
    std::string message = ctx->getExceptionMessage();  // Also clears it
}
```

### Classes with Private Data

```cpp
auto classId = ctx->registerClass("MyClass", [](void* data) {
    delete static_cast<MyData*>(data);  // Cleanup on GC, or with the context
});

auto obj = ctx->newInstance(classId);
obj.setPrivateData(new MyData{...});

auto* data = obj.getPrivateData<MyData>();
```

### Zero-Copy ArrayBuffer

```cpp
// External memory - JS references your buffer directly
std::vector<float> buffer(1024);
auto arr = ctx->newFloat32Array(buffer.data(), buffer.size());
ctx->setGlobal("arr", arr);

// Modifications visible in both directions
buffer[0] = 42;                    // C++ writes
ctx->eval("arr[0]");               // JS sees 42
ctx->eval("arr[1] = 100");         // JS writes
// buffer[1] == 100                // C++ sees 100
```

## License

MIT, see [LICENSE](LICENSE)
