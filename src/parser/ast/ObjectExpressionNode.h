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

#ifndef ObjectExpressionNode_h
#define ObjectExpressionNode_h

#include "ExpressionNode.h"
#include "IdentifierNode.h"
#include "ObjectPatternNode.h"
#include "PropertyNode.h"
#include "SpreadElementNode.h"

namespace Escargot {

class ObjectExpressionNode : public ExpressionNode {
public:
    explicit ObjectExpressionNode(const NodeList& properties)
        : ExpressionNode()
        , m_properties(properties)
    {
    }

    NodeList& properties()
    {
        return m_properties;
    }

    size_t generateInitValueByteCode(ByteCodeBlock* codeBlock, ByteCodeGenerateContext* context, PropertyNode* p, ByteCodeRegisterIndex dstRegister)
    {
        size_t valueIndex = p->value()->getRegister(codeBlock, context);
        const ClassContextInformation classInfoBefore = context->m_classInfo;
        context->m_classInfo.m_prototypeIndex = dstRegister;
        context->m_classInfo.m_constructorIndex = SIZE_MAX;
        context->m_classInfo.m_superIndex = SIZE_MAX;
        p->value()->generateExpressionByteCode(codeBlock, context, valueIndex);
        context->m_classInfo = classInfoBefore;
        return valueIndex;
    }

    virtual ASTNodeType type() override { return ASTNodeType::ObjectExpression; }

    virtual bool mayWriteDestinationBeforeCompletion() override
    {
        // The object is created in dstRegister before its properties are evaluated.
        return true;
    }

