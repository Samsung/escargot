/*
 * Copyright (c) 2016-present Samsung Electronics Co., Ltd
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

#ifndef __EscargotScriptParser__
#define __EscargotScriptParser__

#include "parser/ScriptSource.h"
#include "runtime/Platform.h"

namespace Escargot {

struct ASTScopeContext;
class Script;
class CodeBlock;
class InterpretedCodeBlock;
class String;
class StringView;
class Context;
class ProgramNode;
class Node;

enum class ErrorCode : uint8_t;

#if defined(ENABLE_CODE_CACHE)
struct CodeBlockCacheInfo;
#endif

class ScriptParser : public gc {
public:
    explicit ScriptParser(Context* c);

    struct InitializeScriptResult {
        Optional<Script*> script;
        ErrorCode parseErrorCode;
        String* parseErrorMessage;

        size_t errorIndex = SIZE_MAX;
        size_t errorLength = 0;
        size_t errorLine = 0;

        InitializeScriptResult();
        Script* scriptThrowsExceptionIfParseError(ExecutionState& state);
    };

    InitializeScriptResult initializeScript(Optional<String*> originSource, size_t originLineOffset, ScriptSource* source, String* srcName, Optional<InterpretedCodeBlock*> parentCodeBlock, bool isModule, bool isEvalMode = false, bool isEvalCodeInFunction = false, bool inWithOperation = false, bool strictFromOutside = false, bool allowSuperCall = false, bool allowSuperProperty = false, bool allowNewTarget = false, bool needByteCodeGeneration = true);
    InitializeScriptResult initializeScript(ScriptSource* source, String* srcName, bool isModule)
    {
        return initializeScript(nullptr, 0, source, srcName, nullptr, isModule);
    }
    InitializeScriptResult initializeScript(String* source, String* srcName, bool isModule)
    {
        return initializeScript(ScriptSource::createFromString(source), srcName, isModule);
    }

    Script* initializeJSONModule(String* source, String* srcName)
    {
        return initializeSyntheticModule(source, srcName, Platform::ModuleJSON);
    }
    Script* initializeTextModule(String* source, String* srcName)
    {
        return initializeSyntheticModule(source, srcName, Platform::ModuleText);
    }

    Context* context() const { return m_context; }

    void generateFunctionByteCode(ExecutionState& state, InterpretedCodeBlock* codeBlock);

#if defined(ENABLE_CODE_CACHE)
    void setCodeBlockCacheInfo(CodeBlockCacheInfo* info);
    void deleteCodeBlockCacheInfo();
#endif

private:
    Script* initializeSyntheticModule(String* source, String* srcName, Platform::ModuleType type);

    InterpretedCodeBlock* generateCodeBlockTreeFromAST(Context* ctx, Script* script, ProgramNode* program, bool isEvalCode, bool isEvalCodeInFunction);
    InterpretedCodeBlock* generateCodeBlockTreeFromASTWalker(Context* ctx, Script* script, ASTScopeContext* scopeCtx, Optional<InterpretedCodeBlock*> parentCodeBlock, bool isEvalCode, bool isEvalCodeInFunction);
    void generateCodeBlockTreeFromASTWalkerPostProcess(InterpretedCodeBlock* cb);
#ifndef NDEBUG
    void dumpCodeBlockTree(InterpretedCodeBlock* topCodeBlock);
#endif

#ifdef ESCARGOT_DEBUGGER
    void recursivelyGenerateChildrenByteCode(InterpretedCodeBlock* topCodeBlock);
    InitializeScriptResult initializeScriptWithDebugger(Optional<String*> originSource, size_t originLineOffset, ScriptSource* source, String* srcName, Optional<InterpretedCodeBlock*> parentCodeBlock, bool isModule, bool isEvalMode, bool isEvalCodeInFunction, bool inWithOperation, bool strictFromOutside, bool allowSuperCall, bool allowSuperProperty, bool allowNewTarget);
#endif /* ESCARGOT_DEBUGGER */

    Context* m_context;

#if defined(ENABLE_CODE_CACHE)
    CodeBlockCacheInfo* m_codeBlockCacheInfo;
#endif
};
} // namespace Escargot

#endif
