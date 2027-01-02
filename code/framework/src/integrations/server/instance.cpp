/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2023, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "instance.h"

#include "devtools/server_commands.h"
#include "integrations/shared/scripting/state_bag_events.h"

#include <scripting/resource/resource_packager.h>
#include <utils/crypto.h>
#include <utils/package/package.h>
#include <utils/streamed_assets/transfer.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>

#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <tuple>

#include "core_modules.h"

#include "integrations/shared/rpc/emit_script_event.h"
#include "networking/replication/entities/text_label_entity.h"
#include "networking/replication/replication_manager.h"
#include "networking/rpc/chat_message.h"
#include "networking/rpc/client_identity.h"
#include "networking/rpc/client_join.h"
#include "networking/rpc/client_spawn_ready.h"
#include "networking/rpc/resource_refresh.h"
#include "networking/rpc/server_resources.h"
#include "networking/rpc/server_spawn_ready.h"
#include "networking/rpc/voice_settings.h"

#include "networking/connection.h"

#include "scripting/builtins/events.h"
#include "scripting/builtins/player.h"
#include "scripting/builtins/text_label.h"
#include "scripting/engine_scope.h"
#include "scripting/node_engine.h"
#include "scripting/resource/resource_manager.h"

#include <httplib.h>
#include <nlohmann/json.hpp>
#include <v8pp/convert.hpp>

#include "utils/command_processor.h"
#include "utils/config_schema.h"
#include "utils/path.h"
#include "utils/profiler.h"
#include "utils/string_utils.h"
#include "utils/thread_budget.h"
#include "utils/time.h"
#include "utils/version.h"

#include "cxxopts.hpp"
#include <cppfs/FileHandle.h>
#include <cppfs/fs.h>
#include <csignal>
#include <thread>

#ifdef _WIN32
#include <timeapi.h>
#endif

namespace Framework::Integrations::Server {
    namespace {
        constexpr double kTickHitchWarnMs = 100.0;

        // How much longer MafiaNet keeps a waiting connection request than the gate takes to time it
        // out, so the player always gets the gate's reason rather than a silent drop.
        constexpr uint32_t kAdmissionTimeoutMarginMs = 15000;

        // MafiaNet keeps the pending pool's sizes, and numbers its connections, in 16 bits.
        constexpr uint16_t kMaxPendingConnections = 65535;
        constexpr int64_t kMaxConnections         = 65535;

        // Downloads never take the last web workers: the info endpoint and the mod's routes share the pool.
        constexpr size_t kWorkersKeptFromDownloads = 4;

        // A joining player holds a web worker for the whole download, so one per connection slot keeps a join
        // burst out of the queue.
        size_t WebWorkersFor(int32_t connectionSlots) {
            return static_cast<size_t>(std::clamp(connectionSlots, 8, 256));
        }

        // A cache's transfers are beside the players' and take none of their workers.
        size_t OriginWorkers(const InstanceOptions &options) {
            return options.downloadOriginSecret.empty() ? 0 : AssetFileServer::kMaxOriginTransfers;
        }

        // Node's own start-up and the bindings take some 10 MB of it before a resource runs anything.
        constexpr int32_t kMinScriptHeapMb = 64;

        // How long one write of an asset file may block on its receiver before the transfer is cut.
        constexpr std::chrono::seconds kAssetWriteTimeout {120};

        // What a player reads when the server refuses without a script having said anything.
        constexpr const char *kServerFullReason   = "The server is full.";
        // Bytes of a chat line the devtools' event log keeps.
        constexpr const char *kUnidentifiedReason = "Your client could not be identified. Update it and try again.";
        constexpr double kTickHitchWarnIntervalMs = 1000.0;

        // Ticks that each took longer than their interval, one after the other for this long, are said: no single
        // one is a hitch, but a server in that state ticks slower than it is set to and leaves its scripts only
        // the turn they are owed between two ticks (Utils::WorldLock).
        constexpr double kTickOverrunWarnAfterMs    = 1000.0;
        constexpr double kTickOverrunWarnIntervalMs = 10000.0;

        // The default 15.6 ms Windows sleep quantum would hold the tick to ~32 Hz. Restored on every
        // exit from Run(), unwinding included.
        struct TimerResolutionScope {
#ifdef _WIN32
            TimerResolutionScope() {
                timeBeginPeriod(1);
            }
            ~TimerResolutionScope() {
                timeEndPeriod(1);
            }
#else
            TimerResolutionScope()  = default;
            ~TimerResolutionScope() = default;
#endif
            TimerResolutionScope(const TimerResolutionScope &)            = delete;
            TimerResolutionScope &operator=(const TimerResolutionScope &) = delete;
        };
    } // namespace

    Instance::Instance(): _shuttingDown(false) {
        _networkingEngine = std::make_unique<Networking::Engine>();
        _webServer        = std::make_unique<HTTP::Webserver>();
        _fileConfig       = std::make_unique<Utils::Config>();
        _scriptingModule  = std::make_unique<Scripting::ServerScriptingModule>();
        _masterlist       = std::make_unique<Services::MasterlistConnector>();
        _telemetry        = std::make_unique<Services::TelemetryConnector>();
        _commandListener  = std::make_unique<Utils::CommandListener>();
        _commandProcessor = std::make_unique<Utils::CommandProcessor>();
        _crashReporter    = &External::Sentry::GetCrashReporter();
    }

    Instance::~Instance() {
        sig_detach(this);
        // Still pinging when Init() failed after starting it and nobody called Shutdown().
        if (_masterlist->IsInitialized()) {
            _masterlist->Shutdown();
        }
        _telemetry->Shutdown();
    }

    Utils::Result<void, Error> Instance::MakeRoom(int32_t maxPlayers, int32_t maxPendingConnections) {
        const int64_t connectionSlots = static_cast<int64_t>(maxPlayers) + _opts.maxDownloading;
        if (connectionSlots > kMaxConnections) {
            return Error("maxplayers and max-downloading must add up to at most " + std::to_string(kMaxConnections) + " (got " + std::to_string(maxPlayers) + " and " + std::to_string(_opts.maxDownloading) + ")");
        }
        if (auto raised = _networkingEngine->GetNetworkServer()->RaiseLimits(static_cast<int32_t>(connectionSlots), maxPendingConnections); !raised) {
            return raised;
        }
        const size_t webWorkers = WebWorkersFor(static_cast<int32_t>(connectionSlots));
        if (_webServer->RaiseWorkerCount(webWorkers + OriginWorkers(_opts))) {
            _assetFileServer.RaiseMaxTransfers(webWorkers - kWorkersKeptFromDownloads);
        }
        else {
            // The players are let in all the same; more of them wait for their download.
            Logging::GetLogger(FRAMEWORK_INNER_SERVER)->warn("The host would not start more web workers: as many downloads run at once as before");
        }
        return {};
    }

    Utils::Result<void, Error> Instance::Init(InstanceOptions &opts) {
        _opts = opts;

        if (opts.gameName.empty() || opts.gameVersion.empty()) {
            return Error("Game name and version are required");
        }

        // Crash reporting comes up first so its handler is installed before anything else can fault.
        // An entry-point InitCrashReporter already installed it; this is then a no-op and only the
        // decoration below applies.
        if (_crashReporter && !opts.sentryDSN.empty()) {
            External::Sentry::InitOptions sentryOpts;
            sentryOpts.dsn         = opts.sentryDSN;
            sentryOpts.handlerPath = opts.sentryModulePath.empty() ? "." : opts.sentryModulePath;
            sentryOpts.release     = opts.sentryRelease.empty() ? opts.gameName + "@" + opts.gameVersion : opts.sentryRelease;
            sentryOpts.environment = opts.sentryEnvironment;
            sentryOpts.attachments = opts.sentryAttachments;
            if (auto sentryResult = External::Sentry::InitCrashReporter(sentryOpts); !sentryResult) {
                Logging::GetLogger(FRAMEWORK_INNER_SERVER)->warn("Crash reporting disabled: {}", sentryResult.GetError().message);
            }
            else {
                static_cast<void>(_crashReporter->SetGameInformation({opts.gameName, opts.gameVersion + " / mod " + opts.modVersion}));
                _crashReporter->SetTag("net.role", "server");
                _crashReporter->SetTag("build.game_version", opts.gameVersion);
                _crashReporter->SetTag("build.mod_version", opts.modVersion);

                auto *reporter = _crashReporter;
                Logging::GetInstance()->SetLogForwarder([reporter](int level, const std::string &name, const std::string &message) {
                    External::Sentry::Level mapped = External::Sentry::Level::Info;
                    if (level >= spdlog::level::critical) {
                        mapped = External::Sentry::Level::Fatal;
                    }
                    else if (level >= spdlog::level::err) {
                        mapped = External::Sentry::Level::Error;
                    }
                    else if (level >= spdlog::level::warn) {
                        mapped = External::Sentry::Level::Warning;
                    }
                    reporter->AddBreadcrumb(name, message, mapped);
                });

                Logging::GetLogger(FRAMEWORK_INNER_SERVER)->info("Crash reporting initialized");
            }
        }

        CoreModules::SetTickInterval(opts.worldConfig.tickInterval);

        // First level is argument parser, because we might want to overwrite stuffs
        cxxopts::Options options(_opts.modSlug, _opts.modHelpText);
        AddCommandLineOptions(options, _opts);

        // Try to parse and return if anything wrong happened
        const auto result = options.parse(_opts.argc, _opts.argv);

        // If help was specified, just print the help and exit
        if (result.count("help")) {
            std::cout << options.help() << std::endl;
            exit(0);
        }

        // Allow mod to specify custom JSON config file name
        if (result.count("config")) {
            _opts.modConfigFile = result["config"].as<std::string>();
        }

        // Before a default config is written with it, which the next start would refuse.
        if (_opts.maxScriptHeapMb > 0 && _opts.maxScriptHeapMb < kMinScriptHeapMb) {
            return Error("maxScriptHeapMb must be 0 (off) or at least " + std::to_string(kMinScriptHeapMb) + " (got " + std::to_string(_opts.maxScriptHeapMb) + ")");
        }

        // Load JSON config if present
        if (!LoadConfigFromJSON()) {
            return Error("Failed to parse JSON config file '" + _opts.modConfigFile + "'");
        }

        ApplyCommandLine(result, _opts);

        if (_opts.bindHost.empty()) {
            return Error("bindHost is required");
        }
        if (_opts.bindPort <= 0 || _opts.bindPort > 65535) {
            return Error("bindPort must be in the range 1-65535 (got " + std::to_string(_opts.bindPort) + ")");
        }
        if (_opts.maxPlayers <= 0) {
            return Error("maxPlayers must be greater than 0 (got " + std::to_string(_opts.maxPlayers) + ")");
        }
        // MafiaNet keeps 255 bytes and silently drops the rest, so a longer one would be a different
        // password from the one the operator wrote, and nobody could type the one it enforces.
        {
            // Normalised to one space-separated list the client splits the same way.
            std::string urls;
            for (const std::string &url : Framework::Utils::StreamedAssets::SplitUrlList(_opts.assetDownloadUrl)) {
                if (url.rfind("http://", 0) != 0 && url.rfind("https://", 0) != 0) {
                    return Error("download-url entries must start with http:// or https:// (got '" + url + "')");
                }
                urls += (urls.empty() ? "" : " ") + url;
            }
            _opts.assetDownloadUrl = urls;
        }
        if (_opts.maxDownloading < 0) {
            return Error("max-downloading must be 0 or more (got " + std::to_string(_opts.maxDownloading) + ")");
        }
        // 0 would turn MafiaNet's pool off and put waiting connections back on player slots.
        if (_opts.pendingConnections < 1 || _opts.pendingConnections > kMaxPendingConnections) {
            return Error("pending-connections must be in the range 1-65535 (got " + std::to_string(_opts.pendingConnections) + ")");
        }
        if (_opts.pendingConnectionsPerAddress < 0 || _opts.pendingConnectionsPerAddress > kMaxPendingConnections) {
            return Error("pending-connections-per-address must be in the range 0-65535 (got " + std::to_string(_opts.pendingConnectionsPerAddress) + ")");
        }
        if (_opts.bindPassword.size() > 255) {
            return Error("password must be at most 255 bytes (got " + std::to_string(_opts.bindPassword.size()) + ")");
        }
        if (_opts.maxPlayersHardCap > 0 && _opts.maxPlayers > _opts.maxPlayersHardCap) {
            Logging::GetLogger(FRAMEWORK_INNER_SERVER)->warn("maxplayers {} exceeds this build's hard cap; running with {}", _opts.maxPlayers, _opts.maxPlayersHardCap);
            _opts.maxPlayers = _opts.maxPlayersHardCap;
        }

        _limits.Init(_opts.maxPlayers, _opts.pendingConnections, _opts.maxPlayersHardCap, [this](int32_t maxPlayers, int32_t maxPendingConnections) {
            return MakeRoom(maxPlayers, maxPendingConnections);
        });

        // Initialize the logging instance with the mod slug name
        Logging::GetInstance()->SetLogName(_opts.modSlug);

        // The host's cores, shared out before anything starts a thread of its own. This thread is the
        // tick thread: it owns the scheduler, so completions and tick-thread routes run in Update().
        // Packets are handled on a thread of their own, started last (see the end of Init).
        const Utils::ThreadBudget threads = Utils::ThreadBudget::For(std::thread::hardware_concurrency(), _opts.replicationThreads, _opts.backgroundThreads);
        _tickWorkers                      = std::make_unique<Utils::ForkJoinPool>(threads.replicationWorkers);
        _scheduler                        = std::make_unique<Utils::TaskScheduler>(threads.backgroundWorkers);
        CoreModules::SetTickWorkers(_tickWorkers.get());
        CoreModules::SetTaskScheduler(_scheduler.get());
        _scriptingModule->SetPlatformThreads(threads.scriptPlatformThreads);

        // From here to the end of Init() this thread has the world, as a tick has: what Init() sets up is
        // not seen half-made by a script that is already running.
        _scriptThread = std::make_unique<ScriptThread>(_opts.worldConfig.tickInterval);
        _scriptThread->LockWorld();
        _worldHeld = true;

        // Initialize our networking engine
        // MafiaNet drops a request nobody answers; the gate always answers first, with a reason.
        Framework::Networking::AdmissionSettings admission;
        admission.pendingConnections           = static_cast<uint16_t>(_opts.pendingConnections);
        admission.pendingConnectionsPerAddress = static_cast<uint16_t>(_opts.pendingConnectionsPerAddress);
        _accountProofs.emplace(Framework::Networking::AccountProofVerifier::kMaxRemembered, _opts.connectionAttemptRate, _opts.connectionAttemptBurst);
        admission.sessionTimeoutMs             = static_cast<uint32_t>(std::max(_opts.admissionTimeoutMs, 1)) + kAdmissionTimeoutMarginMs;
        // Downloading connections live beside the player slots: the transport takes them all, the join
        // (ClientJoin) is where maxPlayers is enforced.
        const int32_t connectionSlots = _opts.maxPlayers + _opts.maxDownloading;
        if (auto netResult = _networkingEngine->Init(_opts.bindHost, _opts.bindPort, connectionSlots, _opts.bindPassword, admission); !netResult) {
            return netResult;
        }

        // Same port number as the game, over TCP: MafiaNet only binds it for UDP.
        const size_t webWorkers = WebWorkersFor(connectionSlots);
        _webServer->SetWorkerCount(webWorkers + OriginWorkers(_opts));
        // A pak takes minutes on a slow link and a receiver may stall for a while in between; the
        // transfer is given up only once a write has made no headway for this long.
        _webServer->SetWriteTimeout(kAssetWriteTimeout);
        if (_webServer->Init(_opts.bindHost, _opts.bindPort, _opts.httpServeDir) != HTTP::WebserverError::WEBSERVER_NONE) {
            return Error("Failed to start the HTTP server on TCP " + _opts.bindHost + ":" + std::to_string(_opts.bindPort));
        }
        CoreModules::SetWebserver(_webServer.get());
        _webServer->SetTickThreadScheduler(_scheduler.get());
        _assetFileServer.Register(webWorkers - kWorkersKeptFromDownloads, _opts.downloadOriginSecret);

        CoreModules::SetNetworkPeer(_networkingEngine->GetNetworkServer());

        // Before any peer can connect, so the very first handshake already carries it.
        PublishSessionConfig();

        // The networked world is the replication manager owned by the peer; the tick runs its pass.
        auto *replication = _networkingEngine->GetNetworkServer()->GetReplicationManager();
        CoreModules::SetReplication(replication);
        if (replication) {
            replication->ConfigureGrid(_opts.worldConfig.streamCellSize, _opts.worldConfig.streamWorldMin, _opts.worldConfig.streamWorldMax);
            // A text label streams exactly as far as it draws. Held to its own range, labels are
            // filed apart and never widen what every other viewer queries.
            replication->SetInterestUsesEntityRange(Framework::Networking::Replication::EntityTypeId<Framework::Networking::Replication::Entities::TextLabelEntity>(), true);
            // The avatar of a connection that ended is destroyed by replication, in the pass that
            // follows the handling of its disconnection packet: the mod is told there, first (see
            // SetOnPlayerDisconnectCallback in InitNetworkingMessages).
        }

        // Voice relay: attaches RakVoice to the live peer, so it must come up after the networking
        // engine. Failure is not fatal — the server simply runs without voice.
        if (_voiceServer.Init(_networkingEngine->GetNetworkServer())) {
            CoreModules::SetVoiceServer(&_voiceServer);
        }
        else {
            Logging::GetLogger(FRAMEWORK_INNER_SERVER)->warn("Voice relay unavailable; voice chat disabled");
        }

        if (!_opts.bindPublicServer || !_masterlist->Init(_opts.services.masterlistUrl, _opts.bindSecretKey)) {
            Logging::GetLogger(FRAMEWORK_INNER_SERVER)->warn("Server will not be announced to masterlist");
        }

        InitTelemetry();

        // Init the signals handlers if enabled
        if (_opts.enableSignals) {
            sig_attach(SIGINT, sig_slot(this, &Instance::OnSignal), sig_ctx_sys());
            sig_attach(SIGTERM, sig_slot(this, &Instance::OnSignal), sig_ctx_sys());
        }

        // Register the default endpoints
        InitEndpoints();

        // Initialize default messages
        InitNetworkingMessages();

        // Initialize command listener
        InitCommandListener();

        if (_opts.devtools) {
            InitDevtools();
        }

        // Initialize mod subsystems
        PostInit();

        // Every runtime is made, run and freed on the script thread.
        if (auto *engine = _scriptingModule->GetEngine()) {
            engine->SetRunGate(_scriptThread.get());
        }
        ScriptThread::Hooks hooks;
        hooks.round = [this] {
            ScriptRound();
        };
        hooks.runUntil = [this](std::chrono::steady_clock::time_point until, std::chrono::steady_clock::duration slice) {
            return _scriptingModule->RunScriptsUntil(until, slice);
        };
        hooks.wake = [this] {
            _scriptingModule->InterruptScripts();
        };
        _scriptThread->Start(std::move(hooks));
        std::string scriptingError;
        RunOnScriptThread([&] {
            scriptingError = InitScripting(replication);
        });
        if (!scriptingError.empty()) {
            return Error(scriptingError);
        }

        // This thread ticks: the runtime it builds script values in is the tick's, by name rather
        // than by being what a thread that bound nothing gets.
        if (auto *engine = _scriptingModule->GetEngine()) {
            engine->BindOffThreadRuntime("tick");
        }

        // Last: a handler may raise an event, which needs the runtimes made just above, and every
        // handler the mod registered in PostInit and PostScriptInit is in place.
        _packetThread.Start(*_networkingEngine->GetNetworkServer(), [this] {
            if (auto *engine = _scriptingModule->GetEngine()) {
                engine->BindOffThreadRuntime("packet");
            }
        });

        if (_devtools) {
            _devtools->Start();
        }

        Logging::GetLogger(FRAMEWORK_INNER_SERVER)->flush();
        Logging::GetLogger(FRAMEWORK_INNER_SERVER)->info("Host:\t{}", _opts.bindHost);
        Logging::GetLogger(FRAMEWORK_INNER_SERVER)->info("Port:\t{}", _opts.bindPort);
        Logging::GetLogger(FRAMEWORK_INNER_SERVER)->info("Max Players:\t{}", _opts.maxPlayers);
        Logging::GetLogger(FRAMEWORK_INNER_SERVER)->info("Password:\t{}", _opts.bindPassword.empty() ? "none" : "required");
        Logging::GetLogger(FRAMEWORK_INNER_SERVER)
            ->info("Threads:\t{} cores: tick, network, packet, {} replication, {} background, {} script platform, {} web", std::thread::hardware_concurrency(), threads.replicationWorkers, threads.backgroundWorkers, threads.scriptPlatformThreads, webWorkers);
        Logging::GetLogger(FRAMEWORK_INNER_SERVER)->info("{} Server successfully started", _opts.modName);
        Logging::GetLogger(FRAMEWORK_INNER_SERVER)->flush();

        _initialized  = true;
        _shuttingDown = false;
        return {};
    }

