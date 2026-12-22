#include <jsengine/jsengine.h>

#ifdef JSENGINE_QUICKJS

#include "quickjs.h"

#include <cstdint>
#include <exception>
#include <iostream>
#include <unordered_map>
#include <vector>

namespace jsengine {

// Forward declarations
class QuickJSContext;

/// A class with private data. QuickJS registers classes with the runtime, and
/// only says which runtime a finalizer is called for, so the engine has them.
struct ClassInfo {
    Finalizer finalizer;
    /// The instances that are alive, by their address. These are not references.
    std::unordered_map<void*, JSValue> instances;
};

/// QuickJS-based Engine implementation
class QuickJSEngine : public Engine {
public:
    QuickJSEngine() {
        runtime_ = JS_NewRuntime();
        if (!runtime_) {
            throw std::runtime_error("Failed to create QuickJS runtime");
        }

        // For finalizers, which are given the runtime
        JS_SetRuntimeOpaque(runtime_, this);
    }

    ~QuickJSEngine() override {
        // Run GC before freeing runtime
        if (runtime_) {
            JS_RunGC(runtime_);
            JS_FreeRuntime(runtime_);
        }
    }

    EngineType type() const override { return EngineType::QuickJS; }
    const char* name() const override { return "QuickJS"; }

    std::unique_ptr<Context> createContext() override;

    void gc() override {
        if (runtime_) {
            JS_RunGC(runtime_);
        }
    }

    void setMemoryLimit(size_t bytes) override {
        if (runtime_) {
            JS_SetMemoryLimit(runtime_, bytes);
        }
    }

    JSRuntime* runtime() const { return runtime_; }

    /// A turn is one stretch of script that runs without a break: an
    /// evaluation, or one pending job. Rejections that have the same turn
    /// happened in the same stretch.
    void beginTurn() { ++turn_; }
    uint64_t turn() const { return turn_; }

    /// How many evaluations, calls and native functions are in progress, in
    /// all of the contexts: promise jobs are the runtime's, and wait for the
    /// outermost
    int& depth() { return depth_; }

    /// The classes of the contexts that are alive
    std::unordered_map<ClassID, ClassInfo>& classes() { return classes_; }

private:
    JSRuntime* runtime_ = nullptr;
    uint64_t turn_ = 0;
    int depth_ = 0;
    std::unordered_map<ClassID, ClassInfo> classes_;
};

/// QuickJS-based Context implementation
class QuickJSContext : public Context {
public:
    explicit QuickJSContext(QuickJSEngine* engine)
        : engine_(engine) {
        ctx_ = JS_NewContext(engine->runtime());
        if (!ctx_) {
            throw std::runtime_error("Failed to create QuickJS context");
        }

        // Store context pointer for access from static callbacks
        JS_SetContextOpaque(ctx_, this);

        // The tracker belongs to the runtime: it finds the context it is
        // called for through the opaque pointer above
        JS_SetHostPromiseRejectionTracker(engine->runtime(), promiseRejectionTracker, nullptr);
    }

    ~QuickJSContext() override {
        // Execute pending jobs before cleanup
        JSContext* pctx;
        while (JS_ExecutePendingJob(engine_->runtime(), &pctx) > 0) {}

        // Rejections still waiting to be reported hold their promises
        for (auto& rejection : pendingRejections_) {
            JS_FreeValue(ctx_, rejection.promise);
            JS_FreeValue(ctx_, rejection.reason);
        }
        pendingRejections_.clear();

        finalizeInstances();

        // Clean up stored native functions
        for (auto* fn : allocatedFunctions_) {
            delete fn;
        }

        if (ctx_) {
            JS_FreeContext(ctx_);
        }
    }

    Engine& engine() override { return *engine_; }

    // ========================================================================
    // Value Creation
    // ========================================================================

    Value undefined() override {
        return wrapValue(JS_UNDEFINED);
    }

    Value null() override {
        return wrapValue(JS_NULL);
    }

    Value boolean(bool v) override {
        return wrapValue(JS_NewBool(ctx_, v));
    }

    Value number(double v) override {
        return wrapValue(JS_NewFloat64(ctx_, v));
    }

    Value string(std::string_view s) override {
        return wrapValue(JS_NewStringLen(ctx_, s.data(), s.size()));
    }

    Value object() override {
        return wrapValue(JS_NewObject(ctx_));
    }

    Value array() override {
        return wrapValue(JS_NewArray(ctx_));
    }

    // ========================================================================
    // Native Functions
    // ========================================================================

