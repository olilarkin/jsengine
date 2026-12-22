/// Tests that Values free what they allocate as they go, not only when their
/// context is destroyed

#include <gtest/gtest.h>
#include <jsengine/jsengine.h>
#include <atomic>
#include <cstdlib>
#include <new>
#include <string>

// Counts the C++ allocations that have not been freed
static std::atomic<long> g_liveAllocations{0};

void* operator new(std::size_t size) {
    void* p = std::malloc(size ? size : 1);
    if (!p) throw std::bad_alloc();
    g_liveAllocations++;
    return p;
}

void operator delete(void* p) noexcept {
    if (!p) return;
    g_liveAllocations--;
    std::free(p);
}

void operator delete(void* p, std::size_t) noexcept { operator delete(p); }

using namespace jsengine;

class MemoryTest : public ::testing::Test {
protected:
    void SetUp() override {
        engine = createEngine();
        ctx = engine->createContext();
    }

    /// How many more allocations are live after `work` than before it. A leak
    /// is at least one for each of its kCount steps. An engine can allocate a
    /// few things of its own meanwhile, so the tests allow for some.
    template <typename Work>
    long growth(Work work) {
        const long before = g_liveAllocations;
        work();
        return g_liveAllocations - before;
    }

    static constexpr int kCount = 10000;
    static constexpr long kAllowed = kCount / 10;

    std::unique_ptr<Engine> engine;
    std::unique_ptr<Context> ctx;
};

TEST_F(MemoryTest, CreatedValuesAreFreed) {
    EXPECT_LT(growth([&] {
        for (int i = 0; i < kCount; i++) Value v = ctx->number(i);
    }), kAllowed);
}

TEST_F(MemoryTest, CopiedValuesAreFreed) {
    Value original = ctx->number(1);
    EXPECT_LT(growth([&] {
        for (int i = 0; i < kCount; i++) Value copy(original);
    }), kAllowed);
}

TEST_F(MemoryTest, AssignedOverValuesAreFreed) {
    Value original = ctx->number(1);
    Value copied;
    Value moved;
    EXPECT_LT(growth([&] {
        for (int i = 0; i < kCount; i++) copied = original;
    }), kAllowed);
    EXPECT_LT(growth([&] {
        for (int i = 0; i < kCount; i++) moved = ctx->number(i);
    }), kAllowed);
}

TEST_F(MemoryTest, ValuesOfNativeCallsAreFreed) {
    ctx->setGlobal("f", ctx->function("f", [](Context&, Value, std::span<const Value> args) {
        return args[0];
    }));
    const std::string code = "for (let i = 0; i < " + std::to_string(kCount) + "; i++) f(i)";
    EXPECT_LT(growth([&] { ctx->eval(code); }), kAllowed);
    EXPECT_FALSE(ctx->hasException()) << ctx->getExceptionMessage();
}

TEST_F(MemoryTest, ErrorsThrownByNativeFunctionsAreFreed) {
    ctx->setGlobal("fail", ctx->function("fail", [](Context& c, Value, std::span<const Value>) {
        return c.throwError("native failure");
    }));
    const std::string code =
        "for (let i = 0; i < " + std::to_string(kCount) + "; i++) { try { fail() } catch (e) {} }";
    EXPECT_LT(growth([&] { ctx->eval(code); }), kAllowed);
}
