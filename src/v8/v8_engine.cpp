/**
 * V8 JavaScript Engine Implementation for jsengine
 *
 * Uses Google's V8 engine for high-performance JavaScript execution.
 * V8 has JIT compilation, making it much faster than interpreter-only engines.
 *
 * Adapted from Mystral's V8 implementation to match jsengine's RAII Value API.
 */

#include <jsengine/jsengine.h>

#ifdef JSENGINE_V8

#include "v8.h"
#include "libplatform/libplatform.h"

#include <cstring>
#include <exception>
#include <iostream>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <chrono>

namespace jsengine {

// Forward declarations
class V8Context;

// V8 platform (shared across all isolates)
static std::unique_ptr<v8::Platform> g_platform;
static bool g_initialized = false;

/**
 * Initialize V8 (call once at startup)
 */
static bool initializeV8() {
    if (g_initialized) {
        return true;
    }

    // Initialize V8
    v8::V8::InitializeICUDefaultLocation("");
    v8::V8::InitializeExternalStartupData("");

    g_platform = v8::platform::NewDefaultPlatform();
    v8::V8::InitializePlatform(g_platform.get());
    v8::V8::Initialize();

    g_initialized = true;
    return true;
}

// Helper to get V8Context from Context*
static V8Context* getV8Context(Context* ctx);

static v8::Local<v8::External> makeExternal(v8::Isolate* isolate, void* value) {
#if V8_MAJOR_VERSION >= 15
    return v8::External::New(isolate, value, v8::kExternalPointerTypeTagDefault);
#else
    return v8::External::New(isolate, value);
#endif
}

static void* externalValue(v8::Local<v8::External> external) {
#if V8_MAJOR_VERSION >= 15
    return external->Value(v8::kExternalPointerTypeTagDefault);
#else
    return external->Value();
#endif
}

/// V8-based Engine implementation
class V8Engine : public Engine {
public:
    V8Engine() {
        if (!g_initialized) {
            initializeV8();
        }

        // Create isolate
        v8::Isolate::CreateParams create_params;
        create_params.array_buffer_allocator =
            v8::ArrayBuffer::Allocator::NewDefaultAllocator();
        isolate_ = v8::Isolate::New(create_params);
        allocator_ = create_params.array_buffer_allocator;

        // For V8's callbacks, which are given the isolate and not the engine
        isolate_->SetData(0, this);
    }

    ~V8Engine() override {
        if (isolate_) {
            isolate_->Dispose();
        }
        delete allocator_;
    }

    EngineType type() const override { return EngineType::V8; }
    const char* name() const override { return "V8"; }

    std::unique_ptr<Context> createContext() override;

    void gc() override {
        // V8 only exposes GC controls as embedder hints/testing hooks. The
        // shared V8 15 artifacts can crash when forced after isolate teardown
        // in another engine, so keep this API best-effort for the V8 backend.
    }

    void setMemoryLimit(size_t bytes) override {
        // V8 doesn't have a simple memory limit API like QuickJS
        // Could use isolate_->AdjustAmountOfExternalAllocatedMemory
        (void)bytes;
    }

    v8::Isolate* isolate() const { return isolate_; }

    /// The contexts of this engine that are alive
    std::vector<V8Context*>& contexts() { return contexts_; }

private:
    v8::Isolate* isolate_ = nullptr;
    v8::ArrayBuffer::Allocator* allocator_ = nullptr;
    std::vector<V8Context*> contexts_;
};

// Class registration data
struct ClassInfo {
    std::string name;
    Finalizer finalizer;
};

// Private native data finalizer owned by the context.
struct FinalizerRecord {
    V8Context* owner;
    v8::Global<v8::Object> object;  // Weak: it does not keep the object alive
    Finalizer callback;
    void* data;
    bool finalized = false;
};

struct ExternalBufferInfo {
    FreeCallback callback;
};

/// V8-based Context implementation
class V8Context : public Context {
public:
    explicit V8Context(V8Engine* engine)
        : engine_(engine), isolate_(engine->isolate()) {

        v8::Isolate::Scope isolate_scope(isolate_);
        v8::HandleScope handle_scope(isolate_);

        v8::Local<v8::Context> context = v8::Context::New(isolate_);
        context_.Reset(isolate_, context);

        // Cache the private key for private data storage
        v8::Local<v8::Private> privateKey = v8::Private::ForApi(isolate_,
            v8::String::NewFromUtf8(isolate_, "__jsengine_private__").ToLocalChecked());
        privateKey_.Reset(isolate_, privateKey);

        // Cache the class ID key
        v8::Local<v8::Private> classIdKey = v8::Private::ForApi(isolate_,
            v8::String::NewFromUtf8(isolate_, "__jsengine_classid__").ToLocalChecked());
        classIdKey_.Reset(isolate_, classIdKey);

        // And the key for an object's finalizer record
        v8::Local<v8::Private> recordKey = v8::Private::ForApi(isolate_,
            v8::String::NewFromUtf8(isolate_, "__jsengine_finalizer__").ToLocalChecked());
        recordKey_.Reset(isolate_, recordKey);

        // For V8's callbacks: see owner()
        engine_->contexts().push_back(this);

        // Unhandled promise rejections: V8 says when a promise is rejected
        // with no handler, and when it has run the microtasks that could
        // still have added one
        isolate_->SetPromiseRejectCallback(promiseRejectCallback);
        isolate_->AddMicrotasksCompletedCallback(microtasksCompletedCallback, this);

        // Set up console
        {
            v8::Context::Scope context_scope(context);
            setupConsole();
        }
    }

    ~V8Context() override {
        v8::Isolate::Scope isolate_scope(isolate_);
        v8::HandleScope handle_scope(isolate_);
        v8::Local<v8::Context> context = context_.Get(isolate_);
        v8::Context::Scope context_scope(context);

        isolate_->RemoveMicrotasksCompletedCallback(microtasksCompletedCallback, this);
        pendingRejections_.clear();

        // Clean up stored native functions
        for (auto* fn : allocatedFunctions_) {
            delete fn;
        }

        // Finalize the objects that are still alive, and those that V8 has
        // collected since finalizeCollected() was last called. A finalizer can
        // set private data, which can add a record.
        finalizeCollected();
        while (!finalizerRecords_.empty()) {
            auto* record = *finalizerRecords_.begin();
            finalizerRecords_.erase(finalizerRecords_.begin());
            std::erase(collectedRecords_, record);
            clearRecordPrivateData(record, context);
            record->object.Reset();
            finalizeRecord(record);
            delete record;
        }

        clearException();
        recordKey_.Reset();
        classIdKey_.Reset();
        privateKey_.Reset();
        context_.Reset();

        std::erase(engine_->contexts(), this);
    }

    Engine& engine() override { return *engine_; }

    // ========================================================================
    // Value Creation
    // ========================================================================

    Value undefined() override {
        v8::Isolate::Scope isolate_scope(isolate_);
        v8::HandleScope handle_scope(isolate_);
        return wrapValue(v8::Undefined(isolate_));
    }

    Value null() override {
        v8::Isolate::Scope isolate_scope(isolate_);
        v8::HandleScope handle_scope(isolate_);
        return wrapValue(v8::Null(isolate_));
    }

    Value boolean(bool v) override {
        v8::Isolate::Scope isolate_scope(isolate_);
        v8::HandleScope handle_scope(isolate_);
        return wrapValue(v8::Boolean::New(isolate_, v));
    }

    Value number(double v) override {
        v8::Isolate::Scope isolate_scope(isolate_);
        v8::HandleScope handle_scope(isolate_);
        return wrapValue(v8::Number::New(isolate_, v));
    }

