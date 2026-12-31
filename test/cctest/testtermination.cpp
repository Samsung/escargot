/*
 * Copyright (c) 2026-present Samsung Electronics Co., Ltd
 *
 *  This library is free software; you can redistribute it and/or
 *  modify it under the terms of the GNU Lesser General Public
 *  License as published by the Free Software Foundation; either
 *  version 2.1 of the License, or (at your option) any later version.
 *
 *  This library is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 *  Lesser General Public License for more details.
 *
 *  You should have received a copy of the GNU Lesser General Public
 *  License along with this library; if not, write to the Free Software
 *  Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301
 *  USA
 */

#include "api/EscargotPublic.h"

#include <atomic>
#include <chrono>
#include <string>
#include <thread>

#include "gtest/gtest.h"

using namespace Escargot;

static Evaluator::EvaluatorResult run(ContextRef* context, const char* source)
{
    auto script = context->scriptParser()->initializeScript(StringRef::createFromUTF8(source, strlen(source)), StringRef::createFromASCII("termination.js"), false);
    if (!script.isSuccessful()) {
        ADD_FAILURE() << script.parseErrorMessage->toStdUTF8String();
        return Evaluator::EvaluatorResult();
    }
    return Evaluator::execute(context, [](ExecutionStateRef* state, ScriptRef* script) -> ValueRef* { return script->execute(state); }, script.script.get());
}

static std::string evaluate(ContextRef* context, const char* source)
{
    return run(context, source).resultOrErrorToString(context)->toStdUTF8String();
}

static std::thread requestSoon(VMInstanceRef* instance)
{
    return std::thread([instance] {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        instance->requestTermination();
    });
}

static const char recursion[] = "(function depth(n) { return n ? depth(n - 1) + 1 : 0; })(500)";
static const char overflow[] = "(function() { try { (function f() { return f() + 1; })(); } catch (e) { return e.name; } })()";

TEST(Termination, StopsScriptThatNeverEnds)
{
    static const char* const sources[] = {
        "while (true) { }",
        "for (;;) { }",
        "do { } while (true);",
        "for (;;) { continue; }",
        "outer: for (;;) { for (const key in { a: 1 }) continue outer; }",
        "(function() { let i = 0; while (i < 1) { if (i) break; } })()",
        "outer: for (;;) { for (;;) { try { continue outer; } finally { } } }",
        "for (;;) { try { continue; } finally { } }",
        "for (;;) { try { throw 1; } catch (e) { continue; } }",
        "for (;;) { let a = 1; (() => a)(); continue; }",
        "while (true) { let a = 1; const f = () => a; continue; }",
        "for (;;) { switch (1) { case 1: continue; } }",
        // the iterator is native code and the body only continues
        "const set = new Set([1]); for (const x of set) { set.delete(x); set.add(x); continue; }",
        "const endless = { [Symbol.iterator]() { return { next() { return { done: false } }, return() { handled = true; return {}; } }; } };"
        "for (const x of endless) { }",
        "(function*() { yield* (function*() { for (;;) yield 1; })(); })().forEach(() => { });",
        "function* one() { yield 1; } function* all() { for (;;) yield* one(); } for (const x of all()) { }",
        // neither catch nor finally sees it
        "for (;;) { try { for (;;) { } } catch (e) { handled = true; } finally { handled = true; } }",
        "(function f() { try { f(); } catch (e) { f(); } finally { f(); } })()",
        "[1].forEach(() => { for (;;) { } });",
        "new Promise(() => { for (;;) { } });",
        "Array.from({ length: 1e9 }, () => 1);",
        "JSON.stringify({ toJSON() { for (;;) { } } });",
        "`${{ toString() { for (;;) { } } }}`",
        "new Proxy({ }, { get() { for (;;) { } } }).a;",
        "eval('for (;;) { }');",
        "new Function('for (;;) { }')();",
#if defined(ENABLE_TCO)
        // Tail calls reuse their frame, so they never overflow the stack.
        "'use strict'; (function f() { return f(); })()",
        "'use strict'; function a() { return b(); } function b() { return a(); } a();",
        "'use strict'; const o = { f() { return o.f(); } }; o.f();",
        "'use strict'; (function f(n) { try { return n; } finally { return f(n + 1); } })(0)",
#endif
    };
    for (const char* source : sources) {
        SCOPED_TRACE(source);
        auto instance = VMInstanceRef::create();
        instance->enableTermination();
        auto context = ContextRef::create(instance.get());
        evaluate(context.get(), "var handled = false");

        auto thread = requestSoon(instance.get());
        auto result = run(context.get(), source);
        thread.join();
        EXPECT_FALSE(result.isSuccessful());
        EXPECT_TRUE(instance->isTerminationRequested());
        ASSERT_TRUE(result.error.hasValue());
        EXPECT_TRUE(result.error->isUndefined());

        // Nothing runs until the embedder allows it.
        EXPECT_FALSE(run(context.get(), "for (let i = 0; i < 1; i++) { }").isSuccessful());
        EXPECT_FALSE(run(context.get(), recursion).isSuccessful());
        instance->cancelTermination();
        EXPECT_EQ(evaluate(context.get(), "handled"), "false");
        EXPECT_EQ(evaluate(context.get(), recursion), "500");
        EXPECT_EQ(evaluate(context.get(), overflow), "RangeError");
        EXPECT_EQ(evaluate(context.get(), "let sum = 0; for (const x of [1, 2, 3]) sum += x; sum"), "6");
    }
}

