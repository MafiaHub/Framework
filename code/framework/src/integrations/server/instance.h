/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2023, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include <networking/account_key.h>
#include <networking/packet_thread.h>
#include <networking/replication/replication_manager.h>
#include <networking/rpc/rpc_identifier.h>

#include <utils/safe_win32.h>

#include <utils/error.h>
#include <utils/result.h>

#include "admission_stats.h"
#include "asset_file_server.h"
#include "asset_paks/asset_pak_builder.h"
#include "client_package.h"
#include "connection_gate.h"
#include "devtools/tick_control.h"
#include "http/webserver.h"
#include "logging/logger.h"
#include "networking/engine.h"
#include "player_limits.h"
#include "script_thread.h"
#include "scripting/module.h"
#include "tick_breakdown.h"
#include "voice/server/voice_server.h"

#include <external/sentry/wrapper.h>

#include <nlohmann/json.hpp>

#include "services/masterlist.h"
#include "services/telemetry.h"
#include "utils/command_listener.h"
#include "utils/command_processor.h"
#include "utils/config.h"
#include "utils/config_schema.h"
#include <mafianet/types.h>

#include <devtools/devtools.h>
#include <utils/crypto.h>
#include <utils/fork_join_pool.h>
#include <utils/lifecycle.h>
#include <utils/task_scheduler.h>
#include <utils/token_bucket.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <sig.h>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace v8 {
    class Isolate;
    class Value;
    template <class T>
    class Local;
} // namespace v8

namespace cxxopts {
    class Options;
    class ParseResult;
} // namespace cxxopts

namespace Framework::Integrations::Server {
    struct ServerCommandSources;

    // Chat lines received from players since the server started.
    struct ChatStats {
        std::atomic<uint64_t> lines {0};
        std::atomic<uint64_t> commands {0};
    };

    struct InstanceOptions {
        std::string modSlug;
        std::string modHelpText;
        std::string modName;
        std::string modVersion;
        std::string modConfigFile = "server.json";
        // Mod-declared server.json keys, read from the file's "mod" object. Validated at Init, so a
        // bad config fails before the port opens rather than at the first connect. Fields marked
        // replicated are published to clients during the MafiaNet session handshake, which lands
        // before the asset phase and before the client reports a connection.
        Framework::Utils::ConfigSchema modConfigSchema;
        std::string resourcesPath = "resources";

        // Development mode: watch resource files and hot-reload on change.
        // Leave off in production.
        bool developmentMode = false;

        // A script handler, listener, export call or resource tick that spends at least this long in its own
        // script logs a warning naming the resource (server.json "slow-script-ms"; 0 turns the warnings off).
        int32_t slowScriptWarnMs = 50;

        // What one resource may use before it is stopped, or restarted when its errorBehavior says so; 0 turns a limit
        // off. The time a script runs without returning, in its own time (server.json "max-script-ms").
        int32_t maxScriptMs = 10'000;
        // Its JavaScript heap, at least 64 (server.json "max-script-heap-mb"). With 0 it is V8's own limit that stops it.
        int32_t maxScriptHeapMb = 1024;
        // The Workers it has running at once (server.json "max-script-workers").
        int32_t maxScriptWorkers = 64;

        // An RPC handler that holds the packet thread at least this long logs a warning, at most once a second
        // (server.json "slow-packet-handler-ms"; 0 turns the warnings off). It delays the packets behind it.
        int32_t slowPacketHandlerWarnMs = 10;

        // Messages one client may send, whatever they are (chat, script events, the mod's own RPCs): `messageRate`
        // a second, with bursts of up to `messageBurst`. One over that is dropped before it is decoded. More than
        // `messageFloodRate` within a second, dropped ones included, closes the connection. Replication and
        // voice do not count. Well above what a game sends: a mod whose client sends an RPC every frame raises
        // them. A rate of 0 turns that limit off. See NetworkServer::SetMessageLimit.
        uint32_t messageRate      = 250;
        uint32_t messageBurst     = 500;
        uint32_t messageFloodRate = 1000;

