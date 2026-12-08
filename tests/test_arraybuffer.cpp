/// Step 1.6 Tests: Zero-Copy ArrayBuffer & TypedArrays

#include <gtest/gtest.h>
#include <jsengine/jsengine.h>
#include <cmath>
#include <cstring>
#include <vector>

using namespace jsengine;

class ArrayBufferTest : public ::testing::Test {
protected:
    void SetUp() override {
        engine = createEngine();
        ctx = engine->createContext();
    }

    std::unique_ptr<Engine> engine;
    std::unique_ptr<Context> ctx;
};

// ============================================================================
// ArrayBuffer Creation Tests
// ============================================================================

TEST_F(ArrayBufferTest, CreateArrayBufferCopy) {
    std::vector<uint8_t> data = {1, 2, 3, 4, 5};

    Value ab = ctx->newArrayBuffer(data.data(), data.size());
    EXPECT_TRUE(ab.isArrayBuffer());
    EXPECT_TRUE(ab.isObject());

    size_t size = 0;
    uint8_t* ptr = static_cast<uint8_t*>(ab.getArrayBufferData(&size));

    ASSERT_NE(ptr, nullptr);
    EXPECT_EQ(size, 5u);

    // Data should be copied, not the same pointer
    EXPECT_NE(ptr, data.data());

    // But values should match
    EXPECT_EQ(ptr[0], 1);
    EXPECT_EQ(ptr[1], 2);
    EXPECT_EQ(ptr[2], 3);
    EXPECT_EQ(ptr[3], 4);
    EXPECT_EQ(ptr[4], 5);
}

TEST_F(ArrayBufferTest, CreateArrayBufferExternal) {
    std::vector<uint8_t> data = {10, 20, 30, 40, 50};

    Value ab = ctx->newArrayBufferExternal(data.data(), data.size());
    EXPECT_TRUE(ab.isArrayBuffer());

    size_t size = 0;
    uint8_t* ptr = static_cast<uint8_t*>(ab.getArrayBufferData(&size));

    ASSERT_NE(ptr, nullptr);
    EXPECT_EQ(size, 5u);

    // Should be the SAME pointer (zero-copy)
    EXPECT_EQ(ptr, data.data());
}

// ============================================================================
// Zero-Copy Modification Tests
// ============================================================================

TEST_F(ArrayBufferTest, ModifyExternalFromCpp) {
    std::vector<uint8_t> data = {0, 0, 0, 0};

    Value ab = ctx->newArrayBufferExternal(data.data(), data.size());
    ctx->setGlobal("buffer", ab);

    // Modify from C++
    data[0] = 42;
    data[1] = 84;

    // Read from JS
    Value result = ctx->eval(R"(
        var view = new Uint8Array(buffer);
        view[0] + view[1]
    )");

    ASSERT_FALSE(ctx->hasException()) << ctx->getExceptionMessage();
    EXPECT_EQ(result.toNumber(), 126.0);  // 42 + 84
}

TEST_F(ArrayBufferTest, ModifyExternalFromJS) {
    std::vector<uint8_t> data = {0, 0, 0, 0};

    Value ab = ctx->newArrayBufferExternal(data.data(), data.size());
    ctx->setGlobal("buffer", ab);

    // Modify from JS
    ctx->eval(R"(
        var view = new Uint8Array(buffer);
        view[0] = 100;
        view[1] = 200;
    )");

    ASSERT_FALSE(ctx->hasException());

    // C++ sees the changes
    EXPECT_EQ(data[0], 100);
    EXPECT_EQ(data[1], 200);
}

// ============================================================================
// Free Callback Tests
// ============================================================================

TEST_F(ArrayBufferTest, FreeCallbackCalled) {
    bool freedCalled = false;
    uint8_t* allocatedData = new uint8_t[10]{1, 2, 3, 4, 5, 6, 7, 8, 9, 10};

    {
        auto localEngine = createEngine();
        auto localCtx = localEngine->createContext();

        Value ab = localCtx->newArrayBufferExternal(allocatedData, 10,
            [&freedCalled, allocatedData](void* ptr, size_t size) {
                freedCalled = true;
                delete[] static_cast<uint8_t*>(ptr);
            });

        // ArrayBuffer goes out of scope, context gets destroyed
    }

    // After context destruction and GC, callback should be called
    EXPECT_TRUE(freedCalled);
}

// ============================================================================
// Float32Array Tests
// ============================================================================

