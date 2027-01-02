/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2023, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include <networking/account_key.h>
#include <networking/replication/replication_manager.h>
#include <networking/rpc/rpc_identifier.h>

#include "asset_downloader.h"
#include "connection_state.h"
#include "resource_packages.h"
#include <devtools/devtools.h>
#include <external/discord/wrapper.h>
#include <external/imgui/wrapper.h>
#include <utils/error.h>
#include <utils/lifecycle.h>
#include <utils/result.h>

#include <external/sentry/wrapper.h>
#include <function2/function2.hpp>
#include <graphics/renderer.h>
#include <graphics/renderio.h>

#include "integrations/client/ui/chat_box.h"
#include "integrations/client/ui/media_prompt.h"
#include "networking/engine.h"
#include "networking/rpc/chat_message.h"
#include "networking/rpc/server_resources.h"
#include "utils/streamed_assets/policy.h"
#include "voice/client/voice_client.h"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "scripting/module.h"

#include <nlohmann/json.hpp>

#include <gui/manager.h>

#include <input/input.h>

namespace Framework::Integrations::Client {
    class Instance;

    /** One asset pak a resource ships, at its place in this server's cache once downloaded. */
    struct ResourceAssetPak {
        std::string resource;
        Framework::Networking::RPC::AssetPakInfo info;
        std::string path;
    };

    struct InstanceOptions {
        // Root of everything the client caches from servers (resource packages and asset paks, under
        // `servers/`). Empty keeps the legacy %APPDATA%\MafiaHubIntegration; a mod that must not write
        // outside its own folder points this inside it.
        std::string cacheRoot;

        // The player's account key (networking/account_key.h), created on the first connection.
        // It IS the account on every server: losing it loses them, so keep it out of anything a
        // player clears to fix a download. Empty puts it at <cacheRoot>/account.key.
        std::filesystem::path accountKeyPath;

        // Where the player's answers to pages asking for their microphone and camera are saved (gui/media_access.h).
        // Empty puts it at <cacheRoot>/media_permissions.json.
        std::filesystem::path mediaPermissionsPath;

        // A first download whose missing asset paks exceed this waits for GrantAssetConsent().
        uint64_t assetConsentThreshold = ~0ull;

        // A server's download mirrors on loopback, private or link-local hosts other than the server
        // itself are skipped: the list is the server's, and a player's own network is not its to aim
        // at. Set for a development setup that mirrors from another machine on the LAN.
        bool allowPrivateDownloadMirrors = false;

        // What a server's asset paks may carry, the same policy the mod's server builds them with.
        // The server is the threat model: with a policy set, a downloaded pak that fails it is never
        // announced. Left null, paks are announced unchecked and the mod must validate them itself
        // (Utils::StreamedAssets::PakArchive::Validate) before mounting.
        std::shared_ptr<const Utils::StreamedAssets::Policy> assetPakPolicy;

        // A download that does nothing observable for this long (no request, no answer, no byte, no
        // pause it is sitting out) is given up as stalled. Waiting in a busy server's queue is not
        // silence. 0 never gives up on its own; the transport's own timeouts still apply.
        uint32_t downloadStallTimeoutMs = 60000;
        // How long one file waits in a busy server's queue before the download fails; 0 waits for as
        // long as the server keeps answering.
        uint32_t downloadQueueWaitMs = 0;

        int64_t discordAppId                = 0;
        bool usePresence                    = true;
        bool useRenderer                    = true;
        [[maybe_unused]] bool useNetworking = true;
        bool useImGUI                       = false;

        // networked game metadata (required)
        std::string gameName;
        std::string gameVersion;
        std::string modSlug;
        std::string modVersion;

        bool verifyBuildToken = true; // false bypasses the build/version mismatch challenge

        // Deployment salt keying every RPC identifier (see networking/rpc/rpc_identifier.h). Must be
        // the same on client and server; a release build sets it from its own secret.
        uint64_t rpcIdentifierSalt = Framework::Networking::RPC::kDefaultIdentifierSalt;

