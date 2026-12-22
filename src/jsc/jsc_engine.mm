/**
 * JavaScriptCore Engine Implementation for jsengine
 *
 * Uses Apple's JavaScriptCore framework for JavaScript execution.
 * JSC is a free system framework on macOS/iOS, making it zero-cost for Apple platforms.
 *
 * Adapted from Mystral's JSC implementation to match jsengine's RAII Value API.
 */

#include <jsengine/jsengine.h>

#ifdef JSENGINE_JSC

#import <JavaScriptCore/JavaScriptCore.h>

#include <iostream>
#include <mutex>
#include <shared_mutex>
#include <unordered_map>
#include <unordered_set>
#include <chrono>
#include <cmath>

namespace jsengine {

// Forward declarations
class JSCContext;

// Guards the maps below. Engines are independent, so each can be used on a
// thread of its own, but they all share these maps. Hold it only to look
// something up or change a map, never while calling JSC, a native function or
// a finalizer: those can come back here.
static std::shared_mutex g_mapsMutex;

// Store native function callbacks (since we can't capture lambdas in JSC callbacks)
// Global map keyed by JSObjectRef
static std::unordered_map<void*, NativeFunction*> g_nativeFunctions;

// Global map of JSGlobalContextRef to JSCContext* for callback lookup
// (JSObjectSetPrivate doesn't work on functions created with JSObjectMakeFunctionWithCallback)
static std::unordered_map<JSGlobalContextRef, class JSCContext*> g_contextMap;

// Weak reference data for tracking finalizers
struct InstanceData {
    ClassID classId;
    Finalizer* finalizer;  // Pointer to finalizer stored in ClassInfo
    JSGlobalContextRef context;  // Which context owns this instance
};
// Global map from JSObjectRef to InstanceData for finalizer lookup
static std::unordered_map<void*, InstanceData> g_instanceMap;

// Helper to get JSCContext from Context*
static JSCContext* getJSCContext(Context* ctx);

/// JSC-based Engine implementation
class JSCEngine : public Engine {
public:
    JSCEngine() {
        contextGroup_ = JSContextGroupCreate();
        if (!contextGroup_) {
            throw std::runtime_error("Failed to create JSC context group");
        }
    }

    ~JSCEngine() override {
        if (contextGroup_) {
            JSContextGroupRelease(contextGroup_);
        }
    }

    EngineType type() const override { return EngineType::JavaScriptCore; }
    const char* name() const override { return "JavaScriptCore"; }

    std::unique_ptr<Context> createContext() override;

    void gc() override {
        // JSC handles GC internally; we can trigger it by calling JSGarbageCollect
        // on any context. Since we don't track contexts here, GC will happen
        // automatically or via context-level gc() calls.
    }

    void setMemoryLimit(size_t bytes) override {
        // JSC doesn't expose a memory limit API in the C interface
        (void)bytes;
    }

    JSContextGroupRef contextGroup() const { return contextGroup_; }

private:
    JSContextGroupRef contextGroup_ = nullptr;
};

// Class registration data
struct ClassInfo {
    JSClassRef jsClass = nullptr;
    Finalizer finalizer;
    std::string name;
};

// Value handle for JSC - protected reference
struct JSCValueHandle {
    JSValueRef value;
    JSGlobalContextRef context;
    bool protected_ = false;

    JSCValueHandle(JSValueRef v, JSGlobalContextRef ctx)
        : value(v), context(ctx), protected_(false) {
        if (value && context) {
            JSValueProtect(context, value);
            protected_ = true;
        }
    }

    ~JSCValueHandle() {
        if (protected_ && value && context) {
            JSValueUnprotect(context, value);
        }
    }

    // Non-copyable to prevent double-unprotect
    JSCValueHandle(const JSCValueHandle&) = delete;
    JSCValueHandle& operator=(const JSCValueHandle&) = delete;

    // Movable
    JSCValueHandle(JSCValueHandle&& other) noexcept
        : value(other.value), context(other.context), protected_(other.protected_) {
        other.protected_ = false;
        other.value = nullptr;
    }

    JSCValueHandle& operator=(JSCValueHandle&& other) noexcept {
        if (this != &other) {
            if (protected_ && value && context) {
                JSValueUnprotect(context, value);
            }
            value = other.value;
            context = other.context;
            protected_ = other.protected_;
            other.protected_ = false;
            other.value = nullptr;
        }
        return *this;
    }
};

/// JSC-based Context implementation
class JSCContext : public Context {
public:
    explicit JSCContext(JSCEngine* engine)
        : engine_(engine) {
        context_ = JSGlobalContextCreateInGroup(engine->contextGroup(), nullptr);
        if (!context_) {
            throw std::runtime_error("Failed to create JSC context");
        }

        // Register in global context map for callback lookup
        {
            std::unique_lock lock(g_mapsMutex);
            g_contextMap[context_] = this;
        }

        // Set up console and performance.now()
        setupGlobals();
    }

