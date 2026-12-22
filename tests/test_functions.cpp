/// Step 1.4 Tests: Native Functions

#include <gtest/gtest.h>
#include <jsengine/jsengine.h>
#include <cmath>
#include <stdexcept>

using namespace jsengine;

class FunctionTest : public ::testing::Test {
protected:
    void SetUp() override {
        engine = createEngine();
        ctx = engine->createContext();
    }

    std::unique_ptr<Engine> engine;
    std::unique_ptr<Context> ctx;
};

// ============================================================================
// Basic Function Tests
// ============================================================================

TEST_F(FunctionTest, CreateFunction) {
    Value fn = ctx->function("myFunc", [this](Context& c, Value thisVal, std::span<const Value> args) {
        return ctx->number(42);
    });

    EXPECT_TRUE(fn.isFunction());
}

TEST_F(FunctionTest, CallFunctionFromJS) {
    Value fn = ctx->function("add", [this](Context& c, Value thisVal, std::span<const Value> args) {
        if (args.size() < 2) return ctx->undefined();
        double a = args[0].toNumber();
        double b = args[1].toNumber();
        return ctx->number(a + b);
    });

    ctx->setGlobal("add", fn);

    Value result = ctx->eval("add(3, 4)");
    ASSERT_FALSE(ctx->hasException());
    EXPECT_EQ(result.toNumber(), 7.0);
}

TEST_F(FunctionTest, CallFunctionNoArgs) {
    Value fn = ctx->function("getPI", [this](Context& c, Value thisVal, std::span<const Value> args) {
        return ctx->number(3.14159);
    });

    ctx->setGlobal("getPI", fn);

    Value result = ctx->eval("getPI()");
    ASSERT_FALSE(ctx->hasException());
    EXPECT_DOUBLE_EQ(result.toNumber(), 3.14159);
}

TEST_F(FunctionTest, FunctionReturnsString) {
    Value fn = ctx->function("greet", [this](Context& c, Value thisVal, std::span<const Value> args) {
        if (args.empty()) return ctx->string("Hello, stranger!");
        std::string name = args[0].toString();
        return ctx->string("Hello, " + name + "!");
    });

    ctx->setGlobal("greet", fn);

    Value result = ctx->eval("greet('World')");
    ASSERT_FALSE(ctx->hasException());
    EXPECT_EQ(result.toString(), "Hello, World!");
}

TEST_F(FunctionTest, FunctionReturnsObject) {
    Value fn = ctx->function("makePoint", [this](Context& c, Value thisVal, std::span<const Value> args) {
        double x = args.size() > 0 ? args[0].toNumber() : 0;
        double y = args.size() > 1 ? args[1].toNumber() : 0;

        Value point = ctx->object();
        point.setProperty("x", ctx->number(x));
        point.setProperty("y", ctx->number(y));
        return point;
    });

    ctx->setGlobal("makePoint", fn);

    Value result = ctx->eval("var p = makePoint(10, 20); p.x + p.y");
    ASSERT_FALSE(ctx->hasException());
    EXPECT_EQ(result.toNumber(), 30.0);
}

TEST_F(FunctionTest, FunctionReturnsArray) {
    Value fn = ctx->function("range", [this](Context& c, Value thisVal, std::span<const Value> args) {
        int n = args.size() > 0 ? args[0].toInt32() : 0;

        Value arr = ctx->array();
        for (int i = 0; i < n; i++) {
            arr.setProperty(static_cast<uint32_t>(i), ctx->number(i));
        }
        return arr;
    });

    ctx->setGlobal("range", fn);

    Value result = ctx->eval("range(5).reduce((a, b) => a + b, 0)");
    ASSERT_FALSE(ctx->hasException());
    EXPECT_EQ(result.toNumber(), 10.0);  // 0+1+2+3+4
}

// ============================================================================
// Argument Handling Tests
// ============================================================================

TEST_F(FunctionTest, AccessArguments) {
    std::vector<double> capturedArgs;

    Value fn = ctx->function("capture", [&capturedArgs, this](Context& c, Value thisVal, std::span<const Value> args) {
        for (const auto& arg : args) {
            capturedArgs.push_back(arg.toNumber());
        }
        return ctx->undefined();
    });

    ctx->setGlobal("capture", fn);
    ctx->eval("capture(1, 2, 3, 4, 5)");

    ASSERT_EQ(capturedArgs.size(), 5u);
    EXPECT_EQ(capturedArgs[0], 1.0);
    EXPECT_EQ(capturedArgs[1], 2.0);
    EXPECT_EQ(capturedArgs[2], 3.0);
    EXPECT_EQ(capturedArgs[3], 4.0);
    EXPECT_EQ(capturedArgs[4], 5.0);
}