        bool initRendererManually = false;

        // Lets an agent on this machine inspect and change the running client, and run code in it
        // (docs/devtools.md). For development builds: a mod must not let a player's setting or a server
        // turn it on. Only works in a build that has them: devtoolsFactory.
        bool devtools = false;
        // Integrations::Client::CreateDevtools (devtools/client_commands.h), in the mod's development builds. A
        // program that never names it does not contain the devtools.
        std::unique_ptr<Framework::Devtools::Devtools> (*devtoolsFactory)(Instance &) = nullptr;
        // What the agent's tools for this client are named after; two running at once need two names.
        std::string devtoolsName = "client";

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

        // Optional UI font (TTF). Empty -> ImGui's embedded ASCII-only font.
        // A Unicode-covering font enables non-Latin scripts (e.g. Cyrillic).
        std::string imguiFontPath;
        float imguiFontSize = 16.0f;
        // Named fonts the mod draws with, looked up through GetImGUI()->GetFont(name).
        std::vector<External::ImGUI::FontSource> imguiFonts;

        Graphics::RendererConfiguration rendererOptions = {};
    };

    struct CurrentState {
        std::string host;
        int32_t port;
        std::string nickname;
        std::string password;
        // Opaque string handed to the server's playerConnecting handlers (a launcher-issued join
        // ticket, typically). Empty when the connection was not given one.
        std::string ticket;
        uint32_t serverIDHash;
    };

    enum class InitialAssetProcessingDecision {
        Continue,
        Defer,
    };

    class Instance: public Framework::Lifecycle {
      private:
        bool _renderInitialized = false;
        InstanceOptions _opts;

        std::unique_ptr<Networking::Engine> _networkingEngine;
        std::unique_ptr<External::Discord::Wrapper> _presence;
        std::unique_ptr<Graphics::Renderer> _renderer;
        std::unique_ptr<Graphics::RenderIO> _renderIO;
        std::unique_ptr<Client::Scripting::ClientScriptingModule> _scriptingModule;
        // Subscription raising entityStateChange; released on shutdown.
        Framework::Networking::Replication::StateChangeHandle _stateBagEvents = Framework::Networking::Replication::kInvalidStateChangeHandle;
        std::unique_ptr<Framework::GUI::Manager> _webManager;
        // Not owned; the reporter is process-wide.
        External::Sentry::Wrapper *_crashReporter = nullptr;

        // gui
        std::unique_ptr<External::ImGUI::Wrapper> _imguiApp;

        // Local state tracking
        CurrentState _currentState;

        // assets
        AssetDownloadStatus _downloadStatus {};
        AssetDownloader _assetDownloader;
        // Throughput sampling for AssetDownloadStatus::bytesPerSecond, one per transfer.
        struct DownloadRate {
            int64_t sampleMs      = 0;
            uint64_t sampleBytes  = 0;
            double bytesPerSecond = 0.0;
            uint64_t Sample(int64_t nowMs, uint64_t bytes);
        };
        DownloadRate _downloadRate;
        DownloadRate _deferredRate;
        std::string _downloadToken;
        std::string _downloadUrl;
        ConnectionPhase _connectionPhase = ConnectionPhase::Disconnected;
        std::string _assetCachePath;
        bool _initialDownloadDone {};
        uint64_t _assetProcessingGeneration {};
        uint64_t _deferredInitialAssetProcessingGeneration {};
        bool _resumingDeferredInitialAssetProcessing {};

        // Pending resources from server (stored here to survive scripting module reset)
        std::vector<Client::Scripting::ServerResourceInfo> _pendingServerResources;

        // Client resources the server hot-reloaded; refreshed after the next
        // asset re-sync completes (dev mode). Empty on a normal connect.
        std::vector<Client::Scripting::ServerResourceInfo> _pendingRefreshResources;

        ResourcePackageMounter _packageMounter;

