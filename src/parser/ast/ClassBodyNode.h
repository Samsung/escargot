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

#ifndef ClassBody_h
#define ClassBody_h

#include "Node.h"
#include "ClassElementNode.h"
#include "FunctionExpressionNode.h"
#include "runtime/ScriptClassConstructorFunctionObject.h"

namespace Escargot {


class ClassBodyNode : public Node {
public:
    ClassBodyNode(const NodeList& elementList, Node* constructor)
        : Node()
        , m_elementList(elementList)
        , m_constructor(constructor)
    {
    }

    bool hasConstructor()
    {
        return m_constructor != nullptr;
    }

    bool hasStaticMemberName(AtomicString name)
    {
        for (SentinelNode* element = m_elementList.begin(); element != m_elementList.end(); element = element->next()) {
            ClassElementNode* p = element->astNode()->asClassElement();
            if (p->isStatic() && !p->isComputed() && p->key()->isIdentifier() && p->key()->asIdentifier()->name() == name) {
                return true;
            }
        }

        return false;
    }

    Node* constructor()
    {
        return m_constructor;
    }

    size_t privateElementType(ClassElementNode* p)
    {
        size_t type = 0;
        switch (p->kind()) {
        case ClassElementNode::Kind::Method:
            type = ScriptClassConstructorFunctionObject::PrivateFieldMethod;
            break;
        case ClassElementNode::Kind::Get:
            type = ScriptClassConstructorFunctionObject::PrivateFieldGetter;
            break;
        case ClassElementNode::Kind::Set:
            type = ScriptClassConstructorFunctionObject::PrivateFieldSetter;
            break;
        default:
            ASSERT_NOT_REACHED();
        }
        return type;
    }

    void generatePublicMethod(ByteCodeBlock* codeBlock, ByteCodeGenerateContext* context, ClassElementNode* p, ByteCodeRegisterIndex destIndex)
    {
        bool hasKeyName = p->key()->isIdentifier() && !p->isComputed();
        size_t propertyIndex = SIZE_MAX;
        if (!hasKeyName) {
            propertyIndex = context->getRegister();
            p->key()->generateExpressionByteCode(codeBlock, context, propertyIndex);
            if (p->isComputed()) {
                codeBlock->pushCode(ToPropertyKey(ByteCodeLOC(m_loc.index), propertyIndex, propertyIndex), context, this->m_loc.index);
            }
        }

        size_t valueIndex = p->value()->getRegister(codeBlock, context);
        p->value()->generateExpressionByteCode(codeBlock, context, valueIndex);

        if (p->kind() == ClassElementNode::Kind::Method) {
            if (hasKeyName) {
                codeBlock->pushCode(ObjectDefineOwnPropertyWithNameOperation(ByteCodeLOC(m_loc.index), destIndex, p->key()->asIdentifier()->name(), valueIndex, (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::WritablePresent | ObjectPropertyDescriptor::ConfigurablePresent)), context, this->m_loc.index);
            } else {
                codeBlock->pushCode(ObjectDefineOwnPropertyOperation(ByteCodeLOC(m_loc.index), destIndex, propertyIndex, valueIndex, (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::WritablePresent | ObjectPropertyDescriptor::ConfigurablePresent), true), context, this->m_loc.index);
            }
        } else if (p->kind() == ClassElementNode::Kind::Get) {
            codeBlock->pushCode(ObjectDefineGetterSetter(ByteCodeLOC(m_loc.index), destIndex, propertyIndex, valueIndex, (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::ConfigurablePresent | ObjectPropertyDescriptor::NonEnumerablePresent), true, hasKeyName), context, this->m_loc.index);
        } else {
            ASSERT(p->kind() == ClassElementNode::Kind::Set);
            codeBlock->pushCode(ObjectDefineGetterSetter(ByteCodeLOC(m_loc.index), destIndex, propertyIndex, valueIndex, (ObjectPropertyDescriptor::PresentAttribute)(ObjectPropertyDescriptor::ConfigurablePresent | ObjectPropertyDescriptor::NonEnumerablePresent), false, hasKeyName), context, this->m_loc.index);
        }

        context->giveUpRegister(); // valueIndex
        if (!hasKeyName) {
            context->giveUpRegister(); // propertyIndex
        }
    }