        // Script events a client may raise on the server (Events.emitServer), within the limit above:
        // `clientEventRate` a second, with bursts of up to `clientEventBurst`. An event over that is
        // dropped and counted. The defaults are FiveM's for its network events. A rate of 0 turns that
        // limit off.
        double clientEventRate  = 50.0;
        double clientEventBurst = 200.0;
        // The bytes those events may carry, names and payloads together: `clientEventByteRate` a second,
        // bursts of up to `clientEventByteBurst`. Parsing them is the script thread's time. An event over
        // it is dropped and counted like one over the event rate. Keep the burst at least
        // EmitScriptEvent::kMaxPayloadBytes, or the largest events never get through.
        double clientEventByteRate  = 1024.0 * 1024.0;
        double clientEventByteBurst = 4.0 * 1024.0 * 1024.0;

        // Threads beside the tick thread (server.json "replication-threads" and "background-threads", or
        // the flags of the same names). Negative, the default, sizes them to the host's cores (see
        // Utils::ThreadBudget); 0 keeps that work on the tick thread.
        // Replication: the game's own per-tick loops (MafiaNet runs the replication pass itself).
        int32_t replicationThreads = -1;
        // Background: blocking work such as packaging a hot-reloaded resource.
        int32_t backgroundThreads = -1;

        // What a resource's asset paks may carry, one lane per folder (`<resource>/<lane>/`). Null
        // ships none. See AssetPakBuilder.
        std::shared_ptr<const Utils::StreamedAssets::Policy> assetPakPolicy;

        // networked game metadata (required)
        std::string gameName;
        std::string gameVersion;

        bool verifyBuildToken = true; // false bypasses the build/version mismatch challenge

        // Deployment salt keying every RPC identifier (see networking/rpc/rpc_identifier.h). Must be
        // the same on client and server; a release build sets it from its own secret.
        uint64_t rpcIdentifierSalt = Framework::Networking::RPC::kDefaultIdentifierSalt;

        // Crash reporting (Sentry). Empty DSN leaves it disabled; the value is project-specific.
        std::string sentryDSN;
        // Directory holding crashpad_handler(.exe); the Sentry cache is created beneath it.
        // Empty -> current working directory.
        std::string sentryModulePath;
        // Release identifier; empty -> derived from gameName + gameVersion.
        std::string sentryRelease;
        // Deployment environment ("retail" / "dev" / "ci"); empty leaves it unset.
        std::string sentryEnvironment;
        // Extra files registered before sentry_init.
        std::vector<std::string> sentryAttachments;

        std::string bindHost;
        std::string bindSecretKey;
        std::string bindMapName;
        int32_t bindPort;
        std::string bindPassword;

        // http(s) base URLs clients fetch resource packages and asset paks from (<url>/<file>), such as
        // CDNs the operator mirrors the staged files (and their .chunks lists) to; several are separated
        // by whitespace or commas and tried in order. Clients fall back to the game port. Empty: the
        // game port only.
        std::string assetDownloadUrl;

        // What a cache in front of this server (one of assetDownloadUrl) sends in X-Download-Token to
        // fetch the files it lacks from /files/ on the game port. Empty: only connected players may.
        std::string downloadOriginSecret;

        // Connections admitted beyond maxPlayers to download and start resources: a player takes one of
        // the maxPlayers slots only when it joins the world, so a join burst does not fill the server
        // with downloads. 0 keeps every admitted connection on a player slot.
        int32_t maxDownloading = 0;

        // Secret the resource package key is derived from (with modSlug). Empty: the server token
        // (bindSecretKey). Changing it changes every package hash, so clients download them again.
        std::string packageSecret;
        bool bindPublicServer = true;

        // How long playerConnecting handlers may take to settle before the connection is turned
        // away. Each PendingConnection.update() restarts it for that connection.
        int32_t admissionTimeoutMs = 30000;

        // Connections waiting on playerConnecting are held by MafiaNet in a pool of their own, beside
        // the maxPlayers slots: they take no player slot and are not counted as online. The pool bounds
        // how many may wait at once, and how many of those one IP address may hold (0: unbounded).
        // Wider than MafiaNet's 16 bits so Init can refuse a value past them instead of wrapping it.
        int32_t pendingConnections           = 32;
        int32_t pendingConnectionsPerAddress = 4;