        // The asset paks the server announced for this session, and whether they are on disk.
        std::vector<ResourceAssetPak> _assetPaks;
        bool _assetPaksDownloaded {};
        // Paks the join does not wait for: fetched by a transfer of their own once the blocking ones are
        // in, and moved into _assetPaks as they land.
        std::vector<ResourceAssetPak> _deferredPaks;
        AssetDownloader _deferredDownloader;
        AssetDownloadStatus _deferredStatus {};
        // Bytes a held first download is waiting on consent for; 0 when none is held.
        uint64_t _assetConsentBytes {};

        // Replaces the asset paks of every resource in `resources` with what it announces. On the first
        // connect a pak marked deferred waits in _deferredPaks; a refresh fetches everything at once,
        // except a deferred pak the first connect's transfer is still fetching, which stays with it.
        void AnnounceAssetPaks(const std::vector<Client::Scripting::ServerResourceInfo> &resources, bool holdDeferred);
        // Older paks a job may take chunks from: earlier versions of the same lane in this server's
        // cache, the same pak in another server's. Nothing for a package: a changed one shares no bytes.
        std::vector<std::string> ReuseCandidates(const std::string &fileName, const std::string &path) const;
        AssetDownloader::Job MakeJob(const std::string &fileName, const std::string &cacheName, const std::string &sha256, uint64_t size) const;
        std::vector<AssetDownloader::Source> DownloadSources() const;
        void StartDeferredDownload();
        void PollDeferredDownload();
        // Every announced asset pak is on disk at its announced size.
        bool VerifyAssetPaks() const;
        // Drops from `paks` every pak the mod's policy refuses, deleting its file. Returns how many.
        size_t RefuseInvalidAssetPaks(std::vector<ResourceAssetPak> &paks) const;
        // Removes cached paks the server no longer announces, and the partials of files no transfer will
        // come back for; one still mounted stays until the next session. Nothing while a transfer runs.
        void PruneAssetPaks(const std::string &cacheDir) const;

        // The server's replicated server.json subset, decoded from the MafiaNet session payload the
        // moment the connection surfaces. Available before the asset phase and before any client
        // script runs, which is what lets a project pick what to load from it.
        nlohmann::json _serverConfig;

        // Set when the connection is accepted, which is the server's admission: until then the request
        // waits on the server's playerConnecting gate and the client holds nothing of the server's.
        bool _admitted {};
        // Last line the server's gate sent while this connection waited; cleared on admission.
        std::string _admissionStatus;

        // Loaded on first use; see InstanceOptions::accountKeyPath.
        std::optional<Framework::Networking::AccountKey> _accountKey;

        // Handshake state carried from ServerResources until the spawn barrier (ClientSpawnReady /
        // ServerSpawnReady) completes.
        float _serverTickRate {};
        // One-shot latch so a stray or repeated ServerSpawnReady can't re-run the mod's finalization.
        bool _connectionFinalized {};
        // ClientSpawnReady went out on this connection: only then is a ServerSpawnReady expected.
        bool _spawnReadySent {};
        bool _spawnBarrierArmed {};
        bool _projectSpawnReady {};

        // Human-readable reason for the last remote disconnection; empty when it was locally
        // initiated (user quit). Set before OnConnectionClosed() fires.
        std::string _lastDisconnectionReason;

        // Removes pre-packaging extracted resource directories left in the asset cache.
        static void PurgeLegacyPlaintextCache(const std::string &cacheDir);

        // Returns the resources that failed to mount; the caller must not start those.
        std::vector<std::string> MountResourcePackages(const std::vector<Client::Scripting::ServerResourceInfo> &resources);

        // One-shot: serve fw://resources/<resource>/<file> from the asset cache (scripted web views).
        bool _resourceSchemeRegistered {};

        // Backs that origin, following the asset cache as it moves between
        // servers.
        std::shared_ptr<Framework::GUI::Resources::DirectoryProvider> _resourceProvider;

        UI::ChatBox _chatBox;
        std::unique_ptr<UI::MediaPrompt> _mediaPrompt;

        // Unconditional: no InstanceOptions switch. A client with no microphone degrades to
        // listen-only rather than opting out.
        Voice::VoiceClient _voiceClient;