    void generateClassFieldValueInitializer(ByteCodeBlock* codeBlock, ByteCodeGenerateContext* context, bool initFunctions)
    {
        size_t fieldIndex = 0;
        size_t staticFieldIndex = 0;
        for (SentinelNode* element = m_elementList.begin(); element != m_elementList.end(); element = element->next()) {
            ClassElementNode* p = element->astNode()->asClassElement();

            if (p->kind() == ClassElementNode::Field) {
                if (initFunctions) {
                    if (p->isStatic()) {
                        staticFieldIndex++;
                    } else {
                        fieldIndex++;
                    }
                    continue;
                }

                ByteCodeRegisterIndex valueIndex = context->getRegister();
                p->value()->generateExpressionByteCode(codeBlock, context, valueIndex);
                if (p->isStatic()) {
                    if (p->isPrivate()) {
                        codeBlock->pushCode(InitializeClass(ByteCodeLOC(m_loc.index), context->m_classInfo.m_constructorIndex, staticFieldIndex, valueIndex, ScriptClassConstructorFunctionObject::PrivateFieldValue, InitializeClass::SetStaticPrivateFieldDataTagValue), context, this->m_loc.index);
                    } else {
                        codeBlock->pushCode(InitializeClass(ByteCodeLOC(m_loc.index), context->m_classInfo.m_constructorIndex, staticFieldIndex, valueIndex, InitializeClass::SetStaticFieldDataTagValue), context, this->m_loc.index);
                    }

                    staticFieldIndex++;
                } else {
                    if (p->isPrivate()) {
                        codeBlock->pushCode(InitializeClass(ByteCodeLOC(m_loc.index), context->m_classInfo.m_constructorIndex, fieldIndex, valueIndex,
                                                            ScriptClassConstructorFunctionObject::PrivateFieldValue, InitializeClass::SetPrivateFieldDataTagValue),
                                            context, this->m_loc.index);
                    } else {
                        codeBlock->pushCode(InitializeClass(ByteCodeLOC(m_loc.index), context->m_classInfo.m_constructorIndex, fieldIndex, valueIndex, InitializeClass::SetFieldDataTagValue), context, this->m_loc.index);
                    }

                    fieldIndex++;
                }

                context->giveUpRegister();
                continue;
            } else if (p->isPrivate()) {
                if (!initFunctions) {
                    if (p->isStatic()) {
                        staticFieldIndex++;
                    } else {
                        fieldIndex++;
                    }
                    continue;
                }
                ASSERT(p->kind() == ClassElementNode::Kind::Method || p->kind() == ClassElementNode::Kind::Get || p->kind() == ClassElementNode::Kind::Set);

                ByteCodeRegisterIndex valueIndex = context->getRegister();

                p->value()->generateExpressionByteCode(codeBlock, context, valueIndex);

                size_t type = privateElementType(p);

                if (p->isStatic()) {
                    codeBlock->pushCode(InitializeClass(ByteCodeLOC(m_loc.index), context->m_classInfo.m_constructorIndex, staticFieldIndex, valueIndex, type,
                                                        InitializeClass::SetStaticPrivateFieldDataTagValue),
                                        context, this->m_loc.index);
                    staticFieldIndex++;
                } else {
                    codeBlock->pushCode(InitializeClass(ByteCodeLOC(m_loc.index), context->m_classInfo.m_constructorIndex, fieldIndex, valueIndex,
                                                        type, InitializeClass::SetPrivateFieldDataTagValue),
                                        context, this->m_loc.index);
                    fieldIndex++;
                }
                context->giveUpRegister();
                continue;
            } else if (p->kind() == ClassElementNode::StaticInitializer) {
                if (!initFunctions) {
                    ByteCodeRegisterIndex valueIndex = context->getRegister();
                    p->value()->generateExpressionByteCode(codeBlock, context, valueIndex);
                    codeBlock->pushCode(InitializeClass(ByteCodeLOC(m_loc.index), context->m_classInfo.m_constructorIndex, valueIndex,
                                                        InitializeClass::RunStaticInitializerTagValue),
                                        context, this->m_loc.index);
                    context->giveUpRegister();
                }
                continue;
            }
        }
    }