    Value string(std::string_view s) override {
        v8::Isolate::Scope isolate_scope(isolate_);
        v8::HandleScope handle_scope(isolate_);
        return wrapValue(v8::String::NewFromUtf8(isolate_, s.data(),
            v8::NewStringType::kNormal, static_cast<int>(s.size())).ToLocalChecked());
    }

    Value object() override {
        v8::Isolate::Scope isolate_scope(isolate_);
        v8::HandleScope handle_scope(isolate_);
        v8::Local<v8::Context> context = context_.Get(isolate_);
        v8::Context::Scope context_scope(context);
        return wrapValue(v8::Object::New(isolate_));
    }

    Value array() override {
        v8::Isolate::Scope isolate_scope(isolate_);
        v8::HandleScope handle_scope(isolate_);
        v8::Local<v8::Context> context = context_.Get(isolate_);
        v8::Context::Scope context_scope(context);
        return wrapValue(v8::Array::New(isolate_));
    }

    // ========================================================================
    // Native Functions
    // ========================================================================

    Value function(const char* name, NativeFunction fn) override {
        v8::Isolate::Scope isolate_scope(isolate_);
        v8::HandleScope handle_scope(isolate_);
        v8::Local<v8::Context> context = context_.Get(isolate_);
        v8::Context::Scope context_scope(context);

        // Store the callback on heap
        auto* fnPtr = new NativeFunction(std::move(fn));
        allocatedFunctions_.push_back(fnPtr);

        v8::Local<v8::External> external = makeExternal(isolate_, fnPtr);
        v8::Local<v8::Function> func =
            v8::Function::New(context, nativeCallback, external).ToLocalChecked();

        if (name) {
            func->SetName(v8::String::NewFromUtf8(isolate_, name).ToLocalChecked());
        }

        return wrapValue(func);
    }

    // ========================================================================
    // Classes with Private Data
    // ========================================================================

    ClassID registerClass(const char* name, Finalizer finalizer) override {
        ClassID id = nextClassId_++;
        classInfos_[id] = {name, std::move(finalizer)};
        return id;
    }

    Value newInstance(ClassID classId) override {
        finalizeCollected();

        v8::Isolate::Scope isolate_scope(isolate_);
        v8::HandleScope handle_scope(isolate_);
        v8::Local<v8::Context> context = context_.Get(isolate_);
        v8::Context::Scope context_scope(context);

        v8::Local<v8::Object> obj = v8::Object::New(isolate_);

        // Store class ID in a private property
        v8::Local<v8::Private> classIdKey = classIdKey_.Get(isolate_);
        obj->SetPrivate(context, classIdKey, v8::Integer::New(isolate_, static_cast<int>(classId)));

        return wrapValue(obj);
    }

    // ========================================================================
    // ArrayBuffer & TypedArrays
    // ========================================================================

    Value newArrayBuffer(const void* data, size_t size) override {
        v8::Isolate::Scope isolate_scope(isolate_);
        v8::HandleScope handle_scope(isolate_);
        v8::Local<v8::Context> context = context_.Get(isolate_);
        v8::Context::Scope context_scope(context);

        std::unique_ptr<v8::BackingStore> backingStore =
            v8::ArrayBuffer::NewBackingStore(isolate_, size);

        if (data && size > 0) {
            memcpy(backingStore->Data(), data, size);
        }

        v8::Local<v8::ArrayBuffer> arrayBuffer =
            v8::ArrayBuffer::New(isolate_, std::move(backingStore));

        return wrapValue(arrayBuffer);
    }

    Value newArrayBufferExternal(void* data, size_t size, FreeCallback onFree) override {
        v8::Isolate::Scope isolate_scope(isolate_);
        v8::HandleScope handle_scope(isolate_);
        v8::Local<v8::Context> context = context_.Get(isolate_);
        v8::Context::Scope context_scope(context);

        v8::Local<v8::ArrayBuffer> arrayBuffer =
            v8::ArrayBuffer::New(isolate_, makeExternalBackingStore(data, size, std::move(onFree)));

        return wrapValue(arrayBuffer);
    }

    Value newFloat32Array(float* data, size_t count, FreeCallback onFree) override {
        v8::Isolate::Scope isolate_scope(isolate_);
        v8::HandleScope handle_scope(isolate_);
        v8::Local<v8::Context> context = context_.Get(isolate_);
        v8::Context::Scope context_scope(context);

        size_t byteLength = count * sizeof(float);

        v8::Local<v8::ArrayBuffer> arrayBuffer =
            v8::ArrayBuffer::New(isolate_, makeExternalBackingStore(data, byteLength, std::move(onFree)));
        v8::Local<v8::Float32Array> typedArray =
            v8::Float32Array::New(arrayBuffer, 0, count);

        return wrapValue(typedArray);
    }

    // ========================================================================
    // Globals & Eval
    // ========================================================================

    Value globalObject() override {
        v8::Isolate::Scope isolate_scope(isolate_);
        v8::HandleScope handle_scope(isolate_);
        v8::Local<v8::Context> context = context_.Get(isolate_);
        return wrapValue(context->Global());
    }

    void setGlobal(const char* name, Value v) override {
        v8::Isolate::Scope isolate_scope(isolate_);
        v8::HandleScope handle_scope(isolate_);
        v8::Local<v8::Context> context = context_.Get(isolate_);
        v8::Context::Scope context_scope(context);

        v8::Local<v8::Object> global = context->Global();
        v8::Local<v8::Value> val = v8::Undefined(isolate_);
        if (v.handle()) {
            val = static_cast<v8::Persistent<v8::Value>*>(v.handle())->Get(isolate_);
        }

        // A script can have given the global a setter, which can throw
        v8::TryCatch try_catch(isolate_);
        if (global->Set(context,
                v8::String::NewFromUtf8(isolate_, name).ToLocalChecked(),
                val).IsNothing()) {
            recordException(try_catch);
        }
    }

    Value getGlobal(const char* name) override {
        v8::Isolate::Scope isolate_scope(isolate_);
        v8::HandleScope handle_scope(isolate_);
        v8::Local<v8::Context> context = context_.Get(isolate_);
        v8::Context::Scope context_scope(context);

        v8::Local<v8::Object> global = context->Global();
        v8::TryCatch try_catch(isolate_);
        v8::Local<v8::Value> result;
        if (!global->Get(context,
                v8::String::NewFromUtf8(isolate_, name).ToLocalChecked()).ToLocal(&result)) {
            recordException(try_catch);
            result = v8::Undefined(isolate_);
        }

        return wrapValue(result);
    }

    Value eval(std::string_view code, const char* filename) override {
        finalizeCollected();

        v8::Isolate::Scope isolate_scope(isolate_);
        v8::HandleScope handle_scope(isolate_);
        v8::Local<v8::Context> context = context_.Get(isolate_);
        v8::Context::Scope context_scope(context);
        HandlerJobs handler_jobs(*this);

        v8::Local<v8::String> source = v8::String::NewFromUtf8(isolate_,
            code.data(), v8::NewStringType::kNormal, static_cast<int>(code.size())).ToLocalChecked();

        v8::ScriptOrigin origin(
            v8::String::NewFromUtf8(isolate_, filename).ToLocalChecked());

        v8::TryCatch try_catch(isolate_);
        v8::Local<v8::Script> script;
        if (!v8::Script::Compile(context, source, &origin).ToLocal(&script)) {
            reportException(try_catch);
            return wrapValue(v8::Undefined(isolate_));
        }

        v8::Local<v8::Value> result;
        if (!script->Run(context).ToLocal(&result)) {
            reportException(try_catch);
            return wrapValue(v8::Undefined(isolate_));
        }

        return wrapValue(result);
    }

