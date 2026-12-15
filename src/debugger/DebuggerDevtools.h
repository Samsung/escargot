/*
 * Copyright (c) 2026-present Samsung Electronics Co., Ltd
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

#ifndef __DebuggerDevtools__
#define __DebuggerDevtools__

#include "Debugger.h"
#include "DebuggerTcp.h"
#include "interpreter/ByteCode.h"
#include "rapidjson/document.h"
#include "rapidjson/rapidjson.h"

#ifdef ESCARGOT_DEBUGGER
namespace Escargot {

#ifdef WIN32
#include <winsock2.h>
typedef SOCKET EscargotSocket;
#else /* !WIN32 */
typedef int EscargotSocket;
#endif /* WIN32 */

struct ScriptInfo {
    uint8_t scriptId;
    String* url;
    String* source;
};

typedef enum StopReason {
    BREAK_ON_START,
    BREAKPOINT,
    EXCEPTION,
} StopReason;

typedef HashSet<AtomicString, std::hash<AtomicString>, std::equal_to<AtomicString>, GCUtil::gc_malloc_allocator<AtomicString>> NameSet;
typedef HashMap<AtomicString, Value, std::hash<AtomicString>, std::equal_to<AtomicString>, GCUtil::gc_malloc_allocator<std::pair<AtomicString const, Value>>> PropertyNameValueMap;
typedef struct PropertyMaps {
    Object* object{};
    PropertyNameValueMap* properties{};
    PropertyNameValueMap* internalProperties{};

    PropertyMaps(Object* object, PropertyNameValueMap* properties, PropertyNameValueMap* internalProperties)
        : object(object)
        , properties(properties)
        , internalProperties(internalProperties)
    {
    }
} PropertyMaps;
typedef Vector<PropertyMaps, GCUtil::gc_malloc_allocator<PropertyMaps>> PropertyNameValueMapVector;

typedef struct DebuggerObject {
    typedef enum Type {
        OBJECT,
        PROPERTIES,
        PROCESSED_OBJECT,
    } Type;

    Type type;
    union data {
        Value asValue; // OBJECT
        const PropertyNameValueMap* asPropertyNameValueMap{}; // PROPERTIES
        const PropertyMaps* asPropertyMaps; // PROCESSED_OBJECT

        explicit data(const Value& value)
        {
            asValue = value;
        }
        explicit data(const PropertyNameValueMap* propertyNameValueMap)
        {
            asPropertyNameValueMap = propertyNameValueMap;
        }
        explicit data(const PropertyMaps* propertyMaps)
        {
            asPropertyMaps = propertyMaps;
        }
        explicit data(const Type type, const data* data)
        {
            switch (type) {
            case OBJECT: {
                asValue = data->asValue;
                break;
            }
            case PROPERTIES: {
                asPropertyNameValueMap = data->asPropertyNameValueMap;
                break;
            }
            case PROCESSED_OBJECT: {
                asPropertyMaps = data->asPropertyMaps;
                break;
            }
            }
        }
    } data;

    explicit DebuggerObject(const Value& object)
        : type(OBJECT)
        , data(object)
    {
    }
    explicit DebuggerObject(const PropertyNameValueMap& propertyNameValueMap)
        : type(PROPERTIES)
        , data(&propertyNameValueMap)
    {
    }
    explicit DebuggerObject(const PropertyMaps& propertyMaps)
        : type(PROCESSED_OBJECT)
        , data(&propertyMaps)
    {
    }

    DebuggerObject(const DebuggerObject& source)
        : type(source.type)
        , data(source.type, &source.data)
    {
    }

} DebuggerObject;
typedef Vector<DebuggerObject, GCUtil::gc_malloc_allocator<DebuggerObject>> DebuggerObjectsVector;

typedef HashMap<uint8_t, ScriptInfo, std::hash<uint8_t>, std::equal_to<uint8_t>, GCUtil::gc_malloc_allocator<std::pair<uint8_t const, ScriptInfo>>> ScriptIDMap;

typedef struct {
    std::string type;
    std::string subType;
    std::string description;
} ObjectDescription;

