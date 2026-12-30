/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "connection_gate.h"

#include "scripting/builtins/pending_connection.h"
#include "scripting/module.h"

#include <logging/logger.h>
#include <networking/network_server.h>
#include <scripting/builtins/events.h>
#include <scripting/engine_scope.h>
#include <scripting/node_engine.h>
#include <scripting/resource/resource_manager.h>

#include <v8pp/convert.hpp>

#include <utility>

namespace Framework::Integrations::Server {
    namespace {
        // What the player reads when a script refused without saying why, or the gate refused for
        // it. Never the script's error text: that is the server's business, not the player's.
        constexpr const char *kRefusedReason       = "The server refused the connection.";
        constexpr const char *kHandlerFailedReason = "The server could not check your connection. Try again later.";
        constexpr const char *kTimedOutReason      = "The server did not answer in time. Try again later.";

        // Cut to at most max bytes without splitting a UTF-8 sequence, so the player is never shown
        // a replacement character where a script wrote an accented letter.
        void TruncateUtf8(std::string &text, std::size_t max) {
            if (text.size() <= max) {
                return;
            }
            std::size_t end = max;
            while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xC0) == 0x80) {
                --end;
            }
            text.resize(end);
        }

        std::string ToText(v8::Isolate *isolate, v8::Local<v8::Context> context, v8::Local<v8::Value> value) {
            v8::TryCatch tryCatch(isolate);
            if (value->IsObject()) {
                v8::Local<v8::Value> stack;
                if (value.As<v8::Object>()->Get(context, v8pp::to_v8(isolate, "stack")).ToLocal(&stack) && stack->IsString()) {
                    return v8pp::from_v8<std::string>(isolate, stack);
                }
            }
            v8::Local<v8::String> text;
            if (!value->ToString(context).ToLocal(&text)) {
                return "<unprintable>";
            }
            return v8pp::from_v8<std::string>(isolate, text);
        }
    } // namespace

    const char *ToString(JoinAbortReason reason) {
        switch (reason) {
        case JoinAbortReason::Left: return "left";
        case JoinAbortReason::Refused: return "refused";
        case JoinAbortReason::Failed: return "failed";
        case JoinAbortReason::TimedOut: return "timedOut";
        case JoinAbortReason::Full: return "full";
        case JoinAbortReason::Disconnected: return "disconnected";
        }
        return "";
    }

    void ConnectionGate::Init(Scripting::ServerScriptingModule *scripting, Framework::Networking::NetworkServer *server, std::chrono::milliseconds timeout) {
        _scripting = scripting;
        _server    = server;
        _timeout   = timeout;
    }

    bool ConnectionGate::Begin(MafiaNet::RakNetGUID guid, uint64_t request, const Framework::Networking::RPC::ClientIdentity &identity, const std::string &address) {
        auto *engine          = _scripting ? _scripting->GetEngine() : nullptr;
        auto *resourceManager = _scripting ? _scripting->GetResourceManager() : nullptr;
        if (!engine || !resourceManager || !engine->IsInitialized()) {
            return false;
        }
        auto &events = resourceManager->GetEvents();
        if (events.GetListenerCount(kEventName) == 0) {
            return false;
        }

        Framework::Scripting::EngineScope scope(engine);
        v8::Isolate *isolate           = scope.Isolate();
        v8::Local<v8::Context> context = scope.Context();

        // In the table before any handler runs: one that calls reject() synchronously has to find it.
        Pending &pending = _pending[guid.g];
        pending.guid     = guid;
        pending.request  = request;
        pending.nickname = identity.name;
        pending.address  = address;
        pending.since    = std::chrono::steady_clock::now();
        pending.deadline = pending.since + _timeout;

        // Before the emit: a handler that answers synchronously logs its answer inside it.
        Logging::GetLogger(FRAMEWORK_INNER_SERVER)->info("Player {} guid {} is waiting on {}", identity.name, guid.g, kEventName);

        const v8::Local<v8::Object> connection = Scripting::Builtins::PendingConnection::Create(isolate, context, guid.g, request, identity, address);
        const v8::Local<v8::Promise> verdict   = events.EmitReserved(isolate, context, kEventName, {connection});

        // Looked up again: nothing a handler can reach inserts into the table, but it is not this
        // function's to assume the reference survived arbitrary script.
        if (const auto it = _pending.find(guid.g); it != _pending.end()) {
            it->second.connection.Reset(isolate, connection);
            it->second.verdict.Reset(isolate, verdict);
        }
        return true;
    }

    bool ConnectionGate::IsPending(uint64_t guid, uint64_t request) const {
        const auto it = _pending.find(guid);
        return it != _pending.end() && (request == 0 || it->second.request == request) && !it->second.refusal.has_value();
    }

    std::vector<ConnectionGate::Waiting> ConnectionGate::List() const {
        const auto now = std::chrono::steady_clock::now();
        std::vector<Waiting> waiting;
        for (const auto &[guid, pending] : _pending) {
            if (!pending.refusal.has_value()) {
                waiting.push_back({guid, pending.nickname, pending.address, pending.status, std::chrono::duration_cast<std::chrono::milliseconds>(now - pending.since), std::chrono::duration_cast<std::chrono::milliseconds>(pending.deadline - now)});
            }
        }
        return waiting;
    }

    size_t ConnectionGate::WaitingCount() const {
        size_t waiting = 0;
        for (const auto &[guid, pending] : _pending) {
            waiting += !pending.refusal.has_value();
        }
        return waiting;
    }

    void ConnectionGate::Refuse(uint64_t guid, std::string reason, uint64_t request) {
        if (!IsPending(guid, request)) {
            return;
        }
        const auto it = _pending.find(guid);
        TruncateUtf8(reason, kMaxReasonLength);
        it->second.refusal = reason.empty() ? std::string(kRefusedReason) : std::move(reason);
    }

    bool ConnectionGate::SendStatus(uint64_t guid, std::string message, uint64_t request) {
        if (!IsPending(guid, request) || !_server) {
            return false;
        }
        const auto it = _pending.find(guid);
        // The client gave up, and Drop() is on its way: the line is not for the request it made since.
        if (_server->GetSessionRequest(it->second.guid) != it->second.request) {
            return false;
        }
        TruncateUtf8(message, kMaxStatusLength);

        // MafiaNet restarts its own session timer on both ends with this; the gate restarts its own:
        // a script still talking to the player is still working on them.
        _server->SendSessionStatus(it->second.guid, message);
        it->second.deadline = std::chrono::steady_clock::now() + _timeout;
        it->second.status   = std::move(message);
        return true;
    }

    void ConnectionGate::Drop(uint64_t guid) {
        const auto it = _pending.find(guid);
        if (it == _pending.end()) {
            Abort(guid, JoinAbortReason::Left);
            return;
        }

        auto *engine = _scripting ? _scripting->GetEngine() : nullptr;
        if (engine && engine->IsInitialized() && _scripting->GetResourceManager()) {
            v8::Isolate *isolate = engine->GetIsolate();
            v8::Locker locker(isolate);
            v8::Isolate::Scope isolateScope(isolate);
            v8::HandleScope handleScope(isolate);
            if (!it->second.verdict.IsEmpty()) {
                _scripting->GetResourceManager()->GetEvents().CancelPendingEmission(isolate, it->second.verdict.Get(isolate));
            }
            it->second.verdict.Reset();
            _decided.insert_or_assign(guid, std::move(it->second.connection));
        }

        Logging::GetLogger(FRAMEWORK_INNER_SERVER)->info("Player {} guid {} left while waiting on {}", it->second.nickname, guid, kEventName);
        _pending.erase(it);
        Abort(guid, JoinAbortReason::Left);
    }

    void ConnectionGate::Abort(uint64_t guid, JoinAbortReason reason) {
        const auto it = _decided.find(guid);
        if (it == _decided.end()) {
            return;
        }
        auto *engine          = _scripting ? _scripting->GetEngine() : nullptr;
        auto *resourceManager = _scripting ? _scripting->GetResourceManager() : nullptr;
        if (!engine || !resourceManager || !engine->IsInitialized()) {
            return;
        }

        Framework::Scripting::EngineScope scope(engine);
        v8::Isolate *isolate = scope.Isolate();
        // Out of the table before any handler runs, so the request is reported once.
        const v8::Local<v8::Object> connection = it->second.Get(isolate);
        _decided.erase(it);

        auto &events = resourceManager->GetEvents();
        if (events.GetListenerCount(kAbortedEventName) == 0) {
            return;
        }
        // Nothing waits on the handlers; the event system logs the ones that fail.
        static_cast<void>(events.EmitReserved(isolate, scope.Context(), kAbortedEventName, {connection, v8pp::to_v8(isolate, ToString(reason))}));
    }

    void ConnectionGate::Joined(uint64_t guid) {
        const auto it = _decided.find(guid);
        if (it == _decided.end()) {
            return;
        }
        auto *engine = _scripting ? _scripting->GetEngine() : nullptr;
        if (!engine || !engine->IsInitialized()) {
            return;
        }
        Framework::Scripting::EngineScope scope(engine);
        _decided.erase(it);
    }

    void ConnectionGate::Collect(std::vector<AdmissionDecision> &out) {
        if (_pending.empty()) {
            return;
        }
        auto *engine          = _scripting ? _scripting->GetEngine() : nullptr;
        auto *resourceManager = _scripting ? _scripting->GetResourceManager() : nullptr;
        if (!engine || !resourceManager || !engine->IsInitialized()) {
            return;
        }

        Framework::Scripting::EngineScope scope(engine);
        v8::Isolate *isolate           = scope.Isolate();
        v8::Local<v8::Context> context = scope.Context();

        const auto now = std::chrono::steady_clock::now();
        for (auto it = _pending.begin(); it != _pending.end();) {
            Pending &pending                      = it->second;
            const v8::Local<v8::Promise> verdict  = pending.verdict.Get(isolate);
            const v8::Promise::PromiseState state = verdict.IsEmpty() ? v8::Promise::PromiseState::kPending : verdict->State();

            AdmissionDecision decision {pending.guid, pending.request, AdmissionOutcome::Refused, {}};
            if (pending.refusal.has_value()) {
                decision.reason = *pending.refusal;
                Logging::GetLogger(FRAMEWORK_INNER_SERVER)->info("Player {} guid {} refused: {}", pending.nickname, it->first, decision.reason);
            }
            else if (state == v8::Promise::PromiseState::kFulfilled) {
                decision.outcome = AdmissionOutcome::Admitted;
                Logging::GetLogger(FRAMEWORK_INNER_SERVER)->info("Player {} guid {} admitted", pending.nickname, it->first);
            }
            else if (state == v8::Promise::PromiseState::kRejected) {
                decision.outcome = AdmissionOutcome::HandlerFailed;
                decision.reason  = kHandlerFailedReason;
                Logging::GetLogger(FRAMEWORK_INNER_SERVER)->error("Player {} guid {} refused: a {} handler failed:\n{}", pending.nickname, it->first, kEventName, DescribeRejection(isolate, context, verdict->Result()));
            }
            else if (now >= pending.deadline) {
                decision.outcome = AdmissionOutcome::TimedOut;
                decision.reason  = kTimedOutReason;
                Logging::GetLogger(FRAMEWORK_INNER_SERVER)->warn("Player {} guid {} refused: {} handlers did not settle within {} ms", pending.nickname, it->first, kEventName, _timeout.count());
            }
            else {
                ++it;
                continue;
            }

            // Handlers still running for a decided connection are left to finish; only the
            // native resolver waiting on them is released.
            if (state == v8::Promise::PromiseState::kPending && !verdict.IsEmpty()) {
                resourceManager->GetEvents().CancelPendingEmission(isolate, verdict);
            }
            pending.verdict.Reset();
            _decided.insert_or_assign(it->first, std::move(pending.connection));
            out.push_back(std::move(decision));
            it = _pending.erase(it);
        }
    }

    void ConnectionGate::Shutdown() {
        auto *engine = _scripting ? _scripting->GetEngine() : nullptr;
        if ((!_pending.empty() || !_decided.empty()) && engine && engine->IsInitialized()) {
            v8::Isolate *isolate = engine->GetIsolate();
            v8::Locker locker(isolate);
            v8::Isolate::Scope isolateScope(isolate);
            for (auto &[guid, pending] : _pending) {
                pending.verdict.Reset();
                pending.connection.Reset();
            }
            for (auto &[guid, connection] : _decided) {
                connection.Reset();
            }
        }
        _pending.clear();
        _decided.clear();
    }

    std::string ConnectionGate::DescribeRejection(v8::Isolate *isolate, v8::Local<v8::Context> context, v8::Local<v8::Value> reason) {
        // The emission rejects with an AggregateError over every handler that failed; its own
        // message says nothing, the entries do.
        if (reason->IsObject()) {
            v8::TryCatch tryCatch(isolate);
            v8::Local<v8::Value> errors;
            if (reason.As<v8::Object>()->Get(context, v8pp::to_v8(isolate, "errors")).ToLocal(&errors) && errors->IsArray()) {
                const v8::Local<v8::Array> list = errors.As<v8::Array>();
                std::string text;
                for (uint32_t i = 0; i < list->Length(); ++i) {
                    v8::Local<v8::Value> entry;
                    if (!list->Get(context, i).ToLocal(&entry)) {
                        continue;
                    }
                    if (!text.empty()) {
                        text += '\n';
                    }
                    text += ToText(isolate, context, entry);
                }
                if (!text.empty()) {
                    return text;
                }
            }
        }
        return ToText(isolate, context, reason);
    }
} // namespace Framework::Integrations::Server