    Value evalModule(std::string_view code, const char* filename,
                    ModuleLoader loader) override {
        finalizeCollected();

        v8::Isolate::Scope isolate_scope(isolate_);
        v8::HandleScope handle_scope(isolate_);
        v8::Local<v8::Context> context = context_.Get(isolate_);
        v8::Context::Scope context_scope(context);
        HandlerJobs handler_jobs(*this);

        // Store module loader for resolve callback
        currentModuleLoader_ = std::move(loader);

        v8::Local<v8::String> source = v8::String::NewFromUtf8(isolate_,
            code.data(), v8::NewStringType::kNormal, static_cast<int>(code.size())).ToLocalChecked();

        v8::ScriptOrigin origin(
            v8::String::NewFromUtf8(isolate_, filename).ToLocalChecked(),
            0, 0, false, -1, v8::Local<v8::Value>(), false, false, true);

        v8::TryCatch try_catch(isolate_);

        v8::ScriptCompiler::Source script_source(source, origin);
        v8::Local<v8::Module> module;
        if (!v8::ScriptCompiler::CompileModule(isolate_, &script_source).ToLocal(&module)) {
            reportException(try_catch);
            currentModuleLoader_ = nullptr;
            return wrapValue(v8::Undefined(isolate_));
        }

        // Register module for resolve callback
        moduleIdToPath_[module->GetIdentityHash()] = filename;

        if (!module->InstantiateModule(context, moduleResolveCallback).FromMaybe(false)) {
            reportException(try_catch);
            currentModuleLoader_ = nullptr;
            return wrapValue(v8::Undefined(isolate_));
        }

        // Unhandled rejections are not reported while the module is being
        // evaluated: its own failure, which is one, is to be the exception
        v8::Local<v8::Value> result;
        ++moduleEvaluations_;
        const bool evaluated = module->Evaluate(context).ToLocal(&result);
        --moduleEvaluations_;

        if (!evaluated) {
            reportException(try_catch);
            currentModuleLoader_ = nullptr;
            reportUnhandledRejections();
            return wrapValue(v8::Undefined(isolate_));
        }

        currentModuleLoader_ = nullptr;

        // A module evaluates to a promise. An error thrown while the module,
        // or one it imports, is running does not come back from Evaluate() as
        // an exception: it rejects that promise. Record it, as eval() does.
        if (result->IsPromise()) {
            v8::Local<v8::Promise> promise = result.As<v8::Promise>();
            if (promise->State() == v8::Promise::kRejected) {
                v8::Local<v8::Value> reason = promise->Result();
                forgetRejection(promise);
                reportException(reason, v8::Exception::CreateMessage(isolate_, reason));
                reportUnhandledRejections();
                return wrapValue(v8::Undefined(isolate_));
            }
        }

        reportUnhandledRejections();
        return wrapValue(result);
    }

    // ========================================================================
    // Error Handling
    // ========================================================================

    bool hasException() const override {
        return exception_.handle() != nullptr;
    }

    Value getException() override {
        if (!hasException()) {
            return undefined();
        }
        Value exc = std::move(exception_);
        clearException();
        return exc;
    }

    void clearException() override {
        exception_ = Value();
        exceptionMessage_.clear();
    }

    std::string getExceptionMessage() override {
        std::string msg = std::move(exceptionMessage_);
        clearException();
        return msg;
    }

    void setUnhandledRejectionHandler(UnhandledRejectionHandler handler) override {
        unhandledRejectionHandler_ = std::move(handler);
    }

    Value throwError(const char* message) override {
        return throwNew(v8::Exception::Error, message);
    }

    Value throwTypeError(const char* message) override {
        return throwNew(v8::Exception::TypeError, message);
    }

    // ========================================================================
    // Internal Helpers
    // ========================================================================

    v8::Isolate* isolate() const { return isolate_; }

    v8::Local<v8::Context> getContext() const {
        return context_.Get(isolate_);
    }

    v8::Local<v8::Private> getPrivateKey() const {
        return privateKey_.Get(isolate_);
    }

    v8::Local<v8::Private> getClassIdKey() const {
        return classIdKey_.Get(isolate_);
    }

    ClassInfo* getClassInfo(ClassID classId) {
        auto it = classInfos_.find(classId);
        return it != classInfos_.end() ? &it->second : nullptr;
    }

    /// Wrap a V8 local value into a Value, which owns the persistent handle
    Value wrapValue(v8::Local<v8::Value> local) {
        return Value::fromHandle(this, new v8::Persistent<v8::Value>(isolate_, local));
    }

    /// Set the pending exception, and the text that describes it
    void setException(v8::Local<v8::Value> thrown, std::string message) {
        exception_ = wrapValue(thrown);
        exceptionMessage_ = std::move(message);
    }

    /// Make what a TryCatch caught the exception (for use by Value methods)
    void recordException(v8::TryCatch& try_catch) {
        if (try_catch.HasCaught()) reportException(try_catch);
    }

    /// Runs the promise jobs that a rejection handler made during an evaluation
    /// or a call, at the end of it. V8 runs jobs when the outermost script ends,
    /// and calls the handler after those, too late for V8 to run more. As that
    /// is only for the outermost, no script is in progress when this does.
    class HandlerJobs {
    public:
        explicit HandlerJobs(V8Context& context) : context_(context) { context_.handlerCalled_ = false; }
        ~HandlerJobs() {
            // Those jobs can be rejected, and then the handler is called again.
            // One that always causes that must not keep this going for ever:
            // the rest is left for the next script.
            for (int round = 0; round < 10 && context_.handlerCalled_; round++) {
                context_.handlerCalled_ = false;
                context_.isolate_->PerformMicrotaskCheckpoint();
            }
            context_.handlerCalled_ = false;
        }
        HandlerJobs(const HandlerJobs&) = delete;
        HandlerJobs& operator=(const HandlerJobs&) = delete;

    private:
        V8Context& context_;
    };

    /// Run the finalizers of the objects that V8 has collected.
    ///
    /// They cannot run while V8 is collecting, and V8 would run them later from
    /// its platform's message loop, which nothing here pumps. So this is called
    /// where the host comes into the context.
    void finalizeCollected() {
        // A finalizer can use the context, and come back here. The rest are
        // left to the loop that called it, or they would nest without limit.
        if (finalizing_) return;
        struct Scope {
            explicit Scope(bool& flag) : flag_(flag) { flag_ = true; }
            ~Scope() { flag_ = false; }
            bool& flag_;
        } scope(finalizing_);

        while (!collectedRecords_.empty()) {
            auto* record = collectedRecords_.back();
            collectedRecords_.pop_back();
            finalizerRecords_.erase(record);
            finalizeRecord(record);
            delete record;
        }
    }

    /// Register private native data, to be finalized when the object is
    /// collected or the context is destroyed
    void registerFinalizer(const Value& obj, void* data) {
        v8::Isolate::Scope isolate_scope(isolate_);
        v8::HandleScope handle_scope(isolate_);
        v8::Local<v8::Context> context = context_.Get(isolate_);
        v8::Context::Scope context_scope(context);

        auto* objPersistent = static_cast<v8::Persistent<v8::Value>*>(obj.handle());
        v8::Local<v8::Value> local = objPersistent->Get(isolate_);

        if (!local->IsObject()) return;
        v8::Local<v8::Object> objLocal = local.As<v8::Object>();

        // An object is finalized once, with the data it has then, however many
        // times its data was set
        v8::Local<v8::Private> recordKey = recordKey_.Get(isolate_);
        v8::Local<v8::Value> recordVal;
        if (objLocal->GetPrivate(context, recordKey).ToLocal(&recordVal) && recordVal->IsExternal()) {
            static_cast<FinalizerRecord*>(externalValue(recordVal.As<v8::External>()))->data = data;
            return;
        }

        // Get class ID from object
        v8::Local<v8::Private> classIdKey = classIdKey_.Get(isolate_);
        v8::Local<v8::Value> classIdVal;
        if (!objLocal->GetPrivate(context, classIdKey).ToLocal(&classIdVal)) return;
        if (!classIdVal->IsInt32()) return;

        ClassID classId = static_cast<ClassID>(classIdVal.As<v8::Int32>()->Value());
        ClassInfo* info = getClassInfo(classId);
        if (!info || !info->finalizer) return;

        auto* record = new FinalizerRecord();
        record->owner = this;
        record->object.Reset(isolate_, objLocal);
        record->callback = info->finalizer;
        record->data = data;
        record->object.SetWeak(record, objectCollected, v8::WeakCallbackType::kParameter);
        finalizerRecords_.insert(record);
        (void)objLocal->SetPrivate(context, recordKey, makeExternal(isolate_, record));
    }

private:
    /// Make a new error the exception
    template <typename MakeError>
    Value throwNew(MakeError makeError, const char* message) {
        v8::Isolate::Scope isolate_scope(isolate_);
        v8::HandleScope handle_scope(isolate_);
        v8::Local<v8::Context> context = context_.Get(isolate_);
        v8::Context::Scope context_scope(context);

        v8::Local<v8::Value> error = makeError(
            v8::String::NewFromUtf8(isolate_, message).ToLocalChecked(), {});
        setException(error, message);
        return wrapValue(error);
    }