        // Null unless InstanceOptions::devtools.
        std::unique_ptr<Framework::Devtools::Devtools> _devtools;
        uint64_t _devtoolsTick  = 0;
        bool _voiceLocalTalking = false;

        // Runs after the voice pump, never from inside it: a handler is free to call back into Voice.
        void DispatchVoiceTalkingChanges();

        void InitNetworkingMessages();
        void InitAssetDownloader();
        void InitProtocolHandler();
        // True once the initial resources started on a connection that is still current.
        bool OnAssetsDownloaded(bool success);
        // Reads a transfer's progress into |status|; true once it finished, with |success| its outcome.
        static bool ReadDownloadStatus(AssetDownloader &downloader, DownloadRate &rate, AssetDownloadStatus &status, bool &success);
        bool IsDownloadStalled(const AssetDownloader &downloader, int64_t nowMs) const;
        // Registers the origin once, and re-points it at the current asset cache
        // on every call.
        void RegisterResourceSchemeHandler();
        // Targeted re-sync for a hot-reload (does not stop all resources).
        void SyncResourceUpdatesFromServer();
        void InitCacheAssetFolders();
        void RegisterScriptingBuiltins(Framework::Scripting::Engine *);
        void TrySignalConnectionSpawnReady();

      public:
        Instance();
        virtual ~Instance();

        [[nodiscard]] Utils::Result<void, Error> Init(InstanceOptions &);
        void Shutdown() override;

        void Render();
        void Update() override;
        void UpdateNetworking();

        // Override what you need; this is the whole extension surface (no Set*Callback setters).
        // Order: Init -> PostInit; tick: Update -> PostUpdate, Render -> PostRender; Shutdown -> PreShutdown.
        // On connect: assets -> OnInitialAssetDownloadReady -> scripting init
        // (ModuleRegister) -> PostScriptInit -> OnInitialReplicationDownloaded
        // -> OnConnectionFinalized.
        virtual void PostInit() {}
        // The question a page's request for the microphone or camera puts to the player, and the sign while one is on.
        // Override to return one the mod draws itself. Called once, in Init.
        virtual std::unique_ptr<UI::MediaPrompt> CreateMediaPrompt() {
            return std::make_unique<UI::MediaPrompt>();
        }
        virtual void PostUpdate() {}
        virtual void PostRender() {}
        virtual void PreShutdown() {}
        // Client scripting comes up only after a connection; unavailable before this.
        virtual void PostScriptInit() {}
        virtual void ModuleRegister(Framework::Scripting::Engine *engine) {
            (void)engine;
        }

        virtual void OnConnectionFinalized(float serverTickRate) {
            (void)serverTickRate;
        }
        virtual bool RequiresExplicitConnectionSpawnReady() const {
            return false;
        }
        virtual void OnConnectionClosed() {}
        /** First replica download for this connection completed. */
        virtual void OnInitialReplicationDownloaded() {}
        virtual void OnAssetsDownloadFinished(bool success) {
            (void)success;
        }
        virtual InitialAssetProcessingDecision OnInitialAssetDownloadReady(uint64_t generation, const AssetDownloadStatus &status) {
            (void)generation;
            (void)status;
            return InitialAssetProcessingDecision::Continue;
        }
        virtual void OnAssetsDownloadProgress(const AssetDownloadStatus &status) {
            (void)status;
        }
        /**
         * The session's asset paks changed: the first download completed (just before
         * OnInitialAssetDownloadReady), a refresh downloaded a resource's new paks, or a resource
         * stopped. Read them with GetResourceAssetPaks().
         */
        virtual void OnResourceAssetPaksChanged() {}
        virtual void OnConnectionPhaseChanged(ConnectionPhase phase) {
            (void)phase;
        }

        // The language the player's game runs in, as a BCP 47 tag ("en", "pt-BR"). Read at every
        // connection and sent with the request, so the server's scripts have it from playerConnecting on
        // (connection.language, player.language). Empty: they are told it is unknown.
        virtual std::string GetLanguage() const {
            return {};
        }

