/*
 * Copyright (c) 2019-present Samsung Electronics Co., Ltd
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

#include "Escargot.h"
#include "ExecutionPauser.h"
#include "runtime/GeneratorObject.h"
#include "runtime/AsyncGeneratorObject.h"
#include "runtime/ScriptAsyncFunctionObject.h"
#include "runtime/Environment.h"
#include "runtime/EnvironmentRecord.h"
#include "runtime/IteratorObject.h"
#include "runtime/PromiseObject.h"
#if defined(ESCARGOT_V8_COMPAT)
#include "parser/Script.h"
#include "runtime/VMInstance.h"
#endif
#include "interpreter/ByteCodeInterpreter.h"

namespace Escargot {

void ExecutionPauser::release()
{
    // Completion can bypass the normal scope pops, for example when a resumed
    // finally throws. No interpreter retains active completions after release.
    Optional<ExecutionState*> state = m_executionState;
    while (state) {
        if (state->hasRareData()) {
            state->rareData()->m_ownedControlFlowRecordStack.clearToDepth(0);
        }
        auto source = state->pauseSource();
        if (source && source.value() == this) {
            break;
        }
        state = state->parent();
    }
    m_executionState = nullptr;
    m_registerFile = nullptr;
    m_byteCodeBlock = nullptr;
    m_pausedCode.clear();
    m_pauseValue = nullptr;
    m_resumeValue = EncodedValue();
    m_promiseCapability.m_promise = nullptr;
    m_promiseCapability.m_resolveFunction = nullptr;
    m_promiseCapability.m_rejectFunction = nullptr;
}

COMPILE_ASSERT((int)ExecutionPauser::PauseReason::Yield == (int)ExecutionPause::Yield, "");
COMPILE_ASSERT((int)ExecutionPauser::PauseReason::Await == (int)ExecutionPause::Await, "");
COMPILE_ASSERT((int)ExecutionPauser::PauseReason::GeneratorsInitialize == (int)ExecutionPause::GeneratorsInitialize, "");

void* ExecutionPauser::operator new(size_t size)
{
    ASSERT(size == sizeof(ExecutionPauser));

    static MAY_THREAD_LOCAL bool typeInited = false;
    static MAY_THREAD_LOCAL GC_descr descr;
    if (!typeInited) {
        GC_word desc[GC_BITMAP_SIZE(ExecutionPauser)] = { 0 };
        GC_set_bit(desc, GC_WORD_OFFSET(ExecutionPauser, m_executionState));
        GC_set_bit(desc, GC_WORD_OFFSET(ExecutionPauser, m_sourceObject));
        GC_set_bit(desc, GC_WORD_OFFSET(ExecutionPauser, m_registerFile));
        GC_set_bit(desc, GC_WORD_OFFSET(ExecutionPauser, m_byteCodeBlock));
        GC_set_bit(desc, GC_WORD_OFFSET(ExecutionPauser, m_pausedCode));
        GC_set_bit(desc, GC_WORD_OFFSET(ExecutionPauser, m_pauseValue));
        GC_set_bit(desc, GC_WORD_OFFSET(ExecutionPauser, m_resumeValue));
        GC_set_bit(desc, GC_WORD_OFFSET(ExecutionPauser, m_promiseCapability.m_promise));
        GC_set_bit(desc, GC_WORD_OFFSET(ExecutionPauser, m_promiseCapability.m_resolveFunction));
        GC_set_bit(desc, GC_WORD_OFFSET(ExecutionPauser, m_promiseCapability.m_rejectFunction));
#ifdef ESCARGOT_DEBUGGER
        GC_set_bit(desc, GC_WORD_OFFSET(ExecutionPauser, m_promiseCapability.m_savedStackTrace));
        GC_set_bit(desc, GC_WORD_OFFSET(ExecutionPauser, m_savedStackTrace));
#endif /* ESCARGOT_DEBUGGER */
        descr = GC_make_descriptor(desc, GC_WORD_LEN(ExecutionPauser));
        typeInited = true;
    }
    return GC_MALLOC_EXPLICITLY_TYPED(size, descr);
}