    void Instance::InitDevtools() {
        if (_opts.devtoolsFactory == nullptr) {
            Logging::GetLogger(FRAMEWORK_INNER_SERVER)->error("This build has no devtools: it was made without InstanceOptions::devtoolsFactory (docs/devtools.md)");
            return;
        }
        const auto replication = [this] {
            return _networkingEngine->GetNetworkServer()->GetReplicationManager();
        };
        const ServerCommandSources sources {.options = _opts,
            .ticks                                   = _ticks,
            .network                                 = *_networkingEngine->GetNetworkServer(),
            .voice                                   = _voiceServer,
            .gate                                    = _connectionGate,
            .limits                                  = _limits,
            .admissions                              = _admissionStats,
            .chat                                    = _chatStats,
            .files                                   = _assetFileServer,
            .replication                             = replication,
            .resources =
                [this] {
                    return _scriptingModule->GetResourceManager();
                },
            .engine =
                [this] {
                    return _scriptingModule->GetEngine();
                },
            .clientEventsDropped =
                [this] {
                    return ClientEventsDropped();
                },
            .tickInterval =
                [this] {
                    return GetTickInterval();
                },
            .setTickInterval =
                [this](double seconds) {
                    SetTickInterval(seconds);
                },
            .spawned =
                [this](uint64_t guid) {
                    const std::lock_guard guard(_connectionsMutex);
                    return _readyPlayerGuids.contains(guid);
                },
            .offer =
                [this] {
                    return DescribeClientResources();
                },
            .refreshOffer =
                [this] {
                    return RepublishEverything();
                }};
        _devtools = _opts.devtoolsFactory(sources);
    }

    void Instance::InitTelemetry() {
        // The token is what the endpoint knows the server by: without one there is nobody to report as.
        if (!_opts.telemetry || _opts.bindSecretKey.empty()) {
            return;
        }
        Services::TelemetryOptions options;
        options.endpoint        = _opts.services.telemetryUrl;
        options.intervalSeconds = _opts.services.telemetryIntervalSeconds;
        // Per port: two servers started from one directory must not read each other's last run.
        options.statePath = !_opts.services.telemetryStatePath.empty() ? _opts.services.telemetryStatePath : fmt::format("telemetry_state_{}.json", _opts.bindPort);
        if (_telemetry->Init(_opts.bindSecretKey, {Utils::Version::rel, Utils::Version::git, _opts.modVersion}, options)) {
            Logging::GetLogger(FRAMEWORK_INNER_SERVER)->info("Telemetry: this server reports its performance (players, tick time, script and memory use, versions) to MafiaHub. Set \"telemetry\": false in {} to turn it off", _opts.modConfigFile);
        }
    }

    void Instance::SampleTelemetryOnScriptThread() {
        if (!_telemetry->IsInitialized()) {
            return;
        }
        _telemetryPendingConnections = static_cast<int32_t>(_connectionGate.WaitingCount());

        // The monitor samples heaps once a second, and a report leaves once a minute: every few seconds is plenty.
        constexpr auto kRuntimesEvery = std::chrono::seconds(5);
        const auto now                = std::chrono::steady_clock::now();
        auto *engine                  = _scriptingModule ? _scriptingModule->GetEngine() : nullptr;
        if (engine == nullptr || !engine->IsInitialized() || now - _telemetryRuntimesAt < kRuntimesEvery) {
            return;
        }
        _telemetryRuntimesAt = now;
        std::vector<Services::TelemetryRuntime> runtimes;
        for (const auto &stats : engine->GetRuntimeStats()) {
            runtimes.push_back({stats.name, stats.scriptSeconds, stats.scriptMsMaxTick, stats.gcMsPerSecond, stats.gcPauses, stats.heapUsedBytes, stats.heapLimitBytes, stats.externalBytes, stats.slowReports});
        }
        _telemetry->RecordRuntimes(std::move(runtimes));
    }

    void Instance::RecordTelemetryTick(const TickBreakdown &tick) {
        if (!_telemetry->IsInitialized()) {
            return;
        }
        FW_PROFILE_SCOPE_N("Server::Telemetry");
        // Those who joined the world, as maxPlayers counts them: a connection still downloading is not a player yet.
        if (const auto now = std::chrono::steady_clock::now(); now - _telemetryPlayersAt >= std::chrono::seconds(1)) {
            _telemetryPlayersAt = now;
            auto *net           = _networkingEngine ? _networkingEngine->GetNetworkServer() : nullptr;
            _telemetryPlayers   = net ? static_cast<int32_t>(net->GetJoinedPlayerCount()) : 0;
        }
        Services::TelemetryTick report;
        report.players            = _telemetryPlayers;
        report.maxPlayers         = _limits.GetMaxPlayers();
        report.pendingConnections = _telemetryPendingConnections;
        report.admitted           = _admissionStats.admitted;
        report.refused            = _admissionStats.refused;
        report.handlerFailed      = _admissionStats.handlerFailed;
        report.timedOut           = _admissionStats.timedOut;
        report.full               = _admissionStats.full;
        report.abandoned          = _admissionStats.abandoned;
        report.rateLimited        = _admissionStats.rateLimited;
        report.badIdentity        = _admissionStats.badIdentity;
        const double interval     = GetTickInterval();
        report.tickRate           = interval > 0.0 ? 1.0 / interval : 0.0;
        report.totalMs            = tick.totalMs;
        report.scriptsMs          = tick.scriptsMs;
        report.replicationMs      = tick.replicationPassMs;
        report.networkMs          = tick.networkMs;
        report.gameMs             = tick.gameMs;
        report.otherMs            = tick.otherMs;
        report.scriptsWaitedMs    = tick.scriptsWaitedMs;
        _telemetry->Record(report);
    }

    double Instance::GetTickInterval() const {
        const double set = _tickIntervalOverride;
        return set > 0.0 ? set : _opts.worldConfig.tickInterval;
    }

    void Instance::SetTickInterval(double seconds) {
        _tickIntervalOverride = seconds;
        CoreModules::SetTickInterval(seconds);
        _scriptThread->SetTickInterval(seconds);
    }

    std::string Instance::InitScripting(Framework::Networking::Replication::ReplicationManager *replication) {
        const auto sdkCallback = [this](Framework::Scripting::Engine *engine) {
            this->RegisterScriptingBuiltins(engine);
        };

        // Initialize the scripting engine
        _scriptingModule->SetResourcesPath(_opts.resourcesPath);
        _scriptingModule->SetDevMode(_opts.developmentMode);
        _scriptingModule->SetModVersion(_opts.modVersion);
        _scriptingModule->SetMaxPlayers([this] {
            return _limits.GetMaxPlayers();
        });
        // A host that fills the options in code may pass a negative one: off, like 0.
        Framework::Scripting::ScriptLimits limits;
        limits.timeMs    = std::max(_opts.maxScriptMs, 0);
        limits.heapBytes = static_cast<uint64_t>(std::max(_opts.maxScriptHeapMb, 0)) << 20;
        limits.workers   = std::max(_opts.maxScriptWorkers, 0);
        _scriptingModule->GetEngine()->SetLimits(limits);
        if (_scriptingModule->Init(sdkCallback) != Framework::Scripting::ScriptingError::SCRIPTING_NONE) {
            return "Failed to initialize the scripting engine";
        }
        if (auto *engine = _scriptingModule->GetEngine()) {
            engine->GetMonitor().SetSlowThresholdMs(_opts.slowScriptWarnMs);
            // What the tick thread and the packet thread each build their script values in, so neither waits for a
            // script to do it, nor for the other.
            for (const char *name : {"tick", "packet"}) {
                if (!engine->CreateOffThreadRuntime(name)) {
                    return std::string("Failed to create the ") + name + " thread's scripting runtime: " + engine->GetLastError();
                }
            }
        }

        CoreModules::SetScriptingModule(_scriptingModule.get());

        _connectionGate.Init(_scriptingModule.get(), _networkingEngine->GetNetworkServer(), std::chrono::milliseconds(std::max(_opts.admissionTimeoutMs, 1)));
        CoreModules::SetConnectionGate(&_connectionGate);
        CoreModules::SetPlayerLimits(&_limits);

        // A resource owns the entities it spawns; they are destroyed when it stops.
        if (replication) {
            auto *resourceManager = _scriptingModule->GetResourceManager();
            replication->SetOnEntityCreated([resourceManager](uint64_t networkId) {
                resourceManager->OnEntityCreated(networkId);
            });
            replication->SetOnEntityDestroyed([resourceManager](uint64_t networkId) {
                resourceManager->OnEntityDestroyed(networkId);
            });
            // Not through that callback, which a game may replace with its own.
            replication->GetWorld().WithFlecs([](flecs::world &world) {
                Framework::Scripting::Builtins::Entity::ForgetDestroyed(world);
            });
        }

        _stateBagEvents = Integrations::Shared::Scripting::InstallStateBagEvents([this](v8::Isolate *isolate, uint64_t networkId) {
            return WrapScriptEntity(isolate, networkId);
        });

        PostScriptInit();

        // Every entity type and protocol the mod registered (PostInit, PostScriptInit) is in: freeze the
        // protocol and start replicating over the started peer. Before any resource runs, so that every
        // entity has its id (a network id, known once replication runs) from its creation.
        if (replication) {
            replication->ConfigureServer([this](MafiaNet::ecs::ServerConfig &config) {
                // The replication workers rebuild interest in the pass (replication-threads).
                config.executor = _tickWorkers.get();
                // Nothing replicates to a connection until its player joined (ClientJoin admits it).
                config.requireAdmission = true;
            });
            replication->Start();
        }

        // Discover resources
        _scriptingModule->GetResourceManager()->DiscoverResources();

        // Initialize asset streamer (needs discovered resources to know client files)
        PublishClientAssets();

        // Mirror runtime resource start/stop to clients. Gated on boot (the
        // StartAll below predates any connection) and shutdown.
        _scriptingModule->GetResourceManager()->AddOnResourceStarted([this](const std::string &name) {
            if (_resourcesBooted && !_shuttingDown) {
                BroadcastResourceRefresh(name);
            }
        });
        _scriptingModule->GetResourceManager()->AddOnResourceStopped([this](const std::string &name) {
            if (_resourcesBooted && !_shuttingDown) {
                BroadcastResourceStop(name);
            }
        });

        if (_devtools) {
            _devtools->Observe(*_scriptingModule->GetResourceManager());
        }

        // Start all resources (ES modules load asynchronously via normal Update cycle)
        auto startResult = _scriptingModule->GetResourceManager()->StartAll();
        if (!startResult) {
            Logging::GetLogger(FRAMEWORK_INNER_SERVER)->error("Failed to start resources: {}", startResult.GetError());
        }
        _resourcesBooted = true;
        return {};
    }

