/*
 * MafiaHub source-available license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE.txt file in the source repository for information regarding licensing.
 */

#pragma once

#include "../free_port.h"
#include "webserver_main_thread_ut.h"

#include "integrations/server/devtools/server_commands.h"
#include "integrations/server/instance.h"
#include "integrations/shared/rpc/emit_script_event.h"
#include "networking/account_key.h"
#include "networking/network_client.h"
#include "networking/network_server.h"
#include "networking/replication/client_entities.h"
#include "networking/replication/entity_registry.h"
#include "networking/replication/state_bag.h"
#include "networking/replication/world.h"
#include "networking/rpc/chat_message.h"
#include "networking/rpc/client_identity.h"
#include "networking/rpc/client_join.h"
#include "networking/rpc/client_spawn_ready.h"
#include "networking/rpc/rpc_identifier.h"
#include "networking/rpc/server_resources.h"
#include "networking/rpc/server_spawn_ready.h"
#include "scripting/builtins/entity.h"
#include "scripting/builtins/player.h"
#include "scripting/engine_scope.h"
#include "scripting/node_engine.h"
#include "scripting/resource/resource_manager.h"

#include <httplib.h>
#include <mafianet/bit_stream.h>
#include <mafianet/get_time.h>
#include <v8pp/convert.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <random>
#include <string>
#include <thread>
#include <utility>
#include <vector>

// Whole servers once more, with a client on loopback: what arrives from the wire is handled on the packet thread,
// beside the tick this thread runs and the scripts on theirs.
namespace ServerPacketThreadTest {
    using Clock = std::chrono::steady_clock;

    // Written by the client that owns the avatar, and comes back up to the server.
    struct Counter {
        uint32_t value = 0;
    };
    // Written by the server every tick, so every pass has something to send.
    struct Spin {
        uint32_t value = 0;
    };

    // A player's avatar, owned by its client.
    struct Avatar final {
        static constexpr const char *kTypeName = "Test::PacketThread::Avatar";
        static void RegisterComponents(flecs::world &world) {
            world.component<Counter>().set(MafiaNet::ecs::Replicate {MafiaNet::ecs::Audience::All, MafiaNet::ecs::Writer::Owner}).set(MafiaNet::ecs::Codec::Bytes<Counter>());
        }
        static void Init(flecs::entity entity) {
            entity.set<Counter>({});
        }
    };

    // Something the server keeps changing.
    struct Prop final {
        static constexpr const char *kTypeName = "Test::PacketThread::Prop";
        static void RegisterComponents(flecs::world &world) {
            world.component<Spin>().set(MafiaNet::ecs::Replicate {}).set(MafiaNet::ecs::Codec::Bytes<Spin>());
        }
        static void Init(flecs::entity entity) {
            entity.set<Spin>({});
        }
    };

    struct Value {
        uint32_t value = 0;
        void Serialize(MafiaNet::BitStream *bs, bool write) {
            bs->Serialize(write, value);
        }
    };
    // Recorded with the thread that handled it.
    struct Note: Value {
        static constexpr auto kIdentifier = FW_RPC_IDENTIFIER("Test::PacketThread::Note");
    };
    // Sleeps for `value` milliseconds.
    struct Slow: Value {
        static constexpr auto kIdentifier = FW_RPC_IDENTIFIER("Test::PacketThread::Slow");
    };
    struct Ping: Value {
        static constexpr auto kIdentifier = FW_RPC_IDENTIFIER("Test::PacketThread::Ping");
    };
    struct Pong: Value {
        static constexpr auto kIdentifier = FW_RPC_IDENTIFIER("Test::PacketThread::Pong");
    };
    // Raises a script event while it holds the sender's avatar.
    struct Hold: Value {
        static constexpr auto kIdentifier = FW_RPC_IDENTIFIER("Test::PacketThread::Hold");
    };
    // Keeps the packet thread until the test lets it go.
    struct Block: Value {
        static constexpr auto kIdentifier = FW_RPC_IDENTIFIER("Test::PacketThread::Block");
    };
    // Writes `value` into the sender's state bag, under a handle.
    struct Mood: Value {
        static constexpr auto kIdentifier = FW_RPC_IDENTIFIER("Test::PacketThread::Mood");
    };
    // Reports what the handler is given for its sender.
    struct Who: Value {
        static constexpr auto kIdentifier = FW_RPC_IDENTIFIER("Test::PacketThread::Who");
    };

    struct Server final: Framework::Integrations::Server::Instance {
        std::filesystem::path root;
        int32_t port = 0;
        bool started = false;

        // --- The tick thread's own (the test's thread) ---
        double longestGapMs = 0.0;
        Clock::time_point lastTick {};
        int ticks      = 0;
        int spawnProps = 0;
        bool spinProps = false;
        // Set before Start: poses travel as transform batches, as a game that opted in sends them.
        // Set before a join: the avatar is made while this resource's script is, as far as the scripting side says,
        // the one running.
        std::atomic<bool> claimForDemo {false};
        // Set before Start: InstanceOptions::devtools.
        bool devtools = false;
        // Set before Start: InstanceOptions::devtoolsFactory.
        decltype(Framework::Integrations::Server::InstanceOptions::devtoolsFactory) devtoolsFactory = Framework::Integrations::Server::CreateDevtools;
        // Set before Start: further resources, by name, with their server script.
        std::map<std::string, std::string> otherScripts;
        // Set before Start: InstanceOptions::assetPakPolicy.
        std::shared_ptr<const Framework::Utils::StreamedAssets::Policy> assetPakPolicy;
        // Set before Start: the resource also has this client script.
        std::string clientScript;
        // Set before Start to replace the script-event limits: rate, burst.
        double eventLimits[2] = {-1.0, -1.0};
        // Set before Start to replace the byte limit on script events: rate, burst.
        double eventByteLimits[2] = {-1.0, -1.0};
        // Set before Start to replace the limit on every message a client sends: rate, burst, flood rate.
        std::optional<std::array<uint32_t, 3>> messageLimits;
        // Connection requests one address may make at once; high, since every test client shares one.
        double attemptBurst = 1000.0;
        // Set before Start: InstanceOptions::maxPlayersHardCap.
        int32_t maxPlayersHardCap = 0;
        // Set before Start: InstanceOptions::pendingConnections, when not 0.
        int32_t pendingConnections = 0;
        // Client script events that got past the limit to where scripts handle them.
        std::atomic<int> clientEvents {0};
        // The payload size of the last of them.
        std::atomic<size_t> clientEventBytes {0};

        void OnClientEvent(uint64_t, const std::string &, const std::string &payloadJson) override {
            clientEventBytes = payloadJson.size();
            ++clientEvents;
        }

        // --- Written by handlers, on the packet thread ---
        std::mutex mutex;
        std::vector<uint32_t> notes;
        std::vector<std::thread::id> noteThreads;
        std::atomic<int> slowStarted {0};
        std::atomic<int> slowDone {0};
        std::atomic<int> connects {0};
        std::atomic<int> disconnects {0};
        // What OnPlayerDisconnect saw of the player leaving: its avatar, and whether it was still there.
        std::atomic<uint64_t> leftAvatar {0};
        std::atomic<bool> leftAvatarAlive {false};
        std::atomic<bool> leftIdentityKnown {false};
        std::atomic<int> leftOnScripts {0};
        // Where OnPlayerConnect and OnPlayerDisconnect ran.
        std::vector<std::thread::id> joinThreads;
        std::vector<std::thread::id> leftThreads;
        std::atomic<int> holds {0};
        std::atomic<int> ranOnScripts {0};
        // Where a script's native call (noteThread) ran, and how long the handler that wrote a state bag took.
        std::vector<std::thread::id> scriptCallThreads;
        std::atomic<double> moodHandlerMs {-1.0};
        std::atomic<bool> heldAvatar {false};
        std::atomic<bool> blocked {false};
        std::atomic<bool> release {false};
        std::atomic<int> whos {0};
        std::atomic<uint64_t> whoAvatar {~0ull};
        std::atomic<bool> whoHandleEmpty {false};
        // The avatar the test destroyed under the queued packet, for its handler to ask for.
        std::atomic<uint64_t> goneAvatar {0};

        Framework::Networking::NetworkServer *Net() const {
            return GetNetworkingEngine()->GetNetworkServer();
        }
        Framework::Networking::Replication::ReplicationManager *Replication() const {
            return Net()->GetReplicationManager();
        }

        // Before the packet thread starts, as a mod registers its own.
        void PostInit() override {
            auto *net = Net();
            net->RegisterRPC<Note>([this](const Note &note, Framework::Networking::Sender, Framework::Networking::Replication::World &) {
                const std::lock_guard guard(mutex);
                notes.push_back(note.value);
                noteThreads.push_back(std::this_thread::get_id());
            });
            net->RegisterRPC<Slow>([this](const Slow &slow, Framework::Networking::Sender, Framework::Networking::Replication::World &) {
                ++slowStarted;
                std::this_thread::sleep_for(std::chrono::milliseconds(slow.value));
                ++slowDone;
            });
            net->RegisterRPC<Ping>([](const Ping &ping, Framework::Networking::Sender sender, Framework::Networking::Replication::World &) {
                Pong pong;
                pong.value = ping.value;
                sender.Reply(pong);
            });
            net->RegisterRPC<Hold>([this](const Hold &hold, Framework::Networking::Sender sender, Framework::Networking::Replication::World &world) {
                auto avatar = world.Write<Avatar>(sender.Avatar());
                heldAvatar  = static_cast<bool>(avatar);
                // What a handler must not do, and a mod's "quit" command might: shut the server down from here.
                if (hold.value == 3) {
                    avatar.Reset();
                    Shutdown();
                    ++holds;
                    return;
                }
                // Asking the script thread for something and waiting: only once the handle is let go.
                if (hold.value == 2) {
                    const uint64_t id = avatar.Id();
                    avatar.Reset();
                    RunOnScriptThread([this, id, &world] {
                        // There, the entity is asked for again, which the waiting handler no longer keeps.
                        if (auto again = world.Write<Avatar>(id)) {
                            again.Set(Counter {4242});
                            ++ranOnScripts;
                        }
                    });
                    ++holds;
                    return;
                }
                Framework::Scripting::EngineScope scope(GetScriptingModule()->GetEngine());
                std::vector<v8::Local<v8::Value>> args {v8pp::to_v8(scope.Isolate(), std::string("held"))};
                // With the sender itself as an argument, wrapped for script as a mod's event helpers wrap it.
                if (hold.value == 1 && avatar) {
                    avatar.Modify<Framework::Networking::Replication::Transform>([](Framework::Networking::Replication::Transform &transform) {
                        transform.position.x = 7.0f;
                    });
                    args.push_back(WrapScriptPlayer(scope.Isolate(), avatar.Id()));
                }
                GetScriptingModule()->GetResourceManager()->GetEvents().EmitReserved(scope.Isolate(), scope.Context(), "heldEvent", args);
                ++holds;
            });
            net->RegisterRPC<Mood>([this](const Mood &mood, Framework::Networking::Sender sender, Framework::Networking::Replication::World &world) {
                const auto before = Clock::now();
                {
                    const auto avatar = world.Write<Avatar>(sender.Avatar());
                    if (avatar) {
                        Framework::Networking::Replication::StateBag::Set(avatar.Entity(), "mood", Number(mood.value));
                    }
                }
                // The handle is gone, so whoever listens for the change has been told, or sent for.
                moodHandlerMs = std::chrono::duration<double, std::milli>(Clock::now() - before).count();
                const std::lock_guard guard(mutex);
                noteThreads.push_back(std::this_thread::get_id());
            });
            net->RegisterRPC<Block>([this](const Block &, Framework::Networking::Sender, Framework::Networking::Replication::World &) {
                blocked             = true;
                const auto deadline = Clock::now() + std::chrono::seconds(20);
                while (!release && Clock::now() < deadline) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
                blocked = false;
            });
            net->RegisterRPC<Who>([this](const Who &, Framework::Networking::Sender sender, Framework::Networking::Replication::World &world) {
                const uint64_t avatar = sender.Avatar();
                whoAvatar             = avatar;
                // By the id the sender has now, and by the one it had when the packet was sent.
                const bool emptyNow = !world.Write<Avatar>(avatar);
                const bool emptyOld = !world.Write<Avatar>(goneAvatar.load());
                whoHandleEmpty      = emptyNow && emptyOld;
                ++whos;
            });
        }

        static Framework::Networking::Replication::StateValue Number(double number) {
            Framework::Networking::Replication::StateValue value;
            value.type   = Framework::Networking::Replication::StateValue::Type::Number;
            value.number = number;
            return value;
        }