    static void externalBufferDeleter(void* data, size_t length, void* deleterData) {
        std::unique_ptr<ExternalBufferInfo> info(static_cast<ExternalBufferInfo*>(deleterData));
        if (info && info->callback) {
            info->callback(data, length);
        }
    }

    std::unique_ptr<v8::BackingStore> makeExternalBackingStore(
        void* data, size_t size, FreeCallback onFree) {
#if defined(JSENGINE_V8_SANDBOXED_ARRAYBUFFERS)
        // Older sandboxed monolith builds cannot expose arbitrary host memory.
        // Keep those builds working, but mark the behavior through CMake so CI
        // can require true zero-copy only for compatible V8 artifacts.
        std::unique_ptr<v8::BackingStore> backingStore =
            v8::ArrayBuffer::NewBackingStore(isolate_, size);

        if (data && size > 0) {
            memcpy(backingStore->Data(), data, size);
        }

        if (onFree) {
            onFree(data, size);
        }

        return backingStore;
#else
        v8::BackingStore::DeleterCallback deleter = v8::BackingStore::EmptyDeleter;
        void* deleterData = nullptr;

        if (onFree) {
            deleterData = new ExternalBufferInfo{std::move(onFree)};
            deleter = &externalBufferDeleter;
        }

        return v8::ArrayBuffer::NewBackingStore(data, size, deleter, deleterData);
#endif
    }

    void clearRecordPrivateData(FinalizerRecord* record, v8::Local<v8::Context> context) {
        if (!record || record->object.IsEmpty()) {
            return;
        }

        v8::Local<v8::Object> obj = record->object.Get(isolate_);
        v8::Local<v8::Private> key = privateKey_.Get(isolate_);
        (void)obj->SetPrivate(context, key, v8::Undefined(isolate_));
        (void)obj->SetPrivate(context, recordKey_.Get(isolate_), v8::Undefined(isolate_));
    }

    /// Called by V8 while it is collecting, when nearly nothing is allowed. It
    /// has to reset the handle.
    static void objectCollected(const v8::WeakCallbackInfo<FinalizerRecord>& info) {
        FinalizerRecord* record = info.GetParameter();
        record->object.Reset();
        record->owner->collectedRecords_.push_back(record);
    }

    static void finalizeRecord(FinalizerRecord* record) {
        if (!record || record->finalized) {
            return;
        }
        record->finalized = true;
        if (record->callback && record->data) {
            record->callback(record->data);
        }
    }

    void setupConsole() {
        v8::Local<v8::Context> context = context_.Get(isolate_);

        v8::Local<v8::Object> console = v8::Object::New(isolate_);

        auto makeLogFn = [this, context](const char* prefix) {
            return v8::FunctionTemplate::New(isolate_, [](const v8::FunctionCallbackInfo<v8::Value>& info) {
                v8::Isolate* isolate = info.GetIsolate();
                v8::HandleScope handle_scope(isolate);

                v8::Local<v8::String> prefixStr = info.Data().As<v8::String>();
                v8::String::Utf8Value prefixUtf8(isolate, prefixStr);

                std::cout << "[" << *prefixUtf8 << "] ";
                for (int i = 0; i < info.Length(); i++) {
                    v8::String::Utf8Value str(isolate, info[i]);
                    std::cout << (*str ? *str : "");
                    if (i < info.Length() - 1) std::cout << " ";
                }
                std::cout << std::endl;
            }, v8::String::NewFromUtf8(isolate_, prefix).ToLocalChecked())->GetFunction(context).ToLocalChecked();
        };

        console->Set(context, v8::String::NewFromUtf8(isolate_, "log").ToLocalChecked(), makeLogFn("log")).Check();
        console->Set(context, v8::String::NewFromUtf8(isolate_, "warn").ToLocalChecked(), makeLogFn("warn")).Check();
        console->Set(context, v8::String::NewFromUtf8(isolate_, "error").ToLocalChecked(), makeLogFn("error")).Check();
        console->Set(context, v8::String::NewFromUtf8(isolate_, "info").ToLocalChecked(), makeLogFn("info")).Check();
        console->Set(context, v8::String::NewFromUtf8(isolate_, "debug").ToLocalChecked(), makeLogFn("debug")).Check();

        context->Global()->Set(context, v8::String::NewFromUtf8(isolate_, "console").ToLocalChecked(), console).Check();
    }

    void reportException(v8::TryCatch& try_catch) {
        v8::HandleScope handle_scope(isolate_);
        reportException(try_catch.Exception(), try_catch.Message());
    }

    /// Record a thrown value, with where it was thrown if `message` says
    void reportException(v8::Local<v8::Value> thrown, v8::Local<v8::Message> message) {
        setException(thrown, describeThrown(thrown, message));
    }

    /// A thrown value as text, with where it was thrown if `message` says
    std::string describeThrown(v8::Local<v8::Value> thrown, v8::Local<v8::Message> message) {
        v8::HandleScope handle_scope(isolate_);
        v8::String::Utf8Value exception(isolate_, thrown);
        const char* exception_string = *exception ? *exception : "<string conversion failed>";

        // A value that is not an Error, taken from a rejected promise, has a
        // message with no script to name
        if (message.IsEmpty() || !message->GetScriptOrigin().ResourceName()->IsString()) {
            return exception_string;
        } else {
            v8::String::Utf8Value filename(isolate_, message->GetScriptOrigin().ResourceName());
            v8::Local<v8::Context> context = isolate_->GetCurrentContext();
            int linenum = message->GetLineNumber(context).FromMaybe(-1);

            std::string fullMessage;
            fullMessage += *filename ? *filename : "<unknown>";
            fullMessage += ":";
            fullMessage += std::to_string(linenum);
            fullMessage += ": ";
            fullMessage += exception_string;

            // Try to get stack trace
            v8::Local<v8::Value> stack_trace;
            if (v8::TryCatch::StackTrace(context, thrown).ToLocal(&stack_trace) && stack_trace->IsString()) {
                v8::String::Utf8Value stack(isolate_, stack_trace);
                if (*stack) {
                    fullMessage += "\n";
                    fullMessage += *stack;
                }
            }

            return fullMessage;
        }
    }

    /// The V8Context that a V8 context belongs to. An engine can have
    /// several, and V8's callbacks only say which V8 context they are for.
    static V8Context* owner(v8::Isolate* isolate, v8::Local<v8::Context> context) {
        auto* engine = static_cast<V8Engine*>(isolate->GetData(0));
        if (!engine || context.IsEmpty()) return nullptr;

        for (V8Context* candidate : engine->contexts()) {
            if (candidate->context_ == context) return candidate;
        }
        return nullptr;
    }

