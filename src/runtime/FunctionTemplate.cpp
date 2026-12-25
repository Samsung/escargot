/*
 * Copyright (c) 2020-present Samsung Electronics Co., Ltd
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

#if defined(ENABLE_EXTENDED_API)

#include "Escargot.h"
#include "FunctionTemplate.h"
#include "runtime/ObjectTemplate.h"
#include "runtime/Context.h"
#include "runtime/ExtendedNativeFunctionObject.h"
#include "runtime/SandBox.h"
#include "api/internal/ValueAdapter.h"
#include "runtime/FunctionObjectInlines.h"

namespace Escargot {

void* FunctionTemplate::operator new(size_t size)
{
    static MAY_THREAD_LOCAL bool typeInited = false;
    static MAY_THREAD_LOCAL GC_descr descr;
    if (!typeInited) {
        GC_word objBitmap[GC_BITMAP_SIZE(FunctionTemplate)] = { 0 };
        Template::fillGCDescriptor(objBitmap);
        GC_set_bit(objBitmap, GC_WORD_OFFSET(FunctionTemplate, m_nativeFunctionData));
        GC_set_bit(objBitmap, GC_WORD_OFFSET(FunctionTemplate, m_prototypeTemplate));
        GC_set_bit(objBitmap, GC_WORD_OFFSET(FunctionTemplate, m_instanceTemplate));
        GC_set_bit(objBitmap, GC_WORD_OFFSET(FunctionTemplate, m_parent));
#if defined(ESCARGOT_V8_COMPAT)
        GC_set_bit(objBitmap, GC_WORD_OFFSET(FunctionTemplate, m_prototypeProvider));
        GC_set_bit(objBitmap, GC_WORD_OFFSET(FunctionTemplate, m_getterCache));
#endif
        descr = GC_make_descriptor(objBitmap, GC_WORD_LEN(FunctionTemplate));
        typeInited = true;
    }
    return GC_MALLOC_EXPLICITLY_TYPED(size, descr);
}

class FunctionTemplateNativeFunctionObject : public ExtendedNativeFunctionObjectImpl<1> {
public:
    FunctionTemplateNativeFunctionObject(Context* context, ObjectStructure* structure, ObjectPropertyValueVector&& values, const NativeFunctionInfo& info)
        : ExtendedNativeFunctionObjectImpl<1>(context, structure, std::move(values), info)
    {
    }

#if defined(ESCARGOT_V8_COMPAT)
    Value callAsGetter(ExecutionState& state, const Value& receiver) override;
#endif

    virtual Value construct(ExecutionState& state, const size_t argc, Value* argv, Object* newTarget) override
    {
        return processNativeFunctionCall<true, false>(state, Value(), argc, argv, newTarget);
    }
};

class CallTemplateFunctionData : public gc {
public:
    CallTemplateFunctionData(FunctionTemplate* functionTemplate, NativeFunctionPointer fn, FunctionTemplateRef::NativeFunctionPointer callback)
        : m_functionTemplate(functionTemplate)
        , m_nativeFunction(fn)
        , m_publicCallback(callback)
    {
    }

    void* operator new(size_t size)
    {
        static MAY_THREAD_LOCAL bool typeInited = false;
        static MAY_THREAD_LOCAL GC_descr descr;
        if (!typeInited) {
            GC_word obj_bitmap[GC_BITMAP_SIZE(CallTemplateFunctionData)] = { 0 };
            GC_set_bit(obj_bitmap, GC_WORD_OFFSET(CallTemplateFunctionData, m_functionTemplate));
            descr = GC_make_descriptor(obj_bitmap, GC_WORD_LEN(CallTemplateFunctionData));
            typeInited = true;
        }
        return GC_MALLOC_EXPLICITLY_TYPED(size, descr);
    }

    void* operator new[](size_t size) = delete;

    FunctionTemplate* m_functionTemplate;
    NativeFunctionPointer m_nativeFunction;
    FunctionTemplateRef::NativeFunctionPointer m_publicCallback;
};

#if defined(ESCARGOT_V8_COMPAT)
Value FunctionTemplateNativeFunctionObject::callAsGetter(ExecutionState& state, const Value& receiver)
{
    auto* data = internalSlotAsPointer<CallTemplateFunctionData>(FunctionTemplate::CallTemplateFunctionDataIndex);
    auto cache = data->m_functionTemplate->m_getterCache;
    if (cache && receiver.isObject()) {
        auto result = cache->lookup(toRef(&state), toRef(receiver.asObject()), cache->key);
        if (result)
            return toImpl(result.value());
    }
    return call(state, receiver, 0, nullptr);
}
#endif

FunctionTemplate::FunctionTemplate(AtomicString name, size_t argumentCount, bool isStrict, bool isConstructor,
                                   FunctionTemplateRef::NativeFunctionPointer fn)
    : m_name(name)
    , m_argumentCount(argumentCount)
    , m_isStrict(isStrict)
    , m_isConstructor(isConstructor)
{
    auto fnData = new CallTemplateFunctionData(this, [](ExecutionState& state, Value thisValue, size_t argc, Value* argv, Optional<Object*> newTarget) -> Value {
        ExtendedNativeFunctionObject* activeFunction = state.resolveCallee()->asExtendedNativeFunctionObject();
        CallTemplateFunctionData* data = activeFunction->internalSlotAsPointer<CallTemplateFunctionData>(FunctionTemplate::BuiltinFunctionSlot::CallTemplateFunctionDataIndex);
#if defined(ESCARGOT_V8_COMPAT)
        if (!newTarget && data->m_functionTemplate->m_frameCallback) {
            return toImpl(data->m_functionTemplate->m_frameCallback.value()(toRef(&state), toRef(thisValue), argc, activeFunction->extraData()));
        }
#endif
        ValueRef** newArgv = ALLOCA(sizeof(ValueRef*) * argc, ValueRef*);
        for (size_t i = 0; i < argc; i++) {
            newArgv[i] = toRef(argv[i]);
        }
        if (newTarget) {
            Value proto = newTarget.value()->get(state, ObjectPropertyName(state.context()->staticStrings().prototype)).value(state, newTarget.value());
            if (!proto.isObject()) {
                proto = activeFunction->getFunctionPrototype(state);
            }

            Object* newThisValue = data->m_functionTemplate->instanceTemplate()->instantiate(state.context());
            newThisValue->setPrototype(state, proto);
            return toImpl(data->m_publicCallback((ExecutionStateRef*)(&state), toRef(newThisValue), argc, newArgv, OptionalRef<ObjectRef>(toRef(newTarget.value()))));
        } else {
            return toImpl(data->m_publicCallback((ExecutionStateRef*)(&state), toRef(thisValue), argc, newArgv, nullptr));
        } }, fn);
    m_nativeFunctionData = fnData;
}

ObjectTemplate* FunctionTemplate::prototypeTemplate()
{
    if (!m_prototypeTemplate) {
        m_prototypeTemplate = new ObjectTemplate();
    }
    return m_prototypeTemplate.value();
}

ObjectTemplate* FunctionTemplate::instanceTemplate()
{
    if (!m_instanceTemplate) {
        m_instanceTemplate = new ObjectTemplate(this);
    }
    return m_instanceTemplate.value();
}

void FunctionTemplate::updateCallbackFunction(FunctionTemplateRef::NativeFunctionPointer fn)
{
    m_nativeFunctionData->m_publicCallback = fn;
}

void FunctionTemplate::setName(AtomicString name)
{
    ASSERT(m_cachedObjectStructure.m_objectStructure == nullptr);
    if (!m_hasInferredName) {
        m_name = name;
    }
}

void FunctionTemplate::setLength(size_t length)
{
    ASSERT(m_cachedObjectStructure.m_objectStructure == nullptr);
    m_argumentCount = length;
}

Object* FunctionTemplate::instantiate(Context* ctx)
{
    return instantiate(ctx, /* addToContextCache */ true);
}

