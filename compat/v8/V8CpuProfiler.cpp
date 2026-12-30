/*
 * Copyright (c) 2026-present Samsung Electronics Co., Ltd
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License, version 2.1 or
 * (at your option) any later version.
 */

#include "v8-profiler.h"
#include "V8CompatInternal.h"
#include "V8ProfilerStream.h"

#include <condition_variable>
#include <map>
#include <mutex>
#include <unordered_map>

namespace v8 {

namespace {
using Clock = std::chrono::steady_clock;
using Microseconds = std::chrono::microseconds;

int64_t nowMicros()
{
    return std::chrono::duration_cast<Microseconds>(Clock::now().time_since_epoch()).count();
}

std::string stringValue(Local<String> value)
{
    return value.IsEmpty() ? std::string() : value->escargotValue()->asString()->toStdUTF8String();
}

Local<String> localString(Isolate* isolate, const std::string& value)
{
    return String::NewFromUtf8(isolate, value.data(), NewStringType::kNormal, static_cast<int>(value.size())).ToLocalChecked();
}
} // namespace

namespace detail {

struct CodeListeners {
    explicit CodeListeners(Isolate* isolate)
        : isolate(isolate)
    {
    }

    void notifyJit(const Escargot::V8Operations::CodeInfo& info, uint64_t id, bool replay);

    void notify(uint64_t replay = 0)
    {
        if ((!jit && handlers.empty()) || (delivering && !replay))
            return;
        Escargot::OptionalRef<Escargot::ContextRef> context;
        if (replay) {
            context = isolate->codeReplayContext();
            if (!context)
                return;
        }
        bool previous = std::exchange(delivering, true);
        const auto last = nextId;
        using Ops = Escargot::V8Operations;
        Ops::visitCode(isolate->escargotVM(), context, [&](const Ops::CodeInfo& info) {
            HandleScope handles(isolate);
            if (jit && jitId <= last && (!replay || replay == jitId))
                notifyJit(info, jitId, replay != 0);
            if (handlers.empty() || (replay && !handlers.count(replay)))
                return;
            CodeEvent event;
            event.m_type = info.kind == Ops::CodeInfo::Function ? kFunctionType
                : info.kind == Ops::CodeInfo::Eval              ? kEvalType
                                                                : kScriptType;
            event.m_address = info.address;
            event.m_size = info.size;
            event.m_name = localString(isolate, info.name);
            event.m_script = localString(isolate, info.script);
            event.m_line = info.line;
            event.m_column = info.column;
            // A listener may disable or destroy itself or another listener.
            // Registrations created during delivery get their own replay.
            auto it = replay ? handlers.find(replay) : handlers.begin();
            while (it != handlers.end() && it->first <= last) {
                const auto id = it->first;
                it->second->Handle(&event);
                if (replay)
                    break;
                it = handlers.upper_bound(id);
            }
        });
        delivering = previous;
    }

    Isolate* isolate;
    std::map<uint64_t, CodeEventHandler*> handlers;
    Optional<JitCodeEventHandler> jit;
    uint64_t jitId = 0;
    uint64_t nextId = 0;
    bool delivering = false;
};

struct CpuProfiles {
    static CpuProfiles& get(Isolate* isolate)
    {
        auto& profiles = isolate->cpuProfiles();
        if (!profiles)
            profiles = std::make_shared<CpuProfiles>(isolate);
        return *profiles;
    }

    explicit CpuProfiles(Isolate* isolate)
        : isolate(isolate)
    {
    }

    ~CpuProfiles()
    {
        stopTimer();
        for (auto* client : clients)
            delete client;
    }

    void stopTimer()
    {
        if (timer.joinable()) {
            {
                std::lock_guard<std::mutex> lock(mutex);
                interval = 0;
            }
            changed.notify_one();
            timer.join();
            pending = false;
        }
    }

