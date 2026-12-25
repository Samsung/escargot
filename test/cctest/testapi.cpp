/*
 * Copyright (c) 2017-present Samsung Electronics Co., Ltd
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

using namespace Escargot;

#include "gtest/gtest.h"
#include "gc/gc_mark.h"
#include "gc/gc_disclaim.h"
#if defined(ENABLE_RUNTIME_ICU_BINDER)
#include "RuntimeICUBinder.h"
#endif

#if defined(ESCARGOT_TEST_V8_COMPAT)
#include "cppgc/custom-space.h"
#include "cppgc/persistent.h"
#include "v8-cppgc.h"
#include "v8-fast-api-calls.h"
#include "v8-metrics.h"
#include "v8-profiler.h"
#include "v8.h"
#include "libplatform/libplatform.h"
#include "libplatform/v8-tracing.h"
#include <atomic>
#include <cstring>
#include <future>
#include <set>
#include <sstream>
#include <optional>
#endif

#include <algorithm>
#include <vector>
#if defined(ENABLE_THREADING)
#include <chrono>
#include <thread>
#endif
#if defined(__linux__)
#include <sys/resource.h>
#endif

static bool stringEndsWith(const std::string& str, const std::string& suffix)
{
    return str.size() >= suffix.size() && 0 == str.compare(str.size() - suffix.size(), suffix.size(), suffix);
}

static const char32_t offsetsFromUTF8[6] = { 0x00000000UL, 0x00003080UL, 0x000E2080UL, 0x03C82080UL, static_cast<char32_t>(0xFA082080UL), static_cast<char32_t>(0x82082080UL) };

char32_t readUTF8Sequence(const char*& sequence, bool& valid, int& charlen)
{
    unsigned length;
    const char sch = *sequence;
    valid = true;
    if ((sch & 0x80) == 0)
        length = 1;
    else {
        unsigned char ch2 = static_cast<unsigned char>(*(sequence + 1));
        if ((sch & 0xE0) == 0xC0
            && (ch2 & 0xC0) == 0x80)
            length = 2;
        else {
            unsigned char ch3 = static_cast<unsigned char>(*(sequence + 2));
            if ((sch & 0xF0) == 0xE0
                && (ch2 & 0xC0) == 0x80
                && (ch3 & 0xC0) == 0x80)
                length = 3;
            else {
                unsigned char ch4 = static_cast<unsigned char>(*(sequence + 3));
                if ((sch & 0xF8) == 0xF0
                    && (ch2 & 0xC0) == 0x80
                    && (ch3 & 0xC0) == 0x80
                    && (ch4 & 0xC0) == 0x80)
                    length = 4;
                else {
                    valid = false;
                    sequence++;
                    return -1;
                }
            }
        }
    }

    charlen = length;
    char32_t ch = 0;
    switch (length) {
    case 4:
        ch += static_cast<unsigned char>(*sequence++);
        ch <<= 6; // Fall through.
    case 3:
        ch += static_cast<unsigned char>(*sequence++);
        ch <<= 6; // Fall through.
    case 2:
        ch += static_cast<unsigned char>(*sequence++);
        ch <<= 6; // Fall through.
    case 1:
        ch += static_cast<unsigned char>(*sequence++);
    }
    return ch - offsetsFromUTF8[length - 1];
}

static std::string evalScript(ContextRef* context, StringRef* str, StringRef* fileName, bool isModule)
{
    if (stringEndsWith(fileName->toStdUTF8String(), "mjs")) {
        isModule = isModule || true;
    }

    auto scriptInitializeResult = context->scriptParser()->initializeScript(str, fileName, isModule);
    if (!scriptInitializeResult.script) {
        std::string result("Script parsing error: ");
        switch (scriptInitializeResult.parseErrorCode) {
        case Escargot::ErrorObjectRef::Code::SyntaxError:
            result += "SyntaxError";
            break;
        case Escargot::ErrorObjectRef::Code::EvalError:
            result += "EvalError";
            break;
        case Escargot::ErrorObjectRef::Code::RangeError:
            result += "RangeError";
            break;
        case Escargot::ErrorObjectRef::Code::ReferenceError:
            result += "ReferenceError";
            break;
        case Escargot::ErrorObjectRef::Code::TypeError:
            result += "TypeError";
            break;
        case Escargot::ErrorObjectRef::Code::URIError:
            result += "URIError";
            break;
        default:
            break;
        }
        char str[256];
        snprintf(str, sizeof(str), ": %s\n", scriptInitializeResult.parseErrorMessage->toStdUTF8String().data());
        result += str;
        return result;
    }

    std::string result;
    auto evalResult = Evaluator::execute(context, [](ExecutionStateRef* state, ScriptRef* script) -> ValueRef* { return script->execute(state); }, scriptInitializeResult.script.get());

    char strBuf[256];
    if (!evalResult.isSuccessful()) {
        snprintf(strBuf, sizeof(strBuf), "Uncaught %s:\n", evalResult.resultOrErrorToString(context)->toStdUTF8String().data());
        result += strBuf;
        for (size_t i = 0; i < evalResult.stackTrace.size(); i++) {
            snprintf(strBuf, sizeof(strBuf), "%s (%d:%d)\n", evalResult.stackTrace[i].srcName->toStdUTF8String().data(), (int)evalResult.stackTrace[i].loc.line, (int)evalResult.stackTrace[i].loc.column);
            result += strBuf;
        }
        return result;
    }

    result += evalResult.resultOrErrorToString(context)->toStdUTF8String();

    while (context->vmInstance()->hasPendingJob()) {
        context->vmInstance()->executePendingJob();
    }
    return result;
}

static ValueRef* eval(ContextRef* context, StringRef* str)
{
    auto scriptInitializeResult = context->scriptParser()->initializeScript(str, StringRef::createFromASCII("eval"), false);
    EXPECT_TRUE(scriptInitializeResult.script.hasValue());
    auto evalResult = Evaluator::execute(context, [](ExecutionStateRef* state, ScriptRef* script) -> ValueRef* { return script->execute(state); }, scriptInitializeResult.script.get());

    EXPECT_TRUE(evalResult.isSuccessful());
    return evalResult.result;
}

static OptionalRef<StringRef> builtinHelperFileRead(OptionalRef<ExecutionStateRef> state, const char* fileName, const char* builtinName)
{
    FILE* fp = fopen(fileName, "r");
    if (fp) {
        StringRef* src = StringRef::emptyString();
        std::string utf8Str;
        std::basic_string<unsigned char, std::char_traits<unsigned char>> str;
        char buf[512];
        bool hasNonLatin1Content = false;
        size_t readLen;
        while ((readLen = fread(buf, 1, sizeof buf, fp))) {
            if (!hasNonLatin1Content) {
                const char* source = buf;
                int charlen;
                bool valid;
                while (source < buf + readLen) {
                    char32_t ch = readUTF8Sequence(source, valid, charlen);
                    if (ch > 255) {
                        hasNonLatin1Content = true;
                        fseek(fp, 0, SEEK_SET);
                        break;
                    } else {
                        str += (unsigned char)ch;
                    }
                }
            } else {
                utf8Str.append(buf, readLen);
            }
        }
        fclose(fp);
        if (StringRef::isCompressibleStringEnabled()) {
            if (state) {
                if (hasNonLatin1Content) {
                    src = StringRef::createFromUTF8ToCompressibleString(state->context()->vmInstance(), utf8Str.data(), utf8Str.length());
                } else {
                    src = StringRef::createFromLatin1ToCompressibleString(state->context()->vmInstance(), str.data(), str.length());
                }
            } else {
                if (hasNonLatin1Content) {
                    src = StringRef::createFromUTF8(utf8Str.data(), utf8Str.length());
                } else {
                    src = StringRef::createFromLatin1(str.data(), str.length());
                }
            }
        } else {
            if (hasNonLatin1Content) {
                src = StringRef::createFromUTF8(utf8Str.data(), utf8Str.length());
            } else {
                src = StringRef::createFromLatin1(str.data(), str.length());
            }
        }
        return src;
    } else {
        char msg[1024];
        snprintf(msg, sizeof(msg), "GlobalObject.%s: cannot open file %s", builtinName, fileName);
        if (state) {
            state->throwException(URIErrorObjectRef::create(state.get(), StringRef::createFromUTF8(msg, strnlen(msg, sizeof msg))));
        } else {
            puts(msg);
        }
        return nullptr;
    }
}

class ShellPlatform : public PlatformRef {
public:
    virtual void markJSJobEnqueued(ContextRef* relatedContext) override
    {
        // ignore. we always check pending job after eval script
    }

    virtual void markJSJobFromAnotherThreadExists(ContextRef* relatedContext) override
    {
        // Embedders can query completion from this callback. Joining a worker
        // while holding the VM completion mutex would deadlock here.
        relatedContext->vmInstance()->hasCompletedJobFromAnotherThread();
    }

    static std::string dirnameOf(const std::string& fname)
    {
        size_t pos = fname.find_last_of("/");
        if (std::string::npos == pos) {
            pos = fname.find_last_of("\\/");
        }
        return (std::string::npos == pos)
            ? ""
            : fname.substr(0, pos);
    }

    static std::string absolutePath(const std::string& referrerPath, const std::string& src)
    {
        std::string utf8MayRelativePath = dirnameOf(referrerPath) + "/" + src;
        auto absPath = realpath(utf8MayRelativePath.data(), nullptr);
        if (!absPath) {
            return std::string();
        }
        std::string utf8AbsolutePath = absPath ? absPath : "";
        free(absPath);

        return utf8AbsolutePath;
    }

    static std::string absolutePath(const std::string& src)
    {
        auto absPath = realpath(src.data(), nullptr);
        if (!absPath) {
            return std::string();
        }
        std::string utf8AbsolutePath = absPath;
        free(absPath);

        return utf8AbsolutePath;
    }

    std::vector<std::tuple<std::string /* abs path */, ContextRef*, PersistentRefHolder<ScriptRef>>> loadedModules;
    virtual LoadModuleResult onLoadModule(ContextRef* relatedContext, ScriptRef* whereRequestFrom, StringRef* moduleSrc, ModuleType type) override
    {
        std::string referrerPath = whereRequestFrom ? whereRequestFrom->src()->toStdUTF8String() : std::string();

        for (size_t i = 0; i < loadedModules.size(); i++) {
            if (std::get<2>(loadedModules[i]) == whereRequestFrom) {
                referrerPath = std::get<0>(loadedModules[i]);
                break;
            }
        }

        std::string src = moduleSrc->toStdUTF8String();
        std::string absPath = whereRequestFrom ? absolutePath(referrerPath, src) : absolutePath(src);
        if (absPath.length() == 0) {
            std::string s = "Error reading : " + moduleSrc->toStdUTF8String();
            return LoadModuleResult(ErrorObjectRef::Code::None, StringRef::createFromUTF8(s.data(), s.length()));
        }

        for (size_t i = 0; i < loadedModules.size(); i++) {
            if (std::get<0>(loadedModules[i]) == absPath && std::get<1>(loadedModules[i]) == relatedContext) {
                return LoadModuleResult(std::get<2>(loadedModules[i]));
            }
        }

        OptionalRef<StringRef> source = builtinHelperFileRead(nullptr, absPath.data(), "");
        if (!source) {
            std::string s = "Error reading : " + absPath;
            return LoadModuleResult(ErrorObjectRef::Code::None, StringRef::createFromUTF8(s.data(), s.length()));
        }

        auto parseResult = relatedContext->scriptParser()->initializeScript(source.value(), StringRef::createFromUTF8(absPath.data(), absPath.size()), true);
        if (!parseResult.isSuccessful()) {
            return LoadModuleResult(parseResult.parseErrorCode, parseResult.parseErrorMessage);
        }

        return LoadModuleResult(parseResult.script.get());
    }

    virtual void didLoadModule(ContextRef* relatedContext, OptionalRef<ScriptRef> referrer, ScriptRef* loadedModule) override
    {
        std::string path;
        if (referrer && loadedModule->src()->length() && loadedModule->src()->charAt(0) != '/') {
            path = absolutePath(referrer->src()->toStdUTF8String(), loadedModule->src()->toStdUTF8String());
        } else {
            path = absolutePath(loadedModule->src()->toStdUTF8String());
        }
        loadedModules.push_back(std::make_tuple(path, relatedContext, PersistentRefHolder<ScriptRef>(loadedModule)));
    }

    void finalizeImportMeta(ExecutionStateRef* state, ScriptRef* script, ObjectRef* importMeta) override
    {
        if (script->src()->equals(StringRef::createFromASCII(__FILE__))) {
            importMeta->defineDataProperty(state, StringRef::createFromASCII("hostValue"), ValueRef::create(42), true, true, true);
        }
    }

    virtual void hostImportModuleDynamically(ContextRef* relatedContext, ScriptRef* referrer, StringRef* src, ModuleType type, PromiseObjectRef* promise) override
    {
        LoadModuleResult loadedModuleResult = onLoadModule(relatedContext, referrer, src, type);
        notifyHostImportModuleDynamicallyResult(relatedContext, referrer, src, promise, loadedModuleResult);
    }
};

PersistentRefHolder<VMInstanceRef> g_instance;
PersistentRefHolder<ContextRef> g_context;

ValueRef* builtinPrint(ExecutionStateRef* state, ValueRef* thisValue, size_t argc, ValueRef** argv, bool isConstructCall)
{
    if (argc >= 1) {
        StringRef* printMsg;
        if (argv[0]->isSymbol()) {
            printMsg = argv[0]->asSymbol()->symbolDescriptiveString();
            puts(printMsg->toStdUTF8String().data());
            state->context()->printDebugger(printMsg);
        } else {
            printMsg = argv[0]->toString(state);
            puts(printMsg->toStdUTF8String().data());
            state->context()->printDebugger(printMsg->toString(state));
        }
    } else {
        puts("undefined");
    }
    return ValueRef::createUndefined();
}

ValueRef* builtinTestAssert(ExecutionStateRef* state, ValueRef* thisValue, size_t argc, ValueRef** argv, bool isConstructCall)
{
    if (argc >= 2) {
        EXPECT_TRUE(argv[0]->equalsTo(state, argv[1]));
    }
    return ValueRef::createUndefined();
}

PersistentRefHolder<ContextRef> createEscargotContext(VMInstanceRef* instance)
{
    PersistentRefHolder<ContextRef> context = ContextRef::create(instance);

    Evaluator::execute(context, [](ExecutionStateRef* state) -> ValueRef* {
        ContextRef* context = state->context();

        {
            FunctionObjectRef::NativeFunctionInfo nativeFunctionInfo(AtomicStringRef::create(context, "print"), builtinPrint, 1, true, false);
            FunctionObjectRef* buildFunctionObjectRef = FunctionObjectRef::create(state, nativeFunctionInfo);
            context->globalObject()->defineDataProperty(state, StringRef::createFromASCII("print"), buildFunctionObjectRef, true, true, true);
        }

        {
            FunctionObjectRef::NativeFunctionInfo nativeFunctionInfo(AtomicStringRef::create(context, "testAssert"), builtinTestAssert, 2, true, false);
            FunctionObjectRef* buildFunctionObjectRef = FunctionObjectRef::create(state, nativeFunctionInfo);
            context->globalObject()->defineDataProperty(state, StringRef::createFromASCII("testAssert"), buildFunctionObjectRef, true, true, true);
        }

        return ValueRef::createUndefined();
    });

    return context;
}

#if defined(ENABLE_NAPI)
// Defined in test/cctest/testnapi_suite.cpp: single-test CLI mode (task 2 of
// the Node-integration milestone's uncaughtException/child_process wave).
// Returns -1 if argv doesn't request it (`--napi-run <abs_test_js> [role]
// [arg...]` not found), meaning the caller should fall through to the normal
// gtest run below; otherwise it has already run exactly that one test.js and
// this is the process exit code to use. Declared here (rather than via a
// shared header) purely to keep this file buildable the same way regardless
// of ENABLE_NAPI - the only thing this translation unit needs from it is this
// one entrypoint.
namespace Escargot {
namespace Napi {
int RunNapiSingleTestCli(int argc, char** argv);
} // namespace Napi
} // namespace Escargot
#endif

int main(int argc, char* argv[])
{
    setvbuf(stderr, NULL, _IONBF, 0);
    setvbuf(stdout, NULL, _IONBF, 0);
#if defined(ENABLE_NAPI)
    int napiCliExitCode = Escargot::Napi::RunNapiSingleTestCli(argc, argv);
    if (napiCliExitCode >= 0) {
        return napiCliExitCode;
    }
#endif

    testing::InitGoogleTest(&argc, argv);

    auto* platform = new ShellPlatform();
    Globals::initialize(platform);

    Memory::setGCFrequency(24);

    g_instance = VMInstanceRef::create();
    g_context = createEscargotContext(g_instance.get());

    const int testResult = RUN_ALL_TESTS();

    // Cached scripts keep their contexts alive until the platform is deleted.
    // Release those roots before Globals::finalize() runs the final collection.
    platform->loadedModules.clear();
    g_context.release();
    g_instance.release();
    Globals::finalize();

    return testResult;
}

TEST(GlobalObject, SecurityCallbackSuppliesNamedChildProxy)
{
    auto context = createEscargotContext(g_instance.get());
    auto childContext = createEscargotContext(g_instance.get());
    eval(context.get(), StringRef::createFromASCII("Object.defineProperty(globalThis, 'child', { get() { throw new Error('target getter called'); } });"));

    auto result = Evaluator::execute(context.get(), [](ExecutionStateRef* state, ContextRef* childContext) -> ValueRef* {
        using Proxy = GlobalObjectProxyObjectRef;
        auto* child = Proxy::create(state, childContext->globalObject(), [](ExecutionStateRef*, Proxy*, GlobalObjectRef*, Proxy::AccessOperationType, OptionalRef<AtomicStringRef>) {});
        auto* proxy = Proxy::createWithSecurityCheckResult(state, state->context()->globalObject(), [](ExecutionStateRef*, Proxy* proxy, GlobalObjectRef*, Proxy::AccessOperationType op, OptionalRef<AtomicStringRef> name) -> OptionalRef<Proxy> {
            if (op == Proxy::Read && name && (name->string()->equalsWithASCIIString("child", 5) || name->string()->equalsWithASCIIString("virtualChild", 12))) {
                return static_cast<Proxy*>(proxy->extraData());
            }
            return {};
        });
        proxy->setExtraData(child);
        auto key = [state](const char* name) { return AtomicStringRef::create(state->context(), name, strlen(name))->string(); };
        EXPECT_EQ(proxy->get(state, key("child")), child);
        EXPECT_EQ(proxy->getOwnProperty(state, key("child")), child);
        EXPECT_FALSE(proxy->target()->has(state, key("virtualChild")));
        EXPECT_TRUE(proxy->has(state, key("virtualChild")));
        EXPECT_TRUE(proxy->set(state, key("ordinary"), ValueRef::create(42)));
        EXPECT_TRUE(proxy->get(state, key("ordinary"))->equalsTo(state, ValueRef::create(42)));
        EXPECT_FALSE(proxy->has(state, key("absent")));
        return ValueRef::createUndefined(); }, childContext.get());
    EXPECT_TRUE(result.isSuccessful());
}

static int g_proxyIndexReads;
static int g_proxyUnnamedReads;

TEST(GlobalObject, SecurityCallbackSeesIndexReads)
{
    auto context = createEscargotContext(g_instance.get());
    g_proxyIndexReads = g_proxyUnnamedReads = 0;

    auto result = Evaluator::execute(context.get(), [](ExecutionStateRef* state) -> ValueRef* {
        using Proxy = GlobalObjectProxyObjectRef;
        auto* proxy = Proxy::create(state, state->context()->globalObject(), [](ExecutionStateRef*, Proxy*, GlobalObjectRef*, Proxy::AccessOperationType op, OptionalRef<AtomicStringRef> name) {
            if (op == Proxy::ReadIndex) {
                EXPECT_FALSE(name.hasValue());
                g_proxyIndexReads++;
            } else if (op == Proxy::Read && !name) {
                g_proxyUnnamedReads++;
            }
        });
        proxy->get(state, ValueRef::create(0));
        proxy->getOwnProperty(state, ValueRef::create(1));
        proxy->has(state, ValueRef::create(2));
        EXPECT_EQ(g_proxyIndexReads, 3);
        EXPECT_EQ(g_proxyUnnamedReads, 0);

        // A symbol key is not an index.
        proxy->get(state, state->context()->vmInstance()->toStringTagSymbol());
        EXPECT_EQ(g_proxyIndexReads, 3);
        EXPECT_EQ(g_proxyUnnamedReads, 1);
        return ValueRef::createUndefined(); });
    EXPECT_TRUE(result.isSuccessful());
}

TEST(GlobalObject, PrototypePolicy)
{
    for (bool useProxy : { false, true }) {
        auto context = createEscargotContext(g_instance.get());
        if (useProxy) {
            auto installed = Evaluator::execute(context.get(), [](ExecutionStateRef* state) -> ValueRef* {
                auto* proxy = GlobalObjectProxyObjectRef::create(state, state->context()->globalObject(),
                                                                 [](ExecutionStateRef*, GlobalObjectProxyObjectRef*, GlobalObjectRef*, GlobalObjectProxyObjectRef::AccessOperationType, OptionalRef<AtomicStringRef>) {});
                state->context()->setGlobalObjectProxy(proxy);
                return ValueRef::createUndefined();
            });
            ASSERT_TRUE(installed.isSuccessful());
        }
        EXPECT_EQ(evalScript(context.get(), StringRef::createFromASCII("!Reflect.setPrototypeOf(Object.prototype, {}) && "
                                                                       "Reflect.setPrototypeOf(globalThis, Object.getPrototypeOf(globalThis))"),
                             StringRef::createFromASCII("global-prototype-invariants.js"), false),
                  "true");
        const char source[] = R"JS(
            (() => {
                const original = Object.getPrototypeOf(globalThis);
                const replacement = {};
                const changed = Reflect.setPrototypeOf(globalThis, replacement);
                let threw = false;
                try { globalThis.__proto__ = replacement; }
                catch (error) {
                    if (!(error instanceof TypeError)) throw error;
                    threw = true;
                }
                if (changed === threw) throw new Error('inconsistent prototype operations');
                if (Object.getPrototypeOf(globalThis) !== (changed ? replacement : original))
                    throw new Error('unexpected global prototype');
                return changed;
            })();
        )JS";
#if defined(ENABLE_MUTABLE_GLOBAL_PROTOTYPE)
        const char* expected = "true";
#else
        const char* expected = "false";
#endif
        EXPECT_EQ(evalScript(context.get(), StringRef::createFromASCII(source), StringRef::createFromASCII("global-prototype-policy.js"), false), expected);
    }
}

#if defined(ENABLE_RUNTIME_ICU_BINDER)
TEST(Evaluator, ICULoadFailuresBecomeExceptions)
{
    auto result = Evaluator::execute(g_context.get(), [](ExecutionStateRef*) -> ValueRef* {
        throw RuntimeICUBinder::LoadError("missing test dependency");
    });
    ASSERT_FALSE(result.isSuccessful());
    EXPECT_NE(result.resultOrErrorToString(g_context.get())->toStdUTF8String().find("ICU unavailable"), std::string::npos);

    auto outer = Evaluator::execute(g_context.get(), [](ExecutionStateRef* state) -> ValueRef* {
        auto nested = Evaluator::execute(state, [](ExecutionStateRef*) -> ValueRef* {
            throw RuntimeICUBinder::LoadError("nested dependency");
        });
        EXPECT_FALSE(nested.isSuccessful());
        return ValueRef::create(42);
    });
    ASSERT_TRUE(outer.isSuccessful());
    EXPECT_EQ(outer.result->asInt32(), 42);
}

TEST(Evaluator, ICUFailureIsCatchableInsideJavaScript)
{
    auto context = createEscargotContext(g_instance.get());
    auto installed = Evaluator::execute(context.get(), [](ExecutionStateRef* state) -> ValueRef* {
        FunctionObjectRef::NativeFunctionInfo info(AtomicStringRef::create(state->context(), "missingICU"), [](ExecutionStateRef*, ValueRef*, size_t, ValueRef**, bool) -> ValueRef* { throw RuntimeICUBinder::LoadError("missing native symbol"); }, 0, true, false);
        state->context()->globalObject()->defineDataProperty(state, StringRef::createFromASCII("missingICU"),
                                                             FunctionObjectRef::create(state, info), true, true, true);
        return ValueRef::createUndefined();
    });
    ASSERT_TRUE(installed.isSuccessful());
    const char source[] = R"JS(
        var finalized = false;
        var caught = false;
        try { missingICU(); }
        catch (error) {
            caught = error instanceof TypeError && error.message.includes('ICU unavailable');
        } finally { finalized = true; }
        caught && finalized;
    )JS";
    EXPECT_EQ(evalScript(context.get(), StringRef::createFromASCII(source), StringRef::createFromASCII("icu-failure.js"), false), "true");
}
#endif

TEST(IteratorObject, CloseCompletionSurvivesGC)
{
    auto context = createEscargotContext(g_instance.get());
    auto setup = Evaluator::execute(context.get(), [](ExecutionStateRef* state) -> ValueRef* {
        FunctionObjectRef::NativeFunctionInfo info(AtomicStringRef::create(state->context(), "collect"), [](ExecutionStateRef*, ValueRef*, size_t, ValueRef**, bool) -> ValueRef* {
                                                     GC_clear_stack(nullptr);
                                                     Memory::gc();
                                                     return ValueRef::createUndefined(); }, 0, true, false);
        state->context()->globalObject()->defineDataProperty(state, StringRef::createFromASCII("collect"),
                                                             FunctionObjectRef::create(state, info), true, true, true);
        return ValueRef::createUndefined();
    });
    ASSERT_TRUE(setup.isSuccessful());

    const char source[] = R"JS(
(function () {
    function collectAfterNestedThrow() {
        // Catch another exception before collecting the original completion.
        try { throw 1; } catch (ignored) {}
        collect();
        for (var i = 0; i < 50000; ++i) ({ s: "x" + i });
    }
    var factories = [
        () => new Error("original error"),
        () => ({ marker: "original object" }),
        () => ["original array"],
        () => "original string".repeat(100),
        () => Symbol("original symbol"),
        () => BigInt("123456789012345678901234567890")
    ];
    function check(value, kind) {
        switch (kind) {
        case 0: return value instanceof Error && value.message === "original error";
        case 1: return value.marker === "original object";
        case 2: return Array.isArray(value) && value[0] === "original array";
        case 3: return value === "original string".repeat(100);
        case 4: return typeof value === "symbol" && value.description === "original symbol";
        case 5: return value === BigInt("123456789012345678901234567890");
        }
    }
    for (var method of ["some", "every", "find", "forEach", "reduce"]) {
        for (var kind = 0; kind < factories.length; ++kind) {
            for (var mode = 0; mode < 5; ++mode) {
                var closed = 0;
                var iterator = {
                    __proto__: Iterator.prototype,
                    next() { return { value: 1, done: false }; },
                    get return() {
                        if (mode >= 3) {
                            ++closed;
                            collectAfterNestedThrow();
                            return mode === 3 ? undefined : null;
                        }
                        return function () {
                            ++closed;
                            collectAfterNestedThrow();
                            if (mode === 1) throw new Error("close error");
                            return mode === 2 ? 1 : {};
                        };
                    }
                };
                var caught = false;
                try {
                    // Do not retain the thrown value in a JS variable.
                    iterator[method](function () { throw factories[kind](); }, 0);
                } catch (error) {
                    caught = check(error, kind);
                }
                if (!caught || closed !== 1) {
                    throw new Error("Lost completion: " + method + ":" + kind + ":" + mode);
                }
            }
        }
    }
    // Constructors and fromEntries also close iterators from native catches.
    for (var kind = 0; kind < factories.length; ++kind) {
        var fail = function () { throw factories[kind](); };
        var consumers = [
            it => Array.from(it, fail),
            it => new (class extends Set { add() { fail(); } })(it),
            it => new (class extends Map { set() { fail(); } })(it),
            it => new (class extends WeakSet { add() { fail(); } })(it),
            it => new (class extends WeakMap { set() { fail(); } })(it),
            it => Object.fromEntries(it)
        ];
        for (var consume of consumers) {
            var closed = 0;
            var iterator = {
                [Symbol.iterator]() { return this; },
                next() { return { value: [{ [Symbol.toPrimitive]: fail }, {}], done: false }; },
                return() {
                    ++closed;
                    collectAfterNestedThrow();
                    throw new Error("close error");
                }
            };
            var caught = false;
            try { consume(iterator); } catch (error) { caught = check(error, kind); }
            if (!caught || closed !== 1) throw new Error("Lost constructor completion");
        }
    }
    return true;
})()
)JS";
    EXPECT_EQ(evalScript(context.get(), StringRef::createFromASCII(source),
                         StringRef::createFromASCII("iterator-close-gc.js"), false),
              "true");
}

TEST(ScriptParser, ChainedTaggedTemplates)
{
    std::string source = "(function() { let calls = 0; "
                         "function tag(strings, value) { "
                         "if (strings[0] !== 'x' || value !== calls) throw new Error('tag arguments'); "
                         "++calls; return tag; } tag";
    for (size_t i = 0; i < 128; i++) {
        source += "`x${calls}`";
    }
    source += "; return calls; })()";
    EXPECT_EQ(evalScript(g_context.get(), StringRef::createFromASCII(source.c_str(), source.length()), StringRef::createFromASCII("chained-tagged-templates.js"), false), "128");
}

TEST(ValueRef, GetVPreservesPrimitiveReceiver)
{
    auto context = createEscargotContext(g_instance.get());
    eval(context.get(), StringRef::createFromASCII("Object.defineProperty(Number.prototype, 'receiver', { get() { 'use strict'; return this; } });"));
    auto result = Evaluator::execute(context.get(), [](ExecutionStateRef* state) -> ValueRef* {
        auto* value = ValueRef::create(42);
        EXPECT_TRUE(value->getV(state, StringRef::createFromASCII("receiver"))->equalsTo(state, value));
        EXPECT_TRUE(value->getV(state, StringRef::createFromASCII("absent"))->isUndefined());
        return ValueRef::createUndefined();
    });
    EXPECT_TRUE(result.isSuccessful());

    for (auto* value : { ValueRef::createNull(), ValueRef::createUndefined() }) {
        auto failed = Evaluator::execute(context.get(), [](ExecutionStateRef* state, ValueRef* value) -> ValueRef* { return value->getV(state, StringRef::createFromASCII("receiver")); }, value);
        ASSERT_TRUE(failed.error.hasValue());
        EXPECT_TRUE(failed.error->isErrorObject());
        EXPECT_EQ(failed.resultOrErrorToString(context.get())->toStdUTF8String().find("TypeError:"), 0u);
    }
}

TEST(ValueRef, Basic1)
{
    Evaluator::execute(g_context.get(), [](ExecutionStateRef* state) -> ValueRef* {
        auto minusValue = ValueRef::create(-1);
        auto vector = ValueVectorRef::create(3);
        vector->set(0, minusValue);

        EXPECT_TRUE(minusValue->isInt32());
        EXPECT_EQ(vector->at(0)->asInt32(), -1);
        EXPECT_EQ(minusValue->toIndex(state), -1);
        EXPECT_EQ(minusValue->tryToUseAsIndex(state), -1);
        EXPECT_EQ(minusValue->toIndex32(state), -1);
        EXPECT_EQ(minusValue->tryToUseAsIndex32(state), -1);
        EXPECT_EQ(minusValue->tryToUseAsIndexProperty(state), -1);

        uint32_t maximum = std::numeric_limits<uint32_t>::max();
        auto plusValue = ValueRef::create(maximum);
        vector->set(1, plusValue);

        // Note) ValueRef(EncodedValue) uses one bit for smi tagging
        // that means ValueRef cannot store maximum uint32_t value as uint32_t type
        EXPECT_FALSE(plusValue->isInt32());
        EXPECT_TRUE(plusValue->isNumber());
        EXPECT_EQ(vector->at(1)->asNumber(), maximum);
        EXPECT_EQ(plusValue->toIndex(state), maximum);
        EXPECT_EQ(plusValue->tryToUseAsIndex(state), maximum);

        uint32_t realMax = (std::numeric_limits<uint32_t>::max() >> 1);
        plusValue = ValueRef::create(realMax);
        vector->set(2, plusValue);

        EXPECT_TRUE(plusValue->isInt32());
        EXPECT_EQ(vector->at(2)->asInt32(), realMax);
        EXPECT_EQ(plusValue->toIndex(state), realMax);
        EXPECT_EQ(plusValue->tryToUseAsIndex(state), realMax);
        EXPECT_EQ(plusValue->toIndex32(state), realMax);
        EXPECT_EQ(plusValue->tryToUseAsIndex32(state), realMax);
        EXPECT_EQ(plusValue->tryToUseAsIndexProperty(state), realMax);

        return ValueRef::createUndefined();
    });
}

static void expectCanonicalNaN(ValueRef* value)
{
    const double canonical = std::numeric_limits<double>::quiet_NaN();
    ASSERT_TRUE(value->isNumber());
    double number = value->asNumber();
    EXPECT_EQ(0, memcmp(&canonical, &number, sizeof(number)));
}

TEST(ValueRef, CanonicalizesExternalNaNs)
{
    const double canonical = std::numeric_limits<double>::quiet_NaN();
    for (auto* value : { ValueRef::create(-std::numeric_limits<float>::quiet_NaN()), ValueRef::create(-canonical) }) {
        expectCanonicalNaN(value);
    }
}

TEST(ValueRef, PreservesExternalNumbers)
{
    const double infinity = std::numeric_limits<double>::infinity();
    for (double input : { 0.0, -0.0, -1.25, -2147483649.0, -2147483648.0, 2147483647.0, 2147483648.0,
                          std::numeric_limits<double>::denorm_min(), std::numeric_limits<double>::max(), -infinity, infinity }) {
        SCOPED_TRACE(input);
        auto* value = ValueRef::create(input);
        ASSERT_TRUE(value->isNumber());
        double number = value->asNumber();
        EXPECT_EQ(0, memcmp(&input, &number, sizeof(number)));
    }
}

TEST(TypedArray, NormalizesFloatReadsAndPreservesCopyBytes)
{
    const char source[] = R"JS(
(() => {
    const littleEndian = new Uint8Array(new Uint16Array([1]).buffer)[0] === 1;
    const output = new DataView(new ArrayBuffer(8));
    function bits(number) {
        output.setFloat64(0, number);
        return output.getBigUint64(0);
    }
    const canonical = bits(NaN);
    const buffers = [ArrayBuffer];
    if (typeof SharedArrayBuffer === "function") buffers.push(SharedArrayBuffer);
    for (const Buffer of buffers) {
        for (const [Floats, getFloat] of [[Float16Array, "getFloat16"], [Float32Array, "getFloat32"], [Float64Array, "getFloat64"]]) {
            const size = Floats.BYTES_PER_ELEMENT;
            const src = new Floats(new Buffer(size));
            src[0] = NaN;
            const bytes = new Uint8Array(src.buffer);
            bytes[littleEndian ? size - 1 : 0] ^= 0x80;
            if (bits(src[0]) !== canonical) throw Error(Floats.name + " indexed read");

            const copy = new Floats(1);
            copy.set(src);
            if (!new Uint8Array(copy.buffer).every((v, i) => v === bytes[i])) throw Error(Floats.name + " set");

            const offset = Buffer === ArrayBuffer ? 1 : 0;
            const view = new DataView(new Buffer(size + offset));
            for (const little of [false, true]) {
                new Uint8Array(view.buffer, offset).set(little === littleEndian ? bytes : bytes.slice().reverse());
                if (bits(view[getFloat](offset, little)) !== canonical) throw Error(getFloat + " endian " + little);
            }
        }
    }
    return true;
})()
)JS";
    EXPECT_EQ("true", evalScript(g_context.get(), StringRef::createFromASCII(source), StringRef::createFromASCII("float-buffer-reads.js"), false));
}

TEST(TypedArray, Base64OptionsTreatUndefinedAsDefault)
{
    const char source[] = R"JS(
(() => {
    function check(actual, expected, name) {
        if (actual !== expected) throw Error(name + ": " + actual);
    }
    function checkTypeError(fn, name) {
        try {
            fn();
        } catch (e) {
            if (e instanceof TypeError) return;
            throw e;
        }
        throw Error(name + " did not throw");
    }

    check(Uint8Array.fromBase64("+/+/", { alphabet: undefined }).length, 3, "fromBase64 alphabet");
    check(Uint8Array.fromBase64("Zg", { lastChunkHandling: undefined }).length, 1, "fromBase64 lastChunkHandling");
    check(new Uint8Array(4).setFromBase64("+/+/", { alphabet: undefined }).written, 3, "setFromBase64 alphabet");
    check(new Uint8Array(4).setFromBase64("Zg", { lastChunkHandling: undefined }).written, 1, "setFromBase64 lastChunkHandling");
    check(new Uint8Array([251, 255]).toBase64({ alphabet: undefined }), "+/8=", "toBase64 alphabet");

    // Each option is read once, in order.
    const log = [];
    const options = {
        get alphabet() { log.push("alphabet"); return undefined; },
        get lastChunkHandling() { log.push("lastChunkHandling"); return undefined; }
    };
    Uint8Array.fromBase64("Zm9v", options);
    check(log.join(), "alphabet,lastChunkHandling", "option reads");

    // Any other value that is not a string is still rejected.
    for (const value of [null, 0, false, {}, Object("base64"), Object("loose")]) {
        for (const name of ["alphabet", "lastChunkHandling"]) {
            checkTypeError(() => Uint8Array.fromBase64("Zm9v", { [name]: value }), "fromBase64 " + name);
            checkTypeError(() => new Uint8Array(4).setFromBase64("Zm9v", { [name]: value }), "setFromBase64 " + name);
        }
        checkTypeError(() => new Uint8Array(1).toBase64({ alphabet: value }), "toBase64 alphabet");
    }
    return true;
})()
)JS";
    EXPECT_EQ("true", evalScript(g_context.get(), StringRef::createFromASCII(source), StringRef::createFromASCII("base64-undefined-options.js"), false));
}

TEST(ValueRef, Basic2)
{
    Evaluator::execute(g_context.get(), [](ExecutionStateRef* state) -> ValueRef* {
        ValueRef* minusInt = ValueRef::create(-1);
        ValueRef* plusInt = ValueRef::create(1);
        ValueRef* doubleValue = ValueRef::create(2.7);
        ValueRef* obj1 = ObjectRef::create(state);
        ValueRef* obj2 = reinterpret_cast<ValueRef*>(0xfffffff0);

        ValueVectorRef* valueVec = ValueVectorRef::create(3);
        valueVec->set(0, obj1);
        valueVec->set(1, obj2);
        valueVec->set(2, minusInt);

        EXPECT_TRUE(valueVec->at(0)->isObject() && valueVec->at(0)->asObject() == obj1);
        EXPECT_TRUE(valueVec->at(1) == obj2);
        EXPECT_TRUE(valueVec->at(2)->isNumber() && valueVec->at(2)->asNumber() == -1);

        valueVec->erase(1);
        valueVec->pushBack(doubleValue);
        EXPECT_TRUE(valueVec->size() == 3);
        EXPECT_TRUE(valueVec->at(0)->isObject() && valueVec->at(0)->asObject() == obj1);
        EXPECT_TRUE(valueVec->at(1)->isNumber() && valueVec->at(1)->asNumber() == -1);
        EXPECT_TRUE(!valueVec->at(2)->isInt32() && valueVec->at(2)->isNumber() && valueVec->at(2)->asNumber() == 2.7);

        MapObjectRef* map = MapObjectRef::create(state);
        map->set(state, plusInt, doubleValue);
        map->set(state, minusInt, minusInt);

        EXPECT_TRUE(map->get(state, plusInt)->equalsTo(state, doubleValue));
        EXPECT_TRUE(map->get(state, plusInt)->asNumber() == 2.7);
        EXPECT_TRUE(map->get(state, minusInt)->asNumber() == -1);

        return ValueRef::createUndefined();
    });
}

TEST(ObjectRef, IsHTMLDDA)
{
    auto context = createEscargotContext(g_instance.get());
    auto run = [&](const char* source) {
        return eval(context.get(), StringRef::createFromASCII(source, strlen(source)));
    };
    run("var hostObject = {}; hostObject")->asObject()->setIsHTMLDDA();
    run("function hostFunction() {} hostFunction")->asObject()->setIsHTMLDDA();

    EXPECT_TRUE(run("[hostObject, hostFunction].every(x => "
                    "typeof x !== 'object' && 'function' != typeof x && "
                    "typeof x === 'undefined' && !x && x == null && null == x && "
                    "x == undefined && undefined == x && x !== null && x !== undefined && (x ?? 1) === x)")
                    ->asBoolean());
    EXPECT_TRUE(run("[{}, function() {}].every(x => x && x != null && undefined != x)")->asBoolean());
}

TEST(Evaluator, Basic)
{
    auto result = Evaluator::execute(g_context.get(), [](ExecutionStateRef* state) -> ValueRef* {
        return ValueRef::create(123);
    });
    EXPECT_TRUE(result.isSuccessful());
    EXPECT_TRUE(!result.error);
    EXPECT_TRUE(result.result->isInt32());
    EXPECT_TRUE(result.result->asInt32() == 123);

    auto result2 = Evaluator::execute(g_context.get(), [](ExecutionStateRef* state) -> ValueRef* {
        state->throwException(ValueRef::create(123));
        return ValueRef::create(456);
    });
    EXPECT_TRUE(!result2.isSuccessful());
    EXPECT_TRUE(result2.error);
    EXPECT_TRUE(result2.error->isInt32());
    EXPECT_TRUE(result2.error->asInt32() == 123);

    FunctionObjectRef* functionObjectRef = Evaluator::execute(g_context.get(), [](ExecutionStateRef* state) -> ValueRef* {
                                               FunctionObjectRef::NativeFunctionInfo nativeFunctionInfo(AtomicStringRef::create(g_context.get(), "test"), [](ExecutionStateRef* state, ValueRef* thisValue, size_t argc, ValueRef** argv, bool isConstructCall) -> ValueRef* {
                                                                                                            state->throwException(ValueRef::create(123));
                                                                                                            return ValueRef::createUndefined(); }, 0, true, false);
                                               return FunctionObjectRef::create(state, nativeFunctionInfo);
                                           }).result->asFunctionObject();

    auto result3 = Evaluator::execute(g_context.get(), [](ExecutionStateRef* state, FunctionObjectRef* functionObjectRef) -> ValueRef* {
        functionObjectRef->call(state, ValueRef::createUndefined(), 0, nullptr);
        EXPECT_TRUE(false);
        return ValueRef::create(456); }, functionObjectRef);

    EXPECT_TRUE(!result3.isSuccessful());
    EXPECT_TRUE(result3.error);
    EXPECT_TRUE(result3.error->isInt32());
    EXPECT_TRUE(result3.error->asInt32() == 123);
    EXPECT_TRUE(result3.stackTrace.size() == 1);
    EXPECT_TRUE(result3.stackTrace[0].isFunction);
    EXPECT_TRUE(result3.stackTrace[0].callee.value() == functionObjectRef);

    FunctionObjectRef* functionObjectRef2 = Evaluator::execute(g_context.get(), [](ExecutionStateRef* state) -> ValueRef* {
                                                return FunctionObjectRef::create(state, StringRef::createFromASCII("test_name"), AtomicStringRef::create(state->context(), "test"), 0, nullptr, StringRef::createFromASCII("throw 3;"));
                                            }).result->asFunctionObject();

    auto result4 = Evaluator::execute(g_context.get(), [](ExecutionStateRef* state, FunctionObjectRef* functionObjectRef) -> ValueRef* {
        functionObjectRef->call(state, ValueRef::createUndefined(), 0, nullptr);
        EXPECT_TRUE(false);
        return ValueRef::create(456); }, functionObjectRef2);

    EXPECT_TRUE(!result4.isSuccessful());
    EXPECT_TRUE(result4.error);
    EXPECT_TRUE(result4.error->isInt32());
    EXPECT_TRUE(result4.error->asInt32() == 3);
    EXPECT_TRUE(result4.stackTrace.size() == 1);
    EXPECT_TRUE(result4.stackTrace[0].isFunction);
    EXPECT_TRUE(result4.stackTrace[0].callee.value() == functionObjectRef2);
    EXPECT_TRUE(result4.stackTrace[0].srcName->equalsWithASCIIString("test_name", 9));
}

#if defined(ENABLE_TEMPORAL)
TEST(Temporal, TruncatedMonthDayStrings)
{
    const char source[] = R"JS(
        (() => {
            const truncated = ['', '-', '--', '0', '1', '--0', '--1'];
            for (let month = 1; month <= 12; ++month) {
                const digits = String(month).padStart(2, '0');
                for (const prefix of ['', '--']) {
                    for (const suffix of ['', '-', '0', '-0']) {
                        truncated.push(prefix + digits + suffix);
                    }
                }
            }
            for (const input of truncated) {
                let rejected = false;
                try {
                    Temporal.PlainMonthDay.from(input);
                } catch (error) {
                    if (!(error instanceof RangeError)) throw error;
                    rejected = true;
                }
                if (!rejected) throw new Error('Accepted truncated month-day: ' + input);
            }
            for (const input of ['12-25', '1225', '--12-25', '--1225', '1972-12-25']) {
                if (Temporal.PlainMonthDay.from(input).toString() !== '12-25')
                    throw new Error('Invalid month-day result: ' + input);
            }
            for (const input of ['2024-12', '202412']) {
                if (Temporal.PlainYearMonth.from(input).toString() !== '2024-12')
                    throw new Error('Invalid year-month result: ' + input);
            }
            return true;
        })()
    )JS";
    EXPECT_EQ(evalScript(g_context.get(), StringRef::createFromASCII(source), StringRef::createFromASCII("temporal-monthday-eof.js"), false), "true");
}

TEST(Temporal, DistinctCanonicalTimeZones)
{
    const char source[] = R"JS(
        (() => {
            const ids = Intl.supportedValuesOf('timeZone');
            if (ids.length < 2) throw new Error('Expected distinct canonical time zones');

            // Sample across the supported list and reuse the same instant in each zone.
            const count = Math.min(ids.length, 100);
            const zones = Array.from({ length: count }, (_, index) => {
                const id = ids[Math.floor(index * (ids.length - 1) / (count - 1))];
                return new Temporal.ZonedDateTime(0n, id);
            });
            for (let i = 0; i < zones.length; ++i) {
                for (let j = i + 1; j < zones.length; ++j) {
                    if (zones[i].equals(zones[j]))
                        throw new Error(zones[i].timeZoneId + ' equals ' + zones[j].timeZoneId);
                }
            }
            return true;
        })()
    )JS";
    EXPECT_EQ(evalScript(g_context.get(), StringRef::createFromASCII(source), StringRef::createFromASCII("temporal-distinct-time-zones.js"), false), "true");
}
#endif

#if defined(ENABLE_THREADING)
TEST(AtomicsWaitAsync, CompletedWaitsSettle)
{
    auto instance = VMInstanceRef::create();
    auto context = createEscargotContext(instance.get());
    const char source[] = R"JS(
        var waitAsyncResults = [];
        var waitAsyncArray = new Int32Array(new SharedArrayBuffer(4));
        Atomics.waitAsync(waitAsyncArray, 0, 0).value.then(v => waitAsyncResults.push(v));
        Atomics.waitAsync(waitAsyncArray, 0, 0, 10).value.then(v => waitAsyncResults.push(v));
        Atomics.notify(waitAsyncArray, 0, 1);
    )JS";
    evalScript(context.get(), StringRef::createFromASCII(source), StringRef::createFromASCII("waitasync.js"), false);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (instance->hasPendingJobFromAnotherThread() && std::chrono::steady_clock::now() < deadline) {
        instance->waitEventFromAnotherThread(100);
        instance->executePendingJobFromAnotherThread();
    }
    EXPECT_FALSE(instance->hasPendingJobFromAnotherThread());
    while (instance->hasPendingJob()) {
        EXPECT_TRUE(instance->executePendingJob().isSuccessful());
    }
    EXPECT_EQ(evalScript(context.get(), StringRef::createFromASCII("waitAsyncResults.sort().join(',')"), StringRef::createFromASCII("waitasync-result.js"), false), "ok,timed-out");
}

TEST(AtomicsWaitAsync, PendingWaitsAtThreadFinalize)
{
    std::thread owner([] {
        for (size_t round = 0; round < 8; ++round) {
            Globals::initializeThread();
            auto instance = VMInstanceRef::create();
            auto context = createEscargotContext(instance.get());
            const char source[] = R"JS(
                var array = new Int32Array(new SharedArrayBuffer(4));
                for (let i = 0; i < 8; ++i) {
                    Atomics.waitAsync(array, 0, 0);
                    Atomics.waitAsync(array, 0, 0, NaN);
                    Atomics.waitAsync(array, 0, 0, 1000000);
                }
                'started';
            )JS";
            EXPECT_EQ(evalScript(context.get(), StringRef::createFromASCII(source), StringRef::createFromASCII("waitasync-thread.js"), false), "started");
            EXPECT_TRUE(instance->hasPendingJobFromAnotherThread());
            context.release();
            instance.release();
            Globals::finalizeThread();
        }
    });
    owner.join();
}

#if GTEST_HAS_DEATH_TEST
TEST(AtomicsWaitAsync, PendingWaitsAtGlobalFinalize)
{
    EXPECT_EXIT({
        const char source[] = R"JS(
            var array = new Int32Array(new SharedArrayBuffer(4));
            for (let i = 0; i < 16; ++i) {
                Atomics.waitAsync(array, 0, 0);
                Atomics.waitAsync(array, 0, 0, NaN);
                Atomics.waitAsync(array, 0, 0, 1000000);
            }
            'started';
        )JS";
        if (evalScript(g_context.get(), StringRef::createFromASCII(source), StringRef::createFromASCII("waitasync-finalize.js"), false) != "started") {
            std::_Exit(1);
        }
        g_context.release();
        g_instance.release();
        Globals::finalize();
        std::_Exit(0); }, testing::ExitedWithCode(0), "");
}

TEST(AtomicsWaitAsync, NotifyDuringGlobalFinalize)
{
    EXPECT_EXIT({
        const char source[] = R"JS(
            var array = new Int32Array(new SharedArrayBuffer(4));
            for (let i = 0; i < 64; ++i) Atomics.waitAsync(array, 0, 0);
            Atomics.notify(array, 0, 32);
            'started';
        )JS";
        if (evalScript(g_context.get(), StringRef::createFromASCII(source), StringRef::createFromASCII("waitasync-notify-finalize.js"), false) != "started") {
            std::_Exit(1);
        }
        g_context.release();
        g_instance.release();
        Globals::finalize();
        std::_Exit(0); }, testing::ExitedWithCode(0), "");
}
#endif
#endif

TEST(JSON, DeepNestingIsControlled)
{
    const char source[] = R"JS(
        (() => {
            for (const objects of [false, true]) {
                for (const reviver of [undefined, (key, value) => value]) {
                    for (const leaf of ['0', '"\uD55C"']) {
                        const open = objects ? '{"x":' : '[';
                        const close = objects ? '}' : ']';
                        for (const depth of [32, 32768]) {
                            const text = open.repeat(depth) + leaf + close.repeat(depth);
                            let parsed;
                            try {
                                parsed = JSON.parse(text, reviver);
                            } catch (error) {
                                if (depth === 32 || !(error instanceof RangeError)) throw error;
                                continue;
                            }
                            for (let i = 0; i < depth; ++i) parsed = objects ? parsed.x : parsed[0];
                            if (parsed !== (leaf === '0' ? 0 : '한')) throw new Error('Wrong JSON leaf');
                        }
                    }
                }
            }
            return true;
        })()
    )JS";
    EXPECT_EQ(evalScript(g_context.get(), StringRef::createFromUTF8(source, sizeof(source) - 1), StringRef::createFromASCII("json-deep-nesting.js"), false), "true");
}

TEST(EvalScript, Run)
{
    auto s = evalScript(g_context.get(), StringRef::createFromASCII("1 + 1"), StringRef::createFromASCII("test.js"), false);
    EXPECT_EQ(s, "2");
}

TEST(EvalScript, ForOfIterableKeepsCoverGrammarIsolated)
{
    const char source[] = R"JS(
        (function () {
            function iterable() { return [1, 2]; }
            function run(first) {
                var value, sum = 0;
                if (first) for (let item of iterable()) sum += item;
                else if (!first) for (value of iterable()) sum += value * 2;
                return sum;
            }
            var rejected = false;
            try { Function('for (let item of [{value = 1}]) {}'); }
            catch (error) { rejected = error instanceof SyntaxError; }
            return run(true) === 3 && run(false) === 6 && rejected;
        })();
    )JS";
    EXPECT_EQ(evalScript(g_context.get(), StringRef::createFromASCII(source),
                         StringRef::createFromASCII("for-of-cover-grammar.js"), false),
              "true");
}

TEST(AtomicString, InternTableRehashKeepsCanonicalStrings)
{
    constexpr size_t count = 2048;
    // Keep only tagged addresses in native storage; the intern table must own
    // the strings even after the allocation callback's stack has gone away.
    std::vector<uintptr_t> identities(count * 2);
    auto inserted = Evaluator::execute(g_context.get(), [](ExecutionStateRef* state, std::vector<uintptr_t>* identities) -> ValueRef* {
        for (size_t i = 0; i < count; ++i) {
            std::string name = "compact-intern-collection-ascii-" + std::to_string(i);
            identities->at(i * 2) = reinterpret_cast<uintptr_t>(AtomicStringRef::create(state->context(), name.data(), name.size())) | 1;
            std::u16string wide(name.begin(), name.end());
            wide.push_back(u'\u03a9');
            identities->at(i * 2 + 1) = reinterpret_cast<uintptr_t>(AtomicStringRef::create(state->context(), StringRef::createFromUTF16(wide.data(), wide.size()))) | 1;
        }
        return ValueRef::createUndefined(); }, &identities);
    ASSERT_TRUE(inserted.isSuccessful());

    Memory::gc();
    Memory::gc();

    auto checked = Evaluator::execute(g_context.get(), [](ExecutionStateRef* state, std::vector<uintptr_t>* identities) -> ValueRef* {
        for (size_t i = 0; i < count; ++i) {
            std::string name = "compact-intern-collection-ascii-" + std::to_string(i);
            AtomicStringRef* ascii = AtomicStringRef::create(state->context(), name.data(), name.size());
            EXPECT_EQ(reinterpret_cast<uintptr_t>(ascii) | 1, identities->at(i * 2));
            EXPECT_EQ(ascii->string()->toStdUTF8String(), name);
            std::u16string wide(name.begin(), name.end());
            wide.push_back(u'\u03a9');
            AtomicStringRef* unicode = AtomicStringRef::create(state->context(), StringRef::createFromUTF16(wide.data(), wide.size()));
            EXPECT_EQ(reinterpret_cast<uintptr_t>(unicode) | 1, identities->at(i * 2 + 1));
            EXPECT_TRUE(unicode->string()->equals(StringRef::createFromUTF16(wide.data(), wide.size())));
        }
        return ValueRef::createUndefined(); }, &identities);
    EXPECT_TRUE(checked.isSuccessful());
}

TEST(EvalScript, VariableMapSurvivesLazyCompilationAndCollection)
{
    std::string source = "function compactVarMapOuter(seed) {";
    for (size_t i = 0; i < 96; ++i) {
        source += "var local" + std::to_string(i) + "=" + std::to_string(i) + ";";
    }
    source += "return function() { return eval('local0 + local35 + local36 + local95 + seed'); }; } 'ready';";
    EXPECT_EQ(evalScript(g_context.get(), StringRef::createFromASCII(source.data(), source.size()),
                         StringRef::createFromASCII("compact-var-map.js"), false),
              "ready");
    Memory::gc();
    Memory::gc();
    EXPECT_EQ(evalScript(g_context.get(), StringRef::createFromASCII("globalThis.compactVarMapClosure = compactVarMapOuter(7); 'ready';"),
                         StringRef::createFromASCII("compact-var-map-call.js"), false),
              "ready");
    Memory::gc();
    Memory::gc();
    EXPECT_EQ(evalScript(g_context.get(), StringRef::createFromASCII("compactVarMapClosure();"),
                         StringRef::createFromASCII("compact-var-map-read.js"), false),
              "173");
    evalScript(g_context.get(), StringRef::createFromASCII("delete globalThis.compactVarMapClosure; delete globalThis.compactVarMapOuter;"),
               StringRef::createFromASCII("compact-var-map-cleanup.js"), false);
}

TEST(EvalScript, CompressibleStructureAndReadCacheSurviveCollection)
{
    const char setup[] = R"JS(
        globalThis.compactCacheObjects = [];
        globalThis.compactCacheRead = function(o) { return o.compactValue; };
        globalThis.compactCacheSymbol = Symbol('compact-structure-key');
        for (let i = 0; i < 4; ++i) {
            let o = {};
            o['compact-branch-' + i] = i;
            o[compactCacheSymbol] = i + 100;
            o.compactValue = i + 1;
            compactCacheObjects.push(o);
        }
        for (let i = 0; i < 80; ++i) {
            compactCacheRead(compactCacheObjects[i % 4]);
        }
        'ready';
    )JS";
    EXPECT_EQ(evalScript(g_context.get(), StringRef::createFromASCII(setup),
                         StringRef::createFromASCII("compact-cache-own.js"), false),
              "ready");
    Memory::gc();
    Memory::gc();
    EXPECT_EQ(evalScript(g_context.get(), StringRef::createFromASCII("compactCacheObjects.reduce((s, o) => s + compactCacheRead(o) + o[compactCacheSymbol], 0);"),
                         StringRef::createFromASCII("compact-cache-own-read.js"), false),
              "416");

    const char extend[] = R"JS(
        for (let i = 0; i < 4; ++i) {
            let base = {};
            Object.defineProperty(base, 'compactValue', {get() { return this.offset + 10; }});
            let middle = Object.create(base);
            middle['compact-middle-' + i] = i;
            let o = Object.create(middle);
            o.offset = i;
            o['compact-leaf-' + i] = i;
            compactCacheObjects.push(o);
        }
        for (let i = 0; i < 120; ++i) {
            compactCacheRead(compactCacheObjects[i % 8]);
        }
        globalThis.compactCacheBranches = [];
        for (let i = 0; i < 72; ++i) {
            let o = {sharedPrefix: 1};
            o['compact-transition-branch-' + i] = i;
            for (let j = 0; j < 24; ++j) o['compact-property-' + j] = j;
            o[compactCacheSymbol] = i;
            compactCacheBranches.push(o);
        }
        'ready';
    )JS";
    EXPECT_EQ(evalScript(g_context.get(), StringRef::createFromASCII(extend),
                         StringRef::createFromASCII("compact-cache-prototype.js"), false),
              "ready");
    Memory::gc();
    Memory::gc();
    EXPECT_EQ(evalScript(g_context.get(), StringRef::createFromASCII("compactCacheObjects.reduce((s, o) => s + compactCacheRead(o), 0) + compactCacheBranches.reduce((s, o) => s + o['compact-property-23'] + o[compactCacheSymbol], 0);"),
                         StringRef::createFromASCII("compact-cache-prototype-read.js"), false),
              "4268");
    evalScript(g_context.get(), StringRef::createFromASCII("delete globalThis.compactCacheObjects; delete globalThis.compactCacheRead; delete globalThis.compactCacheSymbol; delete globalThis.compactCacheBranches;"),
               StringRef::createFromASCII("compact-cache-cleanup.js"), false);
}

TEST(EvalScript, ScriptSourceUTF8)
{
    const char source[] = "let marker = \"\xF0\x9F\x98\x80\"; function outer() { return function inner(a) { return a + marker.length; }; } const f = outer(); f.toString();";
    ScriptSourceRef* scriptSource = ScriptSourceRef::createFromUTF8(source, sizeof(source) - 1);
    EXPECT_EQ(scriptSource->length(), 128u);
    EXPECT_EQ(scriptSource->storageLength(), sizeof(source) - 1);
    EXPECT_EQ(scriptSource->encoding(), ScriptSourceRef::Encoding::UTF8);

    auto parseResult = g_context->scriptParser()->initializeScript(scriptSource, StringRef::createFromASCII("raw-utf8.js"), false);
    ASSERT_TRUE(parseResult.script.hasValue());
    EXPECT_EQ(parseResult.script.value()->sourceCode()->toStdUTF8String(), std::string(source, sizeof(source) - 1));
    EXPECT_EQ(parseResult.script.value()->source(), scriptSource);

    auto execution = Evaluator::execute(g_context.get(), [](ExecutionStateRef* state, ScriptRef* script) -> ValueRef* { return script->execute(state); }, parseResult.script.get());
    ASSERT_TRUE(execution.isSuccessful());
    EXPECT_EQ(execution.result->asString()->toStdUTF8String(), "function inner(a) { return a + marker.length; }");
}

TEST(EvalScript, ScriptSourceOwnedUTF8Buffer)
{
    for (size_t length : { size_t(0), size_t(1), size_t(65535), size_t(65536), size_t(128 * 1024 - 1), size_t(128 * 1024), size_t(8 * 1024 * 1024 - 1), size_t(8 * 1024 * 1024) }) {
        void* buffer = ScriptSourceRef::allocateUTF8Buffer(length);
        memset(buffer, ' ', length);
        ScriptSourceRef* source = ScriptSourceRef::createFromAlreadyAllocatedUTF8Buffer(g_context->vmInstance(), buffer, length);
        EXPECT_EQ(source->length(), length);
        EXPECT_EQ(source->storageLength(), length);
        EXPECT_EQ(source->encoding(), ScriptSourceRef::Encoding::UTF8);
        EXPECT_EQ(source->string()->isCompressibleString(), length >= 128 * 1024 && StringRef::isCompressibleStringEnabled());
        if (length >= 128 * 1024 && StringRef::isCompressibleStringEnabled()) {
            auto access = source->string()->stringBufferAccessData();
            EXPECT_EQ(access.buffer, buffer);
        }
        auto parsed = g_context->scriptParser()->initializeScript(source, StringRef::createFromASCII("owned-ascii.js"));
        ASSERT_TRUE(parsed.isSuccessful());
    }
    void* unused = ScriptSourceRef::allocateUTF8Buffer(65536);
    ScriptSourceRef::deallocateUTF8Buffer(unused, 65536);
}

TEST(EvalScript, ScriptSourceOwnedInvalidUTF8)
{
    const char text[] = { '\'', static_cast<char>(0xff), '\'', ';' };
    void* buffer = ScriptSourceRef::allocateUTF8Buffer(sizeof(text));
    memcpy(buffer, text, sizeof(text));
    ScriptSourceRef* source = ScriptSourceRef::createFromAlreadyAllocatedUTF8Buffer(g_context->vmInstance(), buffer, sizeof(text));
    auto parsed = g_context->scriptParser()->initializeScript(source, StringRef::createFromASCII("owned-invalid-utf8.js"));
    ASSERT_TRUE(parsed.isSuccessful());
    auto executed = Evaluator::execute(g_context.get(), [](ExecutionStateRef* state, ScriptRef* script) -> ValueRef* { return script->execute(state); }, parsed.script.get());
    ASSERT_TRUE(executed.isSuccessful());
    EXPECT_EQ(executed.result->asString()->toStdUTF8String(), "\xEF\xBF\xBD");
}

TEST(EvalScript, ScriptSourceOwnedUTF8CompressionAndLazyFunction)
{
    std::string text = "/*" + std::string(8 * 1024 * 1024, ' ') + "*/ (function ownedUTF8() { return '\xF0\x9F\x98\x80'; });";
    void* buffer = ScriptSourceRef::allocateUTF8Buffer(text.size());
    memcpy(buffer, text.data(), text.size());
    ScriptSourceRef* source = ScriptSourceRef::createFromAlreadyAllocatedUTF8Buffer(g_context->vmInstance(), buffer, text.size());
    auto parsed = g_context->scriptParser()->initializeScript(source, StringRef::createFromASCII("owned-utf8.js"));
    ASSERT_TRUE(parsed.isSuccessful());
    auto executed = Evaluator::execute(g_context.get(), [](ExecutionStateRef* state, ScriptRef* script) -> ValueRef* { return script->execute(state); }, parsed.script.get());
    ASSERT_TRUE(executed.isSuccessful());
    PersistentRefHolder<FunctionObjectRef> function(executed.result->asFunctionObject());
    g_context->vmInstance()->enterIdleMode();
    GC_gcollect();
    auto called = Evaluator::execute(g_context.get(), [](ExecutionStateRef* state, FunctionObjectRef* function) -> ValueRef* {
        EXPECT_EQ(function->toString(state)->toStdUTF8String(), "function ownedUTF8() { return '\xF0\x9F\x98\x80'; }");
        return function->call(state, ValueRef::createUndefined(), 0, nullptr); }, function.get());
    ASSERT_TRUE(called.isSuccessful());
    EXPECT_EQ(called.result->asString()->toStdUTF8String(), "\xF0\x9F\x98\x80");
}

TEST(EvalScript, ScriptSourceReloadableUTF8)
{
    if (!StringRef::isReloadableStringEnabled()) {
        GTEST_SKIP();
    }
    struct Data {
        const char* bytes;
        size_t length;
        size_t loads;
        size_t unloads;
    };
    std::string text = "/*" + std::string(509, ' ') + "\xF0\x9F\x98\x80*/ (function reloadableUTF8() { return '\xF0\x9F\x98\x80'; });";
    Data* data = static_cast<Data*>(GC_MALLOC(sizeof(Data)));
    char* bytes = static_cast<char*>(GC_MALLOC_ATOMIC(text.size()));
    memcpy(bytes, text.data(), text.size());
    *data = { bytes, text.size(), 0, 0 };
    ScriptSourceRef* source = ScriptSourceRef::createReloadableUTF8(g_context->vmInstance(), data->length, data, [](void* opaque) -> void* {
            Data* data = static_cast<Data*>(opaque);
            void* buffer = ScriptSourceRef::allocateUTF8Buffer(data->length);
            memcpy(buffer, data->bytes, data->length);
            data->loads++;
            return buffer; }, [](void* buffer, void* opaque) {
            Data* data = static_cast<Data*>(opaque);
            data->unloads++;
            ScriptSourceRef::deallocateUTF8Buffer(buffer, data->length); });
    EXPECT_EQ(source->length(), text.size() - 4);
    EXPECT_EQ(source->storageLength(), text.size());
    EXPECT_EQ(source->encoding(), ScriptSourceRef::Encoding::UTF8);
    auto parsed = g_context->scriptParser()->initializeScript(source, StringRef::createFromASCII("reloadable-utf8.js"));
    ASSERT_TRUE(parsed.isSuccessful());
    EXPECT_GE(data->unloads, 1u);
    auto executed = Evaluator::execute(g_context.get(), [](ExecutionStateRef* state, ScriptRef* script) -> ValueRef* { return script->execute(state); }, parsed.script.get());
    ASSERT_TRUE(executed.isSuccessful());
    PersistentRefHolder<FunctionObjectRef> function(executed.result->asFunctionObject());
    g_context->vmInstance()->enterIdleMode();
    size_t loads = data->loads;
    auto called = Evaluator::execute(g_context.get(), [](ExecutionStateRef* state, FunctionObjectRef* function) -> ValueRef* {
        EXPECT_EQ(function->toString(state)->toStdUTF8String(), "function reloadableUTF8() { return '\xF0\x9F\x98\x80'; }");
        return function->call(state, ValueRef::createUndefined(), 0, nullptr); }, function.get());
    ASSERT_TRUE(called.isSuccessful());
    EXPECT_EQ(called.result->asString()->toStdUTF8String(), "\xF0\x9F\x98\x80");
    EXPECT_GT(data->loads, loads);
    g_context->vmInstance()->enterIdleMode();
    EXPECT_EQ(data->loads, data->unloads);
    EXPECT_EQ(source->string()->toStdUTF8String(), text);
}

TEST(EvalScript, ScriptSourceUTF8ClassToString)
{
    const char source[] = "/* \xF0\x9F\x98\x80 */ class RawUTF8ClassForToString { value() { return 1; } } RawUTF8ClassForToString;";
    ScriptSourceRef* scriptSource = ScriptSourceRef::createFromUTF8(source, sizeof(source) - 1);
    auto parseResult = g_context->scriptParser()->initializeScript(scriptSource, StringRef::createFromASCII("raw-class.js"), false);
    ASSERT_TRUE(parseResult.script.hasValue());

    auto execution = Evaluator::execute(g_context.get(), [](ExecutionStateRef* state, ScriptRef* script) -> ValueRef* { return script->execute(state); }, parseResult.script.get());
    ASSERT_TRUE(execution.isSuccessful());
    GC_gcollect();
    EXPECT_EQ(evalScript(g_context.get(), StringRef::createFromASCII("RawUTF8ClassForToString.toString()"), StringRef::createFromASCII("class-to-string.js"), false),
              "class RawUTF8ClassForToString { value() { return 1; } }");
}

TEST(EvalScript, ScriptSourceInvalidUTF8)
{
    const char source[] = { '\'', static_cast<char>(0xff), '\'', ';', '\0' };
    ScriptSourceRef* scriptSource = ScriptSourceRef::createFromUTF8(source, sizeof(source) - 1);
    auto parseResult = g_context->scriptParser()->initializeScript(scriptSource, StringRef::createFromASCII("invalid-utf8.js"), false);
    ASSERT_TRUE(parseResult.script.hasValue());

    auto execution = Evaluator::execute(g_context.get(), [](ExecutionStateRef* state, ScriptRef* script) -> ValueRef* { return script->execute(state); }, parseResult.script.get());
    ASSERT_TRUE(execution.isSuccessful());
    EXPECT_EQ(execution.result->asString()->toStdUTF8String(), "\xEF\xBF\xBD");
}

TEST(EvalScript, ObjectDestructuringPreservesSourceAndAssignmentResult)
{
    const char source[] = R"JS((function () {
        function assigned(a) { var b; ({ x: a, y: b } = a); return b; }
        function declared(a) { var { x: a, y: b } = a; return b; }
        function computed(a) { var b; ({ [(a = null, 'y')]: b } = a); return b; }
        function getter() {
            var a = { get x() { a = undefined; return 1; }, y: 3 }, b, c;
            ({ x: b, y: c } = a); return b + c;
        }
        function rest(a) { var b; ({ x: a, ...b } = a); return b.y; }
        function result(a) { var b; b = ({ x: b } = a); return b === a; }
        function arrayResult(a) { var b; b = ([b] = a); return b === a; }
        var value = { x: undefined, y: 3 };
        return JSON.stringify([assigned(value), declared(value), computed(value),
            getter(), rest(value), result(value), arrayResult([1])]);
    })())JS";
    EXPECT_EQ(evalScript(g_context.get(), StringRef::createFromASCII(source),
                         StringRef::createFromASCII("destructuring-source.js"), false),
              "[3,3,3,4,3,true,true]");
}

TEST(EvalScript, ScriptSourceUTF16LoneSurrogate)
{
    const char16_t source[] = { u'\'', static_cast<char16_t>(0xd800), u'\'', u'.', u'c', u'h', u'a', u'r', u'C', u'o', u'd', u'e', u'A', u't', u'(', u'0', u')', u';' };
    ScriptSourceRef* scriptSource = ScriptSourceRef::createFromUTF16(source, sizeof(source) / sizeof(source[0]));
    EXPECT_EQ(scriptSource->storageLength(), scriptSource->length());
    EXPECT_EQ(scriptSource->encoding(), ScriptSourceRef::Encoding::UTF16);
    auto parseResult = g_context->scriptParser()->initializeScript(scriptSource, StringRef::createFromASCII("lone-surrogate.js"), false);
    ASSERT_TRUE(parseResult.script.hasValue());
    EXPECT_EQ(parseResult.script.value()->source(), scriptSource);

    auto execution = Evaluator::execute(g_context.get(), [](ExecutionStateRef* state, ScriptRef* script) -> ValueRef* { return script->execute(state); }, parseResult.script.get());
    ASSERT_TRUE(execution.isSuccessful());
    EXPECT_TRUE(execution.result->isNumber());
    EXPECT_EQ(execution.result->asNumber(), 0xd800);
}

TEST(EvalScript, ScriptSourceEncodingIndependentExecution)
{
    const char ascii[] = "40 + 2";
    const char utf8[] = "'\xF0\x9F\x98\x80'.length + 40";
    const char16_t utf16[] = { u'\'', 0xd83d, 0xde00, u'\'', u'.', u'l', u'e', u'n', u'g', u't', u'h', u' ', u'+', u' ', u'4', u'0' };
    ScriptSourceRef* sources[] = {
        ScriptSourceRef::createFromASCII(ascii, sizeof(ascii) - 1),
        ScriptSourceRef::createFromUTF8(utf8, sizeof(utf8) - 1),
        ScriptSourceRef::createFromUTF16(utf16, sizeof(utf16) / sizeof(utf16[0])),
    };

    for (size_t i = 0; i < sizeof(sources) / sizeof(sources[0]); ++i) {
        auto parseResult = g_context->scriptParser()->initializeScript(sources[i], StringRef::createFromASCII("encoding.js"), false);
        ASSERT_TRUE(parseResult.script.hasValue());
        auto execution = Evaluator::execute(g_context.get(), [](ExecutionStateRef* state, ScriptRef* script) -> ValueRef* { return script->execute(state); }, parseResult.script.get());
        ASSERT_TRUE(execution.isSuccessful());
        EXPECT_TRUE(execution.result->isNumber());
        EXPECT_EQ(execution.result->asNumber(), 42);
    }
}

TEST(EvalScript, ScriptSourceUTF8BoundaryAndLazyFunction)
{
    std::string source;
    for (size_t i = 0; i < 160; ++i) {
        source += "// \xF0\x9F\x98\x80\n";
    }
    source += "function outer() { return function inner() { return 42; }; } outer()();";

    ScriptSourceRef* scriptSource = ScriptSourceRef::createFromUTF8(source.data(), source.length());
    ASSERT_GT(scriptSource->length(), 256u);
    auto parseResult = g_context->scriptParser()->initializeScript(scriptSource, StringRef::createFromASCII("utf8-boundary.js"), false);
    ASSERT_TRUE(parseResult.script.hasValue());

    auto execution = Evaluator::execute(g_context.get(), [](ExecutionStateRef* state, ScriptRef* script) -> ValueRef* { return script->execute(state); }, parseResult.script.get());
    ASSERT_TRUE(execution.isSuccessful());
    EXPECT_EQ(execution.result->asNumber(), 42);
}

TEST(EvalScript, CodeBlockMetadataSurvivesLazyCompilationAndCollection)
{
    const std::string nestedSource = "function nested({x}, ...rest) { return captured + x + rest.length; }";
    std::string source;
    for (size_t i = 0; i < 160; ++i) {
        source += "// \xF0\x9F\x98\x80\n";
    }
    source += "function compactCodeBlockOuter(a, b) { arguments[0] = a + 1; let captured = a + b; "
              "class Box { #value = captured; read() { return this.#value; } } ";
    source += nestedSource + " return {nested, Box}; } globalThis.compactScopeFunctions = [";
    for (size_t i = 0; i < 24; ++i) {
        source += "function(a,b) { var local=a+b; return function(change) {"
                  "if(change) eval('local += 1; arguments[0] = false'); return local; }; },"
                  "function(a,b) { var local=a-b; return function(change) {"
                  "if(change) eval('local -= 1; arguments[0] = false'); return local; }; },"
                  "function(a,b) { let local=a+b; return function(change) {"
                  "if(change) eval('local += 1; arguments[0] = false'); return local; }; },"
                  "function(a,b) { let local=a-b; return function(change) {"
                  "if(change) eval('local -= 1; arguments[0] = false'); return local; }; },";
    }
    source += "]; 'ready';";
    EXPECT_EQ(evalScript(g_context.get(), StringRef::createFromUTF8(source.data(), source.size()),
                         StringRef::createFromASCII("compact-code-block.js"), false),
              "ready");
    Memory::gc();
    Memory::gc();
    EXPECT_EQ(evalScript(g_context.get(), StringRef::createFromASCII("compactScopeFunctions.every(function(f) { return f.length === 2 && "
                                                                     "f.toString().indexOf('function(a,b)') === 0; }) && "
                                                                     "compactCodeBlockOuter.name === 'compactCodeBlockOuter';"),
                         StringRef::createFromASCII("compact-cold-reflection.js"), false),
              "true");
    Memory::gc();
    EXPECT_EQ(evalScript(g_context.get(), StringRef::createFromASCII("globalThis.compactCodeBlockKeep = compactCodeBlockOuter(10, 20); 'ready';"),
                         StringRef::createFromASCII("compact-code-block-call.js"), false),
              "ready");
    Memory::gc();
    Memory::gc();
    EXPECT_EQ(evalScript(g_context.get(), StringRef::createFromASCII("compactCodeBlockKeep.nested({x: 7}, 8, 9) + '|' + new compactCodeBlockKeep.Box().read();"),
                         StringRef::createFromASCII("compact-code-block-read.js"), false),
              "40|31");
    EXPECT_EQ(evalScript(g_context.get(), StringRef::createFromASCII("compactCodeBlockKeep.nested.toString();"),
                         StringRef::createFromASCII("compact-code-block-source.js"), false),
              nestedSource);
    EXPECT_EQ(evalScript(g_context.get(), StringRef::createFromASCII("globalThis.compactScopeClosures = compactScopeFunctions.map(function(f) { return f(10, 3); }); 'ready';"),
                         StringRef::createFromASCII("compact-scope-call.js"), false),
              "ready");
    Memory::gc();
    Memory::gc();
    EXPECT_EQ(evalScript(g_context.get(), StringRef::createFromASCII("compactScopeClosures.every(function(f,i) { return f(true) === (i % 2 ? 6 : 14); }) && "
                                                                     "compactScopeClosures.every(function(f,i) { return f(false) === (i % 2 ? 6 : 14); }) && "
                                                                     "compactScopeFunctions.every(function(f,i) { return f(20, 5)(false) === (i % 2 ? 15 : 25); });"),
                         StringRef::createFromASCII("compact-scope-eval.js"), false),
              "true");
    EXPECT_EQ(evalScript(g_context.get(), StringRef::createFromASCII("globalThis.compactTag = function(strings) { return strings; }; "
                                                                     "globalThis.compactTagged = function compactTagged(value) { return compactTag`value:${value}`; }; "
                                                                     "globalThis.compactTagKeep = compactTagged(1); 'ready';"),
                         StringRef::createFromASCII("compact-tag-cache.js"), false),
              "ready");
    Memory::gc();
    Memory::gc();
    EXPECT_EQ(evalScript(g_context.get(), StringRef::createFromASCII("[compactTagged(2) === compactTagKeep, compactTagKeep.raw[0], "
                                                                     "compactTagged.name, compactTagged.length, Math.max.name, Math.max.length, "
                                                                     "Function('a', 'b', 'return a+b').name].join('|');"),
                         StringRef::createFromASCII("compact-tag-cache-read.js"), false),
              "true|value:|compactTagged|1|max|2|anonymous");
    std::string largeScope = "globalThis.compactLargeScope = function(seed) {";
    for (size_t i = 128; i > 0; --i) {
        largeScope += "var compactLocal" + std::to_string(i - 1) + " = seed + " + std::to_string(i - 1) + ";";
    }
    largeScope += "return {read:function(delta) { eval('compactLocal0 += delta'); return compactLocal0 + compactLocal127; },"
                  "argument:()=>arguments[0], missing:()=>typeof compactAbsentName}; }; 'ready';";
    EXPECT_EQ(evalScript(g_context.get(), StringRef::createFromUTF8(largeScope.data(), largeScope.size()),
                         StringRef::createFromASCII("compact-large-scope.js"), false),
              "ready");
    Memory::gc();
    Memory::gc();
    EXPECT_EQ(evalScript(g_context.get(), StringRef::createFromASCII("globalThis.compactLargeScopeKeep = compactLargeScope(10); 'ready';"),
                         StringRef::createFromASCII("compact-large-scope-call.js"), false),
              "ready");
    Memory::gc();
    Memory::gc();
    EXPECT_EQ(evalScript(g_context.get(), StringRef::createFromASCII("[compactLargeScopeKeep.read(3), compactLargeScopeKeep.argument(), compactLargeScopeKeep.missing()].join('|');"),
                         StringRef::createFromASCII("compact-large-scope-read.js"), false),
              "150|10|undefined");
    evalScript(g_context.get(), StringRef::createFromASCII("delete globalThis.compactTagKeep; delete globalThis.compactTagged; delete globalThis.compactTag; delete globalThis.compactLargeScopeKeep; delete globalThis.compactLargeScope; delete globalThis.compactScopeClosures; delete globalThis.compactScopeFunctions; delete globalThis.compactCodeBlockKeep; delete globalThis.compactCodeBlockOuter;"),
               StringRef::createFromASCII("compact-code-block-cleanup.js"), false);
}

TEST(EvalScript, ScriptSourceUTF8KeywordAcrossWindow)
{
    std::string source = "// \xC3\xA9\n";
    const std::string beforeClass = "globalThis.WindowClass = class { ";
    // Put "static" across the 1024-code-unit decoding window boundary.
    source += std::string(1022 - 5 - beforeClass.length(), ' ');
    source += beforeClass;
    source += "static get value() { return 42; } }; WindowClass.value;";

    ScriptSourceRef* scriptSource = ScriptSourceRef::createFromUTF8(source.data(), source.length());
    auto parseResult = g_context->scriptParser()->initializeScript(scriptSource, StringRef::createFromASCII("utf8-keyword-boundary.js"), false);
    ASSERT_TRUE(parseResult.script.hasValue());
    auto execution = Evaluator::execute(g_context.get(), [](ExecutionStateRef* state, ScriptRef* script) -> ValueRef* { return script->execute(state); }, parseResult.script.get());
    ASSERT_TRUE(execution.isSuccessful());
    EXPECT_EQ(execution.result->asNumber(), 42);
}

TEST(EvalScript, ScriptSourceUTF8IndexBoundary)
{
    // A source whose text is mostly ASCII is kept as the UTF-8 bytes it came from, and a
    // range of it is decoded by walking those bytes from the nearest entry of an index
    // that holds one byte offset per 512 code units. The comment below is 511 code units
    // long("//" plus 509 characters), so the surrogate pair of the emoji behind it covers
    // the code units 511 and 512 -- the second index entry lands on a trail surrogate,
    // the one position a cursor cannot be rebuilt from the byte offset alone.
    std::string text = "//" + std::string(509, 'c') + "\xF0\x9F\x98\x80\n";
    // a class expression rather than a declaration, the text below is run twice in the
    // same context and a lexical declaration cannot be repeated there
    text += "globalThis.Boxed = class Boxed { constructor(v) { this.v = v; } get doubled() { return this.v * 2; } };\n";
    text += "function lazy(a) { return `${a}\xC3\xA9`; }\n";
    text += "lazy(new Boxed(21).doubled) + '|' + lazy.toString() + '|' + Boxed.toString();";

    ScriptSourceRef* scriptSource = ScriptSourceRef::createFromUTF8(text.data(), text.length());
    // the emoji costs two bytes more than its two code units and the accent one more than
    // its one, which is what makes the bytes the smaller of the two representations
    EXPECT_EQ(scriptSource->storageLength(), scriptSource->length() + 3);

    auto parseResult = g_context->scriptParser()->initializeScript(scriptSource, StringRef::createFromASCII("utf8-index-boundary.js"), false);
    ASSERT_TRUE(parseResult.script.hasValue());
    auto execution = Evaluator::execute(g_context.get(), [](ExecutionStateRef* state, ScriptRef* script) -> ValueRef* { return script->execute(state); }, parseResult.script.get());
    ASSERT_TRUE(execution.isSuccessful());

    // the very same text given as a string is stored flat, and both storages have to
    // produce the same text for a lazily parsed function body and for a class source
    auto expected = evalScript(g_context.get(), StringRef::createFromUTF8(text.data(), text.length()), StringRef::createFromASCII("utf8-index-boundary-flat.js"), false);
    EXPECT_EQ(execution.result->asString()->toStdUTF8String(), expected);
    EXPECT_NE(expected.find("function lazy(a) { return `${a}\xC3\xA9`; }"), std::string::npos);
}

TEST(EvalScript, ScriptSourceFromString)
{
    StringRef* text = StringRef::createFromUTF8("'\xF0\x9F\x98\x80'.length + 40", strlen("'\xF0\x9F\x98\x80'.length + 40"));
    ScriptSourceRef* scriptSource = ScriptSourceRef::createFromString(text);
    // createFromString keeps the given string as is, it reports how the content is stored
    EXPECT_EQ(scriptSource->string(), text);
    EXPECT_EQ(scriptSource->length(), text->length());
    EXPECT_EQ(scriptSource->storageLength(), text->length());
    EXPECT_EQ(scriptSource->encoding(), ScriptSourceRef::Encoding::UTF16);

    auto parseResult = g_context->scriptParser()->initializeScript(scriptSource, StringRef::createFromASCII("from-string.js"), false);
    ASSERT_TRUE(parseResult.script.hasValue());
    EXPECT_EQ(parseResult.script.value()->source(), scriptSource);
    EXPECT_EQ(parseResult.script.value()->sourceCode(), text);

    auto execution = Evaluator::execute(g_context.get(), [](ExecutionStateRef* state, ScriptRef* script) -> ValueRef* { return script->execute(state); }, parseResult.script.get());
    ASSERT_TRUE(execution.isSuccessful());
    EXPECT_EQ(execution.result->asNumber(), 42);
}

TEST(EvalScript, ScriptSourceNestedEvalAndFunctionConstructor)
{
    // eval and `new Function` inside a ScriptSource backed script build their own sources
    // the names are unique because every test shares one global object
    const char source[] = "var nestedMarker = '\xF0\x9F\x98\x80';"
                          "var nestedFromEval = eval('nestedMarker.length + 1');"
                          "var nestedMade = new Function('a', 'return a + nestedMarker.length;');"
                          "nestedFromEval + nestedMade(10) + ':' + nestedMade.toString();";
    ScriptSourceRef* scriptSource = ScriptSourceRef::createFromUTF8(source, sizeof(source) - 1);
    auto parseResult = g_context->scriptParser()->initializeScript(scriptSource, StringRef::createFromASCII("nested-eval.js"), false);
    ASSERT_TRUE(parseResult.script.hasValue());

    auto execution = Evaluator::execute(g_context.get(), [](ExecutionStateRef* state, ScriptRef* script) -> ValueRef* { return script->execute(state); }, parseResult.script.get());
    ASSERT_TRUE(execution.isSuccessful());

    // the same script parsed from a plain string must give the very same result,
    // Function.prototype.toString of the generated function included
    auto expected = evalScript(g_context.get(), StringRef::createFromUTF8(source, sizeof(source) - 1), StringRef::createFromASCII("nested-eval-plain.js"), false);
    EXPECT_EQ(execution.result->asString()->toStdUTF8String(), expected);
}

TEST(EvalScript, Run2)
{
    auto s = evalScript(g_context.get(), StringRef::createFromASCII("'1' - 1"), StringRef::createFromASCII("test.js"), false);
    EXPECT_EQ(s, "0");
}

TEST(EvalScript, Run3)
{
    // local eval call
    auto s1 = evalScript(g_context.get(), StringRef::createFromASCII(R"(
    var code = 'function tt() { throw new Error(); }; tt();';
    eval(code);
    )"),
                         StringRef::createFromASCII("evalTest.js"), false);
    EXPECT_EQ(s1, "Uncaught Error:\neval code (1:22)\neval code (1:39)\nevalTest.js (3:5)\n");

    // global eval call
    auto s2 = evalScript(g_context.get(), StringRef::createFromASCII(R"(
    var code = 'function tt() { throw new Error(); }; tt();';
    var indirectEval = eval;
    indirectEval(code);
    )"),
                         StringRef::createFromASCII("evalTest2.js"), false);
    EXPECT_EQ(s2, "Uncaught Error:\neval code (1:22)\neval code (1:39)\n");
}

TEST(EvalScript, ArrayPrototypeDoesNotHaveFromAsync)
{
    auto result = evalScript(g_context.get(), StringRef::createFromASCII("Object.prototype.hasOwnProperty.call(Array.prototype, 'fromAsync')"), StringRef::createFromASCII("array-from-async.js"), false);
    EXPECT_EQ(result, "false");
}

TEST(EvalScript, ClassInitializerThisBinding)
{
    const char source[] = R"JS(
        (() => {
            function check(value) { if (!value) throw new Error('initializer this'); }
            class Base {
                static get self() { return this; }
                get self() { return this; }
            }
            function make() {
                class D extends Base {
                    static direct = this;
                    static inherited = super.self;
                    static computed = super['self'];
                    static arrow = () => this;
                    static superArrow = () => super.self;
                    static evaluated = eval('this');
                    static {
                        check(this === D);
                        check(super.self === D);
                        check((() => (() => this)())() === D);
                        check((() => super['self'])() === D);
                        check(eval('this') === D);
                        this.blockArrow = () => this;
                    }
                    direct = this;
                    inherited = super.self;
                    arrow = () => this;
                    superArrow = () => super.self;
                    evaluated = eval('this');
                }
                check(D.direct === D && D.inherited === D && D.computed === D);
                check(D.arrow() === D && D.superArrow() === D);
                check(D.evaluated === D && D.blockArrow() === D);
                const instance = new D;
                check(instance.direct === instance && instance.inherited === instance);
                check(instance.arrow() === instance && instance.superArrow() === instance);
                check(instance.evaluated === instance);
            }
            // Keep the initializer's syntactic parent a class constructor.
            const body = make.toString().slice(make.toString().indexOf('{') + 1, -1);
            const Outer = eval('(class { constructor() {' + body + '} })');
            new Outer;
            const Derived = eval('(class extends Base { constructor() {' + body + '; super();} })');
            new Derived;
            new class { constructor() { class D { static { this; } } } };
            new class { constructor() { class D { static x = this; } } };
            return true;
        })();
    )JS";
    auto* script = StringRef::createFromASCII(source);
    auto* fileName = StringRef::createFromASCII("class-initializer-this.js");
    EXPECT_EQ(evalScript(g_context.get(), script, fileName, false), "true");
#if defined(ENABLE_CODE_CACHE)
    auto freshContext = ContextRef::create(g_instance.get());
    EXPECT_EQ(evalScript(freshContext.get(), script, fileName, false), "true");
#endif
}

TEST(EvalScript, ClassInitializerPreservesConstructorThisTDZ)
{
    const char source[] = R"JS(
        (() => {
            let checks = 0;
            class C extends Object {
                constructor() {
                    const read = () => (() => this)();
                    try { read(); } catch (e) {
                        if (!(e instanceof ReferenceError)) throw e;
                        ++checks;
                    }
                    class D { static self = (() => this)(); }
                    if (D.self !== D) throw new Error('static this before super');
                    super();
                    if (read() !== this) throw new Error('constructor arrow this');
                    ++checks;
                }
            }
            new C;
            return checks === 2;
        })();
    )JS";
    EXPECT_EQ(evalScript(g_context.get(), StringRef::createFromASCII(source),
                         StringRef::createFromASCII("class-initializer-this-tdz.js"), false),
              "true");
}

TEST(EvalScript, ParseError)
{
    auto s = evalScript(g_context.get(), StringRef::createFromASCII("."), StringRef::createFromASCII("test.js"), false);
    EXPECT_TRUE(s.find("SyntaxError") != std::string::npos);
}

TEST(EvalScript, RuntimeError)
{
    auto s = evalScript(g_context.get(), StringRef::createFromASCII("throw 1"), StringRef::createFromASCII("test.js"), false);
    EXPECT_TRUE(s.find("Uncaught 1") == 0);
}

TEST(EvalScript, SloppyModeTailCallKeepsCallerFrame)
{
    // ECMA-262 IsInTailPosition only recognizes tail calls in strict mode code,
    // so a sloppy mode caller stays on the stack even with TCO enabled: it is
    // still reported by Function.prototype.caller and appears in stack traces.
    const char* callerSource = "function inner() { return inner.caller.name; }\n"
                               "function outer() { return inner(); }\n"
                               "outer();";
    EXPECT_EQ(evalScript(g_context.get(), StringRef::createFromASCII(callerSource, strlen(callerSource)), StringRef::createFromASCII("sloppy-tail-call-caller.js"), false), "outer");

    const char* stackSource = "function thrower() { throw new Error('x'); }\n"
                              "function tail() { return thrower(); }\n"
                              "tail();";
    auto s = evalScript(g_context.get(), StringRef::createFromASCII(stackSource, strlen(stackSource)), StringRef::createFromASCII("sloppy-tail-call-stack.js"), false);
    EXPECT_TRUE(s.find("Uncaught Error: x") == 0);
    EXPECT_TRUE(s.find("sloppy-tail-call-stack.js (1:") != std::string::npos);
    EXPECT_TRUE(s.find("sloppy-tail-call-stack.js (2:") != std::string::npos);
    EXPECT_TRUE(s.find("sloppy-tail-call-stack.js (3:") != std::string::npos);
}

TEST(Object, ConstructorName)
{
    ObjectRef* testObj = eval(g_context.get(), StringRef::createFromASCII("function foo(){}; var ctorNameTest = new foo(); ctorNameTest;"))->asObject();
    Evaluator::execute(g_context.get(), [](ExecutionStateRef* state, ObjectRef* testObj) -> ValueRef* {
        StringRef* c = testObj->constructorName(state);
        EXPECT_TRUE(c->toStdUTF8String() == "foo");
        return ValueRef::createUndefined(); }, testObj);

    testObj = eval(g_context.get(), StringRef::createFromASCII("ctorNameTest = {}; ctorNameTest;"))->asObject();
    Evaluator::execute(g_context.get(), [](ExecutionStateRef* state, ObjectRef* testObj) -> ValueRef* {
        StringRef* c = testObj->constructorName(state);
        EXPECT_TRUE(c->toStdUTF8String() == "Object");
        return ValueRef::createUndefined(); }, testObj);

    testObj = eval(g_context.get(), StringRef::createFromASCII("var ctorNameTest = new foo(); ctorNameTest.__proto__=null; ctorNameTest;"))->asObject();
    Evaluator::execute(g_context.get(), [](ExecutionStateRef* state, ObjectRef* testObj) -> ValueRef* {
        StringRef* c = testObj->constructorName(state);
        EXPECT_TRUE(c->toStdUTF8String() == "foo");
        return ValueRef::createUndefined(); }, testObj);

    testObj = eval(g_context.get(), StringRef::createFromASCII("var ctorNameTest = {}; ctorNameTest.__proto__=foo.prototype; ctorNameTest;"))->asObject();
    Evaluator::execute(g_context.get(), [](ExecutionStateRef* state, ObjectRef* testObj) -> ValueRef* {
        StringRef* c = testObj->constructorName(state);
        EXPECT_TRUE(c->toStdUTF8String() == "foo");
        return ValueRef::createUndefined(); }, testObj);

    testObj = eval(g_context.get(), StringRef::createFromASCII("class foobar{};  ctorNameTest = new foobar(); ctorNameTest;"))->asObject();
    Evaluator::execute(g_context.get(), [](ExecutionStateRef* state, ObjectRef* testObj) -> ValueRef* {
        StringRef* c = testObj->constructorName(state);
        EXPECT_TRUE(c->toStdUTF8String() == "foobar");
        return ValueRef::createUndefined(); }, testObj);

    testObj = eval(g_context.get(), StringRef::createFromASCII("ctorNameTest = new foobar(); ctorNameTest.__proto__=foo.prototype;  ctorNameTest;"))->asObject();
    Evaluator::execute(g_context.get(), [](ExecutionStateRef* state, ObjectRef* testObj) -> ValueRef* {
        StringRef* c = testObj->constructorName(state);
        EXPECT_TRUE(c->toStdUTF8String() == "foobar");
        return ValueRef::createUndefined(); }, testObj);

    testObj = eval(g_context.get(), StringRef::createFromASCII("ctorNameTest = new foobar(); ctorNameTest.__proto__=null;  ctorNameTest;"))->asObject();
    Evaluator::execute(g_context.get(), [](ExecutionStateRef* state, ObjectRef* testObj) -> ValueRef* {
        StringRef* c = testObj->constructorName(state);
        EXPECT_TRUE(c->toStdUTF8String() == "foobar");
        return ValueRef::createUndefined(); }, testObj);
}

TEST(FunctionObject, Consturct)
{
    FunctionObjectRef* fn = Evaluator::execute(g_context.get(), [](ExecutionStateRef* state) -> ValueRef* {
                                FunctionObjectRef::NativeFunctionInfo nativeFunctionInfo(AtomicStringRef::create(g_context.get(), "test"), [](ExecutionStateRef* state, ValueRef* thisValue, size_t argc, ValueRef** argv, OptionalRef<ObjectRef> newTarget) -> ValueRef* {
                                                                                             EXPECT_TRUE(newTarget.hasValue());
                                                                                             ObjectRef* obj = ObjectRef::create(state, newTarget->asFunctionObject()->getFunctionPrototype(state)->asObject());
                                                                                             return obj; }, 0, true, true);
                                return FunctionObjectRef::create(state, nativeFunctionInfo);
                            }).result->asFunctionObject();

    Evaluator::execute(g_context.get(), [](ExecutionStateRef* state, FunctionObjectRef* fn) -> ValueRef* {
        ObjectRef* obj = fn->construct(state, 0, nullptr)->asObject();
        EXPECT_TRUE(obj->instanceOf(state, fn));
        return ValueRef::createUndefined(); }, fn);
}

TEST(FunctionObject, CallConsturctor)
{
    eval(g_context.get(), StringRef::createFromASCII("function callconstructortestFunction() {}  this.testFunction = callconstructortestFunction;"));
    eval(g_context.get(), StringRef::createFromASCII("class callconstructortest{};  this.testClass = callconstructortest;"));
    eval(g_context.get(), StringRef::createFromASCII("class callconstructortest2 extends callconstructortest{ #pri; constructor() { super(); this.#pri = 123; } read() { return this.#pri; } }; this.testClass2 = callconstructortest2;"));
    Evaluator::execute(g_context.get(), [](ExecutionStateRef* state) -> ValueRef* {
        auto testClass = state->context()->globalObject()->get(state, StringRef::createFromASCII("testClass"));
        ObjectRef* obj = ObjectRef::create(state);
        testClass->callConstructor(state, obj, 0, nullptr);
        EXPECT_TRUE(obj->instanceOf(state, testClass));

        auto testClass2 = state->context()->globalObject()->get(state, StringRef::createFromASCII("testClass2"));
        ObjectRef* obj2 = ObjectRef::create(state);
        testClass2->callConstructor(state, obj2, 0, nullptr);
        EXPECT_TRUE(obj2->instanceOf(state, testClass2));
        EXPECT_TRUE(obj2->get(state, StringRef::createFromASCII("read"))->call(state, obj2, 0, nullptr)->asNumber() == 123);

        auto testFunction = state->context()->globalObject()->get(state, StringRef::createFromASCII("testFunction"));
        ObjectRef* obj3 = ObjectRef::create(state);
        testFunction->callConstructor(state, obj3, 0, nullptr);
        EXPECT_TRUE(obj3->instanceOf(state, testFunction));

        return ValueRef::createUndefined();
    });

    eval(g_context.get(), StringRef::createFromASCII("class callconstructortest3 extends Number { constructor() { super(); this.baseProperty = 123 } };"));
    eval(g_context.get(), StringRef::createFromASCII("class callconstructortest4 extends callconstructortest3{ #pri; constructor() { super(); this.#pri = 123; } read() { return this.#pri + this.baseProperty; } }; this.testClass = callconstructortest4;"));

    Evaluator::execute(g_context.get(), [](ExecutionStateRef* state) -> ValueRef* {
        auto testClass = state->context()->globalObject()->get(state, StringRef::createFromASCII("testClass"));
        ObjectRef* obj = ObjectRef::create(state);
        testClass->callConstructor(state, obj, 0, nullptr);
        EXPECT_TRUE(obj->get(state, StringRef::createFromASCII("read"))->call(state, obj, 0, nullptr)->asNumber() == 123 * 2);
        EXPECT_TRUE(obj->instanceOf(state, testClass));
        EXPECT_TRUE(obj->instanceOf(state, state->context()->globalObject()->number()));

        return ValueRef::createUndefined();
    });
}

TEST(ObjectTemplate, Basic1)
{
    ObjectTemplateRef* tpl = ObjectTemplateRef::create();

    EXPECT_TRUE(tpl->isObjectTemplate());
    EXPECT_FALSE(tpl->isFunctionTemplate());

    int a = 100;
    int* testPtr = &a;

    tpl->setInstanceExtraData(testPtr);

    tpl->set(StringRef::createFromASCII("asdf"), StringRef::createFromASCII("asdfData"), false, false, false);

    ObjectTemplateRef* another = ObjectTemplateRef::create();
    tpl->set(StringRef::createFromASCII("another"), another, false, false, false);


    ObjectRef* obj = tpl->instantiate(g_context.get());

    EXPECT_TRUE(obj->extraData() == testPtr);

    Evaluator::execute(g_context.get(), [](ExecutionStateRef* state, ObjectRef* obj) -> ValueRef* {
        auto desc = obj->getOwnPropertyDescriptor(state, StringRef::createFromASCII("asdf"));
        auto value = desc->asObject()->get(state, StringRef::createFromASCII("value"));
        EXPECT_TRUE(value->asString()->equalsWithASCIIString("asdfData", 8));

        value = desc->asObject()->get(state, StringRef::createFromASCII("writable"));
        EXPECT_TRUE(value->isFalse());

        value = desc->asObject()->get(state, StringRef::createFromASCII("enumerable"));
        EXPECT_TRUE(value->isFalse());

        value = desc->asObject()->get(state, StringRef::createFromASCII("configurable"));
        EXPECT_TRUE(value->isFalse());

        desc = obj->getOwnPropertyDescriptor(state, StringRef::createFromASCII("another"));
        EXPECT_TRUE(desc->asObject()->get(state, StringRef::createFromASCII("value"))->isObject());

        value = desc->asObject()->get(state, StringRef::createFromASCII("writable"));
        EXPECT_TRUE(value->isFalse());

        value = desc->asObject()->get(state, StringRef::createFromASCII("enumerable"));
        EXPECT_TRUE(value->isFalse());

        value = desc->asObject()->get(state, StringRef::createFromASCII("configurable"));
        EXPECT_TRUE(value->isFalse());

        return ValueRef::createUndefined(); }, obj);
}

TEST(ObjectTemplate, Basic2)
{
    ObjectTemplateRef* tpl = ObjectTemplateRef::create();

    auto getter = FunctionTemplateRef::create(AtomicStringRef::emptyAtomicString(), 1, true, true, [](ExecutionStateRef* state, ValueRef* thisValue, size_t argc, ValueRef** argv, OptionalRef<ObjectRef> newTarget) -> ValueRef* {
        return ValueRef::create(12);
    });

    tpl->setAccessorProperty(StringRef::createFromASCII("asdf"), getter, nullptr, false, true);

    auto getter2 = FunctionTemplateRef::create(AtomicStringRef::emptyAtomicString(), 1, true, true, [](ExecutionStateRef* state, ValueRef* thisValue, size_t argc, ValueRef** argv, OptionalRef<ObjectRef> newTarget) -> ValueRef* {
        return (ValueRef*)thisValue->asObject()->extraData();
    });
    auto setter = FunctionTemplateRef::create(AtomicStringRef::emptyAtomicString(), 1, true, true, [](ExecutionStateRef* state, ValueRef* thisValue, size_t argc, ValueRef** argv, OptionalRef<ObjectRef> newTarget) -> ValueRef* {
        thisValue->asObject()->setExtraData(argv[0]);
        return ValueRef::createUndefined();
    });
    tpl->setAccessorProperty(StringRef::createFromASCII("asdf2"), getter2, setter, false, true);

    ObjectRef* obj = tpl->instantiate(g_context.get());

    Evaluator::execute(g_context.get(), [](ExecutionStateRef* state, ObjectRef* obj) -> ValueRef* {
        auto desc = obj->getOwnPropertyDescriptor(state, StringRef::createFromASCII("asdf"));

        auto value = desc->asObject()->get(state, StringRef::createFromASCII("enumerable"));
        EXPECT_TRUE(value->isFalse());

        value = desc->asObject()->get(state, StringRef::createFromASCII("configurable"));
        EXPECT_TRUE(value->isTrue());

        value = desc->asObject()->get(state, StringRef::createFromASCII("get"));
        EXPECT_TRUE(value->isFunctionObject());

        value = desc->asObject()->get(state, StringRef::createFromASCII("set"));
        EXPECT_TRUE(value->isUndefined());

        EXPECT_TRUE(obj->get(state, StringRef::createFromASCII("asdf"))->equalsTo(state, ValueRef::create(12)));

        obj->set(state, StringRef::createFromASCII("asdf2"), StringRef::createFromASCII("test"));
        EXPECT_TRUE(obj->get(state, StringRef::createFromASCII("asdf2"))->equalsTo(state, StringRef::createFromASCII("test")));

        return ValueRef::createUndefined(); }, obj);
}

TEST(ObjectTemplate, Basic3)
{
    ObjectTemplateRef* tpl = ObjectTemplateRef::create();

    class TestNativeDataAccessorPropertyData : public ObjectRef::NativeDataAccessorPropertyData {
    public:
        TestNativeDataAccessorPropertyData()
            : ObjectRef::NativeDataAccessorPropertyData(false, false, false, nullptr, nullptr)
        {
            number = 10;
        }
        double number;
    };

    TestNativeDataAccessorPropertyData* data = new TestNativeDataAccessorPropertyData();
    data->m_isConfigurable = false;
    data->m_isEnumerable = false;
    data->m_isWritable = true;
    data->m_getter = [](ExecutionStateRef* state, ObjectRef* self, ValueRef* receiver, ObjectRef::NativeDataAccessorPropertyData* data) -> ValueRef* {
        return ValueRef::create(((TestNativeDataAccessorPropertyData*)data)->number);
    };

    data->m_setter = [](ExecutionStateRef* state, ObjectRef* self, ValueRef* receiver, ObjectRef::NativeDataAccessorPropertyData* data, ValueRef* setterInputData) -> bool {
        ((TestNativeDataAccessorPropertyData*)data)->number = setterInputData->toNumber(state) * 2;
        return true;
    };

    tpl->setNativeDataAccessorProperty(StringRef::createFromASCII("asdf"), data, true);

    class TestNativeDataAccessorPropertyData2 : public ObjectRef::NativeDataAccessorPropertyData {
    public:
        TestNativeDataAccessorPropertyData2()
            : ObjectRef::NativeDataAccessorPropertyData(false, false, false, nullptr, nullptr)
        {
            child = nullptr;
            parent = nullptr;
            value = ValueRef::createUndefined();

            getterCallCount = 0;
            setterCallCount = 0;
        }

        ObjectRef* child;
        ObjectRef* parent;
        ValueRef* value;

        int getterCallCount;
        int setterCallCount;
    };

    TestNativeDataAccessorPropertyData2* data2 = new TestNativeDataAccessorPropertyData2();
    data2->m_isConfigurable = false;
    data2->m_isEnumerable = false;
    data2->m_isWritable = true;
    data2->m_getter = [](ExecutionStateRef* state, ObjectRef* self, ValueRef* receiver, ObjectRef::NativeDataAccessorPropertyData* data) -> ValueRef* {
        if (((TestNativeDataAccessorPropertyData2*)data)->getterCallCount == 0) {
            EXPECT_TRUE(((TestNativeDataAccessorPropertyData2*)data)->parent == self);
            EXPECT_TRUE(((TestNativeDataAccessorPropertyData2*)data)->child == receiver);
        }
        ((TestNativeDataAccessorPropertyData2*)data)->getterCallCount++;
        return ((TestNativeDataAccessorPropertyData2*)data)->value;
    };

    data2->m_setter = [](ExecutionStateRef* state, ObjectRef* self, ValueRef* receiver, ObjectRef::NativeDataAccessorPropertyData* data, ValueRef* setterInputData) -> bool {
        ((TestNativeDataAccessorPropertyData2*)data)->setterCallCount++;
        ((TestNativeDataAccessorPropertyData2*)data)->value = ValueRef::create(setterInputData->asNumber() * 2);
        EXPECT_TRUE(((TestNativeDataAccessorPropertyData2*)data)->parent == self);
        EXPECT_TRUE(((TestNativeDataAccessorPropertyData2*)data)->child == receiver);
        return true;
    };

    tpl->setNativeDataAccessorProperty(StringRef::createFromASCII("asdf2"), data2, true);

    ObjectRef* obj = tpl->instantiate(g_context.get());

    Evaluator::execute(g_context.get(), [](ExecutionStateRef* state, ObjectRef* obj, TestNativeDataAccessorPropertyData2* data2, ObjectTemplateRef* tpl) -> ValueRef* {
        auto desc = obj->getOwnPropertyDescriptor(state, StringRef::createFromASCII("asdf"));

        auto value = desc->asObject()->get(state, StringRef::createFromASCII("enumerable"));
        EXPECT_TRUE(value->isFalse());

        value = desc->asObject()->get(state, StringRef::createFromASCII("configurable"));
        EXPECT_TRUE(value->isFalse());

        value = desc->asObject()->get(state, StringRef::createFromASCII("writable"));
        EXPECT_TRUE(value->isTrue());

        obj->set(state, StringRef::createFromASCII("asdf"), ValueRef::create(20));

        EXPECT_TRUE(obj->get(state, StringRef::createFromASCII("asdf"))->equalsTo(state, ValueRef::create(40)));

        auto obj2 = ObjectRef::create(state);
        tpl->installTo(state->context(), obj2);

        desc = obj2->getOwnPropertyDescriptor(state, StringRef::createFromASCII("asdf"));

        value = desc->asObject()->get(state, StringRef::createFromASCII("enumerable"));
        EXPECT_TRUE(value->isFalse());

        value = desc->asObject()->get(state, StringRef::createFromASCII("configurable"));
        EXPECT_TRUE(value->isFalse());

        value = desc->asObject()->get(state, StringRef::createFromASCII("writable"));
        EXPECT_TRUE(value->isTrue());

        obj2->set(state, StringRef::createFromASCII("asdf"), ValueRef::create(20));

        EXPECT_TRUE(obj2->get(state, StringRef::createFromASCII("asdf"))->equalsTo(state, ValueRef::create(40)));

        ObjectRef* child = ObjectRef::create(state);
        child->setPrototype(state, obj);

        data2->child = child;
        data2->parent = obj;

        child->set(state, StringRef::createFromASCII("asdf2"), ValueRef::create(64));
        EXPECT_TRUE(data2->setterCallCount == 1);
        EXPECT_TRUE(data2->value->equalsTo(state, ValueRef::create(128)));

        child->get(state, StringRef::createFromASCII("asdf2"));
        EXPECT_TRUE(data2->getterCallCount == 1);

        EXPECT_TRUE(obj->hasOwnProperty(state, StringRef::createFromASCII("asdf2")));
        EXPECT_FALSE(child->hasOwnProperty(state, StringRef::createFromASCII("asdf2")));

        auto desc2 = obj->getOwnPropertyDescriptor(state, StringRef::createFromASCII("asdf2"));
        desc2 = state->context()->globalObject()->jsonStringify()->call(state, ValueRef::createUndefined(), 1, &desc2);
        EXPECT_TRUE(desc2->toString(state)->toStdUTF8String() == "{\"value\":128,\"writable\":true,\"enumerable\":false,\"configurable\":false}");

        return ValueRef::createUndefined(); }, obj, data2, tpl);

    // inline cache test if actsLikeJSGetterSetter is true
    Evaluator::execute(g_context.get(), [](ExecutionStateRef* state, ObjectRef* obj) -> ValueRef* {
        state->context()->globalObject()->set(state, StringRef::createFromASCII("asdf"), obj);
        return ValueRef::createUndefined(); }, obj);

    evalScript(g_context.get(), StringRef::createFromASCII("var t = {}; t.__proto__ = asdf;"
                                                           "for(let i = 0;i < 10; i++) { t.asdf = 3 }"),
               StringRef::createFromASCII("test"), false);


    Evaluator::execute(g_context.get(), [](ExecutionStateRef* state, ObjectRef* obj) -> ValueRef* {
        ValueRef* ret = state->context()->globalObject()->get(state, StringRef::createFromASCII("t"))->asObject()->get(state, StringRef::createFromASCII("asdf"));
        EXPECT_TRUE(ret->toNumber(state) == 6);
        state->context()->globalObject()->set(state, StringRef::createFromASCII("t"), ValueRef::createUndefined());
        state->context()->globalObject()->set(state, StringRef::createFromASCII("asdf"), ValueRef::createUndefined());
        return ValueRef::createUndefined(); }, obj);
}

TEST(ObjectTemplate, Basic4)
{
    ObjectTemplateRef* tpl = ObjectTemplateRef::create();

    ObjectTemplatePropertyHandlerConfiguration handler;
    handler.getter = [](ExecutionStateRef* state, ObjectRef* self, ValueRef* receiver, void* data, ValueRef* propertyName) -> OptionalRef<ValueRef> {
        if (propertyName->isString() && propertyName->asString()->equalsWithASCIIString("aaa", 3)) {
            return (ValueRef*)self->extraData();
        }
        if (propertyName->isString() && propertyName->asString()->equalsWithASCIIString("ccc", 3)) {
            return ValueRef::create(555.555);
        }
        return OptionalRef<ValueRef>();
    };

    handler.setter = [](ExecutionStateRef* state, ObjectRef* self, ValueRef* receiver, void* data, ValueRef* propertyName, ValueRef* value) -> OptionalRef<ValueRef> {
        if (propertyName->isString() && propertyName->asString()->equalsWithASCIIString("aaa", 3)) {
            self->setExtraData(value);
            return OptionalRef<ValueRef>(ValueRef::create(true));
        }

        if (propertyName->isString() && propertyName->asString()->equalsWithASCIIString("ccc", 3)) {
            self->setExtraData(ValueRef::create(123));
            return OptionalRef<ValueRef>(ValueRef::create(true));
        }

        return OptionalRef<ValueRef>();
    };

    handler.query = [](ExecutionStateRef* state, ObjectRef* self, ValueRef* receiver, void* data, ValueRef* propertyName) -> ObjectTemplatePropertyAttribute {
        if (propertyName->isString() && propertyName->asString()->equalsWithASCIIString("aaa", 3)) {
            return (ObjectTemplatePropertyAttribute)(ObjectTemplatePropertyAttribute::PropertyAttributeWritable | ObjectTemplatePropertyAttribute::PropertyAttributeEnumerable | ObjectTemplatePropertyAttribute::PropertyAttributeConfigurable);
        }
        if (propertyName->isString() && propertyName->asString()->equalsWithASCIIString("ccc", 3)) {
            return (ObjectTemplatePropertyAttribute)(ObjectTemplatePropertyAttribute::PropertyAttributeWritable);
        }
        return ObjectTemplatePropertyAttribute::PropertyAttributeNotExist;
    };

    handler.enumerator = [](ExecutionStateRef* state, ObjectRef* self, ValueRef* receiver, void* data) -> ValueVectorRef* {
        ValueVectorRef* v = ValueVectorRef::create(2);
        v->set(0, StringRef::createFromASCII("aaa"));
        v->set(1, StringRef::createFromASCII("ccc"));
        return v;
    };

    handler.deleter = [](ExecutionStateRef* state, ObjectRef* self, ValueRef* receiver, void* data, ValueRef* propertyName) -> OptionalRef<ValueRef> {
        if (propertyName->isString() && propertyName->asString()->equalsWithASCIIString("ddd", 3)) {
            return OptionalRef<ValueRef>(ValueRef::create(false));
        }

        return OptionalRef<ValueRef>();
    };

    handler.descriptor = [](ExecutionStateRef* state, ObjectRef* self, ValueRef* receiver, void* data, ValueRef* propertyName) -> OptionalRef<ValueRef> {
        if (propertyName->isString() && propertyName->asString()->equalsWithASCIIString("eee", 3)) {
            ObjectRef* desc = ObjectRef::create(state);
            desc->set(state, StringRef::createFromASCII("value"), ValueRef::createNull());
            return desc;
        }

        return OptionalRef<ValueRef>();
    };

    tpl->setNamedPropertyHandler(handler);

    ObjectRef* obj = tpl->instantiate(g_context.get());
    obj->setExtraData(ValueRef::create(123));

    Evaluator::execute(g_context.get(), [](ExecutionStateRef* state, ObjectRef* obj) -> ValueRef* {
        EXPECT_TRUE(obj->set(state, StringRef::createFromASCII("aaa"), ValueRef::createNull()));
        ValueRef* aaa = obj->get(state, StringRef::createFromASCII("aaa"));
        EXPECT_TRUE(aaa->isNull());

        ValueRef* bbb = obj->get(state, StringRef::createFromASCII("bbb"));
        EXPECT_TRUE(bbb->isUndefined());

        EXPECT_TRUE(obj->defineDataProperty(state, StringRef::createFromASCII("ccc"), ValueRef::create(333), true, true, true));
        ValueRef* cccResult = obj->get(state, StringRef::createFromASCII("aaa"));
        EXPECT_TRUE(cccResult->equalsTo(state, ValueRef::create(123)));

        ValueRef* desc = obj->getOwnPropertyDescriptor(state, StringRef::createFromASCII("aaa"));

        ValueRef* json = state->context()->globalObject()->jsonStringify()->call(state, ValueRef::createUndefined(), 1, &desc);
        EXPECT_TRUE(json->toString(state)->toStdUTF8String() == "{\"value\":123,\"writable\":true,\"enumerable\":true,\"configurable\":true}");

        desc = obj->getOwnPropertyDescriptor(state, StringRef::createFromASCII("ccc"));
        json = state->context()->globalObject()->jsonStringify()->call(state, ValueRef::createUndefined(), 1, &desc);
        EXPECT_TRUE(json->toString(state)->toStdUTF8String() == "{\"value\":555.555,\"writable\":true,\"enumerable\":false,\"configurable\":false}");

        int pcnt = 0;
        obj->enumerateObjectOwnProperties(state, [&](ExecutionStateRef* state, ValueRef* propertyName, bool isWritable, bool isEnumerable, bool isConfigurable) -> bool {
            if (pcnt == 0) {
                EXPECT_TRUE(propertyName->toString(state)->toStdUTF8String() == "aaa");
                EXPECT_TRUE(isWritable);
                EXPECT_TRUE(isEnumerable);
                EXPECT_TRUE(isConfigurable);
            } else if (pcnt == 1) {
                EXPECT_TRUE(propertyName->toString(state)->toStdUTF8String() == "ccc");
                EXPECT_TRUE(isWritable);
                EXPECT_TRUE(!isEnumerable);
                EXPECT_TRUE(!isConfigurable);
            }
            pcnt++;
            return true;
        });

        EXPECT_TRUE(pcnt == 2);

        EXPECT_TRUE(obj->deleteOwnProperty(state, StringRef::createFromASCII("fff")));
        EXPECT_FALSE(obj->deleteOwnProperty(state, StringRef::createFromASCII("ddd")));

        auto descObj = obj->getOwnPropertyDescriptor(state, StringRef::createFromASCII("eee"));
        EXPECT_TRUE(descObj->isObject());
        EXPECT_TRUE(descObj->asObject()->get(state, StringRef::createFromASCII("value"))->isNull());

        return ValueRef::createUndefined(); }, obj);


    ObjectTemplateRef* tpl2 = ObjectTemplateRef::create();
    ObjectTemplatePropertyHandlerConfiguration handler2;
    handler2.getter = [](ExecutionStateRef* state, ObjectRef* self, ValueRef* receiver, void* data, ValueRef* propertyName) -> OptionalRef<ValueRef> {
        return OptionalRef<ValueRef>();
    };
    handler2.definer = [](ExecutionStateRef* state, ObjectRef* self, ValueRef* receiver, void* data, ValueRef* propertyName, const ObjectPropertyDescriptorRef& desc) -> OptionalRef<ValueRef> {
        if (propertyName->isString() && propertyName->asString()->equalsWithASCIIString("ttt", 3)) {
            return OptionalRef<ValueRef>(ValueRef::create(false));
        }
        return OptionalRef<ValueRef>();
    };

    tpl2->setNamedPropertyHandler(handler2);

    obj = tpl2->instantiate(g_context.get());

    Evaluator::execute(g_context.get(), [](ExecutionStateRef* state, ObjectRef* obj) -> ValueRef* {
        EXPECT_FALSE(obj->defineDataProperty(state, StringRef::createFromASCII("ttt"), ValueRef::create(111), false, false, false));
        return ValueRef::createUndefined(); }, obj);
}

TEST(ObjectTemplate, Basic5)
{
    ObjectTemplateRef* tpl = ObjectTemplateRef::create();

    ObjectTemplatePropertyHandlerConfiguration handler;
    handler.getter = [](ExecutionStateRef* state, ObjectRef* self, ValueRef* receiver, void* data, ValueRef* propertyName) -> OptionalRef<ValueRef> {
        uint32_t indexProperty = propertyName->tryToUseAsIndexProperty(state);
        EXPECT_TRUE(indexProperty != ValueRef::InvalidIndexPropertyValue);
        if (indexProperty == 1) {
            return (ValueRef*)self->extraData();
        }
        if (indexProperty == 3) {
            return ValueRef::create(555.555);
        }
        return OptionalRef<ValueRef>();
    };

    handler.setter = [](ExecutionStateRef* state, ObjectRef* self, ValueRef* receiver, void* data, ValueRef* propertyName, ValueRef* value) -> OptionalRef<ValueRef> {
        uint32_t indexProperty = propertyName->tryToUseAsIndexProperty(state);
        EXPECT_TRUE(indexProperty != ValueRef::InvalidIndexPropertyValue);
        if (indexProperty == 1) {
            self->setExtraData(value);
            return OptionalRef<ValueRef>(ValueRef::create(true));
        }
        if (indexProperty == 3) {
            self->setExtraData(ValueRef::create(123));
            return OptionalRef<ValueRef>(ValueRef::create(true));
        }
        return OptionalRef<ValueRef>();
    };

    handler.query = [](ExecutionStateRef* state, ObjectRef* self, ValueRef* receiver, void* data, ValueRef* propertyName) -> ObjectTemplatePropertyAttribute {
        uint32_t indexProperty = propertyName->tryToUseAsIndexProperty(state);
        EXPECT_TRUE(indexProperty != ValueRef::InvalidIndexPropertyValue);
        if (indexProperty == 1) {
            return (ObjectTemplatePropertyAttribute)(ObjectTemplatePropertyAttribute::PropertyAttributeWritable | ObjectTemplatePropertyAttribute::PropertyAttributeEnumerable | ObjectTemplatePropertyAttribute::PropertyAttributeConfigurable);
        }
        if (indexProperty == 3) {
            return (ObjectTemplatePropertyAttribute)(ObjectTemplatePropertyAttribute::PropertyAttributeWritable);
        }
        return ObjectTemplatePropertyAttribute::PropertyAttributeNotExist;
    };

    handler.enumerator = [](ExecutionStateRef* state, ObjectRef* self, ValueRef* receiver, void* data) -> ValueVectorRef* {
        ValueVectorRef* v = ValueVectorRef::create(2);
        v->set(0, StringRef::createFromASCII("1"));
        v->set(1, ValueRef::create(3));
        return v;
    };

    handler.deleter = [](ExecutionStateRef* state, ObjectRef* self, ValueRef* receiver, void* data, ValueRef* propertyName) -> OptionalRef<ValueRef> {
        uint32_t indexProperty = propertyName->tryToUseAsIndexProperty(state);
        EXPECT_TRUE(indexProperty != ValueRef::InvalidIndexPropertyValue);
        if (indexProperty == 4) {
            return OptionalRef<ValueRef>(ValueRef::create(false));
        }

        return OptionalRef<ValueRef>();
    };

    handler.descriptor = [](ExecutionStateRef* state, ObjectRef* self, ValueRef* receiver, void* data, ValueRef* propertyName) -> OptionalRef<ValueRef> {
        uint32_t indexProperty = propertyName->tryToUseAsIndexProperty(state);
        EXPECT_TRUE(indexProperty != ValueRef::InvalidIndexPropertyValue);
        if (indexProperty == 5) {
            ObjectRef* desc = ObjectRef::create(state);
            desc->set(state, StringRef::createFromASCII("value"), ValueRef::createNull());
            return desc;
        }

        return OptionalRef<ValueRef>();
    };

    tpl->setIndexedPropertyHandler(handler);

    ObjectRef* obj = tpl->instantiate(g_context.get());
    obj->setExtraData(ValueRef::create(123));

    Evaluator::execute(g_context.get(), [](ExecutionStateRef* state, ObjectRef* obj) -> ValueRef* {
        EXPECT_TRUE(obj->set(state, StringRef::createFromASCII("1"), ValueRef::createNull()));
        ValueRef* one = obj->get(state, ValueRef::create(1));
        EXPECT_TRUE(one->isNull());

        ValueRef* two = obj->get(state, ValueRef::create(2));
        EXPECT_TRUE(two->isUndefined());

        EXPECT_TRUE(obj->defineDataProperty(state, ValueRef::create(3), ValueRef::create(333), true, true, true));
        ValueRef* threeResult = obj->get(state, StringRef::createFromASCII("1"));
        EXPECT_TRUE(threeResult->equalsTo(state, ValueRef::create(123)));

        ValueRef* desc = obj->getOwnPropertyDescriptor(state, StringRef::createFromASCII("1"));

        ValueRef* json = state->context()->globalObject()->jsonStringify()->call(state, ValueRef::createUndefined(), 1, &desc);
        EXPECT_TRUE(json->toString(state)->toStdUTF8String() == "{\"value\":123,\"writable\":true,\"enumerable\":true,\"configurable\":true}");

        desc = obj->getOwnPropertyDescriptor(state, StringRef::createFromASCII("3"));
        json = state->context()->globalObject()->jsonStringify()->call(state, ValueRef::createUndefined(), 1, &desc);
        EXPECT_TRUE(json->toString(state)->toStdUTF8String() == "{\"value\":555.555,\"writable\":true,\"enumerable\":false,\"configurable\":false}");

        int pcnt = 0;
        obj->enumerateObjectOwnProperties(state, [&](ExecutionStateRef* state, ValueRef* propertyName, bool isWritable, bool isEnumerable, bool isConfigurable) -> bool {
            if (pcnt == 0) {
                EXPECT_TRUE(propertyName->tryToUseAsIndexProperty(state) == 1);
                EXPECT_TRUE(isWritable);
                EXPECT_TRUE(isEnumerable);
                EXPECT_TRUE(isConfigurable);
            } else if (pcnt == 1) {
                EXPECT_TRUE(propertyName->tryToUseAsIndexProperty(state) == 3);
                EXPECT_TRUE(isWritable);
                EXPECT_TRUE(!isEnumerable);
                EXPECT_TRUE(!isConfigurable);
            }
            pcnt++;
            return true;
        });

        EXPECT_TRUE(pcnt == 2);

        EXPECT_TRUE(obj->deleteOwnProperty(state, StringRef::createFromASCII("6")));
        EXPECT_FALSE(obj->deleteOwnProperty(state, ValueRef::create(4)));

        auto descObj = obj->getOwnPropertyDescriptor(state, StringRef::createFromASCII("5"));
        EXPECT_TRUE(descObj->isObject());
        EXPECT_TRUE(descObj->asObject()->get(state, StringRef::createFromASCII("value"))->isNull());

        return ValueRef::createUndefined(); }, obj);


    ObjectTemplateRef* tpl2 = ObjectTemplateRef::create();
    ObjectTemplatePropertyHandlerConfiguration handler2;
    handler2.getter = [](ExecutionStateRef* state, ObjectRef* self, ValueRef* receiver, void* data, ValueRef* propertyName) -> OptionalRef<ValueRef> {
        return OptionalRef<ValueRef>();
    };
    handler2.definer = [](ExecutionStateRef* state, ObjectRef* self, ValueRef* receiver, void* data, ValueRef* propertyName, const ObjectPropertyDescriptorRef& desc) -> OptionalRef<ValueRef> {
        uint32_t indexProperty = propertyName->tryToUseAsIndexProperty(state);
        EXPECT_TRUE(indexProperty != ValueRef::InvalidIndexPropertyValue);
        if (indexProperty == 100) {
            return OptionalRef<ValueRef>(ValueRef::create(false));
        }
        return OptionalRef<ValueRef>();
    };

    tpl2->setIndexedPropertyHandler(handler2);

    obj = tpl2->instantiate(g_context.get());

    Evaluator::execute(g_context.get(), [](ExecutionStateRef* state, ObjectRef* obj) -> ValueRef* {
        EXPECT_FALSE(obj->defineDataProperty(state, StringRef::createFromASCII("100"), ValueRef::create(111), false, false, false));
        return ValueRef::createUndefined(); }, obj);
}

TEST(ObjectTemplate, Basic6)
{
    ObjectTemplateRef* tpl = ObjectTemplateRef::create();

    ObjectTemplatePropertyHandlerConfiguration handler1;
    handler1.getter = [](ExecutionStateRef* state, ObjectRef* self, ValueRef* receiver, void* data, ValueRef* propertyName) -> OptionalRef<ValueRef> {
        if (propertyName->isString() && propertyName->asString()->equalsWithASCIIString("aaa", 3)) {
            return (ValueRef*)self->extraData();
        }
        if (propertyName->isString() && propertyName->asString()->equalsWithASCIIString("ccc", 3)) {
            return ValueRef::create(555.555);
        }
        return OptionalRef<ValueRef>();
    };

    handler1.setter = [](ExecutionStateRef* state, ObjectRef* self, ValueRef* receiver, void* data, ValueRef* propertyName, ValueRef* value) -> OptionalRef<ValueRef> {
        if (propertyName->isString() && propertyName->asString()->equalsWithASCIIString("aaa", 3)) {
            self->setExtraData(value);
            return OptionalRef<ValueRef>(ValueRef::create(true));
        }

        if (propertyName->isString() && propertyName->asString()->equalsWithASCIIString("ccc", 3)) {
            self->setExtraData(ValueRef::create(123));
            return OptionalRef<ValueRef>(ValueRef::create(true));
        }

        return OptionalRef<ValueRef>();
    };

    handler1.query = [](ExecutionStateRef* state, ObjectRef* self, ValueRef* receiver, void* data, ValueRef* propertyName) -> ObjectTemplatePropertyAttribute {
        if (propertyName->isString() && propertyName->asString()->equalsWithASCIIString("aaa", 3)) {
            return (ObjectTemplatePropertyAttribute)(ObjectTemplatePropertyAttribute::PropertyAttributeWritable | ObjectTemplatePropertyAttribute::PropertyAttributeEnumerable | ObjectTemplatePropertyAttribute::PropertyAttributeConfigurable);
        }
        if (propertyName->isString() && propertyName->asString()->equalsWithASCIIString("ccc", 3)) {
            return (ObjectTemplatePropertyAttribute)(ObjectTemplatePropertyAttribute::PropertyAttributeWritable);
        }
        return ObjectTemplatePropertyAttribute::PropertyAttributeNotExist;
    };

    handler1.enumerator = [](ExecutionStateRef* state, ObjectRef* self, ValueRef* receiver, void* data) -> ValueVectorRef* {
        ValueVectorRef* v = ValueVectorRef::create(2);
        v->set(0, StringRef::createFromASCII("aaa"));
        v->set(1, StringRef::createFromASCII("ccc"));
        return v;
    };

    handler1.deleter = [](ExecutionStateRef* state, ObjectRef* self, ValueRef* receiver, void* data, ValueRef* propertyName) -> OptionalRef<ValueRef> {
        if (propertyName->isString() && propertyName->asString()->equalsWithASCIIString("ddd", 3)) {
            return OptionalRef<ValueRef>(ValueRef::create(false));
        }

        return OptionalRef<ValueRef>();
    };

    handler1.descriptor = [](ExecutionStateRef* state, ObjectRef* self, ValueRef* receiver, void* data, ValueRef* propertyName) -> OptionalRef<ValueRef> {
        if (propertyName->isString() && propertyName->asString()->equalsWithASCIIString("eee", 3)) {
            ObjectRef* desc = ObjectRef::create(state);
            desc->set(state, StringRef::createFromASCII("value"), ValueRef::createNull());
            return desc;
        }

        return OptionalRef<ValueRef>();
    };

    ObjectTemplatePropertyHandlerConfiguration handler2;
    handler2.getter = [](ExecutionStateRef* state, ObjectRef* self, ValueRef* receiver, void* data, ValueRef* propertyName) -> OptionalRef<ValueRef> {
        uint32_t indexProperty = propertyName->tryToUseAsIndexProperty(state);
        EXPECT_TRUE(indexProperty != ValueRef::InvalidIndexPropertyValue);
        if (indexProperty == 1) {
            return (ValueRef*)self->extraData();
        }
        if (indexProperty == 3) {
            return ValueRef::create(555.555);
        }
        return OptionalRef<ValueRef>();
    };

    handler2.setter = [](ExecutionStateRef* state, ObjectRef* self, ValueRef* receiver, void* data, ValueRef* propertyName, ValueRef* value) -> OptionalRef<ValueRef> {
        uint32_t indexProperty = propertyName->tryToUseAsIndexProperty(state);
        EXPECT_TRUE(indexProperty != ValueRef::InvalidIndexPropertyValue);
        if (indexProperty == 1) {
            self->setExtraData(value);
            return OptionalRef<ValueRef>(ValueRef::create(true));
        }
        if (indexProperty == 3) {
            self->setExtraData(ValueRef::create(123));
            return OptionalRef<ValueRef>(ValueRef::create(true));
        }
        return OptionalRef<ValueRef>();
    };

    handler2.query = [](ExecutionStateRef* state, ObjectRef* self, ValueRef* receiver, void* data, ValueRef* propertyName) -> ObjectTemplatePropertyAttribute {
        uint32_t indexProperty = propertyName->tryToUseAsIndexProperty(state);
        EXPECT_TRUE(indexProperty != ValueRef::InvalidIndexPropertyValue);
        if (indexProperty == 1) {
            return (ObjectTemplatePropertyAttribute)(ObjectTemplatePropertyAttribute::PropertyAttributeWritable | ObjectTemplatePropertyAttribute::PropertyAttributeEnumerable | ObjectTemplatePropertyAttribute::PropertyAttributeConfigurable);
        }
        if (indexProperty == 3) {
            return (ObjectTemplatePropertyAttribute)(ObjectTemplatePropertyAttribute::PropertyAttributeWritable);
        }
        return ObjectTemplatePropertyAttribute::PropertyAttributeNotExist;
    };

    handler2.enumerator = [](ExecutionStateRef* state, ObjectRef* self, ValueRef* receiver, void* data) -> ValueVectorRef* {
        ValueVectorRef* v = ValueVectorRef::create(2);
        v->set(0, StringRef::createFromASCII("1"));
        v->set(1, ValueRef::create(3));
        return v;
    };

    handler2.deleter = [](ExecutionStateRef* state, ObjectRef* self, ValueRef* receiver, void* data, ValueRef* propertyName) -> OptionalRef<ValueRef> {
        uint32_t indexProperty = propertyName->tryToUseAsIndexProperty(state);
        EXPECT_TRUE(indexProperty != ValueRef::InvalidIndexPropertyValue);
        if (indexProperty == 4) {
            return OptionalRef<ValueRef>(ValueRef::create(false));
        }

        return OptionalRef<ValueRef>();
    };

    handler2.descriptor = [](ExecutionStateRef* state, ObjectRef* self, ValueRef* receiver, void* data, ValueRef* propertyName) -> OptionalRef<ValueRef> {
        uint32_t indexProperty = propertyName->tryToUseAsIndexProperty(state);
        EXPECT_TRUE(indexProperty != ValueRef::InvalidIndexPropertyValue);
        if (indexProperty == 5) {
            ObjectRef* desc = ObjectRef::create(state);
            desc->set(state, StringRef::createFromASCII("value"), ValueRef::createNull());
            return desc;
        }

        return OptionalRef<ValueRef>();
    };

    tpl->setNamedPropertyHandler(handler1);
    tpl->setIndexedPropertyHandler(handler2);

    ObjectRef* obj = tpl->instantiate(g_context.get());
    obj->setExtraData(ValueRef::create(123));

    Evaluator::execute(g_context.get(), [](ExecutionStateRef* state, ObjectRef* obj) -> ValueRef* {
        EXPECT_TRUE(obj->set(state, StringRef::createFromASCII("aaa"), ValueRef::createNull()));
        ValueRef* aaa = obj->get(state, StringRef::createFromASCII("aaa"));
        EXPECT_TRUE(aaa->isNull());

        ValueRef* bbb = obj->get(state, StringRef::createFromASCII("bbb"));
        EXPECT_TRUE(bbb->isUndefined());

        EXPECT_TRUE(obj->defineDataProperty(state, StringRef::createFromASCII("ccc"), ValueRef::create(333), true, true, true));
        ValueRef* cccResult = obj->get(state, StringRef::createFromASCII("aaa"));
        EXPECT_TRUE(cccResult->equalsTo(state, ValueRef::create(123)));

        ValueRef* desc = obj->getOwnPropertyDescriptor(state, StringRef::createFromASCII("aaa"));

        ValueRef* json = state->context()->globalObject()->jsonStringify()->call(state, ValueRef::createUndefined(), 1, &desc);
        EXPECT_TRUE(json->toString(state)->toStdUTF8String() == "{\"value\":123,\"writable\":true,\"enumerable\":true,\"configurable\":true}");

        desc = obj->getOwnPropertyDescriptor(state, StringRef::createFromASCII("ccc"));
        json = state->context()->globalObject()->jsonStringify()->call(state, ValueRef::createUndefined(), 1, &desc);
        EXPECT_TRUE(json->toString(state)->toStdUTF8String() == "{\"value\":555.555,\"writable\":true,\"enumerable\":false,\"configurable\":false}");

        int pcnt = 0;
        // Indexed keys precede named keys, including with prototype enumeration.
        obj->enumerateObjectOwnProperties(state, [&](ExecutionStateRef* state, ValueRef* propertyName, bool isWritable, bool isEnumerable, bool isConfigurable) -> bool {
            if (pcnt == 2) {
                EXPECT_TRUE(propertyName->toString(state)->toStdUTF8String() == "aaa");
                EXPECT_TRUE(isWritable);
                EXPECT_TRUE(isEnumerable);
                EXPECT_TRUE(isConfigurable);
            } else if (pcnt == 3) {
                EXPECT_TRUE(propertyName->toString(state)->toStdUTF8String() == "ccc");
                EXPECT_TRUE(isWritable);
                EXPECT_TRUE(!isEnumerable);
                EXPECT_TRUE(!isConfigurable);
            }
            pcnt++;
            return true;
        });

        EXPECT_TRUE(pcnt == 4);

        EXPECT_TRUE(obj->deleteOwnProperty(state, StringRef::createFromASCII("fff")));
        EXPECT_FALSE(obj->deleteOwnProperty(state, StringRef::createFromASCII("ddd")));

        auto descObj = obj->getOwnPropertyDescriptor(state, StringRef::createFromASCII("eee"));
        EXPECT_TRUE(descObj->isObject());
        EXPECT_TRUE(descObj->asObject()->get(state, StringRef::createFromASCII("value"))->isNull());

        return ValueRef::createUndefined(); }, obj);

    obj->setExtraData(ValueRef::create(123));
    Evaluator::execute(g_context.get(), [](ExecutionStateRef* state, ObjectRef* obj) -> ValueRef* {
        EXPECT_TRUE(obj->set(state, StringRef::createFromASCII("1"), ValueRef::createNull()));
        ValueRef* one = obj->get(state, ValueRef::create(1));
        EXPECT_TRUE(one->isNull());

        ValueRef* two = obj->get(state, ValueRef::create(2));
        EXPECT_TRUE(two->isUndefined());

        EXPECT_TRUE(obj->defineDataProperty(state, ValueRef::create(3), ValueRef::create(333), true, true, true));
        ValueRef* threeResult = obj->get(state, StringRef::createFromASCII("1"));
        EXPECT_TRUE(threeResult->equalsTo(state, ValueRef::create(123)));

        ValueRef* desc = obj->getOwnPropertyDescriptor(state, StringRef::createFromASCII("1"));

        ValueRef* json = state->context()->globalObject()->jsonStringify()->call(state, ValueRef::createUndefined(), 1, &desc);
        EXPECT_TRUE(json->toString(state)->toStdUTF8String() == "{\"value\":123,\"writable\":true,\"enumerable\":true,\"configurable\":true}");

        desc = obj->getOwnPropertyDescriptor(state, StringRef::createFromASCII("3"));
        json = state->context()->globalObject()->jsonStringify()->call(state, ValueRef::createUndefined(), 1, &desc);
        EXPECT_TRUE(json->toString(state)->toStdUTF8String() == "{\"value\":555.555,\"writable\":true,\"enumerable\":false,\"configurable\":false}");

        int pcnt = 0;
        // Indexed keys precede named keys, including with prototype enumeration.
        obj->enumerateObjectOwnProperties(state, [&](ExecutionStateRef* state, ValueRef* propertyName, bool isWritable, bool isEnumerable, bool isConfigurable) -> bool {
            if (pcnt == 0) {
                EXPECT_TRUE(propertyName->tryToUseAsIndexProperty(state) == 1);
                EXPECT_TRUE(isWritable);
                EXPECT_TRUE(isEnumerable);
                EXPECT_TRUE(isConfigurable);
            } else if (pcnt == 1) {
                EXPECT_TRUE(propertyName->tryToUseAsIndexProperty(state) == 3);
                EXPECT_TRUE(isWritable);
                EXPECT_TRUE(!isEnumerable);
                EXPECT_TRUE(!isConfigurable);
            }
            pcnt++;
            return true;
        });

        EXPECT_TRUE(pcnt == 4);

        EXPECT_TRUE(obj->deleteOwnProperty(state, StringRef::createFromASCII("6")));
        EXPECT_FALSE(obj->deleteOwnProperty(state, ValueRef::create(4)));

        auto descObj = obj->getOwnPropertyDescriptor(state, StringRef::createFromASCII("5"));
        EXPECT_TRUE(descObj->isObject());
        EXPECT_TRUE(descObj->asObject()->get(state, StringRef::createFromASCII("value"))->isNull());

        return ValueRef::createUndefined(); }, obj);
}

TEST(FunctionTemplate, Basic1)
{
    auto ft = FunctionTemplateRef::create(AtomicStringRef::create(g_context.get(), "asdf"), 2, true, true, [](ExecutionStateRef* state, ValueRef* thisValue, size_t argc, ValueRef** argv, OptionalRef<ObjectRef> newTarget) -> ValueRef* {
        if (newTarget) {
            EXPECT_TRUE(thisValue->isObject());
            return ValueRef::createNull();
        } else {
            EXPECT_TRUE(argc == 1);
            EXPECT_TRUE(argv[0]->toString(state)->toStdUTF8String() == "123");
            return argv[0];
        }
    });

    ft->setName(AtomicStringRef::create(g_context.get(), "asdf2"));
    ft->setLength(5);

    int a = 100;
    int* testPtr = &a;
    ft->setInstanceExtraData(testPtr);

    EXPECT_FALSE(ft->isObjectTemplate());
    EXPECT_TRUE(ft->isFunctionTemplate());

    FunctionObjectRef* fn = ft->instantiate(g_context.get())->asFunctionObject();

    EXPECT_TRUE(fn->extraData() == testPtr);

    // same instance on same context
    EXPECT_EQ(fn, ft->instantiate(g_context.get())->asFunctionObject());

    auto r = Evaluator::execute(g_context.get(), [](ExecutionStateRef* state, FunctionObjectRef* fn) -> ValueRef* {
        ValueRef* arr[1] = { ValueRef::create(123) };
        EXPECT_TRUE(fn->call(state, ValueRef::createUndefined(), 1, arr)->equalsTo(state, ValueRef::create(123)));

        ValueRef* ret = fn->construct(state, 0, nullptr);
        EXPECT_TRUE(ret->isNull());

        ValueRef* name = fn->getOwnProperty(state, StringRef::createFromASCII("name", 4));
        EXPECT_TRUE(name->asString()->equalsWithASCIIString("asdf2", 5));

        ValueRef* length = fn->getOwnProperty(state, StringRef::createFromASCII("length", 6));
        EXPECT_TRUE(length->asNumber() == 5);

        // re-set function name property
        bool setNameResult = fn->setName(AtomicStringRef::create(g_context.get(), "asdf3"));
        EXPECT_TRUE(setNameResult);
        name = fn->getOwnProperty(state, StringRef::createFromASCII("name", 4));
        EXPECT_TRUE(name->asString()->equalsWithASCIIString("asdf3", 5));

        return ValueRef::createUndefined(); }, fn);
    EXPECT_TRUE(r.isSuccessful());
}

TEST(FunctionTemplate, Basic2)
{
    auto ft = FunctionTemplateRef::create(AtomicStringRef::create(g_context.get(), "asdf"), 2, true, false, [](ExecutionStateRef* state, ValueRef* thisValue, size_t argc, ValueRef** argv, OptionalRef<ObjectRef> newTarget) -> ValueRef* {
        EXPECT_TRUE(argc == 1);
        return argv[0];
    });

    int a = 100;
    int* testPtr = &a;
    ft->setInstanceExtraData(testPtr);

    EXPECT_FALSE(ft->isObjectTemplate());
    EXPECT_TRUE(ft->isFunctionTemplate());

    FunctionObjectRef* fn = ft->instantiate(g_context.get())->asFunctionObject();

    EXPECT_TRUE(fn->extraData() == testPtr);

    // same instance on same context
    EXPECT_EQ(fn, ft->instantiate(g_context.get())->asFunctionObject());

    Evaluator::execute(g_context.get(), [](ExecutionStateRef* state, FunctionObjectRef* fn) -> ValueRef* {
        ValueRef* arr[1] = { ValueRef::create(123) };
        EXPECT_TRUE(fn->call(state, ValueRef::createUndefined(), 1, arr)->equalsTo(state, ValueRef::create(123)));
        return ValueRef::createUndefined(); }, fn);
}

TEST(FunctionTemplate, Basic3)
{
    auto super = FunctionTemplateRef::create(AtomicStringRef::create(g_context.get(), "super"), 0,
                                             true, true, [](ExecutionStateRef* state, ValueRef* thisValue, size_t argc, ValueRef** argv, OptionalRef<ObjectRef> newTarget) -> ValueRef* {
                                                 return ValueRef::createUndefined();
                                             });

    ObjectRef::NativeDataAccessorPropertyData* nativeAccessorData = new ObjectRef::NativeDataAccessorPropertyData(true, false, false, [](ExecutionStateRef* state, ObjectRef* self, ValueRef* receiver, ObjectRef::NativeDataAccessorPropertyData* data) -> ValueRef* { return ValueRef::create(12); }, nullptr);

    super->prototypeTemplate()->set(StringRef::createFromASCII("b_p1"), ValueRef::create(3.14), true, true, true);
    super->instanceTemplate()->set(StringRef::createFromASCII("b_i1"), ValueRef::create(3), true, true, true);
    super->instanceTemplate()->setNativeDataAccessorProperty(StringRef::createFromASCII("b_ia"), nativeAccessorData, true);

    auto base = FunctionTemplateRef::create(AtomicStringRef::create(g_context.get(), "base"), 2,
                                            true, true, [](ExecutionStateRef* state, ValueRef* thisValue, size_t argc, ValueRef** argv, OptionalRef<ObjectRef> newTarget) -> ValueRef* {
                                                return ValueRef::create(123);
                                            });
    // inherit super
    base->inherit(super);

    base->prototypeTemplate()->set(StringRef::createFromASCII("v1"), ValueRef::create(20.1), true, true, true);
    base->instanceTemplate()->set(StringRef::createFromASCII("v2"), ValueRef::create(0), true, true, true);

    // test __proto__ chain
    Evaluator::execute(g_context.get(), [](ExecutionStateRef* state, FunctionTemplateRef* super, FunctionTemplateRef* base) -> ValueRef* {
        ObjectRef* super1 = super->instantiate(state->context());
        ObjectRef* base1 = base->instantiate(state->context());

        // base1.prototype.__proto__ == super1.prototype
        EXPECT_TRUE(base1->asFunctionObject()->getFunctionPrototype(state)->asObject()->getPrototype(state) == super1->asFunctionObject()->getFunctionPrototype(state));
        return ValueRef::createUndefined(); }, super, base);

    // test super's instance
    Evaluator::execute(g_context.get(), [](ExecutionStateRef* state, FunctionTemplateRef* super) -> ValueRef* {
        ObjectRef* ref = super->instantiate(state->context());

        // ref.b_p1
        EXPECT_FALSE(ref->hasOwnProperty(state, StringRef::createFromASCII("b_p1")));
        // ref.b_i1
        EXPECT_FALSE(ref->hasOwnProperty(state, StringRef::createFromASCII("b_i1")));
        // ref.b_ia
        EXPECT_FALSE(ref->hasOwnProperty(state, StringRef::createFromASCII("b_ia")));
        // ref.prototype.b_p1
        EXPECT_TRUE(ref->asFunctionObject()->getFunctionPrototype(state)->asObject()->hasOwnProperty(state, StringRef::createFromASCII("b_p1")));
        // ref.prototype.b_i1
        EXPECT_FALSE(ref->asFunctionObject()->getFunctionPrototype(state)->asObject()->hasOwnProperty(state, StringRef::createFromASCII("b_i1")));
        // ref.prototype.b_ia
        EXPECT_FALSE(ref->asFunctionObject()->getFunctionPrototype(state)->asObject()->hasOwnProperty(state, StringRef::createFromASCII("b_ia")));

        return ValueRef::createUndefined(); }, super);

    // test super's new instance
    Evaluator::execute(g_context.get(), [](ExecutionStateRef* state, FunctionTemplateRef* super) -> ValueRef* {
        ObjectRef* ref = super->instanceTemplate()->instantiate(state->context());

        EXPECT_FALSE(ref->hasOwnProperty(state, StringRef::createFromASCII("b_p1")));
        EXPECT_TRUE(ref->get(state, StringRef::createFromASCII("b_p1"))->equalsTo(state, ValueRef::create(3.14)));
        EXPECT_TRUE(ref->hasOwnProperty(state, StringRef::createFromASCII("b_i1")));
        EXPECT_TRUE(ref->get(state, StringRef::createFromASCII("b_i1"))->equalsTo(state, ValueRef::create(3)));
        EXPECT_TRUE(ref->hasOwnProperty(state, StringRef::createFromASCII("b_ia")));
        EXPECT_TRUE(ref->get(state, StringRef::createFromASCII("b_ia"))->equalsTo(state, ValueRef::create(12)));

        return ValueRef::createUndefined(); }, super);

    // test base's new instance
    Evaluator::execute(g_context.get(), [](ExecutionStateRef* state, FunctionTemplateRef* base) -> ValueRef* {
        ObjectRef* ref = base->instanceTemplate()->instantiate(state->context());

        EXPECT_FALSE(ref->hasOwnProperty(state, StringRef::createFromASCII("b_p1")));
        EXPECT_TRUE(ref->get(state, StringRef::createFromASCII("b_p1"))->equalsTo(state, ValueRef::create(3.14)));
        EXPECT_FALSE(ref->hasOwnProperty(state, StringRef::createFromASCII("b_i1")));
        EXPECT_TRUE(ref->hasOwnProperty(state, StringRef::createFromASCII("b_ia")));
        EXPECT_TRUE(ref->get(state, StringRef::createFromASCII("b_ia"))->equalsTo(state, ValueRef::create(12)));

        EXPECT_FALSE(ref->hasOwnProperty(state, StringRef::createFromASCII("v1")));
        EXPECT_TRUE(ref->get(state, StringRef::createFromASCII("v1"))->equalsTo(state, ValueRef::create(20.1)));
        EXPECT_TRUE(ref->hasOwnProperty(state, StringRef::createFromASCII("v2")));
        EXPECT_TRUE(ref->get(state, StringRef::createFromASCII("v2"))->equalsTo(state, ValueRef::create(0)));

        return ValueRef::createUndefined(); }, base);
}

TEST(FunctionTemplate, Basic4)
{
    auto ft = FunctionTemplateRef::create(AtomicStringRef::create(g_context.get(), "Parent"), 0, false, true, [](ExecutionStateRef* state, ValueRef* thisValue, size_t argc, ValueRef** argv, OptionalRef<ObjectRef> newTarget) -> ValueRef* {
        if (newTarget.hasValue()) {
            return thisValue;
        }
        return ValueRef::createUndefined();
    });
    ft->prototypeTemplate()->set(StringRef::createFromUTF8("run"), FunctionTemplateRef::create(AtomicStringRef::emptyAtomicString(), 0, false, false, [](ExecutionStateRef* state, ValueRef* thisValue, size_t argc, ValueRef** argv, OptionalRef<ObjectRef> newTarget) -> ValueRef* {
                                     return ValueRef::create(1);
                                 }),
                                 true, true, true);

    Evaluator::execute(g_context.get(), [](ExecutionStateRef* state, ObjectRef* obj) -> ValueRef* {
        g_context.get()->globalObject()->set(state, StringRef::createFromASCII("Parent"), obj);
        return ValueRef::createUndefined(); }, ft->instantiate(g_context.get()));

    auto s = evalScript(g_context.get(), StringRef::createFromASCII("class Child extends Parent { constructor() { super(); } run() { return super.run() + 2; }}; var c = new Child(); c.run(); "), StringRef::createFromASCII("test.js"), false);
    EXPECT_EQ(s, "3");

    Evaluator::execute(g_context.get(), [](ExecutionStateRef* state) -> ValueRef* {
        bool result = g_context.get()->globalObject()->deleteOwnProperty(state, StringRef::createFromASCII("Parent"));
        EXPECT_TRUE(result);

        result = g_context.get()->globalObject()->deleteOwnProperty(state, StringRef::createFromASCII("Child"));
        EXPECT_TRUE(result);
        return ValueRef::createUndefined();
    });
}

TEST(FunctionTemplate, Basic5)
{
    FunctionTemplateRef* ft = FunctionTemplateRef::create(AtomicStringRef::emptyAtomicString(), 0, false, true, [](ExecutionStateRef* state, ValueRef* thisValue, size_t argc, ValueRef** argv, OptionalRef<ObjectRef> newTarget) -> ValueRef* {
        return ValueRef::createUndefined();
    });

    auto symbol = SymbolRef::create(StringRef::createFromASCII("asdf"));
    ft->prototypeTemplate()->set(symbol, ValueRef::create(true), true, true, true);
    auto obj = ft->instanceTemplate()->instantiate(g_context.get());
    Evaluator::execute(g_context.get(), [](ExecutionStateRef* state, ObjectRef* obj, SymbolRef* symbol) -> ValueRef* {
        EXPECT_TRUE(obj->has(state, symbol));
        return ValueRef::createUndefined(); }, obj, symbol);
}

TEST(FunctionTemplate, Basic6)
{
    ObjectRef::NativeDataAccessorPropertyData* parentAccessorData = new ObjectRef::NativeDataAccessorPropertyData(true, false, false, [](ExecutionStateRef* state, ObjectRef* self, ValueRef* receiver, ObjectRef::NativeDataAccessorPropertyData* data) { return ValueRef::create(1); }, nullptr);

    ObjectRef::NativeDataAccessorPropertyData* parentReadOnlyAccessorData = new ObjectRef::NativeDataAccessorPropertyData(false, false, false, [](ExecutionStateRef* state, ObjectRef* self, ValueRef* receiver, ObjectRef::NativeDataAccessorPropertyData* data) { return ValueRef::create(1); }, nullptr);

    ObjectRef::NativeDataAccessorPropertyData* childAccessorData = new ObjectRef::NativeDataAccessorPropertyData(true, false, false, [](ExecutionStateRef* state, ObjectRef* self, ValueRef* receiver, ObjectRef::NativeDataAccessorPropertyData* data) { return ValueRef::create(42); }, nullptr);

    ObjectRef::NativeDataAccessorPropertyData* childReadOnlyAccessorData = new ObjectRef::NativeDataAccessorPropertyData(false, false, false, [](ExecutionStateRef* state, ObjectRef* self, ValueRef* receiver, ObjectRef::NativeDataAccessorPropertyData* data) { return ValueRef::create(42); }, nullptr);

    auto parent = FunctionTemplateRef::create(AtomicStringRef::create(g_context.get(), "parent"), 0,
                                              true, true, [](ExecutionStateRef* state, ValueRef* thisValue, size_t argc, ValueRef** argv, OptionalRef<ObjectRef> newTarget) -> ValueRef* {
                                                  return ValueRef::createUndefined();
                                              });
    auto parentInstance = parent->instanceTemplate();
    parentInstance->setNativeDataAccessorProperty(StringRef::createFromASCII("f"), parentAccessorData, true);

    auto child = FunctionTemplateRef::create(AtomicStringRef::create(g_context.get(), "child"), 0,
                                             true, true, [](ExecutionStateRef* state, ValueRef* thisValue, size_t argc, ValueRef** argv, OptionalRef<ObjectRef> newTarget) -> ValueRef* {
                                                 return ValueRef::createUndefined();
                                             });
    auto childInstance = child->instanceTemplate();
    child->inherit(parent);

    childInstance->setNativeDataAccessorProperty(StringRef::createFromASCII("f"), childAccessorData, true);
    childInstance->setNativeDataAccessorProperty(StringRef::createFromASCII("g"), parentAccessorData, true);
    childInstance->setNativeDataAccessorProperty(StringRef::createFromASCII("g"), childAccessorData, true);

    auto childProto = child->prototypeTemplate();
    childProto->setNativeDataAccessorProperty(StringRef::createFromASCII("h"), parentReadOnlyAccessorData, true);

    childInstance->setNativeDataAccessorProperty(StringRef::createFromASCII("i"), childReadOnlyAccessorData, true);


    Evaluator::execute(g_context.get(), [](ExecutionStateRef* state, ObjectRef* obj) -> ValueRef* {
        g_context.get()->globalObject()->set(state, StringRef::createFromASCII("ChildInstance"), obj);
        return ValueRef::createUndefined(); }, childInstance->instantiate(g_context.get()));

    auto s = evalScript(g_context.get(), StringRef::createFromASCII("ChildInstance.h = 3; ChildInstance.i = 3;"), StringRef::createFromASCII("testTemplate.js"), false);


    Evaluator::execute(g_context.get(), [](ExecutionStateRef* state) -> ValueRef* {
        ValueRef* childObj = state->context()->globalObject()->get(state, StringRef::createFromASCII("ChildInstance"));
        EXPECT_TRUE(childObj->isObject());

        EXPECT_TRUE(childObj->asObject()->hasOwnProperty(state, StringRef::createFromASCII("f")));
        EXPECT_TRUE(childObj->asObject()->get(state, StringRef::createFromASCII("f"))->equalsTo(state, ValueRef::create(42)));

        EXPECT_TRUE(childObj->asObject()->hasOwnProperty(state, StringRef::createFromASCII("g")));
        EXPECT_TRUE(childObj->asObject()->get(state, StringRef::createFromASCII("g"))->equalsTo(state, ValueRef::create(42)));

        EXPECT_FALSE(childObj->asObject()->hasOwnProperty(state, StringRef::createFromASCII("h")));
        EXPECT_TRUE(childObj->asObject()->get(state, StringRef::createFromASCII("h"))->equalsTo(state, ValueRef::create(1)));

        EXPECT_TRUE(childObj->asObject()->hasOwnProperty(state, StringRef::createFromASCII("i")));
        EXPECT_TRUE(childObj->asObject()->get(state, StringRef::createFromASCII("i"))->equalsTo(state, ValueRef::create(42)));

        EXPECT_TRUE(g_context.get()->globalObject()->deleteOwnProperty(state, StringRef::createFromASCII("ChildInstance")));
        return ValueRef::createUndefined();
    });
}

TEST(ArrayBufferView, BoundsFollowResizeAndDetach)
{
    auto result = Evaluator::execute(g_context.get(), [](ExecutionStateRef* state) -> ValueRef* {
        auto* buffer = ArrayBufferObjectRef::create(state);
        buffer->allocateBuffer(state, 8);
        EXPECT_FALSE(buffer->isResizable());
        EXPECT_EQ(buffer->maxByteLength(), 8u);

        buffer->allocateResizableBuffer(state, 8, 16);
        EXPECT_TRUE(buffer->isResizable());
        EXPECT_EQ(buffer->byteLength(), 8u);
        EXPECT_EQ(buffer->maxByteLength(), 16u);
        auto* fixed = Uint16ArrayObjectRef::create(state);
        auto* tracking = Uint16ArrayObjectRef::create(state);
        fixed->setBuffer(buffer, 2, 4, 2);
        tracking->setLengthTrackingBuffer(buffer, 2, 6, 3);
        EXPECT_FALSE(fixed->isLengthTracking());
        EXPECT_TRUE(tracking->isLengthTracking());
        auto* resize = buffer->get(state, StringRef::createFromASCII("resize"))->asFunctionObject();
        auto resizeTo = [&](int length) {
            auto* arg = ValueRef::create(length);
            resize->call(state, buffer, 1, &arg);
        };
        resizeTo(2);
        EXPECT_TRUE(fixed->isOutOfBounds());
        EXPECT_FALSE(tracking->isOutOfBounds());
        EXPECT_EQ(tracking->arrayLength(), 0u);
        resizeTo(0);
        EXPECT_TRUE(tracking->isOutOfBounds());
        resizeTo(12);
        EXPECT_FALSE(fixed->isOutOfBounds());
        EXPECT_FALSE(tracking->isOutOfBounds());
        EXPECT_EQ(fixed->arrayLength(), 2u);
        EXPECT_EQ(tracking->arrayLength(), 5u);
        buffer->detachArrayBuffer();
        EXPECT_EQ(buffer->maxByteLength(), 0u);
        EXPECT_TRUE(fixed->isOutOfBounds());
        EXPECT_TRUE(tracking->isOutOfBounds());
        return ValueRef::createUndefined();
    });
    EXPECT_TRUE(result.isSuccessful());
}

TEST(ArrayBuffer, TransferToFixedLengthRechecksDetachmentAfterLengthConversion)
{
    const char source[] = R"JS(
        (() => {
            const failures = [];
            for (const resizable of [false, true]) {
                for (const hook of ["valueOf", "toString", Symbol.toPrimitive]) {
                    for (const detach of ["transfer", "transferToFixedLength"]) {
                        for (const length of [0, 4]) {
                            const buffer = resizable
                                ? new ArrayBuffer(8, { maxByteLength: 16 })
                                : new ArrayBuffer(8);
                            let calls = 0;
                            const newLength = { [hook]() {
                                ++calls;
                                buffer[detach]();
                                return length;
                            } };
                            let error;
                            try {
                                buffer.transferToFixedLength(newLength);
                            } catch (caught) {
                                error = caught;
                            }
                            if (!(error instanceof TypeError) || calls !== 1 || !buffer.detached) {
                                failures.push([resizable, String(hook), detach, length].join(":"));
                            }
                        }
                    }
                }
            }
            return failures.join("|");
        })()
    )JS";
    auto context = ContextRef::create(g_instance.get());
    EXPECT_EQ(evalScript(context.get(), StringRef::createFromASCII(source), StringRef::createFromASCII("transfer-to-fixed-length-detachment.js"), false), "");
}

TEST(ArrayBuffer, TransferToFixedLengthPreservesLengthConversionOrdering)
{
    const char source[] = R"JS(
        (() => {
            for (const invalid of [-1, Infinity, 9007199254740992]) {
                const buffer = new ArrayBuffer(8);
                try {
                    buffer.transferToFixedLength({ valueOf() {
                        buffer.transfer();
                        return invalid;
                    } });
                    return false;
                } catch (error) {
                    if (!(error instanceof RangeError) || !buffer.detached) return false;
                }
            }

            const buffer = new ArrayBuffer(8);
            const marker = {};
            try {
                buffer.transferToFixedLength({ valueOf() {
                    buffer.transfer();
                    throw marker;
                } });
                return false;
            } catch (error) {
                if (error !== marker || !buffer.detached) return false;
            }

            const resizable = new ArrayBuffer(8, { maxByteLength: 16 });
            new Uint8Array(resizable).set([1, 2, 3, 4, 5, 6, 7, 8]);
            let conversions = 0;
            const fixed = resizable.transferToFixedLength({ [Symbol.toPrimitive](hint) {
                if (hint !== "number") throw new Error("unexpected hint");
                ++conversions;
                resizable.resize(4);
                return 6;
            } });
            if (conversions !== 1 || !resizable.detached || fixed.resizable || fixed.byteLength !== 6) return false;
            if (String(new Uint8Array(fixed)) !== "1,2,3,4,0,0") return false;

            for (const length of [undefined, 0, 4, 12]) {
                const original = new ArrayBuffer(8);
                const transferred = original.transferToFixedLength(length);
                if (!original.detached || transferred.resizable || transferred.byteLength !== (length ?? 8)) return false;
            }
            return true;
        })()
    )JS";
    auto context = ContextRef::create(g_instance.get());
    EXPECT_EQ(evalScript(context.get(), StringRef::createFromASCII(source), StringRef::createFromASCII("transfer-to-fixed-length-conversion.js"), false), "true");
}

TEST(BackingStore, ReallocateResizablePreservesReservation)
{
    auto result = Evaluator::execute(g_context.get(), [](ExecutionStateRef* state) -> ValueRef* {
        auto* buffer = ArrayBufferObjectRef::create(state);
        constexpr size_t maximum = 2 * 1024 * 1024 + 31;
        buffer->allocateResizableBuffer(state, 8, maximum);
        auto store = buffer->backingStore();
        if (!store) {
            return ValueRef::create(false);
        }
        auto* bytes = static_cast<uint8_t*>(store->data());
        bytes[0] = 17;
        bytes[7] = 42;
        store->reallocate(1);
        EXPECT_EQ(buffer->byteLength(), 1u);
        store->reallocate(maximum);
        EXPECT_EQ(buffer->byteLength(), maximum);
        EXPECT_EQ(buffer->maxByteLength(), maximum);
        EXPECT_EQ(store->data(), bytes);
        EXPECT_EQ(static_cast<uint8_t*>(store->data())[0], 17u);
        EXPECT_EQ(static_cast<uint8_t*>(store->data())[7], 0u);
        EXPECT_EQ(static_cast<uint8_t*>(store->data())[maximum - 1], 0u);
        store->reallocate(maximum + 1);
        EXPECT_EQ(buffer->byteLength(), maximum);
        return ValueRef::create(true);
    });
    EXPECT_TRUE(result.isSuccessful() && result.result->asBoolean());
}

TEST(BackingStore, Basic1)
{
    Evaluator::execute(g_context.get(), [](ExecutionStateRef* state) -> ValueRef* {
        auto bs = BackingStoreRef::createDefaultNonSharedBackingStore(1024);
        EXPECT_FALSE(bs->isShared());
        EXPECT_TRUE(bs->byteLength() == 1024);
        auto abo = ArrayBufferObjectRef::create(state);
        abo->attachBuffer(bs);
        EXPECT_TRUE(bs->data() == abo->rawBuffer());
        EXPECT_TRUE(abo->byteLength() == 1024);
        abo->detachArrayBuffer();
        EXPECT_TRUE(abo->byteLength() == 0);
        EXPECT_TRUE(abo->isDetachedBuffer());
        EXPECT_TRUE(abo->rawBuffer() == nullptr);
        EXPECT_FALSE(abo->backingStore().hasValue());

        bs->reallocate(300);
        abo->attachBuffer(bs);
        EXPECT_TRUE(abo->byteLength() == 300);
        EXPECT_FALSE(abo->isDetachedBuffer());
        EXPECT_TRUE(abo->rawBuffer() != nullptr);

        abo->allocateBuffer(state, 1024);
        EXPECT_TRUE(abo->byteLength() == 1024);

        // there is no error
        bs = BackingStoreRef::createNonSharedBackingStore(calloc(1024, 1), 1024, [](void* data, size_t length, void* deleterData) { free(data); }, nullptr);
        EXPECT_FALSE(bs->isShared());
        EXPECT_TRUE(bs->byteLength() == 1024);
        bs = nullptr;

        return ValueRef::createUndefined();
    });
}

TEST(SharedArrayBufferObject, Basic1)
{
    Evaluator::execute(g_context.get(), [](ExecutionStateRef* state) -> ValueRef* {
        auto bs = BackingStoreRef::createDefaultSharedBackingStore(10);
        auto sa = SharedArrayBufferObjectRef::create(state, bs);
        EXPECT_TRUE(sa->byteLength() == 10);

        return ValueRef::createUndefined();
    });
}

TEST(ObjectPropertyDescriptor, Basic1)
{
    {
        ObjectPropertyDescriptorRef desc(ValueRef::createUndefined());
        desc.setConfigurable(true);
        EXPECT_TRUE(desc.value()->isUndefined());
        EXPECT_TRUE(desc.hasValue());
        EXPECT_FALSE(desc.hasSetter());
        EXPECT_FALSE(desc.hasGetter());
        EXPECT_TRUE(desc.hasConfigurable());
        EXPECT_TRUE(desc.isConfigurable());
        EXPECT_FALSE(desc.hasEnumerable());
        EXPECT_FALSE(desc.hasWritable());
        desc.setConfigurable(false);
        EXPECT_TRUE(desc.hasConfigurable());
        EXPECT_FALSE(desc.isConfigurable());
    }
    {
        ObjectPropertyDescriptorRef desc(ValueRef::createUndefined(), false);
        EXPECT_TRUE(desc.value()->isUndefined());
        EXPECT_TRUE(desc.hasValue());
        EXPECT_FALSE(desc.hasSetter());
        EXPECT_FALSE(desc.hasGetter());
        EXPECT_FALSE(desc.hasEnumerable());
        EXPECT_FALSE(desc.hasConfigurable());
        EXPECT_TRUE(desc.hasWritable());
        EXPECT_FALSE(desc.isWritable());
    }
}

TEST(RegExp, Basic1)
{
    Evaluator::execute(g_context.get(), [](ExecutionStateRef* state) -> ValueRef* {
        auto checkSource = [&](const char* pattern, const char* expected) {
            auto* expression = RegExpObjectRef::create(state, StringRef::createFromASCII(pattern, strlen(pattern)));
            EXPECT_TRUE(expression->source()->equalsWithASCIIString(expected, strlen(expected)));
        };
        checkSource("//", "\\/\\/");
        checkSource("/a//", "\\/a\\/\\/");
        checkSource("[a/]", "[a/]");
        checkSource("[a\\]/]", "[a\\]/]");
        checkSource("\\\n", "\\n");
        checkSource("a\rb\n", "a\\rb\\n");

        auto re = RegExpObjectRef::create(state, StringRef::createFromASCII("foo"),
                                          RegExpObjectRef::RegExpObjectOption::None);
        EXPECT_TRUE(re->isRegExpObject());
        EXPECT_TRUE(re->source()->equals(StringRef::createFromASCII("foo")));
        EXPECT_TRUE(re->option() == RegExpObjectRef::RegExpObjectOption::None);

        re = RegExpObjectRef::create(state, StringRef::createFromASCII("bar"),
                                     (RegExpObjectRef::RegExpObjectOption)(RegExpObjectRef::RegExpObjectOption::IgnoreCase | RegExpObjectRef::RegExpObjectOption::Global));
        EXPECT_TRUE(re->isRegExpObject());
        EXPECT_TRUE(re->source()->equals(StringRef::createFromASCII("bar")));
        EXPECT_TRUE(re->option() == (RegExpObjectRef::RegExpObjectOption)(RegExpObjectRef::RegExpObjectOption::IgnoreCase | RegExpObjectRef::RegExpObjectOption::Global));

        re = RegExpObjectRef::create(state, StringRef::createFromASCII("baz"),
                                     (RegExpObjectRef::RegExpObjectOption)(RegExpObjectRef::RegExpObjectOption::IgnoreCase | RegExpObjectRef::RegExpObjectOption::MultiLine));
        EXPECT_TRUE(re->isRegExpObject());
        EXPECT_TRUE(re->source()->equals(StringRef::createFromASCII("baz")));
        EXPECT_TRUE(re->option() == (RegExpObjectRef::RegExpObjectOption)(RegExpObjectRef::RegExpObjectOption::IgnoreCase | RegExpObjectRef::RegExpObjectOption::MultiLine));

        re = RegExpObjectRef::create(state, StringRef::createFromASCII("baz"),
                                     (RegExpObjectRef::RegExpObjectOption)(RegExpObjectRef::RegExpObjectOption::Unicode | RegExpObjectRef::RegExpObjectOption::Sticky));
        EXPECT_TRUE(re->isRegExpObject());
        EXPECT_TRUE(re->source()->equals(StringRef::createFromASCII("baz")));
        EXPECT_TRUE(re->option() == (RegExpObjectRef::RegExpObjectOption)(RegExpObjectRef::RegExpObjectOption::Unicode | RegExpObjectRef::RegExpObjectOption::Sticky));

        re = RegExpObjectRef::create(state, StringRef::createFromASCII("foobar"), RegExpObjectRef::RegExpObjectOption::None);
        EXPECT_TRUE(re->isRegExpObject());
        EXPECT_TRUE(re->source()->equals(StringRef::createFromASCII("foobar")));
        EXPECT_TRUE(re->option() == RegExpObjectRef::RegExpObjectOption::None);

        re = RegExpObjectRef::create(state, StringRef::createFromASCII("foobarbaz"),
                                     (RegExpObjectRef::RegExpObjectOption)(RegExpObjectRef::RegExpObjectOption::IgnoreCase | RegExpObjectRef::RegExpObjectOption::MultiLine));
        EXPECT_TRUE(re->isRegExpObject());
        EXPECT_TRUE(re->source()->equals(StringRef::createFromASCII("foobarbaz")));
        EXPECT_TRUE(re->option() == (RegExpObjectRef::RegExpObjectOption)(RegExpObjectRef::RegExpObjectOption::IgnoreCase | RegExpObjectRef::RegExpObjectOption::MultiLine));

        return ValueRef::createUndefined();
    });
}

TEST(RegExp, Basic2)
{
    Evaluator::execute(g_context.get(), [](ExecutionStateRef* state) -> ValueRef* {
        auto re = RegExpObjectRef::create(state, StringRef::createFromASCII("a.c"),
                                          RegExpObjectRef::RegExpObjectOption::None);
        EXPECT_TRUE(re->isRegExpObject());
        {
            RegExpObjectRef::RegexMatchResult result;
            EXPECT_TRUE(re->match(state, StringRef::createFromASCII("abc"), result, false, 0));
            EXPECT_TRUE(result.m_matchResults.size() == 1);
        }
        {
            RegExpObjectRef::RegexMatchResult result;
            EXPECT_FALSE(re->match(state, StringRef::createFromASCII("abd"), result, false, 0));
            EXPECT_TRUE(result.m_matchResults.size() == 0);
        }

        return ValueRef::createUndefined();
    });
}


TEST(RegExp, ConstructorCopiesOriginalFlagsWithoutReadingFlagGetters)
{
    const char source[] = R"JS(
(() => {
    function check(actual, expected, name) {
        if (actual !== expected) throw Error(name + ": " + actual);
    }

    // new RegExp(re) without flags copies [[OriginalFlags]] from the
    // internal slot, so own flag/source getters must not run.
    const log = [];
    const re = /a/g;
    Object.defineProperty(re, "global", {
        get() { log.push("global"); return false; }
    });
    Object.defineProperty(re, "source", {
        get() { log.push("source"); return "b"; }
    });
    const copy = new RegExp(re);
    check(log.join(), "", "constructor getters");
    check(copy.flags, "g", "copy flags");
    check(copy.source, "a", "copy source");
    check(copy.global, true, "copy global");

    // The flags getter itself still reads the flag properties.
    check(re.flags, "", "flags getter is generic");
    check(log.join(), "global", "flags getter log");
    log.length = 0;

    // Explicit flags replace the original ones, still without getters.
    check(new RegExp(re, "i").flags, "i", "explicit flags");
    check(log.join(), "", "explicit flags getters");

    // The same holds for a RegExp subclass with flag getters.
    class MyRegExp extends RegExp {
        get global() { log.push("subclass global"); return false; }
        get ignoreCase() { log.push("subclass ignoreCase"); return true; }
    }
    const sub = new MyRegExp("a", "g");
    log.length = 0;
    check(new RegExp(sub).flags, "g", "subclass copy flags");
    check(log.join(), "", "subclass copy getters");
    check(sub.flags, "i", "subclass flags getter is generic");
    log.length = 0;

    // Plain copies keep the canonical flag order and reset lastIndex.
    check(new RegExp(/a/dgimsy).flags, "dgimsy", "canonical flags");
    const original = new RegExp("a", "yig");
    original.lastIndex = 1;
    const plainCopy = new RegExp(original);
    check(plainCopy.flags, "giy", "plain copy flags");
    check(plainCopy.lastIndex, 0, "plain copy lastIndex");

    // An IsRegExp object without a [[RegExpMatcher]] slot still has its
    // source and flags properties read.
    const fake = {
        [Symbol.match]: true,
        get source() { log.push("source"); return "a"; },
        get flags() { log.push("flags"); return "gi"; }
    };
    check(new RegExp(fake).flags, "gi", "fake RegExp flags");
    check(log.join(), "source,flags", "fake RegExp getters");

    return true;
})()
)JS";
    EXPECT_EQ("true", evalScript(g_context.get(), StringRef::createFromASCII(source), StringRef::createFromASCII("regexp-constructor-original-flags.js"), false));
}

TEST(EnumerateObjectOwnProperties, Basic1)
{
    Evaluator::execute(g_context.get(), [](ExecutionStateRef* state) -> ValueRef* {
        ObjectRef* obj = ObjectRef::create(state);

        EXPECT_TRUE(obj->defineDataProperty(state, StringRef::createFromASCII("a_enum"), ValueRef::createUndefined(), true, true, true));
        EXPECT_TRUE(obj->defineDataProperty(state, StringRef::createFromASCII("b_non_enum"), ValueRef::createUndefined(), true, false, true));
        EXPECT_TRUE(obj->defineDataProperty(state, StringRef::createFromASCII("100"), ValueRef::createUndefined(), true, true, true));
        EXPECT_TRUE(obj->defineDataProperty(state, StringRef::createFromASCII("-20"), ValueRef::createUndefined(), true, true, true));
        EXPECT_TRUE(obj->defineDataProperty(state, ValueRef::create(10), ValueRef::createUndefined(), true, true, true));
        EXPECT_TRUE(obj->defineDataProperty(state, StringRef::createFromASCII("1"), ValueRef::createUndefined(), true, false, true));
        EXPECT_TRUE(obj->defineDataProperty(state, SymbolRef::create(StringRef::createFromASCII("sym_enum")), ValueRef::createUndefined(), true, true, true));
        EXPECT_TRUE(obj->defineDataProperty(state, SymbolRef::create(StringRef::createFromASCII("sym_non_enum")), ValueRef::createUndefined(), true, false, true));

        std::vector<uint32_t> indexes;
        ValueVectorRef* strings = ValueVectorRef::create();
        ValueVectorRef* symbols = ValueVectorRef::create();

        // iterate on enumerable properties including symbol keys
        obj->enumerateObjectOwnProperties(state, [&](ExecutionStateRef* state, ValueRef* propertyName, bool isWritable, bool isEnumerable, bool isConfigurable) -> bool {
            if (isEnumerable) {
                auto indexProperty = propertyName->tryToUseAsIndexProperty(state);
                if (indexProperty != ValueRef::InvalidIndexPropertyValue) {
                    indexes.push_back(indexProperty);
                } else if (propertyName->isSymbol()) {
                    symbols->pushBack(propertyName);
                } else {
                    strings->pushBack(propertyName);
                }
            }

            return true; }, false);

        EXPECT_TRUE(indexes.size() == 2);
        EXPECT_TRUE(strings->size() == 2);
        EXPECT_TRUE(symbols->size() == 1);

        EXPECT_EQ(indexes[0], 10u);
        EXPECT_EQ(indexes[1], 100u);
        EXPECT_TRUE(strings->at(0)->equalsTo(state, StringRef::createFromASCII("a_enum")));
        EXPECT_TRUE(strings->at(1)->equalsTo(state, StringRef::createFromASCII("-20")));
        EXPECT_TRUE(symbols->at(0)->asSymbol()->descriptionString()->equalsTo(state, StringRef::createFromASCII("sym_enum")));

        return ValueRef::createUndefined();
    });
}

TEST(EnumerateObjectOwnProperties, ExposableObject)
{
    auto result = Evaluator::execute(g_context.get(), [](ExecutionStateRef* state) -> ValueRef* {
        ObjectRef* object = ObjectRef::createExposableObject(
            state, [](ExecutionStateRef* state, ObjectRef*, ValueRef* name) -> ExposableObjectGetOwnPropertyCallbackResult {
                auto string = name->toString(state);
                if (string->equalsWithASCIIString("id-", 3)) {
                    return ExposableObjectGetOwnPropertyCallbackResult(ValueRef::create(42), true, true, true);
                }
                if (string->equalsWithASCIIString("hidden", 6)) {
                    return ExposableObjectGetOwnPropertyCallbackResult(ValueRef::create(7), true, false, true);
                }
                return ExposableObjectGetOwnPropertyCallbackResult(); },
            [](ExecutionStateRef*, ObjectRef*, ValueRef*, ValueRef*) -> bool { return false; },
            [](ExecutionStateRef*, ObjectRef*) -> ExposableObjectEnumerationCallbackResultVector {
                ExposableObjectEnumerationCallbackResultVector names(2);
                names[0] = ExposableObjectEnumerationCallbackResult(StringRef::createFromASCII("id-"));
                names[1] = ExposableObjectEnumerationCallbackResult(StringRef::createFromASCII("hidden"), true, false, true);
                return names; },
            [](ExecutionStateRef*, ObjectRef*, ValueRef*) -> bool { return false; });

        auto enumerate = eval(state->context(), StringRef::createFromASCII(R"(
            (function(object) {
                return JSON.stringify([
                    Object.getOwnPropertyNames(object), Object.keys(object),
                    Object.values(object), Object.entries(object),
                    Reflect.ownKeys(object).map(String)
                ]);
            })
        )"))
                             ->asFunctionObject();
        ValueRef* arguments[] = { object };
        EXPECT_EQ(enumerate->call(state, ValueRef::createUndefined(), 1, arguments)->asString()->toStdUTF8String(),
                  R"json([["id-","hidden"],["id-"],[42],[["id-",42]],["id-","hidden"]])json");

        EXPECT_TRUE(object->defineDataProperty(state, StringRef::createFromASCII("stored"), ValueRef::create(9), true, true, true));
        EXPECT_TRUE(object->defineDataProperty(state, StringRef::createFromASCII("2"), ValueRef::create(2), true, true, true));
        EXPECT_TRUE(object->defineDataProperty(state, SymbolRef::create(StringRef::createFromASCII("exposed")), ValueRef::create(10), true, true, true));
        EXPECT_EQ(enumerate->call(state, ValueRef::createUndefined(), 1, arguments)->asString()->toStdUTF8String(),
                  R"json([["2","id-","hidden","stored"],["2","id-","stored"],[2,42,9],[["2",2],["id-",42],["stored",9]],["2","id-","hidden","stored","Symbol(exposed)"]])json");
        return ValueRef::createUndefined();
    });
    EXPECT_TRUE(result.isSuccessful());
}

TEST(EnumerateObjectOwnProperties, TransitionGrowth)
{
    Evaluator::execute(g_context.get(), [](ExecutionStateRef* state) -> ValueRef* {
        for (bool useSymbols : { false, true }) {
            for (size_t prefix : { 3, 60 }) {
                auto* parent = ObjectRef::create(state);
                auto* child = ObjectRef::create(state);
                auto* sibling = ObjectRef::create(state);
                auto* keys = ValueVectorRef::create();
                if (useSymbols) {
                    keys->pushBack(StringRef::createFromASCII("transition_growth"));
                }
                for (size_t i = keys->size(); i < 128; i++) {
                    std::string name = "transition_growth_" + std::to_string(prefix) + "_" + std::to_string(i);
                    auto* string = StringRef::createFromASCII(name.data(), name.size());
                    keys->pushBack(useSymbols ? static_cast<ValueRef*>(SymbolRef::create(string)) : string);
                }
                for (size_t i = 0; i < prefix; i++) {
                    for (auto* object : { parent, child, sibling }) {
                        EXPECT_TRUE(object->defineDataProperty(state, keys->at(i), ValueRef::create(static_cast<int>(i)), true, true, true));
                    }
                }
                size_t visited = 0;
                parent->enumerateObjectOwnProperties(state, [&](ExecutionStateRef* state, ValueRef* name, bool writable, bool enumerable, bool configurable) -> bool {
                    EXPECT_TRUE(name->equalsTo(state, keys->at(visited)));
                    EXPECT_TRUE(writable && enumerable && configurable);
                    if (visited == static_cast<size_t>(useSymbols)) {
                        // Grow the captured buffer and its shared lookup index
                        // while the parent enumeration is suspended.
                        for (size_t i = prefix; i < keys->size(); i++) {
                            EXPECT_TRUE(child->defineDataProperty(state, keys->at(i), ValueRef::create(static_cast<int>(i)), true, true, true));
                            EXPECT_TRUE(child->hasOwnProperty(state, keys->at(i)));
                        }
                        Memory::gc();
                    }
                    visited++;
                    return true; }, false);
                EXPECT_EQ(visited, prefix);
                EXPECT_FALSE(parent->hasOwnProperty(state, keys->at(prefix)));
                // Hit the lookup cache from both its full view and an ancestor
                // before creating a different transition branch.
                EXPECT_TRUE(child->hasOwnProperty(state, keys->at(prefix)));
                EXPECT_FALSE(parent->hasOwnProperty(state, keys->at(prefix)));
                auto* branchName = StringRef::createFromASCII("transition_growth_branch");
                EXPECT_TRUE(sibling->defineDataProperty(state, branchName, ValueRef::create(1), true, true, true));
                EXPECT_FALSE(child->hasOwnProperty(state, branchName));
                EXPECT_FALSE(sibling->hasOwnProperty(state, keys->at(prefix)));
                EXPECT_TRUE(parent->hasOwnProperty(state, keys->at(prefix - 1)));
            }
        }
        return ValueRef::createUndefined();
    });
}

TEST(ErrorObject, NativeStackSkipsScriptAccessors)
{
    auto context = createEscargotContext(g_instance.get());
    const char source[] = R"JS(
        const captured = new Error("original");
        let getterCalls = 0;
        for (const key of ["stack", "name", "message"]) {
            Object.defineProperty(captured, key, { get() { ++getterCalls; return "script getter"; } });
        }
        void 0;
    )JS";
    ASSERT_EQ(evalScript(context.get(), StringRef::createFromASCII(source), StringRef::createFromASCII("native-stack.js"), false), "undefined");
    auto* error = eval(context.get(), StringRef::createFromASCII("captured"));
    ASSERT_TRUE(error->isErrorObject());
    auto stack = Evaluator::execute(context.get(), [](ExecutionStateRef* state, ErrorObjectRef* error) -> ValueRef* { return error->stackString(state); }, error->asErrorObject());
    ASSERT_TRUE(stack.isSuccessful());
    auto text = stack.result->asString()->toStdUTF8String();
    EXPECT_NE(text.find("at native-stack.js:"), std::string::npos);
    EXPECT_EQ(eval(context.get(), StringRef::createFromASCII("getterCalls"))->asInt32(), 0);
}

TEST(ErrorCallback, SuppressedErrorDuringDisposal)
{
    auto context = createEscargotContext(g_instance.get());
    auto run = [&]() {
        return evalScript(context.get(), StringRef::createFromASCII(R"(
            (function () {
                try {
                    using resource = { [Symbol.dispose]() { throw 1; } };
                    throw 2;
                } catch (e) {
                    return [e instanceof SuppressedError, e.error, e.suppressed, e.stack === 42].join();
                }
            })()
        )"),
                          StringRef::createFromASCII("dispose.js"), false);
    };

    EXPECT_EQ("true,1,2,false", run());
    g_instance.get()->registerErrorCreationCallback([](ExecutionStateRef* state, ErrorObjectRef* error) {
        error->defineDataProperty(state, StringRef::createFromASCII("stack"), ValueRef::create(42), true, false, true);
    });
    EXPECT_EQ("true,1,2,true", run());
    g_instance.get()->unregisterErrorCreationCallback();
    EXPECT_EQ("true,1,2,false", run());
}

TEST(ErrorCallback, Basic1)
{
    Evaluator::execute(g_context.get(), [](ExecutionStateRef* state) -> ValueRef* {
        // Register ErrorCreationCallback
        g_instance.get()->registerErrorCreationCallback([](ExecutionStateRef* state, ErrorObjectRef* err) -> void {
            // customize stack property in ErrorObject
            err->defineDataProperty(state, StringRef::createFromASCII("stack"), ValueRef::create(1), true, false, true);

            // compute stack trace data
            auto stackTraceVector = state->computeStackTrace();

            // save stack info
            ObjectRef* result = ObjectRef::create(state);
            result->set(state, StringRef::createFromASCII("src"), stackTraceVector[1].srcName);
            result->set(state, StringRef::createFromASCII("functionName"), stackTraceVector[1].functionName);

            g_context.get()->globalObject()->set(state, StringRef::createFromASCII("errorCBResult"), result);
        });
        return ValueRef::createUndefined();
    });

    auto result = evalScript(g_context.get(), StringRef::createFromASCII("function test() { try { throw new TypeError(); } catch (e) { this.errorCBResult.stack = e.stack } } test();"), StringRef::createFromASCII("testErrorCreationCallback.js"), false);

    Evaluator::execute(g_context.get(), [](ExecutionStateRef* state) -> ValueRef* {
        ValueRef* cbResult = g_context.get()->globalObject()->get(state, StringRef::createFromASCII("errorCBResult"));
        EXPECT_TRUE(cbResult->isObject());
        EXPECT_TRUE(cbResult->asObject()->get(state, StringRef::createFromASCII("src"))->asString()->equalsWithASCIIString("testErrorCreationCallback.js", 28));
        EXPECT_TRUE(cbResult->asObject()->get(state, StringRef::createFromASCII("functionName"))->asString()->equalsWithASCIIString("test", 4));
        EXPECT_TRUE(cbResult->asObject()->get(state, StringRef::createFromASCII("stack"))->asNumber() == 1);

        EXPECT_TRUE(g_context.get()->globalObject()->deleteOwnProperty(state, StringRef::createFromASCII("errorCBResult")));

        // Unregister ErrorCallback
        g_instance.get()->unregisterErrorCreationCallback();
        g_instance.get()->unregisterErrorThrowCallback();
        return ValueRef::createUndefined();
    });

    Evaluator::execute(g_context.get(), [](ExecutionStateRef* state) -> ValueRef* {
        // Register ErrorThrowCallback
        g_instance.get()->registerErrorThrowCallback([](ExecutionStateRef* state, ErrorObjectRef* err) -> void {
            // customize stack property in ErrorObject
            err->defineDataProperty(state, StringRef::createFromASCII("stack"), ValueRef::create(2), true, false, true);

            // compute stack trace data
            auto stackTraceVector = state->computeStackTrace();

            // save stack info
            ObjectRef* result = ObjectRef::create(state);
            result->set(state, StringRef::createFromASCII("src"), stackTraceVector[0].srcName);
            result->set(state, StringRef::createFromASCII("functionName"), stackTraceVector[0].functionName);

            g_context.get()->globalObject()->set(state, StringRef::createFromASCII("errorCBResult"), result);
        });
        return ValueRef::createUndefined();
    });

    result = evalScript(g_context.get(), StringRef::createFromASCII("function test() { try { throw new TypeError(); } catch (e) { this.errorCBResult.stack = e.stack } } test();"), StringRef::createFromASCII("testErrorThrowCallback.js"), false);

    Evaluator::execute(g_context.get(), [](ExecutionStateRef* state) -> ValueRef* {
        ValueRef* cbResult = g_context.get()->globalObject()->get(state, StringRef::createFromASCII("errorCBResult"));
        EXPECT_TRUE(cbResult->isObject());
        EXPECT_TRUE(cbResult->asObject()->get(state, StringRef::createFromASCII("src"))->asString()->equalsWithASCIIString("testErrorThrowCallback.js", 25));
        EXPECT_TRUE(cbResult->asObject()->get(state, StringRef::createFromASCII("functionName"))->asString()->equalsWithASCIIString("test", 4));
        EXPECT_TRUE(cbResult->asObject()->get(state, StringRef::createFromASCII("stack"))->asNumber() == 2);

        EXPECT_TRUE(g_context.get()->globalObject()->deleteOwnProperty(state, StringRef::createFromASCII("errorCBResult")));

        // Unregister ErrorCallback
        g_instance.get()->unregisterErrorCreationCallback();
        g_instance.get()->unregisterErrorThrowCallback();
        return ValueRef::createUndefined();
    });
}

TEST(ErrorCallback, Basic2)
{
    Evaluator::execute(g_context.get(), [](ExecutionStateRef* state) -> ValueRef* {
        // Register ErrorCreationCallback
        g_instance.get()->registerErrorCreationCallback([](ExecutionStateRef* state, ErrorObjectRef* err) -> void {
            // customize stack property in ErrorObject
            err->defineDataProperty(state, StringRef::createFromASCII("stack"), ValueRef::create(1), true, false, true);

            // compute stack trace data
            auto stackTraceVector = state->computeStackTrace();

            // save stack info
            ObjectRef* result = ObjectRef::create(state);
            result->set(state, StringRef::createFromASCII("src"), stackTraceVector[1].srcName);
            result->set(state, StringRef::createFromASCII("functionName"), stackTraceVector[1].functionName);

            g_context.get()->globalObject()->set(state, StringRef::createFromASCII("errorCBResult"), result);
        });

        // Register ErrorThrowCallback
        g_instance.get()->registerErrorThrowCallback([](ExecutionStateRef* state, ErrorObjectRef* err) -> void {
            // customize stack property in ErrorObject
            err->defineDataProperty(state, StringRef::createFromASCII("stack"), ValueRef::create(2), true, false, true);

            // compute stack trace data
            auto stackTraceVector = state->computeStackTrace();

            // save stack info
            ObjectRef* result = ObjectRef::create(state);
            result->set(state, StringRef::createFromASCII("src"), stackTraceVector[0].srcName);
            result->set(state, StringRef::createFromASCII("functionName"), stackTraceVector[0].functionName);

            g_context.get()->globalObject()->set(state, StringRef::createFromASCII("errorCBResult"), result);
        });
        return ValueRef::createUndefined();
    });

    auto result1 = evalScript(g_context.get(), StringRef::createFromASCII("var func = new Function('return new SyntaxError();'); var result = func(); errorCBResult.stack = result.stack;"), StringRef::createFromASCII("testErrorCallback1.js"), false);

    Evaluator::execute(g_context.get(), [](ExecutionStateRef* state) -> ValueRef* {
        ValueRef* cbResult = g_context.get()->globalObject()->get(state, StringRef::createFromASCII("errorCBResult"));
        EXPECT_TRUE(cbResult->isObject());
        EXPECT_TRUE(cbResult->asObject()->get(state, StringRef::createFromASCII("src"))->asString()->equalsWithASCIIString("testErrorCallback1.js", 21));
        EXPECT_TRUE(cbResult->asObject()->get(state, StringRef::createFromASCII("functionName"))->asString()->equalsWithASCIIString("anonymous", 9));
        EXPECT_TRUE(cbResult->asObject()->get(state, StringRef::createFromASCII("stack"))->asNumber() == 1);

        EXPECT_TRUE(g_context.get()->globalObject()->deleteOwnProperty(state, StringRef::createFromASCII("errorCBResult")));

        return ValueRef::createUndefined();
    });

    auto result2 = evalScript(g_context.get(), StringRef::createFromASCII("eval('new SyntaxError();');"), StringRef::createFromASCII("testErrorCallback2.js"), false);

    Evaluator::execute(g_context.get(), [](ExecutionStateRef* state) -> ValueRef* {
        ValueRef* cbResult = g_context.get()->globalObject()->get(state, StringRef::createFromASCII("errorCBResult"));
        EXPECT_TRUE(cbResult->isObject());
        EXPECT_TRUE(cbResult->asObject()->get(state, StringRef::createFromASCII("src"))->asString()->equalsWithASCIIString("eval code", 9));
        EXPECT_TRUE(cbResult->asObject()->get(state, StringRef::createFromASCII("functionName"))->asString()->length() == 0);

        EXPECT_TRUE(g_context.get()->globalObject()->deleteOwnProperty(state, StringRef::createFromASCII("errorCBResult")));

        return ValueRef::createUndefined();
    });

    auto result3 = evalScript(g_context.get(), StringRef::createFromASCII("function test() { try { throw new TypeError(); } catch (e) { this.errorCBResult.stack = e.stack } } test();"), StringRef::createFromASCII("testErrorCallback3.js"), false);

    Evaluator::execute(g_context.get(), [](ExecutionStateRef* state) -> ValueRef* {
        ValueRef* cbResult = g_context.get()->globalObject()->get(state, StringRef::createFromASCII("errorCBResult"));
        EXPECT_TRUE(cbResult->isObject());
        EXPECT_TRUE(cbResult->asObject()->get(state, StringRef::createFromASCII("src"))->asString()->equalsWithASCIIString("testErrorCallback3.js", 21));
        EXPECT_TRUE(cbResult->asObject()->get(state, StringRef::createFromASCII("functionName"))->asString()->equalsWithASCIIString("test", 4));
        EXPECT_TRUE(cbResult->asObject()->get(state, StringRef::createFromASCII("stack"))->asNumber() == 2);

        EXPECT_TRUE(g_context.get()->globalObject()->deleteOwnProperty(state, StringRef::createFromASCII("errorCBResult")));

        // Unregister ErrorCallback
        g_instance.get()->unregisterErrorCreationCallback();
        g_instance.get()->unregisterErrorThrowCallback();
        return ValueRef::createUndefined();
    });
}

TEST(PromiseHook, Basic1)
{
    Evaluator::execute(g_context.get(), [](ExecutionStateRef* state) -> ValueRef* {
        // Register PromiseHook
        g_instance.get()->registerPromiseHook([](ExecutionStateRef* state, VMInstanceRef::PromiseHookType type, PromiseObjectRef* promise, ValueRef* parent) -> void {
            GlobalObjectRef* globalObj = g_context.get()->globalObject();
            switch (type) {
            case VMInstanceRef::PromiseHookType::Init: {
                StringRef* prop = StringRef::createFromASCII("hookInit");
                int count = 1;
                if (globalObj->has(state, prop)) {
                    count += globalObj->get(state, prop)->asInt32();
                }
                globalObj->set(state, prop, ValueRef::create(count));
                break;
            }
            case VMInstanceRef::PromiseHookType::Resolve: {
                StringRef* prop = StringRef::createFromASCII("hookResolve");
                int count = 1;
                if (globalObj->has(state, prop)) {
                    count += globalObj->get(state, prop)->asInt32();
                }
                globalObj->set(state, prop, ValueRef::create(count));
                break;
            }
            case VMInstanceRef::PromiseHookType::Before: {
                StringRef* prop = StringRef::createFromASCII("hookBefore");
                int count = 1;
                if (globalObj->has(state, prop)) {
                    count += globalObj->get(state, prop)->asInt32();
                }
                globalObj->set(state, prop, ValueRef::create(count));
                break;
            }
            case VMInstanceRef::PromiseHookType::After: {
                StringRef* prop = StringRef::createFromASCII("hookAfter");
                int count = 1;
                if (globalObj->has(state, prop)) {
                    count += globalObj->get(state, prop)->asInt32();
                }
                globalObj->set(state, prop, ValueRef::create(count));
                break;
            }
            default:
                break;
            }
        });
        return ValueRef::createUndefined();
    });

    auto result = evalScript(g_context.get(), StringRef::createFromASCII("var p = new Promise((resolve, reject) => { resolve(1); }); p.then((v) => {});"), StringRef::createFromASCII("testPromiseHook.js"), false);

    Evaluator::execute(g_context.get(), [](ExecutionStateRef* state) -> ValueRef* {
        ValueRef* initProperty = g_context.get()->globalObject()->get(state, StringRef::createFromASCII("hookInit"));
        ValueRef* resolveProperty = g_context.get()->globalObject()->get(state, StringRef::createFromASCII("hookResolve"));
        ValueRef* beforeProperty = g_context.get()->globalObject()->get(state, StringRef::createFromASCII("hookBefore"));
        ValueRef* afterProperty = g_context.get()->globalObject()->get(state, StringRef::createFromASCII("hookAfter"));
        EXPECT_TRUE(initProperty->isInt32() && initProperty->asInt32() == 2);
        EXPECT_TRUE(resolveProperty->isInt32() && resolveProperty->asInt32() == 2);
        EXPECT_TRUE(beforeProperty->isInt32() && beforeProperty->asInt32() == 1);
        EXPECT_TRUE(afterProperty->isInt32() && afterProperty->asInt32() == 1);

        bool removeInit = g_context.get()->globalObject()->deleteOwnProperty(state, StringRef::createFromASCII("hookInit"));
        bool removeResolve = g_context.get()->globalObject()->deleteOwnProperty(state, StringRef::createFromASCII("hookResolve"));
        bool removeBefore = g_context.get()->globalObject()->deleteOwnProperty(state, StringRef::createFromASCII("hookBefore"));
        bool removeAfter = g_context.get()->globalObject()->deleteOwnProperty(state, StringRef::createFromASCII("hookAfter"));
        EXPECT_TRUE(removeInit);
        EXPECT_TRUE(removeResolve);
        EXPECT_TRUE(removeBefore);
        EXPECT_TRUE(removeAfter);

        // Unregister PromiseHook
        g_instance.get()->unregisterPromiseHook();
        return ValueRef::createUndefined();
    });
}

TEST(PromiseHook, Basic2)
{
    Evaluator::execute(g_context.get(), [](ExecutionStateRef* state) -> ValueRef* {
        // Register PromiseHook
        g_instance.get()->registerPromiseHook([](ExecutionStateRef* state, VMInstanceRef::PromiseHookType type, PromiseObjectRef* promise, ValueRef* parent) -> void {
            GlobalObjectRef* globalObj = g_context.get()->globalObject();
            switch (type) {
            case VMInstanceRef::PromiseHookType::Init: {
                StringRef* prop = StringRef::createFromASCII("hookInit");
                int count = 1;
                if (globalObj->has(state, prop)) {
                    count += globalObj->get(state, prop)->asInt32();
                }
                globalObj->set(state, prop, ValueRef::create(count));
                break;
            }
            case VMInstanceRef::PromiseHookType::Resolve: {
                StringRef* prop = StringRef::createFromASCII("hookResolve");
                int count = 1;
                if (globalObj->has(state, prop)) {
                    count += globalObj->get(state, prop)->asInt32();
                }
                globalObj->set(state, prop, ValueRef::create(count));
                break;
            }
            case VMInstanceRef::PromiseHookType::Before: {
                StringRef* prop = StringRef::createFromASCII("hookBefore");
                int count = 1;
                if (globalObj->has(state, prop)) {
                    count += globalObj->get(state, prop)->asInt32();
                }
                globalObj->set(state, prop, ValueRef::create(count));
                break;
            }
            case VMInstanceRef::PromiseHookType::After: {
                StringRef* prop = StringRef::createFromASCII("hookAfter");
                int count = 1;
                if (globalObj->has(state, prop)) {
                    count += globalObj->get(state, prop)->asInt32();
                }
                globalObj->set(state, prop, ValueRef::create(count));
                break;
            }
            default:
                break;
            }
        });

        // trigger PromiseHook
        auto p = PromiseObjectRef::create(state);
        p->then(state, ValueRef::createUndefined());
        p->fulfill(state, ValueRef::create(1));

        // execute pending jobs
        while (g_instance.get()->hasPendingJob()) {
            g_instance.get()->executePendingJob();
        }

        ValueRef* initProperty = g_context.get()->globalObject()->get(state, StringRef::createFromASCII("hookInit"));
        ValueRef* resolveProperty = g_context.get()->globalObject()->get(state, StringRef::createFromASCII("hookResolve"));
        ValueRef* beforeProperty = g_context.get()->globalObject()->get(state, StringRef::createFromASCII("hookBefore"));
        ValueRef* afterProperty = g_context.get()->globalObject()->get(state, StringRef::createFromASCII("hookAfter"));
        EXPECT_TRUE(initProperty->isInt32() && initProperty->asInt32() == 2);
        EXPECT_TRUE(resolveProperty->isInt32() && resolveProperty->asInt32() == 2);
        EXPECT_TRUE(beforeProperty->isInt32() && beforeProperty->asInt32() == 1);
        EXPECT_TRUE(afterProperty->isInt32() && afterProperty->asInt32() == 1);

        bool removeInit = g_context.get()->globalObject()->deleteOwnProperty(state, StringRef::createFromASCII("hookInit"));
        bool removeResolve = g_context.get()->globalObject()->deleteOwnProperty(state, StringRef::createFromASCII("hookResolve"));
        bool removeBefore = g_context.get()->globalObject()->deleteOwnProperty(state, StringRef::createFromASCII("hookBefore"));
        bool removeAfter = g_context.get()->globalObject()->deleteOwnProperty(state, StringRef::createFromASCII("hookAfter"));
        EXPECT_TRUE(removeInit);
        EXPECT_TRUE(removeResolve);
        EXPECT_TRUE(removeBefore);
        EXPECT_TRUE(removeAfter);

        // Unregister PromiseHook
        g_instance.get()->unregisterPromiseHook();
        return ValueRef::createUndefined();
    });
}

TEST(PromiseRejectCallback, Basic1)
{
    Evaluator::execute(g_context.get(), [](ExecutionStateRef* state) -> ValueRef* {
        // Register PromiseRejectCallback
        g_instance.get()->registerPromiseRejectCallback([](ExecutionStateRef* state, PromiseObjectRef* promise, ValueRef* value, VMInstanceRef::PromiseRejectEvent event) -> void {
            GlobalObjectRef* globalObj = g_context.get()->globalObject();
            switch (event) {
            case VMInstanceRef::PromiseRejectEvent::PromiseRejectWithNoHandler: {
                EXPECT_TRUE(promise->promiseResult() == value);
                EXPECT_TRUE(value->isInt32() && value->asInt32() == 1);
                StringRef* prop = StringRef::createFromASCII("promiseRejectWithNoHandler");
                int count = 1;
                if (globalObj->has(state, prop)) {
                    count += globalObj->get(state, prop)->asInt32();
                }
                globalObj->set(state, prop, ValueRef::create(count));
                break;
            }
            case VMInstanceRef::PromiseRejectEvent::PromiseHandlerAddedAfterReject: {
                EXPECT_TRUE(promise->promiseResult() == value);
                EXPECT_TRUE(value->isInt32() && value->asInt32() == 1);
                StringRef* prop = StringRef::createFromASCII("promiseHandlerAddedAfterReject");
                int count = 1;
                if (globalObj->has(state, prop)) {
                    count += globalObj->get(state, prop)->asInt32();
                }
                globalObj->set(state, prop, ValueRef::create(count));
                break;
            }
            default:
                break;
            }
        });
        return ValueRef::createUndefined();
    });

    auto result = evalScript(g_context.get(), StringRef::createFromASCII("var p = new Promise((resolve, reject) => { reject(1); }); p.then((v) => {}, (v) => {});"), StringRef::createFromASCII("testPromiseRejectCallback.js"), false);

    Evaluator::execute(g_context.get(), [](ExecutionStateRef* state) -> ValueRef* {
        ValueRef* noHandler = g_context.get()->globalObject()->get(state, StringRef::createFromASCII("promiseRejectWithNoHandler"));
        ValueRef* addedAfterHandler = g_context.get()->globalObject()->get(state, StringRef::createFromASCII("promiseHandlerAddedAfterReject"));
        EXPECT_TRUE(noHandler->isInt32() && noHandler->asInt32() == 1);
        EXPECT_TRUE(addedAfterHandler->isInt32() && addedAfterHandler->asInt32() == 1);

        bool removeNoHandler = g_context.get()->globalObject()->deleteOwnProperty(state, StringRef::createFromASCII("promiseRejectWithNoHandler"));
        bool removeAddedAfterHandler = g_context.get()->globalObject()->deleteOwnProperty(state, StringRef::createFromASCII("promiseHandlerAddedAfterReject"));
        EXPECT_TRUE(removeNoHandler);
        EXPECT_TRUE(removeAddedAfterHandler);

        // Unregister PromiseRejectCallback
        g_instance.get()->unregisterPromiseRejectCallback();
        return ValueRef::createUndefined();
    });
}

TEST(Serializer, CanonicalizesExternalNaN)
{
    std::string record;
    ASSERT_TRUE(SerializerRef::serializeInto(ValueRef::create(0), record));
    const double input = -std::numeric_limits<double>::quiet_NaN();
    ASSERT_EQ(1 + sizeof(input), record.size());
    memcpy(&record[1], &input, sizeof(input));
    size_t offset = 0;
    auto* restored = SerializerRef::deserializeFrom(g_context.get(), record.data(), record.size(), offset);
    EXPECT_EQ(record.size(), offset);
    expectCanonicalNaN(restored);
}

TEST(Serializer, Basic1)
{
    std::string obuf;
    ValueRef* v1 = ValueRef::createUndefined();
    SerializerRef::serializeInto(v1, obuf);
    size_t offset = 0;
    ValueRef* v2 = SerializerRef::deserializeFrom(g_context.get(), obuf.data(), obuf.length(), offset);
    EXPECT_TRUE(v2->isUndefined());
}

TEST(Serializer, Basic2)
{
    std::string obuf;
    ValueRef* v1 = ValueRef::createNull();
    SerializerRef::serializeInto(v1, obuf);
    size_t offset = 0;
    ValueRef* v2 = SerializerRef::deserializeFrom(g_context.get(), obuf.data(), obuf.length(), offset);
    EXPECT_TRUE(v2->isNull());
}

TEST(Serializer, Basic3)
{
    std::string obuf;
    ValueRef* v1 = ValueRef::create(true);
    SerializerRef::serializeInto(v1, obuf);
    size_t offset = 0;
    ValueRef* v2 = SerializerRef::deserializeFrom(g_context.get(), obuf.data(), obuf.length(), offset);
    EXPECT_TRUE(v2->asBoolean());
}

TEST(Serializer, Basic4)
{
    std::string obuf;
    ValueRef* v1 = ValueRef::create(123123.0);
    SerializerRef::serializeInto(v1, obuf);
    size_t offset = 0;
    ValueRef* v2 = SerializerRef::deserializeFrom(g_context.get(), obuf.data(), obuf.length(), offset);
    EXPECT_TRUE(v2->asNumber() == 123123.0);
}

TEST(Serializer, Basic5)
{
    std::string obuf;
    ValueRef* v1 = StringRef::createFromUTF8("asdfhelohellohellohelloasdfasdflksadjf;laksvn;lasdkf;lkjasd;lfkj");
    SerializerRef::serializeInto(v1, obuf);
    size_t offset = 0;
    ValueRef* v2 = SerializerRef::deserializeFrom(g_context.get(), obuf.data(), obuf.length(), offset);
    EXPECT_TRUE(v2->asString()->equals(v1->asString()));
}

TEST(Serializer, Basic6)
{
    std::string obuf;
    ValueRef* v1 = BigIntRef::create(StringRef::createFromASCII("123123123123123123123123123123123123123123321"));
    SerializerRef::serializeInto(v1, obuf);
    size_t offset = 0;
    ValueRef* v2 = SerializerRef::deserializeFrom(g_context.get(), obuf.data(), obuf.length(), offset);
    EXPECT_TRUE(v2->asBigInt()->equals(v1->asBigInt()));
}

TEST(Serializer, Basic7)
{
    std::string obuf;
    ValueRef* v1 = SymbolRef::create(nullptr);
    SerializerRef::serializeInto(v1, obuf);
    size_t offset = 0;
    ValueRef* v2 = SerializerRef::deserializeFrom(g_context.get(), obuf.data(), obuf.length(), offset);
    EXPECT_TRUE(v2->asSymbol()->descriptionValue()->isUndefined());
}

TEST(Serializer, Basic8)
{
    std::string obuf;
    ValueRef* v1 = SymbolRef::create(StringRef::createFromASCII("asdfasdfasdf"));
    SerializerRef::serializeInto(v1, obuf);
    size_t offset = 0;
    ValueRef* v2 = SerializerRef::deserializeFrom(g_context.get(), obuf.data(), obuf.length(), offset);
    EXPECT_TRUE(v2->asSymbol()->descriptionString()->equalsWithASCIIString("asdfasdfasdf", 12));
}

TEST(Serializer, Basic9)
{
    std::string obuf;
    ValueRef* v1 = ValueRef::create(123123.0);
    SerializerRef::serializeInto(v1, obuf);
    v1 = StringRef::createFromUTF8("asdfhelohellohellohelloasdfasdflksadjf;laksvn;lasdkf;lkjasd;lfkj");
    SerializerRef::serializeInto(v1, obuf);
    size_t offset = 0;
    ValueRef* v2 = SerializerRef::deserializeFrom(g_context.get(), obuf.data(), obuf.length(), offset);
    EXPECT_TRUE(v2->asNumber() == 123123.0);
    v2 = SerializerRef::deserializeFrom(g_context.get(), obuf.data(), obuf.length(), offset);
    EXPECT_TRUE(v2->asString()->equals(v1->asString()));
}

TEST(ExecutionState, TryCatchFinally)
{
    Evaluator::execute(g_context, [](ExecutionStateRef* state) -> ValueRef* {
        FunctionObjectRef::NativeFunctionInfo nativeFunctionInfo(AtomicStringRef::create(g_context.get(), "test"), [](ExecutionStateRef* state, ValueRef* thisValue, size_t argc, ValueRef** argv, bool isConstructCall) -> ValueRef* {
                                                                     OptionalRef<ExecutionStateRef> e = state;
                                                                     if (argv[0]->asNumber() == 1) {
                                                                         while (e) {
                                                                             if (e->onTry()) {
                                                                                 return ValueRef::createUndefined();
                                                                             }
                                                                             e = e->parent();
                                                                         }
                                                                     } else if (argv[0]->asNumber() == 2) {
                                                                         while (e) {
                                                                             if (e->onCatch()) {
                                                                                 return ValueRef::createUndefined();
                                                                             }
                                                                             e = e->parent();
                                                                         }
                                                                     } else {
                                                                         while (e) {
                                                                             if (e->onFinally()) {
                                                                                 return ValueRef::createUndefined();
                                                                             }
                                                                             e = e->parent();
                                                                         }
                                                                     }
                                                                     EXPECT_TRUE(false);
                                                                     return ValueRef::createUndefined(); }, 1, true, false);
        FunctionObjectRef* buildFunctionObjectRef = FunctionObjectRef::create(state, nativeFunctionInfo);
        g_context->globalObject()->defineDataProperty(state, StringRef::createFromASCII("tryCatchTest"), buildFunctionObjectRef, true, true, true);
        return ValueRef::createUndefined();
    });

    evalScript(g_context.get(), StringRef::createFromASCII("try { tryCatchTest(1); throw 1; } catch(e) { tryCatchTest(2) } finally{ tryCatchTest(3) }"), StringRef::createFromASCII("test.js"), false);
}

TEST(IteratorObject, GenericIterator)
{
    std::vector<int> sampleData = { 0, 1, 2 };
    struct IteratorData {
        std::vector<int>& data;
        size_t index;

        IteratorData(std::vector<int>& data)
            : data(data)
            , index(0)
        {
        }
    };

    IteratorData d(sampleData);

    Evaluator::execute(g_context, [](ExecutionStateRef* state, IteratorData* data) -> ValueRef* {
        GenericIteratorObjectRef* o = GenericIteratorObjectRef::create(state, [](ExecutionStateRef* state, void* data) -> std::pair<ValueRef*, bool> {
            IteratorData* d = (IteratorData*)data;
            if (d->index >= d->data.size()) {
                return std::make_pair(ValueRef::createUndefined(), true);
            }
            return std::make_pair(ValueRef::create(d->data[d->index++]), false);
        },
                                                                       data);
        g_context->globalObject()->defineDataProperty(state, StringRef::createFromASCII("genericIteratorTest"), o, true, true, true);
        return ValueRef::createUndefined(); }, &d);

    evalScript(g_context.get(), StringRef::createFromASCII(R"(
    {
        let idx = 0;
        for(let xx of genericIteratorTest) {
            testAssert(xx, idx++)
        }
    }
)"),
               StringRef::createFromASCII("test.js"), false);
}

TEST(ReloadableString, Basic)
{
    char reloadableStringTestSource[] = "let x = 'test String'";
    EXPECT_TRUE(StringRef::isReloadableStringEnabled());

    struct Data {
        char* string;
        bool flag;
    };

    Data d;
    d.string = reloadableStringTestSource;
    d.flag = false;

    StringRef* string = StringRef::createReloadableString(g_context->vmInstance(), true, strlen(reloadableStringTestSource), &d, [](void* callbackData) -> void* {
        Data* d = static_cast<Data*>(callbackData);
        const char* reloadableStringTestSource = static_cast<const char*>(d->string);
        size_t len = strlen(reloadableStringTestSource);
        void* ptr = malloc(len);
        memcpy(ptr, reloadableStringTestSource, len);
        d->flag = true;
        return ptr; }, [](void* memoryPtr, void* callbackData) {
        Data* d = static_cast<Data*>(callbackData);
        d->flag = false;
        free(memoryPtr); });

    EXPECT_FALSE(d.flag);
    EXPECT_TRUE(string->has8BitContent());
    EXPECT_FALSE(d.flag);
    string->length();
    EXPECT_FALSE(d.flag);
    string->charAt(0);
    EXPECT_TRUE(d.flag);
    EXPECT_TRUE(string->equalsWithASCIIString(reloadableStringTestSource, strlen(reloadableStringTestSource)));
    g_context->vmInstance()->enterIdleMode();
    EXPECT_FALSE(d.flag);

    Evaluator::execute(g_context, [](ExecutionStateRef* state, StringRef* string, Data* d) -> ValueRef* {
        ValueRef* argv[1] = { StringRef::createFromASCII("asdf") };
        EXPECT_FALSE(d->flag);
        auto fn = FunctionObjectRef::create(state, AtomicStringRef::create(state->context(), "test"), 1, argv, string);
        // body string(string) is unloaded right after function creation because body string is no longer necessary when function creation finished
        EXPECT_FALSE(d->flag);
        EXPECT_TRUE(fn->toString(state)->toStdUTF8String() == "function test(asdf\n) {\nlet x = 'test String'\n}");
        EXPECT_FALSE(d->flag);
        EXPECT_TRUE(fn->toString(state)->has8BitContent());
        EXPECT_FALSE(d->flag);
        string->charAt(0);
        EXPECT_TRUE(d->flag);
        g_context->vmInstance()->enterIdleMode();
        EXPECT_FALSE(d->flag);

        return ValueRef::createUndefined(); }, string, &d);
}

TEST(ReloadableString, StringBufferAccessDataHoldsBuffer)
{
    char reloadableStringTestSource[] = "reloadable string buffer access test";
    EXPECT_TRUE(StringRef::isReloadableStringEnabled());

    struct Data {
        const char* string;
        bool loaded;
    };

    Data d;
    d.string = reloadableStringTestSource;
    d.loaded = false;

    StringRef* string = StringRef::createReloadableString(g_context->vmInstance(), true, strlen(reloadableStringTestSource), &d, [](void* callbackData) -> void* {
        Data* d = static_cast<Data*>(callbackData);
        size_t len = strlen(d->string);
        void* ptr = malloc(len);
        memcpy(ptr, d->string, len);
        d->loaded = true;
        return ptr; }, [](void* memoryPtr, void* callbackData) {
        Data* d = static_cast<Data*>(callbackData);
        d->loaded = false;
        free(memoryPtr); });

    {
        auto accessData = string->stringBufferAccessData();
        EXPECT_TRUE(d.loaded);
        EXPECT_TRUE(accessData.has8BitContent);
        EXPECT_EQ(accessData.length, strlen(reloadableStringTestSource));

        // the buffer of a reloadable string must stay loaded while someone
        // holds its StringBufferAccessDataRef
        g_context->vmInstance()->enterIdleMode();
        EXPECT_TRUE(d.loaded);
        EXPECT_TRUE(memcmp(accessData.buffer, reloadableStringTestSource, accessData.length) == 0);

        {
            // a copy owns a reference of its own
            auto copiedAccessData = accessData;
            g_context->vmInstance()->enterIdleMode();
            EXPECT_TRUE(d.loaded);
            EXPECT_TRUE(memcmp(copiedAccessData.buffer, reloadableStringTestSource, copiedAccessData.length) == 0);
        }

        g_context->vmInstance()->enterIdleMode();
        EXPECT_TRUE(d.loaded);
    }

    // the last reference is released, so the buffer can be unloaded again
    g_context->vmInstance()->enterIdleMode();
    EXPECT_FALSE(d.loaded);
}

TEST(Array, FlattenStackOverflow)
{
    const char source[] = R"JS(
(function () {
    var cyclic = [];
    cyclic[0] = cyclic;
    var threw = false;
    try { cyclic.flat(Infinity); }
    catch (error) {
        if (!(error instanceof RangeError)) throw error;
        threw = true;
    }
    if (!threw) throw new Error("Missing flatten stack overflow exception");
    for (var depth of [0, 1, 2]) {
        var result = cyclic.flat(depth);
        if (result.length !== 1 || result[0] !== cyclic) throw new Error("Incorrect finite flatten result");
    }
    var mapped = cyclic.flatMap(value => value);
    if (mapped.length !== 1 || mapped[0] !== cyclic) throw new Error("Incorrect flatMap result");
    if ([1, [2, [3]]].flat(Infinity).join() !== "1,2,3") throw new Error("Incorrect nested flatten result");
    return true;
})()
)JS";
    EXPECT_EQ(evalScript(g_context.get(), StringRef::createFromASCII(source),
                         StringRef::createFromASCII("array-flat-stack-overflow.js"), false),
              "true");
}

TEST(Array, ShrinkAfterExactAllocation)
{
    const char source[] = R"JS(
(function () {
    for (var size of [32, 64, 86, 1024, 10000]) {
        var array = [];
        for (var i = 0; i < 17; ++i) array.push(i);
        array.length = size;
        array.splice(17);
        if (array.length !== 17) throw new Error("Incorrect truncated length");
        for (var i = 0; i < 17; ++i) {
            if (array[i] !== i) throw new Error("Lost element during shrink");
        }
        array.push(17);
        if (array.length !== 18 || array[17] !== 17) throw new Error("Invalid capacity after shrink");
    }
    // Exercise both bytecode sites while repeatedly discarding fitted storage.
    const mixed = [-8];
    for (let length = 0; length < 25; ++length) {
        mixed["length"] = length;
        if (mixed.length !== length) throw new Error("Incorrect computed length write");
        mixed.length = 10000;
        if (mixed.length !== 10000) throw new Error("Incorrect named length write");
    }
    return true;
})()
)JS";
    EXPECT_EQ(evalScript(g_context.get(), StringRef::createFromASCII(source),
                         StringRef::createFromASCII("array-exact-capacity-shrink.js"), false),
              "true");
}

TEST(Array, SortComparatorResizesArray)
{
    const char source[] = R"JS(
(function () {
    function check(value) { if (!value) throw new Error("Incorrect sort result"); }
    for (var newLength of [0, 8, 10000]) {
        var array = [];
        for (var i = 0; i < 17; ++i) array.push(16 - i);
        check(array.sort((a, b) => { array.length = newLength; return a - b; }) === array);
        check(array.length === Math.max(17, newLength));
        for (var i = 0; i < 17; ++i) check(array[i] === i);
    }
    // Restoring sorted elements must not restore holes removed by the comparator.
    var sparse = [2, 1, , , ];
    sparse.sort((a, b) => { sparse.length = 0; return a - b; });
    check(sparse.length === 2 && sparse[0] === 1 && sparse[1] === 2);
    var extended = [2, 1];
    extended.sort((a, b) => { extended[100] = 42; return a - b; });
    check(extended.length === 101 && extended[100] === 42 && extended[0] === 1 && extended[1] === 2);
    var frozen = [2, 1];
    var threw = false;
    try { frozen.sort((a, b) => { Object.freeze(frozen); return a - b; }); }
    catch (error) { check(error instanceof TypeError); threw = true; }
    check(threw);
    return true;
})()
)JS";
    EXPECT_EQ(evalScript(g_context.get(), StringRef::createFromASCII(source),
                         StringRef::createFromASCII("array-sort-comparator-resize.js"), false),
              "true");
}

TEST(Array, SparseIndicesAfterCachedStructureCopy)
{
    const char source[] = R"JS(
(function () {
    function check(value) { if (!value) throw new Error("Inconsistent indexed properties"); }
    function checkKeys(object) {
        var keys = Reflect.ownKeys(object);
        check(new Set(keys).size === keys.length);
        for (var key of keys) check(Object.getOwnPropertyDescriptor(object, key) !== undefined);
        return keys;
    }
    for (var fail of [
        a => a.forEach(), a => a.reduce(), a => a.reduceRight(),
        a => a.map(), a => a.at(Symbol())
    ]) {
        var array = [3, 2, 1];
        for (var i = 0; i < 12; ++i) {
            Object.defineProperty(array, 99, {configurable: true, set() {}});
            array.sort();
            array[7] = i;
            array.reverse();
            var threw = false;
            try { fail(array); }
            catch (error) { check(error instanceof TypeError); threw = true; }
            check(threw);
            checkKeys(array);
        }
    }
    // A map keeps value slots in append order even after deletion takes the
    // index count below its creation threshold. Warm a named-property cache
    // so each mutation copies the structure instead of moving its storage.
    for (var count of [1, 2, 4, 7, 8, 9, 64, 65]) {
        for (var mutation = 0; mutation < 4; ++mutation) {
            var object = {marker: true};
            for (var i = 0; i < 100 + count; ++i) object[i] = i;
            for (var i = 0; i < 100; ++i) delete object[i];
            object[1] = 1;
            for (var warm = 0; warm < 16; ++warm) check(object.marker);
            var expected = ["1"];
            var symbol = Symbol();
            if (mutation === 0) Object.defineProperty(object, 100, {enumerable: false});
            if (mutation === 1) object.extra = true;
            if (mutation === 2) object[symbol] = true;
            if (mutation === 3) { object[2] = 2; expected.push("2"); }
            check(object[1] === 1 && object.marker);
            for (var i = 100; i < 100 + count; ++i) {
                check(object[i] === i);
                expected.push(String(i));
            }
            expected.push("marker");
            if (mutation === 1) expected.push("extra");
            if (mutation === 2) expected.push(symbol);
            var keys = checkKeys(object);
            check(keys.length === expected.length);
            for (var i = 0; i < keys.length; ++i) check(keys[i] === expected[i]);
            if (mutation === 0) check(!Object.getOwnPropertyDescriptor(object, 100).enumerable);
            if (mutation === 1) check(object.extra);
            if (mutation === 2) check(object[symbol]);
            if (mutation === 3) check(object[2] === 2);
        }
    }
    return true;
})()
)JS";
    EXPECT_EQ(evalScript(g_context.get(), StringRef::createFromASCII(source),
                         StringRef::createFromASCII("array-sparse-cached-structure.js"), false),
              "true");
}

TEST(Generator, DelegateThrowAfterCompletedTry)
{
    const char source[] = R"JS(
(function () {
    function check(value) { if (!value) throw new Error("Incorrect iterator completion"); }
    for (var factory of [
        function* () { try {} catch (error) {} yield* [1]; },
        function* () { try {} finally {} yield* [1]; },
        function* () { try { throw 1; } catch (error) {} yield* [1]; },
        function* () { try { yield* [1]; } finally {} }
    ]) {
        var generator = factory();
        check(generator.next().value === 1);
        var threw = false;
        try { generator.throw(42); }
        catch (error) { check(error instanceof TypeError); threw = true; }
        check(threw && generator.next().done);
    }
    // Missing throw() must still close the delegate and propagate close errors.
    for (var failClose of [false, true]) {
        var closed = 0;
        var closeError = {};
        var delegate = {
            [Symbol.iterator]() { return this; },
            next() { return {value: 1, done: false}; },
            return() { ++closed; if (failClose) throw closeError; return {}; }
        };
        var generator = (function* () { try {} catch (error) {} yield* delegate; })();
        check(generator.next().value === 1);
        var threw = false;
        try { generator.throw(42); }
        catch (error) { check(failClose ? error === closeError : error instanceof TypeError); threw = true; }
        check(threw && closed === 1 && generator.next().done);
    }
    return true;
})()
)JS";
    EXPECT_EQ(evalScript(g_context.get(), StringRef::createFromASCII(source),
                         StringRef::createFromASCII("generator-delegate-throw-completed-try.js"), false),
              "true");
}

TEST(ByteCode, TypedArrayLengthAfterInlineCache)
{
    const char source[] = R"JS(
(function () {
    function check(actual, expected) {
        if (actual !== expected) throw new Error("Expected length " + expected + ", got " + actual);
    }
    // Each function needs a fresh bytecode site. Cover no cache, simple own
    // property caches, and complex missing/accessor/deep-prototype caches.
    var inherited = Object.create(Object.create({length: 23}));
    var warmups = [null, {}, {length: 23}, {get length() { return 23; }}, inherited];
    for (var warmup of warmups) {
        for (var intrinsicFirst of [false, true]) {
            var read = new Function("object", "return object.length;");
            if (warmup !== null) {
                for (var i = 0; i < 8; i++) check(read(warmup), warmup.length);
            }
            if (intrinsicFirst) {
                // Retag to the Length opcode while preserving the installed cache.
                check(read(new Uint8Array(3)), 3);
                check(read(new Int8Array(4)), 4);
            }
            var array = new Uint8Array(1);
            Object.defineProperty(array, "length", {value: 7, configurable: true});
            check(read(array), 7);
            check(read(array), 7);
            delete array.length;
            check(read(array), 1);
            var calls = 0;
            Object.defineProperty(array, "length", {
                configurable: true,
                get: function () {
                    if (this !== array) throw new Error("Wrong accessor receiver");
                    calls++;
                    return 9;
                }
            });
            check(read(array), 9);
            check(read(array), 9);
            check(calls, 2);
            delete array.length;
            var proto = Object.create(Uint8Array.prototype);
            Object.defineProperty(proto, "length", {value: 11, configurable: true});
            Object.setPrototypeOf(array, proto);
            check(read(array), 11);
            check(read(array), 11);
            delete proto.length;
            check(read(array), 1);
            check(read(new Uint8Array(0)), 0);
            check(read([1, 2]), 2);
            check(read("abc"), 3);
            if (warmup !== null) check(read(warmup), warmup.length);
        }
    }
    var typed = new Uint8Array(4);
    var prototype = Object.getPrototypeOf(typed);
    var shared = Object.getPrototypeOf(prototype);
    var originalLength = Object.getOwnPropertyDescriptor(shared, "length");
    var readLength = new Function("object", "return object.length;");
    for (var warm = 0; warm < 20; ++warm) check(readLength(typed), 4);
    try {
        Object.defineProperty(shared, "length", {
            configurable: true,
            get: function () { check(this, typed); return 19; }
        });
        check(readLength(typed), 19);
        delete shared.length;
        check(readLength(typed), undefined);
        Object.defineProperty(shared, "length", originalLength);
        check(readLength(typed), 4);

        Object.setPrototypeOf(typed, [1, 2]);
        check(readLength(typed), 2);
        Object.setPrototypeOf(typed, prototype);
        Object.setPrototypeOf(prototype, new Proxy({}, {
            get: function (target, name, receiver) {
                check(receiver, typed);
                return name === "length" ? 21 : undefined;
            }
        }));
        check(readLength(typed), 21);
    } finally {
        Object.setPrototypeOf(prototype, shared);
        Object.setPrototypeOf(typed, prototype);
        Object.defineProperty(shared, "length", originalLength);
    }
    check(readLength(typed), 4);
    // Original crash reproducer: the second TypedArray hit used a cached
    // pointer as a property name stored by the first hit.
    for (var i = 0; i < 9; i++) (i < 4 ? {} : new Int8Array()).length;
    return true;
})()
)JS";
    EXPECT_EQ(evalScript(g_context.get(), StringRef::createFromASCII(source),
                         StringRef::createFromASCII("typed-array-length-inline-cache.js"), false),
              "true");
}

TEST(Object, DeepPrototypeIteration)
{
    const char source[] = R"JS(
(function () {
    function C() {}
    var root = { inherited: 17 };
    var object = root;
    for (var i = 0; i < 100000; i++) {
        C.prototype = object;
        object = new C();
    }
    object.x = 1;
    object[5] = 2;
    if (!Reflect.set(object, "y", 3)) throw new Error('set failed');
    if (object.x !== 1 || object[5] !== 2 || object.y !== 3) throw new Error('lost write');
    if (!("inherited" in object) || "missing" in object) throw new Error('has failed');
    if (!Reflect.set(object, "inherited", 42) || root.inherited !== 17 || object.inherited !== 42) throw new Error('receiver changed');
    var setterReceiver;
    Object.defineProperty(root, "setter", { set(value) { setterReceiver = this; this.value = value; } });
    object.setter = 19;
    if (setterReceiver !== object || object.value !== 19) throw new Error('setter receiver changed');
    Object.defineProperty(root, "readonly", { value: 1 });
    if (Reflect.set(object, "readonly", 2)) throw new Error('readonly write accepted');
    // Exercise a prototype walk when JavaScript has already exhausted its stack.
    function F() {
        F.prototype = this;
        try { new F(); } catch (error) {
            if (!(error instanceof RangeError)) throw error;
        }
        this[42] = 1;
    }
    try { new F(); } catch (error) {
        if (!(error instanceof RangeError)) throw error;
    }
    return true;
})()
)JS";
    EXPECT_EQ(evalScript(g_context.get(), StringRef::createFromASCII(source),
                         StringRef::createFromASCII("deep-prototype-stack.js"), false),
              "true");
}

TEST(Object, DeepProxyTargetStackOverflow)
{
    const char source[] = R"JS(
(function () {
    var target = { x: 1 };
    var proxy = target;
    for (var i = 0; i < 100000; ++i) proxy = new Proxy(proxy, {});
    var operations = [
        () => Object.getOwnPropertyDescriptor(proxy, "x").value === 1,
        () => Object.defineProperty(proxy, "x", { value: 2 }) === proxy && target.x === 2,
        () => Reflect.deleteProperty(proxy, "x") && !Object.prototype.hasOwnProperty.call(target, "x"),
        () => Object.preventExtensions(proxy) === proxy && !Object.isExtensible(target),
        () => new Proxy(proxy, { get() { return 1; } }).x === 1
    ];
    // Native frame sizes and stack budgets vary. If the chain fits on the
    // stack, the operation must complete with the expected result instead.
    for (var operation of operations) {
        var result;
        try { result = operation(); } catch (error) {
            if (error instanceof RangeError) continue;
            throw error;
        }
        if (!result) throw new Error("Incorrect Proxy operation result");
    }
    return true;
})()
)JS";
    EXPECT_EQ(evalScript(g_context.get(), StringRef::createFromASCII(source),
                         StringRef::createFromASCII("deep-proxy-target-stack.js"), false),
              "true");
}

TEST(Object, CachedMissingPropertyWithProxyReceiver)
{
    const char source[] = R"JS(
(() => {
    const plain = {};
    const forwarding = new Proxy({ value: 1 }, {});
    const trapping = new Proxy({}, {
        get(target, key) {
            return key === "value" ? 2 : Reflect.get(target, key);
        }
    });
    const receivers = [plain, forwarding, plain, trapping];
    const expected = [undefined, 1, undefined, 2];
    for (let i = 0; i < 20; ++i) {
        const index = i % receivers.length;
        if (receivers[index].value !== expected[index])
            return false;
    }
    return true;
})()
)JS";
    EXPECT_EQ(evalScript(g_context.get(), StringRef::createFromASCII(source),
                         StringRef::createFromASCII("proxy-property-cache.js"), false),
              "true");
}

TEST(AsyncGenerator, StackOverflowDuringCompletion)
{
    const char source[] = R"JS(
(function () {
    function F() {
        try { new F(); } catch (error) {}
        async function* g() {}
        g().next();
    }
    new F();
    new F();
    return true;
})()
)JS";
    EXPECT_EQ(evalScript(g_context.get(), StringRef::createFromASCII(source),
                         StringRef::createFromASCII("async-generator-stack.js"), false),
              "true");
}

TEST(AsyncGenerator, CompletionExceptionPreservesNextRequest)
{
    eval(g_context.get(), StringRef::createFromASCII(R"JS(
        var release1734;
        var gate1734 = new Promise(resolve => { release1734 = resolve; });
        var generator1734 = (async function* () { await gate1734; return 1; })();
        var first1734 = generator1734.next();
        var second1734 = generator1734.next();
    )JS"));
    g_instance.get()->registerPromiseHook([](ExecutionStateRef* state, VMInstanceRef::PromiseHookType type, PromiseObjectRef* promise, ValueRef* parent) {
        if (type == VMInstanceRef::PromiseHookType::Resolve
            && promise == state->context()->globalObject()->get(state, StringRef::createFromASCII("first1734"))) {
            // Fail after the first request is dequeued, with another still pending.
            g_instance.get()->unregisterPromiseHook();
            state->throwException(RangeErrorObjectRef::create(state, StringRef::createFromASCII("completion failure")));
        }
    });
    eval(g_context.get(), StringRef::createFromASCII("release1734()"));
    bool sawException = false;
    while (g_instance.get()->hasPendingJob()) {
        auto result = g_instance.get()->executePendingJob();
        if (!result.isSuccessful()) {
            sawException = true;
            EXPECT_EQ(result.resultOrErrorToString(g_context.get())->toStdUTF8String(), "RangeError: completion failure");
        }
    }
    g_instance.get()->unregisterPromiseHook();
    EXPECT_TRUE(sawException);
    EXPECT_EQ(eval(g_context.get(), StringRef::createFromASCII("second1734"))->asPromiseObject()->state(), PromiseObjectRef::Pending);
    // The remaining request can still complete normally on the next enqueue.
    eval(g_context.get(), StringRef::createFromASCII("generator1734.next()"));
    EXPECT_EQ(eval(g_context.get(), StringRef::createFromASCII("second1734"))->asPromiseObject()->state(), PromiseObjectRef::FulFilled);
    eval(g_context.get(), StringRef::createFromASCII("delete globalThis.release1734; delete globalThis.gate1734; delete globalThis.generator1734; delete globalThis.first1734; delete globalThis.second1734;"));
}

TEST(AsyncGenerator, QueuedRequestsPreservePausedScopes)
{
    const char source[] = R"JS(
        var queuedScopes1744;
        (function () {
            let afterBlock = 0, finalized = 0;
            async function* withFinally() {
                try { { let v = 1; () => v; yield v; } }
                finally { await 0; }
                return 2;
            }
            async function* withBlock() {
                { let v = 1; () => v; yield v; }
                await 0;
                return 2;
            }
            async function* withAwait() {
                yield 1;
                { let v; () => v; await 0; }
                ++afterBlock;
                return 2;
            }
            async function* withReturn() {
                try { { let v = 1; () => v; yield v; } }
                finally { await 0; ++finalized; }
            }
            async function* withThrow() {
                try { { let v = 1; () => v; yield v; } }
                finally { await 0; ++finalized; }
            }
            function queue(generator, abrupt) {
                const first = generator.next();
                const second = abrupt ? abrupt(generator) : generator.next();
                const third = generator.next();
                return Promise.all([first, second, third]).then(([a, b, c]) =>
                    [a.value, a.done, b.value, b.done, c.value, c.done]);
            }
            Promise.all([
                queue(withFinally()), queue(withBlock()), queue(withAwait()),
                queue(withReturn(), generator => generator.return(9)),
                queue(withThrow(), generator => generator.throw(8).catch(error => ({ value: error, done: true })))
            ]).then(results => {
                queuedScopes1744 = JSON.stringify(results) + ";" + afterBlock + ";" + finalized;
            });
        })();
        "ready";
    )JS";
    EXPECT_EQ(evalScript(g_context.get(), StringRef::createFromASCII(source),
                         StringRef::createFromASCII("async-generator-queued-scopes.js"), false),
              "ready");
    while (g_instance.get()->hasPendingJob()) {
        auto result = g_instance.get()->executePendingJob();
        ASSERT_TRUE(result.isSuccessful()) << result.resultOrErrorToString(g_context.get())->toStdUTF8String();
    }
    EXPECT_EQ(evalScript(g_context.get(), StringRef::createFromASCII("queuedScopes1744"),
                         StringRef::createFromASCII("async-generator-queued-results.js"), false),
              "[[1,false,2,true,null,true],[1,false,2,true,null,true],[1,false,2,true,null,true],[1,false,9,true,null,true],[1,false,8,true,null,true]];1;2");
}

TEST(AsyncGenerator, StackOverflowAfterYieldReleaseSafety)
{
    const char source[] = R"JS(
        var result1755 = "";
        (function () {
            async function* g() { yield 1; return 2; }
            const it = g();
            it.next();
            function rec(n) {
                try {
                    rec(n + 1);
                } catch (e) {
                }
            }
            rec(0);
            it["throw"](new Error("x")).then(
                () => { result1755 = "fulfilled"; },
                e => { result1755 = e.message; }
            );
        })();
        "ready";
    )JS";
    EXPECT_EQ(evalScript(g_context.get(), StringRef::createFromASCII(source),
                         StringRef::createFromASCII("async-generator-stack-overflow-release.js"), false),
              "ready");
    while (g_instance.get()->hasPendingJob()) {
        auto result = g_instance.get()->executePendingJob();
        ASSERT_TRUE(result.isSuccessful()) << result.resultOrErrorToString(g_context.get())->toStdUTF8String();
    }
    EXPECT_EQ(evalScript(g_context.get(), StringRef::createFromASCII("result1755"),
                         StringRef::createFromASCII("async-generator-stack-overflow-result.js"), false),
              "x");
    eval(g_context.get(), StringRef::createFromASCII("delete globalThis.result1755;"));
}

TEST(AsyncGenerator, StackOverflowMultiplePendingGenerators)
{
    const char source[] = R"JS(
        var passed1755 = true;
        (function () {
            async function* g() { yield 1; return 2; }
            const gens = [];
            for (let i = 0; i < 40; i++) {
                const it = g();
                it.next();
                gens.push(it);
            }
            function rec(n) {
                try {
                    rec(n + 1);
                } catch (e) {}
            }
            rec(0);
            for (const it of gens) {
                it["throw"](new Error("x")).catch(e => {});
            }
        })();
        passed1755 ? "ok" : "fail";
    )JS";
    EXPECT_EQ(evalScript(g_context.get(), StringRef::createFromASCII(source),
                         StringRef::createFromASCII("async-generator-multi-stack.js"), false),
              "ok");
}

TEST(Object, PrototypeIterationPreservesExoticDispatch)
{
    const char source[] = R"JS(
        (() => {
            let receiver, sets = 0, has = 0;
            const proxy = new Proxy({}, {
                has(target, name) { ++has; return name === 'virtual'; },
                set(target, name, value, actualReceiver) { ++sets; receiver = actualReceiver; return name === 'virtual' && value === 42; }
            });
            let object = Object.create(proxy);
            for (let i = 0; i < 100; ++i) object = Object.create(object);
            if (!('virtual' in object) || 'missing' in object || has !== 2) throw new Error('has trap bypassed');
            if (!Reflect.set(object, 'virtual', 42) || receiver !== object || sets !== 1) throw new Error('set trap bypassed');
            if (Reflect.set(object, 'missing', 0)) throw new Error('set trap result ignored');

            const typed = new Uint8Array(1);
            const parent = Object.create(Uint8Array.prototype);
            parent[9] = 99;
            Object.setPrototypeOf(typed, parent);
            object = Object.create(typed);
            for (let i = 0; i < 100; ++i) object = Object.create(object);
            if ('9' in object) throw new Error('integer-indexed has bypassed');
            if (!Reflect.set(object, '9', 42) || Object.hasOwn(object, '9')) throw new Error('integer-indexed set bypassed');
            if (!Reflect.set(object, '0', 7) || object[0] !== 7 || typed[0] !== 0) throw new Error('typed-array receiver changed');
            return true;
        })();
    )JS";
    EXPECT_EQ(evalScript(g_context.get(), StringRef::createFromASCII(source),
                         StringRef::createFromASCII("prototype-exotic-dispatch.js"), false),
              "true");
}

#if defined(ENABLE_WASM)
TEST(WebAssembly, NormalizesFloatingPointGlobals)
{
    // The module exports one f32 and one f64 global initialized to negative quiet NaN.
    const char source[] = R"JS(
    new WebAssembly.Instance(new WebAssembly.Module(new Uint8Array([
        0, 97, 115, 109, 1, 0, 0, 0,
        6, 21, 2,
        0x7d, 0, 0x43, 0, 0, 0xc0, 0xff, 0x0b,
        0x7c, 0, 0x44, 0, 0, 0, 0, 0, 0, 0xf8, 0xff, 0x0b,
        7, 9, 2, 1, 102, 3, 0, 1, 100, 3, 1
    ]))).exports
)JS";
    for (const char* member : { ".f.value", ".d.value" }) {
        SCOPED_TRACE(member);
        std::string expression = std::string(source) + member;
        expectCanonicalNaN(eval(g_context.get(), StringRef::createFromASCII(expression.data(), expression.size())));
    }
}

TEST(WebAssembly, RejectNonFunctionReferences)
{
    const char source[] = R"JS(
(function () {
    function section(id, bytes) { return [id, bytes.length].concat(bytes); }
    function module(parts) {
        return new WebAssembly.Instance(new WebAssembly.Module(Uint8Array.from(
            [0,97,115,109,1,0,0,0].concat(...parts)))).exports;
    }
    function throws(f) {
        try { f(); } catch (error) { if (error instanceof TypeError) return; throw error; }
        throw new Error("Missing TypeError for non-function reference");
    }
    // Store a nofunc argument in funcref containers and return it as funcref.
    // Reject invalid nofunc arguments before the function can store them.
    var body = [0,65,0,32,0,38,0,32,0,36,0,35,0,11];
    var exports = module([
        section(1, [1,96,1,99,115,1,99,112]), section(3, [1,0]),
        section(4, [1,112,0,1]), section(6, [1,112,1,208,112,11]),
        section(7, [3,1,102,0,0,1,116,1,0,1,103,3,0]),
        section(10, [1,body.length].concat(body))
    ]);
    var invalid = [undefined, {}, [], 1, "s", true, Symbol("s"), 1n, function () {}, exports.f,
        new WebAssembly.Memory({initial: 1}),
        new WebAssembly.Table({element: "anyfunc", initial: 1}),
        new WebAssembly.Global({value: "i32"}, 1),
        new WebAssembly.Tag({parameters: []})];
    for (var value of invalid) {
        throws(() => exports.f(value));
        if (exports.t.get(0) !== null || exports.g.value !== null)
            throw new Error("Invalid nofunc argument reached wasm");
    }
    throws(() => exports.f());
    if (exports.f(null) !== null || exports.t.get(0) !== null || exports.g.value !== null)
        throw new Error("Rejected null function reference");

    // Mixed function/null results must retain owning wrappers correctly.
    var multi = module([
        section(1, [2,96,0,1,127,96,1,99,115,2,112,112]), section(3, [2,0,1]),
        section(4, [1,112,0,1]), section(7, [1,1,102,0,1]),
        section(9, [1,0,65,0,11,1,0]),
        section(10, [2,4,0,65,42,11,6,0,210,0,32,0,11])
    ]).f;
    for (var i = 0; i < 100; ++i) {
        throws(() => multi({}));
        var results = multi(null);
        if (results[0]() !== 42 || results[1] !== null)
            throw new Error("Lost mixed function/null results");
    }

    // Previously unexported, real wasm functions must still be wrapped.
    var table = module([
        section(1, [1,96,0,1,127]), section(3, [1,0]),
        section(4, [1,112,0,1]), section(7, [1,1,116,1,0]),
        section(9, [1,0,65,0,11,1,0]), section(10, [1,4,0,65,42,11])
    ]).t;
    var f = table.get(0);
    if (f() !== 42 || table.get(0) !== f) throw new Error("Lost real function reference");
    if (new WebAssembly.Global({value: "anyfunc"}, f).value !== f)
        throw new Error("Lost cached function reference");
    for (var value of invalid) {
        if (new WebAssembly.Global({value: "externref"}, value).value !== value)
            throw new Error("Rejected valid externref");
    }
    return true;
})()
)JS";
    EXPECT_EQ(evalScript(g_context.get(), StringRef::createFromASCII(source),
                         StringRef::createFromASCII("wasm-reference-type-guards.js"), false),
              "true");
}

TEST(WebAssembly, I31TableValues)
{
    const char source[] = R"JS(
(function () {
    function signedLEB(value) {
        var bytes = [];
        while (true) {
            var byte = value & 127;
            value >>= 7;
            var done = (value === 0 && !(byte & 64)) || (value === -1 && (byte & 64));
            bytes.push(byte | (done ? 0 : 128));
            if (done) return bytes;
        }
    }
    function instance(table64, value) {
        // (table 10 (ref null i31)), grown by a function using ref.i31.
        var body = [0,65].concat(signedLEB(value), [251,28,32,0,252,15,0,26,11]);
        var bytes = [0,97,115,109,1,0,0,0,
            1,5,1,96,1,table64 ? 126 : 127,0,3,2,1,0,
            4,5,1,99,108,table64 ? 4 : 0,10,
            7,12,2,2,119,50,0,0,3,119,116,48,1,0,
            10,body.length + 2,1,body.length].concat(body);
        return new WebAssembly.Instance(new WebAssembly.Module(new Uint8Array(bytes))).exports;
    }
    for (var table64 of [false, true]) {
        for (var value of [0,256,-1,1073741823,-1073741824]) {
            var exports = instance(table64, value);
            if (exports.wt0.get(0) !== null) throw new Error("Lost null i31");
            exports.w2(table64 ? 1n : 1);
            for (var repeat = 0; repeat < 3; ++repeat) {
                if (exports.wt0.get(10) !== value) throw new Error("Lost signed i31 value");
            }
            exports.wt0.set(10, null);
            if (exports.wt0.get(10) !== null) throw new Error("Failed to clear i31 table");
            var outOfBounds = false;
            try { exports.wt0.get(11); } catch (error) { outOfBounds = error instanceof RangeError; }
            if (!outOfBounds) throw new Error("Missing table bounds check");
        }
    }
    return true;
})()
)JS";
    EXPECT_EQ(evalScript(g_context.get(), StringRef::createFromASCII(source),
                         StringRef::createFromASCII("wasm-i31-table-values.js"), false),
              "true");
}

TEST(WebAssembly, GlobalCacheAfterArrayResize)
{
    const char source[] = R"JS(
(function () {
    var module = new WebAssembly.Module(Uint8Array.of(
        0, 97, 115, 109, 1, 0, 0, 0, 6, 6, 1, 127, 1, 65, 0, 11, 7, 5, 1, 1, 97, 3, 0));
    var array = [];
    var globals = [];
    for (var i = 0; i < 25; ++i) {
        var global = new WebAssembly.Instance(module).exports.a;
        global.value = i;
        globals.push(global);
        array.splice(0, i);
        array.length = 86;
    }
    for (var i = 0; i < globals.length; ++i) {
        if (globals[i].value !== i) throw new Error("Lost global value or identity");
    }
    return true;
})()
)JS";
    EXPECT_EQ(evalScript(g_context.get(), StringRef::createFromASCII(source),
                         StringRef::createFromASCII("wasm-global-cache-array-resize.js"), false),
              "true");
}

TEST(WebAssembly, TagImportsAndExports)
{
    const char source[] = R"JS(
(function () {
    function check(value) { if (!value) throw new Error("Tag check failed"); }
    function throws(type, f) {
        try { f(); } catch (error) { check(error instanceof type); return; }
        throw new Error("Missing " + type.name);
    }
    var header = [0,97,115,109,1,0,0,0,1,4,1,96,0,0];
    var exported = new WebAssembly.Module(new Uint8Array(header.concat([
        13,3,1,0,0,7,9,2,1,116,4,0,1,117,4,0
    ])));
    check(WebAssembly.Module.exports(exported).every(e => e.kind === "tag"));
    var exports = new WebAssembly.Instance(exported).exports;
    check(exports.t instanceof WebAssembly.Tag);
    check(exports.t === exports.u);
    check(Object.prototype.toString.call(exports.t) === "[object WebAssembly.Tag]");
    var imported = new WebAssembly.Module(new Uint8Array(header.concat([
        2,8,1,1,109,1,116,4,0,0,7,5,1,1,116,4,0
    ])));
    check(JSON.stringify(WebAssembly.Module.imports(imported)) === '[{"module":"m","name":"t","kind":"tag"}]');
    for (var tag of [exports.t, new WebAssembly.Tag({parameters: []})]) {
        for (var i = 0; i < 3; i++) {
            check(new WebAssembly.Instance(imported, {m: {t: tag}}).exports.t === tag);
        }
    }
    throws(TypeError, () => new WebAssembly.Instance(imported));
    throws(TypeError, () => new WebAssembly.Instance(imported, {}));
    throws(WebAssembly.LinkError, () => new WebAssembly.Instance(imported, {m: {t: {}}}));
    throws(WebAssembly.LinkError, () => new WebAssembly.Instance(imported,
        {m: {t: new WebAssembly.Tag({parameters: ["i32"]})}}));
    throws(TypeError, () => WebAssembly.Tag({parameters: []}));
    for (var desc of [undefined, null, {}, {parameters: "i32"}, {parameters: ["bad"]}]) {
        throws(TypeError, () => new WebAssembly.Tag(desc));
    }
    class Derived extends WebAssembly.Tag {}
    check(new Derived({parameters: []}) instanceof Derived);
    check(new WebAssembly.Tag({parameters: new Set(["i32", "externref"])}) instanceof WebAssembly.Tag);
    check(new WebAssembly.Tag({parameters: [{toString() { return "i32"; }}]}) instanceof WebAssembly.Tag);
    globalThis.wasmTagRegression = {tag: exports.t, module: imported};
    return true;
})()
)JS";
    EXPECT_EQ(evalScript(g_context.get(), StringRef::createFromASCII(source),
                         StringRef::createFromASCII("wasm-tags.js"), false),
              "true");
    g_context->vmInstance()->enterIdleMode();
    EXPECT_EQ(evalScript(g_context.get(), StringRef::createFromASCII("(() => { const s = wasmTagRegression; delete globalThis.wasmTagRegression; return new WebAssembly.Instance(s.module, {m: {t: s.tag}}).exports.t === s.tag; })()"),
                         StringRef::createFromASCII("wasm-tags-after-gc.js"), false),
              "true");
}

TEST(WebAssembly, V128AndExnRefJavaScriptBoundary)
{
    const char source[] = R"JS(
(function () {
    function section(id, bytes) { return [id, bytes.length].concat(bytes); }
    function signature(params, results) { return [96, params.length].concat(params, [results.length], results); }
    function module(parts, imports) {
        return new WebAssembly.Instance(new WebAssembly.Module(new Uint8Array(
            [0,97,115,109,1,0,0,0].concat(...parts))), imports).exports;
    }
    function throws(f) {
        try { f(); } catch (error) { if (error instanceof TypeError) return; throw error; }
        throw new Error("Missing TypeError");
    }
    for (var type of [123, 105]) {
        var constant = type === 123 ? [253,12].concat(Array(16).fill(0)) : [208,105];
        for (var returnsVector of [false, true]) {
            var sig = returnsVector ? signature([], [type]) : signature([127,type], []);
            var body = [0].concat(returnsVector ? constant : [], [11]);
            var f = module([
                section(1, [1].concat(sig)), section(3, [1,0]),
                section(7, [1,1,102,0,0]), section(10, [1,body.length].concat(body))
            ]).f;
            var converted = false;
            throws(() => f({valueOf() { converted = true; return 0; }}, 0));
            if (converted) throw new Error("Converted an argument before rejecting v128 or exnref");
            // The same restriction applies before invoking a JS import callback.
            var hostSig = returnsVector ? signature([], [type]) : signature([type], []);
            var wrapper = [0].concat(returnsVector ? [] : constant, [16,0], returnsVector ? [26] : [], [11]);
            var called = false;
            var wrapperFunction = module([
                section(1, [2].concat(hostSig, signature([], []))),
                section(2, [1,1,109,1,102,0,0]), section(3, [1,1]),
                section(7, [1,1,102,0,1]), section(10, [1,wrapper.length].concat(wrapper))
            ], {m: {f() { called = true; }}}).f;
            throws(() => wrapperFunction());
            if (called) throw new Error("Called a JS callback with a v128 or exnref signature");
        }
    }
    return true;
})()
)JS";
    EXPECT_EQ(evalScript(g_context.get(), StringRef::createFromASCII(source),
                         StringRef::createFromASCII("wasm-v128-exnref-boundary.js"), false),
              "true");
}

TEST(WebAssembly, ExnRefContainers)
{
    const char source[] = R"JS(
(function () {
    function section(id, bytes) { return [id, bytes.length].concat(bytes); }
    function module(parts, imports) {
        return new WebAssembly.Instance(new WebAssembly.Module(new Uint8Array(
            [0,97,115,109,1,0,0,0].concat(...parts))), imports).exports;
    }
    function check(value) { if (!value) throw new Error("exnref container mismatch"); }
    function throws(f) {
        try { f(); } catch (error) { if (error instanceof TypeError) return; throw error; }
        throw new Error("Missing TypeError");
    }
    var types = section(1, [1,96,1,105,0]);
    var exports = module([
        types, section(4, [1,105,1,1,2]), section(13, [1,0,0]),
        section(6, [2,105,0,208,105,11,105,1,208,105,11]),
        section(7, [4,1,116,1,0,1,103,3,0,1,104,3,1,1,120,4,0])
    ]);
    check(exports.x instanceof WebAssembly.Tag);
    var imported = module([
        types, section(2, [1,1,109,1,120,4,0,0]), section(7, [1,1,120,4,0])
    ], {m: {x: exports.x}});
    check(imported.x === exports.x);
    check(exports.t.length === 1);
    for (var operation of [() => exports.t.get(0), () => exports.t.get(9),
                          () => exports.t.set(0), () => exports.t.set(0, null),
                          () => exports.t.grow(0), () => exports.t.grow(1, null)]) {
        throws(operation);
    }
    check(exports.t.length === 1);
    for (var global of [exports.g, exports.h]) {
        throws(() => global.value);
        throws(() => global.valueOf());
        throws(() => { global.value = null; });
    }
    return true;
})()
)JS";
    EXPECT_EQ(evalScript(g_context.get(), StringRef::createFromASCII(source),
                         StringRef::createFromASCII("wasm-exnref-containers.js"), false),
              "true");
}

TEST(WebAssembly, LargeMemoryBuffers)
{
    const char source[] = R"JS(
(function () {
    function section(id, bytes) { return [id, bytes.length].concat(bytes); }
    function check(value) { if (!value) throw new Error("large memory buffer mismatch"); }
    function throwsRange(f) {
        try { f(); } catch (error) { if (error instanceof RangeError) return; throw error; }
        throw new Error("Missing RangeError");
    }
    const page = 65536;
    for (var shared of typeof SharedArrayBuffer === "function" ? [false, true] : [false]) {
        var memory = new WebAssembly.Memory({initial: 0, maximum: 3206, shared});
        var expected = 0, calls = 0, throwHost = false, sentinel = {};
        var bytes = [0,97,115,109,1,0,0,0].concat(
            section(1, [2,96,0,0,96,0,1,127]),
            section(2, [2,1,109,1,102,0,0,1,109,3,109,101,109,2,shared ? 3 : 1,0,134,25]),
            section(3, [2,1,0]), section(7, [2,1,103,0,1,1,99,0,2]),
            section(10, [2,8,0,65,1,64,0,16,0,11,4,0,16,0,11]));
        var exports = new WebAssembly.Instance(new WebAssembly.Module(new Uint8Array(bytes)),
            {m: {mem: memory, f() {
                check(memory.buffer.byteLength === expected);
                ++calls;
                if (throwHost) throw sentinel;
            }}}).exports;
        var empty = memory.buffer;
        check(memory.grow(3204) === 0);
        check(empty.byteLength === 0);
        expected = 3205 * page;
        check(exports.g() === 3204);
        check(calls === 1 && memory.buffer.byteLength === expected);
        var old = memory.buffer;
        check(memory.grow(1) === 3205);
        expected = 3206 * page;
        check(old.byteLength === (shared ? 3205 * page : 0));
        var tail = new Uint8Array(memory.buffer, expected - 1, 1);
        tail[0] = 73;
        exports.c();
        check(calls === 2 && tail[0] === 73);
        var buffer = memory.buffer;
        throwsRange(() => memory.grow(1));
        check(memory.buffer === buffer && buffer.byteLength === expected && tail[0] === 73);
        check(exports.g() === -1);
        check(calls === 3 && memory.buffer === buffer);
        throwHost = true;
        try { exports.c(); throw new Error("Missing host exception"); }
        catch (error) { check(error === sentinel); }
        check(calls === 4 && memory.buffer === buffer);
    }
    throwsRange(() => new ArrayBuffer(210000000));
    if (typeof SharedArrayBuffer === "function") throwsRange(() => new SharedArrayBuffer(210000000));
    return true;
})()
)JS";
    EXPECT_EQ(evalScript(g_context.get(), StringRef::createFromASCII(source),
                         StringRef::createFromASCII("wasm-large-memory-buffers.js"), false),
              "true");
}

TEST(WebAssembly, HostCallbackExceptionCleanup)
{
    const char source[] = R"JS(
(function () {
    var reference = {};
    var sentinel = {};
    var mode = 0;
    var f = new WebAssembly.Instance(new WebAssembly.Module(new Uint8Array([
        0,97,115,109,1,0,0,0,
        1,6,1,96,0,2,111,127,
        2,7,1,1,109,1,102,0,0,
        3,2,1,0,
        7,5,1,1,102,0,1,
        10,6,1,4,0,16,0,11
    ])), {m: {f() {
        if (mode === 0) throw sentinel;
        return [reference, mode === 1 ? Symbol() : 7];
    }}}).exports.f;
    for (var i = 0; i < 100; ++i) {
        mode = 0;
        try { f(); throw new Error('missing host exception'); }
        catch (error) { if (error !== sentinel) throw error; }
        mode = 1;
        try { f(); throw new Error('missing conversion exception'); }
        catch (error) { if (!(error instanceof TypeError)) throw error; }
        mode = 2;
        var result = f();
        if (result[0] !== reference || result[1] !== 7) throw new Error('reference ownership changed');
    }
    return true;
})()
)JS";
    EXPECT_EQ(evalScript(g_context.get(), StringRef::createFromASCII(source),
                         StringRef::createFromASCII("wasm-host-callback-cleanup.js"), false),
              "true");
}

TEST(WebAssembly, ReferenceValues)
{
    const char source[] = R"JS(
(function () {
    function check(actual, expected) {
        if (!Object.is(actual, expected)) throw new Error("Reference round trip failed");
    }
    function module(type, host, pair) {
        var bytes = [0,97,115,109,1,0,0,0];
        bytes = bytes.concat(pair ? [1,7,1,96,1,type,2,type,type] : [1,6,1,96,1,type,1,type]);
        if (host) {
            bytes = bytes.concat([2,7,1,1,109,1,102,0,0]); // import m.f
        } else {
            bytes = bytes.concat([3,2,1,0]);
        }
        bytes = bytes.concat([7,5,1,1,102,0,0]); // export f
        if (!host) bytes = bytes.concat([10,6,1,4,0,32,0,11]); // local.get 0
        return new WebAssembly.Instance(new WebAssembly.Module(new Uint8Array(bytes)),
            host ? { m: { f: host } } : {}).exports.f;
    }
    function nullResult(type) {
        return new WebAssembly.Instance(new WebAssembly.Module(new Uint8Array([
            0,97,115,109,1,0,0,0,1,5,1,96,0,1,type,3,2,1,0,
            7,5,1,1,102,0,0,10,6,1,4,0,208,type,11
        ]))).exports.f();
    }
    var identity = module(111);
    var callback = module(111, function (value) { return value; });
    var pair = module(111, function (value) { return [value, value]; }, true);
    var object = {};
    var values = [undefined, null, object, function () {}, Symbol("ref"),
        "text", 42, -0, NaN, true, 123n, identity,
        new WebAssembly.Memory({initial: 0}),
        new WebAssembly.Table({element: "externref", initial: 0})];
    var global = new WebAssembly.Global({value: "externref", mutable: true});
    var table = new WebAssembly.Table({element: "externref", initial: 1});
    check(global.value, undefined);
    check(nullResult(111), null);
    check(nullResult(112), null);
    for (var value of values) {
        for (var repeat = 0; repeat < 3; repeat++) {
            check(identity(value), value);
            check(callback(value), value);
            var results = pair(value);
            check(results[0], value);
            check(results[1], value);
            check(new WebAssembly.Global({value: "externref"}, value).value, value);
            global.value = value;
            check(global.value, value);
            table.set(0, value);
            check(table.get(0), value);
        }
        var filled = new WebAssembly.Table({element: "externref", initial: 1}, value);
        check(filled.get(0), value);
        filled.grow(1, value);
        check(filled.get(1), value);
    }
    var functionIdentity = module(112);
    var functionCallback = module(112, function (value) { return value; });
    for (var value of [null, identity]) {
        for (var repeat = 0; repeat < 3; repeat++) {
            check(functionIdentity(value), value);
            check(functionCallback(value), value);
        }
    }
    check(new WebAssembly.Global({value: "anyfunc"}).value, null);
    var rejected = false;
    try { functionIdentity({}); } catch (error) { rejected = error instanceof TypeError; }
    check(rejected, true);
    global.value = object;
    table.set(0, object);
    // Retain references across a full collection between script evaluations.
    globalThis.wasmReferenceRegressionState = {object, global, table, identity, callback};
    return true;
})()
)JS";
    EXPECT_EQ(evalScript(g_context.get(), StringRef::createFromASCII(source),
                         StringRef::createFromASCII("wasm-reference-values.js"), false),
              "true");
    g_context->vmInstance()->enterIdleMode();
    const char afterGC[] = R"JS(
(function () {
    var state = globalThis.wasmReferenceRegressionState;
    var result = state.global.value === state.object
        && state.table.get(0) === state.object
        && state.identity(state.object) === state.object
        && state.callback(state.object) === state.object;
    delete globalThis.wasmReferenceRegressionState;
    return result;
})()
)JS";
    EXPECT_EQ(evalScript(g_context.get(), StringRef::createFromASCII(afterGC),
                         StringRef::createFromASCII("wasm-reference-values-after-gc.js"), false),
              "true");
}
#endif

// records the native stack address seen at the bottom of the calibration/real
// recursion below, so DisabledStackOverflow.Basic can measure real stack cost
// per recursion level instead of relying on a guessed depth constant
static void* g_disabledStackOverflowProbeAddress;

TEST(DisabledStackOverflow, Basic)
{
    Evaluator::execute(g_context.get(), [](ExecutionStateRef* state) -> ValueRef* {
        {
            FunctionObjectRef::NativeFunctionInfo probeInfo(AtomicStringRef::create(state->context(), "stack_probe"), [](ExecutionStateRef* state, ValueRef* thisValue, size_t argc, ValueRef** argv, bool isConstructCall) -> ValueRef* {
                int marker;
                g_disabledStackOverflowProbeAddress = &marker;
                return ValueRef::createUndefined(); }, 0, true, false);
            FunctionObjectRef* probeRef = FunctionObjectRef::create(state, probeInfo);
            state->context()->globalObject()->defineDataProperty(state, StringRef::createFromASCII("stack_probe"), probeRef, true, true, true);
        }

        // generate a recursive function that triggers a stack overflow exception
        ValueRef* argv[1] = { StringRef::createFromASCII("n") };
        StringRef* funcBody = StringRef::createFromASCII("if (n == 0) { stack_probe(); return; } else { return stack_func(n - 1); }");
        FunctionObjectRef* funcRef = FunctionObjectRef::create(state, AtomicStringRef::create(state->context(), "stack_func"), 1, argv, funcBody);
        state->context()->globalObject()->defineDataProperty(state, StringRef::createFromASCII("stack_func"), funcRef, true, true, true);
        return ValueRef::createUndefined();
    });

    auto result = Evaluator::execute(g_context.get(), [](ExecutionStateRef* state) -> ValueRef* {
        state->checkStackOverflow();
        // Block stack overflow, but should be carefully used
        // StackOverflowDisabler just unlocks the stack limit (3MB) predefined in Escargot
        // It cannot prevent system stack overflow, so the depth used below must stay
        // safely inside the real native stack. That cost-per-level isn't a fixed
        // number -- it depends on build type (Debug vs Release), optimization, and
        // arch -- so measure it live with a small calibration run instead of guessing.
        StackOverflowDisabler disabler(state);

#if defined(__linux__)
        int topMarker;
        const uintptr_t spAtTop = reinterpret_cast<uintptr_t>(&topMarker);

        const size_t calibrationDepth = 100;
        ValueRef* calibrationArgv[1] = { ValueRef::create((size_t)calibrationDepth) };
        state->context()->globalObject()->getOwnProperty(state, StringRef::createFromASCII("stack_func"))->call(state, ValueRef::createUndefined(), 1, calibrationArgv);
        const uintptr_t bytesPerLevel = (spAtTop - reinterpret_cast<uintptr_t>(g_disabledStackOverflowProbeAddress)) / calibrationDepth;
        EXPECT_GT(bytesPerLevel, (uintptr_t)0);

        // use only half of this process' real stack budget for the recursion below,
        // which leaves a large safety margin below the point of an actual OS-level
        // stack overflow while still going far deeper than Escargot's own soft limit
        struct rlimit rl;
        getrlimit(RLIMIT_STACK, &rl);
        // RLIMIT_STACK may report "unlimited" (e.g. some CI containers); the actual
        // backing stack region is never really unbounded, so clamp to a sane cap
        rlim_t stackBudget = std::min<rlim_t>(rl.rlim_cur, 64 * 1024 * 1024);
        const size_t safeDepth = (stackBudget / 2) / bytesPerLevel;
#else
        // RLIMIT_STACK-based calibration above is Linux-only (the only platform
        // cctest actually runs on in CI); elsewhere fall back to a small depth that
        // comfortably clears Escargot's soft limit but stays cheap on any real stack
        const size_t safeDepth = 300;
#endif

        ValueRef* argv[1] = { ValueRef::create((size_t)safeDepth) };
        state->context()->globalObject()->getOwnProperty(state, StringRef::createFromASCII("stack_func"))->call(state, ValueRef::createUndefined(), 1, argv);
        return ValueRef::createUndefined();
    });

    // stack overflow is blocked by StackOverflowDisabler, so there is no exception
    EXPECT_TRUE(result.isSuccessful());

    Evaluator::execute(g_context.get(), [](ExecutionStateRef* state) -> ValueRef* {
        state->checkStackOverflow();
        // delete 'stack_func' and 'stack_probe' properties from GlobalObject
        EXPECT_TRUE(state->context()->globalObject()->deleteOwnProperty(state, StringRef::createFromASCII("stack_func")));
        EXPECT_TRUE(state->context()->globalObject()->deleteOwnProperty(state, StringRef::createFromASCII("stack_probe")));
        return ValueRef::createUndefined();
    });
}

// The tests below drive DebuggerOperationsRef, whose implementation only exists when the
// library is built with ESCARGOT_DEBUGGER. Without it the calls resolve to the link-time
// stubs in debugger_stubs.cpp, which do nothing, so the tests cannot pass and would not
// mean anything anyway. CI covers both sides: the x86 cctest build enables the debugger,
// while the x64 build is made the way the engine ships -- without it -- which is the only
// configuration in which the GC tests below (GCLeak.*, LeakCheck.*) are meaningful, since
// enabling the debugger turns ByteCodeBlock into an ordinary traced object and disables
// bytecode pruning entirely.
#if defined(ESCARGOT_DEBUGGER)

class DebuggerTest : public DebuggerOperationsRef::DebuggerClient {
public:
    DebuggerTest()
        : inEval(false)
        , stopAtBreakpointCount(0)
    {
        memset(codeRefs, 0, sizeof(codeRefs));
        memset(offsets, 0, sizeof(offsets));
    }

    virtual void parseCompleted(StringRef* source, StringRef* srcName, std::vector<DebuggerOperationsRef::BreakpointLocationsInfo*>& breakpointLocationsVector) override;
    virtual void parseError(StringRef* source, StringRef* srcName, StringRef* error) override;
    virtual void codeReleased(DebuggerOperationsRef::WeakCodeRef* weakCodeRef) override;
    virtual DebuggerOperationsRef::ResumeBreakpointOperation stopAtBreakpoint(DebuggerOperationsRef::BreakpointOperations& operations) override;

    bool inEval;
    int stopAtBreakpointCount;
    DebuggerOperationsRef::WeakCodeRef* codeRefs[2];
    uint32_t offsets[5];
};

static int debuggerParseCompletedCount = 0;
static int debuggerParseErrorCount = 0;
static char debuggerFileNameString[] = "test.js";
static char debuggerSourceString1[] = "var a = 1\n"
                                      "function func(arg) {\n"
                                      "   let x = 4, y = 'str'\n"
                                      "   a = 2\n"
                                      "   a = 3\n"
                                      "   const z = 6\n"
                                      "}\n"
                                      "func(null)\n"
                                      "a = 4\n";
static char debuggerSourceString2[] = "var a = ;";

void DebuggerTest::parseCompleted(StringRef* source, StringRef* srcName, std::vector<DebuggerOperationsRef::BreakpointLocationsInfo*>& breakpointLocationsVector)
{
    if (inEval) {
        return;
    }

    EXPECT_TRUE(source->equalsWithASCIIString(debuggerSourceString1, sizeof(debuggerSourceString1) - 1));
    EXPECT_TRUE(srcName->equalsWithASCIIString(debuggerFileNameString, sizeof(debuggerFileNameString) - 1));

    EXPECT_EQ(breakpointLocationsVector.size(), 2);
    EXPECT_TRUE(DebuggerOperationsRef::getFunctionName(breakpointLocationsVector[0]->weakCodeRef)->equalsWithASCIIString("", 0));
    EXPECT_EQ(breakpointLocationsVector[0]->breakpointLocations.size(), 3);
    EXPECT_EQ(breakpointLocationsVector[0]->breakpointLocations[0].line, 1);
    EXPECT_EQ(breakpointLocationsVector[0]->breakpointLocations[1].line, 8);
    EXPECT_EQ(breakpointLocationsVector[0]->breakpointLocations[2].line, 9);

    EXPECT_TRUE(DebuggerOperationsRef::getFunctionName(breakpointLocationsVector[1]->weakCodeRef)->equalsWithASCIIString("func", 4));
    EXPECT_EQ(breakpointLocationsVector[1]->breakpointLocations.size(), 5);
    EXPECT_EQ(breakpointLocationsVector[1]->breakpointLocations[0].line, 3);
    EXPECT_EQ(breakpointLocationsVector[1]->breakpointLocations[1].line, 4);
    EXPECT_EQ(breakpointLocationsVector[1]->breakpointLocations[2].line, 5);
    EXPECT_EQ(breakpointLocationsVector[1]->breakpointLocations[3].line, 6);
    EXPECT_EQ(breakpointLocationsVector[1]->breakpointLocations[4].line, 7);

    codeRefs[0] = breakpointLocationsVector[0]->weakCodeRef;
    codeRefs[1] = breakpointLocationsVector[1]->weakCodeRef;
    offsets[0] = breakpointLocationsVector[0]->breakpointLocations[0].offset;
    offsets[1] = breakpointLocationsVector[0]->breakpointLocations[1].offset;
    offsets[2] = breakpointLocationsVector[1]->breakpointLocations[0].offset;
    offsets[3] = breakpointLocationsVector[1]->breakpointLocations[2].offset;
    offsets[4] = breakpointLocationsVector[0]->breakpointLocations[2].offset;

    EXPECT_FALSE(DebuggerOperationsRef::updateBreakpoint(codeRefs[0], offsets[0], false));
    EXPECT_TRUE(DebuggerOperationsRef::updateBreakpoint(codeRefs[0], offsets[0], true));
    EXPECT_FALSE(DebuggerOperationsRef::updateBreakpoint(codeRefs[0], offsets[0], true));
    EXPECT_TRUE(DebuggerOperationsRef::updateBreakpoint(codeRefs[1], offsets[3], true));

    debuggerParseCompletedCount++;
}

void DebuggerTest::parseError(StringRef* source, StringRef* srcName, StringRef* error)
{
    EXPECT_TRUE(source->equalsWithASCIIString(debuggerSourceString2, sizeof(debuggerSourceString2) - 1));
    EXPECT_TRUE(srcName->equalsWithASCIIString(debuggerFileNameString, sizeof(debuggerFileNameString) - 1));

    static char errorString[] = "Line 1: Unexpected token ;";
    EXPECT_TRUE(error->equalsWithASCIIString(errorString, sizeof(errorString) - 1));

    debuggerParseErrorCount++;
}

void DebuggerTest::codeReleased(DebuggerOperationsRef::WeakCodeRef* weakCodeRef)
{
    EXPECT_TRUE(weakCodeRef != nullptr);
}

DebuggerOperationsRef::ResumeBreakpointOperation DebuggerTest::stopAtBreakpoint(DebuggerOperationsRef::BreakpointOperations& operations)
{
    stopAtBreakpointCount++;

    switch (stopAtBreakpointCount) {
    case 1: {
        EXPECT_EQ(operations.weakCodeRef(), codeRefs[0]);
        EXPECT_EQ(operations.offset(), offsets[0]);
        EXPECT_TRUE(DebuggerOperationsRef::updateBreakpoint(codeRefs[0], offsets[0], false));
        return DebuggerOperationsRef::Next;
    }
    case 2: {
        EXPECT_EQ(operations.weakCodeRef(), codeRefs[0]);
        EXPECT_EQ(operations.offset(), offsets[1]);

        DebuggerOperationsRef::DebuggerStackTraceDataVector stackTrace;
        operations.getStackTrace(stackTrace);

        EXPECT_EQ(stackTrace.size(), 1);
        EXPECT_EQ(stackTrace[0].weakCodeRef, codeRefs[0]);
        EXPECT_EQ(stackTrace[0].line, 8);
        EXPECT_EQ(stackTrace[0].column, 1);
        EXPECT_EQ(stackTrace[0].depth, 0);

        DebuggerOperationsRef::LexicalScopeChainVector scopeChain;
        operations.getLexicalScopeChain(0, scopeChain);

        EXPECT_EQ(scopeChain.size(), 1);
        EXPECT_EQ(scopeChain[0], DebuggerOperationsRef::GLOBAL_ENVIRONMENT);

        inEval = true;
        StringRef* sourceCode = StringRef::createFromUTF8("a", 1);
        bool is_error;
        size_t objectRef;
        StringRef* result = operations.eval(sourceCode, is_error, objectRef);
        EXPECT_FALSE(is_error);
        EXPECT_EQ(objectRef, SIZE_MAX);
        EXPECT_TRUE(result->equalsWithASCIIString("1", 1));

        sourceCode = StringRef::createFromUTF8("aa", 2);
        result = operations.eval(sourceCode, is_error, objectRef);
        EXPECT_TRUE(is_error);
        EXPECT_EQ(objectRef, SIZE_MAX);
        static char errorMessage[] = "ReferenceError: aa is not defined";
        EXPECT_TRUE(result->equalsWithASCIIString(errorMessage, sizeof(errorMessage) - 1));
        inEval = false;

        return DebuggerOperationsRef::Step;
    }
    case 3: {
        EXPECT_EQ(operations.weakCodeRef(), codeRefs[1]);
        EXPECT_EQ(operations.offset(), offsets[2]);

        DebuggerOperationsRef::DebuggerStackTraceDataVector stackTrace;
        operations.getStackTrace(stackTrace);

        EXPECT_EQ(stackTrace.size(), 2);

        EXPECT_EQ(stackTrace[0].weakCodeRef, codeRefs[1]);
        EXPECT_EQ(stackTrace[0].line, 3);
        EXPECT_EQ(stackTrace[0].column, 8);
        EXPECT_EQ(stackTrace[0].depth, 0);

        EXPECT_EQ(stackTrace[1].weakCodeRef, codeRefs[0]);
        EXPECT_EQ(stackTrace[1].line, 8);
        EXPECT_EQ(stackTrace[1].column, 1);
        EXPECT_EQ(stackTrace[1].depth, 1);

        return DebuggerOperationsRef::Continue;
    }
    case 4: {
        EXPECT_EQ(operations.weakCodeRef(), codeRefs[1]);
        EXPECT_EQ(operations.offset(), offsets[3]);

        inEval = true;
        StringRef* sourceCode = StringRef::createFromUTF8("a", 1);
        bool is_error;
        size_t objectRef;
        StringRef* result = operations.eval(sourceCode, is_error, objectRef);
        EXPECT_TRUE(result->equalsWithASCIIString("2", 1));
        inEval = false;

        DebuggerOperationsRef::LexicalScopeChainVector scopeChain;
        operations.getLexicalScopeChain(0, scopeChain);

        EXPECT_EQ(scopeChain.size(), 3);
        EXPECT_EQ(scopeChain[0], DebuggerOperationsRef::DECLARATIVE_ENVIRONMENT);
        EXPECT_EQ(scopeChain[1], DebuggerOperationsRef::FUNCTION_ENVIRONMENT);
        EXPECT_EQ(scopeChain[2], DebuggerOperationsRef::GLOBAL_ENVIRONMENT);

        operations.getLexicalScopeChain(2, scopeChain);
        EXPECT_EQ(scopeChain[0], DebuggerOperationsRef::GLOBAL_ENVIRONMENT);

        DebuggerOperationsRef::PropertyKeyValueVector properties = operations.getLexicalScopeChainProperties(0, 0);
        EXPECT_EQ(properties.size(), 3);
        EXPECT_TRUE(properties[0].key->equalsWithASCIIString("x", 1));
        EXPECT_TRUE(properties[0].value.hasValue());
        EXPECT_TRUE(properties[0].value->isNumber());
        EXPECT_TRUE(properties[0].value->asNumber() == 4);
        EXPECT_TRUE(properties[1].key->equalsWithASCIIString("y", 1));
        EXPECT_TRUE(properties[1].value.hasValue());
        EXPECT_TRUE(properties[1].value->isString());
        EXPECT_TRUE(properties[1].value->asString()->equalsWithASCIIString("str", 3));
        EXPECT_TRUE(properties[2].key->equalsWithASCIIString("z", 1));
        EXPECT_FALSE(properties[2].value.hasValue());

        properties = operations.getLexicalScopeChainProperties(0, 1);
        EXPECT_EQ(properties.size(), 1);
        EXPECT_TRUE(properties[0].key->equalsWithASCIIString("arg", 3));
        EXPECT_TRUE(properties[0].value.hasValue());
        EXPECT_TRUE(properties[0].value->isNull());

        return DebuggerOperationsRef::Finish;
    }
    }

    EXPECT_EQ(stopAtBreakpointCount, 5);
    EXPECT_EQ(operations.weakCodeRef(), codeRefs[0]);
    EXPECT_EQ(operations.offset(), offsets[4]);
    return DebuggerOperationsRef::Continue;
}

TEST(Debugger, Basic)
{
    PersistentRefHolder<VMInstanceRef> instance = VMInstanceRef::create();
    PersistentRefHolder<ContextRef> context = createEscargotContext(instance.get());
    DebuggerTest* debuggerTest = new DebuggerTest();
    StringRef* fileName = StringRef::createFromUTF8(debuggerFileNameString, sizeof(debuggerFileNameString) - 1);

    context->initDebuggerClient(debuggerTest);

    StringRef* source = StringRef::createFromUTF8(debuggerSourceString1, sizeof(debuggerSourceString1) - 1);
    evalScript(context, source, fileName, false);

    EXPECT_EQ(debuggerParseCompletedCount, 1);
    EXPECT_EQ(debuggerParseErrorCount, 0);

    source = StringRef::createFromUTF8(debuggerSourceString2, sizeof(debuggerSourceString2) - 1);
    evalScript(context, source, fileName, false);

    EXPECT_EQ(debuggerParseCompletedCount, 1);
    EXPECT_EQ(debuggerParseErrorCount, 1);
    EXPECT_EQ(debuggerTest->stopAtBreakpointCount, 5);

    context->disableDebugger();

    context.release();
    instance.release();
}

TEST(Debugger, RemoteOption)
{
    PersistentRefHolder<VMInstanceRef> instance = VMInstanceRef::create();
    PersistentRefHolder<ContextRef> context = createEscargotContext(instance.get());
    // 100ms
    EXPECT_FALSE(context->initDebugger("--accept-timeout=100"));
    EXPECT_FALSE(context->isDebuggerRunning());
    EXPECT_FALSE(context->isWaitBeforeExit());

    context.release();
    instance.release();
}

static char debuggerSourceString3[] = "var a = { get x() { return {} } },\n"
                                      "    b = a\n"
                                      "a = b";

class DebuggerObjectTest : public DebuggerOperationsRef::DebuggerClient {
public:
    DebuggerObjectTest()
        : inEval(false)
        , stopAtBreakpointCount(0)
    {
    }

    virtual void parseCompleted(StringRef* source, StringRef* srcName, std::vector<DebuggerOperationsRef::BreakpointLocationsInfo*>& breakpointLocationsVector) override;
    virtual void parseError(StringRef* source, StringRef* srcName, StringRef* error) override;
    virtual void codeReleased(DebuggerOperationsRef::WeakCodeRef* weakCodeRef) override;
    virtual DebuggerOperationsRef::ResumeBreakpointOperation stopAtBreakpoint(DebuggerOperationsRef::BreakpointOperations& operations) override;

    bool inEval;
    int stopAtBreakpointCount;
};

void DebuggerObjectTest::parseCompleted(StringRef* source, StringRef* srcName, std::vector<DebuggerOperationsRef::BreakpointLocationsInfo*>& breakpointLocationsVector)
{
    if (inEval) {
        return;
    }

    EXPECT_TRUE(source->equalsWithASCIIString(debuggerSourceString3, sizeof(debuggerSourceString3) - 1));
    EXPECT_TRUE(srcName->equalsWithASCIIString(debuggerFileNameString, sizeof(debuggerFileNameString) - 1));
    EXPECT_EQ(breakpointLocationsVector.size(), 3);
}

void DebuggerObjectTest::parseError(StringRef* source, StringRef* srcName, StringRef* error)
{
    (void)source;
    (void)srcName;
    (void)error;

    EXPECT_TRUE(false);
}

void DebuggerObjectTest::codeReleased(DebuggerOperationsRef::WeakCodeRef* weakCodeRef)
{
    EXPECT_TRUE(weakCodeRef != nullptr);
}

DebuggerOperationsRef::ResumeBreakpointOperation DebuggerObjectTest::stopAtBreakpoint(DebuggerOperationsRef::BreakpointOperations& operations)
{
    stopAtBreakpointCount++;

    if (stopAtBreakpointCount <= 2) {
        return DebuggerOperationsRef::Next;
    }

    bool is_error;
    size_t objectRef1, objectRef2;
    StringRef* sourceCode = StringRef::createFromUTF8("a", 1);

    StringRef* result = operations.eval(sourceCode, is_error, objectRef1);
    EXPECT_FALSE(is_error);
    EXPECT_EQ(result, nullptr);

    sourceCode = StringRef::createFromUTF8("b", 1);

    result = operations.eval(sourceCode, is_error, objectRef2);
    EXPECT_FALSE(is_error);
    EXPECT_EQ(result, nullptr);

    EXPECT_EQ(objectRef1, objectRef2);

    sourceCode = StringRef::createFromUTF8("a.x", 1);

    result = operations.eval(sourceCode, is_error, objectRef2);
    EXPECT_FALSE(is_error);
    EXPECT_EQ(result, nullptr);
    EXPECT_TRUE(objectRef1 != objectRef2);

    return DebuggerOperationsRef::Continue;
}

TEST(Debugger, ObjectStore)
{
    PersistentRefHolder<VMInstanceRef> instance = VMInstanceRef::create();
    PersistentRefHolder<ContextRef> context = createEscargotContext(instance.get());
    DebuggerTest* debuggerTest = new DebuggerTest();
    StringRef* fileName = StringRef::createFromUTF8(debuggerFileNameString, sizeof(debuggerFileNameString) - 1);

    context->initDebuggerClient(debuggerTest);

    StringRef* source = StringRef::createFromUTF8(debuggerSourceString1, sizeof(debuggerSourceString1) - 1);
    evalScript(context, source, fileName, false);

    source = StringRef::createFromUTF8(debuggerSourceString2, sizeof(debuggerSourceString2) - 1);
    evalScript(context, source, fileName, false);

    context->disableDebugger();

    context.release();
    instance.release();
}

#endif /* ESCARGOT_DEBUGGER */

#if defined(__GNUC__)
__attribute__((noinline))
#endif
static void
clearWeakTestStack()
{
    // Reuse the stack occupied by Evaluator::execute before checking weak roots.
    volatile char cleared[128 * 1024];
    for (size_t i = 0; i < sizeof(cleared); ++i) {
        cleared[i] = 0;
    }
    GC_clear_stack(nullptr);
}

TEST(WeakPtr, PersistentHandlesToImmortalValues)
{
    PersistentRefHolder<StringRef> empty(StringRef::emptyString());
    PersistentRefHolder<ValueRef> integer(ValueRef::create(42));
    empty.setWeak();
    integer.setWeak();
    Memory::gc();
    EXPECT_TRUE(empty.isWeak());
    EXPECT_TRUE(integer.isWeak());
    EXPECT_EQ(StringRef::emptyString(), empty.get());
    EXPECT_EQ(ValueRef::create(42), integer.get());
    empty.clearWeak();
    integer.clearWeak();
    EXPECT_FALSE(empty.isWeak());
    EXPECT_FALSE(integer.isWeak());
}

TEST(WeakPtr, Basic)
{
    PersistentRefHolder<VMInstanceRef> instance = VMInstanceRef::create();
    PersistentRefHolder<ContextRef> context = createEscargotContext(instance.get());

    PersistentRefHolder<StringRef> weak = StringRef::createFromUTF8("asdf");
    PersistentRefHolder<ObjectRef> weak2;

    EXPECT_TRUE(weak2.get() == nullptr);

    EXPECT_FALSE(weak.isWeak());
    weak.setWeak();
    EXPECT_TRUE(weak.isWeak());
    weak.clearWeak();
    EXPECT_FALSE(weak.isWeak());
    weak.setWeak();
    EXPECT_TRUE(weak.isWeak());

    Evaluator::execute(context.get(), [](ExecutionStateRef* state, PersistentRefHolder<ObjectRef>* weak2) -> ValueRef* {
        *weak2 = ObjectRef::create(state);
        weak2->setWeak();
        return ValueRef::createUndefined(); }, &weak2);

    EXPECT_TRUE(weak.get() != nullptr);
    EXPECT_TRUE(weak2.get() != nullptr);

    clearWeakTestStack();

    for (size_t i = 0; i < 100; i++) {
        PersistentRefHolder<StringRef> dummy = StringRef::createFromUTF8("asdf");
    }
    Memory::gc();
    Memory::gc();
    Memory::gc();
    Memory::gc();
    Memory::gc();

    EXPECT_TRUE(weak.get() == nullptr);
    EXPECT_TRUE(weak2.get() == nullptr);

    context.release();
    instance.release();
}

TEST(WeakPtr, WeakSet)
{
    PersistentRefHolder<VMInstanceRef> instance = VMInstanceRef::create();
    PersistentRefHolder<ContextRef> context = createEscargotContext(instance.get());

    PersistentRefHolder<ValueRef> weakTarget;
    PersistentRefHolder<WeakSetObjectRef> weakSet;
    Evaluator::execute(context.get(), [](ExecutionStateRef* state, PersistentRefHolder<ValueRef>* target, PersistentRefHolder<WeakSetObjectRef>* set) -> ValueRef* {
        target->reset(SymbolRef::create(StringRef::createFromUTF8("asdf")));
        set->reset(WeakSetObjectRef::create(state));
        EXPECT_TRUE(set->get()->add(state, target->get()));
        target->setWeak();
        return ValueRef::createUndefined(); }, &weakTarget, &weakSet);

    // Clear stale references left in the evaluator's returned stack frames.
    clearWeakTestStack();

    for (size_t i = 0; i < 100; i++) {
        PersistentRefHolder<StringRef> dummy = StringRef::createFromUTF8("asdf");
    }
    Memory::gc();
    Memory::gc();
    Memory::gc();
    Memory::gc();
    Memory::gc();

    EXPECT_TRUE(weakTarget.get() == nullptr);

    context.release();
    instance.release();
}

TEST(WeakPtr, WeakMap)
{
    PersistentRefHolder<VMInstanceRef> instance = VMInstanceRef::create();
    PersistentRefHolder<ContextRef> context = createEscargotContext(instance.get());

    PersistentRefHolder<ValueRef> weakTarget;
    PersistentRefHolder<ValueRef> weakTargetValue;
    PersistentRefHolder<WeakMapObjectRef> weakMap;
    Evaluator::execute(context.get(), [](ExecutionStateRef* state, PersistentRefHolder<ValueRef>* target, PersistentRefHolder<ValueRef>* value, PersistentRefHolder<WeakMapObjectRef>* map) -> ValueRef* {
        target->reset(SymbolRef::create(StringRef::createFromUTF8("asdf")));
        value->reset(SymbolRef::create(StringRef::createFromUTF8("asdf")));
        map->reset(WeakMapObjectRef::create(state));
        map->get()->set(state, target->get(), value->get());
        target->setWeak();
        value->setWeak();
        return ValueRef::createUndefined(); }, &weakTarget, &weakTargetValue, &weakMap);

    // Clear stale references left in the evaluator's returned stack frames.
    clearWeakTestStack();

    for (size_t i = 0; i < 100; i++) {
        PersistentRefHolder<StringRef> dummy = StringRef::createFromUTF8("asdf");
    }
    Memory::gc();
    Memory::gc();
    Memory::gc();
    Memory::gc();
    Memory::gc();

    EXPECT_TRUE(weakTarget.get() == nullptr);
    EXPECT_TRUE(weakTargetValue.get() == nullptr);

    context.release();
    instance.release();
}


TEST(WeakPtr, WeakMapValueDoesNotRetainKey)
{
    PersistentRefHolder<VMInstanceRef> instance = VMInstanceRef::create();
    PersistentRefHolder<ContextRef> context = createEscargotContext(instance.get());
    PersistentRefHolder<WeakMapObjectRef> weakMap;
    PersistentRefHolder<ObjectRef> weakKey;

    Evaluator::execute(context.get(), [](ExecutionStateRef* state, PersistentRefHolder<WeakMapObjectRef>* weakMap, PersistentRefHolder<ObjectRef>* weakKey) -> ValueRef* {
        WeakMapObjectRef* map = WeakMapObjectRef::create(state);
        ObjectRef* key = ObjectRef::create(state);
        ObjectRef* value = ObjectRef::create(state);
        value->set(state, StringRef::createFromASCII("key"), key);
        map->set(state, key, value);
        weakMap->reset(map);
        weakKey->reset(key);
        weakKey->setWeak();
        return ValueRef::createUndefined(); }, &weakMap, &weakKey);

    clearWeakTestStack();
    for (size_t i = 0; i < 100; i++) {
        PersistentRefHolder<StringRef> dummy = StringRef::createFromUTF8("asdf");
    }
    for (size_t i = 0; i < 5; i++) {
        Memory::gc();
    }

    EXPECT_EQ(weakKey.get(), nullptr);
}

#if defined(ESCARGOT_64) && defined(ESCARGOT_USE_32BIT_IN_64BIT) && defined(__x86_64__) && defined(__GLIBC__)
static volatile int packedRegisterRootFinalized;
static uint64_t packedRegisterRootGeneration;

static void packedRegisterRootFinalizer(void* object, void*)
{
    // A root from a previous run may become collectible during this one.
    if (*static_cast<const uint64_t*>(object) == packedRegisterRootGeneration) {
        ++packedRegisterRootFinalized;
    }
}

__attribute__((noinline)) static uint64_t makePackedRegisterRoot()
{
    auto* object = static_cast<uint64_t*>(GC_MALLOC(64));
    *object = ++packedRegisterRootGeneration;
    GC_REGISTER_FINALIZER_NO_ORDER(object, packedRegisterRootFinalizer, nullptr, nullptr, nullptr);
    const uintptr_t base = GC_get_cage_base();
    EXPECT_EQ(base & 0xffffffffULL, 0u);
    EXPECT_GE(uintptr_t(object), base);
    EXPECT_LT(uintptr_t(object) - base, 1ULL << 32);
    return (uint64_t(uint32_t(uintptr_t(object) - base)) << 32) | 1;
}

__attribute__((noinline)) static int collectWithPackedRegisterRoot(uint64_t packed)
{
    register uint64_t root __asm__("rbx") = packed;
    __asm__ __volatile__("" : "+r"(root) : : "memory");
    for (int i = 0; i < 5; ++i) {
        GC_gcollect();
        GC_invoke_finalizers();
    }
    __asm__ __volatile__("" : "+r"(root) : : "memory");
    return packedRegisterRootFinalized;
}

TEST(WeakPtr, CompressedPointerInRegisterHighHalf)
{
    GC_INIT();
    packedRegisterRootFinalized = 0;
    uint64_t packed = makePackedRegisterRoot();
    clearWeakTestStack();
    for (int i = 0; i < 13; ++i) {
        GC_clear_stack(nullptr);
    }
    EXPECT_EQ(collectWithPackedRegisterRoot(packed), 0);
}
#endif

static void finalizerTester(void* obj, void* data)
{
    (*((size_t*)data))++;
}

TEST(Finalizer, UnregisterMatchesCallbackAndData)
{
    void* target = Memory::gcMalloc(16);
    int first = 0, second = 0;
    auto callback = [](void*, void* data) { ++*static_cast<int*>(data); };
    auto otherCallback = [](void*, void* data) { ++*static_cast<int*>(data); };
    Memory::gcRegisterFinalizer(target, callback, &first);
    Memory::gcRegisterFinalizer(target, callback, &second);
    Memory::gcRegisterFinalizer(target, otherCallback, &second);
    Memory::gcUnregisterFinalizer(target, callback, &second);
    EXPECT_TRUE(Memory::gcHasFinalizer(target, callback, &first));
    EXPECT_FALSE(Memory::gcHasFinalizer(target, callback, &second));
    EXPECT_TRUE(Memory::gcHasFinalizer(target, otherCallback, &second));
    Memory::gcUnregisterFinalizer(target, callback, &first);
    Memory::gcUnregisterFinalizer(target, otherCallback, &second);
    EXPECT_FALSE(Memory::gcHasFinalizer(target));
    Memory::gcFree(target);
}

TEST(Finalizer, Basic)
{
    PersistentRefHolder<VMInstanceRef> instance = VMInstanceRef::create();
    PersistentRefHolder<ContextRef> context = createEscargotContext(instance.get());

    PersistentRefHolder<StringRef> target = StringRef::createFromUTF8("asdf");
    PersistentRefHolder<ObjectRef> target2;
    PersistentRefHolder<SymbolRef> target3 = SymbolRef::create(nullptr);

    Evaluator::execute(context.get(), [](ExecutionStateRef* state, PersistentRefHolder<ObjectRef>* target2) -> ValueRef* {
        *target2 = ObjectRef::create(state);
        return ValueRef::createUndefined(); }, &target2);

    size_t counter = 0;
    EXPECT_FALSE(Memory::gcHasFinalizer(target.get()));
    Memory::gcRegisterFinalizer(target.get(), finalizerTester, &counter);
    EXPECT_TRUE(Memory::gcHasFinalizer(target.get()));
    Memory::gcUnregisterFinalizer(target.get(), finalizerTester, &counter);
    EXPECT_FALSE(Memory::gcHasFinalizer(target.get()));
    Memory::gcRegisterFinalizer(target.get(), finalizerTester, &counter);
    Memory::gcRegisterFinalizer(target.get(), finalizerTester, &counter);
    EXPECT_TRUE(Memory::gcHasFinalizer(target.get()));

    EXPECT_FALSE(Memory::gcHasFinalizer(target2.get()));
    Memory::gcRegisterFinalizer(target2.get(), finalizerTester, &counter);
    EXPECT_TRUE(Memory::gcHasFinalizer(target2.get()));
    Memory::gcUnregisterFinalizer(target2.get(), finalizerTester, &counter);
    EXPECT_FALSE(Memory::gcHasFinalizer(target2.get()));
    Memory::gcRegisterFinalizer(target2.get(), finalizerTester, &counter);
    Memory::gcRegisterFinalizer(target2.get(), finalizerTester, &counter);
    EXPECT_TRUE(Memory::gcHasFinalizer(target2.get()));

    EXPECT_FALSE(Memory::gcHasFinalizer(target3.get()));
    Memory::gcRegisterFinalizer(target3.get(), finalizerTester, &counter);
    EXPECT_TRUE(Memory::gcHasFinalizer(target3.get()));
    Memory::gcUnregisterFinalizer(target3.get(), finalizerTester, &counter);
    EXPECT_FALSE(Memory::gcHasFinalizer(target3.get()));
    Memory::gcRegisterFinalizer(target3.get(), finalizerTester, &counter);
    Memory::gcRegisterFinalizer(target3.get(), finalizerTester, &counter);
    EXPECT_TRUE(Memory::gcHasFinalizer(target3.get()));


    target.setWeak();
    target2.setWeak();
    target3.setWeak();
    clearWeakTestStack();
    for (size_t i = 0; i < 100; i++) {
        PersistentRefHolder<StringRef> dummy = StringRef::createFromUTF8("asdf");
    }
    Memory::gc();
    Memory::gc();
    Memory::gc();
    Memory::gc();
    Memory::gc();

    EXPECT_TRUE(target.get() == nullptr);
    EXPECT_TRUE(target2.get() == nullptr);
    EXPECT_TRUE(target3.get() == nullptr);

    EXPECT_TRUE(counter == 6);

    context.release();
    instance.release();
}

// ---------------------------------------------------------------------------
// GC leak regression tests
//
// A ByteCodeBlock must never keep its owner InterpretedCodeBlock alive. The GC kind of
// ByteCodeBlock is registered with mark-unconditionally, so the collector runs its mark
// procedure even for blocks that are already garbage; a block that traced its owner from
// there would resurrect the owner, the owner would trace the block right back through
// InterpretedCodeBlock::m_byteCodeBlock, and the pair -- plus the Script, the Context and
// the whole VMInstance behind it -- would stay alive for the rest of the process.
//
// The test below observes that from the outside: a function whose compiled ByteCodeBlock
// is pruned while the function itself stays reachable has to keep working, which is only
// possible if a pruned block fully disconnects itself from its owner CodeBlock.
// ---------------------------------------------------------------------------

static PersistentRefHolder<ScriptRef> parseAndRunScript(ContextRef* context, const std::string& source, const std::string& srcName)
{
    auto parseResult = context->scriptParser()->initializeScript(StringRef::createFromUTF8(source.data(), source.length()),
                                                                 StringRef::createFromUTF8(srcName.data(), srcName.length()), false);
    EXPECT_TRUE(parseResult.isSuccessful());

    PersistentRefHolder<ScriptRef> script(parseResult.script.value());
    auto executeResult = Evaluator::execute(context, [](ExecutionStateRef* state, ScriptRef* s) -> ValueRef* { return s->execute(state); }, script.get());
    EXPECT_TRUE(executeResult.isSuccessful());

    return script;
}

// Overwrites the part of the native stack the interpreter has just been using: the
// collector scans the stack conservatively, so a stale word left behind by a frame that
// has already returned would keep the objects under test alive and make the assertions
// below meaningless.
static size_t scribbleNativeStack(size_t depth)
{
    volatile size_t buffer[64];
    for (size_t i = 0; i < 64; i++) {
        buffer[i] = depth + i;
    }
    if (depth == 0) {
        return buffer[0];
    }
    return scribbleNativeStack(depth - 1) + buffer[63];
}

static void collectEverythingUnreachable()
{
    EXPECT_TRUE(scribbleNativeStack(48) != 0);
    // allocating in between moves the free lists away from the objects that are expected
    // to die, and gives pending finalizers a chance to run (same idiom as the WeakPtr
    // tests above)
    for (size_t i = 0; i < 100; i++) {
        PersistentRefHolder<StringRef> dummy = StringRef::createFromUTF8("asdf");
    }
    for (size_t i = 0; i < 5; i++) {
        Memory::gc();
    }
}

// FinalizationRegistry cleanup callbacks run from jobs, which evalScript drains
// only after its script returns, so read the count in a later script.
template <size_t N>
static std::string cleanupAndReadCollected(ContextRef* context, const char (&fileName)[N])
{
    EXPECT_EQ(evalScript(context, StringRef::createFromASCII("registry.cleanupSome();"),
                         StringRef::createFromASCII(fileName), false),
              "undefined");
    return evalScript(context, StringRef::createFromASCII("collected;"), StringRef::createFromASCII(fileName), false);
}

TEST(GCLeak, FinalizationRegistryCollectsPrivateSelfCycles)
{
    PersistentRefHolder<VMInstanceRef> instance = VMInstanceRef::create();
    PersistentRefHolder<ContextRef> context = createEscargotContext(instance.get());
    EXPECT_EQ(evalScript(context.get(), StringRef::createFromASCII(R"(
        var collected = 0;
        var registry = new FinalizationRegistry(() => { collected++; });
        class Target { #self = this; }
        function makeTargets() {
            for (let i = 0; i < 32; i++) registry.register(new Target(), i);
        }
        makeTargets();
        'ready';
    )"),
                         StringRef::createFromASCII("private-finalizer-cycle.js"), false),
              "ready");

    clearWeakTestStack();
    collectEverythingUnreachable();
    EXPECT_EQ(cleanupAndReadCollected(context.get(), "private-finalizer-cleanup.js"),
              "32");
    collectEverythingUnreachable();
    EXPECT_EQ(cleanupAndReadCollected(context.get(), "private-finalizer-cleanup-again.js"),
              "32");
}

#if defined(__GNUC__)
__attribute__((noinline))
#endif
static void
createObjectFinalizerCycles(ContextRef* context, size_t* counter)
{
    auto result = Evaluator::execute(context, [](ExecutionStateRef* state, size_t* counter) -> ValueRef* {
        for (size_t i = 0; i < 32; i++) {
            ObjectRef* target = ObjectRef::create(state);
            // Native extra data can also refer back to its owning object.
            target->setExtraData(target);
            Memory::gcRegisterFinalizer(target, finalizerTester, counter);
            Memory::gcUnregisterFinalizer(target, finalizerTester, counter);
            EXPECT_FALSE(Memory::gcHasFinalizer(target));
            Memory::gcRegisterFinalizer(target, finalizerTester, counter);
        }
        return ValueRef::createUndefined(); }, counter);
    EXPECT_TRUE(result.isSuccessful());
}

TEST(GCLeak, ObjectFinalizersCollectExtraDataSelfCycles)
{
    PersistentRefHolder<VMInstanceRef> instance = VMInstanceRef::create();
    PersistentRefHolder<ContextRef> context = createEscargotContext(instance.get());
    size_t counter = 0;
    createObjectFinalizerCycles(context.get(), &counter);
    clearWeakTestStack();
    collectEverythingUnreachable();
    EXPECT_EQ(counter, 32u);
    collectEverythingUnreachable();
    EXPECT_EQ(counter, 32u);
}

struct SymbolFinalizerCycle {
    SymbolRef* target;
    size_t* counter;
};

static void symbolCycleFinalizer(void*, void* data)
{
    auto* cycle = static_cast<SymbolFinalizerCycle*>(data);
    ++*cycle->counter;
    cycle->target = nullptr;
}

#if defined(_MSC_VER)
__declspec(noinline)
#elif defined(__GNUC__)
__attribute__((noinline))
#endif
static void
createSymbolFinalizerCycles(ContextRef* context, size_t* counter)
{
    // Return an undefined value through the evaluator, not the last allocation
    // left in a native return register. A stale cycle pointer would conservatively
    // retain its Symbol even after this helper's stack has been cleared.
    auto result = Evaluator::execute(context, [](ExecutionStateRef*, size_t* counter) -> ValueRef* {
        for (size_t i = 0; i < 32; ++i) {
            auto* target = SymbolRef::create(StringRef::createFromASCII("self-cycle"));
            auto* cycle = static_cast<SymbolFinalizerCycle*>(Memory::gcMalloc(sizeof(SymbolFinalizerCycle)));
            cycle->target = target;
            cycle->counter = counter;
            Memory::gcRegisterFinalizer(static_cast<ValueRef*>(target), symbolCycleFinalizer, cycle);
        }
        return ValueRef::createUndefined(); }, counter);
    EXPECT_TRUE(result.isSuccessful());
}

TEST(GCLeak, SymbolFinalizersCollectCallbackDataSelfCycles)
{
    PersistentRefHolder<VMInstanceRef> instance = VMInstanceRef::create();
    PersistentRefHolder<ContextRef> context = createEscargotContext(instance.get());
    size_t counter = 0;
    createSymbolFinalizerCycles(context.get(), &counter);
    clearWeakTestStack();
    collectEverythingUnreachable();
    EXPECT_EQ(counter, 32u);
    collectEverythingUnreachable();
    EXPECT_EQ(counter, 32u);
}

#if defined(ESCARGOT_USE_32BIT_IN_64BIT) && defined(ENABLE_ICU) && defined(ENABLE_INTL)
struct NativeFinalizerCounter {
    GC_finalizer_closure cleanup = {};
    size_t nativeCount = 0;
    size_t objectCount = 0;
};

static void countedNativeFinalizer(void* object, void* data)
{
    auto* counter = static_cast<NativeFinalizerCounter*>(data);
    ++counter->nativeCount;
    counter->cleanup.proc(object, nullptr);
}

#if defined(__GNUC__)
__attribute__((noinline))
#endif
static void
createIntlFinalizerTargets(ContextRef* context, NativeFinalizerCounter* counter)
{
    auto result = Evaluator::execute(context, [](ExecutionStateRef* state, NativeFinalizerCounter* counter) -> ValueRef* {
        auto constructor = state->context()->globalObject()->get(state, StringRef::createFromASCII("Intl"))
                               ->asObject()->get(state, StringRef::createFromASCII("DateTimeFormat"));
        for (size_t i = 0; i < 32; i++) {
            ObjectRef* target = constructor->construct(state, 0, nullptr)->asObject();
            // Observe the actual Intl resource cleanup, rather than substituting
            // an unrelated finalizer or inferring cleanup from RSS.
            void* cleanupData;
            GC_REGISTER_FINALIZER_NO_ORDER(target, countedNativeFinalizer, counter, &counter->cleanup.proc, &cleanupData);
            EXPECT_EQ(cleanupData, nullptr);
            EXPECT_NE(counter->cleanup.proc, nullptr);
            Memory::gcRegisterFinalizer(target, finalizerTester, &counter->objectCount);
            Memory::gcUnregisterFinalizer(target, finalizerTester, &counter->objectCount);
            EXPECT_FALSE(Memory::gcHasFinalizer(target));
            if (i % 2 == 0) {
                Memory::gcRegisterFinalizer(target, finalizerTester, &counter->objectCount);
            }
            auto registry = state->context()->globalObject()->get(state, StringRef::createFromASCII("registry"))->asObject();
            ValueRef* args[] = { target, ValueRef::create(i) };
            registry->get(state, StringRef::createFromASCII("register"))->call(state, registry, 2, args);
        }
        return ValueRef::createUndefined(); }, counter);
    EXPECT_TRUE(result.isSuccessful());
}

TEST(GCLeak, IntlNativeCleanupSurvivesObjectFinalizers)
{
    PersistentRefHolder<VMInstanceRef> instance = VMInstanceRef::create();
    PersistentRefHolder<ContextRef> context = createEscargotContext(instance.get());
    EXPECT_EQ(evalScript(context.get(), StringRef::createFromASCII("var collected = 0; var registry = new FinalizationRegistry(() => { collected++; }); 'ready';"),
                         StringRef::createFromASCII("intl-finalizer.js"), false),
              "ready");
    NativeFinalizerCounter counter;
    createIntlFinalizerTargets(context.get(), &counter);
    clearWeakTestStack();
    collectEverythingUnreachable();
    EXPECT_EQ(counter.nativeCount, 32u);
    EXPECT_EQ(counter.objectCount, 16u);
    EXPECT_EQ(cleanupAndReadCollected(context.get(), "intl-finalizer-cleanup.js"),
              "32");
    collectEverythingUnreachable();
    EXPECT_EQ(counter.nativeCount, 32u);
    EXPECT_EQ(counter.objectCount, 16u);
}
#endif

TEST(GCLeak, PrunedPackedScopesKeepCapturedParameters)
{
    PersistentRefHolder<VMInstanceRef> instance = VMInstanceRef::create();
    instance->setConfig(instance->config() | static_cast<size_t>(VMInstanceRef::ConfigFlag::OptimizeForSize));
    instance->setMaxCompiledByteCodeSize(1);
    auto context = createEscargotContext(instance.get());

    // Use enough distinct functions for the parser to pack their scopes.
    std::string source = "var saved = [];\n";
    for (size_t i = 0; i < 80; ++i) {
        const auto name = "make" + std::to_string(i);
        source += "function " + name + "(a) { var args = arguments; return function (b) {"
                                       "a += b; return [a, args[0], eval('a')]; }; }\n"
                                       "saved.push("
            + name + "(" + std::to_string(i) + "));\n";
    }
    auto script = parseAndRunScript(context.get(), source, "packed-scopes.js");
    for (size_t round = 1; round <= 3; ++round) {
        collectEverythingUnreachable();
        // Size mode must preserve the embedder's configured budget.
        EXPECT_EQ(instance->maxCompiledByteCodeSize(), 1u);
        instance->enterIdleMode();
        EXPECT_EQ(instance->maxCompiledByteCodeSize(), 1u);
        auto check = parseAndRunScript(context.get(),
                                       "saved.forEach(function (fn, i) { var expected = i + " + std::to_string(round) + ";"
                                                                                                                        "  if (!fn(1).every(function (v) { return v === expected; })) throw new Error('lost binding');"
                                                                                                                        "});"
                                                                                                                        "if (make79(5)(3).join(',') !== '8,8,8') throw new Error('failed to recompile');",
                                       "check-packed-scopes.js");
    }
}

TEST(GCLeak, PrunedByteCodeOfLiveFunctionIsRecompiled)
{
    PersistentRefHolder<VMInstanceRef> instance = VMInstanceRef::create();
    instance->setConfig(instance->config()
                        | (size_t)VMInstanceRef::ConfigFlag::PruneCompiledByteCodesWhileGC
                        | (size_t)VMInstanceRef::ConfigFlag::PruneCompiledByteCodesEnterIdle);
    instance->setMaxCompiledByteCodeSize(1);
    PersistentRefHolder<ContextRef> context = createEscargotContext(instance.get());

    // the function itself stays reachable through the global object, so only its
    // ByteCodeBlock is thrown away by the pruning cycles below. if a dying block failed to
    // disconnect itself from its owner CodeBlock, the next call would run through a
    // pointer to reclaimed memory
    PersistentRefHolder<ScriptRef> script = parseAndRunScript(context.get(),
                                                              "var keepMe = function (a) { function child(x) { return function grandchild() { return x; }; } var s = 0; for (var j = 0; j < 4; j++) { s += child(a + j)(); } return s; };\n"
                                                              "if (keepMe(1) !== 10) { throw new Error('unexpected result'); }\n"
                                                              "var mixedPoolKeep = [];\n"
                                                              "for (let i = 0; i < 256; ++i) {\n"
                                                              "  let captured = {value: i}, key = {}, map = new Map(), set = new Set(), weak = new WeakMap();\n"
                                                              "  let fn = function () { return captured.value; };\n"
                                                              "  let arrow = () => map.get(fn).value;\n"
                                                              "  map.set(fn, captured); set.add(captured); weak.set(key, fn);\n"
                                                              "  if (!(i % 2)) mixedPoolKeep.push([fn, map, set, arrow.bind(null), weak, key]);\n"
                                                              "}\n",
                                                              "gcLeakTestKeepMe.js");

    for (size_t round = 0; round < 3; round++) {
        collectEverythingUnreachable();
        instance->enterIdleMode();

        PersistentRefHolder<ScriptRef> check = parseAndRunScript(context.get(),
                                                                 "if (keepMe(1) !== 10) { throw new Error('unexpected result after pruning'); }\n"
                                                                 "mixedPoolKeep.forEach(function (entry, index) {\n"
                                                                 "  let fn = entry[0], captured = entry[1].get(fn);\n"
                                                                 "  if (fn() !== index * 2 || captured.value !== index * 2 || !entry[2].has(captured)\n"
                                                                 "      || entry[3]() !== index * 2 || entry[4].get(entry[5]) !== fn)\n"
                                                                 "    throw new Error('mixed pool storage lost after collection');\n"
                                                                 "});\n",
                                                                 "gcLeakTestCheck.js");
    }

    // Reexecuting a Script replaces its top-level block. Functions from its
    // previous execution must still compile and run in their original realm.
    PersistentRefHolder<ContextRef> otherContext = createEscargotContext(instance.get());
    EXPECT_EQ(evalScript(context.get(), StringRef::createFromASCII("globalThis.realmTag = 'first';"), StringRef::emptyString(), false), "first");
    EXPECT_EQ(evalScript(otherContext.get(), StringRef::createFromASCII("globalThis.realmTag = 'second';"), StringRef::emptyString(), false), "second");
    auto parsed = context->scriptParser()->initializeScript(
        StringRef::createFromASCII("(function outer() { return function retainedRealm() { return globalThis.realmTag; }; })();"),
        StringRef::createFromASCII("reexecute-realms.js"), false);
    ASSERT_TRUE(parsed.isSuccessful());
    PersistentRefHolder<ScriptRef> reusedScript(parsed.script.value());
    auto first = Evaluator::execute(context.get(), [](ExecutionStateRef* state, ScriptRef* script) -> ValueRef* { return script->execute(state); }, reusedScript.get());
    ASSERT_TRUE(first.isSuccessful());
    PersistentRefHolder<FunctionObjectRef> firstFunction(first.result->asFunctionObject());
    auto second = Evaluator::execute(otherContext.get(), [](ExecutionStateRef* state, ScriptRef* script) -> ValueRef* { return script->execute(state); }, reusedScript.get());
    ASSERT_TRUE(second.isSuccessful());
    PersistentRefHolder<FunctionObjectRef> secondFunction(second.result->asFunctionObject());
    EXPECT_EQ(reusedScript->context(), otherContext.get());
    for (size_t round = 0; round < 3; ++round) {
        collectEverythingUnreachable();
        instance->enterIdleMode();
        auto call = [](ExecutionStateRef* state, FunctionObjectRef* function) -> ValueRef* {
            return function->call(state, ValueRef::createUndefined(), 0, nullptr);
        };
        auto firstResult = Evaluator::execute(otherContext.get(), call, firstFunction.get());
        auto secondResult = Evaluator::execute(context.get(), call, secondFunction.get());
        ASSERT_TRUE(firstResult.isSuccessful());
        ASSERT_TRUE(secondResult.isSuccessful());
        EXPECT_EQ(firstResult.result->asString()->toStdUTF8String(), "first");
        EXPECT_EQ(secondResult.result->asString()->toStdUTF8String(), "second");
    }

    context.release();
    instance.release();
}

// Parses and runs a script without handing the ScriptRef back, so that after the call
// nothing but the global object can reach anything the script produced.
static void runScriptWithoutKeepingIt(ContextRef* context, ScriptSourceRef* source, const char* srcName)
{
    auto parseResult = context->scriptParser()->initializeScript(source, StringRef::createFromASCII(srcName, strlen(srcName)), false);
    EXPECT_TRUE(parseResult.isSuccessful());
    auto executeResult = Evaluator::execute(context, [](ExecutionStateRef* state, ScriptRef* s) -> ValueRef* { return s->execute(state); }, parseResult.script.value());
    EXPECT_TRUE(executeResult.isSuccessful());
}

// A script whose text is almost entirely comment, and whose only lasting product is one
// long string literal put on the global object. A literal longer than the inline buffer
// limit used to be handed out as a StringView over the source, and such a view keeps the
// whole source text alive -- here more than an order of magnitude more than the literal
// itself -- even though no code block of the script survives. The literal is reached as a
// plain property of the global object, so nothing else of the script is kept: in
// particular it is not declared with `var`, which would make it a non-configurable global
// and pin the whole code block tree for good.
static std::string makeEscapingLiteralScript(size_t commentLength, size_t literalLength, size_t serial)
{
    std::string source = "// " + std::string(commentLength, 'c') + "\n";
    source += "globalThis.keptLiteral" + std::to_string(serial) + " = '" + std::string(literalLength, 'x') + "';\n";
    return source;
}

TEST(GCLeak, SourceIsNotRetainedByALiteralThatOutlivesIt)
{
    PersistentRefHolder<VMInstanceRef> instance = VMInstanceRef::create();
    PersistentRefHolder<ContextRef> context = createEscargotContext(instance.get());

    // the assertion is on the slope, not on the fate of one object: each run gets a source
    // of its own and keeps only its literal, so retaining a source per run grows the heap
    // in proportion to the number of runs. a stale pointer left on the native stack -- what
    // makes a single weak-reference assertion unusable here, see the LeakCheck tests -- can
    // pin at most the last run or two, which the margin below absorbs
    const size_t iterations = 16;
    const size_t commentLength = 4 * 1024 * 1024;
    const size_t literalLength = 256 * 1024;

    // one run up front, so that whatever the first script of a context allocates for good
    // is already in the baseline
    std::string warmUpSource = makeEscapingLiteralScript(commentLength, literalLength, 0);
    runScriptWithoutKeepingIt(context.get(), ScriptSourceRef::createFromUTF8(warmUpSource.data(), warmUpSource.length()), "escapingLiteral0.js");
    collectEverythingUnreachable();
    size_t baseline = Memory::heapSize();

    for (size_t i = 1; i <= iterations; i++) {
        std::string source = makeEscapingLiteralScript(commentLength, literalLength, i);
        std::string srcName = "escapingLiteral" + std::to_string(i) + ".js";
        runScriptWithoutKeepingIt(context.get(), ScriptSourceRef::createFromUTF8(source.data(), source.length()), srcName.data());
    }
    collectEverythingUnreachable();
    size_t growth = Memory::heapSize() > baseline ? Memory::heapSize() - baseline : 0;

    // the literals themselves are expected to stay, the sources they came from are not.
    // halfway between the two: `iterations * literalLength` if only the literals are kept,
    // `iterations * commentLength` if every source is pinned
    EXPECT_LT(growth, iterations * (literalLength + commentLength / 4));

    // and the literals really are still there, so the run above is not vacuous
    EXPECT_EQ(evalScript(context.get(), StringRef::createFromASCII("String(keptLiteral1.length) + ',' + keptLiteral16.length"), StringRef::createFromASCII("literalCheck.js"), false),
              std::to_string(literalLength) + "," + std::to_string(literalLength));

    context.release();
    instance.release();
}

TEST(GCLeak, SourceStaysAliveWhileAFunctionNeedsIt)
{
    PersistentRefHolder<VMInstanceRef> instance = VMInstanceRef::create();
    PersistentRefHolder<ContextRef> context = createEscargotContext(instance.get());

    const char* text = "function keepMeAlive(a) { return a + 1; }\nkeepMeAlive(1);\n";
    runScriptWithoutKeepingIt(context.get(), ScriptSourceRef::createFromUTF8(text, strlen(text)), "sourceRetained.js");

    collectEverythingUnreachable();

    // the counterpart of the test above, and the reason the source cannot simply be dropped
    // once the bytecode is generated: Function.prototype.toString has to return the original
    // text, so a reachable function keeps the source alive even though the script object
    // itself is already gone
    EXPECT_EQ(evalScript(context.get(), StringRef::createFromASCII("keepMeAlive.toString()"), StringRef::createFromASCII("toString.js"), false),
              "function keepMeAlive(a) { return a + 1; }");

    context.release();
    instance.release();
}

// A script that keeps one function alive on the global object, with a comment that is
// almost all ASCII but for a single accented character. That one character used to make
// the whole text be decoded into UTF-16 and kept that way -- twice the size of the bytes
// it came from -- for as long as any function of the script lived, because the source
// text is what Function.prototype.toString has to return.
static std::string makeMostlyASCIIUTF8Script(size_t commentLength, size_t serial)
{
    std::string source = "// \xC3\xA9" + std::string(commentLength, 'c') + "\n";
    source += "globalThis.keptFn" + std::to_string(serial) + " = function () { return " + std::to_string(serial) + "; };\n";
    return source;
}

TEST(GCLeak, MostlyASCIIUTF8ParsingUsesBoundedDecodedStorage)
{
    PersistentRefHolder<VMInstanceRef> instance = VMInstanceRef::create();
    PersistentRefHolder<ContextRef> context = createEscargotContext(instance.get());

    const size_t commentLength = 4 * 1024 * 1024;
    std::string text = makeMostlyASCIIUTF8Script(commentLength, 1);
    ScriptSourceRef* source = ScriptSourceRef::createFromUTF8(text.data(), text.length());
    size_t beforeParse = GC_get_total_bytes();

    runScriptWithoutKeepingIt(context.get(), source, "streaming-source.js");

    // The source bytes were allocated before the counter was read. Parsing this
    // mostly ASCII source should not allocate another four-megabyte string.
    EXPECT_LT(GC_get_total_bytes() - beforeParse, 3 * 1024 * 1024u);
    EXPECT_EQ(evalScript(context.get(), StringRef::createFromASCII("keptFn1()"), StringRef::createFromASCII("streaming-check.js"), false), "1");

    context.release();
    instance.release();
}

TEST(GCLeak, LargeUTF8SourceRemainsReadableAfterCompaction)
{
    PersistentRefHolder<VMInstanceRef> instance = VMInstanceRef::create();
    PersistentRefHolder<ContextRef> context = createEscargotContext(instance.get());

    std::string text = makeMostlyASCIIUTF8Script(9 * 1024 * 1024, 42);
    runScriptWithoutKeepingIt(context.get(), ScriptSourceRef::createFromUTF8(text.data(), text.length()), "compact-source.js");
    GC_gcollect();

    EXPECT_EQ(evalScript(context.get(), StringRef::createFromASCII("keptFn42() + ',' + keptFn42.toString()"), StringRef::createFromASCII("compact-check.js"), false),
              "42,function () { return 42; }");

    context.release();
    instance.release();
}

TEST(GCLeak, MostlyASCIIUTF8SourceIsKeptAsBytes)
{
    PersistentRefHolder<VMInstanceRef> instance = VMInstanceRef::create();
    PersistentRefHolder<ContextRef> context = createEscargotContext(instance.get());

    // a slope test for the same reason as the tests above: the assertion is on how much
    // the heap grows per run, not on the fate of one object
    const size_t iterations = 8;
    const size_t commentLength = 1024 * 1024;

    std::string warmUpSource = makeMostlyASCIIUTF8Script(commentLength, 0);
    runScriptWithoutKeepingIt(context.get(), ScriptSourceRef::createFromUTF8(warmUpSource.data(), warmUpSource.length()), "mostlyASCII0.js");
    collectEverythingUnreachable();
    size_t baseline = Memory::heapSize();

    for (size_t i = 1; i <= iterations; i++) {
        std::string source = makeMostlyASCIIUTF8Script(commentLength, i);
        std::string srcName = "mostlyASCII" + std::to_string(i) + ".js";
        runScriptWithoutKeepingIt(context.get(), ScriptSourceRef::createFromUTF8(source.data(), source.length()), srcName.data());
    }
    collectEverythingUnreachable();
    size_t growth = Memory::heapSize() > baseline ? Memory::heapSize() - baseline : 0;

    // every source has to stay, the functions on the global object need it. halfway
    // between the two representations: about `iterations * commentLength` if the bytes are
    // kept, twice that if the text is kept decoded into UTF-16
    EXPECT_LT(growth, iterations * commentLength * 3 / 2);

    // and the functions really are still there, so the run above is not vacuous
    EXPECT_EQ(evalScript(context.get(), StringRef::createFromASCII("keptFn1() + keptFn8() + ',' + keptFn8.toString()"), StringRef::createFromASCII("fnCheck.js"), false),
              "9,function () { return 8; }");

    context.release();
    instance.release();
}

TEST(EvaluateJob, Job)
{
    PersistentRefHolder<VMInstanceRef> instance = VMInstanceRef::create();
    PersistentRefHolder<ContextRef> context = createEscargotContext(instance.get());

    int check = 0;

    instance->enqueueEvaluateJob(context, [](ExecutionStateRef* state, void* data) -> ValueRef* {
        int* check = (int*)data;
        *check = 1;
        return ValueRef::createUndefined(); }, &check);

    evalScript(context.get(), StringRef::createFromASCII("1 + 1"), StringRef::createFromASCII("test.js"), false);

    EXPECT_TRUE(check == 1);

    context.release();
    instance.release();
}

TEST(GlobalObject, CrossRealmVirtualIdentifier)
{
    PersistentRefHolder<VMInstanceRef> instance = VMInstanceRef::create();
    PersistentRefHolder<ContextRef> callerContext = createEscargotContext(instance.get());
    PersistentRefHolder<ContextRef> targetContext = createEscargotContext(instance.get());

    callerContext->setVirtualIdentifierCallback([](ExecutionStateRef* state, ValueRef* name) -> OptionalRef<ValueRef> {
        StringRef* key = name->toString(state);
        if (key->equalsWithASCIIString("0", 1)) {
            return ValueRef::create(StringRef::createFromASCII("caller-0"));
        }
        if (key->equalsWithASCIIString("sharedVirtual", 13)) {
            return ValueRef::create(StringRef::createFromASCII("caller-shared"));
        }
        if (key->equalsWithASCIIString("callerOnly", 10)) {
            return ValueRef::create(StringRef::createFromASCII("caller-only"));
        }
        return OptionalRef<ValueRef>();
    });

    targetContext->setVirtualIdentifierCallback([](ExecutionStateRef* state, ValueRef* name) -> OptionalRef<ValueRef> {
        StringRef* key = name->toString(state);
        ValueRef* realmTag = state->context()->globalObject()->getOwnProperty(state, StringRef::createFromASCII("realmTag"));
        if (!realmTag->isString() || !realmTag->asString()->equalsWithASCIIString("target", 6)) {
            return ValueRef::create(StringRef::createFromASCII("wrong-context"));
        }
        if (key->equalsWithASCIIString("0", 1)) {
            return ValueRef::create(StringRef::createFromASCII("target-0"));
        }
        if (key->equalsWithASCIIString("sharedVirtual", 13)) {
            return ValueRef::create(StringRef::createFromASCII("target-shared"));
        }
        if (key->equalsWithASCIIString("targetOnly", 10)) {
            return ValueRef::create(StringRef::createFromASCII("target-only"));
        }
        return OptionalRef<ValueRef>();
    });

    Evaluator::execute(targetContext.get(), [](ExecutionStateRef* state) -> ValueRef* {
        state->context()->globalObject()->defineDataProperty(state, StringRef::createFromASCII("realmTag"), StringRef::createFromASCII("target"), true, true, true);
        return ValueRef::createUndefined();
    });

    Evaluator::execute(callerContext.get(), [](ExecutionStateRef* state, ContextRef* targetCtx) -> ValueRef* {
        state->context()->globalObject()->defineDataProperty(state, StringRef::createFromASCII("realmTag"), StringRef::createFromASCII("caller"), true, true, true);
        state->context()->globalObject()->defineDataProperty(state, StringRef::createFromASCII("frameWindow"), targetCtx->globalObjectProxy(), true, true, true);
        return ValueRef::createUndefined(); }, targetContext.get());

    const char script[] = "testAssert(frameWindow[0], 'target-0');\n"
                          "testAssert(frameWindow.sharedVirtual, 'target-shared');\n"
                          "testAssert(frameWindow.targetOnly, 'target-only');\n"
                          "testAssert(frameWindow.callerOnly, undefined);\n"
                          "testAssert(0 in frameWindow, true);\n"
                          "testAssert('targetOnly' in frameWindow, true);\n"
                          "testAssert('callerOnly' in frameWindow, false);\n"
                          "testAssert(Object.prototype.hasOwnProperty.call(frameWindow, 'targetOnly'), true);\n"
                          "testAssert(Object.prototype.hasOwnProperty.call(frameWindow, 'callerOnly'), false);\n"
                          "testAssert(sharedVirtual, 'caller-shared');\n"
                          "testAssert(callerOnly, 'caller-only');\n";

    eval(callerContext.get(), StringRef::createFromASCII(script));

    // Also verify when the caller realm has no virtual identifier callback registered.
    callerContext->setVirtualIdentifierCallback(nullptr);
    const char noCallerCallbackScript[] = "testAssert(frameWindow[0], 'target-0');\n"
                                          "testAssert(frameWindow.targetOnly, 'target-only');\n"
                                          "testAssert(0 in frameWindow, true);\n"
                                          "testAssert('targetOnly' in frameWindow, true);\n";

    eval(callerContext.get(), StringRef::createFromASCII(noCallerCallbackScript));

    targetContext.release();
    callerContext.release();
    instance.release();
}

#if defined(ENABLE_C_API)
#include "api/EscargotC.h"
#include "api/internal/CBinding.h"

TEST(CAPI, ContextReentryPreservesRealmAndVMIsolation)
{
    auto first = ContextRef::create(g_instance.get());
    auto second = ContextRef::create(g_instance.get());
    auto otherVM = VMInstanceRef::create();
    auto third = ContextRef::create(otherVM.get());
    auto result = CAPI::Evaluator::execute(first.get(), [](ExecutionStateRef* parent, ContextRef* sameVM, ContextRef* otherVM) -> ValueRef* {
        auto nested = CAPI::Evaluator::execute(sameVM, [](ExecutionStateRef* state, ExecutionStateRef* expectedParent, ContextRef* expectedContext) -> ValueRef* {
            EXPECT_EQ(state->context(), expectedContext);
            EXPECT_TRUE(state->parent().hasValue());
            EXPECT_EQ(state->parent().get(), expectedParent);
            // Object creation must use the requested realm's prototype.
            auto* object = ObjectRef::create(state);
            auto* prototype = expectedContext->globalObject()->get(state, StringRef::createFromASCII("Object"))->asObject()->get(state, StringRef::createFromASCII("prototype"));
            EXPECT_EQ(object->getPrototype(state), prototype);
            return ValueRef::createUndefined();
        }, parent, sameVM);
        EXPECT_TRUE(nested.isSuccessful());
        auto isolated = CAPI::Evaluator::execute(otherVM, [](ExecutionStateRef* state, ContextRef* expectedContext) -> ValueRef* {
            EXPECT_EQ(state->context(), expectedContext);
            EXPECT_FALSE(state->parent().hasValue());
            return ValueRef::createUndefined();
        }, otherVM);
        EXPECT_TRUE(isolated.isSuccessful());
        return ValueRef::createUndefined(); }, second.get(), third.get());
    EXPECT_TRUE(result.isSuccessful());
}

TEST(CAPI, ResultsRootExceptionsAndRemainIndependent)
{
    auto ctx = CAPI::toC(g_context.get());
    escargot_result first = nullptr;
    const char* source = "function fail() { throw { message: 'retained' }; } fail()";
    ASSERT_EQ(escargot_context_eval(ctx, source, strlen(source), "first.js", 8, &first), ESCARGOT_PENDING_EXCEPTION);
    ASSERT_NE(escargot_result_exception(first), nullptr);
    EXPECT_GT(escargot_result_stack_size(first), 0u);
    escargot_result second = nullptr;
    ASSERT_EQ(escargot_context_eval(ctx, "throw 7", 7, "second.js", 9, &second), ESCARGOT_PENDING_EXCEPTION);
    Memory::gc();
    escargot_value key = nullptr;
    ASSERT_EQ(escargot_string_create_utf8("message", 7, &key), ESCARGOT_OK);
    escargot_result property = nullptr;
    ASSERT_EQ(escargot_object_get_property(ctx, escargot_result_exception(first), key, &property), ESCARGOT_OK);
    char buffer[8];
    size_t length = 0;
    ASSERT_EQ(escargot_string_copy_utf8(escargot_result_value(property), buffer, sizeof(buffer), &length), ESCARGOT_OK);
    EXPECT_EQ(std::string(buffer, length), "retained");
    double number = 0;
    EXPECT_EQ(escargot_value_get_number(escargot_result_exception(second), &number), ESCARGOT_OK);
    EXPECT_EQ(number, 7);
    escargot_result_release(property);
    escargot_result_release(second);
    escargot_result_release(first);
}

TEST(CAPI, ReferencesScopesAndStrings)
{
    escargot_handle_scope outer = nullptr, inner = nullptr;
    ASSERT_EQ(escargot_handle_scope_open(&outer), ESCARGOT_OK);
    ASSERT_EQ(escargot_handle_scope_open(&inner), ESCARGOT_OK);
    escargot_value text = nullptr;
    const uint16_t units[] = { 'a', 0, 0xd800, 'z' };
    ASSERT_EQ(escargot_string_create_utf16(units, 4, &text), ESCARGOT_OK);
    ASSERT_EQ(escargot_handle_scope_add(inner, text), ESCARGOT_OK);
    EXPECT_EQ(escargot_handle_scope_close(outer), ESCARGOT_SCOPE_MISMATCH);
    EXPECT_EQ(escargot_handle_scope_escape(inner, text), ESCARGOT_OK);
    EXPECT_EQ(escargot_handle_scope_escape(inner, text), ESCARGOT_SCOPE_MISMATCH);
    ASSERT_EQ(escargot_handle_scope_close(inner), ESCARGOT_OK);
    Memory::gc();
    size_t length = 0;
    uint16_t copied[4] = {};
    EXPECT_EQ(escargot_string_copy_utf16(text, copied, 3, &length), ESCARGOT_BUFFER_TOO_SMALL);
    EXPECT_EQ(length, 4u);
    EXPECT_EQ(copied[0], 0);
    EXPECT_EQ(escargot_string_copy_utf16(text, copied, 4, &length), ESCARGOT_OK);
    EXPECT_TRUE(std::equal(units, units + 4, copied));
    escargot_reference reference = nullptr;
    ASSERT_EQ(escargot_reference_create(text, &reference), ESCARGOT_OK);
    EXPECT_EQ(escargot_reference_retain(reference), ESCARGOT_OK);
    escargot_reference_release(reference);
    ASSERT_EQ(escargot_handle_scope_close(outer), ESCARGOT_OK);
    Memory::gc();
    EXPECT_EQ(escargot_reference_get(reference), text);
    escargot_reference_release(reference);
    escargot_value failed = text;
    EXPECT_EQ(escargot_string_create_utf8(nullptr, 2, &failed), ESCARGOT_INVALID_ARGUMENT);
    EXPECT_EQ(failed, nullptr);
}

TEST(CAPI, CallbackReentryAndLifetime)
{
    escargot_vm instance = nullptr;
    escargot_context ctx = nullptr;
    ASSERT_EQ(escargot_vm_create(nullptr, nullptr, &instance), ESCARGOT_OK);
    ASSERT_EQ(escargot_context_create(instance, &ctx), ESCARGOT_OK);
    EXPECT_EQ(escargot_vm_destroy(instance), ESCARGOT_INVALID_STATE);
    escargot_result fn = nullptr;
    ASSERT_EQ(escargot_function_create(ctx, "reenter", 7, 0, 0, [](escargot_context ctx, escargot_value, size_t, const escargot_value*, escargot_value, void*, escargot_value* out) -> escargot_status {
            escargot_result nested = nullptr;
            const char* source = "new Error('inside').stack";
            auto status = escargot_context_eval(ctx, source, strlen(source), "inner.js", 8, &nested);
            EXPECT_EQ(status, ESCARGOT_OK);
            *out = escargot_result_value(nested);
            // The returned value remains in this active native stack until
            // the caller acquires it. No collection occurs in result_release.
            escargot_result_release(nested);
            return status; }, nullptr, &fn), ESCARGOT_OK);
    escargot_value key = nullptr;
    ASSERT_EQ(escargot_string_create_utf8("reenter", 7, &key), ESCARGOT_OK);
    escargot_result set = nullptr;
    ASSERT_EQ(escargot_object_set_property(ctx, escargot_context_get_global(ctx), key, escargot_result_value(fn), &set), ESCARGOT_OK);
    escargot_result_release(set);
    escargot_result_release(fn);
    escargot_result call = nullptr;
    const char* source = "function outer() { return reenter(); } outer()";
    ASSERT_EQ(escargot_context_eval(ctx, source, strlen(source), "outer.js", 8, &call), ESCARGOT_OK);
    size_t length = 0;
    EXPECT_EQ(escargot_string_copy_utf8(escargot_result_value(call), nullptr, 0, &length), ESCARGOT_OK);
    std::string stack(length, '\0');
    EXPECT_EQ(escargot_string_copy_utf8(escargot_result_value(call), &stack[0], length, &length), ESCARGOT_OK);
    EXPECT_NE(stack.find("inner.js"), std::string::npos);
    EXPECT_NE(stack.find("outer.js"), std::string::npos);
    escargot_result_release(call);
    EXPECT_EQ(escargot_context_destroy(ctx), ESCARGOT_OK);
    EXPECT_EQ(escargot_vm_destroy(instance), ESCARGOT_OK);
}

static escargot_status returnUndefinedCallback(escargot_context, escargot_value, size_t, const escargot_value*, escargot_value, void*, escargot_value*)
{
    return ESCARGOT_OK;
}

static void countRelease(void* data)
{
    ++*static_cast<int*>(data);
}

class CAPIFinalizer : public testing::Test {
protected:
    void SetUp() override
    {
        ASSERT_EQ(escargot_vm_create(nullptr, nullptr, &m_vm), ESCARGOT_OK);
        ASSERT_EQ(escargot_context_create(m_vm, &m_context), ESCARGOT_OK);
    }
    void TearDown() override
    {
        if (m_vm)
            destroyVM();
    }
    void destroyVM()
    {
        EXPECT_EQ(escargot_context_destroy(m_context), ESCARGOT_OK);
        EXPECT_EQ(escargot_vm_destroy(m_vm), ESCARGOT_OK);
        m_vm = nullptr;
    }
    static void collect()
    {
        for (size_t i = 0; i < 5; ++i)
            EXPECT_EQ(escargot_gc(), ESCARGOT_OK);
    }

    escargot_vm m_vm = nullptr;
    escargot_context m_context = nullptr;
};

TEST_F(CAPIFinalizer, FunctionIsReleasedOnceByGCOrVMDestroy)
{
    int held = 0;
    escargot_result heldFunction = nullptr;
    ASSERT_EQ(escargot_function_create_with_finalizer(m_context, "held", 4, 0, 0, returnUndefinedCallback, &held, countRelease, &heldFunction), ESCARGOT_OK);
    // Stack scanning is conservative, so GC may miss a few of these.
    std::vector<int> dropped(200);
    for (auto& count : dropped) {
        escargot_result function = nullptr;
        ASSERT_EQ(escargot_function_create_with_finalizer(m_context, "f", 1, 0, 0, returnUndefinedCallback, &count, countRelease, &function), ESCARGOT_OK);
        escargot_result_release(function);
    }
    collect();
    EXPECT_EQ(held, 0);
    EXPECT_GT(std::count(dropped.begin(), dropped.end(), 1), 100);

    destroyVM();
    EXPECT_EQ(held, 1);
    EXPECT_EQ(std::count(dropped.begin(), dropped.end(), 1), 200);

    escargot_result_release(heldFunction);
    collect();
    EXPECT_EQ(held, 1);
    EXPECT_EQ(std::count(dropped.begin(), dropped.end(), 1), 200);
}

TEST_F(CAPIFinalizer, FunctionOfHostOwnedVMIsReleasedByGC)
{
    std::vector<int> dropped(200);
    for (auto& count : dropped) {
        escargot_result function = nullptr;
        ASSERT_EQ(escargot_function_create_with_finalizer(CAPI::toC(g_context.get()), "f", 1, 0, 0, returnUndefinedCallback, &count, countRelease, &function), ESCARGOT_OK);
        escargot_result_release(function);
    }
    collect();
    EXPECT_GT(std::count(dropped.begin(), dropped.end(), 1), 100);
    EXPECT_EQ(std::count_if(dropped.begin(), dropped.end(), [](int count) { return count > 1; }), 0);
    // Later collections write to the counters of functions GC missed so far.
    static std::vector<int> keepAlive;
    keepAlive.swap(dropped);
}

TEST_F(CAPIFinalizer, TemplateSharesDataWithItsInstances)
{
    escargot_context second = nullptr;
    ASSERT_EQ(escargot_context_create(m_vm, &second), ESCARGOT_OK);
    std::vector<int> counts(100);
    std::vector<escargot_result> instances;
    for (auto& count : counts) {
        escargot_template templ = nullptr;
        ASSERT_EQ(escargot_function_template_create_with_finalizer(m_context, "t", 1, 0, 0, returnUndefinedCallback, &count, countRelease, &templ), ESCARGOT_OK);
        for (auto context : { m_context, second }) {
            escargot_result instance = nullptr;
            ASSERT_EQ(escargot_template_instantiate(context, templ, &instance), ESCARGOT_OK);
            instances.push_back(instance);
        }
        escargot_template_release(templ);
    }
    // Instances keep data alive without the template handle.
    collect();
    EXPECT_EQ(std::count(counts.begin(), counts.end(), 0), 100);
    for (auto instance : instances)
        escargot_result_release(instance);
    collect();
    EXPECT_EQ(std::count_if(counts.begin(), counts.end(), [](int count) { return count > 1; }), 0);

    EXPECT_EQ(escargot_context_destroy(second), ESCARGOT_OK);
    destroyVM();
    EXPECT_EQ(std::count(counts.begin(), counts.end(), 1), 100);
    collect();
    EXPECT_EQ(std::count(counts.begin(), counts.end(), 1), 100);
}

TEST_F(CAPIFinalizer, InstantiatedTemplateIsReleasedAfterContextDestroy)
{
    // One context per template, because GC may miss a few contexts.
    std::vector<int> counts(20);
    std::vector<escargot_context> contexts;
    for (auto& count : counts) {
        escargot_context context = nullptr;
        ASSERT_EQ(escargot_context_create(m_vm, &context), ESCARGOT_OK);
        contexts.push_back(context);
        escargot_template templ = nullptr;
        ASSERT_EQ(escargot_function_template_create_with_finalizer(context, "t", 1, 0, 0, returnUndefinedCallback, &count, countRelease, &templ), ESCARGOT_OK);
        escargot_result instance = nullptr;
        ASSERT_EQ(escargot_template_instantiate(context, templ, &instance), ESCARGOT_OK);
        escargot_result_release(instance);
        escargot_template_release(templ);
    }
    // Each context still caches its instance.
    collect();
    EXPECT_EQ(std::count(counts.begin(), counts.end(), 0), 20);
    for (auto context : contexts)
        EXPECT_EQ(escargot_context_destroy(context), ESCARGOT_OK);
    collect();
    EXPECT_GT(std::count(counts.begin(), counts.end(), 1), 10);
    destroyVM();
    EXPECT_EQ(std::count(counts.begin(), counts.end(), 1), 20);
}

TEST_F(CAPIFinalizer, InstanceInAnotherVMThrowsAfterRelease)
{
    int count = 0;
    auto other = CAPI::toC(g_context.get());
    escargot_template templ = nullptr;
    ASSERT_EQ(escargot_function_template_create_with_finalizer(m_context, "t", 1, 0, 0, returnUndefinedCallback, &count, countRelease, &templ), ESCARGOT_OK);
    escargot_result instance = nullptr, call = nullptr;
    ASSERT_EQ(escargot_template_instantiate(other, templ, &instance), ESCARGOT_OK);
    EXPECT_EQ(escargot_function_call(other, escargot_result_value(instance), escargot_value_undefined(), 0, nullptr, &call), ESCARGOT_OK);
    escargot_result_release(call);

    destroyVM();
    EXPECT_EQ(count, 1);
    ASSERT_EQ(escargot_function_call(other, escargot_result_value(instance), escargot_value_undefined(), 0, nullptr, &call), ESCARGOT_PENDING_EXCEPTION);
    escargot_result text = nullptr;
    ASSERT_EQ(escargot_value_to_string(other, escargot_result_exception(call), &text), ESCARGOT_OK);
    EXPECT_EQ(CAPI::fromC(escargot_result_value(text))->asString()->toStdUTF8String(), "TypeError: Native callback was released");
    escargot_result_release(text);
    escargot_result_release(call);
    escargot_result_release(instance);
    escargot_template_release(templ);
}

TEST_F(CAPIFinalizer, FailedCreationLeavesDataToCaller)
{
    int count = 0;
    escargot_result function = nullptr;
    escargot_template templ = nullptr;
    EXPECT_EQ(escargot_function_create_with_finalizer(nullptr, "f", 1, 0, 0, returnUndefinedCallback, &count, countRelease, &function), ESCARGOT_INVALID_ARGUMENT);
    EXPECT_EQ(escargot_function_create_with_finalizer(m_context, "f", 1, 0, 0, nullptr, &count, countRelease, &function), ESCARGOT_INVALID_ARGUMENT);
    EXPECT_EQ(escargot_function_create_with_finalizer(m_context, "f", 1, 0, 0, returnUndefinedCallback, &count, nullptr, &function), ESCARGOT_INVALID_ARGUMENT);
    EXPECT_EQ(escargot_function_create_with_finalizer(m_context, "f", 1, 0, 0, returnUndefinedCallback, &count, countRelease, nullptr), ESCARGOT_INVALID_ARGUMENT);
    EXPECT_EQ(escargot_function_template_create_with_finalizer(m_context, nullptr, 1, 0, 0, returnUndefinedCallback, &count, countRelease, &templ), ESCARGOT_INVALID_ARGUMENT);
    EXPECT_EQ(escargot_function_template_create_with_finalizer(m_context, "f", 1, 0, 0, returnUndefinedCallback, &count, nullptr, &templ), ESCARGOT_INVALID_ARGUMENT);
    EXPECT_EQ(function, nullptr);
    EXPECT_EQ(templ, nullptr);
    collect();
    destroyVM();
    EXPECT_EQ(count, 0);
}

TEST_F(CAPIFinalizer, ReferenceCycleIsReleasedByVMDestroy)
{
    struct Data {
        escargot_reference global = nullptr;
        int count = 0;
    } data;
    // data -> global object -> function -> data
    auto global = escargot_context_get_global(m_context);
    ASSERT_EQ(escargot_reference_create(global, &data.global), ESCARGOT_OK);
    escargot_result function = nullptr;
    ASSERT_EQ(escargot_function_create_with_finalizer(m_context, "f", 1, 0, 0, returnUndefinedCallback, &data, [](void* data) { ++static_cast<Data*>(data)->count; }, &function), ESCARGOT_OK);
    escargot_value key = nullptr;
    ASSERT_EQ(escargot_string_create_utf8("f", 1, &key), ESCARGOT_OK);
    escargot_result set = nullptr;
    ASSERT_EQ(escargot_object_set_property(m_context, global, key, escargot_result_value(function), &set), ESCARGOT_OK);
    escargot_result_release(set);
    escargot_result_release(function);

    collect();
    EXPECT_EQ(data.count, 0);
    destroyVM();
    EXPECT_EQ(data.count, 1);
    escargot_reference_release(data.global);
    collect();
    EXPECT_EQ(data.count, 1);
}

TEST_F(CAPIFinalizer, DataStaysAliveDuringItsOwnCall)
{
    int count = 0;
    escargot_result function = nullptr;
    ASSERT_EQ(escargot_function_create_with_finalizer(m_context, "once", 4, 0, 0, [](escargot_context context, escargot_value, size_t, const escargot_value*, escargot_value, void* data, escargot_value*) -> escargot_status {
            escargot_result removed = nullptr;
            EXPECT_EQ(escargot_context_eval(context, "delete globalThis.once", 22, "", 0, &removed), ESCARGOT_OK);
            escargot_result_release(removed);
            collect();
            EXPECT_EQ(*static_cast<int*>(data), 0);
            return ESCARGOT_OK; }, &count, countRelease, &function), ESCARGOT_OK);
    escargot_value key = nullptr;
    ASSERT_EQ(escargot_string_create_utf8("once", 4, &key), ESCARGOT_OK);
    escargot_result result = nullptr;
    ASSERT_EQ(escargot_object_set_property(m_context, escargot_context_get_global(m_context), key, escargot_result_value(function), &result), ESCARGOT_OK);
    escargot_result_release(result);
    escargot_result_release(function);
    ASSERT_EQ(escargot_context_eval(m_context, "once()", 6, "", 0, &result), ESCARGOT_OK);
    escargot_result_release(result);
    destroyVM();
    EXPECT_EQ(count, 1);
}

TEST(CAPI, TemplatesAndBackingStores)
{
    escargot_template templ = nullptr;
    auto ctx = CAPI::toC(g_context.get());
    ASSERT_EQ(escargot_function_template_create(ctx, "sample", 6, 0, 1, [](escargot_context, escargot_value receiver, size_t, const escargot_value*, escargot_value, void*, escargot_value* out) -> escargot_status {
            *out = receiver;
            return ESCARGOT_OK; }, nullptr, &templ), ESCARGOT_OK);
    escargot_result first = nullptr, second = nullptr;
    ASSERT_EQ(escargot_template_instantiate(ctx, templ, &first), ESCARGOT_OK);
    ASSERT_EQ(escargot_template_instantiate(ctx, templ, &second), ESCARGOT_OK);
    EXPECT_EQ(escargot_result_value(first), escargot_result_value(second));
    escargot_result constructed = nullptr;
    EXPECT_EQ(escargot_function_construct(ctx, escargot_result_value(first), 0, nullptr, &constructed), ESCARGOT_OK);
    escargot_result_release(constructed);
    escargot_template_release(templ);
    escargot_result_release(first);
    escargot_result_release(second);

    escargot_backing_store store = nullptr;
    ASSERT_EQ(escargot_backing_store_create(16, &store), ESCARGOT_OK);
    static_cast<unsigned char*>(escargot_backing_store_data(store))[0] = 42;
    escargot_result buffer = nullptr;
    ASSERT_EQ(escargot_array_buffer_create(ctx, store, &buffer), ESCARGOT_OK);
    escargot_backing_store_release(store);
    Memory::gc();
    ASSERT_EQ(escargot_array_buffer_get_backing_store(escargot_result_value(buffer), &store), ESCARGOT_OK);
    EXPECT_EQ(escargot_backing_store_size(store), 16u);
    EXPECT_EQ(static_cast<unsigned char*>(escargot_backing_store_data(store))[0], 42);
    EXPECT_EQ(escargot_array_buffer_detach(escargot_result_value(buffer)), ESCARGOT_OK);
    EXPECT_EQ(static_cast<unsigned char*>(escargot_backing_store_data(store))[0], 42);
    escargot_result_release(buffer);
    escargot_backing_store_release(store);
}

#endif

TEST(Evaluator, TypeOfUnresolvedIdentifier)
{
    EXPECT_EQ(evalScript(g_context.get(), StringRef::createFromASCII("typeof __non_existent__"), StringRef::createFromASCII("typeof-unresolved.js"), false), "undefined");
    EXPECT_EQ(evalScript(g_context.get(), StringRef::createFromASCII("(function() { var a = 1; return (function() { return typeof __non_existent_inner__; })(); })()"), StringRef::createFromASCII("typeof-unresolved.js"), false), "undefined");
    EXPECT_EQ(evalScript(g_context.get(), StringRef::createFromASCII("typeof undefined"), StringRef::createFromASCII("typeof-undefined.js"), false), "undefined");
    EXPECT_EQ(evalScript(g_context.get(), StringRef::createFromASCII("(function() { return typeof undefined; })()"), StringRef::createFromASCII("typeof-undefined-inner.js"), false), "undefined");
    EXPECT_EQ(evalScript(g_context.get(), StringRef::createFromASCII("globalThis.__test_global_var__ = 123; typeof __test_global_var__;"), StringRef::createFromASCII("typeof-global.js"), false), "number");
    EXPECT_EQ(evalScript(g_context.get(), StringRef::createFromASCII("delete globalThis.__test_global_var__; typeof __test_global_var__;"), StringRef::createFromASCII("typeof-deleted.js"), false), "undefined");
}

TEST(Evaluator, TypeOfAndReadMissingGlobal)
{
    const char source[] = R"JS(
        function read() { return missingGlobalForTypeof; }
        function type() { return typeof missingGlobalForTypeof; }
        globalThis.missingGlobalForTypeof = 42;
        const cached = read() === 42 && type() === "number";
        delete globalThis.missingGlobalForTypeof;
        try {
            read();
        } catch (e) {
            cached && e instanceof ReferenceError && type() === "undefined";
        }
    )JS";
    auto context = ContextRef::create(g_instance.get());
    EXPECT_EQ(evalScript(context.get(), StringRef::createFromASCII(source), StringRef::createFromASCII("typeof-and-read.js"), false), "true");
}

TEST(Evaluator, TypeOfLiteralComparisons)
{
    const char source[] = R"JS(
        (function () {
            const tests = [undefined, null, false, 1, "", Symbol(), 1n, {}, function () {}];
            const kinds = ["undefined", "object", "boolean", "number", "string", "symbol", "bigint", "function", "invalid"];
            for (const kind of kinds) {
                for (const op of ["==", "===", "!=", "!=="]) {
                    for (const reversed of [false, true]) {
                        const lit = JSON.stringify(kind);
                        const expr = reversed ? lit + op + "typeof v" : "typeof v" + op + lit;
                        const check = Function("v", "if (" + expr + ") return [" + expr + ", true]; return [" + expr + ", false]");
                        for (const v of tests) {
                            const expected = (typeof v === kind) !== op.startsWith("!");
                            const pair = check(v);
                            if (pair[0] !== expected || pair[1] !== expected) return false;
                        }
                    }
                }
            }
            const sequence = [1, 2, null];
            let index = 0;
            while (typeof sequence[index] === "number") {
                if (++index > sequence.length) return false;
            }
            if (index !== 2) return false;
            let reads = 0;
            const obj = { get key() { ++reads; return 42; } };
            for (let i = 0; typeof i === "number"; i = null) {
                if ("number" != typeof obj.key) return false;
            }
            try { typeof x === "undefined"; let x; return false; } catch (e) {
                if (!(e instanceof ReferenceError)) return false;
            }
            const throwing = { get value() { throw 17; } };
            try { "number" == typeof throwing.value; return false; } catch (e) {
                if (e !== 17) return false;
            }
            let converted = 0;
            const stringObject = { toString() { ++converted; return "number"; } };
            if (!(typeof obj.key == stringObject) || converted !== 1) return false;
            with ({ absentTypeofTest: 1 }) {
                if (typeof absentTypeofTest !== "number") return false;
            }
            return reads === 2 && typeof absentTypeofTest === "undefined";
        })()
    )JS";
    auto context = ContextRef::create(g_instance.get());
    EXPECT_EQ(evalScript(context.get(), StringRef::createFromASCII(source), StringRef::createFromASCII("typeof-test.js"), false), "true");
}

TEST(Evaluator, TypeOfLazyGlobal)
{
    auto context = ContextRef::create(g_instance.get());
    const char source[] = "Object.prototype.Temporal = 1;"
                          "typeof Temporal === typeof globalThis.Temporal;";
    EXPECT_EQ(evalScript(context.get(), StringRef::createFromASCII(source), StringRef::createFromASCII("typeof-temporal.js"), false), "true");
}

TEST(Evaluator, StringComputedPropertyConvertsObjectKeyOnce)
{
    const char source[] = R"JS(
        (() => {
            const text = "abcd";
            const marker = Symbol();
            Object.defineProperty(String.prototype, marker, {
                get() { "use strict"; return this; }
            });

            for (const receiver of [text, new String(text)]) {
                let calls = 0;
                const lengthKey = { toString() { return ++calls === 1 ? "length" : "0"; } };
                if (receiver[lengthKey] !== 4 || calls !== 1) return false;

                calls = 0;
                const missingKey = { toString() { return ++calls === 1 ? "99" : "0"; } };
                if (receiver[missingKey] !== undefined || calls !== 1) return false;

                calls = 0;
                const symbolKey = { [Symbol.toPrimitive](hint) {
                    if (hint !== "string") throw new Error(hint);
                    ++calls;
                    return marker;
                } };
                if (receiver[symbolKey] !== receiver || calls !== 1) return false;
            }

            const reentrantKey = { toString() {
                const innerKey = 0;
                if ("x"[innerKey] !== "x") throw new Error("inner read");
                return "0";
            } };
            if (text[reentrantKey] !== "a") return false;

            let conversions = 0;
            const indexKey = { toString() { ++conversions; return "0"; } };
            if ([42][indexKey] !== 42 || conversions !== 1) return false;

            for (const receiver of [null, undefined]) {
                try {
                    void receiver[indexKey];
                    return false;
                } catch (error) {
                    if (!(error instanceof TypeError) || conversions !== 1) return false;
                }
            }
            return true;
        })()
    )JS";
    auto context = ContextRef::create(g_instance.get());
    EXPECT_EQ(evalScript(context.get(), StringRef::createFromASCII(source), StringRef::createFromASCII("issue-1837.js"), false), "true");
}

TEST(Evaluator, DynamicImportFromIndirectEval)
{
    auto context = ContextRef::create(g_instance.get());
    const char source[] = R"JS(
        var importRejected = false;
        (0, eval)("import('./missing-indirect-eval-module.js')").then(
            () => {}, error => { importRejected = error instanceof Error; });
    )JS";
    auto* filename = StringRef::createFromASCII("indirect-eval-import.js");
    evalScript(context.get(), StringRef::createFromASCII(source), filename, false);
    EXPECT_EQ(evalScript(context.get(), StringRef::createFromASCII("importRejected"), filename, false), "true");
}

TEST(Evaluator, HostFinalizesImportMeta)
{
    auto context = ContextRef::create(g_instance.get());
    const char source[] = R"JS(
        globalThis.hostImportMetaResult = import.meta.hostValue === 42
            && import.meta.url.endsWith("testapi.cpp");
    )JS";
    auto* filename = StringRef::createFromASCII(__FILE__);
    evalScript(context.get(), StringRef::createFromASCII(source), filename, true);
    EXPECT_EQ(evalScript(context.get(), StringRef::createFromASCII("hostImportMetaResult"), StringRef::createFromASCII("verify.js"), false), "true");
}

TEST(Evaluator, ScriptHostDefinedData)
{
    auto context = ContextRef::create(g_instance.get());
    auto result = Evaluator::execute(context.get(), [](ExecutionStateRef* state) -> ValueRef* {
        EXPECT_FALSE(state->resolveOuterScript());
        auto* context = state->context();
        auto name = StringRef::createFromASCII("activeScriptData");
        FunctionObjectRef::NativeFunctionInfo info(AtomicStringRef::create(context, name), [](ExecutionStateRef* state, ValueRef*, size_t, ValueRef**, bool) -> ValueRef* {
                auto script = state->resolveOuterScript();
                return script && script->hostDefinedData()
                    ? static_cast<ValueRef*>(script->hostDefinedData())
                    : ValueRef::createUndefined(); }, 0, true, false);
        context->globalObject()->defineDataProperty(state, name, FunctionObjectRef::create(state, info), true, true, true);
        auto* source = StringRef::createFromASCII(R"JS(
            (function() { return activeScriptData().sentinel; })()
                + Function("return activeScriptData().sentinel")()
                + (0, eval)("activeScriptData().sentinel")
        )JS");
        auto script = context->scriptParser()->initializeScript(source, StringRef::emptyString()).script.value();
        EXPECT_EQ(script->hostDefinedData(), nullptr);
        auto data = ObjectRef::create(state);
        data->defineDataProperty(state, StringRef::createFromASCII("sentinel"), ValueRef::create(42), true, true, true);
        script->setHostDefinedData(data);
        Memory::gc();
        return script->execute(state);
    });
    ASSERT_TRUE(result.isSuccessful());
    EXPECT_EQ(result.result->asInt32(), 126);
}

TEST(Evaluator, MathPowNegativeSubnormalBase)
{
    const char source[] = R"JS(
        Number.isNaN(Math.pow(-4e-309, 0.5))
            && Number.isNaN(Math.pow(-Number.MIN_VALUE, -0.5))
            && Object.is(Math.pow(-0, 0.5), 0)
            && Math.pow(-0, -0.5) === Infinity
    )JS";
    auto context = ContextRef::create(g_instance.get());
    EXPECT_EQ(evalScript(context.get(), StringRef::createFromASCII(source), StringRef::createFromASCII("issue-1821.js"), false), "true");
}

#if defined(ENABLE_INTL_SEGMENTER) && defined(ENABLE_INTL_DURATIONFORMAT)
TEST(Evaluator, IntlSegmenterAndDurationFormatRejectPrimitiveOptions)
{
#if defined(ENABLE_RUNTIME_ICU_BINDER)
    UVersionInfo version;
    RuntimeICUBinder::ICU::instance().u_getVersion(version);
    if (version[0] < 69) {
        GTEST_SKIP() << "Intl.Segmenter requires ICU 69 or later";
    }
#endif
    const char source[] = R"JS(
        (() => {
            const cases = [
                [Intl.Segmenter, "granularity", "grapheme", "word"],
                [Intl.DurationFormat, "style", "short", "long"]
            ];
            for (const [Constructor, key, defaultValue, setting] of cases) {
                for (const options of [null, true, 7, "word", Symbol(), 1n]) {
                    try {
                        new Constructor("en", options);
                        return false;
                    } catch (error) {
                        if (!(error instanceof TypeError)) return false;
                    }
                }
                if (new Constructor("en", undefined).resolvedOptions()[key] !== defaultValue
                    || new Constructor("en", { [key]: setting }).resolvedOptions()[key] !== setting) {
                    return false;
                }
            }
            return true;
        })()
    )JS";
    auto context = ContextRef::create(g_instance.get());
    EXPECT_EQ(evalScript(context.get(), StringRef::createFromASCII(source), StringRef::createFromASCII("issue-1873.js"), false), "true");
}
#endif

TEST(Evaluator, BigIntComparisonTrimsStrings)
{
    const char source[] = R"JS(
        " 5 " == 5n && 5n == "\t5\n"
            && " 16 " > 0n && 0n < "\u00a016\u2029"
            && " 16 " >= 16n && 16n <= " 16 "
            && "" == 0n && "\t\uFEFF " == 0n && "0x10 " == 16n
            && !(" 1 6 " >= 0n) && !(" 1\u00a06 " == 16n)
            && !(" inf " > 0n) && !("-inf " < 0n)
            && BigInt("\t 16\n") === 16n
            && BigInt("\u00a00x10\u2029") === 16n
            && BigInt("\t\uFEFF ") === 0n
    )JS";
    auto context = ContextRef::create(g_instance.get());
    EXPECT_EQ(evalScript(context.get(), StringRef::createFromASCII(source), StringRef::createFromASCII("issue-1823.js"), false), "true");
}

TEST(Evaluator, ArrayJoinReadsIndicesInOrder)
{
    const char source[] = R"JS(
        (() => {
            let reads = 0;
            const array = [undefined];
            Object.defineProperty(array, 1, { get() { return "v" + ++reads; } });
            if (array.join("-") !== "-v1" || reads !== 1) return false;

            const order = [];
            const prototype = {
                get 1() { order.push(1); this[3] = "end"; },
                get 2() { order.push(2); return "middle"; }
            };
            const arrayLike = Object.create(prototype);
            arrayLike.length = 4;
            if (Array.prototype.join.call(arrayLike, "/") !== "//middle/end"
                || order.join() !== "1,2") return false;

            const proxyReads = [];
            const proxy = new Proxy({ length: 3, 2: "last" }, {
                get(target, key) {
                    proxyReads.push(key);
                    return target[key];
                }
            });
            return Array.prototype.join.call(proxy, "-") === "--last"
                && proxyReads.join() === "length,0,1,2"
                && Array.prototype.join.call({ length: 100000, 99999: "last" }, "") === "last";
        })()
    )JS";
    auto context = ContextRef::create(g_instance.get());
    EXPECT_EQ(evalScript(context.get(), StringRef::createFromASCII(source), StringRef::createFromASCII("issue-1829.js"), false), "true");
}

TEST(Evaluator, BigIntConvertsNumbersAtInt64Limits)
{
    const char source[] = R"JS(
        BigInt(2 ** 63) === 9223372036854775808n
            && BigInt(2 ** 63 - 1024) === 9223372036854774784n
            && BigInt(-(2 ** 63)) === -9223372036854775808n
            && BigInt(-(2 ** 63) - 2048) === -9223372036854777856n
    )JS";
    auto context = ContextRef::create(g_instance.get());
    EXPECT_EQ(evalScript(context.get(), StringRef::createFromASCII(source), StringRef::createFromASCII("issue-1831.js"), false), "true");
}

TEST(Evaluator, MathPowPreservesSignsForLargeExponents)
{
    const char source[] = R"JS(
        Math.pow(-0, -2147483649) === -Infinity
            && Object.is(Math.pow(-0, 2147483649), -0)
            && Math.pow(-Infinity, 2147483649) === -Infinity
            && Object.is(Math.pow(-Infinity, -2147483649), -0)
            && Math.pow(-0, -2147483648) === Infinity
            && Math.pow(-0, -2147483650) === Infinity
            && Math.pow(-0, -9007199254740991) === -Infinity
            && Object.is(Math.pow(-0, 9007199254740992), 0)
    )JS";
    auto context = ContextRef::create(g_instance.get());
    EXPECT_EQ(evalScript(context.get(), StringRef::createFromASCII(source), StringRef::createFromASCII("issue-1836.js"), false), "true");
}

TEST(Evaluator, ObjectPropertyNameInferencePreservesExplicitNames)
{
    const char source[] = R"JS(
        (() => {
            const symbol = Symbol("symbol");
            const computed = "method";
            const obj = {
                ["a"]: function named() {},
                ["b"]: function* generator() {},
                ["c"]: async function asyncName() {},
                ["d"]: async function* asyncGenerator() {},
                ["e"]: class NamedClass {},
                "quoted": function explicit() {},
                [symbol]: () => {},
                [computed]() {},
                ["anonymousFunction"]: function() {},
                ["anonymousClass"]: class {}
            };
            return obj.a.name === "named" && obj.b.name === "generator"
                && obj.c.name === "asyncName" && obj.d.name === "asyncGenerator"
                && obj.e.name === "NamedClass" && obj.quoted.name === "explicit"
                && obj[symbol].name === "[symbol]" && obj.method.name === "method"
                && obj.anonymousFunction.name === "anonymousFunction"
                && obj.anonymousClass.name === "anonymousClass";
        })()
    )JS";
    auto context = ContextRef::create(g_instance.get());
    EXPECT_EQ(evalScript(context.get(), StringRef::createFromASCII(source), StringRef::createFromASCII("issue-1838.js"), false), "true");
}

TEST(Evaluator, StrictAssignmentErrorsSkipObservableLookups)
{
    const char source[] = R"JS(
        (() => {
            "use strict";
            let sets = 0;
            const unexpected = () => { throw new Error("unexpected lookup"); };
            const traps = {
                set() { ++sets; return false; },
                getPrototypeOf: unexpected,
                getOwnPropertyDescriptor: unexpected
            };
            const proxy = new Proxy({}, traps);
            const inherited = Object.create(proxy);
            Object.defineProperty(inherited, "x", { value: 1 });

            const accessor = Object.create({ get constructor() { return unexpected(); } });
            Object.defineProperty(accessor, "x", { get() { return 1; } });

            class Named {}
            Object.defineProperty(Named, "name", { get: unexpected });
            const instance = new Named();
            Object.defineProperty(instance, "x", { value: 1 });

            const child = { __proto__: proxy, write() { super.x = 2; } };
            const key = "x";
            function throwsTypeError(write) {
                try { write(); } catch (error) { return error instanceof TypeError; }
                return false;
            }

            return throwsTypeError(() => { proxy.x = 2; })
                && throwsTypeError(() => { proxy[key] = 2; })
                && throwsTypeError(() => { inherited.x = 2; })
                && throwsTypeError(() => { accessor.x = 2; })
                && throwsTypeError(() => { instance.x = 2; })
                && throwsTypeError(() => child.write())
                && sets === 3;
        })()
    )JS";
    auto context = ContextRef::create(g_instance.get());
    EXPECT_EQ(evalScript(context.get(), StringRef::createFromASCII(source), StringRef::createFromASCII("issue-1840.js"), false), "true");
}

TEST(Evaluator, MapPrototypeHasNoMapData)
{
    const char source[] = R"JS(
        (() => {
            const prototype = Map.prototype;
            const sizeGetter = Object.getOwnPropertyDescriptor(prototype, "size").get;
            const map = new Map([["key", 1]]);
            class DerivedMap extends Map {}
            const derived = new DerivedMap();
            derived.set("derived", 2);

            for (const usePrototype of [
                () => prototype.size,
                () => sizeGetter.call(prototype),
                () => prototype.get("key"),
                () => prototype.has("key"),
                () => prototype.set("key", 1),
                () => prototype.entries()
            ]) {
                try { usePrototype(); } catch (error) {
                    if (error instanceof TypeError) continue;
                }
                return false;
            }

            return Object.getPrototypeOf(prototype) === Object.prototype
                && Object.getPrototypeOf(map) === prototype
                && sizeGetter.call(map) === 1 && map.get("key") === 1
                && derived.size === 1 && derived.get("derived") === 2;
        })()
    )JS";
    auto context = ContextRef::create(g_instance.get());
    EXPECT_EQ(evalScript(context.get(), StringRef::createFromASCII(source), StringRef::createFromASCII("issue-1841.js"), false), "true");
}

TEST(Evaluator, DataViewPrototypeHasNoViewInternals)
{
    const char source[] = R"JS(
        (() => {
            const prototype = DataView.prototype;
            const buffer = new ArrayBuffer(8);
            const view = new DataView(buffer, 2, 4);
            if (ArrayBuffer.isView(prototype) || !ArrayBuffer.isView(view)) return false;
            if (Object.getPrototypeOf(prototype) !== Object.prototype
                || Object.getPrototypeOf(view) !== prototype
                || Object.prototype.toString.call(prototype) !== "[object DataView]") return false;
            if (view.buffer !== buffer || view.byteOffset !== 2 || view.byteLength !== 4) return false;

            for (const read of [
                () => prototype.buffer,
                () => prototype.byteOffset,
                () => prototype.byteLength,
                () => prototype.getInt8(0)
            ]) {
                try { read(); } catch (error) {
                    if (error instanceof TypeError) continue;
                }
                return false;
            }
            return true;
        })()
    )JS";
    auto context = ContextRef::create(g_instance.get());
    EXPECT_EQ(evalScript(context.get(), StringRef::createFromASCII(source), StringRef::createFromASCII("issue-1822.js"), false), "true");
}

TEST(Evaluator, BufferViewConstructorsRespectFixedAndAutomaticLengths)
{
    const char source[] = R"JS(
        (() => {
            let length;
            class Words extends Uint16Array {
                constructor(...args) {
                    super(...args);
                    length = args[2];
                }
            }
            new Words(new ArrayBuffer(8)).subarray(1);
            if (length !== 3) return false;

            const buffer = new ArrayBuffer(8, { maxByteLength: 16 });
            const tracking = new DataView(buffer, 2, undefined);
            const fixed = new DataView(buffer, 2, 6);
            buffer.resize(12);
            return tracking.byteLength === 10 && fixed.byteLength === 6;
        })()
    )JS";
    auto context = ContextRef::create(g_instance.get());
    EXPECT_EQ(evalScript(context.get(), StringRef::createFromASCII(source), StringRef::createFromASCII("view-length.js"), false), "true");
}

TEST(Evaluator, TrackingTypedArraysCountOnlyWholeElements)
{
    const char source[] = R"JS(
        (() => {
            const buffer = new ArrayBuffer(30, { maxByteLength: 69 });
            const existing = new Int16Array(buffer);
            buffer.resize(19);

            const tracking = new Int16Array(buffer);
            const offset = new Int32Array(buffer, 4);
            const fixed = new Int16Array(buffer, 2, 3);
            if (existing.length !== 9 || existing.byteLength !== 18
                || tracking.length !== 9 || tracking.byteLength !== 18
                || offset.length !== 3 || offset.byteLength !== 12
                || offset.byteOffset !== 4) return false;

            buffer.resize(7);
            if (tracking.length !== 3 || tracking.byteLength !== 6
                || offset.length !== 0 || offset.byteLength !== 0
                || fixed.byteLength !== 0) return false;

            buffer.resize(21);
            return tracking.length === 10 && tracking.byteLength === 20
                && offset.length === 4 && offset.byteLength === 16
                && fixed.length === 3 && fixed.byteLength === 6;
        })()
    )JS";
    auto context = ContextRef::create(g_instance.get());
    EXPECT_EQ(evalScript(context.get(), StringRef::createFromASCII(source), StringRef::createFromASCII("issue-1825.js"), false), "true");
}

TEST(Evaluator, JSONParsePreservesSurrogateCodeUnits)
{
    const char source[] = R"JS(
        (() => {
            const parseWithReviver = source => JSON.parse(source, (key, value) => value);
            for (const parse of [JSON.parse, parseWithReviver]) {
                if (parse('"\\ud800"') !== "\ud800"
                    || parse('"\\udc00"') !== "\udc00"
                    || parse('"\\ud800\\u0041\\udfff"') !== "\ud800A\udfff"
                    || parse('"\\ud83d\\ude00"') !== "\ud83d\ude00"
                    || parse('"\u0100\\ud800\\n"') !== "\u0100\ud800\n"
                    || parse('{"\\ud800":"\\udc00"}')["\ud800"] !== "\udc00") return false;
                try { parse('"\\ud800\\u00xz"'); } catch (error) {
                    if (error instanceof SyntaxError) continue;
                }
                return false;
            }
            return true;
        })()
    )JS";
    auto context = ContextRef::create(g_instance.get());
    EXPECT_EQ(evalScript(context.get(), StringRef::createFromASCII(source), StringRef::createFromASCII("issue-1826.js"), false), "true");
}

TEST(Evaluator, TemplateSubstitutionsConvertInEvaluationOrder)
{
    const char source[] = R"JS(
        (() => {
            const log = [];
            function sub(name) {
                log.push("eval " + name);
                return { toString() { log.push("convert " + name); return name; } };
            }
            if (`${sub("a")}-${sub("b")}` !== "a-b"
                || log.join(",") !== "eval a,convert a,eval b,convert b") return false;

            log.length = 0;
            if (`${sub("a")}${sub("b")}${sub("c")}${sub("d")}${sub("e")}` !== "abcde"
                || log.join(",") !== "eval a,convert a,eval b,convert b,eval c,convert c,eval d,convert d,eval e,convert e") return false;

            const stop = new Error("stop");
            log.length = 0;
            function fail() { throw stop; }
            try {
                void `${sub("a")}${fail()}`;
                return false;
            } catch (error) {
                if (error !== stop || log.join(",") !== "eval a,convert a") return false;
            }

            log.length = 0;
            try {
                void `${{ toString: fail }}${sub("later")}`;
                return false;
            } catch (error) {
                if (error !== stop || log.length !== 0) return false;
            }

            try {
                void `${Symbol()}${sub("later")}`;
                return false;
            } catch (error) {
                if (!(error instanceof TypeError) || log.length !== 0) return false;
            }

            const unconverted = { toString: fail };
            function tag(strings, value) { return value; }
            return tag`${unconverted}` === unconverted && `${1.25}/${123456}` === "1.25/123456";
        })()
    )JS";
    auto context = ContextRef::create(g_instance.get());
    EXPECT_EQ(evalScript(context.get(), StringRef::createFromASCII(source), StringRef::createFromASCII("issue-1848.js"), false), "true");
}

TEST(Evaluator, ArrayEnumerationKeepsNonIndexStringsInOrder)
{
    const char source[] = R"JS(
        (() => {
            function keysOf(object) {
                const keys = [];
                for (const key in object) keys.push(key);
                return keys.join(",");
            }

            const array = [];
            array[31] = 2;
            array[0] = 1;
            array.y = 4;
            array[4294967295] = 5;
            array.c = 6;
            if (keysOf(array) !== "0,31,y,4294967295,c") return false;

            array[4294967294] = 3;
            array["4294967296"] = 7;
            array["01"] = 8;
            const expected = "0,31,4294967294,y,4294967295,c,4294967296,01";
            if (keysOf(array) !== expected || Object.keys(array).join(",") !== expected) return false;

            const reads = [];
            const source = [];
            for (const key of ["first", "4294967295", "last", "0"]) {
                Object.defineProperty(source, key, {
                    enumerable: true,
                    get() { reads.push(key); return key; }
                });
            }
            const { ...rest } = source;
            if (reads.join(",") !== "0,first,4294967295,last") return false;
            return rest[4294967295] === "4294967295";
        })()
    )JS";
    auto context = ContextRef::create(g_instance.get());
    EXPECT_EQ(evalScript(context.get(), StringRef::createFromASCII(source), StringRef::createFromASCII("issue-1854.js"), false), "true");
}

TEST(Evaluator, StringWrapperToNumberUsesPrimitiveConversion)
{
    const char source[] = R"JS(
        (() => {
            const wrapper = new String("5");
            let calls = 0;
            wrapper.valueOf = function () { ++calls; return this === wrapper ? 6 : 0; };
            if (+wrapper !== 6 || Math.abs(wrapper) !== 6 || calls !== 2) return false;
            if (+new String(" 8 ") !== 8 || +" 8 " !== 8) return false;

            String.prototype[Symbol.toPrimitive] = function (hint) {
                ++calls;
                if (hint !== "number" || this !== wrapper) throw new Error("wrong conversion");
                return "-9";
            };
            if (+wrapper !== -9 || Math.abs(wrapper) !== 9 || calls !== 4) return false;

            const stop = new Error("stop");
            wrapper[Symbol.toPrimitive] = () => { throw stop; };
            try { Math.abs(wrapper); } catch (error) {
                return error === stop;
            }
            return false;
        })()
    )JS";
    auto context = ContextRef::create(g_instance.get());
    EXPECT_EQ(evalScript(context.get(), StringRef::createFromASCII(source), StringRef::createFromASCII("issue-1856.js"), false), "true");
}

#if defined(ESCARGOT_TEST_V8_COMPAT)
template <size_t Index>
struct V8CppSpace final : cppgc::CustomSpace<V8CppSpace<Index>> {
    static constexpr cppgc::CustomSpaceIndex kSpaceIndex = Index;
};

template <size_t Index>
struct V8CppPayload final : cppgc::GarbageCollected<V8CppPayload<Index>> {
    char bytes[32 + Index * 16]{};
    void Trace(cppgc::Visitor*) const {}
};

template <size_t Index>
struct cppgc::SpaceTrait<V8CppPayload<Index>> {
    using Space = V8CppSpace<Index>;
};

struct V8CppTrailing final : cppgc::GarbageCollected<V8CppTrailing> {
    V8CppTrailing(v8::CppHeap& heap, size_t length)
        : heap(heap)
        , length(length)
    {
    }
    uint8_t* bytes() { return reinterpret_cast<uint8_t*>(this + 1); }
    void Trace(cppgc::Visitor*) const {}
    v8::CppHeap& heap;
    size_t length;
    int initialized = 0;
};

template <>
struct cppgc::PostConstructionCallbackTrait<V8CppTrailing> {
    static void Call(V8CppTrailing* object)
    {
        auto stats = object->heap.CollectStatistics(cppgc::HeapStatistics::kBrief);
        EXPECT_EQ(stats.used_size_bytes, sizeof(V8CppTrailing) + object->length);
        ++object->initialized;
        std::memset(object->bytes(), 73, object->length);
    }
};

struct V8CppContainer final : cppgc::GarbageCollected<V8CppContainer> {
    cppgc::Member<V8CppTrailing> item;
    void Trace(cppgc::Visitor* visitor) const { visitor->Trace(item); }
};

template <>
class cppgc::MakeGarbageCollectedTrait<V8CppContainer> : public cppgc::MakeGarbageCollectedTraitBase<V8CppContainer> {
public:
    static V8CppContainer* Call(cppgc::AllocationHandle& handle, v8::CppHeap& heap, size_t length)
    {
        auto* object = ::new (Allocate(handle, sizeof(V8CppContainer))) V8CppContainer();
        object->item = cppgc::MakeGarbageCollected<V8CppTrailing>(handle, cppgc::AdditionalBytes(length), heap, length);
        MarkObjectAsFullyConstructed(object);
        return object;
    }
};

namespace {

class V8Compat : public testing::Test {
protected:
    class RecordingAllocator final : public v8::ArrayBuffer::Allocator {
    public:
        void* Allocate(size_t length) override
        {
            ++allocations;
            return m_delegate->Allocate(length);
        }
        void* AllocateUninitialized(size_t length) override
        {
            ++allocations;
            return m_delegate->AllocateUninitialized(length);
        }
        void Free(void* data, size_t length) override
        {
            m_delegate->Free(data, length);
            ++frees;
        }
        size_t allocations = 0;
        size_t frees = 0;

    private:
        std::unique_ptr<v8::ArrayBuffer::Allocator> m_delegate{
            v8::ArrayBuffer::Allocator::NewDefaultAllocator()
        };
    };

    struct DisposeIsolate {
        void operator()(v8::Isolate* isolate) const { isolate->Dispose(); }
    };

    void SetUp() override
    {
        m_allocator = std::make_shared<RecordingAllocator>();
        v8::Isolate::CreateParams params;
        params.array_buffer_allocator_shared = m_allocator;
        m_isolate.reset(v8::Isolate::New(params));
        m_isolateScope.reset(new v8::Isolate::Scope(isolate()));
        m_handles.emplace(isolate());
        context = v8::Context::New(isolate());
        m_contextScope.reset(new v8::Context::Scope(context));
    }

    v8::Isolate* isolate() const { return m_isolate.get(); }
    v8::Local<v8::String> str(const char* text) const
    {
        return v8::String::NewFromUtf8(isolate(), text).ToLocalChecked();
    }
    v8::MaybeLocal<v8::Value> run(const char* text, v8::Local<v8::Context> target) const
    {
        v8::Local<v8::Script> script;
        if (!v8::Script::Compile(target, str(text)).ToLocal(&script)) {
            return {};
        }
        return script->Run(target);
    }
    v8::Local<v8::Value> eval(const char* text) const
    {
        v8::Local<v8::Value> value;
        if (!run(text, context).ToLocal(&value)) {
            ADD_FAILURE() << "Unexpected JavaScript exception: " << text;
            return v8::Undefined(isolate());
        }
        return value;
    }
    std::string text(v8::Local<v8::Value> value) const
    {
        v8::String::Utf8Value utf8(isolate(), value);
        return *utf8 ? std::string(*utf8, utf8.length()) : std::string();
    }
    void expose(const char* name, v8::Local<v8::Value> value) const
    {
        ASSERT_TRUE(context->Global()->Set(context, str(name), value).FromMaybe(false));
    }

    std::shared_ptr<RecordingAllocator> m_allocator;
    std::unique_ptr<v8::Isolate, DisposeIsolate> m_isolate;
    std::unique_ptr<v8::Isolate::Scope> m_isolateScope;
    std::optional<v8::HandleScope> m_handles;
    v8::Local<v8::Context> context;
    std::unique_ptr<v8::Context::Scope> m_contextScope;
};

TEST_F(V8Compat, PrimitiveCastsAcceptTheSelectedHandleType)
{
#if defined(ESCARGOT_V8_COMPAT_COBALT)
    using Input = v8::Local<v8::Value>;
#else
    using Input = v8::Local<v8::Data>;
#endif
    Input string = str("cast");
    Input symbol = v8::Symbol::New(isolate(), str("name"));
    Input integer = v8::Integer::New(isolate(), 42);
    Input big = v8::BigInt::New(isolate(), -41);
    Input boolean = v8::True(isolate());
    EXPECT_TRUE(v8::Name::Cast(*string)->IsString());
    EXPECT_EQ(v8::String::Cast(*string)->Length(), 4);
    EXPECT_EQ(text(v8::Symbol::Cast(*symbol)->Description(isolate())), "name");
    EXPECT_EQ(v8::Number::Cast(*integer)->Value(), 42);
    EXPECT_EQ(v8::Integer::Cast(*integer)->Value(), 42);
    EXPECT_EQ(v8::Int32::Cast(*integer)->Value(), 42);
    EXPECT_EQ(v8::Uint32::Cast(*integer)->Value(), 42u);
    EXPECT_EQ(v8::BigInt::Cast(*big)->Int64Value(), -41);
    EXPECT_TRUE(v8::Boolean::Cast(*boolean)->Value());
}

TEST_F(V8Compat, EmptyAndMaybeHandles)
{
    v8::Local<v8::Object> empty;
    v8::Local<v8::Value> converted(empty);
    EXPECT_TRUE(converted.IsEmpty());
    EXPECT_TRUE(converted.As<v8::Object>().IsEmpty());
    EXPECT_TRUE(v8::Local<v8::Value>::Cast(empty).IsEmpty());
    EXPECT_TRUE(converted == empty);
    auto object = v8::Object::New(isolate());
    EXPECT_TRUE(object != empty);
    v8::MaybeLocal<v8::Object> nothing;
    auto output = object;
    EXPECT_FALSE(nothing.ToLocal(&output));
    EXPECT_TRUE(output.IsEmpty());
    v8::MaybeLocal<v8::Object> just(object);
    EXPECT_TRUE(just.ToLocal(&output));
    EXPECT_TRUE(output == object);
    int number = 7;
    EXPECT_FALSE(v8::Nothing<int>().To(&number));
    EXPECT_EQ(number, 7);
    EXPECT_EQ(v8::Nothing<int>().FromMaybe(11), 11);
    EXPECT_TRUE(v8::Just(42).To(&number));
    EXPECT_EQ(number, 42);
}

TEST_F(V8Compat, PersistentHandlesOutliveLocalScopeAndMove)
{
    v8::Global<v8::Object> persistent;
    {
        v8::HandleScope inner(isolate());
        auto object = v8::Object::New(isolate());
        ASSERT_TRUE(object->Set(context, str("answer"), v8::Integer::New(isolate(), 42)).FromMaybe(false));
        persistent.Reset(isolate(), object);
        EXPECT_TRUE(persistent.Get(isolate()) == object);
    }
    // Force an existing collector cycle without changing collector behavior.
    isolate()->LowMemoryNotification();
    v8::Global<v8::Object> moved(std::move(persistent));
    EXPECT_TRUE(persistent.IsEmpty());
    auto object = v8::Local<v8::Object>::New(isolate(), moved);
    ASSERT_FALSE(object.IsEmpty());
    EXPECT_EQ(object->Get(context, str("answer")).ToLocalChecked()->Int32Value(context).FromJust(), 42);
    v8::Global<v8::Object> assigned(isolate(), v8::Object::New(isolate()));
    assigned = std::move(moved);
    EXPECT_TRUE(moved.IsEmpty());
    EXPECT_TRUE(assigned.Get(isolate()) == object);
    assigned.Reset();
    EXPECT_TRUE(assigned.Get(isolate()).IsEmpty());
}

TEST_F(V8Compat, NestedEscapePreservesObject)
{
    auto create = [&]() {
        v8::EscapableHandleScope outer(isolate());
        v8::Local<v8::Object> object;
        {
            v8::EscapableHandleScope inner(isolate());
            object = v8::Object::New(isolate());
            EXPECT_TRUE(object->Set(context, str("answer"), v8::Integer::New(isolate(), 42)).FromMaybe(false));
            object = inner.Escape(object);
        }
        return outer.Escape(object);
    };
    auto object = create();
    isolate()->LowMemoryNotification();
    EXPECT_EQ(object->Get(context, str("answer")).ToLocalChecked()->Int32Value(context).FromJust(), 42);
}

TEST_F(V8Compat, PersistentCopiesResetIndependentlyAndCompareEmptyHandles)
{
    v8::Global<v8::Object> first;
    v8::Global<v8::Object> second;
    v8::Local<v8::Object> empty;
    EXPECT_TRUE(first == empty);
    {
        v8::HandleScope inner(isolate());
        auto object = v8::Object::New(isolate());
        ASSERT_TRUE(object->Set(context, str("answer"), v8::Integer::New(isolate(), 42)).FromJust());
        first.Reset(isolate(), object);
        v8::Global<v8::Object> copy(isolate(), first);
        second.Reset(isolate(), copy);
        second.Reset(isolate(), second);
        copy.Reset();
        EXPECT_TRUE(first == object);
        first.Reset();
        EXPECT_TRUE(first == empty);
        EXPECT_TRUE(second == object);
    }
    isolate()->LowMemoryNotification();
    auto object = second.Get(isolate());
    EXPECT_EQ(object->Get(context, str("answer")).ToLocalChecked()->Int32Value(context).FromJust(), 42);
    second.Reset(isolate(), empty);
    EXPECT_TRUE(second.IsEmpty());
    EXPECT_TRUE(second == empty);
    EXPECT_TRUE(first == empty);
}

TEST_F(V8Compat, LargeApiStringsKeepTheirEncodingAfterCollection)
{
    const int tooLong = v8::String::kMaxLength + 1;
    auto type = v8::NewStringType::kNormal;
    EXPECT_TRUE(v8::String::NewFromUtf8(isolate(), "x", type, tooLong).IsEmpty());
    uint8_t single[] = { 'x' };
    EXPECT_TRUE(v8::String::NewFromOneByte(isolate(), single, type, tooLong).IsEmpty());
    uint16_t wide[] = { 'x' };
    EXPECT_TRUE(v8::String::NewFromTwoByte(isolate(), wide, type, tooLong).IsEmpty());

    std::string expected(256 * 1024, 'a');
    expected[1024] = '\0';
    expected += "\xc3\xa9\xf0\x9f\x98\x80";
    auto utf8 = v8::String::NewFromUtf8(isolate(), expected.data(),
                                        v8::NewStringType::kNormal, static_cast<int>(expected.size()))
                    .ToLocalChecked();
    std::vector<uint8_t> latin1(256 * 1024, 'b');
    latin1[2048] = 0;
    latin1.back() = 0xe9;
    auto oneByte = v8::String::NewFromOneByte(isolate(), latin1.data(),
                                              v8::NewStringType::kNormal, static_cast<int>(latin1.size()))
                       .ToLocalChecked();
    isolate()->LowMemoryNotification();
    v8::String::Utf8Value utf8Result(isolate(), utf8);
    ASSERT_NE(*utf8Result, nullptr);
    EXPECT_EQ(std::string(*utf8Result, utf8Result.length()), expected);
    v8::String::Utf8Value latin1Result(isolate(), oneByte);
    std::string latin1Expected(latin1.begin(), latin1.end() - 1);
    latin1Expected += "\xc3\xa9";
    ASSERT_NE(*latin1Result, nullptr);
    EXPECT_EQ(std::string(*latin1Result, latin1Result.length()), latin1Expected);
}

TEST_F(V8Compat, ContextProvidesConsoleWithoutADelegate)
{
    EXPECT_TRUE(eval(R"JS((function () {
        var descriptor = Object.getOwnPropertyDescriptor(globalThis, 'console');
        if (!descriptor || descriptor.enumerable || !descriptor.writable || !descriptor.configurable)
            return false;
        var argument = { toString: function () { throw new Error('must not format'); } };
        var child = console.context('worker');
        var methods = ['debug', 'error', 'info', 'log', 'warn', 'dir', 'dirxml',
            'table', 'trace', 'group', 'groupCollapsed', 'groupEnd', 'clear',
            'count', 'countReset', 'assert', 'profile', 'profileEnd', 'time',
            'timeLog', 'timeEnd', 'timeStamp'];
        return methods.every(function (name) {
            return typeof console[name] === 'function'
                && console[name](false, argument) === undefined
                && child[name](argument) === undefined;
        });
    })())JS")
                    ->BooleanValue(isolate()));
}

TEST_F(V8Compat, LocalCopySurvivesPersistentReset)
{
    v8::Global<v8::Object> persistent;
    {
        v8::HandleScope inner(isolate());
        auto object = v8::Object::New(isolate());
        ASSERT_TRUE(object->Set(context, str("answer"), v8::Integer::New(isolate(), 42)).FromJust());
        persistent.Reset(isolate(), object);
    }
    auto local = v8::Local<v8::Object>::New(isolate(), persistent);
    persistent.Reset();
    isolate()->LowMemoryNotification();
    ASSERT_FALSE(local.IsEmpty());
    EXPECT_EQ(local->Get(context, str("answer")).ToLocalChecked()->Int32Value(context).FromJust(), 42);
}

TEST_F(V8Compat, LocalValuesSurviveScopeGrowthCollectionAndNestedEscape)
{
    auto* iso = isolate();
    auto key = str("number");
    auto* profiler = iso->GetHeapProfiler();
    auto baseline = v8::HandleScope::NumberOfHandles(iso);
    v8::Local<v8::Object> escaped;
    v8::Global<v8::Object> saved;
    {
        v8::EscapableHandleScope inner(iso);
        std::vector<v8::Local<v8::Object>> objects;
        for (int i = 0; i < 257; ++i) {
            auto value = v8::Object::New(iso);
            value->Set(context, key, v8::Integer::New(iso, i)).Check();
            objects.push_back(value);
        }
        saved.Reset(iso, objects.back());
        {
            v8::HandleScope nested(iso);
            ASSERT_TRUE(profiler->TakeHeapSnapshot());
            EXPECT_NE(0u, profiler->GetObjectId(objects[17]));
            EXPECT_NE(0u, profiler->GetObjectId(objects[128]));
            profiler->DeleteAllHeapSnapshots();
            for (int i = 0; i < 1024; ++i)
                v8::Number::New(iso, i + 0.5);
        }
        iso->LowMemoryNotification();
        for (int i = 0; i < 257; ++i) {
            auto n = objects[i]->Get(context, key).ToLocalChecked();
            EXPECT_EQ(i, n->Int32Value(context).FromJust());
        }
        escaped = inner.Escape(objects[17]);
    }
    EXPECT_EQ(baseline + 1, v8::HandleScope::NumberOfHandles(iso));
    {
        v8::HandleScope next(iso);
        for (int i = 0; i < 64; ++i) {
            auto replacement = v8::Object::New(iso);
            replacement->Set(context, key, v8::Integer::New(iso, -1)).Check();
        }
        EXPECT_EQ("17", text(escaped->Get(context, key).ToLocalChecked()));
    }
    EXPECT_EQ(baseline + 1, v8::HandleScope::NumberOfHandles(iso));
    iso->LowMemoryNotification();
    EXPECT_EQ("17", text(escaped->Get(context, key).ToLocalChecked()));
    EXPECT_EQ("256", text(saved.Get(iso)->Get(context, key).ToLocalChecked()));
}

TEST_F(V8Compat, HandleScopeReleasesLocalsAndKeepsEscapedOuterValue)
{
    auto outer = v8::Object::New(isolate());
    int baseline = v8::HandleScope::NumberOfHandles(isolate());
    {
        v8::HandleScope inner(isolate());
        auto object = v8::Object::New(isolate());
        auto copy = v8::Local<v8::Object>::New(isolate(), object);
        EXPECT_TRUE(copy == object);
        EXPECT_GT(v8::HandleScope::NumberOfHandles(isolate()), baseline);
    }
    EXPECT_EQ(v8::HandleScope::NumberOfHandles(isolate()), baseline);
    v8::Local<v8::Object> escaped;
    {
        v8::EscapableHandleScope inner(isolate());
        escaped = inner.Escape(outer);
    }
    isolate()->LowMemoryNotification();
    EXPECT_TRUE(escaped == outer);
    ASSERT_TRUE(escaped->Set(context, str("answer"), v8::Integer::New(isolate(), 42)).FromJust());
    EXPECT_EQ(outer->Get(context, str("answer")).ToLocalChecked()->Int32Value(context).FromJust(), 42);
}

TEST_F(V8Compat, ArrayBufferAllocationUsesProvidedAllocatorAndZerosMemory)
{
    size_t previous = m_allocator->allocations;
    auto buffer = v8::ArrayBuffer::New(isolate(), 64);
    ASSERT_FALSE(buffer.IsEmpty());
    EXPECT_GT(m_allocator->allocations, previous);
    auto uninitialized = v8::ArrayBuffer::NewBackingStoreForNodeLTS(isolate(), 16);
    ASSERT_TRUE(uninitialized);
    EXPECT_EQ(uninitialized->ByteLength(), 16u);
    EXPECT_FALSE(v8::ArrayBuffer::NewBackingStoreForNodeLTS(isolate(), SIZE_MAX));
    auto store = buffer->GetBackingStore();
    ASSERT_TRUE(store);
    EXPECT_FALSE(store->IsShared());
    EXPECT_EQ(store->ByteLength(), 64u);
    ASSERT_NE(store->Data(), nullptr);
    auto* bytes = static_cast<unsigned char*>(store->Data());
    for (size_t i = 0; i < store->ByteLength(); ++i) {
        EXPECT_EQ(bytes[i], 0);
    }
}

TEST_F(V8Compat, ArrayBufferViewsAliasDataAndReportOffsets)
{
    auto buffer = v8::ArrayBuffer::New(isolate(), 32);
    auto bytes = v8::Uint8Array::New(buffer, 4, 12);
    auto words = v8::Uint16Array::New(buffer, 8, 4);
    auto view = v8::DataView::New(buffer, 6, 10);
    EXPECT_TRUE(bytes->HasBuffer());
    EXPECT_TRUE(view->HasBuffer());
    EXPECT_TRUE(bytes->Buffer() == buffer);
    EXPECT_TRUE(words->Buffer() == buffer);
    EXPECT_TRUE(view->Buffer() == buffer);
    EXPECT_EQ(bytes->ByteOffset(), 4u);
    EXPECT_EQ(bytes->ByteLength(), 12u);
    EXPECT_EQ(words->ByteOffset(), 8u);
    EXPECT_EQ(words->ByteLength(), 8u);
    EXPECT_EQ(words->Length(), 4u);
    EXPECT_EQ(view->ByteOffset(), 6u);
    EXPECT_EQ(view->ByteLength(), 10u);
    expose("bufferBytes", bytes);
    expose("bufferView", view);
    EXPECT_EQ(eval("bufferBytes[2] = 42; bufferView.getUint8(0)")->Int32Value(context).FromJust(), 42);
    auto store = buffer->GetBackingStore();
    EXPECT_EQ(static_cast<unsigned char*>(store->Data())[6], 42);
}

TEST_F(V8Compat, DetachClearsViewsButRetainedBackingStoreKeepsData)
{
    auto buffer = v8::ArrayBuffer::New(isolate(), 32);
    auto bytes = v8::Uint8Array::New(buffer, 4, 12);
    auto view = v8::DataView::New(buffer, 6, 10);
    auto store = buffer->GetBackingStore();
    static_cast<unsigned char*>(store->Data())[6] = 42;
    ASSERT_TRUE(buffer->IsDetachable());
    buffer->Detach();
    EXPECT_EQ(buffer->ByteLength(), 0u);
    EXPECT_EQ(bytes->Length(), 0u);
    EXPECT_EQ(bytes->ByteOffset(), 0u);
    EXPECT_EQ(bytes->ByteLength(), 0u);
    EXPECT_EQ(view->ByteOffset(), 0u);
    EXPECT_EQ(view->ByteLength(), 0u);
    EXPECT_TRUE(bytes->Buffer() == buffer);
    EXPECT_TRUE(view->Buffer() == buffer);
    isolate()->LowMemoryNotification();
    EXPECT_EQ(store->ByteLength(), 32u);
    EXPECT_EQ(static_cast<unsigned char*>(store->Data())[6], 42);
    auto detached = buffer->GetBackingStore();
    ASSERT_TRUE(detached);
    EXPECT_EQ(detached->ByteLength(), 0u);
    EXPECT_FALSE(detached->IsShared());
    expose("detachedBytes", bytes);
    expose("detachedView", view);
    EXPECT_TRUE(eval("detachedBytes[0] === undefined")->BooleanValue(isolate()));
    EXPECT_TRUE(eval("try { detachedView.getUint8(0); false } catch(e) { e instanceof TypeError }")->BooleanValue(isolate()));
}

TEST_F(V8Compat, ArrayBuffersShareBackingStoreAndDetachIndependently)
{
    std::shared_ptr<v8::BackingStore> store;
    {
        v8::HandleScope inner(isolate());
        auto buffer = v8::ArrayBuffer::New(isolate(), 24);
        store = buffer->GetBackingStore();
        static_cast<unsigned char*>(store->Data())[3] = 42;
        buffer->Detach();
    }
    isolate()->LowMemoryNotification();
    auto first = v8::ArrayBuffer::New(isolate(), store);
    auto second = v8::ArrayBuffer::New(isolate(), store);
    ASSERT_FALSE(first.IsEmpty());
    ASSERT_FALSE(second.IsEmpty());
    EXPECT_TRUE(first != second);
    EXPECT_EQ(first->GetBackingStore()->Data(), second->GetBackingStore()->Data());
    expose("firstBytes", v8::Uint8Array::New(first, 0, 24));
    expose("secondBytes", v8::Uint8Array::New(second, 0, 24));
    EXPECT_EQ(eval("firstBytes[3]")->Int32Value(context).FromJust(), 42);
    EXPECT_EQ(eval("secondBytes[3] = 7; firstBytes[3]")->Int32Value(context).FromJust(), 7);
    first->Detach();
    store.reset();
    isolate()->LowMemoryNotification();
    EXPECT_EQ(second->ByteLength(), 24u);
    EXPECT_EQ(eval("secondBytes[3]")->Int32Value(context).FromJust(), 7);
}

TEST_F(V8Compat, ZeroLengthArrayBufferHasNonSharedBackingStore)
{
    auto buffer = v8::ArrayBuffer::New(isolate(), 0);
    ASSERT_FALSE(buffer.IsEmpty());
    auto store = buffer->GetBackingStore();
    ASSERT_TRUE(store);
    EXPECT_FALSE(store->IsShared());
    EXPECT_EQ(store->ByteLength(), 0u);
    auto copy = v8::ArrayBuffer::New(isolate(), store);
    EXPECT_EQ(copy->ByteLength(), 0u);
    buffer->Detach();
    EXPECT_EQ(buffer->GetBackingStore()->ByteLength(), 0u);
}

TEST_F(V8Compat, SharedArrayBuffersShareBackingStoreAcrossLocalScopes)
{
    std::shared_ptr<v8::BackingStore> store;
    {
        v8::HandleScope inner(isolate());
        auto buffer = v8::SharedArrayBuffer::New(isolate(), 16);
        store = buffer->GetBackingStore();
        ASSERT_TRUE(store);
        EXPECT_TRUE(store->IsShared());
        static_cast<unsigned char*>(store->Data())[5] = 42;
    }
    isolate()->LowMemoryNotification();
    auto first = v8::SharedArrayBuffer::New(isolate(), store);
    v8::SharedArrayBuffer::Contents contents;
    EXPECT_EQ(contents.Deleter(), nullptr);
    contents = first->GetContents();
    EXPECT_EQ(contents.AllocationBase(), first->Data());
    EXPECT_EQ(contents.ByteLength(), 16u);
    EXPECT_EQ(contents.AllocationLength(), 16u);
    EXPECT_EQ(contents.AllocationMode(), v8::SharedArrayBuffer::Contents::Allocator::AllocationMode::kNormal);
    EXPECT_NE(contents.Deleter(), nullptr);
    EXPECT_EQ(contents.DeleterData(), nullptr);
    auto second = v8::SharedArrayBuffer::New(isolate(), store);
    auto borrowed = v8::SharedArrayBuffer::New(isolate(), contents);
    ASSERT_FALSE(borrowed.IsEmpty());
    EXPECT_TRUE(borrowed->IsExternal());
    EXPECT_EQ(borrowed->Data(), first->Data());
    EXPECT_EQ(borrowed->ByteLength(), first->ByteLength());
    EXPECT_EQ(first->ByteLength(), 16u);
    EXPECT_EQ(first->GetBackingStore()->Data(), second->GetBackingStore()->Data());
    EXPECT_TRUE(second->GetBackingStore()->IsShared());
    using Shared = v8::Local<v8::SharedArrayBuffer>;
    v8::Local<v8::Uint32Array> (*newWords)(Shared, size_t, size_t) = v8::Uint32Array::New;
    auto view = newWords(second, 4, 2);
    ASSERT_FALSE(view.IsEmpty());
    EXPECT_TRUE(view->Buffer() == second);
    EXPECT_TRUE(view->Buffer()->IsSharedArrayBuffer());
    EXPECT_FALSE(view->Buffer()->IsDetachable());
    EXPECT_EQ(view->GetContents({}).data(), static_cast<uint8_t*>(first->Data()) + 4);
    v8::Local<v8::DataView> (*newBytes)(Shared, size_t, size_t) = v8::DataView::New;
    auto bytes = newBytes(first, 3, 6);
    ASSERT_FALSE(bytes.IsEmpty());
    EXPECT_TRUE(bytes->Buffer() == first);
    EXPECT_EQ(bytes->ByteLength(), 6u);
    EXPECT_TRUE(v8::ArrayBuffer::New(isolate(), store).IsEmpty());
    expose("sharedFirst", first);
    expose("sharedSecond", second);
    store.reset();
    isolate()->LowMemoryNotification();
    EXPECT_EQ(eval("new Uint8Array(sharedFirst)[5]")->Int32Value(context).FromJust(), 42);
    EXPECT_EQ(eval("new Uint8Array(sharedSecond)[5] = 7; new Uint8Array(sharedFirst)[5]")->Int32Value(context).FromJust(), 7);
}

TEST_F(V8Compat, EmptyDataViewsStayInBoundsAfterResize)
{
    auto buffer = eval("new ArrayBuffer(4, { maxByteLength: 8 })").As<v8::ArrayBuffer>();
    expose("resizable", buffer);
    EXPECT_TRUE(eval(R"JS(
        const tracking = new DataView(resizable);
        const empty = new DataView(resizable, 0, 0);
        const offset = new DataView(resizable, 1);
        resizable.resize(0);
        tracking.byteLength === 0 && tracking.byteOffset === 0 && empty.byteLength === 0
    )JS")
                    ->IsTrue());
    EXPECT_TRUE(eval("try { tracking.getUint8(0); false } catch (e) { e instanceof RangeError }")->IsTrue());
    EXPECT_TRUE(eval("try { offset.byteLength; false } catch (e) { e instanceof TypeError }")->IsTrue());
    EXPECT_TRUE(eval("resizable.resize(4); tracking.byteLength === 4 && empty.byteLength === 0 && offset.byteLength === 3")->IsTrue());
    buffer->Detach();
    EXPECT_TRUE(eval("try { empty.byteLength; false } catch (e) { e instanceof TypeError }")->IsTrue());
}

#if defined(ENABLE_THREADING)
TEST_F(V8Compat, SharedViewsTrackGrowthThroughAnotherBuffer)
{
    auto original = eval("new SharedArrayBuffer(8, { maxByteLength: 32 })").As<v8::SharedArrayBuffer>();
    auto alias = v8::SharedArrayBuffer::New(isolate(), original->GetBackingStore());
    ASSERT_FALSE(alias.IsEmpty());
    EXPECT_TRUE(original != alias);
    expose("original", original);
    expose("alias", alias);
    auto words = eval("new Int32Array(original, 4)").As<v8::Int32Array>();
    auto bytes = eval("new DataView(original, 3)").As<v8::DataView>();
    expose("words", words);
    expose("bytes", bytes);
    eval(R"JS(
        const fixed = new Int32Array(original, 4, 1);
        const fixedBytes = new DataView(original, 3, 2);
        const other = new Uint8Array(alias);
        alias.grow(15);
        new Int32Array(alias, 4, 2)[1] = 197;
    )JS");
    EXPECT_EQ(words->Length(), 2u);
    EXPECT_EQ(words->ByteLength(), 8u);
    EXPECT_EQ(bytes->ByteLength(), 12u);
    EXPECT_TRUE(eval("words[1] === 197 && !(2 in words) && fixed.length === 1 && fixedBytes.byteLength === 2")->IsTrue());
    EXPECT_TRUE(eval("bytes.setUint8(11, 42); other[14] === 42")->IsTrue());
    EXPECT_TRUE(eval("original.grow(16); other.length === 16 && words.length === 3 && fixed.length === 1")->IsTrue());
    EXPECT_TRUE(eval("alias.grow(16); try { alias.grow(15); false } catch (e) { e instanceof RangeError }")->IsTrue());
    EXPECT_TRUE(eval(R"JS(
        const zero = new SharedArrayBuffer(0, { maxByteLength: 8 });
        const view = new DataView(zero);
        zero.grow(0);
        view.byteLength === 0 && view.byteOffset === 0
    )JS")
                    ->IsTrue());
}
#endif

TEST_F(V8Compat, SharedAllocatorAndBackingStoreOutliveIsolate)
{
    std::weak_ptr<RecordingAllocator> weak;
    std::shared_ptr<v8::BackingStore> store;
    {
        auto allocator = std::make_shared<RecordingAllocator>();
        weak = allocator;
        v8::Isolate::CreateParams params;
        params.array_buffer_allocator_shared = allocator;
        std::unique_ptr<v8::Isolate, DisposeIsolate> other(v8::Isolate::New(params));
        {
            v8::Isolate::Scope entered(other.get());
            v8::HandleScope handles(other.get());
            auto otherContext = v8::Context::New(other.get());
            v8::Context::Scope contextScope(otherContext);
            auto buffer = v8::ArrayBuffer::New(other.get(), 16);
            store = buffer->GetBackingStore();
            static_cast<unsigned char*>(store->Data())[5] = 42;
            buffer->Detach();
        }
    }
    isolate()->LowMemoryNotification();
    EXPECT_FALSE(weak.expired());
    EXPECT_EQ(store->ByteLength(), 16u);
    EXPECT_EQ(static_cast<unsigned char*>(store->Data())[5], 42);
    auto buffer = v8::ArrayBuffer::New(isolate(), store);
    EXPECT_EQ(buffer->GetBackingStore()->Data(), store->Data());
    store.reset();
    isolate()->LowMemoryNotification();
    EXPECT_EQ(static_cast<unsigned char*>(buffer->GetBackingStore()->Data())[5], 42);
}

struct V8WeakState {
    v8::Global<v8::Object>* handle;
    int firstPasses = 0;
    int secondPasses = 0;
    std::optional<int*> totalFirstPasses{};
    int expectedFirstPasses = 0;
    std::optional<void*> expectedField{};
    bool requestSecondPass = false;
    bool inspectFields = false;

    static void SecondPass(const v8::WeakCallbackInfo<V8WeakState>& info)
    {
        auto* state = info.GetParameter();
        ++state->secondPasses;
        EXPECT_TRUE(state->handle->IsEmpty());
        if (state->totalFirstPasses.has_value()) {
            EXPECT_EQ(*state->totalFirstPasses.value(), state->expectedFirstPasses);
        }
        // JavaScript APIs are allowed in the second pass.
        v8::HandleScope handles(info.GetIsolate());
        auto object = v8::Object::New(info.GetIsolate());
        EXPECT_FALSE(object.IsEmpty());
        if (state->inspectFields) {
            EXPECT_EQ(info.GetInternalField(0), state->expectedField.value_or(nullptr));
            EXPECT_EQ(info.GetInternalField(1), nullptr);
        }
    }
    static void FirstPass(const v8::WeakCallbackInfo<V8WeakState>& info)
    {
        auto* state = info.GetParameter();
        ++state->firstPasses;
        if (state->totalFirstPasses.has_value()) {
            ++*state->totalFirstPasses.value();
        }
        if (state->inspectFields) {
            EXPECT_EQ(info.GetInternalField(0), state->expectedField.value_or(nullptr));
            EXPECT_EQ(info.GetInternalField(1), nullptr);
        }
        state->handle->Reset();
        if (state->requestSecondPass) {
            info.SetSecondPassCallback(SecondPass);
        }
    }
};

#if defined(__GNUC__)
__attribute__((noinline))
#endif
static void
createV8WeakObject(v8::Isolate* isolate, V8WeakState* first,
                   std::optional<V8WeakState*> second = {})
{
    {
        v8::HandleScope handles(isolate);
        auto object = v8::Object::New(isolate);
        first->handle->Reset(isolate, object);
        first->handle->SetWeak(first, V8WeakState::FirstPass, v8::WeakCallbackType::kParameter);
        if (second.has_value()) {
            second.value()->handle->Reset(isolate, object);
            second.value()->handle->SetWeak(second.value(), V8WeakState::FirstPass, v8::WeakCallbackType::kParameter);
        }
    }
    // Keep the assertion temporary in this frame. Reusing one byte of
    // an old stack pointer in the caller can conservatively root a nearby
    // object until that caller returns, even after clearV8WeakStack().
    EXPECT_TRUE(first->handle->IsWeak());
}

template <size_t size>
#if defined(__GNUC__)
__attribute__((noinline))
#endif
static void
reuseV8StackSlots()
{
    volatile unsigned char cleared[size];
    for (size_t i = 0; i < sizeof(cleared); ++i) {
        cleared[i] = 0;
    }
}

static void clearV8WeakStack()
{
    // BDWGC scans expired stack words too. A large ASan array leaves a
    // red zone near the caller, where a later GC frame can reuse an old
    // handle's address. A second, smaller frame covers those slots.
    reuseV8StackSlots<128 * 1024>();
    reuseV8StackSlots<512>();
    GC_clear_stack(nullptr);
}

static void collectV8WeakObjects(v8::Isolate* isolate)
{
    for (int i = 0; i < 8; ++i) {
        clearV8WeakStack();
        isolate->LowMemoryNotification();
    }
}

TEST_F(V8Compat, AwaitReleasesTemporaryBuffersAndPreservesLoopState)
{
    auto makeBuffer = [](const v8::FunctionCallbackInfo<v8::Value>& info) {
        info.GetReturnValue().Set(v8::ArrayBuffer::New(info.GetIsolate(), 16));
    };
    expose("makeBuffer", v8::Function::New(context, makeBuffer).ToLocalChecked());
    auto pending = eval(R"(
        const gate = new Promise(resolve => globalThis.resume = resolve);
        function read(buffer) { return buffer.byteLength; }
        async function run() {
            const keep = makeBuffer();
            let total = 0;
            for (const n of [1, 2]) {
                read(makeBuffer());
                await gate;
                total += read(keep) + n;
            }
            return total;
        }
        Promise.all(Array.from({ length: 8 }, run)).then(values => values.reduce((a, b) => a + b))
    )");
    ASSERT_TRUE(pending->IsPromise());
    auto result = pending.As<v8::Promise>();
    ASSERT_EQ(result->State(), v8::Promise::kPending);
    ASSERT_EQ(m_allocator->allocations, 16u);
    collectV8WeakObjects(isolate());
    // Conservative stack roots can delay some of the temporary buffers.
    EXPECT_GT(m_allocator->frees, 0u);
    EXPECT_LE(m_allocator->frees, 8u);

    eval("resume()");
    isolate()->PerformMicrotaskCheckpoint();
    ASSERT_EQ(result->State(), v8::Promise::kFulfilled);
    EXPECT_EQ(result->Result()->Int32Value(context).FromJust(), 8 * 35);
}

TEST_F(V8Compat, WeakGlobalCallbackRunsOnceAndResets)
{
    v8::Global<v8::Object> weak;
    V8WeakState state{ &weak };
    createV8WeakObject(isolate(), &state);
    collectV8WeakObjects(isolate());
    EXPECT_EQ(state.firstPasses, 1);
    EXPECT_TRUE(weak.IsEmpty());
    EXPECT_FALSE(weak.IsWeak());
    collectV8WeakObjects(isolate());
    EXPECT_EQ(state.firstPasses, 1);
}

TEST_F(V8Compat, WeakGlobalClearWeakRestoresStrongReference)
{
    v8::Global<v8::Object> weak;
    V8WeakState state{ &weak };
    createV8WeakObject(isolate(), &state);
    EXPECT_EQ(weak.ClearWeak<V8WeakState>(), &state);
    EXPECT_FALSE(weak.IsWeak());
    EXPECT_EQ(weak.ClearWeak<V8WeakState>(), nullptr);
    collectV8WeakObjects(isolate());
    EXPECT_EQ(state.firstPasses, 0);
    EXPECT_FALSE(weak.Get(isolate()).IsEmpty());
    weak.Reset();
}

TEST_F(V8Compat, WeakGlobalMovePreservesFinalizationAndCancelsOldTarget)
{
    v8::Global<v8::Object> original;
    V8WeakState state{ &original };
    createV8WeakObject(isolate(), &state);
    v8::Global<v8::Object> moved(std::move(original));
    EXPECT_TRUE(original.IsEmpty());
    EXPECT_FALSE(original.IsWeak());
    EXPECT_TRUE(moved.IsWeak());
    v8::Global<v8::Object> assigned;
    V8WeakState replaced{ &assigned };
    createV8WeakObject(isolate(), &replaced);
    assigned = std::move(moved);
    state.handle = &assigned;
    EXPECT_TRUE(moved.IsEmpty());
    collectV8WeakObjects(isolate());
    EXPECT_EQ(state.firstPasses, 1);
    EXPECT_EQ(replaced.firstPasses, 0);
    EXPECT_TRUE(assigned.IsEmpty());
}

TEST_F(V8Compat, WeakGlobalsOnSameObjectCancelIndependently)
{
    v8::Global<v8::Object> first, second;
    V8WeakState firstState{ &first }, secondState{ &second };
    createV8WeakObject(isolate(), &firstState, &secondState);
    second.Reset();
    collectV8WeakObjects(isolate());
    EXPECT_EQ(firstState.firstPasses, 1);
    EXPECT_EQ(secondState.firstPasses, 0);
    EXPECT_TRUE(first.IsEmpty());
}

struct V8Revival {
    v8::Global<v8::Object> slot;
    int calls = 0;
    bool revive = false;

    static void finalize(const v8::WeakCallbackInfo<V8Revival>& info)
    {
        auto* state = info.GetParameter();
        ++state->calls;
        EXPECT_FALSE(state->slot.IsWeak());
        EXPECT_EQ(info.GetInternalField(0), nullptr);
        auto object = state->slot.Get(info.GetIsolate());
        ASSERT_FALSE(object.IsEmpty());
        EXPECT_EQ(object->InternalFieldCount(), 1);
        EXPECT_EQ(object->GetInternalField(0).As<v8::Integer>()->Value(), 42);
        if (state->revive)
            EXPECT_EQ(state->slot.ClearWeak<V8Revival>(), state);
        else
            state->slot.Reset();
    }
};

#if defined(__GNUC__)
__attribute__((noinline))
#endif
static void
createFinalizablePair(v8::Isolate* isolate, V8Revival& first, V8Revival& second)
{
    v8::HandleScope handles(isolate);
    auto shape = v8::ObjectTemplate::New(isolate);
    shape->SetInternalFieldCount(1);
    auto value = shape->NewInstance(isolate->GetCurrentContext()).ToLocalChecked();
    value->SetInternalField(0, v8::Integer::New(isolate, 42));
    for (auto* state : { &first, &second }) {
        v8::Global<v8::Object> original(isolate, value);
        original.SetWeak(state, V8Revival::finalize, v8::WeakCallbackType::kFinalizer);
        state->slot = std::move(original);
    }
}

TEST_F(V8Compat, FinalizersKeepNativeFieldsAliveAndCanRestoreAStrongHandle)
{
    V8Revival first, second;
    first.revive = true;
    createFinalizablePair(isolate(), first, second);
    collectV8WeakObjects(isolate());
    EXPECT_EQ(first.calls, 1);
    EXPECT_EQ(second.calls, 1);
    EXPECT_TRUE(second.slot.IsEmpty());
    EXPECT_FALSE(first.slot.IsWeak());
    auto value = first.slot.Get(isolate());
    ASSERT_FALSE(value.IsEmpty());
    EXPECT_EQ(value->GetInternalField(0).As<v8::Integer>()->Value(), 42);
}

TEST_F(V8Compat, WeakSecondPassRunsAfterAllFirstPasses)
{
    v8::Global<v8::Object> first, second;
    V8WeakState firstState{ &first }, secondState{ &second };
    int totalFirstPasses = 0;
    for (auto* state : { &firstState, &secondState }) {
        state->requestSecondPass = true;
        state->totalFirstPasses = &totalFirstPasses;
        state->expectedFirstPasses = 2;
    }
    createV8WeakObject(isolate(), &firstState, &secondState);
    collectV8WeakObjects(isolate());
    EXPECT_EQ(totalFirstPasses, 2);
    EXPECT_EQ(firstState.secondPasses, 1);
    EXPECT_EQ(secondState.secondPasses, 1);
}

#if defined(__GNUC__)
__attribute__((noinline))
#endif
static void
createV8WeakObjectWithFields(v8::Isolate* isolate, V8WeakState* state)
{
    v8::HandleScope handles(isolate);
    auto objectTemplate = v8::ObjectTemplate::New(isolate);
    objectTemplate->SetInternalFieldCount(2);
    auto object = objectTemplate->NewInstance(isolate->GetCurrentContext()).ToLocalChecked();
    object->SetAlignedPointerInInternalField(0, nullptr);
    object->SetAlignedPointerInInternalField(1, nullptr);
    state->handle->Reset(isolate, object);
    state->handle->SetWeak(state, V8WeakState::FirstPass, v8::WeakCallbackType::kInternalFields);
    // The callback observes fields at collection, rather than a SetWeak snapshot.
    object->SetAlignedPointerInInternalField(0, state->expectedField.value_or(nullptr));
}

TEST_F(V8Compat, WeakInternalFieldsSurviveBothCallbackPasses)
{
    v8::Global<v8::Object> weak;
    V8WeakState state{ &weak };
    alignas(void*) int payload = 42;
    state.expectedField = &payload;
    state.inspectFields = true;
    state.requestSecondPass = true;
    createV8WeakObjectWithFields(isolate(), &state);
    collectV8WeakObjects(isolate());
    EXPECT_EQ(state.firstPasses, 1);
    EXPECT_EQ(state.secondPasses, 1);
}

#if defined(__GNUC__)
__attribute__((noinline))
#endif
static void
createV8PhantomObject(v8::Isolate* isolate, v8::Global<v8::Object>* handle)
{
    v8::HandleScope handles(isolate);
    handle->Reset(isolate, v8::Object::New(isolate));
    handle->SetWeak();
}

TEST_F(V8Compat, WeakPhantomHandleAutomaticallyResets)
{
    v8::Global<v8::Object> weak;
    createV8PhantomObject(isolate(), &weak);
    EXPECT_TRUE(weak.IsWeak());
    collectV8WeakObjects(isolate());
#if defined(ESCARGOT_TEST_V8_COMPAT)
    EXPECT_EQ(isolate()->NumberOfPhantomHandleResetsSinceLastCall(), 1u);
    EXPECT_EQ(isolate()->NumberOfPhantomHandleResetsSinceLastCall(), 0u);
#endif
    EXPECT_TRUE(weak.IsEmpty());
    EXPECT_FALSE(weak.IsWeak());
}

TEST_F(V8Compat, WeakGlobalResetCancelsFinalization)
{
    v8::Global<v8::Object> weak;
    V8WeakState state{ &weak };
    createV8WeakObject(isolate(), &state);
    weak.Reset();
    collectV8WeakObjects(isolate());
    EXPECT_EQ(state.firstPasses, 0);
    EXPECT_TRUE(weak.IsEmpty());
}

class V8TestHeapTracer final : public v8::EmbedderHeapTracer {
public:
    void RegisterV8References(const std::vector<std::pair<void*, void*>>&) override {}
    void TracePrologue(TraceFlags) override { ++prologues; }
    bool AdvanceTracing(double) override
    {
        if (retained.has_value()) {
            RegisterEmbedderReference(retained.value()->As<v8::Data>());
        }
        return true;
    }
    bool IsTracingDone() override { return true; }
    void TraceEpilogue(TraceSummary*) override { ++epilogues; }
    void EnterFinalPause(EmbedderStackState) override {}
    std::optional<v8::TracedGlobal<v8::Object>*> retained;
    int prologues = 0;
    int epilogues = 0;
};

struct V8TracedFinalizerState {
    v8::TracedGlobal<v8::Object>* handle;
    void* field;
    int firstPasses = 0;
    int secondPasses = 0;
    static void SecondPass(const v8::WeakCallbackInfo<void>& info)
    {
        auto* state = static_cast<V8TracedFinalizerState*>(info.GetParameter());
        ++state->secondPasses;
        EXPECT_TRUE(state->handle->IsEmpty());
        EXPECT_EQ(info.GetInternalField(0), state->field);
        EXPECT_EQ(info.GetInternalField(1), nullptr);
    }
    static void FirstPass(const v8::WeakCallbackInfo<void>& info)
    {
        auto* state = static_cast<V8TracedFinalizerState*>(info.GetParameter());
        ++state->firstPasses;
        EXPECT_EQ(info.GetInternalField(0), state->field);
        EXPECT_EQ(info.GetInternalField(1), nullptr);
        state->handle->Reset();
        info.SetSecondPassCallback(SecondPass);
    }
};

#if defined(__GNUC__)
__attribute__((noinline))
#endif
static void
createV8TracedObject(v8::Isolate* isolate, V8TracedFinalizerState* state)
{
    v8::HandleScope handles(isolate);
    auto objectTemplate = v8::ObjectTemplate::New(isolate);
    objectTemplate->SetInternalFieldCount(2);
    auto object = objectTemplate->NewInstance(isolate->GetCurrentContext()).ToLocalChecked();
    object->SetAlignedPointerInInternalField(0, state->field);
    object->SetAlignedPointerInInternalField(1, nullptr);
    state->handle->Reset(isolate, object);
    state->handle->SetFinalizationCallback(state, V8TracedFinalizerState::FirstPass);
}

TEST_F(V8Compat, TracedFinalizationWithoutEmbedderTracerRunsBothPasses)
{
    auto handle = std::make_unique<v8::TracedGlobal<v8::Object>>();
    alignas(void*) int field = 42;
    V8TracedFinalizerState state{ handle.get(), &field };
    createV8TracedObject(isolate(), &state);
    collectV8WeakObjects(isolate());
    EXPECT_EQ(state.firstPasses, 1);
    EXPECT_EQ(state.secondPasses, 1);
    EXPECT_TRUE(handle->IsEmpty());
    handle->Reset();
}

TEST_F(V8Compat, TracedFinalizationPassesFieldsAndRunsSecondPass)
{
    V8TestHeapTracer tracer;
    isolate()->SetEmbedderHeapTracer(&tracer);
    auto weak = std::make_unique<v8::TracedGlobal<v8::Object>>();
    alignas(void*) int field = 42;
    V8TracedFinalizerState state{ weak.get(), &field };
    createV8TracedObject(isolate(), &state);
    collectV8WeakObjects(isolate());
    EXPECT_EQ(state.firstPasses, 1);
    EXPECT_EQ(state.secondPasses, 1);
    EXPECT_TRUE(weak->IsEmpty());
    EXPECT_GT(tracer.prologues, 0);
    EXPECT_EQ(tracer.prologues, tracer.epilogues);
    weak->Reset();
    isolate()->SetEmbedderHeapTracer(nullptr);
}

TEST_F(V8Compat, TracedEmbedderReferenceRetainsThenReleasesObject)
{
    V8TestHeapTracer tracer;
    isolate()->SetEmbedderHeapTracer(&tracer);
    auto weak = std::make_unique<v8::TracedGlobal<v8::Object>>();
    alignas(void*) int field = 42;
    V8TracedFinalizerState state{ weak.get(), &field };
    createV8TracedObject(isolate(), &state);
    tracer.retained = weak.get();
    collectV8WeakObjects(isolate());
    EXPECT_EQ(state.firstPasses, 0);
    EXPECT_FALSE(weak->IsEmpty());
    tracer.retained.reset();
    collectV8WeakObjects(isolate());
    EXPECT_EQ(state.firstPasses, 1);
    EXPECT_EQ(state.secondPasses, 1);
    weak->Reset();
    isolate()->SetEmbedderHeapTracer(nullptr);
}

TEST_F(V8Compat, TracedHandleMoveAndReset)
{
    auto object = v8::Object::New(isolate());
    v8::TracedGlobal<v8::Object> original(isolate(), object);
    original.SetWrapperClassId(9);
    v8::TracedGlobal<v8::Object> moved(std::move(original));
    EXPECT_TRUE(original.IsEmpty());
    EXPECT_EQ(moved.WrapperClassId(), 9);
    EXPECT_TRUE(moved.Get(isolate()) == object);
    v8::TracedGlobal<v8::Object> assigned(isolate(), v8::Object::New(isolate()));
    assigned = std::move(moved);
    EXPECT_TRUE(moved.IsEmpty());
    isolate()->LowMemoryNotification();
    EXPECT_TRUE(v8::Local<v8::Object>::New(isolate(), assigned) == object);
    assigned.Reset(isolate(), v8::Local<v8::Object>());
    EXPECT_TRUE(assigned.IsEmpty());
    EXPECT_TRUE(assigned == original);
}

TEST_F(V8Compat, NestedContextScopesRestoreAndSeparateGlobals)
{
    eval("globalThis.answer = 11");
    auto second = v8::Context::New(isolate());
    {
        v8::Context::Scope scope(second);
        EXPECT_TRUE(isolate()->GetCurrentContext() == second);
        EXPECT_TRUE(isolate()->GetEnteredOrMicrotaskContext() == second);
        ASSERT_FALSE(run("globalThis.answer = 22", second).IsEmpty());
        {
            v8::Context::Scope inner(context);
            EXPECT_TRUE(isolate()->GetCurrentContext() == context);
            EXPECT_EQ(eval("answer")->Int32Value(context).FromJust(), 11);
        }
        EXPECT_TRUE(isolate()->GetCurrentContext() == second);
        EXPECT_EQ(run("answer", second).ToLocalChecked()->Int32Value(second).FromJust(), 22);
    }
    EXPECT_TRUE(isolate()->GetCurrentContext() == context);
    EXPECT_EQ(eval("answer")->Int32Value(context).FromJust(), 11);
}

TEST_F(V8Compat, CallbackUsesExecutingContextAndRestoresEnteredContext)
{
    auto second = v8::Context::New(isolate());
    ASSERT_TRUE(second->Global()->Set(second, str("answer"), v8::Integer::New(isolate(), 42)).FromMaybe(false));
    auto callback = v8::Function::New(second, [](const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto current = info.GetIsolate()->GetCurrentContext();
        EXPECT_TRUE(info.GetIsolate()->GetEnteredOrMicrotaskContext()->Global() == info.Data());
        auto key = v8::String::NewFromUtf8(info.GetIsolate(), "answer").ToLocalChecked();
        info.GetReturnValue().Set(current->Global()->Get(current, key).ToLocalChecked()); }, context->Global()).ToLocalChecked();
    ASSERT_TRUE(second->Global()->Set(second, str("native"), callback).FromMaybe(false));
    EXPECT_EQ(run("native()", second).ToLocalChecked()->Int32Value(second).FromJust(), 42);
    EXPECT_TRUE(isolate()->GetCurrentContext() == context);
}

TEST_F(V8Compat, CodeGenerationPolicyIsPerContext)
{
    auto second = v8::Context::New(isolate());
    context->AllowCodeGenerationFromStrings(false);
    context->SetErrorMessageForCodeGenerationFromStrings(str("blocked by embedder"));
    EXPECT_FALSE(context->IsCodeGenerationFromStringsAllowed());
    EXPECT_TRUE(second->IsCodeGenerationFromStringsAllowed());
    {
        v8::TryCatch caught(isolate());
        EXPECT_TRUE(run("eval('42')", context).IsEmpty());
        ASSERT_TRUE(caught.HasCaught());
        EXPECT_NE(text(caught.Exception()).find("blocked by embedder"), std::string::npos);
    }
    EXPECT_EQ(run("eval('42')", second).ToLocalChecked()->Int32Value(second).FromJust(), 42);
    context->AllowCodeGenerationFromStrings(true);
    EXPECT_EQ(eval("Function('return 42')()")->Int32Value(context).FromJust(), 42);
}

TEST_F(V8Compat, RuntimeExceptionResetAndRecovery)
{
    v8::TryCatch caught(isolate());
    EXPECT_FALSE(caught.HasCaught());
    EXPECT_TRUE(caught.Exception().IsEmpty());
    EXPECT_TRUE(run("throw new TypeError('expected')", context).IsEmpty());
    ASSERT_TRUE(caught.HasCaught());
    EXPECT_EQ(text(caught.Exception()), "TypeError: expected");
    ASSERT_FALSE(caught.Message().IsEmpty());
    caught.Reset();
    EXPECT_FALSE(caught.HasCaught());
    EXPECT_TRUE(caught.Message().IsEmpty());
    EXPECT_EQ(eval("6 * 7")->Int32Value(context).FromJust(), 42);
}

TEST_F(V8Compat, CaughtExceptionSurvivesSuccessfulCallsAndNestedHandlers)
{
    v8::TryCatch outer(isolate());
    v8::ScriptOrigin origin(str("outer.js"));
    auto script = v8::Script::Compile(context, str("throw new Error('outer')"), &origin).ToLocalChecked();
    EXPECT_TRUE(script->Run(context).IsEmpty());
    ASSERT_TRUE(outer.HasCaught());
    auto exception = outer.Exception();
    {
        v8::TryCatch inner(isolate());
        EXPECT_TRUE(run("throw new Error('inner')", context).IsEmpty());
        ASSERT_TRUE(inner.HasCaught());
        EXPECT_EQ(text(inner.Exception()), "Error: inner");
        EXPECT_TRUE(outer.Exception() == exception);
        EXPECT_EQ(text(outer.Message()->GetScriptResourceName()), "outer.js");
    }
    auto callback = v8::Function::New(context, [](const v8::FunctionCallbackInfo<v8::Value>& info) {
                        info.GetReturnValue().Set(v8::Integer::New(info.GetIsolate(), 42));
                    }).ToLocalChecked();
    EXPECT_EQ(callback->Call(context, context->Global(), 0, nullptr).ToLocalChecked()->Int32Value(context).FromJust(), 42);
    EXPECT_TRUE(outer.HasCaught());
    EXPECT_TRUE(outer.Exception() == exception);
    EXPECT_EQ(text(outer.Message()->GetScriptResourceName()), "outer.js");
    outer.Reset();
}

TEST_F(V8Compat, NativeRethrowCanBeCaughtByJavaScript)
{
    auto callback = v8::Function::New(context, [](const v8::FunctionCallbackInfo<v8::Value>& info) {
                        v8::TryCatch inner(info.GetIsolate());
                        auto ctx = info.GetIsolate()->GetCurrentContext();
                        auto source = v8::String::NewFromUtf8(info.GetIsolate(), "throw new Error('nested')").ToLocalChecked();
                        EXPECT_TRUE(v8::Script::Compile(ctx, source).ToLocalChecked()->Run(ctx).IsEmpty());
                        EXPECT_TRUE(inner.HasCaught());
                        inner.ReThrow();
                    }).ToLocalChecked();
    expose("native", callback);
    v8::TryCatch outer(isolate());
    EXPECT_EQ(text(eval("try { native(); } catch (e) { e.message; }")), "nested");
    EXPECT_FALSE(outer.HasCaught());
    EXPECT_TRUE(run("native()", context).IsEmpty());
    ASSERT_TRUE(outer.HasCaught());
    EXPECT_EQ(text(outer.Exception()), "Error: nested");
    outer.Reset();
}

void v8CompatMessageListener(v8::Local<v8::Message> message, v8::Local<v8::Value> exception)
{
    void* data = v8::Isolate::GetCurrent()->GetData(0);
    ASSERT_NE(data, nullptr);
    ++*static_cast<int*>(data);
    EXPECT_FALSE(message.IsEmpty());
    EXPECT_FALSE(exception.IsEmpty());
}

TEST_F(V8Compat, MessageListenersIgnoreCaughtErrorsAndCanBeRemoved)
{
    int count = 0;
    isolate()->SetData(0, &count);
    ASSERT_TRUE(isolate()->AddMessageListener(v8CompatMessageListener));
    {
        v8::TryCatch caught(isolate());
        EXPECT_TRUE(run("throw new Error('caught')", context).IsEmpty());
        EXPECT_TRUE(caught.HasCaught());
        EXPECT_EQ(count, 0);
    }
    EXPECT_TRUE(run("throw new Error('uncaught')", context).IsEmpty());
    EXPECT_EQ(count, 1);
    isolate()->RemoveMessageListeners(v8CompatMessageListener);
    EXPECT_TRUE(run("throw new Error('removed')", context).IsEmpty());
    EXPECT_EQ(count, 1);
    isolate()->SetData(0, nullptr);
}

TEST_F(V8Compat, MessageListenersRespectErrorLevel)
{
    int count = 0;
    isolate()->SetData(0, &count);
    ASSERT_TRUE(isolate()->AddMessageListenerWithErrorLevel(v8CompatMessageListener, v8::Isolate::kMessageWarning));
    EXPECT_TRUE(run("throw new Error('not warning')", context).IsEmpty());
    EXPECT_EQ(count, 0);
    isolate()->RemoveMessageListeners(v8CompatMessageListener);
    ASSERT_TRUE(isolate()->AddMessageListenerWithErrorLevel(v8CompatMessageListener, v8::Isolate::kMessageError));
    EXPECT_TRUE(v8::Script::Compile(context, str("let =")).IsEmpty());
    EXPECT_EQ(count, 1);
    isolate()->RemoveMessageListeners(v8CompatMessageListener);
    isolate()->SetData(0, nullptr);
}

TEST_F(V8Compat, ErrorCaptureRespectsMessageFlagsAndOrigins)
{
    auto listener = [](v8::Local<v8::Message> message, v8::Local<v8::Value> data) {
        EXPECT_TRUE(message->IsOpaque());
        auto* calls = static_cast<int*>(data.As<v8::External>()->Value());
        ++*calls;
    };
    int calls = 0;
    ASSERT_TRUE(isolate()->AddMessageListener(listener, v8::External::New(isolate(), &calls)));
    v8::ScriptOrigin origin(str("app.js"), 3, 5, true, -1, str("app.map"), true);
    const char* source = "function outer(){return inner()}\nfunction inner(){throw new Error('oops')}\nouter();";
    {
        v8::TryCatch caught(isolate());
        caught.SetCaptureMessage(false);
        auto script = v8::Script::Compile(context, str(source), &origin).ToLocalChecked();
        EXPECT_TRUE(script->Run(context).IsEmpty());
        EXPECT_TRUE(caught.HasCaught());
        EXPECT_TRUE(caught.Message().IsEmpty());
        EXPECT_EQ(0, calls);
        caught.Reset();
        caught.SetVerbose(true);
        caught.SetCaptureMessage(true);
        isolate()->SetCaptureStackTraceForUncaughtExceptions(true, 2, v8::StackTrace::kDetailed);
        EXPECT_TRUE(script->Run(context).IsEmpty());
        ASSERT_EQ(1, calls);
        ASSERT_TRUE(caught.HasCaught());
        EXPECT_TRUE(caught.CanContinue());
        EXPECT_FALSE(caught.HasTerminated());
        auto message = caught.Message();
        EXPECT_EQ(50, message->GetStartPosition());
        EXPECT_EQ(51, message->GetEndPosition());
        EXPECT_EQ(5, message->GetLineNumber(context).FromJust());
        EXPECT_EQ(17, message->GetStartColumn());
        EXPECT_EQ(source, text(message->GetSource(context).ToLocalChecked()));
        auto trace = message->GetStackTrace();
        ASSERT_FALSE(trace.IsEmpty());
        ASSERT_EQ(2, trace->GetFrameCount());
        auto frame = trace->GetFrame(isolate(), 0);
        EXPECT_EQ("inner", text(frame->GetFunctionName()));
        EXPECT_EQ("app.js", text(frame->GetScriptName()));
        EXPECT_EQ("app.map", text(frame->GetScriptSourceMappingURL()));
        EXPECT_EQ(source, text(frame->GetScriptSource()));
        EXPECT_EQ(56, frame->GetSourcePosition());
        EXPECT_EQ(24, frame->GetColumn());
        EXPECT_FALSE(frame->IsConstructor());
        EXPECT_TRUE(frame->IsUserJavaScript());
        caught.Reset();
        EXPECT_TRUE(caught.IsVerbose());
    }
    isolate()->RemoveMessageListeners(listener);
    isolate()->SetCaptureStackTraceForUncaughtExceptions(false);
}

TEST_F(V8Compat, SyntaxErrorKeepsSourceOffsets)
{
    v8::TryCatch caught(isolate());
    v8::ScriptOrigin origin(str("syntax.js"), 2, 4, true);
    auto source = "const b = 1;\nconst c = ;";
    EXPECT_TRUE(v8::Script::Compile(context, str(source), &origin).IsEmpty());
    auto message = caught.Message();
    ASSERT_FALSE(message.IsEmpty());
    EXPECT_EQ(4, message->GetLineNumber(context).FromJust());
    EXPECT_EQ(10, message->GetStartColumn());
    EXPECT_EQ(23, message->GetStartPosition());
    EXPECT_EQ(24, message->GetEndPosition());
    EXPECT_EQ("const c = ;", text(message->GetSourceLine(context).ToLocalChecked()));
    EXPECT_TRUE(message->IsSharedCrossOrigin());
}

TEST_F(V8Compat, CompileExceptionHasResourceAndRecovers)
{
    {
        v8::TryCatch caught(isolate());
        v8::ScriptOrigin origin(str("broken.js"));
        EXPECT_TRUE(v8::Script::Compile(context, str("let ="), &origin).IsEmpty());
        ASSERT_TRUE(caught.HasCaught());
        auto message = caught.Message();
        ASSERT_FALSE(message.IsEmpty());
        EXPECT_EQ(text(message->GetScriptResourceName()), "broken.js");
        EXPECT_EQ("let =", text(message->GetSource(context).ToLocalChecked()));
        EXPECT_FALSE(message->GetSourceLine(context).IsEmpty());
        EXPECT_NE(text(caught.Exception()).find("SyntaxError"), std::string::npos);
    }
    EXPECT_EQ(eval("42")->Int32Value(context).FromJust(), 42);
}

TEST_F(V8Compat, NestedTryCatchCatchesOnlyInInnermostHandler)
{
    v8::TryCatch outer(isolate());
    {
        v8::TryCatch inner(isolate());
        EXPECT_TRUE(run("throw 'inner'", context).IsEmpty());
        ASSERT_TRUE(inner.HasCaught());
        EXPECT_EQ(text(inner.Exception()), "inner");
        EXPECT_FALSE(outer.HasCaught());
    }
    EXPECT_FALSE(outer.HasCaught());
    EXPECT_EQ(eval("42")->Int32Value(context).FromJust(), 42);
}

TEST_F(V8Compat, NestedTryCatchRethrowsToOuterHandler)
{
    v8::TryCatch outer(isolate());
    v8::Global<v8::Value> exception;
    {
        v8::TryCatch inner(isolate());
        EXPECT_TRUE(run("throw new Error('rethrow')", context).IsEmpty());
        exception.Reset(isolate(), inner.Exception());
        EXPECT_TRUE(inner.ReThrow()->IsUndefined());
    }
    ASSERT_TRUE(outer.HasCaught());
    EXPECT_TRUE(outer.Exception() == exception.Get(isolate()));
    ASSERT_FALSE(outer.Message().IsEmpty());
    EXPECT_EQ(text(outer.Message()->Get()), "Uncaught Error: rethrow");
    outer.Reset();
}

TEST_F(V8Compat, NativeThrowPropagatesToJavaScriptAndCpp)
{
    auto callback = v8::Function::New(context, [](const v8::FunctionCallbackInfo<v8::Value>& info) {
                        auto* isolate = info.GetIsolate();
                        auto message = v8::String::NewFromUtf8(isolate, "native failure").ToLocalChecked();
                        isolate->ThrowException(v8::Exception::TypeError(message));
                    }).ToLocalChecked();
    expose("native", callback);
    EXPECT_EQ(text(eval("try { native(); } catch (e) { e.name + ':' + e.message; }")), "TypeError:native failure");
    {
        v8::TryCatch caught(isolate());
        EXPECT_TRUE(callback->Call(context, context->Global(), 0, nullptr).IsEmpty());
        ASSERT_TRUE(caught.HasCaught());
        EXPECT_EQ(text(caught.Exception()), "TypeError: native failure");
    }
    EXPECT_EQ(eval("42")->Int32Value(context).FromJust(), 42);
}

TEST_F(V8Compat, ConversionAndPropertyAccessPropagateExceptions)
{
    auto object = eval("({ valueOf() { throw 'number'; }, toString() { throw 'string'; }, get broken() { throw 'getter'; }, set broken(x) { throw 'setter'; } })").As<v8::Object>();
    v8::TryCatch caught(isolate());
    EXPECT_TRUE(object->NumberValue(context).IsNothing());
    EXPECT_EQ(text(caught.Exception()), "number");
    caught.Reset();
    EXPECT_TRUE(object->ToString(context).IsEmpty());
    EXPECT_EQ(text(caught.Exception()), "string");
    caught.Reset();
    EXPECT_TRUE(object->Get(context, str("broken")).IsEmpty());
    EXPECT_EQ(text(caught.Exception()), "getter");
    caught.Reset();
    EXPECT_TRUE(object->Set(context, str("broken"), v8::Integer::New(isolate(), 1)).IsNothing());
    EXPECT_EQ(text(caught.Exception()), "setter");
    caught.Reset();
}

TEST_F(V8Compat, CallbackWrapsMixedArgumentsAndPreservesObjectIdentity)
{
    int token = 42;
    expose("token", v8::External::New(isolate(), &token));
    auto inspect = [](const v8::FunctionCallbackInfo<v8::Value>& info) {
        ASSERT_EQ(8, info.Length());
        EXPECT_EQ(INT32_MIN, info[0].As<v8::Int32>()->Value());
        EXPECT_EQ(UINT32_MAX, info[1].As<v8::Uint32>()->Value());
        EXPECT_TRUE(info[2]->SameValue(v8::Number::New(info.GetIsolate(), -0.0)));
        EXPECT_EQ(3u, info[3].As<v8::Array>()->Length());
        EXPECT_TRUE(info[4].As<v8::Proxy>()->GetTarget()->IsFunction());
        EXPECT_EQ(2u, info[5].As<v8::Uint16Array>()->Length());
        ASSERT_TRUE(info[6]->IsExternal());
        EXPECT_EQ(42, *static_cast<int*>(info[6].As<v8::External>()->Value()));
        info.GetReturnValue().Set(info[7]);
    };
    expose("inspect", v8::Function::New(context, inspect).ToLocalChecked());
    auto result = eval(R"JS(
        const parent = {};
        const child = Object.create(parent);
        inspect(-2147483648, 4294967295, -0, [1, 2, 3],
                new Proxy(() => {}, {}), new Uint16Array(2), token, parent)
            === Object.getPrototypeOf(child);
    )JS");
    EXPECT_TRUE(result->IsTrue());
}

TEST_F(V8Compat, CallbackHandlesBelongToTheCallingScope)
{
    auto check = [](const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto* isolate = info.GetIsolate();
        auto current = isolate->GetCurrentContext();
        int last = info.Length() - 1;
        ASSERT_GT(last, 0);
        int before = v8::HandleScope::NumberOfHandles(isolate);
        auto first = info[0];
        EXPECT_EQ(v8::HandleScope::NumberOfHandles(isolate), before + 1);
        EXPECT_EQ(*first, *info[0]);
        EXPECT_EQ(v8::HandleScope::NumberOfHandles(isolate), before + 1);
        {
            v8::HandleScope nested(isolate);
            EXPECT_EQ(info[last]->Int32Value(current).FromJust(), 42);
            EXPECT_TRUE(info[-1]->IsUndefined());
            EXPECT_TRUE(info.This()->IsObject());
            EXPECT_TRUE(info.Data()->IsObject());
        }
        // Reuse the nested scope's slots before reading the same handles.
        v8::Integer::New(isolate, 9);
        v8::Object::New(isolate);
        v8::Object::New(isolate);
        isolate->LowMemoryNotification();
        EXPECT_EQ(info[last]->Int32Value(current).FromJust(), 42);
        EXPECT_TRUE(info[info.Length()]->IsUndefined());
        EXPECT_TRUE(info.NewTarget()->IsUndefined());
        EXPECT_TRUE(info.Holder() == info.This());
        EXPECT_TRUE(info.Data() == info[0]);
        info.GetReturnValue().Set(info.This());
    };
    auto data = v8::Object::New(isolate());
    auto receiver = v8::Object::New(isolate());
    auto function = v8::Function::New(context, check, data).ToLocalChecked();
    for (int count : { 2, 16 }) {
        std::vector<v8::Local<v8::Value>> args(count, data);
        args.back() = v8::Integer::New(isolate(), 42);
        EXPECT_TRUE(function->Call(context, receiver, count, args.data()).ToLocalChecked() == receiver);
    }
}

TEST_F(V8Compat, FunctionCallbackArgumentsReceiverDataAndDefaultReturn)
{
    auto data = v8::Object::New(isolate());
    auto receiver = v8::Object::New(isolate());
    auto callback = v8::Function::New(context, [](const v8::FunctionCallbackInfo<v8::Value>& info) {
        EXPECT_EQ(info.Length(), 2);
        EXPECT_FALSE(info.IsConstructCall());
        EXPECT_TRUE(info.Holder() == info.This());
        EXPECT_TRUE(info[-1]->IsUndefined());
        EXPECT_TRUE(info[2]->IsUndefined());
        EXPECT_TRUE(info.Data()->IsObject());
        EXPECT_EQ(info[0]->Int32Value(info.GetIsolate()->GetCurrentContext()).FromJust(), 42);
        EXPECT_TRUE(info[1]->IsUndefined());
        info.GetReturnValue().Set(info.This()); }, data, 2).ToLocalChecked();
    v8::Local<v8::Value> arguments[] = { v8::Integer::New(isolate(), 42), v8::Undefined(isolate()) };
    EXPECT_TRUE(callback->Call(context, receiver, 2, arguments).ToLocalChecked() == receiver);
    auto noReturn = v8::Function::New(context, [](const v8::FunctionCallbackInfo<v8::Value>&) {}).ToLocalChecked();
    EXPECT_TRUE(noReturn->Call(context, receiver, 0, nullptr).ToLocalChecked()->IsUndefined());

    auto scopedCallback = [](const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto* isolate = info.GetIsolate();
        EXPECT_TRUE(info.GetReturnValue().Get()->IsUndefined());
        {
            v8::HandleScope nested(isolate);
            info.GetReturnValue().Set(v8::Number::New(isolate, 37.25));
        }
        // Reuse storage released by the nested scope before the callback returns.
        v8::Number::New(isolate, 99.5);
        isolate->LowMemoryNotification();
        EXPECT_DOUBLE_EQ(info.GetReturnValue().Get()->NumberValue(isolate->GetCurrentContext()).FromJust(), 37.25);
    };
    auto scopedReturn = v8::Function::New(context, scopedCallback).ToLocalChecked();
    EXPECT_DOUBLE_EQ(scopedReturn->Call(context, receiver, 0, nullptr).ToLocalChecked()->NumberValue(context).FromJust(), 37.25);
    auto scopedTemplate = v8::FunctionTemplate::New(isolate(), scopedCallback)->GetFunction(context).ToLocalChecked();
    EXPECT_DOUBLE_EQ(scopedTemplate->Call(context, receiver, 0, nullptr).ToLocalChecked()->NumberValue(context).FromJust(), 37.25);

    auto scopedObject = v8::Function::New(context, [](const v8::FunctionCallbackInfo<v8::Value>& info) {
                            auto* isolate = info.GetIsolate();
                            auto current = isolate->GetCurrentContext();
                            auto key = v8::String::NewFromUtf8(isolate, "answer").ToLocalChecked();
                            {
                                v8::HandleScope nested(isolate);
                                auto result = v8::Object::New(isolate);
                                EXPECT_TRUE(result->Set(current, key, v8::Integer::New(isolate, 42)).FromMaybe(false));
                                info.GetReturnValue().Set(result);
                            }
                            v8::Object::New(isolate);
                            isolate->LowMemoryNotification();
                        }).ToLocalChecked();
    auto objectResult = scopedObject->Call(context, receiver, 0, nullptr).ToLocalChecked();
    ASSERT_TRUE(objectResult->IsObject());
    EXPECT_EQ(objectResult.As<v8::Object>()->Get(context, str("answer")).ToLocalChecked()->Int32Value(context).FromJust(), 42);
}

TEST_F(V8Compat, StrictEqualityAndOwnPropertiesOfNativeRows)
{
    EXPECT_TRUE(eval("true")->IsTrue());
    EXPECT_TRUE(eval("false")->IsFalse());
    EXPECT_FALSE(eval("1")->IsTrue());
    EXPECT_FALSE(eval("0")->IsFalse());
    auto nan = eval("NaN");
    EXPECT_FALSE(nan->StrictEquals(nan));
    EXPECT_TRUE(eval("-0")->StrictEquals(eval("0")));
    EXPECT_TRUE(str("row")->StrictEquals(eval("'r' + 'ow'")));
    EXPECT_TRUE(eval("9007199254740993n")->StrictEquals(eval("9007199254740993n")));
    EXPECT_FALSE(eval("1")->StrictEquals(str("1")));
    EXPECT_FALSE(eval("Symbol('a')")->StrictEquals(eval("Symbol('a')")));

    auto base = eval("({set name(v){throw Error('setter')}, inherited: true})");
    v8::Local<v8::Name> keys[] = { str("name"), str("name"), str("__proto__"), str("1") };
    v8::Local<v8::Value> values[] = { str("old"), str("new"), eval("3"), eval("4") };
    auto row = v8::Object::New(isolate(), base, keys, values, 4);
    ASSERT_FALSE(row.IsEmpty());
    EXPECT_TRUE(row->GetPrototype()->StrictEquals(base));
    EXPECT_TRUE(row->Has(context, str("inherited")).FromJust());
    EXPECT_FALSE(row->HasOwnProperty(context, str("inherited")).FromJust());
    EXPECT_TRUE(row->HasOwnProperty(context, 1).FromJust());
    EXPECT_TRUE(row->HasOwnProperty(context, str("__proto__")).FromJust());
    EXPECT_TRUE(row->Get(context, str("name")).ToLocalChecked()->StrictEquals(str("new")));
    auto bare = v8::Object::New(isolate(), v8::Null(isolate()), nullptr, nullptr, 0);
    ASSERT_FALSE(bare.IsEmpty());
    EXPECT_TRUE(bare->GetPrototype()->IsNull());

    auto proxy = eval("new Proxy({}, {getOwnPropertyDescriptor(){throw new Error('lookup')}})").As<v8::Object>();
    v8::TryCatch caught(isolate());
    EXPECT_TRUE(proxy->HasOwnProperty(context, str("a")).IsNothing());
    EXPECT_TRUE(caught.HasCaught());
}

TEST_F(V8Compat, TaggedWrappersShareTheNativePointerAcrossHandleKinds)
{
    using Tag = v8::CppHeapPointerTag;
    using Object = v8::Object;
    constexpr auto first = static_cast<Tag>(7);
    constexpr auto last = static_cast<Tag>(9);
    constexpr v8::CppHeapPointerTagRange range(first, last);
    EXPECT_TRUE(range.CheckTagOf(14));
    EXPECT_TRUE(range.CheckTagOf(19));
    EXPECT_FALSE(range.CheckTagOf(20));
    auto type = v8::FunctionTemplate::New(isolate());
    type->InstanceTemplate()->SetInternalFieldCount(2);
    auto constructor = type->GetFunction(context).ToLocalChecked();
    auto wrapper = constructor->NewInstance(context).ToLocalChecked();
    auto sibling = constructor->NewInstance(context).ToLocalChecked();
    v8::Global<Object> persistent(isolate(), wrapper);
    v8::TracedReference<Object> traced(isolate(), wrapper);
    alignas(8) int data = 17;
    alignas(8) int replacement = 29;
    alignas(8) int field = 41;
    wrapper->SetInternalField(0, sibling);
    wrapper->SetAlignedPointerInInternalField(1, &field);
    EXPECT_EQ(nullptr, Object::Unwrap<first>(isolate(), wrapper));
    Object::Wrap<first>(isolate(), wrapper, &data);
    EXPECT_EQ(&data, (Object::Unwrap<first, int>(isolate(), persistent)));
    EXPECT_EQ(&data, Object::Unwrap<int>(isolate(), traced, range));
    EXPECT_EQ(nullptr, Object::Unwrap<last>(isolate(), wrapper));
    EXPECT_EQ(nullptr, Object::Unwrap<first>(isolate(), sibling));
    Object::Wrap(isolate(), persistent, &replacement, last);
    isolate()->LowMemoryNotification();
    EXPECT_EQ(&replacement, Object::Unwrap<int>(isolate(), wrapper, v8::kAnyCppHeapPointer));
    EXPECT_EQ(&replacement, Object::Unwrap<int>(isolate(), traced, range));
    EXPECT_TRUE(type->HasInstance(wrapper));
    EXPECT_EQ(2, wrapper->InternalFieldCount());
    EXPECT_EQ(sibling, wrapper->GetInternalField(0));
    EXPECT_EQ(&field, wrapper->GetAlignedPointerFromInternalField(1));
    Object::Wrap<last>(isolate(), traced, nullptr);
    EXPECT_EQ(nullptr, Object::Unwrap<last>(isolate(), persistent));
    traced.Reset();
    EXPECT_EQ(nullptr, Object::Unwrap<last>(isolate(), traced));
}

TEST_F(V8Compat, ObjectTemplateAttributesAndIndependentInternalFields)
{
    auto objectTemplate = v8::ObjectTemplate::New(isolate());
    EXPECT_EQ(objectTemplate->InternalFieldCount(), 0);
    objectTemplate->SetInternalFieldCount(2);
    objectTemplate->Set(str("fixed"), v8::Integer::New(isolate(), 42),
                        static_cast<v8::PropertyAttribute>(v8::ReadOnly | v8::DontEnum | v8::DontDelete));
    auto first = objectTemplate->NewInstance(context).ToLocalChecked();
    auto second = objectTemplate->NewInstance(context).ToLocalChecked();
    EXPECT_EQ(first->InternalFieldCount(), 2);
    EXPECT_EQ(second->InternalFieldCount(), 2);
    EXPECT_TRUE(first->GetInternalField(0).As<v8::Value>()->IsUndefined());
    first->SetAlignedPointerInInternalField(1, nullptr);
    EXPECT_EQ(first->GetAlignedPointerFromInternalField(1), nullptr);
    alignas(8) int nativeData = 9;
    first->SetInternalField(0, second);
    first->SetAlignedPointerInInternalField(1, &nativeData);
    EXPECT_TRUE(first->GetInternalField(0) == second);
    EXPECT_EQ(first->GetAlignedPointerFromInternalField(1), &nativeData);
    EXPECT_TRUE(second->GetInternalField(0).As<v8::Value>()->IsUndefined());
    second->SetAlignedPointerInInternalField(1, nullptr);
    EXPECT_EQ(second->GetAlignedPointerFromInternalField(1), nullptr);
    expose("object", first);
    EXPECT_TRUE(eval("object.fixed = 7; var d = Object.getOwnPropertyDescriptor(object, 'fixed'); object.fixed === 42 && !d.writable && !d.enumerable && !d.configurable && !delete object.fixed")->BooleanValue(isolate()));

    auto intercepted = v8::ObjectTemplate::New(isolate());
    intercepted->SetHandler(v8::NamedPropertyHandlerConfiguration(
        [](v8::Local<v8::Name> name, const v8::PropertyCallbackInfo<v8::Value>& info) {
            auto* isolate = info.GetIsolate();
            auto current = isolate->GetCurrentContext();
            auto key = v8::String::NewFromUtf8(isolate, "scoped").ToLocalChecked();
            EXPECT_TRUE(info.GetReturnValue().Get()->IsUndefined());
            if (!name->Equals(current, key).FromMaybe(false)) {
                info.GetReturnValue().Set(v8::Local<v8::Value>());
                return;
            }
            {
                v8::HandleScope nested(isolate);
                info.GetReturnValue().Set(v8::Number::New(isolate, 37.25));
            }
            v8::Number::New(isolate, 99.5);
            isolate->LowMemoryNotification();
        }));
    intercepted->Set(str("ordinary"), v8::Integer::New(isolate(), 42));
    auto interceptedObject = intercepted->NewInstance(context).ToLocalChecked();
    EXPECT_DOUBLE_EQ(interceptedObject->Get(context, str("scoped")).ToLocalChecked()->NumberValue(context).FromJust(), 37.25);
    EXPECT_EQ(interceptedObject->Get(context, str("ordinary")).ToLocalChecked()->Int32Value(context).FromJust(), 42);
}

TEST_F(V8Compat, NativeDataPropertiesAreReplacedPerInstance)
{
    auto shape = v8::ObjectTemplate::New(isolate());
    auto getter = [](v8::Local<v8::Name> key, const v8::PropertyCallbackInfo<v8::Value>& info) {
        EXPECT_TRUE(key->IsString() || key->IsSymbol());
        info.GetReturnValue().Set(info.Data());
    };
    auto symbol = v8::Symbol::New(isolate());
    shape->SetNativeDataProperty(str("count"), getter, nullptr, eval("7"));
    shape->SetNativeDataProperty(symbol, getter, nullptr, eval("8"), v8::ReadOnly);
    shape->SetNativeDataProperty(str("hidden"), getter, nullptr, eval("9"), v8::DontEnum);
    auto first = shape->NewInstance(context).ToLocalChecked();
    auto second = shape->NewInstance(context).ToLocalChecked();
    expose("first", first);
    expose("second", second);
    expose("symbol", symbol);
    EXPECT_TRUE(eval("first.count === 7 && first[symbol] === 8")->BooleanValue(isolate()));
    EXPECT_TRUE(eval("!Reflect.set(first,symbol,1) && first[symbol] === 8")->BooleanValue(isolate()));
    EXPECT_TRUE(eval("Object.defineProperty(first,symbol,{value:5}); first[symbol]===5 && second[symbol]===8")->BooleanValue(isolate()));
    EXPECT_TRUE(eval("var child=Object.create(first); child.count=12; child.count===12 && first.count===7")->BooleanValue(isolate()));
    EXPECT_TRUE(eval("first.count = 'assigned'; first.hidden = 10; first.count === 'assigned' && first.hidden === 10")->BooleanValue(isolate()));
    isolate()->LowMemoryNotification();
    EXPECT_TRUE(eval("second.count===7 && second.hidden===9 && Object.keys(first).join()==='count'")->BooleanValue(isolate()));
    EXPECT_TRUE(eval("first.count==='assigned' && delete first.count && !('count' in first)")->BooleanValue(isolate()));
}

TEST_F(V8Compat, TemplateAccessorReceivesThisAndData)
{
    auto objectTemplate = v8::ObjectTemplate::New(isolate());
    auto getter = v8::FunctionTemplate::New(isolate(), [](const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto ctx = info.GetIsolate()->GetCurrentContext();
        auto key = v8::String::NewFromUtf8(info.GetIsolate(), "stored").ToLocalChecked();
        info.GetReturnValue().Set(info.This()->Get(ctx, key).ToLocalChecked());
    });
    auto setter = v8::FunctionTemplate::New(isolate(), [](const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto ctx = info.GetIsolate()->GetCurrentContext();
        auto key = v8::String::NewFromUtf8(info.GetIsolate(), "stored").ToLocalChecked();
        EXPECT_TRUE(info.This()->Set(ctx, key, info[0]).FromMaybe(false));
        EXPECT_EQ(info.Data()->Int32Value(ctx).FromJust(), 9); }, v8::Integer::New(isolate(), 9));
    objectTemplate->SetAccessorProperty(str("value"), getter, setter, v8::DontEnum);
    expose("object", objectTemplate->NewInstance(context).ToLocalChecked());
    EXPECT_EQ(eval("object.value = 42; object.value")->Int32Value(context).FromJust(), 42);
    EXPECT_TRUE(eval("!Object.getOwnPropertyDescriptor(object, 'value').enumerable")->BooleanValue(isolate()));
}

TEST_F(V8Compat, FunctionTemplateCachesPerContextAndSupportsInheritance)
{
    auto parent = v8::FunctionTemplate::New(isolate());
    parent->PrototypeTemplate()->Set(str("inherited"), v8::Integer::New(isolate(), 42));
    auto child = v8::FunctionTemplate::New(isolate());
    child->SetClassName(str("Child"));
    child->Inherit(parent);
    child->InstanceTemplate()->SetInternalFieldCount(1);
    auto first = child->GetFunction(context).ToLocalChecked();
    EXPECT_TRUE(first == child->GetFunction(context).ToLocalChecked());
    auto second = v8::Context::New(isolate());
    EXPECT_TRUE(first != child->GetFunction(second).ToLocalChecked());
    expose("Parent", parent->GetFunction(context).ToLocalChecked());
    expose("Child", first);
    auto instance = eval("globalThis.instance = new Child(); instance");
    EXPECT_TRUE(child->HasInstance(instance));
    EXPECT_TRUE(parent->HasInstance(instance));
    EXPECT_FALSE(child->HasInstance(v8::Object::New(isolate())));
    EXPECT_FALSE(child->HasInstance(v8::Integer::New(isolate(), 42)));
    EXPECT_EQ(instance.As<v8::Object>()->InternalFieldCount(), 1);
    EXPECT_TRUE(eval("instance.inherited === 42 && instance instanceof Parent && instance instanceof Child && Child.name === 'Child'")->BooleanValue(isolate()));
}

TEST_F(V8Compat, FunctionTemplateLengthReadOnlyAndRemovedPrototype)
{
    auto constructor = v8::FunctionTemplate::New(isolate(), nullptr, {}, {}, 2);
    constructor->SetLength(3);
    constructor->ReadOnlyPrototype();
    expose("Ctor", constructor->GetFunction(context).ToLocalChecked());
    EXPECT_TRUE(eval("Ctor.length === 3 && !Object.getOwnPropertyDescriptor(Ctor, 'prototype').writable")->BooleanValue(isolate()));
    auto callable = v8::FunctionTemplate::New(isolate());
    callable->RemovePrototype();
    expose("Callable", callable->GetFunction(context).ToLocalChecked());
    EXPECT_TRUE(eval("!Object.prototype.hasOwnProperty.call(Callable, 'prototype') && Callable() === globalThis && (() => { try { new Callable(); return false; } catch (e) { return e instanceof TypeError; } })()")->BooleanValue(isolate()));
}

TEST_F(V8Compat, ConstructorCallbackReceivesConstructFlagAndReceiver)
{
    auto constructor = v8::FunctionTemplate::New(isolate(), [](const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto ctx = info.GetIsolate()->GetCurrentContext();
        auto key = v8::String::NewFromUtf8(info.GetIsolate(), "constructed").ToLocalChecked();
        EXPECT_TRUE(info.This()->Set(ctx, key, v8::Boolean::New(info.GetIsolate(), info.IsConstructCall())).FromMaybe(false));
        auto target = v8::String::NewFromUtf8Literal(info.GetIsolate(), "target");
        EXPECT_TRUE(info.This()->Set(ctx, target, info.NewTarget()).FromMaybe(false));
        info.GetReturnValue().Set(info[0]);
    });
    expose("Ctor", constructor->GetFunction(context).ToLocalChecked());
    EXPECT_TRUE(eval("new Ctor(7).constructed === true && Ctor(7) === 7")->BooleanValue(isolate()));
    EXPECT_TRUE(eval("target === undefined && new Ctor().target === Ctor")->BooleanValue(isolate()));
    EXPECT_TRUE(eval("class Child extends Ctor {}; new Child().target === Child")->BooleanValue(isolate()));
    EXPECT_TRUE(eval("var replacement = {}; new Ctor(replacement) === replacement")->BooleanValue(isolate()));
}

TEST_F(V8Compat, PromiseResolverSettlesOnlyOnce)
{
    auto resolver = v8::Promise::Resolver::New(context).ToLocalChecked();
    auto promise = resolver->GetPromise();
    EXPECT_EQ(promise->State(), v8::Promise::kPending);
    ASSERT_TRUE(resolver->Resolve(context, v8::Integer::New(isolate(), 42)).FromMaybe(false));
    EXPECT_EQ(promise->State(), v8::Promise::kFulfilled);
    EXPECT_EQ(promise->Result()->Int32Value(context).FromJust(), 42);
    ASSERT_TRUE(resolver->Reject(context, str("ignored")).FromMaybe(false));
    ASSERT_TRUE(resolver->Resolve(context, v8::Integer::New(isolate(), 7)).FromMaybe(false));
    EXPECT_EQ(promise->State(), v8::Promise::kFulfilled);
    EXPECT_EQ(promise->Result()->Int32Value(context).FromJust(), 42);
}

TEST_F(V8Compat, PromiseResolverAdoptsThenables)
{
    isolate()->SetMicrotasksPolicy(v8::MicrotasksPolicy::kExplicit);
    auto resolver = v8::Promise::Resolver::New(context).ToLocalChecked();
    auto promise = resolver->GetPromise();
    auto thenable = eval("({ then(resolve) { resolve(42); } })");
    ASSERT_TRUE(resolver->Resolve(context, thenable).FromMaybe(false));
#if defined(ESCARGOT_V8_COMPAT_COBALT)
    EXPECT_EQ(promise->State(), v8::Promise::kFulfilled);
#else
    EXPECT_EQ(promise->State(), v8::Promise::kPending);
#endif
    isolate()->PerformMicrotaskCheckpoint();
    EXPECT_EQ(promise->State(), v8::Promise::kFulfilled);
    EXPECT_TRUE(promise->Result()->IsNumber());
    EXPECT_EQ(promise->Result()->Int32Value(context).FromMaybe(-1), 42);
}

TEST_F(V8Compat, PromiseSelfResolutionRejects)
{
    auto resolver = v8::Promise::Resolver::New(context).ToLocalChecked();
    auto promise = resolver->GetPromise();
    ASSERT_TRUE(resolver->Resolve(context, promise).FromMaybe(false));
    EXPECT_EQ(promise->State(), v8::Promise::kRejected);
    expose("reason", promise->Result());
    EXPECT_TRUE(eval("reason instanceof TypeError")->BooleanValue(isolate()));
}

TEST_F(V8Compat, PromiseResolverClonesShareSettlementState)
{
    v8::Global<v8::Promise::Resolver> saved;
    v8::Global<v8::Promise> promise;
    {
        v8::HandleScope inner(isolate());
        auto resolver = v8::Promise::Resolver::New(context).ToLocalChecked();
        saved.Reset(isolate(), resolver);
        promise.Reset(isolate(), resolver->GetPromise());
    }
    isolate()->LowMemoryNotification();
    auto first = saved.Get(isolate());
    auto second = saved.Get(isolate());
    ASSERT_TRUE(first->Reject(context, str("first")).FromMaybe(false));
    ASSERT_TRUE(second->Resolve(context, v8::Integer::New(isolate(), 42)).FromMaybe(false));
    EXPECT_EQ(promise.Get(isolate())->State(), v8::Promise::kRejected);
    EXPECT_EQ(text(promise.Get(isolate())->Result()), "first");
}

TEST_F(V8Compat, PromiseResolutionRejectsThrowingThenGetter)
{
    auto resolver = v8::Promise::Resolver::New(context).ToLocalChecked();
    auto thenable = eval("({ get then() { throw 'then getter'; } })");
    v8::TryCatch caught(isolate());
    ASSERT_TRUE(resolver->Resolve(context, thenable).FromMaybe(false));
    ASSERT_TRUE(caught.HasCaught());
    EXPECT_EQ(text(caught.Exception()), "then getter");
    EXPECT_EQ(resolver->GetPromise()->State(), v8::Promise::kRejected);
    EXPECT_EQ(text(resolver->GetPromise()->Result()), "then getter");
    caught.Reset();
    EXPECT_EQ(eval("42")->Int32Value(context).FromJust(), 42);
}

TEST_F(V8Compat, PromiseResolverAdoptsPendingPromise)
{
    isolate()->SetMicrotasksPolicy(v8::MicrotasksPolicy::kExplicit);
    auto source = v8::Promise::Resolver::New(context).ToLocalChecked();
    auto target = v8::Promise::Resolver::New(context).ToLocalChecked();
    ASSERT_TRUE(target->Resolve(context, source->GetPromise()).FromMaybe(false));
    isolate()->PerformMicrotaskCheckpoint();
    EXPECT_EQ(target->GetPromise()->State(), v8::Promise::kPending);
    ASSERT_TRUE(source->Resolve(context, v8::Integer::New(isolate(), 42)).FromMaybe(false));
    isolate()->PerformMicrotaskCheckpoint();
    EXPECT_EQ(target->GetPromise()->State(), v8::Promise::kFulfilled);
    EXPECT_EQ(target->GetPromise()->Result()->Int32Value(context).FromJust(), 42);
}

TEST_F(V8Compat, PromiseCallbackThrowRejectsChainWithoutCppException)
{
    auto resolver = v8::Promise::Resolver::New(context).ToLocalChecked();
    auto callback = v8::Function::New(context, [](const v8::FunctionCallbackInfo<v8::Value>& info) {
                        auto message = v8::String::NewFromUtf8(info.GetIsolate(), "rejected chain").ToLocalChecked();
                        info.GetIsolate()->ThrowException(message);
                    }).ToLocalChecked();
    auto chained = resolver->GetPromise()->Then(context, callback).ToLocalChecked();
    v8::TryCatch caught(isolate());
    ASSERT_TRUE(resolver->Resolve(context, v8::Integer::New(isolate(), 42)).FromMaybe(false));
    EXPECT_FALSE(caught.HasCaught());
    EXPECT_EQ(chained->State(), v8::Promise::kRejected);
    EXPECT_EQ(text(chained->Result()), "rejected chain");
}

TEST_F(V8Compat, PromiseThenCallbacksAndRejectionChains)
{
    auto resolver = v8::Promise::Resolver::New(context).ToLocalChecked();
    auto onFulfilled = v8::Function::New(context, [](const v8::FunctionCallbackInfo<v8::Value>& info) {
                           auto ctx = info.GetIsolate()->GetCurrentContext();
                           info.GetReturnValue().Set(v8::Integer::New(info.GetIsolate(), info[0]->Int32Value(ctx).FromJust() + 1));
                       }).ToLocalChecked();
    auto chained = resolver->GetPromise()->Then(context, onFulfilled).ToLocalChecked();
    EXPECT_EQ(chained->State(), v8::Promise::kPending);
    ASSERT_TRUE(resolver->Resolve(context, v8::Integer::New(isolate(), 41)).FromMaybe(false));
    EXPECT_EQ(chained->State(), v8::Promise::kFulfilled);
    EXPECT_EQ(chained->Result()->Int32Value(context).FromJust(), 42);
    auto rejected = v8::Promise::Resolver::New(context).ToLocalChecked();
    auto onRejected = v8::Function::New(context, [](const v8::FunctionCallbackInfo<v8::Value>& info) {
                          info.GetReturnValue().Set(info[0]);
                      }).ToLocalChecked();
    auto identity = v8::Function::New(context, [](const v8::FunctionCallbackInfo<v8::Value>& info) {
                        info.GetReturnValue().Set(info[0]);
                    }).ToLocalChecked();
    auto recovered = rejected->GetPromise()->Then(context, identity, onRejected).ToLocalChecked();
    ASSERT_TRUE(rejected->Reject(context, str("handled")).FromMaybe(false));
    EXPECT_EQ(recovered->State(), v8::Promise::kFulfilled);
    EXPECT_EQ(text(recovered->Result()), "handled");
}

TEST_F(V8Compat, NativeMicrotasksShareThePromiseQueue)
{
    isolate()->SetMicrotasksPolicy(v8::MicrotasksPolicy::kExplicit);
    std::string events;
    isolate()->SetData(0, &events);
    auto completed = [](v8::Isolate* isolate, void* data) {
        EXPECT_TRUE(v8::MicrotasksScope::IsRunningMicrotasks(isolate));
        static_cast<std::string*>(data)->push_back('D');
    };
    isolate()->AddMicrotasksCompletedCallback(completed, &events);
    auto task = [](void* data) {
        auto* isolate = v8::Isolate::GetCurrent();
        EXPECT_TRUE(v8::MicrotasksScope::IsRunningMicrotasks(isolate));
        static_cast<std::string*>(isolate->GetData(0))->push_back(*static_cast<char*>(data));
    };
    char first = 'A';
    char last = 'B';
    isolate()->EnqueueMicrotask(task, &first);
    {
        v8::HandleScope scope(isolate());
        auto f = v8::Function::New(context, [](const v8::FunctionCallbackInfo<v8::Value>& args) {
                     static_cast<std::string*>(args.GetIsolate()->GetData(0))->push_back('F');
                 }).ToLocalChecked();
        expose("f", f);
        eval("Promise.resolve(1).then(f)");
        isolate()->EnqueueMicrotask(f);
    }
    isolate()->EnqueueMicrotask(task, &last);
    isolate()->LowMemoryNotification();
    EXPECT_TRUE(events.empty());
    isolate()->PerformMicrotaskCheckpoint();
    EXPECT_EQ(events, "AFFBD");
    isolate()->PerformMicrotaskCheckpoint();
    EXPECT_EQ(events, "AFFBDD");
    isolate()->RemoveMicrotasksCompletedCallback(completed, &events);
    isolate()->PerformMicrotaskCheckpoint();
    EXPECT_EQ(events, "AFFBDD");
    isolate()->SetData(0, nullptr);
}

TEST_F(V8Compat, PromiseCallbacksTrackResolutionAndLateHandlers)
{
    isolate()->SetMicrotasksPolicy(v8::MicrotasksPolicy::kExplicit);
    std::string events;
    isolate()->SetData(0, &events);
    isolate()->SetPromiseRejectCallback([](v8::PromiseRejectMessage message) {
        auto* isolate = message.GetPromise()->GetIsolate();
        auto& events = *static_cast<std::string*>(isolate->GetData(0));
        events.push_back('0' + static_cast<int>(message.GetEvent()));
        EXPECT_EQ(message.GetValue().IsEmpty(), message.GetEvent() == v8::kPromiseHandlerAddedAfterReject);
    });
    auto p = eval("Promise.reject(8)").As<v8::Promise>();
    EXPECT_FALSE(p->HasHandler());
    auto handler = eval("() => 0").As<v8::Function>();
    auto q = p->Catch(context, handler).ToLocalChecked();
    auto other = p->Catch(context, handler).ToLocalChecked();
    EXPECT_TRUE(p->HasHandler());
    EXPECT_FALSE(q->HasHandler());
    auto r = v8::Promise::Resolver::New(context).ToLocalChecked();
    r->GetPromise()->MarkAsHandled();
    r->Reject(context, str("quiet")).Check();
    EXPECT_TRUE(r->GetPromise()->HasHandler());
    eval("new Promise((resolve, reject) => { resolve(1); reject(2); resolve(3) })");
    isolate()->PerformMicrotaskCheckpoint();
    EXPECT_EQ(other->State(), v8::Promise::kFulfilled);
    EXPECT_EQ(events, "0123");
    isolate()->SetPromiseRejectCallback(nullptr);
    events.clear();
    isolate()->SetPromiseHook([](v8::PromiseHookType type, v8::Local<v8::Promise> promise, v8::Local<v8::Value> parent) {
        auto& events = *static_cast<std::string*>(promise->GetIsolate()->GetData(0));
        events.push_back("irba"[static_cast<int>(type)]);
        if (!parent.IsEmpty() && parent->IsPromise())
            events.push_back('p');
    });
    eval("Promise.resolve(1).then(x => x + 1)");
    isolate()->PerformMicrotaskCheckpoint();
    EXPECT_EQ(events, "iripbra");
    isolate()->SetPromiseHook(nullptr);
    isolate()->SetData(0, nullptr);
}

TEST_F(V8Compat, AutomaticMicrotasksWaitForOutermostApiCall)
{
    EXPECT_EQ(isolate()->GetMicrotasksPolicy(), v8::MicrotasksPolicy::kAuto);
    auto callback = v8::Function::New(context, [](const v8::FunctionCallbackInfo<v8::Value>& info) {
                        auto ctx = info.GetIsolate()->GetCurrentContext();
                        auto source = v8::String::NewFromUtf8(info.GetIsolate(), "events.push('native')").ToLocalChecked();
                        EXPECT_FALSE(v8::Script::Compile(ctx, source).ToLocalChecked()->Run(ctx).IsEmpty());
                    }).ToLocalChecked();
    expose("native", callback);
    eval("var events = []; Promise.resolve().then(() => { events.push('first'); Promise.resolve().then(() => events.push('second')); }); native(); events.push('script');");
    EXPECT_EQ(text(eval("events.join(',')")), "native,script,first,second");
}

TEST_F(V8Compat, ExplicitMicrotasksNeedCheckpoint)
{
    isolate()->SetMicrotasksPolicy(v8::MicrotasksPolicy::kExplicit);
    eval("var answer = 0; Promise.resolve(41).then(x => answer = x + 1)");
    EXPECT_EQ(eval("answer")->Int32Value(context).FromJust(), 0);
    v8::MicrotasksScope::PerformCheckpoint(isolate());
    EXPECT_EQ(eval("answer")->Int32Value(context).FromJust(), 42);
    isolate()->PerformMicrotaskCheckpoint();
    EXPECT_EQ(eval("answer")->Int32Value(context).FromJust(), 42);
}

TEST_F(V8Compat, ScopedMicrotasksWaitForOutermostRunScope)
{
    isolate()->SetMicrotasksPolicy(v8::MicrotasksPolicy::kScoped);
    eval("var answer = 0");
    {
        v8::MicrotasksScope outer(isolate(), v8::MicrotasksScope::kRunMicrotasks);
        {
            v8::MicrotasksScope inner(isolate(), v8::MicrotasksScope::kRunMicrotasks);
            eval("Promise.resolve(41).then(x => answer = x + 1)");
        }
        isolate()->PerformMicrotaskCheckpoint();
        EXPECT_EQ(eval("answer")->Int32Value(context).FromJust(), 0);
    }
    EXPECT_EQ(eval("answer")->Int32Value(context).FromJust(), 42);
    {
        v8::MicrotasksScope noRun(isolate(), v8::MicrotasksScope::kDoNotRunMicrotasks);
        eval("Promise.resolve().then(() => answer = 7)");
    }
    EXPECT_EQ(eval("answer")->Int32Value(context).FromJust(), 42);
    isolate()->PerformMicrotaskCheckpoint();
    EXPECT_EQ(eval("answer")->Int32Value(context).FromJust(), 7);
}

TEST_F(V8Compat, ReentrantCheckpointDoesNotReorderMicrotasks)
{
    isolate()->SetMicrotasksPolicy(v8::MicrotasksPolicy::kExplicit);
    auto checkpoint = v8::Function::New(context, [](const v8::FunctionCallbackInfo<v8::Value>& info) {
                          info.GetIsolate()->PerformMicrotaskCheckpoint();
                      }).ToLocalChecked();
    expose("checkpoint", checkpoint);
    eval("var events = []; Promise.resolve().then(() => { events.push('start'); checkpoint(); events.push('end'); }); Promise.resolve().then(() => events.push('next'));");
    isolate()->PerformMicrotaskCheckpoint();
    EXPECT_EQ(text(eval("events.join(',')")), "start,end,next");
}


TEST_F(V8Compat, ThrowExceptionReturnsUndefinedAndPreservesThrownValue)
{
    auto callback = v8::Function::New(context, [](const v8::FunctionCallbackInfo<v8::Value>& info) {
                        EXPECT_TRUE(info.GetIsolate()->ThrowException(info[0])->IsUndefined());
                    }).ToLocalChecked();
    expose("native", callback);
    EXPECT_TRUE(eval("var thrown = {}; try { native(thrown); } catch (e) { e === thrown; }")->BooleanValue(isolate()));
    EXPECT_TRUE(eval("try { native(undefined); } catch (e) { e === undefined; }")->BooleanValue(isolate()));
    v8::TryCatch caught(isolate());
    EXPECT_TRUE(caught.ReThrow().IsEmpty());
}

TEST_F(V8Compat, FunctionCallbackBoxesPrimitiveReceivers)
{
    auto callback = v8::Function::New(context, [](const v8::FunctionCallbackInfo<v8::Value>& info) {
                        EXPECT_TRUE(info.This()->IsObject());
                        info.GetReturnValue().Set(info.This());
                    }).ToLocalChecked();
    expose("native", callback);
    expose("withoutCallback", v8::FunctionTemplate::New(isolate())->GetFunction(context).ToLocalChecked());
    EXPECT_TRUE(eval("native.call(7) instanceof Number && native.call(7).valueOf() === 7")->BooleanValue(isolate()));
    EXPECT_TRUE(eval("native.call('text') instanceof String && native.call('text').valueOf() === 'text'")->BooleanValue(isolate()));
    EXPECT_TRUE(eval("native.call(true) instanceof Boolean && native.call(true).valueOf() === true")->BooleanValue(isolate()));
    EXPECT_TRUE(eval("native.call(null) === globalThis && native.call(undefined) === globalThis")->BooleanValue(isolate()));
    EXPECT_TRUE(eval("withoutCallback.call(7).valueOf() === 7 && withoutCallback() === globalThis")->BooleanValue(isolate()));
}

TEST_F(V8Compat, FunctionTemplateHasInstanceUsesOriginInsteadOfPrototype)
{
    auto parent = v8::FunctionTemplate::New(isolate());
    auto child = v8::FunctionTemplate::New(isolate());
    child->Inherit(parent);
    expose("Ctor", child->GetFunction(context).ToLocalChecked());
    auto instance = eval("globalThis.instance = new Ctor(); instance");
    EXPECT_TRUE(child->HasInstance(instance));
    EXPECT_TRUE(parent->HasInstance(instance));
    EXPECT_FALSE(child->HasInstance(eval("Object.create(Ctor.prototype)")));
    EXPECT_FALSE(child->HasInstance(eval("new Proxy(instance, {})")));
    eval("Object.setPrototypeOf(instance, null); Object.defineProperty(Ctor, Symbol.hasInstance, { value() { throw 'must not run'; } });");
    v8::TryCatch caught(isolate());
    EXPECT_TRUE(child->HasInstance(instance));
    EXPECT_TRUE(parent->HasInstance(instance));
    EXPECT_FALSE(caught.HasCaught());
}

TEST_F(V8Compat, FunctionTemplateOriginSurvivesFieldsContextsAndCollection)
{
    auto constructor = v8::FunctionTemplate::New(isolate());
    constructor->InstanceTemplate()->SetInternalFieldCount(1);
    auto other = v8::Context::New(isolate());
    v8::Global<v8::Object> saved;
    {
        v8::HandleScope inner(isolate());
        v8::Context::Scope entered(other);
        auto object = constructor->InstanceTemplate()->NewInstance(other).ToLocalChecked();
        object->SetInternalField(0, v8::Integer::New(isolate(), 42));
        saved.Reset(isolate(), object);
    }
    isolate()->LowMemoryNotification();
    auto object = saved.Get(isolate());
    EXPECT_TRUE(constructor->HasInstance(object));
    EXPECT_EQ(object->InternalFieldCount(), 1);
    EXPECT_EQ(object->GetInternalField(0).As<v8::Value>()->Int32Value(context).FromJust(), 42);
}

TEST_F(V8Compat, PromiseResolverCanSettleWhileAdoptionIsPending)
{
    isolate()->SetMicrotasksPolicy(v8::MicrotasksPolicy::kExplicit);
    auto resolver = v8::Promise::Resolver::New(context).ToLocalChecked();
    auto thenable = eval("({ then(resolve) { globalThis.finish = resolve; } })");
    ASSERT_TRUE(resolver->Resolve(context, thenable).FromMaybe(false));
    EXPECT_EQ(resolver->GetPromise()->State(), v8::Promise::kPending);
    ASSERT_TRUE(resolver->Resolve(context, v8::Integer::New(isolate(), 7)).FromMaybe(false));
    isolate()->PerformMicrotaskCheckpoint();
    isolate()->PerformMicrotaskCheckpoint();
    EXPECT_EQ(resolver->GetPromise()->State(), v8::Promise::kFulfilled);
    EXPECT_EQ(resolver->GetPromise()->Result()->Int32Value(context).FromJust(), 7);
    auto source = v8::Promise::Resolver::New(context).ToLocalChecked();
    auto target = v8::Promise::Resolver::New(context).ToLocalChecked();
    ASSERT_TRUE(target->Resolve(context, source->GetPromise()).FromMaybe(false));
    ASSERT_TRUE(target->Reject(context, str("wins")).FromMaybe(false));
    isolate()->PerformMicrotaskCheckpoint();
    EXPECT_EQ(target->GetPromise()->State(), v8::Promise::kRejected);
    EXPECT_EQ(text(target->GetPromise()->Result()), "wins");
}

TEST_F(V8Compat, ApiPromiseCheckpointMatchesSelectedMode)
{
    isolate()->SetMicrotasksPolicy(v8::MicrotasksPolicy::kExplicit);
    auto identity = v8::Function::New(context, [](const v8::FunctionCallbackInfo<v8::Value>& info) {
                        info.GetReturnValue().Set(info[0]);
                    }).ToLocalChecked();
    auto source = v8::Promise::Resolver::New(context).ToLocalChecked();
    auto chained = source->GetPromise()->Then(context, identity).ToLocalChecked();
    ASSERT_TRUE(source->Resolve(context, v8::Integer::New(isolate(), 42)).FromMaybe(false));
#if defined(ESCARGOT_V8_COMPAT_COBALT)
    EXPECT_EQ(chained->State(), v8::Promise::kFulfilled);
#else
    EXPECT_EQ(chained->State(), v8::Promise::kPending);
#endif
    isolate()->PerformMicrotaskCheckpoint();
    EXPECT_EQ(chained->Result()->Int32Value(context).FromJust(), 42);
    auto rejected = v8::Promise::Resolver::New(context).ToLocalChecked();
    auto recovered = rejected->GetPromise()->Then(context, identity, identity).ToLocalChecked();
    ASSERT_TRUE(rejected->Reject(context, str("handled")).FromMaybe(false));
#if defined(ESCARGOT_V8_COMPAT_COBALT)
    EXPECT_EQ(recovered->State(), v8::Promise::kFulfilled);
#else
    EXPECT_EQ(recovered->State(), v8::Promise::kPending);
#endif
    isolate()->PerformMicrotaskCheckpoint();
    EXPECT_EQ(text(recovered->Result()), "handled");
    eval("var unrelated = 0; Promise.resolve().then(() => unrelated = 1)");
    auto empty = v8::Promise::Resolver::New(context).ToLocalChecked();
    ASSERT_TRUE(empty->Resolve(context, v8::Integer::New(isolate(), 7)).FromMaybe(false));
    EXPECT_EQ(eval("unrelated")->Int32Value(context).FromJust(), 0);
    isolate()->PerformMicrotaskCheckpoint();
    EXPECT_EQ(eval("unrelated")->Int32Value(context).FromJust(), 1);

    auto ordered = v8::Promise::Resolver::New(context).ToLocalChecked();
    expose("ordered", ordered->GetPromise());
    eval("var events = []; ordered.then(() => { events.push('first'); Promise.resolve().then(() => events.push('child')); }); ordered.then(() => events.push('second'));");
    ASSERT_TRUE(ordered->Resolve(context, v8::Integer::New(isolate(), 42)).FromMaybe(false));
#if defined(ESCARGOT_V8_COMPAT_COBALT)
    EXPECT_EQ(text(eval("events.join(',')")), "first,child,second");
#else
    EXPECT_EQ(text(eval("events.join(',')")), "");
#endif
    isolate()->PerformMicrotaskCheckpoint();
#if defined(ESCARGOT_V8_COMPAT_COBALT)
    EXPECT_EQ(text(eval("events.join(',')")), "first,child,second");
#else
    EXPECT_EQ(text(eval("events.join(',')")), "first,second,child");
#endif

    isolate()->SetMicrotasksPolicy(v8::MicrotasksPolicy::kScoped);
    auto scoped = v8::Promise::Resolver::New(context).ToLocalChecked();
    auto scopedChain = scoped->GetPromise()->Then(context, identity).ToLocalChecked();
    {
        v8::MicrotasksScope runScope(isolate(), v8::MicrotasksScope::kRunMicrotasks);
        ASSERT_TRUE(scoped->Resolve(context, v8::Integer::New(isolate(), 42)).FromMaybe(false));
        EXPECT_EQ(scopedChain->State(), v8::Promise::kPending);
    }
    EXPECT_EQ(scopedChain->State(), v8::Promise::kFulfilled);
    EXPECT_EQ(scopedChain->Result()->Int32Value(context).FromJust(), 42);
}

TEST_F(V8Compat, MessageTextIncludesUncaughtPrefix)
{
    v8::TryCatch caught(isolate());
    EXPECT_TRUE(run("throw 'text'", context).IsEmpty());
    EXPECT_EQ(text(caught.Message()->Get()), "Uncaught text");
    caught.Reset();
    EXPECT_TRUE(run("throw undefined", context).IsEmpty());
    EXPECT_EQ(text(caught.Message()->Get()), "Uncaught undefined");
    caught.Reset();
    EXPECT_TRUE(run("throw new TypeError('failure')", context).IsEmpty());
    EXPECT_EQ(text(caught.Message()->Get()), "Uncaught TypeError: failure");
    caught.Reset();
}

#if defined(ESCARGOT_TEST_V8_COMPAT)
class V8CompatSafety : public V8Compat {};

class V8CompatModules : public V8Compat {
public:
    using V8Compat::text;

protected:
    v8::Local<v8::Module> compile(const char* name, const char* body)
    {
        v8::ScriptOrigin origin(str(name), 0, 0, false, -1, {}, false, false, true);
        v8::ScriptCompiler::Source source(str(body), origin);
        return v8::ScriptCompiler::CompileModule(isolate(), &source).ToLocalChecked();
    }

    static v8::MaybeLocal<v8::Module> resolve(v8::Local<v8::Context> context, v8::Local<v8::String> name,
                                              v8::Local<v8::FixedArray> attributes, v8::Local<v8::Module>)
    {
        auto* self = static_cast<V8CompatModules*>(context->GetIsolate()->GetData(0));
        EXPECT_EQ(attributes->Length(), 0);
        ++self->resolutions;
        auto key = self->text(name);
        if (key == "first")
            return self->first;
        if (key == "second")
            return self->second;
        if (key == "main")
            return self->main;
        context->GetIsolate()->ThrowException(name);
        return {};
    }

    void SetUp() override
    {
        V8Compat::SetUp();
        isolate()->SetData(0, this);
    }

    void TearDown() override
    {
        isolate()->SetData(0, nullptr);
    }

    int resolutions = 0;
    v8::Local<v8::Module> main;
    v8::Local<v8::Module> first;
    v8::Local<v8::Module> second;
};

TEST_F(V8CompatModules, NativeExportsAndHostMetadata)
{
    auto name = str("answer");
    first = v8::Module::CreateSyntheticModule(isolate(), str("host"), v8::MemorySpan<const v8::Local<v8::String>>(&name, 1),
                                              [](v8::Local<v8::Context> context, v8::Local<v8::Module> module) -> v8::MaybeLocal<v8::Value> {
                                                  auto* isolate = context->GetIsolate();
                                                  module->SetSyntheticModuleExport(isolate, v8::String::NewFromUtf8Literal(isolate, "answer"), v8::Integer::New(isolate, 40)).Check();
                                                  auto resolver = v8::Promise::Resolver::New(context).ToLocalChecked();
                                                  resolver->Resolve(context, v8::Undefined(isolate)).Check();
                                                  return resolver->GetPromise();
                                              });
    ASSERT_TRUE(first->IsSyntheticModule());
    isolate()->SetHostInitializeImportMetaObjectCallback([](v8::Local<v8::Context> context, v8::Local<v8::Module>, v8::Local<v8::Object> meta) {
        auto* isolate = context->GetIsolate();
        meta->Set(context, v8::String::NewFromUtf8Literal(isolate, "offset"), v8::Integer::New(isolate, 2)).Check();
    });
    main = compile("main", "import {answer} from 'first'; export const n = answer + import.meta.offset");
    ASSERT_TRUE(main->InstantiateModule(context, resolve).FromJust());
    isolate()->LowMemoryNotification();
    EXPECT_EQ(main->Evaluate(context).ToLocalChecked().As<v8::Promise>()->State(), v8::Promise::kFulfilled);
    EXPECT_EQ(text(main->GetModuleNamespace().As<v8::Object>()->Get(context, str("n")).ToLocalChecked()), "42");
    auto ns = first->GetModuleNamespace().As<v8::Object>();
    first->SetSyntheticModuleExport(isolate(), name, v8::Integer::New(isolate(), 51)).Check();
    EXPECT_EQ(text(ns->Get(context, name).ToLocalChecked()), "51");
    v8::TryCatch caught(isolate());
    EXPECT_TRUE(first->SetSyntheticModuleExport(isolate(), str("unknown"), name).IsNothing());
    EXPECT_TRUE(caught.HasCaught());
}

TEST_F(V8CompatModules, DynamicImportForwardsHostOptionsAndAttributes)
{
    isolate()->SetHostImportModuleDynamicallyCallback([](v8::Local<v8::Context> context, v8::Local<v8::Data> options, v8::Local<v8::Value> resource,
                                                         v8::Local<v8::String> specifier, v8::Local<v8::FixedArray> attributes) -> v8::MaybeLocal<v8::Promise> {
        auto* self = static_cast<V8CompatModules*>(context->GetIsolate()->GetData(0));
        EXPECT_EQ(self->text(resource), "host.js");
        EXPECT_EQ(self->text(specifier), "data");
        EXPECT_EQ(attributes->Length(), 2);
        EXPECT_EQ(self->text(attributes->Get(context, 1).As<v8::Value>()), "json");
        auto resolver = v8::Promise::Resolver::New(context).ToLocalChecked();
        resolver->Resolve(context, options.As<v8::PrimitiveArray>()->Get(context->GetIsolate(), 0)).Check();
        return resolver->GetPromise();
    });
    auto options = v8::PrimitiveArray::New(isolate(), 1);
    options->Set(isolate(), 0, str("loaded"));
    v8::ScriptOrigin origin(str("host.js"), 0, 0, false, -1, {}, false, false, false, options);
    for (auto* source : {
             "import('data', {with: {type: 'json'}})",
             R"JS(eval("import('data', {with: {type: 'json'}})"))JS",
             R"JS((0, eval)("import('data', {with: {type: 'json'}})"))JS",
             R"JS(Function("return import('data', {with: {type: 'json'}})")())JS" }) {
        auto script = v8::Script::Compile(context, str(source), &origin).ToLocalChecked();
        auto result = script->Run(context).ToLocalChecked().As<v8::Promise>();
        EXPECT_EQ(result->State(), v8::Promise::kFulfilled);
        EXPECT_EQ(text(result->Result()), "loaded");
    }
}

TEST_F(V8CompatModules, ErrorsReachTheHostAtTheRightStage)
{
    main = compile("main", "import 'unknown'");
    {
        v8::TryCatch caught(isolate());
        EXPECT_TRUE(main->InstantiateModule(context, resolve).IsNothing());
        ASSERT_TRUE(caught.HasCaught());
        EXPECT_EQ(text(caught.Exception()), "unknown");
        EXPECT_EQ(main->GetStatus(), v8::Module::kUninstantiated);
    }
    first = compile("first", "export const n = 1; throw 19");
    main = compile("main", "import {n} from 'first'");
    ASSERT_TRUE(main->InstantiateModule(context, resolve).FromJust());
    auto promise = main->Evaluate(context).ToLocalChecked().As<v8::Promise>();
    EXPECT_EQ(promise->State(), v8::Promise::kRejected);
    EXPECT_EQ(main->GetStatus(), v8::Module::kErrored);
    EXPECT_EQ(text(main->GetException()), "19");
    EXPECT_TRUE(main->GetException()->StrictEquals(promise->Result()));
}

TEST_F(V8CompatModules, ReportOnlyTheCurrentSuspendedModuleInAnAsyncGraph)
{
    isolate()->SetMicrotasksPolicy(v8::MicrotasksPolicy::kExplicit);
    first = compile("first", "await 0;\n  await new Promise(resolve => globalThis.finish = resolve);");
    second = compile("second", "import 'first'; await 1;");
    main = compile("main", "import 'second'; import 'first'");
    ASSERT_TRUE(main->InstantiateModule(context, resolve).FromJust());
    EXPECT_TRUE(main->GetStalledTopLevelAwaitMessages(isolate()).first.empty());
    auto result = main->Evaluate(context).ToLocalChecked().As<v8::Promise>();
    auto before = main->GetStalledTopLevelAwaitMessages(isolate());
    ASSERT_EQ(1u, before.first.size());
    ASSERT_EQ(1u, before.second.size());
    EXPECT_TRUE(first == before.first.front());
    EXPECT_EQ(0, before.second.front()->GetStartPosition());

    isolate()->PerformMicrotaskCheckpoint();
    isolate()->LowMemoryNotification();
    auto after = main->GetStalledTopLevelAwaitMessages(isolate());
    ASSERT_EQ(1u, after.first.size());
    ASSERT_EQ(1u, after.second.size());
    EXPECT_TRUE(first == after.first.front());
    auto message = after.second.front();
    EXPECT_EQ("Top-level await promise never resolved", text(message->Get()));
    EXPECT_EQ("first", text(message->GetScriptResourceName()));
    EXPECT_EQ(2, message->GetLineNumber(context).FromJust());
    EXPECT_EQ(2, message->GetStartColumn());
    EXPECT_EQ(11, message->GetStartPosition());
    EXPECT_EQ(12, message->GetEndPosition());
    EXPECT_EQ(0, before.second.front()->GetStartPosition());
    eval("finish()");
    isolate()->PerformMicrotaskCheckpoint();
    EXPECT_EQ(v8::Promise::kFulfilled, result->State());
    EXPECT_TRUE(main->GetStalledTopLevelAwaitMessages(isolate()).first.empty());
}

TEST_F(V8CompatModules, CyclesAndAsyncDependenciesKeepLiveBindings)
{
    main = compile("main", "import { f } from 'first'; import { y } from 'second';"
                           "export function twice(n) { return n * 2 } export const x = f() + y");
    first = compile("first", "import { twice } from 'main'; export function f() { return twice(10) }");
    second = compile("second", "export const y = 22");
    auto requests = main->GetModuleRequests();
    ASSERT_EQ(requests->Length(), 2);
    EXPECT_TRUE(requests->Get(context, -1).IsEmpty());
    EXPECT_TRUE(requests->Get(context, requests->Length()).IsEmpty());
    auto request = requests->Get(context, 0).As<v8::ModuleRequest>();
    EXPECT_EQ(text(request->GetSpecifier()), "first");
    EXPECT_EQ(request->GetSourceOffset(), 18);
    EXPECT_EQ(main->GetModuleRequestLocation(0).GetColumnNumber(), 18);
    ASSERT_TRUE(main->InstantiateModule(context, resolve).FromJust());
    EXPECT_EQ(resolutions, 3);
    EXPECT_FALSE(main->IsGraphAsync());
    isolate()->LowMemoryNotification();
    auto result = main->Evaluate(context).ToLocalChecked().As<v8::Promise>();
    EXPECT_EQ(result->State(), v8::Promise::kFulfilled);
    EXPECT_EQ(main->GetStatus(), v8::Module::kEvaluated);
    EXPECT_EQ(text(main->GetModuleNamespace().As<v8::Object>()->Get(context, str("x")).ToLocalChecked()), "42");

    first = compile("first", "export const x = await 20");
    second = compile("second", "export const y = await Promise.resolve().then(() => 22)");
    main = compile("main", "import {x} from 'first'; import {y} from 'second'; export const sum = x + y");
    ASSERT_TRUE(main->InstantiateModule(context, resolve).FromJust());
    EXPECT_TRUE(main->IsGraphAsync());
    EXPECT_FALSE(main->HasTopLevelAwait());
    EXPECT_TRUE(first->HasTopLevelAwait());
    auto promise = main->Evaluate(context).ToLocalChecked().As<v8::Promise>();
    isolate()->PerformMicrotaskCheckpoint();
    EXPECT_EQ(promise->State(), v8::Promise::kFulfilled);
    EXPECT_EQ(text(main->GetModuleNamespace().As<v8::Object>()->Get(context, str("sum")).ToLocalChecked()), "42");
}


TEST_F(V8CompatSafety, KeysAndPrivateSlotsDoNotLeakIntoJavaScript)
{
    auto key = str("key");
    auto symbol = v8::Symbol::For(isolate(), key);
    EXPECT_TRUE(symbol->StrictEquals(eval("Symbol.for('key')")));
    EXPECT_TRUE(v8::Symbol::GetAsyncIterator(isolate())->StrictEquals(eval("Symbol.asyncIterator")));
    auto api = v8::Symbol::ForApi(isolate(), key);
    EXPECT_TRUE(api == v8::Symbol::ForApi(isolate(), str("key")));
    EXPECT_FALSE(api == symbol);
    EXPECT_EQ(text(api->Description(isolate())), "key");
    auto hidden = v8::Private::ForApi(isolate(), key);
    EXPECT_TRUE(hidden == v8::Private::ForApi(isolate(), str("key")));
    EXPECT_FALSE(hidden == v8::Private::New(isolate(), key));
    EXPECT_TRUE(hidden->IsPrivate());
    EXPECT_EQ(text(hidden->Name()), "key");
    auto receiver = eval("new Proxy(Object.freeze({}), {get(){throw 1}, set(){throw 2}})").As<v8::Object>();
    expose("receiver", receiver);
    EXPECT_TRUE(receiver->SetPrivate(context, hidden, v8::Undefined(isolate())).FromJust());
    EXPECT_TRUE(receiver->HasPrivate(context, hidden).FromJust());
    {
        v8::HandleScope scope(isolate());
        EXPECT_TRUE(receiver->SetPrivate(context, hidden, str("secret")).FromJust());
    }
    collectV8WeakObjects(isolate());
    EXPECT_EQ(text(receiver->GetPrivate(context, hidden).ToLocalChecked()), "secret");
    EXPECT_EQ(eval("Reflect.ownKeys(receiver).length")->Int32Value(context).FromJust(), 0);
    EXPECT_FALSE(eval("Object.create(receiver)").As<v8::Object>()->HasPrivate(context, hidden).FromJust());
    EXPECT_TRUE(receiver->DeletePrivate(context, hidden).FromJust());
    EXPECT_FALSE(receiver->HasPrivate(context, hidden).FromJust());
    EXPECT_TRUE(receiver->GetPrivate(context, hidden).ToLocalChecked()->IsUndefined());
}

TEST_F(V8CompatSafety, ExternalStringsRetainAndDisposeTheirResourceOnce)
{
    struct Resource : v8::String::ExternalOneByteStringResource {
        Resource(int& disposals, const char* value)
            : disposals(disposals)
            , value(value)
        {
        }
        ~Resource() override { ++disposals; }
        size_t length() const override { return value.size(); }
        const char* data() const override { return value.data(); }
        int& disposals;
        std::string value;
    };
    struct Visitor : v8::ExternalResourceVisitor {
        int count = 0;
        void VisitExternalString(v8::Local<v8::String> value) override
        {
            EXPECT_TRUE(value->IsExternalOneByte());
            EXPECT_FALSE(value->IsExternalTwoByte());
            ++count;
        }
    } visitor;

    int disposed = 0;
    std::unique_ptr<v8::Isolate, DisposeIsolate> child(v8::Isolate::New());
    {
        v8::Isolate::Scope entry(child.get());
        v8::HandleScope handles(child.get());
        auto realm = v8::Context::New(child.get());
        v8::Context::Scope scope(realm);
        auto empty = v8::String::NewExternalOneByte(child.get(), new Resource(disposed, "")).ToLocalChecked();
        EXPECT_EQ(empty->Length(), 0);
        EXPECT_EQ(disposed, 1);
        auto* resource = new Resource(disposed, "retained external string");
        auto key = v8::String::NewFromUtf8Literal(child.get(), "message");
        {
            v8::HandleScope inner(child.get());
            auto string = v8::String::NewExternalOneByte(child.get(), resource).ToLocalChecked();
            EXPECT_TRUE(realm->Global()->Set(realm, key, string).FromJust());
        }
        collectV8WeakObjects(child.get());
        EXPECT_EQ(disposed, 1);
        auto stored = realm->Global()->Get(realm, key).ToLocalChecked().As<v8::String>();
        EXPECT_EQ(stored->GetExternalOneByteStringResource(), resource);
        v8::String::Encoding encoding;
        EXPECT_EQ(stored->GetExternalStringResourceBase(&encoding), resource);
        EXPECT_EQ(encoding, v8::String::ONE_BYTE_ENCODING);
        EXPECT_FALSE(stored->CanMakeExternal());
        child->VisitExternalResources(&visitor);
        EXPECT_EQ(visitor.count, 1);
        EXPECT_EQ(std::string(*v8::String::Utf8Value(child.get(), stored)), resource->value);
    }
    child.reset();
    EXPECT_EQ(disposed, 2);
    collectV8WeakObjects(isolate());
    EXPECT_EQ(disposed, 2);
}

TEST_F(V8CompatSafety, ValueViewsRetainNativeWidthsAndTemplateSitesBelongToOneRealm)
{
    auto latin = eval("'a\\x00\\xe9'").As<v8::String>();
    auto wide = eval("'\\uAC00\\uD83D\\uDE00'").As<v8::String>();
    {
        v8::String::ValueView view(isolate(), latin);
        ASSERT_TRUE(view.is_one_byte());
        ASSERT_EQ(3u, view.length());
        EXPECT_EQ(0, view.data8()[1]);
        EXPECT_EQ(0xe9, view.data8()[2]);
    }
    {
        v8::String::ValueView view(isolate(), wide);
        ASSERT_FALSE(view.is_one_byte());
        ASSERT_EQ(3u, view.length());
        EXPECT_EQ(0xac00, view.data16()[0]);
        EXPECT_EQ(0xde00, view.data16()[2]);
    }
    auto site = eval("((s) => s)`hi`");
    EXPECT_TRUE(context->HasTemplateLiteralObject(site));
    EXPECT_FALSE(v8::Context::New(isolate())->HasTemplateLiteralObject(site));
    EXPECT_FALSE(context->HasTemplateLiteralObject(site.As<v8::Object>()->Get(context, str("raw")).ToLocalChecked()));
    EXPECT_FALSE(context->HasTemplateLiteralObject(eval("Object.freeze(['hi'])")));
}

TEST_F(V8CompatSafety, BacktrackLimitsArePerRegExpAndPerExecution)
{
    auto pattern = str("(a+)+$");
    auto limited = v8::RegExp::NewWithBacktrackLimit(context, pattern, v8::RegExp::kGlobal, 3).ToLocalChecked();
    auto regular = v8::RegExp::New(context, pattern, v8::RegExp::kGlobal).ToLocalChecked();
    auto subject = str("aaaaaaaaaa!aaa");
    EXPECT_TRUE(limited->Exec(context, subject).ToLocalChecked()->IsNull());
    EXPECT_TRUE(regular->Exec(context, subject).ToLocalChecked()->IsArray());
    expose("limited", limited);
    EXPECT_TRUE(eval("!limited.test('\\uAC00aaaaaaaaaa!aaa') && limited.lastIndex === 0 && limited.test('aaa')")->IsTrue());
}

TEST_F(V8CompatSafety, CustomMicrotaskQueuesRespectCreationContextAndScopes)
{
    isolate()->SetMicrotasksPolicy(v8::MicrotasksPolicy::kExplicit);
    auto queue = v8::MicrotaskQueue::New(isolate(), v8::MicrotasksPolicy::kScoped);
    auto other = v8::Context::New(isolate(), nullptr, {}, {}, {}, queue.get());
    ASSERT_FALSE(other.IsEmpty());
    EXPECT_EQ(queue.get(), other->GetMicrotaskQueue());
    EXPECT_NE(queue.get(), context->GetMicrotaskQueue());
    std::string events;
    auto record = [](void* data) { static_cast<std::string*>(data)->push_back('x'); };
    auto complete = [](v8::Isolate*, void* data) { static_cast<std::string*>(data)->push_back('!'); };
    queue->AddMicrotasksCompletedCallback(complete, &events);
    auto task = run("var n = 0; (() => { ++n })", other).ToLocalChecked().As<v8::Function>();
    auto pending = run("Promise.resolve(4).then(x => x+1)", other).ToLocalChecked().As<v8::Promise>();
    isolate()->EnqueueMicrotask(task);
    isolate()->PerformMicrotaskCheckpoint();
    EXPECT_EQ(pending->State(), v8::Promise::kPending);
    {
        v8::MicrotasksScope scope(other, v8::MicrotasksScope::kRunMicrotasks);
        EXPECT_EQ(1, queue->GetMicrotasksScopeDepth());
        EXPECT_EQ(0, context->GetMicrotaskQueue()->GetMicrotasksScopeDepth());
        queue->EnqueueMicrotask(isolate(), record, &events);
        queue->PerformCheckpoint(isolate());
        EXPECT_TRUE(events.empty());
    }
    EXPECT_EQ(events, "x!");
    EXPECT_EQ(pending->State(), v8::Promise::kFulfilled);
    EXPECT_EQ(1, run("n", other).ToLocalChecked()->Int32Value(other).FromJust());
    queue->RemoveMicrotasksCompletedCallback(complete, &events);
    {
        v8::Isolate::SuppressMicrotaskExecutionScope block(isolate(), queue.get());
        queue->EnqueueMicrotask(isolate(), record, &events);
        queue->PerformCheckpoint(isolate());
        EXPECT_EQ(events, "x!");
    }
    queue->PerformCheckpoint(isolate());
    EXPECT_EQ(events, "x!x");
    queue.reset();
    EXPECT_EQ(context->GetMicrotaskQueue(), other->GetMicrotaskQueue());
}

TEST_F(V8CompatSafety, AutomaticCheckpointsUseTheExecutionContext)
{
    isolate()->SetMicrotasksPolicy(v8::MicrotasksPolicy::kExplicit);
    auto queue = v8::MicrotaskQueue::New(isolate(), v8::MicrotasksPolicy::kAuto);
    auto other = v8::Context::New(isolate(), nullptr, {}, {}, {}, queue.get());
    auto promise = run("Promise.resolve(5).then(x => x+1)", other).ToLocalChecked().As<v8::Promise>();
    EXPECT_EQ(promise->State(), v8::Promise::kFulfilled);
    EXPECT_EQ(context, isolate()->GetCurrentContext());
}

TEST_F(V8CompatSafety, PromiseHooksAreScopedToContextsAndCanBeCleared)
{
    isolate()->SetMicrotasksPolicy(v8::MicrotasksPolicy::kExplicit);
    auto other = v8::Context::New(isolate());
    auto init = eval("var events = ''; ((p, parent) => { events += parent ? 'P' : 'I' })").As<v8::Function>();
    auto hook = [&](const char* code) { return eval(code).As<v8::Function>(); };
    context->SetPromiseHooks(init, hook("(() => { events += 'B' })"), hook("(() => { events += 'A' })"), hook("(() => { events += 'R' })"));
    const char* chain = "Promise.resolve(1).then(x => x + 1)";
    eval(chain);
    isolate()->PerformMicrotaskCheckpoint();
    EXPECT_EQ("IRPBRA", text(eval("events")));
    {
        v8::Context::Scope scope(other);
        EXPECT_FALSE(run(chain, other).IsEmpty());
        isolate()->PerformMicrotaskCheckpoint();
    }
    context->SetPromiseHooks({}, {}, {}, {});
    eval(chain);
    isolate()->PerformMicrotaskCheckpoint();
    EXPECT_EQ("IRPBRA", text(eval("events")));
}

TEST_F(V8CompatSafety, NoOpDetectionDoesNotRunTheFunction)
{
    auto empty = eval("function empty(a) { return undefined } empty").As<v8::Function>();
    auto initializer = eval("var touched = 0; ((a = ++touched) => {})").As<v8::Function>();
    auto sideEffect = eval("(() => { ++touched })").As<v8::Function>();
    EXPECT_TRUE(empty->Experimental_IsNopFunction());
    EXPECT_FALSE(initializer->Experimental_IsNopFunction());
    EXPECT_FALSE(sideEffect->Experimental_IsNopFunction());
    EXPECT_EQ(0, eval("touched")->Int32Value(context).FromJust());
}

#if defined(ENABLE_THREADING)
TEST_F(V8CompatSafety, WorkerReleasesStrongGlobalOnOwningThread)
{
    v8::HeapStatistics before;
    isolate()->GetHeapStatistics(&before);
    v8::Global<v8::Object> root(isolate(), v8::Object::New(isolate()));
    root.SetWrapperClassId(4);
    std::thread worker([&] { root.Reset(); });
    worker.join();
    EXPECT_TRUE(root.IsEmpty());
    EXPECT_TRUE(eval("true")->IsTrue());
    v8::HeapStatistics after;
    isolate()->GetHeapStatistics(&after);
    EXPECT_EQ(before.used_global_handles_size(), after.used_global_handles_size());
}

TEST_F(V8CompatSafety, InterruptCallbackTerminatesWithoutRunningJavaScriptHandlers)
{
    struct Request {
        std::thread::id owner;
        int calls;
    } request{ std::this_thread::get_id(), 0 };
    auto start = v8::Function::New(context, [](const v8::FunctionCallbackInfo<v8::Value>& args) {
        auto* isolate = args.GetIsolate();
        auto* data = args.Data().As<v8::External>()->Value();
        std::thread worker([isolate, data] {
            isolate->RequestInterrupt([](v8::Isolate* target, void* payload) {
                auto& request = *static_cast<Request*>(payload);
                EXPECT_EQ(request.owner, std::this_thread::get_id());
                ++request.calls;
                target->TerminateExecution();
            }, data);
        });
        worker.join(); }, v8::External::New(isolate(), &request)).ToLocalChecked();
    expose("start", start);
    v8::TryCatch caught(isolate());
    EXPECT_TRUE(run("var handled = false; start(); try { for (let i = 0; i < 10000; ++i) {} } catch (e) { handled = true } finally { handled = true }", context).IsEmpty());
    EXPECT_EQ(1, request.calls);
    ASSERT_TRUE(caught.HasCaught());
    EXPECT_TRUE(caught.HasTerminated());
    EXPECT_FALSE(caught.CanContinue());
    EXPECT_TRUE(caught.Exception()->IsNull());
    EXPECT_TRUE(caught.Message().IsEmpty());
    isolate()->CancelTerminateExecution();
    caught.Reset();
    EXPECT_TRUE(eval("!handled")->IsTrue());
    EXPECT_TRUE(run("throw null", context).IsEmpty());
    EXPECT_FALSE(caught.HasTerminated());
    EXPECT_TRUE(caught.CanContinue());
}

#endif

TEST_F(V8CompatSafety, TerminatedCheckpointsDropRemainingMicrotasks)
{
    isolate()->SetMicrotasksPolicy(v8::MicrotasksPolicy::kExplicit);
    auto terminate = v8::Function::New(context, [](const v8::FunctionCallbackInfo<v8::Value>& args) {
                         args.GetIsolate()->TerminateExecution();
                     }).ToLocalChecked();
    expose("stop", terminate);
    eval("var later = false; Promise.resolve().then(() => { stop(); for (let n = 0; n < 1000; ++n) {} }); Promise.resolve().then(() => { later = true });");
    v8::TryCatch caught(isolate());
    isolate()->PerformMicrotaskCheckpoint();
    EXPECT_TRUE(caught.HasTerminated());
    isolate()->CancelTerminateExecution();
    caught.Reset();
    isolate()->PerformMicrotaskCheckpoint();
    EXPECT_TRUE(eval("!later")->IsTrue());
}

TEST_F(V8CompatSafety, StackTraceIdFollowsTheCapturedError)
{
    isolate()->SetCaptureStackTraceForUncaughtExceptions(true, 4);
    auto error = eval("new Error('trace')");
    auto trace = v8::Exception::GetStackTrace(error);
    ASSERT_FALSE(trace.IsEmpty());
    v8::Global<v8::StackTrace> saved(isolate(), trace);
    EXPECT_EQ(trace->GetID(), saved.Get(isolate())->GetID());
    EXPECT_NE(trace->GetID(), v8::StackTrace::CurrentStackTrace(isolate(), 1)->GetID());
    v8::TryCatch caught(isolate());
    isolate()->ThrowException(error);
    ASSERT_TRUE(caught.HasCaught());
    auto copy = caught.Message()->GetStackTrace();
    ASSERT_FALSE(copy.IsEmpty());
    EXPECT_EQ(trace->GetID(), copy->GetID());
    isolate()->SetCaptureStackTraceForUncaughtExceptions(false);
}

TEST_F(V8CompatSafety, StringWritesRespectCodeUnitsAndTermination)
{
    const uint16_t units[] = { 'A', 0xd83e, 0xdd8a, 0xdc00, 'Z' };
    auto string = v8::String::NewFromTwoByte(isolate(), units, v8::NewStringType::kNormal, 5).ToLocalChecked();
    EXPECT_FALSE(string->ContainsOnlyOneByte());
    EXPECT_EQ(string->Utf8Length(isolate()), 9);
    char output[12] = {};
    memset(output, 'x', sizeof(output));
    int consumed = -1;
    EXPECT_EQ(string->WriteUtf8(isolate(), output, 4, &consumed, v8::String::REPLACE_INVALID_UTF8), 1);
    EXPECT_EQ(consumed, 1);
    EXPECT_EQ(output[1], 'x');
    EXPECT_EQ(string->WriteUtf8(isolate(), output, -1, &consumed, v8::String::REPLACE_INVALID_UTF8), 10);
    EXPECT_EQ(consumed, 5);
    EXPECT_EQ(std::string(output), "A\xf0\x9f\xa6\x8a\xef\xbf\xbdZ");
    size_t used = 0;
    EXPECT_EQ(string->WriteUtf8V2(isolate(), output, 5, v8::String::WriteFlags::kNullTerminate, &used), 2u);
    EXPECT_EQ(used, 1u);
    EXPECT_EQ(output[1], 0);
    uint16_t text[6] = {};
    EXPECT_EQ(string->Write(isolate(), text, 1, 4, v8::String::NO_NULL_TERMINATION), 4);
    EXPECT_TRUE(std::equal(text, text + 4, units + 1));
    auto combined = v8::String::Concat(isolate(), str("a"), str("b"));
    EXPECT_TRUE(combined->StringEquals(str("ab")));
    v8::TryCatch outer(isolate());
    v8::String::Utf8Value failed(isolate(), eval("Symbol()"));
    EXPECT_EQ(*failed, nullptr);
    EXPECT_FALSE(outer.HasCaught());
    v8::String::Utf8Value empty(isolate(), str(""));
    EXPECT_NE(*empty, nullptr);
    EXPECT_EQ(empty.length(), 0);
    EXPECT_TRUE(combined->InternalizeString(isolate()) == str("ab")->InternalizeString(isolate()));
}

TEST_F(V8CompatSafety, NumericConversionsAndTypePredicates)
{
    EXPECT_TRUE(eval("NaN")->SameValue(eval("NaN")));
    EXPECT_FALSE(eval("0")->SameValue(eval("-0")));
    EXPECT_FALSE(eval("-0")->IsUint32());
    EXPECT_EQ(eval("-0")->ToArrayIndex(context).ToLocalChecked()->Value(), 0u);
    auto max = eval("4294967295");
    EXPECT_TRUE(max->IsUint32());
    EXPECT_FALSE(max->IsInt32());
    EXPECT_EQ(max.As<v8::Uint32>()->Value(), UINT32_MAX);
    EXPECT_TRUE(max->ToArrayIndex(context).IsEmpty());
    EXPECT_TRUE(str("01")->ToArrayIndex(context).IsEmpty());
    EXPECT_EQ(str("4294967294")->ToArrayIndex(context).ToLocalChecked()->Value(), UINT32_MAX - 1);
    EXPECT_EQ(eval("3.5")->ToInteger(context).ToLocalChecked()->Value(), 3);
    EXPECT_EQ(max->ToInt32(context).ToLocalChecked()->Value(), -1);
    EXPECT_EQ(eval("-1")->ToUint32(context).ToLocalChecked()->Value(), UINT32_MAX);
    EXPECT_EQ(str("-1")->ToUint32(context).ToLocalChecked()->Value(), 0u);
    EXPECT_TRUE(eval("({ [Symbol.toPrimitive](){return '31'} })")->ToBigInt(context).ToLocalChecked()->SameValue(eval("31n")));
    EXPECT_TRUE(eval("(async function*(){})")->IsAsyncFunction());
    EXPECT_TRUE(eval("(async function*(){})")->IsGeneratorFunction());
    EXPECT_TRUE(eval("(async function*(){})()")->IsGeneratorObject());
    EXPECT_TRUE(eval("(function(){return arguments})()")->IsArgumentsObject());
    EXPECT_TRUE(eval("new Set().keys()")->IsSetIterator());
    EXPECT_TRUE(eval("new WeakMap()")->IsWeakMap());
    EXPECT_TRUE(eval("new Map().entries()")->IsMapIterator());
    EXPECT_TRUE(eval("[]")->InstanceOf(context, eval("Array").As<v8::Object>()).FromJust());
    EXPECT_TRUE(eval("42")->InstanceOf(context, eval("({[Symbol.hasInstance](n){return n === 42}})").As<v8::Object>()).FromJust());
    v8::TryCatch handler(isolate());
    EXPECT_TRUE(eval("1")->ToBigInt(context).IsEmpty());
    EXPECT_TRUE(handler.HasCaught());
    handler.Reset();
    EXPECT_TRUE(eval("Symbol()")->ToArrayIndex(context).IsEmpty());
    EXPECT_TRUE(handler.HasCaught());
}

TEST_F(V8CompatSafety, BoxedValuesAndDiagnosticFormatting)
{
    auto number = v8::NumberObject::New(isolate(), 3.25);
    ASSERT_TRUE(number->IsNumberObject());
    EXPECT_EQ(number.As<v8::NumberObject>()->ValueOf(), 3.25);
    EXPECT_FALSE(v8::BooleanObject::New(isolate(), false).As<v8::BooleanObject>()->ValueOf());
    EXPECT_EQ(text(v8::StringObject::New(isolate(), str("value")).As<v8::StringObject>()->ValueOf()), "value");
    auto symbol = v8::Symbol::New(isolate(), str("s"));
    EXPECT_TRUE(v8::SymbolObject::New(isolate(), symbol).As<v8::SymbolObject>()->ValueOf()->StrictEquals(symbol));
    EXPECT_EQ(v8::BigIntObject::New(isolate(), -123).As<v8::BigIntObject>()->ValueOf()->Int64Value(), -123);

    auto detail = [&](const char* source) {
        return text(eval(source)->ToDetailString(context).ToLocalChecked());
    };
    EXPECT_EQ(detail("let reads = 0; ({get toString(){++reads}, get [Symbol.toStringTag](){++reads}})"), "[object Object]");
    EXPECT_EQ(detail("new Proxy({},{get(){++reads; throw 1}})"), "#<Object>");
    EXPECT_EQ(detail("new TypeError('invalid')"), "TypeError: invalid");
    EXPECT_EQ(detail("Object.defineProperty(new Error(), 'message', {get(){++reads}})"), "Error");
    EXPECT_EQ(detail("Symbol('ok')"), "Symbol(ok)");
    EXPECT_EQ(detail("function f(x) { return x; } f.toString = () => ++reads; f"), "function f(x) { return x; }");
    EXPECT_EQ(text(eval("f").As<v8::Function>()->FunctionProtoToString(context).ToLocalChecked()), "function f(x) { return x; }");
    EXPECT_EQ(eval("reads")->Int32Value(context).FromJust(), 0);
}

TEST_F(V8CompatSafety, BigIntWordImportAndPartialExport)
{
    uint64_t input[] = { UINT64_MAX, 0, 5, 0 };
    auto value = v8::BigInt::NewFromWords(context, 1, 4, input).ToLocalChecked();
    EXPECT_EQ(value->WordCount(), 3);
    EXPECT_TRUE(value->SameValue(eval("-((5n << 128n) + (1n << 64n) - 1n)")));
    uint64_t output[] = { 0, 7, 8, 9 };
    int sign = 0;
    int size = 1;
    value->ToWordsArray(&sign, &size, output);
    EXPECT_EQ(sign, 1);
    EXPECT_EQ(size, 3);
    EXPECT_EQ(output[0], UINT64_MAX);
    EXPECT_EQ(output[1], 7u);
    size = 4;
    eval("1n << 191n").As<v8::BigInt>()->ToWordsArray(&sign, &size, output);
    EXPECT_EQ(sign, 0);
    EXPECT_EQ(size, 3);
    EXPECT_EQ(output[0], 0u);
    EXPECT_EQ(output[1], 0u);
    EXPECT_EQ(output[2], uint64_t(1) << 63);
    EXPECT_EQ(output[3], 9u);
    auto zero = v8::BigInt::NewFromWords(context, 1, 0, nullptr).ToLocalChecked();
    EXPECT_EQ(zero->WordCount(), 0);
    EXPECT_TRUE(zero->SameValue(eval("0n")));
}

TEST_F(V8CompatSafety, CollectionAccessUsesNativeStorageAndSkipsDeletedEntries)
{
    auto map = v8::Map::New(isolate());
    auto set = v8::Set::New(isolate());
    expose("map", map);
    expose("set", set);
    eval("map.set = set.add = map.entries = set.values = () => {throw 1};");
    auto first = str("first");
    auto key = eval("NaN");
    EXPECT_TRUE(map == map->Set(context, first, str("old")).ToLocalChecked());
    EXPECT_TRUE(set == set->Add(context, first).ToLocalChecked());
    map->Set(context, key, str("value")).ToLocalChecked();
    set->Add(context, key).ToLocalChecked();
    EXPECT_TRUE(map->Delete(context, first).FromJust());
    EXPECT_TRUE(set->Delete(context, first).FromJust());
    EXPECT_TRUE(map->Get(context, first).ToLocalChecked()->IsUndefined());
    EXPECT_FALSE(set->Has(context, first).FromJust());
    EXPECT_TRUE(map->Has(context, eval("NaN")).FromJust());
    map->Set(context, first, str("new")).ToLocalChecked();
    set->Add(context, first).ToLocalChecked();
    set->Add(context, eval("NaN")).ToLocalChecked();
    EXPECT_EQ(map->Size(), 2u);
    EXPECT_EQ(set->Size(), 2u);
    EXPECT_EQ(text(map->AsArray()), "NaN,value,first,new");
    EXPECT_EQ(text(set->AsArray()), "NaN,first");
    map->Clear();
    set->Clear();
    EXPECT_EQ(map->Size(), 0u);
    EXPECT_EQ(set->Size(), 0u);
}

TEST_F(V8CompatSafety, CallableProxyAndRegExpExec)
{
    auto target = eval("x => x + 2").As<v8::Object>();
    auto handler = v8::Object::New(isolate());
    auto proxy = v8::Proxy::New(context, target, handler).ToLocalChecked();
    EXPECT_TRUE(proxy->IsFunction());
    EXPECT_TRUE(proxy->IsProxy());
    EXPECT_TRUE(proxy->GetTarget()->StrictEquals(target));
    EXPECT_TRUE(proxy->GetHandler()->StrictEquals(handler));
    v8::Local<v8::Value> args[] = { eval("40") };
    auto function = proxy.As<v8::Function>();
    EXPECT_EQ(text(function->Call(context, v8::Undefined(isolate()), 1, args).ToLocalChecked()), "42");
    proxy->Revoke();
    EXPECT_TRUE(proxy->IsRevoked());
    EXPECT_TRUE(proxy->GetTarget()->IsNull());
    EXPECT_TRUE(proxy->GetHandler()->IsNull());

    auto flags = static_cast<v8::RegExp::Flags>(v8::RegExp::kGlobal | v8::RegExp::kIgnoreCase | v8::RegExp::kHasIndices);
    auto regexp = v8::RegExp::New(context, str("a/b"), flags).ToLocalChecked();
    EXPECT_EQ(regexp->GetFlags(), flags);
    EXPECT_EQ(text(regexp->GetSource()), "a\\/b");
    expose("rx", regexp);
    expose("matches", regexp->Exec(context, str("A/b")).ToLocalChecked());
    EXPECT_EQ(text(eval("[matches[0],matches.indices[0],rx.lastIndex].join()")), "A/b,0,3,3");
    EXPECT_TRUE(regexp->Exec(context, str("A/b")).ToLocalChecked()->IsNull());
    eval("rx.exec = () => ({length: 42})");
    auto custom = regexp->Exec(context, str("")).ToLocalChecked();
    EXPECT_EQ(text(custom->Get(context, str("length")).ToLocalChecked()), "42");
    eval("rx.exec = () => 42");
    v8::TryCatch caught(isolate());
    EXPECT_TRUE(regexp->Exec(context, str("")).IsEmpty());
    EXPECT_TRUE(caught.HasCaught());
    caught.Reset();
    EXPECT_TRUE(v8::RegExp::New(context, str("["), flags).IsEmpty());
    EXPECT_TRUE(caught.HasCaught());
}

TEST_F(V8CompatSafety, NestedConstructorPreservesAnOuterThrow)
{
    auto nested = v8::FunctionTemplate::New(isolate())->GetFunction(context).ToLocalChecked();
    auto outer = v8::FunctionTemplate::New(isolate(), [](const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto* isolate = info.GetIsolate();
        isolate->ThrowException(info[0]);
        auto inner = info.Data().As<v8::Function>()->NewInstance(isolate->GetCurrentContext());
        EXPECT_FALSE(inner.IsEmpty()); }, nested);
    expose("Outer", outer->GetFunction(context).ToLocalChecked());
    EXPECT_EQ(text(eval("try { new Outer('outer'); } catch (e) { e }")), "outer");
    EXPECT_EQ(text(eval("6 * 7")), "42");
}

TEST_F(V8CompatSafety, TemplateDataBeforeTheFirstContext)
{
    std::unique_ptr<v8::Isolate, DisposeIsolate> child(v8::Isolate::New());
    v8::Isolate::Scope entered(child.get());
    v8::HandleScope handles(child.get());
    ASSERT_FALSE(child->InContext());
    int payload = 42;
    auto global = v8::ObjectTemplate::New(child.get());
    {
        v8::HandleScope inner(child.get());
        auto data = v8::External::New(child.get(), &payload);
        ASSERT_FALSE(data.IsEmpty());
        auto function = v8::FunctionTemplate::New(
            child.get(), [](const v8::FunctionCallbackInfo<v8::Value>& info) {
                ASSERT_TRUE(info.Data()->IsExternal());
                info.GetReturnValue().Set(*static_cast<int*>(info.Data().As<v8::External>()->Value()));
            },
            data);
        v8::Local<v8::Data> property = function;
        EXPECT_TRUE(property->IsFunctionTemplate());
        global->Set(child.get(), "read", property);
    }
    child->LowMemoryNotification();
    auto ctx = v8::Context::New(child.get(), nullptr, global);
    v8::Context::Scope active(ctx);
    auto script = v8::Script::Compile(ctx, v8::String::NewFromUtf8Literal(child.get(), "read()")).ToLocalChecked();
    EXPECT_EQ(script->Run(ctx).ToLocalChecked()->Int32Value(ctx).FromJust(), 42);
}

TEST_F(V8CompatSafety, TemplatePropertiesResolveInEachCreationContext)
{
    auto hidden = v8::Private::New(isolate(), str("hidden"));
    auto child = v8::ObjectTemplate::New(isolate());
    child->Set(isolate(), "id", v8::Integer::New(isolate(), 4));
    auto shape = v8::ObjectTemplate::New(isolate());
    shape->SetPrivate(hidden, child);
    shape->SetIntrinsicDataProperty(str("each"), v8::kArrayProto_forEach,
                                    static_cast<v8::PropertyAttribute>(v8::ReadOnly | v8::DontEnum));
    for (auto target : { context, v8::Context::New(isolate()) }) {
        v8::Context::Scope scope(target);
        auto original = run("const each = Array.prototype.forEach; Array.prototype.forEach = null; each", target).ToLocalChecked();
        auto first = shape->NewInstance(target).ToLocalChecked();
        auto second = shape->NewInstance(target).ToLocalChecked();
        EXPECT_TRUE(first->Get(target, str("each")).ToLocalChecked()->StrictEquals(original));
        auto value = first->GetPrivate(target, hidden).ToLocalChecked();
        ASSERT_TRUE(value->IsObject());
        EXPECT_FALSE(second->GetPrivate(target, hidden).ToLocalChecked()->StrictEquals(value));
        EXPECT_EQ(value.As<v8::Object>()->Get(target, str("id")).ToLocalChecked()->Int32Value(target).FromJust(), 4);
        target->Global()->Set(target, str("item"), first).Check();
        EXPECT_TRUE(run("Reflect.ownKeys(item).length === 1 && !Object.keys(item).length && !Reflect.set(item, 'each', 0)", target).ToLocalChecked()->IsTrue());
    }
}

TEST_F(V8CompatSafety, SharedPrototypePreservesTemplateIdentity)
{
    auto provider = v8::FunctionTemplate::New(isolate());
    provider->PrototypeTemplate()->Set(isolate(), "answer", v8::Integer::New(isolate(), 42));
    auto consumer = v8::FunctionTemplate::New(isolate());
    consumer->SetPrototypeProviderTemplate(provider);
    expose("Consumer", consumer->GetFunction(context).ToLocalChecked());
    expose("Provider", provider->GetFunction(context).ToLocalChecked());
    auto item = eval("var value = new Consumer(); value");
    EXPECT_TRUE(consumer->HasInstance(item));
    EXPECT_FALSE(provider->HasInstance(item));
    EXPECT_TRUE(eval("value.answer === 42 && value.constructor === Provider && value instanceof Provider && new Provider() instanceof Consumer")->IsTrue());
}

TEST_F(V8CompatSafety, GetterCacheUsesPrivateSlotOnlyOnPropertyReads)
{
    auto key = v8::Private::New(isolate());
    auto getter = v8::FunctionTemplate::NewWithCache(isolate(), [](const v8::FunctionCallbackInfo<v8::Value>& info) { info.GetReturnValue().Set(42); }, key);
    auto shape = v8::ObjectTemplate::New(isolate());
    shape->SetAccessorProperty(str("result"), getter);
    auto item = shape->NewInstance(context).ToLocalChecked();
    item->SetPrivate(context, key, v8::Integer::New(isolate(), 7)).Check();
    expose("item", item);
    EXPECT_TRUE(eval("item.result === 7 && Object.create(item).result === 42")->IsTrue());
    auto fn = getter->GetFunction(context).ToLocalChecked();
    EXPECT_EQ(fn->Call(context, item, 0, nullptr).ToLocalChecked()->Int32Value(context).FromJust(), 42);
    item->SetPrivate(context, key, v8::Undefined(isolate())).Check();
    EXPECT_TRUE(item->Get(context, str("result")).ToLocalChecked()->IsUndefined());
}

TEST_F(V8CompatSafety, CallableObjectsUseTheObjectAsReceiverAndNewTarget)
{
    auto shape = v8::ObjectTemplate::New(isolate());
    shape->SetInternalFieldCount(1);
    shape->SetCallAsFunctionHandler([](const v8::FunctionCallbackInfo<v8::Value>& args) {
        EXPECT_EQ(args.This()->InternalFieldCount(), 1);
        EXPECT_TRUE(args.This()->GetInternalField(0).As<v8::Value>()->StrictEquals(args.Data()));
        if (args.IsConstructCall())
            EXPECT_TRUE(args.NewTarget()->StrictEquals(args.This()));
        else
            EXPECT_TRUE(args.NewTarget()->IsUndefined());
        if (args.Length())
            args.GetReturnValue().Set(args[0]);
        else
            args.GetIsolate()->ThrowException(args.Data());
    },
                                    str("failure"));
    auto item = shape->NewInstance(context).ToLocalChecked();
    item->SetInternalField(0, str("failure"));
    expose("item", item);
    EXPECT_TRUE(item->IsFunction());
    EXPECT_TRUE(item->IsConstructor());
    EXPECT_TRUE(eval("typeof item === 'function' && !(item instanceof Function) && Object.prototype.toString.call(item) === '[object Object]'")->IsTrue());
    EXPECT_TRUE(eval("Reflect.apply(item, {}, [3]) === 3 && new item(7) === 7")->IsTrue());
    EXPECT_TRUE(eval("try { item() } catch (e) { e === 'failure' }")->IsTrue());
}

TEST_F(V8CompatSafety, JsonUsesIntrinsicsAndPreservesErrors)
{
    eval("JSON.parse = JSON.stringify = () => { throw 'replaced' }");
    auto object = v8::JSON::Parse(context, str(R"({"n":42})")).ToLocalChecked();
    EXPECT_EQ(text(v8::JSON::Stringify(context, object, str("  ")).ToLocalChecked()), "{\n  \"n\": 42\n}");
    EXPECT_EQ(text(v8::JSON::Stringify(context, v8::Undefined(isolate())).ToLocalChecked()), "undefined");
    v8::TryCatch caught(isolate());
    EXPECT_TRUE(v8::JSON::Parse(context, str("!")).IsEmpty());
    ASSERT_TRUE(caught.HasCaught());
    EXPECT_TRUE(caught.Exception()->IsNativeError());
    caught.Reset();
    ASSERT_TRUE(object.As<v8::Object>()->Set(context, str("self"), object).FromJust());
    EXPECT_TRUE(v8::JSON::Stringify(context, object).IsEmpty());
    EXPECT_TRUE(caught.HasCaught());
}

TEST_F(V8CompatSafety, NestedLockersReleaseAndRestoreTheParentLock)
{
    auto* parent = isolate();
    auto backing = v8::SharedArrayBuffer::New(parent, 16)->GetBackingStore();
    EXPECT_FALSE(v8::Locker::IsLocked(parent));
    {
        v8::Locker first(parent);
        {
            v8::Locker second(parent);
            EXPECT_TRUE(v8::Locker::IsLocked(parent));
            std::thread([parent] { EXPECT_FALSE(v8::Locker::IsLocked(parent)); }).join();
            v8::Unlocker release(parent);
            EXPECT_FALSE(v8::Locker::IsLocked(parent));
            std::thread([parent] {
                v8::Locker other(parent);
                EXPECT_TRUE(v8::Locker::IsLocked(parent));
            }).join();

            std::unique_ptr<v8::Isolate, DisposeIsolate> child(v8::Isolate::New());
            v8::Locker lock(child.get());
            v8::Isolate::Scope enter(child.get());
            v8::HandleScope handles(child.get());
            auto local = v8::Context::New(child.get());
            v8::Context::Scope scope(local);
            EXPECT_TRUE(child->IsCurrent());
            EXPECT_FALSE(parent->IsCurrent());
            auto buffer = v8::SharedArrayBuffer::New(child.get(), backing);
            auto view = v8::Uint8Array::New(buffer, 0, 16);
            ASSERT_TRUE(view->Set(local, 5, v8::Integer::New(child.get(), 72)).FromJust());
        }
        EXPECT_TRUE(parent->IsCurrent());
        EXPECT_TRUE(v8::Locker::IsLocked(parent));
        EXPECT_EQ(72, static_cast<uint8_t*>(backing->Data())[5]);
    }
    EXPECT_FALSE(v8::Locker::IsLocked(parent));
}

TEST_F(V8CompatSafety, IsolateEntryAndTaggedHandleLifetime)
{
    std::unique_ptr<v8::Isolate, DisposeIsolate> child(v8::Isolate::New());
    EXPECT_FALSE(child->IsInUse());
    child->Enter();
    child->Enter();
    child->Exit();
    EXPECT_TRUE(child->IsInUse());
    EXPECT_EQ(child.get(), v8::Isolate::TryGetCurrent());
    child->Exit();
    EXPECT_EQ(isolate(), v8::Isolate::GetCurrent());
    EXPECT_EQ(m_allocator.get(), isolate()->GetArrayBufferAllocator());

    struct Visitor final : v8::PersistentHandleVisitor {
        v8::Global<v8::Object> handle;
        int visits = 0;
        void VisitPersistentHandle(v8::Persistent<v8::Value>* value, uint16_t id) override
        {
            EXPECT_EQ(id, 42);
            EXPECT_EQ(id, value->WrapperClassId());
            EXPECT_TRUE(value->IsWeak());
            EXPECT_TRUE(handle == value->Get(v8::Isolate::GetCurrent()));
            ++visits;
            handle.Reset();
        }
    } visitor;
    v8::Global<v8::Object> original(isolate(), v8::Object::New(isolate()));
    original.SetWrapperClassId(42);
    visitor.handle = original.Pass();
    EXPECT_EQ(original.WrapperClassId(), 0);
    isolate()->VisitWeakHandles(&visitor);
    EXPECT_EQ(visitor.visits, 0);
    visitor.handle.SetWeak();
    isolate()->VisitWeakHandles(&visitor);
    isolate()->VisitHandlesWithClassIds(&visitor);
    EXPECT_EQ(visitor.visits, 1);
    EXPECT_TRUE(visitor.handle.IsEmpty());
}

TEST_F(V8CompatSafety, EmbedderDataBelongsToTheCreationContext)
{
    int tag = 0;
    int otherTag = 0;
    EXPECT_EQ(context->GetNumberOfEmbedderDataFields(), 0u);
    {
        v8::HandleScope handles(isolate());
        context->SetEmbedderData(3, eval("({ x: 42 })"));
        context->SetAlignedPointerInEmbedderData(5, &tag);
        context->SetAlignedPointerInEmbedderData(4, nullptr);
        context->GetExtrasBindingObject()->Set(context, str("value"), str("kept")).Check();
    }
    isolate()->LowMemoryNotification();
    EXPECT_EQ(context->GetNumberOfEmbedderDataFields(), 6u);
    EXPECT_TRUE(context->GetEmbedderData(0)->IsUndefined());
    EXPECT_EQ(context->GetAlignedPointerFromEmbedderData(4), nullptr);
    auto object = context->GetEmbedderData(3).As<v8::Object>();
    EXPECT_EQ(text(object->Get(context, str("x")).ToLocalChecked()), "42");
    auto extras = context->GetExtrasBindingObject();
    EXPECT_TRUE(extras->GetPrototype()->IsNull());
    EXPECT_EQ(text(extras->Get(context, str("value")).ToLocalChecked()), "kept");
    {
        auto other = v8::Context::New(isolate());
        v8::Context::Scope scope(other);
        other->SetAlignedPointerInEmbedderData(5, &otherTag);
        EXPECT_EQ(object->GetAlignedPointerFromEmbedderDataInCreationContext(isolate(), 5), &tag);
        EXPECT_EQ(other->GetAlignedPointerFromEmbedderData(5), &otherTag);
        EXPECT_TRUE(other->GetEmbedderData(3)->IsUndefined());
        EXPECT_NE(other->GetExtrasBindingObject(), extras);
    }
    context->SetEmbedderData(5, str("new"));
    EXPECT_EQ(context->GetAlignedPointerFromEmbedderData(5), nullptr);
    EXPECT_EQ(text(context->GetEmbedderData(5)), "new");
}

TEST_F(V8CompatSafety, ContinuationsRestoreRegistrationData)
{
    isolate()->SetMicrotasksPolicy(v8::MicrotasksPolicy::kExplicit);
    expose("readData", v8::Function::New(context, [](const v8::FunctionCallbackInfo<v8::Value>& info) {
                           info.GetReturnValue().Set(info.GetIsolate()->GetContinuationPreservedEmbedderData());
                       }).ToLocalChecked());
    EXPECT_TRUE(isolate()->GetContinuationPreservedEmbedderData()->IsUndefined());
    {
        v8::HandleScope handles(isolate());
        isolate()->SetContinuationPreservedEmbedderData(str("register"));
        eval("var events = [], settle; let p = new Promise(f => settle = f);"
             "p.then(() => events.push(readData()));"
             "(async () => { await p; events.push(readData()) })()");
        isolate()->SetContinuationPreservedEmbedderData(str("resolve"));
        eval("settle(); Promise.resolve().then(() => events.push(readData()))");
        isolate()->SetContinuationPreservedEmbedderData(str("queue"));
        isolate()->EnqueueMicrotask(eval("() => events.push(readData())").As<v8::Function>());
    }
    isolate()->SetContinuationPreservedEmbedderData(str("drain"));
    isolate()->LowMemoryNotification();
    isolate()->PerformMicrotaskCheckpoint();
    EXPECT_EQ(text(eval("events.join()")), "register,register,resolve,queue");
    EXPECT_EQ(text(isolate()->GetContinuationPreservedEmbedderData()), "drain");
}

TEST_F(V8CompatSafety, ContextEntryRestoresTheCaller)
{
    v8::Persistent<v8::Context> second;
    {
        v8::HandleScope handles(isolate());
        auto local = v8::Context::New(isolate());
        second.Reset(isolate(), local);
        local->Enter();
    }
    isolate()->LowMemoryNotification();
    auto entered = isolate()->GetCurrentContext();
    ASSERT_EQ(entered, second.Get(isolate()));
    EXPECT_EQ(isolate()->GetEnteredOrMicrotaskContext(), entered);
    auto proxy = entered->Global();
    auto object = run("({ field: 7 })", entered).ToLocalChecked().As<v8::Object>();
    auto original = eval("({ field: 1 })").As<v8::Object>();
    {
        v8::Context::Scope scope(context);
        EXPECT_EQ(isolate()->GetCurrentContext(), context);
        EXPECT_EQ(proxy->GetCreationContext().ToLocalChecked(), entered);
        EXPECT_EQ(object->GetCreationContext().ToLocalChecked(), entered);
        EXPECT_EQ(original->GetCreationContext().ToLocalChecked(), context);
        auto current = isolate()->GetCurrentContext();
        current->Exit();
        EXPECT_EQ(isolate()->GetCurrentContext(), entered);
        current->Enter();
    }
    entered->Exit();
    EXPECT_EQ(entered, second.Get(isolate()));
    EXPECT_EQ(isolate()->GetCurrentContext(), context);
    EXPECT_EQ(isolate()->GetEnteredOrMicrotaskContext(), context);
}

TEST_F(V8CompatSafety, NativeIntegersAndBigIntRoundTrip)
{
    EXPECT_TRUE(eval("-2147483648")->IsInt32());
    EXPECT_TRUE(v8::Number::New(isolate(), 7)->IsInt32());
    EXPECT_EQ(v8::Integer::New(isolate(), -23).As<v8::Int32>()->Value(), -23);
    EXPECT_FALSE(eval("2147483648")->IsInt32());
    EXPECT_FALSE(eval("-0")->IsInt32());
    EXPECT_FALSE(eval("3.5")->IsInt32());
    EXPECT_FALSE(eval("'1'")->IsInt32());
    auto signedMin = v8::BigInt::New(isolate(), std::numeric_limits<int64_t>::min());
    auto unsignedMax = v8::BigInt::NewFromUnsigned(isolate(), std::numeric_limits<uint64_t>::max());
    bool lossless = false;
    EXPECT_EQ(signedMin->Int64Value(&lossless), std::numeric_limits<int64_t>::min());
    EXPECT_TRUE(lossless);
    EXPECT_EQ(unsignedMax->Uint64Value(&lossless), std::numeric_limits<uint64_t>::max());
    EXPECT_TRUE(lossless);
    EXPECT_EQ(unsignedMax->Int64Value(&lossless), -1);
    EXPECT_FALSE(lossless);
    EXPECT_EQ(eval("2n ** 64n + 17n").As<v8::BigInt>()->Uint64Value(&lossless), 17u);
    EXPECT_FALSE(lossless);
    EXPECT_EQ(eval("-1n").As<v8::BigInt>()->Uint64Value(&lossless), std::numeric_limits<uint64_t>::max());
    EXPECT_FALSE(lossless);
}

TEST_F(V8CompatSafety, NativeLocalCollectionsAndPersistentHandles)
{
    EXPECT_EQ(v8::Uint8Array::kMaxLength, ArrayBufferRef::MaxByteLength);
    EXPECT_EQ(v8::Float64Array::kMaxLength, ArrayBufferRef::MaxByteLength / sizeof(double));
    auto callback = v8::Function::New(context, [](const v8::FunctionCallbackInfo<v8::Value>& args) {
                        v8::LocalVector<v8::Value> values(args.GetIsolate());
                        for (int i = 0; i < args.Length(); ++i)
                            values.push_back(args[i]);
                        if (values.empty()) {
                            args.GetReturnValue().SetUndefined();
                            return;
                        }
                        args.GetReturnValue().Set(v8::Array::New(args.GetIsolate(), values.data(), values.size()));
                    }).ToLocalChecked();
    expose("gather", callback);
    EXPECT_TRUE(eval("gather()")->IsUndefined());
    EXPECT_EQ(text(eval("gather(7, 'x', false).join()")), "7,x,false");
    v8::Persistent<v8::Object> holder;
    {
        v8::SealHandleScope sealed(isolate());
        v8::HandleScope handles(isolate());
        holder.Reset(isolate(), eval("({ n: 42 })").As<v8::Object>());
    }
    isolate()->RequestGarbageCollectionForTesting(v8::Isolate::kFullGarbageCollection);
    EXPECT_EQ(holder.Get(isolate())->Get(context, str("n")).ToLocalChecked()->Int32Value(context).FromJust(), 42);
}

TEST_F(V8CompatSafety, StringConversionsPreserveCodeUnits)
{
    auto literal = v8::String::NewFromUtf8Literal(isolate(), "a\0b");
    EXPECT_EQ(text(literal), std::string("a\0b", 3));
    const uint16_t units[] = { 0xd55c, 0x0000, 0xd83c, 0xdfac, 0xd800, 0 };
    auto value = v8::String::NewFromTwoByte(isolate(), units, v8::NewStringType::kNormal, 5).ToLocalChecked();
    v8::String::Value decoded(isolate(), value);
    ASSERT_EQ(decoded.length(), 5);
    EXPECT_TRUE(std::equal(units, units + 6, *decoded));
    EXPECT_EQ(v8::String::NewFromTwoByte(isolate(), units).ToLocalChecked()->Length(), 1);
    EXPECT_EQ(v8::String::NewFromTwoByte(isolate(), nullptr, v8::NewStringType::kNormal, 0).ToLocalChecked()->Length(), 0);
    EXPECT_TRUE(v8::String::NewFromTwoByte(isolate(), nullptr).IsEmpty());
    EXPECT_TRUE(v8::String::NewFromTwoByte(isolate(), units, v8::NewStringType::kNormal, -2).IsEmpty());
    v8::TryCatch caught(isolate());
    v8::String::Value invalid(isolate(), eval("({ toString() { throw 1; } })"));
    EXPECT_EQ(*invalid, nullptr);
    EXPECT_FALSE(caught.HasCaught());
    EXPECT_EQ(text(eval("123n")->TypeOf(isolate())), "bigint");
    EXPECT_EQ(text(v8::Null(isolate())->TypeOf(isolate())), "object");
}

TEST_F(V8CompatSafety, Latin1AndTwoByteStringsSharePropertyKeys)
{
    const uint8_t bytes[] = { 'm', 'e', 't', 'h', 0xf6, 'd', 0 };
    const uint16_t units[] = { 'm', 'e', 't', 'h', 0xf6, 'd', 0 };
    auto narrow = v8::String::NewFromOneByte(isolate(), bytes).ToLocalChecked();
    auto wide = v8::String::NewFromTwoByte(isolate(), units).ToLocalChecked();
    ASSERT_TRUE(narrow->StrictEquals(wide));

    auto object = v8::Object::New(isolate());
    ASSERT_TRUE(object->Set(context, narrow, v8::True(isolate())).FromJust());
    EXPECT_TRUE(object->Get(context, wide).ToLocalChecked()->IsTrue());
    ASSERT_TRUE(object->Set(context, wide, v8::False(isolate())).FromJust());
    EXPECT_TRUE(object->Get(context, narrow).ToLocalChecked()->IsFalse());
    EXPECT_EQ(object->GetOwnPropertyNames(context).ToLocalChecked()->Length(), 1u);
}

TEST_F(V8CompatSafety, PropertyNamesPreserveNumericIndices)
{
    auto object = eval("({0: 0, 7: 0, '01': 0, 4294967294: 0, 4294967295: 0, '-0': 0})").As<v8::Object>();
    EXPECT_TRUE(object->Has(context, 7u).FromMaybe(false));
    EXPECT_FALSE(object->Has(context, 1u).FromMaybe(true));
    expose("keys", object->GetPropertyNames(context).ToLocalChecked());
    EXPECT_EQ(text(eval("JSON.stringify(keys)")), R"([0,7,4294967294,"01","4294967295","-0"])");
}

TEST_F(V8CompatSafety, KeyFiltersRespectSymbolsShadowingAndNativeAccessors)
{
    auto object = eval("const sym = Symbol('k'); const p = {hidden: 0, visible: 1};"
                       "Object.defineProperty({__proto__:p, 1:1, [sym]:2}, 'hidden', {value:3})")
                      .As<v8::Object>();
    expose("own", object->GetOwnPropertyNames(context, v8::ALL_PROPERTIES, v8::KeyConversionMode::kConvertToString).ToLocalChecked());
    EXPECT_TRUE(eval("own.length === 3 && own[0] === '1' && own[1] === 'hidden' && own[2] === sym")->IsTrue());
    expose("all", object->GetPropertyNames(context).ToLocalChecked());
    EXPECT_EQ(text(eval("JSON.stringify(all)")), R"([1,"visible"])");
    expose("symbols", object->GetPropertyNames(context, v8::KeyCollectionMode::kOwnOnly, v8::SKIP_STRINGS, v8::IndexFilter::kSkipIndices).ToLocalChecked());
    EXPECT_TRUE(eval("symbols.length === 1 && symbols[0] === sym")->IsTrue());
    EXPECT_EQ(object->GetPropertyAttributes(context, str("hidden")).FromJust(), v8::ReadOnly | v8::DontEnum | v8::DontDelete);
    auto descriptor = object->GetOwnPropertyDescriptor(context, eval("sym").As<v8::Name>()).ToLocalChecked();
    expose("descriptor", descriptor);
    EXPECT_TRUE(eval("descriptor.value === 2 && descriptor.enumerable")->IsTrue());

    int reads = 0;
    auto tmpl = v8::ObjectTemplate::New(isolate());
    v8::Global<v8::External> weak;
    {
        v8::HandleScope scope(isolate());
        auto data = v8::External::New(isolate(), &reads);
        weak.Reset(isolate(), data);
        weak.SetWeak();
        tmpl->Set(isolate(), "field", str("constant"));
        tmpl->SetAccessor(str("other"), [](v8::Local<v8::String>, const v8::PropertyCallbackInfo<v8::Value>&) {});
        tmpl->SetAccessor(str("count"), [](v8::Local<v8::String>, const v8::PropertyCallbackInfo<v8::Value>& info) {
            auto* counter = static_cast<int*>(info.Data().As<v8::External>()->Value());
            info.GetReturnValue().Set(++*counter); }, nullptr, data);
    }
    collectV8WeakObjects(isolate());
    ASSERT_FALSE(weak.IsEmpty());
    auto instance = tmpl->NewInstance(context).ToLocalChecked();
    expose("instanceKeys", instance->GetOwnPropertyNames(context).ToLocalChecked());
    EXPECT_EQ(text(eval("instanceKeys.join()")), "count,other,field");
    EXPECT_EQ(instance->GetPropertyAttributes(context, str("count")).FromJust(), v8::ReadOnly);
    EXPECT_EQ(reads, 0);
    EXPECT_EQ(instance->Get(context, str("count")).ToLocalChecked()->Int32Value(context).FromJust(), 1);
}

TEST_F(V8CompatSafety, CollectionPreviewsKeepIteratorPositionAndClonePreservesDescriptors)
{
    auto it = eval("globalThis.it = new Map([[1,2], [3,4], [5,6]]).entries(); it.next(); it").As<v8::Object>();
    bool pairs = false;
    auto preview = it->PreviewEntries(&pairs).ToLocalChecked();
    EXPECT_TRUE(pairs);
    EXPECT_EQ(text(preview), "3,4,5,6");
    EXPECT_EQ(text(eval("it.next().value")), "3,4");
    auto entries = eval("new Set([7, 8]).entries()").As<v8::Object>();
    EXPECT_EQ(text(entries->PreviewEntries(&pairs).ToLocalChecked()), "7,7,8,8");
    EXPECT_TRUE(pairs);
    auto original = eval("globalThis.reads=0; Object.freeze({nested:{},get x(){return ++reads}})").As<v8::Object>();
    auto copy = original->Clone(isolate());
    ASSERT_FALSE(copy.IsEmpty());
    EXPECT_FALSE(copy == original);
    EXPECT_TRUE(copy->Get(context, str("nested")).ToLocalChecked() == original->Get(context, str("nested")).ToLocalChecked());
    EXPECT_EQ(text(eval("reads")), "0");
    EXPECT_EQ(text(copy->Get(context, str("x")).ToLocalChecked()), "1");
    EXPECT_FALSE(copy->CreateDataProperty(context, str("added"), preview).FromJust());
}

TEST_F(V8CompatSafety, ArraysAndDatesUseNativeOperations)
{
    int index = 0;
    auto values = v8::Array::New(context, 3, [&]() -> v8::MaybeLocal<v8::Value> {
                      return v8::Integer::New(isolate(), index++);
                  }).ToLocalChecked();
    EXPECT_EQ(text(values), "0,1,2");
    auto sparse = eval("Object.setPrototypeOf([3,,5], {1:7})").As<v8::Array>();
    int sum = 0;
    auto takeTwo = [](uint32_t i, v8::Local<v8::Value> value, void* data) {
        *static_cast<int*>(data) += value.As<v8::Int32>()->Value();
        return i == 1 ? v8::Array::CallbackResult::kBreak : v8::Array::CallbackResult::kContinue;
    };
    EXPECT_TRUE(sparse->Iterate(context, takeTwo, &sum).IsJust());
    EXPECT_EQ(sum, 10);
    auto date = v8::Date::Parse(context, str("2025-12-13T23:45:52.004+01:30")).ToLocalChecked().As<v8::Date>();
    EXPECT_EQ(text(date->ToISOString()), "2025-12-13T22:15:52.004Z");
    EXPECT_EQ(text(date->ToUTCString()), "Sat, 13 Dec 2025 22:15:52 GMT");
    auto invalid = v8::Date::Parse(context, str("not a date")).ToLocalChecked().As<v8::Date>();
    EXPECT_EQ(text(invalid->ToISOString()), "Invalid Date");
}

TEST_F(V8CompatSafety, DynamicSourcePolicySeesInputAndCanReplaceIt)
{
    context->AllowCodeGenerationFromStrings(false);
    context->SetErrorMessageForCodeGenerationFromStrings(str("blocked"));
    isolate()->SetModifyCodeGenerationFromStringsCallback([](v8::Local<v8::Context> context, v8::Local<v8::Value> source, bool codeLike) {
        auto* isolate = context->GetIsolate();
        EXPECT_FALSE(codeLike);
        EXPECT_TRUE(isolate->GetCurrentContext() == context);
        v8::String::Utf8Value utf8(isolate, source);
        std::string input(*utf8, utf8.length());
        if (input == "replace")
            return v8::ModifyCodeGenerationFromStringsResult{ true, v8::String::NewFromUtf8Literal(isolate, "40 + 2") };
        if (input == "(function anonymous(n\n) {\nreturn n\n})")
            return v8::ModifyCodeGenerationFromStringsResult{ true, v8::String::NewFromUtf8Literal(isolate, "(function anonymous(n\n) {\nreturn n + 1\n})") };
        return v8::ModifyCodeGenerationFromStringsResult{};
    });
    EXPECT_TRUE(eval("eval('replace') === 42 && (0, eval)('replace') === 42")->IsTrue());
    EXPECT_TRUE(eval("Function('n', 'return n')(41) === 42")->IsTrue());
    EXPECT_TRUE(eval("try { (async function*(){}).constructor('yield 1'); false } catch(e) { e instanceof EvalError && e.message === 'blocked' }")->IsTrue());
    isolate()->SetAllowCodeGenerationFromStringsCallback([](v8::Local<v8::Context> ctx, v8::Local<v8::String> source) {
        return source->StrictEquals(v8::String::NewFromUtf8Literal(ctx->GetIsolate(), "6*7"));
    });
    EXPECT_TRUE(eval("eval('6*7') === 42")->IsTrue());
    EXPECT_TRUE(eval("try { eval('other'); false } catch(e) { e instanceof EvalError }")->IsTrue());
    isolate()->SetModifyCodeGenerationFromStringsCallback(nullptr);
    context->AllowCodeGenerationFromStrings(true);
}

TEST_F(V8CompatSafety, CodeLikeObjectsFollowTheConstructorInstanceTemplate)
{
    auto ctor = v8::FunctionTemplate::New(isolate());
    auto shape = v8::ObjectTemplate::New(isolate(), ctor);
    shape->SetCodeLike();
    auto object = shape->NewInstance(context).ToLocalChecked();
    EXPECT_TRUE(ctor->HasInstance(object));
    EXPECT_FALSE(object->IsCodeLike(isolate()));
    auto branded = v8::FunctionTemplate::New(isolate());
    branded->InstanceTemplate()->SetCodeLike();
    auto like = branded->GetFunction(context).ToLocalChecked()->NewInstance(context).ToLocalChecked();
    EXPECT_TRUE(like->IsCodeLike(isolate()));
    expose("like", like);
    EXPECT_TRUE(eval("like.toString = () => '6 * 7'; eval(like) === 42")->IsTrue());
    context->AllowCodeGenerationFromStrings(false);
    EXPECT_TRUE(eval("eval(like) === like")->IsTrue());
    context->AllowCodeGenerationFromStrings(true);
}

TEST_F(V8CompatSafety, ObjectTemplateFlagsAffectJavaScriptInstances)
{
    auto shape = v8::ObjectTemplate::New(isolate());
    shape->SetImmutableProto();
    shape->SetCodeLike();
    shape->MarkAsUndetectable();
    ASSERT_TRUE(shape->IsCodeLike());
    ASSERT_TRUE(shape->IsImmutableProto());
    auto object = shape->NewInstance(context).ToLocalChecked();
    EXPECT_TRUE(object->IsUndetectable());
    EXPECT_TRUE(object->IsCodeLike(isolate()));
    expose("host", object);
    EXPECT_TRUE(eval("typeof host === 'undefined' && !host && host == null && host !== undefined")->BooleanValue(isolate()));
    EXPECT_TRUE(eval("!Reflect.setPrototypeOf(host, null) && Reflect.setPrototypeOf(host, Object.getPrototypeOf(host))")->BooleanValue(isolate()));
}

TEST_F(V8CompatSafety, ExplicitReceiverAndSilentAssignmentFailure)
{
    auto base = eval("({ x: 1, get a(){return this.x}, set a(v){this.x = v}, set b(v){throw v} })").As<v8::Object>();
    auto child = eval("({x: 42})").As<v8::Object>();
    EXPECT_EQ(text(base->Get(context, str("a"), child).ToLocalChecked()), "42");
    EXPECT_EQ(text(base->Get(context, str("a"), {}).ToLocalChecked()), "1");
    EXPECT_TRUE(base->Set(context, str("a"), str("ok"), child).FromJust());
    EXPECT_EQ(text(child->Get(context, str("x")).ToLocalChecked()), "ok");
    EXPECT_EQ(text(base->Get(context, str("x")).ToLocalChecked()), "1");
    auto frozen = eval("Object.freeze({x: 9})").As<v8::Object>();
    EXPECT_TRUE(frozen->Set(context, str("x"), str("ignored")).FromJust());
    EXPECT_TRUE(base->Set(context, str("x"), str("ignored"), frozen).FromJust());
    EXPECT_EQ(text(frozen->Get(context, str("x")).ToLocalChecked()), "9");
    v8::TryCatch caught(isolate());
    EXPECT_TRUE(base->Set(context, str("b"), str("boom"), child).IsNothing());
    ASSERT_TRUE(caught.HasCaught());
    EXPECT_EQ(text(caught.Exception()), "boom");
}

TEST_F(V8CompatSafety, ObjectQueriesBorrowPersistentAndTracedSlots)
{
    auto type = v8::ObjectTemplate::New(isolate());
    type->SetInternalFieldCount(2);
    auto object = type->NewInstance(context).ToLocalChecked();
    int data = 42;
    object->SetAlignedPointerInInternalField(1, &data);
    v8::Global<v8::Object> strong(isolate(), object);
    v8::TracedReference<v8::Object> traced(isolate(), object);
    auto copy = traced;
    int before = v8::HandleScope::NumberOfHandles(isolate());
    EXPECT_EQ(v8::Object::GetIsolate(traced), isolate());
    EXPECT_EQ(v8::Object::GetIsolate(copy), isolate());
    EXPECT_EQ(v8::Object::InternalFieldCount(strong), 2);
    EXPECT_EQ(v8::Object::InternalFieldCount(traced), 2);
    EXPECT_EQ(v8::Object::GetAlignedPointerFromInternalField(strong, 1), &data);
    EXPECT_EQ(v8::Object::GetAlignedPointerFromInternalField(copy, 1), &data);
    EXPECT_EQ(v8::HandleScope::NumberOfHandles(isolate()), before);
    EXPECT_EQ(v8::Object::GetCreationContext(isolate(), strong).ToLocalChecked(), context);
    EXPECT_EQ(v8::Object::GetCreationContext(strong).ToLocalChecked(), context);
    EXPECT_EQ(v8::Object::CreationContext(strong), context);
}

TEST_F(V8CompatSafety, ObjectOperationsPreservePropertyKindsAndReceivers)
{
    auto root = eval("({get answer(){return this.n}, get constructor(){throw 1}})").As<v8::Object>();
    auto key = str("answer");
    auto child = eval("({n:42})").As<v8::Object>();
    EXPECT_TRUE(child->SetPrototypeV2(context, root).FromJust());
    EXPECT_TRUE(child->GetPrototypeV2() == root);
    EXPECT_TRUE(root->HasRealNamedCallbackProperty(context, key).FromJust());
    EXPECT_FALSE(child->HasRealNamedProperty(context, key).FromJust());
    EXPECT_EQ(text(child->GetRealNamedPropertyInPrototypeChain(context, key).ToLocalChecked()), "42");
    EXPECT_TRUE(child->GetRealNamedProperty(context, str("missing")).IsEmpty());
    EXPECT_TRUE(child->GetRealNamedPropertyAttributes(context, str("missing")).IsNothing());
    EXPECT_EQ(text(child->GetConstructorName()), "Object");
    EXPECT_EQ(text(child->ObjectProtoToString(context).ToLocalChecked()), "[object Object]");
    v8::PropertyDescriptor data(eval("12"), false);
    auto* storage = data.get_private();
    EXPECT_NE(storage, nullptr);
    data.set_configurable(true);
    EXPECT_TRUE(child->DefineProperty(context, key, data).FromJust());
    v8::PropertyDescriptor change;
    EXPECT_EQ(data.get_private(), storage);
    EXPECT_NE(change.get_private(), storage);
    change.set_enumerable(true);
    EXPECT_TRUE(child->DefineProperty(context, key, change).FromJust());
    EXPECT_EQ(child->GetRealNamedPropertyAttributes(context, key).FromJust(), v8::ReadOnly);
    EXPECT_EQ(text(child->GetRealNamedProperty(context, key).ToLocalChecked()), "12");
    EXPECT_TRUE(child->CreateDataProperty(context, 2, root).FromJust());
    EXPECT_TRUE(child->HasRealIndexedProperty(context, 2).FromJust());
    EXPECT_TRUE(child->SetIntegrityLevel(context, v8::IntegrityLevel::kFrozen).FromJust());
    EXPECT_FALSE(child->CreateDataProperty(context, str("other"), key).FromJust());

    auto ctor = eval("(class Point {constructor(n){this.n=n}})").As<v8::Object>();
    ASSERT_TRUE(ctor->IsCallable());
    ASSERT_TRUE(ctor->IsConstructor());
    v8::Local<v8::Value> args[]{ eval("17") };
    auto instance = ctor->CallAsConstructor(context, 1, args).ToLocalChecked().As<v8::Object>();
    EXPECT_EQ(text(instance->GetConstructorName()), "Point");
    EXPECT_EQ(text(instance->Get(context, str("n")).ToLocalChecked()), "17");
}

TEST_F(V8CompatSafety, LazyDataPropertiesReplaceTheOriginalAccessorOnly)
{
    auto shape = v8::ObjectTemplate::New(isolate());
    auto key = str("n");
    auto counter = eval("({n:0})");
    auto compute = [](v8::Local<v8::Name> key, const v8::PropertyCallbackInfo<v8::Value>& info) {
        auto context = info.GetIsolate()->GetCurrentContext();
        auto state = info.Data().As<v8::Object>();
        auto next = state->Get(context, key).ToLocalChecked()->Int32Value(context).FromJust() + 1;
        state->Set(context, key, v8::Integer::New(info.GetIsolate(), next)).Check();
        info.GetReturnValue().Set(next);
    };
    shape->SetLazyDataProperty(key, compute, counter, v8::DontEnum);
    auto first = shape->NewInstance(context).ToLocalChecked();
    auto second = shape->NewInstance(context).ToLocalChecked();
    collectV8WeakObjects(isolate());
    EXPECT_TRUE(first->HasRealNamedCallbackProperty(context, key).FromJust());
    EXPECT_EQ(text(first->Get(context, key).ToLocalChecked()), "1");
    EXPECT_EQ(text(first->Get(context, key).ToLocalChecked()), "1");
    EXPECT_FALSE(first->HasRealNamedCallbackProperty(context, key).FromJust());
    EXPECT_EQ(first->GetRealNamedPropertyAttributes(context, key).FromJust(), v8::DontEnum);
    EXPECT_EQ(text(second->Get(context, key).ToLocalChecked()), "2");
    EXPECT_TRUE(first->SetNativeDataProperty(context, key, compute, nullptr, counter).FromJust());
    EXPECT_EQ(text(first->Get(context, key).ToLocalChecked()), "3");
    EXPECT_EQ(text(first->Get(context, key).ToLocalChecked()), "4");
    EXPECT_TRUE(first->Set(context, key, str("written")).FromJust());
    EXPECT_EQ(text(first->Get(context, key).ToLocalChecked()), "written");
    auto replace = [](v8::Local<v8::Name> key, const v8::PropertyCallbackInfo<v8::Value>& info) {
        auto context = info.GetIsolate()->GetCurrentContext();
        info.This()->Set(context, key, v8::Integer::New(info.GetIsolate(), 9)).Check();
        info.GetReturnValue().Set(5);
    };
    EXPECT_TRUE(second->SetLazyDataProperty(context, key, replace).FromJust());
    EXPECT_EQ(text(second->Get(context, key).ToLocalChecked()), "5");
    EXPECT_EQ(text(second->Get(context, key).ToLocalChecked()), "9");
}

TEST_F(V8CompatSafety, IntegrityChangesDoNotEvaluateNativeProperties)
{
    int reads = 0;
    auto counter = v8::External::New(isolate(), &reads);
    auto get = [](v8::Local<v8::Name>, const v8::PropertyCallbackInfo<v8::Value>& info) {
        ++*static_cast<int*>(info.Data().As<v8::External>()->Value());
        info.GetReturnValue().Set(42);
    };
    auto shape = v8::ObjectTemplate::New(isolate());
    shape->SetLazyDataProperty(str("lazy"), get, counter);
    shape->SetNativeDataProperty(str("native"), get, nullptr, counter);
    auto sealed = shape->NewInstance(context).ToLocalChecked();
    auto frozen = shape->NewInstance(context).ToLocalChecked();
    context->Global()->Set(context, str("s"), sealed).Check();
    context->Global()->Set(context, str("f"), frozen).Check();
    EXPECT_TRUE(sealed->SetIntegrityLevel(context, v8::IntegrityLevel::kSealed).FromJust());
    EXPECT_TRUE(frozen->SetIntegrityLevel(context, v8::IntegrityLevel::kFrozen).FromJust());
    EXPECT_TRUE(eval("Object.isFrozen(s) && Object.isFrozen(f)")->IsTrue());
    EXPECT_EQ(reads, 0);
    EXPECT_TRUE(eval("s.native === 42 && Object.isFrozen(s)")->IsTrue());
    EXPECT_TRUE(eval("s.lazy === 42 && !Object.isFrozen(s)")->IsTrue());
    EXPECT_TRUE(eval("f.lazy === 42 && Object.isFrozen(f) && !Reflect.set(f, 'native', 1)")->IsTrue());
    EXPECT_EQ(reads, 3);
    EXPECT_FALSE(eval("Object.isFrozen(Object.seal([]))")->IsTrue());
}

TEST_F(V8CompatSafety, DeepFreezeTraversesClosuresAndEmbedderChildren)
{
    class Delegate final : public v8::Context::DeepFreezeDelegate {
    public:
        v8::Local<v8::Object> host;
        v8::Local<v8::Object> child;
        bool visited = false;
        bool FreezeEmbedderObjectAndGetChildren(v8::Local<v8::Object> object, v8::LocalVector<v8::Object>& children) override
        {
            if (object == host) {
                visited = true;
                children.push_back(child);
            }
            return true;
        }
    } delegate;
    auto shape = v8::ObjectTemplate::New(isolate());
    shape->SetInternalFieldCount(1);
    delegate.host = shape->NewInstance(context).ToLocalChecked();
    delegate.child = eval("({ nested: [] })").As<v8::Object>();
    context->Global()->Set(context, str("host"), delegate.host).Check();
    eval("var hits = 0; const read = (() => { const hidden = { get x() { ++hits } };"
         "hidden.self = hidden; return () => hidden })();");
    ASSERT_TRUE(context->DeepFreeze(&delegate).IsJust());
    EXPECT_TRUE(delegate.visited);
    EXPECT_TRUE(eval("hits === 0 && [globalThis, Array.prototype, host, read, read(),"
                     "Object.getOwnPropertyDescriptor(read(), 'x').get].every(Object.isFrozen)")
                    ->IsTrue());
    auto check = eval("value => Object.isFrozen(value) && Object.isFrozen(value.nested)").As<v8::Function>();
    v8::Local<v8::Value> arg = delegate.child;
    EXPECT_TRUE(check->Call(context, v8::Undefined(isolate()), 1, &arg).ToLocalChecked()->IsTrue());
}

TEST_F(V8CompatSafety, DeepFreezeRejectsMutableCapturesBeforeFreezing)
{
    eval("var root = {}; var next = (() => { let counter = 0; return () => ++counter })();");
    v8::TryCatch catcher(isolate());
    ASSERT_TRUE(context->DeepFreeze().IsNothing());
    ASSERT_TRUE(catcher.HasCaught());
    EXPECT_EQ(text(catcher.Exception()), "TypeError: Cannot DeepFreeze non-const value counter");
    catcher.Reset();
    EXPECT_TRUE(eval("Object.isExtensible(root) && Object.isExtensible(globalThis) && next() === 1")->IsTrue());
}

TEST_F(V8CompatSafety, NativeAccessorPreservesReceiverAndCallbackData)
{
    auto objectTemplate = v8::ObjectTemplate::New(isolate());
    {
        v8::HandleScope handles(isolate());
        objectTemplate->Set(isolate(), "base", v8::Integer::New(isolate(), 39));
        objectTemplate->SetAccessor(
            str("value"),
            [](v8::Local<v8::String> name, const v8::PropertyCallbackInfo<v8::Value>& info) {
                auto* isolate = info.GetIsolate();
                auto context = isolate->GetCurrentContext();
                EXPECT_EQ(name->Length(), 5);
                auto base = v8::String::NewFromUtf8Literal(isolate, "base");
                auto add = info.Data()->Int32Value(context).FromJust();
                auto value = info.This()->Get(context, base).ToLocalChecked()->Int32Value(context).FromJust();
                info.GetReturnValue().Set(value + add);
            },
            [](v8::Local<v8::String>, v8::Local<v8::Value> value, const v8::PropertyCallbackInfo<void>& info) {
                auto* isolate = info.GetIsolate();
                if (!value->IsNumber()) {
                    isolate->ThrowException(v8::Exception::TypeError(v8::String::NewFromUtf8Literal(isolate, "number required")));
                    return;
                }
                auto base = v8::String::NewFromUtf8Literal(isolate, "base");
                EXPECT_TRUE(info.This()->Set(isolate->GetCurrentContext(), base, value).FromMaybe(false));
            },
            v8::Integer::New(isolate(), 3));
    }
    isolate()->LowMemoryNotification();
    expose("parent", objectTemplate->NewInstance(context).ToLocalChecked());
    EXPECT_EQ(eval("parent.value")->Int32Value(context).FromJust(), 42);
    EXPECT_EQ(text(eval("let child = Object.create(parent); child.value = 4; [child.value, parent.value].join()")), "7,42");
    EXPECT_TRUE(eval("try { child.value = null; false } catch (e) { e instanceof TypeError }")->BooleanValue(isolate()));
}

TEST_F(V8CompatSafety, CompileHintsFollowCallsAndNestedFunctionBoundaries)
{
    using Compiler = v8::ScriptCompiler;
    auto code = str("function f(){ function z(){return 3} return z()} function g(){return 5} f(); f;");
    Compiler::Source source(code);
    auto script = Compiler::Compile(context, &source, Compiler::kProduceCompileHints).ToLocalChecked();
    auto collector = script->GetCompileHintsCollector();
    EXPECT_TRUE(collector->GetCompileHints(isolate()).empty());
    auto function = script->Run(context).ToLocalChecked().As<v8::Function>();
    EXPECT_EQ(script->GetProducedCompileHints(), (std::vector<int>{ 10, 24 }));
    EXPECT_EQ(text(function->Call(context, context->Global(), 0, nullptr).ToLocalChecked()), "3");
    EXPECT_EQ(collector->GetCompileHints(isolate()), (std::vector<int>{ 10, 24 }));
    auto callback = [](int position, void* data) {
        static_cast<std::vector<int>*>(data)->push_back(position);
        return position == 10;
    };
    std::vector<int> requests;
    Compiler::Source next(code, v8::ScriptOrigin(str("next.js")), callback, &requests);
    auto consumer = Compiler::Compile(context, &next, Compiler::kConsumeCompileHints).ToLocalChecked();
    EXPECT_EQ(requests, (std::vector<int>{ 10, 24, 59 }));
    EXPECT_TRUE(consumer->Run(context).ToLocalChecked()->IsFunction());
    EXPECT_TRUE(consumer->GetProducedCompileHints().empty());
    EXPECT_EQ(requests.size(), 3u);

    requests.clear();
    Compiler::Source arrows(str("var a=(x=()=>3)=>()=>x(); a()()"), v8::ScriptOrigin(str("arrows.js")), callback, &requests);
    auto nested = Compiler::Compile(context, &arrows, Compiler::kConsumeCompileHints).ToLocalChecked();
    EXPECT_EQ(requests, (std::vector<int>{ 9, 6, 17 }));
    EXPECT_EQ(text(nested->Run(context).ToLocalChecked()), "3");
}

TEST_F(V8CompatSafety, CompileHintsRespectDirectiveKindAndSourceBoundaries)
{
    using Compiler = v8::ScriptCompiler;
    auto positions = [&](const std::string& prefix, int option) {
        auto code = prefix + "function f(){return 1} function b(){return 2} f();b();";
        Compiler::Source source(str(code.c_str()));
        auto flags = static_cast<Compiler::CompileOptions>(Compiler::kProduceCompileHints | option);
        auto script = Compiler::Compile(context, &source, flags).ToLocalChecked();
        EXPECT_EQ(text(script->Run(context).ToLocalChecked()), "2");
        auto positions = script->GetProducedCompileHints();
        for (auto& value : positions)
            value -= static_cast<int>(prefix.size());
        return positions;
    };
    constexpr int all = Compiler::kFollowCompileHintsMagicComment;
    constexpr int selected = Compiler::kFollowCompileHintsPerFunctionMagicComment;
    std::vector<int> both{ 10, 33 };
    EXPECT_TRUE(positions("//# allFunctionsCalledOnLoad\n", all).empty());
    EXPECT_EQ(positions("//# allFunctionsCalledOnLoad\n", selected), both);
    EXPECT_EQ(positions("var x;\n//# allFunctionsCalledOnLoad\n", all), both);
    EXPECT_EQ(positions("//# functionsCalledOnLoad=W\n", selected), (std::vector<int>{ 33 }));
    EXPECT_TRUE(positions("//# functionsCalledOnLoad=WqB\n", selected).empty());
    EXPECT_EQ(positions("//# functionsCalledOnLoad=W!\n", selected), both);
    EXPECT_EQ(positions("var x = `//# functionsCalledOnLoad=W\n`; ", selected), both);
}

TEST_F(V8CompatSafety, StreamingRetainsSplitSourceAndReportsParseErrors)
{
    using Compiler = v8::ScriptCompiler;
    using Source = Compiler::StreamedSource;
    struct Feed : Compiler::ExternalSourceStream {
        explicit Feed(std::vector<std::string> input)
            : input(std::move(input))
        {
        }
        size_t GetMoreData(const uint8_t** chunk) override
        {
            if (pos == input.size())
                return 0;
            auto& part = input[pos++];
            auto* bytes = new uint8_t[part.size()];
            std::copy(part.begin(), part.end(), bytes);
            *chunk = bytes;
            return part.size();
        }
        std::vector<std::string> input;
        size_t pos = 0;
    };
    v8::ScriptOrigin origin(str("stream.js"));
    Source source(new Feed({ "'a\xf0\x9f", "\x9a\x80'" }), Source::UTF8);
    std::unique_ptr<Compiler::ScriptStreamingTask> task(Compiler::StartStreaming(isolate(), &source));
    ASSERT_TRUE(task);
#if defined(ENABLE_THREADING)
    std::thread worker([&] { task->Run(); });
    worker.join();
#else
    task->Run();
#endif
    auto script = Compiler::Compile(context, &source, str("'a\xf0\x9f\x9a\x80'"), origin).ToLocalChecked();
    EXPECT_EQ(text(script->Run(context).ToLocalChecked()), "a\xf0\x9f\x9a\x80");
    EXPECT_EQ(text(script->GetResourceName()), "stream.js");
    EXPECT_GE(source.compilation_details().background_time_in_microseconds, 0);
    EXPECT_GE(source.compilation_details().foreground_time_in_microseconds, 0);

    Source hints(new Feed({ "class C", "{m(){return 9}};", "new C().m();" }), Source::UTF8);
    task.reset(Compiler::StartStreaming(isolate(), &hints, v8::ScriptType::kClassic, Compiler::kProduceCompileHints));
    ASSERT_TRUE(task);
    task->Run();
    auto compiled = Compiler::Compile(context, &hints, str("class C{m(){return 9}};new C().m();"), origin).ToLocalChecked();
    EXPECT_EQ(text(compiled->Run(context).ToLocalChecked()), "9");
    EXPECT_EQ(compiled->GetProducedCompileHints(), (std::vector<int>{ 0, 9 }));

    Source invalid(new Feed({ "export ", "const ;" }), Source::ONE_BYTE);
    task.reset(Compiler::StartStreaming(isolate(), &invalid, v8::ScriptType::kModule));
    ASSERT_TRUE(task);
    task->Run();
    v8::TryCatch caught(isolate());
    v8::ScriptOrigin moduleOrigin(str("stream.mjs"), 0, 0, false, -1, {}, false, false, true);
    EXPECT_TRUE(Compiler::CompileModule(context, &invalid, str("export const ;"), moduleOrigin).IsEmpty());
    EXPECT_TRUE(caught.HasCaught());
}

TEST_F(V8CompatSafety, BackgroundCacheConsumptionChecksTheProvidedSource)
{
    using Compiler = v8::ScriptCompiler;
    using Cache = Compiler::CachedData;
    v8::ScriptOrigin origin(str("cached.js"));
    auto textSource = str("'a\\u1234' + '\xf0\x9f\x9a\x80'");
    Compiler::Source original(textSource, origin);
    auto unbound = Compiler::CompileUnboundScript(isolate(), &original).ToLocalChecked();
    std::unique_ptr<Cache> bytes(Compiler::CreateCodeCache(unbound));
    ASSERT_TRUE(bytes);
    ASSERT_EQ(bytes->CompatibilityCheck(isolate()), Cache::kSuccess);
    for (auto input : { textSource, str("2 + 3") }) {
        auto copy = [&] { return new Cache(bytes->data, bytes->length); };
        std::unique_ptr<Compiler::ConsumeCodeCacheTask> task(Compiler::StartConsumingCodeCache(isolate(), std::unique_ptr<Cache>(copy())));
        ASSERT_TRUE(task);
#if defined(ENABLE_THREADING)
        std::thread worker([&] { task->Run(); });
        task->SourceTextAvailable(isolate(), input, origin);
        worker.join();
#else
        task->Run();
        task->SourceTextAvailable(isolate(), input, origin);
#endif
        Compiler::Source replay(input, origin, copy(), task.release());
        auto script = Compiler::Compile(context, &replay, Compiler::kConsumeCodeCache).ToLocalChecked();
        EXPECT_EQ(replay.GetCachedData()->rejected, input != textSource);
        EXPECT_GE(replay.GetCompilationDetails().background_time_in_microseconds, 0);
        EXPECT_GE(replay.GetCompilationDetails().foreground_time_in_microseconds, 0);
        EXPECT_EQ(text(script->Run(context).ToLocalChecked()), input == textSource ? "a\xe1\x88\xb4\xf0\x9f\x9a\x80" : "5");
    }
    const uint8_t malformed[] = { 0xf0, 0x90 };
    Cache invalid(malformed, sizeof(malformed));
    EXPECT_NE(invalid.CompatibilityCheck(isolate()), Cache::kSuccess);
}

TEST_F(V8CompatSafety, UnboundScriptsKeepOriginWhenRebound)
{
    v8::Local<v8::UnboundScript> unbound;
    {
        v8::EscapableHandleScope handles(isolate());
        auto options = v8::PrimitiveArray::New(isolate(), 1);
        options->Set(isolate(), 0, str("host"));
        v8::ScriptOrigin origin(str("file.js"), 3, 4, true, -1, str("file.js.map"), true, false, false, options);
        v8::ScriptCompiler::Source source(str("function f(){ return n }\r\nf\n//# sourceURL=inline.js"), origin);
        unbound = handles.Escape(v8::ScriptCompiler::CompileUnboundScript(isolate(), &source).ToLocalChecked());
    }
    isolate()->LowMemoryNotification();
    EXPECT_GT(unbound->GetId(), 0);
    EXPECT_EQ(text(unbound->GetScriptName()), "file.js");
    EXPECT_EQ(text(unbound->GetSourceURL()), "inline.js");
    EXPECT_EQ(text(unbound->GetSourceMappingURL()), "file.js.map");
    EXPECT_EQ(unbound->GetLineNumber(0), 3);
    EXPECT_EQ(unbound->GetColumnNumber(0), 4);
    for (int n : { 7, 13 }) {
        v8::HandleScope handles(isolate());
        auto other = v8::Context::New(isolate());
        v8::Context::Scope scope(other);
        other->Global()->Set(other, str("n"), v8::Integer::New(isolate(), n)).Check();
        auto script = unbound->BindToCurrentContext();
        EXPECT_EQ(text(script->GetResourceName()), "file.js");
        for (int i = 0; i < 2; ++i) {
            auto fn = script->Run(other).ToLocalChecked().As<v8::Function>();
            EXPECT_EQ(fn->ScriptId(), unbound->GetId());
            EXPECT_EQ(fn->GetScriptLineNumber(), 3);
            EXPECT_EQ(fn->GetScriptColumnNumber(), 14);
            auto origin = fn->GetScriptOrigin();
            EXPECT_EQ(text(origin.ResourceName()), "inline.js");
            EXPECT_TRUE(origin.Options().IsSharedCrossOrigin());
            EXPECT_TRUE(origin.Options().IsOpaque());
            EXPECT_EQ(text(origin.HostDefinedOptions()->Get(isolate(), 0)), "host");
            EXPECT_EQ(fn->Call(other, v8::Undefined(isolate()), 0, nullptr).ToLocalChecked()->Int32Value(other).FromJust(), n);
        }
    }
}

TEST_F(V8CompatSafety, BoundScriptsReuseTemplateSitesAndRecreateDeclarations)
{
    v8::Global<v8::Script> saved;
    {
        v8::HandleScope handles(isolate());
        auto source = str("function tag(strings) { return strings }"
                          "var old = globalThis.previous, site = tag`value`;"
                          "globalThis.previous = {site, tag};"
                          "[!!old && old.site === site, !!old && old.tag === tag]");
        auto script = v8::Script::Compile(context, source).ToLocalChecked();
        EXPECT_EQ("false,false", text(script->Run(context).ToLocalChecked()));
        saved.Reset(isolate(), script);
    }
    isolate()->LowMemoryNotification();
    auto other = v8::Context::New(isolate());
    auto script = saved.Get(isolate());
    saved.Reset();
    EXPECT_EQ("true,false", text(script->Run(other).ToLocalChecked()));
    EXPECT_TRUE(other->Global()->Get(other, str("previous")).ToLocalChecked()->IsUndefined());
    EXPECT_EQ("true,false", text(script->Run(context).ToLocalChecked()));

    auto lexical = v8::Script::Compile(context, str("let onlyOnce = 7; onlyOnce")).ToLocalChecked();
    EXPECT_EQ("7", text(lexical->Run(context).ToLocalChecked()));
    v8::TryCatch caught(isolate());
    EXPECT_TRUE(lexical->Run(context).IsEmpty());
    ASSERT_TRUE(caught.HasCaught());
    EXPECT_EQ(0u, text(caught.Exception()).find("SyntaxError"));
}

TEST_F(V8CompatSafety, FunctionScriptRebindsOnlyTheFunctionInTheTargetContext)
{
    auto source = str("globalThis.originalOnly = true; (function read() { return this.answer; })");
    v8::ScriptOrigin origin(str("read.js"));
    auto script = v8::Script::Compile(context, source, &origin).ToLocalChecked();
    auto function = script->Run(context).ToLocalChecked().As<v8::Function>();
    auto unbound = function->GetUnboundScript().ToLocalChecked();
    EXPECT_EQ(unbound->GetId(), function->ScriptId());
    EXPECT_EQ(text(unbound->GetScriptName()), "read.js");
    EXPECT_TRUE(eval("(function(){}).bind(null)").As<v8::Function>()->GetUnboundScript().IsEmpty());
    EXPECT_TRUE(eval("new Proxy(function(){}, {})").As<v8::Function>()->GetUnboundScript().IsEmpty());
    auto other = v8::Context::New(isolate());
    v8::Context::Scope enter(other);
    other->Global()->Set(other, str("answer"), v8::Integer::New(isolate(), 42)).Check();
    auto rebound = unbound->BindToCurrentContext();
    ASSERT_FALSE(rebound.IsEmpty());
    EXPECT_EQ(rebound->Run(other).ToLocalChecked()->Int32Value(other).FromJust(), 42);
    EXPECT_EQ(rebound->GetUnboundScript()->GetId(), unbound->GetId());
    EXPECT_FALSE(other->Global()->Has(other, str("originalOnly")).FromJust());
}

TEST_F(V8CompatSafety, CompiledFunctionNamesAreLiteralAndOnlyApplyToOuterParameters)
{
    v8::Local<v8::String> names[] = { str("default"), str("\\u0061"), str("b") };
    v8::ScriptCompiler::Source source(str("'use strict'; return () => [typeof a, b, arguments[0]]"));
    auto fn = v8::ScriptCompiler::CompileFunction(context, &source, 3, names).ToLocalChecked();
    EXPECT_EQ(text(fn->FunctionProtoToString(context).ToLocalChecked()), "function (default, \\u0061, b) {\n'use strict'; return () => [typeof a, b, arguments[0]]\n}");
    v8::Local<v8::Value> args[] = { str("first"), str("second"), str("third") };
    auto closure = fn->Call(context, v8::Undefined(isolate()), 3, args).ToLocalChecked().As<v8::Function>();
    EXPECT_EQ(text(closure->Call(context, v8::Undefined(isolate()), 0, nullptr).ToLocalChecked()), "undefined,third,first");

    v8::TryCatch caught(isolate());
    v8::ScriptCompiler::Source invalid(str("return function(default) {}"));
    EXPECT_TRUE(v8::ScriptCompiler::CompileFunction(context, &invalid, 3, names).IsEmpty());
    EXPECT_TRUE(caught.HasCaught());
}

TEST_F(V8CompatSafety, CompiledFunctionsResolveExtensionsInScopeOrder)
{
    v8::Local<v8::Function> closure;
    {
        v8::EscapableHandleScope handles(isolate());
        auto outer = eval("({ x: 5, n: 1 })").As<v8::Object>();
        auto inner = eval("({ n: 2 })").As<v8::Object>();
        v8::Local<v8::Object> extensions[] = { outer, inner };
        v8::Local<v8::String> parameters[] = { str("x") };
        auto options = v8::PrimitiveArray::New(isolate(), 1);
        options->Set(isolate(), 0, str("host"));
        v8::ScriptOrigin origin(str("embed.js"), 2, 3, true, -1, {}, false, false, false, options);
        v8::ScriptCompiler::Source source(str("return () => n + x"), origin);
        const auto* resourceOptions = &source.GetResourceOptions();
        EXPECT_TRUE(resourceOptions->IsSharedCrossOrigin());
        v8::Local<v8::ScriptOrModule> script;
        auto fn = v8::ScriptCompiler::CompileFunctionInContext(context, &source, 1, parameters, 2, extensions,
                                                               v8::ScriptCompiler::kNoCompileOptions,
                                                               v8::ScriptCompiler::kNoCacheNoReason, &script)
                      .ToLocalChecked();
        EXPECT_EQ(text(script->GetResourceName()), "embed.js");
        EXPECT_EQ(resourceOptions, &source.GetResourceOptions());
#if defined(ESCARGOT_V8_COMPAT_COBALT)
        auto host = script->GetHostDefinedOptions();
#else
        auto host = script->HostDefinedOptions().As<v8::PrimitiveArray>();
#endif
        ASSERT_FALSE(host.IsEmpty());
        EXPECT_EQ(text(host->Get(isolate(), 0)), "host");
        EXPECT_EQ(text(fn->GetName()), "");
        EXPECT_EQ(fn->GetScriptLineNumber(), 2);
        EXPECT_EQ(fn->GetScriptColumnNumber(), 3);
        v8::Local<v8::Value> args[] = { v8::Integer::New(isolate(), 40) };
        closure = handles.Escape(fn->Call(context, v8::Undefined(isolate()), 1, args).ToLocalChecked().As<v8::Function>());
        inner->Set(context, str("n"), v8::Integer::New(isolate(), 3)).Check();
    }
    isolate()->LowMemoryNotification();
    EXPECT_EQ(text(closure->Call(context, v8::Undefined(isolate()), 0, nullptr).ToLocalChecked()), "43");
    EXPECT_EQ(closure->GetScriptColumnNumber(), 10);

    v8::TryCatch caught(isolate());
    v8::ScriptCompiler::Source empty(str(""));
    auto bad = str("a,b");
    EXPECT_TRUE(v8::ScriptCompiler::CompileFunction(context, &empty, 1, &bad).IsEmpty());
    EXPECT_FALSE(caught.HasCaught());
    auto fn = v8::ScriptCompiler::CompileFunction(context, &empty).ToLocalChecked();
    EXPECT_TRUE(fn->Call(context, v8::Undefined(isolate()), 0, nullptr).ToLocalChecked()->IsUndefined());
    v8::ScriptCompiler::Source invalid(str("return ("));
    EXPECT_TRUE(v8::ScriptCompiler::CompileFunction(context, &invalid).IsEmpty());
    EXPECT_TRUE(caught.HasCaught());
}

TEST_F(V8CompatSafety, FastApiRegistrationUsesTheInterpretedCallbackAndSignature)
{
    auto descriptor = v8::CFunctionBuilder().Fn(+[](v8::Local<v8::Object>, int32_t, v8::FastApiCallbackOptions&) -> int32_t {
                                                ADD_FAILURE();
                                                return -1;
                                            })
                          .Arg<1, v8::CTypeInfo::Flags::kClampBit>()
                          .Build();
    EXPECT_EQ(descriptor.ArgumentCount(), 2u);
    EXPECT_TRUE(descriptor.GetTypeInfo()->HasOptions());
    EXPECT_EQ(descriptor.ArgumentInfo(1).GetFlags(), v8::CTypeInfo::Flags::kClampBit);

    using Type = v8::CTypeInfo;
    struct Wrapper {
    };
    auto fast = +[](v8::ApiObject, Wrapper*, Wrapper**, int32_t, v8::FastApiCallbackOptions& options) {
        options.fallback = true;
        ADD_FAILURE();
    };
    auto legacy = v8::CFunction::MakeWithFallbackSupport(fast);
    EXPECT_EQ(legacy.ArgumentCount(), 4u);
    EXPECT_TRUE(legacy.GetTypeInfo()->HasOptions());
    EXPECT_EQ(legacy.ArgumentInfo(0).GetType(), Type::Type::kV8Value);
    EXPECT_FALSE(legacy.ArgumentInfo(1).IsArray());
    EXPECT_EQ(legacy.ArgumentInfo(1).GetWrapperInfo(), nullptr);
    EXPECT_TRUE(legacy.ArgumentInfo(2).IsArray());
    EXPECT_EQ(legacy.ArgumentInfo(3).GetId(), Type::FromCType(Type::Type::kInt32).GetId());
    EXPECT_EQ(&legacy.ArgumentInfo(4), &Type::Invalid());
    EXPECT_EQ(v8::CFunction::Make(fast, legacy.GetTypeInfo()).GetAddress(), legacy.GetAddress());

    auto receiver = v8::FunctionTemplate::New(isolate());
    auto signature = v8::Signature::New(isolate(), receiver);
    auto method = v8::FunctionTemplate::NewWithCFunctionOverloads(isolate(), [](const v8::FunctionCallbackInfo<v8::Value>& info) {
                      info.GetReturnValue().Set(info.Data());
                  },
                                                                  str("fallback"), signature, 1, v8::ConstructorBehavior::kThrow, v8::SideEffectType::kHasSideEffect, { &descriptor, 1 })
                      ->GetFunction(context)
                      .ToLocalChecked();
    auto object = receiver->GetFunction(context).ToLocalChecked()->NewInstance(context).ToLocalChecked();
    EXPECT_EQ(text(method->Call(context, object, 0, nullptr).ToLocalChecked()), "fallback");
    EXPECT_FALSE(method->IsConstructor());
    v8::TryCatch caught(isolate());
    EXPECT_TRUE(method->Call(context, context->Global(), 0, nullptr).IsEmpty());
    EXPECT_TRUE(caught.HasCaught());
}

TEST_F(V8CompatSafety, NumericArrayCopiesNeverCoerceObjectsOrWritePartialResults)
{
    int32_t result[] = { 7, 8, 9 };
    auto copy = [&](const char* script) {
        return v8::TryToCopyAndConvertArrayToCppBuffer<v8::kTypeInfoInt32.GetId()>(eval(script).As<v8::Array>(), result, 3);
    };
    EXPECT_FALSE(copy("[1, 2, 3, 4]"));
    EXPECT_FALSE(copy("[1, , 3]"));
    EXPECT_FALSE(copy("[1, 2, { valueOf() { throw Error() } }]"));
    EXPECT_FALSE(copy("Object.defineProperty([1, 2], 1, { get() { throw Error() } })"));
    EXPECT_EQ(result[0], 7);
    EXPECT_EQ(result[1], 8);
    EXPECT_TRUE(copy("[4294967295, 2.9, NaN]"));
    EXPECT_EQ(result[0], -1);
    EXPECT_EQ(result[1], 2);
    EXPECT_EQ(result[2], 0);
}

TEST_F(V8CompatSafety, WideCallbackResultsUseNumberSemantics)
{
    auto callback = [](const v8::FunctionCallbackInfo<v8::Value>& info) {
        if (!info.Length())
            info.GetReturnValue().Set(static_cast<int64_t>(-9007199254740993LL));
        else
            info.GetReturnValue().Set(static_cast<uint64_t>(UINT64_MAX));
    };
    expose("wide", v8::Function::New(context, callback).ToLocalChecked());
    EXPECT_TRUE(eval("wide() === -9007199254740992 && wide(true) === 18446744073709551616")->IsTrue());
}

TEST_F(V8CompatSafety, NativeFunctionsRespectConstructorBehaviorAndTemplateHandlers)
{
    auto callback = [](const v8::FunctionCallbackInfo<v8::Value>& info) {
        if (!info.IsConstructCall())
            info.GetReturnValue().Set(info.Data());
    };
    auto fn = v8::Function::New(context, callback, str("native"), 0, v8::ConstructorBehavior::kThrow).ToLocalChecked();
    EXPECT_FALSE(fn->IsConstructor());
    EXPECT_EQ(text(fn->Call(context, v8::Undefined(isolate()), 0, nullptr).ToLocalChecked()), "native");
    {
        v8::TryCatch caught(isolate());
        EXPECT_TRUE(fn->NewInstance(context).IsEmpty());
        EXPECT_TRUE(caught.HasCaught());
    }
    auto tmpl = v8::FunctionTemplate::New(isolate());
    tmpl->SetCallHandler(callback, str("handler"));
    tmpl->SetClassName(str("Widget"));
    auto constructor = tmpl->GetFunction(context).ToLocalChecked();
    EXPECT_EQ(text(constructor->Call(context, v8::Undefined(isolate()), 0, nullptr).ToLocalChecked()), "handler");
    EXPECT_EQ(text(constructor->NewInstance(context).ToLocalChecked()->GetConstructorName()), "Widget");
    auto bound = eval("function target() {} target.bind(null)").As<v8::Function>();
    EXPECT_EQ(text(bound->GetName()), "bound target");
    EXPECT_TRUE(bound->GetBoundFunction()->StrictEquals(eval("target")));
}

TEST_F(V8CompatSafety, CapturedStacksRespectTheCallerAndCacheCallbackValues)
{
    isolate()->SetPrepareStackTraceCallback([](v8::Local<v8::Context> context, v8::Local<v8::Value> error, v8::Local<v8::Array> sites) -> v8::MaybeLocal<v8::Value> {
        EXPECT_TRUE(error->IsObject());
        EXPECT_EQ(context->GetIsolate(), v8::Isolate::GetCurrent());
        return sites;
    });
    auto capture = v8::Function::New(context, [](const v8::FunctionCallbackInfo<v8::Value>& info) {
                       auto* isolate = info.GetIsolate();
                       auto context = isolate->GetCurrentContext();
                       auto target = v8::Object::New(isolate);
                       EXPECT_TRUE(v8::Exception::CaptureStackTrace(context, target).FromJust());
                       v8::Local<v8::Value> pair[] = { target, v8::Exception::TypeError(v8::String::NewFromUtf8Literal(isolate, "native")) };
                       info.GetReturnValue().Set(v8::Array::New(isolate, pair, 2));
                   }).ToLocalChecked();
    expose("capture", capture);
    eval("Error.prepareStackTrace = () => 99; Error.stackTraceLimit = 1;"
         "var obj = {callHost(){return capture()}}; var pair = obj.callHost();"
         "Error.stackTraceLimit = 0; var retained = pair[0].stack;");
    collectV8WeakObjects(isolate());
    EXPECT_TRUE(eval("retained === pair[0].stack && retained.length === 1 && pair[1].stack.length === 1")->IsTrue());
    EXPECT_TRUE(eval("retained[0].getThis() === obj && retained[0].getFunction() === obj.callHost")->IsTrue());
    EXPECT_EQ(text(eval("retained[0].getMethodName()")), "callHost");
    EXPECT_EQ(text(eval("pair[1].stack[0].getFunctionName()")), "callHost");
    EXPECT_TRUE(eval("new Error().stack.length === 0")->IsTrue());
    isolate()->SetPrepareStackTraceCallback(nullptr);
    EXPECT_EQ(text(eval("new Error().stack")), "99");
}

TEST_F(V8CompatSafety, HostStatisticsKeepSlotsUntilTheCallbacksChange)
{
    struct Counts {
        int misses = 0;
        int lookups = 0;
        int factories = 0;
        int samples = 0;
        static Counts& current()
        {
            return *static_cast<Counts*>(v8::Isolate::GetCurrent()->GetData(0));
        }
    } first, second;
    auto lookup = [](const char* name) -> int* {
        if (std::strcmp(name, "c:V8.CompilationCacheMisses"))
            return nullptr;
        ++Counts::current().lookups;
        return &Counts::current().misses;
    };
    auto create = [](const char* name, int min, int max, size_t buckets) -> void* {
        if (std::strcmp(name, "V8.CompileScriptMicroSeconds"))
            return nullptr;
        EXPECT_EQ(min, 0);
        EXPECT_EQ(max, 1000000);
        EXPECT_EQ(buckets, 50u);
        ++Counts::current().factories;
        return &Counts::current().samples;
    };
    isolate()->SetAddHistogramSampleFunction([](void* slot, int sample) {
        EXPECT_GE(sample, 0);
        ++*static_cast<int*>(slot);
    });
    for (auto* counts : { &first, &second }) {
        isolate()->SetData(0, counts);
        isolate()->SetCounterFunction(lookup);
        isolate()->SetCreateHistogramFunction(create);
        eval("30 + 1");
        eval("30 + 2");
        EXPECT_EQ(counts->lookups, 1);
        EXPECT_EQ(counts->factories, 1);
    }
    isolate()->SetCounterFunction(nullptr);
    isolate()->SetCreateHistogramFunction(nullptr);
    isolate()->SetAddHistogramSampleFunction(nullptr);
    isolate()->SetData(0, nullptr);
    eval("30 + 3");
    EXPECT_EQ(first.misses, 2);
    EXPECT_EQ(second.misses, 2);
    EXPECT_EQ(first.samples, 2);
    EXPECT_EQ(second.samples, 2);
}

TEST_F(V8CompatSafety, UseCountersFollowTheParseAndBuiltinEntryPoints)
{
    using I = v8::Isolate;
    using Events = std::vector<I::UseCounterFeature>;
    Events events;
    isolate()->SetData(0, &events);
    isolate()->SetUseCounterCallback([](I* isolate, I::UseCounterFeature feature) {
        static_cast<Events*>(isolate->GetData(0))->push_back(feature);
    });
    auto script = v8::Script::Compile(context, str("function counted(){'use strict';return [2,1].toSorted()} counted(); counted()")).ToLocalChecked();
    EXPECT_EQ(events, Events({ I::kSloppyMode }));
    EXPECT_TRUE(script->Run(context).ToLocalChecked()->IsArray());
    EXPECT_EQ(events, Events({ I::kSloppyMode, I::kStrictMode, I::kArrayByCopy, I::kArrayByCopy }));

    events.clear();
    eval("(() => { const f = String.prototype.replaceAll; f.call('xx','x','z') })()");
    EXPECT_EQ(events, Events({ I::kStringReplaceAll }));
    isolate()->SetUseCounterCallback(nullptr);
    isolate()->SetData(0, nullptr);
    eval("counted()");
    EXPECT_EQ(events.size(), 1u);
}

TEST_F(V8CompatSafety, ErrorBrandCallbackOnlyAppliesToApiWrappers)
{
    int count = 0;
    isolate()->SetData(0, &count);
    isolate()->SetIsJSApiWrapperNativeErrorCallback([](v8::Isolate* isolate, v8::Local<v8::Object> object) {
        ++*static_cast<int*>(isolate->GetData(0));
        return object->InternalFieldCount() == 1;
    });
    auto shape = v8::ObjectTemplate::New(isolate());
    shape->SetInternalFieldCount(1);
    auto wrapper = shape->NewInstance(context).ToLocalChecked();
    expose("wrapper", wrapper);
    EXPECT_FALSE(wrapper->IsNativeError());
    EXPECT_TRUE(eval("Error.isError(wrapper) && Error.isError(new Error) && !Error.isError({})")->IsTrue());
    EXPECT_EQ(count, 1);
    isolate()->SetIsJSApiWrapperNativeErrorCallback(nullptr);
    isolate()->SetData(0, nullptr);
    EXPECT_FALSE(eval("Error.isError(wrapper)")->IsTrue());
}

#if defined(ENABLE_SHADOWREALM)
TEST_F(V8CompatSafety, ShadowRealmUsesTheHostContextAndPropagatesFailure)
{
    isolate()->SetHostCreateShadowRealmContextCallback([](v8::Local<v8::Context> caller) -> v8::MaybeLocal<v8::Context> {
        auto* isolate = caller->GetIsolate();
        EXPECT_EQ(caller, isolate->GetCurrentContext());
        auto child = v8::Context::New(isolate);
        v8::Context::Scope scope(child);
        child->Global()->Set(child, v8::String::NewFromUtf8Literal(isolate, "marker"), v8::Integer::New(isolate, 42)).Check();
        return child;
    });
    EXPECT_EQ(text(eval("new ShadowRealm().evaluate('marker')")), "42");
    EXPECT_TRUE(eval("typeof marker === 'undefined'")->IsTrue());
    isolate()->SetHostCreateShadowRealmContextCallback([](v8::Local<v8::Context> caller) -> v8::MaybeLocal<v8::Context> {
        auto* isolate = caller->GetIsolate();
        isolate->ThrowException(v8::Exception::TypeError(v8::String::NewFromUtf8Literal(isolate, "rejected")));
        return {};
    });
    v8::TryCatch caught(isolate());
    EXPECT_TRUE(run("new ShadowRealm()", context).IsEmpty());
    ASSERT_TRUE(caught.HasCaught());
    EXPECT_EQ(text(caught.Exception()), "TypeError: rejected");
}
#endif

TEST_F(V8CompatSafety, JavaScriptStackFormattingPreservesPrivacyAndReentrancy)
{
    eval("var calls = 0, target = {};"
         "Error.prepareStackTrace = (e, sites) => { ++calls; return sites };"
         "function skip() { Error.captureStackTrace(target, skip) }"
         "function caller() { 'use strict'; skip() } caller()");
    EXPECT_TRUE(eval("calls === 0 && target.stack === target.stack && calls === 1")->IsTrue());
    EXPECT_EQ(text(eval("target.stack[0].getFunctionName()")), "caller");
    EXPECT_TRUE(eval("target.stack.every(s => s.getFunction() === undefined && s.getThis() === undefined)")->IsTrue());
    EXPECT_TRUE(eval("Error.prepareStackTrace = () => new Error('nested').stack;"
                     "new Error().stack.startsWith('Error: nested\\n    at Error.prepareStackTrace')")
                    ->IsTrue());
    EXPECT_TRUE(eval("Error.prepareStackTrace = () => {throw 4}; var e = new Error();"
                     "try {e.stack} catch {} Error.prepareStackTrace = () => 12; e.stack === 12")
                    ->IsTrue());
    EXPECT_TRUE(eval("Error.stackTraceLimit = null; new Error().stack === undefined")->IsTrue());
    v8::TryCatch caught(isolate());
    EXPECT_TRUE(v8::Exception::CaptureStackTrace(context, eval("Object.freeze({})").As<v8::Object>()).IsNothing());
    EXPECT_TRUE(caught.HasCaught());
}

TEST_F(V8CompatSafety, InferredNamesDoNotChangeTheJavaScriptName)
{
    auto fn = eval("var api = {}; api.method = () => 8; api.method").As<v8::Function>();
    EXPECT_EQ(text(fn->GetInferredName()), "api.method");
    EXPECT_EQ(text(fn->GetDebugName()), "api.method");
    EXPECT_EQ(text(fn->GetName()), "");
    EXPECT_EQ(text(eval("api.method.name")), "");
    auto nested = eval("var ns = { x: { y: function() {} } }; ns.x.y").As<v8::Function>();
    EXPECT_EQ(text(nested->GetInferredName()), "ns.x.y");
    eval("Object.defineProperty(ns.x.y, 'name', {value: 'renamed'})");
    EXPECT_EQ(text(nested->GetName()), "y");
    EXPECT_EQ(text(nested->GetDebugName()), "renamed");
    nested->SetName(str("explicit"));
    EXPECT_EQ(text(nested->GetName()), "explicit");
}

TEST_F(V8CompatSafety, FunctionNamesAndReportedStack)
{
    v8::Local<v8::Function> function;
    {
        v8::EscapableHandleScope handles(isolate());
        function = handles.Escape(v8::Function::New(context, [](const v8::FunctionCallbackInfo<v8::Value>&) {}).ToLocalChecked());
    }
    EXPECT_EQ(function->GetIsolate(), isolate());
    function->SetName(str("nativeAdd"));
    expose("native", function);
    EXPECT_EQ(text(eval("native.name")), "nativeAdd");
    EXPECT_FALSE(eval("Object.keys(native).includes('name')")->BooleanValue(isolate()));
    v8::TryCatch caught(isolate());
    EXPECT_TRUE(caught.StackTrace(context).IsEmpty());
    EXPECT_TRUE(run("throw {}", context).IsEmpty());
    EXPECT_TRUE(caught.StackTrace(context).IsEmpty());
    caught.Reset();
    EXPECT_TRUE(run("throw { stack: undefined }", context).IsEmpty());
    EXPECT_TRUE(caught.StackTrace(context).ToLocalChecked()->IsUndefined());
    caught.Reset();
    EXPECT_TRUE(run("throw { stack: 'trace' }", context).IsEmpty());
    EXPECT_EQ(text(caught.StackTrace(context).ToLocalChecked()), "trace");
    auto message = caught.Message();
    EXPECT_EQ(message->GetEndColumn(), message->GetStartColumn() + 1);
    caught.Reset();
    EXPECT_TRUE(run("throw { get stack() { throw 'nested'; } }", context).IsEmpty());
    EXPECT_TRUE(caught.StackTrace(context).IsEmpty());
    EXPECT_TRUE(caught.Exception()->IsObject());
    caught.Reset();
}

TEST(V8CompatLifecycle, MetricsReportCompletedCollectionsAndRespectContextLifetime)
{
    using Recorder = v8::metrics::Recorder;
    using Stats = v8::metrics::LongTaskStats;
    struct Sink final : Recorder {
        explicit Sink(v8::Isolate* isolate)
            : isolate(isolate)
        {
        }
        void AddMainThreadEvent(const v8::metrics::GarbageCollectionFullCycle& event, ContextId id) override
        {
            if (event.reason != 14)
                return;
            EXPECT_EQ(expected, id);
            EXPECT_FALSE(GetContext(isolate, id).IsEmpty());
            EXPECT_EQ(event.priority, v8::Isolate::Priority::kUserVisible);
            EXPECT_GE(event.total.total_wall_clock_duration_in_us, event.total.mark_wall_clock_duration_in_us);
            EXPECT_GE(event.total.mark_wall_clock_duration_in_us, 0);
            EXPECT_GE(event.total.sweep_wall_clock_duration_in_us, 0);
            EXPECT_EQ(event.objects.bytes_freed, std::max<int64_t>(0, event.objects.bytes_before - event.objects.bytes_after));
            EXPECT_GT(event.memory.bytes_before, 0);
            EXPECT_GT(event.memory.bytes_after, 0);
            EXPECT_EQ(event.total_cpp.total_wall_clock_duration_in_us, -1);
            // The collector lock must be released before invoking the host.
            v8::HandleScope handles(isolate);
            EXPECT_FALSE(v8::Object::New(isolate).IsEmpty());
            ++calls;
        }
        void NotifyIsolateDisposal() override { ++disposed; }
        v8::Isolate* isolate;
        ContextId expected;
        int calls = 0;
        int disposed = 0;
    };
    v8::Isolate::CreateParams params;
    auto* isolate = v8::Isolate::New(params);
    auto sink = std::make_shared<Sink>(isolate);
    isolate->SetMetricsRecorder(sink);
    {
        v8::Isolate::Scope scope(isolate);
        v8::HandleScope handles(isolate);
        auto context = v8::Context::New(isolate);
        v8::Context::Scope entered(context);
        auto id = Recorder::GetContextId(context);
        EXPECT_FALSE(id.IsEmpty());
        EXPECT_EQ(id, Recorder::GetContextId(context));
        EXPECT_NE(id, Recorder::GetContextId(v8::Context::New(isolate)));
        EXPECT_EQ(Recorder::GetContext(isolate, id).ToLocalChecked(), context);
        EXPECT_TRUE(Recorder::GetContext(isolate, Recorder::ContextId::Empty()).IsEmpty());
        sink->expected = id;
        isolate->SetPriority(v8::Isolate::Priority::kUserVisible);
        Stats::Reset(isolate);
        EXPECT_EQ(Stats::Get(isolate).gc_full_atomic_wall_clock_duration_us, 0);
        isolate->LowMemoryNotification();
        EXPECT_GT(sink->calls, 0);
        EXPECT_GT(Stats::Get(isolate).gc_full_atomic_wall_clock_duration_us, 0);
        Stats::Reset(isolate);
        EXPECT_EQ(Stats::Get(isolate).gc_full_atomic_wall_clock_duration_us, 0);
    }
    EXPECT_EQ(sink->disposed, 0);
    isolate->Dispose();
    EXPECT_EQ(sink->disposed, 1);
    EXPECT_EQ(sink.use_count(), 1);
}

TEST(V8CompatLifecycle, SplitInitializationPreservesDataAndReleasesResourcesBeforeFree)
{
    v8::Optional<v8::Isolate*> previous;
    if (auto* current = v8::Isolate::GetCurrent())
        previous = current;
    auto group = v8::IsolateGroup::GetDefault();
    EXPECT_FALSE(v8::IsolateGroup::CanCreateNewGroups());
    auto copy = group;
    auto moved = std::move(copy);
    EXPECT_NE(copy, moved);
    auto* isolate = v8::Isolate::Allocate(moved);
    EXPECT_EQ(isolate->GetGroup(), group);
    int value = 42;
    isolate->SetData(0, &value);
    EXPECT_EQ(isolate->GetData(0), &value);
    EXPECT_EQ(isolate->GetData(1), nullptr);
    v8::Isolate::CreateParams params;
    params.array_buffer_allocator_shared.reset(v8::ArrayBuffer::Allocator::NewDefaultAllocator());
    std::weak_ptr<v8::ArrayBuffer::Allocator> allocator = params.array_buffer_allocator_shared;
    v8::Isolate::Initialize(isolate, params);
    params.array_buffer_allocator_shared.reset();
    EXPECT_EQ(isolate->GetData(0), &value);
    EXPECT_EQ(v8::Isolate::GetCurrent(), previous.value_or(nullptr));
    EXPECT_FALSE(allocator.expired());
    {
        v8::Isolate::Scope scope(isolate);
        v8::HandleScope handles(isolate);
        v8::Context::Scope context(v8::Context::New(isolate));
        EXPECT_EQ(isolate->GetArrayBufferAllocator(), allocator.lock().get());
        EXPECT_TRUE(isolate->IsInUse());
    }
    EXPECT_FALSE(isolate->IsInUse());
    isolate->DiscardThreadSpecificMetadata();
    {
        v8::Isolate::Scope scope(isolate);
        EXPECT_EQ(isolate->GetGroup(), moved);
        EXPECT_EQ(isolate->GetData(0), &value);
    }
    isolate->Deinitialize();
    EXPECT_TRUE(allocator.expired());
    v8::Isolate::Free(isolate);
    EXPECT_EQ(v8::Isolate::GetCurrent(), previous.value_or(nullptr));
}

TEST(V8CompatLifecycle, EntropyAndFixedSeedsBelongToTheirIsolate)
{
    v8::V8::SetEntropySource([](unsigned char* buffer, size_t length) {
        std::memset(buffer, 0x31, length);
        return true;
    });
    auto* first = v8::Isolate::New();
    v8::V8::SetEntropySource(nullptr);
    v8::V8::SetFlagsFromString("--random-seed=123 --hash-seed=456");
    auto* second = v8::Isolate::New();
    v8::V8::SetFlagsFromString("--random-seed=0 --hash-seed=0");
    EXPECT_EQ(first->GetHashSeed(), UINT64_C(0x3131313131313131));
    EXPECT_EQ(second->GetHashSeed(), 456u);
    {
        v8::Isolate::Scope entered(second);
        v8::HandleScope handles(second);
        auto a = v8::Context::New(second);
        auto b = v8::Context::New(second);
        auto random = [second](v8::Local<v8::Context> context) {
            v8::Context::Scope scope(context);
            auto code = v8::String::NewFromUtf8Literal(second, "Math.random()");
            auto script = v8::Script::Compile(context, code).ToLocalChecked();
            return script->Run(context).ToLocalChecked()->NumberValue(context).FromJust();
        };
        double firstSample = random(a);
        EXPECT_GE(firstSample, 0);
        EXPECT_LT(firstSample, 1);
        EXPECT_EQ(firstSample, random(b));
        double next = random(a);
        EXPECT_NE(firstSample, next);
        EXPECT_EQ(next, random(b));
    }
    second->Dispose();
    first->Dispose();
}

TEST(V8CompatLifecycle, CommandLineFlagsPreserveApplicationOptions)
{
    char executable[] = "host";
    char application[] = "--file";
    char sizeFlag[] = "--optimize_for_size";
    char resetFlag[] = "--no-optimize-for-size";
    char file[] = "example.js";
    char* argv[] = { executable, sizeFlag, application, resetFlag, file, nullptr };
    int argc = 5;
    v8::V8::SetFlagsFromCommandLine(&argc, argv, false);
    ASSERT_EQ(argc, 5);
    EXPECT_EQ(argv[1], sizeFlag);
    v8::V8::SetFlagsFromCommandLine(&argc, argv, true);
    ASSERT_EQ(argc, 3);
    EXPECT_EQ(argv[0], executable);
    EXPECT_EQ(argv[1], application);
    EXPECT_EQ(argv[2], file);
    EXPECT_EQ(argv[3], nullptr);
}

#if defined(ENABLE_THREADING)
TEST(V8CompatLifecycle, CrossOriginIsolationEnablesSharedArrayBuffer)
{
    v8::V8::SetFlagsFromString("--no-harmony-sharedarraybuffer");
    auto* isolate = v8::Isolate::New();
    {
        v8::Isolate::Scope entered(isolate);
        v8::HandleScope handles(isolate);
        auto first = v8::Context::New(isolate);
        v8::Context::Scope scope(first);
        auto key = v8::String::NewFromUtf8Literal(isolate, "SharedArrayBuffer");
        EXPECT_FALSE(first->Global()->Has(first, key).FromJust());
        EXPECT_EQ(v8::SharedArrayBuffer::New(isolate, 4)->ByteLength(), 4u);
        v8::V8::SetIsCrossOriginIsolated();
        auto second = v8::Context::New(isolate);
        EXPECT_TRUE(second->Global()->Has(second, key).FromJust());
        isolate->InstallConditionalFeatures(first);
        EXPECT_TRUE(first->Global()->Has(first, key).FromJust());
    }
    isolate->Dispose();
}

TEST(V8CompatLifecycle, SharedArrayBufferCanBeEnabledPerContext)
{
    v8::V8::SetFlagsFromString("--enable-sharedarraybuffer-per-context");
    auto* isolate = v8::Isolate::New(v8::Isolate::CreateParams());
    v8::V8::SetFlagsFromString("--no-enable-sharedarraybuffer-per-context");
    {
        v8::Isolate::Scope scope(isolate);
        v8::HandleScope handles(isolate);
        auto key = v8::String::NewFromUtf8Literal(isolate, "SharedArrayBuffer");
        isolate->SetSharedArrayBufferConstructorEnabledCallback([](v8::Local<v8::Context> context) {
            return context->GetNumberOfEmbedderDataFields() && context->GetEmbedderData(0)->IsTrue();
        });
        auto first = v8::Context::New(isolate);
        auto second = v8::Context::New(isolate);
        v8::Context::Scope enter(first);
        EXPECT_FALSE(first->Global()->Has(first, key).FromJust());
        auto buffer = v8::SharedArrayBuffer::New(isolate, 4);
        EXPECT_EQ(buffer->ByteLength(), 4u);
        first->SetEmbedderData(0, v8::True(isolate));
        isolate->InstallConditionalFeatures(first);
        isolate->InstallConditionalFeatures(second);
        EXPECT_TRUE(first->Global()->Get(first, key).ToLocalChecked()->IsFunction());
        EXPECT_FALSE(second->Global()->Has(second, key).FromJust());
        first->Global()->Delete(first, key).Check();
        isolate->InstallConditionalFeatures(first);
        EXPECT_TRUE(first->Global()->Has(first, key).FromJust());
    }
    isolate->Dispose();
}

TEST(V8CompatLifecycle, SizeFlagRespectsThreadOwnership)
{
    constexpr auto sizeFlag = static_cast<size_t>(VMInstanceRef::ConfigFlag::OptimizeForSize);
    auto workerDivisor = [=](bool expectSizeMode) {
        size_t divisor = 0;
        std::thread worker([&] {
            v8::Isolate::CreateParams params;
            auto* isolate = v8::Isolate::New(params);
            divisor = GC_get_free_space_divisor();
            EXPECT_EQ(!!(isolate->escargotVM()->config() & sizeFlag), expectSizeMode);
            isolate->Dispose();
        });
        worker.join();
        return divisor;
    };
    const auto baseline = workerDivisor(false);
    const auto host = GC_get_free_space_divisor();
    const char flags[] = "--jitless\t--optimize_for_size --nooptimize-for-size";
    v8::V8::SetFlagsFromString(flags, sizeof("--jitless\t--optimize_for_size") - 1);
    const auto optimized = workerDivisor(true);
    if (std::getenv("GC_FREE_SPACE_DIVISOR")) {
        EXPECT_EQ(optimized, baseline);
    } else {
        EXPECT_GT(optimized, baseline);
    }
    v8::Isolate::CreateParams params;
    auto* isolated = v8::Isolate::New(params);
    EXPECT_EQ(GC_get_free_space_divisor(), host);
    EXPECT_TRUE(isolated->escargotVM()->config() & sizeFlag);
    isolated->EnableMemorySavingsMode();
    isolated->DisableMemorySavingsMode();
    EXPECT_TRUE(isolated->escargotVM()->config() & sizeFlag);
    isolated->Dispose();
    const auto hostConfig = g_instance->config();
    auto* borrowed = v8::Isolate::NewFromEscargot(g_instance.get());
    borrowed->SetMemorySaverMode(true);
    borrowed->IsolateInBackgroundNotification();
    EXPECT_EQ(borrowed->escargotVM()->config(), hostConfig);
    EXPECT_EQ(GC_get_free_space_divisor(), host);
    borrowed->Dispose();
    v8::V8::SetFlagsFromString(flags, sizeof(flags) - 1);
    EXPECT_EQ(workerDivisor(false), baseline);
    EXPECT_TRUE(v8::V8::Dispose());
}

TEST_F(V8CompatSafety, MemoryHintsComposeWithoutChangingCollectorPolicy)
{
    auto* vm = isolate()->escargotVM();
    auto original = vm->config();
    auto divisor = GC_get_free_space_divisor();
    constexpr auto flag = static_cast<size_t>(VMInstanceRef::ConfigFlag::OptimizeForSize);
    EXPECT_FALSE(isolate()->IsDead());
    EXPECT_FALSE(isolate()->HasPendingBackgroundTasks());
    isolate()->SetMemorySaverMode(true);
    EXPECT_EQ(original | flag, vm->config());
    auto answer = eval("(()=>{ const base = 40; return () => base + 2 })()");
    isolate()->IsolateInBackgroundNotification();
    isolate()->SetMemorySaverMode(false);
    EXPECT_EQ(original | flag, vm->config());
    isolate()->Freeze(true);
    isolate()->IsolateInForegroundNotification();
    EXPECT_EQ(original | flag, vm->config());
    isolate()->LowMemoryNotification();
    isolate()->Freeze(false);
    EXPECT_EQ(original, vm->config());
    EXPECT_EQ(42, answer.As<v8::Function>()->Call(context, context->Global(), 0, nullptr).ToLocalChecked()->Int32Value(context).FromJust());
    EXPECT_EQ(divisor, GC_get_free_space_divisor());
}

TEST(V8CompatLifecycle, BorrowHostPlatformOnWorker)
{
    ASSERT_TRUE(Globals::isInitialized());
    std::thread worker([] {
        EXPECT_FALSE(Globals::isInitialized());
        v8::Isolate::CreateParams params;
        auto* first = v8::Isolate::New(params);
        auto* second = v8::Isolate::New(params);
        first->Dispose();
        EXPECT_TRUE(Globals::isInitialized());
        EXPECT_FALSE(v8::V8::Dispose());
        second->Dispose();
        EXPECT_FALSE(Globals::isInitialized());
    });
    worker.join();
    EXPECT_TRUE(v8::V8::Dispose());
    EXPECT_TRUE(Globals::isInitialized());
    EXPECT_EQ(evalScript(g_context.get(), StringRef::createFromASCII("6 * 7"),
                         StringRef::createFromASCII("host-platform.js"), false),
              "42");
}

#if GTEST_HAS_DEATH_TEST
TEST(V8CompatLifecycle, DisposePlatformAfterWebModuleThreadExits)
{
    EXPECT_EXIT({
        g_context.release();
        g_instance.release();
        Globals::finalize();

        std::thread owner([] {
            if (!v8::V8::Initialize()) {
                std::_Exit(1);
            }
            v8::Isolate::CreateParams params;
            auto* isolate = v8::Isolate::New(params);
            {
                v8::Isolate::Scope entered(isolate);
                v8::HandleScope handles(isolate);
                auto context = v8::Context::New(isolate);
                v8::Context::Scope scope(context);
                if (context->Global().IsEmpty()) {
                    std::_Exit(2);
                }
            }
            isolate->Dispose();
            if (Globals::isInitialized()) {
                std::_Exit(3);
            }
        });
        owner.join();
        std::_Exit(v8::V8::Dispose() && !Globals::isInitialized() ? 0 : 4); }, testing::ExitedWithCode(0), "");
}
#endif
#endif

TEST_F(V8CompatSafety, BrowserCacheObjectOperations)
{
    v8::Local<v8::Value> values[] = { str("request"), v8::Integer::New(isolate(), 42) };
    eval("Object.defineProperty(Array.prototype, '0', {set() { throw Error('setter'); }, configurable: true})");
    auto array = v8::Array::New(isolate(), values, 2);
    eval("delete Array.prototype[0]");
    ASSERT_FALSE(array.IsEmpty());
    EXPECT_EQ(array->Length(), 2u);
    EXPECT_EQ(text(array->Get(context, 0).ToLocalChecked()), "request");
    EXPECT_EQ(array->Get(context, 1).ToLocalChecked()->Int32Value(context).FromJust(), 42);
    EXPECT_TRUE(array->Delete(context, 0).FromJust());
    EXPECT_TRUE(array->Get(context, 0).ToLocalChecked()->IsUndefined());
    auto fixed = eval("Object.defineProperty({}, 'fixed', {value: 1})").As<v8::Object>();
    EXPECT_FALSE(fixed->Delete(context, str("fixed")).FromJust());
    auto proxy = eval("new Proxy({}, { deleteProperty() { throw 17; } })").As<v8::Object>();
    v8::TryCatch caught(isolate());
    EXPECT_TRUE(proxy->Delete(context, str("key")).IsNothing());
    ASSERT_TRUE(caught.HasCaught());
    EXPECT_EQ(caught.Exception()->Int32Value(context).FromJust(), 17);
    v8::MaybeLocal<v8::String> empty;
    EXPECT_EQ(text(empty.FromMaybe(str("fallback"))), "fallback");
}

TEST_F(V8CompatSafety, BrowserConstructorsAndByteCopies)
{
    auto constructor = eval("new Proxy(function(x) { this.answer = x; }, {})").As<v8::Function>();
    v8::Local<v8::Value> arguments[] = { v8::Integer::New(isolate(), 42) };
    auto instance = constructor->NewInstance(context, 1, arguments).ToLocalChecked();
    EXPECT_EQ(instance->Get(context, str("answer")).ToLocalChecked()->Int32Value(context).FromJust(), 42);
    auto throwing = eval("(function() { throw 23; })").As<v8::Function>();
    {
        v8::TryCatch caught(isolate());
        EXPECT_TRUE(throwing->NewInstance(context).IsEmpty());
        ASSERT_TRUE(caught.HasCaught());
        EXPECT_EQ(caught.Exception()->Int32Value(context).FromJust(), 23);
    }
    auto buffer = v8::ArrayBuffer::New(isolate(), 8);
    auto* bytes = static_cast<uint8_t*>(buffer->GetBackingStore()->Data());
    for (size_t i = 0; i < 8; ++i)
        bytes[i] = static_cast<uint8_t>(i);
    auto view = v8::Uint8Array::New(buffer, 2, 4);
    uint8_t copied[6] = { 99, 99, 99, 99, 99, 99 };
    EXPECT_EQ(view->CopyContents(copied, 3), 3u);
    EXPECT_EQ(copied[0], 2);
    EXPECT_EQ(copied[2], 4);
    EXPECT_EQ(copied[3], 99);
    EXPECT_EQ(view->CopyContents(copied, sizeof(copied)), 4u);
    EXPECT_EQ(copied[3], 5);
    EXPECT_EQ(copied[4], 99);
    buffer->Detach();
    EXPECT_EQ(view->CopyContents(copied, sizeof(copied)), 0u);
}

#if defined(ENABLE_WASM)
TEST_F(V8CompatSafety, WasmConstructorCallbacksKeepArgumentsAcrossCollection)
{
    auto intercept = [](const v8::FunctionCallbackInfo<v8::Value>& info) {
        EXPECT_TRUE(info.IsConstructCall());
        EXPECT_EQ(2, info.Length());
        info.GetIsolate()->LowMemoryNotification();
        EXPECT_TRUE(info[0]->IsNumber());
        EXPECT_DOUBLE_EQ(3.25, info[0].As<v8::Number>()->Value());
        info.GetReturnValue().Set(info[1]);
        return true;
    };
    isolate()->SetWasmModuleCallback(intercept);
    isolate()->SetWasmInstanceCallback(intercept);
    EXPECT_TRUE(eval("const token = {}; new WebAssembly.Module(3.25, token) === token")->IsTrue());
    EXPECT_TRUE(eval("new WebAssembly.Instance(3.25, token) === token")->IsTrue());
    isolate()->SetWasmModuleCallback(nullptr);
    isolate()->SetWasmInstanceCallback(nullptr);
}

TEST_F(V8CompatSafety, WasmMetricsRecordSyncAsyncAndStreamingOperations)
{
    namespace metrics = v8::metrics;
    struct Sink final : metrics::Recorder {
        ContextId expected;
        std::vector<metrics::WasmModuleDecoded> decoded;
        std::vector<metrics::WasmModuleCompiled> compiled;
        std::vector<metrics::WasmModuleInstantiated> instances;
        size_t modules = 0;

        void AddMainThreadEvent(const metrics::WasmModuleDecoded& event, ContextId id) override
        {
            EXPECT_EQ(expected, id);
            EXPECT_GE(event.wall_clock_duration_in_us, 0);
            decoded.push_back(event);
        }
        void AddMainThreadEvent(const metrics::WasmModuleCompiled& event, ContextId id) override
        {
            EXPECT_EQ(expected, id);
            EXPECT_GE(event.wall_clock_duration_in_us, 0);
            compiled.push_back(event);
        }
        void AddMainThreadEvent(const metrics::WasmModuleInstantiated& event, ContextId id) override
        {
            EXPECT_EQ(expected, id);
            EXPECT_GE(event.wall_clock_duration_in_us, 0);
            instances.push_back(event);
        }
        void AddThreadSafeEvent(const metrics::WasmModulesPerIsolate& event) override { modules = event.count; }
        void NotifyIsolateDisposal() override { EXPECT_EQ(3u, modules); }
    };
    auto sink = std::make_shared<Sink>();
    sink->expected = metrics::Recorder::GetContextId(context);
    isolate()->SetMetricsRecorder(sink);
    isolate()->SetMicrotasksPolicy(v8::MicrotasksPolicy::kExplicit);
    // One imported function and one declared function.
    eval("var bytes = Uint8Array.of(0,97,115,109,1,0,0,0,1,4,1,96,0,0,2,7,1,1,109,1,102,0,0,3,2,1,0,10,4,1,2,0,11);"
         "var module = new WebAssembly.Module(bytes);"
         "new WebAssembly.Instance(module, {m: {f(){}}})");
    ASSERT_EQ(1u, sink->decoded.size());
    EXPECT_FALSE(sink->decoded[0].async);
    EXPECT_FALSE(sink->decoded[0].streamed);
    EXPECT_EQ(33u, sink->decoded[0].module_size_in_bytes);
    EXPECT_EQ(1u, sink->decoded[0].function_count);
    ASSERT_EQ(1u, sink->instances.size());
    EXPECT_TRUE(sink->instances[0].success);
    EXPECT_EQ(1u, sink->instances[0].imported_function_count);
    EXPECT_TRUE(eval("try { new WebAssembly.Module(bytes.subarray(0, 3)); false } catch(e) { e instanceof WebAssembly.CompileError }")->IsTrue());
    ASSERT_EQ(2u, sink->decoded.size());
    EXPECT_FALSE(sink->decoded.back().success);
    EXPECT_EQ(3u, sink->decoded.back().module_size_in_bytes);
    ASSERT_EQ(1u, sink->compiled.size());

    auto promise = eval("WebAssembly.instantiate(new Uint8Array([0,97,115,109,1,0,0,0]))").As<v8::Promise>();
    isolate()->PerformMicrotaskCheckpoint();
    ASSERT_EQ(v8::Promise::kFulfilled, promise->State());
    ASSERT_EQ(2u, sink->compiled.size());
    EXPECT_TRUE(sink->compiled.back().async);
    EXPECT_FALSE(sink->compiled.back().streamed);
    ASSERT_EQ(2u, sink->instances.size());
    EXPECT_FALSE(sink->instances.back().async);
    EXPECT_EQ(0u, sink->instances.back().imported_function_count);

    v8::WasmModuleObjectBuilderStreaming builder(isolate());
    const uint8_t bytes[] = { 0, 97, 115, 109, 1, 0, 0, 0, 0, 2, 1, 'x' };
    builder.OnBytesReceived(bytes, sizeof(bytes));
    builder.Finish();
    isolate()->PerformMicrotaskCheckpoint();
    ASSERT_EQ(4u, sink->decoded.size());
    ASSERT_EQ(3u, sink->compiled.size());
    EXPECT_TRUE(sink->decoded.back().streamed);
    EXPECT_TRUE(sink->compiled.back().streamed);
    EXPECT_TRUE(sink->compiled.back().async);
    EXPECT_TRUE(sink->compiled.back().success);

    // A cache hit still produces a new wrapper with the constructor's
    // prototype, but no additional compilation event.
    EXPECT_TRUE(eval("class Custom extends WebAssembly.Module {};"
                     "var reused = new Custom(bytes);"
                     "reused !== module && reused instanceof Custom && "
                     "new WebAssembly.Instance(reused, {m: {f(){}}}) instanceof WebAssembly.Instance")
                    ->IsTrue());
    ASSERT_EQ(5u, sink->decoded.size());
    EXPECT_EQ(3u, sink->compiled.size());
    EXPECT_EQ(3u, sink->instances.size());
    EXPECT_TRUE(eval("bytes[0] = 1; try { new WebAssembly.Module(bytes); false } catch (e) { e instanceof WebAssembly.CompileError }")->IsTrue());
    ASSERT_EQ(6u, sink->decoded.size());
    EXPECT_FALSE(sink->decoded.back().success);
    EXPECT_EQ(0u, sink->modules);
}

#if defined(__GNUC__)
__attribute__((noinline))
#endif
static v8::CompiledWasmModule
exportWeakWasmModule(v8::Isolate* isolate, v8::Global<v8::WasmModuleObject>& weak)
{
    v8::HandleScope scope(isolate);
    const uint8_t bytes[] = { 0, 97, 115, 109, 1, 0, 0, 0 };
    auto module = v8::WasmModuleObject::Compile(isolate, { bytes, sizeof(bytes) }).ToLocalChecked();
    weak.Reset(isolate, module);
    weak.SetWeak();
    return module->GetCompiledModule();
}

TEST_F(V8CompatSafety, WasmSourceIndexDoesNotRootWrappers)
{
    v8::Global<v8::WasmModuleObject> weak;
    auto compiled = exportWeakWasmModule(isolate(), weak);
    collectV8WeakObjects(isolate());
    ASSERT_TRUE(weak.IsEmpty());
    auto fresh = v8::WasmModuleObject::FromCompiledModule(isolate(), compiled).ToLocalChecked();
    expose("fresh", fresh);
    EXPECT_TRUE(eval("new WebAssembly.Instance(fresh) instanceof WebAssembly.Instance")->IsTrue());
}

TEST_F(V8CompatSafety, WasmModulesRetainWireBytesAcrossTransfers)
{
    uint8_t bytes[] = {
        0, 97, 115, 109, 1, 0, 0, 0,
        0, 10, 4, 'n', 'a', 'm', 'e', 0, 3, 2, 'j', 's',
        0, 3, 1, 'x', 42
    };
    auto module = v8::WasmModuleObject::Compile(isolate(), { bytes, sizeof(bytes) }).ToLocalChecked();
    expose("module", module);
    memset(bytes, 0, sizeof(bytes));
    auto compiled = module->GetCompiledModule();
    auto wire = compiled.GetWireBytesRef();
    ASSERT_EQ(sizeof(bytes), wire.size());
    EXPECT_EQ(97, wire[1]);
    EXPECT_EQ(0u, compiled.source_url().find("wasm://wasm/js-"));
    EXPECT_TRUE(module->IsWasmModuleObject());
    EXPECT_FALSE(eval("Object.create(WebAssembly.Module.prototype)")->IsWasmModuleObject());

    struct Transfer final : v8::ValueSerializer::Delegate, v8::ValueDeserializer::Delegate {
        explicit Transfer(v8::CompiledWasmModule& module)
            : compiled(module)
        {
        }
        v8::CompiledWasmModule& compiled;
        int writes = 0;
        int reads = 0;

        void ThrowDataCloneError(v8::Local<v8::String>) override { ADD_FAILURE(); }
        v8::Maybe<uint32_t> GetWasmModuleTransferId(v8::Isolate*, v8::Local<v8::WasmModuleObject>) override
        {
            ++writes;
            return v8::Just<uint32_t>(754);
        }
        v8::MaybeLocal<v8::WasmModuleObject> GetWasmModuleFromId(v8::Isolate* isolate, uint32_t id) override
        {
            ++reads;
            EXPECT_EQ(754u, id);
            return v8::WasmModuleObject::FromCompiledModule(isolate, compiled);
        }
    } transfer(compiled);
    v8::ValueSerializer serializer(isolate(), &transfer);
    serializer.WriteHeader();
    ASSERT_TRUE(serializer.WriteValue(context, eval("[module, module]")).FromMaybe(false));
    auto encoded = serializer.Release();
    v8::ValueDeserializer deserializer(isolate(), encoded.first, encoded.second, &transfer);
    ASSERT_TRUE(deserializer.ReadHeader(context).FromMaybe(false));
    expose("copies", deserializer.ReadValue(context).ToLocalChecked());
    transfer.FreeBufferMemory(encoded.first);
    EXPECT_EQ(1, transfer.writes);
    EXPECT_EQ(1, transfer.reads);
    EXPECT_TRUE(eval("copies[0] !== module && copies[0] === copies[1] && new WebAssembly.Instance(copies[0]) instanceof WebAssembly.Instance")->IsTrue());
    EXPECT_TRUE(eval(R"JS((() => {
        const section = m => new Uint8Array(WebAssembly.Module.customSections(m, "x")[0]);
        section(module)[0] = 0;
        return section(module)[0] === 42 && section(copies[0])[0] === 42;
    })())JS")
                    ->IsTrue());
}

TEST_F(V8CompatSafety, WasmStreamingSharesSourceButCreatesDistinctModules)
{
    isolate()->SetMicrotasksPolicy(v8::MicrotasksPolicy::kExplicit);
    isolate()->SetWasmStreamingCallback([](const v8::FunctionCallbackInfo<v8::Value>& args) {
        auto stream = v8::WasmStreaming::Unpack(args.GetIsolate(), args.Data());
        ASSERT_TRUE(stream);
        v8::String::Utf8Value url(args.GetIsolate(), args[0]);
        stream->SetUrl(*url, url.length());
        uint8_t bytes[] = { 0, 97, 115, 109, 1, 0, 0, 0 };
        stream->OnBytesReceived(bytes, 4);
        bytes[0] = 1;
        stream->OnBytesReceived(bytes + 4, 4);
        stream->Finish();
    });
    auto realm = v8::Context::New(isolate());
    v8::Context::Scope entered(realm);
    auto first = run("WebAssembly.compileStreaming(Promise.resolve('first'))", realm).ToLocalChecked().As<v8::Promise>();
    EXPECT_EQ(v8::Promise::kPending, first->State());
    isolate()->PerformMicrotaskCheckpoint();
    ASSERT_EQ(v8::Promise::kFulfilled, first->State());
    auto module = first->Result().As<v8::WasmModuleObject>();
    EXPECT_EQ("first", module->GetCompiledModule().source_url());

    auto next = run("WebAssembly.instantiateStreaming('second', {})", realm).ToLocalChecked().As<v8::Promise>();
    isolate()->PerformMicrotaskCheckpoint();
    ASSERT_EQ(v8::Promise::kFulfilled, next->State());
    auto result = next->Result().As<v8::Object>();
    auto copy = result->Get(realm, str("module")).ToLocalChecked().As<v8::WasmModuleObject>();
    EXPECT_FALSE(module->StrictEquals(copy));
    EXPECT_EQ("first", copy->GetCompiledModule().source_url());
    EXPECT_TRUE(result->Get(realm, str("instance")).ToLocalChecked()->IsObject());
    auto fromJS = run("new WebAssembly.Module(new Uint8Array([0,97,115,109,1,0,0,0]))", realm).ToLocalChecked();
    EXPECT_EQ("first", fromJS.As<v8::WasmModuleObject>()->GetCompiledModule().source_url());
}

TEST_F(V8CompatSafety, WasmStreamingPreservesAbortAndInputRejection)
{
    isolate()->SetMicrotasksPolicy(v8::MicrotasksPolicy::kExplicit);
    std::shared_ptr<v8::WasmStreaming> held;
    isolate()->SetData(0, &held);
    isolate()->SetWasmStreamingCallback([](const v8::FunctionCallbackInfo<v8::Value>& args) {
        auto* pending = static_cast<std::shared_ptr<v8::WasmStreaming>*>(args.GetIsolate()->GetData(0));
        *pending = v8::WasmStreaming::Unpack(args.GetIsolate(), args.Data());
    });
    auto realm = v8::Context::New(isolate());
    v8::Context::Scope entered(realm);
    auto start = [&](const char* source) {
        auto promise = run(source, realm).ToLocalChecked().As<v8::Promise>();
        promise->MarkAsHandled();
        isolate()->PerformMicrotaskCheckpoint();
        return promise;
    };
    auto rejected = start("WebAssembly.compileStreaming(Promise.reject('input'))");
    EXPECT_FALSE(held);
    ASSERT_EQ(v8::Promise::kRejected, rejected->State());
    EXPECT_EQ("input", text(rejected->Result()));

    auto pending = start("WebAssembly.compileStreaming('hold')");
    ASSERT_TRUE(held);
    EXPECT_EQ(v8::Promise::kPending, pending->State());
    held->Abort(str("stopped"));
    held->Finish();
    ASSERT_EQ(v8::Promise::kRejected, pending->State());
    EXPECT_EQ("stopped", text(pending->Result()));

    auto silent = start("WebAssembly.compileStreaming('silent')");
    ASSERT_TRUE(held);
    held->Abort({});
    isolate()->PerformMicrotaskCheckpoint();
    EXPECT_EQ(v8::Promise::kPending, silent->State());
    isolate()->SetData(0, nullptr);
}

TEST_F(V8CompatSafety, WasmHostSettlesOnlyThePublicPromise)
{
    isolate()->SetMicrotasksPolicy(v8::MicrotasksPolicy::kExplicit);
    struct Counts {
        int modules = 0;
        int instances = 0;
        int errors = 0;
    } counts;
    isolate()->SetData(0, &counts);
    isolate()->SetWasmAsyncResolvePromiseCallback([](v8::Isolate* isolate, v8::Local<v8::Context> context,
                                                     v8::Local<v8::Promise::Resolver> resolver,
                                                     v8::Local<v8::Value> result, v8::WasmAsyncSuccess status) {
        auto& counts = *static_cast<Counts*>(isolate->GetData(0));
        if (status == v8::WasmAsyncSuccess::kFail) {
            ++counts.errors;
            resolver->Reject(context, result).Check();
            return;
        }
        if (result->IsWasmModuleObject())
            ++counts.modules;
        else
            ++counts.instances;
        resolver->Resolve(context, result).Check();
    });
    eval("var bytes = new Uint8Array([0,97,115,109,1,0,0,0])");
    auto compiled = eval("WebAssembly.compile(bytes)").As<v8::Promise>();
    auto instantiated = eval("WebAssembly.instantiate(bytes, {})").As<v8::Promise>();
    auto failed = eval("WebAssembly.compile(bytes.subarray(0, 4))").As<v8::Promise>();
    failed->MarkAsHandled();
    isolate()->PerformMicrotaskCheckpoint();
    EXPECT_EQ(v8::Promise::kFulfilled, compiled->State());
    EXPECT_EQ(v8::Promise::kFulfilled, instantiated->State());
    EXPECT_EQ(v8::Promise::kRejected, failed->State());
    EXPECT_EQ(1, counts.modules);
    EXPECT_EQ(1, counts.instances);
    EXPECT_EQ(1, counts.errors);

    auto late = eval("WebAssembly.compile(bytes)").As<v8::Promise>();
    isolate()->SetWasmAsyncResolvePromiseCallback(nullptr);
    isolate()->PerformMicrotaskCheckpoint();
    EXPECT_EQ(v8::Promise::kFulfilled, late->State());
    EXPECT_EQ(1, counts.modules);
    isolate()->SetData(0, nullptr);
}

TEST_F(V8CompatSafety, WasmBuilderKeepsPromiseAcrossHandleScopes)
{
    isolate()->SetMicrotasksPolicy(v8::MicrotasksPolicy::kExplicit);
    v8::WasmModuleObjectBuilderStreaming builder(isolate());
    auto pending = builder.GetPromise();
    ASSERT_FALSE(pending.IsEmpty());
    EXPECT_EQ(v8::Promise::kPending, pending->State());
    {
        v8::HandleScope scope(isolate());
        const uint8_t bytes[] = { 0, 97, 115, 109, 1, 0, 0, 0 };
        builder.OnBytesReceived(bytes, 3);
        builder.OnBytesReceived(bytes + 3, 5);
        builder.Finish();
    }
    isolate()->PerformMicrotaskCheckpoint();
    EXPECT_TRUE(pending->StrictEquals(builder.GetPromise()));
    ASSERT_EQ(v8::Promise::kFulfilled, pending->State());
    EXPECT_TRUE(pending->Result()->IsWasmModuleObject());

    v8::WasmModuleObjectBuilderStreaming aborted(isolate());
    aborted.GetPromise()->MarkAsHandled();
    aborted.Abort(str("cancel"));
    ASSERT_EQ(v8::Promise::kRejected, aborted.GetPromise()->State());
    EXPECT_EQ("cancel", text(aborted.GetPromise()->Result()));
}

TEST_F(V8CompatSafety, WasmCompilationChecksPolicyBeforeQueuingWork)
{
    context->SetErrorMessageForWasmCodeGeneration(str("blocked"));
    isolate()->SetAllowWasmCodeGenerationCallback([](v8::Local<v8::Context>, v8::Local<v8::String> source) {
        EXPECT_TRUE(source->IsString());
        EXPECT_EQ(0, source->Length());
        return false;
    });
    const uint8_t bytes[] = { 0, 97, 115, 109, 1, 0, 0, 0 };
    v8::TryCatch caught(isolate());
    EXPECT_TRUE(v8::WasmModuleObject::Compile(isolate(), { bytes, sizeof(bytes) }).IsEmpty());
    EXPECT_FALSE(caught.HasCaught());
    eval("var bytes = new Uint8Array([0,97,115,109,1,0,0,0])");
    EXPECT_TRUE(eval("try { new WebAssembly.Module(bytes); false } catch(e) { e instanceof WebAssembly.CompileError && e.message.includes('blocked') }")->IsTrue());
    auto pending = eval("WebAssembly.compile(bytes)").As<v8::Promise>();
    isolate()->SetAllowWasmCodeGenerationCallback(nullptr);
    EXPECT_EQ(v8::Promise::kRejected, pending->State());
    pending->MarkAsHandled();
    isolate()->PerformMicrotaskCheckpoint();
    EXPECT_TRUE(eval("new WebAssembly.Module(bytes)")->IsWasmModuleObject());
}

TEST_F(V8CompatSafety, WasmErrorsSupportIsolateAndOptionsOverloads)
{
    auto message = str("module");
    expose("compileError", v8::Exception::WasmCompileError(message, isolate()));
    expose("linkError", v8::Exception::WasmLinkError(message, nullptr));
    expose("runtimeError", v8::Exception::WasmRuntimeError(message, isolate()));
    expose("withCause", v8::Exception::WasmCompileError(message, eval("({cause: runtimeError})")));
    EXPECT_TRUE(eval("compileError instanceof WebAssembly.CompileError && "
                     "linkError instanceof WebAssembly.LinkError && "
                     "runtimeError instanceof WebAssembly.RuntimeError && "
                     "compileError.message === 'module' && !('cause' in compileError) && "
                     "withCause.cause === runtimeError")
                    ->IsTrue());
}

TEST_F(V8CompatSafety, WasmMemoryGrowthReplacesOnlyTheLiveBuffer)
{
    using Type = v8::V8::WasmMemoryType;
    EXPECT_FALSE(v8::V8::EnableWebAssemblyTrapHandler(false));
    EXPECT_EQ(65536u, v8::V8::GetWasmMemoryReservationSizeInBytes(Type::kMemory32, 65536));
    EXPECT_EQ(65536u, v8::V8::GetWasmMemoryReservationSizeInBytes(Type::kMemory64, 65536));
#if SIZE_MAX > UINT32_MAX
    EXPECT_EQ(UINT64_C(1) << 32, v8::V8::GetWasmMemoryReservationSizeInBytes(Type::kMemory32, SIZE_MAX));
    EXPECT_EQ(UINT64_C(1) << 33, v8::V8::GetWasmMemoryReservationSizeInBytes(Type::kMemory64, UINT64_C(1) << 33));
#endif
    auto value = eval("new WebAssembly.Memory({initial: 1, maximum: 2})");
    ASSERT_TRUE(value->IsWasmMemoryObject());
    auto memory = value.As<v8::WasmMemoryObject>();
    expose("memory", memory);
    auto old = memory->Buffer();
    EXPECT_FALSE(old->IsDetachable());
    EXPECT_TRUE(old->StrictEquals(eval("memory.buffer")));
    EXPECT_TRUE(eval("try { memory.buffer.transfer(); false } catch (e) { e instanceof TypeError }")->IsTrue());
    eval("memory.grow(1)");
    EXPECT_TRUE(old->WasDetached());
    EXPECT_FALSE(memory->Buffer()->IsDetachable());
    EXPECT_EQ(131072u, memory->Buffer()->ByteLength());
    EXPECT_TRUE(memory->Buffer()->StrictEquals(eval("memory.buffer")));
}
#endif

TEST_F(V8CompatSafety, SerializedValuesUseV8WireTagsAndRetainContainerIdentity)
{
    // The V8 stream for [1, "x", <hole>, true], including both array counts.
    const uint8_t encoded[] = { 0xff, 13, 'A', 4, 'I', 2, '"', 1, 'x', '-', 'T', '$', 0, 4 };
    v8::ValueDeserializer external(isolate(), encoded, sizeof(encoded));
    ASSERT_TRUE(external.ReadHeader(context).FromMaybe(false));
    EXPECT_EQ(13u, external.GetWireFormatVersion());
    expose("fromV8", external.ReadValue(context).ToLocalChecked());
    EXPECT_TRUE(eval("fromV8.join() === '1,x,,true' && !(2 in fromV8)")->BooleanValue(isolate()));

    auto input = eval(R"(
        const obj = { big: -(2n ** 135n) + 9n, rx: /a[b]/ig, text: 'a\uD800b',
                      box: Object(-0), bytes: new BigInt64Array([-7n]) };
        obj.map = new Map([[obj, new Set([obj])]]);
        obj
    )");
    v8::ValueSerializer writer(isolate());
    writer.WriteHeader();
    ASSERT_TRUE(writer.WriteValue(context, input).FromMaybe(false));
    writer.WriteUint32(UINT32_MAX);
    writer.WriteUint64(UINT64_MAX);
    auto bytes = writer.Release();
    std::unique_ptr<uint8_t, decltype(&std::free)> data(bytes.first, &std::free);
    ASSERT_GT(bytes.second, 3u);
    EXPECT_EQ(0xff, data.get()[0]);
    EXPECT_EQ(v8::CurrentValueSerializerFormatVersion(), data.get()[1]);
    EXPECT_EQ('o', data.get()[2]);
    v8::ValueDeserializer reader(isolate(), data.get(), bytes.second);
    ASSERT_TRUE(reader.ReadHeader(context).FromMaybe(false));
    expose("copy", reader.ReadValue(context).ToLocalChecked());
    EXPECT_TRUE(eval(R"(
        copy !== obj && copy.map.get(copy).has(copy) && copy.big === obj.big &&
        copy.text === obj.text && Object.is(copy.box.valueOf(), -0) &&
        copy.rx.source === obj.rx.source && copy.rx.flags === "gi" &&
        copy.bytes[0] === -7n
    )")
                    ->BooleanValue(isolate()));
    uint32_t x;
    uint64_t y;
    ASSERT_TRUE(reader.ReadUint32(&x));
    ASSERT_TRUE(reader.ReadUint64(&y));
    EXPECT_EQ(UINT32_MAX, x);
    EXPECT_EQ(UINT64_MAX, y);

    const uint8_t original[] = { 'E', 'V', '8', 'C', 1, 5, 2, 0, 0, 0, 'o', 'k' };
    v8::ValueDeserializer legacy(isolate(), original, sizeof(original));
    ASSERT_TRUE(legacy.ReadHeader(context).FromMaybe(false));
    EXPECT_EQ("ok", text(legacy.ReadValue(context).ToLocalChecked()));
}

TEST_F(V8CompatSafety, SerializedValuesCanOmitBothHeaderCalls)
{
    auto input = eval(R"(
        const bytes = new Uint8Array([42]);
        const original = { list: ['value'], bytes, buffer: bytes.buffer };
        original.self = original;
        original
    )");
    v8::ValueSerializer writer(isolate());
    ASSERT_TRUE(writer.WriteValue(context, input).FromMaybe(false));
    auto bytes = writer.Release();
    std::unique_ptr<uint8_t, decltype(&std::free)> data(bytes.first, &std::free);
    ASSERT_GT(bytes.second, 0u);
    EXPECT_EQ('o', data.get()[0]);

    v8::ValueDeserializer reader(isolate(), data.get(), bytes.second);
    v8::Local<v8::Value> result;
    ASSERT_TRUE(reader.ReadValue(context).ToLocal(&result));
    EXPECT_EQ(0u, reader.GetWireFormatVersion());
    expose("copy", result);
    EXPECT_TRUE(eval("copy !== original && copy.self === copy && copy.list[0] === 'value'"
                     " && copy.bytes instanceof Uint8Array && copy.bytes[0] === 42"
                     " && copy.buffer === copy.bytes.buffer && copy.buffer !== bytes.buffer")
                    ->IsTrue());

    // Explicitly asking for a header still requires a supported wire version.
    v8::TryCatch catcher(isolate());
    v8::ValueDeserializer strict(isolate(), data.get(), bytes.second);
    EXPECT_TRUE(strict.ReadHeader(context).IsNothing());
    EXPECT_TRUE(catcher.HasCaught());
    catcher.Reset();
    strict.SetSupportsLegacyWireFormat(true);
    ASSERT_TRUE(strict.ReadHeader(context).FromMaybe(false));
    EXPECT_FALSE(strict.ReadValue(context).IsEmpty());
}

TEST_F(V8CompatSafety, TransfersAndHostObjectsPreserveReferences)
{
    struct Bindings : v8::ValueSerializer::Delegate, v8::ValueDeserializer::Delegate {
        v8::Optional<v8::ValueSerializer*> writer;
        v8::Optional<v8::ValueDeserializer*> reader;
        int reads = 0;
        int writes = 0;
        void ThrowDataCloneError(v8::Local<v8::String>) override { ADD_FAILURE(); }
        v8::Maybe<bool> WriteHostObject(v8::Isolate*, v8::Local<v8::Object> value) override
        {
            if (!writer || !value->IsDataView())
                return {};
            ++writes;
            writer.value()->WriteUint32(450);
            return v8::Just(true);
        }
        v8::MaybeLocal<v8::Object> ReadHostObject(v8::Isolate* isolate) override
        {
            uint32_t tag;
            if (!reader || !reader.value()->ReadUint32(&tag) || tag != 450)
                return {};
            ++reads;
            return v8::Object::New(isolate);
        }
    } bindings;

    auto source = v8::ArrayBuffer::New(isolate(), 16);
    auto target = v8::ArrayBuffer::New(isolate(), 16);
    expose("source", source);
    expose("target", target);
    auto input = eval("const view = new DataView(source); [source, view, view]");
    v8::ValueSerializer writer(isolate(), &bindings);
    bindings.writer = &writer;
    writer.TransferArrayBuffer(29, source);
    writer.SetTreatArrayBufferViewsAsHostObjects(true);
    writer.WriteHeader();
    ASSERT_TRUE(writer.WriteValue(context, input).FromMaybe(false));
    auto bytes = writer.Release();
    std::unique_ptr<uint8_t, decltype(&std::free)> data(bytes.first, &std::free);
    v8::ValueDeserializer reader(isolate(), data.get(), bytes.second, &bindings);
    bindings.reader = &reader;
    reader.TransferArrayBuffer(29, target);
    ASSERT_TRUE(reader.ReadHeader(context).FromMaybe(false));
    expose("copy", reader.ReadValue(context).ToLocalChecked());
    EXPECT_TRUE(eval("copy[0] === target && copy[1] !== view && copy[1] === copy[2]")->BooleanValue(isolate()));
    EXPECT_EQ(1, bindings.reads);
    EXPECT_EQ(1, bindings.writes);
    v8::TryCatch catcher(isolate());
    v8::ValueDeserializer missing(isolate(), data.get(), bytes.second);
    ASSERT_TRUE(missing.ReadHeader(context).FromMaybe(false));
    EXPECT_TRUE(missing.ReadValue(context).IsEmpty());
    EXPECT_TRUE(catcher.HasCaught());
}

TEST_F(V8CompatSafety, SerializedViewsPreserveLengthTracking)
{
    struct SharedBuffers : v8::ValueSerializer::Delegate, v8::ValueDeserializer::Delegate {
        std::vector<std::shared_ptr<v8::BackingStore>> stores;
        void ThrowDataCloneError(v8::Local<v8::String>) override { ADD_FAILURE(); }
        v8::Maybe<uint32_t> GetSharedArrayBufferId(v8::Isolate*, v8::Local<v8::SharedArrayBuffer> buffer) override
        {
            stores.push_back(buffer->GetBackingStore());
            return v8::Just(static_cast<uint32_t>(stores.size() - 1));
        }
        v8::MaybeLocal<v8::SharedArrayBuffer> GetSharedArrayBufferFromId(v8::Isolate* isolate, uint32_t id) override
        {
            if (id >= stores.size())
                return {};
            return v8::SharedArrayBuffer::New(isolate, stores[id]);
        }
    } buffers;

    auto checkClone = [&](const char* source, const char* check) {
        v8::ValueSerializer writer(isolate(), &buffers);
        writer.WriteHeader();
        ASSERT_TRUE(writer.WriteValue(context, eval(source)).FromMaybe(false));
        auto bytes = writer.Release();
        std::unique_ptr<uint8_t, decltype(&std::free)> data(bytes.first, &std::free);
        v8::ValueDeserializer reader(isolate(), data.get(), bytes.second, &buffers);
        ASSERT_TRUE(reader.ReadHeader(context).FromMaybe(false));
        v8::Local<v8::Value> result;
        ASSERT_TRUE(reader.ReadValue(context).ToLocal(&result));
        expose("views", result);
        EXPECT_TRUE(eval(check)->BooleanValue(isolate()));
    };

    checkClone("const fixed = new ArrayBuffer(8); [new Int32Array(fixed), new DataView(fixed, 2)]",
               "views[0].buffer === views[1].buffer && views[0].length === 2 && views[1].byteLength === 6");
#if defined(ENABLE_THREADING)
    checkClone("const shared = new Int32Array(new SharedArrayBuffer(8)); shared",
               "views[1] = 42; shared[1] === 42 && views.length === 2");
#endif

    const char* resizable = R"JS(
        const buffer = new ArrayBuffer(8, { maxByteLength: 16 });
        [new Int32Array(buffer, 4), new DataView(buffer, 2, undefined), new Int32Array(buffer, 4, 1)]
    )JS";
    if (v8::CurrentValueSerializerFormatVersion() < 14) {
        v8::TryCatch caught(isolate());
        v8::ValueSerializer writer(isolate());
        writer.WriteHeader();
        EXPECT_TRUE(writer.WriteValue(context, eval(resizable)).IsNothing());
        EXPECT_TRUE(caught.HasCaught());
        return;
    }
    checkClone(resizable, R"JS(
        views[0].buffer.resize(12);
        views[0].length === 2 && views[1].byteLength === 10 && views[2].length === 1
    )JS");
#if defined(ENABLE_THREADING)
    checkClone(R"JS(
        const growable = new SharedArrayBuffer(8, { maxByteLength: 16 });
        [new Int32Array(growable), new DataView(growable, 2), new Int32Array(growable, 0, 2)]
    )JS",
               R"JS(
        views[0].buffer.grow(12);
        views[0].length === 3 && views[1].byteLength === 10 && views[2].length === 2
    )JS");
#endif
}

TEST_F(V8CompatSafety, SerializedValuesKeepIdentityAndOwnProperties)
{
    auto input = eval(R"JS((() => {
        const obj = { ["__proto__"]: 42, [Symbol()]: 1, bytes: new Uint8Array([3, 7]) };
        Object.defineProperty(obj, "hidden", { value: 1 });
        obj.self = obj;
        return obj;
    })())JS");
    v8::ValueSerializer writer(isolate());
    writer.WriteHeader();
    ASSERT_TRUE(writer.WriteValue(context, input).FromMaybe(false));
    ASSERT_TRUE(writer.WriteValue(context, input).FromMaybe(false));
    auto bytes = writer.Release();
    std::unique_ptr<uint8_t, decltype(&std::free)> data(bytes.first, &std::free);
    ASSERT_NE(data.get(), nullptr);
    v8::ValueDeserializer reader(isolate(), data.get(), bytes.second);
    ASSERT_TRUE(reader.ReadHeader(context).FromMaybe(false));
    v8::Local<v8::Value> first, second;
    ASSERT_TRUE(reader.ReadValue(context).ToLocal(&first));
    ASSERT_TRUE(reader.ReadValue(context).ToLocal(&second));
    EXPECT_TRUE(first == second);
    expose("copy", first);
    EXPECT_TRUE(eval("copy.self === copy && copy.__proto__ === 42 && copy.bytes[1] === 7"
                     " && Reflect.ownKeys(copy).length === 3")
                    ->BooleanValue(isolate()));
    v8::ValueDeserializer empty(isolate(), nullptr, 0);
    uint32_t word;
    EXPECT_FALSE(empty.ReadUint32(&word));
    EXPECT_FALSE(empty.ReadHeader(context).FromMaybe(false));
}

TEST_F(V8CompatSafety, BrowserObjectsKeepTheirOwningIsolate)
{
    auto object = v8::Object::New(isolate());
    auto resolver = v8::Promise::Resolver::New(context).ToLocalChecked();
    v8::Isolate::CreateParams params;
    params.array_buffer_allocator_shared = m_allocator;
    auto* child = v8::Isolate::New(params);
    {
        v8::Isolate::Scope entered(child);
        EXPECT_EQ(object->GetIsolate(), isolate());
        EXPECT_EQ(resolver->GetIsolate(), isolate());
    }
    child->Dispose();
}

TEST_F(V8CompatSafety, LargeScriptKeepsExactSourceAfterCollection)
{
    for (bool twoByte : { false, true }) {
        std::u16string source = u"globalThis.keptLargeSource = function keptLargeSource() { /*";
        source.append(256 * 1024, u'x');
        source += u"*/ return '";
        source += twoByte ? char16_t(0xd800) : char16_t(0x00e9);
        source += u"'; };";
        {
            v8::HandleScope handles(isolate());
            auto input = isolate()->makeLocal<v8::String>(
                Escargot::StringRef::createFromUTF16(source.data(), source.size()));
            auto script = v8::Script::Compile(context, input).ToLocalChecked();
            ASSERT_FALSE(script->Run(context).IsEmpty());
        }
        isolate()->LowMemoryNotification();
        auto result = eval("keptLargeSource().charCodeAt(0)");
        EXPECT_EQ(result->Int32Value(context).FromJust(), twoByte ? 0xd800 : 0x00e9);
        auto text = eval("keptLargeSource.toString()")->escargotValue()->asString();
        const size_t begin = source.find(u"function");
        // The function excludes the assignment and the final semicolon.
        const auto expected = source.substr(begin, source.size() - begin - 1);
        ASSERT_EQ(text->length(), expected.size());
        auto buffer = text->stringBufferAccessData();
        for (size_t i = 0; i < expected.size(); ++i) {
            ASSERT_EQ(buffer.charAt(i), expected[i]) << "at " << i;
        }
        eval("delete globalThis.keptLargeSource");
    }
}

TEST_F(V8CompatSafety, Utf8ScriptOwnsInputAndPreservesSourceAfterCollection)
{
    std::string function = "function keptUtf8Source() { /*";
    function.append(256 * 1024, 'x');
    function += "*/ return '\xc3\xa9\xf0\x9f\x98\x80\xed\x95\x9c";
    function.push_back('\0');
    function += "'; }";
    for (bool transfer : { false, true }) {
        {
            v8::HandleScope handles(isolate());
            std::string source = "globalThis.keptUtf8Source = " + function + ";";
            Escargot::PersistentRefHolder<Escargot::ScriptSourceRef> prepared(
                transfer ? v8::Script::PrepareUtf8(isolate(), std::move(source))
                         : v8::Script::PrepareUtf8(isolate(), source.data(), source.size()));
            source.assign(function.size() + 64, '?');
            isolate()->LowMemoryNotification();
            auto script = v8::Script::CompileSource(context, prepared.get()).ToLocalChecked();
            ASSERT_FALSE(script->Run(context).IsEmpty());
        }
        isolate()->LowMemoryNotification();
        EXPECT_EQ(text(eval("keptUtf8Source.toString()")), function);
        EXPECT_EQ(text(eval("Array.from(keptUtf8Source(), c => c.codePointAt(0)).join(',')")), "233,128512,54620,0");
        eval("delete globalThis.keptUtf8Source");
    }

    // A message can escape the script and TryCatch that created it.
    // Locate the error by its UTF-16 index even across non-ASCII lines.
    for (const char* separator : { "\n", "\r\n", "\r", "\xe2\x80\xa8", "\xe2\x80\xa9" }) {
        std::string line = std::string(300, ' ') + "throw new Error('\\u{1f600}'); /*\xed\x95\x9c*/" + std::string(300, ' ');
        v8::Local<v8::Message> message;
        {
            v8::EscapableHandleScope handles(isolate());
            v8::TryCatch caught(isolate());
            std::string source = "/*\xf0\x9f\x98\x80" + std::string(160 * 1024, 'x') + "*/" + separator + line + separator + "// end";
            auto script = v8::Script::CompileUtf8(context, source.data(), source.size()).ToLocalChecked();
            EXPECT_TRUE(script->Run(context).IsEmpty());
            ASSERT_TRUE(caught.HasCaught());
            message = handles.Escape(caught.Message());
        }
        isolate()->LowMemoryNotification();
        EXPECT_EQ(text(message->GetSourceLine(context).ToLocalChecked()), line);
    }

    const char invalidUtf8[] = "'\xff'";
    auto replacement = v8::Script::CompileUtf8(context, invalidUtf8, sizeof(invalidUtf8) - 1).ToLocalChecked();
    EXPECT_EQ(text(replacement->Run(context).ToLocalChecked()), "\xef\xbf\xbd");
    v8::TryCatch caught(isolate());
    v8::ScriptOrigin origin(str("utf8-source.js"));
    EXPECT_TRUE(v8::Script::CompileUtf8(context, "function {", 10, &origin).IsEmpty());
    ASSERT_TRUE(caught.HasCaught());
    EXPECT_EQ(text(caught.Message()->GetScriptResourceName()), "utf8-source.js");
}

TEST_F(V8CompatSafety, KeyedDetachAndResizableViewsPreserveBackingStoreSemantics)
{
    auto store = v8::ArrayBuffer::NewResizableBackingStore(8, 16);
    ASSERT_TRUE(store);
    EXPECT_TRUE(store->IsResizableByUserJavaScript());
    EXPECT_EQ(store->MaxByteLength(), 16u);
    auto buffer = v8::ArrayBuffer::New(isolate(), std::move(store));
    ASSERT_FALSE(buffer.IsEmpty());
    expose("bytes", buffer);
    auto view = v8::Uint16Array::New(buffer, 2, 3);
    ASSERT_FALSE(view.IsEmpty());
    EXPECT_EQ(view->GetContents({}).data(), static_cast<uint8_t*>(buffer->Data()) + 2);
    eval("bytes.resize(3)");
    EXPECT_EQ(view->ByteOffset(), 2u);
    EXPECT_EQ(view->Length(), 0u);
    EXPECT_TRUE(view->GetContents({}).empty());
    eval("bytes.resize(10)");
    EXPECT_EQ(view->Length(), 3u);
    EXPECT_EQ(view->ByteLength(), 6u);
    EXPECT_EQ(buffer->ByteLength(), 10u);
    auto key = v8::Object::New(isolate());
    buffer->SetDetachKey(key);
    collectV8WeakObjects(isolate());
    EXPECT_TRUE(eval("try { bytes.transfer(); false } catch(e) { e instanceof TypeError }")->BooleanValue(isolate()));
    EXPECT_TRUE(eval("try { bytes.transferToFixedLength(); false } catch(e) { e instanceof TypeError }")->BooleanValue(isolate()));
    {
        v8::TryCatch caught(isolate());
        EXPECT_TRUE(buffer->Detach(v8::Object::New(isolate())).IsNothing());
        EXPECT_TRUE(caught.HasCaught());
    }
    EXPECT_FALSE(buffer->WasDetached());
    EXPECT_TRUE(buffer->Detach(key).FromJust());
    EXPECT_TRUE(buffer->WasDetached());
    EXPECT_EQ(buffer->ByteLength(), 0u);
    EXPECT_EQ(buffer->MaxByteLength(), 16u);
    EXPECT_EQ(buffer->GetBackingStore()->MaxByteLength(), 0u);
    EXPECT_EQ(view->ByteOffset(), 0u);
    EXPECT_TRUE(v8::DataView::New(buffer, 0, 0).IsEmpty());
}

TEST_F(V8CompatSafety, BackingStoreAllocationFailureAndLegacyOwnership)
{
    using Init = v8::BackingStoreInitializationMode;
    using Failure = v8::BackingStoreOnFailureMode;
    size_t tooLarge = v8::ArrayBuffer::kMaxByteLength + 1;
    EXPECT_TRUE(v8::ArrayBuffer::MaybeNew(isolate(), tooLarge).IsEmpty());
    EXPECT_FALSE(v8::ArrayBuffer::NewBackingStore(isolate(), tooLarge, Init::kUninitialized, Failure::kReturnNull));
    EXPECT_FALSE(v8::ArrayBuffer::NewResizableBackingStore(2, 1));
    auto store = v8::ArrayBuffer::NewBackingStore(isolate(), 4, Init::kUninitialized);
    ASSERT_TRUE(store);
    std::memset(store->Data(), 42, 4);
    store = v8::BackingStore::Reallocate(isolate(), std::move(store), 8);
    ASSERT_TRUE(store);
    EXPECT_EQ(static_cast<uint8_t*>(store->Data())[3], 42);
    EXPECT_EQ(static_cast<uint8_t*>(store->Data())[4], 0);
    auto buffer = v8::ArrayBuffer::New(isolate(), std::move(store));
    EXPECT_FALSE(buffer->IsExternal());
    auto contents = buffer->Externalize();
    EXPECT_TRUE(buffer->IsExternal());
    EXPECT_EQ(contents.AllocationBase(), buffer->Data());
    EXPECT_EQ(contents.AllocationLength(), 8u);
    buffer->Detach();
    collectV8WeakObjects(isolate());
    EXPECT_EQ(static_cast<uint8_t*>(contents.Data())[0], 42);
    contents.Deleter()(contents.Data(), contents.ByteLength(), contents.DeleterData());
}

#if defined(ENABLE_THREADING)
#if defined(__GNUC__)
__attribute__((noinline))
#endif
static void
retainSharedBytes(v8::Isolate* isolate, const std::shared_ptr<int>& releases)
{
    v8::HandleScope handles(isolate);
    auto store = v8::SharedArrayBuffer::NewBackingStore(
        new uint8_t[8](), 8,
        [](void* data, size_t, void* owner) {
            std::unique_ptr<std::shared_ptr<int>> count(static_cast<std::shared_ptr<int>*>(owner));
            ++**count;
            delete[] static_cast<uint8_t*>(data);
        },
        new std::shared_ptr<int>(releases));
    auto buffer = v8::SharedArrayBuffer::New(isolate, std::move(store));
    ASSERT_FALSE(buffer.IsEmpty());
    auto view = v8::Uint8Array::New(buffer, 0, 8);
    collectV8WeakObjects(isolate);
    EXPECT_EQ(*releases, 0);
    EXPECT_EQ(view->GetContents({}).size(), 8u);
}

TEST_F(V8CompatSafety, SharedBufferReleasesExternalOwnerOnce)
{
    auto releases = std::make_shared<int>(0);
    retainSharedBytes(isolate(), releases);
    collectV8WeakObjects(isolate());
    EXPECT_EQ(*releases, 1);
    collectV8WeakObjects(isolate());
    EXPECT_EQ(*releases, 1);
}
#endif

TEST_F(V8CompatSafety, DefaultArrayBufferAllocatorClearsReusedStorage)
{
    std::unique_ptr<v8::ArrayBuffer::Allocator> allocator(v8::ArrayBuffer::Allocator::NewDefaultAllocator());
    constexpr size_t boundary = 1024 * 1024;
    for (size_t length : { boundary - 1, boundary, boundary + 1 }) {
        v8::Optional<void*> dirty = allocator->AllocateUninitialized(length);
        ASSERT_NE(dirty.value_or(nullptr), nullptr);
        memset(dirty.value(), 0xa5, length);
        allocator->Free(dirty.value(), length);

        v8::Optional<void*> clean = allocator->Allocate(length);
        ASSERT_NE(clean.value_or(nullptr), nullptr);
        auto* bytes = static_cast<unsigned char*>(clean.value());
        EXPECT_TRUE(std::all_of(bytes, bytes + length, [](unsigned char value) { return value == 0; }));
        bytes[0] = 1;
        bytes[length - 1] = 2;
        EXPECT_EQ(bytes[0], 1);
        EXPECT_EQ(bytes[length - 1], 2);
        allocator->Free(clean.value(), length);
    }
}

static size_t v8ArrayBufferAllocationCount(size_t length, size_t minimum)
{
    // Earlier tests can leave a large reusable heap, including unmapped pages.
    // The VM checks the budget before charging the next backing store.
    const size_t capacity = Memory::heapSize() + GC_get_unmapped_bytes();
    const size_t budget = capacity / GC_get_free_space_divisor();
    return std::max(minimum, budget / length + 2);
}

TEST_F(V8CompatSafety, ApiArrayBufferAllocationPressureCollectsDeadStorage)
{
    auto kept = v8::ArrayBuffer::New(isolate(), 16);
    auto backing = kept->GetBackingStore();
    static_cast<unsigned char*>(backing->Data())[0] = 42;
    size_t before = m_allocator->frees;
    const size_t length = 1024 * 1024;
    const size_t count = v8ArrayBufferAllocationCount(length, 64);
    for (size_t i = 0; i < count; ++i) {
        v8::HandleScope handles(isolate());
        auto buffer = v8::ArrayBuffer::New(isolate(), length);
        ASSERT_FALSE(buffer.IsEmpty());
        ASSERT_EQ(buffer->ByteLength(), length);
    }
    // No explicit GC: native payload allocations must supply enough pressure.
    EXPECT_GT(m_allocator->frees, before);
    EXPECT_EQ(kept->ByteLength(), 16u);
    EXPECT_EQ(static_cast<unsigned char*>(backing->Data())[0], 42);
}

TEST_F(V8CompatSafety, TransferredArrayBuffersSupplyAllocationPressure)
{
    isolate()->LowMemoryNotification();
    const auto freed = m_allocator->frees;
    const size_t length = 1024 * 1024;
    const size_t count = v8ArrayBufferAllocationCount(length, 24);
    // Cobalt hands ownership of preallocated network data to the isolate.
    // The allocator must receive it back without an explicit collection.
    for (size_t i = 0; i < count; ++i) {
        v8::HandleScope handles(isolate());
        v8::Optional<void*> data = std::calloc(length, 1);
        ASSERT_NE(data.value_or(nullptr), nullptr);
        auto buffer = v8::ArrayBuffer::New(isolate(), data.value(), length,
                                           v8::ArrayBufferCreationMode::kInternalized);
        ASSERT_FALSE(buffer.IsEmpty());
        EXPECT_EQ(buffer->GetContents().Data(), data.value());
    }
    EXPECT_GT(m_allocator->frees, freed);
}

TEST_F(V8CompatSafety, CallbackDataFollowsFunctionAndTemplateLifetime)
{
    auto returnData = [](const v8::FunctionCallbackInfo<v8::Value>& info) {
        info.GetReturnValue().Set(info.Data());
    };
    v8::Global<v8::FunctionTemplate> keptTemplate;
    v8::Global<v8::Function> keptFunction;
    {
        v8::HandleScope handles(isolate());
        keptTemplate.Reset(isolate(), v8::FunctionTemplate::New(isolate(), returnData, str("template")));
        keptFunction.Reset(isolate(), v8::Function::New(context, returnData, str("function")).ToLocalChecked());
    }
    for (bool cycle : { false, true }) {
        size_t before = m_allocator->frees;
        for (size_t i = 0; i < 16; ++i) {
            v8::HandleScope handles(isolate());
            auto data = v8::ArrayBuffer::New(isolate(), 1024);
            if (cycle) {
                auto function = v8::Function::New(context, returnData, data).ToLocalChecked();
                ASSERT_TRUE(data->Set(context, str("self"), function).FromMaybe(false));
            } else {
                v8::FunctionTemplate::New(isolate(), returnData, data);
            }
        }
        collectV8WeakObjects(isolate());
        // Allow for individual conservative stack roots.
        EXPECT_GE(m_allocator->frees - before, 12u);
    }
    auto function = keptTemplate.Get(isolate())->GetFunction(context).ToLocalChecked();
    EXPECT_EQ(text(function->Call(context, context->Global(), 0, nullptr).ToLocalChecked()), "template");
    EXPECT_EQ(text(keptFunction.Get(isolate())->Call(context, context->Global(), 0, nullptr).ToLocalChecked()), "function");
}

#if defined(__GNUC__)
__attribute__((noinline))
#endif
static void
inspectGlobalRetainers(v8::Isolate* isolate, v8::Global<v8::Value>& weak)
{
    v8::Global<v8::Object> owner;
    auto text = [isolate](v8::Local<v8::Value> value) {
        v8::String::Utf8Value name(isolate, value);
        return std::string(*name, name.length());
    };
    {
        v8::HandleScope scope(isolate);
        auto target = v8::Object::New(isolate);
        v8::Global<v8::Object> temporary(isolate, target);
        temporary.AnnotateStrongRetainer("native owner");
        owner = std::move(temporary);
        weak.Reset(isolate, target);
        weak.SetWeak();
    }
    auto* profiler = isolate->GetHeapProfiler();
    auto report = [&](const char* label) {
        auto* snapshot = profiler->TakeHeapSnapshot();
        v8::HandleScope scope(isolate);
        auto id = profiler->GetObjectId(owner.Get(isolate));
        auto* node = snapshot->GetNodeById(id);
        ASSERT_NE(node, nullptr);
        int strongCount = 0;
        int weakCount = 0;
        for (int i = 0; i < snapshot->GetNodesCount(); ++i) {
            auto* root = snapshot->GetNode(i);
            if (root->GetType() != v8::HeapGraphNode::kSynthetic || text(root->GetName()) != "(Global handles)")
                continue;
            for (int j = 0; j < root->GetChildrenCount(); ++j) {
                auto* edge = root->GetChild(j);
                if (edge->GetToNode() != node)
                    continue;
                if (edge->GetType() == v8::HeapGraphEdge::kWeak) {
                    ++weakCount;
                } else {
                    ++strongCount;
                    EXPECT_NE(text(edge->GetName()).find(label), std::string::npos);
                }
            }
        }
        EXPECT_EQ(strongCount, 1);
        EXPECT_EQ(weakCount, 1);
        profiler->DeleteAllHeapSnapshots();
    };
    report("native owner");
    owner.AnnotateStrongRetainer("new owner");
    report("new owner");
    owner.Reset();
}

TEST_F(V8CompatSafety, HeapSnapshotsDistinguishGlobalRetainersFromWeakHandles)
{
    v8::Global<v8::Value> weak;
    // End the frame that inspected the object before testing weak reachability.
    inspectGlobalRetainers(isolate(), weak);
    collectV8WeakObjects(isolate());
    EXPECT_TRUE(weak.IsEmpty());
}

TEST_F(V8CompatSafety, SamplingHeapProfilerPreservesAllocationSitesAndIds)
{
    using Profile = v8::AllocationProfile;
    auto* profiler = isolate()->GetHeapProfiler();
    EXPECT_EQ(nullptr, profiler->GetAllocationProfile());
    auto source = str("function caller(){return createItems()}\n"
                      "function createItems(){let a=[]; for(let n=0;n<100;n++)a.push({n:n});return a}\n"
                      "globalThis.items=caller();");
    v8::ScriptOrigin origin(str("profile.js"));
    auto script = v8::Script::Compile(context, source, &origin).ToLocalChecked();
    ASSERT_TRUE(profiler->StartSamplingHeapProfiler(1, 2));
    EXPECT_FALSE(profiler->StartSamplingHeapProfiler(1, 1));
    ASSERT_FALSE(script->Run(context).IsEmpty());
    std::unique_ptr<Profile> first(profiler->GetAllocationProfile());
    ASSERT_TRUE(first);
    auto child = [&](Profile::Node* parent, const char* name) -> v8::Optional<Profile::Node*> {
        for (auto* node : parent->children) {
            if (text(node->name) == name)
                return node;
        }
        return std::nullopt;
    };
    EXPECT_EQ("(root)", text(first->GetRootNode()->name));
    auto caller = child(first->GetRootNode(), "caller");
    ASSERT_TRUE(caller);
    auto site = child(caller.value(), "createItems");
    ASSERT_TRUE(site);
    EXPECT_EQ("profile.js", text(site.value()->script_name));
    EXPECT_EQ(60, site.value()->start_position);
    EXPECT_EQ(2, site.value()->line_number);
    EXPECT_EQ(21, site.value()->column_number);
    EXPECT_GT(site.value()->script_id, 0);
    auto id = site.value()->node_id;
    auto ids = [id](Profile& profile) {
        std::set<uint64_t> result;
        for (const auto& sample : profile.GetSamples()) {
            if (sample.node_id != id)
                continue;
            EXPECT_GT(sample.size, 0u);
            EXPECT_EQ(1u, sample.count);
            EXPECT_TRUE(result.insert(sample.sample_id).second);
        }
        return result;
    };
    auto before = ids(*first);
    EXPECT_GE(before.size(), 100u);
    size_t hits = 0;
    for (const auto& alloc : site.value()->allocations)
        hits += alloc.count;
    EXPECT_EQ(before.size(), hits);
    eval("globalThis.more = caller()");
    std::unique_ptr<Profile> second(profiler->GetAllocationProfile());
    ASSERT_TRUE(second);
    auto after = ids(*second);
    EXPECT_GT(after.size(), before.size());
    EXPECT_TRUE(std::includes(after.begin(), after.end(), before.begin(), before.end()));
    profiler->StopSamplingHeapProfiler();
    EXPECT_EQ(nullptr, profiler->GetAllocationProfile());
    EXPECT_EQ(before, ids(*first));

    ASSERT_TRUE(profiler->StartSamplingHeapProfiler(1, 0));
    eval("globalThis.large = new Array(16384)");
    std::unique_ptr<Profile> arrays(profiler->GetAllocationProfile());
    ASSERT_TRUE(arrays);
    auto js = child(arrays->GetRootNode(), "(JS)");
    ASSERT_TRUE(js);
    EXPECT_TRUE(js.value()->children.empty());
    const auto& samples = arrays->GetSamples();
    EXPECT_TRUE(std::any_of(samples.begin(), samples.end(), [&](const Profile::Sample& sample) {
        return sample.node_id == js.value()->node_id && sample.size >= 16384 * sizeof(uint32_t);
    }));
    profiler->StopSamplingHeapProfiler();
}

TEST_F(V8CompatSafety, SamplingHeapProfilerTracksCollectionWithoutRootingObjects)
{
    using Profiler = v8::HeapProfiler;
    using Profile = v8::AllocationProfile;
    auto* profiler = isolate()->GetHeapProfiler();
    auto siteCount = [&](Profile& profile) {
        for (auto* node : profile.GetRootNode()->children) {
            if (text(node->name) == "makeObject") {
                EXPECT_TRUE(node->children.empty());
                return std::count_if(profile.GetSamples().begin(), profile.GetSamples().end(),
                                     [node](const Profile::Sample& sample) { return sample.node_id == node->node_id; });
            }
        }
        return std::ptrdiff_t{ 0 };
    };
    eval("function makeObject(i) { return { i }; }");
    for (bool includeDead : { false, true }) {
        auto flags = includeDead ? Profiler::kSamplingIncludeObjectsCollectedByMajorGC : Profiler::kSamplingForceGC;
        ASSERT_TRUE(profiler->StartSamplingHeapProfiler(1, 1, flags));
        eval("globalThis.kept = Array.from({ length: 128 }, (_, i) => makeObject(i)); void 0");
        std::unique_ptr<Profile> first(profiler->GetAllocationProfile());
        ASSERT_TRUE(first);
        auto total = siteCount(*first);
        EXPECT_GE(total, 128);
        eval("delete globalThis.kept");
        collectV8WeakObjects(isolate());
        std::unique_ptr<Profile> second(profiler->GetAllocationProfile());
        ASSERT_TRUE(second);
        if (includeDead)
            EXPECT_EQ(total, siteCount(*second));
        else
            EXPECT_LT(siteCount(*second), total / 4);
        profiler->StopSamplingHeapProfiler();
    }
}

struct ProfileTestStream final : v8::OutputStream {
    int GetChunkSize() override { return 79; }
    WriteResult WriteAsciiChunk(char* bytes, int size) override
    {
        EXPECT_LE(size, GetChunkSize());
        EXPECT_GT(size, 0);
        data.append(bytes, size);
        return stop ? kAbort : kContinue;
    }
    void EndOfStream() override { ++ends; }
    std::string data;
    bool stop = false;
    int ends = 0;
};

TEST_F(V8CompatSafety, HeapSnapshotsLinkLiveAllocationsToTheirCallPaths)
{
    auto* profiler = isolate()->GetHeapProfiler();
    auto old = eval("({before:true})");
    profiler->StartTrackingHeapObjects(true);
    ASSERT_TRUE(profiler->StartSamplingHeapProfiler(1, 1));
    v8::ScriptOrigin origin(str("trace.js"), 2, 3);
    auto source = str("function makeThing(n){return {number:n}}\n"
                      "function addThings(){return [makeThing(7),makeThing(8)]}\n"
                      "globalThis.things=addThings();things[1]");
    auto object = v8::Script::Compile(context, source, &origin).ToLocalChecked()->Run(context).ToLocalChecked();
    auto array = eval("things");
    auto* snapshot = profiler->TakeHeapSnapshot();
    ASSERT_TRUE(snapshot);
    profiler->StopTrackingHeapObjects();
    std::unique_ptr<v8::AllocationProfile> profile(profiler->GetAllocationProfile());
    ASSERT_TRUE(profile);
    EXPECT_FALSE(profile->GetSamples().empty());
    profiler->StopSamplingHeapProfiler();

    ProfileTestStream stream;
    snapshot->Serialize(&stream);
    ASSERT_EQ(1, stream.ends);
    expose("dump", v8::JSON::Parse(context, str(stream.data.c_str())).ToLocalChecked());
    expose("objectId", v8::Integer::NewFromUnsigned(isolate(), profiler->GetObjectId(object)));
    expose("arrayId", v8::Integer::NewFromUnsigned(isolate(), profiler->GetObjectId(array)));
    expose("oldId", v8::Integer::NewFromUnsigned(isolate(), profiler->GetObjectId(old)));
    EXPECT_EQ("true", text(eval(R"(
        const {nodes, strings, trace_tree, trace_function_infos: info, locations} = dump;
        const paths = new Map();
        function visit(tree, parent) {
            for (let i = 0; i < tree.length; i += 5) {
                const id = tree[i], f = 6 * tree[i + 1];
                paths.set(id, {parent, name: strings[info[f+1]], file: strings[info[f+2]],
                    line: info[f+4], column: info[f+5], count: tree[i+2], size: tree[i+3]});
                visit(tree[i+4], id);
            }
        }
        visit(trace_tree, 0);
        function trace(id) {
            for (let i = 0; i < nodes.length; i += 7)
                if (nodes[i+2] === id) return nodes[i+5];
        }
        const site = paths.get(trace(objectId)), caller = paths.get(trace(arrayId));
        info.length === 6 * dump.snapshot.trace_function_count && trace(oldId) === 0 &&
        site.name === 'makeThing' && site.file === 'trace.js' && site.count >= 2 && site.size > 0 &&
        site.line === 3 && site.column === 22 && site.parent === trace(arrayId) &&
        caller.name === 'addThings' && caller.line === 4 && caller.column === 19 &&
        locations.some((v, i) => i % 4 === 0 && nodes[v] === 5 &&
                       locations[i+2] === 2 && locations[i+3] === 21)
    )")));
    profiler->DeleteAllHeapSnapshots();
}

TEST_F(V8CompatSafety, BytecodeEventsReportCodeAndPositionsToTheActiveHandler)
{
    using Event = v8::JitCodeEvent;
    struct Log {
        std::vector<std::string> names;
        int starts = 0;
        int ends = 0;
        int positions = 0;
        bool disable = false;
    } log;
    auto callback = [](const Event* event) {
        auto* isolate = event->isolate;
        v8::Optional<Log*> current = static_cast<Log*>(isolate->GetData(1));
        ASSERT_NE(nullptr, current.value_or(nullptr));
        auto& log = *current.value();
        EXPECT_EQ(Event::BYTE_CODE, event->code_type);
        EXPECT_NE(nullptr, event->code_start);
        EXPECT_GT(event->code_len, 0u);
        if (event->type == Event::CODE_START_LINE_INFO_RECORDING) {
            ++log.starts;
            const_cast<Event*>(event)->user_data = &log;
        } else if (event->type == Event::CODE_ADD_LINE_POS_INFO) {
            EXPECT_EQ(&log, static_cast<void*>(event->user_data));
            EXPECT_LT(event->line_info.offset, event->code_len);
            ++log.positions;
        } else if (event->type == Event::CODE_END_LINE_INFO_RECORDING) {
            EXPECT_EQ(&log, static_cast<void*>(event->user_data));
            ++log.ends;
        } else {
            ASSERT_EQ(Event::CODE_ADDED, event->type);
            std::string name(event->name.str, event->name.len);
            if (name.find("bytecode.js") == std::string::npos)
                return;
            ASSERT_FALSE(event->script.IsEmpty());
            v8::String::Utf8Value file(isolate, event->script->GetScriptName());
            EXPECT_STREQ("bytecode.js", *file);
            log.names.push_back(name);
            if (log.disable)
                isolate->SetJitCodeEventHandler(v8::kJitCodeEventDefault, nullptr);
        }
    };
    isolate()->SetData(1, &log);
    isolate()->SetJitCodeEventHandler(v8::kJitCodeEventDefault, callback);
    v8::ScriptOrigin origin(str("bytecode.js"), 2, 3);
    auto script = v8::Script::Compile(context, str("function increment(n){return n+1} increment(41)"), &origin).ToLocalChecked();
    EXPECT_EQ("42", text(script->Run(context).ToLocalChecked()));
    EXPECT_EQ((std::vector<std::string>{ "Script:~ bytecode.js:3:4", "JS:~increment bytecode.js:3:22" }), log.names);
    EXPECT_GT(log.positions, 0);
    EXPECT_GT(log.starts, 0);
    EXPECT_EQ(log.starts, log.ends);
    log.names.clear();
    log.disable = true;
    isolate()->SetJitCodeEventHandler(v8::kJitCodeEventEnumExisting, callback);
    EXPECT_EQ((std::vector<std::string>{ "Script:~ bytecode.js" }), log.names);
    EXPECT_FALSE(v8::Script::Compile(context, str("1+1"), &origin).IsEmpty());
    EXPECT_EQ(1u, log.names.size());
    isolate()->SetJitCodeEventHandler(v8::kJitCodeEventDefault, nullptr);
    isolate()->SetData(1, nullptr);
}

TEST_F(V8CompatSafety, CodeEventsReportScriptAndLazyBytecodeToLiveHandlers)
{
    struct Listener final : v8::CodeEventHandler {
        explicit Listener(v8::Isolate* isolate)
            : CodeEventHandler(isolate)
            , isolate(isolate)
        {
        }
        void Handle(v8::CodeEvent* event) override
        {
            v8::String::Utf8Value script(isolate, event->GetScriptName());
            if (std::string(*script) != "events.js")
                return;
            v8::String::Utf8Value name(isolate, event->GetFunctionName());
            EXPECT_GT(event->GetCodeSize(), 0u);
            EXPECT_NE(0u, event->GetCodeStartAddress());
            EXPECT_EQ(0u, event->GetPreviousCodeStartAddress());
            EXPECT_STREQ("", event->GetComment());
            std::string type = v8::CodeEvent::GetCodeEventTypeName(event->GetCodeType());
            events.push_back(type + " " + *name + " " + std::to_string(event->GetScriptLine()) + ":" + std::to_string(event->GetScriptColumn()));
            if (stop)
                Disable();
        }
        v8::Isolate* isolate;
        std::vector<std::string> events;
        bool stop = false;
    };
    Listener first(isolate());
    first.Enable();
    first.Enable();
    v8::ScriptOrigin origin(str("events.js"), 2, 3);
    auto script = v8::Script::Compile(context, str("function ceventsAfter(){return 41;}\n"
                                                   "function ceventsLazy(){return ceventsAfter()+1;} ceventsLazy()"),
                                      &origin)
                      .ToLocalChecked();
    ASSERT_EQ(1u, first.events.size());
    EXPECT_EQ("Script  3:4", first.events.front());
    Listener once(isolate());
    once.stop = true;
    once.Enable();
    EXPECT_EQ("42", text(script->Run(context).ToLocalChecked()));
    ASSERT_EQ(3u, first.events.size());
    EXPECT_EQ("Function ceventsLazy 4:21", first.events[1]);
    EXPECT_EQ("Function ceventsAfter 3:25", first.events[2]);
    EXPECT_EQ("42", text(script->Run(context).ToLocalChecked()));
    EXPECT_EQ(3u, first.events.size());
    EXPECT_EQ(1u, once.events.size());
    first.Disable();
    first.Disable();
    Listener replay(isolate());
    replay.Enable();
    EXPECT_NE(replay.events.end(), std::find(replay.events.begin(), replay.events.end(), first.events[1]));
    EXPECT_NE(replay.events.end(), std::find(replay.events.begin(), replay.events.end(), first.events[2]));
    EXPECT_EQ("42", text(eval("ceventsLazy()")));
    EXPECT_EQ(3u, first.events.size());
}

TEST_F(V8CompatSafety, CpuProfilerPreservesCallSitesAndEmbedderStates)
{
    auto* profiler = v8::CpuProfiler::New(isolate());
    profiler->SetSamplingInterval(1000000);
    auto named = profiler->Start(str("named"), v8::kCallerLineNumbers, true);
    auto duplicate = profiler->Start(str("named"));
    EXPECT_EQ(v8::CpuProfilingStatus::kStarted, named.status);
    EXPECT_EQ(v8::CpuProfilingStatus::kAlreadyStarted, duplicate.status);
    EXPECT_EQ(named.id, duplicate.id);
    EXPECT_EQ(nullptr, profiler->StopProfiling(str("missing")));
    EXPECT_EQ(nullptr, profiler->Stop(0));
    auto unnamed = profiler->Start(v8::CpuProfilingOptions{});
    EXPECT_NE(named.id, unnamed.id);
    expose("sample", v8::Function::New(context, [](const v8::FunctionCallbackInfo<v8::Value>& args) {
                         auto* isolate = args.GetIsolate();
                         {
                             v8::EmbedderStateScope scope(isolate, isolate->GetCurrentContext(), static_cast<v8::EmbedderStateTag>(17));
                             v8::CpuProfiler::CollectSample(isolate, 1234);
                         }
                         v8::CpuProfiler::CollectSample(isolate);
                     }).ToLocalChecked());
    {
        v8::EmbedderStateScope scope(isolate(), context, v8::EmbedderStateTag::OTHER);
        eval("function outer(){inner()}\nfunction inner(){sample()}\nouter();\nouter();\n//# sourceURL=한글.js");
    }
    auto* aggregate = profiler->Stop(unnamed.id);
    ASSERT_NE(nullptr, aggregate);
    EXPECT_EQ(0, aggregate->GetTitle()->Length());
    auto* profile = profiler->StopProfiling(str("named"));
    ASSERT_NE(nullptr, profile);
    EXPECT_EQ(nullptr, profiler->Stop(named.id));
    EXPECT_EQ("named", text(profile->GetTitle()));
    auto* root = profile->GetTopDownRoot();
    EXPECT_EQ(nullptr, root->GetParent());
    EXPECT_STREQ("(root)", root->GetFunctionNameStr());
    unsigned tagged = 0;
    int64_t last = profile->GetStartTime();
    for (int i = 0; i < profile->GetSamplesCount(); ++i) {
        EXPECT_GE(profile->GetSampleTimestamp(i), last);
        last = profile->GetSampleTimestamp(i);
        auto* leaf = profile->GetSample(i);
        if (leaf->GetSourceType() != v8::CpuProfileNode::kCallback)
            continue;
        EXPECT_EQ(v8::EXTERNAL, profile->GetSampleState(i));
        EXPECT_EQ(tagged % 2 ? 1 : 17, static_cast<int>(profile->GetSampleEmbedderState(i)));
        auto* inner = leaf->GetParent();
        ASSERT_NE(nullptr, inner);
        EXPECT_EQ("inner", text(inner->GetFunctionName()));
        EXPECT_EQ(1, inner->GetLineNumber());
        EXPECT_EQ(15, inner->GetColumnNumber());
        EXPECT_EQ("한글.js", text(inner->GetScriptResourceName()));
        auto* outer = inner->GetParent();
        ASSERT_NE(nullptr, outer);
        EXPECT_STREQ("outer", outer->GetFunctionNameStr());
        EXPECT_EQ(tagged < 2 ? 3 : 4, outer->GetLineNumber());
        EXPECT_EQ(outer->GetScriptId(), inner->GetScriptId());
        ASSERT_NE(nullptr, outer->GetParent());
        EXPECT_EQ(root, outer->GetParent()->GetParent());
        ++tagged;
    }
    EXPECT_EQ(4u, tagged);
    EXPECT_LE(last, profile->GetEndTime());

    ProfileTestStream stream;
    stream.stop = true;
    profile->Serialize(&stream);
    EXPECT_EQ(0, stream.ends);
    EXPECT_EQ(79u, stream.data.size());
    stream.data.clear();
    stream.stop = false;
    profile->Serialize(&stream);
    EXPECT_EQ(1, stream.ends);
    for (unsigned char ch : stream.data)
        ASSERT_LT(ch, 128);
    expose("cpu", v8::JSON::Parse(context, str(stream.data.c_str())).ToLocalChecked());
    EXPECT_EQ("true", text(eval(R"(
        cpu.nodes.filter(n => n.callFrame.functionName === 'outer').length === 2 &&
        cpu.samples.length === cpu.timeDeltas.length && cpu.timeDeltas.every(n => n >= 0) &&
        cpu.samples.every(id => cpu.nodes.some(n => n.id === id)) &&
        cpu.nodes.some(n => n.callFrame.url === '한글.js' && n.callFrame.columnNumber === 14)
    )")));
    profile->Delete();
    stream.data.clear();
    aggregate->Serialize(&stream);
    expose("cpu", v8::JSON::Parse(context, str(stream.data.c_str())).ToLocalChecked());
    EXPECT_EQ("true", text(eval("cpu.nodes.filter(n => n.callFrame.functionName === 'outer').length === 1")));
    aggregate->Delete();
    profiler->Dispose();
}

TEST_F(V8CompatSafety, CpuProfilerSamplesInterpreterLoopsAndStopsItsTimer)
{
    auto* profiler = v8::CpuProfiler::New(isolate());
    profiler->SetSamplingInterval(500);
    profiler->SetUsePreciseSampling(false);
    v8::CpuProfiler::UseDetailedSourcePositionsForProfiling(isolate());
    auto timeline = profiler->Start(v8::CpuProfilingOptions{});
    EXPECT_EQ(v8::CpuProfilingStatus::kStarted, profiler->StartProfiling(str("counts")));
    eval("function hot(end) {\n let sum = 0;\n while (Date.now() < end) {\n"
         " for (let i = 0; i < 10000; ++i) sum += i;\n }\n return sum;\n}\n"
         "hot(Date.now() + 75);\n//# sourceURL=busy.js");
    auto* profile = profiler->Stop(timeline.id);
    ASSERT_NE(nullptr, profile);
    auto* counts = profiler->StopProfiling(v8::String::Empty(isolate()));
    ASSERT_NE(nullptr, counts);
    EXPECT_EQ(0, counts->GetSamplesCount());
    bool found = false;
    for (int i = 0; i < profile->GetSamplesCount(); ++i) {
        auto* sample = profile->GetSample(i);
        if (std::string(sample->GetFunctionNameStr()) != "hot" || !sample->GetHitLineCount())
            continue;
        EXPECT_EQ(v8::JS, profile->GetSampleState(i));
        EXPECT_EQ(v8::CpuProfileNode::kScript, sample->GetSourceType());
        EXPECT_STREQ("busy.js", sample->GetScriptResourceNameStr());
        EXPECT_EQ(1, sample->GetLineNumber());
        EXPECT_GT(sample->GetHitCount(), 0u);
        std::vector<v8::CpuProfileNode::LineTick> ticks(sample->GetHitLineCount());
        EXPECT_FALSE(sample->GetLineTicks(ticks.data(), static_cast<unsigned>(ticks.size() - 1)));
        EXPECT_TRUE(sample->GetLineTicks(ticks.data(), static_cast<unsigned>(ticks.size())));
        for (const auto& tick : ticks) {
            EXPECT_GT(tick.hit_count, 0u);
            EXPECT_GT(tick.line, 0);
        }
        found = true;
        break;
    }
    EXPECT_TRUE(found);
    counts->Delete();
    profile->Delete();
    profiler->Start(str("dispose while recording"), true);
    profiler->Dispose();
    EXPECT_EQ("42", text(eval("6 * 7")));
}

TEST_F(V8CompatSafety, CpuProfilerFiltersContextsAndLimitsRecordedSamples)
{
    struct Limit final : v8::DiscardedSamplesDelegate {
        explicit Limit(std::vector<v8::ProfilerId>& ids)
            : ids(ids)
        {
        }
        void Notify() override { ids.push_back(GetId()); }
        std::vector<v8::ProfilerId>& ids;
    };
    std::vector<v8::ProfilerId> discarded;
    auto* first = v8::CpuProfiler::New(isolate());
    auto* second = v8::CpuProfiler::New(isolate(), v8::kStandardNaming, v8::kEagerLogging);
    first->SetSamplingInterval(1000000);
    second->SetSamplingInterval(1000000);
#if defined(ESCARGOT_V8_COMPAT_COBALT)
    v8::CpuProfilingOptions options(v8::kLeafNodeLineNumbers, 100, 0, context);
    auto filtered = first->Start(options);
    options = {};
#else
    auto filtered = first->Start(v8::CpuProfilingOptions(v8::kLeafNodeLineNumbers, 100, 0, context));
#endif
    auto limited = second->Start(str("limited"), v8::CpuProfilingOptions(v8::kLeafNodeLineNumbers, 2),
                                 std::make_unique<Limit>(discarded));
    auto sample = [](const v8::FunctionCallbackInfo<v8::Value>& args) {
        v8::CpuProfiler::CollectSample(args.GetIsolate());
    };
    {
        auto foreign = v8::Context::New(isolate());
        v8::Context::Scope scope(foreign);
        auto callback = v8::Function::New(foreign, sample).ToLocalChecked();
        ASSERT_TRUE(foreign->Global()->Set(foreign, str("sample"), callback).FromJust());
        ASSERT_FALSE(run("function ignoreMe(){sample()} ignoreMe()", foreign).IsEmpty());
    }
    expose("sample", v8::Function::New(context, sample).ToLocalChecked());
    eval("function keepMe(){sample()} keepMe(); keepMe();");
    auto* profile = second->Stop(limited.id);
    ASSERT_NE(nullptr, profile);
    EXPECT_EQ(2, profile->GetSamplesCount());
    ASSERT_EQ(1u, discarded.size());
    EXPECT_EQ(limited.id, discarded.front());
    profile->Delete();
    second->Dispose();
    profile = first->Stop(filtered.id);
    ASSERT_NE(nullptr, profile);
    ProfileTestStream stream;
    profile->Serialize(&stream);
    EXPECT_NE(std::string::npos, stream.data.find("keepMe"));
    EXPECT_EQ(std::string::npos, stream.data.find("ignoreMe"));
    profile->Delete();
    first->Dispose();
}

TEST_F(V8CompatSafety, HeapQueriesAndIntervalsKeepStableIdsWithoutSavingSnapshots)
{
    struct Picker final : v8::QueryObjectPredicate {
        v8::Local<v8::Object> target;
        bool Filter(v8::Local<v8::Object> value) override { return value == target; }
    } filter;
    struct Stream final : v8::OutputStream {
        int GetChunkSize() override { return 1; }
        WriteResult WriteAsciiChunk(char*, int) override { return kAbort; }
        WriteResult WriteHeapStatsChunk(v8::HeapStatsUpdate* updates, int count) override
        {
            EXPECT_EQ(1, count);
            changes.push_back(*updates);
            return stop ? kAbort : kContinue;
        }
        void EndOfStream() override { ++ends; }
        int ends = 0;
        bool stop = false;
        std::vector<v8::HeapStatsUpdate> changes;
    } stream;
    auto* profiler = isolate()->GetHeapProfiler();
    filter.target = eval("({item: {}})").As<v8::Object>();
    std::vector<v8::Global<v8::Object>> found;
    profiler->QueryObjects(context, &filter, &found);
    ASSERT_EQ(1u, found.size());
    EXPECT_TRUE(found.front().Get(isolate()) == filter.target);
    EXPECT_EQ(0u, profiler->GetObjectId(filter.target));

    profiler->StartTrackingHeapObjects();
    auto id = profiler->GetObjectId(filter.target);
    EXPECT_GT(id, 0u);
    int64_t elapsed = -1;
    auto first = profiler->GetHeapStats(&stream, &elapsed);
    EXPECT_GE(first, id);
    EXPECT_EQ(0, elapsed);
    ASSERT_EQ(1u, stream.changes.size());
    EXPECT_EQ(0u, stream.changes[0].index);
    EXPECT_GT(stream.changes[0].size, 0u);
    EXPECT_EQ(1, stream.ends);

    auto fresh = eval("[{}, {}, {}]");
    auto second = profiler->GetHeapStats(&stream);
    EXPECT_GT(second, first);
    EXPECT_GT(profiler->GetObjectId(fresh), first);
    EXPECT_EQ(1u, stream.changes.back().index);
    EXPECT_GE(stream.changes.back().count, 4u);
    EXPECT_EQ(2, stream.ends);

    auto last = v8::Object::New(isolate());
    stream.stop = true;
    elapsed = -1;
    profiler->GetHeapStats(&stream, &elapsed);
    EXPECT_GT(profiler->GetObjectId(last), second);
    EXPECT_EQ(2, stream.ends);
    EXPECT_EQ(-1, elapsed);
    profiler->StopTrackingHeapObjects();
    EXPECT_EQ(id, profiler->GetObjectId(filter.target));
    EXPECT_EQ(0, profiler->GetSnapshotCount());
}

TEST_F(V8CompatSafety, HeapSnapshotOptionsControlCollectionAndExposeInternalFields)
{
    struct Control final : v8::ActivityControl, v8::HeapProfiler::ObjectNameResolver {
        explicit Control(v8::HeapProfiler* profiler)
            : profiler(profiler)
        {
        }
        ControlOption ReportProgressValue(uint32_t done, uint32_t total) override
        {
            EXPECT_TRUE(profiler->IsTakingSnapshot());
            EXPECT_LE(done, total);
            finished = done == total;
            return stop ? kAbort : kContinue;
        }
        const char* GetName(v8::Local<v8::Object> global) override
        {
            EXPECT_FALSE(global.IsEmpty());
            return profiler->CopyNameForHeapSnapshot("fixture");
        }
        v8::HeapProfiler* profiler;
        bool stop = true;
        bool finished = false;
    } control(isolate()->GetHeapProfiler());
    auto* profiler = control.profiler;
    auto shape = v8::ObjectTemplate::New(isolate());
    shape->SetInternalFieldCount(1);
    auto box = shape->NewInstance(context).ToLocalChecked();
    {
        v8::HandleScope handles(isolate());
        box->SetInternalField(0, eval("({answer: 42})"));
    }

    EXPECT_EQ(nullptr, profiler->TakeHeapSnapshot(&control));
    EXPECT_FALSE(profiler->IsTakingSnapshot());
    EXPECT_EQ(0, profiler->GetSnapshotCount());
    control.stop = false;
    v8::HeapProfiler::HeapSnapshotOptions options;
    options.control = &control;
    options.global_object_name_resolver = &control;
    options.numerics_mode = v8::HeapProfiler::NumericsMode::kExposeNumericValues;
    auto* snapshot = profiler->TakeHeapSnapshot(options);
    ASSERT_NE(nullptr, snapshot);
    EXPECT_TRUE(control.finished);
    EXPECT_FALSE(profiler->IsTakingSnapshot());
    auto child = box->GetInternalField(0).As<v8::Value>();
    auto* node = snapshot->GetNodeById(profiler->GetObjectId(child));
    ASSERT_NE(nullptr, node);
    bool found = false;
    for (int i = 0; i < node->GetChildrenCount(); ++i) {
        auto* edge = node->GetChild(i);
        if (text(edge->GetName()) != "answer")
            continue;
        auto* number = edge->GetToNode();
        EXPECT_EQ(v8::HeapGraphNode::kHeapNumber, number->GetType());
        ASSERT_EQ(1, number->GetChildrenCount());
        EXPECT_EQ("42", text(number->GetChild(0)->GetToNode()->GetName()));
        found = true;
    }
    EXPECT_TRUE(found);
    bool labelled = false;
    for (int i = 0; i < snapshot->GetNodesCount(); ++i) {
        if (text(snapshot->GetNode(i)->GetName()).find("fixture") != std::string::npos)
            labelled = true;
    }
    EXPECT_TRUE(labelled);
}

TEST_F(V8CompatSafety, HeapGraphsMergeWrappersAndExpireNativeOnlyIds)
{
    using Graph = v8::EmbedderGraph;
    struct Native final : Graph::Node {
        Native(void* address, Graph::Node* wrapper)
            : address(address)
            , wrapper(wrapper ? v8::Optional<Graph::Node*>(wrapper) : std::nullopt)
        {
        }
        const char* Name() override { return wrapper ? "wrapper" : "root"; }
        const char* NamePrefix() override { return "native"; }
        size_t SizeInBytes() override { return 40; }
        bool IsRootNode() override { return !wrapper; }
        void* GetNativeObject() override { return address; }
        Graph::Node* WrapperNode() override { return wrapper.value_or(nullptr); }
        void* address;
        v8::Optional<Graph::Node*> wrapper;
    };
    struct State {
        v8::Local<v8::Value> object;
        int root = 0;
        int wrapped = 0;
    } state;
    auto shape = v8::ObjectTemplate::New(isolate());
    shape->SetInternalFieldCount(1);
    state.object = shape->NewInstance(context).ToLocalChecked();
    state.object.As<v8::Object>()->SetAlignedPointerInInternalField(0, &state.wrapped);
    auto build = +[](v8::Isolate*, Graph* graph, void* data) {
        auto& state = *static_cast<State*>(data);
        auto* root = graph->AddNode(std::make_unique<Native>(&state.root, nullptr));
        auto* child = graph->AddNode(std::make_unique<Native>(&state.wrapped, graph->V8Node(state.object)));
        graph->AddEdge(root, child, "item");
        graph->AddEdge(child, root);
        graph->AddNativeSize(45);
    };
    auto* profiler = isolate()->GetHeapProfiler();
    profiler->AddBuildEmbedderGraphCallback(build, &state);
    auto* first = profiler->TakeHeapSnapshot();
    auto root = profiler->GetObjectId(&state.root);
    auto wrapped = profiler->GetObjectId(&state.wrapped);
    auto* again = profiler->TakeHeapSnapshot();
    profiler->RemoveBuildEmbedderGraphCallback(build, &state);
    EXPECT_EQ(profiler->GetObjectId(state.object), wrapped);
    EXPECT_EQ(profiler->GetObjectId(&state.root), root);
    auto* owner = first->GetNodeById(root);
    auto* child = again->GetNodeById(wrapped);
    ASSERT_NE(nullptr, owner);
    ASSERT_NE(nullptr, child);
    EXPECT_EQ(v8::HeapGraphNode::kNative, child->GetType());
    EXPECT_EQ("native wrapper", text(child->GetName()));
    EXPECT_GT(child->GetShallowSize(), 40u);
    ASSERT_EQ(1, owner->GetChildrenCount());
    EXPECT_EQ(wrapped, owner->GetChild(0)->GetToNode()->GetId());
    EXPECT_EQ("item", text(owner->GetChild(0)->GetName()));
    EXPECT_TRUE(profiler->FindObjectById(root).IsEmpty());
    EXPECT_TRUE(profiler->FindObjectById(wrapped) == state.object);

    profiler->TakeHeapSnapshot();
    EXPECT_EQ(0u, profiler->GetObjectId(&state.root));
    EXPECT_EQ(wrapped, profiler->GetObjectId(&state.wrapped));
    profiler->SetGetDetachednessCallback([](v8::Isolate*, const v8::Local<v8::Value>& value, uint16_t, void* data) {
        using Status = Graph::Node::Detachedness;
        return value == static_cast<State*>(data)->object ? Status::kDetached : Status::kAttached;
    },
                                         &state);
    auto detached = profiler->GetDetachedJSWrapperObjects();
    profiler->SetGetDetachednessCallback(nullptr, nullptr);
    ASSERT_EQ(1u, detached.size());
    EXPECT_TRUE(detached[0] == state.object);
}

TEST_F(V8CompatSafety, HeapSnapshotsKeepEdgesWithoutInvokingUserCode)
{
    auto* profiler = isolate()->GetHeapProfiler();
    auto root = eval(R"(
        let hits = 0;
        const marker = { get fail() { ++hits; throw Error(); } };
        marker.self = marker;
        marker.items = [, marker, '한글'];
        marker.proxy = new Proxy({}, {
            getPrototypeOf() { ++hits; throw Error(); },
            ownKeys() { ++hits; throw Error(); }
        });
        globalThis.snapshotMarker = marker;
        marker
    )");
    EXPECT_EQ(0, profiler->GetSnapshotCount());
    auto* snapshot = profiler->TakeHeapSnapshot();
    ASSERT_NE(nullptr, snapshot);
    auto id = profiler->GetObjectId(root);
    ASSERT_NE(v8::HeapProfiler::kUnknownObjectId, id);
    EXPECT_TRUE(profiler->FindObjectById(id) == root);
    auto* node = snapshot->GetNodeById(id);
    ASSERT_NE(nullptr, node);
    EXPECT_EQ(v8::HeapGraphNode::kObject, node->GetType());
    EXPECT_GT(node->GetShallowSize(), 0u);
    bool cycle = false;
    for (int i = 0; i < node->GetChildrenCount(); ++i) {
        auto* edge = node->GetChild(i);
        EXPECT_EQ(node, edge->GetFromNode());
        if (text(edge->GetName()) == "self")
            cycle = edge->GetToNode() == node;
    }
    EXPECT_TRUE(cycle);
    EXPECT_EQ("0", text(eval("hits")));

    ProfileTestStream stream;
    stream.stop = true;
    snapshot->Serialize(&stream);
    EXPECT_EQ(0, stream.ends);
    EXPECT_EQ(79u, stream.data.size());
    stream.data.clear();
    stream.stop = false;
    snapshot->Serialize(&stream);
    EXPECT_EQ(1, stream.ends);
    for (unsigned char ch : stream.data)
        ASSERT_LT(ch, 128);
    auto json = v8::JSON::Parse(context, str(stream.data.c_str())).ToLocalChecked();
    expose("dump", json);
    EXPECT_EQ("true", text(eval(R"(
        const meta = dump.snapshot.meta;
        const width = meta.node_fields.length;
        dump.strings.includes("snapshotMarker") && dump.strings.includes("한글") &&
        dump.nodes.length === width * dump.snapshot.node_count &&
        dump.edges.length === meta.edge_fields.length * dump.snapshot.edge_count &&
        dump.edges.every((item, i) => i % 3 !== 2 || (item % width === 0 && item < dump.nodes.length))
    )")));
    auto* next = profiler->TakeHeapSnapshot();
    EXPECT_EQ(id, profiler->GetObjectId(root));
    EXPECT_EQ(2, profiler->GetSnapshotCount());
    const_cast<v8::HeapSnapshot*>(snapshot)->Delete();
    EXPECT_EQ(next, profiler->GetHeapSnapshot(0));
    profiler->DeleteAllHeapSnapshots();
    profiler->ClearObjectIds();
    EXPECT_EQ(0, profiler->GetSnapshotCount());
    EXPECT_EQ(v8::HeapProfiler::kUnknownObjectId, profiler->GetObjectId(root));
}

TEST_F(V8CompatSafety, MeasureMemoryFollowsCapturesAndAppliesSecurityTokens)
{
    auto* instance = isolate();
    auto other = v8::Context::New(instance);
    auto hidden = v8::Context::New(instance);
    other->SetSecurityToken(context->GetSecurityToken());
    auto resolver = v8::Promise::Resolver::New(context).ToLocalChecked();
    auto promise = resolver->GetPromise();
    eval("var hits = 0; var keep = (() => {const data = new ArrayBuffer(1024*1024);"
         "const view = new Uint8Array(data); return { get data() { ++hits; return data }, view() { return view } } })()");
    {
        v8::Context::Scope scope(hidden);
        ASSERT_FALSE(run("var privateData = new ArrayBuffer(4*1024*1024)", hidden).IsEmpty());
    }
    instance->SetMicrotasksPolicy(v8::MicrotasksPolicy::kExplicit);
    ASSERT_TRUE(instance->MeasureMemory(v8::MeasureMemoryDelegate::Default(instance, context, resolver, v8::MeasureMemoryMode::kDetailed),
                                        v8::MeasureMemoryExecution::kEager));
    EXPECT_EQ(promise->State(), v8::Promise::kPending);
    instance->PerformMicrotaskCheckpoint();
    ASSERT_EQ(promise->State(), v8::Promise::kFulfilled);
    expose("report", promise->Result());
    EXPECT_TRUE(eval("hits === 0 && report.other.length === 1 && report.current.jsMemoryEstimate >= 1024*1024")->IsTrue());
    EXPECT_TRUE(eval("report.current.jsMemoryEstimate < 2*1024*1024 && report.total.jsMemoryEstimate === "
                     "report.current.jsMemoryEstimate + report.other[0].jsMemoryEstimate")
                    ->IsTrue());
    EXPECT_TRUE(eval("report.total.jsMemoryRange[0] === report.total.jsMemoryEstimate && "
                     "report.total.jsMemoryRange[1] >= report.total.jsMemoryEstimate")
                    ->IsTrue());
    instance->SetMicrotasksPolicy(v8::MicrotasksPolicy::kAuto);
}

TEST_F(V8CompatSafety, LazyMemoryMeasurementWaitsForCollection)
{
    struct Delegate final : v8::MeasureMemoryDelegate {
        explicit Delegate(bool& done)
            : done(done)
        {
        }
        bool ShouldMeasure(v8::Local<v8::Context>) override { return true; }
        void MeasurementComplete(Result result) override
        {
            EXPECT_EQ(result.contexts.size(), 1u);
            ASSERT_EQ(result.sizes_in_bytes.size(), 1u);
            EXPECT_GT(result.sizes_in_bytes[0], 0u);
            done = true;
        }
        bool& done;
    };
    bool done = false;
    ASSERT_TRUE(isolate()->MeasureMemory(std::make_unique<Delegate>(done), v8::MeasureMemoryExecution::kLazy));
    isolate()->PerformMicrotaskCheckpoint();
    EXPECT_FALSE(done);
    isolate()->LowMemoryNotification();
    isolate()->PerformMicrotaskCheckpoint();
    EXPECT_TRUE(done);
}

static v8::Local<v8::Value> evalNested(v8::Local<v8::Context> target, const char* source)
{
    auto text = v8::String::NewFromUtf8(target->GetIsolate(), source).ToLocalChecked();
    return v8::Script::Compile(target, text).ToLocalChecked()->Run(target).ToLocalChecked();
}

TEST_F(V8CompatSafety, InterceptorsDistinguishAbsenceFromUndefinedAndFailure)
{
    auto shape = v8::ObjectTemplate::New(isolate());
    auto getter = [](v8::Local<v8::Name> name, const v8::PropertyCallbackInfo<v8::Value>& info) {
        if (name->StrictEquals(v8::String::NewFromUtf8Literal(info.GetIsolate(), "masked")))
            return v8::Intercepted::kYes;
        return v8::Intercepted::kNo;
    };
    auto query = [](v8::Local<v8::Name>, const v8::PropertyCallbackInfo<v8::Integer>&) {
        return v8::Intercepted::kNo;
    };
    auto setter = [](uint32_t index, v8::Local<v8::Value>, const v8::PropertyCallbackInfo<void>& info) {
        if (index > 1)
            return v8::Intercepted::kNo;
        if (index == 1)
            info.GetReturnValue().SetFalse();
        return v8::Intercepted::kYes;
    };
    shape->SetHandler(v8::NamedPropertyHandlerConfiguration(getter, nullptr, query));
    shape->SetHandler(v8::IndexedPropertyHandlerConfiguration(nullptr, setter));
    context->Global()->Set(context, str("intercepted"), shape->NewInstance(context).ToLocalChecked()).Check();
    EXPECT_TRUE(eval("!('masked' in intercepted) && !Object.hasOwn(intercepted, 'masked')")->IsTrue());
    EXPECT_TRUE(eval("Object.setPrototypeOf(intercepted,{masked:1, next:2});"
                     "intercepted.masked === undefined && intercepted.next === 2")
                    ->IsTrue());
    EXPECT_TRUE(eval("Reflect.set(intercepted,0,9) && intercepted[0] === undefined")->IsTrue());
    EXPECT_TRUE(eval("!Reflect.set(intercepted,1,9) && intercepted[1] === undefined")->IsTrue());
    EXPECT_TRUE(eval("Reflect.set(intercepted,2,9) && intercepted[2] === 9")->IsTrue());
}

TEST_F(V8CompatSafety, InterceptedKeysPreserveOrderAndQueryOnlyWhenFiltering)
{
    static int queries;
    auto shape = v8::ObjectTemplate::New(isolate());
    shape->Set(str("stored"), v8::Integer::New(isolate(), 12));
    auto getter = [](v8::Local<v8::Name> key, const v8::PropertyCallbackInfo<v8::Value>& info) {
        if (!key->StrictEquals(v8::String::NewFromUtf8Literal(info.GetIsolate(), "virtual")))
            return v8::Intercepted::kNo;
        info.GetReturnValue().Set(info.This() == info.HolderV2() ? 33 : 44);
        return v8::Intercepted::kYes;
    };
    auto query = [](v8::Local<v8::Name> key, const v8::PropertyCallbackInfo<v8::Integer>& info) {
        ++queries;
        bool hidden = key->StrictEquals(v8::String::NewFromUtf8Literal(info.GetIsolate(), "hidden"));
        info.GetReturnValue().Set(int32_t(hidden ? v8::DontEnum : v8::None));
        return v8::Intercepted::kYes;
    };
    auto names = [](const v8::PropertyCallbackInfo<v8::Array>& info) {
        auto* i = info.GetIsolate();
        auto key = v8::String::NewFromUtf8Literal(i, "virtual");
        v8::Local<v8::Value> keys[] = { key, v8::String::NewFromUtf8Literal(i, "hidden"), key };
        info.GetReturnValue().Set(v8::Array::New(i, keys, 3));
    };
    auto indices = [](const v8::PropertyCallbackInfo<v8::Array>& info) {
        auto* i = info.GetIsolate();
        v8::Local<v8::Value> keys[] = { v8::Integer::New(i, 42), v8::Integer::New(i, 3) };
        info.GetReturnValue().Set(v8::Array::New(i, keys, 2));
    };
    shape->SetHandler(v8::NamedPropertyHandlerConfiguration(getter, nullptr, query, nullptr, names));
    shape->SetHandler(v8::IndexedPropertyHandlerConfiguration(nullptr, nullptr, nullptr, nullptr, indices));
    auto target = shape->NewInstance(context).ToLocalChecked();
    expose("target", target);
    queries = 0;
    EXPECT_EQ(text(eval("Reflect.ownKeys(target).join()")), "42,3,stored,virtual,hidden");
    EXPECT_EQ(queries, 0);
    EXPECT_EQ(text(eval("Object.keys(target).join()")), "42,3,stored,virtual");
    EXPECT_EQ(queries, 3);
    EXPECT_TRUE(eval("target.virtual === 33 && Object.create(target).virtual === 44")->IsTrue());
    expose("keys", target->GetOwnPropertyNames(context).ToLocalChecked());
    EXPECT_TRUE(eval("keys[0] === 42 && keys.join() === '42,3,stored,virtual'")->IsTrue());
}

TEST_F(V8CompatSafety, DeclinedInterceptorsPreserveOrdinaryAndVirtualAttributes)
{
    static std::string calls;
    auto shape = v8::ObjectTemplate::New(isolate());
    auto query = [](v8::Local<v8::Name> name, const v8::PropertyCallbackInfo<v8::Integer>& info) {
        calls += 'q';
        if (name->StrictEquals(v8::String::NewFromUtf8Literal(info.GetIsolate(), "plain")))
            return v8::Intercepted::kNo;
        info.GetReturnValue().Set(int32_t(v8::ReadOnly));
        return v8::Intercepted::kYes;
    };
    auto setter = [](v8::Local<v8::Name>, v8::Local<v8::Value>, const v8::PropertyCallbackInfo<void>&) {
        calls += 's';
        return v8::Intercepted::kNo;
    };
    shape->SetHandler(v8::NamedPropertyHandlerConfiguration(nullptr, setter, query));
    context->Global()->Set(context, str("target"), shape->NewInstance(context).ToLocalChecked()).Check();
    calls.clear();
    EXPECT_TRUE(eval("Reflect.set(target,'plain',7) && target.plain === 7")->IsTrue());
    EXPECT_EQ("sqq", calls);
    calls.clear();
    EXPECT_TRUE(eval("Reflect.set(target,'plain',8) && target.plain === 8")->IsTrue());
    EXPECT_EQ("s", calls);
    EXPECT_TRUE(eval("!Reflect.set(target,'virtual',8) && Reflect.defineProperty(target,'virtual',{value:4}) && "
                     "Object.keys(target).join(',') === 'plain,virtual' && Object.getOwnPropertyDescriptor(target,'virtual').value === 4 && "
                     "Reflect.deleteProperty(target,'virtual') && target.virtual === undefined")
                    ->IsTrue());
}

TEST_F(V8CompatSafety, AbortPolicySeesOnlyExceptionsEscapingJavaScript)
{
    int count = 0;
    isolate()->SetData(0, &count);
    isolate()->SetAbortOnUncaughtExceptionCallback([](v8::Isolate* isolate) {
        ++*static_cast<int*>(isolate->GetData(0));
        return false;
    });
    v8::V8::SetFlagsFromString("--abort-on-uncaught-exception");
    {
        v8::TryCatch caught(isolate());
        EXPECT_FALSE(run("try { throw 1 } catch (e) {}", context).IsEmpty());
        EXPECT_EQ(count, 0);
        EXPECT_TRUE(run("throw 2", context).IsEmpty());
        EXPECT_TRUE(caught.HasCaught());
        EXPECT_EQ(count, 1);
        caught.Reset();
        EXPECT_TRUE(run("function (", context).IsEmpty());
        EXPECT_TRUE(caught.HasCaught());
        EXPECT_EQ(count, 2);
    }
    v8::V8::SetFlagsFromString("--no-abort-on-uncaught-exception");
    isolate()->SetAbortOnUncaughtExceptionCallback(nullptr);
    isolate()->SetData(0, nullptr);
}

TEST_F(V8CompatSafety, FatalApiCallbackMarksOnlyTheEnteredIsolateDead)
{
    v8::Isolate::CreateParams params;
    params.fatal_error_callback = [](const char* location, const char* message) {
        EXPECT_STREQ(location, "v8::ToLocalChecked");
        EXPECT_STREQ(message, "Empty MaybeLocal");
        auto* isolate = v8::Isolate::GetCurrent();
        EXPECT_FALSE(isolate->IsDead());
        ++*static_cast<int*>(isolate->GetData(0));
    };
    std::unique_ptr<v8::Isolate, DisposeIsolate> other(v8::Isolate::New(params));
    int count = 0;
    {
        v8::Isolate::Scope entered(other.get());
        other->SetData(0, &count);
        EXPECT_TRUE(v8::MaybeLocal<v8::Value>().ToLocalChecked().IsEmpty());
        EXPECT_EQ(count, 1);
        EXPECT_TRUE(other->IsDead());
    }
    EXPECT_FALSE(isolate()->IsDead());
}

TEST_F(V8CompatSafety, ExceptionPropagationPreservesOriginalAndIdentifiesCallback)
{
    auto base = v8::FunctionTemplate::New(isolate());
    auto child = v8::FunctionTemplate::New(isolate());
    child->Inherit(base);
    auto method = v8::FunctionTemplate::New(isolate(), [](const v8::FunctionCallbackInfo<v8::Value>& info) {
        auto* owner = info.GetIsolate();
        auto message = v8::String::NewFromUtf8Literal(owner, "original");
        owner->ThrowException(info.Length() ? message.As<v8::Value>() : v8::Exception::Error(message));
    });
    method->SetClassName(str("read"));
    method->SetInterfaceName(str("Host"));
    method->SetExceptionContext(v8::ExceptionContext::kOperation);
    child->InstanceTemplate()->Set(str("operation"), method);
    auto instance = child->InstanceTemplate()->NewInstance(context).ToLocalChecked();
    EXPECT_TRUE(base->HasInstance(instance));
    EXPECT_FALSE(base->IsLeafTemplateForApiObject(instance));
    EXPECT_TRUE(child->IsLeafTemplateForApiObject(instance));
    context->Global()->Set(context, str("host"), instance).Check();

    int calls = 0;
    isolate()->SetData(0, &calls);
    isolate()->SetExceptionPropagationCallback([](v8::ExceptionPropagationMessage message) {
        auto* owner = message.GetIsolate();
        ++*static_cast<int*>(owner->GetData(0));
        EXPECT_EQ(message.GetExceptionContext(), v8::ExceptionContext::kOperation);
        EXPECT_TRUE(message.GetException()->IsNativeError());
        EXPECT_TRUE(message.GetInterfaceName()->StrictEquals(v8::String::NewFromUtf8Literal(owner, "Host")));
        EXPECT_TRUE(message.GetPropertyName()->StrictEquals(v8::String::NewFromUtf8Literal(owner, "read")));
        owner->ThrowException(v8::String::NewFromUtf8Literal(owner, "ignored"));
    });
    EXPECT_EQ(text(eval("try{host.operation()}catch(e){e.message}")), "original");
    EXPECT_EQ(text(eval("try{host.operation(1)}catch(e){e}")), "original");
    EXPECT_EQ(calls, 1);
    isolate()->SetExceptionPropagationCallback(nullptr);
    isolate()->SetData(0, nullptr);
}

TEST_F(V8CompatSafety, StackGuardFollowsNestedIsolateScopes)
{
    uintptr_t here = reinterpret_cast<uintptr_t>(&here);
    auto guard = [here](size_t kb) {
#if defined(STACK_GROWS_UP)
        return here + kb * 1024;
#else
        return here - kb * 1024;
#endif
    };
    const char* recursive = "(()=>{let n=0; function f(){n++;return 1+f()} try{f()}catch(e){if(e instanceof RangeError)return n}return 0})()";
    isolate()->SetStackLimit(guard(768));
    int first = eval(recursive)->Int32Value(context).FromJust();
    EXPECT_GT(first, 0);
    v8::Isolate::CreateParams params;
    params.constraints.set_stack_limit(reinterpret_cast<uint32_t*>(guard(448)));
    std::unique_ptr<v8::Isolate, DisposeIsolate> nested(v8::Isolate::New(params));
    {
        v8::Isolate::Scope scope(nested.get());
        v8::HandleScope handles(nested.get());
        auto other = v8::Context::New(nested.get());
        v8::Context::Scope entered(other);
        auto second = evalNested(other, recursive)->Int32Value(other).FromJust();
        EXPECT_GT(second, 0);
        EXPECT_LT(second, first);
        nested->SetStackLimit(guard(768));
        EXPECT_GT(evalNested(other, recursive)->Int32Value(other).FromJust(), second);
        nested->SetStackLimit(guard(448));
    }
    EXPECT_NEAR(eval(recursive)->Int32Value(context).FromJust(), first, first / 10 + 1);
    isolate()->SetStackLimit(0);
}

TEST_F(V8CompatSafety, NearLimitCallbackUsesLiveIsolateStorage)
{
    constexpr size_t mb = 1024 * 1024;
    v8::Isolate::CreateParams params;
    params.constraints.ConfigureDefaultsFromHeapSize(0, 7 * mb);
    params.constraints.set_max_old_generation_size_in_bytes(4 * mb);
    params.constraints.set_max_young_generation_size_in_bytes(3 * mb);
    std::unique_ptr<v8::Isolate, DisposeIsolate> nested(v8::Isolate::New(params));
    v8::Isolate::Scope scope(nested.get());
    v8::HandleScope handles(nested.get());
    auto other = v8::Context::New(nested.get());
    v8::Context::Scope entered(other);
    auto limit = [&]() {
        v8::HeapStatistics stats;
        nested->GetHeapStatistics(&stats);
        return stats.heap_size_limit();
    };
    auto initial = limit();
    int calls = 0;
    auto callback = [](void* data, size_t current, size_t original) {
        ++*static_cast<int*>(data);
        EXPECT_EQ(current, original);
        return current + 64 * mb;
    };
    nested->AddNearHeapLimitCallback(callback, &calls);
    nested->AutomaticallyRestoreInitialHeapLimit(0.95);
    {
        v8::HandleScope inner(nested.get());
        evalNested(other, "globalThis.large = Array.from({length:160},()=>new Array(8192).fill(42));0");
    }
    nested->LowMemoryNotification();
    EXPECT_EQ(calls, 1);
    EXPECT_EQ(limit(), initial + 64 * mb);
    evalNested(other, "large = null");
    nested->LowMemoryNotification();
    EXPECT_EQ(limit(), initial);
    nested->RemoveNearHeapLimitCallback(callback, 8 * mb);
    EXPECT_EQ(limit(), initial);
}

TEST_F(V8CompatSafety, HeapStatisticsReportCurrentCapacity)
{
    // Allocation churn must not be reported as current heap capacity.
    for (size_t i = 0; i < 32; ++i) {
        void* allocation = Escargot::Memory::gcMallocAtomic(1024 * 1024);
        Escargot::Memory::gcFree(allocation);
    }
    v8::HeapStatistics statistics;
    isolate()->GetHeapStatistics(&statistics);
    EXPECT_EQ(statistics.total_heap_size(), Escargot::Memory::heapSize());
    EXPECT_EQ(statistics.used_heap_size(), Escargot::Memory::allocatedHeapSize());
    EXPECT_LE(statistics.used_heap_size(), statistics.total_heap_size());
    EXPECT_LE(statistics.used_heap_size(), statistics.total_physical_size());
    EXPECT_LE(statistics.malloced_memory(), statistics.peak_malloced_memory());
    EXPECT_GT(statistics.malloced_memory(), 0u);
    EXPECT_LT(statistics.total_heap_size(), Escargot::Memory::totalSize());
}

TEST_F(V8CompatSafety, CodeStatisticsTrackInterpreterAllocations)
{
    v8::HeapCodeStatistics stats;
    EXPECT_TRUE(isolate()->GetHeapCodeAndMetadataStatistics(&stats));
    EXPECT_EQ(stats.code_and_metadata_size(), 0u);
    eval("function f(x) { return x+42 } f(1)");
    EXPECT_TRUE(isolate()->GetHeapCodeAndMetadataStatistics(&stats));
    EXPECT_GT(stats.bytecode_and_metadata_size(), 0u);
    EXPECT_EQ(stats.external_script_source_size(), 0u);
}

TEST_F(V8CompatSafety, HeapSpacesAndLiveEmbedderResources)
{
    auto read = [&]() {
        v8::HeapStatistics stats;
        isolate()->GetHeapStatistics(&stats);
        return stats;
    };
    v8::HeapSpaceStatistics space;
    EXPECT_TRUE(isolate()->GetHeapSpaceStatistics(&space, 0));
    EXPECT_FALSE(isolate()->GetHeapSpaceStatistics(&space, isolate()->NumberOfHeapSpaces()));
    EXPECT_EQ(space.space_used_size() + space.space_available_size(), space.space_size());

    auto before = read();
    auto other = v8::Context::New(isolate());
    v8::Global<v8::Context> handle(isolate(), other);
    auto active = read();
    EXPECT_EQ(active.number_of_native_contexts(), before.number_of_native_contexts() + 1);
    EXPECT_GT(active.used_global_handles_size(), before.used_global_handles_size());
    other->DetachGlobal();
    handle.Reset();
    auto detached = read();
    EXPECT_EQ(detached.number_of_detached_contexts(), before.number_of_detached_contexts() + 1);
    EXPECT_EQ(detached.used_global_handles_size(), before.used_global_handles_size());

    auto buffer = v8::ArrayBuffer::New(isolate(), 4096);
    EXPECT_EQ(read().external_memory(), before.external_memory() + 4096);
    buffer->Detach({}).Check();
    EXPECT_EQ(read().external_memory(), before.external_memory());
    isolate()->AdjustAmountOfExternalAllocatedMemory(4096);
    EXPECT_EQ(read().external_memory(), before.external_memory());
    isolate()->AdjustAmountOfExternalAllocatedMemory(-4096);
}

TEST_F(V8CompatSafety, KeepWeakTargetsUntilAnExplicitCheckpoint)
{
    isolate()->SetMicrotasksPolicy(v8::MicrotasksPolicy::kExplicit);
    {
        v8::HandleScope scope(isolate());
        eval("var ref = new WeakRef({})");
    }
    collectV8WeakObjects(isolate());
    EXPECT_TRUE(eval("typeof ref.deref() === 'object'")->IsTrue());
    isolate()->PerformMicrotaskCheckpoint();
    collectV8WeakObjects(isolate());
    EXPECT_TRUE(eval("ref.deref() === undefined")->IsTrue());
    isolate()->SetMicrotasksPolicy(v8::MicrotasksPolicy::kAuto);
}

#if defined(ENABLE_THREADING)
TEST_F(V8CompatSafety, AsyncWaitSettlesAtTheNextCheckpoint)
{
    isolate()->SetMicrotasksPolicy(v8::MicrotasksPolicy::kExplicit);
    auto promise = eval("var view = new Int32Array(new SharedArrayBuffer(16), 4);"
                        "Atomics.waitAsync(view, 1, 0).value.then(v => v + '!')")
                       .As<v8::Promise>();
    EXPECT_TRUE(isolate()->HasPendingBackgroundTasks());
    EXPECT_EQ("1", text(eval("Atomics.notify(view, 1)")));
    ASSERT_TRUE(isolate()->escargotVM()->waitEventFromAnotherThread(5000));
    EXPECT_EQ(v8::Promise::kPending, promise->State());
    isolate()->PerformMicrotaskCheckpoint();
    EXPECT_EQ(v8::Promise::kFulfilled, promise->State());
    EXPECT_EQ("ok!", text(promise->Result()));
    EXPECT_FALSE(isolate()->HasPendingBackgroundTasks());
    eval("Atomics.waitAsync(view, 0, 0)");
    EXPECT_TRUE(isolate()->HasPendingBackgroundTasks());
}

TEST_F(V8CompatSafety, WaitCallbacksReportByteOffsetsAndWakeOnlyTheirWaiter)
{
    using Event = v8::Isolate::AtomicsWaitEvent;
    using Handle = v8::Isolate::AtomicsWaitWakeHandle;
    struct Observer {
        std::vector<Event> events;
        bool stop = false;
    } observer;
    isolate()->SetAtomicsWaitCallback([](Event event, v8::Local<v8::SharedArrayBuffer> buffer,
                                         size_t offset, int64_t value, double timeout, Handle* handle, void* data) {
        auto& observer = *static_cast<Observer*>(data);
        observer.events.push_back(event);
        EXPECT_EQ(24u, buffer->ByteLength());
        EXPECT_EQ(16u, offset);
        EXPECT_EQ(-1, value);
        EXPECT_EQ(0, timeout);
        EXPECT_EQ(event == Event::kStartWait, !!handle);
        if (handle && observer.stop) {
            std::thread wake([handle] { handle->Wake(); });
            wake.join();
        }
    },
                                      &observer);
    eval("var view = new BigInt64Array(new SharedArrayBuffer(24), 8)");
    EXPECT_EQ("not-equal", text(eval("Atomics.wait(view, 1, -1n, 0)")));
    eval("view[1] = -1n");
    EXPECT_EQ("timed-out", text(eval("Atomics.wait(view, 1, -1n, 0)")));
    observer.stop = true;
    EXPECT_EQ("ok", text(eval("Atomics.wait(view, 1, 18446744073709551615n, 0)")));
    EXPECT_EQ(0, eval("Atomics.notify(view, 1)")->Int32Value(context).FromJust());
    isolate()->SetAtomicsWaitCallback(nullptr, nullptr);
    EXPECT_EQ("timed-out", text(eval("Atomics.wait(view, 1, -1n, 0)")));
    std::vector<Event> expected{ Event::kStartWait, Event::kNotEqual, Event::kStartWait, Event::kTimedOut, Event::kStartWait, Event::kAPIStopped };
    EXPECT_EQ(expected, observer.events);
}

TEST_F(V8CompatSafety, AtomicsWaitCanBeDisabledForAnIsolate)
{
    auto wait = [&]() { return text(eval("try { Atomics.wait(new Int32Array(new SharedArrayBuffer(4)), 0, 0, 0) } catch (e) { e.name }")); };
    isolate()->SetAllowAtomicsWait(false);
    EXPECT_EQ(wait(), "TypeError");
    isolate()->SetAllowAtomicsWait(true);
    EXPECT_EQ(wait(), "timed-out");
}
#endif

TEST_F(V8CompatSafety, CollectionCallbacksRespectFiltersAndPerRegistrationData)
{
    int first = 0;
    int second = 0;
    int skipped = 0;
    v8::Isolate::GCCallbackWithData increment = [](v8::Isolate*, v8::GCType type, v8::GCCallbackFlags flags, void* data) {
        EXPECT_EQ(type, v8::kGCTypeMarkSweepCompact);
        EXPECT_TRUE(flags & v8::kGCCallbackFlagForced);
        ++*static_cast<int*>(data);
    };
    isolate()->AddGCEpilogueCallback(increment, &first);
    isolate()->AddGCEpilogueCallback(increment, &second, v8::kGCTypeMarkSweepCompact);
    isolate()->AddGCEpilogueCallback(increment, &skipped, v8::kGCTypeScavenge);
    isolate()->RequestGarbageCollectionForTesting(v8::Isolate::kFullGarbageCollection);
    isolate()->RemoveGCEpilogueCallback(increment, &second);
    isolate()->RequestGarbageCollectionForTesting(v8::Isolate::kFullGarbageCollection);
    isolate()->RemoveGCEpilogueCallback(increment, &first);
    isolate()->RemoveGCEpilogueCallback(increment, &skipped);
    EXPECT_EQ(first, 2);
    EXPECT_EQ(second, 1);
    EXPECT_EQ(skipped, 0);
}

class V8WrapperRoots final : public v8::EmbedderRootsHandler {
public:
    using Ref = v8::TracedReference<v8::Value>;

    bool IsRoot(const Ref& ref) override
    {
        EXPECT_NE(&ref, &copy);
        EXPECT_EQ(ref.WrapperClassId(), 7);
        ++queries;
        return false;
    }

    void ResetRoot(const Ref& ref) override
    {
        EXPECT_NE(&ref, &droppable);
        EXPECT_NE(&ref, &copy);
        if (droppable == ref)
            droppable.Reset();
        else if (copy == ref)
            copy.Reset();
        else
            ADD_FAILURE() << "unexpected wrapper";
        ++resets;
    }

    Ref droppable;
    Ref copy;
    Ref reachable;
    Ref modified;
    Ref hashed;
    int queries = 0;
    int resets = 0;
};

#if defined(__GNUC__)
__attribute__((noinline))
#endif
static void
makeV8WrapperRoots(v8::Isolate* isolate, V8WrapperRoots& roots)
{
    v8::HandleScope handles(isolate);
    auto context = isolate->GetCurrentContext();
    auto shape = v8::ObjectTemplate::New(isolate);
    shape->SetInternalFieldCount(1);
    auto tag = V8WrapperRoots::Ref::IsDroppable{};
    auto object = shape->NewInstance(context).ToLocalChecked();
    V8WrapperRoots::Ref original(isolate, object, tag);
    roots.droppable = std::move(original);
    roots.copy = roots.droppable;
    roots.copy.SetWrapperClassId(7);

    auto reachable = shape->NewInstance(context).ToLocalChecked();
    context->Global()->Set(context, v8::String::NewFromUtf8Literal(isolate, "liveWrapper"), reachable).Check();
    roots.reachable.Reset(isolate, reachable, tag);
    auto modified = shape->NewInstance(context).ToLocalChecked();
    modified->Set(context, 1, v8::True(isolate)).Check();
    modified->Delete(context, 1).Check();
    roots.modified.Reset(isolate, modified, tag);
    auto hashed = shape->NewInstance(context).ToLocalChecked();
    EXPECT_NE(hashed->GetIdentityHash(), 0);
    roots.hashed.Reset(isolate, hashed, tag);
}

TEST_F(V8CompatSafety, MinorCollectionResetsOnlyUnreachablePristineWrappers)
{
    V8WrapperRoots roots;
    isolate()->SetEmbedderRootsHandler(&roots);
    makeV8WrapperRoots(isolate(), roots);
    isolate()->RequestGarbageCollectionForTesting(v8::Isolate::kMinorGarbageCollection, v8::StackState::kNoHeapPointers);
    isolate()->SetEmbedderRootsHandler(nullptr);
    EXPECT_EQ(roots.queries, 1);
    EXPECT_EQ(roots.resets, 2);
    EXPECT_TRUE(roots.droppable.IsEmpty());
    EXPECT_TRUE(roots.copy.IsEmpty());
    EXPECT_FALSE(roots.reachable.IsEmpty());
    EXPECT_FALSE(roots.modified.IsEmpty());
    EXPECT_FALSE(roots.hashed.IsEmpty());
}

TEST_F(V8CompatSafety, HeapTracerVisitsDistinctSlotsAndReceivesStackState)
{
    using Tracer = v8::EmbedderHeapTracer;
    class Trace final : public Tracer {
    public:
        void RegisterV8References(const std::vector<std::pair<void*, void*>>&) override {}
        void TracePrologue(TraceFlags flags) override { forced |= (flags & kForced) != 0; }
        bool AdvanceTracing(double) override { return true; }
        bool IsTracingDone() override { return true; }
        void EnterFinalPause(EmbedderStackState state) override { empty |= state == EmbedderStackState::kNoHeapPointers; }
        bool forced = false;
        bool empty = false;
    } tracer;
    class Visitor final : public Tracer::TracedGlobalHandleVisitor {
    public:
        void VisitTracedGlobalHandle(const v8::TracedGlobal<v8::Value>& ref) override { global += ref.WrapperClassId(); }
        void VisitTracedReference(const v8::TracedReference<v8::Value>& ref) override { reference += ref.WrapperClassId(); }
        int global = 0;
        int reference = 0;
    } visitor;
    EXPECT_EQ(tracer.isolate(), nullptr);
    isolate()->SetEmbedderHeapTracer(&tracer);
    EXPECT_EQ(tracer.isolate(), isolate());
    auto object = v8::Object::New(isolate());
    v8::TracedGlobal<v8::Object> global(isolate(), object);
    v8::TracedReference<v8::Value> reference(isolate(), object);
    global.SetWrapperClassId(4);
    reference.SetWrapperClassId(7);
    tracer.IterateTracedGlobalHandles(&visitor);
    EXPECT_EQ(visitor.global, 4);
    EXPECT_EQ(visitor.reference, 7);
    global.Reset();
    reference.Reset();
    tracer.IterateTracedGlobalHandles(&visitor);
    EXPECT_EQ(visitor.global, 4);
    EXPECT_EQ(visitor.reference, 7);
    struct StackFrame {
        v8::TracedReference<v8::Object> reference;
        int anchor = 0;
    } frame;
    tracer.SetStackStart(&frame.anchor);
    frame.reference.Reset(isolate(), object);
    frame.reference.SetWrapperClassId(8);
    tracer.IterateTracedGlobalHandles(&visitor);
    EXPECT_EQ(visitor.reference, 7);
    tracer.NotifyEmptyEmbedderStack();
    tracer.IterateTracedGlobalHandles(&visitor);
    EXPECT_EQ(visitor.reference, 15);
    frame.reference.Reset();
    tracer.SetStackStart(nullptr);
    tracer.IncreaseAllocatedSize(256);
    tracer.DecreaseAllocatedSize(256);
    tracer.GarbageCollectionForTesting(cppgc::EmbedderStackState::kNoHeapPointers);
    EXPECT_TRUE(tracer.forced);
    EXPECT_TRUE(tracer.empty);
    isolate()->SetEmbedderHeapTracer(nullptr);
    EXPECT_EQ(tracer.isolate(), nullptr);
}

TEST_F(V8CompatSafety, BrowserAsyncResolverCopiesTracedHandles)
{
    V8TestHeapTracer tracer;
    isolate()->SetEmbedderHeapTracer(&tracer);
    v8::TracedGlobal<v8::Value> root;
    {
        v8::HandleScope handles(isolate());
        root.Reset(isolate(), v8::Promise::Resolver::New(context).ToLocalChecked());
        root.SetWrapperClassId(7);
    }
    auto copied = root.As<v8::Promise::Resolver>();
    EXPECT_EQ(copied.WrapperClassId(), 0);
    root.Reset();
    tracer.retained = &copied.As<v8::Object>();
    collectV8WeakObjects(isolate());
    ASSERT_FALSE(copied.IsEmpty());
    v8::TracedGlobal<v8::Value> assigned;
    assigned = copied;
    copied.Reset();
    tracer.retained = &assigned.As<v8::Object>();
    collectV8WeakObjects(isolate());
    auto resolver = assigned.As<v8::Promise::Resolver>().Get(isolate());
    EXPECT_EQ(resolver->GetIsolate(), isolate());
    EXPECT_TRUE(resolver->Resolve(context, v8::Integer::New(isolate(), 42)).FromJust());
    EXPECT_EQ(resolver->GetPromise()->State(), v8::Promise::kFulfilled);
    EXPECT_EQ(resolver->GetPromise()->Result()->Int32Value(context).FromJust(), 42);
    isolate()->SetEmbedderHeapTracer(nullptr);
}

static size_t v8AllocationGCIterationLimit()
{
    // Earlier native tests can leave a large reusable heap, especially with
    // 32-bit objects. BDWGC can remap discarded pages without collecting.
    size_t reusable = Escargot::Memory::heapSize() + GC_get_unmapped_bytes();
    return 64 + reusable / (20000 * sizeof(void*));
}

TEST_F(V8CompatSafety, WeakCallbacksRunDuringAllocationDrivenGC)
{
    v8::Global<v8::Object> weak;
    V8WeakState state{ &weak };
    state.requestSecondPass = true;
    createV8WeakObject(isolate(), &state);
    clearV8WeakStack();
    auto before = GC_get_gc_no();
    // No LowMemoryNotification or explicit native collection. Script allocation
    // triggers BDWGC, then the API exit drains second-pass callbacks.
    const size_t iterationLimit = v8AllocationGCIterationLimit();
    for (size_t i = 0; i < iterationLimit && state.firstPasses == 0; ++i) {
        v8::HandleScope handles(isolate());
        eval("for (let i = 0; i < 20000; ++i) { let a = { value: i }; }");
    }
    EXPECT_GT(GC_get_gc_no(), before);
    EXPECT_EQ(state.firstPasses, 1);
    EXPECT_EQ(state.secondPasses, 1);
    EXPECT_TRUE(weak.IsEmpty());
}

struct V8CppNode final : public cppgc::GarbageCollected<V8CppNode> {
    V8CppNode(int& destroyed, int& visits)
        : destroyed(destroyed)
        , visits(visits)
    {
    }

    V8CppNode(int& destroyed, int& visits, v8::Isolate* isolate, v8::Local<v8::Object> object)
        : V8CppNode(destroyed, visits)
    {
        target.Reset(isolate, object);
        // The parent cannot be traced until this constructor returns.
        first = cppgc::MakeGarbageCollected<V8CppNode>(isolate->GetCppHeap()->GetAllocationHandle(), destroyed, visits);
        isolate->LowMemoryNotification();
    }

    ~V8CppNode() { ++destroyed; }

    void Trace(cppgc::Visitor* visitor) const
    {
        ++visits;
        visitor->Trace(first);
        visitor->Trace(target);
        for (const auto& child : children)
            visitor->Trace(child);
    }

    int& destroyed;
    int& visits;
    cppgc::Member<V8CppNode> first;
    std::vector<cppgc::Member<V8CppNode>> children;
    v8::TracedReference<v8::Object> target;
};

#if defined(_MSC_VER)
__declspec(noinline)
#elif defined(__GNUC__)
__attribute__((noinline))
#endif
static void
createV8CppGraph(v8::Isolate* isolate, int& destroyed, int& visits)
{
    v8::HandleScope handles(isolate);
    auto context = isolate->GetCurrentContext();
    auto& allocation = isolate->GetCppHeap()->GetAllocationHandle();
    auto object = v8::Object::New(isolate);
    auto* root = cppgc::MakeGarbageCollected<V8CppNode>(allocation, destroyed, visits, isolate, object);
    v8::Object::Wrap<v8::CppHeapPointerTag::kDefaultTag>(isolate, object, root);
    auto* tail = root->first.Get();
    for (size_t i = 2; i < 32; ++i) {
        auto* next = cppgc::MakeGarbageCollected<V8CppNode>(allocation, destroyed, visits);
        tail->children.emplace_back(next);
        tail = next;
    }
    tail->children.emplace_back(root);
    EXPECT_TRUE(context->Global()->Set(context, v8::String::NewFromUtf8Literal(isolate, "cppRoot"), object).FromJust());
}

TEST_F(V8CompatSafety, CppHeapFollowsNativeMembersAndTracedReferences)
{
    int destroyed = 0;
    int visits = 0;
    auto platform = v8::platform::NewDefaultPlatform(1);
    auto heap = v8::CppHeap::Create(platform.get(), v8::CppHeapCreateParams{ {} });
    ASSERT_TRUE(heap);
    EXPECT_EQ(isolate()->GetCppHeap(), nullptr);
    isolate()->AttachCppHeap(heap.get());
    EXPECT_EQ(isolate()->GetCppHeap(), heap.get());
    createV8CppGraph(isolate(), destroyed, visits);
    collectV8WeakObjects(isolate());
    EXPECT_GE(visits, 32);
    EXPECT_EQ(destroyed, 0);
    eval("delete globalThis.cppRoot");
    collectV8WeakObjects(isolate());
    EXPECT_EQ(destroyed, 32);
    isolate()->DetachCppHeap();
    EXPECT_EQ(isolate()->GetCppHeap(), nullptr);
    heap->Terminate();
    EXPECT_EQ(destroyed, 32);
}

#if defined(_MSC_VER)
__declspec(noinline)
#elif defined(__GNUC__)
__attribute__((noinline))
#endif
static void
setV8CppInstance(v8::CppHeap& heap, v8::Local<v8::Object> object, int& destroyed, int& visits)
{
    auto* node = cppgc::MakeGarbageCollected<V8CppNode>(heap.GetAllocationHandle(), destroyed, visits);
    auto index = heap.wrapper_descriptor().wrappable_instance_index;
    object->SetAlignedPointerInInternalField(index, node);
    EXPECT_EQ(object->GetAlignedPointerFromInternalField(index), node);
}

TEST_F(V8CompatSafety, CppHeapFollowsOnlyMatchingWrapperDescriptors)
{
    int destroyed = 0;
    int visits = 0;
    static uint16_t managed = 41;
    static uint16_t other = 42;
    auto platform = v8::platform::NewDefaultPlatform(1);
    auto heap = v8::CppHeap::Create(platform.get(), v8::CppHeapCreateParams{ {}, { 3, 1, managed } });
    ASSERT_TRUE(heap);
    isolate()->AttachCppHeap(heap.get());
    auto templ = v8::ObjectTemplate::New(isolate());
    templ->SetInternalFieldCount(4);
    auto object = templ->NewInstance(isolate()->GetCurrentContext()).ToLocalChecked();
    // Writing the instance first must not depend on a previous type tag.
    setV8CppInstance(*heap, object, destroyed, visits);
    object->SetAlignedPointerInInternalField(3, &managed);
    collectV8WeakObjects(isolate());
    EXPECT_GT(visits, 0);
    EXPECT_EQ(destroyed, 0);
    object->SetAlignedPointerInInternalField(3, &other);
    collectV8WeakObjects(isolate());
    EXPECT_EQ(destroyed, 1);
    EXPECT_EQ(object->GetAlignedPointerFromInternalField(1), nullptr);
    EXPECT_EQ(object->GetAlignedPointerFromInternalField(3), &other);
    object->SetAlignedPointerInInternalField(3, &managed);
    setV8CppInstance(*heap, object, destroyed, visits);
    collectV8WeakObjects(isolate());
    EXPECT_EQ(destroyed, 1);
    object->SetAlignedPointerInInternalField(1, nullptr);
    collectV8WeakObjects(isolate());
    EXPECT_EQ(destroyed, 2);
    setV8CppInstance(*heap, object, destroyed, visits);
    isolate()->DetachCppHeap();
    heap->Terminate();
    EXPECT_EQ(destroyed, 3);
    EXPECT_EQ(object->GetAlignedPointerFromInternalField(1), nullptr);
    object->SetAlignedPointerInInternalField(1, &other);
    EXPECT_EQ(object->GetAlignedPointerFromInternalField(1), &other);
}

#if defined(_MSC_VER)
__declspec(noinline)
#elif defined(__GNUC__)
__attribute__((noinline))
#endif
static void
wrapV8CppDuringConstruction(v8::Isolate* isolate, v8::Local<v8::Object> wrapper, int& destroyed)
{
    struct Owner final : cppgc::GarbageCollected<Owner> {
        Owner(v8::Isolate* isolate, v8::Local<v8::Object> wrapper, int& destroyed)
            : destroyed(destroyed)
        {
            wrapper->SetAlignedPointerInInternalField(1, this);
            isolate->LowMemoryNotification();
            EXPECT_EQ(wrapper->GetAlignedPointerFromInternalField(1), this);
            ready = true;
        }
        ~Owner() { ++destroyed; }
        void Trace(cppgc::Visitor*) const { EXPECT_TRUE(ready); }
        int& destroyed;
        bool ready = false;
    };
    cppgc::MakeGarbageCollected<Owner>(isolate->GetCppHeap()->GetAllocationHandle(), isolate, wrapper, destroyed);
}

TEST_F(V8CompatSafety, CppHeapAllowsWrapperRegistrationInsideConstructor)
{
    int destroyed = 0;
    static uint16_t managed = 41;
    auto platform = v8::platform::NewDefaultPlatform(1);
    auto heap = v8::CppHeap::Create(platform.get(), v8::CppHeapCreateParams{ {}, { 0, 1, managed } });
    ASSERT_TRUE(heap);
    isolate()->AttachCppHeap(heap.get());
    auto templ = v8::ObjectTemplate::New(isolate());
    templ->SetInternalFieldCount(2);
    auto object = templ->NewInstance(isolate()->GetCurrentContext()).ToLocalChecked();
    object->SetAlignedPointerInInternalField(0, &managed);
#if GTEST_HAS_EXCEPTIONS
    struct Failed final : cppgc::GarbageCollected<Failed> {
        Failed(v8::Local<v8::Object> wrapper, cppgc::Persistent<Failed>& root)
        {
            root = this;
            wrapper->SetAlignedPointerInInternalField(1, this);
            throw 1;
        }
        void Trace(cppgc::Visitor*) const { ADD_FAILURE(); }
    };
    cppgc::Persistent<Failed> failed;
    EXPECT_THROW(cppgc::MakeGarbageCollected<Failed>(heap->GetAllocationHandle(), object, failed), int);
    EXPECT_FALSE(failed);
    EXPECT_EQ(object->GetAlignedPointerFromInternalField(1), nullptr);
#endif
    wrapV8CppDuringConstruction(isolate(), object, destroyed);
    collectV8WeakObjects(isolate());
    EXPECT_EQ(destroyed, 0);
    object->SetAlignedPointerInInternalField(0, nullptr);
    collectV8WeakObjects(isolate());
    EXPECT_EQ(destroyed, 1);
    EXPECT_EQ(object->GetAlignedPointerFromInternalField(1), nullptr);
    isolate()->DetachCppHeap();
}

template <typename T>
#if defined(_MSC_VER)
__declspec(noinline)
#elif defined(__GNUC__)
__attribute__((noinline))
#endif
static void
makeV8SpaceRoot(cppgc::AllocationHandle& allocation, cppgc::Persistent<T>& root)
{
    root = cppgc::MakeGarbageCollected<T>(allocation);
}

TEST_F(V8CompatSafety, CppHeapPublishesNestedAllocationsBeforePostConstruction)
{
    auto platform = v8::platform::NewDefaultPlatform(1);
    auto heap = v8::CppHeap::Create(platform.get(), v8::CppHeapCreateParams{ {} });
    ASSERT_TRUE(heap);
    isolate()->AttachCppHeap(heap.get());
    constexpr size_t length = 32769;
    cppgc::Persistent<V8CppContainer> owner(cppgc::MakeGarbageCollected<V8CppContainer>(heap->GetAllocationHandle(), *heap, length));
    collectV8WeakObjects(isolate());
    ASSERT_TRUE(owner->item);
    EXPECT_EQ(owner->item->initialized, 1);
    EXPECT_EQ(owner->item->bytes()[0], 73);
    EXPECT_EQ(owner->item->bytes()[length - 1], 73);
    auto stats = heap->CollectStatistics(cppgc::HeapStatistics::kBrief);
    EXPECT_EQ(stats.used_size_bytes, sizeof(V8CppContainer) + sizeof(V8CppTrailing) + length);
    isolate()->DetachCppHeap();
}

TEST_F(V8CompatSafety, CppHeapCustomSpacesReportTheLastCompletedCollection)
{
    using First = V8CppPayload<0>;
    using Second = V8CppPayload<1>;
    using Results = std::vector<std::pair<size_t, size_t>>;
    struct Receiver final : v8::CustomSpaceStatisticsReceiver {
        explicit Receiver(Results& results)
            : results(results)
        {
        }
        void AllocatedBytes(cppgc::CustomSpaceIndex index, size_t bytes) override
        {
            results.emplace_back(index.value, bytes);
        }
        Results& results;
    };
    std::vector<std::unique_ptr<cppgc::CustomSpaceBase>> spaces;
    spaces.push_back(std::make_unique<V8CppSpace<0>>());
    spaces.push_back(std::make_unique<V8CppSpace<1>>());
    auto platform = v8::platform::NewDefaultPlatform(1);
    auto heap = v8::CppHeap::Create(platform.get(), v8::CppHeapCreateParams{ std::move(spaces) });
    ASSERT_TRUE(heap);
    isolate()->AttachCppHeap(heap.get());
    auto check = [&](size_t first, size_t second) {
        Results results;
        heap->CollectCustomSpaceStatisticsAtLastGC({ 1, 0, 1 }, std::make_unique<Receiver>(results));
        Results expected{ { 1, second }, { 0, first }, { 1, second } };
        EXPECT_EQ(results, expected);
    };
    check(0, 0);
    cppgc::Persistent<First> first;
    cppgc::Persistent<Second> second;
    makeV8SpaceRoot(heap->GetAllocationHandle(), first);
    heap->CollectGarbageForTesting(cppgc::EmbedderStackState::kNoHeapPointers);
    check(sizeof(First), 0);
    makeV8SpaceRoot(heap->GetAllocationHandle(), second);
    check(sizeof(First), 0);
    auto stats = heap->CollectStatistics(cppgc::HeapStatistics::kDetailed);
    ASSERT_EQ(stats.space_stats.size(), 3u);
    EXPECT_EQ(stats.used_size_bytes, sizeof(First) + sizeof(Second));
    EXPECT_EQ(stats.space_stats[0].used_size_bytes, 0u);
    EXPECT_EQ(stats.space_stats[1].used_size_bytes, sizeof(First));
    EXPECT_EQ(stats.space_stats[2].used_size_bytes, sizeof(Second));
    collectV8WeakObjects(isolate());
    check(sizeof(First), sizeof(Second));
    first.Clear();
    collectV8WeakObjects(isolate());
    check(0, sizeof(Second));
    isolate()->DetachCppHeap();
    heap->EnableDetachedGarbageCollectionsForTesting();
    second.Clear();
    for (int i = 0; i < 8; ++i) {
        clearV8WeakStack();
        heap->CollectGarbageForTesting(cppgc::EmbedderStackState::kNoHeapPointers);
    }
    check(0, 0);
}

TEST_F(V8CompatSafety, CppHeapStatisticsGroupManagedAllocationsByName)
{
    struct Small final : cppgc::GarbageCollected<Small> {
        void Trace(cppgc::Visitor*) const {}
    };
    struct Large final : cppgc::GarbageCollected<Large>, cppgc::NameProvider, cppgc::GarbageCollectedMixin {
        const char* GetHumanReadableName() const override { return "Large"; }
        void Trace(cppgc::Visitor* visitor) const override { visitor->Trace(member); }
        cppgc::Member<Small> member;
        char bytes[16384]{};
    };
    using Stats = cppgc::HeapStatistics;
    auto platform = v8::platform::NewDefaultPlatform(1);
    auto heap = v8::CppHeap::Create(platform.get(), v8::CppHeapCreateParams{ {} });
    ASSERT_TRUE(heap);
    isolate()->AttachCppHeap(heap.get());
    auto& allocation = heap->GetAllocationHandle();
    auto* large = cppgc::MakeGarbageCollected<Large>(allocation);
    large->member = cppgc::MakeGarbageCollected<Small>(allocation);
    auto* other = cppgc::MakeGarbageCollected<Small>(allocation);
    auto brief = heap->CollectStatistics(Stats::kBrief);
    EXPECT_EQ(brief.detail_level, Stats::kBrief);
    EXPECT_TRUE(brief.space_stats.empty());
    EXPECT_TRUE(brief.type_names.empty());
    EXPECT_EQ(brief.used_size_bytes, sizeof(Large) + 2 * sizeof(Small));
    EXPECT_GE(brief.committed_size_bytes, brief.used_size_bytes);
    EXPECT_EQ(brief.resident_size_bytes, brief.committed_size_bytes);
    auto detailed = heap->CollectStatistics(Stats::kDetailed);
    EXPECT_EQ(detailed.detail_level, Stats::kDetailed);
    EXPECT_EQ(detailed.used_size_bytes, brief.used_size_bytes);
    EXPECT_EQ(detailed.committed_size_bytes, brief.committed_size_bytes);
    ASSERT_EQ(detailed.space_stats.size(), 1u);
    constexpr bool names = cppgc::NameProvider::SupportsCppClassNamesAsObjectNames();
    ASSERT_EQ(detailed.type_names.size(), names ? 2u : 0u);
    size_t used = 0;
    size_t committed = 0;
    size_t named = 0;
    size_t unnamed = 0;
    for (const auto& page : detailed.space_stats[0].page_stats) {
        committed += page.committed_size_bytes;
        size_t bytes = 0;
        for (size_t i = 0; i < page.object_statistics.size(); ++i) {
            const auto& item = page.object_statistics[i];
            bytes += item.allocated_bytes;
            if (detailed.type_names.at(i) == "Large")
                named += item.object_count;
            else
                unnamed += item.object_count;
        }
        if (names)
            EXPECT_EQ(bytes, page.used_size_bytes);
        else
            EXPECT_TRUE(page.object_statistics.empty());
        used += page.used_size_bytes;
    }
    EXPECT_EQ(used, brief.used_size_bytes);
    EXPECT_EQ(committed, brief.committed_size_bytes);
    EXPECT_EQ(named, names ? 1u : 0u);
    EXPECT_EQ(unnamed, names ? 2u : 0u);
    EXPECT_NE(large->member.Get(), other);
    isolate()->DetachCppHeap();
    heap->Terminate();
    EXPECT_EQ(heap->CollectStatistics(Stats::kBrief).committed_size_bytes, 0u);
}

struct V8CppMixin : cppgc::GarbageCollectedMixin {
    int payload = 73;
};

#if defined(_MSC_VER)
__declspec(noinline)
#elif defined(__GNUC__)
__attribute__((noinline))
#endif
static void
holdV8CppMixin(v8::CppHeap& heap, cppgc::WeakPersistent<V8CppMixin>& weak, cppgc::Persistent<V8CppMixin>& root, int& destroyed)
{
    struct Owner final : cppgc::GarbageCollected<Owner>, cppgc::NameProvider, V8CppMixin {
        Owner(cppgc::WeakPersistent<V8CppMixin>& weak, int& destroyed)
            : destroyed(destroyed)
        {
            weak = this;
        }
        ~Owner() { ++destroyed; }
        const char* GetHumanReadableName() const override { return "Owner"; }
        void Trace(cppgc::Visitor*) const override {}
        int& destroyed;
    };
    auto* owner = cppgc::MakeGarbageCollected<Owner>(heap.GetAllocationHandle(), weak, destroyed);
    ASSERT_EQ(weak.Get(), static_cast<V8CppMixin*>(owner));
    EXPECT_NE(static_cast<void*>(weak.Get()), static_cast<void*>(owner));
    cppgc::Persistent<Owner> strong(owner);
    cppgc::Persistent<V8CppMixin> base(strong);
    strong.Clear();
    auto moved = std::move(base);
    EXPECT_FALSE(base);
    EXPECT_EQ(moved->payload, 73);
    EXPECT_EQ(moved.To<Owner>().Get(), owner);
    EXPECT_EQ(moved.Release(), static_cast<V8CppMixin*>(owner));
    EXPECT_FALSE(moved);
    root = weak;
}

// Keep the temporary pointer returned by the weak handle out of the
// frame that collects the object after its last strong handle is cleared.
#if defined(_MSC_VER)
__declspec(noinline)
#elif defined(__GNUC__)
__attribute__((noinline))
#endif
static void
checkV8CppMixin(const cppgc::WeakPersistent<V8CppMixin>& weak)
{
    ASSERT_TRUE(weak);
    EXPECT_EQ(weak->payload, 73);
}

TEST_F(V8CompatSafety, CppHeapPersistentRootsPreserveMixinOffsetsAndExpire)
{
    int destroyed = 0;
    auto platform = v8::platform::NewDefaultPlatform(1);
    auto heap = v8::CppHeap::Create(platform.get(), v8::CppHeapCreateParams{ {} });
    ASSERT_TRUE(heap);
    isolate()->AttachCppHeap(heap.get());
    cppgc::WeakPersistent<V8CppMixin> weak;
    cppgc::Persistent<V8CppMixin> root;
    holdV8CppMixin(*heap, weak, root, destroyed);
    collectV8WeakObjects(isolate());
    EXPECT_EQ(destroyed, 0);
    checkV8CppMixin(weak);
    root.Clear();
    collectV8WeakObjects(isolate());
    EXPECT_EQ(destroyed, 1);
    EXPECT_FALSE(weak);

    int otherDestroyed = 0;
    auto other = v8::CppHeap::Create(platform.get(), v8::CppHeapCreateParams{ {} });
    cppgc::WeakPersistent<V8CppMixin> otherWeak;
    cppgc::Persistent<V8CppMixin> otherRoot;
    holdV8CppMixin(*other, otherWeak, otherRoot, otherDestroyed);
    holdV8CppMixin(*heap, weak, root, destroyed);
    isolate()->DetachCppHeap();
    heap->Terminate();
    EXPECT_EQ(destroyed, 2);
    EXPECT_FALSE(weak);
    EXPECT_FALSE(root);
    EXPECT_TRUE(otherRoot);
    EXPECT_TRUE(otherWeak);
    EXPECT_EQ(otherDestroyed, 0);
    other->Terminate();
    EXPECT_EQ(otherDestroyed, 1);
}

struct V8CppObserver final : cppgc::GarbageCollected<V8CppObserver> {
    struct Entry {
        cppgc::Member<V8CppNode> strong;
        cppgc::WeakMember<V8CppNode> weak;

        void Trace(cppgc::Visitor* visitor) const
        {
            visitor->Trace(strong);
            visitor->Trace(weak);
        }
    };

    void Trace(cppgc::Visitor* visitor) const
    {
        visitor->TraceMultiple(entries.data(), entries.size());
        if (keepFirst)
            visitor->TraceStrongly(first);
        else
            visitor->Trace(first);
    }

    std::vector<Entry> entries;
    cppgc::WeakMember<V8CppNode> first;
    bool keepFirst = true;
};

#if defined(_MSC_VER)
__declspec(noinline)
#elif defined(__GNUC__)
__attribute__((noinline))
#endif
static void
setV8CppObserver(cppgc::AllocationHandle& allocation, V8CppObserver& observer, int& destroyed, int& visits)
{
    cppgc::Member<V8CppNode> first(cppgc::MakeGarbageCollected<V8CppNode>(allocation, destroyed, visits));
    observer.first = std::move(first);
    EXPECT_FALSE(first);
    cppgc::WeakMember<V8CppNode> second(cppgc::MakeGarbageCollected<V8CppNode>(allocation, destroyed, visits));
    auto copy = second;
    cppgc::Member<V8CppNode> strong;
    strong.Swap(second);
    EXPECT_FALSE(second);
    EXPECT_EQ(copy.Get(), strong.Get());
    observer.entries.push_back({ std::move(strong), std::move(copy) });
    EXPECT_FALSE(strong);
    EXPECT_FALSE(copy);
}

TEST_F(V8CompatSafety, CppHeapWeakMembersFollowVisitorStrength)
{
    int destroyed = 0;
    int visits = 0;
    auto platform = v8::platform::NewDefaultPlatform(1);
    auto heap = v8::CppHeap::Create(platform.get(), v8::CppHeapCreateParams{ {} });
    ASSERT_TRUE(heap);
    isolate()->AttachCppHeap(heap.get());
    auto& allocation = heap->GetAllocationHandle();
    cppgc::Persistent<V8CppObserver> observer(cppgc::MakeGarbageCollected<V8CppObserver>(allocation));
    setV8CppObserver(allocation, *observer, destroyed, visits);
    collectV8WeakObjects(isolate());
    EXPECT_EQ(destroyed, 0);
    EXPECT_GE(visits, 2);

    observer->keepFirst = false;
    collectV8WeakObjects(isolate());
    EXPECT_EQ(destroyed, 1);
    EXPECT_FALSE(observer->first);

    observer->entries.front().strong.Clear();
    collectV8WeakObjects(isolate());
    EXPECT_EQ(destroyed, 2);
    EXPECT_FALSE(observer->entries.front().weak);
    observer.Clear();
    isolate()->DetachCppHeap();
}

TEST_F(V8CompatSafety, CppHeapCollectionsFollowAttachment)
{
    int destroyed = 0;
    int visits = 0;
    auto platform = v8::platform::NewDefaultPlatform(1);
    auto heap = v8::CppHeap::Create(platform.get(), v8::CppHeapCreateParams{ {} });
    ASSERT_TRUE(heap);
    isolate()->AttachCppHeap(heap.get());
    auto& allocation = heap->GetAllocationHandle();
    cppgc::Persistent<V8CppObserver> observer(cppgc::MakeGarbageCollected<V8CppObserver>(allocation));
    setV8CppObserver(allocation, *observer, destroyed, visits);
    int callbacks = 0;
    v8::Isolate::GCCallbackWithData count = [](v8::Isolate*, v8::GCType, v8::GCCallbackFlags flags, void* data) {
        EXPECT_TRUE(flags & v8::kGCCallbackFlagForced);
        ++*static_cast<int*>(data);
    };
    isolate()->AddGCEpilogueCallback(count, &callbacks);
    using State = cppgc::EmbedderStackState;
    heap->CollectGarbageInYoungGenerationForTesting(State::kMayContainHeapPointers);
    heap->CollectGarbageForTesting(State::kNoHeapPointers);
    EXPECT_EQ(callbacks, 2);
    EXPECT_GE(visits, 4);
    EXPECT_EQ(destroyed, 0);

    isolate()->DetachCppHeap();
    heap->EnableDetachedGarbageCollectionsForTesting();
    const int attachedVisits = visits;
    clearV8WeakStack();
    Memory::gc();
    EXPECT_GT(visits, attachedVisits);
    EXPECT_EQ(destroyed, 0);
    observer->keepFirst = false;
    for (int i = 0; i < 8; ++i) {
        clearV8WeakStack();
        heap->CollectGarbageInYoungGenerationForTesting(State::kNoHeapPointers);
    }
    EXPECT_FALSE(observer->first);
    EXPECT_EQ(destroyed, 1);
    observer->entries.front().strong.Clear();
    for (int i = 0; i < 8; ++i) {
        clearV8WeakStack();
        heap->CollectGarbageForTesting(State::kMayContainHeapPointers);
    }
    EXPECT_FALSE(observer->entries.front().weak);
    EXPECT_EQ(destroyed, 2);
    EXPECT_EQ(callbacks, 2);
    isolate()->RemoveGCEpilogueCallback(count, &callbacks);
    heap->Terminate();
    EXPECT_FALSE(observer);
    isolate()->LowMemoryNotification();
}

#if defined(ENABLE_THREADING)
TEST(V8CompatLifecycle, DetachedCppHeapSharesTheWorkerRuntime)
{
    std::thread worker([] {
        EXPECT_FALSE(Globals::isInitialized());
        auto platform = v8::platform::NewDefaultPlatform(1);
        auto heap = v8::CppHeap::Create(platform.get(), v8::CppHeapCreateParams{ {} });
        ASSERT_TRUE(heap);
        heap->EnableDetachedGarbageCollectionsForTesting();
        EXPECT_TRUE(Globals::isInitialized());
        EXPECT_FALSE(v8::V8::Dispose());
        int destroyed = 0;
        int visits = 0;
        cppgc::Persistent<V8CppNode> root(cppgc::MakeGarbageCollected<V8CppNode>(heap->GetAllocationHandle(), destroyed, visits));
        auto* isolate = v8::Isolate::New(v8::Isolate::CreateParams{});
        using State = cppgc::EmbedderStackState;
        {
            cppgc::WeakPersistent<V8CppNode> weak(cppgc::MakeGarbageCollected<V8CppNode>(heap->GetAllocationHandle(), destroyed, visits));
            // Preserve the address as an integer to model a stale stack word.
            volatile uintptr_t oldAddress = reinterpret_cast<uintptr_t>(weak.Get());
            heap->CollectGarbageForTesting(State::kNoHeapPointers);
            EXPECT_TRUE(weak);
            isolate->Dispose();
            EXPECT_TRUE(Globals::isInitialized());
            heap->CollectGarbageForTesting(State::kMayContainHeapPointers);
            EXPECT_TRUE(weak);
            EXPECT_EQ(destroyed, 0);
            heap->CollectGarbageForTesting(State::kNoHeapPointers);
            EXPECT_FALSE(weak);
            EXPECT_NE(oldAddress, 0u);
            EXPECT_EQ(destroyed, 1);
            EXPECT_GT(visits, 0);
        }
        // A custom scanner remains in control even for an empty stack.
        static thread_local int scans;
        scans = 0;
        GC_mark_stack_func scan = [] { ++scans; };
        EXPECT_EQ(GC_get_mark_stack_func(), nullptr);
        GC_register_mark_stack_func(scan);
        heap->CollectGarbageForTesting(State::kNoHeapPointers);
        EXPECT_EQ(GC_get_mark_stack_func(), scan);
        GC_register_mark_stack_func(nullptr);
        EXPECT_GT(scans, 0);
        heap.reset();
        EXPECT_FALSE(root);
        EXPECT_EQ(destroyed, 2);
        EXPECT_FALSE(Globals::isInitialized());
    });
    worker.join();
    EXPECT_TRUE(Globals::isInitialized());
}
#endif

TEST_F(V8CompatSafety, CppHeapCreatedWithIsolateIsReleasedExactlyOnce)
{
    int destroyed = 0;
    int visits = 0;
    auto platform = v8::platform::NewDefaultPlatform(1);
    auto heap = v8::CppHeap::Create(platform.get(), v8::CppHeapCreateParams{ {} });
    v8::Isolate::CreateParams params;
    ASSERT_TRUE(heap);
    auto* expected = heap.get();
    params.cpp_heap = heap.release();
    std::unique_ptr<v8::Isolate, DisposeIsolate> child(v8::Isolate::New(params));
    child->DetachCppHeap();
    EXPECT_EQ(child->GetCppHeap(), expected);
    static int releases;
    releases = 0;
    child->SetReleaseCppHeapCallbackForTesting([](std::unique_ptr<v8::CppHeap> owned) {
        ++releases;
        owned->Terminate();
    });
    {
        v8::Isolate::Scope scope(child.get());
        v8::HandleScope handles(child.get());
        auto context = v8::Context::New(child.get());
        v8::Context::Scope current(context);
        createV8CppGraph(child.get(), destroyed, visits);
        EXPECT_EQ(destroyed, 0);
    }
    child.reset();
    EXPECT_EQ(releases, 1);
    EXPECT_EQ(destroyed, 32);
    collectV8WeakObjects(isolate());
    EXPECT_EQ(destroyed, 32);
}

TEST_F(V8CompatSafety, CppHeapTerminationDrainsNewAllocationsOnce)
{
    struct Parent final : cppgc::GarbageCollected<Parent> {
        Parent(v8::CppHeap& heap, int& destroyed, int& visits, cppgc::Persistent<V8CppNode>& spawned)
            : heap(heap)
            , destroyed(destroyed)
            , visits(visits)
            , spawned(spawned)
        {
        }

        ~Parent()
        {
            ++destroyed;
            heap.Terminate();
            spawned = cppgc::MakeGarbageCollected<V8CppNode>(heap.GetAllocationHandle(), destroyed, visits);
        }

        void Trace(cppgc::Visitor*) const {}

        v8::CppHeap& heap;
        int& destroyed;
        int& visits;
        cppgc::Persistent<V8CppNode>& spawned;
    };

    int destroyed = 0;
    int visits = 0;
    cppgc::Persistent<V8CppNode> spawned;
    auto platform = v8::platform::NewDefaultPlatform(1);
    auto heap = v8::CppHeap::Create(platform.get(), v8::CppHeapCreateParams{ {} });
    ASSERT_TRUE(heap);
    cppgc::MakeGarbageCollected<Parent>(heap->GetAllocationHandle(), *heap, destroyed, visits, spawned);
    heap->Terminate();
    EXPECT_FALSE(spawned);
    EXPECT_EQ(destroyed, 2);
    heap.reset();
    collectV8WeakObjects(isolate());
    EXPECT_EQ(destroyed, 2);
}

struct V8CrossHeapNode {
    v8::TracedGlobal<v8::Object> wrapper;
    std::optional<V8CrossHeapNode*> edge;
    int finalized = 0;

    static void Finalize(const v8::WeakCallbackInfo<void>& info)
    {
        auto* node = static_cast<V8CrossHeapNode*>(info.GetParameter());
        ++node->finalized;
        node->wrapper.Reset();
    }
};

class V8CrossHeapTracer final : public v8::EmbedderHeapTracer {
public:
    void RegisterV8References(const std::vector<std::pair<void*, void*>>& fields) override
    {
        for (const auto& pair : fields) {
            auto* node = static_cast<V8CrossHeapNode*>(pair.first);
            ++reported;
            if (node->edge.has_value()) {
                RegisterEmbedderReference(node->edge.value()->wrapper);
            }
        }
    }
    void TracePrologue(TraceFlags) override { ++prologues; }
    bool AdvanceTracing(double) override
    {
        if (root.has_value()) {
            RegisterEmbedderReference(root.value()->wrapper);
        }
        return true;
    }
    bool IsTracingDone() override { return true; }
    void TraceEpilogue(TraceSummary*) override { ++epilogues; }
    void EnterFinalPause(EmbedderStackState) override {}
    std::optional<V8CrossHeapNode*> root;
    int reported = 0;
    int prologues = 0;
    int epilogues = 0;
};

#if defined(__GNUC__)
__attribute__((noinline))
#endif
static void
createV8CrossHeapCycle(v8::Isolate* isolate, V8CrossHeapNode* nodes,
                       bool jsRoot)
{
    v8::HandleScope handles(isolate);
    auto context = isolate->GetCurrentContext();
    auto objectTemplate = v8::ObjectTemplate::New(isolate);
    objectTemplate->SetInternalFieldCount(2);
    for (int i = 0; i < 3; ++i) {
        auto object = objectTemplate->NewInstance(context).ToLocalChecked();
        object->SetAlignedPointerInInternalField(0, &nodes[i]);
        nodes[i].wrapper.Reset(isolate, object);
        nodes[i].wrapper.SetFinalizationCallback(&nodes[i], V8CrossHeapNode::Finalize);
        nodes[i].edge = &nodes[(i + 1) % 3];
        if (jsRoot && i == 0) {
            EXPECT_TRUE(context->Global()->Set(context, v8::String::NewFromUtf8(isolate, "root").ToLocalChecked(), object).FromJust());
        }
    }
}

TEST_F(V8CompatSafety, CrossHeapCycleFollowsJavaScriptAndNativeEdges)
{
    V8CrossHeapTracer tracer;
    isolate()->SetEmbedderHeapTracer(&tracer);
    auto nodes = std::make_unique<V8CrossHeapNode[]>(3);
    createV8CrossHeapCycle(isolate(), nodes.get(), true);
    collectV8WeakObjects(isolate());
    EXPECT_GE(tracer.reported, 3);
    for (int i = 0; i < 3; ++i) {
        EXPECT_FALSE(nodes[i].wrapper.IsEmpty());
        EXPECT_EQ(nodes[i].finalized, 0);
    }
    eval("delete globalThis.root");
    collectV8WeakObjects(isolate());
    for (int i = 0; i < 3; ++i) {
        EXPECT_TRUE(nodes[i].wrapper.IsEmpty());
        EXPECT_EQ(nodes[i].finalized, 1);
    }
    EXPECT_EQ(tracer.prologues, tracer.epilogues);
    isolate()->SetEmbedderHeapTracer(nullptr);
}

TEST_F(V8CompatSafety, CrossHeapNativeRootSurvivesAllocationDrivenGC)
{
    V8CrossHeapTracer tracer;
    isolate()->SetEmbedderHeapTracer(&tracer);
    auto nodes = std::make_unique<V8CrossHeapNode[]>(3);
    createV8CrossHeapCycle(isolate(), nodes.get(), false);
    tracer.root = &nodes[0];
    clearV8WeakStack();
    auto before = GC_get_gc_no();
    const size_t iterationLimit = v8AllocationGCIterationLimit();
    for (size_t i = 0; i < iterationLimit && GC_get_gc_no() == before; ++i) {
        v8::HandleScope handles(isolate());
        eval("for (let i = 0; i < 20000; ++i) { let a = { value: i }; }");
    }
    EXPECT_GT(GC_get_gc_no(), before);
    EXPECT_GE(tracer.reported, 3);
    for (int i = 0; i < 3; ++i) {
        EXPECT_FALSE(nodes[i].wrapper.IsEmpty());
        EXPECT_EQ(nodes[i].finalized, 0);
    }
    tracer.root.reset();
    for (size_t i = 0; i < iterationLimit && nodes[2].finalized == 0; ++i) {
        clearV8WeakStack();
        v8::HandleScope handles(isolate());
        eval("for (let i = 0; i < 20000; ++i) { let a = { value: i }; }");
    }
    for (int i = 0; i < 3; ++i) {
        EXPECT_TRUE(nodes[i].wrapper.IsEmpty());
        EXPECT_EQ(nodes[i].finalized, 1);
    }
    EXPECT_EQ(tracer.prologues, tracer.epilogues);
    isolate()->SetEmbedderHeapTracer(nullptr);
}

TEST_F(V8CompatSafety, TracedPrimitiveValuesSurviveCollections)
{
    V8CrossHeapTracer tracer;
    isolate()->SetEmbedderHeapTracer(&tracer);
    v8::Local<v8::Value> values[] = { v8::Undefined(isolate()), v8::Null(isolate()),
                                      v8::Boolean::New(isolate(), true), v8::Integer::New(isolate(), 42),
                                      v8::Number::New(isolate(), 1.25), str("traced string") };
    std::vector<v8::TracedGlobal<v8::Value>> handles;
    for (auto value : values)
        handles.emplace_back(isolate(), value);
    collectV8WeakObjects(isolate());
    for (size_t i = 0; i < handles.size(); ++i) {
        ASSERT_FALSE(handles[i].IsEmpty());
        EXPECT_TRUE(handles[i].Get(isolate())->Equals(context, values[i]).FromJust());
    }
    isolate()->SetEmbedderHeapTracer(nullptr);
    collectV8WeakObjects(isolate());
    for (auto& handle : handles)
        EXPECT_FALSE(handle.IsEmpty());
}

TEST_F(V8CompatSafety, IsolateDisposalFinalizesRetainedWrappers)
{
    struct Native {
        v8::TracedGlobal<v8::Object> wrapper;
        int& finalized;
        Native(int& count)
            : finalized(count)
        {
        }
    };
    int finalized = 0;
    auto* native = new Native(finalized);
    v8::TracedGlobal<v8::Value> retained;
    v8::Isolate::CreateParams params;
    params.array_buffer_allocator_shared = m_allocator;
    auto* child = v8::Isolate::New(params);
    {
        v8::Isolate::Scope entered(child);
        v8::HandleScope handles(child);
        auto childContext = v8::Context::New(child);
        v8::Context::Scope contextScope(childContext);
        auto object = v8::Object::New(child);
        retained.Reset(child, object);
        native->wrapper.Reset(child, object);
        native->wrapper.SetFinalizationCallback(native, [](const v8::WeakCallbackInfo<void>& info) {
            auto* native = static_cast<Native*>(info.GetParameter());
            ++native->finalized;
            delete native;
        });
    }
    child->Dispose();
    EXPECT_EQ(finalized, 1);
    EXPECT_TRUE(retained.IsEmpty());
    collectV8WeakObjects(isolate());
    EXPECT_EQ(finalized, 1);
}

class V8LambdaTask final : public v8::Task {
public:
    explicit V8LambdaTask(std::function<void()> run)
        : m_run(std::move(run))
    {
    }
    void Run() override { m_run(); }

private:
    std::function<void()> m_run;
};

TEST_F(V8CompatSafety, TracingRetainsCopiedArgumentsAndUpdatesCompletedEvents)
{
    namespace tracing = v8::platform::tracing;
    struct Controller final : tracing::TracingController {
        int64_t CurrentTimestampMicroseconds() override { return clock; }
        int64_t CurrentCpuTimestampMicroseconds() override { return clock / 2; }
        int64_t clock = 12;
    };
    std::ostringstream json;
    {
        auto platform = v8::platform::NewSingleThreadedDefaultPlatform();
        auto owned = std::make_unique<Controller>();
        auto& controller = *owned;
        v8::platform::SetTracingController(platform.get(), owned.release());
        EXPECT_EQ(&controller, platform->GetTracingController());
        v8::platform::SetTracingController(platform.get(), &controller);
        auto* group = controller.GetCategoryGroupEnabled("host,v8");
        EXPECT_EQ(0, *group);
        auto* writer = tracing::TraceWriter::CreateJSONTraceWriter(json);
        EXPECT_EQ("{\"traceEvents\":[", json.str());
        auto* buffer = tracing::TraceBuffer::CreateTraceBufferRingBuffer(1, writer);
        controller.Initialize(buffer);
        controller.StartTracing(tracing::TraceConfig::CreateDefaultTraceConfig());
        EXPECT_NE(0, *group);
        EXPECT_EQ(0, *controller.GetCategoryGroupEnabled("host"));
        char name[] = "decode";
        char message[] = "line\n";
        const char* keys[] = { "label", "n" };
        uint8_t types[] = { 6, 3 };
        uint64_t args[] = { reinterpret_cast<uintptr_t>(message), static_cast<uint64_t>(-4) };
        auto id = controller.AddTraceEvent('X', group, name, "scope", 42, 0, 2, keys, types, args, nullptr, 3);
        name[0] = message[0] = 'X';
        controller.clock = 42;
        controller.UpdateTraceEventDuration(group, name, id);
        controller.StopTracing();
        EXPECT_EQ(0, *group);
        controller.StopTracing();
    }
    expose("trace", v8::JSON::Parse(context, str(json.str().c_str())).ToLocalChecked());
    EXPECT_EQ("true", text(eval(R"(
        trace.traceEvents.length === 1 && trace.traceEvents.every(e =>
            e.name === 'decode' && e.cat === 'host,v8' && e.dur === 30 &&
            e.tdur === 15 && e.id === '0x2a' && e.scope === 'scope' &&
            e.args.label === 'line\n' && e.args.n === -4)
    )")));
}

TEST_F(V8CompatSafety, TraceRingRejectsHandlesForOverwrittenChunks)
{
    namespace tracing = v8::platform::tracing;
    struct Writer final : tracing::TraceWriter {
        void AppendTraceEvent(tracing::TraceObject* event) override { ids.push_back(event->id()); }
        void Flush() override { ++flushes; }
        std::vector<uint64_t> ids;
        int flushes = 0;
    };
    auto* writer = new Writer;
    std::unique_ptr<tracing::TraceBuffer> ring(tracing::TraceBuffer::CreateTraceBufferRingBuffer(2, writer));
    uint64_t first = 0;
    uint64_t last = 0;
    for (uint64_t i = 0; i < 130; ++i) {
        auto* event = ring->AddTraceEvent(&last);
        ASSERT_NE(nullptr, event);
        EXPECT_EQ(nullptr, event->name());
        event->Initialize('i', nullptr, "slot", nullptr, i, 0, 0, nullptr, nullptr, nullptr, nullptr, 0, i, 0);
        if (i == 0)
            first = last;
    }
    EXPECT_EQ(nullptr, ring->GetEventByHandle(first));
    ASSERT_NE(nullptr, ring->GetEventByHandle(last));
    EXPECT_EQ(129u, ring->GetEventByHandle(last)->id());
    EXPECT_TRUE(ring->Flush());
    EXPECT_TRUE(ring->Flush());
    EXPECT_EQ(2, writer->flushes);
    ASSERT_EQ(66u, writer->ids.size());
    EXPECT_EQ(64u, writer->ids.front());
    EXPECT_EQ(129u, writer->ids.back());
}

TEST_F(V8CompatSafety, SingleThreadedPlatformPumpsOnlyForegroundWork)
{
    auto platform = v8::platform::NewSingleThreadedDefaultPlatform(v8::platform::IdleTaskSupport::kEnabled);
    EXPECT_EQ(0, platform->NumberOfWorkerThreads());
    EXPECT_TRUE(platform->IdleTasksEnabled(isolate()));
    int calls = 0;
    platform->GetForegroundTaskRunner(isolate())->PostTask(std::make_unique<V8LambdaTask>([&] { ++calls; }));
    EXPECT_EQ(0, calls);
    EXPECT_TRUE(v8::platform::PumpMessageLoop(platform.get(), isolate()));
    EXPECT_EQ(1, calls);
    v8::platform::NotifyIsolateShutdown(platform.get(), isolate());
}

TEST_F(V8CompatSafety, ForegroundTasksRespectThreadAndNesting)
{
    auto platform = v8::platform::NewDefaultPlatform(2);
    auto* allocator = platform->GetZoneBackingAllocator();
    ASSERT_NE(allocator, nullptr);
    auto* allocation = allocator->GetMallocFn()(128);
    ASSERT_NE(allocation, nullptr);
    allocator->GetFreeFn()(allocation);
    auto runner = platform->GetForegroundTaskRunner(isolate());
    auto owner = std::this_thread::get_id();
    std::vector<int> order;
    auto* instance = isolate();
    std::thread posting([&] {
        runner->PostTask(std::make_unique<V8LambdaTask>([&] {
            EXPECT_EQ(std::this_thread::get_id(), owner);
            order.push_back(1);
            runner->PostNonNestableTask(std::make_unique<V8LambdaTask>([&] { order.push_back(3); }));
            runner->PostTask(std::make_unique<V8LambdaTask>([&] { order.push_back(2); }));
            EXPECT_TRUE(v8::platform::PumpMessageLoop(platform.get(), instance));
            EXPECT_FALSE(v8::platform::PumpMessageLoop(platform.get(), instance));
        }));
        EXPECT_FALSE(v8::platform::PumpMessageLoop(platform.get(), instance));
    });
    posting.join();
    EXPECT_TRUE(order.empty());
    EXPECT_TRUE(v8::platform::PumpMessageLoop(platform.get(), instance));
    EXPECT_EQ(order, (std::vector<int>{ 1, 2 }));
    EXPECT_TRUE(v8::platform::PumpMessageLoop(platform.get(), instance));
    EXPECT_EQ(order, (std::vector<int>{ 1, 2, 3 }));
    runner->PostDelayedTask(std::make_unique<V8LambdaTask>([&] { order.push_back(4); }), 0.02);
    EXPECT_TRUE(v8::platform::PumpMessageLoop(platform.get(), instance,
                                              v8::platform::MessageLoopBehavior::kWaitForWork));
    EXPECT_EQ(order.back(), 4);
    runner->PostTask(std::make_unique<V8LambdaTask>([&] { ADD_FAILURE() << "Task after shutdown"; }));
    v8::platform::NotifyIsolateShutdown(platform.get(), instance);
    runner->PostTask(std::make_unique<V8LambdaTask>([&] { ADD_FAILURE() << "Post after shutdown"; }));
    EXPECT_FALSE(v8::platform::PumpMessageLoop(platform.get(), instance));
}

#if defined(__linux__)
TEST_F(V8CompatSafety, PageAllocatorPreservesAdjacentAndSharedMappings)
{
    auto platform = v8::platform::NewDefaultPlatform(1);
    auto* allocator = platform->GetPageAllocator();
    ASSERT_NE(allocator, nullptr);
    using Pages = v8::PageAllocator;
    const auto unit = allocator->AllocatePageSize();
    ASSERT_NE(unit, 0u);
    EXPECT_EQ(unit % allocator->CommitPageSize(), 0u);
    const auto length = 3 * unit;
    v8::Optional<void*> storage;
    if (auto* pages = allocator->AllocatePages(nullptr, length, 8 * unit, Pages::kNoAccess))
        storage = pages;
    ASSERT_TRUE(storage);
    auto* bytes = static_cast<uint8_t*>(storage.value());
    EXPECT_EQ(reinterpret_cast<uintptr_t>(bytes) % (8 * unit), 0u);
    ASSERT_TRUE(allocator->SetPermissions(bytes, length, Pages::kReadWrite));
    bytes[0] = 17;
    bytes[unit] = 35;
    ASSERT_TRUE(allocator->DecommitPages(bytes, unit));
    ASSERT_TRUE(allocator->SetPermissions(bytes, unit, Pages::kReadWrite));
    EXPECT_EQ(bytes[0], 0);
    EXPECT_EQ(bytes[unit], 35);
    ASSERT_TRUE(allocator->ReleasePages(bytes, length, 2 * unit));
    if (allocator->CanAllocateSharedPages()) {
        auto shared = allocator->AllocateSharedPages(unit, bytes + unit);
        ASSERT_TRUE(shared);
        EXPECT_EQ(shared->GetSize(), unit);
        EXPECT_FALSE(shared->RemapTo(bytes + unit));
        EXPECT_FALSE(allocator->ReserveForSharedMemoryMapping(bytes + unit, unit));
        bytes[unit] = 7;
        EXPECT_EQ(static_cast<uint8_t*>(shared->GetMemory())[0], 35);
        // Reuse the released tail only if it is still free.
        if (allocator->ReserveForSharedMemoryMapping(bytes + unit * 2, unit)) {
            auto mapping = shared->RemapTo(bytes + unit * 2);
            ASSERT_TRUE(mapping);
            shared.reset();
            EXPECT_EQ(mapping->GetMemory(), bytes + unit * 2);
            EXPECT_EQ(static_cast<uint8_t*>(mapping->GetMemory())[0], 35);
        }
    }
    EXPECT_TRUE(allocator->FreePages(bytes, unit * 2));
}
#endif

TEST_F(V8CompatSafety, PlatformRunsIdleWorkerAndJobTasks)
{
    auto platform = v8::platform::NewDefaultPlatform(2, v8::platform::IdleTaskSupport::kEnabled);
    class Idle final : public v8::IdleTask {
    public:
        Idle(bool& ran, double start)
            : m_ran(ran)
            , m_start(start)
        {
        }
        void Run(double deadline) override
        {
            EXPECT_GT(deadline, m_start);
            m_ran = true;
        }

    private:
        bool& m_ran;
        double m_start;
    };
    bool idleRan = false;
    platform->GetForegroundTaskRunner(isolate())->PostIdleTask(
        std::make_unique<Idle>(idleRan, platform->MonotonicallyIncreasingTime()));
    EXPECT_FALSE(idleRan);
    v8::platform::RunIdleTasks(platform.get(), isolate(), 0.1);
    EXPECT_TRUE(idleRan);
    std::promise<std::thread::id> completed;
    auto future = completed.get_future();
    platform->CallDelayedOnWorkerThread(std::make_unique<V8LambdaTask>([&] {
                                            completed.set_value(std::this_thread::get_id());
                                        }),
                                        0.01);
    ASSERT_EQ(future.wait_for(std::chrono::seconds(3)), std::future_status::ready);
    EXPECT_NE(future.get(), std::this_thread::get_id());
    class Job final : public v8::JobTask {
    public:
        explicit Job(std::atomic<int>& completed)
            : m_completed(completed)
        {
        }
        void Run(v8::JobDelegate* delegate) override
        {
            EXPECT_LT(delegate->GetTaskId(), 2);
            if (!delegate->ShouldYield() && m_remaining.fetch_sub(1) > 0)
                ++m_completed;
        }
        size_t GetMaxConcurrency(size_t) const override { return m_remaining > 0 ? 2 : 0; }

    private:
        std::atomic<int> m_remaining{ 128 };
        std::atomic<int>& m_completed;
    };
    std::atomic<int> jobs{ 0 };
    auto job = platform->PostJob(v8::TaskPriority::kUserVisible, std::make_unique<Job>(jobs));
    job->Join();
    EXPECT_EQ(jobs, 128);
    EXPECT_FALSE(job->IsActive());
    EXPECT_FALSE(job->IsValid());
    platform->CallDelayedOnWorkerThread(std::make_unique<V8LambdaTask>([] {
                                            ADD_FAILURE() << "Delayed task should be discarded at shutdown";
                                        }),
                                        3600);
    platform.reset();
}

TEST_F(V8CompatSafety, JoiningAndDetachingJobsRespectCallbackLifetime)
{
    auto platform = v8::platform::NewDefaultPlatform(1);
    class Single final : public v8::JobTask {
    public:
        explicit Single(std::atomic<bool>& ran)
            : m_ran(ran)
        {
        }
        void Run(v8::JobDelegate* delegate) override
        {
            EXPECT_TRUE(delegate->IsJoiningThread());
            EXPECT_EQ(delegate->GetTaskId(), 0);
            m_ran = true;
            delegate->NotifyConcurrencyIncrease();
        }
        size_t GetMaxConcurrency(size_t) const override { return m_ran ? 0 : 1; }

    private:
        std::atomic<bool>& m_ran;
    };
    std::atomic<bool> ran{ false };
    auto lazy = platform->CreateJob(v8::TaskPriority::kUserVisible, std::make_unique<Single>(ran));
    EXPECT_TRUE(lazy->IsActive());
    EXPECT_FALSE(ran);
    lazy->Join();
    EXPECT_FALSE(lazy->IsValid());
    EXPECT_TRUE(ran);

    struct Barrier {
        std::promise<void> started;
        std::promise<void> resume;
        std::promise<bool> finished;
    };
    class Blocking final : public v8::JobTask {
    public:
        explicit Blocking(std::shared_ptr<Barrier> barrier)
            : m_barrier(std::move(barrier))
        {
        }
        void Run(v8::JobDelegate* delegate) override
        {
            m_barrier->started.set_value();
            m_barrier->resume.get_future().wait_for(std::chrono::seconds(3));
            m_barrier->finished.set_value(delegate->ShouldYield());
        }
        size_t GetMaxConcurrency(size_t) const override { return 1; }

    private:
        std::shared_ptr<Barrier> m_barrier;
    };
    auto barrier = std::make_shared<Barrier>();
    auto detached = platform->PostJob(v8::TaskPriority::kBestEffort, std::make_unique<Blocking>(barrier));
    ASSERT_EQ(barrier->started.get_future().wait_for(std::chrono::seconds(3)), std::future_status::ready);
    detached->CancelAndDetach();
    EXPECT_FALSE(detached->IsValid());
    detached.reset();
    barrier->resume.set_value();
    auto finished = barrier->finished.get_future();
    ASSERT_EQ(finished.wait_for(std::chrono::seconds(3)), std::future_status::ready);
    EXPECT_TRUE(finished.get());
}

TEST_F(V8CompatSafety, DictionaryInstancesPreserveAbsentKeysAndShapes)
{
    v8::Global<v8::DictionaryTemplate> saved;
    {
        v8::HandleScope scope(isolate());
        const std::string_view keys[] = { "a", "missing", "__proto__", "u", std::string_view("x\0y", 3) };
        saved.Reset(isolate(), v8::DictionaryTemplate::New(isolate(), keys));
    }
    auto dictionary = saved.Get(isolate());
    v8::MaybeLocal<v8::Value> fields[] = { str("ok"), {}, v8::True(isolate()), v8::Undefined(isolate()), str("bar") };
    auto first = dictionary->NewInstance(context, fields);
    auto second = dictionary->NewInstance(context, fields);
    expose("dict", first);
    EXPECT_TRUE(eval("Object.getPrototypeOf(dict) === Object.prototype && dict.__proto__ === true && dict.a === 'ok'")->IsTrue());
    EXPECT_TRUE(eval("!('missing' in dict) && Object.hasOwn(dict, 'u') && dict['x\\0y'] === 'bar'")->IsTrue());
    v8::TypecheckWitness witness(isolate());
    EXPECT_FALSE(witness.Matches(first));
    witness.Update(first);
    EXPECT_TRUE(witness.Matches(first));
    EXPECT_TRUE(witness.Matches(second));
    eval("dict.newKey = 1");
    EXPECT_FALSE(witness.Matches(first));
    EXPECT_TRUE(witness.Matches(second));
    witness.Update(eval("({ a: 1 })"));
    EXPECT_FALSE(witness.Matches(eval("Object.create(null, { a: { value: 1 } })")));
    EXPECT_FALSE(witness.Matches(eval("new Proxy({}, { getPrototypeOf() { throw 42 } })")));
}

TEST_F(V8CompatSafety, PersistentTraitsControlSlotLifetime)
{
    auto used = [&]() {
        v8::HeapStatistics stats;
        isolate()->GetHeapStatistics(&stats);
        return stats.used_global_handles_size();
    };
    auto value = v8::Object::New(isolate());
    auto initial = used();
    {
        v8::Persistent<v8::Object> manual(isolate(), value);
        const v8::PersistentBase<v8::Object>& base = manual;
        EXPECT_TRUE(value == base);
        v8::Global<v8::Object> automatic(isolate(), base);
        v8::Persistent<v8::Object, v8::CopyablePersistentTraits<v8::Object>> copy(manual);
        EXPECT_TRUE(automatic == copy);
        EXPECT_TRUE(copy == value);
        EXPECT_EQ(used(), initial + 3 * sizeof(void*));
    }
    // The non-resetting handle's slot survives until isolate disposal.
    EXPECT_EQ(used(), initial + sizeof(void*));
}

TEST_F(V8CompatSafety, CopiedPersistentAndTracedHandlesOwnSeparateSlots)
{
    auto value = v8::Object::New(isolate());
    v8::Persistent<v8::Value> original(isolate(), value);
    auto& typed = v8::Persistent<v8::Object>::Cast(original);
    v8::Persistent<v8::Object, v8::CopyablePersistentTraits<v8::Object>> copy(typed);
    auto assigned = copy;
    original.Reset();
    copy.Reset();
    EXPECT_TRUE(assigned.Get(isolate()) == value);
    assigned.Reset();

    v8::TracedReference<v8::Object> traced(isolate(), value);
    v8::TracedReference<v8::Value> another(traced);
    auto moved = std::move(traced);
    EXPECT_TRUE(traced.IsEmptyThreadSafe());
    EXPECT_FALSE(moved.IsEmptyThreadSafe());
    moved.Reset();
    const v8::TracedReferenceBase& base = another;
    EXPECT_TRUE(base.Get(isolate()) == value);
    another.Reset();
    EXPECT_TRUE(base.IsEmptyThreadSafe());
}

TEST_F(V8CompatSafety, NativeAccessorRejectsIncompatibleReceivers)
{
    auto ctor = v8::FunctionTemplate::New(isolate());
    auto signature = v8::AccessorSignature::New(isolate(), ctor);
    auto getter = [](v8::Local<v8::String>, const v8::PropertyCallbackInfo<v8::Value>& info) {
        info.GetReturnValue().Set(info.HolderV2() == info.This());
    };
    auto setter = [](v8::Local<v8::String>, v8::Local<v8::Value> value, const v8::PropertyCallbackInfo<void>& info) {
        auto* isolate = info.GetIsolate();
        info.This()->Set(isolate->GetCurrentContext(), v8::String::NewFromUtf8Literal(isolate, "seen"), value).Check();
    };
    ctor->InstanceTemplate()->SetAccessor(str("x"), getter, setter, {}, v8::DEFAULT, v8::None, signature);
    expose("host", ctor->GetFunction(context).ToLocalChecked()->NewInstance(context).ToLocalChecked());
    EXPECT_TRUE(eval("host.x")->IsTrue());
    EXPECT_TRUE(eval("host.x = 7; host.seen === 7")->IsTrue());
    EXPECT_TRUE(eval("try { Reflect.get(host, 'x', {}); false } catch (e) { e instanceof TypeError }")->IsTrue());
    EXPECT_TRUE(eval("var other = {}; try { Reflect.set(host, 'x', 2, other); false } catch (e) { e instanceof TypeError && !('seen' in other) }")->IsTrue());
}

TEST_F(V8CompatSafety, ReceiverSignatureChecksTemplateInheritance)
{
    auto base = v8::FunctionTemplate::New(isolate());
    auto derived = v8::FunctionTemplate::New(isolate());
    derived->Inherit(base);
    auto method = v8::FunctionTemplate::New(isolate(), [](const v8::FunctionCallbackInfo<v8::Value>& info) { info.GetReturnValue().Set(42); }, {}, v8::Signature::New(isolate(), base));
    expose("Base", base->GetFunction(context).ToLocalChecked());
    expose("Derived", derived->GetFunction(context).ToLocalChecked());
    expose("method", method->GetFunction(context).ToLocalChecked());
    EXPECT_EQ(eval("method.call(new Base())")->Int32Value(context).FromJust(), 42);
    EXPECT_EQ(eval("method.call(new Derived())")->Int32Value(context).FromJust(), 42);
    EXPECT_EQ(text(eval("try { method.call({}); } catch(e) { e.name; }")), "TypeError");
    EXPECT_EQ(text(eval("try { method.call(new Proxy(new Base(), {})); } catch(e) { e.name; }")), "TypeError");
    EXPECT_EQ(text(eval("try { method.call(null); } catch(e) { e.name; }")), "TypeError");
}

TEST_F(V8CompatSafety, CallableProxyPreservesReceiverAndExceptions)
{
    auto proxy = eval("new Proxy(function(x) { return this.base + x; }, {})");
    ASSERT_TRUE(proxy->IsFunction());
    v8::Local<v8::Value> arguments[] = { v8::Integer::New(isolate(), 2) };
    auto result = proxy.As<v8::Function>()->Call(context, eval("({base: 40})"), 1, arguments);
    ASSERT_FALSE(result.IsEmpty());
    EXPECT_EQ(result.ToLocalChecked()->Int32Value(context).FromJust(), 42);
    auto revoked = eval("var rev = Proxy.revocable(function() {}, {}); rev.revoke(); rev.proxy;");
    ASSERT_TRUE(revoked->IsFunction());
    v8::TryCatch caught(isolate());
    EXPECT_TRUE(revoked.As<v8::Function>()->Call(context, context->Global(), 0, nullptr).IsEmpty());
    EXPECT_TRUE(caught.HasCaught());
}

TEST_F(V8CompatSafety, HostOptionsFollowTheExecutingScript)
{
    EXPECT_TRUE(isolate()->GetCurrentHostDefinedOptions().IsEmpty());
    auto read = v8::Function::New(context, [](const v8::FunctionCallbackInfo<v8::Value>& info) {
                    auto* isolate = info.GetIsolate();
                    auto options = isolate->GetCurrentHostDefinedOptions().ToLocalChecked().As<v8::PrimitiveArray>();
                    if (options->Length())
                        info.GetReturnValue().Set(options->Get(isolate, 0));
                }).ToLocalChecked();
    expose("read", read);
    auto options = v8::PrimitiveArray::New(isolate(), 1);
    options->Set(isolate(), 0, str("from script"));
    v8::ScriptOrigin origin(str("options.js"), 0, 0, false, 0, {}, false, false, false, options);
    v8::ScriptCompiler::Source source(str("function getOptions(){ return read() }"), origin);
    v8::ScriptCompiler::Compile(context, &source).ToLocalChecked()->Run(context).ToLocalChecked();
    EXPECT_EQ(text(eval("getOptions()")), "from script");
    EXPECT_TRUE(eval("read()")->IsUndefined());
}

TEST_F(V8CompatSafety, ErrorOptionsInstallNonEnumerableInheritedCauses)
{
    auto options = eval("Object.create({ get cause() { return 42; } })");
    expose("failure", v8::Exception::TypeError(str("failure"), options));
    EXPECT_TRUE(eval("failure instanceof TypeError && failure.cause === 42 && !Object.keys(failure).includes('cause')")->IsTrue());
    expose("empty", v8::Exception::Error(str("failure"), eval("({ cause: undefined })")));
    EXPECT_TRUE(eval("Object.hasOwn(empty, 'cause') && empty.cause === undefined")->IsTrue());
}

#if !defined(ESCARGOT_V8_COMPAT_COBALT)
TEST_F(V8CompatSafety, InternalFieldsRetainModuleRequestsAndBoundScriptsAcrossScopes)
{
    auto shape = v8::ObjectTemplate::New(isolate());
    shape->SetInternalFieldCount(3);
    auto object = shape->NewInstance(context).ToLocalChecked();
    {
        v8::HandleScope handles(isolate());
        auto other = v8::Context::New(isolate());
        v8::Context::Scope scope(other);
        v8::ScriptOrigin origin(str("main.mjs"), 0, 0, false, -1, {}, false, false, true);
        v8::ScriptCompiler::Source source(str("import x from 'dep'; export default x"), origin);
        auto module = v8::ScriptCompiler::CompileModule(isolate(), &source).ToLocalChecked();
        object->SetInternalField(0, module);
        object->SetInternalField(1, module->GetModuleRequests());
        other->Global()->Set(other, str("count"), v8::Integer::New(isolate(), 5)).Check();
        auto script = v8::Script::Compile(other, str("++count")).ToLocalChecked();
        object->SetInternalField(2, script);
        EXPECT_TRUE(object->GetInternalField(0) == module);
    }
    isolate()->LowMemoryNotification();
    EXPECT_TRUE(object->GetInternalField(0)->IsModule());
    auto requests = object->GetInternalField(1).As<v8::FixedArray>();
    ASSERT_EQ(requests->Length(), 1);
    EXPECT_EQ(text(requests->Get(context, 0).As<v8::ModuleRequest>()->GetSpecifier()), "dep");
    auto data = object->GetInternalField(2);
    ASSERT_TRUE(data->IsValue());
    auto fn = data.As<v8::Function>();
    EXPECT_TRUE(fn == data);
    EXPECT_EQ(text(fn->FunctionProtoToString(context).ToLocalChecked()), "++count");
    EXPECT_EQ(text(fn->Call(context, context->Global(), 0, nullptr).ToLocalChecked()), "6");
    EXPECT_EQ(text(data.As<v8::Script>()->Run(context).ToLocalChecked()), "7");
    int token = 0;
    object->SetAlignedPointerInInternalField(0, &token);
    EXPECT_EQ(object->GetAlignedPointerFromInternalField(isolate(), 0), &token);
}
#endif

TEST_F(V8CompatSafety, ErrorSettingsReadDataWithoutCallingAccessors)
{
    EXPECT_EQ(isolate()->GetStackTraceLimit(), 10);
    eval("Error.stackTraceLimit = 3.5");
    EXPECT_EQ(isolate()->GetStackTraceLimit(), 3);
    eval("Error.stackTraceLimit = -1");
    EXPECT_EQ(isolate()->GetStackTraceLimit(), 0);
    eval("var calls = 0; Object.defineProperty(Error, 'stackTraceLimit', { get() { ++calls; } })");
    EXPECT_EQ(isolate()->GetStackTraceLimit(), 10);
    EXPECT_EQ(eval("calls")->Int32Value(context).FromJust(), 0);
    auto symbol = eval("Symbol.for('cached')");
    isolate()->ClearCachesForTesting();
    EXPECT_TRUE(symbol->StrictEquals(eval("Symbol.for('cached')")));
    v8::TryCatch caught(isolate());
    isolate()->ThrowError("error");
    ASSERT_TRUE(caught.HasCaught());
    EXPECT_EQ(text(caught.Exception()), "Error: error");
}

TEST_F(V8CompatSafety, NumericHandlesSupportContextFreeExtraction)
{
    auto number = v8::Number::New(isolate(), -4294967297.5);
    EXPECT_DOUBLE_EQ(number->NumberValue({}).FromJust(), -4294967297.5);
    EXPECT_EQ(number->Int32Value({}).FromJust(), -1);
    EXPECT_EQ(number->Uint32Value({}).FromJust(), UINT32_MAX);
    EXPECT_EQ(number->IntegerValue({}).FromJust(), -4294967297LL);
    EXPECT_EQ(v8::Number::New(isolate(), 1e100)->IntegerValue({}).FromJust(), INT64_MAX);
    EXPECT_EQ(v8::Number::New(isolate(), -1e100)->IntegerValue({}).FromJust(), INT64_MIN);
    EXPECT_EQ(eval("NaN")->IntegerValue({}).FromJust(), 0);
    EXPECT_EQ(v8::Array::New(isolate(), -1)->Length(), 0u);
}

TEST_F(V8CompatSafety, NativeHandlersDoNotInterceptAnEnclosingJavaScriptCatch)
{
    auto callback = v8::Function::New(context, [](const v8::FunctionCallbackInfo<v8::Value>& info) {
                        auto* isolate = info.GetIsolate();
                        v8::TryCatch outer(isolate);
                        {
                            v8::TryCatch inner(isolate);
                            isolate->ThrowException(info[0]);
                            ASSERT_TRUE(inner.HasCaught());
                            inner.ReThrow();
                        }
                        ASSERT_TRUE(outer.HasCaught());
                        if (info[1]->IsTrue()) {
                            outer.ReThrow();
                            return;
                        }
                        auto value = outer.Exception();
                        outer.Reset();
                        info.GetReturnValue().Set(value);
                    }).ToLocalChecked();
    expose("nativeThrow", callback);
    v8::TryCatch top(isolate());
    EXPECT_EQ(text(eval("nativeThrow('handled', false)")), "handled");
    EXPECT_EQ(text(eval("try { nativeThrow('rethrown', true) } catch (e) { e }")), "rethrown");
    EXPECT_FALSE(top.HasCaught());
    EXPECT_TRUE(run("nativeThrow('uncaught', true)", context).IsEmpty());
    ASSERT_TRUE(top.HasCaught());
    EXPECT_EQ(text(top.Exception()), "uncaught");
}

TEST_F(V8CompatSafety, StrictPropertyErrorsDistinguishMissingAndReadOnly)
{
    eval("var frozen = Object.freeze({ x: 1 })");
    EXPECT_EQ(text(eval("'use strict'; try { frozen.y = 2 } catch (e) { e.message }")), "Cannot add property y, object is not extensible");
    EXPECT_EQ(text(eval("'use strict'; try { delete frozen.x } catch (e) { e.message }")), "Cannot delete property 'x' of #<Object>");
    eval("var child = Object.preventExtensions(Object.create(frozen))");
    EXPECT_EQ(text(eval("'use strict'; try { child.x = 2 } catch (e) { e.message }")), "Cannot assign to read only property 'x' of object '#<Object>'");
}

TEST_F(V8CompatSafety, ThrownObjectIsFormattedOnlyWhenReporting)
{
    expose("throwNative", v8::Function::New(context, [](const v8::FunctionCallbackInfo<v8::Value>& info) {
                              info.GetIsolate()->ThrowException(info[0]);
                          }).ToLocalChecked());
    EXPECT_TRUE(eval("var formats = 0; var error = { toString() { ++formats; return 'error'; } };"
                     "try { throwNative(error); } catch (e) { e === error && formats === 0; }")
                    ->BooleanValue(isolate()));
    v8::TryCatch caught(isolate());
    isolate()->ThrowException(str("outside JavaScript"));
    ASSERT_TRUE(caught.HasCaught());
    EXPECT_EQ(text(caught.Message()->Get()), "Uncaught outside JavaScript");
}

TEST_F(V8CompatSafety, ExtensionsRespectDependenciesScopesAndSourceText)
{
    struct Native : v8::Extension {
        explicit Native(const char** deps)
            : Extension("escargot/native",
                        "events.push('extension'); let lexical = 'ok';"
                        "const text = 'native function text();';"
                        "const regex = /native function example/;"
                        "native /* host */ function echo();"
                        "function later(x) { native function local(); return local(x); }"
                        "events.push(echo(42));",
                        1, deps)
        {
        }

        v8::Local<v8::FunctionTemplate> GetNativeFunctionTemplate(v8::Isolate* isolate, v8::Local<v8::String> name) override
        {
            ++*static_cast<int*>(isolate->GetData(0));
            return v8::FunctionTemplate::New(isolate, [](const v8::FunctionCallbackInfo<v8::Value>& args) {
                args.GetReturnValue().Set(args[0]);
            });
        }
    };
    int requests = 0;
    isolate()->SetData(0, &requests);
    static const char* deps[] = { "escargot/dependency" };
    v8::RegisterExtension(std::make_unique<v8::Extension>(deps[0], "var events = ['base']"));
    v8::RegisterExtension(std::make_unique<Native>(deps));
    const char* names[] = { "escargot/native", deps[0], "escargot/native" };
    v8::ExtensionConfiguration extensions(3, names);
    for (int i = 0; i < 2; ++i) {
        auto other = v8::Context::New(isolate(), &extensions);
        ASSERT_FALSE(other.IsEmpty());
        isolate()->LowMemoryNotification();
        EXPECT_EQ(text(run("[events, lexical, text, regex.source, typeof local, later(7), echo.name].join('|')", other).ToLocalChecked()),
                  "base,extension,42|ok|native function text();|native function example|undefined|7|echo");
    }
    EXPECT_EQ(requests, 2);
    isolate()->SetData(0, nullptr);
    EXPECT_EQ(text(eval("typeof echo")), "undefined");
    v8::TryCatch caught(isolate());
    EXPECT_TRUE(v8::Script::Compile(context, str("native function echo();")).IsEmpty());
    EXPECT_TRUE(caught.HasCaught());
}

TEST_F(V8CompatSafety, InvalidExtensionGraphsDoNotConsumeDetachedGlobals)
{
    static const char* deps[] = { "escargot/cycle" };
    v8::RegisterExtension(std::make_unique<v8::Extension>(deps[0], nullptr, 1, deps));
    auto target = v8::Context::New(isolate());
    auto proxy = target->Global();
    target->DetachGlobal();
    v8::ExtensionConfiguration cycle(1, deps);
    EXPECT_TRUE(v8::Context::New(isolate(), &cycle, {}, proxy).IsEmpty());
    const char* names[] = { "escargot/missing" };
    v8::ExtensionConfiguration missing(1, names);
    EXPECT_TRUE(v8::Context::New(isolate(), &missing, {}, proxy).IsEmpty());
    auto fresh = v8::Context::New(isolate(), nullptr, {}, proxy);
    ASSERT_FALSE(fresh.IsEmpty());
    EXPECT_EQ(fresh->Global(), proxy);
}

TEST_F(V8CompatSafety, IncumbentContextFollowsScriptAndBackupScopes)
{
    auto other = v8::Context::New(isolate());
    auto callback = v8::Function::New(other, [](const v8::FunctionCallbackInfo<v8::Value>& info) {
                        auto* isolate = info.GetIsolate();
                        auto incumbent = isolate->GetIncumbentContext();
                        auto current = isolate->GetCurrentContext();
                        {
                            v8::Context::BackupIncumbentScope fallback(current);
                            EXPECT_EQ(isolate->GetIncumbentContext(), current);
                        }
                        EXPECT_EQ(isolate->GetIncumbentContext(), incumbent);
                        info.GetReturnValue().Set(incumbent->Global());
                    }).ToLocalChecked();
    expose("incumbent", callback);
    EXPECT_EQ(isolate()->GetIncumbentContext(), context);
    {
        v8::Context::BackupIncumbentScope backup(other);
        EXPECT_EQ(isolate()->GetIncumbentContext(), other);
        EXPECT_EQ(callback->Call(context, context->Global(), 0, nullptr).ToLocalChecked(), other->Global());
        EXPECT_EQ(eval("incumbent()"), context->Global());
    }
    EXPECT_EQ(isolate()->GetIncumbentContext(), context);
}

TEST_F(V8CompatSafety, AbortScriptExecutionUsesTheEntryContext)
{
    auto other = v8::Context::New(isolate());
    auto function = eval("globalThis.calls = 0; (() => ++calls)").As<v8::Function>();
    auto object = eval("({ value: 42, get answer() { return ++calls } })").As<v8::Object>();
    int aborted = 0;
    isolate()->SetData(0, &aborted);
    context->SetAbortScriptExecution([](v8::Isolate* isolate, v8::Local<v8::Context> target) {
        EXPECT_EQ(isolate->GetCurrentContext(), target);
        ++*static_cast<int*>(isolate->GetData(0));
    });
    {
        v8::TryCatch caught(isolate());
        EXPECT_TRUE(run("++calls", context).IsEmpty());
        ASSERT_TRUE(caught.HasCaught());
        EXPECT_FALSE(caught.HasTerminated());
        EXPECT_EQ(text(caught.Exception()), "illegal access");
        caught.Reset();
        EXPECT_TRUE(object->Get(context, str("answer")).IsEmpty());
        EXPECT_TRUE(caught.HasCaught());
    }
    EXPECT_EQ(text(object->Get(context, str("value")).ToLocalChecked()), "42");
    EXPECT_EQ(text(function->Call(other, object, 0, nullptr).ToLocalChecked()), "1");
    EXPECT_EQ(aborted, 2);
    context->SetAbortScriptExecution(nullptr);
    isolate()->SetData(0, nullptr);
    EXPECT_EQ(text(eval("++calls")), "2");
}

TEST_F(V8CompatSafety, RemoteObjectsExposeOnlyTheirAccessHandlers)
{
    auto constructor = v8::FunctionTemplate::New(isolate());
    auto shape = constructor->InstanceTemplate();
    shape->SetInternalFieldCount(1);
    shape->Set(str("ordinary"), str("local"));
    shape->SetAccessCheckCallbackAndHandler(
        [](v8::Local<v8::Context>, v8::Local<v8::Object>, v8::Local<v8::Value>) { return false; },
        v8::NamedPropertyHandlerConfiguration([](v8::Local<v8::Name> key, const v8::PropertyCallbackInfo<v8::Value>& info) {
            if (key->StrictEquals(v8::String::NewFromUtf8Literal(info.GetIsolate(), "name")))
                info.GetReturnValue().Set(v8::String::NewFromUtf8Literal(info.GetIsolate(), "remote"));
        }),
        {});

    auto instance = constructor->NewRemoteInstance().ToLocalChecked();
    auto proxy = v8::Context::NewRemoteContext(isolate(), shape).ToLocalChecked();
    EXPECT_TRUE(instance->GetPrototype()->IsNull());
    EXPECT_TRUE(proxy->GetPrototype()->IsObject());
    for (auto object : { instance, proxy }) {
        EXPECT_TRUE(constructor->HasInstance(object));
        EXPECT_TRUE(object->GetCreationContext().IsEmpty());
        EXPECT_EQ(object->InternalFieldCount(), 1);
        expose("foreign", object);
        EXPECT_EQ(text(eval("foreign.name")), "remote");
        EXPECT_TRUE(eval("try { foreign.ordinary; false } catch (e) { e instanceof TypeError }")->IsTrue());
    }
    auto local = v8::Context::New(isolate(), nullptr, shape, proxy);
    ASSERT_FALSE(local.IsEmpty());
    EXPECT_EQ(proxy, local->Global());
    EXPECT_EQ(proxy->GetCreationContext().ToLocalChecked(), local);
    EXPECT_EQ(text(run("ordinary", local).ToLocalChecked()), "local");
    EXPECT_EQ(v8::Context::NewRemoteContext(isolate(), shape, proxy).ToLocalChecked(), proxy);
    EXPECT_NE(proxy, local->Global());
    isolate()->LowMemoryNotification();
    EXPECT_EQ(text(eval("foreign.name")), "remote");
}

TEST_F(V8CompatSafety, TemplateAccessChecksAndCrossRealmInterceptors)
{
    struct Policy {
        bool allowed = false;
        int checks = 0;
        int failures = 0;
    } policy;
    auto payload = v8::External::New(isolate(), &policy);
    auto shape = v8::ObjectTemplate::New(isolate());
    shape->Set(str("secret"), str("private"));
    shape->SetAccessCheckCallbackAndHandler(
        [](v8::Local<v8::Context> caller, v8::Local<v8::Object> target, v8::Local<v8::Value> data) {
            auto* policy = static_cast<Policy*>(data.As<v8::External>()->Value());
            ++policy->checks;
            EXPECT_EQ(caller, target->GetIsolate()->GetCurrentContext());
            return policy->allowed;
        },
        v8::NamedPropertyHandlerConfiguration([](v8::Local<v8::Name> key, const v8::PropertyCallbackInfo<v8::Value>& info) {
            if (key->StrictEquals(v8::String::NewFromUtf8Literal(info.GetIsolate(), "name")))
                info.GetReturnValue().Set(info.Data());
        },
                                              nullptr, nullptr, nullptr, nullptr, str("public")),
        v8::IndexedPropertyHandlerConfiguration([](uint32_t index, const v8::PropertyCallbackInfo<v8::Value>& info) {
            if (index == 2)
                info.GetReturnValue().Set(42);
        }),
        payload);
    auto other = v8::Context::New(isolate(), nullptr, shape);
    ASSERT_FALSE(other.IsEmpty());
    EXPECT_EQ(policy.checks, 0);
    auto instance = shape->NewInstance(context).ToLocalChecked();
    isolate()->SetFailedAccessCheckCallbackFunction([](v8::Local<v8::Object>, v8::AccessType, v8::Local<v8::Value> data) {
        ++static_cast<Policy*>(data.As<v8::External>()->Value())->failures;
    });
    for (auto object : { instance, other->Global() }) {
        expose("guarded", object);
        EXPECT_EQ(text(eval("guarded.name + guarded[2]")), "public42");
        EXPECT_TRUE(eval("Object.getPrototypeOf(guarded) === null && !Object.keys(guarded).length")->IsTrue());
        EXPECT_TRUE(eval("try { guarded.secret; false } catch (e) { e instanceof TypeError }")->IsTrue());
        policy.allowed = true;
        EXPECT_EQ(text(eval("guarded.secret")), "private");
        policy.allowed = false;
    }
    EXPECT_EQ(policy.failures, 2);
    isolate()->SetFailedAccessCheckCallbackFunction(nullptr);
    other->SetSecurityToken(context->GetSecurityToken());
    EXPECT_EQ(text(eval("guarded.secret")), "private");
    auto method = v8::FunctionTemplate::New(isolate(), [](const v8::FunctionCallbackInfo<v8::Value>& info) {
        info.GetReturnValue().Set(7);
    });
    method->SetAcceptAnyReceiver(false);
    auto function = method->GetFunction(context).ToLocalChecked();
    v8::TryCatch caught(isolate());
    EXPECT_TRUE(function->Call(context, instance, 0, nullptr).IsEmpty());
    ASSERT_TRUE(caught.HasCaught());
    EXPECT_EQ(text(caught.Exception()), "TypeError: no access");
}

TEST_F(V8CompatSafety, AccessChecksApplyAgainWhenAnInterceptorReentersScript)
{
    bool blocked = false;
    auto flag = v8::External::New(isolate(), &blocked);
    auto shape = v8::ObjectTemplate::New(isolate());
    shape->Set(str("answer"), v8::Integer::New(isolate(), 42));
    shape->SetAccessCheckCallback([](v8::Local<v8::Context>, v8::Local<v8::Object>, v8::Local<v8::Value> data) {
        return !*static_cast<bool*>(data.As<v8::External>()->Value());
    },
                                  flag);
    shape->SetIndexedPropertyHandler([](uint32_t, const v8::PropertyCallbackInfo<v8::Value>& info) {
        auto* blocked = static_cast<bool*>(info.Data().As<v8::External>()->Value());
        *blocked = true;
        auto ctx = info.GetIsolate()->GetCurrentContext();
        auto code = v8::String::NewFromUtf8Literal(info.GetIsolate(), "try { guarded.answer } catch (e) { String(e) }");
        auto script = v8::Script::Compile(ctx, code).ToLocalChecked();
        info.GetReturnValue().Set(script->Run(ctx).ToLocalChecked());
        *blocked = false;
    },
                                     nullptr, nullptr, nullptr, nullptr, flag);
    expose("guarded", shape->NewInstance(context).ToLocalChecked());
    EXPECT_EQ(text(eval("guarded[0]")), "TypeError: no access");
    EXPECT_EQ(text(eval("guarded.answer")), "42");
}

TEST_F(V8CompatSafety, GlobalAccessFollowsTheCallingRealmAndTokenIdentity)
{
    auto other = v8::Context::New(isolate());
    auto proxy = other->Global();
    auto original = other->GetSecurityToken();
    ASSERT_EQ(proxy->GetPrototype(), original);
    EXPECT_NE(original, context->GetSecurityToken());
    expose("foreign", proxy);
    run("globalThis.answer = 42", other).ToLocalChecked();
    {
        v8::TryCatch caught(isolate());
        EXPECT_TRUE(proxy->Get(context, str("answer")).IsEmpty());
        ASSERT_TRUE(caught.HasCaught());
        EXPECT_EQ(text(caught.Exception()), "TypeError: no access");
    }
    EXPECT_EQ(text(eval("Object.keys(foreign).length + '/' + Object.getPrototypeOf(foreign)")), "0/null");
    EXPECT_EQ(proxy->Get(other, str("answer")).ToLocalChecked()->Int32Value(other).FromJust(), 42);
    auto token = v8::Object::New(isolate());
    context->SetSecurityToken(token);
    other->SetSecurityToken(token);
    isolate()->LowMemoryNotification();
    EXPECT_TRUE(eval("foreign.answer === 42 && foreign.globalThis === foreign")->IsTrue());
    other->UseDefaultSecurityToken();
    EXPECT_EQ(other->GetSecurityToken(), original);
    EXPECT_TRUE(eval("try { foreign.answer = 1; false } catch (e) { e instanceof TypeError }")->IsTrue());
}

TEST_F(V8CompatSafety, DetachedGlobalCanBeReusedWithoutTransferringTheOldRealm)
{
    auto other = v8::Context::New(isolate());
    auto proxy = other->Global();
    auto original = other->GetSecurityToken();
    run("var oldValue = 7", other).ToLocalChecked();
    other->DetachGlobal();
    EXPECT_EQ(other->Global(), original);
    EXPECT_TRUE(proxy->GetPrototype()->IsNull());
    EXPECT_TRUE(proxy->GetCreationContext().IsEmpty());
    EXPECT_TRUE(run("oldValue === 7", other).ToLocalChecked()->IsTrue());
    ASSERT_TRUE(run("try { globalThis.oldValue; false } catch (e) { e instanceof TypeError }", other).ToLocalChecked()->IsTrue());

    auto fresh = v8::Context::New(isolate(), nullptr, {}, proxy);
    ASSERT_FALSE(fresh.IsEmpty());
    EXPECT_EQ(fresh->Global(), proxy);
    EXPECT_NE(fresh->GetSecurityToken(), original);
    EXPECT_EQ(proxy->GetCreationContext().ToLocalChecked(), fresh);
    EXPECT_TRUE(run("typeof oldValue === 'undefined' && globalThis === this", fresh).ToLocalChecked()->IsTrue());
    other->DetachGlobal();
    EXPECT_EQ(fresh->Global(), proxy);
}

TEST_F(V8CompatSafety, GlobalTemplateHasSeparateProxyAndGlobalFields)
{
    auto constructor = v8::FunctionTemplate::New(isolate());
    auto instance = constructor->InstanceTemplate();
    instance->SetInternalFieldCount(2);
    instance->Set(str("answer"), v8::Integer::New(isolate(), 42));
    auto globalContext = v8::Context::New(isolate(), nullptr, instance);
    ASSERT_FALSE(globalContext.IsEmpty());
    v8::Context::Scope scope(globalContext);
    auto proxy = globalContext->Global();
    auto global = proxy->GetPrototype().As<v8::Object>();
    EXPECT_TRUE(proxy != global);
    EXPECT_TRUE(constructor->HasInstance(proxy));
    EXPECT_TRUE(constructor->HasInstance(global));
    alignas(void*) int first = 1, second = 2;
    proxy->SetAlignedPointerInInternalField(0, &first);
    global->SetAlignedPointerInInternalField(0, &second);
    EXPECT_EQ(proxy->GetAlignedPointerFromInternalField(0), &first);
    EXPECT_EQ(global->GetAlignedPointerFromInternalField(0), &second);
    EXPECT_EQ(run("answer", globalContext).ToLocalChecked()->Int32Value(globalContext).FromJust(), 42);
    EXPECT_TRUE(run("this === globalThis", globalContext).ToLocalChecked()->BooleanValue(isolate()));
}

TEST_F(V8CompatSafety, LateThenableCannotOverwriteApiSettlement)
{
    isolate()->SetMicrotasksPolicy(v8::MicrotasksPolicy::kExplicit);
    auto resolver = v8::Promise::Resolver::New(context).ToLocalChecked();
    auto thenable = eval("({ then(resolve) { globalThis.finish = resolve; } })");
    ASSERT_TRUE(resolver->Resolve(context, thenable).FromMaybe(false));
    EXPECT_EQ(resolver->GetPromise()->State(), v8::Promise::kPending);
    ASSERT_TRUE(resolver->Resolve(context, v8::Integer::New(isolate(), 7)).FromMaybe(false));
    isolate()->PerformMicrotaskCheckpoint();
    eval("finish(42)");
    isolate()->PerformMicrotaskCheckpoint();
    EXPECT_EQ(resolver->GetPromise()->State(), v8::Promise::kFulfilled);
    EXPECT_EQ(resolver->GetPromise()->Result()->Int32Value(context).FromJust(), 7);
    auto source = v8::Promise::Resolver::New(context).ToLocalChecked();
    auto target = v8::Promise::Resolver::New(context).ToLocalChecked();
    ASSERT_TRUE(target->Resolve(context, source->GetPromise()).FromMaybe(false));
    ASSERT_TRUE(target->Reject(context, str("wins")).FromMaybe(false));
    ASSERT_TRUE(source->Resolve(context, v8::Integer::New(isolate(), 42)).FromMaybe(false));
    isolate()->PerformMicrotaskCheckpoint();
    EXPECT_EQ(target->GetPromise()->State(), v8::Promise::kRejected);
    EXPECT_EQ(text(target->GetPromise()->Result()), "wins");
}

#endif // ESCARGOT_TEST_V8_COMPAT

} // namespace
#endif // ESCARGOT_TEST_V8_COMPAT
