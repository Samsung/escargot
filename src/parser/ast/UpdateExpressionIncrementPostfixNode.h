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

#ifndef UpdateExpressionIncrementPostfixNode_h
#define UpdateExpressionIncrementPostfixNode_h

#include "ExpressionNode.h"

namespace Escargot {

class UpdateExpressionIncrementPostfixNode : public ExpressionNode {
public:
    explicit UpdateExpressionIncrementPostfixNode(Node* argument)
        : ExpressionNode()
        , m_argument(argument)
    {
    }

    virtual ASTNodeType type() override { return ASTNodeType::UpdateExpressionIncrementPostfix; }

    virtual bool mayWriteDestinationBeforeCompletion() override
    {
        // PutValue can throw after the result is written to dstRegister.
        return true;
    }

    virtual void generateExpressionByteCode(ByteCodeBlock* codeBlock, ByteCodeGenerateContext* context, ByteCodeRegisterIndex dstRegister) override
    {
        m_argument->generateResolveAddressByteCode(codeBlock, context);
        m_argument->generateReferenceResolvedAddressByteCode(codeBlock, context);
        size_t srcIndex = context->getLastRegisterIndex();
        size_t storeIndex = m_argument->getRegister(codeBlock, context);
        codeBlock->pushCode(Increment(ByteCodeLOC(m_loc.index), srcIndex, storeIndex, dstRegister), context, this->m_loc.index);
        context->giveUpRegister();
        context->giveUpRegister();
        m_argument->generateStoreByteCode(codeBlock, context, storeIndex, false);
    }

    virtual void iterateChildrenIdentifier(const std::function<void(AtomicString name, bool isAssignment)>& fn) override
    {
        m_argument->iterateChildrenIdentifierAssigmentCase(fn);
    }

    virtual void iterateChildren(const std::function<void(Node* node)>& fn) override
    {
        fn(this);
        m_argument->iterateChildren(fn);
    }

    virtual void generateResultNotRequiredExpressionByteCode(ByteCodeBlock* codeBlock, ByteCodeGenerateContext* context) override
    {
        if (m_argument->isIdentifier()) {
            auto r = m_argument->asIdentifier()->isAllocatedOnStack(context);
            if (std::get<0>(r)) {
                m_argument->asIdentifier()->addLexicalVariableErrorsIfNeeds(codeBlock, context, std::get<2>(r), false, true);
                codeBlock->pushCode(Increment(ByteCodeLOC(m_loc.index), std::get<1>(r), std::get<1>(r)), context, this->m_loc.index);
                return;
            }
        }
        size_t resultIndex = context->getRegister();
        m_argument->generateResolveAddressByteCode(codeBlock, context);
        m_argument->generateReferenceResolvedAddressByteCode(codeBlock, context);
        size_t argumentSrc = context->getLastRegisterIndex();
        codeBlock->pushCode(Increment(ByteCodeLOC(m_loc.index), argumentSrc, resultIndex), context, this->m_loc.index);
        context->giveUpRegister();
        m_argument->generateStoreByteCode(codeBlock, context, resultIndex, false);
    }

private:
    Node* m_argument;
};
} // namespace Escargot

#endif