TEST_F(ArrayBufferTest, CreateFloat32Array) {
    std::vector<float> data = {1.5f, 2.5f, 3.5f, 4.5f};

    Value arr = ctx->newFloat32Array(data.data(), data.size());
    EXPECT_TRUE(arr.isObject());

    ctx->setGlobal("floatArray", arr);

    Value result = ctx->eval(R"(
        floatArray[0] + floatArray[1] + floatArray[2] + floatArray[3]
    )");

    ASSERT_FALSE(ctx->hasException()) << ctx->getExceptionMessage();
    EXPECT_FLOAT_EQ(static_cast<float>(result.toNumber()), 12.0f);
}

TEST_F(ArrayBufferTest, Float32ArrayZeroCopy) {
    std::vector<float> data = {0.0f, 0.0f, 0.0f, 0.0f};

    Value arr = ctx->newFloat32Array(data.data(), data.size());
    ctx->setGlobal("floatArray", arr);

    // Modify from C++
    data[0] = 1.0f;
    data[1] = 2.0f;

    // Should see in JS
    Value result = ctx->eval("floatArray[0] + floatArray[1]");
    ASSERT_FALSE(ctx->hasException());
    EXPECT_FLOAT_EQ(static_cast<float>(result.toNumber()), 3.0f);

    // Modify from JS
    ctx->eval("floatArray[2] = 10.5; floatArray[3] = 20.5");
    ASSERT_FALSE(ctx->hasException());

    // Should see in C++
    EXPECT_FLOAT_EQ(data[2], 10.5f);
    EXPECT_FLOAT_EQ(data[3], 20.5f);
}

// ============================================================================
// ArrayBuffer from JS Tests
// ============================================================================

TEST_F(ArrayBufferTest, GetDataFromJSArrayBuffer) {
    Value result = ctx->eval("new ArrayBuffer(16)");
    ASSERT_FALSE(ctx->hasException());
    EXPECT_TRUE(result.isArrayBuffer());

    size_t size = 0;
    void* data = result.getArrayBufferData(&size);

    ASSERT_NE(data, nullptr);
    EXPECT_EQ(size, 16u);
}

TEST_F(ArrayBufferTest, GetDataFromJSTypedArray) {
    Value result = ctx->eval("new Float32Array([1.0, 2.0, 3.0, 4.0])");
    ASSERT_FALSE(ctx->hasException());

    size_t size = 0;
    float* data = result.getArrayBufferData<float>(&size);

    ASSERT_NE(data, nullptr);
    EXPECT_EQ(size, 4u);

    EXPECT_FLOAT_EQ(data[0], 1.0f);
    EXPECT_FLOAT_EQ(data[1], 2.0f);
    EXPECT_FLOAT_EQ(data[2], 3.0f);
    EXPECT_FLOAT_EQ(data[3], 4.0f);
}

TEST_F(ArrayBufferTest, GetDataFromTypedArrayWithOffset) {
    // A view that starts part of the way into its buffer
    Value result = ctx->eval("new Uint8Array([10, 20, 30, 40, 50, 60]).subarray(2, 5)");
    ASSERT_FALSE(ctx->hasException());

    size_t size = 0;
    auto* data = static_cast<uint8_t*>(result.getArrayBufferData(&size));

    ASSERT_NE(data, nullptr);
    EXPECT_EQ(size, 3u);
    EXPECT_EQ(data[0], 30);
    EXPECT_EQ(data[1], 40);
    EXPECT_EQ(data[2], 50);
}

TEST_F(ArrayBufferTest, TypedArrayDataIsTheArraysOwnMemory) {
    // Small enough for an engine to keep the elements inside the array object
    Value arr = ctx->eval("globalThis.small = new Float32Array([1, 2, 3, 4]); small");
    ASSERT_FALSE(ctx->hasException());

    size_t size = 0;
    float* data = arr.getArrayBufferData<float>(&size);
    ASSERT_NE(data, nullptr);
    ASSERT_EQ(size, 4u);

    // What is written through the pointer is what the script reads...
    data[2] = 42.0f;
    EXPECT_DOUBLE_EQ(ctx->eval("small[2]").toNumber(), 42.0);

    // ...and what the script writes is there behind the pointer
    ctx->eval("small[3] = 7.5");
    ASSERT_FALSE(ctx->hasException());
    EXPECT_FLOAT_EQ(data[3], 7.5f);
    EXPECT_EQ(arr.getArrayBufferData<float>(), data);
}

TEST_F(ArrayBufferTest, GetDataLeavesNoExceptionPending) {
    // Asking a value for its data is not an error, whatever the value is
    Value arr = ctx->eval("new Float32Array(4)");
    Value object = ctx->eval("({})");
    ASSERT_FALSE(ctx->hasException());

    EXPECT_NE(arr.getArrayBufferData(), nullptr);
    EXPECT_FALSE(ctx->hasException());

    size_t size = 1;
    EXPECT_EQ(object.getArrayBufferData(&size), nullptr);
    EXPECT_EQ(size, 0u);
    EXPECT_FALSE(ctx->hasException());
}