    void schedule()
    {
        int us = 0;
        bool precise = false;
        for (auto* client : clients) {
            for (auto& profile : client->m_profiles) {
                if (profile->m_end)
                    continue;
                if (!us || us > profile->m_interval)
                    us = profile->m_interval;
                precise |= client->m_precise;
            }
        }
        if (!us) {
            stopTimer();
            if (std::none_of(clients.begin(), clients.end(), [](auto* client) { return client->m_logging == kEagerLogging; }))
                scripts.clear();
            return;
        }
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (interval == us && preciseTiming == precise)
                return;
            interval = us;
            preciseTiming = precise;
        }
        if (timer.joinable()) {
            changed.notify_one();
            return;
        }
        // Only signal the interpreter. A sleeping atomics waiter has no
        // JavaScript frames to run, and the timer must never walk the heap.
        timer = std::thread([this, vm = isolate->escargotVM()] {
            std::unique_lock<std::mutex> lock(mutex);
            auto next = Clock::now();
            while (interval) {
                next += Microseconds(interval);
                if (changed.wait_until(lock, next) == std::cv_status::timeout) {
                    pending = true;
                    Escargot::V8Operations::requestInterrupt(vm, false);
                    // An idle isolate need not wake a thread every millisecond.
                    // Wait for the owner to consume this interrupt or stop us.
                    changed.wait(lock, [this] { return !interval || !pending; });
                    auto now = Clock::now();
                    if (!preciseTiming || next + Microseconds(interval) <= now)
                        next = now;
                } else {
                    next = Clock::now();
                }
            }
        });
    }

    Isolate* isolate;
    std::vector<CpuProfiler*> clients;
    Optional<EmbedderStateScope*> scope;
    bool collecting = false;
    bool pending = false;
    std::thread timer;
    std::mutex mutex;
    std::condition_variable changed;
    int interval = 0;
    bool preciseTiming = true;
    std::unordered_map<int, std::string> scripts;

    struct Frame {
        Optional<Escargot::ContextRef*> context;
        std::string name;
        std::string debugName;
        int id = 0;
        int line = 0;
        int column = 0;
        int hitLine = 0;
        bool shared = false;
        CpuProfileNode::SourceType type = CpuProfileNode::kCallback;
    };

    std::vector<Frame> capture(Escargot::ExecutionStateRef* state)
    {
        using Operations = Escargot::V8Operations;
        auto trace = state->computeStackTrace(Escargot::Evaluator::StackTraceSource::Deferred);
        std::vector<Frame> frames;
        frames.reserve(trace.size());
        for (size_t i = trace.size(); i > 0; --i) {
            auto& frame = trace[i - 1];
            if (!frame.isAssociatedWithJavaScriptCode && !frame.callee)
                continue;
            Frame item;
            item.context = state->context();
            if (frame.functionName)
                item.name = frame.functionName->toStdUTF8String();
            if (auto callee = frame.callee) {
                item.context = callee.value()->context();
                auto* name = Operations::functionName(state, callee.value(), Operations::FunctionName::Debug);
                if (name->isString())
                    item.debugName = name->asString()->toStdUTF8String();
            }
            if (auto source = frame.script) {
                auto* script = source.value();
                auto info = Operations::scriptInfo(script);
                item.context = script->context();
                item.id = info.id;
                item.shared = ScriptOriginOptions(info.options).IsSharedCrossOrigin();
                item.type = CpuProfileNode::kScript;
                auto entry = scripts.try_emplace(info.id);
                if (entry.second) {
                    auto url = isolate->makeLocal<UnboundScript>(script)->GetSourceURL();
                    if (url->IsString())
                        entry.first->second = stringValue(url.As<String>());
                    else if (info.resource && info.resource.value()->isString())
                        entry.first->second = info.resource.value()->asString()->toStdUTF8String();
                }
                auto start = frame.callee ? Operations::functionInfo(frame.callee.value()) : Operations::FunctionInfo();
                int line = std::max(0, start.line);
                item.line = line + 1 + info.lineOffset;
                item.column = std::max(0, start.column) + 1 + (line ? 0 : info.columnOffset);
                if (frame.loc.line != SIZE_MAX)
                    item.hitLine = static_cast<int>(frame.loc.line) + info.lineOffset;
            }
            frames.push_back(std::move(item));
        }
        return frames;
    }