        // Connection requests one IP address may make: `connectionAttemptBurst` at once, then
        // `connectionAttemptRate` a second. Checked before anything else, the account signature
        // included. Raise them for many players behind one address (a LAN event); 0 rate: unlimited.
        double connectionAttemptRate  = Framework::Networking::AccountProofVerifier::kSourceRate;
        double connectionAttemptBurst = Framework::Networking::AccountProofVerifier::kSourceBurst;

        // MafiaHub Services
        struct Services {
            std::string apiUrl        = "https://api.mafiahub.dev";
            std::string masterlistUrl = "";
            // Where the server reports what it measures about itself (ServerTelemetry below), and how often.
            std::string telemetryUrl         = "https://telemetry.mafiahub.dev";
            int32_t telemetryIntervalSeconds = 60;
            // The file noting which versions run and whether the server shut down, so the next start can report a
            // crash. Empty: telemetry_state_<port>.json in the working directory.
            std::string telemetryStatePath;
        } services;

        // Report the server's own measurements to MafiaHub: players, tick time, script and memory use, and the
        // Framework and mod version (docs/server_telemetry.md). Only a server with a token (bindSecretKey) reports,
        // listed or not. `"telemetry": false` in the config file turns it off.
        bool telemetry = true;

        int32_t maxPlayers;
        int32_t maxPlayersHardCap = 0; // compiled-in ceiling neither the config file nor a script can raise; 0 = uncapped
        std::string httpServeDir;

        bool enableSignals;

        // Lets an agent on this machine inspect and change the running server, and run code in it
        // (docs/devtools.md). For development: never on a server players use. --devtools turns it on
        // too, and server.json cannot. Either only works in a build that has them: devtoolsFactory.
        bool devtools = false;
        // Integrations::Server::CreateDevtools (devtools/server_commands.h), in the mod's development builds. A
        // program that never names it does not contain the devtools, whatever its command line says.
        std::unique_ptr<Framework::Devtools::Devtools> (*devtoolsFactory)(const ServerCommandSources &) = nullptr;
        // What the agent's tools for this server are named after; two running at once need two names.
        std::string devtoolsName = "server";

        // update intervals and streaming
        struct WorldConfig {
            float tickInterval = 0.016667f;
            // Interest-grid extent (see Networking::Replication::ReplicationManager::ConfigureGrid): square
            // world bounds and cell size in world units. Defaults match the grid's own — size them to
            // the playable area, or entities beyond the bounds clamp into edge cells and degrade
            // border interest queries.
            float streamCellSize = 100.0f;
            float streamWorldMin = -10000.0f;
            float streamWorldMax = 10000.0f;
        } worldConfig;

        // args
        int argc;
        char **argv;
    };

    // Settings resolve lowest to highest: InstanceOptions defaults, then the config document, then
    // the command line. Each layer only touches the keys it actually carries.
    // The resource package key: stable for the same mod slug and secret, so it needs no storage.
    Framework::Utils::Crypto::Key DerivePackageKey(const InstanceOptions &opts);
    void AddCommandLineOptions(cxxopts::Options &options, const InstanceOptions &opts);
    void ApplyConfigDocument(const nlohmann::json &document, InstanceOptions &opts);
    void ApplyCommandLine(const cxxopts::ParseResult &result, InstanceOptions &opts);

    // Connection metadata handed to the player-connect callback so the game can create and fully
    // populate the player's avatar (nickname, slot index, identity ids) instead of leaving spawn-time
    // fields at their defaults. accountId is proven (networking/account_key.h); every other id is
    // client-reported and unverified, and empty when absent.
    struct PlayerConnectionData {
        MafiaNet::PeerGuid guid {};
        uint16_t playerIndex = MafiaNet::UNASSIGNED_PLAYER_INDEX; // the connection's dense slot
        std::string nickname;
        std::string accountId;
        std::string hardwareID;
        std::string steamId;
        std::string epicId;
        std::string discordId;
        std::string discordName;
        std::string language; // BCP 47 tag of the player's game
    };