    Value function(const char* /*name*/, NativeFunction fn) override {
        // Store the callback on heap
        auto* fnPtr = new NativeFunction(std::move(fn));
        allocatedFunctions_.push_back(fnPtr);

        // Store pointer in a BigInt for passing through JS_NewCFunctionData
        JSValue ptrValue = JS_NewBigInt64(ctx_, reinterpret_cast<int64_t>(fnPtr));

        JSValue func = JS_NewCFunctionData(ctx_, &nativeCallback, 0, 0, 1, &ptrValue);
        JS_FreeValue(ctx_, ptrValue);

        return wrapValue(func);
    }

    // ========================================================================
    // Classes with Private Data
    // ========================================================================

    ClassID registerClass(const char* name, Finalizer finalizer) override {
        JSClassID classId = 0;
        JS_NewClassID(engine_->runtime(), &classId);

        // Store for later lookup
        engine_->classes()[classId].finalizer = std::move(finalizer);
        classIds_.push_back(classId);

        // Create class definition with our finalizer
        JSClassDef classDef = {};
        classDef.class_name = name;
        classDef.finalizer = &classFinalizer;

        JS_NewClass(engine_->runtime(), classId, &classDef);

        return classId;
    }

    Value newInstance(ClassID classId) override {
        JSValue obj = JS_NewObjectClass(ctx_, static_cast<int>(classId));

        auto it = engine_->classes().find(classId);
        if (it != engine_->classes().end() && JS_IsObject(obj)) {
            it->second.instances.emplace(JS_VALUE_GET_PTR(obj), obj);
        }
        return wrapValue(obj);
    }

    // ========================================================================
    // ArrayBuffer & TypedArrays
    // ========================================================================

    Value newArrayBuffer(const void* data, size_t size) override {
        return wrapValue(JS_NewArrayBufferCopy(ctx_,
            static_cast<const uint8_t*>(data), size));
    }

    Value newArrayBufferExternal(void* data, size_t size, FreeCallback onFree) override {
        JSFreeArrayBufferDataFunc* freeFunc = nullptr;
        void* opaque = nullptr;

        if (onFree) {
            // Store callback on heap
            auto* cb = new FreeCallback(std::move(onFree));
            freeFunc = [](JSRuntime*, void* opaque, void* ptr) {
                auto* callback = static_cast<FreeCallback*>(opaque);
                // We don't have size info here, pass 0
                (*callback)(ptr, 0);
                delete callback;
            };
            opaque = cb;
        }

        return wrapValue(JS_NewArrayBuffer(ctx_,
            static_cast<uint8_t*>(data), size,
            freeFunc, opaque, false));
    }

    Value newFloat32Array(float* data, size_t count, FreeCallback onFree) override {
        // Create external ArrayBuffer for the data
        size_t byteLength = count * sizeof(float);
        Value buffer = newArrayBufferExternal(data, byteLength, std::move(onFree));

        // Get Float32Array constructor and create typed array view
        JSValue global = JS_GetGlobalObject(ctx_);
        JSValue ctor = JS_GetPropertyStr(ctx_, global, "Float32Array");
        JS_FreeValue(ctx_, global);

        JSValue bufferVal = *static_cast<JSValue*>(buffer.handle());
        JSValue typedArray = JS_CallConstructor(ctx_, ctor, 1, &bufferVal);
        JS_FreeValue(ctx_, ctor);

        return wrapValue(typedArray);
    }

    // ========================================================================
    // Globals & Eval
    // ========================================================================

    Value globalObject() override {
        return wrapValue(JS_GetGlobalObject(ctx_));
    }

    void setGlobal(const char* name, Value v) override {
        JSValue global = JS_GetGlobalObject(ctx_);
        JSValue val = v.handle() ? *static_cast<JSValue*>(v.handle()) : JS_UNDEFINED;
        JS_SetPropertyStr(ctx_, global, name, JS_DupValue(ctx_, val));
        JS_FreeValue(ctx_, global);
    }

    Value getGlobal(const char* name) override {
        JSValue global = JS_GetGlobalObject(ctx_);
        JSValue result = JS_GetPropertyStr(ctx_, global, name);
        JS_FreeValue(ctx_, global);
        return wrapValue(result);
    }

    Value eval(std::string_view code, const char* filename) override {
        EvalScope scope(*this);

        engine_->beginTurn();
        JSValue result = JS_Eval(ctx_, code.data(), code.size(),
            filename, JS_EVAL_TYPE_GLOBAL);

        finishScript();
        return wrapValue(result);
    }

