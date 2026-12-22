/// Step 1.1 Tests: Engine creation/destruction, Context creation, Basic eval

#include <gtest/gtest.h>
#include <jsengine/jsengine.h>
#include <atomic>
#include <thread>
#include <vector>

using namespace jsengine;

// ============================================================================
// Engine Tests
// ============================================================================

TEST(EngineTest, CreateDefaultEngine) {
    auto engine = createEngine();
    ASSERT_NE(engine, nullptr);
    // Check that we get the expected default engine
    EXPECT_EQ(engine->type(), defaultEngineType());
}

#ifdef JSENGINE_QUICKJS
TEST(EngineTest, CreateQuickJSEngine) {
    auto engine = createQuickJSEngine();
    ASSERT_NE(engine, nullptr);
    EXPECT_EQ(engine->type(), EngineType::QuickJS);
    EXPECT_STREQ(engine->name(), "QuickJS");
}
#endif

#ifdef JSENGINE_V8
TEST(EngineTest, CreateV8Engine) {
    auto engine = createV8Engine();
    ASSERT_NE(engine, nullptr);
    EXPECT_EQ(engine->type(), EngineType::V8);
    EXPECT_STREQ(engine->name(), "V8");
}
#endif

TEST(EngineTest, EngineGC) {
    auto engine = createEngine();
    ASSERT_NE(engine, nullptr);
    // Should not crash
    engine->gc();
}

TEST(EngineTest, EngineMemoryLimit) {
    auto engine = createEngine();
    ASSERT_NE(engine, nullptr);
    // Should not crash
    engine->setMemoryLimit(1024 * 1024 * 100);  // 100MB
}

// ============================================================================
// Context Tests
// ============================================================================

TEST(ContextTest, CreateContext) {
    auto engine = createEngine();
    auto ctx = engine->createContext();
    ASSERT_NE(ctx, nullptr);
    EXPECT_EQ(&ctx->engine(), engine.get());
}

TEST(ContextTest, MultipleContexts) {
    auto engine = createEngine();
    auto ctx1 = engine->createContext();
    auto ctx2 = engine->createContext();
    ASSERT_NE(ctx1, nullptr);
    ASSERT_NE(ctx2, nullptr);
    EXPECT_NE(ctx1.get(), ctx2.get());
}

// Engines are independent: each can be used on a thread of its own while others
// are in use. Every part of the API that a backend could keep shared state for
// is used here: contexts, native functions, and instances with finalizers.
TEST(EngineTest, EnginesOnSeparateThreads) {
    // V8 is set up by the first engine, which is not what this tests
    auto first = createEngine();

    constexpr int kThreads = 4;
    constexpr int kEngines = 25;
    constexpr int kObjects = 30;
    std::atomic<int> wrongResults{0};
    std::atomic<int> finalized{0};

    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; t++) {
        threads.emplace_back([&, t] {
            for (int i = 0; i < kEngines; i++) {
                auto engine = createEngine();
                auto ctx = engine->createContext();
                int data = 0;
                ClassID classId = ctx->registerClass("Counted", [&](void*) { finalized++; });

                for (int j = 0; j < kObjects; j++) {
                    const int expected = t * 1000 + j;
                    ctx->setGlobal("f", ctx->function("f",
                        [expected](Context& c, Value, std::span<const Value>) {
                            return c.number(expected);
                        }));
                    if (ctx->eval("f()").toNumber() != expected) wrongResults++;

                    Value instance = ctx->newInstance(classId);
                    instance.setPrivateData(&data);
                }
            }
        });
    }
    for (auto& thread : threads) thread.join();

    EXPECT_EQ(wrongResults, 0);
    EXPECT_EQ(finalized, kThreads * kEngines * kObjects);
}

// ============================================================================
// Basic Eval Tests
// ============================================================================

TEST(EvalTest, SimpleAddition) {
    auto engine = createEngine();
    auto ctx = engine->createContext();

    Value result = ctx->eval("1 + 1");
    ASSERT_TRUE(result.isValid());
    ASSERT_FALSE(ctx->hasException());
    EXPECT_TRUE(result.isNumber());
    EXPECT_EQ(result.toNumber(), 2.0);
}

TEST(EvalTest, StringLiteral) {
    auto engine = createEngine();
    auto ctx = engine->createContext();

    Value result = ctx->eval("'hello'");
    ASSERT_TRUE(result.isValid());
    ASSERT_FALSE(ctx->hasException());
    EXPECT_TRUE(result.isString());
    EXPECT_EQ(result.toString(), "hello");
}

TEST(EvalTest, ObjectLiteral) {
    auto engine = createEngine();
    auto ctx = engine->createContext();

    Value result = ctx->eval("({x: 10, y: 20})");
    ASSERT_TRUE(result.isValid());
    ASSERT_FALSE(ctx->hasException());
    EXPECT_TRUE(result.isObject());

    Value x = result.getProperty("x");
    Value y = result.getProperty("y");
    EXPECT_EQ(x.toNumber(), 10.0);
    EXPECT_EQ(y.toNumber(), 20.0);
}

TEST(EvalTest, ArrayLiteral) {
    auto engine = createEngine();
    auto ctx = engine->createContext();

    Value result = ctx->eval("[1, 2, 3]");
    ASSERT_TRUE(result.isValid());
    ASSERT_FALSE(ctx->hasException());
    EXPECT_TRUE(result.isArray());
    EXPECT_EQ(result.length(), 3u);

    EXPECT_EQ(result.getProperty(0u).toNumber(), 1.0);
    EXPECT_EQ(result.getProperty(1u).toNumber(), 2.0);
    EXPECT_EQ(result.getProperty(2u).toNumber(), 3.0);
}

TEST(EvalTest, SyntaxError) {
    auto engine = createEngine();
    auto ctx = engine->createContext();

    Value result = ctx->eval("this is not valid javascript");
    // Result should indicate exception
    EXPECT_TRUE(ctx->hasException());

    std::string msg = ctx->getExceptionMessage();
    EXPECT_FALSE(msg.empty());
}

TEST(EvalTest, RuntimeError) {
    auto engine = createEngine();
    auto ctx = engine->createContext();

    Value result = ctx->eval("undefinedVariable");
    EXPECT_TRUE(ctx->hasException());

    std::string msg = ctx->getExceptionMessage();
    EXPECT_FALSE(msg.empty());
}

TEST(EvalTest, FilenameInError) {
    auto engine = createEngine();
    auto ctx = engine->createContext();

    ctx->eval("throw new Error('test error')", "myfile.js");
    EXPECT_TRUE(ctx->hasException());

    std::string msg = ctx->getExceptionMessage();
    // The filename should appear in the stack trace
    EXPECT_NE(msg.find("myfile.js"), std::string::npos);
}
