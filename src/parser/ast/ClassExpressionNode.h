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

#ifndef ClassExpressionNode_h
#define ClassExpressionNode_h

#include "ClassNode.h"
#include "ClassBodyNode.h"
#include "FunctionExpressionNode.h"
#include "ExpressionNode.h"

namespace Escargot {

class ClassExpressionNode : public ExpressionNode {
public:
    ClassExpressionNode() {}
    ClassExpressionNode(Node* id, Node* superClass, Node* classBody, LexicalBlockIndex classBodyLexicalBlockIndex, ClassSourceText* classSrc)
        : ExpressionNode()
        // id can be nullptr
        , m_class(id, superClass, classBody->asClassBody(), classBodyLexicalBlockIndex, classSrc)
    {
    }

    const ClassNode& classNode()
    {
        return m_class;
    }

    virtual ASTNodeType type() override { return ASTNodeType::ClassExpression; }

    virtual bool mayWriteDestinationBeforeCompletion() override
    {
        // The constructor is created in dstRegister before computed keys and static initializers run.
        return true;
    }

    virtual void generateExpressionByteCode(ByteCodeBlock* codeBlock, ByteCodeGenerateContext* context, ByteCodeRegisterIndex dstIndex) override
    {
        Node* classIdent = m_class.id();
        bool hasSuper = m_class.superClass();

        // A class definition is always strict mode code. When the surrounding code
        // is not strict, force strict mode while the heritage expression and the
        // computed property names are evaluated.
        bool needStrictModeSwitch = !codeBlock->m_codeBlock->isStrict();
        ByteCodeRegisterIndex savedStrictRegister = REGISTER_LIMIT;
        if (needStrictModeSwitch) {
            savedStrictRegister = context->getRegister();
            codeBlock->pushCode(SetExecutionStateInStrictMode(ByteCodeLOC(m_loc.index), true, savedStrictRegister), context, this->m_loc.index);
        }

        const ClassContextInformation classInfoBefore = context->m_classInfo;
        context->m_classInfo.m_constructorIndex = dstIndex;
        context->m_classInfo.m_prototypeIndex = context->getRegister();
        context->m_classInfo.m_superIndex = hasSuper ? context->getRegister() : SIZE_MAX;
        // add class name property if there is no 'name' static member
        if (m_class.classBody()->hasStaticMemberName(codeBlock->m_codeBlock->context()->staticStrings().name)) {
            context->m_classInfo.m_name = Optional<AtomicString>();
        } else {
            context->m_classInfo.m_name = classIdent ? classIdent->asIdentifier()->name() : m_implicitName;
        }
        context->m_classInfo.m_src = m_class.classSrc();
        codeBlock->m_otherLiteralData.push_back(context->m_classInfo.m_src.value());

        size_t lexicalBlockIndexBefore = context->m_lexicalBlockIndex;
        ByteCodeBlock::ByteCodeLexicalBlockContext blockContext;
        if (m_class.classBodyLexicalBlockIndex() != LEXICAL_BLOCK_INDEX_MAX) {
            context->m_lexicalBlockIndex = m_class.classBodyLexicalBlockIndex();
            InterpretedCodeBlock::BlockInfo* bi = codeBlock->m_codeBlock->blockInfo(m_class.classBodyLexicalBlockIndex());
            blockContext = codeBlock->pushLexicalBlock(context, bi, this);
        }

        if (hasSuper && !m_class.superClass()->isIdentifier()) {
            m_class.superClass()->generateExpressionByteCode(codeBlock, context, context->m_classInfo.m_superIndex);
        }

        if (hasSuper && m_class.superClass()->isIdentifier()) {
            m_class.superClass()->generateExpressionByteCode(codeBlock, context, context->m_classInfo.m_superIndex);
        }

        if (m_class.classBody()->hasConstructor()) {
            m_class.classBody()->constructor()->generateExpressionByteCode(codeBlock, context, dstIndex);
        } else {
            codeBlock->pushCode(InitializeClass(ByteCodeLOC(m_loc.index), dstIndex, context->m_classInfo.m_prototypeIndex,
                                                context->m_classInfo.m_superIndex, nullptr, context->m_classInfo.m_src.value(),
                                                context->m_classInfo.m_name),
                                context, this->m_loc.index);
        }

        if (m_inferNameFromClassField) {
            codeBlock->pushCode(InitializeClass(ByteCodeLOC(m_loc.index), dstIndex, InitializeClass::SetFieldFunctionName), context, m_loc.index);
        }
        bool hasClassBlock = m_class.classBodyLexicalBlockIndex() != LEXICAL_BLOCK_INDEX_MAX;
        m_class.classBody()->generateClassInitializer(codeBlock, context, dstIndex, hasClassBlock ? classIdent : nullptr);

        if (hasClassBlock) {
            codeBlock->finalizeLexicalBlock(context, blockContext);
            context->m_lexicalBlockIndex = lexicalBlockIndexBefore;
        }

        if (context->m_classInfo.m_superIndex != SIZE_MAX) {
            context->giveUpRegister(); // for drop m_superIndex
        }

        context->giveUpRegister(); // for drop m_bodyIndex

        context->m_classInfo = classInfoBefore;

        if (needStrictModeSwitch) {
            codeBlock->pushCode(SetExecutionStateInStrictMode(ByteCodeLOC(m_loc.index), false, savedStrictRegister), context, this->m_loc.index);
            context->giveUpRegister(); // for drop savedStrictRegister
        }
    }

    virtual void iterateChildrenIdentifier(const std::function<void(AtomicString name, bool isAssignment)>& fn) override
    {
        if (m_class.superClass()) {
            m_class.superClass()->iterateChildrenIdentifier(fn);
        }

        m_class.classBody()->iterateChildrenIdentifier(fn);
    }

    virtual void iterateChildren(const std::function<void(Node* node)>& fn) override
    {
        fn(this);

        if (m_class.id()) {
            m_class.id()->iterateChildren(fn);
        }

        if (m_class.superClass()) {
            m_class.superClass()->iterateChildren(fn);
        }

        if (m_class.classBody()) {
            m_class.classBody()->iterateChildren(fn);
        }
    }

    void tryToSetImplicitName(AtomicString s)
    {
        if (!m_class.id()) {
            m_implicitName = s;
        }
    }

    void inferNameFromClassField()
    {
        m_inferNameFromClassField = !m_class.id();
    }

private:
    ClassNode m_class;
    bool m_inferNameFromClassField = false;
    AtomicString m_implicitName;
};
} // namespace Escargot

#endif
