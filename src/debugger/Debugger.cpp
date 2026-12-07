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

#include "Escargot.h"
#include "Debugger.h"
#include "DebuggerTcp.h"
#include "runtime/Context.h"

#ifdef ESCARGOT_DEBUGGER
namespace Escargot {

void Debugger::enable(Context* context)
{
    ASSERT(m_context == nullptr);
    m_context = context;
    m_context->initDebugger(this);
}

void Debugger::disable()
{
    ASSERT(m_context != nullptr);
    m_context->removeDebugger();
    m_context = nullptr;
}

void Debugger::pumpDebuggerEvents(ExecutionState* state)
{
    while (processEvents(state, nullptr, false))
        ;
}

void Debugger::createDebugger(const char* options, Context* context)
{
    Debugger* debugger = DebuggerTcp::createDebugger(options, context);
    if (!debugger) {
        ESCARGOT_LOG_ERROR("Error happened during creating debugger.");
        return;
    }

    debugger->init(options, context);
}

} // namespace Escargot
#endif /* ESCARGOT_DEBUGGER */