    CpuProfileNode* child(CpuProfile& profile, CpuProfileNode* parent, const Frame& frame, int callerLine)
    {
        const auto& name = profile.m_profiler->m_naming == kDebugNaming && !frame.debugName.empty() ? frame.debugName : frame.name;
        int line = profile.m_options.mode() == kCallerLineNumbers && callerLine ? callerLine : frame.line;
        for (auto* child : parent->m_children) {
            if (child->m_scriptId == frame.id && child->m_definitionLine == frame.line
                && child->m_column == frame.column && child->m_line == line && child->m_type == frame.type && child->m_name == name)
                return child;
        }
        auto* node = new CpuProfileNode(isolate, static_cast<unsigned>(profile.m_nodes.size() + 1), parent);
        profile.m_nodes.emplace_back(node);
        node->m_name = name;
        node->m_scriptId = frame.id;
        node->m_line = line;
        node->m_definitionLine = frame.line;
        node->m_column = frame.column;
        if (frame.type == CpuProfileNode::kScript)
            node->m_resource = scripts.at(frame.id);
        node->m_shared = frame.shared;
        node->m_type = frame.type;
        parent->m_children.push_back(node);
        return node;
    }

    void record(CpuProfile& profile, const std::vector<Frame>& frames, int64_t now, bool manual, StateTag state,
                EmbedderStateTag tag, std::optional<uint64_t> traceId, std::vector<std::unique_ptr<DiscardedSamplesDelegate>>& discarded)
    {
        auto* leaf = profile.m_nodes.front().get();
        int line = 0;
        auto filter = profile.m_options.m_filter.Get(isolate);
        for (const auto& frame : frames) {
            if (!filter.IsEmpty() && filter->escargotContext() != frame.context)
                continue;
            leaf = child(profile, leaf, frame, line);
            line = frame.hitLine ? frame.hitLine : frame.line;
        }
        if (leaf == profile.m_nodes.front().get()) {
            Frame program;
            program.type = CpuProfileNode::kInternal;
            program.name = state == IDLE ? "(idle)" : "(program)";
            leaf = child(profile, leaf, program, 0);
        }
        if (!manual) {
            ++leaf->m_hits;
            if (line > 0) {
                auto& ticks = leaf->m_ticks;
                auto found = std::find_if(ticks.begin(), ticks.end(), [line](auto& tick) { return tick.line == line; });
                if (found == ticks.end())
                    ticks.push_back({ line, 1 });
                else
                    ++found->hit_count;
            }
        }
        if (profile.m_samples.size() < profile.m_options.max_samples())
            profile.m_samples.push_back({ leaf, now, state, tag, traceId });
        else if (profile.m_delegate)
            discarded.push_back(std::move(profile.m_delegate));
    }