        // noteThread(): a native that records which thread the script calling it runs on.
        void ModuleRegister(Framework::Scripting::Engine *engine) override {
            v8::Isolate *isolate = engine->GetIsolate();
            v8::HandleScope handleScope(isolate);
            v8::Local<v8::Context> context = isolate->GetCurrentContext();
            if (context.IsEmpty()) {
                return;
            }
            v8::MaybeLocal<v8::Function> note = v8::Function::New(
                context,
                [](const v8::FunctionCallbackInfo<v8::Value> &info) {
                    auto *self = static_cast<Server *>(info.Data().As<v8::External>()->Value());
                    const std::lock_guard guard(self->mutex);
                    self->scriptCallThreads.push_back(std::this_thread::get_id());
                },
                v8::External::New(isolate, this));
            context->Global()->Set(context, v8pp::to_v8(isolate, "noteThread"), note.ToLocalChecked()).Check();
            // The handle classes as globals, which is a mod's to decide: scripts here write `new Entity(id)`.
            Framework::Scripting::Builtins::Entity::Register(isolate, context->Global());
            Framework::Scripting::Builtins::Player::Register(isolate, context->Global());
        }

        void OnPlayerConnect(const Framework::Integrations::Server::PlayerConnectionData &data, Framework::Networking::Replication::World &world) override {
            // What the script thread says while it loads or calls into a resource, said here so that it is certainly
            // in force when the entity is made.
            const bool claim = claimForDemo;
            if (claim) {
                GetScriptingModule()->GetResourceManager()->SetCurrentResourceContext("demo");
            }
            const auto avatar = world.Create<Avatar>();
            if (claim) {
                GetScriptingModule()->GetResourceManager()->SetCurrentResourceContext("");
            }
            if (!avatar) {
                return;
            }
            Replication()->SetOwner(avatar.Entity(), data.guid);
            Replication()->SetViewer(data.guid, avatar.Id());
            {
                const std::lock_guard guard(mutex);
                joinThreads.push_back(std::this_thread::get_id());
            }
            ++connects;
        }

        void OnPlayerDisconnect(MafiaNet::PeerGuid guid, Framework::Networking::Replication::World &world) override {
            const uint64_t avatar = Replication()->GetViewerId(guid);
            leftAvatar            = avatar;
            leftAvatarAlive       = avatar != 0 && world.Exists(avatar);
            leftIdentityKnown     = Net()->GetPeerIdentity(MafiaNet::ToGuid(guid)).has_value();
            {
                const std::lock_guard guard(mutex);
                leftThreads.push_back(std::this_thread::get_id());
            }
            // As a mod tears a leaving player down: where scripts run, and waited for, with the player
            // handed to them while it can still be read.
            RunOnScriptThread([this, avatar] {
                Framework::Scripting::EngineScope scope(GetScriptingModule()->GetEngine());
                std::vector<v8::Local<v8::Value>> args {WrapScriptPlayer(scope.Isolate(), avatar)};
                GetScriptingModule()->GetResourceManager()->GetEvents().EmitReserved(scope.Isolate(), scope.Context(), "playerLeft", args);
                ++leftOnScripts;
            });
            ++disconnects;
        }

        void PostUpdate() override {
            const auto now = Clock::now();
            if (lastTick != Clock::time_point {}) {
                longestGapMs = std::max(longestGapMs, std::chrono::duration<double, std::milli>(now - lastTick).count());
            }
            lastTick = now;
            ++ticks;
            auto &world = Replication()->GetWorld();
            for (; spawnProps > 0; --spawnProps) {
                world.Create<Prop>();
            }
            if (spinProps) {
                world.ForEach<Prop>([](Framework::Networking::Replication::Ref<Prop> &prop) {
                    prop.Modify<Spin>([](Spin &spin) {
                        ++spin.value;
                    });
                    prop.Modify<Framework::Networking::Replication::Transform>([](Framework::Networking::Replication::Transform &transform) {
                        transform.position.x += 0.01f;
                    });
                });
            }
        }

        size_t Count(uint32_t typeId) {
            size_t count = 0;
            Replication()->GetWorld().ForEachRead<Framework::Networking::Replication::AnyEntity>([&](Framework::Networking::Replication::ConstRef<Framework::Networking::Replication::AnyEntity> &entity) {
                count += entity.TypeId() == typeId ? 1 : 0;
            });
            return count;
        }

        static void Write(const std::filesystem::path &path, const std::string &text) {
            std::filesystem::create_directories(path.parent_path());
            std::ofstream(path, std::ios::binary | std::ios::trunc) << text;
        }

        void WriteClientScript(const std::string &text) const {
            Write(root / "resources" / "demo" / "client.js", text);
        }

        std::string Marker(const char *name) const {
            return (root / name).generic_string();
        }

        // Set before Start: one player slot, and one more connection that may download meanwhile.
        bool oneSlot = false;

        bool Start(const char *name, const std::string &serverScript = "", int32_t replicationThreads = 0) {
            Framework::Networking::Replication::EntityRegistry::Get().Register<Avatar>();
            Framework::Networking::Replication::EntityRegistry::Get().Register<Prop>();

            root = std::filesystem::temp_directory_path() / name;
            std::filesystem::remove_all(root);
            if (clientScript.empty()) {
                Write(root / "resources" / "demo" / "package.json", R"({"name":"demo","version":"1.0.0","main":"server.js","mafiahub":{"server":"server.js"}})");
            }
            else {
                Write(root / "resources" / "demo" / "package.json", R"({"name":"demo","version":"1.0.0","main":"server.js","mafiahub":{"server":"server.js","client":"client.js"}})");
                WriteClientScript(clientScript);
            }
            std::string script = serverScript;
            for (size_t at = script.find("$ROOT"); at != std::string::npos; at = script.find("$ROOT")) {
                script.replace(at, 5, root.generic_string());
            }
            Write(root / "resources" / "demo" / "server.js", script);

            for (const auto &[other, source] : otherScripts) {
                Write(root / "resources" / other / "package.json", R"({"name":")" + other + R"(","version":"1.0.0","main":"server.js","mafiahub":{"server":"server.js"}})");
                Write(root / "resources" / other / "server.js", source);
            }

            static char arg0[]  = "server";
            static char *argv[] = {arg0, nullptr};
            Framework::Integrations::Server::InstanceOptions opts;
            opts.modSlug            = "packet_thread_ut";
            opts.modName            = "Packet thread test";
            opts.modVersion         = "1.0.0";
            opts.gameName           = "test";
            opts.gameVersion        = "1";
            opts.bindHost           = "127.0.0.1";
            opts.bindPort           = TestNetwork::FreePort();
            opts.maxPlayers         = 8;
            opts.maxPlayersHardCap  = maxPlayersHardCap;
            opts.bindPublicServer   = false;
            opts.enableSignals      = false;
            opts.verifyBuildToken   = false;
            opts.modConfigFile      = (root / "server.json").string();
            opts.resourcesPath      = (root / "resources").string();
            opts.replicationThreads = replicationThreads;
            opts.backgroundThreads  = 1;
            opts.devtools           = devtools;
            opts.assetPakPolicy     = assetPakPolicy;
            opts.devtoolsFactory    = devtoolsFactory;
            // Several clients of the storm come from this one address at once.
            opts.pendingConnectionsPerAddress = 16;
            opts.connectionAttemptBurst       = attemptBurst;
            if (pendingConnections != 0) {
                opts.pendingConnections = pendingConnections;
            }
            if (eventLimits[0] >= 0.0) {
                opts.clientEventRate  = eventLimits[0];
                opts.clientEventBurst = eventLimits[1];
            }
            if (oneSlot) {
                opts.maxPlayers     = 1;
                opts.maxDownloading = 1;
            }
            if (messageLimits) {
                opts.messageRate      = (*messageLimits)[0];
                opts.messageBurst     = (*messageLimits)[1];
                opts.messageFloodRate = (*messageLimits)[2];
            }
            if (eventByteLimits[0] >= 0.0) {
                opts.clientEventByteRate  = eventByteLimits[0];
                opts.clientEventByteBurst = eventByteLimits[1];
            }
            opts.argc                         = 1;
            opts.argv                         = argv;
            auto result                       = Init(opts);
            if (!result) {
                fprintf(stderr, "server_packet_thread: Init failed: %s\n", result.GetError().message.c_str());
                Shutdown();
                return false;
            }
            port    = opts.bindPort;
            started = true;
            return true;
        }

        ~Server() {
            Stop();
        }

        void Stop() {
            if (!std::exchange(started, false)) {
                return;
            }
            Shutdown();
            std::error_code code;
            std::filesystem::remove_all(root, code);
        }
    };

    // A framework client as far as the network goes: asks to join with its build token, joins once it has the
    // resource list, and reports ready once the world it was sent is in.
    struct Client final {
        Framework::Networking::NetworkClient net {"127.0.0.1"};
        bool connected      = false;
        bool disconnected   = false;
        std::string disconnectReason;
        bool joined         = false;
        bool ready          = false;
        bool readySignalled = false;
        // Set before connecting: the client joins and never reports its world loaded.
        bool neverReady = false;
        // Set before connecting: the client never answers the resource list with a join.
        bool neverJoins = false;
        std::vector<uint32_t> pongs;
        std::vector<std::string> chat; // the lines it was sent
        // Messages sent with an acknowledgement asked for that the server has acknowledged.
        int acknowledged            = 0;
        MafiaNet::RakNetGUID server = MafiaNet::UNASSIGNED_RAKNET_GUID;

        Client() {
            net.SetBuildToken(Framework::Networking::NetworkPeer::kBuildVerificationDisabledToken);
            net.SetOnPlayerConnectedCallback([this](MafiaNet::Packet *packet) {
                connected = true;
                server    = packet->guid;
            });
            net.SetOnPlayerDisconnectedCallback([this](MafiaNet::Packet *, Framework::Networking::DisconnectionReason, const std::string &reason) {
                disconnected     = true;
                disconnectReason = reason;
            });
            net.RegisterRPC<Framework::Networking::RPC::ServerSpawnReady>([this](const Framework::Networking::RPC::ServerSpawnReady &, MafiaNet::Packet *) {
                ready = true;
            });
            net.RegisterRPC<Framework::Networking::RPC::ServerResources>([this](const Framework::Networking::RPC::ServerResources &, MafiaNet::Packet *packet) {
                if (neverJoins) {
                    return;
                }
                Framework::Networking::RPC::ClientJoin join;
                net.SendRPC(join, packet->guid);
                joined = true;
            });
            net.RegisterRPC<Pong>([this](const Pong &pong, MafiaNet::Packet *) {
                pongs.push_back(pong.value);
            });
            net.RegisterRPC<Framework::Networking::RPC::ChatMessage>([this](const Framework::Networking::RPC::ChatMessage &line, MafiaNet::Packet *) {
                chat.push_back(line.text);
            });
            net.SetUnknownPacketHandler([this](MafiaNet::Packet *packet) {
                if (packet->data[0] != ID_SND_RECEIPT_ACKED) {
                    return false;
                }
                ++acknowledged;
                return true;
            });
        }

        // Sends these bytes as the session payload, identity or not.
        bool ConnectRaw(int32_t port, const std::string &payload) {
            connected = disconnected = joined = ready = readySignalled = false;
            return static_cast<bool>(net.Connect("127.0.0.1", port, "", payload));
        }

        // Sends exactly this identity, signed or not: what a modified client can put on the wire.
        bool ConnectAs(int32_t port, Framework::Networking::RPC::ClientIdentity identity) {
            connected = disconnected = joined = ready = readySignalled = false;
            return static_cast<bool>(net.Connect("127.0.0.1", port, "", identity.Encode()));
        }

        bool Connect(int32_t port, const char *name = "tester") {
            connected = disconnected = joined = ready = readySignalled = false;
            Framework::Networking::RPC::ClientIdentity identity;
            identity.buildToken = net.GetBuildToken();
            identity.name       = name;
            // Signed as a real client signs it, or the server refuses the request before any handler.
            Framework::Utils::Crypto::SigningSeed seed {};
            for (size_t i = 0; i < seed.size(); ++i) {
                seed[i] = static_cast<uint8_t>(name[i % std::max<size_t>(1, std::strlen(name))]);
            }
            const auto key = Framework::Networking::AccountKey::FromSeed(seed);
            const auto now = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
            if (!key || !key->Sign(identity, static_cast<uint64_t>(now))) {
                return false;
            }
            return static_cast<bool>(net.Connect("127.0.0.1", port, "", identity.Encode()));
        }