    virtual void generateExpressionByteCode(ByteCodeBlock* codeBlock, ByteCodeGenerateContext* context, ByteCodeRegisterIndex dstRegister) override
    {
        // Fast path: object literal with only simple key-value pairs
        // (identifier keys, no getters/setters, no spread, no __proto__, <= CreateOnlyKeyValueObject::kMaxKeyCount properties)
        if (m_properties.size() > 0 && m_properties.size() <= CreateOnlyKeyValueObject::kMaxKeyCount) {
            bool canUseFastPath = true;
            AtomicString keys[CreateOnlyKeyValueObject::kMaxKeyCount];
            size_t keyCount = m_properties.size();
            size_t idx = 0;
            for (SentinelNode* property = m_properties.begin(); property != m_properties.end(); property = property->next()) {
                if (!property->astNode()->isProperty()) {
                    canUseFastPath = false;
                    break;
                }
                PropertyNode* p = property->astNode()->asProperty();
                if (p->kind() != PropertyNode::Kind::Init) {
                    canUseFastPath = false;
                    break;
                }
                if (!p->key()->isIdentifier() || p->computed()) {
                    canUseFastPath = false;
                    break;
                }
                // __proto__ key is handled specially (sets prototype), skip fast path
                if (p->key()->asIdentifier()->name() == codeBlock->codeBlock()->context()->staticStrings().__proto__) {
                    canUseFastPath = false;
                    break;
                }
                // Check for duplicate keys - if duplicates exist, the last value
                // should win per JS spec, which requires the slow path to handle properly
                AtomicString keyName = p->key()->asIdentifier()->name();
                for (size_t j = 0; j < idx; j++) {
                    if (keys[j] == keyName) {
                        canUseFastPath = false;
                        break;
                    }
                }
                if (!canUseFastPath) {
                    break;
                }

                bool hasFunctionOnRightSide = p->value()->type() == ASTNodeType::FunctionExpression || p->value()->type() == ASTNodeType::ArrowFunctionExpression;
                bool hasClassOnRightSide = p->value()->type() == ASTNodeType::ClassExpression && !p->value()->asClassExpression()->classNode().classBody()->hasStaticMemberName(codeBlock->m_codeBlock->context()->staticStrings().name);
                if (hasFunctionOnRightSide || hasClassOnRightSide) {
                    canUseFastPath = false;
                    break;
                }
                keys[idx++] = keyName;
            }

            if (canUseFastPath) {
                // Allocate registers for all values
                ByteCodeRegisterIndex valueIndices[CreateOnlyKeyValueObject::kMaxKeyCount];
                for (size_t i = 0; i < keyCount; i++) {
                    valueIndices[i] = context->getRegister();
                }

                // Generate value expressions into the allocated registers
                idx = 0;
                for (SentinelNode* property = m_properties.begin(); property != m_properties.end(); property = property->next()) {
                    PropertyNode* p = property->astNode()->asProperty();
                    const ClassContextInformation classInfoBefore = context->m_classInfo;
                    context->m_classInfo.m_prototypeIndex = dstRegister;
                    context->m_classInfo.m_constructorIndex = SIZE_MAX;
                    context->m_classInfo.m_superIndex = SIZE_MAX;
                    p->value()->generateExpressionByteCode(codeBlock, context, valueIndices[idx]);
                    context->m_classInfo = classInfoBefore;
                    idx++;
                }

                // Emit the CreateOnlyKeyValueObject bytecode
                size_t codePos = codeBlock->currentCodeSize();
                codeBlock->pushCode(CreateOnlyKeyValueObject(ByteCodeLOC(m_loc.index), dstRegister, keyCount, keys, valueIndices), context, this->m_loc.index);

                // Give up the value registers
                for (size_t i = 0; i < keyCount; i++) {
                    context->giveUpRegister();
                }

                codeBlock->m_shouldClearStack = true;
                return;
            }
        }

        size_t objectCreationDataIndex = SIZE_MAX;
        size_t objectCreationDataRegisterSize = 0;
        size_t initCodePosition = codeBlock->currentCodeSize();

        bool needsToUseBigPropertyFilterOnInterpreter = m_properties.size() >= 512;
        bool needsToUseNameFilterOnInterpreter = !needsToUseBigPropertyFilterOnInterpreter && m_properties.size() >= 6;
        if (needsToUseNameFilterOnInterpreter || needsToUseBigPropertyFilterOnInterpreter) {
            for (SentinelNode* property = m_properties.begin(); property != m_properties.end(); property = property->next()) {
                if (!property->astNode()->isProperty()) {
                    needsToUseBigPropertyFilterOnInterpreter = needsToUseNameFilterOnInterpreter = false;
                }
            }
        }

        if (m_properties.size()) {
            objectCreationDataIndex = context->getRegister();
            objectCreationDataRegisterSize = 1;

            bool shouldAllocateDataOnHeap = codeBlock->codeBlock()->isAsyncOrGenerator();
            if (!shouldAllocateDataOnHeap) {
                for (size_t i = sizeof(Value); i < sizeof(CreateObjectPrepare::CreateObjectData); i += sizeof(Value)) {
                    objectCreationDataRegisterSize++;
                    context->getRegister();
                }
                if (needsToUseNameFilterOnInterpreter) {
                    for (size_t i = 0; i < sizeof(CreateObjectPrepare::CreateObjectPropertyFilter); i += sizeof(Value)) {
                        objectCreationDataRegisterSize++;
                        context->getRegister();
                    }
                }
            }

            codeBlock->pushCode(CreateObjectPrepare(ByteCodeLOC(m_loc.index), objectCreationDataIndex, dstRegister,
                                                    needsToUseNameFilterOnInterpreter, needsToUseBigPropertyFilterOnInterpreter),
                                context, this->m_loc.index);
        }

        bool allPrecomputed = true;
        for (SentinelNode* property = m_properties.begin(); property != m_properties.end(); property = property->next()) {
            if (property->astNode()->isProperty()) {
                PropertyNode* p = property->astNode()->asProperty();
                bool hasKeyName = false;
                size_t propertyIndex = SIZE_MAX;
                if (p->key()->isIdentifier() && !p->computed()) {
                    hasKeyName = true;
                    propertyIndex = context->getRegister();
                    codeBlock->pushCode(LoadLiteral(ByteCodeLOC(m_loc.index), propertyIndex, Value(p->key()->asIdentifier()->name().string())), context, this->m_loc.index);
                } else {
                    allPrecomputed = false;
                    propertyIndex = p->key()->getRegister(codeBlock, context);
                    p->key()->generateExpressionByteCode(codeBlock, context, propertyIndex);
                }

                size_t valueIndex = generateInitValueByteCode(codeBlock, context, p, dstRegister);
                if (p->kind() == PropertyNode::Kind::Init) {
                    Node* value = p->value();
                    bool needsFunctionName = value->type() == ASTNodeType::ArrowFunctionExpression
                        || (value->type() == ASTNodeType::FunctionExpression && !value->asFunctionExpression()->functionName().string()->length());
                    if (value->type() == ASTNodeType::ClassExpression) {
                        const auto& classNode = value->asClassExpression()->classNode();
                        needsFunctionName = !classNode.id() && !classNode.classBody()->hasStaticMemberName(codeBlock->m_codeBlock->context()->staticStrings().name);
                    }
                    codeBlock->pushCode(CreateObjectPrepare(ByteCodeLOC(m_loc.index), hasKeyName, objectCreationDataIndex, propertyIndex, valueIndex, !p->isProtoSetter() && !hasKeyName && needsFunctionName, p->isProtoSetter()), context, this->m_loc.index);
                } else {
                    ASSERT(p->kind() == PropertyNode::Kind::Get || p->kind() == PropertyNode::Kind::Set);
                    codeBlock->pushCode(CreateObjectPrepare(ByteCodeLOC(m_loc.index), hasKeyName, p->kind() == PropertyNode::Kind::Get, objectCreationDataIndex, propertyIndex, valueIndex), context, this->m_loc.index);
                }

                context->giveUpRegister(); // value
                context->giveUpRegister(); // key
            } else {
                allPrecomputed = false;
                // handle spread element in Object initialization
                ASSERT(property->astNode()->type() == ASTNodeType::SpreadElement);
                Node* element = property->astNode()->asSpreadElement()->argument();

                ByteCodeRegisterIndex elementIndex = element->getRegister(codeBlock, context);
                ByteCodeRegisterIndex dataIndex = context->getRegister();
                ByteCodeRegisterIndex keyIndex = context->getRegister();
                ByteCodeRegisterIndex valueIndex = context->getRegister();

                element->generateExpressionByteCode(codeBlock, context, elementIndex);

                codeBlock->pushCode<JumpIfUndefinedOrNull>(JumpIfUndefinedOrNull(ByteCodeLOC(m_loc.index), false, elementIndex), context, this->m_loc.index);
                size_t pos = codeBlock->lastCodePosition<JumpIfUndefinedOrNull>();

                codeBlock->pushCode(CreateEnumerateObject(ByteCodeLOC(m_loc.index), elementIndex, dataIndex, true), context, this->m_loc.index);

                size_t checkPos = codeBlock->currentCodeSize();
                codeBlock->pushCode(CheckLastEnumerateKey(ByteCodeLOC(m_loc.index)), context, this->m_loc.index);
                codeBlock->peekCode<CheckLastEnumerateKey>(checkPos)->m_registerIndex = dataIndex;
                codeBlock->pushCode(GetEnumerateKey(ByteCodeLOC(m_loc.index), keyIndex, dataIndex), context, this->m_loc.index);

                codeBlock->pushCode(GetObject(ByteCodeLOC(m_loc.index), elementIndex, keyIndex, valueIndex), context, this->m_loc.index);
                codeBlock->pushCode(CreateObjectPrepare(ByteCodeLOC(m_loc.index), false, objectCreationDataIndex, keyIndex, valueIndex, false), context, this->m_loc.index);
                codeBlock->pushCode(Jump(ByteCodeLOC(m_loc.index), checkPos), context, this->m_loc.index);

                size_t exitPos = codeBlock->currentCodeSize();
                codeBlock->peekCode<CheckLastEnumerateKey>(checkPos)->m_exitPosition = exitPos;

                // for drop elementIndex, dataIndex, keyIndex, valueIndex
                context->giveUpRegister();
                context->giveUpRegister();
                context->giveUpRegister();
                context->giveUpRegister();

                codeBlock->peekCode<JumpIfUndefinedOrNull>(pos)->m_jumpPosition = codeBlock->currentCodeSize();
            }
        }

        codeBlock->pushCode(CreateObject(ByteCodeLOC(m_loc.index), dstRegister, objectCreationDataIndex), context, this->m_loc.index);
        if (m_properties.size()) {
            codeBlock->peekCode<CreateObjectPrepare>(initCodePosition)->m_allPrecomputed = allPrecomputed;
            codeBlock->peekCode<CreateObjectPrepare>(initCodePosition)->m_propertyReserveSize = m_properties.size();
            for (size_t i = 0; i < objectCreationDataRegisterSize; i++) {
                context->giveUpRegister();
            }
        }
        codeBlock->m_shouldClearStack = true;
    }

    virtual void iterateChildrenIdentifier(const std::function<void(AtomicString name, bool isAssignment)>& fn) override
    {
        for (SentinelNode* property = m_properties.begin(); property != m_properties.end(); property = property->next()) {
            if (property->astNode()->isProperty()) {
                PropertyNode* p = property->astNode()->asProperty();
                if (!(p->key()->isIdentifier() && !p->computed())) {
                    p->key()->iterateChildrenIdentifier(fn);
                }
                p->value()->iterateChildrenIdentifier(fn);
            }
        }
    }

    virtual void iterateChildren(const std::function<void(Node* node)>& fn) override
    {
        fn(this);

        for (SentinelNode* property = m_properties.begin(); property != m_properties.end(); property = property->next()) {
            property->astNode()->iterateChildren(fn);
        }
    }

private:
    NodeList m_properties;
};
} // namespace Escargot

#endif