TEST(Termination, StopsJobsThatNeverEnd)
{
    auto instance = VMInstanceRef::create();
    instance->enableTermination();
    auto context = ContextRef::create(instance.get());
    ASSERT_TRUE(run(context.get(), "(function again() { Promise.resolve().then(again); })()").isSuccessful());
    ASSERT_TRUE(run(context.get(), "(async () => { for (;;) await 0; })()").isSuccessful());
    auto thread = requestSoon(instance.get());
    while (instance->hasPendingJob() && !instance->isTerminationRequested()) {
        instance->executePendingJob();
    }
    thread.join();
    EXPECT_TRUE(instance->isTerminationRequested());
    EXPECT_FALSE(instance->executePendingJob().isSuccessful());
}

TEST(Termination, LeavesOtherVMsOfTheThreadAlone)
{
    auto stopped = VMInstanceRef::create();
    stopped->enableTermination();
    auto stoppedContext = ContextRef::create(stopped.get());
    auto other = VMInstanceRef::create();
    auto otherContext = ContextRef::create(other.get());

    stopped->requestTermination();
    EXPECT_EQ(evaluate(otherContext.get(), recursion), "500");
    EXPECT_EQ(evaluate(otherContext.get(), overflow), "RangeError");
    EXPECT_FALSE(other->isTerminationRequested());
    // The other VM has restored the limit of the stack, but this one still stops.
    EXPECT_FALSE(run(stoppedContext.get(), recursion).isSuccessful());
    EXPECT_EQ(evaluate(otherContext.get(), recursion), "500");
}

// Native code sees that the script it ran has failed, and usually throws.
TEST(Termination, IsNotCaughtAfterNativeCodeThrows)
{
    auto instance = VMInstanceRef::create();
    instance->enableTermination();
    auto context = ContextRef::create(instance.get());
    Evaluator::execute(context.get(), [](ExecutionStateRef* state) -> ValueRef* {
        FunctionObjectRef::NativeFunctionInfo info(AtomicStringRef::emptyAtomicString(), [](ExecutionStateRef* state, ValueRef*, size_t, ValueRef**, bool) -> ValueRef* {
            state->context()->vmInstance()->requestTermination();
            state->throwException(ValueRef::create(1));
            return ValueRef::createUndefined(); }, 0, true, false);
        state->context()->globalObject()->set(state, StringRef::createFromASCII("stop"), FunctionObjectRef::create(state, info));
        return ValueRef::createUndefined();
    });
    EXPECT_FALSE(run(context.get(), "var handled = false; try { stop(); } catch (e) { handled = true; } finally { handled = true; }").isSuccessful());
    instance->cancelTermination();
    EXPECT_EQ(evaluate(context.get(), "handled"), "false");
}

TEST(Termination, StopsWithoutTheLimitOfTheStack)
{
    auto instance = VMInstanceRef::create();
    instance->enableTermination();
    auto context = ContextRef::create(instance.get());
    instance->requestTermination();
    auto result = Evaluator::execute(context.get(), [](ExecutionStateRef* state) -> ValueRef* {
        {
            StackOverflowDisabler disabler(state);
        }
        state->checkStackOverflow();
        return ValueRef::createUndefined();
    });
    EXPECT_FALSE(result.isSuccessful());
}