    ~JSCContext() override {
        // Manually call finalizers for all instances owned by this context
        // JSC's GC timing is non-deterministic, so we need to ensure cleanup
        std::vector<void*> instances;
        {
            std::shared_lock lock(g_mapsMutex);
            for (const auto& [object, data] : g_instanceMap) {
                if (data.context == context_) instances.push_back(object);
            }
        }
        for (void* object : instances) {
            // A finalizer can cause a collection that finalizes others of
            // these objects, so take each one only if it is still there
            Finalizer* finalizer = nullptr;
            {
                std::unique_lock lock(g_mapsMutex);
                auto it = g_instanceMap.find(object);
                if (it == g_instanceMap.end() || it->second.context != context_) continue;
                finalizer = it->second.finalizer;
                g_instanceMap.erase(it);
            }

            JSObjectRef obj = (JSObjectRef)object;
            void* privateData = JSObjectGetPrivate(obj);
            if (privateData && finalizer && *finalizer) {
                // Clear private data so JSC's finalizer doesn't double-call
                JSObjectSetPrivate(obj, nullptr);
                (*finalizer)(privateData);
            }
        }

        // Force GC to clean up remaining objects
        if (context_) {
            JSGarbageCollect(context_);
        }

        // Remove this context and its native functions from the global maps
        {
            const std::unordered_set<NativeFunction*> functions(
                allocatedFunctions_.begin(), allocatedFunctions_.end());
            std::unique_lock lock(g_mapsMutex);
            g_contextMap.erase(context_);
            std::erase_if(g_nativeFunctions, [&](const auto& entry) {
                return functions.contains(entry.second);
            });
        }

        // Clean up stored native functions for this context
        for (auto* fn : allocatedFunctions_) {
            delete fn;
        }

        // Clean up allocated handles
        for (auto* handle : allocatedHandles_) {
            delete handle;
        }

        // Clean up class definitions
        for (auto& [id, info] : classInfos_) {
            if (info.jsClass) {
                JSClassRelease(info.jsClass);
            }
        }

        if (context_) {
            JSGlobalContextRelease(context_);
        }
    }

    Engine& engine() override { return *engine_; }

    // ========================================================================
    // Value Creation
    // ========================================================================

    Value undefined() override {
        return wrapValue(JSValueMakeUndefined(context_));
    }

    Value null() override {
        return wrapValue(JSValueMakeNull(context_));
    }

    Value boolean(bool v) override {
        return wrapValue(JSValueMakeBoolean(context_, v));
    }

    Value number(double v) override {
        return wrapValue(JSValueMakeNumber(context_, v));
    }

    Value string(std::string_view s) override {
        JSStringRef str = JSStringCreateWithUTF8CString(std::string(s).c_str());
        JSValueRef result = JSValueMakeString(context_, str);
        JSStringRelease(str);
        return wrapValue(result);
    }

    Value object() override {
        return wrapValue(JSObjectMake(context_, nullptr, nullptr));
    }

    Value array() override {
        JSValueRef exception = nullptr;
        JSObjectRef arr = JSObjectMakeArray(context_, 0, nullptr, &exception);
        if (exception) {
            reportException(exception);
            return undefined();
        }
        return wrapValue(arr);
    }

    // ========================================================================
    // Native Functions
    // ========================================================================

    Value function(const char* name, NativeFunction fn) override {
        JSStringRef nameStr = JSStringCreateWithUTF8CString(name);

        // Store the callback on heap
        auto* fnPtr = new NativeFunction(std::move(fn));
        allocatedFunctions_.push_back(fnPtr);

        // Create function object
        JSObjectRef funcObj = JSObjectMakeFunctionWithCallback(context_, nameStr, &nativeCallback);

        // Store in global map keyed by the function object
        {
            std::unique_lock lock(g_mapsMutex);
            g_nativeFunctions[(void*)funcObj] = fnPtr;
        }

        JSStringRelease(nameStr);
        return wrapValue(funcObj);
    }

    // ========================================================================
    // Classes with Private Data
    // ========================================================================

    ClassID registerClass(const char* name, Finalizer finalizer) override {
        ClassID id = nextClassId_++;

        // Create class definition with finalizer
        JSClassDefinition def = kJSClassDefinitionEmpty;
        def.className = name;
        def.finalize = finalizer ? &classFinalizer : nullptr;

        JSClassRef jsClass = JSClassCreate(&def);
        classInfos_[id] = {jsClass, std::move(finalizer), name};

        return id;
    }

    Value newInstance(ClassID classId) override {
        auto it = classInfos_.find(classId);
        if (it == classInfos_.end()) {
            return object();  // Fallback to plain object
        }

        JSObjectRef obj = JSObjectMake(context_, it->second.jsClass, nullptr);

        // Store class ID in our map for finalizer lookup
        classIdMap_[(void*)obj] = classId;

        // Register in global instance map for finalizer callback
        if (it->second.finalizer) {
            std::unique_lock lock(g_mapsMutex);
            g_instanceMap[(void*)obj] = {classId, &it->second.finalizer, context_};
        }

        return wrapValue(obj);
    }

    // ========================================================================
    // ArrayBuffer & TypedArrays
    // ========================================================================

    Value newArrayBuffer(const void* data, size_t size) override {
        // Copy data to new buffer
        void* dataCopy = nullptr;
        if (data && size > 0) {
            dataCopy = malloc(size);
            memcpy(dataCopy, data, size);
        } else {
            dataCopy = malloc(1);  // Need valid pointer even for empty buffer
            size = 0;
        }

        JSValueRef exception = nullptr;
        JSObjectRef arrayBuffer = JSObjectMakeArrayBufferWithBytesNoCopy(
            context_,
            dataCopy,
            size,
            [](void* bytes, void*) { free(bytes); },
            nullptr,
            &exception
        );

        if (exception) {
            free(dataCopy);
            reportException(exception);
            return undefined();
        }

        return wrapValue(arrayBuffer);
    }

