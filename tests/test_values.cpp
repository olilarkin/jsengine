/// Step 1.2 & 1.3 Tests: Value Creation, Conversion, and Object Properties

#include <gtest/gtest.h>
#include <jsengine/jsengine.h>
#include <cmath>

using namespace jsengine;

class ValueTest : public ::testing::Test {
protected:
    void SetUp() override {
        engine = createEngine();
        ctx = engine->createContext();
    }

    std::unique_ptr<Engine> engine;
    std::unique_ptr<Context> ctx;
};

// ============================================================================
// Value Creation Tests
// ============================================================================

TEST_F(ValueTest, CreateUndefined) {
    Value v = ctx->undefined();
    EXPECT_TRUE(v.isUndefined());
    EXPECT_FALSE(v.isNull());
    EXPECT_FALSE(v.isNumber());
    EXPECT_FALSE(v.isString());
    EXPECT_FALSE(v.isObject());
}

TEST_F(ValueTest, CreateNull) {
    Value v = ctx->null();
    EXPECT_TRUE(v.isNull());
    EXPECT_FALSE(v.isUndefined());
    EXPECT_TRUE(v.isNullOrUndefined());
}

TEST_F(ValueTest, CreateBoolean) {
    Value t = ctx->boolean(true);
    Value f = ctx->boolean(false);

    EXPECT_TRUE(t.isBoolean());
    EXPECT_TRUE(f.isBoolean());
    EXPECT_TRUE(t.toBoolean());
    EXPECT_FALSE(f.toBoolean());
}

TEST_F(ValueTest, CreateNumber) {
    Value v = ctx->number(42.5);
    EXPECT_TRUE(v.isNumber());
    EXPECT_EQ(v.toNumber(), 42.5);
}

TEST_F(ValueTest, CreateNumberInteger) {
    Value v = ctx->number(100);
    EXPECT_TRUE(v.isNumber());
    EXPECT_EQ(v.toNumber(), 100.0);
    EXPECT_EQ(v.toInt32(), 100);
}

TEST_F(ValueTest, CreateNumberNegative) {
    Value v = ctx->number(-123.456);
    EXPECT_TRUE(v.isNumber());
    EXPECT_DOUBLE_EQ(v.toNumber(), -123.456);
}

TEST_F(ValueTest, CreateNumberNaN) {
    Value v = ctx->number(std::nan(""));
    EXPECT_TRUE(v.isNumber());
    EXPECT_TRUE(std::isnan(v.toNumber()));
}

TEST_F(ValueTest, CreateNumberInfinity) {
    Value v = ctx->number(std::numeric_limits<double>::infinity());
    EXPECT_TRUE(v.isNumber());
    EXPECT_TRUE(std::isinf(v.toNumber()));
}

TEST_F(ValueTest, CreateString) {
    Value v = ctx->string("hello world");
    EXPECT_TRUE(v.isString());
    EXPECT_EQ(v.toString(), "hello world");
}

TEST_F(ValueTest, CreateStringEmpty) {
    Value v = ctx->string("");
    EXPECT_TRUE(v.isString());
    EXPECT_EQ(v.toString(), "");
}

TEST_F(ValueTest, CreateStringUnicode) {
    Value v = ctx->string("Hello 世界 🌍");
    EXPECT_TRUE(v.isString());
    EXPECT_EQ(v.toString(), "Hello 世界 🌍");
}

TEST_F(ValueTest, CreateObject) {
    Value v = ctx->object();
    EXPECT_TRUE(v.isObject());
    EXPECT_FALSE(v.isArray());
    EXPECT_FALSE(v.isFunction());
}

TEST_F(ValueTest, CreateArray) {
    Value v = ctx->array();
    EXPECT_TRUE(v.isArray());
    EXPECT_TRUE(v.isObject());  // Arrays are objects
    EXPECT_EQ(v.length(), 0u);
}

// ============================================================================
// Value Conversion Tests
// ============================================================================

