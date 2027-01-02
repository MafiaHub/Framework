/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2023, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "instance.h"

#include "external/sentry/crash_trail.h"

#include "integrations/shared/rpc/emit_script_event.h"
#include "integrations/shared/scripting/state_bag_events.h"
#include "scripting/builtins/entity.h"

#include "networking/rpc/chat_message.h"
#include "networking/rpc/client_identity.h"
#include "networking/rpc/client_join.h"
#include "networking/rpc/client_spawn_ready.h"
#include "networking/rpc/resource_refresh.h"
#include "networking/rpc/rpc.h"
#include "networking/rpc/server_resources.h"
#include "networking/rpc/server_spawn_ready.h"
#include "networking/rpc/voice_crowd_talkers.h"
#include "networking/rpc/voice_settings.h"

#include "integrations/client/scripting/builtins/fonts.h"
#include "integrations/client/scripting/builtins/keybinds.h"

#include "scripting/builtins/events.h"
#include "scripting/engine_scope.h"
#include "scripting/resource/resource_manager.h"

#include "networking/channels.h"
#include "networking/replication/client_entities.h"
#include "networking/replication/replication_manager.h"
#include "networking/state.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <iterator>
#include <limits>
#include <unordered_set>

#include <logging/logger.h>

#include "utils/hardware_id.h"
#include "utils/package/package.h"
#include "utils/path.h"
#include "utils/profiler.h"
#include "utils/streamed_assets/pak_archive.h"
#include "utils/streamed_assets/transfer.h"
#include "utils/string_utils.h"
#include "utils/time.h"
#include "utils/version.h"
#include "utils/vfs.h"

#include "core_modules.h"

#include "graphics/backend/d3d11.h"
#include "graphics/backend/d3d12.h"
#include "graphics/backend/d3d9.h"

namespace Framework::Integrations::Client {
    namespace {
        // A status line is one sentence on a connecting screen; the server caps it the same way.
        constexpr size_t kMaxAdmissionStatusLength = 256;

        // Handler for server-emitted scripting events; reaches the scripting engine through the
        // CoreModules singleton.
        void OnEmitScriptEvent(const Shared::RPC::EmitScriptEvent &rpc, MafiaNet::Packet *packet) {
            (void)packet;
            const auto eventName = rpc.GetEventName();
            if (eventName.empty()) {
                return;
            }
            const auto payloadStr = rpc.GetPayload();

            auto *scriptingModule = static_cast<Client::Scripting::ClientScriptingModule *>(Framework::CoreModules::GetScriptingModule());
            if (!scriptingModule) {
                return;
            }

            // Emit to JavaScript resources via the Events system
            auto resourceManager = scriptingModule->GetResourceManager();
            if (!resourceManager) {
                return;
            }

            auto *engine = scriptingModule->GetEngine();
            if (!engine || !engine->IsInitialized()) {
                return;
            }

            Framework::Scripting::EngineScope scope(engine);
            v8::Isolate *isolate           = scope.Isolate();
            v8::Local<v8::Context> context = scope.Context();

            // Parse JSON payload and emit event
            std::vector<v8::Local<v8::Value>> args;
            if (!payloadStr.empty()) {
                v8::Local<v8::String> jsonStr;
                if (!v8::String::NewFromUtf8(isolate, payloadStr.c_str()).ToLocal(&jsonStr)) {
                    Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->error("Failed to create V8 string from event payload: {}", payloadStr);
                    return;
                }

                v8::TryCatch tryCatch(isolate);
                v8::Local<v8::Value> parsed;
                if (!v8::JSON::Parse(context, jsonStr).ToLocal(&parsed)) {
                    if (tryCatch.HasCaught()) {
                        v8::String::Utf8Value errorMsg(isolate, tryCatch.Exception());
                        Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->error("Failed to parse event payload JSON: {}", *errorMsg ? *errorMsg : "unknown error");
                    }
                    else {
                        Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->error("Failed to parse event payload JSON: {}", payloadStr);
                    }
                    return;
                }
                args.push_back(parsed);
            }

            Framework::Scripting::Builtins::Events &events = resourceManager->GetEvents();
            events.EmitReserved(isolate, context, eventName, args);
        }

        // Reserved "chatMessage" event carrying { author, text, color }.
        void EmitChatMessageEvent(const Framework::Networking::RPC::ChatMessage &msg) {
            auto *scriptingModule = static_cast<Client::Scripting::ClientScriptingModule *>(Framework::CoreModules::GetScriptingModule());
            if (!scriptingModule) {
                return;
            }
            auto resourceManager = scriptingModule->GetResourceManager();
            if (!resourceManager) {
                return;
            }
            auto *engine = scriptingModule->GetEngine();
            if (!engine || !engine->IsInitialized()) {
                return;
            }

            Framework::Scripting::EngineScope scope(engine);
            v8::Isolate *isolate           = scope.Isolate();
            v8::Local<v8::Context> context = scope.Context();

            v8::Local<v8::String> authorStr;
            v8::Local<v8::String> textStr;
            if (!v8::String::NewFromUtf8(isolate, msg.author.c_str()).ToLocal(&authorStr) || !v8::String::NewFromUtf8(isolate, msg.text.c_str()).ToLocal(&textStr)) {
                return;
            }
            v8::Local<v8::Object> obj = v8::Object::New(isolate);
            obj->Set(context, v8::String::NewFromUtf8Literal(isolate, "author"), authorStr).Check();
            obj->Set(context, v8::String::NewFromUtf8Literal(isolate, "text"), textStr).Check();
            obj->Set(context, v8::String::NewFromUtf8Literal(isolate, "color"), v8::Uint32::NewFromUnsigned(isolate, msg.color)).Check();

            std::vector<v8::Local<v8::Value>> args {obj};
            Framework::Scripting::Builtins::Events &events = resourceManager->GetEvents();
            events.EmitReserved(isolate, context, "chatMessage", args);
        }

        // Reserved "chatSend" event. False means a handler blocked the line; no scripting, no veto.
        bool EmitChatSendEvent(const std::string &text) {
            auto *scriptingModule = static_cast<Client::Scripting::ClientScriptingModule *>(Framework::CoreModules::GetScriptingModule());
            if (!scriptingModule) {
                return true;
            }
            auto resourceManager = scriptingModule->GetResourceManager();
            if (!resourceManager) {
                return true;
            }
            auto *engine = scriptingModule->GetEngine();
            if (!engine || !engine->IsInitialized()) {
                return true;
            }

            Framework::Scripting::EngineScope scope(engine);
            v8::Isolate *isolate           = scope.Isolate();
            v8::Local<v8::Context> context = scope.Context();

            v8::Local<v8::String> textStr;
            if (!v8::String::NewFromUtf8(isolate, text.c_str()).ToLocal(&textStr)) {
                return true;
            }

            std::vector<v8::Local<v8::Value>> args {textStr};
            return resourceManager->GetEvents().EmitReservedSync(isolate, context, "chatSend", args);
        }
    } // namespace

    void Instance::DispatchReceivedChat(const Framework::Networking::RPC::ChatMessage &msg) {
        if (_devtools) {
            std::string author = msg.author;
            std::string text   = msg.text;
            Utils::StringUtils::TruncateUtf8(author, Framework::Devtools::EventLog::kMaxPlayerText);
            Utils::StringUtils::TruncateUtf8(text, Framework::Devtools::EventLog::kMaxPlayerText);
            _devtools->Events().Record({.kind = "chat.received", .entity = msg.senderNetworkId, .data = {{"author", std::move(author)}, {"text", std::move(text)}, {"color", msg.color}}});
        }
        EmitChatMessageEvent(msg);
        if (_chatBox.IsVisible()) {
            _chatBox.AddMessage(msg.author, msg.text, msg.color);
        }
        OnChatMessageReceived(msg);
    }

    Instance::Instance() {
        _networkingEngine = std::make_unique<Networking::Engine>();
        _presence         = std::make_unique<External::Discord::Wrapper>();
        _imguiApp         = std::make_unique<External::ImGUI::Wrapper>();
        _renderer         = std::make_unique<Graphics::Renderer>();
        _renderIO         = std::make_unique<Graphics::RenderIO>();
        _scriptingModule  = std::make_unique<Client::Scripting::ClientScriptingModule>();
        _webManager       = std::make_unique<Framework::GUI::Manager>();
        _crashReporter    = &External::Sentry::GetCrashReporter();

        // Typed lines go through "chatSend" first; Chat.send is the raw path, so a handler can
        // veto and resend without re-entering itself.
        _chatBox.SetSubmitHandler([this](const std::string &text) {
            if (!EmitChatSendEvent(text)) {
                return;
            }
            SendChatMessage(text);
        });
    }

    Instance::~Instance() = default;

