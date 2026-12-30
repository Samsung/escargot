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

#include "Escargot.h"
#include "runtime/V8UseCounter.h"
#if defined(ESCARGOT_V8_COMPAT)
#include "../../compat/v8/V8Activity.h"
#endif
#include "ScriptParser.h"
#include "Script.h"
#include "runtime/Context.h"
#include "runtime/VMInstance.h"
#include "interpreter/ByteCode.h"
#include "parser/esprima_cpp/esprima.h"
#include "parser/ast/AST.h"
#include "parser/CodeBlock.h"
#include "runtime/Environment.h"
#include "runtime/EnvironmentRecord.h"
#include "debugger/Debugger.h"
#if defined(ENABLE_CODE_CACHE)
#include "codecache/CodeCache.h"
#endif

namespace Escargot {

#if defined(ENABLE_CODE_CACHE)
class CodeBlockCacheInfoHolder {
public:
    CodeBlockCacheInfoHolder()
        : m_parser(nullptr)
        , m_cacheInfo(nullptr)
    {
    }

    ~CodeBlockCacheInfoHolder()
    {
        if (m_cacheInfo) {
            m_parser->deleteCodeBlockCacheInfo();
        }
        m_parser = nullptr;
        m_cacheInfo = nullptr;
    }

    void setCacheInfo(ScriptParser* parser, CodeBlockCacheInfo* cacheInfo)
    {
        m_parser = parser;
        m_cacheInfo = cacheInfo;
        parser->setCodeBlockCacheInfo(cacheInfo);
    }

private:
    ScriptParser* m_parser;
    CodeBlockCacheInfo* m_cacheInfo;
};
#endif

ScriptParser::ScriptParser(Context* c)
    : m_context(c)
#if defined(ENABLE_CODE_CACHE)
    , m_codeBlockCacheInfo(nullptr)
#endif
{
}

ScriptParser::InitializeScriptResult::InitializeScriptResult()
    : parseErrorCode(ErrorCode::None)
    , parseErrorMessage(String::emptyString())
{
}

Script* ScriptParser::InitializeScriptResult::scriptThrowsExceptionIfParseError(ExecutionState& state)
{
    if (!script) {
        ErrorObject::throwBuiltinError(state, parseErrorCode, parseErrorMessage->toUTF8StringData().data());
    }

    return script.value();
}

static bool hasShadowedPrivateNameInClassChain(InterpretedCodeBlock* codeBlock)
{
    for (InterpretedCodeBlock* current = codeBlock; current; current = current->parent()) {
        if (!current->isPrivateClassContext()) {
            continue;
        }

        auto privateNames = current->classPrivateNames();
        if (!privateNames) {
            continue;
        }

        for (InterpretedCodeBlock* outer = current->parent(); outer; outer = outer->parent()) {
            if (!outer->isPrivateClassContext()) {
                continue;
            }

            auto outerPrivateNames = outer->classPrivateNames();
            if (!outerPrivateNames) {
                continue;
            }

            for (size_t i = 0; i < privateNames->size(); i++) {
                for (size_t j = 0; j < outerPrivateNames->size(); j++) {
                    if (privateNames->data()[i] == outerPrivateNames->data()[j]) {
                        return true;
                    }
                }
            }
        }
    }

    return false;
}

InterpretedCodeBlock* ScriptParser::generateCodeBlockTreeFromASTWalker(Context* ctx, Script* script, ASTScopeContext* scopeCtx, Optional<InterpretedCodeBlock*> parentCodeBlock, bool isEvalCode, bool isEvalCodeInFunction)
{
    // Annex B.3.2.1 adds a var binding only when a declaration of that name
    // could appear here without conflicting with an enclosing lexical binding.
    if (!scopeCtx->m_isStrict && scopeCtx->m_nodeType != ASTNodeType::Program) {
        for (auto* child = scopeCtx->firstChild(); child; child = child->nextSibling()) {
            auto blockIndex = child->m_lexicalBlockIndexFunctionLocatedIn;
            if (child->m_nodeType != ASTNodeType::FunctionDeclaration || child->m_isAsync || child->m_isGenerator
                || blockIndex == scopeCtx->m_functionBodyBlockIndex) {
                continue;
            }

            auto name = child->m_functionName;
            auto varIndex = scopeCtx->findVarName(name);
            if (varIndex != SIZE_MAX && scopeCtx->m_varNames[varIndex].isParameterName()) {
                continue;
            }

            auto parentIndex = scopeCtx->findBlockFromBackward(blockIndex)->m_parentBlockIndex;
            bool conflicts = false;
            while (parentIndex != LEXICAL_BLOCK_INDEX_MAX) {
                auto* parent = scopeCtx->findBlockFromBackward(parentIndex);
                if (!parent->m_isSimpleCatchParameter && scopeCtx->blockHasName(name, parentIndex)) {
                    conflicts = true;
                    break;
                }
                parentIndex = parent->m_parentBlockIndex;
            }
            if (conflicts) {
                continue;
            }

            scopeCtx->insertVarName(name, scopeCtx->m_functionBodyBlockIndex, true);
            child->m_copiesAnnexBFunctionBinding = true;
        }
    }

    InterpretedCodeBlock* codeBlock;
    if (!parentCodeBlock) {
        // globalBlock
        codeBlock = InterpretedCodeBlock::createInterpretedCodeBlock(ctx, script, scopeCtx, isEvalCode, isEvalCodeInFunction);
    } else {
        codeBlock = InterpretedCodeBlock::createInterpretedCodeBlock(ctx, script, scopeCtx, parentCodeBlock.value(), isEvalCode, isEvalCodeInFunction);
    }

#if defined(ENABLE_CODE_CACHE)
    // CodeBlock tree is generated in depth-first order
    // CodeCache stores each CodeBlock in depth-first order too
    if (m_codeBlockCacheInfo) {
        ASSERT(m_codeBlockCacheInfo->m_codeBlockIndex.find(codeBlock) == m_codeBlockCacheInfo->m_codeBlockIndex.end());
        m_codeBlockCacheInfo->m_codeBlockIndex.insert(std::make_pair(codeBlock, m_codeBlockCacheInfo->m_codeBlockCount));
        m_codeBlockCacheInfo->m_codeBlockCount++;
    }
#endif

    // child scopes are don't need this
    isEvalCode = false;
    isEvalCodeInFunction = false;

#if !(defined NDEBUG) || defined ESCARGOT_DEBUGGER
    codeBlock->m_bodyEndLOC = scopeCtx->m_bodyEndLOC;
#endif

    if (parentCodeBlock) {
        if (!codeBlock->canUseIndexedVariableStorage()) {
            InterpretedCodeBlock* c = codeBlock;
            while (c) {
                c->mutableMetadata().m_hasDescendantUsesNonIndexedVariableStorage = true;
                c = c->parent();
            }
        }

        // private name access (e.g. `#f in o`) needs the upper env's homeObject
        // at call time just like `this` does, so it forces the same walk.
        if ((scopeCtx->m_hasThisExpression || scopeCtx->m_hasClassPrivateNameExpression)
            && scopeCtx->m_isArrowFunctionExpression) {
            // every arrow function should save this value of upper env.
            // except arrow function is localed on class constructor(class constructor needs test of this binding is valid)
            InterpretedCodeBlock* c = codeBlock;
            while (c) {
                if (c->isKindOfFunction()) {
                    if (c->isArrowFunctionExpression()) {
                        if (c != codeBlock && c->isFunctionBodyOnlyVirtualArrowFunctionExpression()
                            && scopeCtx->m_hasClassPrivateNameExpression) {
                            // The static block's environment owns the class home object.
                            c->mutableMetadata().m_canAllocateEnvironmentOnStack = false;
                            break;
                        }
                        if (c != codeBlock && c->isOneExpressionOnlyVirtualArrowFunctionExpression()
                            && scopeCtx->m_hasClassPrivateNameExpression) {
                            // A field initializer is a virtual arrow. Its
                            // environment carries the class home object needed
                            // by a nested arrow after initialization completes.
                            // The initializer itself runs before its frame dies,
                            // so it can stay on the stack.
                            // Runtime lookup cannot stop at an intermediate
                            // same-named declaration. Preserve the existing
                            // allocation for that nested-class edge case.
                            if (!hasShadowedPrivateNameInClassChain(c)) {
                                c->mutableMetadata().m_canAllocateEnvironmentOnStack = false;
                                break;
                            }
                            if (!scopeCtx->m_hasThisExpression) {
                                // Private access alone entered this walk, so
                                // leave the previous allocation unchanged.
                                break;
                            }
                        }
                        // pass
                    } else if (c->isClassConstructor()) {
                        if (scopeCtx->m_hasThisExpression || !hasShadowedPrivateNameInClassChain(c)) {
                            c->mutableMetadata().m_canAllocateEnvironmentOnStack = false;
                        }
                        break;
                    } else if ((c->isClassMethod() || c->isClassStaticMethod()) && scopeCtx->m_hasClassPrivateNameExpression) {
                        /*
                        // this covers case below
                        var C = class {
                          #f = 'Test262';

                          method() {
                            let arrowFunction = () => {
                              return this.#f; // private member access needs upper env's homeObject
                            }

                            return arrowFunction();
                          }
                        }
                        */
                        // an arrow entered here only by a private name gets the
                        // same shadow suppression as field initializers; a
                        // `this` arrow keeps the historical allocation.
                        if (scopeCtx->m_hasThisExpression || !hasShadowedPrivateNameInClassChain(c)) {
                            c->mutableMetadata().m_canAllocateEnvironmentOnStack = false;
                        }
                        break;
                    } else {
                        break;
                    }
                }
                c = c->parent();
            }
        }

        if (scopeCtx->m_hasSuperOrNewTarget) {
            InterpretedCodeBlock* c = codeBlock;
            while (c) {
                if (c->isKindOfFunction() && (!c->isArrowFunctionExpression() || c->isOneExpressionOnlyVirtualArrowFunctionExpression())) { // ThisEnvironment
                    c->mutableMetadata().m_canAllocateEnvironmentOnStack = false;
                    break;
                }
                c = c->parent();
            }
        }

        AtomicString arguments = ctx->staticStrings().arguments;
        for (size_t i = 0; i < scopeCtx->m_childBlockScopes.size(); i++) {
            ASTBlockContext* childBlockContext = scopeCtx->m_childBlockScopes[i];

            for (size_t j = 0; j < childBlockContext->m_usingNames.size(); j++) {
                AtomicString uname = childBlockContext->m_usingNames[j];
                auto blockIndex = childBlockContext->m_blockIndex;

                if (uname == arguments) {
                    // handle `arguments` object
                    bool needToCaptureArguments = false;
                    InterpretedCodeBlock* argumentsObjectHolder = codeBlock;
                    LexicalBlockIndex argumentsBlockIndex = blockIndex;
                    while (argumentsObjectHolder && !argumentsObjectHolder->isGlobalCodeBlock()) {
                        if (UNLIKELY(argumentsObjectHolder->isParameterName(arguments))) {
                            // no need to create arguments object since it has a parameter of which name is `arguments`
                            break;
                        }
                        if (argumentsObjectHolder != codeBlock
                            && ((argumentsBlockIndex != LEXICAL_BLOCK_INDEX_MAX && std::get<0>(argumentsObjectHolder->findNameWithinBlock(argumentsBlockIndex, arguments)))
                                || (argumentsObjectHolder->isArrowFunctionExpression() && argumentsObjectHolder->findVarName(arguments) != SIZE_MAX))) {
                            // a binding of an outer code block hides the arguments object; eval code has no block in its caller
                            break;
                        }
                        if (argumentsObjectHolder->isKindOfFunction() && !argumentsObjectHolder->isArrowFunctionExpression()) {
                            // find the target function of arguments object
                            needToCaptureArguments = true;
                            break;
                        }
                        argumentsBlockIndex = argumentsObjectHolder->lexicalBlockIndexFunctionLocatedIn();
                        argumentsObjectHolder = argumentsObjectHolder->parent();
                    }

                    if (needToCaptureArguments) {
                        ASSERT(argumentsObjectHolder->isKindOfFunction() && !argumentsObjectHolder->isArrowFunctionExpression());
                        // if argumentsObjectHolder and codeBlock are not same, arguments should be allocated on the heap
                        argumentsObjectHolder->captureArguments(argumentsObjectHolder == codeBlock);

                        if (UNLIKELY(!codeBlock->isKindOfFunction() || codeBlock->isArrowFunctionExpression())) {
                            InterpretedCodeBlock* p = codeBlock;
                            while (p != argumentsObjectHolder) {
                                // mark all eval code or arrow function located to the target argumentsObjectHolder to use ArgumentsObject
                                p->mutableMetadata().m_usesArgumentsObject = true;
                                p = p->parent();
                            }
                            ASSERT(p == argumentsObjectHolder);
                            codeBlock->markHeapAllocatedEnvironmentFromHere(blockIndex, argumentsObjectHolder);
                        }

                        // arguments captured, so continue to the next
                        continue;
                    }
                }

                if (codeBlock->canUseIndexedVariableStorage() && !codeBlock->hasName(blockIndex, uname)) {
                    auto parentBlockIndex = codeBlock->lexicalBlockIndexFunctionLocatedIn();
                    InterpretedCodeBlock* c = codeBlock->parent();
                    while (c && parentBlockIndex != LEXICAL_BLOCK_INDEX_MAX) {
                        auto r = c->tryCaptureIdentifiersFromChildCodeBlock(parentBlockIndex, uname);

                        if (r.first) {
                            // if variable is global variable, we don't need to capture it
                            if (!codeBlock->hasAncestorUsesNonIndexedVariableStorage() && !c->isKindOfFunction() && (r.second == SIZE_MAX || c->blockInfos()[r.second]->parentBlockIndex() == LEXICAL_BLOCK_INDEX_MAX)) {
                            } else {
                                if (r.second == SIZE_MAX) {
                                    // captured variable is `var` declared variable
                                    c->markHeapAllocatedEnvironmentFromHere(LEXICAL_BLOCK_INDEX_MAX, c);
                                } else {
                                    // captured variable is `let` declared variable
                                    c->markHeapAllocatedEnvironmentFromHere(r.second, c);
                                }
                            }
                            break;
                        }
                        parentBlockIndex = c->lexicalBlockIndexFunctionLocatedIn();
                        c = c->parent();
                    }
                }

                if (uname == codeBlock->functionName()) {
                    codeBlock->mutableMetadata().m_isFunctionNameUsedBySelf = true;
                }
            }
        }
    }

    size_t childCount = scopeCtx->childCount();
    if (childCount > 0) {
        InterpretedCodeBlockVector* codeBlockVector = InterpretedCodeBlockVector::create(childCount);

        ASTScopeContext* childScope = scopeCtx->firstChild();
        for (size_t i = 0; i < childCount; i++) {
            ASSERT(!!childScope);
            InterpretedCodeBlock* newBlock = generateCodeBlockTreeFromASTWalker(ctx, script, childScope, codeBlock, isEvalCode, isEvalCodeInFunction);
            codeBlockVector->set(i, newBlock);
            childScope = childScope->nextSibling();
        }

        ASSERT(!codeBlock->m_children);
        codeBlock->setChildren(codeBlockVector);
    }

    codeBlock->shareMetadata();
    return codeBlock;
}

// generate code blocks from AST
InterpretedCodeBlock* ScriptParser::generateCodeBlockTreeFromAST(Context* ctx, Script* script, ProgramNode* program, bool isEvalCode, bool isEvalCodeInFunction)
{
    return generateCodeBlockTreeFromASTWalker(ctx, script, program->scopeContext(), nullptr, isEvalCode, isEvalCodeInFunction);
}

void ScriptParser::generateCodeBlockTreeFromASTWalkerPostProcess(InterpretedCodeBlock* cb)
{
    if (cb->hasChildren()) {
        InterpretedCodeBlockVector& childrenVector = cb->children();
        for (size_t i = 0; i < childrenVector.size(); i++) {
            InterpretedCodeBlock* child = childrenVector[i];
            generateCodeBlockTreeFromASTWalkerPostProcess(child);
        }
    }

    cb->computeVariables();
    if (cb->metadata().m_identifierOnStackCount > VARIABLE_LIMIT || cb->metadata().m_identifierOnHeapCount > VARIABLE_LIMIT || cb->metadata().m_lexicalBlockStackAllocatedIdentifierMaximumDepth > VARIABLE_LIMIT
        || cb->totalStackAllocatedVariableSize() > VARIABLE_LIMIT) {
        auto err = new esprima::Error(new ASCIIStringFromExternalMemory("variable limit exceeded"));
        err->errorCode = ErrorCode::SyntaxError;
        err->lineNumber = cb->functionStart().line;
        err->column = cb->functionStart().column;
        err->index = cb->functionStart().index;
        throw err;
    }
    cb->shareMetadata();
}

#if defined(ENABLE_CODE_CACHE)
void ScriptParser::setCodeBlockCacheInfo(CodeBlockCacheInfo* info)
{
    ASSERT(!m_codeBlockCacheInfo);
    m_codeBlockCacheInfo = info;
}

void ScriptParser::deleteCodeBlockCacheInfo()
{
    ASSERT(m_codeBlockCacheInfo);
    delete m_codeBlockCacheInfo;
    m_codeBlockCacheInfo = nullptr;
}
#endif

ScriptParser::InitializeScriptResult ScriptParser::initializeScript(Optional<String*> originSource, size_t originLineOffset, ScriptSource* source, String* srcName, Optional<InterpretedCodeBlock*> parentCodeBlock, bool isModule, bool isEvalMode, bool isEvalCodeInFunction, bool inWithOperation, bool strictFromOutside, bool allowSuperCall, bool allowSuperProperty, bool allowNewTarget, bool needByteCodeGeneration)
{
    ASSERT(m_context->astAllocator().isInitialized());
    // Check previous native allocations before parsing disables collection.
    if (m_context->vmInstance()->optimizeForSize()) {
        m_context->vmInstance()->collectGarbageForExternalAllocation(sizeof(ByteCode));
    }

#if defined(ENABLE_CODE_CACHE)
    UNUSED_PARAMETER(originSource);

    CodeCacheIndex cacheIndex;
    CodeBlockCacheInfoHolder cacheInfoHolder;
    CodeCache* codeCache = m_context->vmInstance()->codeCache();
    size_t sourceLength = source->length();
    bool cacheable = codeCache->enabled() && needByteCodeGeneration && !inWithOperation && !isModule && !isEvalMode && srcName->length() && sourceLength > codeCache->minSourceLength();

    // Load caching
    if (cacheable) {
        ASSERT(!parentCodeBlock);
        size_t sourceHash = source->hashValue();
        // set m_functionIndex as SIZE_MAX for global code
        cacheIndex = CodeCacheIndex(sourceHash, sourceLength, SIZE_MAX);
        auto result = codeCache->searchCache(cacheIndex);
        if (result.first) {
            GC_disable();

            Script* script = new Script(srcName, source, nullptr, originLineOffset, false, cacheIndex.m_srcHash);
            CodeCacheEntry& entry = result.second;

            bool loadingDone = codeCache->loadGlobalCache(m_context, cacheIndex, entry, script);
            if (loadingDone)
                script->topCodeBlock()->packFunctionBodies();

            GC_enable();

            if (LIKELY(loadingDone)) {
                source->compactUTF8(m_context->vmInstance());
                ScriptParser::InitializeScriptResult result;
                result.script = script;
                return result;
            }

            // failed in loading the cache
            // give up caching for this script
            cacheable = false;
        } else {
            // prepare for caching
            cacheInfoHolder.setCacheInfo(this, new CodeBlockCacheInfo());
        }
    }
#endif

#if defined(ESCARGOT_V8_COMPAT)
    V8Activity activity(m_context, isEvalMode || !needByteCodeGeneration ? V8Activity::Kind::Eval : V8Activity::Kind::Script);
#endif

#ifdef ESCARGOT_DEBUGGER
    if (LIKELY(needByteCodeGeneration) && m_context->debuggerEnabled() && srcName->length() && !m_context->debugger()->skipSourceCode(srcName)) {
        return initializeScriptWithDebugger(originSource, originLineOffset, source, srcName, parentCodeBlock, isModule, isEvalMode, isEvalCodeInFunction, inWithOperation, strictFromOutside, allowSuperCall, allowSuperProperty, allowNewTarget);
    }
#endif /* ESCARGOT_DEBUGGER */

    GC_disable();

    bool inWith = (parentCodeBlock ? parentCodeBlock->inWith() : false) || inWithOperation;
    bool allowSC = (parentCodeBlock ? parentCodeBlock->allowSuperCall() : false) || allowSuperCall;
    bool allowSP = (parentCodeBlock ? parentCodeBlock->allowSuperProperty() : false) || allowSuperProperty;
    bool allowArguments = (parentCodeBlock ? parentCodeBlock->allowArguments() : true);

    InterpretedCodeBlock* topCodeBlock = nullptr;
    ProgramNode* programNode = nullptr;
    Script* script = nullptr;

    // Parsing
    try {
        InterpretedCodeBlock::MetadataSharingScope metadataSharing;
        ASTClassInfo* outerClassInfo = esprima::generateClassInfoFrom(m_context, parentCodeBlock.unwrap());

        programNode = esprima::parseProgram(m_context, source->range(), outerClassInfo,
                                            isModule, strictFromOutside, inWith, allowSC, allowSP, allowNewTarget, allowArguments);

        script = new Script(srcName, source, programNode->moduleData(), originLineOffset, !parentCodeBlock
#if defined(ENABLE_CODE_CACHE)
                            ,
                            cacheIndex.m_srcHash
#endif
        );
#if defined(ESCARGOT_V8_COMPAT)
        if (programNode->compileHintComments)
            script->setCompileHintComments(programNode->compileHintComments.value(), programNode->loc().index);
#endif
        // A host-supplied outer object environment requires dynamic name
        // lookup in child functions, just like a lexical with statement.
        if (inWithOperation && !parentCodeBlock)
            programNode->scopeContext()->m_hasWith = true;
        if (parentCodeBlock) {
            programNode->scopeContext()->m_hasEval = parentCodeBlock->hasEval();
            programNode->scopeContext()->m_hasWith = parentCodeBlock->hasWith();
            programNode->scopeContext()->m_isClassConstructor = parentCodeBlock->isClassConstructor();
            programNode->scopeContext()->m_isDerivedClassConstructor = parentCodeBlock->isDerivedClassConstructor();
            programNode->scopeContext()->m_isObjectMethod = parentCodeBlock->isObjectMethod();
            programNode->scopeContext()->m_isClassMethod = parentCodeBlock->isClassMethod();
            programNode->scopeContext()->m_isClassStaticMethod = parentCodeBlock->isClassStaticMethod();
            programNode->scopeContext()->m_allowSuperCall = parentCodeBlock->allowSuperCall();
            programNode->scopeContext()->m_allowSuperProperty = parentCodeBlock->allowSuperProperty();
            programNode->scopeContext()->m_allowArguments = parentCodeBlock->allowArguments();
            topCodeBlock = generateCodeBlockTreeFromASTWalker(m_context, script, programNode->scopeContext(), parentCodeBlock, isEvalMode, isEvalCodeInFunction);
        } else {
            topCodeBlock = generateCodeBlockTreeFromAST(m_context, script, programNode, isEvalMode, isEvalCodeInFunction);
        }

        generateCodeBlockTreeFromASTWalkerPostProcess(topCodeBlock);
        topCodeBlock->shareScopeLists();
    } catch (esprima::Error* orgError) {
        // reset ASTAllocator
        m_context->astAllocator().reset();
        GC_enable();

        ScriptParser::InitializeScriptResult result;
        result.parseErrorCode = orgError->errorCode;
        result.parseErrorMessage = orgError->message;
        result.errorIndex = orgError->index;
        result.errorLength = orgError->length;
        result.errorLine = orgError->lineNumber;
        delete orgError;
        return result;
    }

    // dump Code Block
#ifndef NDEBUG
    {
        char* dumpCodeBlockTreeValue = getenv("DUMP_CODEBLOCK_TREE");
        if (dumpCodeBlockTreeValue && (strcmp(dumpCodeBlockTreeValue, "1") == 0)) {
            dumpCodeBlockTree(topCodeBlock);
        }
    }
#endif

    script->m_topCodeBlock = topCodeBlock;

    // Generate ByteCode
    if (LIKELY(needByteCodeGeneration)) {
        try {
#if defined(ENABLE_CODE_CACHE)
            // Store cache
            if (cacheable) {
                codeCache->storeGlobalCache(m_context, cacheIndex, topCodeBlock, m_codeBlockCacheInfo, programNode, inWith);
            } else {
                topCodeBlock->m_byteCodeBlock = ByteCodeGenerator::generateByteCode(m_context, topCodeBlock, programNode, inWith, false);
            }
#else
            topCodeBlock->m_byteCodeBlock = ByteCodeGenerator::generateByteCode(m_context, topCodeBlock, programNode, inWith);
#endif
        } catch (const char* message) {
            m_context->astAllocator().reset();
            GC_enable();

            ScriptParser::InitializeScriptResult result;
            result.parseErrorCode = ErrorCode::SyntaxError;
            result.parseErrorMessage = String::fromASCII(message, strlen(message));
            return result;
        }
    }

    topCodeBlock->packFunctionBodies();

    // reset ASTAllocator
    m_context->astAllocator().reset();

    GC_enable();

    source->compactUTF8(m_context->vmInstance());
#if defined(ESCARGOT_V8_COMPAT)
    if (needByteCodeGeneration)
        V8UseCounter::countParse(m_context, topCodeBlock);
#endif

    ScriptParser::InitializeScriptResult result;
    result.script = script;
    return result;
}

void ScriptParser::generateFunctionByteCode(ExecutionState& state, InterpretedCodeBlock* codeBlock)
{
#if defined(ESCARGOT_V8_COMPAT)
    V8Activity activity(m_context, V8Activity::Kind::Lazy);
#endif
    if (m_context->vmInstance()->optimizeForSize()) {
        m_context->vmInstance()->collectGarbageForExternalAllocation(sizeof(ByteCode));
    }

#ifdef ESCARGOT_DEBUGGER
    // When the debugger is enabled, lazy compilation is disabled, so the functions are compiled
    // during parsing, and this function is never called. However, implicit class constructors and dynamically generated functions
    // are still compiled later. These functions are ignored by the debugger.
    ASSERT(!m_context->debuggerEnabled() || !m_context->inDebuggingCodeMode());
#endif /* ESCARGOT_DEBUGGER */

#if defined(ENABLE_CODE_CACHE)
    CodeCache* codeCache = m_context->vmInstance()->codeCache();
    CodeCacheIndex cacheIndex;
    bool cacheable = codeCache->enabled() && codeBlock->src().length() > codeCache->minSourceLength();
#if defined(ESCARGOT_V8_COMPAT)
    // The same text in an ordinary script can denote different bindings,
    // since the host provides literal names rather than JS escape sequences.
    if (cacheable && codeBlock->script()->source()->hostParameterEnd())
        cacheable = false;
#endif

    // Load cache
    if (cacheable) {
        // loading source code hash value can cause computing hash value of entire source code
        cacheIndex = CodeCacheIndex::forFunction(codeBlock->script()->sourceCodeHashValue(), codeBlock->script()->source()->length(), codeBlock);
        auto result = codeCache->searchCache(cacheIndex);
        if (result.first) {
            GC_disable();
            CodeCacheEntry& entry = result.second;

            bool loadingDone = codeCache->loadFunctionCache(m_context, cacheIndex, entry, codeBlock);

            GC_enable();

            if (LIKELY(loadingDone)) {
                return;
            }

            // failed in loading the cache
            // give up caching for this function
            cacheable = false;
        }
    }

#endif

    GC_disable();

    FunctionNode* functionNode;

    // Parsing
    try {
        functionNode = esprima::parseSingleFunction(m_context, codeBlock);
    } catch (esprima::Error* orgError) {
        // reset ASTAllocator
        m_context->astAllocator().reset();
        GC_enable();

        auto str = orgError->message->toUTF8StringData();
        delete orgError;
        ErrorObject::throwBuiltinError(state, ErrorCode::SyntaxError, str.data());
        ASSERT_UNREACHABLE();
    }

    // Generate ByteCode
    try {
#if defined(ENABLE_CODE_CACHE)
        // Store cache
        if (cacheable) {
            codeCache->storeFunctionCache(state.context(), cacheIndex, codeBlock, functionNode);
        } else {
            codeBlock->m_byteCodeBlock = ByteCodeGenerator::generateByteCode(state.context(), codeBlock, functionNode);
        }
#else
        codeBlock->m_byteCodeBlock = ByteCodeGenerator::generateByteCode(state.context(), codeBlock, functionNode);
#endif
    } catch (const char* message) {
        // reset ASTAllocator
        m_context->astAllocator().reset();
        GC_enable();
        ErrorObject::throwBuiltinError(state, ErrorCode::SyntaxError, message);
        ASSERT_UNREACHABLE();
    }

    // reset ASTAllocator
    m_context->astAllocator().reset();
    GC_enable();
#if defined(ESCARGOT_V8_COMPAT)
    if (!codeBlock->hasDynamicSourceCode() || codeBlock->isClassConstructor())
        V8UseCounter::countParse(m_context, codeBlock);
    if (codeBlock->script()->m_embedderMetadata)
        codeBlock->script()->recordLazyCompilation(codeBlock);
#endif
}

Script* ScriptParser::initializeSyntheticModule(String* source, String* srcName, Platform::ModuleType type)
{
    Script::ModuleData* moduleData = new Script::ModuleData(type, m_context);

    Script::ExportEntry entry;
    entry.m_exportName = m_context->staticStrings().stringDefault;
    entry.m_localName = m_context->staticStrings().stringStarDefaultStar;

    moduleData->m_localExportEntries.push_back(entry);

    Script* script = new Script(srcName, ScriptSource::createFromString(source), moduleData, 0, false);

    ModuleEnvironmentRecord* moduleRecord = new ModuleEnvironmentRecord(script);
    moduleData->m_moduleRecord = moduleRecord;

    moduleData->m_cycleRoot = script;
    moduleData->m_status = Script::ModuleData::Linked;
    return script;
}

#ifdef ESCARGOT_DEBUGGER

void ScriptParser::recursivelyGenerateChildrenByteCode(InterpretedCodeBlock* parent)
{
    ASSERT(GC_is_disabled());

    if (!parent->hasChildren()) {
        return;
    }

    InterpretedCodeBlockVector& childrenVector = parent->children();
    for (size_t i = 0; i < childrenVector.size(); i++) {
        InterpretedCodeBlock* codeBlock = childrenVector[i];

        // Errors caught by the caller.
        FunctionNode* functionNode = esprima::parseSingleFunction(m_context, codeBlock);
        codeBlock->m_byteCodeBlock = ByteCodeGenerator::generateByteCode(m_context, codeBlock, functionNode);

        m_context->astAllocator().reset();
    }

    for (size_t i = 0; i < childrenVector.size(); i++) {
        recursivelyGenerateChildrenByteCode(childrenVector[i]);
    }
}

ScriptParser::InitializeScriptResult ScriptParser::initializeScriptWithDebugger(Optional<String*> originSource, size_t originLineOffset, ScriptSource* source, String* srcName, Optional<InterpretedCodeBlock*> parentCodeBlock, bool isModule, bool isEvalMode, bool isEvalCodeInFunction, bool inWithOperation, bool strictFromOutside, bool allowSuperCall, bool allowSuperProperty, bool allowNewTarget)
{
    // src name should have valid string
    ASSERT(srcName && srcName->length());

    GC_disable();
    if (m_context->debuggerEnabled()) {
        m_context->debugger()->setInDebuggingCodeMode(true);
    }

    bool inWith = (parentCodeBlock ? parentCodeBlock->inWith() : false) || inWithOperation;
    bool allowSC = (parentCodeBlock ? parentCodeBlock->allowSuperCall() : false) || allowSuperCall;
    bool allowSP = (parentCodeBlock ? parentCodeBlock->allowSuperProperty() : false) || allowSuperProperty;
    bool allowArguments = (parentCodeBlock ? parentCodeBlock->allowArguments() : true);

    InterpretedCodeBlock* topCodeBlock = nullptr;
    ProgramNode* programNode = nullptr;
    Script* script = nullptr;

    // Parsing
    try {
        InterpretedCodeBlock::MetadataSharingScope metadataSharing;
        ASTClassInfo* outerClassInfo = esprima::generateClassInfoFrom(m_context, parentCodeBlock.unwrap());

        programNode = esprima::parseProgram(m_context, source->range(), outerClassInfo, isModule, strictFromOutside, inWith, allowSC, allowSP, allowNewTarget, allowArguments);

        script = new Script(srcName, source, programNode->moduleData(), originLineOffset, !parentCodeBlock);
#if defined(ESCARGOT_V8_COMPAT)
        if (programNode->compileHintComments)
            script->setCompileHintComments(programNode->compileHintComments.value(), programNode->loc().index);
#endif
        // A host-supplied outer object environment requires dynamic name
        // lookup in child functions, just like a lexical with statement.
        if (inWithOperation && !parentCodeBlock)
            programNode->scopeContext()->m_hasWith = true;
        if (parentCodeBlock) {
            programNode->scopeContext()->m_hasEval = parentCodeBlock->hasEval();
            programNode->scopeContext()->m_hasWith = parentCodeBlock->hasWith();
            programNode->scopeContext()->m_isClassConstructor = parentCodeBlock->isClassConstructor();
            programNode->scopeContext()->m_isDerivedClassConstructor = parentCodeBlock->isDerivedClassConstructor();
            programNode->scopeContext()->m_isClassMethod = parentCodeBlock->isClassMethod();
            programNode->scopeContext()->m_isClassStaticMethod = parentCodeBlock->isClassStaticMethod();
            programNode->scopeContext()->m_allowSuperCall = parentCodeBlock->allowSuperCall();
            programNode->scopeContext()->m_allowSuperProperty = parentCodeBlock->allowSuperProperty();
            topCodeBlock = generateCodeBlockTreeFromASTWalker(m_context, script, programNode->scopeContext(), parentCodeBlock, isEvalMode, isEvalCodeInFunction);
        } else {
            topCodeBlock = generateCodeBlockTreeFromAST(m_context, script, programNode, isEvalMode, isEvalCodeInFunction);
        }

        generateCodeBlockTreeFromASTWalkerPostProcess(topCodeBlock);
        topCodeBlock->shareScopeLists();
    } catch (esprima::Error* orgError) {
        // reset ASTAllocator
        m_context->astAllocator().reset();

        if (m_context->debuggerEnabled()) {
            m_context->debugger()->parseCompleted(originSource.hasValue() ? originSource.value() : source->string(), srcName, originLineOffset, orgError->message);
            m_context->debugger()->clearParsingData();
            m_context->debugger()->setInDebuggingCodeMode(false);
        }

        GC_enable();

        ScriptParser::InitializeScriptResult result;
        result.parseErrorCode = orgError->errorCode;
        result.parseErrorMessage = orgError->message;
        result.errorIndex = orgError->index;
        result.errorLength = orgError->length;
        result.errorLine = orgError->lineNumber;
        return result;
    }

    // dump Code Block
#ifndef NDEBUG
    {
        char* dumpCodeBlockTreeValue = getenv("DUMP_CODEBLOCK_TREE");
        if (dumpCodeBlockTreeValue && (strcmp(dumpCodeBlockTreeValue, "1") == 0)) {
            dumpCodeBlockTree(topCodeBlock);
        }
    }
#endif

    script->m_topCodeBlock = topCodeBlock;

    // Generate ByteCode
    try {
        topCodeBlock->m_byteCodeBlock = ByteCodeGenerator::generateByteCode(m_context, topCodeBlock, programNode, inWith);

        // reset ASTAllocator
        m_context->astAllocator().reset();

        Debugger* debugger = m_context->debugger();
        if (debugger != nullptr) {
            recursivelyGenerateChildrenByteCode(topCodeBlock);

            debugger->parseCompleted(originSource.hasValue() ? originSource.value() : source->string(), srcName, originLineOffset);
            debugger->clearParsingData();
            debugger->setInDebuggingCodeMode(false);
        }

        GC_enable();
    } catch (const char* message) {
        m_context->astAllocator().reset();

        String* msg = String::fromASCII(message, strlen(message));

        if (m_context->debuggerEnabled()) {
            m_context->debugger()->parseCompleted(originSource.hasValue() ? originSource.value() : source->string(), srcName, originLineOffset, msg);
            m_context->debugger()->clearParsingData();
            m_context->debugger()->setInDebuggingCodeMode(false);
        }

        GC_enable();

        ScriptParser::InitializeScriptResult result;
        result.parseErrorCode = ErrorCode::SyntaxError;
        result.parseErrorMessage = msg;
        return result;
    }

    source->compactUTF8(m_context->vmInstance());
#if defined(ESCARGOT_V8_COMPAT)
    V8UseCounter::countParse(m_context, topCodeBlock);
#endif

    ScriptParser::InitializeScriptResult result;
    result.script = script;
    return result;
}

#endif /* ESCARGOT_DEBUGGER */

#ifndef NDEBUG
void ScriptParser::dumpCodeBlockTree(InterpretedCodeBlock* topCodeBlock)
{
    std::function<void(InterpretedCodeBlock*, size_t depth)> fn = [&fn](InterpretedCodeBlock* cb, size_t depth) {

#define PRINT_TAB()                      \
    for (size_t i = 0; i < depth; i++) { \
        printf("  ");                    \
    }

#define PRINT_TAB_BLOCK()                \
    for (size_t i = 0; i < depth; i++) { \
        printf("  ");                    \
    }                                    \
    printf(" ");
        PRINT_TAB()
        printf("CodeBlock %p %s %s%s%s(%d:%d -> %d:%d, block %d, body %d)(%s, %s) (E:%d, W:%d, A:%d)\n", cb, cb->m_functionName.string()->toUTF8StringData().data(),
               cb->metadata().m_isStrict ? "Strict " : "",
               cb->metadata().m_isGenerator ? "Generator " : "",
               cb->metadata().m_isAsync ? "Async" : "",
               (int)cb->functionStart().line,
               (int)cb->functionStart().column,
               (int)cb->m_bodyEndLOC.line,
               (int)cb->m_bodyEndLOC.column,
               (int)cb->lexicalBlockIndexFunctionLocatedIn(),
               (int)cb->functionBodyBlockIndex(),
               cb->metadata().m_canAllocateEnvironmentOnStack ? "Stack" : "Heap",
               cb->metadata().m_canUseIndexedVariableStorage ? "Indexed" : "Named",
               (int)cb->metadata().m_hasEval, (int)cb->metadata().m_hasWith, (int)cb->metadata().m_usesArgumentsObject);

        PRINT_TAB()
        printf("Names(var): ");
        for (size_t i = 0; i < cb->body().m_identifierInfos.size(); i++) {
            printf("%s(%s, %s, %d), ", cb->identifierInfos()[i].m_name.string()->toUTF8StringData().data(),
                   cb->identifierInfos()[i].m_needToAllocateOnStack ? "Stack" : "Heap",
                   cb->identifierInfos()[i].m_isMutable ? "Mutable" : "Inmmutable",
                   (int)cb->identifierInfos()[i].m_indexForIndexedStorage);
        }
        puts("");

        PRINT_TAB_BLOCK()
        printf("Block information: ");
        ASSERT(cb->scopeContext()->m_childBlockScopes.size() == cb->blockInfosLength());
        for (size_t i = 0; i < cb->blockInfosLength(); i++) {
            puts("");
            PRINT_TAB_BLOCK()
            printf("Block %p %d:%d [%d parent(%d)]: %s, %s", cb->blockInfos()[i], (int)cb->scopeContext()->m_childBlockScopes[i]->m_loc.line, (int)cb->scopeContext()->m_childBlockScopes[i]->m_loc.column, (int)cb->blockInfos()[i]->blockIndex(), (int)cb->blockInfos()[i]->parentBlockIndex(), cb->blockInfos()[i]->canAllocateEnvironmentOnStack() ? "Stack" : "Heap", cb->blockInfos()[i]->shouldAllocateEnvironment() ? "Allocated" : "Skipped");

            puts("");
            PRINT_TAB_BLOCK()
            printf("Names : ");

            for (size_t j = 0; j < cb->blockInfos()[i]->identifiers().size(); j++) {
                std::string kind = cb->blockInfos()[i]->identifiers()[j].m_isMutable ? "Mutable" : "Inmmutable";
                if (cb->blockInfos()[i]->identifiers()[j].m_isUsing) {
                    kind += "+Using";
                }

                printf("%s(%s, %s, %d), ", cb->blockInfos()[i]->identifiers()[j].m_name.string()->toUTF8StringData().data(),
                       cb->blockInfos()[i]->identifiers()[j].m_needToAllocateOnStack ? "Stack" : "Heap",
                       kind.data(),
                       (int)cb->blockInfos()[i]->identifiers()[j].m_indexForIndexedStorage);
            }

            puts("");
            PRINT_TAB_BLOCK()
            printf("Using names : ");
            for (size_t j = 0; j < cb->scopeContext()->m_childBlockScopes[i]->m_usingNames.size(); j++) {
                printf("%s, ", cb->scopeContext()->m_childBlockScopes[i]->m_usingNames[j].string()->toUTF8StringData().data());
            }
        }

        puts("");

        if (cb->hasChildren()) {
            InterpretedCodeBlockVector& childrenVector = cb->children();
            for (size_t i = 0; i < childrenVector.size(); i++) {
                InterpretedCodeBlock* child = childrenVector[i];
                fn(child, depth + 1);
            }
        }
    };
    fn(topCodeBlock, 0);
}
#endif
} // namespace Escargot