        // The server's admission gate sent a line for the player ("checking the whitelist", a queue
        // position) while this connection waits to be let in. Remote text: bounded, but not trusted.
        virtual void OnAdmissionStatus(const std::string &message) {
            (void)message;
        }
        virtual void OnChatMessageReceived(const Framework::Networking::RPC::ChatMessage &msg) {
            (void)msg;
        }

        // The local player started or stopped talking; also emitted as the "voiceStart" /
        // "voiceStop" events. Client-side voice is local only: who else is talking is the
        // server's answer to give, not this client's mixer's.
        virtual void OnLocalVoiceStateChanged(bool talking) {
            (void)talking;
        }

        // Deep link (custom URL protocol) that launched the client. Fires once at the end of Init();
        // url is the raw, un-decoded URI.
        virtual void OnProtocolLaunch(const std::string &url) {
            (void)url;
        }

        [[nodiscard]] Utils::Result<void, Error> RenderInit();

        [[nodiscard]] Utils::Result<void, Error> ConnectToServer(const std::string &host, int32_t port, const std::string &password = "");

        // The account this client proves to every server it joins, as scripts there read it in
        // player.accountId. Loads or creates the key on first call; empty when it cannot (logged).
        std::string GetAccountId();

        // Where the account key lives: InstanceOptions::accountKeyPath or its default.
        std::filesystem::path GetAccountKeyPath() const;

        void DownloadsAssetsFromConnectedServer();
        void SignalConnectionSpawnReady();
        // Resumes a deferred initial asset phase. True only when every announced
        // resource started (resourceStart promises settled) and the connection
        // that asked for them is still the current one.
        bool CompleteDeferredInitialAssetProcessing(uint64_t generation, bool success);

      private:
        // Cancel any in-flight transfer and fetch the packages and asset paks of |resources| over
        // HTTP from the connected server's game port.
        void StartAssetDownload(const std::vector<Client::Scripting::ServerResourceInfo> &resources);
        // Main thread: mirrors the download's progress and completes it.
        void PollAssetDownload();

      public:
        // Server-published config for the current connection. Empty object when disconnected, when
        // the server published nothing, or when what it published was not a JSON object.
        //
        // The contents are remote input: the server chose them and MafiaNet does not inspect them.
        // Validate before use, and never treat a value as a path, command, or format string without
        // resolving it against a known root first.
        const nlohmann::json &GetServerConfig() const {
            return _serverConfig;
        }

        InstanceOptions &GetOptions() {
            return _opts;
        }

        CurrentState GetCurrentState() const {
            return _currentState;
        }

        const std::string &GetLastDisconnectionReason() const {
            return _lastDisconnectionReason;
        }

        // True once the server let this connection in. Before that there is no connection, no session
        // config and nothing of the server's to load; a refused player never gets this far.
        bool IsAdmitted() const {
            return _admitted;
        }

        const std::string &GetAdmissionStatus() const {
            return _admissionStatus;
        }

        void SetCurrentState(CurrentState state) {
            _currentState              = std::move(state);
            _currentState.serverIDHash = Framework::Utils::Hashing::CalculateCRC32(_opts.modSlug + ":" + _currentState.host + ":" + std::to_string(_currentState.port));
        }

        // Emits the reserved "chatMessage" script event, then calls OnChatMessageReceived.
        void DispatchReceivedChat(const Framework::Networking::RPC::ChatMessage &msg);

        // Send a chat line to the server (the local player's outgoing text). Raw transport: the
        // "chatSend" event only guards lines typed into the overlay.
        void SendChatMessage(const std::string &text);

        // Built-in chat overlay, inert until a mod renders it. Driven by the Chat scripting builtin.
        UI::ChatBox &GetChatBox() {
            return _chatBox;
        }
        const UI::ChatBox &GetChatBox() const {
            return _chatBox;
        }

        // Inert until a mod updates and renders it, and pages are refused until then. Null before Init.
        UI::MediaPrompt *GetMediaPrompt() const {
            return _mediaPrompt.get();
        }