class DebuggerDevtools : public DebuggerTcp {
public:
    DebuggerDevtools(const EscargotSocket socket, String* skipSource, const bool verbose = false)
        : DebuggerTcp(socket, skipSource, ESCARGOT_WS_BUFFER_SIZE, ESCARGOT_DEBUGGER_WEBSOCKET_TEXT_FRAME)
        , m_verboseLogging(verbose)
    {
    }

    bool sendMessage(const std::string& msg, size_t length = -1);
    bool sendJSONDocument(const rapidjson::Document& document);
    void init(const char* options, Context* context) override;
    bool skipSourceCode(String* srcName) const override;

    ALWAYS_INLINE void clearDebuggerObjectLists();
    static void addObjectProperties(ExecutionState* state, PropertyNameValueMap* values, Object* object, bool addIndexedProperties, uint32_t indexedItemLimit);
    void parseCompleted(String* source, String* srcName, size_t originLineOffset, String* error) override;
    bool stopAtBreakpoint(ByteCodeBlock* byteCodeBlock, uint32_t offset, ExecutionState* state) override;
    bool stopAtException(ByteCodeBlock* byteCodeBlock, uint32_t offset, ExecutionState* state, const Value* exceptionValue) override;
    void byteCodeReleaseNotification(ByteCodeBlock* byteCodeBlock) override;
    void exceptionCaught(String* message, SavedStackTraceDataVector& exceptionTrace) override;
    void consoleOut(String* output) override;
    String* getClientSource(String** sourceName) override;
    bool getWaitBeforeExitClient() override;


protected:
    bool processEvents(ExecutionState* state, Optional<ByteCodeBlock*> byteCodeBlock, bool isBlockingRequest = true) override;

private:
    bool evaluate(rapidjson::Document& jsonMessage, ExecutionState* state = nullptr, Optional<ByteCodeBlock*> byteCodeBlock = nullptr);
    bool evalOnObject(rapidjson::Document& jsonMessage, ExecutionState* state = nullptr);
    bool sendProperties(rapidjson::Document& jsonMessage, ExecutionState* state = nullptr);
    bool resume(rapidjson::Document& jsonMessage);
    bool stepOver(rapidjson::Document& jsonMessage, ExecutionState* state = nullptr);
    bool stepOut(rapidjson::Document& jsonMessage, ExecutionState* state = nullptr);
    bool pause(rapidjson::Document& jsonMessage);
    bool setSkipAllPauses(rapidjson::Document& jsonMessage, ExecutionState* state);
    void addToRapidjsonContainer(ExecutionState* state, rapidjson::Value& container, const PropertyNameValueMap* propertyNameValueMap, bool sendIndexedProperties, rapidjson::MemoryPoolAllocator<>& allocator);
    bool stepInto(rapidjson::Document& jsonMessage);
    bool sendSourceCode(rapidjson::Document& jsonMessage);
    bool replyOK(rapidjson::Document& jsonMessage);
    bool enableNetwork(rapidjson::Document& jsonMessage);
    bool enableDebugger(rapidjson::Document& jsonMessage);
    bool enableRuntime(rapidjson::Document& jsonMessage);
    bool enableProfiler(rapidjson::Document& jsonMessage);
    bool setPauseOnExceptions(rapidjson::Document& jsonMessage);
    bool setBreakpointsActive(rapidjson::Document& jsonMessage);
    bool setBreakpointByUrl(rapidjson::Document& jsonMessage);
    bool removeBreakpoint(rapidjson::Document& jsonMessage);
    bool sendPossibleBreakpoints(rapidjson::Document& jsonMessage);
    bool takeHeapSnapshot(rapidjson::Document& jsonMessage, ExecutionState* state = nullptr);
    bool replyMethodNotFound(rapidjson::Document& jsonMessage);
    void sendPausedEvent(ByteCodeBlock* byteCodeBlock, uint32_t offset, ExecutionState* state, StopReason stopReason = BREAKPOINT, const Value* exceptionValue = nullptr);