    class Instance: public Framework::Lifecycle {
      private:
        std::atomic<bool> _shuttingDown;
        // Raised by signals and console commands, read by Run(). Neither may
        // tear modules down while a tick still uses them; the caller shuts down
        // on the main thread after Run() returns.
        std::atomic<bool> _stopRequested = false;
        // Set after the initial StartAll; gates runtime broadcasts to clients.
        bool _resourcesBooted = false;
        std::chrono::steady_clock::time_point _nextTick {};
        std::chrono::steady_clock::time_point _lastHitchWarnAt {};
        uint32_t _suppressedHitches = 0;
        // The run of ticks that each overran the interval, if the last one did: how many, since when, and the
        // longest the scripts waited for the world during it since it was last warned about.
        uint32_t _overrunTicks = 0;
        std::chrono::steady_clock::time_point _overrunSince {};
        std::chrono::steady_clock::time_point _lastOverrunWarnAt {};
        double _overrunScriptsWaitedMs = 0.0;
        TickBreakdown _lastTick;

        // Null unless InstanceOptions::devtools. _ticks is only used with them.
        std::unique_ptr<Framework::Devtools::Devtools> _devtools;
        TickControl _ticks;
        AdmissionStats _admissionStats;
        ChatStats _chatStats;
        // Seconds, what the devtools set (tick.setRate); 0: WorldConfig::tickInterval holds. Read on every thread.
        std::atomic<double> _tickIntervalOverride {0.0};
        double GetTickInterval() const;
        void SetTickInterval(double seconds);
        void InitDevtools();

        // What the server started with. The limits a script can raise while it runs are in _limits.
        InstanceOptions _opts;
        PlayerLimits _limits;
        // Makes room in the network for what _limits is raised to.
        Utils::Result<void, Error> MakeRoom(int32_t maxPlayers, int32_t maxPendingConnections);

        std::unique_ptr<Scripting::ServerScriptingModule> _scriptingModule;
        std::unique_ptr<Networking::Engine> _networkingEngine;
        std::unique_ptr<HTTP::Webserver> _webServer;
        std::unique_ptr<Utils::Config> _fileConfig;
        // Resolved mod config and the subset that goes on the wire. Held separately so the
        // replicated view cannot drift from what was declared replicated.
        nlohmann::json _modConfig;
        std::string _replicatedModConfig;
        std::unique_ptr<Services::MasterlistConnector> _masterlist;
        std::unique_ptr<Services::TelemetryConnector> _telemetry;
        // Connections waiting on playerConnecting, as the script thread last counted them: the gate is its own.
        std::atomic<int32_t> _telemetryPendingConnections {0};
        // Tick thread only. Players who joined the world, counted once a second: the count is a sorted copy of the
        // peer's roster, too much to make on every tick for a number reported once a minute. Counted on the tick
        // thread because the peer is its to use: the script thread outlives the peer when the server shuts down.
        int32_t _telemetryPlayers = 0;
        std::chrono::steady_clock::time_point _telemetryPlayersAt {};
        // Script thread only: when the runtimes were last handed to _telemetry.
        std::chrono::steady_clock::time_point _telemetryRuntimesAt {};
        void InitTelemetry();
        // Script thread: the gate and the runtimes' statistics can be read nowhere else.
        void SampleTelemetryOnScriptThread();
        // Tick thread, once `tick` is complete.
        void RecordTelemetryTick(const TickBreakdown &tick);
        std::unique_ptr<Utils::CommandListener> _commandListener;
        std::unique_ptr<Utils::CommandProcessor> _commandProcessor;
        // Not owned; the reporter is process-wide.
        External::Sentry::Wrapper *_crashReporter = nullptr;
        // Proximity voice relay. Value member: it holds no resources until Init attaches it to
        // the peer, so a mod that never enables voice pays nothing beyond the empty maps.
        Voice::VoiceServer _voiceServer;
        // Reused every tick so the drain never allocates.
        std::vector<Voice::TalkingChange> _voiceTalkingChanges;
        std::vector<Voice::TierChange> _voiceTierChanges;
        // Where each connection is on its way into the world. Under this mutex, which is held across
        // no call. Which connections joined (hold a player slot) is MafiaNet's player roster
        // (NetworkServer::AcceptPlayer).
        mutable std::mutex _connectionsMutex;
        std::unordered_set<uint64_t> _armedSpawnBarrierGuids;
        std::unordered_set<uint64_t> _readyPlayerGuids;

