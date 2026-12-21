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

#ifndef MemberExpressionNode_h
#define MemberExpressionNode_h

#include "ExpressionNode.h"
#include "IdentifierNode.h"
#include "ThisExpressionNode.h"

namespace Escargot {

class MemberExpressionNode : public ExpressionNode {
public:
    MemberExpressionNode(Node* object, Node* property, bool isPreComputedCase = false, bool isOptional = false, bool isReferencePrivateField = false)
        : ExpressionNode()
        , m_object(object)
        , m_property(property)
        , m_isPreComputedCase(isPreComputedCase)
        , m_isOptional(isOptional)
        , m_isReferencePrivateField(isReferencePrivateField)
        , m_startOfOptionalChaining(false)
    {
    }

    Node* object()
    {
        return m_object;
    }

    Node* property()
    {
        return m_property;
    }

    virtual ASTNodeType type() override { return ASTNodeType::MemberExpression; }

    virtual bool mayWriteDestinationBeforeCompletion() override
    {
        // An optional chain loads undefined into dstRegister before evaluating its links.
        return m_startOfOptionalChaining;
    }

    inline AtomicString propertyName()
    {
        ASSERT(m_isPreComputedCase);
        return ((IdentifierNode*)m_property)->name();
    }

    inline bool hasInfinityPropertyName(ByteCodeBlock* codeBlock)
    {
        ASSERT(m_isPreComputedCase);
        return (propertyName() == codeBlock->m_codeBlock->context()->staticStrings().Infinity || propertyName() == codeBlock->m_codeBlock->context()->staticStrings().NegativeInfinity);
    }

    inline bool isPreComputedCase()
    {
        return m_isPreComputedCase;
    }

    inline bool isOptional()
    {
        return m_isOptional;
    }

    inline bool isReferencePrivateField()
    {
        return m_isReferencePrivateField;
    }

    inline bool isStartOfOptionalChaining()
    {
        return m_startOfOptionalChaining;
    }

    virtual void setStartOfOptionalChaining() override
    {
        ASSERT(!m_startOfOptionalChaining);
        m_startOfOptionalChaining = true;
    }