    void Instance::GuardOverride(const char *name, uint64_t guid, const fu2::function<void() const> &call) {
        try {
            call();
        }
        catch (const std::exception &error) {
            Logging::GetLogger(FRAMEWORK_INNER_SERVER)->error("{} threw for guid {}: {}", name, guid, error.what());
        }
        catch (...) {
            Logging::GetLogger(FRAMEWORK_INNER_SERVER)->error("{} threw for guid {}", name, guid);
        }
    }

    void Instance::PostToScripts(Utils::TaskScheduler::Task task) {
        if (_scriptThread) {
            _scriptThread->Post(std::move(task));
        }
        else {
            task();
        }
    }

    void Instance::RunOnScriptThread(Utils::TaskScheduler::Task task) {
        // The task runs on the script thread while this one waits, and what runs there asks the world
        // for entities: one this thread still held would never be given, and neither thread would move.
        Framework::Networking::Replication::World::RequireNoneHeld("a task was run on the script thread and waited for");
        if (_scriptThread) {
            _scriptThread->Run(std::move(task));
        }
        else {
            task();
        }
    }

    void Instance::ScriptRound() {
        // One monitor frame per tick interval, so a resource's handlers, timers and events in it add up together.
        if (auto *engine = _scriptingModule ? _scriptingModule->GetEngine() : nullptr; engine != nullptr && engine->IsInitialized()) {
            engine->CloseMonitorTick();
        }
        {
            FW_PROFILE_SCOPE_N("Server::VoiceChanges");
            DispatchVoiceChanges();
        }
        if (_scriptingModule) {
            FW_PROFILE_SCOPE_N("Server::Scripting");
            _scriptingModule->Update();
        }
        if (_networkingEngine) {
            FW_PROFILE_SCOPE_N("Server::Admission");
            ApplyAdmissionDecisions();
        }
        if (_commandListener) {
            FW_PROFILE_SCOPE_N("Server::Commands");
            _commandListener->Update();
        }
        if (_devtools) {
            FW_PROFILE_SCOPE_N("Server::Devtools");
            _devtools->ServiceScripts();
        }
        SampleTelemetryOnScriptThread();
    }

    void Instance::InitEndpoints() {
        _webServer->RegisterRequest("/", [this](const httplib::Request &req, httplib::Response &res) {
            nlohmann::json root;
            root["mod_name"]          = _opts.modName;
            root["mod_slug"]          = _opts.modSlug;
            root["mod_version"]       = _opts.modVersion;
            root["framework_version"] = Utils::Version::rel;
            root["host"]              = _opts.bindHost;
            root["port"]              = _opts.bindPort;
            root["password_required"] = !_opts.bindPassword.empty();
            root["max_players"]       = _limits.GetMaxPlayers();
            root["mod_config"]        = Framework::Utils::ExtractReplicatedConfig(_opts.modConfigSchema, _modConfig);
            res.body                  = root.dump(4);
            res.status                = 200;
        });

        Logging::GetLogger(FRAMEWORK_INNER_HTTP)->debug("All core endpoints have been registered!");
    }

    Framework::Utils::Crypto::Key DerivePackageKey(const InstanceOptions &opts) {
        const std::string &secret = !opts.packageSecret.empty() ? opts.packageSecret : opts.bindSecretKey;
        const std::string digest  = Framework::Utils::Crypto::Sha256Hex(std::string("mafiahub-package-key") + '\0' + opts.modSlug + '\0' + secret);
        Framework::Utils::Crypto::Key key {};
        Framework::Utils::Crypto::FromHex(digest, key.data(), key.size());
        return key;
    }

    void AddCommandLineOptions(cxxopts::Options &options, const InstanceOptions &opts) {
        options.allow_unrecognised_options();
        options.add_options("MafiaHub Integrations server",
            {{"p,port", "Networking port to bind", cxxopts::value<int32_t>()->default_value(std::to_string(opts.bindPort))}, {"h,host", "Networking host to bind", cxxopts::value<std::string>()->default_value(opts.bindHost)},
                {"c,config", "JSON config file to read", cxxopts::value<std::string>()->default_value(opts.modConfigFile)}, {"t,server-token", "Masterlist push token; the server is announced only when this is set", cxxopts::value<std::string>()},
                {"password", "Password players must give to join; empty lets anyone in", cxxopts::value<std::string>()}, {"download-url", "http(s) base URLs clients fetch resource files from before the game port, separated by spaces or commas", cxxopts::value<std::string>()},
                {"download-origin-secret", "Secret a CDN or cache sends in X-Download-Token to fetch resource files from this server; empty lets only players fetch them", cxxopts::value<std::string>()},
                {"max-downloading", "Connections admitted beyond maxplayers while they download; 0 keeps downloads on player slots", cxxopts::value<int32_t>()},
                {"pending-connections", "Connections that may wait on playerConnecting at once, beside the player slots", cxxopts::value<int32_t>()},
                {"pending-connections-per-address", "Of the waiting connections, how many one IP address may hold; 0 for no bound", cxxopts::value<int32_t>()},
                {"package-secret", "Secret the resource package key is derived from; defaults to the server token", cxxopts::value<std::string>()},
                {"replication-threads", "Threads sharing the replication pass with the tick thread; -1 sizes them to the host, 0 uses none", cxxopts::value<int32_t>()},
                {"background-threads", "Threads for blocking work taken off the tick thread; -1 sizes them to the host, 0 runs it inline", cxxopts::value<int32_t>()},
                {"devtools", "For development: let an agent on this machine inspect and change this server, and run code in it", cxxopts::value<bool>()},
                {"devtools-name", "What the agent's tools for this server are named after", cxxopts::value<std::string>()->default_value(opts.devtoolsName)}, {"help", "Prints this help message", cxxopts::value<bool>()->default_value("false")}});
    }

    void ApplyConfigDocument(const nlohmann::json &document, InstanceOptions &opts) {
        const auto read = [&document](const char *key, auto &field) {
            if (document.contains(key)) {
                field = document.at(key).get<std::decay_t<decltype(field)>>();
            }
        };
        // Checked as written: get<int32_t> would wrap 4294967297 to 1, which Init then accepts.
        const auto readPoolSize = [&document](const char *key, int32_t &field, int32_t min) {
            if (!document.contains(key)) {
                return;
            }
            const nlohmann::json &value = document.at(key);
            const bool fits             = value.is_number_unsigned() ? value.get<uint64_t>() <= kMaxPendingConnections : value.is_number_integer();
            const int64_t count         = fits ? value.get<int64_t>() : -1;
            if (count < min || count > kMaxPendingConnections) {
                throw std::out_of_range(std::string(key) + " must be in the range " + std::to_string(min) + "-65535 (got " + value.dump() + ")");
            }
            field = static_cast<int32_t>(count);
        };
        // 0 turns a limit off; `min` is the least it can be otherwise. Checked as written, as above.
        const auto readLimit = [&document](const char *key, int32_t &field, int32_t min) {
            if (!document.contains(key)) {
                return;
            }
            const nlohmann::json &value = document.at(key);
            constexpr int32_t kMost     = std::numeric_limits<int32_t>::max();
            const bool fits             = value.is_number_unsigned() ? value.get<uint64_t>() <= static_cast<uint64_t>(kMost) : value.is_number_integer();
            const int64_t limit         = fits ? value.get<int64_t>() : -1;
            if (limit != 0 && (limit < min || limit > kMost)) {
                throw std::out_of_range(std::string(key) + " must be 0 or a whole number from " + std::to_string(min) + " (got " + value.dump() + ")");
            }
            field = static_cast<int32_t>(limit);
        };

        read("host", opts.bindHost);
        read("port", opts.bindPort);
        read("map", opts.bindMapName);
        read("maxplayers", opts.maxPlayers);
        read("server-token", opts.bindSecretKey);
        read("password", opts.bindPassword);
        read("download-url", opts.assetDownloadUrl);
        read("max-downloading", opts.maxDownloading);
        readPoolSize("pending-connections", opts.pendingConnections, 1);
        readPoolSize("pending-connections-per-address", opts.pendingConnectionsPerAddress, 0);
        read("download-origin-secret", opts.downloadOriginSecret);
        read("package-secret", opts.packageSecret);
        read("slow-script-ms", opts.slowScriptWarnMs);
        readLimit("max-script-ms", opts.maxScriptMs, 1);
        readLimit("max-script-heap-mb", opts.maxScriptHeapMb, kMinScriptHeapMb);
        readLimit("max-script-workers", opts.maxScriptWorkers, 1);
        read("slow-packet-handler-ms", opts.slowPacketHandlerWarnMs);
        read("replication-threads", opts.replicationThreads);
        read("background-threads", opts.backgroundThreads);
        read("telemetry", opts.telemetry);
    }

    void ApplyCommandLine(const cxxopts::ParseResult &result, InstanceOptions &opts) {
        // count() is the number of command-line occurrences: a value that came from default_value
        // leaves it at 0, so a flag the operator did not pass never overrides the config document.
        const auto read = [&result](const char *key, auto &field) {
            if (result.count(key)) {
                field = result[key].as<std::decay_t<decltype(field)>>();
            }
        };

        read("host", opts.bindHost);
        read("port", opts.bindPort);
        read("server-token", opts.bindSecretKey);
        read("password", opts.bindPassword);
        read("download-url", opts.assetDownloadUrl);
        read("max-downloading", opts.maxDownloading);
        read("pending-connections", opts.pendingConnections);
        read("pending-connections-per-address", opts.pendingConnectionsPerAddress);
        read("download-origin-secret", opts.downloadOriginSecret);
        read("package-secret", opts.packageSecret);
        read("replication-threads", opts.replicationThreads);
        read("background-threads", opts.backgroundThreads);
        read("devtools", opts.devtools);
        read("devtools-name", opts.devtoolsName);
    }

    bool Instance::LoadConfigFromJSON() {
        auto configHandle = cppfs::fs::open(_opts.modConfigFile);

        if (!configHandle.exists()) {
            // Write one instead of starting on invisible defaults. A generated file documents every
            // key the mod understands, which is the difference between a server operator being able
            // to see what is configurable and having to read the mod's source.
            const nlohmann::json defaults = BuildDefaultConfigFile();
            try {
                configHandle.writeFile(defaults.dump(4));
                Logging::GetLogger(FRAMEWORK_INNER_SERVER)->info("Wrote a default '{}'", _opts.modConfigFile);
            }
            catch (const std::exception &ex) {
                // Not fatal: the resolved defaults below are the same either way, the operator just
                // does not get a file to edit.
                Logging::GetLogger(FRAMEWORK_INNER_SERVER)->warn("Could not write a default '{}': {}", _opts.modConfigFile, ex.what());
            }

            _modConfig = defaults.contains("mod") ? defaults["mod"] : nlohmann::json::object();
            std::string schemaError;
            if (!Framework::Utils::ValidateConfigAgainstSchema(_opts.modConfigSchema, _modConfig, schemaError)) {
                Logging::GetLogger(FRAMEWORK_INNER_SERVER)->critical("Default config is invalid: {}", schemaError);
                return false;
            }
            return true;
        }

        const auto configData = configHandle.readFile();

        try {
            // Parse our config data first
            _fileConfig->Parse(configData);

            if (!_fileConfig->IsParsed()) {
                Logging::GetLogger(FRAMEWORK_INNER_SERVER)->critical("JSON config load has failed: {}", _fileConfig->GetLastError());
                return false;
            }

            auto *document = _fileConfig->GetDocument();
            if (document) {
                ApplyConfigDocument(*document, _opts);
            }

            // Mod-declared keys live under "mod" so they cannot collide with framework keys added
            // later, and so the replicated subset is a filter over one object rather than a
            // subtraction over the whole document.
            _modConfig = (document && document->contains("mod")) ? (*document)["mod"] : nlohmann::json::object();

            std::string schemaError;
            if (!Framework::Utils::ValidateConfigAgainstSchema(_opts.modConfigSchema, _modConfig, schemaError)) {
                // Fail here rather than at the first connect: an operator sees the reason at boot.
                Logging::GetLogger(FRAMEWORK_INNER_SERVER)->critical("{}: {}", _opts.modConfigFile, schemaError);
                return false;
            }

            // Unknown keys are kept, not rejected. Downgrading a mod must not brick a config file.
            for (auto it = _modConfig.begin(); it != _modConfig.end(); ++it) {
                bool declared = false;
                for (const auto &field : _opts.modConfigSchema) {
                    if (field.key == it.key()) {
                        declared = true;
                        break;
                    }
                }
                if (!declared) {
                    Logging::GetLogger(FRAMEWORK_INNER_SERVER)->warn("{}: 'mod.{}' is not a key this build understands; keeping it", _opts.modConfigFile, it.key());
                }
            }
        }
        catch (const std::exception &ex) {
            Logging::GetLogger(FRAMEWORK_INNER_SERVER)->critical("JSON config could not be applied: {}", ex.what());
            return false;
        }
        return true;
    }

