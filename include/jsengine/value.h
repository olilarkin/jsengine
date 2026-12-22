#pragma once

#include <cstdint>
#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace jsengine {

class Context;

/// A JavaScript value with automatic reference counting
///
/// Value wraps the underlying engine's value representation and handles
/// reference counting automatically. Values are safe to copy and move.
class Value {
public:
    /// Create an undefined value (null handle)
    Value() = default;

    /// Destructor - releases the reference
    ~Value();

    /// Copy constructor - increments reference count
    Value(const Value& other);

    /// Copy assignment - handles reference counting
    Value& operator=(const Value& other);

    /// Move constructor
    Value(Value&& other) noexcept;

    /// Move assignment
    Value& operator=(Value&& other) noexcept;

    // ========================================================================
    // Type Checks
    // ========================================================================

    bool isUndefined() const;
    bool isNull() const;
    bool isNullOrUndefined() const { return isNull() || isUndefined(); }
    bool isBoolean() const;
    bool isNumber() const;
    bool isString() const;
    bool isObject() const;
    bool isArray() const;
    bool isFunction() const;
    bool isArrayBuffer() const;

    // ========================================================================
    // Value Conversion
    // ========================================================================

    /// Convert to boolean (may throw)
    bool toBoolean() const;

    /// Convert to number (may throw)
    double toNumber() const;

    /// Convert to 32-bit integer
    int32_t toInt32() const;

    /// Convert to 32-bit unsigned integer
    uint32_t toUint32() const;

    /// Convert to string (may throw)
    std::string toString() const;

    // ========================================================================
    // Object Properties
    // ========================================================================

    /// Get a named property
    Value getProperty(const char* name) const;

    /// Set a named property
    void setProperty(const char* name, Value v);

    /// Check if property exists
    bool hasProperty(const char* name) const;

    /// Get an indexed property (for arrays)
    Value getProperty(uint32_t index) const;

    /// Set an indexed property (for arrays)
    void setProperty(uint32_t index, Value v);

    /// Get array length (for arrays)
    uint32_t length() const;

    // ========================================================================
    // Function Calls
    // ========================================================================

    // Promise jobs, such as the rest of an async function that has awaited
    // something, run before a call returns. When a native function makes the
    // call, they wait until the script that is running it has finished.

    /// Call as a function with the given 'this' value and arguments
    Value call(Value thisVal, std::span<const Value> args) const;

    /// Call as a function with global 'this'
    Value call(std::span<const Value> args) const;

    /// Call with no arguments
    Value call() const;

    /// Call with no arguments and discard the result. Unlike call(), it boxes
    /// nothing, so it does not allocate on QuickJS (for audio render loops).
    /// Check Context::hasException() afterwards.
    void callVoid() const;

    // ========================================================================
    // Private Data (for registered classes)
    // ========================================================================

    /// Set private native data on this object. The finalizer of its class is
    /// called once, with the data the object has at that time, and not at all
    /// if that is nullptr. Data that this replaces is not finalized: it is up
    /// to the caller to free it.
    void setPrivateData(void* data);

    /// Get private native data from this object
    void* getPrivateData() const;

    /// Get private data with type casting
    template<typename T>
    T* getPrivateData() const {
        return static_cast<T*>(getPrivateData());
    }

    // ========================================================================
    // ArrayBuffer Access
    // ========================================================================

    /// Get pointer to ArrayBuffer data (returns nullptr if not an ArrayBuffer)
    void* getArrayBufferData(size_t* outSize = nullptr) const;

    /// Get pointer with size
    template<typename T>
    T* getArrayBufferData(size_t* outCount = nullptr) const {
        size_t bytes = 0;
        void* ptr = getArrayBufferData(&bytes);
        if (outCount) *outCount = bytes / sizeof(T);
        return static_cast<T*>(ptr);
    }

    // ========================================================================
    // Validity Check
    // ========================================================================

    /// Check if this value is valid (has a context and handle)
    bool isValid() const { return ctx_ != nullptr && handle_ != nullptr; }

    /// Explicit bool conversion
    explicit operator bool() const { return isValid(); }

    // ========================================================================
    // Internal - used by Context implementations
    // ========================================================================

    /// Create a Value from a raw handle (takes ownership)
    static Value fromHandle(Context* ctx, void* handle);

    /// Get the raw handle (for engine-specific operations)
    void* handle() const { return handle_; }

    /// Get the context
    Context* context() const { return ctx_; }

private:
    friend class Context;

    Context* ctx_ = nullptr;
    void* handle_ = nullptr;  // Engine-specific value representation
};

} // namespace jsengine