        // What each connection has left of its script-event allowance. The packet thread's own: read
        // where the events are handled and forgotten where the disconnection is.
        struct ClientEventLimit {
            Utils::TokenBucket events;
            Utils::TokenBucket bytes;
        };
        std::unordered_map<uint64_t, ClientEventLimit> _clientEventLimits;
        std::atomic<uint64_t> _clientEventsDropped {0};
        uint64_t _clientEventsDroppedSinceWarning = 0;
        std::chrono::steady_clock::time_point _nextClientEventWarning {};
        // Whether this event of that connection may go on to the scripts. A client that floods is NetworkServer's to
        // drop (SetMessageLimit).
        bool AllowClientEvent(uint64_t guid, size_t bytes);

        // Holds each authenticated connection until the playerConnecting handlers answer.
        ConnectionGate _connectionGate;
        // Checks the account signature on every connection request, before the gate sees it. Built in
        // Init, from the options' attempt limits.
        std::optional<Framework::Networking::AccountProofVerifier> _accountProofs;
        // Reused every tick so the drain never allocates.
        std::vector<AdmissionDecision> _admissionDecisions;

        // Loaded from (or written to) the staging directory; sent with the resource list.
        Utils::Crypto::Key _packageKey {};
        std::string _packageKeyHex;
        bool _packageKeyReady = false;
        std::unordered_map<std::string, std::string> _packageHashes;
        std::unordered_map<std::string, uint64_t> _packageSizes;
        AssetFileServer _assetFileServer;

        // Each running resource's asset paks, staged and served beside the packages.
        AssetPakBuilder _assetPakBuilder;
        std::unordered_map<std::string, std::vector<Framework::Networking::RPC::AssetPakInfo>> _assetPaks;

        // What the resource list says about one resource: its package hash and asset paks.
        Framework::Networking::RPC::ResourceInfo DescribeResource(const std::string &name, const std::string &version) const;
        // Every running resource a client needs: those with client scripts, and those shipping assets only.
        std::vector<Framework::Networking::RPC::ResourceInfo> DescribeClientResources() const;

        void InitEndpoints();
        void InitNetworkingMessages();
        // Calls a mod's override where a packet is handled. One that throws is logged and the packet
        // thread carries on with what the Framework does next for that connection: thrown out of
        // RakPeer::Receive it would end the thread and the process.
        static void GuardOverride(const char *name, uint64_t guid, const fu2::function<void() const> &call);
        // A connection request arrived: hand it to the admission gate, or admit it at once when no
        // script gates connections. Refused outright when it carries no identity.
        void OnSessionRequest(MafiaNet::RakNetGUID guid, const std::optional<Framework::Networking::RPC::ClientIdentity> &identity);
        // Let a waiting request in, if a player slot is free; the connection then becomes real on both
        // sides and the usual build check, resource list and join follow.
        void AdmitSession(MafiaNet::RakNetGUID guid, uint64_t request);
        // Runs once per tick, after scripting: acts on what the gate settled.
        void ApplyAdmissionDecisions();
        void RecordAdmission(uint64_t guid, const char *outcome, const std::string &reason = {});
        // What could not be packaged, and why; the rest is served.
        std::vector<ClientRepublish::Failure> PublishClientAssets();
        // What the asset file server serves: published name -> staged file. Kept so one resource
        // can be republished without rebuilding the rest.
        std::unordered_map<std::string, std::filesystem::path> _servedFiles;
        // The resources clients never receive, as of the last full publish. A change to this set
        // changes other packages' manifests, so it decides whether a single republish is enough.
        std::set<std::string> _serverOnlyResources;

        std::set<std::string> CollectServerOnlyResources() const;

