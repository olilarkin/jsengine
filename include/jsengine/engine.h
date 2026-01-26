#pragma once

#include <memory>

namespace jsengine {

class Context;

/// JavaScript engine types supported by jsengine
enum class EngineType {
    QuickJS,
    JavaScriptCore,
    V8
};

/// Abstract JavaScript engine interface
///
/// An Engine owns the JavaScript runtime and can create multiple Context instances.
/// Each Context is an isolated execution environment with its own global object.
class Engine {
public:
    virtual ~Engine() = default;

    /// Get the engine type
    virtual EngineType type() const = 0;

    /// Get the engine name as a string
    virtual const char* name() const = 0;

    /// Create a new JavaScript context
    virtual std::unique_ptr<Context> createContext() = 0;

    /// Run garbage collection
    virtual void gc() = 0;

    /// Set maximum memory limit (0 = unlimited)
    virtual void setMemoryLimit(size_t bytes) = 0;

    // Non-copyable, non-movable
    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;
    Engine(Engine&&) = delete;
    Engine& operator=(Engine&&) = delete;

protected:
    Engine() = default;
};

#ifdef JSENGINE_QUICKJS
/// Create a QuickJS-based engine (lightweight interpreter)
std::unique_ptr<Engine> createQuickJSEngine();
#endif

#ifdef JSENGINE_V8
/// Create a V8-based engine (high-performance with JIT compilation)
std::unique_ptr<Engine> createV8Engine();
#endif

#ifdef JSENGINE_JSC
/// Create a JavaScriptCore-based engine (Apple platforms, zero-cost system framework)
std::unique_ptr<Engine> createJSCEngine();
#endif

/// Determine the default engine type based on what's available
constexpr EngineType defaultEngineType() {
#if defined(JSENGINE_QUICKJS)
    return EngineType::QuickJS;
#elif defined(JSENGINE_JSC)
    return EngineType::JavaScriptCore;
#elif defined(JSENGINE_V8)
    return EngineType::V8;
#else
    #error "No JavaScript engine backend enabled"
#endif
}

/// Create an engine with the specified or default backend
inline std::unique_ptr<Engine> createEngine(EngineType type = defaultEngineType()) {
    switch (type) {
#ifdef JSENGINE_V8
        case EngineType::V8:
            return createV8Engine();
#endif
#ifdef JSENGINE_JSC
        case EngineType::JavaScriptCore:
            return createJSCEngine();
#endif
#ifdef JSENGINE_QUICKJS
        case EngineType::QuickJS:
            return createQuickJSEngine();
#endif
        default:
            // Fall through to default engine
            break;
    }
    // Return default if requested type not available
    return createEngine(defaultEngineType());
}

} // namespace jsengine
