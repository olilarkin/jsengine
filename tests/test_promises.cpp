/// Promise tests: when promise jobs run, and reporting the rejections that
/// nothing handles

#include <gtest/gtest.h>
#include <jsengine/jsengine.h>

#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

using namespace jsengine;

class PromiseTest : public ::testing::Test {
protected:
    void SetUp() override {
        engine = createEngine();
        ctx = engine->createContext();
        ctx->setUnhandledRejectionHandler([this](const std::string& message) {
            rejections.push_back(message);
        });
    }

    std::unique_ptr<Engine> engine;
    std::unique_ptr<Context> ctx;

    /// What the unhandled-rejection handler was called with
    std::vector<std::string> rejections;
};

TEST_F(PromiseTest, HandlerCanBeSetAndCleared) {
    ctx->eval("1 + 1");
    EXPECT_FALSE(ctx->hasException());

    ctx->setUnhandledRejectionHandler(nullptr);
    ctx->eval("Promise.reject(new Error('lost'));", "main.js");
    EXPECT_FALSE(ctx->hasException());
    EXPECT_TRUE(rejections.empty());
}

// ============================================================================
// When promise jobs run
// ============================================================================

TEST_F(PromiseTest, CallRunsPromiseJobs) {
    Value fn = ctx->eval("globalThis.log = [];"
                         "(async () => { log.push('start'); await null; await null; log.push('end'); })");

    fn.call();
    EXPECT_EQ(ctx->getGlobal("log").toString(), "start,end");

    fn.callVoid();
    EXPECT_EQ(ctx->getGlobal("log").toString(), "start,end,start,end");
}

TEST_F(PromiseTest, JobsRunAfterAScriptThatThrows) {
    Value fn = ctx->eval("globalThis.log = [];"
                         "(() => { Promise.resolve().then(() => log.push('job')); throw new Error('mine'); })");

    fn.call();
    EXPECT_EQ(ctx->getExceptionMessage().find("job"), std::string::npos);
    EXPECT_EQ(ctx->getGlobal("log").toString(), "job");

    fn.call();
    EXPECT_TRUE(ctx->hasException());
    EXPECT_NE(ctx->getExceptionMessage().find("mine"), std::string::npos);

    ctx->eval("Promise.resolve().then(() => log.push('eval job')); throw new Error('mine');");
    EXPECT_NE(ctx->getExceptionMessage().find("mine"), std::string::npos);
    EXPECT_EQ(ctx->getGlobal("log").toString(), "job,job,eval job");
}

TEST_F(PromiseTest, CallFromANativeFunctionDoesNotRunJobsEarly) {
    ctx->setGlobal("run", ctx->function("run", [](Context& c, Value, std::span<const Value> args) {
        args[0].call();
        args[0].callVoid();
        return c.undefined();
    }));

    // A script runs to its end before any job does, however it was started
    Value fn = ctx->eval("globalThis.log = [];"
                         "globalThis.main = () => {"
                         "  Promise.resolve().then(() => log.push('job'));"
                         "  run(() => log.push('nested'));"
                         "  log.push('script');"
                         "}; main");
    fn.call();
    EXPECT_EQ(ctx->getGlobal("log").toString(), "nested,nested,script,job");

    ctx->eval("log = []; main()");
    EXPECT_EQ(ctx->getGlobal("log").toString(), "nested,nested,script,job");
}

// The JavaScriptCore backend is not told about rejections, and has no ES
// module support
#ifndef JSENGINE_JSC

// ============================================================================
// Rejections that nothing handles
// ============================================================================

TEST_F(PromiseTest, UnhandledRejectionIsReported) {
    ctx->eval("Promise.reject(new Error('lost'));", "main.js");

    // It is not an exception
    EXPECT_FALSE(ctx->hasException());
    ASSERT_EQ(rejections.size(), 1u);
    EXPECT_NE(rejections[0].find("lost"), std::string::npos) << rejections[0];
}

TEST_F(PromiseTest, RejectionInACallIsReported) {
    Value fn = ctx->eval("(async () => { await null; throw new Error('lost'); })", "main.js");
    ASSERT_TRUE(rejections.empty());

    fn.call();
    EXPECT_FALSE(ctx->hasException());
    ASSERT_EQ(rejections.size(), 1u);
    EXPECT_NE(rejections[0].find("lost"), std::string::npos) << rejections[0];
}

TEST_F(PromiseTest, HandlerMayCallAFunction) {
    Value fn = ctx->eval("globalThis.log = [];"
                         "(async () => { log.push('start'); await null; log.push('end'); })");
    ctx->setUnhandledRejectionHandler([&](const std::string&) { fn.call(); });

    ctx->eval("Promise.reject(new Error('lost'));");
    EXPECT_EQ(ctx->getGlobal("log").toString(), "start,end");
    ctx->setUnhandledRejectionHandler(nullptr);
}