    virtual void generateExpressionByteCode(ByteCodeBlock* codeBlock, ByteCodeGenerateContext* context, ByteCodeRegisterIndex dstIndex) override
    {
        // Fast path: arguments.length — return argc without creating ArgumentsObject
        //
        // Excluded when this member expression is the callee of a call (e.g.
        // `arguments.length()` -- nonsensical but legal syntax until it throws at
        // runtime): CallExpressionNode expects the object's register to stay alive
        // (via context->m_isHeadOfMemberExpression / m_inCallingExpressionScope) so it
        // can use it as the receiver. Our fast paths never load `arguments` into any
        // register, so skip them here and fall through to the normal path that does.
        if (m_isPreComputedCase && !m_isOptional && !m_startOfOptionalChaining
            && !context->m_isHeadOfMemberExpression
            && m_object->isIdentifier()
            && m_object->asIdentifier()->isPointsArgumentsObject(context)
            && m_property->isIdentifier()
            && m_property->asIdentifier()->name() == codeBlock->m_codeBlock->context()->staticStrings().length
            && codeBlock->m_codeBlock->hasExplicitArgumentsBinding(context->m_lexicalBlockIndex) == false
            && context->m_codeBlock->canUseIndexedVariableStorage()) {
            codeBlock->pushCode(LoadArgumentsElement(ByteCodeLOC(m_loc.index), dstIndex), context, this->m_loc.index);
            return;
        }

        // Fast path: arguments[index] where index turns out (at runtime) to be
        // >= parameterCount -- return it without creating an ArgumentsObject. See the
        // comment on LoadArgumentsElement for why the parameterCount bound matters
        // (mapped-arguments aliasing) and why anything outside it still needs the
        // real object. This only covers reads; `arguments[i] = x` still goes through
        // the normal (materializing) generateStoreByteCode path.
        //
        // Also excluded when this is the callee of a call -- e.g. `arguments[0]()` or
        // `arguments[Symbol.iterator]()` must receive the arguments object itself as
        // `this`; see the comment on the .length fast path above for why.
        if (!m_isPreComputedCase && !m_isOptional && !m_startOfOptionalChaining
            && !context->m_isHeadOfMemberExpression
            && m_object->isIdentifier()
            && m_object->asIdentifier()->isPointsArgumentsObject(context)
            && codeBlock->m_codeBlock->hasExplicitArgumentsBinding(context->m_lexicalBlockIndex) == false
            && context->m_codeBlock->canUseIndexedVariableStorage()) {
            size_t propertyIndex = m_property->getRegister(codeBlock, context);
            m_property->generateExpressionByteCode(codeBlock, context, propertyIndex);
            codeBlock->pushCode(LoadArgumentsElement(ByteCodeLOC(m_loc.index), propertyIndex, dstIndex), context, this->m_loc.index);
            context->giveUpRegister();
            return;
        }

        if (UNLIKELY(m_startOfOptionalChaining)) {
            context->pushOptionalChainingJumpPositionList();
            codeBlock->pushCode(LoadLiteral(ByteCodeLOC(m_loc.index), dstIndex, Value()), context, this->m_loc.index);
        }

        bool prevHead = context->m_isHeadOfMemberExpression;
        context->m_isHeadOfMemberExpression = false;

        bool isSimple = true;

        if (!m_object->isIdentifier() || (!m_property->isLiteral() && !m_property->isIdentifier())) {
            isSimple = false;
        }

        size_t objectIndex;
        if (isSimple || m_isPreComputedCase) {
            objectIndex = m_object->getRegister(codeBlock, context);
        } else {
            objectIndex = context->getRegister();
        }

        // we should check super binding by loading this variable
        // for covering this case eg) super[super()]
        if (m_object->isSuperExpression() && !m_isPreComputedCase && codeBlock->m_codeBlock->needsToLoadThisBindingFromEnvironment()) {
            codeBlock->pushCode(LoadThisBinding(ByteCodeLOC(m_loc.index), objectIndex), context, this->m_loc.index);
        }

        m_object->generateExpressionByteCode(codeBlock, context, objectIndex);

        if (m_isOptional) {
            codeBlock->pushCode<JumpIfUndefinedOrNull>(JumpIfUndefinedOrNull(ByteCodeLOC(m_loc.index), false, objectIndex), context, this->m_loc.index);
            size_t optionalJumpPos = codeBlock->lastCodePosition<JumpIfUndefinedOrNull>();
            context->addOptionalChainingJumpPosition(optionalJumpPos);
        }

        if (m_isPreComputedCase) {
            ASSERT(m_property->isIdentifier());
            if (UNLIKELY(m_object->isSuperExpression())) {
                size_t propertyIndex = context->getRegister();
                codeBlock->pushCode(LoadLiteral(ByteCodeLOC(m_property->asIdentifier()->m_loc.index), propertyIndex, m_property->asIdentifier()->name().string()), context, m_property->m_loc.index);
                codeBlock->pushCode(ComplexGetObjectOperation(ByteCodeLOC(m_loc.index), objectIndex, dstIndex, propertyIndex), context, this->m_loc.index);
                context->giveUpRegister();
            } else if (UNLIKELY(hasInfinityPropertyName(codeBlock))) {
                // Handle Infinity property not to be inline-cached
                // because TypedArray has a corner case (TypedArrayObject get/set should be invoked)
                // e.g. typedarr.Infinity
                size_t propertyIndex = context->getRegister();
                codeBlock->pushCode(LoadLiteral(ByteCodeLOC(m_property->asIdentifier()->m_loc.index), propertyIndex, m_property->asIdentifier()->name().string()), context, m_property->m_loc.index);
                codeBlock->pushCode(GetObject(ByteCodeLOC(m_loc.index), objectIndex, propertyIndex, dstIndex), context, this->m_loc.index);
                context->giveUpRegister();
            } else if (UNLIKELY(m_isReferencePrivateField)) {
                codeBlock->pushCode(ComplexGetObjectOperation(ByteCodeLOC(m_loc.index), objectIndex, dstIndex, m_property->asIdentifier()->name(),
                                                              needsToReferOuterClassWhenEvaluatePrivateMember(context)),
                                    context, this->m_loc.index);
            } else if (m_object->isIdentifier()
                       && m_object->asIdentifier()->isPointsArgumentsObject(context)
                       && m_property->asIdentifier()->name() == codeBlock->m_codeBlock->context()->staticStrings().length
                       && codeBlock->m_codeBlock->hasExplicitArgumentsBinding(context->m_lexicalBlockIndex) == false
                       && context->m_codeBlock->canUseIndexedVariableStorage()) {
                // Fast path: arguments.length — return argc without creating ArgumentsObject
                codeBlock->pushCode(LoadArgumentsElement(ByteCodeLOC(m_loc.index), dstIndex), context, this->m_loc.index);
            } else {
                size_t index = codeBlock->m_codeBlock->context()->useV8SourcePositions() ? m_property->m_loc.index : m_loc.index;
                codeBlock->pushCode(GetObjectPreComputedCase(ByteCodeLOC(index), objectIndex, dstIndex, m_property->asIdentifier()->name()), context, index);
            }
        } else {
            size_t propertyIndex = m_property->getRegister(codeBlock, context);
            m_property->generateExpressionByteCode(codeBlock, context, propertyIndex);
            if (UNLIKELY(m_object->isSuperExpression())) {
                codeBlock->pushCode(ComplexGetObjectOperation(ByteCodeLOC(m_loc.index), objectIndex, dstIndex, propertyIndex), context, this->m_loc.index);
            } else {
                codeBlock->pushCode(GetObject(ByteCodeLOC(m_loc.index), objectIndex, propertyIndex, dstIndex), context, this->m_loc.index);
            }
            context->giveUpRegister();
        }

        if (!(context->m_inCallingExpressionScope && prevHead)) {
            context->giveUpRegister();
        }

        if (UNLIKELY(m_startOfOptionalChaining)) {
            context->linkOptionalChainingJumpPosition(codeBlock, codeBlock->currentCodeSize());
            context->popOptionalChainingJumpPositionList();
        }
    }

