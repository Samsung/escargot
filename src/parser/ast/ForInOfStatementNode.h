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

#ifndef ForInOfStatementNode_h
#define ForInOfStatementNode_h

#include "ExpressionNode.h"
#include "StatementNode.h"
#include "TryStatementNode.h"
#include "VariableDeclarationNode.h"

namespace Escargot {

class ForInOfStatementNode : public StatementNode {
public:
    ForInOfStatementNode(Node* left, Node* right, Node* body, bool forIn, bool hasLexicalDeclarationOnInit, bool isForAwaitOf, LexicalBlockIndex headLexicalBlockIndex, LexicalBlockIndex headRightLexicalBlockIndex, LexicalBlockIndex iterationLexicalBlockIndex)
        : StatementNode()
        , m_left(left)
        , m_right(right)
        , m_body(body)
        , m_forIn(forIn)
        , m_hasLexicalDeclarationOnInit(hasLexicalDeclarationOnInit)
        , m_isForAwaitOf(isForAwaitOf)
        , m_headLexicalBlockIndex(headLexicalBlockIndex)
        , m_headRightLexicalBlockIndex(headRightLexicalBlockIndex)
        , m_iterationLexicalBlockIndex(iterationLexicalBlockIndex)
    {
    }

    virtual ASTNodeType type() override
    {
        if (m_forIn) {
            return ASTNodeType::ForInStatement;
        } else {
            return ASTNodeType::ForOfStatement;
        }
    }

    void generateBodyByteCode(ByteCodeBlock* codeBlock, ByteCodeGenerateContext* context, ByteCodeGenerateContext& newContext)
    {
#ifdef ESCARGOT_DEBUGGER
        insertBreakpoint(context);
#endif /* ESCARGOT_DEBUGGER */

        // per iteration block
        size_t iterationLexicalBlockIndexBefore = newContext.m_lexicalBlockIndex;
        ByteCodeBlock::ByteCodeLexicalBlockContext iterationBlockContext;
        uint8_t tmpIdentifierNode[sizeof(IdentifierNode)];
        // nameRegisters[0..size-1] carry the binding values into the iteration
        // block before the body and out of it after the body
        std::vector<size_t> nameRegisters;

        if (m_iterationLexicalBlockIndex != LEXICAL_BLOCK_INDEX_MAX) {
            InterpretedCodeBlock::BlockInfo* bi = codeBlock->m_codeBlock->blockInfo(m_iterationLexicalBlockIndex);
            for (size_t i = 0; i < bi->identifiers().size(); i++) {
                nameRegisters.push_back(newContext.getRegister());
            }

            for (size_t i = 0; i < bi->identifiers().size(); i++) {
                IdentifierNode* id = new (tmpIdentifierNode) IdentifierNode(bi->identifiers()[i].m_name);
                id->m_loc = m_loc;
                id->generateExpressionByteCode(codeBlock, &newContext, nameRegisters[i]);
            }

            // NOTE: nameRegisters[0..size-1] (the pre-block temporaries holding this
            // iteration's binding values) are deliberately NOT released here.
            // pushLexicalBlock() below may allocate an extra register (the
            // using-disposal accumulator) off the same register stack; releasing
            // these temporaries first would let that allocation alias one of them,
            // corrupting the value it still holds (register aliasing -> type
            // confusion, see issue #1604). They are released later, in the
            // "after body" half of this function, once nothing can alias them.

            newContext.m_lexicalBlockIndex = m_iterationLexicalBlockIndex;
            iterationBlockContext = codeBlock->pushLexicalBlock(&newContext, bi, this);

            for (size_t i = 0; i < bi->identifiers().size(); i++) {
                newContext.addLexicallyDeclaredNames(bi->identifiers()[i].m_name);
                nameRegisters.push_back(newContext.getRegister());
            }

            size_t reverse = bi->identifiers().size() - 1;
            for (size_t i = 0; i < bi->identifiers().size(); i++, reverse--) {
                IdentifierNode* id = new (tmpIdentifierNode) IdentifierNode(bi->identifiers()[reverse].m_name);
                id->m_loc = m_loc;
                newContext.m_isLexicallyDeclaredBindingInitialization = m_hasLexicalDeclarationOnInit;
                id->generateStoreByteCode(codeBlock, &newContext, nameRegisters[reverse], true);
                ASSERT(!newContext.m_isLexicallyDeclaredBindingInitialization);
            }

            for (size_t i = 0; i < bi->identifiers().size(); i++, reverse--) {
                newContext.addLexicallyDeclaredNames(bi->identifiers()[i].m_name);
                if (bi->identifiers()[i].m_isUsing) {
                    codeBlock->pushCode(InitializeDisposable(ByteCodeLOC(m_loc.index), (m_left->type() == VariableDeclaration) && m_left->asVariableDeclaration()->isAwaitUsing(),
                                                             nameRegisters[i], context->m_disposableRecordRegisterStack->back()),
                                        context, this->m_loc.index);
                }
                newContext.giveUpRegister();
            }
        }

#ifdef ESCARGOT_DEBUGGER
        insertEmptyStatementBreakpoint(context, m_body);
#endif /* ESCARGOT_DEBUGGER */
        m_body->generateStatementByteCode(codeBlock, &newContext);

        if (m_iterationLexicalBlockIndex != LEXICAL_BLOCK_INDEX_MAX) {
            InterpretedCodeBlock::BlockInfo* bi = codeBlock->m_codeBlock->blockInfo(m_iterationLexicalBlockIndex);

            // Read this iteration's binding values into the "before body"
            // temporaries. They are still reserved, and they sit underneath
            // the using-disposal accumulator register on the register stack, so
            // finalizeLexicalBlock() below does not release them.
            for (size_t i = 0; i < bi->identifiers().size(); i++) {
                IdentifierNode* id = new (tmpIdentifierNode) IdentifierNode(bi->identifiers()[i].m_name);
                id->m_loc = m_loc;
                id->generateExpressionByteCode(codeBlock, &newContext, nameRegisters[i]);
            }

            codeBlock->finalizeLexicalBlock(&newContext, iterationBlockContext);
            newContext.m_lexicalBlockIndex = iterationLexicalBlockIndexBefore;

            // Copy the values to the head bindings only after the iteration
            // block is closed. These stores are resolved against the head block;
            // inside the iteration block they would apply a head binding's heap
            // index to the iteration environment, which can have fewer slots.
            // Releasing the temporaries here is safe as well: the using-disposal
            // accumulator register (if any) that used to sit above them has just
            // been released by finalizeLexicalBlock().
            size_t reverse = bi->identifiers().size() - 1;
            for (size_t i = 0; i < bi->identifiers().size(); i++, reverse--) {
                IdentifierNode* id = new (tmpIdentifierNode) IdentifierNode(bi->identifiers()[reverse].m_name);
                id->m_loc = m_loc;
                newContext.m_isLexicallyDeclaredBindingInitialization = m_hasLexicalDeclarationOnInit;
                id->generateStoreByteCode(codeBlock, &newContext, nameRegisters[reverse], true);
                ASSERT(!newContext.m_isLexicallyDeclaredBindingInitialization);
                newContext.giveUpRegister();
            }
        }
    }