    void collect(Optional<Escargot::ExecutionStateRef*> state, bool manual, std::optional<uint64_t> traceId, bool idle, Optional<CpuProfile*> target)
    {
        if (!timer.joinable())
            return;
        if (!manual) {
            std::lock_guard<std::mutex> lock(mutex);
            if (!pending)
                return;
            pending = false;
            changed.notify_one();
        }
        if (collecting)
            return;
        if (state && state.value()->context()->vmInstance() != isolate->escargotVM())
            state.reset();
        collecting = true;
        HandleScope handles(isolate);
        int64_t now = nowMicros();
        auto frames = state ? capture(state.value()) : std::vector<Frame>();
        auto tag = EmbedderStateTag::EMPTY;
        auto context = isolate->GetCurrentContext();
        if (scope && (scope.value()->m_context.IsEmpty() || scope.value()->m_context == context))
            tag = scope.value()->m_tag;
        StateTag kind = idle && frames.empty() ? IDLE : manual ? EXTERNAL
                                                               : JS;
        std::vector<std::unique_ptr<DiscardedSamplesDelegate>> discarded;
        for (auto* client : clients) {
            for (auto& entry : client->m_profiles) {
                auto& profile = *entry;
                if (profile.m_end || (target && target.value() != &profile) || (!manual && now < profile.m_nextSample))
                    continue;
                if (!manual) {
                    auto missed = (now - profile.m_nextSample) / profile.m_interval;
                    profile.m_nextSample += (missed + 1) * profile.m_interval;
                }
                record(profile, frames, now, manual, kind, tag, traceId, discarded);
            }
        }
        collecting = false;
        // Notify outside the iteration. A delegate can stop a profile or
        // dispose its profiler, invalidating the lists above.
        if (!target) {
            for (auto& delegate : discarded)
                delegate->Notify();
        }
    }
};

void collectCpuSample(CpuProfiles& profiles, Optional<Escargot::ExecutionStateRef*> state, bool manual,
                      std::optional<uint64_t> traceId, bool idle, Optional<CpuProfile*> target)
{
    profiles.collect(state, manual, traceId, idle, target);
}
} // namespace detail

const char* CodeEvent::GetCodeEventTypeName(CodeEventType type)
{
    static constexpr const char* names[] = {
        "Unknown",
#define V(Name) #Name,
        CODE_EVENTS_LIST(V)
#undef V
    };
    auto index = static_cast<unsigned>(type);
    return index < std::size(names) ? names[index] : names[0];
}

CodeEventHandler::CodeEventHandler(Isolate* isolate)
{
    auto& listeners = isolate->codeListeners();
    if (!listeners)
        listeners = std::make_shared<detail::CodeListeners>(isolate);
    m_listeners = listeners;
}

CodeEventHandler::~CodeEventHandler()
{
    Disable();
}

void CodeEventHandler::Enable()
{
    auto listeners = m_listeners.lock();
    if (!listeners || m_id)
        return;
    if (listeners->handlers.empty() && !listeners->jit)
        Escargot::V8Operations::setCodeEventsEnabled(listeners->isolate->escargotVM(), true);
    m_id = ++listeners->nextId;
    listeners->handlers.emplace(m_id, this);
    listeners->notify(m_id);
}

void CodeEventHandler::Disable()
{
    auto listeners = m_listeners.lock();
    if (!listeners || !m_id)
        return;
    listeners->handlers.erase(std::exchange(m_id, 0));
    if (listeners->handlers.empty() && !listeners->jit)
        Escargot::V8Operations::setCodeEventsEnabled(listeners->isolate->escargotVM(), false);
}

void Isolate::SetJitCodeEventHandler(JitCodeEventOptions options, JitCodeEventHandler handler)
{
    auto& listeners = codeListeners();
    if (!listeners) {
        if (!handler)
            return;
        listeners = std::make_shared<detail::CodeListeners>(this);
    }
    listeners->jit = handler ? Optional<JitCodeEventHandler>(handler) : std::nullopt;
    listeners->jitId = handler ? ++listeners->nextId : 0;
    Escargot::V8Operations::setCodeEventsEnabled(escargotVM(), handler || !listeners->handlers.empty());
    if (handler && (options & kJitCodeEventEnumExisting))
        listeners->notify(listeners->jitId);
}

