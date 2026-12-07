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

#ifndef PropertyNode_h
#define PropertyNode_h

#include "Node.h"
#include "StatementNode.h"

namespace Escargot {

class PropertyNode : public Node {
public:
    enum Kind {
        Init,
        Get,
        Set
    };

    PropertyNode(Node* key, Node* value, Kind kind, bool computed, bool shorthand, bool isProtoSetter = false)
        : Node()
        , m_kind(kind)
        , m_computed(computed)
        , m_shorthand(shorthand)
        , m_isProtoSetter(isProtoSetter)
        , m_key(key)
        , m_value(value)
    {
    }

    virtual ASTNodeType type() override { return ASTNodeType::Property; }
    Node* key()
    {
        return m_key;
    }

    Node* value()
    {
        return m_value;
    }

    void setValue(Node* value)
    {
        m_value = value;
    }

    Kind kind()
    {
        return m_kind;
    }

    bool computed()
    {
        return m_computed;
    }

    bool isProtoSetter()
    {
        return m_isProtoSetter;
    }

    bool isValidPropertyNode()
    {
        return m_key->isIdentifier() || m_key->isLiteral();
    }

    virtual void generateStoreByteCode(ByteCodeBlock* codeBlock, ByteCodeGenerateContext* context, ByteCodeRegisterIndex srcRegister, bool needToReferenceSelf) override
    {
        generateStoreByteCodeInObjectPattern(codeBlock, context, srcRegister, REGISTER_LIMIT);
    }

    // enumDataIndex is the EnumerateObject register of the enclosing object pattern
    // with a rest element (REGISTER_LIMIT if none). It is passed explicitly so that
    // nested patterns never see the enclosing pattern's enumeration register
    void generateStoreByteCodeInObjectPattern(ByteCodeBlock* codeBlock, ByteCodeGenerateContext* context, ByteCodeRegisterIndex srcRegister, ByteCodeRegisterIndex enumDataIndex)
    {
        ASSERT(m_kind == Init);

        if (m_key->isIdentifier() && !m_computed) {
            AtomicString propertyAtomicName = m_key->asIdentifier()->name();
            size_t valueIndex = context->getRegister();
            codeBlock->pushCode(GetObjectPreComputedCase(ByteCodeLOC(m_loc.index), srcRegister, valueIndex, propertyAtomicName), context, this->m_loc.index);
            m_value->generateResolveAddressByteCode(codeBlock, context);
            m_value->generateStoreByteCode(codeBlock, context, valueIndex, false);
            context->giveUpRegister(); // for drop valueIndex

            if (enumDataIndex != REGISTER_LIMIT) {
                // we can use LoadLiteral here
                // because, propertyAtomicName.string()
                // is protected by AtomicString (IdentifierNode always has AtomicString)
                size_t propertyIndex = context->getRegister();
                codeBlock->pushCode(LoadLiteral(ByteCodeLOC(m_loc.index), propertyIndex, Value(propertyAtomicName.string())), context, this->m_loc.index);
                codeBlock->pushCode(MarkEnumerateKey(ByteCodeLOC(m_loc.index), enumDataIndex, propertyIndex), context, this->m_loc.index);
                context->giveUpRegister(); // for drop propertyIndex
            }
        } else {
            size_t valueIndex = context->getRegister();
            size_t propertyIndex = m_key->getRegister(codeBlock, context);
            // a store in the computed key is an assignment, not the initialization of a parameter
            bool oldInParameterExpression = context->m_inParameterExpression;
            context->m_inParameterExpression = true;
            m_key->generateExpressionByteCode(codeBlock, context, propertyIndex);
            context->m_inParameterExpression = oldInParameterExpression;
            size_t toPropertyKeyIndex = context->getRegister();
            codeBlock->pushCode(ToPropertyKey(ByteCodeLOC(m_loc.index), propertyIndex, toPropertyKeyIndex), context, this->m_loc.index);
            m_value->generateResolveAddressByteCode(codeBlock, context);
            codeBlock->pushCode(GetObject(ByteCodeLOC(m_loc.index), srcRegister, toPropertyKeyIndex, valueIndex), context, this->m_loc.index);
            m_value->generateStoreByteCode(codeBlock, context, valueIndex, false);


            if (enumDataIndex != REGISTER_LIMIT) {
                codeBlock->pushCode(MarkEnumerateKey(ByteCodeLOC(m_loc.index), enumDataIndex, toPropertyKeyIndex), context, this->m_loc.index);
            }
            context->giveUpRegister(); // for drop propertyIndex
            context->giveUpRegister(); // for drop toPropertyIndex
            context->giveUpRegister(); // for drop valueIndex
        }
    }

    virtual void iterateChildren(const std::function<void(Node* node)>& fn) override
    {
        fn(this);

        m_key->iterateChildren(fn);
        m_value->iterateChildren(fn);
    }

private:
    Kind m_kind; // kind: "init" | "get" | "set";
    bool m_computed : 1;
    bool m_shorthand : 1;
    bool m_isProtoSetter : 1;
    Node* m_key; // key: Literal | Identifier;
    Node* m_value; // value: Expression;
};
} // namespace Escargot

#endif