        // Publishing one resource to clients is cut in three so the slow part can leave the tick
        // thread: what to build is read off the resource here (Plan), built anywhere (RunClientPublish:
        // its package beside the served one, its asset paks under new names), and only then recorded,
        // put in place and served, here again (Record). Nothing the server has announced changes
        // before Record.
        struct ClientPublishJob {
            std::string name;
            std::optional<ClientPackageRequest> package;
            std::optional<std::filesystem::path> pakFolder;
        };
        struct ClientPublish {
            bool wantsPackage = false;
            ClientPackage package;
            bool wantsPaks = false;
            // The paks could not be built: not the same as a resource that ships none. What it served before stays.
            bool paksFailed = false;
            AssetPakBuilder::Prepared paks;
        };
        ClientPublishJob PlanClientPublish(const std::string &name, const std::string &stagingDir);
        // Numbers the builds, so two of one resource never share the file they write.
        uint64_t _publishSerial = 0;
        static ClientPublish RunClientPublish(const ClientPublishJob &job, const AssetPakBuilder &paks);
        // Why some of it could not be published; empty when all of it was.
        std::string RecordClientPublish(const std::string &name, ClientPublish built, size_t &packagedFiles);
        // After one resource (re)started at runtime: rebuilt alone on a background thread when nothing
        // else can have changed, and announced to clients once it is served; the whole set, at once,
        // otherwise.
        void RepublishClientResource(const std::string &name);
        // Everything built and served again; clients are told about `restarted` and whatever else changed.
        ClientRepublish RepublishEverything(const std::string &restarted = {});
        void FinishRepublish(const std::string &name, ClientPublish built);
        // Tell connected clients a resource's files changed. Only after they are served. False when there is nothing to
        // tell: no client files, or none that could be packaged.
        bool AnnounceResourceRefresh(const std::string &name);
        // While everything is published again: what each resource's package and paks were before, to put back for a
        // resource whose own could not be rebuilt. Empty otherwise.
        std::unordered_map<std::string, std::pair<std::string, uint64_t>> _packagesBefore; // hash, size
        std::unordered_map<std::string, std::vector<Framework::Networking::RPC::AssetPakInfo>> _assetPaksBefore;
        // Resources being rebuilt in the background, and those that changed again meanwhile.
        std::unordered_set<std::string> _publishing;
        std::unordered_set<std::string> _publishAgain;
        // Directory the built .fwpak containers are staged in for the streamer to upload.
        std::string GetPackageStagingDir() const;
        // A client resource started or was hot-reloaded: republish it, then re-sync connected clients.
        void BroadcastResourceRefresh(const std::string &name);
        // Tell connected clients to stop a client resource.
        void BroadcastResourceStop(const std::string &name);
        void SendResourceStop(const Framework::Scripting::Resource &resource);
        void InitCommandListener();
        bool LoadConfigFromJSON();
        // Publish the replicated subset as this peer's session payload. Called once, before the
        // networking engine starts accepting connections.
        void PublishSessionConfig();
        // server.json as it would be written on a first run: framework keys from the current
        // options, mod keys from the schema defaults.
        nlohmann::json BuildDefaultConfigFile() const;
        void RegisterScriptingBuiltins(Framework::Scripting::Engine *);

        void HandleCommand(std::string_view command);
        void EmitConsoleCommand(const std::string &command, const std::vector<std::string> &args);
        // Runs once per tick, after the relay's own update has retired the talkers who went
        // quiet: talking edges, and the tier switches players asked for.
        void DispatchVoiceChanges();
        // Subscription raising entityStateChange; released on shutdown.
        Framework::Networking::Replication::StateChangeHandle _stateBagEvents = Framework::Networking::Replication::kInvalidStateChangeHandle;

        // The thread scripts run on. A tick has the world from its first line to its last, and so does
        // the thread that runs Init() and Shutdown().
        std::unique_ptr<ScriptThread> _scriptThread;
        bool _worldHeld = false;
        // The thread packets are handled on: RPC handlers, inbound entity state, connections opening
        // and closing. It does not take the world; see Networking::PacketThread.
        Framework::Networking::PacketThread _packetThread;
        // What a tick owes scripts, once per tick interval, on their thread.
        void ScriptRound();
        // The scripting half of Init(), on the script thread. Empty on success.
        std::string InitScripting(Framework::Networking::Replication::ReplicationManager *replication);

        // Declared last, so they are stopped first: background work reads the asset pak builder above.
        // The replication pass and the game's own per-tick loops share the workers; the tick thread
        // is one of their lanes.
        std::unique_ptr<Utils::ForkJoinPool> _tickWorkers;
        std::unique_ptr<Utils::TaskScheduler> _scheduler;

      public:
        Instance();
        ~Instance();

        [[nodiscard]] Utils::Result<void, Error> Init(InstanceOptions &);
        void Shutdown() override;