    Value newArrayBufferExternal(void* data, size_t size, FreeCallback onFree) override {
        JSValueRef exception = nullptr;

        void (*deallocator)(void*, void*) = nullptr;
        void* deallocatorContext = nullptr;

        if (onFree) {
            // Store callback on heap
            auto* cb = new FreeCallback(std::move(onFree));
            deallocator = [](void* bytes, void* ctx) {
                auto* callback = static_cast<FreeCallback*>(ctx);
                if (callback && *callback) {
                    // We don't have size info in this callback signature
                    (*callback)(bytes, 0);
                }
                delete callback;
            };
            deallocatorContext = cb;
        }

        JSObjectRef arrayBuffer = JSObjectMakeArrayBufferWithBytesNoCopy(
            context_,
            data,
            size,
            deallocator,
            deallocatorContext,
            &exception
        );

        if (exception) {
            if (deallocatorContext) {
                delete static_cast<FreeCallback*>(deallocatorContext);
            }
            reportException(exception);
            return undefined();
        }

        return wrapValue(arrayBuffer);
    }

    Value newFloat32Array(float* data, size_t count, FreeCallback onFree) override {
        size_t byteLength = count * sizeof(float);
        JSValueRef exception = nullptr;

        void (*deallocator)(void*, void*) = nullptr;
        void* deallocatorContext = nullptr;

        if (onFree) {
            auto* cb = new FreeCallback(std::move(onFree));
            deallocator = [](void* bytes, void* ctx) {
                auto* callback = static_cast<FreeCallback*>(ctx);
                if (callback && *callback) (*callback)(bytes, 0);
                delete callback;
            };
            deallocatorContext = cb;
        }

        // Create ArrayBuffer backed by the data
        JSObjectRef arrayBuffer = JSObjectMakeArrayBufferWithBytesNoCopy(
            context_,
            data,
            byteLength,
            deallocator,
            deallocatorContext,
            &exception
        );

        if (exception) {
            if (deallocatorContext) {
                delete static_cast<FreeCallback*>(deallocatorContext);
            }
            reportException(exception);
            return undefined();
        }

        // Create Float32Array from ArrayBuffer
        JSObjectRef typedArray = JSObjectMakeTypedArrayWithArrayBuffer(
            context_,
            kJSTypedArrayTypeFloat32Array,
            arrayBuffer,
            &exception
        );

        if (exception) {
            reportException(exception);
            return undefined();
        }

        return wrapValue(typedArray);
    }

    // ========================================================================
    // Globals & Eval
    // ========================================================================

    Value globalObject() override {
        JSObjectRef global = JSContextGetGlobalObject(context_);
        return wrapValue(global);
    }

    void setGlobal(const char* name, Value v) override {
        JSObjectRef global = JSContextGetGlobalObject(context_);
        JSStringRef nameStr = JSStringCreateWithUTF8CString(name);

        auto* handle = static_cast<JSCValueHandle*>(v.handle());
        JSValueRef exception = nullptr;
        JSObjectSetProperty(context_, global, nameStr, handle->value, 0, &exception);

        JSStringRelease(nameStr);

        if (exception) {
            reportException(exception);
        }
    }

    Value getGlobal(const char* name) override {
        JSObjectRef global = JSContextGetGlobalObject(context_);
        JSStringRef nameStr = JSStringCreateWithUTF8CString(name);

        JSValueRef exception = nullptr;
        JSValueRef result = JSObjectGetProperty(context_, global, nameStr, &exception);

        JSStringRelease(nameStr);

        if (exception) {
            reportException(exception);
            return undefined();
        }

        return wrapValue(result);
    }

    Value eval(std::string_view code, const char* filename) override {
        JSStringRef scriptStr = JSStringCreateWithUTF8CString(std::string(code).c_str());
        JSStringRef sourceURL = filename ? JSStringCreateWithUTF8CString(filename) : nullptr;

        JSValueRef exception = nullptr;
        JSValueRef result = JSEvaluateScript(context_, scriptStr, nullptr, sourceURL, 0, &exception);

        JSStringRelease(scriptStr);
        if (sourceURL) JSStringRelease(sourceURL);

        if (exception) {
            reportException(exception, filename);
            return wrapValue(JSValueMakeUndefined(context_));
        }

        return wrapValue(result);
    }

    Value evalModule(std::string_view code, const char* filename,
                    ModuleLoader loader) override {
        // JSC C API doesn't support ES modules directly
        // Fall back to evaluating as regular script with a warning
        std::cerr << "[JSC] Warning: ES modules not supported in JSC C API, "
                  << "evaluating as regular script" << std::endl;
        (void)loader;
        return eval(code, filename);
    }

    // ========================================================================
    // Error Handling
    // ========================================================================

    bool hasException() const override {
        return !lastException_.empty();
    }

    Value getException() override {
        if (lastException_.empty()) {
            return undefined();
        }
        Value exc = string(lastException_);
        clearException();
        return exc;
    }

    void clearException() override {
        lastException_.clear();
        pendingThrow_ = Value();
    }

    std::string getExceptionMessage() override {
        std::string msg = lastException_;
        clearException();
        return msg;
    }

    void setUnhandledRejectionHandler(UnhandledRejectionHandler) override {
        // The JavaScriptCore C API does not tell the host about promise
        // rejections, so there is nothing to call the handler for
    }

    Value throwError(const char* message) override {
        return throwNamed("Error", message);
    }

    Value throwTypeError(const char* message) override {
        return throwNamed("TypeError", message);
    }

    // ========================================================================
    // Internal Helpers
    // ========================================================================

    JSGlobalContextRef rawContext() const { return context_; }