    nlohmann::json Instance::BuildDefaultConfigFile() const {
        nlohmann::json frameworkKeys;
        frameworkKeys["host"]            = _opts.bindHost;
        frameworkKeys["port"]            = _opts.bindPort;
        frameworkKeys["map"]             = _opts.bindMapName;
        frameworkKeys["maxplayers"]      = _opts.maxPlayers;
        frameworkKeys["server-token"]    = _opts.bindSecretKey;
        frameworkKeys["password"]        = _opts.bindPassword;
        frameworkKeys["download-url"]    = _opts.assetDownloadUrl;
        frameworkKeys["max-downloading"] = _opts.maxDownloading;
        frameworkKeys["pending-connections"]             = _opts.pendingConnections;
        frameworkKeys["pending-connections-per-address"] = _opts.pendingConnectionsPerAddress;
        frameworkKeys["download-origin-secret"]          = _opts.downloadOriginSecret;
        frameworkKeys["package-secret"]  = _opts.packageSecret;
        frameworkKeys["slow-script-ms"]  = _opts.slowScriptWarnMs;
        // Options turn a limit off with 0 or less, the file only with 0.
        frameworkKeys["max-script-ms"]          = std::max(_opts.maxScriptMs, 0);
        frameworkKeys["max-script-heap-mb"]     = std::max(_opts.maxScriptHeapMb, 0);
        frameworkKeys["max-script-workers"]     = std::max(_opts.maxScriptWorkers, 0);
        frameworkKeys["slow-packet-handler-ms"] = _opts.slowPacketHandlerWarnMs;
        frameworkKeys["replication-threads"] = _opts.replicationThreads;
        frameworkKeys["background-threads"]  = _opts.backgroundThreads;
        frameworkKeys["telemetry"]              = _opts.telemetry;
        return Framework::Utils::BuildDefaultConfigDocument(_opts.modConfigSchema, frameworkKeys);
    }

    void Instance::PublishSessionConfig() {
        const auto replicated = Framework::Utils::ExtractReplicatedConfig(_opts.modConfigSchema, _modConfig);
        _replicatedModConfig  = replicated.dump();

        auto *net = _networkingEngine ? _networkingEngine->GetNetworkServer() : nullptr;
        if (!net) {
            return;
        }

        // Carried by MafiaNet's session handshake, which completes before either side reports a
        // connection. A client therefore has this in hand the moment it sees
        // ID_CONNECTION_REQUEST_ACCEPTED, which is before the asset phase and before any client
        // script runs -- the whole point of putting it there rather than in an ordinary message.
        // A mod wanting a shape of its own replaces this from PostInit, which runs after Init.
        net->SetSessionConfig(_replicatedModConfig);

        if (!replicated.empty()) {
            Logging::GetLogger(FRAMEWORK_INNER_SERVER)->info("Publishing {} replicated config key(s) to clients", replicated.size());
        }
    }

    void Instance::InitNetworkingMessages() {
        const auto net = _networkingEngine->GetNetworkServer();
        net->SetIdentifierSalt(_opts.rpcIdentifierSalt);
        net->SetSlowHandlerWarnMs(_opts.slowPacketHandlerWarnMs);
        net->SetMessageLimit(_opts.messageRate, _opts.messageBurst, _opts.messageFloodRate);
        // Build gate: NetworkServer refuses a session request whose token does not match before it
        // reaches OnSessionRequest; the client reads the refusal as WRONG_VERSION.
        if (_opts.verifyBuildToken) {
            net->SetBuildToken(Framework::Networking::NetworkPeer::BuildToken(_opts.gameName, _opts.gameVersion, Utils::Version::rel, _opts.modVersion, _opts.rpcIdentifierSalt));
        }
        else {
            Logging::GetLogger(FRAMEWORK_INNER_SERVER)->warn("Build token verification DISABLED; accepting any client version");
            net->SetBuildToken(Framework::Networking::NetworkPeer::kBuildVerificationDisabledToken);
        }

        // A client asks to join. The request waits in MafiaNet's pending pool -- no player slot, not
        // counted as online, sent nothing -- until the admission gate answers it.
        net->SetOnSessionRequestCallback([this](MafiaNet::RakNetGUID guid, const std::optional<Framework::Networking::RPC::ClientIdentity> &identity) {
            OnSessionRequest(guid, identity);
        });

        // A waiting request went away: the client gave up, or MafiaNet timed it out.
        net->SetOnSessionAbandonedCallback([this](MafiaNet::RakNetGUID guid) {
            ++_admissionStats.abandoned;
            RecordAdmission(guid.g, "abandoned");
            // The gate holds the handlers' promises: dropped where scripts run.
            PostToScripts([this, guid = guid.g] {
                _connectionGate.Drop(guid);
            });
        });

        // Admitted (so its build token matched) and connected -> send the resource list (carries the
        // tick rate).
        net->SetOnPlayerConnectCallback([this, net](MafiaNet::Packet *packet) {
            const auto guid = packet->guid;
            Logging::GetLogger(FRAMEWORK_INNER_SERVER)->debug("Connection up for player guid {}, sending resource list", guid.g);

            Framework::Networking::RPC::ServerResources resources;
            resources.tickRate = static_cast<float>(GetTickInterval());
            // Granted here, where the disconnection that revokes it is handled too: after it, never.
            resources.downloadToken = _assetFileServer.Grant(guid.g);
            resources.downloadUrl   = _opts.assetDownloadUrl;
            // The list is read off the resources, which start, stop and are republished where scripts
            // run and in the tick: it is put together there.
            PostToScripts([this, net, guid, resources = std::move(resources)]() mutable {
                resources.packageKey = _packageKeyHex;
                resources.resources  = DescribeClientResources();
                net->SendRPC(resources, guid);

                // Travels with the resource list: a client that learns the ranges only when
                // someone speaks would misjudge the first words it hears.
                _voiceServer.SendSettingsTo(guid);
            });
        });

        net->SetOnPlayerDisconnectCallback([this, net](MafiaNet::Packet *packet, Framework::Networking::DisconnectionReason reason, const std::string &) {
            const auto guid = packet->guid;
            Logging::GetLogger(FRAMEWORK_INNER_SERVER)->debug("Disconnecting peer {}, reason: {}", guid.g, static_cast<uint32_t>(reason));

            // The mod first, while everything of the player is still there: its avatar (replication
            // keeps the connection's entity, and so the avatar, until this packet is let go of), its
            // identity, its voice state. Whoever OnPlayerConnect was called for is told, ready or not,
            // however the connection ended: MafiaNet names the player that left its roster with it.
            if (packet->playerId != MafiaNet::PlayerId {}) {
                if (_devtools) {
                    _devtools->Events().Record({.kind = "player.leave", .entity = net->GetReplicationManager()->GetViewerId(MafiaNet::ToPeerGuid(guid)), .player = guid.g, .data = {{"reason", static_cast<uint32_t>(reason)}}});
                }
                GuardOverride("OnPlayerDisconnect", guid.g, [&] {
                    OnPlayerDisconnect(MafiaNet::ToPeerGuid(guid), net->GetReplicationManager()->GetWorld());
                });
            }
            else {
                // Let in, and gone before it joined: no mod and no script knows it as a player.
                PostToScripts([this, guid = guid.g] {
                    _connectionGate.Abort(guid, JoinAbortReason::Disconnected);
                });
            }
            {
                const std::lock_guard guard(_connectionsMutex);
                _armedSpawnBarrierGuids.erase(guid.g);
                _readyPlayerGuids.erase(guid.g);
            }
            // Drop voice state unconditionally: a peer that never reached the ready barrier can
            // still have been registered in the router by a position push.
            _voiceServer.OnPlayerDisconnect(guid.g);
            _assetFileServer.Revoke(guid.g);
            net->GetReplicationManager()->SetAdmitted(MafiaNet::ToPeerGuid(guid), false);
            _clientEventLimits.erase(guid.g);
            // The connection itself is already gone, which is what this packet says: closing the guid
            // here would close the connection the same client has made since.
        });

        // The client's half of the spawn barrier: its initial replication is applied and its project
        // spawned. Honoured once, for a connection whose avatar was built (ClientJoin armed it).
        net->RegisterRPC<Framework::Networking::RPC::ClientSpawnReady>([this, net](const Framework::Networking::RPC::ClientSpawnReady &, Framework::Networking::Sender sender, Framework::Networking::Replication::World &world) {
            const auto guid = sender.Connection();
            {
                const std::lock_guard guard(_connectionsMutex);
                if (_armedSpawnBarrierGuids.erase(guid.g) == 0 || !_readyPlayerGuids.insert(guid.g).second) {
                    return;
                }
            }
            Logging::GetLogger(FRAMEWORK_INNER_SERVER)->debug("Client spawn ready for player guid {}", guid.g);
            GuardOverride("OnPlayerReady", guid.g, [&] {
                OnPlayerReady(MafiaNet::ToPeerGuid(guid), world);
            });
            if (_devtools) {
                _devtools->Events().Record({.kind = "player.ready", .entity = sender.Avatar(), .player = guid.g});
            }
            Framework::Networking::RPC::ServerSpawnReady ready;
            net->SendRPC(ready, guid);
        });

        // Client is done downloading and its resources run: build the avatar. Neither the build check
        // nor admission needs checking: a peer of another build, or a refused or still-waiting one,
        // has no connection to send this over.
        net->RegisterRPC<Framework::Networking::RPC::ClientJoin>([this, net](const Framework::Networking::RPC::ClientJoin &, Framework::Networking::Sender sender, Framework::Networking::Replication::World &world) {
            const auto guid = sender.Connection();
            const auto peerGuid = MafiaNet::ToPeerGuid(guid);

            // Replication runs for every connection whose protocol hash matched (admitted only once it
            // joins), so whether it has a connection says nothing about a join; a place on the player
            // roster or an avatar does.
            if (sender.Avatar() != 0 || net->IsPlayer(guid)) {
                Logging::GetLogger(FRAMEWORK_INNER_SERVER)->warn("Ignoring duplicate join from {}", guid.g);
                return;
            }

            // An accepted request always carried an identity, but what is stored for a connection
            // is only as trustworthy as every packet since: refuse rather than dereference.
            const std::optional<Framework::Networking::RPC::ClientIdentity> storedIdentity = net->GetPeerIdentity(guid);
            if (!storedIdentity) {
                Logging::GetLogger(FRAMEWORK_INNER_SERVER)->warn("Refusing the join of guid {}: it has no stored identity", guid.g);
                net->KickPlayer(guid, Framework::Networking::DisconnectionReason::KICKED_INVALID_PACKET, "");
                return;
            }
            const Framework::Networking::RPC::ClientIdentity &identity = *storedIdentity;

            // The player slot is taken here, not at admission: a connection that only downloaded held
            // one of the maxDownloading places. The world may have filled meanwhile. Joins are handled
            // on the packet thread alone, so nothing joins between the count and the accept.
            if (net->GetJoinedPlayerCount() >= static_cast<uint32_t>(_limits.GetMaxPlayers())) {
                Logging::GetLogger(FRAMEWORK_INNER_SERVER)->info("Refusing the join of guid {}: the server filled up while it was downloading", guid.g);
                // Before the kick, whose disconnection would report it as one of those.
                PostToScripts([this, guid = guid.g] {
                    _connectionGate.Abort(guid, JoinAbortReason::Full);
                });
                net->KickPlayer(guid, Framework::Networking::DisconnectionReason::KICKED_CUSTOM, kServerFullReason);
                return;
            }
            if (!net->AcceptPlayer(guid)) {
                // The connection is closing, or MafiaNet ran out of player ids.
                Logging::GetLogger(FRAMEWORK_INNER_SERVER)->warn("Ignoring the join of guid {}: it could not be put on the player roster", guid.g);
                return;
            }
            // Before the mod hears of the player, so nothing it does with it comes between.
            PostToScripts([this, guid = guid.g] {
                _connectionGate.Joined(guid);
            });

            // The game builds the avatar and registers it as this connection's viewer; hand it the
            // metadata so it spawns with the real nickname/slot.
            PlayerConnectionData data;
            data.guid        = peerGuid;
            data.playerIndex = guid.systemIndex;
            data.nickname    = identity.name;
            data.accountId   = Framework::Networking::AccountIdOf(identity.publicKey);
            data.hardwareID  = identity.hardwareId;
            data.steamId     = identity.steamId;
            data.epicId      = identity.epicId;
            data.discordId   = identity.discordId;
            data.discordName = identity.discordName;
            // Whatever the override leaves undone, the connection goes on to replicate: it is not
            // left half joined.
            GuardOverride("OnPlayerConnect", guid.g, [&] {
                OnPlayerConnect(data, world);
            });
            if (_devtools) {
                _devtools->Events().Record({.kind = "player.join", .entity = sender.Avatar(), .player = guid.g, .data = {{"name", data.nickname}}});
            }

            // Replication to the connection starts now, its interest centred on the avatar the override
            // registered as its viewer (ReplicationManager::SetViewer).
            if (!net->GetReplicationManager()->SetAdmitted(peerGuid, true)) {
                Logging::GetLogger(FRAMEWORK_INNER_SERVER)->warn("Joined guid {} has no replication connection to admit", guid.g);
            }

            {
                const std::lock_guard guard(_connectionsMutex);
                _armedSpawnBarrierGuids.insert(guid.g);
            }
        });

        // Incoming chat from clients. Sender resolution + command parsing happen here; the mod
        // observes via the OnChatMessage / OnChatCommand overrides.
        net->RegisterRPC<Framework::Networking::RPC::ChatMessage>([this](const Framework::Networking::RPC::ChatMessage &payload, Framework::Networking::Sender sender, Framework::Networking::Replication::World &world) {
            if (payload.text.empty()) {
                return;
            }
            // The sender is its connection's viewer entity.
            const uint64_t senderId = sender.Avatar();
            if (senderId == 0) {
                return;
            }
            ++(payload.text.front() == '/' ? _chatStats.commands : _chatStats.lines);
            if (_devtools) {
                std::string text = payload.text;
                Utils::StringUtils::TruncateUtf8(text, Framework::Devtools::EventLog::kMaxPlayerText);
                _devtools->Events().Record({.kind = "chat.said", .entity = senderId, .player = sender.Connection().g, .data = {{"text", std::move(text)}}});
            }
            HandleIncomingChat(senderId, payload.text, world);
        });

        // Client -> server scripting events (the client's Game.emitServer). Resolve the sender from
        // its viewer entity, then hand off to OnClientEvent, which routes into the dedicated
        // client-event table (Events.onClient) — never the global bus a client could otherwise
        // collide with.
        net->RegisterRPC<Framework::Integrations::Shared::RPC::EmitScriptEvent>([this](const Framework::Integrations::Shared::RPC::EmitScriptEvent &payload, Framework::Networking::Sender sender, Framework::Networking::Replication::World &) {
            const std::string name = payload.GetEventName();
            if (name.empty()) {
                return;
            }
            const uint64_t senderId = sender.Avatar();
            if (senderId == 0) {
                return;
            }
            // Before it costs the script thread anything: a client can send these as fast as it likes.
            if (!AllowClientEvent(sender.Connection().g, name.size() + payload.GetPayload().size())) {
                return;
            }
            // Handlers run where scripts run: a slow one holds up other scripts, not the packets behind this one.
            PostToScripts([this, senderId, name, eventPayload = payload.GetPayload()] {
                OnClientEvent(senderId, name, eventPayload);
            });
        });

        // A client announcing whether its player left voice chat on. The GUID is the packet's,
        // never a field, so a peer can only ever speak for itself.
        net->RegisterRPC<Framework::Networking::RPC::VoicePreference>([this](const Framework::Networking::RPC::VoicePreference &payload, Framework::Networking::Sender sender, Framework::Networking::Replication::World &) {
            _voiceServer.OnPlayerPreference(static_cast<uint64_t>(sender.Guid()), payload.enabled);
        });

        // A player switching how far their voice carries. Same rule: the packet's GUID only.
        net->RegisterRPC<Framework::Networking::RPC::VoiceTierRequest>([this](const Framework::Networking::RPC::VoiceTierRequest &payload, Framework::Networking::Sender sender, Framework::Networking::Replication::World &) {
            _voiceServer.OnTierRequest(static_cast<uint64_t>(sender.Guid()), payload.tier);
        });

        Logging::GetLogger(FRAMEWORK_INNER_SERVER)->debug("Networking messages registered");
    }