void detail::CodeListeners::notifyJit(const Escargot::V8Operations::CodeInfo& info, uint64_t id, bool replay)
{
    using Ops = Escargot::V8Operations;
    auto callback = jit.value();
    JitCodeEvent event{};
    event.code_type = JitCodeEvent::BYTE_CODE;
    event.code_start = reinterpret_cast<void*>(info.address);
    event.code_len = info.size;
    event.isolate = isolate;
    // Only a bytecode listener needs the instruction-to-source map. Do
    // not build one for regular CodeEventHandler notifications or replay.
    if (!replay) {
        auto positions = Ops::byteCodePositions(info.byteCode);
        if (!positions.empty()) {
            event.type = JitCodeEvent::CODE_START_LINE_INFO_RECORDING;
            callback(&event);
            for (const auto& position : positions) {
                if (id != jitId)
                    return;
                event.type = JitCodeEvent::CODE_ADD_LINE_POS_INFO;
                event.line_info = { position.first, position.second, JitCodeEvent::POSITION };
                callback(&event);
            }
            if (id != jitId)
                return;
            event.type = JitCodeEvent::CODE_END_LINE_INFO_RECORDING;
            callback(&event);
            event.user_data = nullptr;
        }
    }
    if (id != jitId)
        return;
    std::string name = info.kind == Ops::CodeInfo::Function ? "JS:~"
        : info.kind == Ops::CodeInfo::Eval                  ? "Eval:~"
                                                            : "Script:~";
    if (replay && info.kind != Ops::CodeInfo::Function) {
        name += " " + info.name;
    } else {
        name += info.name + " " + info.script + ":" + std::to_string(info.line) + ":" + std::to_string(info.column);
    }
    event.type = JitCodeEvent::CODE_ADDED;
    event.script = isolate->makeLocal<UnboundScript>(info.source);
    event.name = { name.data(), name.size() };
    callback(&event);
}

void Isolate::dispatchCodeEvents()
{
    if (auto listeners = codeListeners())
        listeners->notify();
}

EmbedderStateScope::EmbedderStateScope(Isolate* isolate, Local<Context> context, EmbedderStateTag tag)
    : m_profiles(detail::CpuProfiles::get(isolate))
    , m_context(context)
    , m_tag(tag)
    , m_previous(m_profiles.scope)
{
    m_profiles.scope = this;
}

EmbedderStateScope::~EmbedderStateScope()
{
    m_profiles.scope = m_previous;
}

CpuProfilingOptions::CpuProfilingOptions(CpuProfilingMode mode, unsigned maxSamples, int interval, MaybeLocal<Context> filter)
    : m_mode(mode)
    , m_maxSamples(maxSamples)
    , m_interval(interval)
{
    Local<Context> context;
    if (filter.ToLocal(&context))
        m_filter.Reset(context->GetIsolate(), context);
}

CpuProfiler* CpuProfiler::New(Isolate* isolate, CpuProfilingNamingMode naming, CpuProfilingLoggingMode logging)
{
    auto* profiler = new CpuProfiler(isolate, naming, logging);
    detail::CpuProfiles::get(isolate).clients.push_back(profiler);
    return profiler;
}

CpuProfiler::CpuProfiler(Isolate* isolate, CpuProfilingNamingMode naming, CpuProfilingLoggingMode logging)
    : m_isolate(isolate)
    , m_naming(naming)
    , m_logging(logging)
{
}

void CpuProfiler::Dispose()
{
    auto& profiles = detail::CpuProfiles::get(m_isolate);
    auto& clients = profiles.clients;
    clients.erase(std::find(clients.begin(), clients.end(), this));
    profiles.schedule();
    delete this;
}

bool CpuProfiler::recording() const
{
    return std::any_of(m_profiles.begin(), m_profiles.end(), [](auto& profile) { return !profile->m_end; });
}

void CpuProfiler::SetSamplingInterval(int us)
{
    if (us > 0 && !recording())
        m_interval = us;
}

void CpuProfiler::SetUsePreciseSampling(bool precise)
{
    if (!recording())
        m_precise = precise;
}

void CpuProfiler::UseDetailedSourcePositionsForProfiling(Isolate* isolate)
{
    // New adapter contexts already enable V8 source positions.
    auto context = isolate->GetCurrentContext();
    if (!context.IsEmpty())
        Escargot::V8Operations::useV8SourcePositions(context->escargotContext());
}

