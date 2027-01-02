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

#ifndef ArrayPatternNode_h
#define ArrayPatternNode_h

#include "Node.h"
#include "LiteralNode.h"
#include "TryStatementNode.h"

namespace Escargot {

class ArrayPatternNode : public Node {
public:
    ArrayPatternNode(const NodeList& elements)
        : m_elements(elements)
    {
    }

    ArrayPatternNode(const NodeList& elements, NodeLOC& loc)
        : m_elements(elements)
    {
        m_loc = loc;
    }

    virtual ASTNodeType type() override { return ASTNodeType::ArrayPattern; }
    virtual void generateStoreByteCode(ByteCodeBlock* codeBlock, ByteCodeGenerateContext* context, ByteCodeRegisterIndex srcRegister, bool needToReferenceSelf) override
    {
        // store each element by iterator
        bool isLexicallyDeclaredBindingInitialization = context->m_isLexicallyDeclaredBindingInitialization;
        size_t baseCountBefore = context->m_registerStack->size();

        // set m_isLexicallyDeclaredBindingInitialization to false for the case of empty array pattern
        context->m_isLexicallyDeclaredBindingInitialization = false;

        size_t iteratorRecordIndex = context->getRegister();
        size_t iteratorValueIndex = context->getRegister();

        IteratorOperation::GetIteratorData data;
        data.m_isSyncIterator = true;
        data.m_srcObjectRegisterIndex = srcRegister;
        data.m_dstIteratorRecordIndex = iteratorRecordIndex;
        data.m_dstIteratorObjectIndex = REGISTER_LIMIT;
        codeBlock->pushCode(IteratorOperation(ByteCodeLOC(m_loc.index), data), context, this->m_loc.index);

        TryStatementNode::TryStatementByteCodeContext iteratorBindingContext;

        TryStatementNode::generateTryStatementStartByteCode(codeBlock, context, this, iteratorBindingContext);
        for (SentinelNode* element = m_elements.begin(); element != m_elements.end(); element = element->next()) {
            if (element->astNode()) {
                // enable lexical declaration only if each element exists
                context->m_isLexicallyDeclaredBindingInitialization = isLexicallyDeclaredBindingInitialization;
                if (LIKELY(element->astNode()->type() != RestElement)) {
                    element->astNode()->generateResolveAddressByteCode(codeBlock, context);
                    codeBlock->pushCode(IteratorBindValue(ByteCodeLOC(m_loc.index), iteratorRecordIndex, iteratorValueIndex), context, this->m_loc.index);
                    element->astNode()->generateStoreByteCode(codeBlock, context, iteratorValueIndex, false);
                } else {
                    element->astNode()->generateStoreByteCode(codeBlock, context, iteratorRecordIndex, false);
                }
            } else {
                codeBlock->pushCode(IteratorBindValue(ByteCodeLOC(m_loc.index), iteratorRecordIndex, iteratorValueIndex), context, this->m_loc.index);
            }
        }
        context->giveUpRegister(); // for drop iteratorValueIndex

        TryStatementNode::generateTryStatementBodyEndByteCode(codeBlock, context, this, iteratorBindingContext);
        TryStatementNode::generateTryFinalizerStatementStartByteCode(codeBlock, context, this, iteratorBindingContext, true);
        // If iteratorRecord.[[Done]] is false, return ? IteratorClose(iteratorRecord, result).
        size_t doneIndex = context->getRegister();
        IteratorOperation::IteratorTestDoneData iteratorTestDoneData;
        iteratorTestDoneData.m_iteratorRecordOrObjectRegisterIndex = iteratorRecordIndex;
        iteratorTestDoneData.m_dstRegisterIndex = doneIndex;
        iteratorTestDoneData.m_isIteratorRecord = true;
        codeBlock->pushCode(IteratorOperation(ByteCodeLOC(m_loc.index), iteratorTestDoneData), context, this->m_loc.index);
        codeBlock->pushCode(JumpIfBoolean(ByteCodeLOC(m_loc.index), false, doneIndex), context, this->m_loc.index);
        size_t jumpPos = codeBlock->lastCodePosition<JumpIfBoolean>();

        IteratorOperation::IteratorCloseData iteratorCloseData;
        iteratorCloseData.m_iterRegisterIndex = iteratorRecordIndex;
        iteratorCloseData.m_execeptionRegisterIndexIfExists = REGISTER_LIMIT;
        codeBlock->pushCode(IteratorOperation(ByteCodeLOC(m_loc.index), iteratorCloseData), context, this->m_loc.index);
        codeBlock->peekCode<JumpIfBoolean>(jumpPos)->m_jumpPosition = codeBlock->currentCodeSize();
        // the record was created by the GetIterator above and is only ever read
        // by the opcodes in between, so nothing can hold it past this point. the
        // finalizer runs on every exit, including an abrupt one
        codeBlock->pushCode(ReleaseIteratorRecord(ByteCodeLOC(m_loc.index), iteratorRecordIndex), context, this->m_loc.index);
        TryStatementNode::generateTryFinalizerStatementEndByteCode(codeBlock, context, this, iteratorBindingContext, true);

        ASSERT(!context->m_isLexicallyDeclaredBindingInitialization);
        context->giveUpRegister(); // for drop doneIndex
        context->giveUpRegister(); // for drop iteratorRecordIndex

        codeBlock->m_shouldClearStack = true;

        ASSERT(context->m_registerStack->size() == baseCountBefore);
    }

    virtual void iterateChildrenIdentifier(const std::function<void(AtomicString name, bool isAssignment)>& fn) override
    {
        for (SentinelNode* element = m_elements.begin(); element != m_elements.end(); element = element->next()) {
            if (element->astNode()) {
                element->astNode()->iterateChildrenIdentifier(fn);
            }
        }
    }

    virtual void iterateChildrenIdentifierAssigmentCase(const std::function<void(AtomicString name, bool isAssignment)>& fn) override
    {
        for (SentinelNode* element = m_elements.begin(); element != m_elements.end(); element = element->next()) {
            if (element->astNode()) {
                element->astNode()->iterateChildrenIdentifierAssigmentCase(fn);
            }
        }
    }

    virtual void iterateChildren(const std::function<void(Node* node)>& fn) override
    {
        fn(this);

        for (SentinelNode* element = m_elements.begin(); element != m_elements.end(); element = element->next()) {
            if (element->astNode())
                element->astNode()->iterateChildren(fn);
        }
    }

private:
    NodeList m_elements;
};
} // namespace Escargot

#endif