    // ------------------------------------------------------------------------
    // Unhandled promise rejections
    // ------------------------------------------------------------------------

    /// A promise that was rejected with nothing to handle the rejection
    struct PendingRejection {
        v8::Global<v8::Promise> promise;
        v8::Global<v8::Value> reason;
        /// The microtasks that could have added a handler have run
        bool settled = false;
    };

    static void promiseRejectCallback(v8::PromiseRejectMessage message) {
        v8::Isolate* isolate = v8::Isolate::GetCurrent();
        v8::HandleScope handle_scope(isolate);
        v8::Local<v8::Promise> promise = message.GetPromise();

        // The rejection belongs to the context the promise was made in
        v8::Local<v8::Context> context;
        if (!promise->GetCreationContext(isolate).ToLocal(&context)) return;
        V8Context* self = owner(isolate, context);
        if (!self) return;

        switch (message.GetEvent()) {
            case v8::kPromiseRejectWithNoHandler:
                if (self->unhandledRejectionHandler_) {
                    PendingRejection rejection;
                    rejection.promise.Reset(isolate, promise);
                    rejection.reason.Reset(isolate, message.GetValue());
                    self->pendingRejections_.push_back(std::move(rejection));
                }
                break;
            case v8::kPromiseHandlerAddedAfterReject:
                self->forgetRejection(promise);
                break;
            default:
                break;
        }
    }

    static void microtasksCompletedCallback(v8::Isolate*, void* data) {
        auto* self = static_cast<V8Context*>(data);
        for (auto& rejection : self->pendingRejections_) {
            rejection.settled = true;
        }
        self->reportUnhandledRejections();
    }

    void forgetRejection(v8::Local<v8::Promise> promise) {
        std::erase_if(pendingRejections_, [&](const PendingRejection& rejection) {
            return rejection.promise == promise;
        });
    }

    /// Report the rejections that are still unhandled after the microtasks
    /// that followed them
    void reportUnhandledRejections() {
        if (moduleEvaluations_ > 0 || pendingRejections_.empty()) return;

        // Describing a reason can run script, and the handler can evaluate
        // code or set another handler: take what is to be reported first
        std::vector<PendingRejection> rejections;
        for (auto it = pendingRejections_.begin(); it != pendingRejections_.end();) {
            if (it->settled) {
                rejections.push_back(std::move(*it));
                it = pendingRejections_.erase(it);
            } else {
                ++it;
            }
        }
        if (rejections.empty()) return;
        auto handler = unhandledRejectionHandler_;

        std::vector<std::string> messages;
        {
            v8::Isolate::Scope isolate_scope(isolate_);
            v8::HandleScope handle_scope(isolate_);
            v8::Local<v8::Context> context = context_.Get(isolate_);
            v8::Context::Scope context_scope(context);
            v8::TryCatch try_catch(isolate_);

            messages.reserve(rejections.size());
            for (auto& rejection : rejections) {
                v8::Local<v8::Value> reason = rejection.reason.Get(isolate_);
                messages.push_back(
                    describeThrown(reason, v8::Exception::CreateMessage(isolate_, reason)));
            }
            rejections.clear();
        }

        if (!handler) return;
        for (const auto& message : messages) {
            handler(message);
        }
        handlerCalled_ = true;
    }

    static void nativeCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
        v8::Isolate* isolate = info.GetIsolate();
        v8::HandleScope handle_scope(isolate);
        v8::Local<v8::Context> context = isolate->GetCurrentContext();
        v8::Context::Scope context_scope(context);

        V8Context* ctxPtr = owner(isolate, context);
        if (!ctxPtr) return;

        // Get native function from external data
        v8::Local<v8::External> external = info.Data().As<v8::External>();
        NativeFunction* fn = static_cast<NativeFunction*>(externalValue(external));

        // Convert arguments to Values
        std::vector<Value> args;
        args.reserve(info.Length());
        for (int i = 0; i < info.Length(); i++) {
            args.push_back(ctxPtr->wrapValue(info[i]));
        }

        // Convert this value
        Value thisArg = ctxPtr->wrapValue(info.This());

        // An exception that is still pending when the function returns is thrown
        // into the script. One from before the script ran is not the function's.
        Value outerException = std::move(ctxPtr->exception_);
        std::string outerMessage = std::move(ctxPtr->exceptionMessage_);
        ctxPtr->clearException();

        // No C++ exception can go through the engine, so one becomes an error
        Value result;
        try {
            result = (*fn)(*ctxPtr, thisArg, args);
        } catch (const std::exception& e) {
            ctxPtr->throwError(e.what());
        } catch (...) {
            ctxPtr->throwError("Unknown C++ exception");
        }

        Value thrown = std::move(ctxPtr->exception_);
        ctxPtr->exception_ = std::move(outerException);
        ctxPtr->exceptionMessage_ = std::move(outerMessage);
        if (thrown.handle()) {
            isolate->ThrowException(
                static_cast<v8::Persistent<v8::Value>*>(thrown.handle())->Get(isolate));
            return;
        }

        // Set return value
        if (result.handle()) {
            auto* persistent = static_cast<v8::Persistent<v8::Value>*>(result.handle());
            info.GetReturnValue().Set(persistent->Get(isolate));
        }
    }

    static v8::MaybeLocal<v8::Module> moduleResolveCallback(
        v8::Local<v8::Context> context,
        v8::Local<v8::String> specifier,
        v8::Local<v8::FixedArray> import_attributes,
        v8::Local<v8::Module> referrer) {

        (void)import_attributes;
        (void)referrer;
        v8::Isolate* isolate = v8::Isolate::GetCurrent();
        V8Context* ctxPtr = owner(isolate, context);
        if (!ctxPtr || !ctxPtr->currentModuleLoader_) {
            isolate->ThrowException(v8::Exception::Error(
                v8::String::NewFromUtf8(isolate, "Module loader not available").ToLocalChecked()));
            return v8::MaybeLocal<v8::Module>();
        }

        v8::String::Utf8Value specUtf8(isolate, specifier);
        std::string spec = *specUtf8 ? *specUtf8 : "";

        // Check cache
        auto it = ctxPtr->moduleCache_.find(spec);
        if (it != ctxPtr->moduleCache_.end()) {
            return it->second.Get(isolate);
        }

        // Load module source
        auto source = ctxPtr->currentModuleLoader_(spec);
        if (!source) {
            std::string error = "Module not found: " + spec;
            isolate->ThrowException(v8::Exception::Error(
                v8::String::NewFromUtf8(isolate, error.c_str()).ToLocalChecked()));
            return v8::MaybeLocal<v8::Module>();
        }

        // Compile module
        v8::ScriptOrigin origin(
            v8::String::NewFromUtf8(isolate, spec.c_str()).ToLocalChecked(),
            0, 0, false, -1, v8::Local<v8::Value>(), false, false, true);

        v8::ScriptCompiler::Source scriptSource(
            v8::String::NewFromUtf8(isolate, source->c_str()).ToLocalChecked(),
            origin);

        v8::Local<v8::Module> module;
        if (!v8::ScriptCompiler::CompileModule(isolate, &scriptSource).ToLocal(&module)) {
            return v8::MaybeLocal<v8::Module>();
        }

        ctxPtr->moduleCache_[spec].Reset(isolate, module);
        ctxPtr->moduleIdToPath_[module->GetIdentityHash()] = spec;

        return module;
    }

    V8Engine* engine_;
    v8::Isolate* isolate_;
    v8::Global<v8::Context> context_;
    v8::Global<v8::Private> privateKey_;
    v8::Global<v8::Private> classIdKey_;
    v8::Global<v8::Private> recordKey_;

