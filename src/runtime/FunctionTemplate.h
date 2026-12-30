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

#ifndef __EscargotFunctionTemplate__
#define __EscargotFunctionTemplate__

#if defined(ENABLE_EXTENDED_API)

#include "runtime/Template.h"
#include "api/EscargotPublic.h"

namespace Escargot {

class ObjectTemplate;
class CallTemplateFunctionData;

class FunctionTemplate : public Template {
public:
    enum BuiltinFunctionSlot : size_t {
        CallTemplateFunctionDataIndex = 0,
    };

    FunctionTemplate(AtomicString name, size_t argumentCount, bool isStrict, bool isConstructor,
                     FunctionTemplateRef::NativeFunctionPointer fn);

    void updateCallbackFunction(FunctionTemplateRef::NativeFunctionPointer fn);

    // returns the unique function instance in context.
    virtual Object* instantiate(Context* ctx) override;

    // Same as instantiate(ctx), but when addToContextCache is false the result
    // is NOT stored in Context::instantiatedFunctionObjects(). The cache exists
    // to give a fixed set of templates a stable per-context identity; callers
    // that create throwaway templates dynamically and unboundedly (e.g. N-API's
    // napi_create_function / napi_define_class, which build a fresh template per
    // call) must pass false, otherwise every instantiated function is rooted for
    // the Context's whole lifetime - an unbounded leak that also prevents the
    // function from ever being collected.
    Object* instantiate(Context* ctx, bool addToContextCache);

    ObjectTemplate* prototypeTemplate();

    // ObjectTemplate for new'ed instance of this functionTemplate
    ObjectTemplate* instanceTemplate();

    void inherit(Optional<FunctionTemplate*> parent)
    {
        ASSERT(!m_cachedObjectStructure.m_objectStructure);
        ASSERT(parent->isConstructor());
        m_parent = parent;
    }

    Optional<FunctionTemplate*> parent() const
    {
        return m_parent;
    }

    virtual bool isFunctionTemplate() const override
    {
        return true;
    }

    bool isConstructor() const
    {
        return m_isConstructor && (!m_removePrototype || m_useIntrinsicErrorPrototype);
    }

    // setName and setLength should be called before instantiate
    void setName(AtomicString name);
    void setInferredName(AtomicString name)
    {
        if (!m_cachedObjectStructure.m_objectStructure && !m_hasInferredName) {
            m_name = name;
            m_hasInferredName = true;
        }
    }
    void setLength(size_t length);
    void removePrototype()
    {
        ASSERT(!m_cachedObjectStructure.m_objectStructure);
        m_removePrototype = true;
    }
    void readOnlyPrototype()
    {
        ASSERT(!m_cachedObjectStructure.m_objectStructure);
        m_readOnlyPrototype = true;
    }
    void useIntrinsicErrorPrototype()
    {
        ASSERT(!m_cachedObjectStructure.m_objectStructure);
        m_useIntrinsicErrorPrototype = true;
    }

    void* operator new(size_t size);
    void* operator new[](size_t size) = delete;

protected:
    AtomicString m_name;
    size_t m_argumentCount;
    bool m_isStrict;
    bool m_isConstructor;
    bool m_removePrototype = false;
    bool m_useIntrinsicErrorPrototype = false;
    bool m_readOnlyPrototype = false;
    bool m_hasInferredName = false;
    CallTemplateFunctionData* m_nativeFunctionData;
    Optional<ObjectTemplate*> m_prototypeTemplate;
    Optional<ObjectTemplate*> m_instanceTemplate;
    Optional<FunctionTemplate*> m_parent;
#if defined(ESCARGOT_V8_COMPAT)
    friend class V8Operations;
    friend class FunctionTemplateNativeFunctionObject;
    struct GetterCache : public gc {
        SymbolRef* key;
        OptionalRef<ValueRef> (*lookup)(ExecutionStateRef*, ObjectRef*, SymbolRef*);
    };
    // The adapter can read the current native frame on demand instead of
    // encoding every argument into an intermediate ValueRef array.
    using FrameCallback = ValueRef* (*)(ExecutionStateRef*, ValueRef*, size_t, void*);
    Optional<FrameCallback> m_frameCallback;
    Optional<GetterCache*> m_getterCache;
    Optional<FunctionTemplate*> m_prototypeProvider;
#endif
};
} // namespace Escargot

#endif // ENABLE_EXTENDED_API

#endif