TEST_F(PromiseTest, RejectionsTheHandlerCausesAreReported) {
    Value fn = ctx->eval("(async () => { await null; throw new Error('from the handler'); })");
    ctx->setUnhandledRejectionHandler([&](const std::string& message) {
        rejections.push_back(message);
        if (rejections.size() % 4 != 0) fn.call();
    });

    // However the script is started, all are reported before it returns
    ctx->eval("Promise.reject(new Error('lost'));");
    ASSERT_EQ(rejections.size(), 4u);
    EXPECT_NE(rejections[0].find("lost"), std::string::npos) << rejections[0];
    EXPECT_NE(rejections[3].find("from the handler"), std::string::npos) << rejections[3];

    fn.call();
    EXPECT_EQ(rejections.size(), 8u);

    ctx->evalModule("Promise.reject(new Error('lost'));", "main.js");
    EXPECT_EQ(rejections.size(), 12u);

    ctx->setUnhandledRejectionHandler(nullptr);
}

TEST_F(PromiseTest, HandlerThatAlwaysCausesARejectionDoesNotHang) {
    Value fn = ctx->eval("(async () => { await null; throw new Error('again'); })");
    int calls = 0;
    ctx->setUnhandledRejectionHandler([&](const std::string&) {
        // Stop in the end if the engine does not
        if (++calls < 1000) fn.call();
    });

    ctx->eval("Promise.reject(new Error('lost'));");
    EXPECT_GT(calls, 1);
    EXPECT_LT(calls, 100);

    ctx->setUnhandledRejectionHandler(nullptr);
    EXPECT_EQ(ctx->eval("1 + 1").toNumber(), 2.0);
}

TEST_F(PromiseTest, AsyncFunctionErrorIsReported) {
    ctx->eval("async function main() {\n"
              "    throw new Error('async failed');\n"
              "}\n"
              "main();\n"
              "globalThis.after = true;\n",
              "main.js");

    EXPECT_FALSE(ctx->hasException());
    ASSERT_EQ(rejections.size(), 1u);
    EXPECT_NE(rejections[0].find("async failed"), std::string::npos) << rejections[0];
    // The stack says where it was thrown
    EXPECT_NE(rejections[0].find("main.js"), std::string::npos) << rejections[0];
    EXPECT_TRUE(ctx->getGlobal("after").toBoolean());
}

TEST_F(PromiseTest, ErrorAfterAwaitIsReported) {
    ctx->eval("async function main() {\n"
              "    await Promise.resolve();\n"
              "    throw new Error('failed after await');\n"
              "}\n"
              "main();\n",
              "main.js");

    ASSERT_EQ(rejections.size(), 1u);
    EXPECT_NE(rejections[0].find("failed after await"), std::string::npos) << rejections[0];
}

TEST_F(PromiseTest, RejectionInAChainIsReportedOnce) {
    ctx->eval("Promise.resolve()\n"
              "    .then(() => { throw new Error('in then'); })\n"
              "    .then(() => {})\n"
              "    .then(() => {});\n",
              "main.js");

    ASSERT_EQ(rejections.size(), 1u);
    EXPECT_NE(rejections[0].find("in then"), std::string::npos) << rejections[0];
}

TEST_F(PromiseTest, EachRejectionIsReported) {
    ctx->eval("Promise.reject(new Error('first'));\n"
              "Promise.reject(new Error('second'));\n",
              "main.js");

    ASSERT_EQ(rejections.size(), 2u);
    EXPECT_NE(rejections[0].find("first"), std::string::npos) << rejections[0];
    EXPECT_NE(rejections[1].find("second"), std::string::npos) << rejections[1];
}

TEST_F(PromiseTest, RejectionIsReportedOnlyOnce) {
    ctx->eval("Promise.reject(new Error('lost'));", "main.js");
    ASSERT_EQ(rejections.size(), 1u);

    ctx->eval("1 + 1");
    EXPECT_EQ(rejections.size(), 1u);
}

TEST_F(PromiseTest, ReasonNeedNotBeAnError) {
    ctx->eval("Promise.reject('a plain reason');", "main.js");
    ASSERT_EQ(rejections.size(), 1u);
    EXPECT_NE(rejections[0].find("a plain reason"), std::string::npos) << rejections[0];

    ctx->eval("Promise.reject();", "main.js");
    ASSERT_EQ(rejections.size(), 2u);
    EXPECT_NE(rejections[1].find("undefined"), std::string::npos) << rejections[1];
    EXPECT_FALSE(ctx->hasException());
}