    Value evalModule(std::string_view code, const char* filename,
                    ModuleLoader loader) override {
        EvalScope scope(*this);

        currentModuleLoader_ = std::move(loader);

        if (currentModuleLoader_) {
            JS_SetModuleLoaderFunc(JS_GetRuntime(ctx_), nullptr,
                                   moduleLoaderCallback, this);
        }

        engine_->beginTurn();
        JSValue result = JS_Eval(ctx_, code.data(), code.size(),
            filename, JS_EVAL_TYPE_MODULE);

        if (JS_IsException(result)) {
            currentModuleLoader_ = nullptr;
            return wrapValue(result);
        }

        executePendingJobs();
        currentModuleLoader_ = nullptr;

        // A module evaluates to a promise. An error thrown while the module,
        // or one it imports, is running does not come back from JS_Eval as an
        // exception: it rejects that promise. Make it the pending exception,
        // as it is for eval().
        if (JS_PromiseState(ctx_, result) == JS_PROMISE_REJECTED) {
            JSValue reason = JS_PromiseResult(ctx_, result);

            // It is the exception, so it is not an unhandled rejection as well
            forgetModuleRejection(result, reason);
            JS_FreeValue(ctx_, result);
            finishScript();

            return wrapValue(JS_Throw(ctx_, reason));
        }

        finishScript();
        return wrapValue(result);
    }

    // ========================================================================
    // Error Handling
    // ========================================================================

    bool hasException() const override {
        return JS_HasException(ctx_);
    }

    Value getException() override {
        if (!JS_HasException(ctx_)) return undefined();
        return wrapValue(JS_GetException(ctx_));
    }

    void clearException() override {
        if (JS_HasException(ctx_)) {
            JSValue exc = JS_GetException(ctx_);
            JS_FreeValue(ctx_, exc);
        }
    }

    std::string getExceptionMessage() override {
        if (!JS_HasException(ctx_)) {
            return "";
        }

        JSValue exc = JS_GetException(ctx_);
        std::string message = describeThrown(exc);
        JS_FreeValue(ctx_, exc);
        return message;
    }

    // ========================================================================
    // Promises
    // ========================================================================

    void setUnhandledRejectionHandler(UnhandledRejectionHandler handler) override {
        unhandledRejectionHandler_ = std::move(handler);
    }

    Value throwError(const char* message) override {
        JS_ThrowPlainError(ctx_, "%s", message);
        return thrownError();
    }

    Value throwTypeError(const char* message) override {
        JS_ThrowTypeError(ctx_, "%s", message);
        return thrownError();
    }

    // ========================================================================
    // Internal Helpers
    // ========================================================================

    JSContext* rawContext() const { return ctx_; }

    /// Call a function, and then, unless it was called from within a script,
    /// run the promise jobs. Does not allocate if there are none.
    JSValue callFunction(JSValueConst function, JSValueConst thisVal, int argc, JSValueConst* argv) {
        EvalScope scope(*this);

        engine_->beginTurn();
        JSValue result = JS_Call(ctx_, function, thisVal, argc, argv);
        if (engine_->depth() == 1) finishScript();
        return result;
    }

    /// Wrap a JSValue into a Value (takes ownership)
    ///
    /// QuickJS returns a special value for "an exception was thrown", which
    /// scripts never see. The exception is pending in the context, so the
    /// Value is undefined.
    Value wrapValue(JSValue jsVal) {
        if (JS_IsException(jsVal)) jsVal = JS_UNDEFINED;
        JSValue* stored = new JSValue(jsVal);
        return Value::fromHandle(this, stored);
    }

private:
    /// The pending exception, which stays pending
    Value thrownError() {
        JSValue error = JS_GetException(ctx_);
        JS_Throw(ctx_, JS_DupValue(ctx_, error));
        return wrapValue(error);
    }

    /// A promise that was rejected with nothing to handle the rejection
    struct PendingRejection {
        JSValue promise;
        JSValue reason;
        /// The turn it was rejected in (see QuickJSEngine::beginTurn)
        uint64_t turn;
    };

    /// Counts the evaluations and calls in progress. There is more than one
    /// when a native function makes one while a script is calling it.
    struct EvalScope {
        explicit EvalScope(QuickJSContext& context) : context_(context) {
            ++context_.evalDepth_;
            ++context_.engine_->depth();
        }
        ~EvalScope() {
            --context_.evalDepth_;
            --context_.engine_->depth();
        }
        EvalScope(const EvalScope&) = delete;
        EvalScope& operator=(const EvalScope&) = delete;

        QuickJSContext& context_;
    };

    /// How many times the rejection handler is called for what it caused itself
    static constexpr int kMaxHandlerRounds = 10;