        Networking::Engine *GetNetworkingEngine() const {
            return _networkingEngine.get();
        }

        Voice::VoiceClient &GetVoiceClient() {
            return _voiceClient;
        }

        // To add the mod's own commands and events, in PostInit or PostScriptInit. Null when they are off, and
        // the usual case.
        Framework::Devtools::Devtools *GetDevtools() const {
            return _devtools.get();
        }

        External::Discord::Wrapper *GetPresence() const {
            return _presence.get();
        }

        External::ImGUI::Wrapper *GetImGUI() const {
            return _imguiApp.get();
        }

        External::Sentry::Wrapper *GetCrashReporter() const {
            return _crashReporter;
        }

        Framework::GUI::Manager *GetWebManager() const {
            return _webManager.get();
        }

        Graphics::Renderer *GetRenderer() const {
            return _renderer.get();
        }

        Graphics::RenderIO *GetRenderIO() const {
            return _renderIO.get();
        }

        virtual Input::IInput *GetBaseInput() const {
            return nullptr;
        }

        // True while the player is driving the game rather than typing at it. Scripted keybinds
        // dispatch behind this; mods override to AND in their own input owners instead of
        // restating the baseline.
        virtual bool IsLocalInputAvailable() const;

        // A keystroke is going into text: the chat box caret, a text field in a focused web view,
        // or an ImGui one. What push-to-talk is suppressed by, so a bound letter cannot type AND
        // transmit; a UI that merely holds focus does not count.
        bool IsTextInputActive() const;

        AssetDownloadStatus &GetAssetDownloadStatus() {
            return _downloadStatus;
        }

        uint64_t GetAssetProcessingGeneration() const {
            return _assetProcessingGeneration;
        }

        bool IsInitialAssetProcessingDeferred() const {
            return _deferredInitialAssetProcessingGeneration != 0;
        }

        ConnectionPhase GetConnectionPhase() const {
            return _connectionPhase;
        }

        // Set the phase; fires OnConnectionPhaseChanged on change.
        void SetConnectionPhase(ConnectionPhase phase);

        void SetAssetCachePath(const std::string &path) {
            _assetCachePath = path;
        }

        const std::string &GetAssetCachePath() const {
            return _assetCachePath;
        }

        // The folder InstanceOptions::cacheRoot names, or the legacy one under %APPDATA%.
        std::string GetCacheRoot() const;

        /** The asset paks the server announced for this session, with their cache paths. */
        const std::vector<ResourceAssetPak> &GetResourceAssetPaks() const {
            return _assetPaks;
        }

        /** Whether every blocking asset pak is on disk: the first download completed and was verified. */
        bool AreResourceAssetPaksDownloaded() const {
            return _assetPaksDownloaded;
        }

        /** Paks announced as deferred that have not landed yet; they join GetResourceAssetPaks() as they do. */
        const std::vector<ResourceAssetPak> &GetDeferredAssetPaks() const {
            return _deferredPaks;
        }

        /** Progress of the deferred paks' transfer, which runs after the join; `downloading` is false when there is none. */
        const AssetDownloadStatus &GetDeferredDownloadStatus() const {
            return _deferredStatus;
        }

        /** Bytes of asset paks the first download waits on consent for; 0 when it is not waiting. */
        uint64_t GetAssetConsentBytes() const {
            return _assetConsentBytes;
        }

        void SetAssetConsentThreshold(uint64_t bytes) {
            _opts.assetConsentThreshold = bytes;
        }

        /** Lets a held first download start. */
        void GrantAssetConsent();

        // The entity object passed to entityStateChange handlers. Default is the base Entity
        // builtin; a game with handles of its own overrides this to hand scripts the specific one.
        virtual v8::Local<v8::Value> WrapScriptEntity(v8::Isolate *isolate, uint64_t networkId);

        Scripting::ClientScriptingModule *GetScriptingModule() const {
            return _scriptingModule.get();
        }
    };
} // namespace Framework::Integrations::Client
