/*
 * MafiaHub source-available license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE.txt file in the source repository for information regarding licensing.
 */

#include "registry.h"

#include <nlohmann/json-schema.hpp>

#include <exception>
#include <utility>

namespace Framework::Devtools {
    namespace {
        nlohmann::json Failure(std::string message) {
            return {{"ok", false}, {"error", std::move(message)}};
        }

        // Every violation, as "<json pointer>: <message>", so an agent can correct them all at once.
        class ViolationCollector final: public nlohmann::json_schema::basic_error_handler {
          public:
            void error(const nlohmann::json::json_pointer &pointer, const nlohmann::json &instance, const std::string &message) override {
                basic_error_handler::error(pointer, instance, message);
                const std::string where = pointer.to_string();
                _text += (_text.empty() ? "" : "; ") + (where.empty() ? std::string("/") : where) + ": " + message;
            }
            const std::string &Text() const {
                return _text;
            }

          private:
            std::string _text;
        };

        nlohmann::json Run(const Command &command, const nlohmann::json &params) {
            try {
                return {{"ok", true}, {"result", command.handler(params)}};
            }
            catch (const CommandError &error) {
                return Failure(error.what());
            }
            catch (const std::exception &error) {
                return Failure(std::string("internal error: ") + error.what());
            }
            catch (...) {
                return Failure("internal error: unknown exception");
            }
        }
    } // namespace

    bool Ticket::Cancel() const {
        State expected = State::Pending;
        return _state && _state->compare_exchange_strong(expected, State::Cancelled);
    }

    Registry::Registry() = default;

    Registry::~Registry() {
        Close();
    }

    void Registry::Add(Command command) {
        auto validator = std::make_shared<nlohmann::json_schema::json_validator>();
        try {
            validator->set_root_schema(command.paramsSchema);
        }
        catch (const std::exception &error) {
            throw std::invalid_argument("devtools command '" + command.name + "' has an invalid paramsSchema: " + error.what());
        }
        std::string name = command.name;
        const std::lock_guard lock(_commandsMutex);
        if (!_commands.try_emplace(name, Entry {std::make_shared<const Command>(std::move(command)), std::move(validator)}).second) {
            throw std::invalid_argument("devtools command '" + name + "' is already registered");
        }
    }

    std::vector<std::shared_ptr<const Command>> Registry::List() const {
        const std::lock_guard lock(_commandsMutex);
        std::vector<std::shared_ptr<const Command>> commands;
        commands.reserve(_commands.size());
        for (const auto &[name, entry] : _commands) {
            commands.push_back(entry.command);
        }
        return commands;
    }

    std::deque<Registry::Pending> &Registry::QueueOf(Affinity affinity) {
        return affinity == Affinity::Script ? _scriptQueue : _tickQueue;
    }

    Ticket Registry::Submit(std::string_view name, nlohmann::json params) {
        std::promise<nlohmann::json> promise;
        Ticket ticket;
        ticket.result      = promise.get_future();
        ticket._state      = std::make_shared<std::atomic<Ticket::State>>(Ticket::State::Started);
        const auto refused = [&](std::string message) {
            promise.set_value(Failure(std::move(message)));
            return std::move(ticket);
        };

        Entry entry;
        {
            const std::lock_guard lock(_commandsMutex);
            const auto it = _commands.find(name);
            if (it == _commands.end()) {
                return refused("unknown command: " + std::string(name));
            }
            entry = it->second;
        }

        ViolationCollector violations;
        try {
            entry.validator->validate(params, violations);
        }
        catch (const std::exception &error) {
            return refused(std::string("invalid params: ") + error.what());
        }
        if (violations) {
            return refused("invalid params: " + violations.Text());
        }

        std::unique_lock lock(_queuesMutex);
        if (_closed) {
            return refused("the process is shutting down");
        }
        if (entry.command->affinity == Affinity::Any) {
            lock.unlock();
            promise.set_value(Run(*entry.command, params));
            return ticket;
        }
        std::deque<Pending> &queue = QueueOf(entry.command->affinity);
        if (queue.size() >= kMaxPending) {
            // Those whose caller gave up waiting are nobody's any more.
            std::erase_if(queue, [](const Pending &pending) {
                return pending.state->load() == Ticket::State::Cancelled;
            });
            if (queue.size() >= kMaxPending) {
                return refused("busy: too many commands are waiting");
            }
        }
        ticket._state->store(Ticket::State::Pending);
        queue.push_back({std::move(entry.command), std::move(params), std::move(promise), ticket._state});
        return ticket;
    }

    void Registry::Service(Affinity affinity) {
        std::deque<Pending> batch;
        {
            const std::lock_guard lock(_queuesMutex);
            batch.swap(QueueOf(affinity));
        }
        for (Pending &pending : batch) {
            Ticket::State expected = Ticket::State::Pending;
            if (pending.state->compare_exchange_strong(expected, Ticket::State::Started)) {
                pending.promise.set_value(Run(*pending.command, pending.params));
            }
        }
    }

    void Registry::Close() {
        std::deque<Pending> abandoned;
        {
            const std::lock_guard lock(_queuesMutex);
            _closed = true;
            abandoned.swap(_tickQueue);
            for (Pending &pending : _scriptQueue) {
                abandoned.push_back(std::move(pending));
            }
            _scriptQueue.clear();
        }
        for (Pending &pending : abandoned) {
            Ticket::State expected = Ticket::State::Pending;
            if (pending.state->compare_exchange_strong(expected, Ticket::State::Started)) {
                pending.promise.set_value(Failure("the process is shutting down"));
            }
        }
    }
} // namespace Framework::Devtools