CpuProfile::CpuProfile(CpuProfiler* profiler, ProfilerId id, std::string title, CpuProfilingOptions options,
                       std::unique_ptr<DiscardedSamplesDelegate> delegate)
    : m_profiler(profiler)
    , m_id(id)
    , m_title(std::move(title))
    , m_options(std::move(options))
    , m_delegate(std::move(delegate))
    , m_start(nowMicros())
{
    int base = profiler->m_interval;
    m_interval = std::max(1, m_options.sampling_interval_us() / base) * base;
    m_nextSample = m_start + m_interval;
    m_nodes.emplace_back(new CpuProfileNode(profiler->m_isolate, 1, {}));
    m_nodes.front()->m_name = "(root)";
}

CpuProfilingResult CpuProfiler::Start(CpuProfilingOptions options, std::unique_ptr<DiscardedSamplesDelegate> delegate)
{
    return Start({}, std::move(options), std::move(delegate));
}

CpuProfilingResult CpuProfiler::Start(Local<String> title, CpuProfilingOptions options, std::unique_ptr<DiscardedSamplesDelegate> delegate)
{
    std::string name = stringValue(title);
    size_t active = 0;
    for (auto& profile : m_profiles) {
        if (profile->m_end)
            continue;
        if (!name.empty() && profile->m_title == name)
            return { profile->m_id, CpuProfilingStatus::kAlreadyStarted };
        ++active;
    }
    constexpr size_t maxSimultaneousProfiles = 100;
    if (active >= maxSimultaneousProfiles)
        return { 0, CpuProfilingStatus::kErrorTooManyProfilers };
    static std::atomic<ProfilerId> nextId{ 1 };
    auto id = nextId.fetch_add(1, std::memory_order_relaxed);
    if (delegate)
        delegate->m_id = id;
    m_profiles.emplace_back(new CpuProfile(this, id, std::move(name), std::move(options), std::move(delegate)));
    detail::CpuProfiles::get(m_isolate).schedule();
    sampleBoundary(m_profiles.back().get());
    return { id, CpuProfilingStatus::kStarted };
}

CpuProfilingResult CpuProfiler::Start(Local<String> title, CpuProfilingMode mode, bool recordSamples, unsigned maxSamples)
{
    return Start(title, CpuProfilingOptions(mode, recordSamples ? maxSamples : 0));
}

CpuProfilingResult CpuProfiler::Start(Local<String> title, bool recordSamples)
{
    return Start(title, kLeafNodeLineNumbers, recordSamples);
}

CpuProfilingStatus CpuProfiler::StartProfiling(Local<String> title, CpuProfilingOptions options, std::unique_ptr<DiscardedSamplesDelegate> delegate)
{
    return Start(title, std::move(options), std::move(delegate)).status;
}

CpuProfilingStatus CpuProfiler::StartProfiling(Local<String> title, CpuProfilingMode mode, bool recordSamples, unsigned maxSamples)
{
    return Start(title, mode, recordSamples, maxSamples).status;
}

CpuProfilingStatus CpuProfiler::StartProfiling(Local<String> title, bool recordSamples)
{
    return Start(title, recordSamples).status;
}

CpuProfile* CpuProfiler::Stop(ProfilerId id)
{
    for (auto& profile : m_profiles) {
        if (profile->m_id == id && !profile->m_end) {
            sampleBoundary(profile.get());
            profile->m_end = nowMicros();
            detail::CpuProfiles::get(m_isolate).schedule();
            return profile.get();
        }
    }
    return nullptr;
}

CpuProfile* CpuProfiler::StopProfiling(Local<String> title)
{
    auto name = stringValue(title);
    for (auto it = m_profiles.rbegin(); it != m_profiles.rend(); ++it) {
        if (!(*it)->m_end && (name.empty() || name == (*it)->m_title))
            return Stop((*it)->m_id);
    }
    return nullptr;
}

void CpuProfile::Delete()
{
    auto& profiles = m_profiler->m_profiles;
    profiles.erase(std::find_if(profiles.begin(), profiles.end(), [this](auto& profile) { return profile.get() == this; }));
}

Local<String> CpuProfile::GetTitle() const
{
    return localString(m_profiler->m_isolate, m_title);
}

const CpuProfileNode* CpuProfile::GetSample(int index) const
{
    return index >= 0 && index < GetSamplesCount() ? m_samples[index].node : nullptr;
}