        void Update() {
            net.Update();
            // The spawn barrier, as the client instance lowers it: the world it was sent is in.
            if (joined && !neverReady && !readySignalled && net.IsInitialReplicationDownloadComplete()) {
                readySignalled = true;
                Framework::Networking::RPC::ClientSpawnReady spawnReady;
                net.SendRPC(spawnReady, server);
            }
        }

        MafiaNet::PeerGuid Guid() const {
            return MafiaNet::ToPeerGuid(net.GetPeer()->GetMyGUID());
        }

        // Its own avatar as the server spawned it here, once the server has handed it control; empty until then.
        flecs::entity OwnAvatar() {
            flecs::entity own;
            Framework::Networking::Replication::ClientEntities(*net.GetReplicationManager()).ForEach<Avatar>([&](flecs::entity avatar) {
                if (avatar.has<MafiaNet::ecs::Controlled>()) {
                    own = avatar;
                }
            });
            return own;
        }

        // A script event, as Events.emitServer sends one.
        void Emit(const std::string &name, const std::string &payloadJson = "{}") {
            Framework::Integrations::Shared::RPC::EmitScriptEvent event;
            event.FromParameters(name, payloadJson);
            net.SendRPC(event, server);
        }

        void Say(const std::string &text) {
            Framework::Networking::RPC::ChatMessage line;
            line.text = text;
            net.SendRPC(line, server);
        }

        template <typename T>
        void Send(uint32_t value = 0, MafiaNet::Reliability reliability = MafiaNet::Reliability::ReliableOrdered) {
            T payload;
            payload.value = value;
            net.SendRPC(payload, server, MafiaNet::Priority::High, reliability);
        }
    };

    // Ticks the server, as Run() does, and updates the clients, all on this thread, until `done`.
    template <typename Done>
    bool Pump(Server &server, std::initializer_list<Client *> clients, Done done, std::chrono::milliseconds limit = std::chrono::seconds(10)) {
        const auto deadline = Clock::now() + limit;
        while (!done()) {
            if (Clock::now() >= deadline) {
                return false;
            }
            server.Update();
            for (Client *client : clients) {
                client->Update();
            }
        }
        return true;
    }

    inline void PumpFor(Server &server, std::initializer_list<Client *> clients, std::chrono::milliseconds duration) {
        Pump(
            server, clients,
            [] {
                return false;
            },
            duration);
    }

    // Connected, joined and past the spawn barrier, with an avatar on the server.
    inline bool Join(Server &server, Client &client, std::initializer_list<Client *> others = {}) {
        if (!client.Connect(server.port)) {
            return false;
        }
        std::vector<Client *> all(others);
        all.push_back(&client);
        const auto deadline = Clock::now() + std::chrono::seconds(10);
        while (!(client.ready && server.Replication()->GetViewerId(client.Guid()) != 0)) {
            if (Clock::now() >= deadline) {
                // Logging is paused in the suite: say how far it got, or a failure elsewhere is a guess.
                fprintf(stderr, "server_packet_thread: join stopped at connected=%d disconnected=%d joined=%d downloaded=%d ready=%d avatar=%llu\n", client.connected, client.disconnected, client.joined, client.net.IsInitialReplicationDownloadComplete(), client.ready,
                    static_cast<unsigned long long>(server.Replication()->GetViewerId(client.Guid())));
                return false;
            }
            server.Update();
            for (Client *each : all) {
                each->Update();
            }
        }
        return true;
    }
    // What "applies inbound state while the pass serializes" measures, for one shape of server.
    struct InboundState {
        bool up      = false;
        bool joined  = false;
        bool settled = false;
        // Over one second, the least any client's counter and pose advanced on the server.
        uint32_t leastAdvance = 0;
        float leastMoved      = 0.0f;
        size_t props          = 0;
        int ticks             = 0;
    };

    // Every client writes its own avatar on each update, a counter and a pose (both owner-written components),
    // while the server spins 200 props every tick and sends them down to all of them.
    inline InboundState RunInboundState(const char *name, int clientCount, int32_t replicationThreads) {
        InboundState result;
        Server server;
        result.up              = server.Start(name, "", replicationThreads);
        if (!result.up) {
            return result;
        }
        std::vector<std::unique_ptr<Client>> clients;
        std::vector<uint64_t> avatars;
        const auto update = [&] {
            for (auto &client : clients) {
                client->Update();
            }
        };
        for (int i = 0; i < clientCount; ++i) {
            clients.push_back(std::make_unique<Client>());
            Client &client = *clients.back();
            if (!client.Connect(server.port)) {
                return result;
            }
            const auto deadline = Clock::now() + std::chrono::seconds(10);
            while (!(client.ready && server.Replication()->GetViewerId(client.Guid()) != 0)) {
                if (Clock::now() >= deadline) {
                    fprintf(stderr, "server_packet_thread: client %d of %d did not get in: connected=%d disconnected=%d joined=%d downloaded=%d ready=%d avatar=%llu\n", i + 1, clientCount, client.connected, client.disconnected, client.joined,
                        client.net.IsInitialReplicationDownloadComplete(), client.ready, static_cast<unsigned long long>(server.Replication()->GetViewerId(client.Guid())));
                    return result;
                }
                server.Update();
                update();
            }
            avatars.push_back(server.Replication()->GetViewerId(client.Guid()));
        }
        result.joined     = true;
        server.spawnProps = 200;
        server.spinProps  = true;

        const auto drive = [&] {
            for (auto &client : clients) {
                if (const flecs::entity own = client->OwnAvatar()) {
                    ++own.ensure<Counter>().value;
                    own.modified<Counter>();
                    own.ensure<Framework::Networking::Replication::Transform>().position.x += 0.5f;
                    own.modified<Framework::Networking::Replication::Transform>();
                }
            }
        };
        struct Seen {
            uint32_t counter = 0;
            float x          = 0.0f;
        };
        const auto read = [&] {
            std::vector<Seen> seen;
            for (const uint64_t id : avatars) {
                const auto avatar = server.Replication()->GetWorld().Read<Avatar>(id);
                seen.push_back(avatar ? Seen {avatar.Get<Counter>()->value, avatar.Get<Framework::Networking::Replication::Transform>()->position.x} : Seen {});
            }
            return seen;
        };
        const auto propsOn = [](Client &client) {
            size_t count = 0;
            Framework::Networking::Replication::ClientEntities(*client.net.GetReplicationManager()).ForEach<Prop>([&](flecs::entity) {
                ++count;
            });
            return count;
        };
        const auto pump = [&](const auto &done, std::chrono::milliseconds limit) {
            const auto deadline = Clock::now() + limit;
            while (Clock::now() < deadline) {
                server.Update();
                update();
                drive();
                if (done()) {
                    return true;
                }
            }
            return false;
        };
        // Until every client has all 200 and its own state has reached the server once.
        result.settled = pump(
            [&] {
                for (auto &client : clients) {
                    if (propsOn(*client) != 200) {
                        return false;
                    }
                }
                for (const Seen &seen : read()) {
                    if (seen.counter == 0 || seen.x == 0.0f) {
                        return false;
                    }
                }
                return true;
            },
            std::chrono::seconds(15));
        if (!result.settled) {
            return result;
        }
        const std::vector<Seen> before = read();
        const int ticksBefore          = server.ticks;
        pump(
            [] {
                return false;
            },
            std::chrono::milliseconds(1000));
        const std::vector<Seen> after = read();
        result.leastAdvance           = ~0u;
        result.leastMoved             = 1e9f;
        for (size_t i = 0; i < after.size(); ++i) {
            result.leastAdvance = std::min(result.leastAdvance, after[i].counter - before[i].counter);
            result.leastMoved   = std::min(result.leastMoved, after[i].x - before[i].x);
        }
        result.ticks = server.ticks - ticksBefore;
        result.props = server.Count(Framework::Networking::Replication::EntityTypeId<Prop>());
        server.Stop();
        return result;
    }
} // namespace ServerPacketThreadTest