TEST_F(ArrayBufferTest, TypedArrayWithItsBufferPropertyReplaced) {
    // A script can give an array a `buffer` property of its own. An engine may
    // then find the array's bytes or not, but must not point outside a buffer.
    Value result = ctx->eval(R"(
        var arr = new Uint8Array([1, 2, 3, 4, 5, 6, 7, 8]);
        Object.defineProperty(arr, 'buffer', { value: new ArrayBuffer(2) });
        arr
    )");
    ASSERT_FALSE(ctx->hasException());

    size_t size = 0;
    auto* data = static_cast<uint8_t*>(result.getArrayBufferData(&size));
    if (data) {
        ASSERT_EQ(size, 8u);
        for (size_t i = 0; i < size; ++i) EXPECT_EQ(data[i], i + 1);
    } else {
        EXPECT_EQ(size, 0u);
    }
}

// ============================================================================
// Large Buffer Tests
// ============================================================================

TEST_F(ArrayBufferTest, LargeArrayBuffer) {
    const size_t SIZE = 1024 * 1024;  // 1MB
    std::vector<uint8_t> data(SIZE);

    // Fill with pattern
    for (size_t i = 0; i < SIZE; i++) {
        data[i] = static_cast<uint8_t>(i % 256);
    }

    Value ab = ctx->newArrayBufferExternal(data.data(), data.size());
    ctx->setGlobal("largeBuffer", ab);

    // Verify a few values from JS
    Value result = ctx->eval(R"(
        var view = new Uint8Array(largeBuffer);
        view[0] + view[255] + view[256]
    )");

    ASSERT_FALSE(ctx->hasException());
    // view[0] = 0, view[255] = 255, view[256] = 0
    EXPECT_EQ(result.toNumber(), 255.0);
}

TEST_F(ArrayBufferTest, LargeFloat32Array) {
    const size_t COUNT = 1024 * 1024;  // 1M floats
    std::vector<float> data(COUNT);

    // Fill with sequential values
    for (size_t i = 0; i < COUNT; i++) {
        data[i] = static_cast<float>(i);
    }

    Value arr = ctx->newFloat32Array(data.data(), data.size());
    ctx->setGlobal("largeFloats", arr);

    // Sum first 100 elements in JS
    Value result = ctx->eval(R"(
        var sum = 0;
        for (var i = 0; i < 100; i++) {
            sum += largeFloats[i];
        }
        sum
    )");

    ASSERT_FALSE(ctx->hasException());
    // Sum of 0..99 = 99 * 100 / 2 = 4950
    EXPECT_FLOAT_EQ(static_cast<float>(result.toNumber()), 4950.0f);
}

// ============================================================================
// Audio/Visualization Use Case Tests
// ============================================================================

TEST_F(ArrayBufferTest, AudioBufferSimulation) {
    // Simulate an audio buffer that gets updated each frame
    const size_t BUFFER_SIZE = 512;
    std::vector<float> audioBuffer(BUFFER_SIZE);

    // Fill with sine wave
    for (size_t i = 0; i < BUFFER_SIZE; i++) {
        audioBuffer[i] = std::sin(static_cast<float>(i) / BUFFER_SIZE * 3.14159f * 2);
    }

    Value arr = ctx->newFloat32Array(audioBuffer.data(), audioBuffer.size());
    ctx->setGlobal("audioData", arr);

    // JS can read the data for visualization
    Value result = ctx->eval(R"(
        // Find max value
        var max = 0;
        for (var i = 0; i < audioData.length; i++) {
            var abs = Math.abs(audioData[i]);
            if (abs > max) max = abs;
        }
        max
    )");

    ASSERT_FALSE(ctx->hasException());
    // Max of sine wave should be ~1.0
    EXPECT_NEAR(result.toNumber(), 1.0, 0.01);

    // Update from C++ side (simulate next audio frame)
    for (size_t i = 0; i < BUFFER_SIZE; i++) {
        audioBuffer[i] *= 0.5f;  // Fade out
    }

    // JS sees the update without any copy
    Value result2 = ctx->eval(R"(
        var max = 0;
        for (var i = 0; i < audioData.length; i++) {
            var abs = Math.abs(audioData[i]);
            if (abs > max) max = abs;
        }
        max
    )");

    ASSERT_FALSE(ctx->hasException());
    EXPECT_NEAR(result2.toNumber(), 0.5, 0.01);
}
