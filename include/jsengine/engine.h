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

/// Create a QuickJS-based engine
std::unique_ptr<Engine> createQuickJSEngine();

/// Create an engine with the default/preferred backend for this platform
inline std::unique_ptr<Engine> createEngine() {
    // For now, QuickJS is the only implemented backend
    return createQuickJSEngine();
}

} // namespace jsengine