TEST_F(FunctionTest, MixedArgumentTypes) {
    Value fn = ctx->function("describe", [this](Context& c, Value thisVal, std::span<const Value> args) {
        if (args.size() < 3) return ctx->string("not enough args");

        std::string result;
        result += "num=" + std::to_string(args[0].toNumber());
        result += ", str=" + args[1].toString();
        result += ", bool=" + std::string(args[2].toBoolean() ? "true" : "false");
        return ctx->string(result);
    });

    ctx->setGlobal("describe", fn);

    Value result = ctx->eval("describe(42, 'hello', true)");
    ASSERT_FALSE(ctx->hasException());
    EXPECT_EQ(result.toString(), "num=42.000000, str=hello, bool=true");
}

// ============================================================================
// This Binding Tests
// ============================================================================

TEST_F(FunctionTest, ThisBinding) {
    Value fn = ctx->function("getX", [this](Context& c, Value thisVal, std::span<const Value> args) {
        if (!thisVal.isObject()) return ctx->undefined();
        return thisVal.getProperty("x");
    });

    ctx->setGlobal("getX", fn);

    Value result = ctx->eval(R"(
        var obj = { x: 42 };
        getX.call(obj)
    )");

    ASSERT_FALSE(ctx->hasException());
    EXPECT_EQ(result.toNumber(), 42.0);
}

TEST_F(FunctionTest, ThisAsMethod) {
    Value fn = ctx->function("doubleX", [this](Context& c, Value thisVal, std::span<const Value> args) {
        if (!thisVal.isObject()) return ctx->undefined();
        double x = thisVal.getProperty("x").toNumber();
        return ctx->number(x * 2);
    });

    ctx->setGlobal("doubleX", fn);

    Value result = ctx->eval(R"(
        var obj = { x: 21, double: doubleX };
        obj.double()
    )");

    ASSERT_FALSE(ctx->hasException());
    EXPECT_EQ(result.toNumber(), 42.0);
}

// ============================================================================
// Return Value Tests
// ============================================================================

TEST_F(FunctionTest, ReturnUndefined) {
    Value fn = ctx->function("noop", [this](Context& c, Value thisVal, std::span<const Value> args) {
        return ctx->undefined();
    });

    ctx->setGlobal("noop", fn);

    Value result = ctx->eval("noop()");
    ASSERT_FALSE(ctx->hasException());
    EXPECT_TRUE(result.isUndefined());
}

TEST_F(FunctionTest, ReturnNull) {
    Value fn = ctx->function("getNull", [this](Context& c, Value thisVal, std::span<const Value> args) {
        return ctx->null();
    });

    ctx->setGlobal("getNull", fn);

    Value result = ctx->eval("getNull()");
    ASSERT_FALSE(ctx->hasException());
    EXPECT_TRUE(result.isNull());
}

TEST_F(FunctionTest, ReturnBoolean) {
    Value fn = ctx->function("isPositive", [this](Context& c, Value thisVal, std::span<const Value> args) {
        if (args.empty()) return ctx->boolean(false);
        return ctx->boolean(args[0].toNumber() > 0);
    });

    ctx->setGlobal("isPositive", fn);

    EXPECT_TRUE(ctx->eval("isPositive(1)").toBoolean());
    EXPECT_FALSE(ctx->eval("isPositive(-1)").toBoolean());
    EXPECT_FALSE(ctx->eval("isPositive(0)").toBoolean());
}

// ============================================================================
// Error Handling Tests
// ============================================================================

TEST_F(FunctionTest, ThrowFromNativeFunction) {
    Value fn = ctx->function("throwError", [this](Context& c, Value thisVal, std::span<const Value> args) {
        return ctx->throwError("Something went wrong!");
    });

    ctx->setGlobal("throwError", fn);

    ctx->eval("throwError()");
    EXPECT_TRUE(ctx->hasException());

    std::string msg = ctx->getExceptionMessage();
    EXPECT_NE(msg.find("Something went wrong!"), std::string::npos);
}