Object* FunctionTemplate::instantiate(Context* ctx, bool addToContextCache)
{
    auto& instantiatedFunctionObjects = ctx->instantiatedFunctionObjects();
    if (addToContextCache) {
        for (size_t i = 0; i < instantiatedFunctionObjects.size(); i++) {
            if (instantiatedFunctionObjects[i].first == this) {
                return instantiatedFunctionObjects[i].second;
            }
        }
    }

    const size_t functionDefaultPropertyCount = isConstructor() ? ctx->defaultStructureForFunctionObject()->propertyCount() : ctx->defaultStructureForNotConstructorFunctionObject()->propertyCount();
    if (!m_cachedObjectStructure.m_objectStructure) {
        if (isConstructor()) {
            // [length, name, prototype]
            ASSERT(functionDefaultPropertyCount == 3);
            ObjectStructureItem structureItemVector[3] = {
                ObjectStructureItem(ctx->staticStrings().length,
                                    ObjectStructurePropertyDescriptor::createDataDescriptor(ObjectStructurePropertyDescriptor::ConfigurablePresent)),
                ObjectStructureItem(ctx->staticStrings().name,
                                    ObjectStructurePropertyDescriptor::createDataDescriptor(ObjectStructurePropertyDescriptor::ConfigurablePresent)),
                ObjectStructureItem(ctx->staticStrings().prototype,
                                    ObjectStructurePropertyDescriptor::createDataDescriptor(m_readOnlyPrototype ? static_cast<ObjectStructurePropertyDescriptor::PresentAttribute>(0) : ObjectStructurePropertyDescriptor::WritablePresent))
            };
            m_cachedObjectStructure = constructObjectStructure(ctx, structureItemVector, 3);
        } else {
            // [length, name]
            ASSERT(functionDefaultPropertyCount == 2);
            ObjectStructureItem structureItemVector[2] = {
                ObjectStructureItem(ctx->staticStrings().length,
                                    ObjectStructurePropertyDescriptor::createDataDescriptor(ObjectStructurePropertyDescriptor::ConfigurablePresent)),
                ObjectStructureItem(ctx->staticStrings().name,
                                    ObjectStructurePropertyDescriptor::createDataDescriptor(ObjectStructurePropertyDescriptor::ConfigurablePresent))

            };

            m_cachedObjectStructure = constructObjectStructure(ctx, structureItemVector, 2);
        }
    }

    ObjectPropertyValueVector objectPropertyValues;
    Optional<Object*> ownPrototype;
    if (isConstructor()) {
        // [length, name, prototype]
        BasePropertyValue baseValues[3];
        baseValues[0] = Value(m_argumentCount);
        baseValues[1] = m_name.string();
        if (m_useIntrinsicErrorPrototype) {
            baseValues[2] = ctx->globalObject()->errorPrototype();
#if defined(ESCARGOT_V8_COMPAT)
        } else if (m_prototypeProvider) {
            ExecutionState state(ctx);
            auto* provider = m_prototypeProvider->instantiate(ctx)->asFunctionObject();
            baseValues[2] = provider->getFunctionPrototype(state);
#endif
        } else {
            if (!prototypeTemplate()->has(ctx->staticStrings().constructor.string())) {
                prototypeTemplate()->set(ctx->staticStrings().constructor.string(), Value(), true, false, true);
            }
            ownPrototype = prototypeTemplate()->instantiate(ctx);
            baseValues[2] = ownPrototype.value();
        }
        constructObjectPropertyValues(ctx, baseValues, 3, objectPropertyValues);
    } else {
        // [length, name]
        BasePropertyValue baseValues[2];
        baseValues[0] = Value(m_argumentCount);
        baseValues[1] = m_name.string();
        constructObjectPropertyValues(ctx, baseValues, 2, objectPropertyValues);
    }

    int flags = 0;
    flags |= m_isStrict ? NativeFunctionInfo::Strict : 0;
    flags |= isConstructor() ? NativeFunctionInfo::Constructor : 0;

    FunctionTemplateNativeFunctionObject* result = new FunctionTemplateNativeFunctionObject(ctx,
                                                                                            m_cachedObjectStructure.m_objectStructure, std::move(objectPropertyValues), NativeFunctionInfo(m_name, m_nativeFunctionData->m_nativeFunction, m_argumentCount, flags));
    result->setInternalSlotAsPointer(FunctionTemplate::BuiltinFunctionSlot::CallTemplateFunctionDataIndex, m_nativeFunctionData);

    if (ownPrototype) {
        auto* functionPrototype = ownPrototype.value();
        // set `constructor` property in prototype object
        auto idx = prototypeTemplate()->cachedObjectStructure()->findProperty(ctx->staticStrings().constructor).first;
        functionPrototype->uncheckedSetOwnDataProperty(idx, result);

        struct Sender {
            FunctionTemplate* functionTemplate;
            Object* prototype;
        };

        Sender d = { this, functionPrototype };
        SandBox sb(ctx);
        sb.run([](ExecutionState& state, void* data) -> Value {
            Sender* s = (Sender*)data;
            s->prototype->markAsPrototypeObject(state);
            if (s->functionTemplate->parent()) {
                // for FunctionTemplate::inherit
                // set parent's prototype on prototype.__proto__
                s->prototype->setPrototype(state, s->functionTemplate->parent()->instantiate(state.context())->asFunctionObject()->getFunctionPrototype(state));
            }
            return Value();
        },
               &d);
    }

    if (addToContextCache) {
        instantiatedFunctionObjects.pushBack(std::make_pair(this, result));
    }
    postProcessing(ctx, result);
    return result;
}
} // namespace Escargot

#endif // ENABLE_EXTENDED_API