    uint32_t registerObject(const DebuggerObject& object);
    DebuggerObject* getDebuggerObjectById(uint32_t objectId);
    static rapidjson::Value encodedValueToJsonEntryItem(ExecutionState* state, EncodedValue encodedValue, rapidjson::MemoryPoolAllocator<>& allocator);
    static ObjectDescription generateObjectDescription(ExecutionState* state, Object* object);
    static ObjectDescription generateDescription(ExecutionState* state, const Value& object);
    rapidjson::Value formatJsonProperty(const AtomicString& name, const std::string& type, const Value& value, const std::string& subtype, rapidjson::MemoryPoolAllocator<>& allocator);
    static rapidjson::Value formatJsonProperty(const AtomicString& name, const std::string& type, const std::string& value, const std::string& subtype, rapidjson::MemoryPoolAllocator<>& allocator);
    static rapidjson::Value formatJsonProperty(const AtomicString& name, const std::string& type, const std::string& value, rapidjson::MemoryPoolAllocator<>& allocator);
    static rapidjson::Value formatJsonProperty(const AtomicString& name, const std::string& type, const uint64_t& value, rapidjson::MemoryPoolAllocator<>& allocator);
    static rapidjson::Value generatePreview(ExecutionState* state, const Value& value, const ObjectDescription& description, rapidjson::MemoryPoolAllocator<>& allocator);
    static rapidjson::Value jsValueToJsonValue(ExecutionState* state, const Value& value, rapidjson::MemoryPoolAllocator<>& allocator);
    uint32_t extractObjectProperties(ExecutionState* state, const Value& value, bool sendIndexedProperties);
    rapidjson::Value jsValueToJsonValueObj(ExecutionState* state, const Value& value, bool sendIndexedProperties, rapidjson::MemoryPoolAllocator<>& allocator);

    static bool compareBreakpointLocations(const BreakpointByteCodeLocation& a, const BreakpointByteCodeLocation& b)
    {
        if (LIKELY(a.line != b.line)) {
            return a.line < b.line;
        }
        return a.byteCode->m_loc.column <= b.byteCode->m_loc.column;
    }

    uint8_t registerScript(String* url, String* source);

    bool m_verboseLogging = false;
    bool m_networkEnabled = false;
    bool m_debuggerEnabled = false;
    bool m_runtimeEnabled = false;
    bool m_profilerEnabled = false;
    bool m_breakpointsActive = false;
    bool m_startBreakpoint = true;
    bool m_processingPauseEvent = false;
    bool m_silentEvals = false;

    static constexpr size_t m_arrayListingMaxSize = 100;
    static constexpr size_t m_arrayPreviewListingMaxSize = 4;

    GlobalObject* m_debuggerGlobalObject = nullptr;
    ExecutionState* m_debuggerGlobalState = nullptr;
    ScriptIDMap m_scriptsById;
    std::unordered_map<std::string, uint8_t> m_scriptIdByUrl;
    uint8_t m_nextScriptId = 1;
    std::unordered_map<uint8_t, std::set<BreakpointByteCodeLocation, decltype(compareBreakpointLocations)*>> m_breakpointInfo;
    DebuggerObjectsVector m_debuggerObjectsById;
    uint32_t m_objectIdVectorIndexOffset = 0;
    uint32_t m_nextObjectId = 0;
    uint32_t m_nextCallFrameId = 1;

    std::vector<std::string> m_pendingMessages;
    std::set<ByteCode*> m_setBreakPoints; // stores set breakpoints for enabling/disabling in bulk with the `Deactivate Breakpoints` button
};

using MessageHandlerArg1 = bool (DebuggerDevtools::*)(rapidjson::Document&);
using MessageHandlerArg2 = bool (DebuggerDevtools::*)(rapidjson::Document&, ExecutionState* state);
using MessageHandlerArg3 = bool (DebuggerDevtools::*)(rapidjson::Document&, ExecutionState* state, Optional<ByteCodeBlock*> byteCodeBlock);

#define MESSAGE_TYPE_ARG(n)           \
    struct MessageTypeArg##n {        \
        const char* methodName;       \
        const uint8_t methodNameLen;  \
        MessageHandlerArg##n handler; \
    };

MESSAGE_TYPE_ARG(1);
MESSAGE_TYPE_ARG(2);
MESSAGE_TYPE_ARG(3);

} // namespace Escargot
#endif /* ESCARGOT_DEBUGGER */

#endif