    virtual void generateStoreByteCode(ByteCodeBlock* codeBlock, ByteCodeGenerateContext* context, ByteCodeRegisterIndex src, bool needToReferenceSelf) override
    {
        ASSERT(!m_isOptional);
        if (m_isPreComputedCase) {
            size_t valueIndex;
            size_t objectIndex;
            if (needToReferenceSelf) {
                valueIndex = src;
                objectIndex = m_object->getRegister(codeBlock, context);
                m_object->generateExpressionByteCode(codeBlock, context, objectIndex);
            } else {
                valueIndex = src;
                objectIndex = context->getLastRegisterIndex();
            }

            if (UNLIKELY(m_object->isSuperExpression())) {
                size_t propertyIndex = context->getRegister();
                // A logical assignment may have released the RHS register before storing it.
                const bool overlapsValue = propertyIndex == valueIndex;
                if (overlapsValue) {
                    propertyIndex = context->getRegister();
                }
                codeBlock->pushCode(LoadLiteral(ByteCodeLOC(m_property->asIdentifier()->m_loc.index), propertyIndex, m_property->asIdentifier()->name().string()), context, m_property->m_loc.index);
                codeBlock->pushCode(ComplexSetObjectOperation(ByteCodeLOC(m_loc.index), objectIndex, propertyIndex, valueIndex), context, this->m_loc.index);
                context->giveUpRegisters(overlapsValue ? 3 : 2);
            } else if (UNLIKELY(hasInfinityPropertyName(codeBlock))) {
                // Handle Infinity property not to be inline-cached
                // because TypedArray has a corner case (TypedArrayObject get/set should be invoked)
                // e.g. typedarr.Infinity
                size_t propertyIndex = m_property->getRegister(codeBlock, context);
                codeBlock->pushCode(LoadLiteral(ByteCodeLOC(m_property->asIdentifier()->m_loc.index), propertyIndex, m_property->asIdentifier()->name().string()), context, m_property->m_loc.index);
                codeBlock->pushCode(SetObjectOperation(ByteCodeLOC(m_loc.index), objectIndex, propertyIndex, valueIndex), context, this->m_loc.index);
                context->giveUpRegister();
                context->giveUpRegister();
            } else if (UNLIKELY(m_isReferencePrivateField)) {
                codeBlock->pushCode(ComplexSetObjectOperation(ByteCodeLOC(m_loc.index), objectIndex,
                                                              m_property->asIdentifier()->name(), valueIndex,
                                                              needsToReferOuterClassWhenEvaluatePrivateMember(context)),
                                    context, this->m_loc.index);
                context->giveUpRegister();
            } else {
                codeBlock->pushCode(SetObjectPreComputedCase(ByteCodeLOC(m_loc.index), objectIndex, m_property->asIdentifier()->name(), valueIndex), context, this->m_loc.index);
                context->giveUpRegister();
            }
        } else {
            size_t valueIndex;
            size_t objectIndex;
            size_t propertyIndex;
            if (needToReferenceSelf) {
                valueIndex = src;
                bool previousCanSkipCopy = context->m_canSkipCopyToRegister;
                if (m_object->isIdentifier()) {
                    context->m_canSkipCopyToRegister = canUseDirectRegister(context, m_object, m_property);
                } else if (m_object->isAssignmentOperation() && !m_object->isAssignmentExpressionSimple()) {
                    context->m_canSkipCopyToRegister = false;
                }
                objectIndex = m_object->getRegister(codeBlock, context);
                m_object->generateExpressionByteCode(codeBlock, context, objectIndex);
                context->m_canSkipCopyToRegister = previousCanSkipCopy;
                propertyIndex = m_property->getRegister(codeBlock, context);
                m_property->generateExpressionByteCode(codeBlock, context, propertyIndex);
                propertyIndex = context->getLastRegisterIndex();
            } else {
                valueIndex = src;
                propertyIndex = context->getLastRegisterIndex();
                objectIndex = context->getLastRegisterIndex(1);
            }
            if (m_object->isSuperExpression()) {
                codeBlock->pushCode(ComplexSetObjectOperation(ByteCodeLOC(m_loc.index), objectIndex, propertyIndex, valueIndex), context, this->m_loc.index);
            } else {
                codeBlock->pushCode(SetObjectOperation(ByteCodeLOC(m_loc.index), objectIndex, propertyIndex, valueIndex), context, this->m_loc.index);
            }
            context->giveUpRegister();
            context->giveUpRegister();
        }
    }