    /// Wrap a JSValueRef into a Value (allocates protected handle)
    Value wrapValue(JSValueRef val) {
        auto* handle = new JSCValueHandle(val, context_);
        allocatedHandles_.push_back(handle);
        return Value::fromHandle(this, handle);
    }

    /// Set exception message (for use by Value methods)
    void setException(const std::string& msg) {
        lastException_ = msg;
    }

    /// Get class info for finalizer
    ClassInfo* getClassInfo(ClassID classId) {
        auto it = classInfos_.find(classId);
        return it != classInfos_.end() ? &it->second : nullptr;
    }

    /// Get class ID for an object (for finalizer lookup)
    ClassID getClassIdForObject(void* objPtr) {
        auto it = classIdMap_.find(objPtr);
        return it != classIdMap_.end() ? it->second : InvalidClassID;
    }

    /// Get private data map
    std::unordered_map<void*, void*>& privateDataMap() { return privateDataMap_; }

private:
    /// Make an error of the given type the exception. In a native function it
    /// is thrown into the script when the function returns.
    Value throwNamed(const char* typeName, const char* message) {
        JSStringRef msgStr = JSStringCreateWithUTF8CString(message);
        JSValueRef thrown = JSValueMakeString(context_, msgStr);
        JSStringRelease(msgStr);

        JSStringRef typeStr = JSStringCreateWithUTF8CString(typeName);
        JSObjectRef global = JSContextGetGlobalObject(context_);
        JSValueRef ctor = JSObjectGetProperty(context_, global, typeStr, nullptr);
        JSStringRelease(typeStr);

        // A script can replace the constructor. The message itself is thrown
        // if there is no making an error with it.
        if (ctor && JSValueIsObject(context_, ctor)) {
            JSValueRef args[] = {thrown};
            if (JSObjectRef error = JSObjectCallAsConstructor(
                    context_, (JSObjectRef)ctor, 1, args, nullptr)) {
                thrown = error;
            }
        }

        lastException_ = message;
        Value result = wrapValue(thrown);
        // A handle of its own from wrapValue(), which the context frees: the
        // handle that copying a Value makes is not freed
        if (callbackDepth_ > 0) pendingThrow_ = wrapValue(thrown);
        return result;
    }

    void setupGlobals() {
        // console object
        JSObjectRef console = JSObjectMake(context_, nullptr, nullptr);

        auto makeLogFn = [this](const char* prefix) -> Value {
            // We need to capture the prefix somehow - use a unique key
            std::string prefixStr = prefix;
            return function(prefix, [prefixStr](Context& ctx, Value, std::span<const Value> args) {
                std::cout << "[" << prefixStr << "] ";
                for (size_t i = 0; i < args.size(); i++) {
                    std::cout << args[i].toString();
                    if (i < args.size() - 1) std::cout << " ";
                }
                std::cout << std::endl;
                return ctx.undefined();
            });
        };

        Value consoleVal = wrapValue(console);
        consoleVal.setProperty("log", makeLogFn("log"));
        consoleVal.setProperty("warn", makeLogFn("warn"));
        consoleVal.setProperty("error", makeLogFn("error"));
        consoleVal.setProperty("info", makeLogFn("info"));
        consoleVal.setProperty("debug", makeLogFn("debug"));
        setGlobal("console", consoleVal);

        // performance.now()
        startTime_ = std::chrono::high_resolution_clock::now();
        JSObjectRef performance = JSObjectMake(context_, nullptr, nullptr);
        Value perfVal = wrapValue(performance);

        // Store start time pointer for the callback
        auto* startTimePtr = &startTime_;
        perfVal.setProperty("now", function("now",
            [startTimePtr](Context& ctx, Value, std::span<const Value>) {
                auto now = std::chrono::high_resolution_clock::now();
                double ms = std::chrono::duration<double, std::milli>(now - *startTimePtr).count();
                return ctx.number(ms);
            }));
        setGlobal("performance", perfVal);
    }

    void reportException(JSValueRef exception, const char* fallbackFilename = nullptr) {
        if (!exception) return;

        std::string result = valueToString(exception);
        std::string sourceURL = getStringProperty(exception, "sourceURL");
        std::string line = getStringProperty(exception, "line");
        std::string stack = getStringProperty(exception, "stack");

        if (sourceURL.empty() && fallbackFilename && fallbackFilename[0] != '\0') {
            sourceURL = fallbackFilename;
        }

        if (!sourceURL.empty() && result.find(sourceURL) == std::string::npos) {
            std::string prefix = sourceURL;
            if (!line.empty()) {
                prefix += ":";
                prefix += line;
            }
            prefix += ": ";
            result = prefix + result;
        }

        if (!stack.empty() && result.find(stack) == std::string::npos) {
            result += "\n";
            result += stack;
        }

        lastException_ = result;
        std::cerr << "[JSC] Error: " << result << std::endl;
    }

    std::string valueToString(JSValueRef value) {
        if (!value) return "";

        JSStringRef str = JSValueToStringCopy(context_, value, nullptr);
        if (!str) return "";

        size_t maxSize = JSStringGetMaximumUTF8CStringSize(str);
        std::string result(maxSize, '\0');
        size_t actualSize = JSStringGetUTF8CString(str, &result[0], maxSize);
        result.resize(actualSize > 0 ? actualSize - 1 : 0);
        JSStringRelease(str);
        return result;
    }

    std::string getStringProperty(JSValueRef value, const char* name) {
        if (!value || !JSValueIsObject(context_, value)) {
            return "";
        }

        JSStringRef nameStr = JSStringCreateWithUTF8CString(name);
        JSValueRef exception = nullptr;
        JSValueRef prop = JSObjectGetProperty(context_, (JSObjectRef)value, nameStr, &exception);
        JSStringRelease(nameStr);

        if (exception || !prop || JSValueIsUndefined(context_, prop) || JSValueIsNull(context_, prop)) {
            return "";
        }

        return valueToString(prop);
    }

