#pragma once

#include "value.h"
#include <functional>
#include <string>
#include <string_view>
#include <span>
#include <optional>

namespace jsengine {

class Engine;

/// Class ID for registered native classes
using ClassID = uint32_t;

/// Invalid class ID constant
constexpr ClassID InvalidClassID = 0;

/// Callback for finalizing native data when JS object is garbage collected
using Finalizer = std::function<void(void* data)>;

/// Callback for freeing external ArrayBuffer data
using FreeCallback = std::function<void(void* data, size_t size)>;

/// Native function signature
/// @param ctx The context (for creating return values)
/// @param thisVal The 'this' value for the function call
/// @param args The function arguments
/// @return The return value
///
/// An exception that is pending when the function returns is thrown into the
/// script that called it, whatever the function returns: one from
/// throwError(), or one that a call, a property or a conversion left. Use
/// clearException() to handle it instead. A C++ exception that leaves the
/// function becomes a JavaScript Error with its what() as the message.
using NativeFunction = std::function<Value(Context& ctx, Value thisVal, std::span<const Value> args)>;

/// Module loader callback for ES modules
/// @param path The resolved module path
/// @return The module source code, or nullopt if not found
using ModuleLoader = std::function<std::optional<std::string>(std::string_view path)>;

/// Callback for a promise rejection that nothing handles
/// @param message What the rejection's reason converts to, then its stack if
///        it has one: the text getExceptionMessage() gives for an exception
using UnhandledRejectionHandler = std::function<void(const std::string& message)>;

/// JavaScript execution context
///
/// A Context provides an isolated JavaScript execution environment with its own
/// global object. Multiple contexts can share an Engine (runtime).
class Context {
public:
    virtual ~Context() = default;

    /// Get the parent engine
    virtual Engine& engine() = 0;

    // ========================================================================
    // Value Creation
    // ========================================================================

    /// Create undefined value
    virtual Value undefined() = 0;

    /// Create null value
    virtual Value null() = 0;

    /// Create boolean value
    virtual Value boolean(bool v) = 0;

    /// Create number value
    virtual Value number(double v) = 0;

    /// Create string value
    virtual Value string(std::string_view s) = 0;

    /// Create empty object
    virtual Value object() = 0;

    /// Create empty array
    virtual Value array() = 0;

    // ========================================================================
    // Native Functions
    // ========================================================================

    /// Create a native function callable from JavaScript
    virtual Value function(const char* name, NativeFunction fn) = 0;

    // ========================================================================
    // Classes with Private Data
    // ========================================================================

    /// Register a new JavaScript class that can hold native private data
    /// @param name The class name (for debugging/error messages)
    /// @param finalizer Optional callback to clean up private data when the
    ///        object is GC'd, or when this context is destroyed if that is first
    /// @return A class ID for creating instances
    virtual ClassID registerClass(const char* name, Finalizer finalizer = nullptr) = 0;

    /// Create a new instance of a registered class
    virtual Value newInstance(ClassID classId) = 0;

    // ========================================================================
    // ArrayBuffer & TypedArrays
    // ========================================================================

    /// Create ArrayBuffer by copying data
    virtual Value newArrayBuffer(const void* data, size_t size) = 0;

    /// Create ArrayBuffer referencing external memory (zero-copy)
    /// The FreeCallback is called when the ArrayBuffer is garbage collected
    virtual Value newArrayBufferExternal(void* data, size_t size, FreeCallback onFree = nullptr) = 0;

    /// Create a Float32Array view over external memory (zero-copy)
    virtual Value newFloat32Array(float* data, size_t count, FreeCallback onFree = nullptr) = 0;

    // ========================================================================
    // Globals & Eval
    // ========================================================================

    /// Get the global object
    virtual Value globalObject() = 0;

    /// Set a global variable
    virtual void setGlobal(const char* name, Value v) = 0;

    /// Get a global variable
    virtual Value getGlobal(const char* name) = 0;

    /// Evaluate JavaScript code
    /// @param code The JavaScript source code
    /// @param filename Optional filename for error messages
    /// @return The result of the evaluation
    /// @throws May set an exception (check hasException())
    virtual Value eval(std::string_view code, const char* filename = "<eval>") = 0;

    // ========================================================================
    // ES Modules
    // ========================================================================

    /// Evaluate code as an ES module
    /// @param loader Gives the source of an imported module, or nullopt if
    ///        there is no such module
    /// @throws May set an exception (check hasException()): for an error
    ///         thrown while the module or one it imports is running, as well
    ///         as for one that cannot be compiled or found
    virtual Value evalModule(std::string_view code, const char* filename,
                            ModuleLoader loader = nullptr) = 0;

    // ========================================================================
    // Error Handling
    // ========================================================================

    /// Check if there is a pending exception
    virtual bool hasException() const = 0;

    /// Get and clear the pending exception: the value that was thrown, or
    /// undefined if there is none
    virtual Value getException() = 0;

    /// Clear any pending exception
    virtual void clearException() = 0;

    /// Get exception message as string (convenience method)
    virtual std::string getExceptionMessage() = 0;

    /// Throw an Error: make it the pending exception, and return it
    virtual Value throwError(const char* message) = 0;

    /// Throw a TypeError: make it the pending exception, and return it
    virtual Value throwTypeError(const char* message) = 0;

    // ========================================================================
    // Promises
    // ========================================================================

    /// Set the callback for promise rejections that nothing handles, such as
    /// an error in an async function whose result is not awaited, or in a
    /// module after it has awaited something. These are not exceptions:
    /// hasException() does not report them.
    ///
    /// A rejection is reported once the promise jobs that follow it have run,
    /// so one that the script handles in the meantime is not. A module error
    /// that evalModule() gives as an exception is not reported here as well.
    ///
    /// @param handler The callback, or nullptr for none
    /// @note The JavaScriptCore backend never calls it: its C API does not
    ///       tell the host about rejections
    virtual void setUnhandledRejectionHandler(UnhandledRejectionHandler handler) = 0;

    // Non-copyable, non-movable
    Context(const Context&) = delete;
    Context& operator=(const Context&) = delete;
    Context(Context&&) = delete;
    Context& operator=(Context&&) = delete;

protected:
    Context() = default;
};

} // namespace jsengine
