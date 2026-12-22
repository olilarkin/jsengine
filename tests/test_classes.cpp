/// Step 1.5 Tests: Classes with Private Data

#include <gtest/gtest.h>
#include <jsengine/jsengine.h>
#include <algorithm>
#include <vector>
#include <cmath>

using namespace jsengine;

class ClassTest : public ::testing::Test {
protected:
    void SetUp() override {
        engine = createEngine();
        ctx = engine->createContext();
    }

    std::unique_ptr<Engine> engine;
    std::unique_ptr<Context> ctx;
};

// ============================================================================
// Basic Class Registration Tests
// ============================================================================

TEST_F(ClassTest, RegisterClass) {
    ClassID classId = ctx->registerClass("MyClass");
    EXPECT_NE(classId, InvalidClassID);
}

TEST_F(ClassTest, RegisterMultipleClasses) {
    ClassID class1 = ctx->registerClass("Class1");
    ClassID class2 = ctx->registerClass("Class2");
    ClassID class3 = ctx->registerClass("Class3");

    EXPECT_NE(class1, InvalidClassID);
    EXPECT_NE(class2, InvalidClassID);
    EXPECT_NE(class3, InvalidClassID);

    // Each class should have a unique ID
    EXPECT_NE(class1, class2);
    EXPECT_NE(class2, class3);
    EXPECT_NE(class1, class3);
}

TEST_F(ClassTest, CreateInstance) {
    ClassID classId = ctx->registerClass("Point");
    Value instance = ctx->newInstance(classId);

    EXPECT_TRUE(instance.isObject());
    EXPECT_TRUE(instance.isValid());
}

// ============================================================================
// Private Data Tests
// ============================================================================

struct PointData {
    double x;
    double y;
};

TEST_F(ClassTest, SetGetPrivateData) {
    ClassID classId = ctx->registerClass("Point");
    Value instance = ctx->newInstance(classId);

    PointData* data = new PointData{10.0, 20.0};
    instance.setPrivateData(data);

    PointData* retrieved = instance.getPrivateData<PointData>();
    ASSERT_NE(retrieved, nullptr);
    EXPECT_EQ(retrieved->x, 10.0);
    EXPECT_EQ(retrieved->y, 20.0);

    // Clean up manually for this test (no finalizer)
    delete data;
}

TEST_F(ClassTest, PrivateDataSurvivesJSRoundTrip) {
    ClassID classId = ctx->registerClass("Point");
    Value instance = ctx->newInstance(classId);

    PointData* data = new PointData{42.0, 84.0};
    instance.setPrivateData(data);

    // Store in global, retrieve from JS
    ctx->setGlobal("point", instance);
    Value retrieved = ctx->getGlobal("point");

    PointData* retrievedData = retrieved.getPrivateData<PointData>();
    ASSERT_NE(retrievedData, nullptr);
    EXPECT_EQ(retrievedData->x, 42.0);
    EXPECT_EQ(retrievedData->y, 84.0);
    EXPECT_EQ(retrievedData, data);  // Same pointer

    delete data;
}

// ============================================================================
// Finalizer Tests
// ============================================================================

TEST_F(ClassTest, FinalizerCalled) {
    bool finalizerCalled = false;
    PointData* allocatedData = nullptr;

    {
        // Create a separate context that will be destroyed
        auto localEngine = createEngine();
        auto localCtx = localEngine->createContext();

        ClassID classId = localCtx->registerClass("Point", [&finalizerCalled](void* data) {
            finalizerCalled = true;
            delete static_cast<PointData*>(data);
        });

        Value instance = localCtx->newInstance(classId);
        allocatedData = new PointData{1.0, 2.0};
        instance.setPrivateData(allocatedData);

        // Let instance go out of scope
    }

    // Force GC and context destruction should call finalizer
    engine->gc();

    // The finalizer should have been called when the context was destroyed
    EXPECT_TRUE(finalizerCalled);
}

// ============================================================================
// Multiple Instances Tests
// ============================================================================

TEST_F(ClassTest, MultipleInstancesDifferentData) {
    ClassID classId = ctx->registerClass("Point");

    Value p1 = ctx->newInstance(classId);
    Value p2 = ctx->newInstance(classId);
    Value p3 = ctx->newInstance(classId);

    auto* d1 = new PointData{1.0, 1.0};
    auto* d2 = new PointData{2.0, 2.0};
    auto* d3 = new PointData{3.0, 3.0};

    p1.setPrivateData(d1);
    p2.setPrivateData(d2);
    p3.setPrivateData(d3);

    EXPECT_EQ(p1.getPrivateData<PointData>()->x, 1.0);
    EXPECT_EQ(p2.getPrivateData<PointData>()->x, 2.0);
    EXPECT_EQ(p3.getPrivateData<PointData>()->x, 3.0);

    delete d1;
    delete d2;
    delete d3;
}

// ============================================================================
// Class with Methods Tests
// ============================================================================

