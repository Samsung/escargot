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

#ifndef __EscargotObjectTemplate__
#define __EscargotObjectTemplate__

#if defined(ENABLE_EXTENDED_API)

#include "runtime/Template.h"

namespace Escargot {

class FunctionTemplate;
class ObjectTemplatePropertyHandlerData;
struct ObjectTemplatePropertyHandlerConfiguration;

#if defined(ESCARGOT_V8_COMPAT)
class ObjectTemplateAccess;
class ObjectTemplateCallHandler : public gc {
public:
    virtual Value invoke(ExecutionState& state, Object* receiver, size_t argc, Value* argv, bool construct) = 0;
};
#endif

class ObjectTemplate : public Template {
public:
    ObjectTemplate(Optional<FunctionTemplate*> constructor = nullptr);

    virtual bool isObjectTemplate() const override
    {
        return true;
    }

    virtual Object* instantiate(Context* ctx) override;

    // this adds the properties only.
    // the named property handler, extraData and constructor are ignored.
    bool installTo(Context* ctx, Object* target);

    Optional<FunctionTemplate*> constructor()
    {
        return m_constructor;
    }

    void* operator new(size_t size);
    void* operator new[](size_t size) = delete;

#if defined(ESCARGOT_V8_COMPAT)
    void markAsUndetectable() { m_undetectable = true; }
    void setCallHandler(ObjectTemplateCallHandler* handler) { m_callHandler = handler; }
    void setAccessCheck(ObjectTemplateAccess* check) { m_access = check; }
    void setInterceptor(const ObjectTemplatePropertyHandlerConfiguration& data, bool indexed);
    Optional<ObjectTemplateAccess*> accessCheck() { return m_access; }
    Object* instantiateRemote(ExecutionState& state);
    void setImmutablePrototype() { m_immutablePrototype = true; }
    void setCodeLike() { m_codeLike = true; }
    bool isImmutablePrototype() const { return m_immutablePrototype; }
    bool isCodeLike() const { return m_codeLike; }
#endif

    void setNamedPropertyHandler(const ObjectTemplatePropertyHandlerConfiguration& data);
    void setIndexedPropertyHandler(const ObjectTemplatePropertyHandlerConfiguration& data);
    void removeNamedPropertyHandler();
    void removeIndexedPropertyHandler();

private:
    friend class ObjectWithPropertyHandler;
    Optional<FunctionTemplate*> m_constructor;
    ObjectTemplatePropertyHandlerData* m_namedPropertyHandler;
    ObjectTemplatePropertyHandlerData* m_indexedPropertyHandler;
#if defined(ESCARGOT_V8_COMPAT)
    Optional<ObjectTemplateCallHandler*> m_callHandler;
    Optional<ObjectTemplateAccess*> m_access;
    bool m_undetectable = false;
    bool m_immutablePrototype = false;
    bool m_codeLike = false;
#endif
};
} // namespace Escargot

#endif // ENABLE_EXTENDED_API

#endif