    /// Run the promise jobs, and report the rejections that they leave. An
    /// exception that the script ended with is still the exception afterwards.
    void finishScript() {
        if (!JS_IsJobPending(engine_->runtime()) && pendingRejections_.empty()) return;

        const bool hadException = JS_HasException(ctx_);
        JSValue exception = hadException ? JS_GetException(ctx_) : JS_UNDEFINED;

        // The handler can run script that makes more of both. One that always
        // does must not keep this going for ever: the rest is left for the
        // next script.
        executePendingJobs();
        for (int round = 0; round < kMaxHandlerRounds && reportUnhandledRejections(); round++) {
            executePendingJobs();
        }

        if (hadException) JS_Throw(ctx_, exception);
    }

    void executePendingJobs() {
        JSContext* pctx;
        int ret;
        do {
            engine_->beginTurn();
            ret = JS_ExecutePendingJob(engine_->runtime(), &pctx);
        } while (ret > 0);
        if (ret < 0 && JS_HasException(pctx)) {
            // Log but don't clear - let user handle it
        }
    }

    /// A thrown value as text: what it converts to, then its stack if it has
    /// one. Leaves no exception of its own behind.
    std::string describeThrown(JSValueConst thrown) {
        std::string message = "Unknown error";
        if (const char* str = JS_ToCString(ctx_, thrown)) {
            message = str;
            JS_FreeCString(ctx_, str);
        } else {
            JS_FreeValue(ctx_, JS_GetException(ctx_));
        }

        // Only an object has a stack: reading a property of null or undefined
        // would throw
        if (JS_IsObject(thrown)) {
            JSValue stack = JS_GetPropertyStr(ctx_, thrown, "stack");
            if (JS_IsException(stack)) {
                JS_FreeValue(ctx_, JS_GetException(ctx_));
            } else if (!JS_IsUndefined(stack)) {
                if (const char* stackStr = JS_ToCString(ctx_, stack)) {
                    message += "\n";
                    message += stackStr;
                    JS_FreeCString(ctx_, stackStr);
                } else {
                    JS_FreeValue(ctx_, JS_GetException(ctx_));
                }
            }
            JS_FreeValue(ctx_, stack);
        }

        return message;
    }

    /// Called by QuickJS when a promise is rejected with no handler, and again
    /// (isHandled) if one is added to it afterwards
    static void promiseRejectionTracker(JSContext* ctx, JSValueConst promise,
                                        JSValueConst reason, bool isHandled,
                                        void* /*opaque*/) {
        auto* self = static_cast<QuickJSContext*>(JS_GetContextOpaque(ctx));
        if (!self) return;

        if (isHandled) {
            self->forgetRejection(promise);
        } else if (self->unhandledRejectionHandler_) {
            self->pendingRejections_.push_back(
                {JS_DupValue(ctx, promise), JS_DupValue(ctx, reason), self->engine_->turn()});
        }
    }

    void forgetRejection(JSValueConst promise) {
        for (auto it = pendingRejections_.begin(); it != pendingRejections_.end(); ++it) {
            if (JS_VALUE_GET_PTR(it->promise) == JS_VALUE_GET_PTR(promise)) {
                JS_FreeValue(ctx_, it->promise);
                JS_FreeValue(ctx_, it->reason);
                pendingRejections_.erase(it);
                return;
            }
        }
    }

    /// Forget the rejection of a module's promise, which evalModule() makes
    /// the exception.
    ///
    /// QuickJS runs a module's body as an async function. When it runs the
    /// body to its end in one go and the body throws, the function's own
    /// promise is rejected with nothing to handle it, and the module's
    /// promise straight after it. That first one is forgotten as well: it is
    /// the rejection recorded just before the module's, in the same turn and
    /// with the same reason. Another promise that the script rejected with
    /// that value is a rejection of its own, and stays.
    void forgetModuleRejection(JSValueConst modulePromise, JSValueConst reason) {
        auto last = pendingRejections_.begin();
        while (last != pendingRejections_.end() &&
               JS_VALUE_GET_PTR(last->promise) != JS_VALUE_GET_PTR(modulePromise)) {
            ++last;
        }
        if (last == pendingRejections_.end()) return;

        auto first = last;
        if (last != pendingRejections_.begin()) {
            auto before = last - 1;
            if (before->turn == last->turn && JS_IsSameValue(ctx_, before->reason, reason)) {
                first = before;
            }
        }

        for (auto it = first; it != last + 1; ++it) {
            JS_FreeValue(ctx_, it->promise);
            JS_FreeValue(ctx_, it->reason);
        }
        pendingRejections_.erase(first, last + 1);
    }