TEST_F(ValueTest, NumberToString) {
    Value v = ctx->number(42);
    EXPECT_EQ(v.toString(), "42");
}

TEST_F(ValueTest, StringToNumber) {
    Value v = ctx->string("42");
    EXPECT_EQ(v.toNumber(), 42.0);
}

TEST_F(ValueTest, StringToNumberInvalid) {
    Value v = ctx->string("not a number");
    EXPECT_TRUE(std::isnan(v.toNumber()));
}

TEST_F(ValueTest, BooleanToNumber) {
    EXPECT_EQ(ctx->boolean(true).toNumber(), 1.0);
    EXPECT_EQ(ctx->boolean(false).toNumber(), 0.0);
}

TEST_F(ValueTest, NumberToBoolean) {
    EXPECT_TRUE(ctx->number(1).toBoolean());
    EXPECT_TRUE(ctx->number(-1).toBoolean());
    EXPECT_FALSE(ctx->number(0).toBoolean());
}

TEST_F(ValueTest, StringToBoolean) {
    EXPECT_TRUE(ctx->string("hello").toBoolean());
    EXPECT_FALSE(ctx->string("").toBoolean());
}

TEST_F(ValueTest, NullToBoolean) {
    EXPECT_FALSE(ctx->null().toBoolean());
}

TEST_F(ValueTest, UndefinedToBoolean) {
    EXPECT_FALSE(ctx->undefined().toBoolean());
}

TEST_F(ValueTest, ToInt32) {
    EXPECT_EQ(ctx->number(42.9).toInt32(), 42);
    EXPECT_EQ(ctx->number(-42.9).toInt32(), -42);
}

TEST_F(ValueTest, IntegersWrapAsInJavaScript) {
    for (const char* number : {"0", "-0", "1.9", "-1.9", "2147483647", "2147483648", "-2147483648",
                               "-2147483649", "4294967295", "4294967296", "-4294967295", "1e10",
                               "-1e10", "1e300", "NaN", "Infinity", "-Infinity"}) {
        const std::string expr = "(" + std::string(number) + ")";
        Value value = ctx->eval(expr);
        EXPECT_EQ(value.toInt32(), ctx->eval(expr + " | 0").toNumber()) << number;
        EXPECT_EQ(value.toUint32(), ctx->eval(expr + " >>> 0").toNumber()) << number;
    }
}

TEST_F(ValueTest, ToUint32) {
    EXPECT_EQ(ctx->number(42.9).toUint32(), 42u);
    // Negative numbers wrap around
    EXPECT_EQ(ctx->number(-1).toUint32(), 4294967295u);
}

// ============================================================================
// Object Property Tests
// ============================================================================

TEST_F(ValueTest, SetGetProperty) {
    Value obj = ctx->object();
    obj.setProperty("foo", ctx->number(42));

    Value foo = obj.getProperty("foo");
    EXPECT_TRUE(foo.isNumber());
    EXPECT_EQ(foo.toNumber(), 42.0);
}

TEST_F(ValueTest, HasProperty) {
    Value obj = ctx->object();
    EXPECT_FALSE(obj.hasProperty("foo"));

    obj.setProperty("foo", ctx->number(1));
    EXPECT_TRUE(obj.hasProperty("foo"));
}

TEST_F(ValueTest, NestedProperty) {
    Value inner = ctx->object();
    inner.setProperty("value", ctx->number(123));

    Value outer = ctx->object();
    outer.setProperty("inner", inner);

    Value retrieved = outer.getProperty("inner");
    EXPECT_TRUE(retrieved.isObject());
    EXPECT_EQ(retrieved.getProperty("value").toNumber(), 123.0);
}