    virtual void generateStatementByteCode(ByteCodeBlock* codeBlock, ByteCodeGenerateContext* context) override
    {
        // https://www.ecma-international.org/ecma-262/10.0/#sec-runtime-semantics-forin-div-ofbodyevaluation-lhs-stmt-iterator-lhskind-labelset
        if (context->shouldCareScriptExecutionResult()) {
            // 13.7.5.13 Runtime Semantics: ForIn/OfBodyEvaluation
            // 2. Let V = undefined.
            codeBlock->pushCode(LoadLiteral(ByteCodeLOC(m_loc.index), 0, Value()), context, this->m_loc.index);
        }

        bool canSkipCopyToRegisterBefore = context->m_canSkipCopyToRegister;
        context->m_canSkipCopyToRegister = false;

        size_t headLexicalBlockIndexBefore = context->m_lexicalBlockIndex;
        ByteCodeBlock::ByteCodeLexicalBlockContext headBlockContext;
        if (m_headLexicalBlockIndex != LEXICAL_BLOCK_INDEX_MAX) {
            context->m_lexicalBlockIndex = m_headLexicalBlockIndex;
            InterpretedCodeBlock::BlockInfo* bi = codeBlock->m_codeBlock->blockInfo(m_headLexicalBlockIndex);
            headBlockContext = codeBlock->pushLexicalBlock(context, bi, this, true, false);
        }

        ByteCodeGenerateContext newContext(*context);
        // The labels of this loop (collected in `context`) must not be inherited by
        // nested loops generated while emitting the head/body, otherwise an inner loop
        // would wrongly consume a `continue <label>` that targets this loop. - Issue #1571/#1577
        newContext.m_currentLoopLabels.clear();

        newContext.getRegister(); // ExecutionResult of m_right should not overwrite any reserved value
        if (m_left->type() == ASTNodeType::VariableDeclaration) {
            newContext.m_forInOfVarBinding = true;
            m_left->generateResultNotRequiredExpressionByteCode(codeBlock, &newContext);
            newContext.m_forInOfVarBinding = false;
        }

        size_t baseCountBefore = newContext.m_registerStack->size();

        size_t exit1Pos, exit2Pos, continuePosition;
        // for-of only
        TryStatementNode::TryStatementByteCodeContext forOfTryStatementContext;
        ByteCodeRegisterIndex finishCheckRegisterIndex = REGISTER_LIMIT, iteratorRecordRegisterIndex = REGISTER_LIMIT, iteratorObjectRegisterIndex = REGISTER_LIMIT;
        size_t forOfEndCheckRegisterHeadStartPosition = SIZE_MAX;
        size_t iteratorRecordClearPosition = SIZE_MAX;
        size_t forOfEndCheckRegisterHeadEndPosition = SIZE_MAX;
        size_t forOfEndCheckRegisterBodyEndPosition = SIZE_MAX;

        if (m_forIn) {
            // for-in statement
            auto oldRequiredRegisterFileSizeInValueSize = codeBlock->m_requiredOperandRegisterNumber;
            codeBlock->m_requiredOperandRegisterNumber = 0;

            size_t headRightLexicalBlockIndexBefore = newContext.m_lexicalBlockIndex;
            ByteCodeBlock::ByteCodeLexicalBlockContext headRightBlockContext;
            if (m_headRightLexicalBlockIndex != LEXICAL_BLOCK_INDEX_MAX) {
                newContext.m_lexicalBlockIndex = m_headRightLexicalBlockIndex;
                InterpretedCodeBlock::BlockInfo* bi = codeBlock->m_codeBlock->blockInfo(m_headRightLexicalBlockIndex);
                headRightBlockContext = codeBlock->pushLexicalBlock(&newContext, bi, this, true, false);
            }
            size_t rightIdx = m_right->getRegister(codeBlock, &newContext);
            m_right->generateExpressionByteCode(codeBlock, &newContext, rightIdx);
            if (m_headRightLexicalBlockIndex != LEXICAL_BLOCK_INDEX_MAX) {
                codeBlock->finalizeLexicalBlock(&newContext, headRightBlockContext);
                newContext.m_lexicalBlockIndex = headRightLexicalBlockIndexBefore;
            }

            codeBlock->pushCode(JumpIfUndefinedOrNull(ByteCodeLOC(m_loc.index), false, rightIdx), &newContext, this->m_loc.index);
            exit1Pos = codeBlock->lastCodePosition<JumpIfUndefinedOrNull>();

            size_t ePosition = codeBlock->currentCodeSize();
            codeBlock->pushCode(CreateEnumerateObject(ByteCodeLOC(m_loc.index)), &newContext, this->m_loc.index);
            codeBlock->peekCode<CreateEnumerateObject>(ePosition)->m_objectRegisterIndex = rightIdx;
            // drop rightIdx
            newContext.giveUpRegister();

            ASSERT(newContext.m_registerStack->size() == baseCountBefore);
            continuePosition = codeBlock->currentCodeSize();
            codeBlock->pushCode(CheckLastEnumerateKey(ByteCodeLOC(m_loc.index)), &newContext, this->m_loc.index);

            size_t checkPos = exit2Pos = codeBlock->lastCodePosition<CheckLastEnumerateKey>();
            codeBlock->pushCode(GetEnumerateKey(ByteCodeLOC(m_loc.index)), &newContext, this->m_loc.index);
            size_t enumerateObjectKeyPos = codeBlock->lastCodePosition<GetEnumerateKey>();

            codeBlock->peekCode<GetEnumerateKey>(enumerateObjectKeyPos)->m_registerIndex = newContext.getRegister();

            newContext.m_isLexicallyDeclaredBindingInitialization = m_hasLexicalDeclarationOnInit;
            m_left->generateStoreByteCode(codeBlock, &newContext, newContext.getLastRegisterIndex(), true);
            ASSERT(!newContext.m_isLexicallyDeclaredBindingInitialization);
            newContext.giveUpRegister();

            context->m_canSkipCopyToRegister = canSkipCopyToRegisterBefore;

            ASSERT(newContext.m_registerStack->size() == baseCountBefore);
            newContext.giveUpRegister();

            auto headRequiredRegisterFileSizeInValueSize = codeBlock->m_requiredOperandRegisterNumber;

            oldRequiredRegisterFileSizeInValueSize = std::max(oldRequiredRegisterFileSizeInValueSize, codeBlock->m_requiredOperandRegisterNumber);
            codeBlock->m_requiredOperandRegisterNumber = 0;
            generateBodyByteCode(codeBlock, context, newContext);

            auto bodyRequiredRegisterFileSizeInValueSize = codeBlock->m_requiredOperandRegisterNumber;
            auto dataRegisterIndex = std::max(headRequiredRegisterFileSizeInValueSize, bodyRequiredRegisterFileSizeInValueSize);

            codeBlock->m_requiredOperandRegisterNumber = std::max({ oldRequiredRegisterFileSizeInValueSize, codeBlock->m_requiredOperandRegisterNumber, (ByteCodeRegisterIndex)(dataRegisterIndex + 1) });

            codeBlock->peekCode<CreateEnumerateObject>(ePosition)->m_dataRegisterIndex = dataRegisterIndex;
            codeBlock->peekCode<CheckLastEnumerateKey>(checkPos)->m_registerIndex = dataRegisterIndex;
            codeBlock->peekCode<GetEnumerateKey>(enumerateObjectKeyPos)->m_dataRegisterIndex = dataRegisterIndex;
        } else {
            // for-of statement
            TryStatementNode::generateTryStatementStartByteCode(codeBlock, &newContext, this, forOfTryStatementContext);

            auto oldRequiredRegisterFileSizeInValueSize = codeBlock->m_requiredOperandRegisterNumber;
            codeBlock->m_requiredOperandRegisterNumber = 0;

            forOfEndCheckRegisterHeadStartPosition = codeBlock->currentCodeSize();
            codeBlock->pushCode(LoadLiteral(ByteCodeLOC(m_loc.index), SIZE_MAX, Value(true)), &newContext, this->m_loc.index);

            // the right hand side and the GetIterator below run inside the try, so
            // an exception from either reaches the finalizer with no record ever
            // stored. clear the slot first so ReleaseIteratorRecord there sees a
            // non-pointer instead of whatever the register happened to hold
            iteratorRecordClearPosition = codeBlock->currentCodeSize();
            codeBlock->pushCode(LoadLiteral(ByteCodeLOC(m_loc.index), SIZE_MAX, Value()), &newContext, this->m_loc.index);

            size_t headRightLexicalBlockIndexBefore = newContext.m_lexicalBlockIndex;
            ByteCodeBlock::ByteCodeLexicalBlockContext headRightBlockContext;
            if (m_headRightLexicalBlockIndex != LEXICAL_BLOCK_INDEX_MAX) {
                newContext.m_lexicalBlockIndex = m_headRightLexicalBlockIndex;
                InterpretedCodeBlock::BlockInfo* bi = codeBlock->m_codeBlock->blockInfo(m_headRightLexicalBlockIndex);
                headRightBlockContext = codeBlock->pushLexicalBlock(&newContext, bi, this, true, false);
            }
            size_t rightIdx = m_right->getRegister(codeBlock, &newContext);
            m_right->generateExpressionByteCode(codeBlock, &newContext, rightIdx);
            if (m_headRightLexicalBlockIndex != LEXICAL_BLOCK_INDEX_MAX) {
                codeBlock->finalizeLexicalBlock(&newContext, headRightBlockContext);
                newContext.m_lexicalBlockIndex = headRightLexicalBlockIndexBefore;
            }

            size_t getIteratorOperationPosition = codeBlock->currentCodeSize();

            IteratorOperation::GetIteratorData data;
            data.m_isSyncIterator = !m_isForAwaitOf;
            data.m_srcObjectRegisterIndex = rightIdx;
            data.m_dstIteratorRecordIndex = REGISTER_LIMIT;
            data.m_dstIteratorObjectIndex = REGISTER_LIMIT;
            codeBlock->pushCode(IteratorOperation(ByteCodeLOC(m_loc.index), data), &newContext, this->m_loc.index);

            codeBlock->pushCode(JumpIfUndefinedOrNull(ByteCodeLOC(m_loc.index), false, rightIdx), &newContext, this->m_loc.index);
            exit1Pos = codeBlock->lastCodePosition<JumpIfUndefinedOrNull>();

            // drop rightIdx
            newContext.giveUpRegister();

            ASSERT(newContext.m_registerStack->size() == baseCountBefore);
            continuePosition = codeBlock->currentCodeSize();

            // A labelled continue can skip the end of the body. Reset the
            // completion flag before every step, including the final one.
            forOfEndCheckRegisterBodyEndPosition = codeBlock->currentCodeSize();
            codeBlock->pushCode(LoadLiteral(ByteCodeLOC(m_loc.index), SIZE_MAX, Value(true)), &newContext, this->m_loc.index);

            size_t iteratorNextOperationPos;
            if (m_isForAwaitOf) {
                // Let nextResult be ? Call(iteratorRecord.[[NextMethod]], iteratorRecord.[[Iterator]], « »).
                IteratorOperation::IteratorNextData iteratorNextData;
                iteratorNextData.m_iteratorRecordRegisterIndex = REGISTER_LIMIT;
                iteratorNextData.m_valueRegisterIndex = REGISTER_LIMIT;
                iteratorNextData.m_returnRegisterIndex = newContext.getRegister();

                iteratorNextOperationPos = codeBlock->currentCodeSize();
                codeBlock->pushCode(IteratorOperation(ByteCodeLOC(m_loc.index), iteratorNextData), &newContext, this->m_loc.index);

                // If iteratorKind is async, then set nextResult to ? Await(nextResult).
                size_t tailDataLength = newContext.m_recursiveStatementStack.size() * (sizeof(ByteCodeGenerateContext::RecursiveStatementKind) + sizeof(size_t));
                ExecutionPause::ExecutionPauseAwaitData data;
                data.m_awaitIndex = iteratorNextData.m_returnRegisterIndex;
                data.m_dstIndex = iteratorNextData.m_returnRegisterIndex;
                data.m_dstStateIndex = REGISTER_LIMIT;
                data.m_tailDataLength = tailDataLength;
                size_t index = m_loc.index;
                if (codeBlock->m_codeBlock->context()->useV8SourcePositions()) {
                    Node* binding = m_left->type() == VariableDeclaration ? m_left->asVariableDeclaration()->bindingForIteration() : m_left;
                    index = binding->m_loc.index;
                }
                codeBlock->pushCode(ExecutionPause(ByteCodeLOC(index), data), &newContext, index);

                // If Type(nextResult) is not Object, throw a TypeError exception.
                IteratorOperation::IteratorTestResultIsObjectData iteratorTestResultIsObjectData;
                iteratorTestResultIsObjectData.m_valueRegisterIndex = iteratorNextData.m_returnRegisterIndex;
                codeBlock->pushCode(IteratorOperation(ByteCodeLOC(m_loc.index), iteratorTestResultIsObjectData), &newContext, this->m_loc.index);

                // Let done be ? IteratorComplete(nextResult).
                size_t doneRegister = newContext.getRegister();
                IteratorOperation::IteratorTestDoneData iteratorTestDoneData;
                iteratorTestDoneData.m_iteratorRecordOrObjectRegisterIndex = iteratorNextData.m_returnRegisterIndex;
                iteratorTestDoneData.m_dstRegisterIndex = doneRegister;
                iteratorTestDoneData.m_isIteratorRecord = false;
                codeBlock->pushCode(IteratorOperation(ByteCodeLOC(m_loc.index), iteratorTestDoneData), &newContext, this->m_loc.index);

                // If done is true, return NormalCompletion(V).
                codeBlock->pushCode(JumpIfBoolean(ByteCodeLOC(m_loc.index), false, doneRegister), &newContext, this->m_loc.index);
                exit2Pos = codeBlock->lastCodePosition<JumpIfBoolean>();
                newContext.giveUpRegister(); // drop doneRegister

                // Let nextValue be ? IteratorValue(nextResult).
                IteratorOperation::IteratorValueData iteratorValueData;
                iteratorValueData.m_srcRegisterIndex = iteratorNextData.m_returnRegisterIndex;
                iteratorValueData.m_dstRegisterIndex = iteratorNextData.m_returnRegisterIndex;
                codeBlock->pushCode(IteratorOperation(ByteCodeLOC(m_loc.index), iteratorValueData), &newContext, this->m_loc.index);
            } else {
                // Let nextValue be ? IteratorStepValue(iteratorRecord); if the iterator is
                // done, return NormalCompletion(V). Sync for-of has no await between the
                // step and the value read, so the whole sequence fuses into one opcode.
                iteratorNextOperationPos = exit2Pos = codeBlock->currentCodeSize();
                codeBlock->pushCode(IteratorNextValue(ByteCodeLOC(m_loc.index), REGISTER_LIMIT, newContext.getRegister(), SIZE_MAX), &newContext, this->m_loc.index);
            }

            forOfEndCheckRegisterHeadEndPosition = codeBlock->currentCodeSize();
            codeBlock->pushCode(LoadLiteral(ByteCodeLOC(m_loc.index), SIZE_MAX, Value(false)), &newContext, this->m_loc.index);

            newContext.m_isLexicallyDeclaredBindingInitialization = m_hasLexicalDeclarationOnInit;
            m_left->generateStoreByteCode(codeBlock, &newContext, newContext.getLastRegisterIndex(), true);
            ASSERT(!newContext.m_isLexicallyDeclaredBindingInitialization);
            newContext.giveUpRegister();

            context->m_canSkipCopyToRegister = canSkipCopyToRegisterBefore;

            ASSERT(newContext.m_registerStack->size() == baseCountBefore);
            newContext.giveUpRegister();

            auto headRequiredRegisterFileSizeInValueSize = codeBlock->m_requiredOperandRegisterNumber;

            oldRequiredRegisterFileSizeInValueSize = std::max(oldRequiredRegisterFileSizeInValueSize, codeBlock->m_requiredOperandRegisterNumber);
            codeBlock->m_requiredOperandRegisterNumber = 0;

            generateBodyByteCode(codeBlock, context, newContext);

            auto bodyRequiredRegisterFileSizeInValueSize = codeBlock->m_requiredOperandRegisterNumber;
            iteratorRecordRegisterIndex = std::max(headRequiredRegisterFileSizeInValueSize, bodyRequiredRegisterFileSizeInValueSize);
            iteratorObjectRegisterIndex = iteratorRecordRegisterIndex + 1;
            finishCheckRegisterIndex = iteratorRecordRegisterIndex + 2;

            codeBlock->m_requiredOperandRegisterNumber = std::max({ oldRequiredRegisterFileSizeInValueSize, codeBlock->m_requiredOperandRegisterNumber, (ByteCodeRegisterIndex)(iteratorRecordRegisterIndex + 3) });

            codeBlock->peekCode<IteratorOperation>(getIteratorOperationPosition)->m_getIteratorData.m_dstIteratorRecordIndex = iteratorRecordRegisterIndex;
            // only AsyncIteratorClose below reaches for the iterator object; a sync
            // for-of closes through IteratorOperation, which does not need it, and
            // asking for it here would materialize an iterator that a record
            // iterating an array directly never has to build
            if (m_isForAwaitOf) {
                codeBlock->peekCode<IteratorOperation>(getIteratorOperationPosition)->m_getIteratorData.m_dstIteratorObjectIndex = iteratorObjectRegisterIndex;
                codeBlock->peekCode<IteratorOperation>(iteratorNextOperationPos)->m_iteratorNextData.m_iteratorRecordRegisterIndex = iteratorRecordRegisterIndex;
            } else {
                codeBlock->peekCode<IteratorNextValue>(iteratorNextOperationPos)->m_iteratorRecordRegisterIndex = iteratorRecordRegisterIndex;
            }
        }

        size_t blockExitPos = codeBlock->currentCodeSize();

        codeBlock->pushCode(Jump(ByteCodeLOC(m_loc.index), continuePosition), &newContext, this->m_loc.index);
        size_t exitPos = codeBlock->currentCodeSize();
        ASSERT(codeBlock->peekCode<ByteCode>(continuePosition)->m_orgOpcode == (m_forIn ? CheckLastEnumerateKeyOpcode : LoadLiteralOpcode));

        // we need to add 1 on third parameter because we add try operation manually
        newContext.consumeBreakPositions(codeBlock, exitPos, newContext.tryCatchWithBlockStatementCount());
        newContext.consumeContinuePositions(codeBlock, continuePosition, newContext.tryCatchWithBlockStatementCount());
        newContext.m_positionToContinue = continuePosition;

        // A `continue <label>` whose label targets THIS loop is semantically identical
        // to an unlabeled `continue`, so resolve it to `continuePosition` here, before the
        // iterator-cleanup try block of for-of is registered as a complex case. Otherwise
        // the labeled continue would be morphed into a JumpComplexCase that unwinds the
        // for-of try (wrongly closing the iterator and corrupting the result register),
        // which crashed `L: for (const v of [...]) { continue L; }`. - Issue #1571/#1577
        for (size_t i = 0; i < context->m_currentLoopLabels.size(); i++) {
            newContext.consumeLabelledContinuePositions(codeBlock, continuePosition, context->m_currentLoopLabels[i], newContext.tryCatchWithBlockStatementCount());
        }

        if (!m_forIn) {
            TryStatementNode::generateTryStatementBodyEndByteCode(codeBlock, &newContext, this, forOfTryStatementContext);
            TryStatementNode::generateTryFinalizerStatementStartByteCode(codeBlock, &newContext, this, forOfTryStatementContext, true);

            size_t exceptionThrownCheckStartJumpPos = codeBlock->currentCodeSize();
            codeBlock->pushCode(JumpIfBoolean(ByteCodeLOC(m_loc.index), false, finishCheckRegisterIndex, SIZE_MAX), &newContext, this->m_loc.index);

            if (m_isForAwaitOf) {
                // AsyncIteratorClose ( iteratorRecord, completion )
                // The abstract operation AsyncIteratorClose with arguments iteratorRecord and completion is used to notify an async iterator that it should perform any actions it would normally perform when it has reached its completed state:

                // Assert: Type(iteratorRecord.[[Iterator]]) is Object.
                // Assert: completion is a Completion Record.
                // Let iterator be iteratorRecord.[[Iterator]].
                // Let return be ? GetMethod(iterator, "return").
                size_t returnOrInnerResultRegister = newContext.getRegister();
                codeBlock->pushCode(GetMethod(ByteCodeLOC(m_loc.index), iteratorObjectRegisterIndex, returnOrInnerResultRegister, codeBlock->m_codeBlock->context()->staticStrings().stringReturn), &newContext, this->m_loc.index);

                // If return is undefined, return Completion(completion).
                size_t returnUndefinedTestRegister = newContext.getRegister();
                codeBlock->pushCode(LoadLiteral(ByteCodeLOC(m_loc.index), returnUndefinedTestRegister, Value()), &newContext, this->m_loc.index);
                size_t returnUndefinedCompareJump = codeBlock->currentCodeSize();
                codeBlock->pushCode(JumpIfEqual(ByteCodeLOC(m_loc.index), returnUndefinedTestRegister, returnOrInnerResultRegister, false, false), &newContext, this->m_loc.index);
                newContext.giveUpRegister(); // drop returnUndefinedTestRegister

                // Let innerResult be Call(return, iterator, « »).
                // If innerResult.[[Type]] is normal, set innerResult to Await(innerResult.[[Value]]).
                // If completion.[[Type]] is throw, return Completion(completion).
                // If innerResult.[[Type]] is throw, return Completion(innerResult).
                // If Type(innerResult.[[Value]]) is not Object, throw a TypeError exception.
                // Return Completion(completion).

                /* we can write rest of AsyncIteratorClose code as like this
                throwTest = false;

                try {
                  innerResult = call(return, iterator, « »)
                  throwTest = true
                } catch() {
                }

                if (throwTest) {
                  innerResult = await innerResult;
                }

                %IteratorOperation(checkOngoingException)%

                if (!throwTest || awaitReturnsThrow) {
                  throw innerResult;
                }

                %IteratorOperation(TestResultIsObject)%
                */

                // throwTest = false
                size_t throwTestRegister = newContext.getRegister();
                codeBlock->pushCode(LoadLiteral(ByteCodeLOC(m_loc.index), throwTestRegister, Value(false)), &newContext, this->m_loc.index);

                // try {
                TryStatementNode::TryStatementByteCodeContext callingReturnContext;
                TryStatementNode::generateTryStatementStartByteCode(codeBlock, &newContext, this, callingReturnContext);
                // innerResult = call(..)
                codeBlock->pushCode(CallWithReceiver(ByteCodeLOC(m_loc.index), iteratorObjectRegisterIndex, returnOrInnerResultRegister, REGISTER_LIMIT, returnOrInnerResultRegister, 0), &newContext, this->m_loc.index);
                // throwTest = true;
                codeBlock->pushCode(LoadLiteral(ByteCodeLOC(m_loc.index), throwTestRegister, Value(true)), &newContext, this->m_loc.index);
                // } catch () {}
                TryStatementNode::generateTryStatementBodyEndByteCode(codeBlock, &newContext, this, callingReturnContext);
                TryStatementNode::generateTryFinalizerStatementStartByteCode(codeBlock, &newContext, this, callingReturnContext, false);
                TryStatementNode::generateTryFinalizerStatementEndByteCode(codeBlock, &newContext, this, callingReturnContext, false);

                size_t awaitStateRegister = newContext.getRegister();
                codeBlock->pushCode(LoadLiteral(ByteCodeLOC(m_loc.index), awaitStateRegister, Value(ExecutionPauser::ResumeState::Normal)), &newContext, this->m_loc.index);

                // if (throwTest) {
                size_t tempTestPos = codeBlock->currentCodeSize();
                codeBlock->pushCode(JumpIfBoolean(ByteCodeLOC(m_loc.index), true, throwTestRegister), &newContext, this->m_loc.index);
                // innerResult = await innerResult;
                ExecutionPause::ExecutionPauseAwaitData data;
                data.m_awaitIndex = returnOrInnerResultRegister;
                data.m_dstIndex = returnOrInnerResultRegister;
                data.m_dstStateIndex = awaitStateRegister;
                size_t tailDataLength = newContext.m_recursiveStatementStack.size() * (sizeof(ByteCodeGenerateContext::RecursiveStatementKind) + sizeof(size_t));
                data.m_tailDataLength = tailDataLength;
                codeBlock->pushCode(ExecutionPause(ByteCodeLOC(m_loc.index), data), &newContext, this->m_loc.index);
                // }
                codeBlock->peekCode<JumpIfBoolean>(tempTestPos)->m_jumpPosition = codeBlock->currentCodeSize();

                // %IteratorOperation(checkOngoingException)%
                IteratorOperation::IteratorCheckOngoingExceptionOnAsyncIteratorCloseData iteratorCheckOngoingExceptionData;
                codeBlock->pushCode(IteratorOperation(ByteCodeLOC(m_loc.index), iteratorCheckOngoingExceptionData), &newContext, this->m_loc.index);

                // if (!throwTest || awaitReturnsThrow) {
                size_t throwTestIsTrueJumpPos = codeBlock->currentCodeSize();
                codeBlock->pushCode(JumpIfBoolean(ByteCodeLOC(m_loc.index), false, throwTestRegister), &newContext, this->m_loc.index);

                // we don't needThrowTestRegister from here
                codeBlock->pushCode(LoadLiteral(ByteCodeLOC(m_loc.index), throwTestRegister, Value(ExecutionPauser::ResumeState::Throw)), &newContext, this->m_loc.index);

                size_t awaitNotReturnsThrowPos = codeBlock->currentCodeSize();
                codeBlock->pushCode(JumpIfEqual(ByteCodeLOC(m_loc.index), throwTestRegister, awaitStateRegister, false, true), &newContext, this->m_loc.index);

                // throw innerResult;
                codeBlock->pushCode(ThrowOperation(ByteCodeLOC(m_loc.index), returnOrInnerResultRegister), &newContext, this->m_loc.index);
                // }
                codeBlock->peekCode<JumpIfBoolean>(throwTestIsTrueJumpPos)->m_jumpPosition = codeBlock->currentCodeSize();
                codeBlock->peekCode<JumpIfEqual>(awaitNotReturnsThrowPos)->m_jumpPosition = codeBlock->currentCodeSize();

                // %IteratorOperation(TestResultIsObject)%
                IteratorOperation::IteratorTestResultIsObjectData iteratorTestResultIsObjectData;
                iteratorTestResultIsObjectData.m_valueRegisterIndex = returnOrInnerResultRegister;
                codeBlock->pushCode(IteratorOperation(ByteCodeLOC(m_loc.index), iteratorTestResultIsObjectData), &newContext, this->m_loc.index);

                newContext.giveUpRegister(); // drop awaitStateRegister
                newContext.giveUpRegister(); // drop throwTestRegister
                newContext.giveUpRegister(); // drop returnOrInnerResultRegister

                codeBlock->peekCode<Jump>(returnUndefinedCompareJump)->m_jumpPosition = codeBlock->currentCodeSize();
            } else {
                IteratorOperation::IteratorCloseData iteratorCloseData;
                iteratorCloseData.m_iterRegisterIndex = iteratorRecordRegisterIndex;
                iteratorCloseData.m_execeptionRegisterIndexIfExists = REGISTER_LIMIT;
                codeBlock->pushCode(IteratorOperation(ByteCodeLOC(m_loc.index), iteratorCloseData), &newContext, this->m_loc.index);
            }

            codeBlock->peekCode<JumpIfBoolean>(exceptionThrownCheckStartJumpPos)->m_jumpPosition = codeBlock->currentCodeSize();
            if (!m_isForAwaitOf) {
                // every way out of the loop passes through this finalizer, and a
                // `continue` deliberately does not (see the labelled-continue note
                // above), so the record is dead exactly here. for-await is left
                // alone: its record is the async wrapper, which the pauser keeps
                codeBlock->pushCode(ReleaseIteratorRecord(ByteCodeLOC(m_loc.index), iteratorRecordRegisterIndex), &newContext, this->m_loc.index);
            }
            TryStatementNode::generateTryFinalizerStatementEndByteCode(codeBlock, &newContext, this, forOfTryStatementContext, true);

            codeBlock->peekCode<LoadLiteral>(iteratorRecordClearPosition)->m_registerIndex = iteratorRecordRegisterIndex;
            codeBlock->peekCode<LoadLiteral>(forOfEndCheckRegisterHeadStartPosition)->m_registerIndex = finishCheckRegisterIndex;
            codeBlock->peekCode<LoadLiteral>(forOfEndCheckRegisterHeadEndPosition)->m_registerIndex = finishCheckRegisterIndex;
            codeBlock->peekCode<LoadLiteral>(forOfEndCheckRegisterBodyEndPosition)->m_registerIndex = finishCheckRegisterIndex;
        }

        codeBlock->peekCode<JumpIfUndefinedOrNull>(exit1Pos)->m_jumpPosition = exitPos;
        if (m_forIn) {
            codeBlock->peekCode<CheckLastEnumerateKey>(exit2Pos)->m_exitPosition = exitPos;
        } else if (m_isForAwaitOf) {
            codeBlock->peekCode<JumpIfBoolean>(exit2Pos)->m_jumpPosition = exitPos;
        } else {
            codeBlock->peekCode<IteratorNextValue>(exit2Pos)->m_jumpPosition = exitPos;
        }

        newContext.propagateInformationTo(*context);

        if (m_headLexicalBlockIndex != LEXICAL_BLOCK_INDEX_MAX) {
            codeBlock->finalizeLexicalBlock(context, headBlockContext);
            context->m_lexicalBlockIndex = headLexicalBlockIndexBefore;
        }
    }

    virtual void iterateChildren(const std::function<void(Node* node)>& fn) override
    {
        fn(this);

        m_left->iterateChildren(fn);
        m_right->iterateChildren(fn);
        m_body->iterateChildren(fn);
    }

private:
    Node* m_left;
    Node* m_right;
    Node* m_body;
    bool m_forIn;
    bool m_hasLexicalDeclarationOnInit;
    bool m_isForAwaitOf;
    LexicalBlockIndex m_headLexicalBlockIndex;
    LexicalBlockIndex m_headRightLexicalBlockIndex;
    LexicalBlockIndex m_iterationLexicalBlockIndex;
};
} // namespace Escargot

#endif