TEST_F(PromiseTest, RejectionWithNoHandlerSetIsDropped) {
    ctx->setUnhandledRejectionHandler(nullptr);
    ctx->eval("Promise.reject(new Error('lost'));", "main.js");
    EXPECT_FALSE(ctx->hasException());

    // It is not kept for a handler that is set later
    ctx->setUnhandledRejectionHandler([this](const std::string& message) {
        rejections.push_back(message);
    });
    ctx->eval("1 + 1");
    EXPECT_TRUE(rejections.empty());
}

TEST_F(PromiseTest, HandlerMayEvaluateCode) {
    ctx->setUnhandledRejectionHandler([this](const std::string& message) {
        rejections.push_back(message);
        ctx->eval("globalThis.reported = (globalThis.reported || 0) + 1;");
    });

    ctx->eval("Promise.reject(new Error('lost'));", "main.js");
    EXPECT_EQ(rejections.size(), 1u);
    EXPECT_EQ(ctx->getGlobal("reported").toNumber(), 1.0);
}

// ============================================================================
// Rejections that the script handles
// ============================================================================

TEST_F(PromiseTest, CaughtRejectionIsNotReported) {
    ctx->eval("Promise.reject(new Error('caught')).catch(() => { globalThis.caught = true; });",
              "main.js");

    EXPECT_TRUE(rejections.empty());
    EXPECT_TRUE(ctx->getGlobal("caught").toBoolean());
}

TEST_F(PromiseTest, AwaitedRejectionIsNotReported) {
    ctx->eval("async function fails() { throw new Error('caught'); }\n"
              "async function main() {\n"
              "    try { await fails(); } catch (e) { globalThis.caught = true; }\n"
              "}\n"
              "main();\n",
              "main.js");

    EXPECT_TRUE(rejections.empty());
    EXPECT_TRUE(ctx->getGlobal("caught").toBoolean());
}

TEST_F(PromiseTest, RejectionHandledInALaterJobIsNotReported) {
    ctx->eval("const rejected = Promise.reject(new Error('caught'));\n"
              "Promise.resolve().then(() => {\n"
              "    rejected.catch(() => { globalThis.caught = true; });\n"
              "});\n",
              "main.js");

    EXPECT_TRUE(rejections.empty());
    EXPECT_TRUE(ctx->getGlobal("caught").toBoolean());
}

TEST_F(PromiseTest, RejectionHandledAfterANestedEvaluationIsNotReported) {
    // A native function that evaluates code while the script is running: the
    // script goes on to handle its rejection after the call
    ctx->setGlobal("evaluateInside", ctx->function("evaluateInside",
        [](Context& c, Value, std::span<const Value>) {
            return c.eval("1 + 1");
        }));

    ctx->eval("const rejected = Promise.reject(new Error('caught'));\n"
              "evaluateInside();\n"
              "rejected.catch(() => { globalThis.caught = true; });\n",
              "main.js");

    EXPECT_TRUE(rejections.empty());
    EXPECT_TRUE(ctx->getGlobal("caught").toBoolean());
}

// ============================================================================
// Modules
// ============================================================================

TEST_F(PromiseTest, ModuleErrorIsAnExceptionOnly) {
    ctx->evalModule("throw new Error('module failed');", "main.js");

    EXPECT_TRUE(ctx->hasException());
    EXPECT_TRUE(rejections.empty());
}

TEST_F(PromiseTest, ModuleErrorAfterAwaitIsAnExceptionOnly) {
    ctx->evalModule("await Promise.resolve();\n"
                    "throw new Error('module failed');\n",
                    "main.js");

    EXPECT_TRUE(ctx->hasException());
    EXPECT_TRUE(rejections.empty());
}

TEST_F(PromiseTest, ImportedModuleErrorIsAnExceptionOnly) {
    ctx->evalModule("import './dep.js';", "main.js",
        [](std::string_view path) -> std::optional<std::string> {
            if (path.ends_with("dep.js")) return "throw new Error('dependency failed');";
            return std::nullopt;
        });

    EXPECT_TRUE(ctx->hasException());
    EXPECT_TRUE(rejections.empty());
}

TEST_F(PromiseTest, ModuleErrorDoesNotHideAnotherRejection) {
    ctx->evalModule("Promise.reject(new Error('lost'));\n"
                    "throw new Error('module failed');\n",
                    "main.js");

    ASSERT_TRUE(ctx->hasException());
    EXPECT_NE(ctx->getExceptionMessage().find("module failed"), std::string::npos);
    ASSERT_EQ(rejections.size(), 1u);
    EXPECT_NE(rejections[0].find("lost"), std::string::npos) << rejections[0];
}