    /// Report the rejections that are still unhandled now that the pending
    /// jobs have run. An evaluation inside another leaves them to the outer
    /// one: the script that is running can still add a handler. Returns
    /// whether it called the handler.
    bool reportUnhandledRejections() {
        if (evalDepth_ > 1 || pendingRejections_.empty()) return false;

        // The handler can evaluate code, or set another handler
        auto rejections = std::move(pendingRejections_);
        pendingRejections_.clear();
        auto handler = unhandledRejectionHandler_;

        std::vector<std::string> messages;
        messages.reserve(rejections.size());
        for (auto& rejection : rejections) {
            messages.push_back(describeThrown(rejection.reason));
            JS_FreeValue(ctx_, rejection.promise);
            JS_FreeValue(ctx_, rejection.reason);
        }

        if (!handler) return false;
        for (const auto& message : messages) {
            handler(message);
        }
        return true;
    }

    static JSValue nativeCallback(JSContext* ctx, JSValueConst thisVal,
                                  int argc, JSValueConst* argv,
                                  int /*magic*/, JSValue* funcData) {
        // Get context wrapper
        auto* self = static_cast<QuickJSContext*>(JS_GetContextOpaque(ctx));
        if (!self) return JS_UNDEFINED;

        // Extract function pointer from BigInt
        int64_t ptrVal;
        if (JS_ToBigInt64(ctx, &ptrVal, funcData[0]) < 0) {
            return JS_UNDEFINED;
        }
        auto* fn = reinterpret_cast<NativeFunction*>(ptrVal);
        if (!fn) return JS_UNDEFINED;

        // Convert arguments
        std::vector<Value> args;
        args.reserve(argc);
        for (int i = 0; i < argc; i++) {
            args.push_back(self->wrapValue(JS_DupValue(ctx, argv[i])));
        }

        // Convert this value
        Value thisArg = self->wrapValue(JS_DupValue(ctx, thisVal));

        // What the function calls is part of the script that is calling it
        struct DepthScope {
            explicit DepthScope(int& depth) : depth_(depth) { ++depth_; }
            ~DepthScope() { --depth_; }
            int& depth_;
        } depthScope(self->engine_->depth());

        // An exception that is still pending when the function returns is thrown
        // into the script. One from before the script ran is not the function's.
        const bool hadException = JS_HasException(ctx);
        JSValue outerException = hadException ? JS_GetException(ctx) : JS_UNDEFINED;

        // No C++ exception can go through the engine, so one becomes an error
        Value result;
        try {
            result = (*fn)(*self, thisArg, args);
        } catch (const std::exception& e) {
            self->throwError(e.what());
        } catch (...) {
            self->throwError("Unknown C++ exception");
        }

        if (JS_HasException(ctx)) {
            JS_FreeValue(ctx, outerException);
            return JS_EXCEPTION;
        }
        if (hadException) JS_Throw(ctx, outerException);

        // Return the result
        if (result.handle()) {
            JSValue* val = static_cast<JSValue*>(result.handle());
            return JS_DupValue(ctx, *val);
        }
        return JS_UNDEFINED;
    }

    static JSModuleDef* moduleLoaderCallback(JSContext* ctx,
                                               const char* module_name,
                                               void* opaque) {
        // QuickJS takes a null return to mean that an exception was thrown.
        // Without one the import fails with nothing to report.
        auto* self = static_cast<QuickJSContext*>(opaque);
        if (!self->currentModuleLoader_) {
            JS_ThrowReferenceError(ctx, "could not load module '%s': no module loader", module_name);
            return nullptr;
        }

        auto source = self->currentModuleLoader_(module_name);
        if (!source) {
            JS_ThrowReferenceError(ctx, "could not load module '%s'", module_name);
            return nullptr;
        }

        JSValue func = JS_Eval(ctx, source->data(), source->size(),
                               module_name,
                               JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY);
        if (JS_IsException(func)) return nullptr;

        auto* mod = static_cast<JSModuleDef*>(JS_VALUE_GET_PTR(func));
        JS_FreeValue(ctx, func);
        return mod;
    }

    /// Called by QuickJS when it frees an instance
    static void classFinalizer(JSRuntime* rt, JSValue val) {
        auto* engine = static_cast<QuickJSEngine*>(JS_GetRuntimeOpaque(rt));

        // Without its class, the instance was finalized with the context
        JSClassID classId = JS_GetClassID(val);
        auto it = engine->classes().find(classId);
        if (it == engine->classes().end()) return;

        ClassInfo& info = it->second;
        info.instances.erase(JS_VALUE_GET_PTR(val));

        void* opaque = JS_GetOpaque(val, classId);
        if (opaque && info.finalizer) {
            info.finalizer(opaque);
        }
    }