TEST(Termination, KeepsTheParserFromOverflowingTheStack)
{
    auto instance = VMInstanceRef::create();
    instance->enableTermination();
    auto context = ContextRef::create(instance.get());
    std::string nested(200000, '(');
    instance->requestTermination();
    auto script = context->scriptParser()->initializeScript(StringRef::createFromASCII(nested.data(), nested.size()), StringRef::createFromASCII("nested.js"), false);
    EXPECT_FALSE(script.isSuccessful());
    // A script that fits is still compiled.
    const char source[] = "(function f(a) { return (a + 1) * 2; })(1)";
    EXPECT_TRUE(context->scriptParser()->initializeScript(StringRef::createFromASCII(source), StringRef::createFromASCII("fits.js"), false).isSuccessful());
}

TEST(Termination, ConvertsToStringWithoutException)
{
    auto instance = VMInstanceRef::create();
    instance->enableTermination();
    auto context = ContextRef::create(instance.get());
    auto result = run(context.get(), "throw { toString() { for (;;) { } } };");
    ASSERT_FALSE(result.isSuccessful());
    instance->requestTermination();
    EXPECT_NE(result.resultOrErrorToString(context.get()), nullptr);
}

TEST(Termination, RestoresLoops)
{
    auto instance = VMInstanceRef::create();
    instance->enableTermination();
    auto context = ContextRef::create(instance.get());
    const char loops[] = "loops(4)";
    evaluate(context.get(), "function loops(n) { let s = 0; for (let i = 0; i < n; i++) s += i; let w = 0; while (w < n) w++; let d = 0; do { d++; } while (d < n); for (const x of [1, 2]) s += x; return [s, w, d].join(); }"
                            "function forever() { for (;;) { } }");
    EXPECT_EQ(evaluate(context.get(), loops), "9,4,4");
    for (int i = 0; i < 3; i++) {
        auto thread = requestSoon(instance.get());
        EXPECT_FALSE(run(context.get(), "forever()").isSuccessful());
        thread.join();
        // compiled while termination is requested
        EXPECT_FALSE(run(context.get(), "for (;;) { }").isSuccessful());
        // a second request must not take the redirected target for the original
        instance->requestTermination();
        instance->cancelTermination();
        EXPECT_EQ(evaluate(context.get(), loops), "9,4,4");
    }
}

// A redirected jump throws no value of the script, whatever its registers hold.
TEST(Termination, DoesNotReportAnError)
{
    static const char* const sources[] = {
        "(function() { while (true) { } })()",
        "(function() { const error = new Error(); while (true) { } })()",
        "(function(error) { let i = 0; do { i++; } while (error); })(new Error())",
        "new Error(); while (true) { }",
    };
    static int reported;
    reported = 0;
    auto instance = VMInstanceRef::create();
    instance->enableTermination();
    instance->registerErrorThrowCallback([](ExecutionStateRef*, ErrorObjectRef*) { reported++; });
    auto context = ContextRef::create(instance.get());
    for (const char* source : sources) {
        SCOPED_TRACE(source);
        auto thread = requestSoon(instance.get());
        EXPECT_FALSE(run(context.get(), source).isSuccessful());
        thread.join();
        instance->cancelTermination();
        EXPECT_EQ(reported, 0);
    }
    EXPECT_FALSE(run(context.get(), "throw new Error()").isSuccessful());
    EXPECT_EQ(reported, 1);
}

// Requests race with the compilation and the collection of code.
TEST(Termination, RacesWithCompilationAndCollection)
{
    auto instance = VMInstanceRef::create();
    instance->enableTermination();
    auto context = ContextRef::create(instance.get());
    std::atomic<bool> done(false);
    std::thread thread([&] {
        // Scripts end between some of the requests, however slow the build is.
        for (int i = 0; !done; i++) {
            instance->requestTermination();
            std::this_thread::sleep_for(std::chrono::microseconds(100 * (i % 64)));
        }
    });
    int completed = 0;
    for (int i = 0; i < 3000; i++) {
        std::string source = "(function() { let s = " + std::to_string(i) + "; for (let i = 0; i < 9; i++) s++; do { s++; } while (s % 7); return s; })()";
        completed += run(context.get(), source.data()).isSuccessful();
        if (i % 50 == 0) {
            Memory::gc();
        }
        instance->cancelTermination();
    }
    done = true;
    thread.join();
    instance->cancelTermination();
    EXPECT_GT(completed, 0);
    EXPECT_EQ(evaluate(context.get(), "let s = 0; for (let i = 0; i < 5; i++) s += i; s"), "10");
}