        // Client script events dropped by the rate limit since the server started.
        uint64_t ClientEventsDropped() const {
            return _clientEventsDropped.load(std::memory_order_relaxed);
        }

        // Where the last tick's time went, by phase, and how long scripts waited for the world. The slow-tick
        // warnings print it.
        const TickBreakdown &GetLastTickBreakdown() const {
            return _lastTick;
        }

        // To add the mod's own commands and events, in PostInit or PostScriptInit. Null when they are off, and
        // the usual case.
        Framework::Devtools::Devtools *GetDevtools() const {
            return _devtools.get();
        }

        // Override what you need; this is the whole extension surface (no Set*Callback setters).
        // Order: Init -> PostInit -> PostScriptInit; tick: Update -> PostUpdate; Shutdown -> PreShutdown.
        virtual void PostInit() {}
        virtual void PostScriptInit() {}
        virtual void PostUpdate() {}
        virtual void PreShutdown() {}
        // Called for every scripting runtime as it is set up: each resource's, when it starts, and
        // the tick and packet threads' own. It declares bindings, and builds the mod's handle classes
        // (T::GetClass(isolate)) so that wrapping an entity later is a lookup. It runs under the lock
        // that keeps binding declarations apart (Scripting::CatalogWriteLock): it must not ask the
        // world for a handle, and should run no script.
        virtual void ModuleRegister(Framework::Scripting::Engine *engine) {
            (void)engine;
        }

        // The five below are called where the packet that caused them is handled, on the packet
        // thread, with no entity held: an override reaches entities through `world`, by handle
        // (networking/replication/world.h), and anything else it touches guards itself.
        // OnPlayerDisconnect is called once for every player OnPlayerConnect was called for, ready or
        // not, however the connection ended (left, kicked, lost), before anything kept for it is
        // dropped: its avatar (GetViewerId) and its identity (GetPeerIdentity) are still there, and
        // the avatar is destroyed after the override returns. Not at shutdown, for those still
        // connected: see PreShutdown.
        virtual void OnPlayerConnect(const PlayerConnectionData &data, Framework::Networking::Replication::World &world) {
            (void)data, (void)world;
        }
        virtual void OnPlayerReady(MafiaNet::PeerGuid guid, Framework::Networking::Replication::World &world) {
            (void)guid, (void)world;
        }
        virtual void OnPlayerDisconnect(MafiaNet::PeerGuid guid, Framework::Networking::Replication::World &world) {
            (void)guid, (void)world;
        }
        // Plain lines -> OnChatMessage; '/' lines -> OnChatCommand (command + whitespace-split args).
        virtual void OnChatMessage(uint64_t senderNetworkId, const std::string &text, Framework::Networking::Replication::World &world) {
            (void)senderNetworkId, (void)text, (void)world;
        }
        virtual void OnChatCommand(uint64_t senderNetworkId, const std::string &text, const std::string &command, const std::vector<std::string> &args, Framework::Networking::Replication::World &world) {
            (void)senderNetworkId, (void)text, (void)command, (void)args, (void)world;
        }
        // A player started or stopped talking; also emitted as the "playerVoiceStart" /
        // "playerVoiceStop" events. Derived from relayed frames, so it tracks speech rather than
        // the push-to-talk key, and the stop trails the last frame by kTalkingTimeoutMs. A
        // disconnect ends talking without a stop; clean up on OnPlayerDisconnect too.
        virtual void OnPlayerVoiceStateChanged(uint64_t networkId, bool talking) {
            (void)networkId, (void)talking;
        }

        // A console line no built-in command claimed; also emitted as the "consoleCommand" event.
        virtual void OnConsoleCommand(const std::string &text, const std::string &command, const std::vector<std::string> &args) {
            (void)text, (void)command, (void)args;
        }

        // A client emitted a scripted event up (Events.emitServer); dispatch it to Events.onClient as
        // (player, payload). Override WrapScriptPlayer to change the player object.
        virtual void OnClientEvent(uint64_t senderNetworkId, const std::string &eventName, const std::string &payloadJson);

        // The player object passed to onClient handlers. Default is the base Player builtin. Not every
        // object it makes is used: when a collection (Players, a query) wrapped the player first, this
        // is called once for that player and isolate to compare classes, and its object is discarded
        // if the class is the one the collection wrapped. An override whose class differs from the
        // collection's replaces the kept object each time one follows the other, so a script then
        // sees a new object: have both wrap the same class.
        virtual v8::Local<v8::Value> WrapScriptPlayer(v8::Isolate *isolate, uint64_t networkId);