    static JSValueRef nativeCallback(JSContextRef ctx, JSObjectRef function,
                                     JSObjectRef thisObject, size_t argumentCount,
                                     const JSValueRef arguments[], JSValueRef* exception) {
        // Get context wrapper from global context map
        // Note: JSContextRef is the same as JSGlobalContextRef for our purposes
        // and the native function from the global function map
        JSCContext* self = nullptr;
        NativeFunction* fn = nullptr;
        {
            std::shared_lock lock(g_mapsMutex);
            auto ctxIt = g_contextMap.find((JSGlobalContextRef)ctx);
            if (ctxIt != g_contextMap.end()) self = ctxIt->second;
            auto it = g_nativeFunctions.find((void*)function);
            if (it != g_nativeFunctions.end()) fn = it->second;
        }
        if (!self) {
            std::cerr << "[JSC] Native function callback: context not found" << std::endl;
            return JSValueMakeUndefined(ctx);
        }
        if (!fn) {
            std::cerr << "[JSC] Native function not found for callback" << std::endl;
            return JSValueMakeUndefined(ctx);
        }

        // Convert arguments to Values
        std::vector<Value> args;
        args.reserve(argumentCount);
        for (size_t i = 0; i < argumentCount; i++) {
            args.push_back(self->wrapValue(arguments[i]));
        }

        // Convert this value
        Value thisArg = self->wrapValue(thisObject);

        // What the function throws is kept apart from what a function that is
        // calling it, through a nested evaluation, has thrown
        Value outerThrow = std::move(self->pendingThrow_);
        std::string outerException = self->lastException_;
        ++self->callbackDepth_;

        // Call the native function
        Value result = (*fn)(*self, thisArg, args);

        --self->callbackDepth_;
        Value thrown = std::move(self->pendingThrow_);
        self->pendingThrow_ = std::move(outerThrow);

        if (thrown.handle()) {
            // The script has the error now. It is the context's exception only
            // if the script does not catch it, and then eval() or call() is
            // given it by JSC and records it.
            self->lastException_ = std::move(outerException);
            *exception = static_cast<JSCValueHandle*>(thrown.handle())->value;
            return JSValueMakeUndefined(ctx);
        }

        // Return the result
        if (result.handle()) {
            auto* handle = static_cast<JSCValueHandle*>(result.handle());
            return handle->value;
        }
        return JSValueMakeUndefined(ctx);
    }

    static void classFinalizer(JSObjectRef object) {
        // Take the instance data out of the global map
        Finalizer* finalizer = nullptr;
        {
            std::unique_lock lock(g_mapsMutex);
            auto it = g_instanceMap.find((void*)object);
            if (it == g_instanceMap.end()) {
                return;  // No finalizer registered
            }
            finalizer = it->second.finalizer;
            g_instanceMap.erase(it);
        }

        // Get private data and call finalizer
        void* privateData = JSObjectGetPrivate(object);
        if (privateData && finalizer && *finalizer) {
            (*finalizer)(privateData);
        }
    }