ExecutionPauser::ExecutionPauser(ExecutionState& state, Object* sourceObject, ExecutionState* executionState, Value* registerFile, ByteCodeBlock* blk)
    : m_executionState(executionState)
    , m_sourceObject(sourceObject)
    , m_registerFile(registerFile)
    , m_byteCodeBlock(blk)
    , m_byteCodePosition(SIZE_MAX)
    , m_resumeByteCodePosition(SIZE_MAX)
    , m_pauseValue(nullptr)
#ifdef ESCARGOT_DEBUGGER
    , m_savedStackTrace(nullptr)
#endif /* ESCARGOT_DEBUGGER */
{
}


Value ExecutionPauser::start(ExecutionState& state, ExecutionPauser* self, Object* source, const Value& resumeValue, bool isAbruptReturn, bool isAbruptThrow, StartFrom from)
{
    class ExecutionPauserExecutionStateParentBinder {
    public:
        ExecutionPauserExecutionStateParentBinder(ExecutionState& state, ExecutionState* originalState)
            : m_originalState(originalState)
        {
            m_oldParent = m_originalState->parent();

            ExecutionState* pstate = m_originalState;
            while (pstate) {
                if (pstate == &state) {
                    // AsyncGeneratorObject::asyncGeneratorResolve can make loop
                    return;
                }
                pstate = pstate->parent();
            }

            m_originalState->setParent(&state);
        }

        ~ExecutionPauserExecutionStateParentBinder()
        {
            m_originalState->setParent(m_oldParent);
        }

        ExecutionState* m_originalState;
        ExecutionState* m_oldParent;
    };

    ExecutionState* originalState = self->m_executionState;
    while (!originalState->pauseSource()) {
        originalState = originalState->parent();
    }

    ExecutionPauserExecutionStateParentBinder parentBinder(state, originalState);

    if (self->m_resumeValueStore) {
        *self->m_resumeValueStore.value() = resumeValue;
    }

    if (self->m_resumeStateStore) {
        if (isAbruptThrow) {
            *self->m_resumeStateStore.value() = Value(ResumeState::Throw);
        } else if (isAbruptReturn) {
            *self->m_resumeStateStore.value() = Value(ResumeState::Return);
        } else {
            *self->m_resumeStateStore.value() = Value(ResumeState::Normal);
        }
    }

    self->m_resumeValue = resumeValue;
    if (self->m_resumeByteCodePosition != SIZE_MAX) {
        ExecutionResume* gr = (ExecutionResume*)(self->m_pausedCode.data() + self->m_resumeByteCodePosition);
        gr->m_needsReturn = isAbruptReturn;
        gr->m_needsThrow = isAbruptThrow;
    }

    // AsyncFunction
    // https://www.ecma-international.org/ecma-262/10.0/index.html#sec-async-functions-abstract-operations-async-function-start
    // AsyncGeneratorFunction
    // https://www.ecma-international.org/ecma-262/10.0/index.html#sec-asyncgeneratorstart

    const size_t programStart = reinterpret_cast<size_t>(self->m_byteCodeBlock->m_code.data());
    Object* asyncGeneratorRequest = nullptr;
    if (from == StartFrom::AsyncGenerator) {
        auto& queue = source->asAsyncGeneratorObject()->m_asyncGeneratorQueue;
        if (queue.size()) {
            asyncGeneratorRequest = queue[0].m_capability.m_promise;
        }
    }
    Value result;
    try {
        ExecutionState* es;
        size_t startPos = self->m_byteCodePosition;
        if (startPos == SIZE_MAX) {
            // need to fresh start
            startPos = programStart;
            es = self->m_executionState;
        } else {
            // resume
            startPos = reinterpret_cast<size_t>(self->m_pausedCode.data());

            LexicalEnvironment* env;
            if (originalState->resolveCallee() && originalState->resolveCallee()->isScriptFunctionObject()) {
                env = new LexicalEnvironment(FunctionEnvironmentRecordOnHeap<false, false>::create(originalState->resolveCallee()->asScriptFunctionObject()), nullptr
#ifndef NDEBUG
                                             ,
                                             true
#endif
                );
            } else {
                // top-level-await
                env = new LexicalEnvironment(FunctionEnvironmentRecordOnHeap<false, false>::create(self->m_sourceObject->asScriptAsyncFunctionObject()), nullptr
#ifndef NDEBUG
                                             ,
                                             true
#endif
                );
            }
            // Resume with the paused call's arguments, not the promise reaction
            // or generator-next callback's arguments.
            es = new ExtendedExecutionState(originalState->context(), &state, env, originalState->argc(), originalState->argv(), false);
        }

#ifdef ESCARGOT_DEBUGGER
        Debugger* debugger = state.context()->debugger();
        ExecutionState* activeSavedStackTraceExecutionState = ESCARGOT_DEBUGGER_NO_STACK_TRACE_RESTORE;
        Debugger::SavedStackTraceDataVector* activeSavedStackTrace = nullptr;

        if (debugger != nullptr && self->m_savedStackTrace != nullptr) {
            activeSavedStackTraceExecutionState = debugger->activeSavedStackTraceExecutionState();
            activeSavedStackTrace = debugger->activeSavedStackTrace();
            debugger->setActiveSavedStackTrace(&state, self->m_savedStackTrace);
        }
#endif /* ESCARGOT_DEBUGGER */

        result = Interpreter::interpret(es, self->m_byteCodeBlock, startPos, self->m_registerFile);

#ifdef ESCARGOT_DEBUGGER
        if (activeSavedStackTraceExecutionState != ESCARGOT_DEBUGGER_NO_STACK_TRACE_RESTORE) {
            debugger->setActiveSavedStackTrace(activeSavedStackTraceExecutionState, activeSavedStackTrace);
        }

        debugger = state.context()->debugger();
        if (from != Generator && self->m_savedStackTrace == nullptr && debugger != nullptr) {
            self->m_savedStackTrace = Debugger::saveStackTrace(state);
        }
#endif /* ESCARGOT_DEBUGGER */

        if (self->m_pauseValue) {
            PauseValue* exitValue = self->m_pauseValue;
            self->m_pauseValue = nullptr;
            result = exitValue->m_value;
            auto pauseReason = exitValue->m_pauseReason;
            GC_FREE(exitValue);

            if (pauseReason == ExecutionPauser::PauseReason::GeneratorsInitialize) {
                return result;
            }

            if (from == StartFrom::Generator) {
                if (source->asGeneratorObject()->m_generatorState >= GeneratorObject::GeneratorState::CompletedReturn) {
                    return IteratorObject::createIterResultObject(state, result, true);
                }
                return result;
            } else if (from == StartFrom::Async) {
                // https://www.ecma-international.org/ecma-262/10.0/index.html#sec-async-functions-abstract-operations-async-function-start
                // Return Completion { [[Type]]: return, [[Value]]: promiseCapability.[[Promise]], [[Target]]: empty }.
                result = self->m_promiseCapability.m_promise;
            } else if (from == StartFrom::AsyncGenerator && pauseReason == PauseReason::Yield) {
                // Resolving can synchronously resume the next queued request.
                // Save the pause data and unwind the interpreter before doing so.
                auto generator = source->asAsyncGeneratorObject();
                generator->m_asyncGeneratorState = AsyncGeneratorObject::SuspendedYield;
                result = AsyncGeneratorObject::asyncGeneratorResolve(state, generator, result, false);
            }
        } else {
            // normal execution end
            if (from == StartFrom::Generator) {
                source->asGeneratorObject()->m_generatorState = GeneratorObject::GeneratorState::CompletedReturn;
                result = IteratorObject::createIterResultObject(state, result, true);
            } else if (from == StartFrom::AsyncGenerator) {
                source->asAsyncGeneratorObject()->m_asyncGeneratorState = AsyncGeneratorObject::Completed;
                result = AsyncGeneratorObject::asyncGeneratorResolve(state, source->asAsyncGeneratorObject(), result, true);
            } else {
                ASSERT(from == StartFrom::Async);
                Value argv = result;
                Object::call(state, self->m_promiseCapability.m_resolveFunction, Value(), 1, &argv);
                result = self->m_promiseCapability.m_promise;
            }
            self->release();
        }
#if defined(ESCARGOT_V8_COMPAT)
    } catch (const VMInstance::ExecutionTerminated&) {
        // An interrupted generator cannot be resumed. Drop its saved
        // interpreter state without resolving or rejecting async results.
        self->release();
        throw;
#endif
    } catch (const Value& thrownValue) {
        auto promiseCapability = self->m_promiseCapability;
        self->release();
        if (from == StartFrom::Generator) {
            ASSERT(from == StartFrom::Generator);
            source->asGeneratorObject()->m_generatorState = GeneratorObject::GeneratorState::CompletedThrow;
            throw;
        } else if (from == StartFrom::AsyncGenerator) {
            auto generator = source->asAsyncGeneratorObject();
            auto previousState = generator->m_asyncGeneratorState;
            generator->m_asyncGeneratorState = AsyncGeneratorObject::Completed;
            if (previousState == AsyncGeneratorObject::SuspendedStart) {
                throw;
            } else {
                auto& queue = generator->m_asyncGeneratorQueue;
                // Resolution can throw after dequeuing this request or resuming
                // another one. Only reject the request that this start resumed.
                if (!queue.size() || queue[0].m_capability.m_promise != asyncGeneratorRequest) {
                    throw;
                }
                result = AsyncGeneratorObject::asyncGeneratorReject(state, generator, thrownValue);
            }
        } else {
            // https://www.ecma-international.org/ecma-262/10.0/index.html#sec-async-functions-abstract-operations-async-function-start
            ASSERT(from == StartFrom::Async);
            Value argv = thrownValue;
            Object::call(state, promiseCapability.m_rejectFunction, Value(), 1, &argv);
            // Return Completion { [[Type]]: return, [[Value]]: promiseCapability.[[Promise]], [[Target]]: empty }.
            result = promiseCapability.m_promise;
        }
    }

    if (self->m_executionState) {
        self->m_executionState->m_programCounter = 0;
    }

    return result;
}