TEST_F(FunctionTest, ThrowTypeError) {
    Value fn = ctx->function("requireNumber", [this](Context& c, Value thisVal, std::span<const Value> args) {
        if (args.empty() || !args[0].isNumber()) {
            return ctx->throwTypeError("Expected a number");
        }
        return args[0];
    });

    ctx->setGlobal("requireNumber", fn);

    ctx->eval("requireNumber('not a number')");
    EXPECT_TRUE(ctx->hasException());

    std::string msg = ctx->getExceptionMessage();
    EXPECT_NE(msg.find("Expected a number"), std::string::npos);
}

TEST_F(FunctionTest, ScriptCanCatchNativeError) {
    ctx->setGlobal("fail", ctx->function("fail", [](Context& c, Value, std::span<const Value>) {
        return c.throwTypeError("native failure");
    }));

    Value result = ctx->eval(R"(
        let caught = 'nothing';
        try { fail(); } catch (e) { caught = (e instanceof TypeError) + ':' + e.message; }
        caught
    )");
    EXPECT_EQ(result.toString(), "true:native failure");
}

TEST_F(FunctionTest, CaughtNativeErrorLeavesNoException) {
    ctx->setGlobal("fail", ctx->function("fail", [](Context& c, Value, std::span<const Value>) {
        return c.throwError("native failure");
    }));

    ctx->eval("try { fail(); } catch (e) {}");
    EXPECT_FALSE(ctx->hasException()) << ctx->getExceptionMessage();
}

TEST_F(FunctionTest, CppExceptionIsThrownIntoTheScript) {
    ctx->setGlobal("fail", ctx->function("fail", [](Context&, Value, std::span<const Value> args) -> Value {
        if (args.empty()) throw 42;
        throw std::runtime_error("C++ failure");
    }));

    Value result = ctx->eval(
        "let r = []; try { fail(1); } catch (e) { r.push(e instanceof Error, e.name, e.message); }"
        "try { fail(); } catch (e) { r.push(e instanceof Error); } r.join()");
    EXPECT_EQ(result.toString(), "true,Error,C++ failure,true");
    EXPECT_FALSE(ctx->hasException()) << ctx->getExceptionMessage();

    ctx->eval("fail(1)");
    EXPECT_NE(ctx->getExceptionMessage().find("C++ failure"), std::string::npos);
}

TEST_F(FunctionTest, NativeErrorIsThrownWhateverIsReturned) {
    ctx->setGlobal("fail", ctx->function("fail", [](Context& c, Value, std::span<const Value>) {
        c.throwError("native failure");
        return c.number(1);
    }));

    EXPECT_EQ(ctx->eval("let r = 'none'; try { fail(); } catch (e) { r = e.message; } r").toString(),
              "native failure");
    EXPECT_FALSE(ctx->hasException());
}

TEST_F(FunctionTest, ErrorOfANestedCallIsThrownUnlessCleared) {
    ctx->setGlobal("run", ctx->function("run", [](Context& c, Value, std::span<const Value> args) {
        args[0].call();
        if (args[1].toBoolean()) c.clearException();
        return c.string("returned");
    }));

    // The script catches the very value that was thrown
    EXPECT_EQ(ctx->eval("const error = new Error('mine'); const fail = () => { throw error; };"
                        "let r; try { r = run(fail, false); } catch (e) { r = e === error; } String(r)")
                  .toString(), "true");
    EXPECT_FALSE(ctx->hasException());

    EXPECT_EQ(ctx->eval("run(fail, true)").toString(), "returned");
    EXPECT_FALSE(ctx->hasException());
}

TEST_F(FunctionTest, EarlierExceptionIsNotThrownByAFunction) {
    ctx->setGlobal("ok", ctx->function("ok", [](Context& c, Value, std::span<const Value>) {
        return c.string("fine");
    }));
    Value fn = ctx->getGlobal("ok");

    ctx->throwError("earlier");
    EXPECT_EQ(fn.call().toString(), "fine");
    EXPECT_TRUE(ctx->hasException());
    EXPECT_NE(ctx->getExceptionMessage().find("earlier"), std::string::npos);
}

