#include <jsengine/jsengine.h>

#include <cstdlib>
#include <iostream>
#include <span>
#include <string_view>

namespace {

jsengine::Value evalOrExit(jsengine::Context& ctx, std::string_view code, const char* filename) {
    jsengine::Value result = ctx.eval(code, filename);
    if (ctx.hasException()) {
        std::cerr << filename << ": " << ctx.getExceptionMessage() << '\n';
        std::exit(1);
    }
    return result;
}

} // namespace

int main() {
    auto engine = jsengine::createEngine();
    auto ctx = engine->createContext();

    std::cout << "jsengine demo" << '\n';
    std::cout << "backend: " << engine->name() << "\n\n";

    jsengine::Value print = ctx->function(
        "print",
        [](jsengine::Context& c, jsengine::Value thisVal, std::span<const jsengine::Value> args) {
            (void)thisVal;
            for (size_t i = 0; i < args.size(); ++i) {
                if (i > 0) {
                    std::cout << ' ';
                }
                std::cout << args[i].toString();
            }
            std::cout << '\n';
            return c.undefined();
        });
    ctx->setGlobal("print", print);

    jsengine::Value lastValue = evalOrExit(*ctx, R"JS(
        function fibonacci(count) {
            const values = [];
            let a = 0;
            let b = 1;

            for (let i = 0; i < count; ++i) {
                values.push(a);
                const next = a + b;
                a = b;
                b = next;
            }

            return values;
        }

        const count = 12;
        const values = fibonacci(count);
        const sum = values.reduce((total, value) => total + value, 0);

        print(`fibonacci(${count})`);
        print(values.join(" "));
        print(`sum: ${sum}`);

        values[values.length - 1];
    )JS", "fibonacci.js");

    std::cout << "last: " << lastValue.toNumber() << '\n';
    engine->gc();
    return 0;
}
