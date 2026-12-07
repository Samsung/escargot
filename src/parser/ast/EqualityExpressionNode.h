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

#ifndef EqualityExpressionNode_h
#define EqualityExpressionNode_h

#include "BinaryExpressionNode.h"
#include "LiteralNode.h"
#include "UnaryExpressionTypeOfNode.h"

namespace Escargot {

class EqualityExpressionNode : public BinaryExpressionNode {
public:
    using BinaryExpressionNode::BinaryExpressionNode;

    virtual void generateExpressionByteCode(ByteCodeBlock* codeBlock, ByteCodeGenerateContext* context, ByteCodeRegisterIndex dstRegister) override
    {
        generateComparison(codeBlock, context, dstRegister);
    }

    size_t generateJumpIfFalse(ByteCodeBlock* codeBlock, ByteCodeGenerateContext* context)
    {
        return generateComparison(codeBlock, context, REGISTER_LIMIT);
    }

private:
    Optional<Node*> typeTestOperand(ByteCodeGenerateContext* context, TypeofKind& kind)
    {
        Node* expr = m_left;
        Node* literal = m_right;
        if (literal->type() == ASTNodeType::UnaryExpressionTypeOf) {
            std::swap(expr, literal);
        }
        if (expr->type() != ASTNodeType::UnaryExpressionTypeOf || !literal->isLiteral()) {
            return NullOption;
        }
        const Value& value = literal->asLiteral()->value();
        if (!value.isString()) {
            return NullOption;
        }
        for (uint8_t i = 0; i < static_cast<uint8_t>(TypeofKind::Count); ++i) {
            kind = static_cast<TypeofKind>(i);
            const char* name = typeofKindName(kind);
            if (value.asString()->equals(name, strlen(name))) {
                return static_cast<UnaryExpressionTypeOfNode*>(expr)->operandForTypeTest(context);
            }
        }
        return NullOption;
    }

    size_t generateComparison(ByteCodeBlock* codeBlock, ByteCodeGenerateContext* context, ByteCodeRegisterIndex dstRegister)
    {
        const bool negate = type() == ASTNodeType::BinaryExpressionNotEqual || type() == ASTNodeType::BinaryExpressionNotStrictEqual;
        const ByteCodeLOC loc(m_loc.index);
        TypeofKind kind;
        if (auto operand = typeTestOperand(context, kind)) {
            context->checkStack();
            auto src = operand->getRegister(codeBlock, context);
            operand->generateExpressionByteCode(codeBlock, context, src);
            context->giveUpRegister();
            size_t pos = codeBlock->currentCodeSize();
            if (dstRegister == REGISTER_LIMIT) {
                codeBlock->pushCode(JumpIfTypeof(loc, src, kind, negate), context, m_loc.index);
            } else {
                codeBlock->pushCode(TypeofIs(loc, src, dstRegister, kind, negate), context, m_loc.index);
            }
            return pos;
        }

        bool directBefore = context->m_canSkipCopyToRegister;
        if (!canUseDirectRegister(context, m_left, m_right)) {
            context->m_canSkipCopyToRegister = false;
        }
        size_t src0 = m_left->getRegister(codeBlock, context);
        size_t src1 = m_right->getRegister(codeBlock, context);
        m_left->generateExpressionByteCode(codeBlock, context, src0);
        m_right->generateExpressionByteCode(codeBlock, context, src1);
        context->giveUpRegister();
        context->giveUpRegister();

        const bool strict = type() == ASTNodeType::BinaryExpressionStrictEqual || type() == ASTNodeType::BinaryExpressionNotStrictEqual;
        size_t pos = codeBlock->currentCodeSize();
        if (dstRegister == REGISTER_LIMIT) {
            codeBlock->pushCode(JumpIfEqual(loc, src0, src1, strict, !negate), context, m_loc.index);
        } else if (strict) {
            codeBlock->pushCode(BinaryStrictEqual(loc, src0, src1, dstRegister, negate), context, m_loc.index);
        } else {
            codeBlock->pushCode(BinaryEqual(loc, src0, src1, dstRegister, negate), context, m_loc.index);
        }
        context->m_canSkipCopyToRegister = directBefore;
        return pos;
    }
};
} // namespace Escargot

#endif