TEST_F(ValueTest, ArrayIndexAccess) {
    Value arr = ctx->array();
    arr.setProperty(0u, ctx->string("first"));
    arr.setProperty(1u, ctx->string("second"));
    arr.setProperty(2u, ctx->string("third"));

    EXPECT_EQ(arr.length(), 3u);
    EXPECT_EQ(arr.getProperty(0u).toString(), "first");
    EXPECT_EQ(arr.getProperty(1u).toString(), "second");
    EXPECT_EQ(arr.getProperty(2u).toString(), "third");
}

TEST_F(ValueTest, SetGlobalToAnEmptyValueIsUndefined) {
    ctx->setGlobal("x", ctx->number(1));
    ctx->setGlobal("x", Value());

    EXPECT_FALSE(ctx->hasException());
    EXPECT_EQ(ctx->eval("typeof x + ('x' in globalThis)").toString(), "undefinedtrue");
}

// A script decides what its getters and setters do, so one that throws must
// not bring the host down: its error is the exception.

TEST_F(ValueTest, GetterThatThrows) {
    Value obj = ctx->eval("({ get a() { throw new Error('getter failed'); },"
                          "   get 0() { throw new Error('getter failed'); } })");
    ASSERT_TRUE(obj.isObject());

    for (bool byIndex : {false, true}) {
        Value result = byIndex ? obj.getProperty(0u) : obj.getProperty("a");
        EXPECT_TRUE(ctx->hasException());
        EXPECT_NE(ctx->getExceptionMessage().find("getter failed"), std::string::npos);

        // The result can be used like any other
        EXPECT_TRUE(result.isUndefined());
        Value copy = result;
        EXPECT_EQ(copy.toString(), "undefined");
    }

    EXPECT_EQ(ctx->eval("1 + 1").toNumber(), 2.0);
}

TEST_F(ValueTest, SetterThatThrows) {
    Value obj = ctx->eval("({ set a(v) { throw new Error('setter failed'); },"
                          "   set 0(v) { throw new Error('setter failed'); } })");
    ASSERT_TRUE(obj.isObject());

    for (bool byIndex : {false, true}) {
        if (byIndex) {
            obj.setProperty(0u, ctx->number(1));
        } else {
            obj.setProperty("a", ctx->number(1));
        }
        EXPECT_TRUE(ctx->hasException());
        EXPECT_NE(ctx->getExceptionMessage().find("setter failed"), std::string::npos);
    }

    EXPECT_EQ(ctx->eval("1 + 1").toNumber(), 2.0);
}

TEST_F(ValueTest, GlobalWithAccessorsThatThrow) {
    ctx->eval("Object.defineProperty(globalThis, 'bad', {"
              "  get() { throw new Error('getter failed'); },"
              "  set(v) { throw new Error('setter failed'); } })");
    ASSERT_FALSE(ctx->hasException());

    Value result = ctx->getGlobal("bad");
    EXPECT_TRUE(ctx->hasException());
    EXPECT_NE(ctx->getExceptionMessage().find("getter failed"), std::string::npos);
    EXPECT_FALSE(result.isObject());

    ctx->setGlobal("bad", ctx->number(1));
    EXPECT_TRUE(ctx->hasException());
    EXPECT_NE(ctx->getExceptionMessage().find("setter failed"), std::string::npos);

    EXPECT_EQ(ctx->eval("1 + 1").toNumber(), 2.0);
}

TEST_F(ValueTest, ConversionThatThrows) {
    Value obj = ctx->eval("({ valueOf() { throw new Error('conversion failed'); },"
                          "   toString() { throw new Error('conversion failed'); } })");
    ASSERT_TRUE(obj.isObject());

    auto expectError = [&](const char* what) {
        EXPECT_TRUE(ctx->hasException()) << what;
        EXPECT_NE(ctx->getExceptionMessage().find("conversion failed"), std::string::npos) << what;
        EXPECT_FALSE(ctx->hasException()) << what;
    };
    EXPECT_EQ(obj.toNumber(), 0.0);
    expectError("toNumber");
    EXPECT_EQ(obj.toInt32(), 0);
    expectError("toInt32");
    EXPECT_EQ(obj.toUint32(), 0u);
    expectError("toUint32");
    EXPECT_EQ(obj.toString(), "");
    expectError("toString");
}