    Utils::Result<void, Error> Instance::Init(InstanceOptions &opts) {
        _opts = opts;

        if (opts.gameName.empty() || opts.gameVersion.empty()) {
            return Error("Game name and version are required");
        }

        CoreModules::SetClientInstance(this);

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
                Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->warn("Crash reporting disabled: {}", sentryResult.GetError().message);
            }
            else {
                static_cast<void>(_crashReporter->SetGameInformation({opts.gameName, opts.gameVersion + " / mod " + opts.modVersion}));
                _crashReporter->SetTag("net.role", "client");
                _crashReporter->SetTag("build.game_version", opts.gameVersion);
                _crashReporter->SetTag("build.mod_version", opts.modVersion);

                const auto *logger = Logging::GetInstance();
                static_cast<void>(_crashReporter->AddAttachment(logger->GetLogFolder() + "/" + logger->GetLogName() + ".log"));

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

                Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->info("Crash reporting initialized");
            }
        }

        // The game's own C runtime started between the mod's entry point and here, and may have put its
        // exception filter in front of crash reporting without chaining to it.
        External::Sentry::CrashTrail::Reassert();

        if (opts.usePresence) {
            if (_presence && opts.discordAppId > 0) {
                if (auto discordResult = _presence->Init(opts.discordAppId); !discordResult) {
                    Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->error("Discord Presence failed to initialize: {}", discordResult.GetError().message);
                }
                else {
                    Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->info("Discord presence initialized");
                }
            }
        }

        if (_networkingEngine) {
            if (auto netResult = _networkingEngine->Init(); !netResult) {
                return netResult;
            }
            CoreModules::SetNetworkPeer(_networkingEngine->GetNetworkClient());
            Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->info("Networking engine initialized");

            // Attaches the voice transport to the live peer, so it must follow the networking engine.
            // The relay session itself opens later, on connect.
            if (_voiceClient.Init(_networkingEngine->GetNetworkClient())) {
                CoreModules::SetVoiceClient(&_voiceClient);
            }
            else {
                Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->warn("Voice client unavailable; voice chat disabled");
            }
        }

        CoreModules::SetWebManager(_webManager.get());
        _webManager->GetMediaAccess().SetStorePath(_opts.mediaPermissionsPath.empty() ? Utils::PathFromUtf8(GetCacheRoot()) / "media_permissions.json" : _opts.mediaPermissionsPath);

        _mediaPrompt = CreateMediaPrompt();

        InitNetworkingMessages();
        InitAssetDownloader();

        if (!opts.initRendererManually) {
            if (auto renderResult = RenderInit(); !renderResult) {
                return renderResult;
            }
        }

        // A client without networking has no loop of the Framework's to run commands on.
        if (_opts.devtools && _networkingEngine) {
            if (_opts.devtoolsFactory != nullptr) {
                _devtools = _opts.devtoolsFactory(*this);
            }
            else {
                Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->error("This build has no devtools: it was made without InstanceOptions::devtoolsFactory (docs/devtools.md)");
            }
        }

        PostInit();
        Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->info("Mod subsystems initialized");

        // Store reference to the input system
        CoreModules::SetInput(GetBaseInput());

        // Default gate, so a mod overrides IsLocalInputAvailable() instead of wiring a callback
        // that drifts from it.
        Client::Scripting::Builtins::Keybinds::SetActiveCallback([this]() {
            return IsLocalInputAvailable();
        });

        Framework::Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->debug("Client has been initialized");
        _initialized = true;
        InitProtocolHandler();
        if (_devtools) {
            if (!_devtools->Start() && _webManager) {
                // No devtools, no Chromium DevTools: for a browser that has not started yet.
                _webManager->SetRemoteDebuggingPort(0);
            }
        }
        return {};
    }

    void Instance::InitAssetDownloader() {
        InitCacheAssetFolders();
    }

    bool Instance::IsLocalInputAvailable() const {
        // The chat box's session flag is the framework's own record of "connected and finalized".
        if (!_chatBox.IsSessionActive() || _chatBox.IsInputActive()) {
            return false;
        }
        if (_webManager && _webManager->IsAnyViewFocused()) {
            return false;
        }
        if (_mediaPrompt && _mediaPrompt->IsAsking()) {
            return false;
        }
#ifdef _WIN32
        const HWND foreground = ::GetForegroundWindow();
        if (const HWND window = _renderer ? _renderer->GetWindow() : nullptr) {
            return foreground == window;
        }
        // No window to compare (renderer not up yet, or a mod running without one): owning the
        // foreground at all beats reporting the whole process backgrounded.
        DWORD pid = 0;
        ::GetWindowThreadProcessId(foreground, &pid);
        return pid == ::GetCurrentProcessId();
#else
        return true;
#endif
    }

    bool Instance::IsTextInputActive() const {
        if (_chatBox.IsInputActive()) {
            return true;
        }
        if (_webManager && _webManager->IsAnyViewTextInputFocused()) {
            return true;
        }
        return External::ImGUI::Wrapper::WantsTextInput();
    }

    void Instance::InitProtocolHandler() {
#ifdef _WIN32
        char urlBuffer[2048] = {};
        if (GetEnvironmentVariableA("MafiaHubLaunchURL", urlBuffer, sizeof(urlBuffer)) > 0 && urlBuffer[0]) {
            SetEnvironmentVariableA("MafiaHubLaunchURL", nullptr); // clear so it can't leak into children
            OnProtocolLaunch(urlBuffer);
        }
#endif
    }

    std::string Instance::GetCacheRoot() const {
        if (!_opts.cacheRoot.empty()) {
            return _opts.cacheRoot;
        }
        return fmt::format("{}\\MafiaHubIntegration", Framework::Utils::GetAppDataPathA());
    }

    std::filesystem::path Instance::GetAccountKeyPath() const {
        if (!_opts.accountKeyPath.empty()) {
            return _opts.accountKeyPath;
        }
        return Utils::PathFromUtf8(GetCacheRoot()) / "account.key";
    }

    std::string Instance::GetAccountId() {
        if (!_accountKey) {
            std::string error;
            _accountKey = Framework::Networking::AccountKey::LoadOrCreate(GetAccountKeyPath(), error);
            if (!_accountKey) {
                Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->error("Account key unavailable: {}", error);
                return {};
            }
            Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->info("Account {} (key at {})", _accountKey->AccountId(), Framework::Networking::AccountKeyPathText(GetAccountKeyPath()));
        }
        return _accountKey->AccountId();
    }

    void Instance::InitCacheAssetFolders() {
        std::error_code code;
        std::filesystem::create_directories(Utils::PathFromUtf8(GetCacheRoot()) / "servers", code);
    }

    Utils::Result<void, Error> Instance::RenderInit() {
        if (_renderInitialized) {
            return {};
        }

        // Init the render device
        if (_opts.useRenderer) {
            if (_renderer) {
                if (auto renderResult = _renderer->Init(_opts.rendererOptions); !renderResult) {
                    return renderResult;
                }

                // Renderer::Init already built and initialized the backend for the
                // configured API; initializing it a second time here rebuilt every
                // descriptor heap, allocator and command list, leaking the first set
                // along with a device reference.
                _renderer->SetWindow(_opts.rendererOptions.windowHandle);

                Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->info("Rendering systems initialized");
            }

            if (_opts.useImGUI) {
                // Init the ImGui internal instance
                External::ImGUI::Config imguiConfig;
                imguiConfig.renderBackend = _opts.rendererOptions.backend;
                imguiConfig.windowBackend = _opts.rendererOptions.platform;
                imguiConfig.renderer      = _renderer.get();
                imguiConfig.windowHandle  = _renderer->GetWindow();
                imguiConfig.fontPath      = _opts.imguiFontPath;
                imguiConfig.fontSize      = _opts.imguiFontSize;
                imguiConfig.fonts         = _opts.imguiFonts;
                if (auto imguiResult = _imguiApp->Init(imguiConfig); !imguiResult) {
                    Logging::GetLogger(FRAMEWORK_INNER_GRAPHICS)->info("ImGUI has failed to init: {}", imguiResult.GetError().message);
                }
                else {
                    auto *imgui = _imguiApp.get();
                    Client::Scripting::Builtins::Fonts::SetTarget(
                        [imgui](const std::string &family, External::ImGUI::FontFamilySource faces) {
                            imgui->QueueFontFamily(family, std::move(faces));
                        },
                        [imgui]() {
                            imgui->ClearFontFamilies();
                        });
                }
            }
        }

        _renderInitialized = true;
        return {};
    }

    void Instance::Shutdown() {
        if (_devtools) {
            _devtools->Stop();
        }

        PreShutdown();

        Integrations::Shared::Scripting::ReleaseStateBagEvents(_stateBagEvents);

        // Before the renderer: CefShutdown must drain the browsers while the device is
        // alive, else the guarded pump faults and orphans cef_subprocess.exe.
        if (_webManager && _webManager->IsInitialized()) {
            _webManager->Shutdown();
        }

        // Also before the renderer: ImGui's font atlas hands its SRV slots back to
        // D3D12Backend, and draining the GPU for it needs the queue and device that
        // Shutdown() releases.
        if (_imguiApp && _imguiApp->IsInitialized()) {
            Client::Scripting::Builtins::Fonts::SetTarget({}, {});
            _imguiApp->Shutdown();
            if (_imguiApp->IsInitialized()) {
                // A failed GPU drain retains ImGui's resources. Keep their renderer
                // and this instance alive so a later Shutdown() can retry safely.
                Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->error("Client shutdown deferred: ImGui is waiting for the GPU");
                return;
            }
        }

        if (_renderer && _renderer->IsInitialized()) {
            _renderer->Shutdown();
        }

        if (_presence && _presence->IsInitialized()) {
            _presence->Shutdown();
        }

        // Before the networking engine: this detaches the plugin from the peer.
        _voiceClient.Shutdown();

        if (_networkingEngine) {
            _networkingEngine->Shutdown();
        }

        if (_scriptingModule) {
            _scriptingModule->Shutdown();
        }

        // Drain, never close: the reporter outlives this instance.
        if (_crashReporter && _crashReporter->IsInitialized()) {
            _crashReporter->Flush();
        }

        CoreModules::SetScriptingModule(nullptr);
        CoreModules::SetWebManager(nullptr);
        CoreModules::SetVoiceClient(nullptr);
        CoreModules::SetNetworkPeer(nullptr);
        CoreModules::SetReplication(nullptr);
        CoreModules::SetInput(nullptr);
        CoreModules::SetClientInstance(nullptr);
        Client::Scripting::Builtins::Keybinds::SetActiveCallback(nullptr); // captures `this`
        CoreModules::Reset();

        Lifecycle::Shutdown();

        // Last: flush and tear down the async logging thread pool before static
        // destruction can race it.
        Logging::GetInstance()->Shutdown();
    }

    v8::Local<v8::Value> Instance::WrapScriptEntity(v8::Isolate *isolate, uint64_t networkId) {
        return Integrations::Shared::Scripting::WrapEntityDefault(isolate, networkId);
    }

    void Instance::Update() {
        FW_PROFILE_SCOPE_N("Client::Update");

        if (_presence && _presence->IsInitialized()) {
            FW_PROFILE_SCOPE_N("Client::Presence");
            _presence->Update();
        }

        UpdateNetworking();

        if (_scriptingModule) {
            FW_PROFILE_SCOPE_N("Client::Scripting");
            _scriptingModule->Update();
        }

        if (_imguiApp && _imguiApp->IsInitialized()) {
            FW_PROFILE_SCOPE_N("Client::ImGui");
            _imguiApp->Update();
        }

        if (_renderIO) {
            FW_PROFILE_SCOPE_N("Client::RenderIO");
            _renderIO->UpdateMainThread();
        }

        if (_webManager) {
            FW_PROFILE_SCOPE_N("Client::WebManager");
            _webManager->Update();
        }

        {
            FW_PROFILE_SCOPE_N("Client::PostUpdate");
            PostUpdate();
        }

        FW_PROFILE_FRAME();
    }

    void Instance::UpdateNetworking() {
        if (!_networkingEngine) {
            return;
        }

        FW_PROFILE_SCOPE_N("Client::Networking");
        _networkingEngine->Update();
        // Scripts run on this thread too. Hosts pump only this while the game is loading.
        if (_devtools) {
            _devtools->ServiceTick(++_devtoolsTick);
            _devtools->ServiceScripts();
        }
        // Hosts pump only UpdateNetworking while the game is loading, and that is when downloads finish.
        PollAssetDownload();
        PollDeferredDownload();

        // After the peer pump, so what voice reads of the connection is this tick's.
        {
            FW_PROFILE_SCOPE_N("Client::Voice");

            // The chat box, web views and ImGui belong to the framework, so it enforces this itself
            // rather than trusting every mod to remember. Typing only: a focused panel of buttons
            // takes keys but types nothing, so push-to-talk keeps working over it.
            _voiceClient.SetInputSuppressed(IsTextInputActive());

            // Speaker positions come from each player's avatar, as the server's voice router gets
            // them. Done here so a mod only has to supply the listener transform.
            if (auto *replication = _networkingEngine->GetNetworkClient()->GetReplicationManager()) {
                _voiceClient.BeginSpeakerUpdate();
                Framework::Networking::Replication::ClientEntities(*replication).ForEachAvatar([this](MafiaNet::PeerGuid guid, flecs::entity avatar) {
                    const auto player = Framework::Networking::Replication::IdOf(avatar);
                    // What is drawn of a remote avatar is its interpolated pose.
                    if (const auto *shown = avatar.try_get<Framework::Networking::Replication::Interpolated<Framework::Networking::Replication::Transform>>()) {
                        _voiceClient.SetSpeakerPosition(static_cast<uint64_t>(guid), shown->value.position, player);
                    }
                    else if (const auto *transform = avatar.try_get<Framework::Networking::Replication::Transform>()) {
                        _voiceClient.SetSpeakerPosition(static_cast<uint64_t>(guid), transform->position, player);
                    }
                });
                _voiceClient.EndSpeakerUpdate();
            }

            _voiceClient.Update();
        }

        DispatchVoiceTalkingChanges();
    }

    void Instance::DispatchVoiceTalkingChanges() {
        const bool talking = _voiceClient.IsLocalTalking();
        if (talking == _voiceLocalTalking) {
            return;
        }
        _voiceLocalTalking = talking;
        if (_devtools) {
            _devtools->Events().Record({.kind = "voice.talking", .data = {{"talking", talking}}});
        }

        OnLocalVoiceStateChanged(talking);

        auto *scriptingModule = static_cast<Client::Scripting::ClientScriptingModule *>(Framework::CoreModules::GetScriptingModule());
        auto resourceManager  = scriptingModule ? scriptingModule->GetResourceManager() : nullptr;
        auto *engine          = scriptingModule ? scriptingModule->GetEngine() : nullptr;
        if (!resourceManager || !engine || !engine->IsInitialized()) {
            return;
        }

        Framework::Scripting::EngineScope scope(engine);
        v8::Isolate *isolate           = scope.Isolate();
        v8::Local<v8::Context> context = scope.Context();

        std::vector<v8::Local<v8::Value>> args;
        resourceManager->GetEvents().EmitReserved(isolate, context, talking ? "voiceStart" : "voiceStop", args);
    }

    void Instance::Render() {
        FW_PROFILE_SCOPE_N("Client::Render");

        if (_renderer && _renderer->IsInitialized()) {
            FW_PROFILE_SCOPE_N("Client::Renderer");
            _renderer->Update();
        }

        if (_renderIO) {
            FW_PROFILE_SCOPE_N("Client::RenderThreadIO");
            _renderIO->UpdateRenderThread();
        }

        {
            FW_PROFILE_SCOPE_N("Client::PostRender");
            PostRender();
        }

        FW_PROFILE_FRAME_N("Render");
    }

    void Instance::InitNetworkingMessages() {
        const auto net = _networkingEngine->GetNetworkClient();
        net->SetIdentifierSalt(_opts.rpcIdentifierSalt);
        // Build gate: the token rides the session request (ClientIdentity::buildToken); the server
        // refuses a mismatch, which NetworkClient reports as WRONG_VERSION.
        if (_opts.verifyBuildToken) {
            net->SetBuildToken(Framework::Networking::NetworkPeer::BuildToken(_opts.gameName, _opts.gameVersion, Utils::Version::rel, _opts.modVersion, _opts.rpcIdentifierSalt));
        }
        else {
            Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->warn("Build token verification DISABLED; connecting to any server version");
            net->SetBuildToken(Framework::Networking::NetworkPeer::kBuildVerificationDisabledToken);
        }

        net->SetOnPlayerConnectedCallback([this, net](MafiaNet::Packet *packet) {
            Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->debug("Connection accepted by server, waiting for the resource list");

            // ID_CONNECTION_REQUEST_ACCEPTED is withheld by MafiaNet until the session handshake
            // completes, so the server's payload is already in hand here -- earlier than the
            // resource list, the asset download, or any client script.
            _serverConfig = nlohmann::json::object();
            if (packet) {
                const std::string_view raw = net->GetRemoteSessionConfig(packet->guid);
                if (!raw.empty()) {
                    // Remote input: a server can publish anything at all here, so a parse failure is
                    // an ordinary outcome rather than an error worth dropping the connection over.
                    auto parsed = nlohmann::json::parse(raw.begin(), raw.end(), nullptr, false);
                    if (parsed.is_discarded() || !parsed.is_object()) {
                        Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->warn("Server config is not a JSON object; ignoring {} byte(s)", raw.size());
                    }
                    else {
                        _serverConfig = std::move(parsed);
                        Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->debug("Received {} server config key(s)", _serverConfig.size());
                    }
                }
            }

            // The connection exists only because the server's admission gate accepted the request.
            _admitted = true;
            _admissionStatus.clear();
            SetConnectionPhase(ConnectionPhase::Authenticating);
        });

        // A line from the server's admission gate while the connection request waits for its answer.
        net->SetOnSessionStatusCallback([this](const std::string &status) {
            if (_admitted) {
                return;
            }
            _admissionStatus = status.substr(0, kMaxAdmissionStatusLength);
            Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->debug("Server admission status: {}", _admissionStatus);
            OnAdmissionStatus(_admissionStatus);
        });

        // Server's resource list. Store it (survives a scripting module reset) and start the asset
        // phase; the tick rate is held until the spawn barrier completes.
        net->RegisterRPC<Framework::Networking::RPC::ServerResources>([this](const Framework::Networking::RPC::ServerResources &payload, MafiaNet::Packet *) {
            ++_assetProcessingGeneration;
            _deferredInitialAssetProcessingGeneration = 0;
            _resumingDeferredInitialAssetProcessing   = false;
            _serverTickRate                           = payload.tickRate;
            _downloadToken                            = payload.downloadToken;
            _downloadUrl                              = payload.downloadUrl;

            _pendingServerResources = payload.resources;
            _assetPaks.clear();
            _deferredPaks.clear();
            _deferredDownloader.Cancel();
            _deferredStatus      = {};
            _assetPaksDownloaded = false;
            _assetConsentBytes   = 0;
            AnnounceAssetPaks(_pendingServerResources, true);
            if (!_opts.assetPakPolicy && !(_assetPaks.empty() && _deferredPaks.empty())) {
                Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->warn("The server ships asset paks and InstanceOptions::assetPakPolicy is not set: their contents are not checked by the framework");
            }

            // A server that predates encrypted resource packages writes a different layout, so the
            // key lands on whatever followed it and the rest of the stream is garbage. Fail here
            // rather than acting on thousands of nonsense entries.
            if (!_packageMounter.SetKey(payload.packageKey) && !_pendingServerResources.empty()) {
                Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->error("Server {}:{} did not send a usable resource package key; it is running an incompatible version. Disconnecting.", _currentState.host, _currentState.port);
                Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->flush();
                _pendingServerResources.clear();
                (void)GetNetworkingEngine()->GetNetworkClient()->Disconnect();
                return;
            }

            Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->debug("Received resource list from server with {} resources and {} asset pak(s), {} of them deferred past the join", _pendingServerResources.size(), _assetPaks.size() + _deferredPaks.size(), _deferredPaks.size());

            SetConnectionPhase(ConnectionPhase::Downloading);
            DownloadsAssetsFromConnectedServer();
        });

        // Server hot-reloaded a client resource (dev mode): re-sync its files
        // (delta) and restart just that resource, leaving the rest running.
        net->RegisterRPC<Framework::Networking::RPC::ResourceRefresh>([this](const Framework::Networking::RPC::ResourceRefresh &payload, MafiaNet::Packet *) {
            if (payload.resources.empty()) {
                return;
            }
            // Ignore until connected with a running module, else we'd cancel
            // the initial download (which already fetches current files).
            auto *sm = GetScriptingModule();
            if (!sm || !sm->GetScriptingEngine() || !sm->GetScriptingEngine()->IsInitialized()) {
                return;
            }
            // Accumulate: one reload arrives as several RPCs and a single delta download covers them all. Of a
            // resource refreshed again meanwhile only the latest counts: what came before is no longer served.
            for (const auto &r : payload.resources) {
                const auto known = std::ranges::find(_pendingRefreshResources, r.name, &Client::Scripting::ServerResourceInfo::name);
                if (known != _pendingRefreshResources.end()) {
                    *known = r;
                }
                else {
                    _pendingRefreshResources.push_back(r);
                }
            }
            Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->debug("Server hot-reloaded {} resource(s); re-syncing", payload.resources.size());
            // Restarts any in-flight re-sync over the whole set; what it already fetched is cached.
            SyncResourceUpdatesFromServer();
        });

        // Server stopped a client resource at runtime: stop it here too.
        net->RegisterRPC<Framework::Networking::RPC::ResourceStop>([this](const Framework::Networking::RPC::ResourceStop &payload, MafiaNet::Packet *) {
            if (payload.resources.empty()) {
                return;
            }
            auto *sm = GetScriptingModule();
            if (!sm || !sm->GetScriptingEngine() || !sm->GetScriptingEngine()->IsInitialized()) {
                return;
            }
            auto *rm = sm->GetResourceManager();
            if (!rm) {
                return;
            }
            for (const auto &res : payload.resources) {
                // Drop any queued refresh so a pending sync can't resurrect it.
                for (auto it = _pendingRefreshResources.begin(); it != _pendingRefreshResources.end();) {
                    it = (it->name == res.name) ? _pendingRefreshResources.erase(it) : it + 1;
                }
                const auto paks = std::remove_if(_assetPaks.begin(), _assetPaks.end(), [&res](const ResourceAssetPak &pak) {
                    return pak.resource == res.name;
                });
                if (paks != _assetPaks.end()) {
                    _assetPaks.erase(paks, _assetPaks.end());
                    OnResourceAssetPaksChanged();
                }
                std::erase_if(_deferredPaks, [&res](const ResourceAssetPak &pak) {
                    return pak.resource == res.name;
                });
                if (rm->IsResourceRunning(res.name)) {
                    auto result = rm->StopResource(res.name);
                    if (!result) {
                        Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->warn("Failed to stop client resource '{}': {}", res.name, result.GetError());
                    }
                }
            }
        });

        net->SetOnInitialReplicationDownloadedCallback([this]() {
            TrySignalConnectionSpawnReady();
            OnInitialReplicationDownloaded();
        });

        // Spawn barrier complete: activate replication and report the connection final.
        net->RegisterRPC<Framework::Networking::RPC::ServerSpawnReady>([this, net](const Framework::Networking::RPC::ServerSpawnReady &, MafiaNet::Packet *) {
            // Only an answer to our ClientSpawnReady finalizes this connection, and only once — a
            // stray or repeated one must not re-run the mod's spawn logic.
            if (!_spawnReadySent || _connectionFinalized) {
                Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->debug("Ignoring a spawn-ready answer (sent: {}, finalized: {})", _spawnReadySent, _connectionFinalized);
                return;
            }
            _connectionFinalized = true;
            _spawnBarrierArmed   = false;
            Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->debug("Connection ready, finalizing");
            if (auto *replication = net->GetReplicationManager()) {
                CoreModules::SetReplication(replication);
                Framework::Scripting::Builtins::Entity::ForgetStreamedOut(replication->Flecs());
                // Scripting starts before this, with no replication to subscribe to: the subscription is made here.
                Integrations::Shared::Scripting::ReleaseStateBagEvents(_stateBagEvents);
                _stateBagEvents = Integrations::Shared::Scripting::InstallStateBagEvents([this](v8::Isolate *isolate, uint64_t networkId) {
                    return WrapScriptEntity(isolate, networkId);
                });
            }
            // Visibility is left alone: resources have already started, and a
            // Chat.setUIVisible(false) they issued must survive the session opening.
            _chatBox.SetSessionActive(true);
            SetConnectionPhase(ConnectionPhase::InGame);
            OnConnectionFinalized(_serverTickRate);
        });

        // A version mismatch arrives here as WRONG_VERSION: the server refused the session request.
        net->SetOnPlayerDisconnectedCallback([this](MafiaNet::Packet *packet, Framework::Networking::DisconnectionReason reasonId, const std::string &customReason) {
            std::string reason = "Unknown.";
            switch (reasonId) {
            case Framework::Networking::DisconnectionReason::BANNED: reason = "You are banned."; break;
            case Framework::Networking::DisconnectionReason::KICKED: reason = "You have been kicked."; break;
            case Framework::Networking::DisconnectionReason::KICKED_CUSTOM: reason = "You have been kicked. Reason: " + customReason; break;
            case Framework::Networking::DisconnectionReason::KICKED_INVALID_PACKET: reason = "You have been kicked (invalid packet)."; break;
            case Framework::Networking::DisconnectionReason::WRONG_VERSION: reason = "You have been kicked (wrong client version)."; break;
            case Framework::Networking::DisconnectionReason::INVALID_PASSWORD: reason = "The server refused the password."; break;
            case Framework::Networking::DisconnectionReason::NO_FREE_SLOT: reason = "The server is full."; break;
            case Framework::Networking::DisconnectionReason::GRACEFUL_SHUTDOWN: reason = "The server closed the connection."; break;
            case Framework::Networking::DisconnectionReason::LOST: reason = "Connection to the server lost."; break;
            case Framework::Networking::DisconnectionReason::FAILED: reason = "Could not connect to the server."; break;
            // The server's own words, as its script wrote them.
            case Framework::Networking::DisconnectionReason::CONNECTION_REFUSED: reason = customReason.empty() ? "The server refused the connection." : customReason; break;
            default: break;
            }
            Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->debug("Connection dropped: {}", reason);

            // A null packet means the disconnect was locally initiated (user quit) — no reason to surface.
            _lastDisconnectionReason = packet ? reason : "";

            // Reset initial asset download state
            ++_assetProcessingGeneration;
            _deferredInitialAssetProcessingGeneration = 0;
            _resumingDeferredInitialAssetProcessing   = false;
            _serverConfig                             = nlohmann::json::object();
            _initialDownloadDone                      = false;
            _assetDownloader.Cancel();
            _downloadStatus = {};
            _deferredDownloader.Cancel();
            _deferredStatus = {};
            _deferredPaks.clear();
            _assetPaks.clear();
            _assetPaksDownloaded = false;
            _assetConsentBytes   = 0;
            _connectionFinalized = false;
            _spawnReadySent      = false;
            _spawnBarrierArmed   = false;
            _projectSpawnReady   = false;
            _admitted            = false;
            _admissionStatus.clear();
            SetConnectionPhase(ConnectionPhase::Disconnected);

            // Entity teardown is native: NetworkClient stops replication on a disconnect, which
            // destroys the remote entities.
            Integrations::Shared::Scripting::ReleaseStateBagEvents(_stateBagEvents);
            CoreModules::SetReplication(nullptr);

            _chatBox.SetSessionActive(false);
            // Restored here rather than on finalize, so the next server's resources start
            // from a visible box and whatever they choose is what the session shows.
            _chatBox.SetVisible(true);

            // Notify mod-level that network integration got closed
            OnConnectionClosed();

            // Reset the scripting engine (keeps engine alive, just stops resources)
            _scriptingModule->Reset();

            _packageMounter.Reset();

            // Unregister from CoreModules so a subsequent reconnect can re-register
            // without tripping the "already registered" assertion
            CoreModules::SetScriptingModule(nullptr);

            // Destroy scriptable web views
            if (_webManager) {
                _webManager->GetMediaAccess().ClearServer();
                _webManager->CleanupViews();
            }
        });

        net->RegisterRPC<Shared::RPC::EmitScriptEvent>(&OnEmitScriptEvent);

        // Chat lines from the server are forwarded to the mod's UI via the received callback.
        net->RegisterRPC<Framework::Networking::RPC::ChatMessage>([this](const Framework::Networking::RPC::ChatMessage &payload, MafiaNet::Packet *) {
            DispatchReceivedChat(payload);
        });

        // The server's voice ranges, so the mixer fades a talker out where the frames stop.
        net->RegisterRPC<Framework::Networking::RPC::VoiceSettings>([this](const Framework::Networking::RPC::VoiceSettings &payload, MafiaNet::Packet *) {
            _voiceClient.SetDefaultSpeakerRange(payload.proximityRange);
            _voiceClient.SetTierRanges(payload.tierRanges);
        });

        net->RegisterRPC<Framework::Networking::RPC::VoiceSpeakerRange>([this](const Framework::Networking::RPC::VoiceSpeakerRange &payload, MafiaNet::Packet *) {
            _voiceClient.SetSpeakerRange(payload.player, payload.range, static_cast<Framework::Voice::VoiceTier>(payload.tier));
        });

        net->RegisterRPC<Framework::Networking::RPC::VoiceCrowdTalkers>([this](const Framework::Networking::RPC::VoiceCrowdTalkers &payload, MafiaNet::Packet *) {
            _voiceClient.OnCrowdTalkers(payload);
        });

        Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->debug("Networking messages registered");
    }

    void Instance::SendChatMessage(const std::string &text) {
        if (text.empty()) {
            return;
        }
        const auto net = GetNetworkingEngine()->GetNetworkClient();
        if (!net) {
            return;
        }
        Framework::Networking::RPC::ChatMessage payload {text};
        net->BroadcastRPC(payload);
    }

    void Instance::SetConnectionPhase(ConnectionPhase phase) {
        if (_connectionPhase == phase) {
            return;
        }
        _connectionPhase = phase;
        if (_devtools) {
            _devtools->Events().Record({.kind = "net.connection", .data = {{"phase", PhaseName(phase)}, {"reason", phase == ConnectionPhase::Disconnected ? _lastDisconnectionReason : std::string()}}});
        }
        OnConnectionPhaseChanged(phase);
    }

    Utils::Result<void, Error> Instance::ConnectToServer(const std::string &host, int32_t port, const std::string &password) {
        // Who is asking, carried in the connection request itself: the server's admission gate
        // decides on it before either side reports a connection.
        //
        // The Steam id is launcher-set when the game was located through Steam, the Epic id when it
        // authenticated through Epic; Win32 read, the CRT's getenv copy predates them.
        char steamId[32] = {};
        char epicId[33]  = {}; // EOS account id: 32 hex chars + null
#ifdef _WIN32
        GetEnvironmentVariableA("MafiaHubSteamId", steamId, sizeof(steamId));
        GetEnvironmentVariableA("MafiaHubEpicId", epicId, sizeof(epicId));
#endif
        Framework::Networking::RPC::ClientIdentity identity;
        identity.name        = _currentState.nickname;
        identity.steamId     = steamId;
        identity.epicId      = epicId;
        identity.discordId   = _presence ? _presence->GetUserId() : "";
        identity.discordName = _presence ? _presence->GetUsername() : "";
        identity.hardwareId  = Framework::Utils::GetHardwareId();
        identity.ticket      = _currentState.ticket;
        identity.language    = GetLanguage();
        identity.buildToken  = _networkingEngine->GetNetworkClient()->GetBuildToken();

        // Signed last, over every field above: what the server lets in is the account that signed.
        // No key, no connection -- the server would refuse an unsigned request anyway.
        if (GetAccountId().empty()) {
            SetConnectionPhase(ConnectionPhase::Disconnected);
            return Error(fmt::format("Your account key at {} could not be read. Restore it from a backup, or move it away to start a new account.", Framework::Networking::AccountKeyPathText(GetAccountKeyPath())));
        }
        const auto now = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
        if (!_accountKey->Sign(identity, static_cast<uint64_t>(now))) {
            SetConnectionPhase(ConnectionPhase::Disconnected);
            return Error("Could not sign the connection request with your account key.");
        }

        _admitted = false;
        _admissionStatus.clear();
        auto result = _networkingEngine->Connect(host, port, password, identity.Encode());
        if (result && _webManager) {
            // By address, not by anything the server says of itself: another server could say the same.
            _webManager->GetMediaAccess().SetServer(host, port);
        }
        SetConnectionPhase(result ? ConnectionPhase::Connecting : ConnectionPhase::Disconnected);
        return result;
    }

    void Instance::DownloadsAssetsFromConnectedServer() {
        const auto net = GetNetworkingEngine()->GetNetworkClient();

        // Make sure we're connected to the server already, otherwise bail with warning
        if (net->GetConnectionState() != Framework::Networking::PeerState::CONNECTED) {
            Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->warn("We can't download assets if we are not connected to the server yet!");
            return;
        }

        // Stop running resources before redownloading (preserves server resource list)
        _scriptingModule->StopAllResources();

        // Destroy scriptable web views
        if (_webManager) {
            _webManager->CleanupViews();
        }

        Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->debug("Setting up asset downloads...");

        // Compute the destination path
        const auto cacheDir = fmt::format("{}\\servers\\{}", GetCacheRoot(), _currentState.serverIDHash);

        if (!Framework::Utils::Vfs::Get().Init(nullptr)) {
            Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->error("Could not initialize the virtual file system; client resources will not load");
        }

        // Let the system know where our scripts are stored
        SetAssetCachePath(cacheDir);

        // Pre-packaging builds left plaintext resource directories here, which discovery would
        // still pick up and run unverified. Only .fwpak containers belong in the cache.
        PurgeLegacyPlaintextCache(cacheDir);
        const std::filesystem::path cacheDirPath = Utils::PathFromUtf8(cacheDir);

        // The server has pushed a new list; also before the bail below, so a failed cache dir
        // doesn't leave a transfer running.
        _assetDownloader.Cancel();
        _downloadStatus = {};

        std::error_code cacheDirError;
        if (!std::filesystem::is_directory(cacheDirPath, cacheDirError)) {
            InitCacheAssetFolders();
            if (std::filesystem::create_directory(cacheDirPath, cacheDirError)) {
                Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->debug("Client asset cache: {}", _currentState.serverIDHash);
            }
            else {
                Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->warn("Could not create folder for client asset cache: {}", cacheDir);
                Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->warn("Skip downloading assets.");
                Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->flush();

                // Ensure we finish the download flow gracefully
                OnAssetsDownloaded(false);
                return;
            }
        }
        Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->flush();

        // Asset paks can be large: what this cache lacks waits for the player's consent above the
        // mod's threshold. Scripts alone never ask. Paks the server no longer announces are pruned only
        // once the download is through: until then they are where its unchanged chunks come from.
        uint64_t missing = 0;
        for (std::vector<ResourceAssetPak> *list : {&_assetPaks, &_deferredPaks}) {
            for (auto &pak : *list) {
                pak.path = Utils::PathToUtf8(Utils::PathFromUtf8(cacheDir) / Framework::Utils::StreamedAssets::PakFileName(pak.resource, pak.info.lane, pak.info.sha256));
                std::error_code code;
                if (std::filesystem::file_size(Utils::PathFromUtf8(pak.path), code) != pak.info.size || code) {
                    missing += pak.info.size;
                }
            }
        }
        if (missing > _opts.assetConsentThreshold) {
            _assetConsentBytes = missing;
            Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->info("The server ships {} bytes of asset paks this cache lacks; waiting for consent", missing);
            return;
        }

        StartAssetDownload(_pendingServerResources);
    }

    void Instance::GrantAssetConsent() {
        if (_assetConsentBytes == 0) {
            return;
        }
        Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->info("Asset download of {} bytes accepted", _assetConsentBytes);
        _assetConsentBytes = 0;
        StartAssetDownload(_pendingServerResources);
    }

    void Instance::AnnounceAssetPaks(const std::vector<Client::Scripting::ServerResourceInfo> &resources, bool holdDeferred) {
        for (const auto &resource : resources) {
            const auto ofResource = [&resource](const ResourceAssetPak &pak) {
                return pak.resource == resource.name;
            };
            // A deferred pak still on its way stays where its transfer will find it. Moved to the
            // session's paks by a refresh, it would be missing until it landed and announced to nobody
            // when it did: the transfer hands over only what it finds among the deferred ones.
            std::vector<ResourceAssetPak> inFlight;
            if (!holdDeferred && _deferredDownloader.IsRunning()) {
                std::copy_if(_deferredPaks.begin(), _deferredPaks.end(), std::back_inserter(inFlight), ofResource);
            }
            std::erase_if(_assetPaks, ofResource);
            std::erase_if(_deferredPaks, ofResource);
            for (const auto &info : resource.assetPaks) {
                // Untrusted: a lane or hash that could not name a cache file is dropped here; what the
                // rest may carry is checked against InstanceOptions::assetPakPolicy once downloaded.
                if (!info.IsSane() || !Framework::Utils::StreamedAssets::IsSha256(info.sha256) || !Framework::Utils::StreamedAssets::IsValidResourceName(resource.name)) {
                    Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->warn("Ignoring a malformed asset pak of '{}'", resource.name);
                    continue;
                }
                ResourceAssetPak pak;
                pak.resource = resource.name;
                pak.info     = info;
                if (!GetAssetCachePath().empty()) {
                    pak.path = Utils::PathToUtf8(Utils::PathFromUtf8(GetAssetCachePath()) / Framework::Utils::StreamedAssets::PakFileName(resource.name, info.lane, info.sha256));
                }
                const bool stillInFlight = std::any_of(inFlight.begin(), inFlight.end(), [&info](const ResourceAssetPak &deferred) {
                    return deferred.info.lane == info.lane && deferred.info.sha256 == info.sha256;
                });
                if ((holdDeferred && info.deferred) || stillInFlight) {
                    _deferredPaks.push_back(std::move(pak));
                }
                else {
                    _assetPaks.push_back(std::move(pak));
                }
            }
        }
    }

    std::vector<std::string> Instance::ReuseCandidates(const std::string &fileName, const std::string &path) const {
        std::vector<std::string> candidates;
        // Only a pak has chunks worth looking for: a changed .fwpak shares none with what it replaces
        // (its nonce is derived from its content) and none with another server's package of the same
        // name, which is encrypted under that server's key. Hashing those would be reading for nothing.
        const std::filesystem::path file(fileName);
        const std::string stem = file.stem().string(); // <resource>.<lane>.<hash>
        const auto lastDot     = stem.rfind('.');
        if (file.extension() != ".pak" || lastDot == std::string::npos) {
            return candidates;
        }
        std::error_code code;
        // Earlier versions of the same lane: <resource>.<lane>.<otherhash>.pak beside it.
        const std::string prefix = stem.substr(0, lastDot + 1);
        for (const auto &entry : std::filesystem::directory_iterator(Utils::PathFromUtf8(path).parent_path(), code)) {
            const std::string name = entry.path().filename().string();
            if (name != fileName && entry.path().extension() == ".pak" && name.rfind(prefix, 0) == 0) {
                candidates.push_back(Utils::PathToUtf8(entry.path()));
            }
        }
        // The same pak fetched for another server: its name carries its hash, so it is the same bytes.
        const std::filesystem::path servers = Utils::PathFromUtf8(GetCacheRoot()) / "servers";
        for (const auto &server : std::filesystem::directory_iterator(servers, code)) {
            const std::filesystem::path other = server.path() / fileName;
            if (server.is_directory(code) && Utils::PathToUtf8(other) != path && std::filesystem::exists(other, code)) {
                candidates.push_back(Utils::PathToUtf8(other));
            }
        }
        return candidates;
    }

    AssetDownloader::Job Instance::MakeJob(const std::string &fileName, const std::string &cacheName, const std::string &sha256, uint64_t size) const {
        const std::string path = Utils::PathToUtf8(Utils::PathFromUtf8(GetAssetCachePath()) / cacheName);
        return {fileName, path, sha256, size, ReuseCandidates(cacheName, path)};
    }

    std::vector<AssetDownloader::Source> Instance::DownloadSources() const {
        // The server's download URLs first, without the token (it is only the game port's), then the game port.
        std::vector<AssetDownloader::Source> sources;
        for (const std::string &url : Framework::Utils::StreamedAssets::SplitUrlList(_downloadUrl)) {
            if (sources.size() >= Framework::Utils::StreamedAssets::kMaxDownloadMirrors) {
                break;
            }
            if (!_opts.allowPrivateDownloadMirrors && !Framework::Utils::StreamedAssets::IsAllowedMirrorUrl(url, _currentState.host)) {
                Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->warn("Skipping the download mirror '{}': not a public host or this server", url);
                continue;
            }
            sources.push_back({url, {}});
        }
        sources.push_back({fmt::format("http://{}:{}/files", _currentState.host, _currentState.port), _downloadToken});
        return sources;
    }

    void Instance::StartDeferredDownload() {
        std::vector<AssetDownloader::Job> jobs;
        for (const ResourceAssetPak &pak : _deferredPaks) {
            const std::string fileName = Framework::Utils::StreamedAssets::PakFileName(pak.resource, pak.info.lane, pak.info.sha256);
            jobs.push_back(MakeJob(fileName, fileName, pak.info.sha256, pak.info.size));
        }
        _deferredStatus             = {};
        _deferredStatus.downloading = true;
        _deferredRate               = {};
        AssetDownloader::RetryPolicy retries;
        retries.queueWaitMs = static_cast<int>(std::min<uint32_t>(_opts.downloadQueueWaitMs, static_cast<uint32_t>(std::numeric_limits<int>::max())));
        _deferredDownloader.SetRetryPolicy(retries);
        Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->info("Fetching {} deferred asset pak(s) behind the join", jobs.size());
        _deferredDownloader.Start(DownloadSources(), std::move(jobs));
    }

    void Instance::PollDeferredDownload() {
        if (!_deferredDownloader.IsRunning()) {
            return;
        }
        bool success        = false;
        const bool finished = ReadDownloadStatus(_deferredDownloader, _deferredRate, _deferredStatus, success);
        if (!finished) {
            if (!IsDownloadStalled(_deferredDownloader, AssetDownloader::NowMs())) {
                return;
            }
            // The session runs either way; what landed before the silence is kept like any other.
            Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->error("The deferred asset download did nothing for {} s ({} of {} bytes, '{}'); giving it up", _opts.downloadStallTimeoutMs / 1000, _deferredStatus.bytesDownloaded, _deferredStatus.bytesTotal, _deferredStatus.currentFile);
            _deferredDownloader.Cancel();
            _deferredStatus.downloading = false;
        }
        // What landed joins the session's paks; what did not stays announced for a later refresh. Either
        // way the cache is settled now: nothing left is a source of chunks for a transfer in flight.
        std::vector<ResourceAssetPak> landed;
        for (auto it = _deferredPaks.begin(); it != _deferredPaks.end();) {
            std::error_code code;
            if (std::filesystem::file_size(it->path, code) == it->info.size && !code) {
                landed.push_back(std::move(*it));
                it = _deferredPaks.erase(it);
            }
            else {
                ++it;
            }
        }
        if (!success) {
            _deferredStatus.failure = "Some of the server's deferred assets could not be downloaded.";
            Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->warn("{} deferred asset pak(s) did not land; the session runs without them", _deferredPaks.size());
        }
        RefuseInvalidAssetPaks(landed);
        if (!landed.empty()) {
            Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->info("{} deferred asset pak(s) landed", landed.size());
            _assetPaks.insert(_assetPaks.end(), std::make_move_iterator(landed.begin()), std::make_move_iterator(landed.end()));
            OnResourceAssetPaksChanged();
        }
        PruneAssetPaks(GetAssetCachePath());
    }

    bool Instance::VerifyAssetPaks() const {
        for (const auto &pak : _assetPaks) {
            std::error_code code;
            if (pak.path.empty() || std::filesystem::file_size(Utils::PathFromUtf8(pak.path), code) != pak.info.size || code) {
                Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->error("Asset pak '{}' {} is missing or incomplete after the download", pak.resource, pak.info.lane);
                return false;
            }
        }
        return true;
    }

    size_t Instance::RefuseInvalidAssetPaks(std::vector<ResourceAssetPak> &paks) const {
        if (!_opts.assetPakPolicy) {
            return 0;
        }
        std::vector<Framework::Utils::StreamedAssets::PakArchive::Candidate> candidates;
        candidates.reserve(paks.size());
        for (const auto &pak : paks) {
            candidates.push_back({pak.path, pak.resource, pak.info.lane});
        }
        std::vector<std::string> errors;
        const auto refused = Framework::Utils::StreamedAssets::PakArchive::FindRefused(candidates, *_opts.assetPakPolicy, errors);
        // Descending, so erasing one leaves the indices of the rest valid.
        for (size_t i = refused.size(); i-- > 0;) {
            const size_t index = refused[i];
            Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->error("Refusing asset pak '{}' {}: {}", paks[index].resource, paks[index].info.lane, errors[i]);
            std::error_code code;
            std::filesystem::remove(Utils::PathFromUtf8(paks[index].path), code);
            paks.erase(paks.begin() + static_cast<std::ptrdiff_t>(index));
        }
        return refused.size();
    }

    void Instance::PruneAssetPaks(const std::string &cacheDir) const {
        // A transfer in flight reads older paks for their chunks and lands files a refresh has not
        // announced yet; nothing goes while one runs.
        if (_assetDownloader.IsRunning() || _deferredDownloader.IsRunning()) {
            return;
        }
        // What stays: the paks announced for the session, and the partial of every file a transfer
        // may come back for, pak or package, named by the file and the hash it expects. A partial of
        // a chunked assembly is the file's full size, so one left behind by a pak the server replaced
        // mid-transfer would hold that much for good.
        std::unordered_set<std::string> paks;
        std::unordered_set<std::string> partials;
        const auto keep = [&paks, &partials](const std::string &fileName, const std::string &sha256) {
            paks.insert(fileName);
            partials.insert(fileName + "." + sha256.substr(0, 16));
        };
        for (const std::vector<ResourceAssetPak> *list : {&_assetPaks, &_deferredPaks}) {
            for (const ResourceAssetPak &pak : *list) {
                keep(Framework::Utils::StreamedAssets::PakFileName(pak.resource, pak.info.lane, pak.info.sha256), pak.info.sha256);
            }
        }
        for (const std::vector<Client::Scripting::ServerResourceInfo> *list : {&_pendingServerResources, &_pendingRefreshResources}) {
            for (const auto &resource : *list) {
                if (!resource.packageHash.empty()) {
                    keep(resource.name + Framework::Utils::Package::kExtension, resource.packageHash);
                }
                for (const auto &pak : resource.assetPaks) {
                    keep(Framework::Utils::StreamedAssets::PakFileName(resource.name, pak.lane, pak.sha256), pak.sha256);
                }
            }
        }

        std::error_code code;
        for (const auto &entry : std::filesystem::directory_iterator(Utils::PathFromUtf8(cacheDir), code)) {
            const std::string name      = entry.path().filename().string();
            const std::string extension = entry.path().extension().string();
            std::error_code removeError;
            if (extension == ".pak") {
                if (paks.count(name) == 0) {
                    std::filesystem::remove(entry.path(), removeError);
                    Framework::Utils::StreamedAssets::RemoveVerifiedNote(Utils::PathToUtf8(entry.path()));
                }
            }
            else if (extension == ".part" || extension == ".done") {
                // <file>.<hash prefix>.part, and the assembly note <file>.<hash prefix>.part.done beside it.
                std::string partial = name.substr(0, name.size() - extension.size());
                if (extension == ".done") {
                    if (std::filesystem::path(partial).extension() != ".part") {
                        continue;
                    }
                    partial = partial.substr(0, partial.size() - 5);
                }
                if (partials.count(partial) == 0) {
                    std::filesystem::remove(entry.path(), removeError);
                }
            }
        }
    }

    void Instance::StartAssetDownload(const std::vector<Client::Scripting::ServerResourceInfo> &resources) {
        std::vector<AssetDownloader::Job> jobs;
        for (const auto &resource : resources) {
            // Untrusted: a name, lane or hash that could not name a cache file is not fetched;
            // mounting or VerifyAssetPaks then refuses the resource.
            if (Framework::Utils::StreamedAssets::IsValidPackageName(resource.name) && Framework::Utils::StreamedAssets::IsSha256(resource.packageHash) && resource.packageSize > 0 && resource.packageSize <= Framework::Utils::Package::kMaxFileSize) {
                jobs.push_back(MakeJob(Framework::Utils::Package::ServedFileName(resource.name, resource.packageHash), resource.name + Framework::Utils::Package::kExtension, resource.packageHash, resource.packageSize));
            }
            for (const auto &pak : resource.assetPaks) {
                if (!Framework::Utils::StreamedAssets::IsValidResourceName(resource.name) || !pak.IsSane() || !Framework::Utils::StreamedAssets::IsSha256(pak.sha256)) {
                    continue;
                }
                // A deferred pak is held back only by the first connect; a refresh ships it with the rest.
                const bool held = pak.deferred && std::any_of(_deferredPaks.begin(), _deferredPaks.end(), [&](const ResourceAssetPak &deferred) {
                    return deferred.resource == resource.name && deferred.info.lane == pak.lane && deferred.info.sha256 == pak.sha256;
                });
                if (held) {
                    continue;
                }
                const std::string fileName = Framework::Utils::StreamedAssets::PakFileName(resource.name, pak.lane, pak.sha256);
                jobs.push_back(MakeJob(fileName, fileName, pak.sha256, pak.size));
            }
        }

        _downloadStatus             = {};
        _downloadStatus.downloading = true;
        _downloadRate               = {};
        AssetDownloader::RetryPolicy retries;
        retries.queueWaitMs = static_cast<int>(std::min<uint32_t>(_opts.downloadQueueWaitMs, static_cast<uint32_t>(std::numeric_limits<int>::max())));
        _assetDownloader.SetRetryPolicy(retries);
        _assetDownloader.Start(DownloadSources(), std::move(jobs));
    }

    void Instance::PollAssetDownload() {
        if (!_assetDownloader.IsRunning()) {
            return;
        }
        bool success        = false;
        const bool finished = ReadDownloadStatus(_assetDownloader, _downloadRate, _downloadStatus, success);
        if (finished && !success && _downloadStatus.failure.empty()) {
            _downloadStatus.failure = "The server's files could not be downloaded.";
        }
        if (!finished && IsDownloadStalled(_assetDownloader, AssetDownloader::NowMs())) {
            Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->error("The asset download did nothing for {} s ({} of {} bytes, '{}'); giving it up", _opts.downloadStallTimeoutMs / 1000, _downloadStatus.bytesDownloaded, _downloadStatus.bytesTotal, _downloadStatus.currentFile);
            _assetDownloader.Cancel();
            _downloadStatus.downloading = false;
            _downloadStatus.failure     = "The download stopped making progress. Check your connection and try again.";
            OnAssetsDownloadProgress(_downloadStatus);
            OnAssetsDownloaded(false);
            return;
        }
        OnAssetsDownloadProgress(_downloadStatus);

        if (finished) {
            OnAssetsDownloaded(success);
        }
    }

    bool Instance::ReadDownloadStatus(AssetDownloader &downloader, DownloadRate &rate, AssetDownloadStatus &status, bool &success) {
        const bool finished    = downloader.PollFinished(success);
        status.bytesTotal      = downloader.GetBytesTotal();
        status.bytesDownloaded = downloader.GetBytesDownloaded();
        status.filesTotal      = downloader.GetFilesTotal();
        status.filesDownloaded = downloader.GetFilesDone();
        status.currentFile     = downloader.GetCurrentFile();
        status.progress        = status.bytesTotal > 0 ? status.bytesDownloaded / float(status.bytesTotal) : 1.0f;
        status.downloading     = !finished;
        status.waitingForSlot  = downloader.IsWaitingForSlot();
        status.queuePosition   = downloader.GetQueuePosition();
        status.cuts            = downloader.GetCuts();
        status.bytesPerSecond  = rate.Sample(AssetDownloader::NowMs(), status.bytesDownloaded);
        return finished;
    }

    uint64_t Instance::DownloadRate::Sample(int64_t nowMs, uint64_t bytes) {
        // One sample a second, blended so the number on screen settles rather than flickers.
        constexpr int64_t kSampleIntervalMs = 1000;
        constexpr double kBlend             = 0.3;
        if (sampleMs == 0) {
            sampleMs    = nowMs;
            sampleBytes = bytes;
            return 0;
        }
        const int64_t elapsed = nowMs - sampleMs;
        if (elapsed < kSampleIntervalMs) {
            return static_cast<uint64_t>(bytesPerSecond);
        }
        // A retry takes its attempt's bytes back off the count; that is not a negative rate.
        const double moved   = bytes >= sampleBytes ? static_cast<double>(bytes - sampleBytes) : 0.0;
        const double instant = moved * 1000.0 / static_cast<double>(elapsed);
        bytesPerSecond       = bytesPerSecond == 0.0 ? instant : bytesPerSecond + (instant - bytesPerSecond) * kBlend;
        sampleMs             = nowMs;
        sampleBytes          = bytes;
        return static_cast<uint64_t>(bytesPerSecond);
    }

    bool Instance::IsDownloadStalled(const AssetDownloader &downloader, int64_t nowMs) const {
        if (_opts.downloadStallTimeoutMs == 0) {
            return false;
        }
        const int64_t lastActivity = downloader.GetLastActivityMs();
        return lastActivity != 0 && nowMs - lastActivity >= static_cast<int64_t>(_opts.downloadStallTimeoutMs);
    }

    void Instance::SyncResourceUpdatesFromServer() {
        const auto net = GetNetworkingEngine()->GetNetworkClient();
        if (net->GetConnectionState() != Framework::Networking::PeerState::CONNECTED) {
            Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->warn("Cannot re-sync resources while not connected");
            _pendingRefreshResources.clear();
            return;
        }

        // Unlike DownloadsAssetsFromConnectedServer, does NOT stop all resources
        // or tear down web views; cache path is already set from connect.
        if (GetAssetCachePath().empty()) {
            Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->warn("No asset cache path set; cannot re-sync resources");
            _pendingRefreshResources.clear();
            return;
        }

        StartAssetDownload(_pendingRefreshResources);
    }

    void Instance::PurgeLegacyPlaintextCache(const std::string &cacheDir) {
        // Sweep every server's cache, not just the one being connected to: extracted plaintext
        // left by an older build (including server bundles that predate the packaging fix) would
        // otherwise sit on disk until the user happened to reconnect to that exact server.
        std::error_code ec;
        const auto serversRoot = Utils::PathFromUtf8(cacheDir).parent_path();

        std::vector<std::filesystem::path> roots;
        if (!serversRoot.empty() && std::filesystem::exists(serversRoot, ec) && !ec) {
            for (const auto &server : std::filesystem::directory_iterator(serversRoot, ec)) {
                if (ec) {
                    break;
                }
                if (server.is_directory(ec) && !ec) {
                    roots.push_back(server.path());
                }
            }
        }
        if (roots.empty()) {
            roots.push_back(Utils::PathFromUtf8(cacheDir));
        }

        size_t removed = 0;
        for (const auto &root : roots) {
            std::error_code rootError;
            if (!std::filesystem::exists(root, rootError) || rootError) {
                continue;
            }
            for (const auto &entry : std::filesystem::directory_iterator(root, rootError)) {
                if (rootError) {
                    break;
                }
                if (!entry.is_directory(rootError) || rootError) {
                    continue;
                }
                std::error_code removeError;
                const auto count = std::filesystem::remove_all(entry.path(), removeError);
                if (removeError) {
                    Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->warn("Could not remove legacy plaintext resource cache '{}': {}", Utils::PathToUtf8(entry.path()), removeError.message());
                    continue;
                }
                removed += static_cast<size_t>(count);
            }
        }

        if (removed > 0) {
            Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->info("Removed {} file(s) of legacy plaintext resource cache", removed);
        }
    }

    std::vector<std::string> Instance::MountResourcePackages(const std::vector<Client::Scripting::ServerResourceInfo> &resources) {
        std::vector<std::string> failed;
        const auto cacheDir = GetAssetCachePath();
        if (cacheDir.empty()) {
            for (const auto &resource : resources) {
                failed.push_back(resource.name);
            }
            return failed;
        }

        // Bounded so a desynced resource list cannot turn one bad handshake into thousands of
        // identical log lines.
        constexpr size_t kMaxReportedFailures = 8;
        size_t reported                       = 0;

        for (const auto &resource : resources) {
            // Assets only: nothing to decrypt or run.
            if (resource.packageHash.empty() && !resource.assetPaks.empty()) {
                continue;
            }
            std::string error;
            if (!_packageMounter.Mount(cacheDir, resource.name, resource.packageHash, error)) {
                if (reported < kMaxReportedFailures) {
                    Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->error("Refusing client resource '{}': {}", resource.name, error);
                }
                ++reported;
                failed.push_back(resource.name);
            }
        }

        if (reported > kMaxReportedFailures) {
            Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->error("{} further client resources were refused", reported - kMaxReportedFailures);
        }
        return failed;
    }

    bool Instance::OnAssetsDownloaded(bool success) {
        if (success && _deferredInitialAssetProcessingGeneration != 0 && !_resumingDeferredInitialAssetProcessing) {
            Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->warn("Ignoring duplicate initial asset completion while generation {} is deferred", _deferredInitialAssetProcessingGeneration);
            return false;
        }
        if (!success && _downloadStatus.failure.empty()) {
            _downloadStatus.failure = "The server's files could not be downloaded.";
        }
        // Once for a download: one the mod deferred was recorded then, however its processing ends.
        if (_devtools && !_resumingDeferredInitialAssetProcessing) {
            _devtools->Events().Record({.kind = "delivery.finished", .data = {{"success", success}, {"failure", _downloadStatus.failure}}});
        }

        const auto net = GetNetworkingEngine()->GetNetworkClient();
        if (success) {
            Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->debug("All the assets have been downloaded!");

            auto scriptingModule = GetScriptingModule();

            // Hot-reload path: module already running, refresh just the flagged
            // resources instead of re-initializing everything.
            if (scriptingModule && scriptingModule->GetScriptingEngine() && scriptingModule->GetScriptingEngine()->IsInitialized() && !_pendingRefreshResources.empty()) {
                AnnounceAssetPaks(_pendingRefreshResources, false);
                if (VerifyAssetPaks()) {
                    RefuseInvalidAssetPaks(_assetPaks);
                    OnResourceAssetPaksChanged();
                }
                if (auto *rm = scriptingModule->GetResourceManager()) {
                    const auto failed = MountResourcePackages(_pendingRefreshResources);
                    for (const auto &res : _pendingRefreshResources) {
                        if (std::ranges::contains(failed, res.name) || res.packageHash.empty()) {
                            continue;
                        }
                        // Newly started server-side: discover from cache first.
                        if (!rm->HasResource(res.name)) {
                            const std::string resPath = Framework::Utils::Vfs::ResourcePath(res.name);
                            if (!rm->DiscoverResource(resPath)) {
                                Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->warn("Could not discover new client resource '{}' at {}", res.name, resPath);
                                continue;
                            }
                        }
                        // Reload if running, start if newly discovered/stopped.
                        auto result = rm->IsResourceRunning(res.name) ? rm->RefreshResource(res.name) : rm->StartResource(res.name);
                        if (!result) {
                            Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->warn("Failed to sync client resource '{}': {}", res.name, result.GetError());
                        }
                    }
                }
                _pendingRefreshResources.clear();
                // Run the shared completion cleanup, skipping only the
                // first-connect spawn barrier below.
                Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->flush();
                _downloadStatus = {};
                OnAssetsDownloadFinished(success);
                return true;
            }
            // A refresh that raced an initial connect falls through to full init.
            _pendingRefreshResources.clear();

            if (!_resumingDeferredInitialAssetProcessing) {
                if (!VerifyAssetPaks()) {
                    (void)net->Disconnect();
                    return false;
                }
                if (RefuseInvalidAssetPaks(_assetPaks) > 0) {
                    // A blocking pak the mod's policy refuses: the session cannot be what the server
                    // intended, and running without it is not this client's call to make.
                    (void)net->Disconnect();
                    return false;
                }
                _assetPaksDownloaded = true;
                if (!_assetPaks.empty()) {
                    OnResourceAssetPaksChanged();
                }
                // The paks the join did not wait for follow now; the cache is pruned once they are in.
                if (!_deferredPaks.empty()) {
                    StartDeferredDownload();
                }
                else {
                    PruneAssetPaks(GetAssetCachePath());
                }

                const uint64_t generation = _assetProcessingGeneration;
                if (OnInitialAssetDownloadReady(generation, _downloadStatus) == InitialAssetProcessingDecision::Defer) {
                    if (generation != _assetProcessingGeneration || net->GetConnectionState() != Framework::Networking::PeerState::CONNECTED) {
                        Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->warn("Initial asset processing generation {} requested deferral after the connection became stale", generation);
                        return false;
                    }
                    _deferredInitialAssetProcessingGeneration = generation;
                    Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->debug("Initial asset processing deferred for generation {} before scripting startup", generation);
                    return false;
                }
            }

            SetConnectionPhase(ConnectionPhase::Starting);
            const uint64_t startupGeneration = _assetProcessingGeneration;

            if (scriptingModule) {
                // Set resource cache path before init
                scriptingModule->SetResourceCachePath(GetAssetCachePath());
                scriptingModule->SetModVersion(_opts.modVersion);

                RegisterResourceSchemeHandler();

                // Initialize the scripting module with builtin registration callback
                const auto sdkCallback = [this](Framework::Scripting::Engine *engine) {
                    this->RegisterScriptingBuiltins(engine);
                };

                if (scriptingModule->Init(sdkCallback) != Framework::Scripting::ScriptingError::SCRIPTING_NONE) {
                    Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->error("Client scripting engine failed to initialize");
                    (void)net->Disconnect();
                    return false;
                }
                CoreModules::SetScriptingModule(scriptingModule);

                Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->info("Client scripting engine initialized");

                _stateBagEvents = Integrations::Shared::Scripting::InstallStateBagEvents([this](v8::Isolate *isolate, uint64_t networkId) {
                    return WrapScriptEntity(isolate, networkId);
                });

                PostScriptInit();

                if (_devtools) {
                    _devtools->Observe(*scriptingModule->GetResourceManager());
                }

                // Before anything is discovered or started. A package that fails verification is
                // not a resource to skip: the server said it should run and its bytes are not what
                // the server described, so the session is refused rather than left half-working.
                if (!_pendingServerResources.empty()) {
                    const auto failed = MountResourcePackages(_pendingServerResources);
                    if (!failed.empty()) {
                        Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->error("{} of {} client resource(s) failed verification; refusing to join", failed.size(), _pendingServerResources.size());
                        Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->flush();
                        _pendingServerResources.clear();
                        _packageMounter.Reset();
                        (void)net->Disconnect();
                        return false;
                    }
                    // Resources that ship assets only have nothing to run here.
                    std::vector<Client::Scripting::ServerResourceInfo> scripted;
                    std::copy_if(_pendingServerResources.begin(), _pendingServerResources.end(), std::back_inserter(scripted), [](const Client::Scripting::ServerResourceInfo &resource) {
                        return !resource.packageHash.empty() || resource.assetPaks.empty();
                    });
                    scriptingModule->SetServerResourceList(scripted);
                }

                // Start all resources via ResourceManager
                if (!scriptingModule->StartAllResources()) {
                    Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->error("Failed to start client resources; refusing to join");
                    (void)net->Disconnect();
                    return false;
                }
                else {
                    Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->info("Client resources started successfully");
                }
            }
            // Startup executes user scripts; a lifecycle callback can close
            // or replace the connection whose resources were being started.
            if (startupGeneration != _assetProcessingGeneration || net->GetConnectionState() != Framework::Networking::PeerState::CONNECTED) {
                return false;
            }
        }
        else {
            _deferredInitialAssetProcessingGeneration = 0;
            _resumingDeferredInitialAssetProcessing   = false;
            Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->error("The asset download failed: {}", _downloadStatus.failure);
            // Before the disconnect, so the mod reads the reason off GetAssetDownloadStatus() while
            // the connection it belongs to is still the current one.
            OnAssetsDownloadFinished(false);
            (void)net->Disconnect();
            Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->flush();
            return false;
        }
        Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->flush();

        // Ask to join (server builds the avatar and opens the replication gate), then arm our half
        // of the spawn barrier. First connect only.
        if (!_initialDownloadDone) {
            _initialDownloadDone = true;

            const auto serverGuid = net->GetServerGuid();
            Framework::Networking::RPC::ClientJoin join;
            net->SendRPC(join, serverGuid);

            _spawnBarrierArmed = true;
            _projectSpawnReady = !RequiresExplicitConnectionSpawnReady();
            TrySignalConnectionSpawnReady();
        }

        _downloadStatus = {};

        // Let the mod-level know assets have just been finished processing
        OnAssetsDownloadFinished(success);
        return true;
    }

    bool Instance::CompleteDeferredInitialAssetProcessing(uint64_t generation, bool success) {
        if (generation == 0 || _deferredInitialAssetProcessingGeneration != generation || _assetProcessingGeneration != generation) {
            Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->warn("Ignoring stale deferred initial asset completion for generation {} (current {}, deferred {})", generation, _assetProcessingGeneration, _deferredInitialAssetProcessingGeneration);
            return false;
        }

        Framework::Networking::NetworkClient *net = GetNetworkingEngine() ? GetNetworkingEngine()->GetNetworkClient() : nullptr;
        if (success && (!net || net->GetConnectionState() != Framework::Networking::PeerState::CONNECTED)) {
            _deferredInitialAssetProcessingGeneration = 0;
            Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->warn("Cannot resume deferred initial asset processing for generation {} after the connection closed", generation);
            return false;
        }

        _deferredInitialAssetProcessingGeneration = 0;
        _resumingDeferredInitialAssetProcessing   = true;
        Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->debug("{} deferred initial asset processing for generation {}", success ? "Resuming" : "Failing", generation);
        const bool started                      = OnAssetsDownloaded(success);
        _resumingDeferredInitialAssetProcessing = false;
        return started;
    }

    void Instance::SignalConnectionSpawnReady() {
        _projectSpawnReady = true;
        TrySignalConnectionSpawnReady();
    }

    void Instance::TrySignalConnectionSpawnReady() {
        if (!_spawnBarrierArmed || !_projectSpawnReady || _connectionFinalized || !_networkingEngine) {
            return;
        }

        Framework::Networking::NetworkClient *net = _networkingEngine->GetNetworkClient();
        if (!net || !net->IsInitialReplicationDownloadComplete()) {
            return;
        }

        _spawnBarrierArmed = false;
        _spawnReadySent    = true;
        Framework::Networking::RPC::ClientSpawnReady ready;
        net->SendRPC(ready, net->GetServerGuid());
        Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->debug("Initial replication download and project spawn are ready");
    }

    void Instance::RegisterResourceSchemeHandler() {
        // Not gated on the manager being initialized: the registry exists from
        // its constructor, so a root claimed before Manager::Init is in place by
        // the time the first request arrives.
        if (!_webManager || GetAssetCachePath().empty()) {
            return;
        }

        // Internal origin for scripted web views: fw://resources/<resource>/<file>
        // comes from the per-server asset cache, so a resource can ship its own
        // pages. Reconnecting elsewhere moves that cache under the same origin.
        if (!_resourceProvider) {
            _resourceProvider = std::make_shared<Framework::GUI::Resources::DirectoryProvider>(Utils::PathFromUtf8(GetAssetCachePath()));
            _resourceProvider->SetVirtualPrefix(Framework::Utils::Vfs::kResourceMountRoot);
        }
        else {
            _resourceProvider->SetRoot(Utils::PathFromUtf8(GetAssetCachePath()));
        }

        if (_resourceSchemeRegistered) {
            return;
        }
        _resourceSchemeRegistered = true;

        _webManager->RegisterResourceRoot("resources", _resourceProvider);
        Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->debug("Serving {}://resources from the asset cache", Framework::GUI::Resources::kResourceScheme);
    }

    void Instance::RegisterScriptingBuiltins(Framework::Scripting::Engine *engine) {
        // JavaScript bindings are registered by ClientScriptingModule::RegisterFrameworkBindings
        // This method is called to allow mod-specific customization
        ModuleRegister(engine);
    }
} // namespace Framework::Integrations::Client
