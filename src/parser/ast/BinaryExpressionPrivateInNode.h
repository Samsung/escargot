/*
 * Copyright (c) 2022-present Samsung Electronics Co., Ltd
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

#ifndef BinaryExpressionPrivateInNode_h
#define BinaryExpressionPrivateInNode_h

#include "BinaryExpressionNode.h"

namespace Escargot {

class BinaryExpressionPrivateInNode : public BinaryExpressionNode {
public:
    using BinaryExpressionNode::BinaryExpressionNode;

    virtual void generateExpressionByteCode(ByteCodeBlock* codeBlock, ByteCodeGenerateContext* context, ByteCodeRegisterIndex dstRegister) override
    {
        bool isSlow = !canUseDirectRegister(context, m_left, m_right);
        bool directBefore = context->m_canSkipCopyToRegister;
        if (isSlow) {
            context->m_canSkipCopyToRegister = false;
        }
        size_t src0 = context->getRegister();
        size_t src1 = m_right->getRegister(codeBlock, context);
        AtomicString p = m_left->asIdentifier()->name();
        codeBlock->pushCode(LoadLiteral(ByteCodeLOC(m_loc.index), src0, Value(p.string())), context, this->m_loc.index);
        m_right->generateExpressionByteCode(codeBlock, context, src1);

        context->giveUpRegister();
        context->giveUpRegister();

        // Private name lists are retained where declarations can shadow one another.
        // Pin a known declaration to its lexical class. With no such list, the
        // name can be searched for along the enclosing classes.
        size_t classDepth = 0;
        size_t lookup = 1;
        for (auto* block = context->m_codeBlock; block; block = block->parent()) {
            if (!block->isPrivateClassContext()) {
                continue;
            }
            auto names = block->classPrivateNames();
            if (names && std::find(names->begin(), names->end(), p) != names->end()) {
                lookup = classDepth + 2;
                break;
            }
            ++classDepth;
        }
        ASSERT(lookup <= std::numeric_limits<ByteCodeRegisterIndex>::max());
        codeBlock->pushCode(BinaryInOperation(ByteCodeLOC(m_loc.index), src0, src1, dstRegister, lookup), context, this->m_loc.index);

        context->m_canSkipCopyToRegister = directBefore;
    }

    virtual ASTNodeType type() override { return ASTNodeType::BinaryExpressionPrivateIn; }
};
} // namespace Escargot

#endif