    virtual void generateResolveAddressByteCode(ByteCodeBlock* codeBlock, ByteCodeGenerateContext* context) override
    {
        // we should check super binding by loading this variable
        // for covering this case eg) super[super()]
        if (!m_isPreComputedCase && m_object->isSuperExpression() && codeBlock->m_codeBlock->needsToLoadThisBindingFromEnvironment()) {
            codeBlock->pushCode(LoadThisBinding(ByteCodeLOC(m_loc.index), context->getRegister()), context, this->m_loc.index);
            context->giveUpRegister();
        }

        bool previousCanSkipCopy = context->m_canSkipCopyToRegister;
        if (!m_isPreComputedCase) {
            // Preserve the base if evaluating the key can change its local.
            if (m_object->isIdentifier()) {
                context->m_canSkipCopyToRegister = canUseDirectRegister(context, m_object, m_property);
            } else if (m_object->isAssignmentOperation() && !m_object->isAssignmentExpressionSimple()) {
                context->m_canSkipCopyToRegister = false;
            }
        }
        ByteCodeRegisterIndex objectIndex = m_object->getRegister(codeBlock, context);
        m_object->generateExpressionByteCode(codeBlock, context, objectIndex);
        context->m_canSkipCopyToRegister = previousCanSkipCopy;

        if (!m_isPreComputedCase) {
            ByteCodeRegisterIndex propertyIndex = m_property->getRegister(codeBlock, context);
            m_property->generateExpressionByteCode(codeBlock, context, propertyIndex);
        }
    }

