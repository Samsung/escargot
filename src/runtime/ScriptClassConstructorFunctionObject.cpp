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

#include "Escargot.h"
#include "ScriptClassConstructorFunctionObject.h"
#include "parser/ScriptSource.h"

#include "FunctionObjectInlines.h"
#include "runtime/EnvironmentRecord.h"
#include "runtime/ScriptVirtualArrowFunctionObject.h"
#include "heap/Heap.h"

namespace Escargot {

void* ScriptClassConstructorPrototypeObject::operator new(size_t size)
{
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
    if (UNLIKELY(!Heap::isCompressedTypeInitialized(Heap::CompressedType::ScriptClassConstructorPrototypeObject))) {
        GC_word bitmap[(sizeof(ScriptClassConstructorPrototypeObject) / 4 + GC_WORDSZ - 1) / GC_WORDSZ] = { 0 };
        Object::fillCompressedGCDescriptor(bitmap);
        GC_set_bit(bitmap, offsetof(ScriptClassConstructorPrototypeObject, m_constructor) / 4);
        Heap::initializeCompressedType(Heap::CompressedType::ScriptClassConstructorPrototypeObject, size, bitmap, sizeof(ScriptClassConstructorPrototypeObject) / 4);
    }
    return Heap::mallocCompressed(Heap::CompressedType::ScriptClassConstructorPrototypeObject, size);
#else
    return GC_MALLOC(size);
#endif
}

void* ScriptClassConstructorFunctionObject::operator new(size_t size)
{
#if defined(ESCARGOT_USE_32BIT_IN_64BIT)
    if (UNLIKELY(!Heap::isCompressedTypeInitialized(Heap::CompressedType::ScriptClassConstructorFunctionObject))) {
        GC_word bitmap[(sizeof(ScriptClassConstructorFunctionObject) / 4 + GC_WORDSZ - 1) / GC_WORDSZ] = { 0 };
        ScriptFunctionObject::fillCompressedGCDescriptor(bitmap);
        GC_set_bit(bitmap, offsetof(ScriptClassConstructorFunctionObject, m_homeObject) / 4);
        GC_set_bit(bitmap, offsetof(ScriptClassConstructorFunctionObject, m_outerClassConstructor) / 4);
        GC_set_bit(bitmap, offsetof(ScriptClassConstructorFunctionObject, m_classSourceCode) / 4);
        GC_set_bit(bitmap, offsetof(ScriptClassConstructorFunctionObject, m_instanceFieldInitData) / 4);
        GC_set_bit(bitmap, offsetof(ScriptClassConstructorFunctionObject, m_staticFieldInitData) / 4);
        Heap::initializeCompressedType(Heap::CompressedType::ScriptClassConstructorFunctionObject, size, bitmap, sizeof(ScriptClassConstructorFunctionObject) / 4);
    }
    return Heap::mallocCompressed(Heap::CompressedType::ScriptClassConstructorFunctionObject, size);
#else
    return ScriptFunctionObject::operator new(size);
#endif
}
ScriptClassConstructorFunctionObject::ScriptClassConstructorFunctionObject(ExecutionState& state, Object* proto, InterpretedCodeBlock* codeBlock,
                                                                           LexicalEnvironment* outerEnvironment, Object* homeObject, Optional<Object*> outerClassConstructor,
                                                                           ClassSourceText* classSourceCode, const Optional<AtomicString>& name)
    : ScriptFunctionObject(state, proto, codeBlock, outerEnvironment, name ? 3 : 2)
    , m_homeObject(homeObject)
    , m_outerClassConstructor(outerClassConstructor)
    , m_classSourceCode(classSourceCode)
{
    ASSERT(!codeBlock->isGenerator()); // Class constructor may not be a generator

    if (name) {
        m_structure = state.context()->defaultStructureForClassConstructorFunctionObjectWithName();
        m_prototypeIndex = 2;

        ASSERT(ESCARGOT_OBJECT_BUILTIN_PROPERTY_NUMBER + 0 < m_structure->propertyCount());
        ASSERT(ESCARGOT_OBJECT_BUILTIN_PROPERTY_NUMBER + 1 < m_structure->propertyCount());
        ASSERT(ESCARGOT_OBJECT_BUILTIN_PROPERTY_NUMBER + 2 < m_structure->propertyCount());
        m_values[ESCARGOT_OBJECT_BUILTIN_PROPERTY_NUMBER + 0] = (Value(m_codeBlock->functionLength()));
        m_values[ESCARGOT_OBJECT_BUILTIN_PROPERTY_NUMBER + 1] = name.value().string();
        m_values[ESCARGOT_OBJECT_BUILTIN_PROPERTY_NUMBER + 2] = ObjectPropertyValue::EmptyValue; // lazy init on VMInstance::functionPrototypeNativeGetter
    } else {
        m_structure = state.context()->defaultStructureForClassConstructorFunctionObject();
        m_prototypeIndex = 1;

        ASSERT(ESCARGOT_OBJECT_BUILTIN_PROPERTY_NUMBER + 0 < m_structure->propertyCount());
        ASSERT(ESCARGOT_OBJECT_BUILTIN_PROPERTY_NUMBER + 1 < m_structure->propertyCount());
        m_values[ESCARGOT_OBJECT_BUILTIN_PROPERTY_NUMBER + 0] = (Value(m_codeBlock->functionLength()));
        m_values[ESCARGOT_OBJECT_BUILTIN_PROPERTY_NUMBER + 1] = ObjectPropertyValue::EmptyValue; // lazy init on VMInstance::functionPrototypeNativeGetter
    }

    homeObject->asScriptClassConstructorPrototypeObject()->m_constructor = this;
}

String* ScriptClassConstructorFunctionObject::classSourceCode()
{
    return m_classSourceCode->string();
}

Value ScriptClassConstructorFunctionObject::call(ExecutionState& state, const Value& thisValue, const size_t argc, Value* argv)
{
    ExecutionState newState(m_codeBlock->context(), &state, static_cast<LexicalEnvironment*>(nullptr), argc, argv, m_codeBlock->asInterpretedCodeBlock()->isStrict());
    ErrorObject::throwBuiltinError(newState, ErrorCode::TypeError, "Class constructor cannot be invoked without 'new'");
    return Value();
}

class ScriptClassConstructorFunctionObjectThisValueBinder {
public:
    Value operator()(ExecutionState& callerState, ExecutionState& calleeState, ScriptClassConstructorFunctionObject* self, const Value& thisArgument, bool isStrict)
    {
        // Let envRec be localEnv’s EnvironmentRecord.
        // Assert: The next step never returns an abrupt completion because envRec.[[thisBindingStatus]] is not "uninitialized".
        // Return envRec.BindThisValue(thisValue).
        if (self->constructorKind() == ScriptFunctionObject::ConstructorKind::Base) {
            FunctionEnvironmentRecord* r = calleeState.lexicalEnvironment()->record()->asDeclarativeEnvironmentRecord()->asFunctionEnvironmentRecord();
            r->bindThisValue(calleeState, thisArgument);
            r->functionObject()->asScriptClassConstructorFunctionObject()->initInstanceFieldMembers(calleeState, thisArgument.asObject());
        }

        return thisArgument;
    }
};

class ScriptClassConstructorFunctionObjectNewTargetBinderWithConstruct {
public:
    void operator()(ExecutionState& callerState, ExecutionState& calleeState, FunctionObject* self, Object* newTarget, FunctionEnvironmentRecord* record)
    {
        record->setNewTarget(newTarget);
    }
};

class ScriptClassConstructorFunctionObjectReturnValueBinderWithConstruct {
public:
    Value operator()(ExecutionState& callerState, ExecutionState& calleeState, ScriptClassConstructorFunctionObject* self, const Value& interpreterReturnValue, const Value& thisArgument, FunctionEnvironmentRecord* record)
    {
        // Let result be OrdinaryCallEvaluateBody(F, argumentsList).
        const Value& result = interpreterReturnValue;
        // If result.[[type]] is return, then
        // If Type(result.[[value]]) is Object, return NormalCompletion(result.[[value]]).
        if (result.isObject()) {
            return result;
        }
        // If kind is "base", return NormalCompletion(thisArgument).
        if (self->constructorKind() == ScriptFunctionObject::ConstructorKind::Base) {
            return thisArgument;
        }
        // If result.[[value]] is not undefined, throw a TypeError exception.
        if (!result.isUndefined()) {
            ErrorObject::throwBuiltinError(callerState, ErrorCode::TypeError, ErrorObject::Messages::InvalidDerivedConstructorReturnValue);
        }
        // Else, ReturnIfAbrupt(result).
        // Return envRec.GetThisBinding().
        return record->getThisBinding(callerState);
    }
};


Value ScriptClassConstructorFunctionObject::construct(ExecutionState& state, const size_t argc, Value* argv, Object* newTarget)
{
    // Assert: Type(newTarget) is Object.
    Object* thisArgument = nullptr;
    // Let kind be F’s [[ConstructorKind]] internal slot.
    ConstructorKind kind = constructorKind();

    // If kind is "base", then
    if (kind == ConstructorKind::Base) {
        // Let thisArgument be OrdinaryCreateFromConstructor(newTarget, "%ObjectPrototype%").
        Object* proto = Object::getPrototypeFromConstructor(state, newTarget, [](ExecutionState& state, Context* constructorRealm) -> Object* {
            return constructorRealm->globalObject()->objectPrototype();
        });
        // Set the [[Prototype]] internal slot of obj to proto.
        thisArgument = new Object(state, proto);
        // ReturnIfAbrupt(thisArgument).
    }

    // Let calleeContext be PrepareForOrdinaryCall(F, newTarget).
    // Assert: calleeContext is now the running execution context.
    // If kind is "base", perform OrdinaryCallBindThis(F, calleeContext, thisArgument).
    // -> perform OrdinaryCallBindThis at ScriptClassConstructorFunctionObjectThisValueBinder

    // Let result be OrdinaryCallEvaluateBody(F, argumentsList).
    // If kind is "base", return NormalCompletion(thisArgument).
    // If result.[[value]] is not undefined, throw a TypeError exception.
    // Else, ReturnIfAbrupt(result).
    // Return envRec.GetThisBinding().
    // -> perform at ScriptClassConstructorFunctionObjectReturnValueBinderWithConstruct
    return FunctionObjectProcessCallGenerator::processCall<ScriptClassConstructorFunctionObject, true, true, true, ScriptClassConstructorFunctionObjectThisValueBinder,
                                                           ScriptClassConstructorFunctionObjectNewTargetBinderWithConstruct, ScriptClassConstructorFunctionObjectReturnValueBinderWithConstruct>(state, this, thisArgument, argc, argv, newTarget);
}

void ScriptClassConstructorFunctionObject::callConstructor(ExecutionState& state, Object* receiver, const size_t argc, Value* argv, Object* newTarget)
{
    ConstructorKind kind = constructorKind();
    if (kind == ConstructorKind::Base) {
        Object* proto = Object::getPrototypeFromConstructor(state, newTarget, [](ExecutionState& state, Context* constructorRealm) -> Object* {
            return constructorRealm->globalObject()->objectPrototype();
        });
        receiver->setPrototype(state, proto);
    }
    FunctionObjectProcessCallGenerator::processCall<ScriptClassConstructorFunctionObject, true, true, true, ScriptClassConstructorFunctionObjectThisValueBinder,
                                                    ScriptClassConstructorFunctionObjectNewTargetBinderWithConstruct, ScriptClassConstructorFunctionObjectReturnValueBinderWithConstruct>(state, this, receiver, argc, argv, newTarget);
}

void ScriptClassConstructorFunctionObject::initInstanceFieldMembers(ExecutionState& state, Object* instance)
{
    size_t s = m_instanceFieldInitData.size();
    Optional<Object*> homeObject = getFunctionPrototype(state).isObject() ? getFunctionPrototype(state).asObject() : nullptr;
    Object* privateContextObject = this;

    // phase 1
    // define private method, getter setter
    for (size_t i = 0; i < s; i++) {
        Value name = std::get<0>(m_instanceFieldInitData[i]);
        Value value = std::get<1>(m_instanceFieldInitData[i]);
        size_t kind = std::get<2>(m_instanceFieldInitData[i]);

        if (kind == ScriptClassConstructorFunctionObject::PrivateFieldMethod) {
            instance->addPrivateMethod(state, privateContextObject, AtomicString(state, name.asString()), value.asFunctionObject());
        } else if (kind == ScriptClassConstructorFunctionObject::PrivateFieldGetter) {
            instance->addPrivateAccessor(state, privateContextObject, AtomicString(state, name.asString()), value.asFunctionObject(), true, false);
        } else if (kind == ScriptClassConstructorFunctionObject::PrivateFieldSetter) {
            instance->addPrivateAccessor(state, privateContextObject, AtomicString(state, name.asString()), value.asFunctionObject(), false, true);
        } else {
            ASSERT(kind == ScriptClassConstructorFunctionObject::NotPrivate || kind == ScriptClassConstructorFunctionObject::PrivateFieldValue);
        }
    }

    // phase 2
    // define rest field
    for (size_t i = 0; i < s; i++) {
        Value name = std::get<0>(m_instanceFieldInitData[i]);
        Value value = std::get<1>(m_instanceFieldInitData[i]);
        size_t kind = std::get<2>(m_instanceFieldInitData[i]);
        switch (kind) {
        case ScriptClassConstructorFunctionObject::NotPrivate:
        case ScriptClassConstructorFunctionObject::PrivateFieldValue:
            if (!value.isUndefined()) {
                value = value.asPointerValue()->asScriptVirtualArrowFunctionObject()->callFieldInitializer(state, Value(instance), homeObject, name);
            }
            break;
        default:
            break;
        }

        if (kind == ScriptClassConstructorFunctionObject::NotPrivate) {
            instance->defineOwnPropertyThrowsException(state, ObjectPropertyName(state, name), ObjectPropertyDescriptor(value, ObjectPropertyDescriptor::AllPresent));
        } else if (kind == ScriptClassConstructorFunctionObject::PrivateFieldValue) {
            instance->addPrivateField(state, privateContextObject, AtomicString(state, name.asString()), value);
        } else {
            ASSERT(kind == ScriptClassConstructorFunctionObject::PrivateFieldMethod || kind == ScriptClassConstructorFunctionObject::PrivateFieldGetter || kind == ScriptClassConstructorFunctionObject::PrivateFieldSetter);
        }
    }
}

bool ScriptClassConstructorFunctionObject::deleteOwnProperty(ExecutionState& state, const ObjectPropertyName& P)
{
    bool ret = ScriptFunctionObject::deleteOwnProperty(state, P);
    if (ret && !P.isUIntType() && P.objectStructurePropertyName() == state.context()->staticStrings().name) {
        m_prototypeIndex = m_structure->findProperty(state.context()->staticStrings().name).first;
    }
    return ret;
}

} // namespace Escargot