TEST_F(ClassTest, ClassWithMethods) {
    struct Buffer {
        std::vector<uint8_t> data;
    };

    ClassID bufferClassId = ctx->registerClass("Buffer", [](void* data) {
        delete static_cast<Buffer*>(data);
    });

    // Factory function
    Value createBuffer = ctx->function("createBuffer", [this, bufferClassId](Context& c, Value thisVal, std::span<const Value> args) {
        size_t size = args.size() > 0 ? static_cast<size_t>(args[0].toUint32()) : 0;

        Value instance = ctx->newInstance(bufferClassId);
        Buffer* buf = new Buffer();
        buf->data.resize(size, 0);
        instance.setPrivateData(buf);

        return instance;
    });

    // Method to get size
    Value getSize = ctx->function("getBufferSize", [this](Context& c, Value thisVal, std::span<const Value> args) {
        if (!thisVal.isObject()) return ctx->number(0);

        Buffer* buf = thisVal.getPrivateData<Buffer>();
        if (!buf) return ctx->number(0);

        return ctx->number(static_cast<double>(buf->data.size()));
    });

    // Method to set byte
    Value setByte = ctx->function("setBufferByte", [this](Context& c, Value thisVal, std::span<const Value> args) {
        if (args.size() < 2 || !thisVal.isObject()) return ctx->undefined();

        Buffer* buf = thisVal.getPrivateData<Buffer>();
        if (!buf) return ctx->undefined();

        size_t index = static_cast<size_t>(args[0].toUint32());
        uint8_t value = static_cast<uint8_t>(args[1].toUint32());

        if (index < buf->data.size()) {
            buf->data[index] = value;
        }

        return ctx->undefined();
    });

    // Method to get byte
    Value getByte = ctx->function("getBufferByte", [this](Context& c, Value thisVal, std::span<const Value> args) {
        if (args.empty() || !thisVal.isObject()) return ctx->undefined();

        Buffer* buf = thisVal.getPrivateData<Buffer>();
        if (!buf) return ctx->undefined();

        size_t index = static_cast<size_t>(args[0].toUint32());
        if (index >= buf->data.size()) return ctx->undefined();

        return ctx->number(buf->data[index]);
    });

    ctx->setGlobal("createBuffer", createBuffer);
    ctx->setGlobal("getBufferSize", getSize);
    ctx->setGlobal("setBufferByte", setByte);
    ctx->setGlobal("getBufferByte", getByte);

    // Test in JavaScript
    Value result = ctx->eval(R"(
        var buf = createBuffer(10);
        setBufferByte.call(buf, 0, 42);
        setBufferByte.call(buf, 5, 100);
        getBufferByte.call(buf, 0) + getBufferByte.call(buf, 5)
    )");

    ASSERT_FALSE(ctx->hasException()) << ctx->getExceptionMessage();
    EXPECT_EQ(result.toNumber(), 142.0);

    // Check size
    Value sizeResult = ctx->eval("getBufferSize.call(buf)");
    EXPECT_EQ(sizeResult.toNumber(), 10.0);
}

// ============================================================================
// Prototype Pattern Tests
// ============================================================================

TEST_F(ClassTest, ConstructorPatternWithPrivateData) {
    struct Counter {
        int value = 0;
    };

    ClassID counterClassId = ctx->registerClass("Counter", [](void* data) {
        delete static_cast<Counter*>(data);
    });

    // Counter constructor
    Value counterCtor = ctx->function("Counter", [this, counterClassId](Context& c, Value thisVal, std::span<const Value> args) {
        Value instance = ctx->newInstance(counterClassId);
        Counter* counter = new Counter();
        counter->value = args.size() > 0 ? args[0].toInt32() : 0;
        instance.setPrivateData(counter);

        // Add methods as properties
        instance.setProperty("increment", ctx->function("increment", [this](Context& c, Value thisVal, std::span<const Value> args) {
            Counter* ctr = thisVal.getPrivateData<Counter>();
            if (ctr) ctr->value++;
            return ctx->undefined();
        }));

        instance.setProperty("getValue", ctx->function("getValue", [this](Context& c, Value thisVal, std::span<const Value> args) {
            Counter* ctr = thisVal.getPrivateData<Counter>();
            return ctx->number(ctr ? ctr->value : 0);
        }));

        return instance;
    });

    ctx->setGlobal("Counter", counterCtor);

    Value result = ctx->eval(R"(
        var c = Counter(10);
        c.increment();
        c.increment();
        c.increment();
        c.getValue()
    )");

    ASSERT_FALSE(ctx->hasException()) << ctx->getExceptionMessage();
    EXPECT_EQ(result.toNumber(), 13.0);
}

// ============================================================================
// Finalizers
// ============================================================================

TEST_F(ClassTest, SettingTheSameDataTwiceFinalizesItOnce) {
    std::vector<void*> finalized;
    ClassID classId = ctx->registerClass("Counted", [&](void* data) { finalized.push_back(data); });
    int data = 0;
    {
        Value obj = ctx->newInstance(classId);
        obj.setPrivateData(&data);
        obj.setPrivateData(&data);
    }

    ctx.reset();
    EXPECT_EQ(finalized, std::vector<void*>{&data});
}

