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
        if (isolate_) {
            isolate_->LowMemoryNotification();
        }
    }

    void setMemoryLimit(size_t bytes) override {
        // V8 doesn't have a simple memory limit API like QuickJS
        // Could use isolate_->AdjustAmountOfExternalAllocatedMemory
        (void)bytes;
    }

    v8::Isolate* isolate() const { return isolate_; }

private:
    v8::Isolate* isolate_ = nullptr;
    v8::ArrayBuffer::Allocator* allocator_ = nullptr;
};

// Class registration data
struct ClassInfo {
    std::string name;
    Finalizer finalizer;
};

// Weak reference data for GC-triggered cleanup
struct WeakRef {
    v8::Persistent<v8::Value> persistent;
    Finalizer callback;
    void* data;
    v8::Isolate* isolate;
    V8Context* owner;
    bool finalized = false;
};

struct ExternalBufferInfo {
    FreeCallback callback;
};

static constexpr int64_t kExternalResourceSize = 4096;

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

        // Store context pointer for static callbacks
        isolate_->SetData(0, this);

        // Set up console
        {
            v8::Context::Scope context_scope(context);
            setupConsole();
        }
    }

    ~V8Context() override {
        v8::Isolate::Scope isolate_scope(isolate_);
        v8::HandleScope handle_scope(isolate_);

        // Clean up stored native functions
        for (auto* fn : allocatedFunctions_) {
            delete fn;
        }

        // V8 weak callbacks are GC-timed. Run remaining native finalizers during
        // context teardown so private data has deterministic ownership cleanup.
        while (!weakRefs_.empty()) {
            auto it = weakRefs_.begin();
            auto* ref = *it;
            weakRefs_.erase(it);
            ref->owner = nullptr;
            if (!ref->persistent.IsEmpty() && ref->persistent.IsWeak()) {
                ref->persistent.ClearWeak<WeakRef>();
            }
            finalizeWeakRef(ref);
            ref->persistent.Reset();
            delete ref;
        }

        // Clean up allocated handles
        for (auto* handle : allocatedHandles_) {
            handle->Reset();
            delete handle;
        }

        classIdKey_.Reset();
        privateKey_.Reset();
        context_.Reset();

        if (isolate_->GetData(0) == this) {
            isolate_->SetData(0, nullptr);
        }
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
        auto* persistent = static_cast<v8::Persistent<v8::Value>*>(v.handle());
        v8::Local<v8::Value> val = persistent->Get(isolate_);

        global->Set(context,
            v8::String::NewFromUtf8(isolate_, name).ToLocalChecked(),
            val).Check();
    }

    Value getGlobal(const char* name) override {
        v8::Isolate::Scope isolate_scope(isolate_);
        v8::HandleScope handle_scope(isolate_);
        v8::Local<v8::Context> context = context_.Get(isolate_);
        v8::Context::Scope context_scope(context);

        v8::Local<v8::Object> global = context->Global();
        v8::Local<v8::Value> result;
        global->Get(context,
            v8::String::NewFromUtf8(isolate_, name).ToLocalChecked()).ToLocal(&result);

        return wrapValue(result);
    }

    Value eval(std::string_view code, const char* filename) override {
        v8::Isolate::Scope isolate_scope(isolate_);
        v8::HandleScope handle_scope(isolate_);
        v8::Local<v8::Context> context = context_.Get(isolate_);
        v8::Context::Scope context_scope(context);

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
        v8::Isolate::Scope isolate_scope(isolate_);
        v8::HandleScope handle_scope(isolate_);
        v8::Local<v8::Context> context = context_.Get(isolate_);
        v8::Context::Scope context_scope(context);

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

        v8::Local<v8::Value> result;
        if (!module->Evaluate(context).ToLocal(&result)) {
            reportException(try_catch);
            currentModuleLoader_ = nullptr;
            return wrapValue(v8::Undefined(isolate_));
        }

        currentModuleLoader_ = nullptr;
        return wrapValue(result);
    }

    // ========================================================================
    // Error Handling
    // ========================================================================

    bool hasException() const override {
        return !lastException_.empty();
    }

    Value getException() override {
        // Return the exception as a string value
        if (lastException_.empty()) {
            return undefined();
        }
        Value exc = string(lastException_);
        lastException_.clear();
        return exc;
    }

    void clearException() override {
        lastException_.clear();
    }

    std::string getExceptionMessage() override {
        std::string msg = lastException_;
        lastException_.clear();
        return msg;
    }

    Value throwError(const char* message) override {
        v8::Isolate::Scope isolate_scope(isolate_);
        v8::HandleScope handle_scope(isolate_);

        lastException_ = message;
        isolate_->ThrowException(
            v8::Exception::Error(
                v8::String::NewFromUtf8(isolate_, message).ToLocalChecked()));
        return undefined();
    }

    Value throwTypeError(const char* message) override {
        v8::Isolate::Scope isolate_scope(isolate_);
        v8::HandleScope handle_scope(isolate_);

        lastException_ = message;
        isolate_->ThrowException(
            v8::Exception::TypeError(
                v8::String::NewFromUtf8(isolate_, message).ToLocalChecked()));
        return undefined();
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

    /// Wrap a V8 local value into a Value (allocates persistent handle)
    Value wrapValue(v8::Local<v8::Value> local) {
        auto* persistent = new v8::Persistent<v8::Value>(isolate_, local);
        allocatedHandles_.push_back(persistent);
        return Value::fromHandle(this, persistent);
    }

    /// Set exception message (for use by Value methods)
    void setException(const std::string& msg) {
        lastException_ = msg;
    }

    /// Register weak callback for finalizer
    void registerWeakCallback(Value obj, void* data) {
        v8::Isolate::Scope isolate_scope(isolate_);
        v8::HandleScope handle_scope(isolate_);
        v8::Local<v8::Context> context = context_.Get(isolate_);
        v8::Context::Scope context_scope(context);

        auto* objPersistent = static_cast<v8::Persistent<v8::Value>*>(obj.handle());
        v8::Local<v8::Value> local = objPersistent->Get(isolate_);

        if (!local->IsObject()) return;
        v8::Local<v8::Object> objLocal = local.As<v8::Object>();

        // Get class ID from object
        v8::Local<v8::Private> classIdKey = classIdKey_.Get(isolate_);
        v8::Local<v8::Value> classIdVal;
        if (!objLocal->GetPrivate(context, classIdKey).ToLocal(&classIdVal)) return;
        if (!classIdVal->IsInt32()) return;

        ClassID classId = static_cast<ClassID>(classIdVal.As<v8::Int32>()->Value());
        ClassInfo* info = getClassInfo(classId);
        if (!info || !info->finalizer) return;

        // Create weak reference for cleanup
        auto* weakData = new WeakRef();
        weakData->persistent.Reset(isolate_, local);
        weakData->callback = info->finalizer;
        weakData->data = data;
        weakData->isolate = isolate_;
        weakData->owner = this;

        // Hint V8 about external memory
        isolate_->AdjustAmountOfExternalAllocatedMemory(kExternalResourceSize);
        weakRefs_.insert(weakData);

        weakData->persistent.SetWeak(weakData, [](const v8::WeakCallbackInfo<WeakRef>& info) {
            WeakRef* ref = info.GetParameter();
            if (ref->owner) {
                auto* owner = ref->owner;
                ref->owner = nullptr;
                owner->weakRefs_.erase(ref);
            }
            finalizeWeakRef(ref);
            ref->persistent.Reset();
            delete ref;
        }, v8::WeakCallbackType::kParameter);
    }

private:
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

    static void finalizeWeakRef(WeakRef* ref) {
        if (!ref || ref->finalized) {
            return;
        }
        ref->finalized = true;
        if (ref->callback) {
            ref->callback(ref->data);
        }
        if (ref->isolate) {
            ref->isolate->AdjustAmountOfExternalAllocatedMemory(-kExternalResourceSize);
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
        v8::String::Utf8Value exception(isolate_, try_catch.Exception());
        const char* exception_string = *exception ? *exception : "<string conversion failed>";

        v8::Local<v8::Message> message = try_catch.Message();
        if (message.IsEmpty()) {
            lastException_ = exception_string;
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
            if (try_catch.StackTrace(context).ToLocal(&stack_trace) && stack_trace->IsString()) {
                v8::String::Utf8Value stack(isolate_, stack_trace);
                if (*stack) {
                    fullMessage += "\n";
                    fullMessage += *stack;
                }
            }

            lastException_ = fullMessage;
        }
    }

    static void nativeCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
        v8::Isolate* isolate = info.GetIsolate();
        v8::HandleScope handle_scope(isolate);
        v8::Local<v8::Context> context = isolate->GetCurrentContext();
        v8::Context::Scope context_scope(context);

        auto* ctxPtr = static_cast<V8Context*>(isolate->GetData(0));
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

        // Call the native function
        Value result = (*fn)(*ctxPtr, thisArg, args);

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
        v8::Isolate* isolate = v8::Isolate::GetCurrent();
        auto* ctxPtr = static_cast<V8Context*>(isolate->GetData(0));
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

    std::vector<NativeFunction*> allocatedFunctions_;
    std::vector<v8::Persistent<v8::Value>*> allocatedHandles_;
    std::unordered_set<WeakRef*> weakRefs_;
    std::unordered_map<ClassID, ClassInfo> classInfos_;
    ClassID nextClassId_ = 1;

    std::string lastException_;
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

Value::~Value() {
    if (handle_ && ctx_) {
        auto* persistent = static_cast<v8::Persistent<v8::Value>*>(handle_);
        persistent->Reset();
        // Note: handle is deleted by V8Context destructor (in allocatedHandles_)
        // We just reset it here to release the V8 reference
    }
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
        if (handle_ && ctx_) {
            auto* persistent = static_cast<v8::Persistent<v8::Value>*>(handle_);
            persistent->Reset();
        }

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
        if (handle_ && ctx_) {
            auto* persistent = static_cast<v8::Persistent<v8::Value>*>(handle_);
            persistent->Reset();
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
    return persistent->Get(isolate)->NumberValue(context).FromMaybe(0);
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
    return persistent->Get(isolate)->Int32Value(context).FromMaybe(0);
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
    return persistent->Get(isolate)->Uint32Value(context).FromMaybe(0);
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
    v8::Local<v8::String> str;
    if (!persistent->Get(isolate)->ToString(context).ToLocal(&str)) {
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

    v8::Local<v8::Value> result;
    obj->Get(context, v8::String::NewFromUtf8(isolate, name).ToLocalChecked()).ToLocal(&result);

    return v8ctx->wrapValue(result);
}

void Value::setProperty(const char* name, Value v) {
    if (!handle_ || !ctx_ || !v.handle_) return;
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
    if (!objVal->IsObject()) return;

    v8::Local<v8::Object> obj = objVal.As<v8::Object>();
    obj->Set(context,
        v8::String::NewFromUtf8(isolate, name).ToLocalChecked(),
        valPersistent->Get(isolate)).Check();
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

    return obj->Has(context, v8::String::NewFromUtf8(isolate, name).ToLocalChecked()).FromMaybe(false);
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

    v8::Local<v8::Value> result;
    obj->Get(context, index).ToLocal(&result);

    return v8ctx->wrapValue(result);
}

void Value::setProperty(uint32_t index, Value v) {
    if (!handle_ || !ctx_ || !v.handle_) return;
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
    if (!objVal->IsObject()) return;

    v8::Local<v8::Object> obj = objVal.As<v8::Object>();
    obj->Set(context, index, valPersistent->Get(isolate)).Check();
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

    v8::Isolate* isolate = v8ctx->isolate();
    v8::Isolate::Scope isolate_scope(isolate);
    v8::HandleScope handle_scope(isolate);
    v8::Local<v8::Context> context = v8ctx->getContext();
    v8::Context::Scope context_scope(context);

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
            v8ctx->setException(*error ? *error : "Unknown error");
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

    // Register weak callback for finalizer
    v8ctx->registerWeakCallback(*this, data);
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
        v8::Local<v8::ArrayBuffer> arrayBuffer = typedArray->Buffer();
        std::shared_ptr<v8::BackingStore> backingStore = arrayBuffer->GetBackingStore();
        if (outSize) *outSize = typedArray->ByteLength();
        return static_cast<uint8_t*>(backingStore->Data()) + typedArray->ByteOffset();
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