    std::vector<NativeFunction*> allocatedFunctions_;
    std::unordered_set<FinalizerRecord*> finalizerRecords_;
    std::vector<FinalizerRecord*> collectedRecords_;  // Those to be finalized
    bool finalizing_ = false;  // finalizeCollected() is running
    std::unordered_map<ClassID, ClassInfo> classInfos_;
    ClassID nextClassId_ = 1;

    Value exception_;  // The pending exception, if it has a handle
    std::string exceptionMessage_;
    UnhandledRejectionHandler unhandledRejectionHandler_;
    std::vector<PendingRejection> pendingRejections_;
    int moduleEvaluations_ = 0;
    bool handlerCalled_ = false;  // See HandlerJobs
    ModuleLoader currentModuleLoader_;
    std::unordered_map<std::string, v8::Global<v8::Module>> moduleCache_;
    std::unordered_map<int, std::string> moduleIdToPath_;
};

// Engine factory
std::unique_ptr<Context> V8Engine::createContext() {
    return std::make_unique<V8Context>(this);
}

std::unique_ptr<Engine> createV8Engine() {
    return std::make_unique<V8Engine>();
}

// Helper implementation
static V8Context* getV8Context(Context* ctx) {
    if (!ctx) return nullptr;
    return static_cast<V8Context*>(ctx);
}

// ============================================================================
// Value Implementation for V8
// ============================================================================

/// Release a Value's handle. A Persistent does not reset itself when it is
/// destroyed, so it has to be told to let go of what it refers to.
static void releaseHandle(void* handle) {
    if (!handle) return;
    auto* persistent = static_cast<v8::Persistent<v8::Value>*>(handle);
    persistent->Reset();
    delete persistent;
}

Value::~Value() {
    releaseHandle(handle_);
}

Value::Value(const Value& other)
    : ctx_(other.ctx_), handle_(nullptr) {
    if (other.handle_ && other.ctx_) {
        auto* v8ctx = getV8Context(ctx_);
        if (v8ctx) {
            v8::Isolate* isolate = v8ctx->isolate();
            v8::Isolate::Scope isolate_scope(isolate);
            v8::HandleScope handle_scope(isolate);

            auto* otherPersistent = static_cast<v8::Persistent<v8::Value>*>(other.handle_);
            v8::Local<v8::Value> local = otherPersistent->Get(isolate);
            auto* newPersistent = new v8::Persistent<v8::Value>(isolate, local);
            handle_ = newPersistent;
        }
    }
}

