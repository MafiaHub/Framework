/*
 * MafiaHub source-available license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE.txt file in the source repository for information regarding licensing.
 */

#pragma once

#include <nlohmann/json.hpp>

#include <atomic>
#include <cstddef>
#include <deque>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace nlohmann::json_schema {
    class json_validator;
} // namespace nlohmann::json_schema

namespace Framework::Devtools {
    // Where a command's handler runs. Any: at once, on the thread that asked (the devtools server's own), so
    // it may only touch what guards itself. Tick and Script: at that thread's next Registry::Service.
    enum class Affinity {
        Any,
        Tick,
        Script
    };

    // Reads: calling it changes nothing an agent could observe later. An agent's client may run those without
    // asking its user, so when in doubt a command Changes.
    enum class Effect {
        Changes,
        Reads
    };

    // Thrown by a handler for an error the caller can act on: its text is the whole answer.
    class CommandError final: public std::runtime_error {
      public:
        using std::runtime_error::runtime_error;
    };

    struct Command {
        std::string name;            // "group.verb"
        std::string description;     // read by the agent: what it answers, units, limits
        nlohmann::json paramsSchema; // JSON Schema draft-07 of the parameters, an object
        Affinity affinity = Affinity::Tick;
        Effect effect     = Effect::Changes;
        std::function<nlohmann::json(const nlohmann::json &params)> handler;
    };

    // A submitted command. The result is {ok: true, result} or {ok: false, error}.
    class Ticket final {
      public:
        std::future<nlohmann::json> result;

        // True when the command had not started and now never will; false when it is running or done.
        bool Cancel() const;

      private:
        friend class Registry;
        enum class State {
            Pending,
            Started,
            Cancelled
        };
        std::shared_ptr<std::atomic<State>> _state;
    };

    // The commands of this process, and the queues that carry a call to the thread it must run on. Every
    // method may be called from any thread.
    class Registry final {
      public:
        static constexpr size_t kMaxPending = 256; // per queue

        Registry();
        ~Registry();
        Registry(const Registry &)            = delete;
        Registry &operator=(const Registry &) = delete;

        // Throws std::invalid_argument for a name already taken or a schema that is not one.
        void Add(Command command);
        std::vector<std::shared_ptr<const Command>> List() const;

        // Checks the parameters against the command's schema and runs it (Affinity::Any) or queues it.
        Ticket Submit(std::string_view name, nlohmann::json params);

        // Runs what was queued for `affinity`, on the thread that is that affinity's.
        void Service(Affinity affinity);

        // Fails what is queued and every later Submit, so nobody waits for a thread that no longer services.
        void Close();

      private:
        struct Entry {
            std::shared_ptr<const Command> command;
            std::shared_ptr<const nlohmann::json_schema::json_validator> validator;
        };
        struct Pending {
            std::shared_ptr<const Command> command;
            nlohmann::json params;
            std::promise<nlohmann::json> promise;
            std::shared_ptr<std::atomic<Ticket::State>> state;
        };

        std::deque<Pending> &QueueOf(Affinity affinity);

        mutable std::mutex _commandsMutex;
        std::map<std::string, Entry, std::less<>> _commands;

        std::mutex _queuesMutex;
        bool _closed = false;
        std::deque<Pending> _tickQueue;
        std::deque<Pending> _scriptQueue;
    };
} // namespace Framework::Devtools