    bool Instance::AllowClientEvent(uint64_t guid, size_t bytes) {
        auto it = _clientEventLimits.find(guid);
        if (it == _clientEventLimits.end()) {
            it = _clientEventLimits.emplace(guid, ClientEventLimit {Utils::TokenBucket(_opts.clientEventRate, _opts.clientEventBurst), Utils::TokenBucket(_opts.clientEventByteRate, _opts.clientEventByteBurst)}).first;
        }
        const auto now = std::chrono::steady_clock::now();
        if (it->second.events.Take(now) && it->second.bytes.Take(static_cast<double>(bytes), now)) {
            return true;
        }
        _clientEventsDropped.fetch_add(1, std::memory_order_relaxed);
        ++_clientEventsDroppedSinceWarning;
        if (now >= _nextClientEventWarning) {
            Logging::GetLogger(FRAMEWORK_INNER_SERVER)->warn("Dropped {} client script event(s) over the rate limit, last one from guid {}", _clientEventsDroppedSinceWarning, guid);
            _clientEventsDroppedSinceWarning = 0;
            _nextClientEventWarning          = now + std::chrono::seconds(1);
        }
        return false;
    }

    void Instance::OnSessionRequest(MafiaNet::RakNetGUID guid, const std::optional<Framework::Networking::RPC::ClientIdentity> &request) {
        auto *net = _networkingEngine->GetNetworkServer();
        const auto now = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count());

        // Its address before anything else, malformed requests included, so one address cannot spend
        // the checks below or fill what they remember. Refused quietly: a flood is not worth a log line each.
        if (!_accountProofs->Admit(net->GetAddress(guid))) {
            ++_admissionStats.rateLimited;
            Logging::GetLogger(FRAMEWORK_INNER_SERVER)->debug("Refusing a connection request from guid {}: its address asked too often", guid.g);
            net->RejectSession(guid, Framework::Networking::AccountProofVerifier::RefusalFor(Framework::Networking::AccountProofResult::RateLimited, {}, now).c_str());
            return;
        }

        if (!request) {
            ++_admissionStats.badIdentity;
            // Not a framework client of this protocol: there is nobody to ask playerConnecting about.
            Logging::GetLogger(FRAMEWORK_INNER_SERVER)->warn("Refusing a connection request from {} that carried no identity", guid.g);
            net->RejectSession(guid, kUnidentifiedReason);
            return;
        }

        // The account next, on the request exactly as it arrived: sanitizing below rewrites fields
        // the signature covers. Nothing about a request that fails is worth a script's time.
        const auto accountProof = _accountProofs->Verify(*request, now);
        if (accountProof != Framework::Networking::AccountProofResult::Valid) {
            ++_admissionStats.badIdentity;
            Logging::GetLogger(FRAMEWORK_INNER_SERVER)->warn("Refusing a connection request from guid {}: account proof failed ({})", guid.g, static_cast<int>(accountProof));
            net->RejectSession(guid, Framework::Networking::AccountProofVerifier::RefusalFor(accountProof, *request, now).c_str());
            return;
        }

        // Sanitize before retention: nickname length-capped, ids digit strings or dropped, a ticket too
        // long to be one dropped rather than cut.
        auto identity = *request;
        if (identity.name.size() > 64) {
            identity.name.resize(64);
        }
        const auto digits = [](std::string &value, size_t max) {
            if (value.size() > max || value.find_first_not_of("0123456789") != std::string::npos) {
                value.clear();
            }
        };
        digits(identity.steamId, 32);
        digits(identity.discordId, 32);
        if (identity.discordName.size() > 32) {
            identity.discordName.clear();
        }
        digits(identity.hardwareId, 128);
        // The Epic account id is hex, not decimal, so it needs its own charset check.
        if (identity.epicId.size() > 32 || identity.epicId.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos) {
            identity.epicId.clear();
        }
        if (identity.ticket.size() > Framework::Networking::RPC::ClientIdentity::kMaxTicketLength) {
            Logging::GetLogger(FRAMEWORK_INNER_SERVER)->warn("Dropping a {} byte ticket from {}", identity.ticket.size(), guid.g);
            identity.ticket.clear();
        }
        net->SetPeerIdentity(guid, identity);