MODULE(server_packet_thread, {
    IT("counts a request against its address before reading it, malformed or not", {
        ServerPacketThreadTest::Server server;
        server.attemptBurst = 1.0;
        const bool up       = server.Start("fw_packet_thread_attempt_limit");
        EQUALS(up, true);
        if (!up) {
            break;
        }
        const auto refused = [&] {
            ServerPacketThreadTest::Client client;
            // The right build token, so the request gets past the build gate to the address check.
            MafiaNet::BitStream payload;
            payload.Write(std::string(Framework::Networking::NetworkPeer::kBuildVerificationDisabledToken));
            payload.Write("not an identity", 15);
            if (!client.ConnectRaw(server.port, std::string(reinterpret_cast<const char *>(payload.GetData()), payload.GetNumberOfBytesUsed()))) {
                return std::string("(could not connect)");
            }
            Pump(server, {&client}, [&] {
                return client.disconnected || client.connected;
            });
            return client.connected ? std::string("(admitted)") : client.disconnectReason;
        };
        STREQUALS(refused().c_str(), "Your client could not be identified. Update it and try again.");
        STREQUALS(refused().c_str(), "Too many connection attempts from your address. Wait a minute and try again.");
    });

    // The reported exploit: a client that writes someone else's ids into its connection request.
    IT("refuses a request that does not prove its account, before any script hears of it", {
        ServerPacketThreadTest::Server server;
        const bool up = server.Start("fw_packet_thread_account_proof", "Events.on(\"playerConnecting\", () => require(\"fs\").writeFileSync(\"$ROOT/connecting\", \"1\"));");
        EQUALS(up, true);
        if (!up) {
            break;
        }
        const auto refused = [&](Framework::Networking::RPC::ClientIdentity identity) {
            ServerPacketThreadTest::Client client;
            if (!client.ConnectAs(server.port, std::move(identity))) {
                return std::string("(could not connect)");
            }
            Pump(server, {&client}, [&] {
                return client.disconnected || client.connected;
            });
            return client.connected ? std::string("(admitted)") : client.disconnectReason;
        };

        Framework::Networking::RPC::ClientIdentity unsigned_;
        unsigned_.buildToken = Framework::Networking::NetworkPeer::kBuildVerificationDisabledToken;
        unsigned_.name       = "spoofer";
        unsigned_.discordId  = "123456789012345678";
        STREQUALS(refused(unsigned_).c_str(), "Your client could not prove its account. Update it and try again.");

        Framework::Utils::Crypto::SigningSeed seed {};
        seed.fill(0x42);
        const auto attacker = Framework::Networking::AccountKey::FromSeed(seed);
        Framework::Networking::RPC::ClientIdentity tampered;
        tampered.buildToken = Framework::Networking::NetworkPeer::kBuildVerificationDisabledToken;
        tampered.name       = "spoofer";
        const auto now = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
        EQUALS(attacker->Sign(tampered, static_cast<uint64_t>(now)), true);
        tampered.discordId = "123456789012345678";
        STREQUALS(refused(tampered).c_str(), "Your client could not prove its account. Update it and try again.");

        EQUALS(std::filesystem::exists(server.root / "connecting"), false);
        EQUALS(server.GetNetworkingEngine()->GetNetworkServer()->GetPlayerCount(), 0u);
    });

    IT("runs a handler off the tick thread", {
        ServerPacketThreadTest::Server server;
        const bool up = server.Start("fw_packet_thread_off_tick");
        EQUALS(up, true);
        if (!up) {
            break;
        }
        ServerPacketThreadTest::Client client;
        const bool in = Join(server, client);
        EQUALS(in, true);
        if (!in) {
            break;
        }
        client.Send<ServerPacketThreadTest::Note>(7);
        client.Send<ServerPacketThreadTest::Note>(8);
        EQUALS(Pump(server, {&client}, [&] {
            const std::lock_guard guard(server.mutex);
            return server.notes.size() == 2;
        }),
            true);
        std::vector<std::thread::id> threads;
        {
            const std::lock_guard guard(server.mutex);
            threads = server.noteThreads;
        }
        EQUALS(threads.size(), static_cast<size_t>(2));
        if (threads.size() != 2) {
            break;
        }
        // This thread runs the ticks; neither handler ran on it, and both ran on the same one.
        EQUALS(threads[0] != std::this_thread::get_id(), true);
        EQUALS(threads[0] == threads[1], true);
        // Connecting was handled there too, by the mod's override.
        EQUALS(server.connects.load(), 1);
        server.Stop();
    });

    // The reported regression: scripts were never told a player left, so what they kept for it stayed,
    // and went to whoever was given its id next.
    IT("tells the mod a player left, once, on the packet thread, with the player still whole", {
        ServerPacketThreadTest::Server server;
        // What a gamemode does to save a leaving player: reads who it is and what it has, from the event.
        const bool up = server.Start("fw_packet_thread_left", R"(
            const fs = require('node:fs');
            Events.on('playerLeft', (player) => { fs.writeFileSync('$ROOT/left', `${player.id}:${player.accountId}:${player.position.x}`); });
        )");
        EQUALS(up, true);
        if (!up) {
            break;
        }
        ServerPacketThreadTest::Client client;
        const bool in = Join(server, client);
        EQUALS(in, true);
        if (!in) {
            break;
        }
        const uint64_t avatar = server.Replication()->GetViewerId(client.Guid());
        const auto identity   = server.Net()->GetPeerIdentity(client.net.GetPeer()->GetMyGUID());
        EQUALS(identity.has_value(), true);
        if (!identity) {
            break;
        }
        const std::string expected = std::to_string(avatar) + ":" + Framework::Networking::AccountIdOf(identity->publicKey) + ":0";
        (void)client.net.Disconnect();
        EQUALS(Pump(server, {}, [&] {
            return server.disconnects.load() == 1 && !server.Replication()->GetWorld().Exists(avatar);
        }),
            true);
        EQUALS(server.disconnects.load(), 1);
        EQUALS(server.leftAvatar.load(), avatar);
        EQUALS(server.leftAvatarAlive.load(), true);
        EQUALS(server.leftIdentityKnown.load(), true);
        EQUALS(server.leftOnScripts.load(), 1);
        // The script read the player's id, proven account and pose while handling the event.
        std::string seen;
        std::ifstream(server.Marker("left")) >> seen;
        STREQUALS(seen.c_str(), expected.c_str());
        // Where the join was handled, which is not the thread that ticks.
        std::vector<std::thread::id> joined;
        std::vector<std::thread::id> left;
        {
            const std::lock_guard guard(server.mutex);
            joined = server.joinThreads;
            left   = server.leftThreads;
        }
        EQUALS(joined.size(), static_cast<size_t>(1));
        EQUALS(left.size(), static_cast<size_t>(1));
        if (joined.size() != 1 || left.size() != 1) {
            break;
        }
        EQUALS(left[0] == joined[0], true);
        EQUALS(left[0] != std::this_thread::get_id(), true);
        // Not a second time, and nothing of the connection is kept.
        PumpFor(server, {}, std::chrono::milliseconds(100));
        EQUALS(server.disconnects.load(), 1);
        EQUALS(server.Net()->GetPeerIdentity(client.net.GetPeer()->GetMyGUID()).has_value(), false);
        EQUALS(server.Replication()->GetViewerId(client.Guid()), static_cast<uint64_t>(0));
        server.Stop();
    });

    IT("tells the mod a kicked player left, with the player still whole", {
        ServerPacketThreadTest::Server server;
        const bool up = server.Start("fw_packet_thread_left_kicked");
        EQUALS(up, true);
        if (!up) {
            break;
        }
        ServerPacketThreadTest::Client client;
        const bool in = Join(server, client);
        EQUALS(in, true);
        if (!in) {
            break;
        }
        const uint64_t avatar = server.Replication()->GetViewerId(client.Guid());
        server.Net()->KickPlayer(client.net.GetPeer()->GetMyGUID(), Framework::Networking::DisconnectionReason::KICKED_CUSTOM, "out");
        EQUALS(Pump(server, {&client}, [&] {
            return server.disconnects.load() == 1 && client.disconnected && !server.Replication()->GetWorld().Exists(avatar);
        }),
            true);
        EQUALS(server.disconnects.load(), 1);
        EQUALS(server.leftAvatar.load(), avatar);
        EQUALS(server.leftAvatarAlive.load(), true);
        EQUALS(server.leftIdentityKnown.load(), true);
        STREQUALS(client.disconnectReason.c_str(), "out");
        server.Stop();
    });

    IT("tells the mod a player left whose connection was lost", {
        ServerPacketThreadTest::Server server;
        const bool up = server.Start("fw_packet_thread_left_lost");
        EQUALS(up, true);
        if (!up) {
            break;
        }
        // Before the connection is made: it is given up on after a second and a half of silence.
        server.Net()->GetPeer()->SetTimeoutTime(1500, MafiaNet::UNASSIGNED_SYSTEM_ADDRESS);
        ServerPacketThreadTest::Client client;
        const bool in = Join(server, client);
        EQUALS(in, true);
        if (!in) {
            break;
        }
        const uint64_t avatar = server.Replication()->GetViewerId(client.Guid());
        // The client goes without a word, as a crashed game or a pulled cable does.
        client.net.GetPeer()->CloseConnection(client.server, false);
        EQUALS(Pump(server, {}, [&] {
            return server.disconnects.load() == 1 && !server.Replication()->GetWorld().Exists(avatar);
        }),
            true);
        EQUALS(server.disconnects.load(), 1);
        EQUALS(server.leftAvatar.load(), avatar);
        EQUALS(server.leftAvatarAlive.load(), true);
        EQUALS(server.leftIdentityKnown.load(), true);
        server.Stop();
    });

    // The other half of the report: a player was given the id of one who had left, and with it whatever a
    // script still kept under that id.
    IT("does not give a player the id of one who left", {
        ServerPacketThreadTest::Server server;
        const bool up = server.Start("fw_packet_thread_id_reuse");
        EQUALS(up, true);
        if (!up) {
            break;
        }
        ServerPacketThreadTest::Client first;
        const bool in = Join(server, first);
        EQUALS(in, true);
        if (!in) {
            break;
        }
        const uint64_t gone = server.Replication()->GetViewerId(first.Guid());
        (void)first.net.Disconnect();
        EQUALS(Pump(server, {}, [&] {
            return !server.Replication()->GetWorld().Exists(gone);
        }),
            true);
        // Well past MafiaNet's quarantine of a freed index (256 passes), with players coming and going:
        // one of them gets the index of the player who left, and still another id.
        bool reused = false, sameIndex = false, found = false;
        for (int round = 0; round < 3 && !reused && !sameIndex; ++round) {
            const int from = server.ticks;
            Pump(server, {}, [&] {
                return server.ticks - from >= 400;
            });
            ServerPacketThreadTest::Client next;
            const bool joined = Join(server, next);
            EQUALS(joined, true);
            if (!joined) {
                break;
            }
            const uint64_t id = server.Replication()->GetViewerId(next.Guid());
            reused            = id == gone;
            sameIndex         = static_cast<uint32_t>(id) == static_cast<uint32_t>(gone);
            found             = found || server.Replication()->GetWorld().Exists(gone);
            (void)next.net.Disconnect();
            Pump(server, {}, [&] {
                return !server.Replication()->GetWorld().Exists(id);
            });
        }
        EQUALS(reused, false);
        EQUALS(sameIndex, true);
        EQUALS(found, false);
        server.Stop();
    });

    // A player who leaves and comes straight back is on its way in again while the packet thread, kept by a
    // slow handler, has yet to hear that it left.
    IT("lets a player back in whose earlier disconnection is handled after it reconnected", {
        ServerPacketThreadTest::Server server;
        const bool up = server.Start("fw_packet_thread_left_back");
        EQUALS(up, true);
        if (!up) {
            break;
        }
        ServerPacketThreadTest::Client blocker;
        ServerPacketThreadTest::Client leaver;
        const bool in = Join(server, blocker) && Join(server, leaver, {&blocker});
        EQUALS(in, true);
        if (!in) {
            break;
        }
        blocker.Send<ServerPacketThreadTest::Block>();
        EQUALS(Pump(server, {&blocker, &leaver}, [&] {
            return server.blocked.load();
        }),
            true);
        (void)leaver.net.Disconnect();
        EQUALS(leaver.Connect(server.port), true);
        // Long enough for the server's network thread to have both the closure and the new request.
        PumpFor(server, {&blocker, &leaver}, std::chrono::milliseconds(300));
        EQUALS(server.disconnects.load(), 0);
        server.release = true;
        const bool back = Pump(server, {&blocker, &leaver}, [&] {
            return leaver.ready && server.Replication()->GetViewerId(leaver.Guid()) != 0;
        });
        EQUALS(back, true);
        EQUALS(leaver.disconnected, false);
        EQUALS(server.disconnects.load(), 1);
        EQUALS(server.connects.load(), 3);
        server.Stop();
    });

    // OnPlayerConnect ran for it, so scripts know the player: they are told it left as well.
    // The same, and its join is handled before any pass of the tick has dropped the earlier connection: what is
    // left of that one (its avatar, its entity in the world) is not the new connection's.
    IT("lets a player back in whose join is handled before a pass dropped its earlier connection", {
        ServerPacketThreadTest::Server server;
        const bool up = server.Start("fw_packet_thread_left_back_early");
        EQUALS(up, true);
        if (!up) {
            break;
        }
        ServerPacketThreadTest::Client blocker;
        ServerPacketThreadTest::Client leaver;
        const bool in = Join(server, blocker) && Join(server, leaver, {&blocker});
        EQUALS(in, true);
        if (!in) {
            break;
        }
        const uint64_t earlier = server.Replication()->GetViewerId(leaver.Guid());
        blocker.Send<ServerPacketThreadTest::Block>();
        EQUALS(Pump(server, {&blocker, &leaver}, [&] {
            return server.blocked.load();
        }),
            true);
        (void)leaver.net.Disconnect();
        EQUALS(leaver.Connect(server.port), true);
        PumpFor(server, {&blocker, &leaver}, std::chrono::milliseconds(300));
        EQUALS(server.disconnects.load(), 0);
        server.release = true;
        // Only the clients run: the packet thread handles the closure, the new connection and the join with no
        // tick in between.
        const auto deadline = ServerPacketThreadTest::Clock::now() + std::chrono::seconds(10);
        while (server.connects.load() != 3 && ServerPacketThreadTest::Clock::now() < deadline) {
            blocker.Update();
            leaver.Update();
        }
        EQUALS(server.connects.load(), 3);
        EQUALS(server.disconnects.load(), 1);
        const uint64_t avatar = server.Replication()->GetViewerId(leaver.Guid());
        EQUALS(avatar != 0 && avatar != earlier, true);
        // Replicated to, and the owner of its new avatar: neither went to the connection that closed.
        const bool back = Pump(server, {&blocker, &leaver}, [&] {
            return leaver.ready && static_cast<bool>(leaver.OwnAvatar());
        });
        EQUALS(back, true);
        EQUALS(leaver.disconnected, false);
        EQUALS(server.Replication()->GetViewerId(leaver.Guid()), avatar);
        EQUALS(server.Replication()->GetOwner(avatar) == leaver.Guid(), true);
        EQUALS(server.Replication()->GetWorld().Exists(avatar), true);
        EQUALS(server.Replication()->GetWorld().Exists(earlier), false);
        server.Stop();
    });

    IT("tells the mod a player left who joined and never became ready", {
        ServerPacketThreadTest::Server server;
        const bool up = server.Start("fw_packet_thread_left_early");
        EQUALS(up, true);
        if (!up) {
            break;
        }
        ServerPacketThreadTest::Client client;
        client.neverReady = true;
        EQUALS(client.Connect(server.port), true);
        const bool joined = Pump(server, {&client}, [&] {
            return server.connects.load() == 1 && client.net.IsInitialReplicationDownloadComplete();
        });
        EQUALS(joined, true);
        if (!joined) {
            break;
        }
        const uint64_t avatar = server.Replication()->GetViewerId(client.Guid());
        EQUALS(avatar != 0, true);
        (void)client.net.Disconnect();
        EQUALS(Pump(server, {}, [&] {
            return server.disconnects.load() == 1 && !server.Replication()->GetWorld().Exists(avatar);
        }),
            true);
        EQUALS(server.disconnects.load(), 1);
        EQUALS(server.leftAvatar.load(), avatar);
        EQUALS(server.leftAvatarAlive.load(), true);
        server.Stop();
    });

    // What a script would otherwise read from server.json, where the build's own limit is not applied.
    IT("tells scripts how many player slots the server runs with", {
        for (const int32_t cap : {0, 6}) {
            ServerPacketThreadTest::Server server;
            server.maxPlayersHardCap = cap;
            const bool up            = server.Start("fw_packet_thread_max_players", "require('fs').writeFileSync('$ROOT/slots', String(ExecutionEnvironment.maxPlayers));");
            EQUALS(up, true);
            if (!up) {
                break;
            }
            std::string slots;
            std::ifstream(server.root / "slots") >> slots;
            STREQUALS(slots.c_str(), cap == 0 ? "8" : "6");
            server.Stop();
        }
    });

    IT("raises the player limit from a script while players stay, and leaves server.json alone", {
        ServerPacketThreadTest::Server server;
        server.oneSlot = true;
        const bool up  = server.Start("fw_packet_thread_raise_players", R"(
            const fs = require('fs');
            const timer = setInterval(() => {
                if (fs.existsSync('$ROOT/go')) {
                    clearInterval(timer);
                    const now = ExecutionEnvironment.raiseMaxPlayers(3);
                    fs.writeFileSync('$ROOT/raised', now + ' ' + ExecutionEnvironment.maxPlayers);
                }
            }, 5);
        )");
        EQUALS(up, true);
        if (!up) {
            break;
        }
        const auto read = [&server](const char *name) {
            std::ifstream file(server.root / name);
            return std::string(std::istreambuf_iterator<char>(file), {});
        };
        const std::string config = read("server.json");
        EQUALS(config.empty(), false);

        ServerPacketThreadTest::Client first;
        EQUALS(Join(server, first), true);
        ServerPacketThreadTest::Client refused;
        EQUALS(refused.Connect(server.port, "Refused"), true);
        EQUALS(Pump(server, {&first, &refused}, [&] {
            return refused.disconnected;
        }),
            true);
        STREQUALS(refused.disconnectReason.c_str(), "The server is full.");

        ServerPacketThreadTest::Server::Write(server.root / "go", "");
        EQUALS(Pump(server, {&first}, [&] {
            return !read("raised").empty();
        }),
            true);
        STREQUALS(read("raised").c_str(), "3 3");

        ServerPacketThreadTest::Client second;
        ServerPacketThreadTest::Client third;
        EQUALS(Join(server, second, {&first}), true);
        EQUALS(Join(server, third, {&first, &second}), true);
        EQUALS(first.disconnected, false);
        EQUALS(server.Net()->GetJoinedPlayerCount(), 3u);
        ServerPacketThreadTest::Client fourth;
        EQUALS(fourth.Connect(server.port, "Fourth"), true);
        EQUALS(Pump(server, {&first, &second, &third, &fourth}, [&] {
            return fourth.disconnected;
        }),
            true);
        STREQUALS(fourth.disconnectReason.c_str(), "The server is full.");

        httplib::Client http("127.0.0.1", server.port);
        const auto info = http.Get("/");
        EQUALS(info && nlohmann::json::parse(info->body).value("max_players", 0) == 3, true);
        STREQUALS(read("server.json").c_str(), config.c_str());
        server.Stop();
    });

    IT("tells a script why a limit was not raised, and never lowers one", {
        ServerPacketThreadTest::Server server;
        server.maxPlayersHardCap = 12;
        const bool up            = server.Start("fw_packet_thread_raise_refused", R"(
            const results = [];
            const attempt = (name, ...args) => {
                try {
                    results.push(String(ExecutionEnvironment[name](...args)));
                }
                catch (error) {
                    results.push(error.name);
                }
            };
            attempt('raiseMaxPlayers', 8);
            attempt('raiseMaxPlayers', 4);
            attempt('raiseMaxPlayers', 13);
            attempt('raiseMaxPlayers', 1e12);
            for (const bad of [undefined, '20', 9.5, 0, -1, NaN, Infinity]) {
                attempt('raiseMaxPlayers', bad);
            }
            results.push(String(ExecutionEnvironment.maxPlayers));
            results.push(String(Reflect.set(ExecutionEnvironment, 'maxPlayers', 99) || Reflect.deleteProperty(ExecutionEnvironment, 'maxPlayers')));
            attempt('raiseMaxPlayers', 12);
            attempt('raiseMaxPlayers', 10);
            attempt('raiseMaxPendingConnections', 40);
            attempt('raiseMaxPendingConnections', 1);
            attempt('raiseMaxPendingConnections', 65530);
            attempt('raiseMaxPendingConnections', '50');
            require('fs').writeFileSync('$ROOT/results', results.join(' '));
        )");
        EQUALS(up, true);
        if (!up) {
            break;
        }
        std::ifstream file(server.root / "results");
        const std::string results(std::istreambuf_iterator<char>(file), {});
        STREQUALS(results.c_str(), "8 8 Error Error TypeError TypeError TypeError TypeError TypeError TypeError TypeError 8 false 12 12 40 40 Error TypeError");
        EQUALS(server.Net()->GetPeer()->GetMaximumIncomingConnections(), 12u);
        EQUALS(server.Net()->GetPeer()->GetMaximumNumberOfPeers(), 52u);
        server.Stop();
    });

    IT("has a web worker for every added player slot", {
        ServerPacketThreadTest::Server server;
        const bool up = server.Start("fw_packet_thread_raise_workers");
        EQUALS(up, true);
        if (!up) {
            break;
        }
        std::atomic<int> inside {0};
        std::atomic<bool> leave {false};
        server.GetWebserver()->RegisterRequest("/held", [&](const httplib::Request &, httplib::Response &res) {
            ++inside;
            while (!leave) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            res.set_content("ok", "text/plain");
        });
        std::vector<std::jthread> requests;
        const WebserverMainThreadTest::LetGo letGo {leave};
        for (int i = 0; i < 20; ++i) {
            requests.emplace_back([port = server.port] {
                httplib::Client http("127.0.0.1", port);
                http.set_read_timeout(std::chrono::seconds(20));
                (void)http.Get("/held");
            });
        }
        // The 8 a server of 8 slots starts with.
        EQUALS(Pump(server, {}, [&] {
            return inside == 8;
        }),
            true);
        EQUALS(server.GetPlayerLimits().RaiseMaxPlayers(20).GetValue(), 20);
        EQUALS(Pump(server, {}, [&] {
            return inside == 20;
        }),
            true);
        leave = true;
        for (auto &request : requests) {
            request.join();
        }
        server.Stop();
    });

    IT("lets more connections wait once a script raised how many may", {
        ServerPacketThreadTest::Server server;
        server.pendingConnections = 1;
        const bool up             = server.Start("fw_packet_thread_raise_pending", R"(
            const fs = require('fs');
            Events.on('playerConnecting', connection => {
                fs.appendFileSync('$ROOT/asked', connection.nickname + ' ');
                return new Promise(() => {});
            });
            const timer = setInterval(() => {
                if (fs.existsSync('$ROOT/go')) {
                    clearInterval(timer);
                    fs.writeFileSync('$ROOT/raised', String(ExecutionEnvironment.raiseMaxPendingConnections(2)));
                }
            }, 5);
        )");
        EQUALS(up, true);
        if (!up) {
            break;
        }
        const auto read = [&server](const char *name) {
            std::ifstream file(server.root / name);
            return std::string(std::istreambuf_iterator<char>(file), {});
        };
        ServerPacketThreadTest::Client first;
        EQUALS(first.Connect(server.port, "First"), true);
        EQUALS(Pump(server, {&first}, [&] {
            return read("asked") == "First ";
        }),
            true);
        ServerPacketThreadTest::Client refused;
        EQUALS(refused.Connect(server.port, "Refused"), true);
        EQUALS(Pump(server, {&first, &refused}, [&] {
            return refused.disconnected;
        }),
            true);

        ServerPacketThreadTest::Server::Write(server.root / "go", "");
        EQUALS(Pump(server, {&first}, [&] {
            return read("raised") == "2";
        }),
            true);
        ServerPacketThreadTest::Client second;
        EQUALS(second.Connect(server.port, "Second"), true);
        EQUALS(Pump(server, {&first, &second}, [&] {
            return read("asked") == "First Second ";
        }),
            true);
        EQUALS(first.disconnected, false);
        server.Stop();
    });

    // A connection that never joined was never a player: no script heard of it.
    IT("does not tell the mod about a connection that left before joining", {
        ServerPacketThreadTest::Server server;
        const bool up = server.Start("fw_packet_thread_left_unjoined");
        EQUALS(up, true);
        if (!up) {
            break;
        }
        ServerPacketThreadTest::Client client;
        client.neverJoins = true;
        EQUALS(client.Connect(server.port), true);
        EQUALS(Pump(server, {&client}, [&] {
            return client.connected && server.Net()->GetPlayerCount() == 1;
        }),
            true);
        (void)client.net.Disconnect();
        EQUALS(Pump(server, {}, [&] {
            return server.Net()->GetPlayerCount() == 0 && server.Replication()->GetWorld().WithFlecs([](flecs::world &flecs) {
                return flecs.count<MafiaNet::ecs::ConnectedClient>();
            }) == 0;
        }),
            true);
        EQUALS(server.connects.load(), 0);
        EQUALS(server.disconnects.load(), 0);
        server.Stop();
    });

    // Let in and gone during the download: only the script that let it in has to hear of it.
    IT("tells the scripts about a connection that was let in and left before joining, once", {
        ServerPacketThreadTest::Server server;
        const bool up = server.Start("fw_packet_thread_join_aborted", R"(
            const fs = require('fs');
            Events.on('playerConnecting', () => {});
            Events.on('playerJoinAborted', (connection, reason) => {
                fs.appendFileSync('$ROOT/aborted.txt', connection.nickname + ' ' + reason + ' ' + connection.isPending() + '\n');
            });
        )");
        EQUALS(up, true);
        if (!up) {
            break;
        }
        const auto aborted = [&server] {
            std::ifstream file(server.root / "aborted.txt");
            return std::string(std::istreambuf_iterator<char>(file), {});
        };
        // One that joins and leaves again is a player who left, not a join that failed.
        ServerPacketThreadTest::Client player;
        EQUALS(Join(server, player), true);
        (void)player.net.Disconnect();
        EQUALS(Pump(server, {}, [&] {
            return server.disconnects.load() == 1;
        }),
            true);

        ServerPacketThreadTest::Client client;
        client.neverJoins = true;
        EQUALS(client.Connect(server.port, "Leaver"), true);
        EQUALS(Pump(server, {&client}, [&] {
            return client.connected && server.Net()->GetPlayerCount() == 1;
        }),
            true);
        EQUALS(aborted().empty(), true);
        (void)client.net.Disconnect();
        EQUALS(Pump(server, {}, [&] {
            return !aborted().empty();
        }),
            true);
        PumpFor(server, {}, std::chrono::milliseconds(100));
        STREQUALS(aborted().c_str(), "Leaver disconnected false\n");
        EQUALS(server.connects.load(), 1);
        server.Stop();
    });

    // MafiaNet lets in by guid, so a request can connect on the answer to the client's last one. The handlers
    // were still deciding on it, and nothing they answer reaches it anymore.
    IT("tells the scripts about a request that connected before they decided on it", {
        ServerPacketThreadTest::Server server;
        const bool up = server.Start("fw_packet_thread_join_stale", R"(
            const fs = require('fs');
            Events.on('playerConnecting', () => {
                fs.writeFileSync('$ROOT/asked.txt', 'yes');
                return new Promise(() => {});
            });
            Events.on('playerJoinAborted', (connection, reason) => {
                fs.appendFileSync('$ROOT/aborted.txt', connection.nickname + ' ' + reason + '\n');
            });
        )");
        EQUALS(up, true);
        if (!up) {
            break;
        }
        const auto aborted = [&server] {
            std::ifstream file(server.root / "aborted.txt");
            return std::string(std::istreambuf_iterator<char>(file), {});
        };
        ServerPacketThreadTest::Client client;
        EQUALS(client.Connect(server.port, "Stale"), true);
        EQUALS(Pump(server, {&client}, [&] {
            return std::filesystem::exists(server.root / "asked.txt");
        }),
            true);
        // Past NetworkServer, which therefore knows of no answer to this request.
        EQUALS(server.Net()->GetPeer()->AcceptSession(client.net.GetPeer()->GetMyGUID(), "", 0) == MafiaNet::SessionAcceptResult::Accepted, true);
        EQUALS(Pump(server, {&client}, [&] {
            return client.disconnected && !aborted().empty();
        }),
            true);
        PumpFor(server, {}, std::chrono::milliseconds(100));
        STREQUALS(aborted().c_str(), "Stale left\n");
        EQUALS(server.connects.load(), 0);
        server.Stop();
    });

    // The slot was free when it was let in, and taken when its download was done.
    IT("tells the scripts that a connection found the server full after its download", {
        ServerPacketThreadTest::Server server;
        server.oneSlot = true;
        const bool up  = server.Start("fw_packet_thread_join_full", R"(
            const fs = require('fs');
            Events.on('playerConnecting', () => {});
            Events.on('playerJoinAborted', (connection, reason) => {
                fs.appendFileSync('$ROOT/aborted.txt', connection.nickname + ' ' + reason + '\n');
            });
        )");
        EQUALS(up, true);
        if (!up) {
            break;
        }
        const auto aborted = [&server] {
            std::ifstream file(server.root / "aborted.txt");
            return std::string(std::istreambuf_iterator<char>(file), {});
        };
        ServerPacketThreadTest::Client late;
        late.neverJoins = true;
        EQUALS(late.Connect(server.port, "Late"), true);
        EQUALS(Pump(server, {&late}, [&] {
            return late.connected;
        }),
            true);
        ServerPacketThreadTest::Client player;
        EQUALS(Join(server, player, {&late}), true);
        Framework::Networking::RPC::ClientJoin join;
        late.net.SendRPC(join, late.server);
        EQUALS(Pump(server, {&late, &player}, [&] {
            return late.disconnected && !aborted().empty();
        }),
            true);
        PumpFor(server, {&player}, std::chrono::milliseconds(100));
        STREQUALS(aborted().c_str(), "Late full\n");
        server.Stop();
    });

    IT("leaves an entity a handler creates out of the resource whose script is running", {
        ServerPacketThreadTest::Server server;
        const bool up = server.Start("fw_packet_thread_owner");
        EQUALS(up, true);
        if (!up) {
            break;
        }
        // Entities made while a resource's script runs are the resource's, and go when it stops. A handler making
        // one at that moment is not that script.
        auto *resources    = server.GetScriptingModule()->GetResourceManager();
        server.claimForDemo = true;
        ServerPacketThreadTest::Client client;
        const bool in = Join(server, client);
        EQUALS(in, true);
        if (!in) {
            break;
        }
        EQUALS(server.Count(Framework::Networking::Replication::EntityTypeId<ServerPacketThreadTest::Avatar>()), static_cast<size_t>(1));
        // Stopping it takes what it owns with it.
        (void)resources->StopAll();
        EQUALS(server.Count(Framework::Networking::Replication::EntityTypeId<ServerPacketThreadTest::Avatar>()), static_cast<size_t>(1));
        EQUALS(server.Replication()->GetViewerId(client.Guid()) != 0, true);
        server.Stop();
    });

    IT("leaves an entity the tick creates out of the resource whose script was stopped for that tick", {
        ServerPacketThreadTest::Server server;
        const bool up = server.Start("fw_packet_thread_tick_owner");
        EQUALS(up, true);
        if (!up) {
            break;
        }
        PumpFor(server, {}, std::chrono::milliseconds(50));
        // A script stopped at a safe point for a tick is still, as far as the scripting side says, the one
        // running: said here for it, for the length of a tick in which the mod creates entities.
        auto *resources = server.GetScriptingModule()->GetResourceManager();
        resources->SetCurrentResourceContext("demo");
        server.spawnProps = 3;
        server.Update();
        const bool spawned = Pump(server, {}, [&] {
            return server.spawnProps == 0;
        });
        resources->SetCurrentResourceContext("");
        EQUALS(spawned, true);
        EQUALS(server.Count(Framework::Networking::Replication::EntityTypeId<ServerPacketThreadTest::Prop>()), static_cast<size_t>(3));
        // Stopping the resource takes what it owns with it, and these are not its.
        (void)resources->StopAll();
        EQUALS(server.Count(Framework::Networking::Replication::EntityTypeId<ServerPacketThreadTest::Prop>()), static_cast<size_t>(3));
        server.Stop();
    });

    IT("keeps ticking while a handler takes its time", {
        ServerPacketThreadTest::Server server;
        const bool up = server.Start("fw_packet_thread_slow");
        EQUALS(up, true);
        if (!up) {
            break;
        }
        ServerPacketThreadTest::Client client;
        const bool in = Join(server, client);
        EQUALS(in, true);
        if (!in) {
            break;
        }
        // Three times the bound, as 300 ms is to 100: a hosted runner with three cores stalls a thread for 150 ms on
        // its own, so both are stretched well clear of that.
        constexpr uint32_t kHandlerMs = 900;
        constexpr double kLongestGap  = 300.0;
        client.Send<ServerPacketThreadTest::Slow>(kHandlerMs);
        EQUALS(Pump(server, {&client}, [&] {
            return server.slowStarted.load() == 1;
        }),
            true);
        server.longestGapMs  = 0.0;
        const int ticksAtStart = server.ticks;
        EQUALS(Pump(server, {&client}, [&] {
            return server.slowDone.load() == 1;
        }),
            true);
        const int ticksDuring = server.ticks - ticksAtStart;
        fprintf(stderr, "server_packet_thread: longest gap between ticks %.1f ms over %d ticks while a handler slept %u ms\n", server.longestGapMs, ticksDuring, kHandlerMs);
        LESSER(server.longestGapMs, kLongestGap);
        // How many ticks fit in the handler's time is the runner's speed, not the packet thread's: Pump ticks back to
        // back, and a macOS runner takes 100-150 ms a tick. The gap bound is the guarantee; it implies this many.
        GREATEREQ(ticksDuring, static_cast<int>(kHandlerMs / kLongestGap));
        server.Stop();
    });

    IT("runs one connection's handlers in the order they were sent", {
        ServerPacketThreadTest::Server server;
        // The burst below is far past what a client may send; what is looked at is the order.
        server.messageLimits = {0u, 0u, 0u};
        const bool up        = server.Start("fw_packet_thread_order");
        EQUALS(up, true);
        if (!up) {
            break;
        }
        ServerPacketThreadTest::Client client;
        const bool in = Join(server, client);
        EQUALS(in, true);
        if (!in) {
            break;
        }
        constexpr uint32_t kCount = 1000;
        for (uint32_t i = 0; i < kCount; ++i) {
            client.Send<ServerPacketThreadTest::Note>(i);
            // In bursts, with ticks in between: the handlers run while the pass does.
            if (i % 100 == 99) {
                server.Update();
                client.Update();
            }
        }
        EQUALS(Pump(server, {&client}, [&] {
            const std::lock_guard guard(server.mutex);
            return server.notes.size() >= kCount;
        }),
            true);
        std::vector<uint32_t> notes;
        {
            const std::lock_guard guard(server.mutex);
            notes = server.notes;
        }
        EQUALS(notes.size(), static_cast<size_t>(kCount));
        uint32_t inOrder = 0;
        while (inOrder < notes.size() && notes[inOrder] == inOrder) {
            ++inOrder;
        }
        EQUALS(inOrder, kCount);
        server.Stop();
    });

    IT("applies inbound state while the pass serializes", {
        const ServerPacketThreadTest::InboundState run = ServerPacketThreadTest::RunInboundState("fw_packet_thread_state", 1, 0);
        EQUALS(run.up, true);
        EQUALS(run.joined, true);
        EQUALS(run.settled, true);
        fprintf(stderr, "server_packet_thread: client-owned counters advanced by at least %u and poses by %.1f over %d ticks, 1 client, no workers, 200 props replicating\n", run.leastAdvance, run.leastMoved, run.ticks);
        GREATER(run.leastAdvance, 5u);
        GREATER(run.leastMoved, 2.0f);
        EQUALS(run.props, static_cast<size_t>(200));
    });

    IT("applies inbound state from eight clients, with two replication threads", {
        const ServerPacketThreadTest::InboundState run = ServerPacketThreadTest::RunInboundState("fw_packet_thread_workers", 8, 2);
        EQUALS(run.up, true);
        EQUALS(run.joined, true);
        EQUALS(run.settled, true);
        fprintf(stderr, "server_packet_thread: client-owned counters advanced by at least %u and poses by %.1f over %d ticks, 8 clients, 2 replication threads, 200 props replicating\n", run.leastAdvance, run.leastMoved, run.ticks);
        GREATER(run.leastAdvance, 5u);
        GREATER(run.leastMoved, 2.0f);
        EQUALS(run.props, static_cast<size_t>(200));
    });

    IT("lets a handler raise an event with a handle held", {
        ServerPacketThreadTest::Server server;
        const bool up = server.Start("fw_packet_thread_held", R"(
            const fs = require('node:fs');
            Events.on('heldEvent', (text) => { fs.writeFileSync('$ROOT/held', text); });
        )");
        EQUALS(up, true);
        if (!up) {
            break;
        }
        ServerPacketThreadTest::Client client;
        const bool in = Join(server, client);
        EQUALS(in, true);
        if (!in) {
            break;
        }
        client.Send<ServerPacketThreadTest::Hold>();
        // Its content, not its existence: the file is there, empty, a moment before the script has written it.
        EQUALS(Pump(server, {&client}, [&] {
            std::string text;
            std::ifstream(server.Marker("held")) >> text;
            return text == "held" && server.holds.load() == 1;
        }),
            true);
        EQUALS(server.heldAvatar.load(), true);
        server.Stop();
    });

    IT("lets a handler pass the entity it holds to an event, wrapped for script", {
        ServerPacketThreadTest::Server server;
        const bool up = server.Start("fw_packet_thread_wrapped", R"(
            const fs = require('node:fs');
            Events.on('heldEvent', (text, player) => { fs.writeFileSync('$ROOT/wrapped', `${player.id}:${player.position.x}`); });
        )");
        EQUALS(up, true);
        if (!up) {
            break;
        }
        ServerPacketThreadTest::Client client;
        const bool in = Join(server, client);
        EQUALS(in, true);
        if (!in) {
            break;
        }
        const std::string expected = std::to_string(server.Replication()->GetViewerId(client.Guid())) + ":7";
        client.Send<ServerPacketThreadTest::Hold>(1);
        std::string seen;
        EQUALS(Pump(server, {&client}, [&] {
            seen.clear();
            std::ifstream(server.Marker("wrapped")) >> seen;
            return seen == expected;
        }),
            true);
        STREQUALS(seen.c_str(), expected.c_str());
        EQUALS(server.heldAvatar.load(), true);
        server.Stop();
    });

    IT("wraps an id that names no entity without throwing, and answers for it with nothing", {
        ServerPacketThreadTest::Server server;
        const bool up = server.Start("fw_packet_thread_ghost", R"(
            const fs = require('node:fs');
            // Refused for the id, not for a class that is not there.
            const why = (make) => { try { make(); return 'no'; } catch (error) { return String(error.message).includes('is not valid') ? 'yes' : 'other'; } };
            const refused = why(() => new Entity(999999)) + ',' + why(() => new Player(999999));
            fs.writeFileSync('$ROOT/refused', refused);
        )");
        EQUALS(up, true);
        if (!up) {
            break;
        }
        constexpr uint64_t kNobody = 999999;
        bool threw                 = false;
        bool wrapped               = false;
        float x                    = 1.0f;
        uint32_t virtualWorld      = 1;
        bool hasOwner              = true;
        std::string steamId        = "?";
        try {
            // Natively, as an event argument is built: no entity is asked for, so none has to be there.
            const Framework::Scripting::Builtins::Entity ghost(kNobody);
            x            = ghost.GetPosition().getX();
            virtualWorld = ghost.GetVirtualWorld();
            MafiaNet::PeerGuid owner = MafiaNet::UNASSIGNED_PEER_GUID;
            hasOwner                 = ghost.ResolveOwner(owner);
            const Framework::Scripting::Builtins::Player nobody(kNobody);
            steamId = nobody.GetSteamId();
            Framework::Scripting::EngineScope scope(server.GetScriptingModule()->GetEngine());
            wrapped = !server.WrapScriptPlayer(scope.Isolate(), kNobody).IsEmpty() && !server.WrapScriptEntity(scope.Isolate(), kNobody).IsEmpty();
        }
        catch (const std::exception &) {
            threw = true;
        }
        EQUALS(threw, false);
        EQUALS(wrapped, true);
        EQUALS(x, 0.0f);
        EQUALS(virtualWorld, 0u);
        EQUALS(hasOwner, false);
        STREQUALS(steamId.c_str(), "");
        // A script that names an entity itself is still told when there is none.
        std::string refused;
        EQUALS(Pump(server, {}, [&] {
            refused.clear();
            std::ifstream(server.Marker("refused")) >> refused;
            return refused == "yes,yes";
        }),
            true);
        STREQUALS(refused.c_str(), "yes,yes");
        server.Stop();
    });

    IT("lets a handler wait for the script thread once it has let go of its handle", {
        ServerPacketThreadTest::Server server;
        const bool up = server.Start("fw_packet_thread_run");
        EQUALS(up, true);
        if (!up) {
            break;
        }
        ServerPacketThreadTest::Client client;
        const bool in = Join(server, client);
        EQUALS(in, true);
        if (!in) {
            break;
        }
        const uint64_t avatarId = server.Replication()->GetViewerId(client.Guid());
        client.Send<ServerPacketThreadTest::Hold>(2);
        EQUALS(Pump(server, {&client}, [&] {
            return server.holds.load() == 1;
        }),
            true);
        EQUALS(server.heldAvatar.load(), true);
        EQUALS(server.ranOnScripts.load(), 1);
        uint32_t counter = 0;
        {
            const auto avatar = server.Replication()->GetWorld().Read<ServerPacketThreadTest::Avatar>(avatarId);
            counter           = avatar ? avatar.Get<ServerPacketThreadTest::Counter>()->value : 0;
        }
        EQUALS(counter, 4242u);
        server.Stop();
    });

    IT("calls no state-bag listener of a resource that a limit ended", {
        ServerPacketThreadTest::Server server;
        const bool up = server.Start("fw_packet_thread_ended", R"(
            const fs = require('node:fs');
            Events.on('watch', (id) => {
                new Entity(id).state.onChange('mood', (key, value) => fs.writeFileSync('$ROOT/mood' + value, 'heard'));
                new Entity(id).state.set('mood', 1);
                setTimeout(() => { for (;;) {} }, 1);
            });
        )");
        EQUALS(up, true);
        if (!up) {
            break;
        }
        ServerPacketThreadTest::Client client;
        const bool in = Join(server, client);
        EQUALS(in, true);
        if (!in) {
            break;
        }
        const uint64_t avatarId = server.Replication()->GetViewerId(client.Guid());
        std::atomic<bool> ended {false};
        {
            Framework::Scripting::EngineScope scope(server.GetScriptingModule()->GetEngine());
            server.GetScriptingModule()->GetEngine()->SetLimits({.timeMs = 300});
            // Told once the runtime is ended and before the resource is stopped, as its dependents' last handlers are.
            server.GetScriptingModule()->GetResourceManager()->AddOnScriptError([&](const std::string &, const std::string &) {
                const auto avatar = server.Replication()->GetWorld().Write<ServerPacketThreadTest::Avatar>(avatarId);
                if (avatar) {
                    Framework::Networking::Replication::StateBag::Set(avatar.Entity(), "mood", ServerPacketThreadTest::Server::Number(2));
                    ended = true;
                }
            });
            std::vector<v8::Local<v8::Value>> args {v8pp::to_v8(scope.Isolate(), static_cast<double>(avatarId))};
            server.GetScriptingModule()->GetResourceManager()->GetEvents().EmitReserved(scope.Isolate(), scope.Context(), "watch", args);
        }
        EQUALS(Pump(server, {&client},
                   [&] {
                       return ended.load();
                   }),
            true);
        EQUALS(std::filesystem::exists(server.Marker("mood1")), true);
        EQUALS(std::filesystem::exists(server.Marker("mood2")), false);
        server.Stop();
    });

    IT("runs a resource's state-bag listener on the script thread, whoever wrote the bag", {
        ServerPacketThreadTest::Server server;
        // A resource that listens to one entity's bag, and computes for most of its time.
        const bool up = server.Start("fw_packet_thread_listener", R"(
            const fs = require('node:fs');
            Events.on('watch', (id) => {
                new Entity(id).state.onChange('mood', (key, value) => {
                    noteThread();
                    fs.writeFileSync('$ROOT/mood', String(value));
                });
                fs.writeFileSync('$ROOT/watching', 'yes');
            });

            setInterval(() => { const end = Date.now() + 300; while (Date.now() < end) {} }, 350);
        )");
        EQUALS(up, true);
        if (!up) {
            break;
        }
        ServerPacketThreadTest::Client client;
        const bool in = Join(server, client);
        EQUALS(in, true);
        if (!in) {
            break;
        }
        const uint64_t avatarId = server.Replication()->GetViewerId(client.Guid());
        {
            Framework::Scripting::EngineScope scope(server.GetScriptingModule()->GetEngine());
            std::vector<v8::Local<v8::Value>> args {v8pp::to_v8(scope.Isolate(), static_cast<double>(avatarId))};
            server.GetScriptingModule()->GetResourceManager()->GetEvents().EmitReserved(scope.Isolate(), scope.Context(), "watch", args);
        }
        const auto marker = [&](const char *name) {
            std::string text;
            std::ifstream(server.Marker(name)) >> text;
            return text;
        };
        EQUALS(Pump(server, {&client}, [&] {
            return marker("watching") == "yes";
        }),
            true);

        // Written by a packet handler, under its handle.
        client.Send<ServerPacketThreadTest::Mood>(1);
        EQUALS(Pump(server, {&client}, [&] {
            return marker("mood") == "1";
        }),
            true);
        // And by the tick thread, which is this one.
        const auto before = ServerPacketThreadTest::Clock::now();
        {
            const auto avatar = server.Replication()->GetWorld().Write<ServerPacketThreadTest::Avatar>(avatarId);
            if (avatar) {
                Framework::Networking::Replication::StateBag::Set(avatar.Entity(), "mood", ServerPacketThreadTest::Server::Number(2));
            }
        }
        const double tickWriteMs = std::chrono::duration<double, std::milli>(ServerPacketThreadTest::Clock::now() - before).count();
        EQUALS(Pump(server, {&client}, [&] {
            return marker("mood") == "2";
        }),
            true);

        std::vector<std::thread::id> listeners;
        std::vector<std::thread::id> handlers;
        {
            const std::lock_guard guard(server.mutex);
            listeners = server.scriptCallThreads;
            handlers  = server.noteThreads;
        }
        EQUALS(listeners.size(), static_cast<size_t>(2));
        EQUALS(handlers.size(), static_cast<size_t>(1));
        if (listeners.size() != 2 || handlers.size() != 1) {
            break;
        }
        // Both times on one thread, which is neither the packet thread nor this one.
        EQUALS(listeners[0] == listeners[1], true);
        EQUALS(listeners[0] != handlers[0], true);
        EQUALS(listeners[0] != std::this_thread::get_id(), true);
        fprintf(stderr, "server_packet_thread: writing a listened state-bag key took %.2f ms in a packet handler and %.2f ms on the tick thread, beside a busy script\n", server.moodHandlerMs.load(), tickWriteMs);
        // Neither writer waited for the script, which computes 300 ms at a time.
        LESSER(server.moodHandlerMs.load(), 300.0);
        LESSER(tickWriteMs, 300.0);
        server.Stop();
    });

    IT("cuts a client's burst of script events at the limit, and leaves a client under it alone", {
        ServerPacketThreadTest::Server server;
        // Twenty at once and one more a second: a burst is cut where the test can count it.
        server.eventLimits[0] = 1.0;
        server.eventLimits[1] = 20.0;
        const bool up         = server.Start("fw_packet_thread_events");
        EQUALS(up, true);
        if (!up) {
            break;
        }
        ServerPacketThreadTest::Client noisy;
        ServerPacketThreadTest::Client quiet;
        const bool in = Join(server, noisy) && Join(server, quiet, {&noisy});
        EQUALS(in, true);
        if (!in) {
            break;
        }
        for (int i = 0; i < 60; ++i) {
            noisy.Emit("poke");
        }
        for (int i = 0; i < 10; ++i) {
            quiet.Emit("poke");
        }
        // A marker behind each client's events: once both are answered, every event before them was looked at.
        noisy.Send<ServerPacketThreadTest::Ping>(1);
        quiet.Send<ServerPacketThreadTest::Ping>(2);
        EQUALS(Pump(server, {&noisy, &quiet}, [&] {
            return !noisy.pongs.empty() && !quiet.pongs.empty();
        }),
            true);
        PumpFor(server, {&noisy, &quiet}, std::chrono::milliseconds(100));
        const int handled   = server.clientEvents.load();
        const uint64_t cut  = server.ClientEventsDropped();
        fprintf(stderr, "server_packet_thread: of 60 script events from one client and 10 from another, %d reached scripts and %llu were dropped\n", handled, static_cast<unsigned long long>(cut));
        // The quiet one's ten, and the noisy one's twenty plus what a second or two refilled.
        GREATEREQ(handled, 30);
        LESSEREQ(handled, 34);
        EQUALS(static_cast<uint64_t>(handled) + cut, static_cast<uint64_t>(70));
        EQUALS(noisy.disconnected, false);
        EQUALS(quiet.disconnected, false);
        server.Stop();
    });

    IT("carries a script event past 64 KiB whole, and cuts a client over its byte budget", {
        ServerPacketThreadTest::Server server;
        // Two of the large events at once and none more for a while; the event count is no limit here.
        server.eventByteLimits[0] = 1.0;
        server.eventByteLimits[1] = 450000.0;
        server.eventLimits[0]     = 100.0;
        server.eventLimits[1]     = 100.0;
        const bool up             = server.Start("fw_packet_thread_event_bytes");
        EQUALS(up, true);
        if (!up) {
            break;
        }
        ServerPacketThreadTest::Client client;
        const bool in = Join(server, client);
        EQUALS(in, true);
        if (!in) {
            break;
        }
        // RakString's 16-bit length once sent only the first 3392 bytes of this.
        const std::string large = "\"" + std::string(199998, 'x') + "\"";
        for (int i = 0; i < 3; ++i) {
            client.Emit("save", large);
        }
        client.Send<ServerPacketThreadTest::Ping>(1);
        EQUALS(Pump(server, {&client}, [&] {
            return !client.pongs.empty();
        }),
            true);
        PumpFor(server, {&client}, std::chrono::milliseconds(100));
        EQUALS(server.clientEvents.load(), 2);
        EQUALS(server.clientEventBytes.load(), large.size());
        EQUALS(server.ClientEventsDropped(), uint64_t {1});
        EQUALS(client.disconnected, false);
        server.Stop();
    });

    IT("drops a client that floods script events, and leaves the others alone", {
        ServerPacketThreadTest::Server server;
        server.eventLimits[0] = 1.0;
        server.eventLimits[1] = 20.0;
        // Script events have no flood limit of their own: this is the one on every message.
        server.messageLimits = {50u, 100u, 300u};
        const bool up        = server.Start("fw_packet_thread_flood");
        EQUALS(up, true);
        if (!up) {
            break;
        }
        ServerPacketThreadTest::Client flooder;
        ServerPacketThreadTest::Client bystander;
        const bool in = Join(server, flooder) && Join(server, bystander, {&flooder});
        EQUALS(in, true);
        if (!in) {
            break;
        }
        for (int i = 0; i < 2000; ++i) {
            flooder.Emit("poke");
        }
        EQUALS(Pump(server, {&flooder, &bystander}, [&] {
            return flooder.disconnected;
        }),
            true);
        STREQUALS(flooder.disconnectReason.c_str(), "Too many messages sent to the server.");
        // Twenty got through, and what a second or two refilled.
        LESSEREQ(server.clientEvents.load(), 24);
        // Nobody else pays for it.
        bystander.Emit("poke");
        bystander.Send<ServerPacketThreadTest::Ping>(3);
        EQUALS(Pump(server, {&bystander}, [&] {
            return !bystander.pongs.empty();
        }),
            true);
        EQUALS(bystander.disconnected, false);
        server.Stop();
    });

    IT("asks the server to stop, rather than joining itself, when a handler shuts it down", {
        ServerPacketThreadTest::Server server;
        const bool up = server.Start("fw_packet_thread_self_stop");
        EQUALS(up, true);
        if (!up) {
            break;
        }
        ServerPacketThreadTest::Client client;
        const bool in = Join(server, client);
        EQUALS(in, true);
        if (!in) {
            break;
        }
        client.Send<ServerPacketThreadTest::Hold>(3);
        client.Send<ServerPacketThreadTest::Ping>(9);
        // The handler returned, and the one behind it ran: nothing was torn down under them.
        EQUALS(Pump(server, {&client}, [&] {
            return server.holds.load() == 1 && !client.pongs.empty();
        }),
            true);
        // Run() has been told to stop, so it returns at once to whoever shuts the server down properly.
        const auto before = ServerPacketThreadTest::Clock::now();
        server.Run();
        const double runMs = std::chrono::duration<double, std::milli>(ServerPacketThreadTest::Clock::now() - before).count();
        LESSER(runMs, 1000.0);
        server.Stop();
    });

    IT("survives clients connecting and dropping in a storm", {
        ServerPacketThreadTest::Server server;
        const bool up = server.Start("fw_packet_thread_storm");
        EQUALS(up, true);
        if (!up) {
            break;
        }
        // Five clients, ten rounds each. A round ends at one of three points: connected and no more, joined, or
        // all the way in; so connections close at every stage of the way in, while others are on theirs.
        constexpr int kClients = 5;
        constexpr int kRounds  = 10;
        struct Storming {
            ServerPacketThreadTest::Client client;
            int round    = 0;
            bool waiting = false;
            ServerPacketThreadTest::Clock::time_point since {};
        };
        std::vector<std::unique_ptr<Storming>> storm;
        for (int i = 0; i < kClients; ++i) {
            storm.push_back(std::make_unique<Storming>());
        }
        // The clients are driven by a thread of their own, as they are processes of their own: leaving blocks for
        // a moment, and this thread's ticks are what is measured.
        std::atomic<int> cycles {0};
        std::atomic<bool> connectFailed {false};
        const auto started  = ServerPacketThreadTest::Clock::now();
        const auto deadline = started + std::chrono::seconds(60);
        // Spelled with `=`: MSVC reads `std::thread players([&] {` here as the start of a function declaration.
        auto players           = std::thread([&] {
            while (cycles.load() != kClients * kRounds && ServerPacketThreadTest::Clock::now() < deadline && !connectFailed.load()) {
                for (int i = 0; i < kClients; ++i) {
                    Storming &each = *storm[i];
                    if (each.round >= kRounds) {
                        continue;
                    }
                    if (!each.waiting) {
                        if (!each.client.Connect(server.port)) {
                            connectFailed = true;
                            break;
                        }
                        each.waiting = true;
                        each.since   = ServerPacketThreadTest::Clock::now();
                        continue;
                    }
                    each.client.Update();
                    const int stage = (each.round + i) % 3;
                    const bool reached = (stage == 0 && each.client.connected) || (stage == 1 && each.client.joined) || (stage == 2 && each.client.ready);
                    if (reached || each.client.disconnected) {
                        (void)each.client.net.Disconnect();
                        each.waiting = false;
                        ++each.round;
                        ++cycles;
                    }
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        });
        server.longestGapMs = 0.0;
        const int ticksAtStart = server.ticks;
        while (cycles.load() != kClients * kRounds && ServerPacketThreadTest::Clock::now() < deadline && !connectFailed.load()) {
            server.Update();
        }
        players.join();
        // Where a storm that did not finish stopped: each client still on its way, and the server's side of it.
        if (cycles.load() != kClients * kRounds) {
            for (int i = 0; i < kClients; ++i) {
                Storming &each = *storm[i];
                if (each.round >= kRounds) {
                    continue;
                }
                const double waitedMs = std::chrono::duration<double, std::milli>(ServerPacketThreadTest::Clock::now() - each.since).count();
                fprintf(stderr, "server_packet_thread: storm client %d stuck in round %d waiting for stage %d for %.0f ms: waiting %d connected %d joined %d ready %d readySignalled %d disconnected %d (%s), state %d, download %d, peer connections %u\n", i, each.round, (each.round + i) % 3,
                    waitedMs, each.waiting, each.client.connected, each.client.joined, each.client.ready, each.client.readySignalled, each.client.disconnected, each.client.disconnectReason.c_str(), static_cast<int>(each.client.net.GetConnectionState()),
                    each.client.net.IsInitialReplicationDownloadComplete(), each.client.net.GetPeer() ? static_cast<unsigned>(each.client.net.GetPeer()->NumberOfConnections()) : 0u);
                // MafiaNet's view of it on both ends: the client's session, and the server's connection entity. A
                // client whose Connect failed before it set replication up has no world to read.
                if (!each.client.net.GetReplicationManager()->HasWorld()) {
                    continue;
                }
                flecs::world &clientFlecs                 = each.client.net.GetReplicationManager()->Flecs();
                const MafiaNet::ecs::ClientStatus *status = clientFlecs.try_get<MafiaNet::ecs::ClientStatus>();
                const MafiaNet::PeerGuid guid             = each.client.Guid();
                int onServer = 0, authorized = 0, admitted = 0;
                server.Replication()->GetWorld().WithFlecs([&](flecs::world &) {
                    const flecs::entity connection = server.Replication()->FindClient(guid);
                    onServer                       = connection ? 1 : 0;
                    authorized                     = connection && connection.has<MafiaNet::ecs::AuthorizedClient>() ? 1 : 0;
                    admitted                       = connection && connection.has<MafiaNet::ecs::Admitted>() ? 1 : 0;
                });
                fprintf(stderr, "server_packet_thread: storm client %d in MafiaNet: client status %d, snapshot applied %d; on the server %d, authorized %d, admitted %d\n", i, status ? static_cast<int>(status->state) : -1, clientFlecs.has<MafiaNet::ecs::SnapshotApplied>() ? 1 : 0,
                    onServer, authorized, admitted);
            }
            fprintf(stderr, "server_packet_thread: storm server has %u connections, %u joined, %zu viewers; %d joined and %d left after being ready\n", server.Net()->GetPlayerCount(), server.Net()->GetJoinedPlayerCount(), server.Replication()->GetViewerIds().size(),
                server.connects.load(), server.disconnects.load());
        }
        const double stormGapMs = server.longestGapMs;
        const int stormTicks    = server.ticks - ticksAtStart;
        const double stormMs = std::chrono::duration<double, std::milli>(ServerPacketThreadTest::Clock::now() - started).count();
        EQUALS(connectFailed.load(), false);
        EQUALS(cycles.load(), kClients * kRounds);

        // Afterwards the server still answers, to a client that goes all the way in.
        ServerPacketThreadTest::Client last;
        const bool in = Join(server, last);
        EQUALS(in, true);
        if (!in) {
            break;
        }
        last.Send<ServerPacketThreadTest::Ping>(41);
        EQUALS(Pump(server, {&last}, [&] {
            return !last.pongs.empty();
        }),
            true);
        EQUALS(last.pongs.empty() ? 0u : last.pongs.front(), 41u);
        (void)last.net.Disconnect();

        // And nothing of anyone is left: no viewer, no avatar, no connection being replicated to.
        const bool cleared = Pump(server, {}, [&] {
            return server.Replication()->GetViewerIds().empty() && server.Replication()->GetWorld().WithFlecs([](flecs::world &flecs) {
                return flecs.count<MafiaNet::ecs::ConnectedClient>();
            }) == 0 && server.Net()->GetPlayerCount() == 0;
        });
        EQUALS(cleared, true);
        EQUALS(server.Replication()->GetViewerIds().size(), static_cast<size_t>(0));
        EQUALS(server.Count(Framework::Networking::Replication::EntityTypeId<ServerPacketThreadTest::Avatar>()), static_cast<size_t>(0));
        // Everyone the mod was told had joined, it was told had left.
        EQUALS(server.disconnects.load(), server.connects.load());
        fprintf(stderr, "server_packet_thread: %d connect/disconnect cycles took %.0f ms over %d ticks, longest gap between ticks %.1f ms; %d joined, %d left after being ready\n", cycles.load(), stormMs, stormTicks, stormGapMs,
            server.connects.load(), server.disconnects.load());
        server.Stop();
    });

    IT("gives a handler empty handles for a sender that has gone", {
        ServerPacketThreadTest::Server server;
        const bool up = server.Start("fw_packet_thread_gone");
        EQUALS(up, true);
        if (!up) {
            break;
        }
        ServerPacketThreadTest::Client blocker;
        ServerPacketThreadTest::Client leaver;
        const bool in = Join(server, blocker) && Join(server, leaver, {&blocker});
        EQUALS(in, true);
        if (!in) {
            break;
        }
        // The packet thread is kept inside a handler, so what arrives next waits in the queue.
        blocker.Send<ServerPacketThreadTest::Block>();
        EQUALS(Pump(server, {&blocker, &leaver}, [&] {
            return server.blocked.load();
        }),
            true);
        // Acknowledged by the server's network thread, which has by then put it in the queue the packet thread is
        // not reading: that very message, not just any packet.
        leaver.Send<ServerPacketThreadTest::Who>(0, MafiaNet::Reliability::ReliableOrderedWithAckReceipt);
        const bool queued = Pump(server, {&blocker, &leaver}, [&] {
            return leaver.acknowledged == 1;
        });
        EQUALS(queued, true);
        // The sender goes before its packet is handled, the way a script's kick takes a player out: its avatar
        // destroyed and its connection dropped, by this thread.
        const uint64_t avatarId = server.Replication()->GetViewerId(leaver.Guid());
        NEQUALS(avatarId, static_cast<uint64_t>(0));
        server.goneAvatar = avatarId;
        EQUALS(server.Replication()->GetWorld().Destroy(avatarId), true);
        server.Net()->KickPlayer(leaver.net.GetPeer()->GetMyGUID(), Framework::Networking::DisconnectionReason::KICKED);
        EQUALS(server.whos.load(), 0);
        server.release = true;
        EQUALS(Pump(server, {&blocker, &leaver}, [&] {
            return server.whos.load() == 1;
        }),
            true);
        EQUALS(server.whoAvatar.load(), static_cast<uint64_t>(0));
        EQUALS(server.whoHandleEmpty.load(), true);
        server.Stop();
    });

    IT("drops hostile packets and keeps draining", {
        ServerPacketThreadTest::Server server;
        const bool up = server.Start("fw_packet_thread_hostile");
        EQUALS(up, true);
        if (!up) {
            break;
        }
        ServerPacketThreadTest::Client client;
        const bool in = Join(server, client);
        EQUALS(in, true);
        if (!in) {
            break;
        }
        // An RPC nobody registered.
        MafiaNet::BitStream nobody;
        nobody.Write(static_cast<uint32_t>(1));
        client.net.SendRawRPC(FW_RPC_IDENTIFIER("Test::PacketThread::Nobody"), nobody, client.server);
        // A registered one whose payload stops after one byte of four.
        MafiaNet::BitStream truncated;
        truncated.Write(static_cast<uint8_t>(0xAB));
        client.net.SendRawRPC(ServerPacketThreadTest::Note::kIdentifier, truncated, client.server);
        // An id only MafiaNet may raise, hidden behind a timestamp: handled, it would close this connection.
        MafiaNet::BitStream forged;
        forged.Write(static_cast<MafiaNet::MessageID>(ID_TIMESTAMP));
        forged.Write(MafiaNet::GetTime());
        forged.Write(static_cast<MafiaNet::MessageID>(ID_DISCONNECTION_NOTIFICATION));
        client.net.GetPeer()->Send(&forged, MafiaNet::Priority::High, MafiaNet::Reliability::ReliableOrdered, 0, MafiaNet::UNASSIGNED_SYSTEM_ADDRESS, true);
        // Then one that is in order, and a question only a connection still open gets an answer to.
        client.Send<ServerPacketThreadTest::Note>(77);
        client.Send<ServerPacketThreadTest::Ping>(5);
        EQUALS(Pump(server, {&client}, [&] {
            return !client.pongs.empty();
        }),
            true);
        std::vector<uint32_t> notes;
        {
            const std::lock_guard guard(server.mutex);
            notes = server.notes;
        }
        // The truncated one never reached its handler: the only note is the one that was sent whole.
        EQUALS(notes.size(), static_cast<size_t>(1));
        EQUALS(notes.empty() ? 0u : notes.front(), 77u);
        EQUALS(client.disconnected, false);
        EQUALS(server.Replication()->GetViewerId(client.Guid()) != 0, true);
        server.Stop();
    });

    IT("shuts down while a handler is running", {
        ServerPacketThreadTest::Server server;
        const bool up = server.Start("fw_packet_thread_shutdown");
        EQUALS(up, true);
        if (!up) {
            break;
        }
        ServerPacketThreadTest::Client client;
        const bool in = Join(server, client);
        EQUALS(in, true);
        if (!in) {
            break;
        }
        client.Send<ServerPacketThreadTest::Slow>(600);
        // More behind it, which no handler may start on once the server is going down.
        for (uint32_t i = 0; i < 50; ++i) {
            client.Send<ServerPacketThreadTest::Note>(i);
        }
        EQUALS(Pump(server, {&client}, [&] {
            return server.slowStarted.load() == 1;
        }),
            true);
        const auto before = ServerPacketThreadTest::Clock::now();
        server.Stop();
        const double shutdownMs = std::chrono::duration<double, std::milli>(ServerPacketThreadTest::Clock::now() - before).count();
        fprintf(stderr, "server_packet_thread: shutdown with a handler asleep took %.0f ms\n", shutdownMs);
        LESSER(shutdownMs, 5000.0);
        // What the handler does is whole or not there: it began, so it finished, and nothing ran after it.
        EQUALS(server.slowStarted.load(), 1);
        EQUALS(server.slowDone.load(), 1);
        EQUALS(server.notes.size(), static_cast<size_t>(0));
    });
});