void ExecutionPauser::pause(ExecutionState& state, Value returnValue, size_t tailDataPosition, size_t tailDataLength, size_t nextProgramCounter,
                            Optional<Value*> resumeValueStore, Optional<Value*> resumeStateStore, PauseReason reason)
{
    ExecutionState* originalState = &state;
    ExecutionPauser* self;
    while (true) {
        originalState->m_inExecutionStopState = true;
        auto willSelf = originalState->pauseSource();
        if (willSelf) {
            self = willSelf.value();
            break;
        }
        originalState = originalState->parent();
    }
    Object* pauser = self->m_sourceObject;
    self->m_executionState = &state;
    self->m_byteCodePosition = nextProgramCounter;
#if defined(ESCARGOT_V8_COMPAT)
    if (reason == PauseReason::Await && self->m_byteCodeBlock->codeBlock()->isGlobalCodeBlock()) {
        auto* block = self->m_byteCodeBlock;
        auto* script = block->codeBlock()->script();
        if (script->isModule() && script->topCodeBlock() == block->codeBlock()) {
            size_t offset = state.m_programCounter - reinterpret_cast<size_t>(block->m_code.data());
            script->moduleData()->m_awaitByteCodePosition = offset < block->m_code.size() ? offset : SIZE_MAX;
        }
    }
#endif
    self->m_resumeValueStore = resumeValueStore;
    self->m_resumeStateStore = resumeStateStore;

    bool isGenerator = pauser->isGeneratorObject();

    if (reason == PauseReason::Yield) {
        if (isGenerator) {
            pauser->asGeneratorObject()->m_generatorState = GeneratorObject::GeneratorState::SuspendedYield;
        }
    } else {
        ASSERT(reason == PauseReason::Await || reason == PauseReason::GeneratorsInitialize);
    }

    // Detach the suspended state from the active caller.
    originalState->m_parent = nullptr;
    originalState->m_programCounter = 0;

    self->m_pausedCode.clear();

    // some case(async generator), the function execution ended before pause
    if (self->m_byteCodeBlock) {
        // read & fill recursive statement self
        char* start = (char*)(tailDataPosition);
        char* end = (char*)(start + tailDataLength);

        size_t startupDataPosition = self->m_pausedCode.size();
        std::vector<size_t> codeStartPositions;
        size_t codePos = startupDataPosition;
        while (start != end) {
            size_t e = *((size_t*)start);
            start += sizeof(ByteCodeGenerateContext::RecursiveStatementKind);
            size_t startPos = *((size_t*)start);
            codeStartPositions.push_back(startPos);
            if (e == ByteCodeGenerateContext::Block) {
                self->m_pausedCode.resizeWithUninitializedValues(self->m_pausedCode.size() + sizeof(BlockOperation));
                BlockOperation* code = new (self->m_pausedCode.data() + codePos) BlockOperation(ByteCodeLOC(SIZE_MAX), nullptr);
                code->assignOpcodeInAddress();

                codePos += sizeof(BlockOperation);
            } else if (e == ByteCodeGenerateContext::OpenEnv) {
                self->m_pausedCode.resizeWithUninitializedValues(self->m_pausedCode.size() + sizeof(OpenLexicalEnvironment));
                OpenLexicalEnvironment* code = new (self->m_pausedCode.data() + codePos) OpenLexicalEnvironment(ByteCodeLOC(SIZE_MAX), OpenLexicalEnvironment::ResumeExecution, REGISTER_LIMIT);
                code->assignOpcodeInAddress();

                codePos += sizeof(OpenLexicalEnvironment);
            } else if (e == ByteCodeGenerateContext::Try) {
                self->m_pausedCode.resizeWithUninitializedValues(self->m_pausedCode.size() + sizeof(TryOperation));
                TryOperation* code = new (self->m_pausedCode.data() + codePos) TryOperation(ByteCodeLOC(SIZE_MAX));
                code->assignOpcodeInAddress();
                code->m_isTryResumeProcess = true;

                codePos += sizeof(TryOperation);
            } else if (e == ByteCodeGenerateContext::Catch) {
                self->m_pausedCode.resizeWithUninitializedValues(self->m_pausedCode.size() + sizeof(TryOperation));
                TryOperation* code = new (self->m_pausedCode.data() + codePos) TryOperation(ByteCodeLOC(SIZE_MAX));
                code->assignOpcodeInAddress();
                code->m_isCatchResumeProcess = true;

                codePos += sizeof(TryOperation);
            } else {
                ASSERT(e == ByteCodeGenerateContext::Finally);
                self->m_pausedCode.resizeWithUninitializedValues(self->m_pausedCode.size() + sizeof(TryOperation));
                TryOperation* code = new (self->m_pausedCode.data() + codePos) TryOperation(ByteCodeLOC(SIZE_MAX));
                code->assignOpcodeInAddress();
                code->m_isFinallyResumeProcess = true;

                codePos += sizeof(TryOperation);
            }
            start += sizeof(size_t); // start pos
        }

        size_t resumeCodePos = self->m_pausedCode.size();
        self->m_resumeByteCodePosition = resumeCodePos;
        self->m_pausedCode.resizeWithUninitializedValues(resumeCodePos + sizeof(ExecutionResume));
        auto resumeCode = new (self->m_pausedCode.data() + resumeCodePos) ExecutionResume(ByteCodeLOC(SIZE_MAX), self);
        resumeCode->assignOpcodeInAddress();

        size_t stackSizePos = self->m_pausedCode.size();
        self->m_pausedCode.resizeWithUninitializedValues(stackSizePos + sizeof(size_t));
        new (self->m_pausedCode.data() + stackSizePos) size_t(codeStartPositions.size());

        // add ByteCodePositions
        for (size_t i = 0; i < codeStartPositions.size(); i++) {
            size_t pos = self->m_pausedCode.size();
            self->m_pausedCode.resizeWithUninitializedValues(pos + sizeof(size_t));
            new (self->m_pausedCode.data() + pos) size_t(codeStartPositions[i]);
        }
    }

    PauseValue* exitValue = new PauseValue();
    exitValue->m_value = returnValue;
    exitValue->m_pauseReason = (ExecutionPauser::PauseReason)reason;

    self->m_pauseValue = exitValue;
}
} // namespace Escargot