TEST_F(ClassTest, OnlyTheLastDataIsFinalized) {
    std::vector<void*> finalized;
    ClassID classId = ctx->registerClass("Counted", [&](void* data) { finalized.push_back(data); });
    int first = 0;
    int second = 0;
    {
        Value replaced = ctx->newInstance(classId);
        replaced.setPrivateData(&first);
        replaced.setPrivateData(&second);
        EXPECT_EQ(replaced.getPrivateData(), &second);

        Value cleared = ctx->newInstance(classId);
        cleared.setPrivateData(&first);
        cleared.setPrivateData(nullptr);
        EXPECT_EQ(cleared.getPrivateData(), nullptr);
    }

    ctx.reset();
    EXPECT_EQ(finalized, std::vector<void*>{&second});
}

TEST_F(ClassTest, ObjectsStillInUseAreFinalizedWithTheContext) {
    int finalized = 0;
    ClassID classId = ctx->registerClass("Counted", [&](void*) { finalized++; });
    int data = 0;
    {
        Value cyclic = ctx->newInstance(classId);
        cyclic.setPrivateData(&data);
        cyclic.setProperty("self", cyclic);

        Value global = ctx->newInstance(classId);
        global.setPrivateData(&data);
        ctx->setGlobal("instance", global);
    }

    ctx.reset();
    EXPECT_EQ(finalized, 2);

    engine.reset();
    EXPECT_EQ(finalized, 2);
}

TEST_F(ClassTest, UnusedObjectsAreFinalizedWhileTheContextIsAlive) {
    int finalized = 0;
    ClassID classId = ctx->registerClass("Counted", [&](void*) { finalized++; });
    int data = 0;

    Value kept = ctx->newInstance(classId);
    kept.setPrivateData(&data);

    // The engine decides when to collect, so give it reasons to until it does
    int created = 1;
    for (int round = 0; round < 200 && finalized == 0; round++) {
        for (int i = 0; i < 100; i++) {
            Value obj = ctx->newInstance(classId);
            obj.setPrivateData(&data);
            created++;
        }
        ctx->eval("for (let i = 0; i < 2000; i++) new Array(100).fill({})");
        ASSERT_FALSE(ctx->hasException()) << ctx->getExceptionMessage();
    }
    EXPECT_GT(finalized, 0);
    EXPECT_LT(finalized, created);
    EXPECT_EQ(kept.getPrivateData(), &data);

    kept = Value();
    ctx.reset();
    EXPECT_EQ(finalized, created);
}

#ifdef JSENGINE_V8
// Only on V8: the others run finalizers while they are collecting, when a
// finalizer must not run script
TEST_F(ClassTest, FinalizersThatRunScriptAreNotNested) {
    int depth = 0;
    int deepest = 0;
    int finalized = 0;
    // Finalizers also run while the context is being destroyed, when `ctx` no
    // longer points to it
    Context* context = ctx.get();
    ClassID classId = ctx->registerClass("Counted", [&, context](void*) {
        deepest = std::max(deepest, ++depth);
        context->eval("1 + 1");
        depth--;
        finalized++;
    });
    int data = 0;

    // Until some have been collected together
    for (int round = 0; round < 200 && finalized < 2; round++) {
        for (int i = 0; i < 100; i++) {
            Value obj = ctx->newInstance(classId);
            obj.setPrivateData(&data);
        }
        ctx->eval("for (let i = 0; i < 2000; i++) new Array(100).fill({})");
    }
    EXPECT_GE(finalized, 2);
    EXPECT_EQ(deepest, 1);

    ctx.reset();
    EXPECT_EQ(depth, 0);
}
#endif

TEST_F(ClassTest, FinalizerMayHoldAValue) {
    int finalized = 0;
    int data = 0;
    {
        Value held = ctx->object();
        ClassID classId = ctx->registerClass("Holder", [&finalized, held](void*) { finalized++; });
        Value obj = ctx->newInstance(classId);
        obj.setPrivateData(&data);
        // The finalizer holds the last reference to an instance as well
        held.setProperty("instance", obj);
    }

    ctx.reset();
    EXPECT_EQ(finalized, 1);
}

TEST(ClassContextsTest, EachContextRunsItsOwnFinalizers) {
    auto engine = createEngine();
    auto ctx1 = engine->createContext();
    auto ctx2 = engine->createContext();

    int finalized1 = 0;
    int finalized2 = 0;
    ClassID class1 = ctx1->registerClass("First", [&](void*) { finalized1++; });
    ClassID class2 = ctx2->registerClass("Second", [&](void*) { finalized2++; });

    int data = 0;
    auto make = [&](Context& ctx, ClassID classId) {
        Value obj = ctx.newInstance(classId);
        obj.setPrivateData(&data);
    };
    make(*ctx1, class1);
    make(*ctx2, class2);

    // A context goes on finalizing after a later one is destroyed
    ctx2.reset();
    EXPECT_EQ(finalized2, 1);
    make(*ctx1, class1);

    ctx1.reset();
    EXPECT_EQ(finalized1, 2);
    EXPECT_EQ(finalized2, 1);
}