        // The entity object passed to entityStateChange handlers, for any replicated entity rather
        // than a player. Default is the base Entity builtin; a game with handles of its own overrides
        // this to hand scripts the specific one.
        virtual v8::Local<v8::Value> WrapScriptEntity(v8::Isolate *isolate, uint64_t networkId);

        // The player's one object in the isolate, which is what the Framework hands to handlers: what
        // WrapScriptPlayer answered for it before, or answers now (WrapperCache). For a game's own events.
        v8::Local<v8::Value> ScriptPlayer(v8::Isolate *isolate, uint64_t networkId);

        void Update() override;

        void Run();

        void OnSignal(sig_signal_t);

        // Parse a received chat line and dispatch it to OnChatMessage / OnChatCommand.
        void HandleIncomingChat(uint64_t senderNetworkId, const std::string &text, Framework::Networking::Replication::World &world);

        // As the server started: maxPlayers and pendingConnections may have been raised since (GetPlayerLimits).
        InstanceOptions &GetOptions() {
            return _opts;
        }

        // How many players and waiting connections the server takes now, and raising them while it runs.
        PlayerLimits &GetPlayerLimits() {
            return _limits;
        }

        // The resolved "mod" object: declared defaults filled in, types and allowed values already
        // checked, so a declared key always reads back as its declared type.
        Framework::Utils::ConfigView GetModConfig() const {
            return Framework::Utils::ConfigView(&_modConfig);
        }

        Scripting::ServerScriptingModule *GetScriptingModule() const {
            return _scriptingModule.get();
        }

        External::Sentry::Wrapper *GetCrashReporter() const {
            return _crashReporter;
        }

        Networking::Engine *GetNetworkingEngine() const {
            return _networkingEngine.get();
        }

        HTTP::Webserver *GetWebserver() const {
            return _webServer.get();
        }

        // Scripts run on a thread of their own. Code on the tick thread (PostUpdate) and on the packet
        // thread (RPC handlers, the On* overrides above) raises events as it always did, and they are
        // carried to that thread; for anything else that ends in script, this runs `task` there, with
        // the world: it may open an EngineScope, call into resources and touch the world like tick
        // code. Before Init() and after Shutdown() it runs at once.
        void PostToScripts(Utils::TaskScheduler::Task task);
        // The same, and waits for it. From the tick thread the world may have changed when it returns.
        // Not from inside a handle's scope: the task may need the entity held, so the call logs and
        // aborts, as EmitReservedSync does. Let go first (Ref::Reset), or use PostToScripts.
        void RunOnScriptThread(Utils::TaskScheduler::Task task);

        // Blocking work goes here instead of into the tick: RunInBackground for the work, with a
        // completion that runs on the tick thread, at the top of a later tick.
        Utils::TaskScheduler *GetScheduler() const {
            return _scheduler.get();
        }

        // For a loop of independent iterations inside PostUpdate: Run() spreads it over the
        // replication workers and returns when every iteration has run.
        Utils::ForkJoinPool *GetTickWorkers() const {
            return _tickWorkers.get();
        }

        // Register a custom command with the command processor
        Utils::Result<std::string, Utils::CommandProcessorError> RegisterCommand(std::string_view name, std::initializer_list<cxxopts::Option> options, const Utils::CommandProc &proc, const std::string &desc) {
            return _commandProcessor->RegisterCommand(name, options, proc, desc);
        }
        Utils::Result<std::string, Utils::CommandProcessorError> RegisterCommand(std::string_view name, std::vector<cxxopts::Option> options, const Utils::CommandProc &proc, const std::string &desc) {
            return _commandProcessor->RegisterCommand(name, options, proc, desc);
        }
        void RemoveCommand(std::string_view name) {
            _commandProcessor->RemoveCommand(name);
        }

        /** The asset paks the server ships, to check a path a script names against them. */
        const AssetPakBuilder &GetAssetPaks() const {
            return _assetPakBuilder;
        }
    };
} // namespace Framework::Integrations::Server