        Logging::GetLogger(FRAMEWORK_INNER_SERVER)->info("Player {} guid {} account {} is connecting", identity.name, guid.g, Framework::Networking::AccountIdOf(identity.publicKey));
        if (_devtools) {
            _devtools->Events().Record({.kind = "admission.request", .player = guid.g, .data = {{"name", identity.name}, {"address", net->GetAddress(guid)}}});
        }
        // playerConnecting is raised where scripts run; the request waits in MafiaNet's pool meanwhile.
        PostToScripts([this, guid, identity, request = net->GetSessionRequest(guid), address = net->GetAddress(guid)] {
            if (!_connectionGate.Begin(guid, request, identity, address)) {
                AdmitSession(guid, request);
            }
        });
    }

    void Instance::AdmitSession(MafiaNet::RakNetGUID guid, uint64_t request) {
        auto *net = _networkingEngine->GetNetworkServer();
        // The pool let the request in whatever the player count, so a queue can hold people while the
        // server is full. Letting one in still needs a free slot: a player slot for the world it will
        // join, and a connection for the download in between.
        const bool worldFull       = net->GetJoinedPlayerCount() >= static_cast<uint32_t>(_limits.GetMaxPlayers());
        const bool connectionsFull = net->GetPlayerCount() >= static_cast<uint32_t>(_limits.GetMaxPlayers() + _opts.maxDownloading);
        if (worldFull || connectionsFull) {
            if (!net->RejectRequest(guid, request, kServerFullReason)) {
                return;
            }
            Logging::GetLogger(FRAMEWORK_INNER_SERVER)->info("Refusing guid {}: the server is full", guid.g);
            ++_admissionStats.full;
            RecordAdmission(guid.g, "full");
            _connectionGate.Abort(guid.g, JoinAbortReason::Full);
            return;
        }
        // MafiaNet checks the slot itself and leaves a request it has no room for waiting; this server
        // refuses it the same way as above instead.
        const MafiaNet::SessionAcceptResult accepted = net->AcceptRequest(guid, request);
        if (accepted == MafiaNet::SessionAcceptResult::Accepted) {
            ++_admissionStats.admitted;
            RecordAdmission(guid.g, "admitted");
        }
        else if (accepted == MafiaNet::SessionAcceptResult::Full) {
            if (!net->RejectRequest(guid, request, kServerFullReason)) {
                return;
            }
            Logging::GetLogger(FRAMEWORK_INNER_SERVER)->info("Refusing guid {}: no free connection slot", guid.g);
            ++_admissionStats.full;
            RecordAdmission(guid.g, "full");
            _connectionGate.Abort(guid.g, JoinAbortReason::Full);
        }
    }

    void Instance::RecordAdmission(uint64_t guid, const char *outcome, const std::string &reason) {
        if (_devtools) {
            _devtools->Events().Record({.kind = "admission.decision", .player = guid, .data = {{"outcome", outcome}, {"reason", reason}}});
        }
    }

    void Instance::ApplyAdmissionDecisions() {
        _admissionDecisions.clear();
        _connectionGate.Collect(_admissionDecisions);
        auto *net = _networkingEngine->GetNetworkServer();
        for (const AdmissionDecision &decision : _admissionDecisions) {
            if (decision.outcome == AdmissionOutcome::Admitted) {
                AdmitSession(decision.guid, decision.request);
                continue;
            }
            // The client gave up while this was decided, and may have asked again: not an answer to that.
            if (!net->RejectRequest(decision.guid, decision.request, decision.reason)) {
                continue;
            }
            switch (decision.outcome) {
            case AdmissionOutcome::HandlerFailed:
                ++_admissionStats.handlerFailed;
                RecordAdmission(decision.guid.g, "handlerFailed", decision.reason);
                _connectionGate.Abort(decision.guid.g, JoinAbortReason::Failed);
                break;
            case AdmissionOutcome::TimedOut:
                ++_admissionStats.timedOut;
                RecordAdmission(decision.guid.g, "timedOut", decision.reason);
                _connectionGate.Abort(decision.guid.g, JoinAbortReason::TimedOut);
                break;
            default:
                ++_admissionStats.refused;
                RecordAdmission(decision.guid.g, "refused", decision.reason);
                _connectionGate.Abort(decision.guid.g, JoinAbortReason::Refused);
                break;
            }
        }
    }

    void Instance::HandleIncomingChat(uint64_t senderNetworkId, const std::string &text, Framework::Networking::Replication::World &world) {
        if (text.empty()) {
            return;
        }
        if (text[0] != '/') {
            OnChatMessage(senderNetworkId, text, world);
            return;
        }
        // Same tokenizer as console commands, so a line parses identically on both surfaces.
        std::vector<std::string> tokens = Utils::CommandProcessor::Tokenize(std::string_view(text).substr(1));
        if (tokens.empty()) {
            return;
        }
        const std::string command = std::move(tokens.front());
        tokens.erase(tokens.begin());
        OnChatCommand(senderNetworkId, text, command, tokens, world);
    }

    void Instance::OnClientEvent(uint64_t senderNetworkId, const std::string &eventName, const std::string &payloadJson) {
        if (!_scriptingModule) {
            return;
        }
        auto *engine          = _scriptingModule->GetEngine();
        auto *resourceManager = _scriptingModule->GetResourceManager();
        if (!engine || !resourceManager || !engine->IsInitialized()) {
            return;
        }

        Framework::Scripting::EngineScope scope(engine);
        v8::Isolate *isolate           = scope.Isolate();
        v8::Local<v8::Context> context = scope.Context();

        std::vector<v8::Local<v8::Value>> args;
        args.push_back(ScriptPlayer(isolate, senderNetworkId));

        // The payload is untrusted. Parse it under a TryCatch: v8 rejects (and schedules an exception
        // for) inputs like too-deeply-nested JSON, so on any failure drop the whole event — continuing
        // into EmitClient with an exception pending on the isolate would abort the process.
        if (!payloadJson.empty()) {
            v8::TryCatch tryCatch(isolate);
            v8::Local<v8::String> jsonStr;
            v8::Local<v8::Value> parsed;
            if (!v8::String::NewFromUtf8(isolate, payloadJson.c_str()).ToLocal(&jsonStr) || !v8::JSON::Parse(context, jsonStr).ToLocal(&parsed)) {
                Logging::GetLogger(FRAMEWORK_INNER_SERVER)->warn("Dropping client event '{}' from {}: malformed JSON payload", eventName, senderNetworkId);
                return;
            }
            args.push_back(parsed);
        }

        resourceManager->GetEvents().EmitClient(isolate, context, eventName, args);
    }

    v8::Local<v8::Value> Instance::ScriptPlayer(v8::Isolate *isolate, uint64_t networkId) {
        return Framework::Scripting::Builtins::Player::WrapPlayer(isolate, networkId, [&]() {
            return WrapScriptPlayer(isolate, networkId);
        });
    }

    v8::Local<v8::Value> Instance::WrapScriptPlayer(v8::Isolate *isolate, uint64_t networkId) {
        Framework::Scripting::Builtins::Player::GetClass(isolate);
        return v8pp::class_<Framework::Scripting::Builtins::Player>::create_object(isolate, networkId);
    }

    v8::Local<v8::Value> Instance::WrapScriptEntity(v8::Isolate *isolate, uint64_t networkId) {
        return Integrations::Shared::Scripting::WrapEntityDefault(isolate, networkId);
    }

    std::string Instance::GetPackageStagingDir() const {
        const auto scripting         = GetScriptingModule();
        const std::string assetsPath = Framework::Utils::GetAbsolutePathA(scripting ? scripting->GetResourcesPath() : _opts.resourcesPath);
        return (std::filesystem::path(assetsPath).parent_path() / ".packages").string();
    }

    std::vector<ClientRepublish::Failure> Instance::PublishClientAssets() {
        std::vector<ClientRepublish::Failure> failures;
        Logging::GetLogger(FRAMEWORK_INNER_SERVER)->debug("Publishing client assets...");
        const auto scripting = GetScriptingModule();
        if (!scripting) {
            return failures;
        }

        // Containers are built once and shared by every client, so the key cannot be
        // per-connection.
        const std::string stagingDir = GetPackageStagingDir();
        std::error_code ec;
        std::filesystem::create_directories(stagingDir, ec);
        if (ec) {
            Logging::GetLogger(FRAMEWORK_INNER_SERVER)->error("Could not create the package staging directory '{}': {}", stagingDir, ec.message());
            failures.push_back({"", "could not create '" + stagingDir + "': " + ec.message()});
            return failures;
        }

        // Derived, never stored: the key feeds the container bytes, so it must stay the same across restarts
        // or every hash changes and every client downloads every resource again, and servers often run on
        // a read-only filesystem. Every client receives the key, so it only keeps a copied cache shut to
        // someone who never connected; the operator's secret is what makes it unguessable.
        if (!_packageKeyReady) {
            _packageKey      = DerivePackageKey(_opts);
            _packageKeyHex   = Framework::Utils::Crypto::ToHex(_packageKey.data(), _packageKey.size());
            _packageKeyReady = true;
            if (_opts.packageSecret.empty() && _opts.bindSecretKey.empty()) {
                Logging::GetLogger(FRAMEWORK_INNER_SERVER)->warn("No package-secret or server-token is set; the resource package key is derived from the mod slug alone and anyone can recompute it");
            }
        }

        // Kept aside, not dropped: a resource that cannot be rebuilt below goes on serving these.
        _packagesBefore.clear();
        for (const auto &[name, hash] : _packageHashes) {
            _packagesBefore[name] = {hash, _packageSizes.at(name)};
        }
        _packageHashes.clear();
        _packageSizes.clear();
        _servedFiles.clear();
        _assetPaksBefore = std::move(_assetPaks);
        _assetPaks.clear();

        const auto resourceManager = scripting->GetResourceManager();
        if (!resourceManager) {
            return failures;
        }

        // Clients never receive these, so a client manifest must not depend on them.
        _serverOnlyResources = CollectServerOnlyResources();

        // Asset paks: plain ZIPs the client's engine mounts, staged beside the packages and served
        // the same way. A resource stopped at runtime ships none until it starts again.
        if (_opts.assetPakPolicy && !_assetPakBuilder.IsActive()) {
            _assetPakBuilder.Init(_opts.assetPakPolicy, stagingDir);
        }

        // Every resource is built on its own, so they are built side by side; what they produced is
        // then recorded here, in order.
        const std::vector<std::string> names = resourceManager->GetAllResourceNames();
        std::vector<ClientPublishJob> jobs;
        jobs.reserve(names.size());
        for (const auto &resourceName : names) {
            jobs.push_back(PlanClientPublish(resourceName, stagingDir));
        }
        std::vector<ClientPublish> built(jobs.size());
        const auto build = [&](uint32_t index, uint32_t) {
            built[index] = RunClientPublish(jobs[index], _assetPakBuilder);
        };
        if (_tickWorkers) {
            _tickWorkers->Run(static_cast<uint32_t>(jobs.size()), build);
        }
        else {
            for (uint32_t i = 0; i < jobs.size(); ++i) {
                build(i, 0);
            }
        }
        size_t packagedFiles = 0;
        for (size_t i = 0; i < names.size(); ++i) {
            if (std::string failure = RecordClientPublish(names[i], std::move(built[i]), packagedFiles); !failure.empty()) {
                failures.push_back({names[i], std::move(failure)});
            }
        }
        _assetPaksBefore.clear();
        _packagesBefore.clear();
        // A rebuild still on its way was planned against the set this one just replaced.
        _publishAgain.insert(_publishing.begin(), _publishing.end());

        if (!_opts.assetDownloadUrl.empty()) {
            std::string names;
            for (const auto &[name, path] : _servedFiles) {
                names += (names.empty() ? "" : ", ") + name;
            }
            Logging::GetLogger(FRAMEWORK_INNER_SERVER)->info("Clients download from {} first; mirror these files and their .chunks lists from '{}' there: {}", _opts.assetDownloadUrl, stagingDir, names.empty() ? "(none)" : names);
        }
        _assetFileServer.Publish(_servedFiles);
        Logging::GetLogger(FRAMEWORK_INNER_SERVER)->info("Asset file server ready with {} encrypted resource packages ({} files) and {} resource(s) shipping asset paks", _packageHashes.size(), packagedFiles, _assetPaks.size());
        return failures;
    }

    std::set<std::string> Instance::CollectServerOnlyResources() const {
        std::set<std::string> serverOnlyResources;
        const auto scripting       = GetScriptingModule();
        const auto resourceManager = scripting ? scripting->GetResourceManager() : nullptr;
        if (!resourceManager) {
            return serverOnlyResources;
        }
        for (const auto &resourceName : resourceManager->GetAllResourceNames()) {
            const auto resource = resourceManager->GetResource(resourceName);
            if (resource && !resource->GetManifest().GetMafiaHubConfig().HasClientContent()) {
                serverOnlyResources.insert(resourceName);
            }
        }
        return serverOnlyResources;
    }

    Instance::ClientPublishJob Instance::PlanClientPublish(const std::string &name, const std::string &stagingDir) {
        ClientPublishJob job;
        job.name            = name;
        const auto resource = GetScriptingModule()->GetResourceManager()->GetResource(name);
        if (!resource) {
            return job;
        }
        if (resource->GetManifest().GetMafiaHubConfig().HasClientContent()) {
            if (!Framework::Utils::StreamedAssets::IsValidPackageName(name)) {
                Logging::GetLogger(FRAMEWORK_INNER_SERVER)->error("Client resource '{}' cannot be served: its name is not [A-Za-z0-9._-], at most {} characters", name, Framework::Utils::StreamedAssets::kMaxPackageName);
            }
            else {
                // Copies: the build may run while the tick thread restarts the resource again.
                job.package = ClientPackageRequest {name, resource->GetPath(), resource->GetManifest(), _packageKey, _serverOnlyResources, stagingDir, ++_publishSerial};
            }
        }
        if (_opts.assetPakPolicy && (!_resourcesBooted || resource->IsRunning())) {
            job.pakFolder = resource->GetPath();
        }
        return job;
    }

    Instance::ClientPublish Instance::RunClientPublish(const ClientPublishJob &job, const AssetPakBuilder &paks) {
        // Each half fails on its own, and a build that throws still comes back with what it has: the caller's
        // completion is what clears the way for the next build, and a package already written must reach it to be
        // put in place or removed.
        ClientPublish built;
        if (job.package) {
            built.wantsPackage = true;
            try {
                built.package = BuildClientPackage(*job.package);
            }
            catch (const std::exception &ex) {
                built.package       = {};
                built.package.name  = job.name;
                built.package.error = ex.what();
            }
        }
        if (job.pakFolder) {
            built.wantsPaks = true;
            try {
                built.paks = paks.Prepare(job.name, *job.pakFolder);
                // A lane that could not be written fails the build as a throw does; it has logged why.
                built.paksFailed = built.paks.Failed();
            }
            catch (const std::exception &ex) {
                Logging::GetLogger(FRAMEWORK_INNER_SERVER)->error("Could not build the asset paks of '{}': {}", job.name, ex.what());
                built.paksFailed = true;
            }
        }
        return built;
    }

    std::string Instance::RecordClientPublish(const std::string &name, ClientPublish built, size_t &packagedFiles) {
        std::string failure;
        if (built.wantsPackage) {
            ClientPackage &package = built.package;
            if (!package.built || !CommitClientPackage(package)) {
                Logging::GetLogger(FRAMEWORK_INNER_SERVER)->error("Could not package client resource '{}': {}", name, package.error);
                failure = package.error;
                // Only while its bytes are what they were.
                if (const auto before = _packagesBefore.find(name); before != _packagesBefore.end()) {
                    const std::string fileName         = Framework::Utils::Package::ServedFileName(name, before->second.first);
                    const std::filesystem::path served = std::filesystem::path(GetPackageStagingDir()) / fileName;
                    if (Framework::Utils::Crypto::Sha256FileHex(Framework::Utils::PathToUtf8(served)) == before->second.first) {
                        _servedFiles[fileName]                              = served;
                        std::tie(_packageHashes[name], _packageSizes[name]) = before->second;
                    }
                }
            }
            else {
                _servedFiles[package.served.filename().string()] = package.served;
                _packageHashes[name]                             = package.sha256;
                _packageSizes[name]                              = package.size;
                packagedFiles += package.fileCount;
                Logging::GetLogger(FRAMEWORK_INNER_SERVER)->debug("Packaged client resource '{}': {} files, {} bytes, sha256 {}", name, package.fileCount, package.size, package.sha256.substr(0, 16));
            }
        }

        if (!_opts.assetPakPolicy) {
            return failure;
        }
        // Nothing to adopt, and no reason to drop what was built last time. A hot reload left it published; a full
        // publish set it aside, and it is put back here, for the paks that are still on disk.
        if (built.paksFailed) {
            Logging::GetLogger(FRAMEWORK_INNER_SERVER)->error("The asset paks of '{}' were not rebuilt; clients keep the ones published before", name);
            failure += failure.empty() ? "" : "; ";
            failure += "its asset paks could not be built, and clients keep the ones published before (the log says why)";
            if (const auto before = _assetPaksBefore.find(name); before != _assetPaksBefore.end()) {
                std::vector<Framework::Networking::RPC::AssetPakInfo> kept;
                for (const auto &pak : before->second) {
                    const std::filesystem::path path = _assetPakBuilder.PathOf(name, pak);
                    std::error_code code;
                    if (std::filesystem::is_regular_file(path, code)) {
                        _servedFiles[Framework::Utils::StreamedAssets::PakFileName(name, pak.lane, pak.sha256)] = path;
                        kept.push_back(pak);
                    }
                }
                if (!kept.empty()) {
                    _assetPaks[name] = std::move(kept);
                }
            }
            return failure;
        }
        if (!built.wantsPaks) {
            _assetPakBuilder.Forget(name);
            return failure;
        }
        std::vector<Framework::Networking::RPC::AssetPakInfo> paks = _assetPakBuilder.Adopt(name, std::move(built.paks));
        for (auto &pak : paks) {
            pak.deferred                                                                            = _opts.assetPakPolicy->LaneMayDefer(pak.lane);
            _servedFiles[Framework::Utils::StreamedAssets::PakFileName(name, pak.lane, pak.sha256)] = _assetPakBuilder.PathOf(name, pak);
        }
        if (!paks.empty()) {
            _assetPaks[name] = std::move(paks);
        }
        return failure;
    }

    ClientRepublish Instance::RepublishEverything(const std::string &restarted) {
        // This can change what resources that did not restart ship: their manifests drop or gain dependencies with
        // the server-only set, and their files may have been edited. Clients are told about each one that changed.
        const auto *manager = _scriptingModule ? _scriptingModule->GetResourceManager() : nullptr;
        // Of those that run: clients have no other, and hear of one that starts when it does.
        const auto offered = [this, manager] {
            std::map<std::string, std::string> resources;
            for (const auto &[name, hash] : _packageHashes) {
                resources[name] = hash;
            }
            for (const auto &[name, paks] : _assetPaks) {
                for (const auto &pak : paks) {
                    resources[name] += ' ' + pak.lane + ':' + pak.sha256;
                }
            }
            std::erase_if(resources, [manager](const auto &entry) {
                const auto *resource = manager != nullptr ? manager->GetResource(entry.first) : nullptr;
                return resource == nullptr || !resource->IsRunning();
            });
            return resources;
        };
        const auto before = offered();
        ClientRepublish outcome;
        outcome.failed   = PublishClientAssets();
        const auto after = offered();
        for (const auto &[name, files] : after) {
            const auto was = before.find(name);
            if (name != restarted && (was == before.end() || was->second != files)) {
                outcome.changed.push_back(name);
            }
        }
        const auto failed = [&outcome](const std::string &name) {
            return std::ranges::contains(outcome.failed, name, &ClientRepublish::Failure::name);
        };
        // One that shipped nothing but asset paks, and has none left. One that could not be built is no such: its
        // clients keep what they have.
        for (const auto &[name, files] : before) {
            const auto *resource = manager->GetResource(name);
            if (name != restarted && !after.contains(name) && !failed(name) && !resource->GetManifest().GetMafiaHubConfig().HasClientContent()) {
                SendResourceStop(*resource);
                outcome.stopped.push_back(name);
            }
        }
        if (!restarted.empty()) {
            outcome.changed.insert(outcome.changed.begin(), restarted);
        }
        std::erase_if(outcome.changed, [this](const std::string &name) {
            return !AnnounceResourceRefresh(name);
        });
        return outcome;
    }

    void Instance::RepublishClientResource(const std::string &name) {
        const auto scripting       = GetScriptingModule();
        const auto resourceManager = scripting ? scripting->GetResourceManager() : nullptr;
        // A manifest edit that moved a resource in or out of the server-only set changes what other
        // packages may depend on; so does a first publish that never happened.
        if (!resourceManager || !_packageKeyReady || CollectServerOnlyResources() != _serverOnlyResources) {
            RepublishEverything(name);
            return;
        }

        // One build at a time per resource: a second change waits for the first build and starts over.
        if (!_publishing.insert(name).second) {
            _publishAgain.insert(name);
            return;
        }
        _scheduler->Compute(
            [job = PlanClientPublish(name, GetPackageStagingDir()), paks = &std::as_const(_assetPakBuilder)] {
                return RunClientPublish(job, *paks);
            },
            [this, name](ClientPublish built) {
                FinishRepublish(name, std::move(built));
            });
    }

    void Instance::FinishRepublish(const std::string &name, ClientPublish built) {
        _publishing.erase(name);
        if (_shuttingDown) {
            DiscardClientPackage(built.package);
            return;
        }
        if (_publishAgain.erase(name) > 0) {
            DiscardClientPackage(built.package);
            RepublishClientResource(name);
            return;
        }
        const auto scripting       = GetScriptingModule();
        const auto resourceManager = scripting ? scripting->GetResourceManager() : nullptr;
        const auto *resource       = resourceManager ? resourceManager->GetResource(name) : nullptr;
        if (!resource || !resource->IsRunning()) {
            // Stopped while it was being built: there is nothing left to announce.
            DiscardClientPackage(built.package);
            return;
        }

        // Drop what the resource served before; it is recorded again below or it is gone.
        if (const auto hash = _packageHashes.find(name); hash != _packageHashes.end()) {
            _servedFiles.erase(Framework::Utils::Package::ServedFileName(name, hash->second));
            _packageHashes.erase(hash);
        }
        _packageSizes.erase(name);
        // The paks only when there are new ones to put in their place, or the resource now ships none.
        if (const auto paks = _assetPaks.find(name); paks != _assetPaks.end() && !built.paksFailed) {
            for (const auto &pak : paks->second) {
                _servedFiles.erase(Framework::Utils::StreamedAssets::PakFileName(name, pak.lane, pak.sha256));
            }
            _assetPaks.erase(paks);
        }

        size_t packagedFiles = 0;
        RecordClientPublish(name, std::move(built), packagedFiles);
        _assetFileServer.Publish(_servedFiles);
        Logging::GetLogger(FRAMEWORK_INNER_SERVER)->debug("Republished client resource '{}' ({} files); {} packages and {} resource(s) shipping asset paks are served", name, packagedFiles, _packageHashes.size(), _assetPaks.size());
        AnnounceResourceRefresh(name);
    }

    Framework::Networking::RPC::ResourceInfo Instance::DescribeResource(const std::string &name, const std::string &version) const {
        Framework::Networking::RPC::ResourceInfo info;
        info.name    = name;
        info.version = version;
        // Announced without a hash when packaging failed; the client refuses those unless the
        // resource ships assets only.
        if (const auto hash = _packageHashes.find(name); hash != _packageHashes.end()) {
            info.packageHash = hash->second;
            info.packageSize = _packageSizes.at(name);
        }
        if (const auto paks = _assetPaks.find(name); paks != _assetPaks.end()) {
            info.assetPaks = paks->second;
        }
        return info;
    }

    std::vector<Framework::Networking::RPC::ResourceInfo> Instance::DescribeClientResources() const {
        std::vector<Framework::Networking::RPC::ResourceInfo> resources;
        if (!_scriptingModule) {
            return resources;
        }
        for (const auto &resource : _scriptingModule->GetClientResourceList()) {
            resources.push_back(DescribeResource(resource.name, resource.version));
        }
        // A running resource with no client scripts still has its assets to send.
        const auto *manager = _scriptingModule->GetResourceManager();
        for (const auto &[name, paks] : _assetPaks) {
            const auto described = std::find_if(resources.begin(), resources.end(), [&name](const Framework::Networking::RPC::ResourceInfo &info) {
                return info.name == name;
            });
            const auto *resource = manager != nullptr ? manager->GetResource(name) : nullptr;
            if (described == resources.end() && resource != nullptr && resource->IsRunning()) {
                resources.push_back(DescribeResource(name, resource->GetVersion()));
            }
        }
        return resources;
    }

    void Instance::BroadcastResourceRefresh(const std::string &name) {
        if (!_scriptingModule || !_networkingEngine) {
            return;
        }
        auto *rm = _scriptingModule->GetResourceManager();
        if (!rm) {
            return;
        }
        const auto *resource = rm->GetResource(name);
        if (!resource) {
            return;
        }
        const auto net = _networkingEngine->GetNetworkServer();
        if (!net) {
            return;
        }

        // Republish this resource so its changed files are announced with fresh hashes; the whole set only
        // when the change could reach other packages. Clients are told once the new files are served,
        // which is a later tick: the build runs off this thread. See docs/resource_hot_reload.md.
        RepublishClientResource(resource->GetName());
    }

    bool Instance::AnnounceResourceRefresh(const std::string &name) {
        const auto *resource = _scriptingModule ? _scriptingModule->GetResourceManager()->GetResource(name) : nullptr;
        const auto net       = _networkingEngine ? _networkingEngine->GetNetworkServer() : nullptr;
        if (!resource || !net) {
            return false;
        }

        // Only resources with a client entry point or asset paks need a client-side refresh.
        const bool scripts = resource->GetManifest().GetMafiaHubConfig().HasClientContent();
        const bool assets  = _assetPaks.contains(resource->GetName());
        if (!scripts && !assets) {
            return false;
        }
        if (scripts && !_packageHashes.contains(resource->GetName())) {
            Logging::GetLogger(FRAMEWORK_INNER_SERVER)->error("Not broadcasting refresh of '{}': packaging failed", name);
            return false;
        }

        Framework::Networking::RPC::ResourceRefresh refresh;
        refresh.resources.push_back(DescribeResource(resource->GetName(), resource->GetVersion()));
        net->BroadcastRPC(refresh);

        Logging::GetLogger(FRAMEWORK_INNER_SERVER)->info("Broadcasting hot-reload of resource '{}' to clients", name);
        return true;
    }

    void Instance::BroadcastResourceStop(const std::string &name) {
        if (!_scriptingModule || !_networkingEngine) {
            return;
        }
        auto *rm = _scriptingModule->GetResourceManager();
        if (!rm) {
            return;
        }
        const auto *resource = rm->GetResource(name);
        if (!resource) {
            return;
        }
        // Only client resources, and those shipping assets, need a client-side stop.
        const bool assets = _assetPaks.erase(resource->GetName()) > 0;
        _assetPakBuilder.Forget(resource->GetName());
        if (!resource->GetManifest().GetMafiaHubConfig().HasClientContent() && !assets) {
            return;
        }

        const auto net = _networkingEngine->GetNetworkServer();
        if (!net) {
            return;
        }

        // No streamer rebuild: stopping ships no files.
        SendResourceStop(*resource);
    }

    void Instance::SendResourceStop(const Framework::Scripting::Resource &resource) {
        Framework::Networking::RPC::ResourceStop stop;
        Framework::Networking::RPC::ResourceInfo info;
        info.name    = resource.GetName();
        info.version = resource.GetVersion();
        stop.resources.push_back(std::move(info));
        _networkingEngine->GetNetworkServer()->BroadcastRPC(stop);

        Logging::GetLogger(FRAMEWORK_INNER_SERVER)->info("Broadcasting stop of resource '{}' to clients", resource.GetName());
    }

    void Instance::InitCommandListener() {
        Logging::GetLogger(FRAMEWORK_INNER_SERVER)->debug("Setting up command listener and processor...");

        _commandListener->SetCommandCallback([this](const std::string &command) {
            this->HandleCommand(command);
        });

        const auto addCommand = [this](std::string_view name, const Utils::CommandProc &proc, const std::string &description) {
            if (const auto registered = _commandProcessor->RegisterCommand(name, std::initializer_list<cxxopts::Option> {}, proc, description); !registered) {
                Logging::GetLogger(FRAMEWORK_INNER_SERVER)->error("Could not register the '{}' command (error {}): {}", name, static_cast<int>(registered.GetError()), registered.GetValue());
            }
        };

        addCommand(
            "help",
            [this](cxxopts::ParseResult &) {
                std::stringstream ss;
                for (const auto &name : _commandProcessor->GetCommandNames()) {
                    ss << fmt::format("{} {:>8}\n", name, _commandProcessor->GetCommandInfo(name)->options->help());
                }
                Logging::GetLogger(FRAMEWORK_INNER_SERVER)->info("Available commands:\n{}", ss.str());
            },
            "Show this help message");

        addCommand(
            "quit",
            [this](cxxopts::ParseResult &) {
                Logging::GetLogger(FRAMEWORK_INNER_SERVER)->info("Stopping server...");
                _stopRequested = true;
            },
            "Stop the server");

        // No argument: stop the server (back-compat). With one: stop a resource.
        addCommand(
            "stop",
            [this](cxxopts::ParseResult &result) {
                const auto &args = result.unmatched();
                if (args.empty()) {
                    Logging::GetLogger(FRAMEWORK_INNER_SERVER)->info("Stopping server...");
                    _stopRequested = true;
                    return;
                }
                auto *rm = _scriptingModule ? _scriptingModule->GetResourceManager() : nullptr;
                if (!rm) {
                    return;
                }
                auto res = rm->StopResource(args[0]);
                if (res) {
                    Logging::GetLogger(FRAMEWORK_INNER_SERVER)->info("Stopped resource '{}'", args[0]);
                }
                else {
                    Logging::GetLogger(FRAMEWORK_INNER_SERVER)->error("Failed to stop '{}': {}", args[0], res.GetError());
                }
            },
            "Stop a resource (stop <resource>), or the server if no resource is given");

        addCommand(
            "status",
            [this](cxxopts::ParseResult &) {
                Logging::GetLogger(FRAMEWORK_INNER_SERVER)->info("Server status:");
                Logging::GetLogger(FRAMEWORK_INNER_SERVER)->info("  Name: {}", _opts.modName);
                Logging::GetLogger(FRAMEWORK_INNER_SERVER)->info("  Host: {}:{}", _opts.bindHost, _opts.bindPort);

                if (_networkingEngine) {
                    const auto net  = _networkingEngine->GetNetworkServer();
                    const auto peer = net->GetPeer();
                    Logging::GetLogger(FRAMEWORK_INNER_SERVER)->info("  Players: {}/{}", peer->NumberOfConnections(), _limits.GetMaxPlayers());
                }
            },
            "Show server status");

        addCommand(
            "resmon",
            [this](cxxopts::ParseResult &result) {
                auto *engine = _scriptingModule ? _scriptingModule->GetEngine() : nullptr;
                if (!engine) {
                    return;
                }
                auto stats        = engine->GetRuntimeStats();
                const bool byHeap = !result.unmatched().empty() && result.unmatched()[0] == "heap";
                std::ranges::sort(stats, [byHeap](const Framework::Scripting::RuntimeStats &a, const Framework::Scripting::RuntimeStats &b) {
                    return byHeap ? a.heapUsedBytes + a.externalBytes > b.heapUsedBytes + b.externalBytes : a.scriptMsPerTick > b.scriptMsPerTick;
                });
                constexpr double kMB = 1024.0 * 1024.0;
                std::string table;
                if (byHeap) {
                    // The memory view: what each runtime holds, on the heap and outside it (Buffers, ArrayBuffers), and
                    // what collecting it costs.
                    table = fmt::format("{:<28} {:>8} {:>8} {:>9} {:>8} {:>8} {:>7}\n", "resource", "heap MB", "total MB", "limit MB", "ext MB", "GC ms/s", "GCs");
                    for (const auto &runtime : stats) {
                        table +=
                            fmt::format("{:<28} {:>8.1f} {:>8.1f} {:>9.0f} {:>8.1f} {:>8.2f} {:>7}\n", runtime.name, runtime.heapUsedBytes / kMB, runtime.heapTotalBytes / kMB, runtime.heapLimitBytes / kMB, runtime.externalBytes / kMB, runtime.gcMsPerSecond, runtime.gcPauses);
                    }
                }
                else {
                    table = fmt::format("{:<28} {:>8} {:>8} {:>8} {:>9} {:>8} {:>6}\n", "resource", "ms/tick", "max ms", "heap MB", "limit MB", "GC ms/s", "slow");
                    for (const auto &runtime : stats) {
                        table += fmt::format("{:<28} {:>8.2f} {:>8.1f} {:>8.1f} {:>9.0f} {:>8.2f} {:>6}\n", runtime.name, runtime.scriptMsPerTick, runtime.scriptMsMaxTick, runtime.heapUsedBytes / kMB, runtime.heapLimitBytes / kMB, runtime.gcMsPerSecond, runtime.slowReports);
                    }
                }
                const double slowMs        = engine->GetMonitor().GetSlowThresholdMs();
                const std::string slowNote = slowMs > 0.0 ? fmt::format("over {:.0f} ms since start", slowMs) : std::string("warnings off");
                Logging::GetLogger(FRAMEWORK_INNER_SERVER)->info("Resource monitor, last minute (slow: {}):\n{}", slowNote, table);
            },
            "Script time, heap and GC per resource over the last minute; resmon heap for the memory view");

        // Resource lifecycle commands. Helper folds the shared boilerplate
        // (resolve manager, require a name, log the result).
        auto resourceCommand = [this](std::string_view verb, auto op) {
            return [this, verb, op](cxxopts::ParseResult &result) {
                auto *rm = _scriptingModule ? _scriptingModule->GetResourceManager() : nullptr;
                if (!rm) {
                    return;
                }
                const auto &args = result.unmatched();
                if (args.empty()) {
                    Logging::GetLogger(FRAMEWORK_INNER_SERVER)->warn("Usage: {} <resource>", verb);
                    return;
                }
                auto res = op(rm, args[0]);
                if (res) {
                    Logging::GetLogger(FRAMEWORK_INNER_SERVER)->info("{}: '{}'", verb, args[0]);
                }
                else {
                    Logging::GetLogger(FRAMEWORK_INNER_SERVER)->error("Failed to {} '{}': {}", verb, args[0], res.GetError());
                }
            };
        };

        addCommand("start",
            resourceCommand("start",
                [](Framework::Scripting::ResourceManager *rm, const std::string &n) {
                    return rm->StartResource(n);
                }),
            "Start a resource: start <resource>");

        addCommand("restart",
            resourceCommand("restart",
                [](Framework::Scripting::ResourceManager *rm, const std::string &n) {
                    if (!rm->IsResourceRunning(n)) {
                        return Framework::Scripting::ResourceOperationResult(std::string("resource is not running (use start)"));
                    }
                    return rm->RestartResource(n);
                }),
            "Reload a running resource's code: restart <resource>");

        // Start-or-reload — the canonical verb FiveM/MTASA operators expect.
        addCommand("ensure",
            resourceCommand("ensure",
                [](Framework::Scripting::ResourceManager *rm, const std::string &n) {
                    return rm->IsResourceRunning(n) ? rm->RefreshResource(n) : rm->StartResource(n);
                }),
            "Start or reload a resource: ensure <resource>");

        // Re-scan for new/changed resources (manifests), without restarting.
        addCommand(
            "refresh",
            [this](cxxopts::ParseResult &) {
                auto *rm = _scriptingModule ? _scriptingModule->GetResourceManager() : nullptr;
                if (!rm) {
                    return;
                }
                auto added = rm->Rescan();
                Logging::GetLogger(FRAMEWORK_INNER_SERVER)->info("Refreshed resources ({} new)", added.size());
            },
            "Re-scan the resources directory for new/changed resources");

        addCommand(
            "refreshall",
            [this](cxxopts::ParseResult &) {
                auto *rm = _scriptingModule ? _scriptingModule->GetResourceManager() : nullptr;
                if (!rm) {
                    return;
                }
                auto res = rm->RefreshAll();
                if (res) {
                    Logging::GetLogger(FRAMEWORK_INNER_SERVER)->info("Refreshed all resources ({} affected)", res.GetValue().size());
                }
                else {
                    Logging::GetLogger(FRAMEWORK_INNER_SERVER)->error("Failed to refresh all resources: {}", res.GetError());
                }
            },
            "Re-scan and reload all running resources from disk");

        Logging::GetLogger(FRAMEWORK_INNER_SERVER)->debug("Command listener and processor initialized");
    }

    void Instance::HandleCommand(std::string_view command) {
        try {
            auto result = _commandProcessor->ProcessCommand(command);
            if (result.GetError() != Utils::CommandProcessorError::COMMAND_NONE) {
                switch (result.GetError()) {
                case Utils::CommandProcessorError::COMMAND_PRINT_HELP: Logging::GetLogger(FRAMEWORK_INNER_SERVER)->info("{}", result.GetValue()); break;
                case Utils::CommandProcessorError::COMMAND_UNKNOWN: {
                    // Not a built-in command; hand it to the mod override and the scripting layer.
                    std::vector<std::string> tokens = Utils::CommandProcessor::Tokenize(command);
                    if (!tokens.empty()) {
                        const std::string name = std::move(tokens.front());
                        tokens.erase(tokens.begin());
                        OnConsoleCommand(std::string(command), name, tokens);
                        EmitConsoleCommand(name, tokens);
                    }
                    break;
                }
                case Utils::CommandProcessorError::COMMAND_EMPTY_INPUT: break;
                case Utils::CommandProcessorError::COMMAND_INTERNAL_ERROR: Logging::GetLogger(FRAMEWORK_INNER_SERVER)->error("Error processing command ({}): {}", command, result.GetValue()); break;
                default: Logging::GetLogger(FRAMEWORK_INNER_SERVER)->error("Error processing command ({}): {}", command, static_cast<int>(result.GetError())); break;
                }
            }
        }
        catch (const std::exception &ex) {
            Logging::GetLogger(FRAMEWORK_INNER_SERVER)->error("Error processing command: {}", ex.what());
        }
    }

    void Instance::EmitConsoleCommand(const std::string &command, const std::vector<std::string> &args) {
        if (!_scriptingModule) {
            return;
        }
        auto *engine          = _scriptingModule->GetEngine();
        auto *resourceManager = _scriptingModule->GetResourceManager();
        if (!engine || !resourceManager || !engine->IsInitialized()) {
            return;
        }

        Framework::Scripting::EngineScope scope(engine);
        v8::Isolate *isolate           = scope.Isolate();
        v8::Local<v8::Context> context = scope.Context();

        v8::Local<v8::Array> argsArr = v8::Array::New(isolate, static_cast<int>(args.size()));
        for (size_t i = 0; i < args.size(); ++i) {
            argsArr->Set(context, static_cast<uint32_t>(i), v8pp::to_v8(isolate, args[i])).Check();
        }

        std::vector<v8::Local<v8::Value>> eventArgs;
        eventArgs.push_back(v8pp::to_v8(isolate, command));
        eventArgs.push_back(argsArr);
        resourceManager->GetEvents().EmitReserved(isolate, context, "consoleCommand", eventArgs);
    }

    void Instance::DispatchVoiceChanges() {
        // Drained even without scripting, or the relay's queues grow for the life of the process.
        _voiceServer.DrainTalkingChanges(_voiceTalkingChanges);
        _voiceServer.DrainTierChanges(_voiceTierChanges);
        if (_voiceTalkingChanges.empty() && _voiceTierChanges.empty()) {
            return;
        }
        if (_devtools) {
            for (const Voice::TalkingChange &change : _voiceTalkingChanges) {
                _devtools->Events().Record({.kind = "voice.talking", .player = change.guid, .data = {{"talking", change.talking}}});
            }
            for (const Voice::TierChange &change : _voiceTierChanges) {
                _devtools->Events().Record({.kind = "voice.tier", .player = change.guid, .data = {{"tier", Voice::TierName(change.tier)}}});
            }
        }

        auto *engine          = _scriptingModule ? _scriptingModule->GetEngine() : nullptr;
        auto *resourceManager = _scriptingModule ? _scriptingModule->GetResourceManager() : nullptr;
        const bool scripting  = engine != nullptr && resourceManager != nullptr && engine->IsInitialized();

        auto *networking  = GetNetworkingEngine();
        auto *server      = networking ? networking->GetNetworkServer() : nullptr;
        auto *replication = server ? server->GetReplicationManager() : nullptr;

        // A peer whose viewer is already gone is skipped rather than reported against a
        // network id that no longer names anyone.
        const auto networkIdOf = [replication](uint64_t guid) -> std::optional<uint64_t> {
            const uint64_t viewer = replication ? replication->GetViewerId(static_cast<MafiaNet::PeerGuid>(guid)) : 0;
            return viewer != 0 ? std::optional<uint64_t>(viewer) : std::nullopt;
        };

        for (const Voice::TalkingChange &change : _voiceTalkingChanges) {
            if (const std::optional<uint64_t> networkId = networkIdOf(change.guid)) {
                OnPlayerVoiceStateChanged(*networkId, change.talking);
            }
        }

        if (!scripting) {
            return;
        }

        Framework::Scripting::EngineScope scope(engine);
        v8::Isolate *isolate           = scope.Isolate();
        v8::Local<v8::Context> context = scope.Context();

        for (const Voice::TalkingChange &change : _voiceTalkingChanges) {
            if (const std::optional<uint64_t> networkId = networkIdOf(change.guid)) {
                std::vector<v8::Local<v8::Value>> args {ScriptPlayer(isolate, *networkId)};
                resourceManager->GetEvents().EmitReserved(isolate, context, change.talking ? "playerVoiceStart" : "playerVoiceStop", args);
            }
        }

        for (const Voice::TierChange &change : _voiceTierChanges) {
            if (const std::optional<uint64_t> networkId = networkIdOf(change.guid)) {
                std::vector<v8::Local<v8::Value>> args {ScriptPlayer(isolate, *networkId), v8pp::to_v8(isolate, static_cast<uint32_t>(change.tier))};
                resourceManager->GetEvents().EmitReserved(isolate, context, "playerVoiceTierChange", args);
            }
        }
    }

    void Instance::Shutdown() {
        if (_shuttingDown) {
            return;
        }
        if (_packetThread.OnPacketThread()) {
            // Shutting down joins the packet thread, which this is. Run() is asked to stop instead,
            // and whoever called it shuts the server down from there, as after a signal.
            Logging::GetLogger(FRAMEWORK_INNER_SERVER)->critical("Instance::Shutdown was called from a packet handler, which cannot stop the thread it runs on; the server is asked to stop instead. Shut down from the thread that runs it");
            _stopRequested = true;
            return;
        }

        _shuttingDown = true;
        // Run() may still be looping: end it before a tick can observe a half-torn-down
        // instance. Lifecycle::Shutdown() below clears _initialized far too late for that.
        _stopRequested = true;

        // No packet is handled from here on. A handler in progress finishes first, and may be waiting
        // for scripts (a synchronous event), which wait for the world: it is let go for the join.
        if (_scriptThread && _worldHeld) {
            _scriptThread->UnlockWorld();
            _worldHeld = false;
        }
        _packetThread.Stop();
        // A command in progress on the script thread may be waiting for the world too.
        if (_devtools) {
            _devtools->Stop();
        }

        // As in Init(): this thread has the world until the script thread is gone.
        if (_scriptThread && !_worldHeld) {
            _scriptThread->LockWorld();
            _worldHeld = true;
        }

        PreShutdown();

        Integrations::Shared::Scripting::ReleaseStateBagEvents(_stateBagEvents);

        // What ends in script is ended where scripts run.
        RunOnScriptThread([this] {
            // Holds Promises of the engine torn down below.
            _connectionGate.Shutdown();
            if (_scriptingModule) {
                _scriptingModule->PreShutdown();
            }
        });
        CoreModules::SetConnectionGate(nullptr);
        CoreModules::SetPlayerLimits(nullptr);

        // Detach from the peer before the networking engine tears it down.
        _voiceServer.Shutdown();

        // No tick will run a request or a completion from here on. The web server goes first: its workers
        // post to the scheduler, so they are stopped and joined before it is destroyed (requests waiting on
        // a tick are answered 503). Background work then finishes before the objects it reads go.
        if (_webServer) {
            _webServer->Shutdown();
            _webServer->SetTickThreadScheduler(nullptr);
        }
        CoreModules::SetTaskScheduler(nullptr);
        _scheduler.reset();

        if (_networkingEngine) {
            _networkingEngine->Shutdown();
        }
        CoreModules::SetTickWorkers(nullptr);
        _tickWorkers.reset();

        // The runtimes are freed on the thread that ran them, which then has nothing left to run.
        RunOnScriptThread([this] {
            if (_scriptingModule) {
                _scriptingModule->Shutdown();
            }
        });
        if (_scriptThread) {
            _scriptThread->Stop();
            _scriptThread->UnlockWorld();
            _worldHeld = false;
            _scriptThread.reset();
        }

        if (_webServer) {
            _webServer->Shutdown();
        }

        if (_commandListener) {
            _commandListener->Shutdown();
        }

        // Joins the ping thread, which may be waiting on an unreachable masterlist: after everything
        // that has something to lose if the process is killed meanwhile.
        if (_masterlist->IsInitialized()) {
            _masterlist->Shutdown();
        }
        // Notes that this run ended cleanly: the next one reports a crash otherwise.
        _telemetry->Shutdown();

        // Drain, never close: the reporter outlives this instance.
        if (_crashReporter && _crashReporter->IsInitialized()) {
            _crashReporter->Flush();
        }

        // Detach signal handlers
        sig_detach(this);

        CoreModules::SetWebserver(nullptr);
        CoreModules::SetNetworkPeer(nullptr);
        CoreModules::SetReplication(nullptr);
        CoreModules::SetVoiceServer(nullptr);
        CoreModules::SetScriptingModule(nullptr);
        CoreModules::Reset();

        _devtools.reset();

        Lifecycle::Shutdown();

        // Last: flush and tear down the async logging thread pool before static
        // destruction can race it.
        Logging::GetInstance()->Shutdown();
    }

    void Instance::Update() {
        const auto start = std::chrono::steady_clock::now();
        if (_nextTick <= start) {
            FW_PROFILE_SCOPE_N("Server::Tick");
            TickBreakdown tick;
            // Charges the time since the last lap to `into`.
            auto lapStart  = start;
            const auto lap = [&lapStart](double &into) {
                const auto now = std::chrono::steady_clock::now();
                into += std::chrono::duration<double, std::milli>(now - lapStart).count();
                lapStart = now;
            };

            // The tick takes the world from the script thread: at once when scripts are idle, at a running
            // script's next safe point otherwise. That wait is all a tick spends on scripts.
            if (!_worldHeld) {
                FW_PROFILE_SCOPE_N("Server::WaitForScripts");
                _scriptThread->LockWorld();
                _worldHeld = true;
            }
            lap(tick.scriptsMs);

            // What background work finished and what other threads asked of this one: run before the
            // replication pass, so what it changes leaves with this tick.
            if (_scheduler) {
                FW_PROFILE_SCOPE_N("Server::TickThreadTasks");
                _scheduler->Drain();
            }

            // Tick work consumes the interval; overruns leave no wait and no catch-up backlog.
            const auto endTick = [this, start] {
                _nextTick = start + std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(GetTickInterval()));
                // The world is the scripts' again until the next tick.
                _worldHeld = false;
                _scriptThread->UnlockWorld();
            };

            // Between two ticks, so a command sees what the last one left whole.
            if (_devtools) {
                FW_PROFILE_SCOPE_N("Server::Devtools");
                _devtools->ServiceTick(_ticks.Count());
                if (!_ticks.Take()) {
                    endTick();
                    return;
                }
            }

            // Voice frames are routed as they arrive, on MafiaNet's thread, and must see the worlds
            // scripts and PostUpdate set last tick, not the ones from before them.
            auto *replication = _networkingEngine ? _networkingEngine->GetNetworkServer()->GetReplicationManager() : nullptr;
            if (replication) {
                FW_PROFILE_SCOPE_N("Server::VoicePositions");
                _voiceServer.SyncAvatars(*replication);
            }

            // Before the replication pass below, so attached labels stream from where their targets
            // are now.
            if (replication) {
                FW_PROFILE_SCOPE_N("Server::TextLabels");
                Framework::Scripting::Builtins::TextLabel::FollowTargets(*replication);
            }
            lap(tick.otherMs);

            if (_networkingEngine) {
                FW_PROFILE_SCOPE_N("Server::Networking");
                _networkingEngine->Update();
            }
            // No packet is handled here: that is the packet thread's. What the tick does for the
            // network is the replication pass, reported apart from the little that is left.
            double networkingMs = 0.0;
            lap(networkingMs);
            if (replication) {
                tick.replicationPassMs = replication->LastPassMs();
            }
            tick.networkMs = std::max(0.0, networkingMs - tick.replicationPassMs);

            if (replication) {
                FW_PROFILE_SCOPE_N("Server::Voice");
                _voiceServer.Update();
            }

            // Voice events, the runtimes, admission and console commands all end in script: they run on the
            // script thread's own round.
            lap(tick.networkMs);

            if (_masterlist->IsInitialized()) {
                FW_PROFILE_SCOPE_N("Server::MasterlistPing");
                Services::ServerInfo info {};
                info.port           = _opts.bindPort;
                info.gameMode       = _opts.modName;
                info.version        = _opts.modVersion;
                info.maxPlayers     = _limits.GetMaxPlayers();
                auto *peer          = _networkingEngine->GetNetworkServer()->GetPeer();
                info.currentPlayers = peer ? peer->NumberOfConnections() : 0;
                info.passworded     = !_opts.bindPassword.empty();
                _masterlist->Ping(info);
            }

            // Game services read the world through CoreModules without checking it; ticking them
            // with no replication manager is a null dereference in whichever one looks first.
            lap(tick.otherMs);
            if (replication) {
                FW_PROFILE_SCOPE_N("Server::PostUpdate");
                PostUpdate();
            }
            lap(tick.gameMs);

            FW_PROFILE_FRAME();

            const auto end      = std::chrono::steady_clock::now();
            const double tickMs = std::chrono::duration<double, std::milli>(end - start).count();
            tick.totalMs        = tickMs;
            // A wait still going on is in it: scripts that never get the world cannot say so themselves.
            tick.scriptsWaitedMs = std::chrono::duration<double, std::milli>(_scriptThread->TakeLongestWaitForWorld()).count();
            FW_PROFILE_PLOT("server.scriptsWaitedMs", tick.scriptsWaitedMs);
            _lastTick = tick;
            RecordTelemetryTick(tick);
            if (tickMs >= kTickHitchWarnMs) {
                ++_suppressedHitches;
                if (std::chrono::duration<double, std::milli>(end - _lastHitchWarnAt).count() >= kTickHitchWarnIntervalMs) {
                    Logging::GetLogger(FRAMEWORK_INNER_SERVER)->warn("Server tick took {:.0f} ms against a {:.0f} ms budget ({} slow tick(s) since the last warning): {}", tickMs, Utils::Time::SecondsToMs(GetTickInterval()), _suppressedHitches, tick.Describe());
                    _lastHitchWarnAt   = end;
                    _suppressedHitches = 0;
                }
            }

            const double budgetMs = Utils::Time::SecondsToMs(GetTickInterval());
            if (tickMs > budgetMs) {
                if (_overrunTicks++ == 0) {
                    _overrunSince = start;
                }
                _overrunScriptsWaitedMs = std::max(_overrunScriptsWaitedMs, tick.scriptsWaitedMs);
                const double overrunMs  = std::chrono::duration<double, std::milli>(end - _overrunSince).count();
                if (overrunMs >= kTickOverrunWarnAfterMs && std::chrono::duration<double, std::milli>(end - _lastOverrunWarnAt).count() >= kTickOverrunWarnIntervalMs) {
                    Logging::GetLogger(FRAMEWORK_INNER_SERVER)
                        ->warn("Server ticks have overrun their {:.1f} ms budget for {:.1f} s ({} in a row), so the server ticks slower than it is set to. The last took {:.1f} ms: {}. Scripts waited up to {:.0f} ms for the world", budgetMs, overrunMs / 1000.0, _overrunTicks,
                            tickMs, tick.Describe(), _overrunScriptsWaitedMs);
                    _lastOverrunWarnAt      = end;
                    _overrunScriptsWaitedMs = 0.0;
                }
            }
            else {
                _overrunTicks           = 0;
                _overrunScriptsWaitedMs = 0.0;
            }

            if (_devtools) {
                _ticks.Record(tick, budgetMs);
            }

            endTick();
        }
        else {
            std::this_thread::sleep_until(_nextTick);
        }
    }
    void Instance::Run() {
        [[maybe_unused]] const TimerResolutionScope timerResolution;
        while (_initialized && !_stopRequested) {
            Update();
        }

        if (_stopRequested) {
            Logging::GetLogger(FRAMEWORK_INNER_SERVER)->info("Shutdown requested, shutting down");
        }
    }

    void Instance::OnSignal(const sig_signal_t signal) {
        // Runs inside the signal handler, on top of whatever the interrupted
        // thread was doing -- a V8 call, a socket read, a malloc. Tearing the
        // server down from here frees everything under that frame and returns
        // into it, which ends in SIGABRT, and logging or allocating is not
        // signal-safe either. Only raise the flag; Run() returns on its next
        // check and the caller's Shutdown() does the rest on the main thread.
        if (signal.context != sig_ctx_sys()) {
            return;
        }

        _stopRequested = true;
    }

    void Instance::RegisterScriptingBuiltins(Framework::Scripting::Engine *engine) {
        // JS bindings are registered by ServerScriptingModule::RegisterFrameworkBindings
        // This method is called to allow mod-specific customization
        ModuleRegister(engine);
    }

} // namespace Framework::Integrations::Server
