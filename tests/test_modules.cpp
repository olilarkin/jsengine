/// Module tests: evaluating ES modules, imports, and errors raised while a
/// module is loaded or run

#include <gtest/gtest.h>
#include <jsengine/jsengine.h>

#include <optional>
#include <string>
#include <string_view>

using namespace jsengine;

namespace {

/// A loader for a single importable module, "dep.js"
ModuleLoader loaderFor(std::string depSource) {
    return [depSource = std::move(depSource)](std::string_view path) -> std::optional<std::string> {
        if (path.ends_with("dep.js")) {
            return depSource;
        }
        return std::nullopt;
    };
}

} // namespace

// ============================================================================
// Evaluation
// ============================================================================

TEST(ModuleTest, EvaluatesModule) {
    auto engine = createEngine();
    auto ctx = engine->createContext();

    ctx->evalModule("globalThis.answer = 6 * 7;", "main.js");
    EXPECT_FALSE(ctx->hasException());
    EXPECT_EQ(ctx->getGlobal("answer").toNumber(), 42.0);
}

// ============================================================================
// Errors
// ============================================================================

TEST(ModuleTest, TopLevelErrorSetsException) {
    auto engine = createEngine();
    auto ctx = engine->createContext();

    ctx->evalModule("globalThis.reached = 1;\n"
                    "throw new Error('module failed');\n"
                    "globalThis.reached = 2;\n",
                    "main.js");
    ASSERT_TRUE(ctx->hasException());

    std::string msg = ctx->getExceptionMessage();
    EXPECT_NE(msg.find("module failed"), std::string::npos) << msg;

    // The module ran up to the error, and the context is usable afterwards
    ctx->clearException();
    EXPECT_EQ(ctx->getGlobal("reached").toNumber(), 1.0);
    EXPECT_EQ(ctx->eval("1 + 1").toNumber(), 2.0);
    EXPECT_FALSE(ctx->hasException());
}

TEST(ModuleTest, TopLevelTypeErrorSetsException) {
    auto engine = createEngine();
    auto ctx = engine->createContext();

    ctx->evalModule("const nothing = null;\nnothing.property;\n", "main.js");
    ASSERT_TRUE(ctx->hasException());
    EXPECT_FALSE(ctx->getExceptionMessage().empty());
}

// The JavaScriptCore backend has no ES module support: it evaluates a module
// as a script, where `import` and a top-level `await` are syntax errors.
#ifndef JSENGINE_JSC

TEST(ModuleTest, TopLevelErrorNamesTheFile) {
    auto engine = createEngine();
    auto ctx = engine->createContext();

    ctx->evalModule("throw new Error('module failed');", "main.js");
    ASSERT_TRUE(ctx->hasException());

    std::string msg = ctx->getExceptionMessage();
    EXPECT_NE(msg.find("main.js"), std::string::npos) << msg;
}

TEST(ModuleTest, ImportsModule) {
    auto engine = createEngine();
    auto ctx = engine->createContext();

    ctx->evalModule("import { value } from './dep.js';\n"
                    "globalThis.result = value * 2;\n",
                    "main.js", loaderFor("export const value = 5;"));
    EXPECT_FALSE(ctx->hasException()) << ctx->getExceptionMessage();
    EXPECT_EQ(ctx->getGlobal("result").toNumber(), 10.0);
}

TEST(ModuleTest, ImportsModuleWhenThereIsAnotherContext) {
    auto engine = createEngine();
    auto ctx = engine->createContext();
    auto other = engine->createContext();

    ctx->evalModule("import { value } from './dep.js';\n"
                    "globalThis.result = value * 2;\n",
                    "main.js", loaderFor("export const value = 5;"));
    EXPECT_FALSE(ctx->hasException()) << ctx->getExceptionMessage();
    EXPECT_EQ(ctx->getGlobal("result").toNumber(), 10.0);
}

TEST(ModuleTest, ImportedModuleErrorSetsException) {
    auto engine = createEngine();
    auto ctx = engine->createContext();

    ctx->evalModule("import './dep.js';\n"
                    "globalThis.mainRan = true;\n",
                    "main.js", loaderFor("throw new Error('dependency failed');"));
    ASSERT_TRUE(ctx->hasException());

    std::string msg = ctx->getExceptionMessage();
    EXPECT_NE(msg.find("dependency failed"), std::string::npos) << msg;

    ctx->clearException();
    EXPECT_TRUE(ctx->getGlobal("mainRan").isUndefined());
}

TEST(ModuleTest, ImportedModuleSyntaxErrorSetsException) {
    auto engine = createEngine();
    auto ctx = engine->createContext();

    ctx->evalModule("import './dep.js';", "main.js", loaderFor("this is not valid javascript"));
    ASSERT_TRUE(ctx->hasException());
    EXPECT_FALSE(ctx->getExceptionMessage().empty());
}

TEST(ModuleTest, MissingImportSetsException) {
    auto engine = createEngine();
    auto ctx = engine->createContext();

    ctx->evalModule("import './missing.js';\n"
                    "globalThis.mainRan = true;\n",
                    "main.js", loaderFor("export const value = 5;"));
    ASSERT_TRUE(ctx->hasException());

    std::string msg = ctx->getExceptionMessage();
    EXPECT_NE(msg.find("missing.js"), std::string::npos) << msg;

    ctx->clearException();
    EXPECT_TRUE(ctx->getGlobal("mainRan").isUndefined());
}

TEST(ModuleTest, ErrorAfterAwaitSetsException) {
    auto engine = createEngine();
    auto ctx = engine->createContext();

    ctx->evalModule("await Promise.resolve();\n"
                    "globalThis.resumed = true;\n"
                    "throw new Error('failed after await');\n",
                    "main.js");
    ASSERT_TRUE(ctx->hasException());

    std::string msg = ctx->getExceptionMessage();
    EXPECT_NE(msg.find("failed after await"), std::string::npos) << msg;

    ctx->clearException();
    EXPECT_TRUE(ctx->getGlobal("resumed").toBoolean());
}

TEST(ModuleTest, AwaitWithoutErrorLeavesNoException) {
    auto engine = createEngine();
    auto ctx = engine->createContext();

    ctx->evalModule("globalThis.value = await Promise.resolve(7);", "main.js");
    EXPECT_FALSE(ctx->hasException()) << ctx->getExceptionMessage();
    EXPECT_EQ(ctx->getGlobal("value").toNumber(), 7.0);
}

#endif // !JSENGINE_JSC