    JSCEngine* engine_;
    JSGlobalContextRef context_ = nullptr;
    std::vector<NativeFunction*> allocatedFunctions_;
    std::vector<JSCValueHandle*> allocatedHandles_;
    std::unordered_map<ClassID, ClassInfo> classInfos_;
    std::unordered_map<void*, ClassID> classIdMap_;  // Map JSObjectRef -> ClassID
    std::unordered_map<void*, void*> privateDataMap_;  // For plain objects without custom class
    ClassID nextClassId_ = 1;
    std::string lastException_;
    Value pendingThrow_;  // Thrown by the native function that is running
    int callbackDepth_ = 0;  // How many native functions are running
    std::chrono::high_resolution_clock::time_point startTime_;
};

// Engine factory
std::unique_ptr<Context> JSCEngine::createContext() {
    return std::make_unique<JSCContext>(this);
}

std::unique_ptr<Engine> createJSCEngine() {
    return std::make_unique<JSCEngine>();
}

// Helper implementation
static JSCContext* getJSCContext(Context* ctx) {
    if (!ctx) return nullptr;
    return static_cast<JSCContext*>(ctx);
}

// ============================================================================
// Value Implementation for JSC
// ============================================================================

Value::~Value() {
    if (handle_ && ctx_) {
        auto* handle = static_cast<JSCValueHandle*>(handle_);
        // Unprotect the value but don't delete the handle
        // Handle deletion is done by JSCContext destructor (in allocatedHandles_)
        if (handle->protected_ && handle->value && handle->context) {
            JSValueUnprotect(handle->context, handle->value);
            handle->protected_ = false;
        }
    }
}

Value::Value(const Value& other)
    : ctx_(other.ctx_), handle_(nullptr) {
    if (other.handle_ && other.ctx_) {
        auto* jscCtx = getJSCContext(ctx_);
        if (jscCtx) {
            auto* otherHandle = static_cast<JSCValueHandle*>(other.handle_);
            auto* newHandle = new JSCValueHandle(otherHandle->value, otherHandle->context);
            handle_ = newHandle;
        }
    }
}

Value& Value::operator=(const Value& other) {
    if (this != &other) {
        // Unprotect old handle but don't delete - Context destructor handles deletion
        if (handle_ && ctx_) {
            auto* handle = static_cast<JSCValueHandle*>(handle_);
            if (handle->protected_ && handle->value && handle->context) {
                JSValueUnprotect(handle->context, handle->value);
                handle->protected_ = false;
            }
        }

        ctx_ = other.ctx_;
        handle_ = nullptr;

        if (other.handle_ && other.ctx_) {
            auto* jscCtx = getJSCContext(ctx_);
            if (jscCtx) {
                auto* otherHandle = static_cast<JSCValueHandle*>(other.handle_);
                auto* newHandle = new JSCValueHandle(otherHandle->value, otherHandle->context);
                handle_ = newHandle;
            }
        }
    }
    return *this;
}

Value::Value(Value&& other) noexcept
    : ctx_(other.ctx_), handle_(other.handle_) {
    other.ctx_ = nullptr;
    other.handle_ = nullptr;
}

Value& Value::operator=(Value&& other) noexcept {
    if (this != &other) {
        // Unprotect old handle but don't delete - Context destructor handles deletion
        if (handle_ && ctx_) {
            auto* handle = static_cast<JSCValueHandle*>(handle_);
            if (handle->protected_ && handle->value && handle->context) {
                JSValueUnprotect(handle->context, handle->value);
                handle->protected_ = false;
            }
        }

        ctx_ = other.ctx_;
        handle_ = other.handle_;
        other.ctx_ = nullptr;
        other.handle_ = nullptr;
    }
    return *this;
}

// Type Checks

bool Value::isUndefined() const {
    if (!handle_) return true;
    auto* jscCtx = getJSCContext(ctx_);
    if (!jscCtx) return true;

    auto* handle = static_cast<JSCValueHandle*>(handle_);
    return JSValueIsUndefined(jscCtx->rawContext(), handle->value);
}

bool Value::isNull() const {
    if (!handle_) return false;
    auto* jscCtx = getJSCContext(ctx_);
    if (!jscCtx) return false;

    auto* handle = static_cast<JSCValueHandle*>(handle_);
    return JSValueIsNull(jscCtx->rawContext(), handle->value);
}

bool Value::isBoolean() const {
    if (!handle_) return false;
    auto* jscCtx = getJSCContext(ctx_);
    if (!jscCtx) return false;

    auto* handle = static_cast<JSCValueHandle*>(handle_);
    return JSValueIsBoolean(jscCtx->rawContext(), handle->value);
}

bool Value::isNumber() const {
    if (!handle_) return false;
    auto* jscCtx = getJSCContext(ctx_);
    if (!jscCtx) return false;

    auto* handle = static_cast<JSCValueHandle*>(handle_);
    return JSValueIsNumber(jscCtx->rawContext(), handle->value);
}

bool Value::isString() const {
    if (!handle_) return false;
    auto* jscCtx = getJSCContext(ctx_);
    if (!jscCtx) return false;

    auto* handle = static_cast<JSCValueHandle*>(handle_);
    return JSValueIsString(jscCtx->rawContext(), handle->value);
}

bool Value::isObject() const {
    if (!handle_) return false;
    auto* jscCtx = getJSCContext(ctx_);
    if (!jscCtx) return false;

    auto* handle = static_cast<JSCValueHandle*>(handle_);
    return JSValueIsObject(jscCtx->rawContext(), handle->value);
}

bool Value::isArray() const {
    if (!handle_) return false;
    auto* jscCtx = getJSCContext(ctx_);
    if (!jscCtx) return false;

    auto* handle = static_cast<JSCValueHandle*>(handle_);
    return JSValueIsArray(jscCtx->rawContext(), handle->value);
}

bool Value::isFunction() const {
    if (!handle_) return false;
    auto* jscCtx = getJSCContext(ctx_);
    if (!jscCtx) return false;

    auto* handle = static_cast<JSCValueHandle*>(handle_);
    JSGlobalContextRef ctx = jscCtx->rawContext();

    if (!JSValueIsObject(ctx, handle->value)) return false;
    return JSObjectIsFunction(ctx, (JSObjectRef)handle->value);
}

bool Value::isArrayBuffer() const {
    if (!handle_) return false;
    auto* jscCtx = getJSCContext(ctx_);
    if (!jscCtx) return false;

    auto* handle = static_cast<JSCValueHandle*>(handle_);
    JSGlobalContextRef ctx = jscCtx->rawContext();

    if (!JSValueIsObject(ctx, handle->value)) return false;

    JSValueRef exception = nullptr;
    void* data = JSObjectGetArrayBufferBytesPtr(ctx, (JSObjectRef)handle->value, &exception);
    if (!exception && data) return true;

    // Also check for TypedArray
    exception = nullptr;
    data = JSObjectGetTypedArrayBytesPtr(ctx, (JSObjectRef)handle->value, &exception);
    return !exception && data != nullptr;
}

// Value Conversion

bool Value::toBoolean() const {
    if (!handle_ || !ctx_) return false;
    auto* jscCtx = getJSCContext(ctx_);
    if (!jscCtx) return false;

    auto* handle = static_cast<JSCValueHandle*>(handle_);
    return JSValueToBoolean(jscCtx->rawContext(), handle->value);
}

double Value::toNumber() const {
    if (!handle_ || !ctx_) return 0.0;
    auto* jscCtx = getJSCContext(ctx_);
    if (!jscCtx) return 0.0;

    auto* handle = static_cast<JSCValueHandle*>(handle_);
    JSValueRef exception = nullptr;
    double result = JSValueToNumber(jscCtx->rawContext(), handle->value, &exception);
    return exception ? 0.0 : result;
}

int32_t Value::toInt32() const {
    return static_cast<int32_t>(toNumber());
}

uint32_t Value::toUint32() const {
    // JavaScript ToUint32: uses modulo 2^32 for negative numbers
    double num = toNumber();
    if (std::isnan(num) || std::isinf(num) || num == 0) return 0;
    // ToInt32 then reinterpret as unsigned
    int32_t asInt32 = static_cast<int32_t>(fmod(trunc(num), 4294967296.0));
    return static_cast<uint32_t>(asInt32);
}

std::string Value::toString() const {
    if (!handle_ || !ctx_) return "";
    auto* jscCtx = getJSCContext(ctx_);
    if (!jscCtx) return "";

    auto* handle = static_cast<JSCValueHandle*>(handle_);
    JSValueRef exception = nullptr;
    JSStringRef str = JSValueToStringCopy(jscCtx->rawContext(), handle->value, &exception);
    if (!str || exception) return "";

    size_t maxSize = JSStringGetMaximumUTF8CStringSize(str);
    std::string result(maxSize, '\0');
    size_t actualSize = JSStringGetUTF8CString(str, &result[0], maxSize);
    result.resize(actualSize > 0 ? actualSize - 1 : 0);

    JSStringRelease(str);
    return result;
}

// Object Properties

Value Value::getProperty(const char* name) const {
    if (!handle_ || !ctx_) return Value();
    auto* jscCtx = getJSCContext(ctx_);
    if (!jscCtx) return Value();

    auto* handle = static_cast<JSCValueHandle*>(handle_);
    JSGlobalContextRef ctx = jscCtx->rawContext();

    if (!JSValueIsObject(ctx, handle->value)) return Value();

    JSStringRef nameStr = JSStringCreateWithUTF8CString(name);
    JSValueRef exception = nullptr;
    JSValueRef result = JSObjectGetProperty(ctx, (JSObjectRef)handle->value, nameStr, &exception);
    JSStringRelease(nameStr);

    if (exception) {
        return jscCtx->undefined();
    }

    return jscCtx->wrapValue(result);
}

void Value::setProperty(const char* name, Value v) {
    if (!handle_ || !ctx_ || !v.handle_) return;
    auto* jscCtx = getJSCContext(ctx_);
    if (!jscCtx) return;

    auto* objHandle = static_cast<JSCValueHandle*>(handle_);
    auto* valHandle = static_cast<JSCValueHandle*>(v.handle_);
    JSGlobalContextRef ctx = jscCtx->rawContext();

    if (!JSValueIsObject(ctx, objHandle->value)) return;

    JSStringRef nameStr = JSStringCreateWithUTF8CString(name);
    JSValueRef exception = nullptr;
    JSObjectSetProperty(ctx, (JSObjectRef)objHandle->value, nameStr, valHandle->value, 0, &exception);
    JSStringRelease(nameStr);
}

bool Value::hasProperty(const char* name) const {
    if (!handle_ || !ctx_) return false;
    auto* jscCtx = getJSCContext(ctx_);
    if (!jscCtx) return false;

    auto* handle = static_cast<JSCValueHandle*>(handle_);
    JSGlobalContextRef ctx = jscCtx->rawContext();

    if (!JSValueIsObject(ctx, handle->value)) return false;

    JSStringRef nameStr = JSStringCreateWithUTF8CString(name);
    bool result = JSObjectHasProperty(ctx, (JSObjectRef)handle->value, nameStr);
    JSStringRelease(nameStr);
    return result;
}

Value Value::getProperty(uint32_t index) const {
    if (!handle_ || !ctx_) return Value();
    auto* jscCtx = getJSCContext(ctx_);
    if (!jscCtx) return Value();

    auto* handle = static_cast<JSCValueHandle*>(handle_);
    JSGlobalContextRef ctx = jscCtx->rawContext();

    if (!JSValueIsObject(ctx, handle->value)) return Value();

    JSValueRef exception = nullptr;
    JSValueRef result = JSObjectGetPropertyAtIndex(ctx, (JSObjectRef)handle->value, index, &exception);

    if (exception) {
        return jscCtx->undefined();
    }

    return jscCtx->wrapValue(result);
}

void Value::setProperty(uint32_t index, Value v) {
    if (!handle_ || !ctx_ || !v.handle_) return;
    auto* jscCtx = getJSCContext(ctx_);
    if (!jscCtx) return;

    auto* objHandle = static_cast<JSCValueHandle*>(handle_);
    auto* valHandle = static_cast<JSCValueHandle*>(v.handle_);
    JSGlobalContextRef ctx = jscCtx->rawContext();

    if (!JSValueIsObject(ctx, objHandle->value)) return;

    JSValueRef exception = nullptr;
    JSObjectSetPropertyAtIndex(ctx, (JSObjectRef)objHandle->value, index, valHandle->value, &exception);
}

uint32_t Value::length() const {
    Value len = getProperty("length");
    return len.toUint32();
}

// Function Calls

Value Value::call(Value thisVal, std::span<const Value> args) const {
    if (!handle_ || !ctx_) return Value();
    auto* jscCtx = getJSCContext(ctx_);
    if (!jscCtx) return Value();

    auto* funcHandle = static_cast<JSCValueHandle*>(handle_);
    JSGlobalContextRef ctx = jscCtx->rawContext();

    if (!JSValueIsObject(ctx, funcHandle->value) ||
        !JSObjectIsFunction(ctx, (JSObjectRef)funcHandle->value)) {
        return Value();
    }

    // Convert arguments
    std::vector<JSValueRef> jsArgs;
    jsArgs.reserve(args.size());
    for (const auto& arg : args) {
        if (arg.handle_) {
            auto* argHandle = static_cast<JSCValueHandle*>(arg.handle_);
            jsArgs.push_back(argHandle->value);
        } else {
            jsArgs.push_back(JSValueMakeUndefined(ctx));
        }
    }

    // Get this value
    JSObjectRef thisObj = nullptr;
    if (thisVal.handle_) {
        auto* thisHandle = static_cast<JSCValueHandle*>(thisVal.handle_);
        if (JSValueIsObject(ctx, thisHandle->value)) {
            thisObj = (JSObjectRef)thisHandle->value;
        }
    }

    JSValueRef exception = nullptr;
    JSValueRef result = JSObjectCallAsFunction(
        ctx,
        (JSObjectRef)funcHandle->value,
        thisObj,
        jsArgs.size(),
        jsArgs.empty() ? nullptr : jsArgs.data(),
        &exception
    );

    if (exception) {
        // Convert exception to string and store
        JSStringRef str = JSValueToStringCopy(ctx, exception, nullptr);
        if (str) {
            size_t maxSize = JSStringGetMaximumUTF8CStringSize(str);
            std::string errMsg(maxSize, '\0');
            size_t actualSize = JSStringGetUTF8CString(str, &errMsg[0], maxSize);
            errMsg.resize(actualSize > 0 ? actualSize - 1 : 0);
            JSStringRelease(str);
            jscCtx->setException(errMsg);
        }
        return jscCtx->wrapValue(JSValueMakeUndefined(ctx));
    }

    return jscCtx->wrapValue(result);
}

Value Value::call(std::span<const Value> args) const {
    return call(Value(), args);
}

Value Value::call() const {
    return call(Value(), std::span<const Value>());
}

void Value::callVoid() const {
    (void)call();
}

// Private Data

void Value::setPrivateData(void* data) {
    if (!handle_ || !ctx_) return;
    auto* jscCtx = getJSCContext(ctx_);
    if (!jscCtx) return;

    auto* handle = static_cast<JSCValueHandle*>(handle_);
    JSGlobalContextRef ctx = jscCtx->rawContext();

    if (!JSValueIsObject(ctx, handle->value)) return;

    JSObjectRef obj = (JSObjectRef)handle->value;

    // Try to set private data directly (works for objects with custom class)
    if (!JSObjectSetPrivate(obj, data)) {
        // Fallback to map for plain objects
        jscCtx->privateDataMap()[(void*)obj] = data;
    }

    // Register for cleanup if class has finalizer
    ClassID classId = jscCtx->getClassIdForObject((void*)obj);
    if (classId != InvalidClassID) {
        auto* info = jscCtx->getClassInfo(classId);
        if (info && info->finalizer) {
            // The finalizer will be called by JSC when the object is GC'd
            // (if we created it with a custom class that has a finalizer)
        }
    }
}

void* Value::getPrivateData() const {
    if (!handle_ || !ctx_) return nullptr;
    auto* jscCtx = getJSCContext(ctx_);
    if (!jscCtx) return nullptr;

    auto* handle = static_cast<JSCValueHandle*>(handle_);
    JSGlobalContextRef ctx = jscCtx->rawContext();

    if (!JSValueIsObject(ctx, handle->value)) return nullptr;

    JSObjectRef obj = (JSObjectRef)handle->value;

    // Try direct private data first
    void* data = JSObjectGetPrivate(obj);
    if (data) return data;

    // Fallback to map
    auto it = jscCtx->privateDataMap().find((void*)obj);
    return it != jscCtx->privateDataMap().end() ? it->second : nullptr;
}

// ArrayBuffer Access

void* Value::getArrayBufferData(size_t* outSize) const {
    if (!handle_ || !ctx_) {
        if (outSize) *outSize = 0;
        return nullptr;
    }
    auto* jscCtx = getJSCContext(ctx_);
    if (!jscCtx) {
        if (outSize) *outSize = 0;
        return nullptr;
    }

    auto* handle = static_cast<JSCValueHandle*>(handle_);
    JSGlobalContextRef ctx = jscCtx->rawContext();

    if (!JSValueIsObject(ctx, handle->value)) {
        if (outSize) *outSize = 0;
        return nullptr;
    }

    JSObjectRef obj = (JSObjectRef)handle->value;
    JSValueRef exception = nullptr;

    // Try ArrayBuffer first
    void* data = JSObjectGetArrayBufferBytesPtr(ctx, obj, &exception);
    if (!exception && data) {
        size_t len = JSObjectGetArrayBufferByteLength(ctx, obj, &exception);
        if (outSize) *outSize = len;
        return data;
    }

    // Try TypedArray
    exception = nullptr;
    data = JSObjectGetTypedArrayBytesPtr(ctx, obj, &exception);
    if (!exception && data) {
        // The pointer is to the start of the array's buffer, which is not
        // where a view of part of a buffer starts
        size_t offset = JSObjectGetTypedArrayByteOffset(ctx, obj, &exception);
        size_t len = JSObjectGetTypedArrayByteLength(ctx, obj, &exception);
        if (outSize) *outSize = len;
        return static_cast<uint8_t*>(data) + offset;
    }

    if (outSize) *outSize = 0;
    return nullptr;
}

// Factory

Value Value::fromHandle(Context* ctx, void* handle) {
    Value v;
    v.ctx_ = ctx;
    v.handle_ = handle;
    return v;
}

} // namespace jsengine

#endif // JSENGINE_JSC
