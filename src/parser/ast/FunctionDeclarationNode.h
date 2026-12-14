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

#ifndef FunctionDeclarationNode_h
#define FunctionDeclarationNode_h

namespace Escargot {

class FunctionDeclarationNode : public StatementNode {
public:
    FunctionDeclarationNode(size_t subCodeBlockIndex, const AtomicString& functionName)
        : m_functionName(functionName)
        , m_subCodeBlockIndex(subCodeBlockIndex)
    {
    }

    virtual ASTNodeType type() override { return ASTNodeType::FunctionDeclaration; }
    AtomicString functionName() { return m_functionName; }
    virtual void generateStatementByteCode(ByteCodeBlock* codeBlock, ByteCodeGenerateContext* context) override
    {
        codeBlock->m_shouldClearStack = true;

        auto* scope = context->m_codeBlock;
        if (!scope->childBlockAt(m_subCodeBlockIndex)->copiesAnnexBFunctionBinding()) {
            return;
        }

        // Block instantiation creates the lexical function. Evaluation of the
        // declaration copies the current lexical value into its var binding.
        IdentifierNode identifier(m_functionName);
        identifier.m_loc = m_loc;
        auto value = context->getRegister();
        identifier.generateExpressionByteCode(codeBlock, context, value);

        if (!scope->canUseIndexedVariableStorage()) {
            codeBlock->pushCode(InitializeByName(ByteCodeLOC(m_loc.index), value, m_functionName, false), context, m_loc.index);
        } else {
            auto binding = scope->indexedIdentifierInfo(m_functionName, context, true);
            ASSERT(binding.m_isResultSaved && binding.m_type == InterpretedCodeBlock::IndexedIdentifierInfo::VarDeclared);
            if (binding.m_isStackAllocated) {
                codeBlock->pushCode(Move(ByteCodeLOC(m_loc.index), value, REGULAR_REGISTER_LIMIT + binding.m_index), context, m_loc.index);
            } else {
                codeBlock->pushCode(StoreByHeapIndex(ByteCodeLOC(m_loc.index), value, binding.m_upperIndex, binding.m_index), context, m_loc.index);
            }
        }
        context->giveUpRegister();
    }

private:
    AtomicString m_functionName;
    size_t m_subCodeBlockIndex;
};
} // namespace Escargot

#endif