    /// Finalize the instances of this context's classes that are still alive,
    /// and forget the classes. QuickJS can keep an object for longer than the
    /// context, such as one in a reference cycle, and the finalizers can hold
    /// Values, which have to be released while there is still a context.
    void finalizeInstances() {
        for (JSClassID classId : classIds_) {
            ClassInfo& info = engine_->classes()[classId];

            // A finalizer can cause other instances to be freed
            while (!info.instances.empty()) {
                auto it = info.instances.begin();
                JSValue obj = it->second;
                info.instances.erase(it);

                void* opaque = JS_GetOpaque(obj, classId);
                if (opaque && info.finalizer) {
                    JS_SetOpaque(obj, nullptr);
                    info.finalizer(opaque);
                }
            }
        }

        // Releasing what a finalizer holds can free instances, which looks
        // for their classes, so that is done once the classes are gone
        std::vector<Finalizer> finalizers;
        for (JSClassID classId : classIds_) {
            auto it = engine_->classes().find(classId);
            finalizers.push_back(std::move(it->second.finalizer));
            engine_->classes().erase(it);
        }
        classIds_.clear();
    }

    QuickJSEngine* engine_;
    JSContext* ctx_ = nullptr;
    std::vector<NativeFunction*> allocatedFunctions_;
    std::vector<JSClassID> classIds_;  // The classes registered here
    ModuleLoader currentModuleLoader_;
    UnhandledRejectionHandler unhandledRejectionHandler_;
    std::vector<PendingRejection> pendingRejections_;
    int evalDepth_ = 0;
};

// Engine factory
std::unique_ptr<Context> QuickJSEngine::createContext() {
    return std::make_unique<QuickJSContext>(this);
}

std::unique_ptr<Engine> createQuickJSEngine() {
    return std::make_unique<QuickJSEngine>();
}

// ============================================================================
// Helper to get raw JSContext from Context
// ============================================================================

JSContext* getQuickJSContext(Context* ctx) {
    if (!ctx) return nullptr;
    auto* qjsCtx = static_cast<QuickJSContext*>(ctx);
    return qjsCtx->rawContext();
}

// ============================================================================
// Value Implementation
// ============================================================================

Value::~Value() {
    if (handle_ && ctx_) {
        JSValue* val = static_cast<JSValue*>(handle_);
        JSContext* jsCtx = getQuickJSContext(ctx_);
        if (jsCtx) {
            JS_FreeValue(jsCtx, *val);
        }
        delete val;
    }
}

Value::Value(const Value& other)
    : ctx_(other.ctx_), handle_(nullptr) {
    if (other.handle_ && other.ctx_) {
        JSValue* otherVal = static_cast<JSValue*>(other.handle_);
        JSContext* jsCtx = getQuickJSContext(ctx_);
        if (jsCtx) {
            JSValue* newVal = new JSValue(JS_DupValue(jsCtx, *otherVal));
            handle_ = newVal;
        }
    }
}

Value& Value::operator=(const Value& other) {
    if (this != &other) {
        if (handle_ && ctx_) {
            JSValue* val = static_cast<JSValue*>(handle_);
            JSContext* jsCtx = getQuickJSContext(ctx_);
            if (jsCtx) {
                JS_FreeValue(jsCtx, *val);
            }
            delete val;
        }

        ctx_ = other.ctx_;
        handle_ = nullptr;

        if (other.handle_ && other.ctx_) {
            JSValue* otherVal = static_cast<JSValue*>(other.handle_);
            JSContext* jsCtx = getQuickJSContext(ctx_);
            if (jsCtx) {
                JSValue* newVal = new JSValue(JS_DupValue(jsCtx, *otherVal));
                handle_ = newVal;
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
        if (handle_ && ctx_) {
            JSValue* val = static_cast<JSValue*>(handle_);
            JSContext* jsCtx = getQuickJSContext(ctx_);
            if (jsCtx) {
                JS_FreeValue(jsCtx, *val);
            }
            delete val;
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
    JSValue* val = static_cast<JSValue*>(handle_);
    return JS_IsUndefined(*val);
}

bool Value::isNull() const {
    if (!handle_) return false;
    JSValue* val = static_cast<JSValue*>(handle_);
    return JS_IsNull(*val);
}

bool Value::isBoolean() const {
    if (!handle_) return false;
    JSValue* val = static_cast<JSValue*>(handle_);
    return JS_IsBool(*val);
}

bool Value::isNumber() const {
    if (!handle_) return false;
    JSValue* val = static_cast<JSValue*>(handle_);
    return JS_IsNumber(*val);
}

bool Value::isString() const {
    if (!handle_) return false;
    JSValue* val = static_cast<JSValue*>(handle_);
    return JS_IsString(*val);
}

bool Value::isObject() const {
    if (!handle_) return false;
    JSValue* val = static_cast<JSValue*>(handle_);
    return JS_IsObject(*val);
}

bool Value::isArray() const {
    if (!handle_ || !ctx_) return false;
    JSValue* val = static_cast<JSValue*>(handle_);
    return JS_IsArray(*val);
}

bool Value::isFunction() const {
    if (!handle_ || !ctx_) return false;
    JSValue* val = static_cast<JSValue*>(handle_);
    JSContext* jsCtx = getQuickJSContext(ctx_);
    if (!jsCtx) return false;
    return JS_IsFunction(jsCtx, *val);
}

bool Value::isArrayBuffer() const {
    if (!handle_) return false;
    JSValue* val = static_cast<JSValue*>(handle_);
    return JS_IsArrayBuffer(*val);
}

// Value Conversion

bool Value::toBoolean() const {
    if (!handle_ || !ctx_) return false;
    JSValue* val = static_cast<JSValue*>(handle_);
    JSContext* jsCtx = getQuickJSContext(ctx_);
    if (!jsCtx) return false;
    return JS_ToBool(jsCtx, *val) != 0;
}

double Value::toNumber() const {
    if (!handle_ || !ctx_) return 0.0;
    JSValue* val = static_cast<JSValue*>(handle_);
    JSContext* jsCtx = getQuickJSContext(ctx_);
    if (!jsCtx) return 0.0;

    double result;
    if (JS_ToFloat64(jsCtx, &result, *val) < 0) {
        return 0.0;
    }
    return result;
}

int32_t Value::toInt32() const {
    if (!handle_ || !ctx_) return 0;
    JSValue* val = static_cast<JSValue*>(handle_);
    JSContext* jsCtx = getQuickJSContext(ctx_);
    if (!jsCtx) return 0;

    int32_t result;
    if (JS_ToInt32(jsCtx, &result, *val) < 0) {
        return 0;
    }
    return result;
}

uint32_t Value::toUint32() const {
    if (!handle_ || !ctx_) return 0;
    JSValue* val = static_cast<JSValue*>(handle_);
    JSContext* jsCtx = getQuickJSContext(ctx_);
    if (!jsCtx) return 0;

    uint32_t result;
    if (JS_ToUint32(jsCtx, &result, *val) < 0) {
        return 0;
    }
    return result;
}

std::string Value::toString() const {
    if (!handle_ || !ctx_) return "";
    JSValue* val = static_cast<JSValue*>(handle_);
    JSContext* jsCtx = getQuickJSContext(ctx_);
    if (!jsCtx) return "";

    const char* str = JS_ToCString(jsCtx, *val);
    if (!str) return "";
    std::string result(str);
    JS_FreeCString(jsCtx, str);
    return result;
}

// Object Properties

Value Value::getProperty(const char* name) const {
    if (!handle_ || !ctx_) return Value();
    JSValue* val = static_cast<JSValue*>(handle_);
    JSContext* jsCtx = getQuickJSContext(ctx_);
    if (!jsCtx) return Value();

    JSValue result = JS_GetPropertyStr(jsCtx, *val, name);
    return static_cast<QuickJSContext*>(ctx_)->wrapValue(result);
}

void Value::setProperty(const char* name, Value v) {
    if (!handle_ || !ctx_) return;
    JSValue* val = static_cast<JSValue*>(handle_);
    JSValue propVal = v.handle_ ? *static_cast<JSValue*>(v.handle_) : JS_UNDEFINED;
    JSContext* jsCtx = getQuickJSContext(ctx_);
    if (!jsCtx) return;

    JS_SetPropertyStr(jsCtx, *val, name, JS_DupValue(jsCtx, propVal));
}

bool Value::hasProperty(const char* name) const {
    if (!handle_ || !ctx_) return false;
    JSValue* val = static_cast<JSValue*>(handle_);
    JSContext* jsCtx = getQuickJSContext(ctx_);
    if (!jsCtx) return false;

    JSAtom atom = JS_NewAtom(jsCtx, name);
    int result = JS_HasProperty(jsCtx, *val, atom);
    JS_FreeAtom(jsCtx, atom);
    return result > 0;
}

Value Value::getProperty(uint32_t index) const {
    if (!handle_ || !ctx_) return Value();
    JSValue* val = static_cast<JSValue*>(handle_);
    JSContext* jsCtx = getQuickJSContext(ctx_);
    if (!jsCtx) return Value();

    JSValue result = JS_GetPropertyUint32(jsCtx, *val, index);
    return static_cast<QuickJSContext*>(ctx_)->wrapValue(result);
}

void Value::setProperty(uint32_t index, Value v) {
    if (!handle_ || !ctx_) return;
    JSValue* val = static_cast<JSValue*>(handle_);
    JSValue propVal = v.handle_ ? *static_cast<JSValue*>(v.handle_) : JS_UNDEFINED;
    JSContext* jsCtx = getQuickJSContext(ctx_);
    if (!jsCtx) return;

    JS_SetPropertyUint32(jsCtx, *val, index, JS_DupValue(jsCtx, propVal));
}

uint32_t Value::length() const {
    Value len = getProperty("length");
    return len.toUint32();
}

// Function Calls

Value Value::call(Value thisVal, std::span<const Value> args) const {
    if (!handle_ || !ctx_) return Value();
    JSValue* funcVal = static_cast<JSValue*>(handle_);
    JSContext* jsCtx = getQuickJSContext(ctx_);
    if (!jsCtx) return Value();

    std::vector<JSValue> jsArgs;
    jsArgs.reserve(args.size());
    for (const auto& arg : args) {
        if (arg.handle_) {
            jsArgs.push_back(*static_cast<JSValue*>(arg.handle_));
        } else {
            jsArgs.push_back(JS_UNDEFINED);
        }
    }

    JSValue jsThis = thisVal.handle_
        ? *static_cast<JSValue*>(thisVal.handle_)
        : JS_UNDEFINED;

    JSValue result = static_cast<QuickJSContext*>(ctx_)->callFunction(*funcVal, jsThis,
        static_cast<int>(jsArgs.size()), jsArgs.data());

    return static_cast<QuickJSContext*>(ctx_)->wrapValue(result);
}

Value Value::call(std::span<const Value> args) const {
    return call(Value(), args);
}

Value Value::call() const {
    return call(Value(), std::span<const Value>());
}

void Value::callVoid() const {
    if (!handle_ || !ctx_) return;
    JSContext* jsCtx = getQuickJSContext(ctx_);
    if (!jsCtx) return;
    JS_FreeValue(jsCtx, static_cast<QuickJSContext*>(ctx_)->callFunction(
        *static_cast<JSValue*>(handle_), JS_UNDEFINED, 0, nullptr));
}

// Private Data

void Value::setPrivateData(void* data) {
    if (!handle_) return;
    JSValue* val = static_cast<JSValue*>(handle_);
    JS_SetOpaque(*val, data);
}

void* Value::getPrivateData() const {
    if (!handle_) return nullptr;
    JSValue* val = static_cast<JSValue*>(handle_);
    JSClassID classId = JS_GetClassID(*val);
    return JS_GetOpaque(*val, classId);
}

// ArrayBuffer Access

void* Value::getArrayBufferData(size_t* outSize) const {
    if (!handle_ || !ctx_) {
        if (outSize) *outSize = 0;
        return nullptr;
    }

    JSValue* val = static_cast<JSValue*>(handle_);
    JSContext* jsCtx = getQuickJSContext(ctx_);
    if (!jsCtx) {
        if (outSize) *outSize = 0;
        return nullptr;
    }

    const bool hadException = JS_HasException(jsCtx);
    size_t size = 0;
    uint8_t* data = nullptr;

    if (JS_GetTypedArrayType(*val) >= 0) {
        size_t byteOffset = 0;
        size_t byteLength = 0;
        size_t bytesPerElement = 0;
        JSValue buffer = JS_GetTypedArrayBuffer(jsCtx, *val, &byteOffset, &byteLength, &bytesPerElement);
        if (!JS_IsException(buffer)) {
            size_t bufferLen = 0;
            data = JS_GetArrayBuffer(jsCtx, &bufferLen, buffer);
            JS_FreeValue(jsCtx, buffer);
            if (data) {
                data += byteOffset;
                size = byteLength;
            }
        }
    } else {
        data = JS_GetArrayBuffer(jsCtx, &size, *val);
    }

    // QuickJS throws when the value is not a buffer, or is one that has been
    // detached. Having no data is this function's answer, not an error, so
    // that exception is not left for the next hasException() to find.
    if (!data) {
        size = 0;
        if (!hadException && JS_HasException(jsCtx)) JS_FreeValue(jsCtx, JS_GetException(jsCtx));
    }

    if (outSize) *outSize = size;
    return data;
}

// Factory

Value Value::fromHandle(Context* ctx, void* handle) {
    Value v;
    v.ctx_ = ctx;
    v.handle_ = handle;
    return v;
}

} // namespace jsengine

#endif // JSENGINE_QUICKJS
