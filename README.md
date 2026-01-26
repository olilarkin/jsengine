# jsengine

A minimal C++ JavaScript engine abstraction library with zero-copy data sharing and private data support.

## Features

- **Private Data** - Attach native C++ data to JS objects (`setPrivateData`/`getPrivateData`)
- **Zero-Copy ArrayBuffer** - Share memory between C++ and JS without copying
- **Clean API** - Modern C++20 API with automatic reference counting
- **Multiple Backends** - Currently QuickJS, with JavaScriptCore and V8 planned

## Building

```bash
# Clone with submodules
git clone --recursive https://github.com/user/jsengine.git
cd jsengine

# Build
cmake -B build -G Ninja
cmake --build build

# Run tests
ctest --test-dir build
```

## Quick Start

```cpp
#include <jsengine/jsengine.h>

int main() {
    // Create engine and context
    auto engine = jsengine::createEngine();
    auto ctx = engine->createContext();

    // Evaluate JavaScript
    auto result = ctx->eval("1 + 2");
    printf("Result: %f\n", result.toNumber());  // 3.0

    // Create native function
    auto add = ctx->function("add", [&](auto& c, auto thisVal, auto args) {
        return ctx->number(args[0].toNumber() + args[1].toNumber());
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
    std::vector<float> data = {1.0f, 2.0f, 3.0f};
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
auto engine = jsengine::createEngine();       // Create engine (QuickJS)
auto ctx = engine->createContext();           // Create execution context
engine->gc();                                  // Force garbage collection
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
auto fn = ctx->function("myFunc", [&](Context& c, Value thisVal, std::span<const Value> args) {
    return ctx->number(args[0].toNumber() * 2);
});
ctx->setGlobal("myFunc", fn);
ctx->eval("myFunc(21)");  // 42
```

### Classes with Private Data

```cpp
auto classId = ctx->registerClass("MyClass", [](void* data) {
    delete static_cast<MyData*>(data);  // Cleanup on GC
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

// Modifications visible in both directions
buffer[0] = 42;                    // C++ writes
ctx->eval("arr[0]");               // JS sees 42
ctx->eval("arr[1] = 100");         // JS writes
// buffer[1] == 100                // C++ sees 100
```

## License

MIT