TEST_F(PromiseTest, AsyncFunctionErrorInModuleIsReported) {
    ctx->evalModule("async function main() {\n"
                    "    throw new Error('async failed');\n"
                    "}\n"
                    "main();\n",
                    "main.js");

    EXPECT_FALSE(ctx->hasException()) << ctx->getExceptionMessage();
    ASSERT_EQ(rejections.size(), 1u);
    EXPECT_NE(rejections[0].find("async failed"), std::string::npos) << rejections[0];
}

TEST_F(PromiseTest, ModuleErrorAfterWaitingIsReported) {
    // The module is still waiting when evalModule() returns, so its error
    // cannot be that call's exception
    ctx->evalModule("await new Promise(resolve => { globalThis.release = resolve; });\n"
                    "throw new Error('failed later');\n",
                    "main.js");
    EXPECT_FALSE(ctx->hasException()) << ctx->getExceptionMessage();
    EXPECT_TRUE(rejections.empty());

    ctx->eval("release();");
    EXPECT_FALSE(ctx->hasException()) << ctx->getExceptionMessage();
    ASSERT_EQ(rejections.size(), 1u);
    EXPECT_NE(rejections[0].find("failed later"), std::string::npos) << rejections[0];
}

TEST_F(PromiseTest, ModuleErrorDoesNotHideARejectionWithTheSameReason) {
    // The promise is rejected with the very value the module then throws
    ctx->evalModule("const error = new Error('shared');\n"
                    "Promise.reject(error);\n"
                    "throw error;\n",
                    "main.js");

    ASSERT_TRUE(ctx->hasException());
    EXPECT_NE(ctx->getExceptionMessage().find("shared"), std::string::npos);
    ASSERT_EQ(rejections.size(), 1u);
    EXPECT_NE(rejections[0].find("shared"), std::string::npos) << rejections[0];
}

TEST_F(PromiseTest, ModuleErrorAfterAwaitDoesNotHideARejectionWithTheSameReason) {
    ctx->evalModule("const error = new Error('shared');\n"
                    "await Promise.resolve();\n"
                    "Promise.reject(error);\n"
                    "throw error;\n",
                    "main.js");

    ASSERT_TRUE(ctx->hasException());
    ASSERT_EQ(rejections.size(), 1u);
    EXPECT_NE(rejections[0].find("shared"), std::string::npos) << rejections[0];
}

TEST_F(PromiseTest, ModuleErrorAfterAnAsyncImportIsAnExceptionOnly) {
    // The module's body runs once the import has finished waiting
    ctx->evalModule("import './dep.js';\n"
                    "throw new Error('module failed');\n",
                    "main.js",
        [](std::string_view path) -> std::optional<std::string> {
            if (path.ends_with("dep.js")) return "await Promise.resolve();";
            return std::nullopt;
        });

    EXPECT_TRUE(ctx->hasException());
    EXPECT_TRUE(rejections.empty());
}

TEST_F(PromiseTest, PrimitiveModuleErrorDoesNotHideARejectionWithTheSameReason) {
    ctx->evalModule("Promise.reject('same');\n"
                    "throw 'same';\n",
                    "main.js");

    ASSERT_TRUE(ctx->hasException());
    ASSERT_EQ(rejections.size(), 1u);
    EXPECT_NE(rejections[0].find("same"), std::string::npos) << rejections[0];
}

// ============================================================================
// More than one context
// ============================================================================

TEST(PromiseContextsTest, RejectionIsReportedToItsOwnContext) {
    auto engine = createEngine();
    std::vector<std::string> first, second;

    auto ctx1 = engine->createContext();
    ctx1->setUnhandledRejectionHandler([&](const std::string& message) { first.push_back(message); });
    auto ctx2 = engine->createContext();
    ctx2->setUnhandledRejectionHandler([&](const std::string& message) { second.push_back(message); });

    ctx1->eval("Promise.reject(new Error('lost in the first'));", "first.js");
    EXPECT_EQ(first.size(), 1u);
    EXPECT_TRUE(second.empty());

    ctx2->eval("Promise.reject(new Error('lost in the second'));", "second.js");
    EXPECT_EQ(first.size(), 1u);
    EXPECT_EQ(second.size(), 1u);
}

TEST(PromiseContextsTest, RejectionIsReportedAfterALaterContextIsDestroyed) {
    auto engine = createEngine();
    std::vector<std::string> rejections;

    auto ctx = engine->createContext();
    ctx->setUnhandledRejectionHandler([&](const std::string& message) { rejections.push_back(message); });
    engine->createContext().reset();

    ctx->eval("Promise.reject(new Error('lost'));", "main.js");
    EXPECT_EQ(rejections.size(), 1u);
}

#endif // !JSENGINE_JSC