int64_t CpuProfile::GetSampleTimestamp(int index) const
{
    return index >= 0 && index < GetSamplesCount() ? m_samples[index].time : 0;
}

StateTag CpuProfile::GetSampleState(int index) const
{
    return index >= 0 && index < GetSamplesCount() ? m_samples[index].state : OTHER;
}

EmbedderStateTag CpuProfile::GetSampleEmbedderState(int index) const
{
    return index >= 0 && index < GetSamplesCount() ? m_samples[index].embedderState : EmbedderStateTag::EMPTY;
}

Local<String> CpuProfileNode::GetFunctionName() const
{
    return localString(m_isolate, m_name);
}

Local<String> CpuProfileNode::GetScriptResourceName() const
{
    return localString(m_isolate, m_resource);
}

bool CpuProfileNode::GetLineTicks(LineTick* entries, unsigned length) const
{
    if (!entries || length < m_ticks.size())
        return false;
    std::copy(m_ticks.begin(), m_ticks.end(), entries);
    return true;
}

const CpuProfileNode* CpuProfileNode::GetChild(int index) const
{
    return index >= 0 && index < GetChildrenCount() ? m_children[index] : nullptr;
}

const std::vector<CpuProfileDeoptInfo>& CpuProfileNode::GetDeoptInfos() const
{
    // The interpreter has no optimized frames to deoptimize.
    static const std::vector<CpuProfileDeoptInfo> empty;
    return empty;
}

void CpuProfile::Serialize(OutputStream* stream, SerializationFormat format) const
{
    if (!stream || format != kJSON)
        return;
    detail::ProfilerStream out(stream);
    detail::ProfileWriter writer(out);
    auto text = [&](const std::string& value) {
        writer.String(value.data(), static_cast<rapidjson::SizeType>(value.size()));
    };
    writer.StartObject();
    writer.Key("nodes");
    writer.StartArray();
    for (const auto& node : m_nodes) {
        if (out.aborted)
            return;
        writer.StartObject();
        writer.Key("id");
        writer.Uint(node->m_id);
        writer.Key("hitCount");
        writer.Uint(node->m_hits);
        writer.Key("callFrame");
        writer.StartObject();
        writer.Key("functionName");
        text(node->m_name);
        writer.Key("lineNumber");
        writer.Int(node->m_line - 1);
        writer.Key("columnNumber");
        writer.Int(node->m_column - 1);
        writer.Key("scriptId");
        writer.Int(node->m_scriptId);
        writer.Key("url");
        text(node->m_resource);
        writer.EndObject();
        if (!node->m_children.empty()) {
            writer.Key("children");
            writer.StartArray();
            for (auto* child : node->m_children)
                writer.Uint(child->m_id);
            writer.EndArray();
        }
        if (!node->m_ticks.empty()) {
            writer.Key("positionTicks");
            writer.StartArray();
            for (const auto& tick : node->m_ticks) {
                writer.StartObject();
                writer.Key("line");
                writer.Int(tick.line);
                writer.Key("ticks");
                writer.Uint(tick.hit_count);
                writer.EndObject();
            }
            writer.EndArray();
        }
        writer.EndObject();
    }
    writer.EndArray();
    writer.Key("startTime");
    writer.Int64(m_start);
    writer.Key("endTime");
    writer.Int64(m_end);
    writer.Key("samples");
    writer.StartArray();
    for (const auto& sample : m_samples) {
        if (out.aborted)
            return;
        writer.Uint(sample.node->m_id);
    }
    writer.EndArray();
    writer.Key("timeDeltas");
    writer.StartArray();
    int64_t last = m_start;
    for (const auto& sample : m_samples) {
        if (out.aborted)
            return;
        writer.Int64(sample.time - last);
        last = sample.time;
    }
    writer.EndArray();
    writer.EndObject();
    out.Flush();
    if (!out.aborted)
        stream->EndOfStream();
}

} // namespace v8
