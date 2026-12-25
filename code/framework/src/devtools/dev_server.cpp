/*
 * MafiaHub source-available license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE.txt file in the source repository for information regarding licensing.
 */

#include "dev_server.h"

#include "devtools_log.h"
#include "registry.h"
#include "text.h"

#include <utils/crypto.h>

#include <httplib.h>

#include <algorithm>
#include <array>
#include <future>
#include <utility>

namespace Framework::Devtools {
    namespace {
        // The longest: script.eval's code, or the arguments of a script.emit.
        constexpr size_t kMaxRequestBytes = 1'048'576;

        void Reply(httplib::Response &response, int status, const nlohmann::json &body) {
            response.status = status;
            response.set_content(ToText(body), "application/json");
        }

        const char *NameOf(Affinity affinity) {
            switch (affinity) {
            case Affinity::Any: return "any";
            case Affinity::Tick: return "tick";
            case Affinity::Script: return "script";
            }
            return "tick";
        }
    } // namespace

    int FreeLocalPort() {
        httplib::Server probe;
        const int port = probe.bind_to_any_port("127.0.0.1");
        probe.stop();
        return std::max(port, 0);
    }

    DevServer::DevServer(Registry &registry, std::string role, std::string name): _registry(registry) {
        _info.role = std::move(role);
        _info.name = std::move(name);
    }

    DevServer::~DevServer() {
        Stop();
    }

    bool DevServer::Start() {
        if (_server) {
            return true;
        }
        std::array<uint8_t, 32> secret {};
        if (!Utils::Crypto::RandomBytes(secret.data(), secret.size())) {
            Log()->error("Cannot draw a token; devtools stay off");
            return false;
        }
        _info.token = Utils::Crypto::ToHex(secret.data(), secret.size());

        auto server = std::make_unique<httplib::Server>();
        server->set_payload_max_length(kMaxRequestBytes);
        // In place of httplib's own, which let another program listen on the same port and be sent the token.
        server->set_socket_options([]([[maybe_unused]] socket_t socket) {
#ifdef _WIN32
            httplib::set_socket_opt(socket, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, 1);
#endif
        });
        server->set_pre_routing_handler([this](const httplib::Request &request, httplib::Response &response) {
            if (!Utils::Crypto::ConstantTimeEquals(request.get_header_value("X-Fw-Token"), _info.token)) {
                Reply(response, 401, {{"ok", false}, {"error", "unauthorized"}});
                return httplib::Server::HandlerResponse::Handled;
            }
            return httplib::Server::HandlerResponse::Unhandled;
        });
        server->Get("/commands", [this](const httplib::Request &, httplib::Response &response) {
            nlohmann::json commands = nlohmann::json::array();
            for (const auto &command : _registry.List()) {
                commands.push_back({{"name", command->name}, {"description", command->description}, {"paramsSchema", command->paramsSchema}, {"affinity", NameOf(command->affinity)}, {"effect", command->effect == Effect::Reads ? "reads" : "changes"}});
            }
            Reply(response, 200, commands);
        });
        server->Post("/call", [this](const httplib::Request &request, httplib::Response &response) {
            nlohmann::json body = nlohmann::json::parse(request.body, nullptr, false);
            if (!body.is_object() || !body.contains("name") || !body["name"].is_string()) {
                Reply(response, 400, {{"ok", false}, {"error", "malformed request body; expected {name, params}"}});
                return;
            }
            Ticket ticket = _registry.Submit(body["name"].get<std::string>(), body.value("params", nlohmann::json::object()));
            if (ticket.result.wait_for(std::chrono::milliseconds(_callTimeoutMs.load())) != std::future_status::ready && ticket.Cancel()) {
                Reply(response, 200, {{"ok", false}, {"error", "timeout: the thread this command runs on did not take it, and it will not run"}});
                return;
            }
            Reply(response, 200, ticket.result.get());
        });

        const int port = server->bind_to_any_port("127.0.0.1");
        if (port <= 0) {
            Log()->error("Cannot listen on 127.0.0.1; devtools stay off");
            return false;
        }
        _info.port = static_cast<uint16_t>(port);
        _server    = std::move(server);
        _thread    = std::thread([this] {
            _server->listen_after_bind();
        });
        _server->wait_until_ready();
        if (!_file.Write(_info)) {
            Stop();
            return false;
        }
        Log()->warn("Devtools are on: this user's processes can inspect and change this one, and run code in it (127.0.0.1:{}, '{}')", _info.port, _file.Path().string());
        return true;
    }

    void DevServer::Stop() {
        if (!_server) {
            return;
        }
        _file.Remove();
        _server->stop();
        _thread.join();
        _server.reset();
    }
} // namespace Framework::Devtools