Value& Value::operator=(const Value& other) {
    if (this != &other) {
        releaseHandle(handle_);

        ctx_ = other.ctx_;
        handle_ = nullptr;

        if (other.handle_ && other.ctx_) {
            auto* v8ctx = getV8Context(ctx_);
            if (v8ctx) {
                v8::Isolate* isolate = v8ctx->isolate();
                v8::Isolate::Scope isolate_scope(isolate);
                v8::HandleScope handle_scope(isolate);

                auto* otherPersistent = static_cast<v8::Persistent<v8::Value>*>(other.handle_);
                v8::Local<v8::Value> local = otherPersistent->Get(isolate);
                auto* newPersistent = new v8::Persistent<v8::Value>(isolate, local);
                handle_ = newPersistent;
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
        releaseHandle(handle_);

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
    auto* v8ctx = getV8Context(ctx_);
    if (!v8ctx) return true;

    v8::Isolate* isolate = v8ctx->isolate();
    v8::Isolate::Scope isolate_scope(isolate);
    v8::HandleScope handle_scope(isolate);

    auto* persistent = static_cast<v8::Persistent<v8::Value>*>(handle_);
    return persistent->Get(isolate)->IsUndefined();
}

bool Value::isNull() const {
    if (!handle_) return false;
    auto* v8ctx = getV8Context(ctx_);
    if (!v8ctx) return false;

    v8::Isolate* isolate = v8ctx->isolate();
    v8::Isolate::Scope isolate_scope(isolate);
    v8::HandleScope handle_scope(isolate);

    auto* persistent = static_cast<v8::Persistent<v8::Value>*>(handle_);
    return persistent->Get(isolate)->IsNull();
}

bool Value::isBoolean() const {
    if (!handle_) return false;
    auto* v8ctx = getV8Context(ctx_);
    if (!v8ctx) return false;

    v8::Isolate* isolate = v8ctx->isolate();
    v8::Isolate::Scope isolate_scope(isolate);
    v8::HandleScope handle_scope(isolate);

    auto* persistent = static_cast<v8::Persistent<v8::Value>*>(handle_);
    return persistent->Get(isolate)->IsBoolean();
}

bool Value::isNumber() const {
    if (!handle_) return false;
    auto* v8ctx = getV8Context(ctx_);
    if (!v8ctx) return false;

    v8::Isolate* isolate = v8ctx->isolate();
    v8::Isolate::Scope isolate_scope(isolate);
    v8::HandleScope handle_scope(isolate);

    auto* persistent = static_cast<v8::Persistent<v8::Value>*>(handle_);
    return persistent->Get(isolate)->IsNumber();
}

bool Value::isString() const {
    if (!handle_) return false;
    auto* v8ctx = getV8Context(ctx_);
    if (!v8ctx) return false;

    v8::Isolate* isolate = v8ctx->isolate();
    v8::Isolate::Scope isolate_scope(isolate);
    v8::HandleScope handle_scope(isolate);

    auto* persistent = static_cast<v8::Persistent<v8::Value>*>(handle_);
    return persistent->Get(isolate)->IsString();
}

bool Value::isObject() const {
    if (!handle_) return false;
    auto* v8ctx = getV8Context(ctx_);
    if (!v8ctx) return false;

    v8::Isolate* isolate = v8ctx->isolate();
    v8::Isolate::Scope isolate_scope(isolate);
    v8::HandleScope handle_scope(isolate);

    auto* persistent = static_cast<v8::Persistent<v8::Value>*>(handle_);
    return persistent->Get(isolate)->IsObject();
}

bool Value::isArray() const {
    if (!handle_) return false;
    auto* v8ctx = getV8Context(ctx_);
    if (!v8ctx) return false;

    v8::Isolate* isolate = v8ctx->isolate();
    v8::Isolate::Scope isolate_scope(isolate);
    v8::HandleScope handle_scope(isolate);

    auto* persistent = static_cast<v8::Persistent<v8::Value>*>(handle_);
    return persistent->Get(isolate)->IsArray();
}

bool Value::isFunction() const {
    if (!handle_) return false;
    auto* v8ctx = getV8Context(ctx_);
    if (!v8ctx) return false;

    v8::Isolate* isolate = v8ctx->isolate();
    v8::Isolate::Scope isolate_scope(isolate);
    v8::HandleScope handle_scope(isolate);

    auto* persistent = static_cast<v8::Persistent<v8::Value>*>(handle_);
    return persistent->Get(isolate)->IsFunction();
}

bool Value::isArrayBuffer() const {
    if (!handle_) return false;
    auto* v8ctx = getV8Context(ctx_);
    if (!v8ctx) return false;

    v8::Isolate* isolate = v8ctx->isolate();
    v8::Isolate::Scope isolate_scope(isolate);
    v8::HandleScope handle_scope(isolate);

    auto* persistent = static_cast<v8::Persistent<v8::Value>*>(handle_);
    v8::Local<v8::Value> val = persistent->Get(isolate);
    return val->IsArrayBuffer() || val->IsTypedArray();
}

// Value Conversion

bool Value::toBoolean() const {
    if (!handle_ || !ctx_) return false;
    auto* v8ctx = getV8Context(ctx_);
    if (!v8ctx) return false;

    v8::Isolate* isolate = v8ctx->isolate();
    v8::Isolate::Scope isolate_scope(isolate);
    v8::HandleScope handle_scope(isolate);

    auto* persistent = static_cast<v8::Persistent<v8::Value>*>(handle_);
    return persistent->Get(isolate)->BooleanValue(isolate);
}

double Value::toNumber() const {
    if (!handle_ || !ctx_) return 0.0;
    auto* v8ctx = getV8Context(ctx_);
    if (!v8ctx) return 0.0;

    v8::Isolate* isolate = v8ctx->isolate();
    v8::Isolate::Scope isolate_scope(isolate);
    v8::HandleScope handle_scope(isolate);
    v8::Local<v8::Context> context = v8ctx->getContext();

    auto* persistent = static_cast<v8::Persistent<v8::Value>*>(handle_);
    v8::Context::Scope context_scope(context);
    v8::TryCatch try_catch(isolate);
    auto result = persistent->Get(isolate)->NumberValue(context);
    v8ctx->recordException(try_catch);
    return result.FromMaybe(0);
}

int32_t Value::toInt32() const {
    if (!handle_ || !ctx_) return 0;
    auto* v8ctx = getV8Context(ctx_);
    if (!v8ctx) return 0;

    v8::Isolate* isolate = v8ctx->isolate();
    v8::Isolate::Scope isolate_scope(isolate);
    v8::HandleScope handle_scope(isolate);
    v8::Local<v8::Context> context = v8ctx->getContext();

    auto* persistent = static_cast<v8::Persistent<v8::Value>*>(handle_);
    v8::Context::Scope context_scope(context);
    v8::TryCatch try_catch(isolate);
    auto result = persistent->Get(isolate)->Int32Value(context);
    v8ctx->recordException(try_catch);
    return result.FromMaybe(0);
}

uint32_t Value::toUint32() const {
    if (!handle_ || !ctx_) return 0;
    auto* v8ctx = getV8Context(ctx_);
    if (!v8ctx) return 0;

    v8::Isolate* isolate = v8ctx->isolate();
    v8::Isolate::Scope isolate_scope(isolate);
    v8::HandleScope handle_scope(isolate);
    v8::Local<v8::Context> context = v8ctx->getContext();

    auto* persistent = static_cast<v8::Persistent<v8::Value>*>(handle_);
    v8::Context::Scope context_scope(context);
    v8::TryCatch try_catch(isolate);
    auto result = persistent->Get(isolate)->Uint32Value(context);
    v8ctx->recordException(try_catch);
    return result.FromMaybe(0);
}

std::string Value::toString() const {
    if (!handle_ || !ctx_) return "";
    auto* v8ctx = getV8Context(ctx_);
    if (!v8ctx) return "";

    v8::Isolate* isolate = v8ctx->isolate();
    v8::Isolate::Scope isolate_scope(isolate);
    v8::HandleScope handle_scope(isolate);
    v8::Local<v8::Context> context = v8ctx->getContext();

    auto* persistent = static_cast<v8::Persistent<v8::Value>*>(handle_);
    v8::Context::Scope context_scope(context);
    v8::TryCatch try_catch(isolate);
    v8::Local<v8::String> str;
    if (!persistent->Get(isolate)->ToString(context).ToLocal(&str)) {
        v8ctx->recordException(try_catch);
        return "";
    }
    v8::String::Utf8Value utf8(isolate, str);
    return *utf8 ? *utf8 : "";
}

// Object Properties

Value Value::getProperty(const char* name) const {
    if (!handle_ || !ctx_) return Value();
    auto* v8ctx = getV8Context(ctx_);
    if (!v8ctx) return Value();

    v8::Isolate* isolate = v8ctx->isolate();
    v8::Isolate::Scope isolate_scope(isolate);
    v8::HandleScope handle_scope(isolate);
    v8::Local<v8::Context> context = v8ctx->getContext();
    v8::Context::Scope context_scope(context);

    auto* persistent = static_cast<v8::Persistent<v8::Value>*>(handle_);
    v8::Local<v8::Value> val = persistent->Get(isolate);

    if (!val->IsObject()) return Value();
    v8::Local<v8::Object> obj = val.As<v8::Object>();

    // A getter can throw, and then there is no result
    v8::TryCatch try_catch(isolate);
    v8::Local<v8::Value> result;
    if (!obj->Get(context, v8::String::NewFromUtf8(isolate, name).ToLocalChecked()).ToLocal(&result)) {
        v8ctx->recordException(try_catch);
        result = v8::Undefined(isolate);
    }

    return v8ctx->wrapValue(result);
}

void Value::setProperty(const char* name, Value v) {
    if (!handle_ || !ctx_) return;
    auto* v8ctx = getV8Context(ctx_);
    if (!v8ctx) return;

    v8::Isolate* isolate = v8ctx->isolate();
    v8::Isolate::Scope isolate_scope(isolate);
    v8::HandleScope handle_scope(isolate);
    v8::Local<v8::Context> context = v8ctx->getContext();
    v8::Context::Scope context_scope(context);

    auto* objPersistent = static_cast<v8::Persistent<v8::Value>*>(handle_);
    auto* valPersistent = static_cast<v8::Persistent<v8::Value>*>(v.handle_);

    v8::Local<v8::Value> objVal = objPersistent->Get(isolate);
    v8::Local<v8::Value> value = v8::Undefined(isolate);
    if (valPersistent) value = valPersistent->Get(isolate);
    if (!objVal->IsObject()) return;

    v8::Local<v8::Object> obj = objVal.As<v8::Object>();
    // A setter can throw
    v8::TryCatch try_catch(isolate);
    if (obj->Set(context,
            v8::String::NewFromUtf8(isolate, name).ToLocalChecked(),
            value).IsNothing()) {
        v8ctx->recordException(try_catch);
    }
}

bool Value::hasProperty(const char* name) const {
    if (!handle_ || !ctx_) return false;
    auto* v8ctx = getV8Context(ctx_);
    if (!v8ctx) return false;

    v8::Isolate* isolate = v8ctx->isolate();
    v8::Isolate::Scope isolate_scope(isolate);
    v8::HandleScope handle_scope(isolate);
    v8::Local<v8::Context> context = v8ctx->getContext();
    v8::Context::Scope context_scope(context);

    auto* persistent = static_cast<v8::Persistent<v8::Value>*>(handle_);
    v8::Local<v8::Value> val = persistent->Get(isolate);

    if (!val->IsObject()) return false;
    v8::Local<v8::Object> obj = val.As<v8::Object>();

    v8::TryCatch try_catch(isolate);
    v8::Maybe<bool> result = obj->Has(context, v8::String::NewFromUtf8(isolate, name).ToLocalChecked());
    v8ctx->recordException(try_catch);
    return result.FromMaybe(false);
}

Value Value::getProperty(uint32_t index) const {
    if (!handle_ || !ctx_) return Value();
    auto* v8ctx = getV8Context(ctx_);
    if (!v8ctx) return Value();

    v8::Isolate* isolate = v8ctx->isolate();
    v8::Isolate::Scope isolate_scope(isolate);
    v8::HandleScope handle_scope(isolate);
    v8::Local<v8::Context> context = v8ctx->getContext();
    v8::Context::Scope context_scope(context);

    auto* persistent = static_cast<v8::Persistent<v8::Value>*>(handle_);
    v8::Local<v8::Value> val = persistent->Get(isolate);

    if (!val->IsObject()) return Value();
    v8::Local<v8::Object> obj = val.As<v8::Object>();

    v8::TryCatch try_catch(isolate);
    v8::Local<v8::Value> result;
    if (!obj->Get(context, index).ToLocal(&result)) {
        v8ctx->recordException(try_catch);
        result = v8::Undefined(isolate);
    }

    return v8ctx->wrapValue(result);
}

void Value::setProperty(uint32_t index, Value v) {
    if (!handle_ || !ctx_) return;
    auto* v8ctx = getV8Context(ctx_);
    if (!v8ctx) return;

    v8::Isolate* isolate = v8ctx->isolate();
    v8::Isolate::Scope isolate_scope(isolate);
    v8::HandleScope handle_scope(isolate);
    v8::Local<v8::Context> context = v8ctx->getContext();
    v8::Context::Scope context_scope(context);

    auto* objPersistent = static_cast<v8::Persistent<v8::Value>*>(handle_);
    auto* valPersistent = static_cast<v8::Persistent<v8::Value>*>(v.handle_);

    v8::Local<v8::Value> objVal = objPersistent->Get(isolate);
    v8::Local<v8::Value> value = v8::Undefined(isolate);
    if (valPersistent) value = valPersistent->Get(isolate);
    if (!objVal->IsObject()) return;

    v8::Local<v8::Object> obj = objVal.As<v8::Object>();
    v8::TryCatch try_catch(isolate);
    if (obj->Set(context, index, value).IsNothing()) {
        v8ctx->recordException(try_catch);
    }
}

uint32_t Value::length() const {
    Value len = getProperty("length");
    return len.toUint32();
}

// Function Calls

Value Value::call(Value thisVal, std::span<const Value> args) const {
    if (!handle_ || !ctx_) return Value();
    auto* v8ctx = getV8Context(ctx_);
    if (!v8ctx) return Value();
    v8ctx->finalizeCollected();

    v8::Isolate* isolate = v8ctx->isolate();
    v8::Isolate::Scope isolate_scope(isolate);
    v8::HandleScope handle_scope(isolate);
    v8::Local<v8::Context> context = v8ctx->getContext();
    v8::Context::Scope context_scope(context);
    V8Context::HandlerJobs handler_jobs(*v8ctx);

    auto* funcPersistent = static_cast<v8::Persistent<v8::Value>*>(handle_);
    v8::Local<v8::Value> funcVal = funcPersistent->Get(isolate);

    if (!funcVal->IsFunction()) return Value();
    v8::Local<v8::Function> func = funcVal.As<v8::Function>();

    v8::Local<v8::Value> thisLocal;
    if (thisVal.handle_) {
        auto* thisPersistent = static_cast<v8::Persistent<v8::Value>*>(thisVal.handle_);
        thisLocal = thisPersistent->Get(isolate);
    } else {
        thisLocal = v8::Undefined(isolate);
    }

    std::vector<v8::Local<v8::Value>> v8Args;
    v8Args.reserve(args.size());
    for (const auto& arg : args) {
        if (arg.handle_) {
            auto* argPersistent = static_cast<v8::Persistent<v8::Value>*>(arg.handle_);
            v8Args.push_back(argPersistent->Get(isolate));
        } else {
            v8Args.push_back(v8::Undefined(isolate));
        }
    }

    v8::TryCatch try_catch(isolate);
    v8::Local<v8::Value> result;
    if (!func->Call(context, thisLocal, static_cast<int>(v8Args.size()), v8Args.data()).ToLocal(&result)) {
        if (try_catch.HasCaught()) {
            v8::String::Utf8Value error(isolate, try_catch.Exception());
            v8ctx->setException(try_catch.Exception(), *error ? *error : "Unknown error");
        }
        return v8ctx->wrapValue(v8::Undefined(isolate));
    }

    return v8ctx->wrapValue(result);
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
    auto* v8ctx = getV8Context(ctx_);
    if (!v8ctx) return;

    v8::Isolate* isolate = v8ctx->isolate();
    v8::Isolate::Scope isolate_scope(isolate);
    v8::HandleScope handle_scope(isolate);
    v8::Local<v8::Context> context = v8ctx->getContext();
    v8::Context::Scope context_scope(context);

    auto* persistent = static_cast<v8::Persistent<v8::Value>*>(handle_);
    v8::Local<v8::Value> val = persistent->Get(isolate);

    if (!val->IsObject()) return;
    v8::Local<v8::Object> obj = val.As<v8::Object>();

    v8::Local<v8::Private> key = v8ctx->getPrivateKey();
    obj->SetPrivate(context, key, makeExternal(isolate, data));

    // Register private data for finalization
    v8ctx->registerFinalizer(*this, data);
}

void* Value::getPrivateData() const {
    if (!handle_ || !ctx_) return nullptr;
    auto* v8ctx = getV8Context(ctx_);
    if (!v8ctx) return nullptr;

    v8::Isolate* isolate = v8ctx->isolate();
    v8::Isolate::Scope isolate_scope(isolate);
    v8::HandleScope handle_scope(isolate);
    v8::Local<v8::Context> context = v8ctx->getContext();
    v8::Context::Scope context_scope(context);

    auto* persistent = static_cast<v8::Persistent<v8::Value>*>(handle_);
    v8::Local<v8::Value> val = persistent->Get(isolate);

    if (!val->IsObject()) return nullptr;
    v8::Local<v8::Object> obj = val.As<v8::Object>();

    v8::Local<v8::Private> key = v8ctx->getPrivateKey();
    v8::Local<v8::Value> result;
    if (!obj->GetPrivate(context, key).ToLocal(&result) || !result->IsExternal()) {
        return nullptr;
    }
    return externalValue(result.As<v8::External>());
}

// ArrayBuffer Access

void* Value::getArrayBufferData(size_t* outSize) const {
    if (!handle_ || !ctx_) {
        if (outSize) *outSize = 0;
        return nullptr;
    }
    auto* v8ctx = getV8Context(ctx_);
    if (!v8ctx) {
        if (outSize) *outSize = 0;
        return nullptr;
    }

    v8::Isolate* isolate = v8ctx->isolate();
    v8::Isolate::Scope isolate_scope(isolate);
    v8::HandleScope handle_scope(isolate);

    auto* persistent = static_cast<v8::Persistent<v8::Value>*>(handle_);
    v8::Local<v8::Value> val = persistent->Get(isolate);

    if (val->IsArrayBuffer()) {
        v8::Local<v8::ArrayBuffer> arrayBuffer = val.As<v8::ArrayBuffer>();
        std::shared_ptr<v8::BackingStore> backingStore = arrayBuffer->GetBackingStore();
        if (outSize) *outSize = backingStore->ByteLength();
        return backingStore->Data();
    }

    if (val->IsTypedArray()) {
        v8::Local<v8::TypedArray> typedArray = val.As<v8::TypedArray>();

        // The array's buffer is read as its `buffer` property, which every V8
        // has: ArrayBufferView::Buffer() is gone from V8 16. Reading it does
        // what Buffer() did to a small array, whose elements V8 keeps in its
        // own heap: it moves them into a buffer, where they stay put.
        v8::Local<v8::Context> context = v8ctx->getContext();
        v8::Context::Scope context_scope(context);
        v8::TryCatch tryCatch(isolate);
        std::shared_ptr<v8::BackingStore> backingStore;
        v8::Local<v8::Value> buffer;
        if (typedArray->Get(context, v8::String::NewFromUtf8Literal(isolate, "buffer")).ToLocal(&buffer)) {
            if (buffer->IsArrayBuffer()) {
                backingStore = buffer.As<v8::ArrayBuffer>()->GetBackingStore();
            } else if (buffer->IsSharedArrayBuffer()) {
                backingStore = buffer.As<v8::SharedArrayBuffer>()->GetBackingStore();
            }
        }

        // A script can give an array a `buffer` property of its own, so the
        // buffer has to be one that holds the array's bytes
        const size_t offset = typedArray->ByteOffset();
        const size_t length = typedArray->ByteLength();
        if (!backingStore || !backingStore->Data() || offset > backingStore->ByteLength() ||
            length > backingStore->ByteLength() - offset) {
            if (outSize) *outSize = 0;
            return nullptr;
        }
        if (outSize) *outSize = length;
        return static_cast<uint8_t*>(backingStore->Data()) + offset;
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

#endif // JSENGINE_V8