    // classIdent is the class name declared in the class block, if there is one
    void generateClassInitializer(ByteCodeBlock* codeBlock, ByteCodeGenerateContext* context, ByteCodeRegisterIndex classIndex, Node* classIdent)
    {
        size_t fieldSize = 0;
        size_t staticFieldSize = 0;
        for (SentinelNode* element = m_elementList.begin(); element != m_elementList.end(); element = element->next()) {
            ClassElementNode* p = element->astNode()->asClassElement();
            auto kind = p->kind();
            if (kind == ClassElementNode::Kind::Field || p->isPrivate()) {
                if (p->isStatic()) {
                    staticFieldSize++;
                } else {
                    fieldSize++;
                }
            }
        }

#if !defined(NDEBUG)
        const auto maxFieldSize = std::numeric_limits<uint16_t>::max();
        ASSERT(fieldSize < maxFieldSize && staticFieldSize < maxFieldSize);
#endif

        if (fieldSize || staticFieldSize) {
            codeBlock->pushCode(InitializeClass(ByteCodeLOC(m_loc.index), context->m_classInfo.m_constructorIndex, fieldSize, staticFieldSize), context, this->m_loc.index);
        }

        size_t fieldIndex = 0;
        size_t staticFieldIndex = 0;
        for (SentinelNode* element = m_elementList.begin(); element != m_elementList.end(); element = element->next()) {
            ClassElementNode* p = element->astNode()->asClassElement();
            bool hasKeyName = p->key()->isIdentifier() && !p->isComputed();
            if (p->kind() == ClassElementNode::Kind::Field) {
                ByteCodeRegisterIndex keyIndex = context->getRegister();
                if (hasKeyName) {
                    codeBlock->pushCode(LoadLiteral(ByteCodeLOC(m_loc.index), keyIndex, p->key()->asIdentifier()->name().string()), context, this->m_loc.index);
                } else {
                    // Save class constructor to temp register before evaluating computed key
                    // to prevent the key expression from overwriting the constructor register
                    ByteCodeRegisterIndex savedConstructorIndex = context->getRegister();
                    codeBlock->pushCode(Move(ByteCodeLOC(m_loc.index), context->m_classInfo.m_constructorIndex, savedConstructorIndex), context, this->m_loc.index);

                    p->key()->generateExpressionByteCode(codeBlock, context, keyIndex);

                    // Restore class constructor from temp register
                    codeBlock->pushCode(Move(ByteCodeLOC(m_loc.index), savedConstructorIndex, context->m_classInfo.m_constructorIndex), context, this->m_loc.index);
                    context->giveUpRegister(); // for savedConstructorIndex
                }

                if (p->isStatic()) {
                    if (p->isPrivate()) {
                        codeBlock->pushCode(InitializeClass(ByteCodeLOC(m_loc.index), context->m_classInfo.m_constructorIndex, staticFieldIndex, keyIndex, InitializeClass::InitStaticPrivateFieldDataTagValue), context, this->m_loc.index);
                    } else {
                        codeBlock->pushCode(InitializeClass(ByteCodeLOC(m_loc.index), context->m_classInfo.m_constructorIndex, staticFieldIndex, keyIndex, InitializeClass::InitStaticFieldDataTagValue), context, this->m_loc.index);
                    }
                    staticFieldIndex++;
                } else {
                    if (p->isPrivate()) {
                        codeBlock->pushCode(InitializeClass(ByteCodeLOC(m_loc.index), context->m_classInfo.m_constructorIndex, fieldIndex, keyIndex,
                                                            ScriptClassConstructorFunctionObject::PrivateFieldValue, InitializeClass::InitPrivateFieldTagValue),
                                            context, this->m_loc.index);
                    } else {
                        codeBlock->pushCode(InitializeClass(ByteCodeLOC(m_loc.index), context->m_classInfo.m_constructorIndex, fieldIndex, keyIndex, InitializeClass::InitFieldDataTagValue), context, this->m_loc.index);
                    }
                    fieldIndex++;
                }

                context->giveUpRegister();
            } else if (p->isPrivate()) {
                ASSERT(p->kind() == ClassElementNode::Kind::Method || p->kind() == ClassElementNode::Kind::Get || p->kind() == ClassElementNode::Kind::Set);

                ByteCodeRegisterIndex keyIndex = context->getRegister();
                codeBlock->pushCode(LoadLiteral(ByteCodeLOC(m_loc.index), keyIndex, p->key()->asIdentifier()->name().string()), context, this->m_loc.index);

                size_t type = privateElementType(p);

                if (p->isStatic()) {
                    codeBlock->pushCode(InitializeClass(ByteCodeLOC(m_loc.index), context->m_classInfo.m_constructorIndex, staticFieldIndex, keyIndex, InitializeClass::InitStaticPrivateFieldDataTagValue), context, this->m_loc.index);
                    staticFieldIndex++;
                } else {
                    codeBlock->pushCode(InitializeClass(ByteCodeLOC(m_loc.index), context->m_classInfo.m_constructorIndex, fieldIndex, keyIndex, type, InitializeClass::InitPrivateFieldTagValue), context, this->m_loc.index);
                    fieldIndex++;
                }
                context->giveUpRegister();
            } else if (p->kind() != ClassElementNode::Kind::StaticInitializer) {
                generatePublicMethod(codeBlock, context, p, p->isStatic() ? classIndex : context->m_classInfo.m_prototypeIndex);
            }
        }

        generateClassFieldValueInitializer(codeBlock, context, true);

        if (classIdent) {
            // Initialize class name before running static fields and static blocks
            context->m_isLexicallyDeclaredBindingInitialization = true;
            classIdent->generateStoreByteCode(codeBlock, context, classIndex, true);
            ASSERT(!context->m_isLexicallyDeclaredBindingInitialization);
        }

        generateClassFieldValueInitializer(codeBlock, context, false);

        if (staticFieldSize) {
            codeBlock->pushCode(InitializeClass(ByteCodeLOC(m_loc.index), context->m_classInfo.m_constructorIndex), context, this->m_loc.index);
        }

        codeBlock->m_shouldClearStack = true;
    }

    virtual ASTNodeType type() override { return ASTNodeType::ClassBody; }
    virtual void iterateChildrenIdentifier(const std::function<void(AtomicString name, bool isAssignment)>& fn) override
    {
        // only the computed keys run in the scope of the class expression
        for (SentinelNode* element = m_elementList.begin(); element != m_elementList.end(); element = element->next()) {
            ClassElementNode* p = element->astNode()->asClassElement();
            if (p->isComputed()) {
                p->key()->iterateChildrenIdentifier(fn);
            }
        }
    }

    virtual void iterateChildren(const std::function<void(Node* node)>& fn) override
    {
        fn(this);

        if (m_constructor) {
            m_constructor->iterateChildren(fn);
        }

        for (SentinelNode* element = m_elementList.begin(); element != m_elementList.end(); element = element->next()) {
            ClassElementNode* p = element->astNode()->asClassElement();
            p->iterateChildren(fn);
        }
    }

private:
    NodeList m_elementList;
    Node* m_constructor;
};
} // namespace Escargot

#endif