TEST_F(ValueTest, SetPropertyToAnEmptyValueIsUndefined) {
    Value obj = ctx->eval("({ a: 1, 0: 1 })");
    obj.setProperty("a", Value());
    obj.setProperty(0u, Value());

    EXPECT_FALSE(ctx->hasException());
    EXPECT_TRUE(obj.hasProperty("a"));
    EXPECT_TRUE(obj.getProperty("a").isUndefined());
    EXPECT_TRUE(obj.getProperty(0u).isUndefined());
}

TEST_F(ValueTest, ExceptionIsTheThrownValue) {
    ctx->eval("throw { code: 7 }");
    ASSERT_TRUE(ctx->hasException());
    EXPECT_EQ(ctx->getException().getProperty("code").toNumber(), 7.0);
    EXPECT_FALSE(ctx->hasException());
    EXPECT_TRUE(ctx->getException().isUndefined());

    // Even one with nothing to say
    ctx->eval("throw ''");
    EXPECT_TRUE(ctx->hasException());
    EXPECT_TRUE(ctx->getException().isString());
}

TEST_F(ValueTest, MissingProperty) {
    Value obj = ctx->object();
    Value missing = obj.getProperty("nonexistent");
    EXPECT_TRUE(missing.isUndefined());
}

// ============================================================================
// Value Lifecycle Tests
// ============================================================================

TEST_F(ValueTest, ValueCopy) {
    Value original = ctx->number(42);
    Value copy = original;

    EXPECT_TRUE(copy.isNumber());
    EXPECT_EQ(copy.toNumber(), 42.0);

    // Both should remain valid
    EXPECT_TRUE(original.isValid());
    EXPECT_TRUE(copy.isValid());
}

TEST_F(ValueTest, ValueMove) {
    Value original = ctx->number(42);
    Value moved = std::move(original);

    EXPECT_TRUE(moved.isNumber());
    EXPECT_EQ(moved.toNumber(), 42.0);
    EXPECT_FALSE(original.isValid());  // Original should be empty
}

TEST_F(ValueTest, ValueCopyAssign) {
    Value v1 = ctx->number(1);
    Value v2 = ctx->number(2);

    v1 = v2;
    EXPECT_EQ(v1.toNumber(), 2.0);
    EXPECT_EQ(v2.toNumber(), 2.0);
}

TEST_F(ValueTest, ValueMoveAssign) {
    Value v1 = ctx->number(1);
    Value v2 = ctx->number(2);

    v1 = std::move(v2);
    EXPECT_EQ(v1.toNumber(), 2.0);
    EXPECT_FALSE(v2.isValid());
}

// ============================================================================
// Round-trip Tests (C++ -> JS -> C++)
// ============================================================================

TEST_F(ValueTest, RoundTripNumber) {
    Value v = ctx->number(3.14159);
    ctx->setGlobal("testVal", v);

    Value result = ctx->eval("testVal");
    EXPECT_TRUE(result.isNumber());
    EXPECT_DOUBLE_EQ(result.toNumber(), 3.14159);
}

TEST_F(ValueTest, RoundTripString) {
    Value v = ctx->string("hello from C++");
    ctx->setGlobal("testStr", v);

    Value result = ctx->eval("testStr");
    EXPECT_TRUE(result.isString());
    EXPECT_EQ(result.toString(), "hello from C++");
}

TEST_F(ValueTest, RoundTripObject) {
    Value obj = ctx->object();
    obj.setProperty("x", ctx->number(10));
    obj.setProperty("y", ctx->number(20));
    ctx->setGlobal("testObj", obj);

    Value result = ctx->eval("testObj.x + testObj.y");
    EXPECT_EQ(result.toNumber(), 30.0);
}