TEST_F(FunctionTest, NativeErrorStopsTheScript) {
    ctx->setGlobal("fail", ctx->function("fail", [](Context& c, Value, std::span<const Value>) {
        return c.throwError("native failure");
    }));

    ctx->eval("globalThis.reached = false; fail(); globalThis.reached = true;");
    EXPECT_TRUE(ctx->hasException());
    EXPECT_NE(ctx->getExceptionMessage().find("native failure"), std::string::npos);
    EXPECT_FALSE(ctx->getGlobal("reached").toBoolean());
}

TEST_F(FunctionTest, NativeErrorFromDirectCallSetsException) {
    Value fn = ctx->function("fail", [](Context& c, Value, std::span<const Value>) {
        return c.throwError("native failure");
    });

    fn.call();
    EXPECT_TRUE(ctx->hasException());
    EXPECT_NE(ctx->getExceptionMessage().find("native failure"), std::string::npos);
}

TEST_F(FunctionTest, ErrorCaughtInANestedEvaluationIsNotThrownByTheOuterFunction) {
    ctx->setGlobal("fail", ctx->function("fail", [](Context& c, Value, std::span<const Value>) {
        return c.throwError("inner failure");
    }));
    ctx->setGlobal("outer", ctx->function("outer", [](Context& c, Value, std::span<const Value>) {
        return c.eval("try { fail(); } catch (e) {} 'fine'");
    }));

    Value result = ctx->eval("let r; try { r = outer(); } catch (e) { r = 'threw'; } r");
    EXPECT_EQ(result.toString(), "fine");
}

// ============================================================================
// Callback/Closure Tests
// ============================================================================

TEST_F(FunctionTest, ClosureCapture) {
    int counter = 0;

    Value fn = ctx->function("increment", [&counter, this](Context& c, Value thisVal, std::span<const Value> args) {
        counter++;
        return ctx->number(counter);
    });

    ctx->setGlobal("increment", fn);

    EXPECT_EQ(ctx->eval("increment()").toNumber(), 1.0);
    EXPECT_EQ(ctx->eval("increment()").toNumber(), 2.0);
    EXPECT_EQ(ctx->eval("increment()").toNumber(), 3.0);
    EXPECT_EQ(counter, 3);
}

TEST_F(FunctionTest, FunctionMayHoldAValue) {
    // The function, and the value it holds, go when the context does
    Value held = ctx->string("held");
    ctx->setGlobal("getHeld", ctx->function("getHeld",
        [held](Context&, Value, std::span<const Value>) { return held; }));

    EXPECT_EQ(ctx->eval("getHeld()").toString(), "held");
}

TEST_F(FunctionTest, CallFunctionDirectly) {
    Value fn = ctx->function("square", [this](Context& c, Value thisVal, std::span<const Value> args) {
        if (args.empty()) return ctx->number(0);
        double x = args[0].toNumber();
        return ctx->number(x * x);
    });

    // Call directly from C++
    std::vector<Value> args = { ctx->number(5) };
    Value result = fn.call(args);

    ASSERT_FALSE(ctx->hasException());
    EXPECT_EQ(result.toNumber(), 25.0);
}

// ============================================================================
// More than one context
// ============================================================================

TEST(FunctionContextsTest, FunctionIsCalledWithItsOwnContext) {
    auto engine = createEngine();
    auto ctx1 = engine->createContext();
    auto ctx2 = engine->createContext();

    Context* calledWith = nullptr;
    auto record = [&](Context& c, Value, std::span<const Value>) {
        calledWith = &c;
        return c.number(1);
    };
    ctx1->setGlobal("record", ctx1->function("record", record));
    ctx2->setGlobal("record", ctx2->function("record", record));

    ctx1->eval("record()");
    ASSERT_FALSE(ctx1->hasException()) << ctx1->getExceptionMessage();
    EXPECT_EQ(calledWith, ctx1.get());

    ctx2->eval("record()");
    ASSERT_FALSE(ctx2->hasException()) << ctx2->getExceptionMessage();
    EXPECT_EQ(calledWith, ctx2.get());
}

TEST(FunctionContextsTest, FunctionIsCalledAfterALaterContextIsDestroyed) {
    auto engine = createEngine();
    auto ctx = engine->createContext();
    engine->createContext().reset();

    bool called = false;
    ctx->setGlobal("record", ctx->function("record", [&](Context& c, Value, std::span<const Value>) {
        called = true;
        return c.undefined();
    }));

    ctx->eval("record()");
    EXPECT_FALSE(ctx->hasException()) << ctx->getExceptionMessage();
    EXPECT_TRUE(called);
}