    virtual void generateReferenceResolvedAddressByteCode(ByteCodeBlock* codeBlock, ByteCodeGenerateContext* context) override
    {
        if (m_isPreComputedCase) {
            size_t objectIndex = context->getLastRegisterIndex();
            size_t resultIndex = context->getRegister();
            if (UNLIKELY(hasInfinityPropertyName(codeBlock))) {
                // Handle Infinity property not to be inline-cached
                // because TypedArray has a corner case (TypedArrayObject get/set should be invoked)
                // e.g. typedarr.Infinity
                size_t propertyIndex = m_property->getRegister(codeBlock, context);
                codeBlock->pushCode(LoadLiteral(ByteCodeLOC(m_property->asIdentifier()->m_loc.index), propertyIndex, m_property->asIdentifier()->name().string()), context, m_property->m_loc.index);
                codeBlock->pushCode(GetObject(ByteCodeLOC(m_loc.index), objectIndex, propertyIndex, resultIndex), context, this->m_loc.index);
                context->giveUpRegister();
            } else if (UNLIKELY(m_isReferencePrivateField)) {
                codeBlock->pushCode(ComplexGetObjectOperation(ByteCodeLOC(m_loc.index), objectIndex, resultIndex, m_property->asIdentifier()->name(),
                                                              needsToReferOuterClassWhenEvaluatePrivateMember(context)),
                                    context, this->m_loc.index);
            } else {
                size_t index = codeBlock->m_codeBlock->context()->useV8SourcePositions() ? m_property->m_loc.index : m_loc.index;
                codeBlock->pushCode(GetObjectPreComputedCase(ByteCodeLOC(index), objectIndex, resultIndex, m_property->asIdentifier()->name()), context, index);
            }
        } else {
            size_t objectIndex = context->getLastRegisterIndex(1);
            size_t propertyIndex = context->getLastRegisterIndex();
            size_t dstIndex = context->getRegister();
            if (UNLIKELY(m_object->isSuperExpression())) {
                codeBlock->pushCode(ComplexGetObjectOperation(ByteCodeLOC(m_loc.index), objectIndex, dstIndex, propertyIndex), context, this->m_loc.index);
            } else {
                codeBlock->pushCode(GetObject(ByteCodeLOC(m_loc.index), objectIndex, propertyIndex, dstIndex), context, this->m_loc.index);
            }
        }
    }

    virtual void iterateChildrenIdentifier(const std::function<void(AtomicString name, bool isAssignment)>& fn) override
    {
        m_object->iterateChildrenIdentifier(fn);
        if (!m_isPreComputedCase) {
            m_property->iterateChildrenIdentifier(fn);
        }
    }

    virtual void iterateChildrenIdentifierAssigmentCase(const std::function<void(AtomicString name, bool isAssignment)>& fn) override
    {
        m_object->iterateChildrenIdentifierAssigmentCase(fn);
        if (!m_isPreComputedCase) {
            m_property->iterateChildrenIdentifierAssigmentCase(fn);
        }
    }

    virtual void iterateChildren(const std::function<void(Node* node)>& fn) override
    {
        fn(this);

        m_object->iterateChildren(fn);
        m_property->iterateChildren(fn);
    }

    bool needsToReferOuterClassWhenEvaluatePrivateMember(ByteCodeGenerateContext* context)
    {
        ASSERT(m_isReferencePrivateField);

        auto pnames = context->m_codeBlock->classPrivateNames();
        if (pnames) {
            for (size_t i = 0; i < pnames->size(); i++) {
                AtomicString name = pnames->data()[i];

                InterpretedCodeBlock* c = context->m_codeBlock->parent();

                while (c) {
                    auto parentNames = c->classPrivateNames();
                    if (parentNames) {
                        for (size_t j = 0; j < parentNames->size(); j++) {
                            if (parentNames->data()[j] == name) {
                                return false;
                            }
                        }
                    }
                    c = c->parent();
                }
            }
        }

        return true;
    }

private:
    Node* m_object; // object: Expression;
    Node* m_property; // property: Identifier | Expression;

    bool m_isPreComputedCase;
    bool m_isOptional;
    bool m_isReferencePrivateField;
    bool m_startOfOptionalChaining;
};
} // namespace Escargot

#endif
