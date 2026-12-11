/*
 * Copyright (c) 2021-present Samsung Electronics Co., Ltd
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
#include "ScriptVirtualArrowFunctionObject.h"

#include "FunctionObjectInlines.h"

namespace Escargot {

class ScriptVirtualArrowFunctionObjectThisValueBinder {
public:
    Value operator()(ExecutionState& callerState, ExecutionState& calleeState, ScriptVirtualArrowFunctionObject* self, const Value& thisValue, bool isStrict)
    {
        return thisValue;
    }
};

Value ScriptVirtualArrowFunctionObject::callInitializer(ExecutionState& state, const Value& thisValue, Optional<Object*> homeObject)
{
    ASSERT(!interpretedCodeBlock()->needsClassFieldKey());
    if (interpretedCodeBlock()->parameterNamesCount()) {
        // A named static initializer binds its class constructor.
        Value classBinding = thisValue;
        return invokeInitializer(state, thisValue, homeObject, 1, &classBinding);
    }
    return invokeInitializer(state, thisValue, homeObject, 0, nullptr);
}

Value ScriptVirtualArrowFunctionObject::callFieldInitializer(ExecutionState& state, const Value& thisValue, Optional<Object*> homeObject, Value fieldKey)
{
    if (!interpretedCodeBlock()->needsClassFieldKey()) {
        return callInitializer(state, thisValue, homeObject);
    }
    if (interpretedCodeBlock()->parameterNamesCount()) {
        Value args[] = { thisValue, fieldKey };
        return invokeInitializer(state, thisValue, homeObject, 2, args);
    }
    return invokeInitializer(state, thisValue, homeObject, 1, &fieldKey);
}

Value ScriptVirtualArrowFunctionObject::invokeInitializer(ExecutionState& state, const Value& thisValue, Optional<Object*> homeObject, size_t argc, Optional<Value*> argv)
{
    ASSERT(argc == interpretedCodeBlock()->parameterCount());
    // Nested functions may need the home object after the initializer returns.
    ASSERT(m_prototype == nullptr || m_prototype == homeObject.unwrap());
    m_prototype = homeObject.unwrap();
    return FunctionObjectProcessCallGenerator::processCall<ScriptVirtualArrowFunctionObject, false, false, false, ScriptVirtualArrowFunctionObjectThisValueBinder, FunctionObjectNewTargetBinder, FunctionObjectReturnValueBinder>(state, this, thisValue, argc, argv.unwrap(), nullptr);
}

Value ScriptVirtualArrowFunctionObject::call(ExecutionState& state, const Value& thisValue, const size_t argc, Value* argv)
{
    ExecutionState newState(m_codeBlock->context(), &state,
                            static_cast<LexicalEnvironment*>(nullptr), argc, argv, m_codeBlock->asInterpretedCodeBlock()->isStrict());
    ErrorObject::throwBuiltinError(newState, ErrorCode::TypeError, "This function cannot be invoked");
    ASSERT_NOT_REACHED();
    return Value();
}

Value ScriptVirtualArrowFunctionObject::construct(ExecutionState& state, const size_t argc, Value* argv, Object* newTarget)
{
    ExecutionState newState(m_codeBlock->context(), &state,
                            static_cast<LexicalEnvironment*>(nullptr), argc, argv, m_codeBlock->asInterpretedCodeBlock()->isStrict());
    ErrorObject::throwBuiltinError(newState, ErrorCode::TypeError, "This function cannot be invoked");
    ASSERT_NOT_REACHED();
    return Value();
}
} // namespace Escargot
