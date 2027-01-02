include(UpdateGitHash)
update_git_version(FW "${CMAKE_CURRENT_SOURCE_DIR}/src/utils/version.cpp.in" "${CMAKE_CURRENT_BINARY_DIR}/version.cpp")

# List the source files
set(FRAMEWORK_SRC
    src/logging/logger.cpp

    ${CMAKE_CURRENT_BINARY_DIR}/version.cpp
    src/utils/config.cpp
    src/utils/config_schema.cpp
    src/utils/persistent_config.cpp
    src/utils/time.cpp
    src/utils/fork_join_pool.cpp
    src/utils/task_scheduler.cpp
    src/utils/thread_budget.cpp
    src/utils/world_lock.cpp
    src/utils/stack_thread.cpp
    src/utils/command_listener.cpp
    src/utils/command_processor.cpp
    src/utils/crypto.cpp
    src/utils/vfs.cpp
    src/utils/package/package.cpp
    src/utils/streamed_assets/pak_archive.cpp
    src/utils/streamed_assets/policy.cpp
    src/utils/streamed_assets/transfer.cpp
    src/utils/owner_only_file.cpp
    src/utils/path.cpp
    src/utils/safe_string.cpp
    src/utils/url_protocol.cpp
    src/utils/states/machine.cpp

    src/external/sentry/wrapper.cpp
    src/external/sentry/crash_trail.cpp

    src/networking/account_key.cpp
    src/networking/network_peer.cpp
    src/networking/errors.cpp

    src/networking/replication/components.cpp
    src/networking/replication/state_bag.cpp
    src/networking/replication/entity_registry.cpp
    src/networking/replication/replication_manager.cpp
    src/networking/replication/world.cpp

    # JavaScript scripting engine base and builtins (used by both client and server)
    # Note: node_engine.cpp and v8_engine.cpp are in OBJECT libraries due to special compile flags
    src/scripting/engine.cpp
    src/scripting/isolate_data.cpp
    src/scripting/script_gate.cpp
    src/scripting/value_transfer.cpp
    src/scripting/function_references.cpp
    src/scripting/resource_monitor.cpp
    src/scripting/script_watchdog.cpp
    src/scripting/builtins/builtins.cpp
    src/scripting/builtins/wrapper_cache.cpp
    src/scripting/builtins/value_classes.cpp
    src/scripting/builtins/vector2.cpp
    src/scripting/builtins/vector3.cpp
    src/scripting/builtins/vector4.cpp
    src/scripting/builtins/quaternion.cpp
    src/scripting/builtins/color.cpp
    src/scripting/builtins/entity.cpp
    src/scripting/builtins/state_bag.cpp
    src/scripting/builtins/player.cpp
    src/scripting/builtins/text_label.cpp
    src/scripting/builtins/chat.cpp
    src/scripting/builtins/events.cpp
    src/scripting/builtins/messages.cpp
    src/scripting/builtins/console.cpp
    src/scripting/builtins/imports.cpp
    src/scripting/builtins/exports.cpp
    src/scripting/builtins/execution_environment.cpp
    src/scripting/resource/package_manifest.cpp
    src/scripting/resource/resource.cpp
    src/scripting/resource/resource_manager.cpp
    src/scripting/resource/resource_packager.cpp

    # Off unless an integration is told to turn them on; docs/devtools.md
    src/devtools/dev_server.cpp
    src/devtools/devtools.cpp
    src/devtools/ecs_commands.cpp
    src/devtools/event_commands.cpp
    src/devtools/event_log.cpp
    src/devtools/instance_file.cpp
    src/devtools/process_commands.cpp
    src/devtools/reflection.cpp
    src/devtools/registry.cpp
    src/devtools/replication_commands.cpp
    src/devtools/sample_window.cpp
    src/devtools/script_commands.cpp
    src/devtools/script_errors.cpp
    src/devtools/text.cpp
    src/devtools/timing_commands.cpp
    src/devtools/world_probe.cpp

    # One speaker's packets to audio and back, for the client that plays them and the server that mixes crowds
    src/voice/speaker_stream.cpp
    src/voice/voice_uplink.cpp

    src/jobs/job_system.cpp
    src/jobs/io_tasks.cpp
)

set(FRAMEWORK_SERVER_SRC
    src/http/webserver.cpp

    src/networking/network_server.cpp
    src/networking/packet_thread.cpp

    src/integrations/server/instance.cpp
    src/integrations/server/connection_gate.cpp
    src/integrations/server/player_limits.cpp
    src/integrations/server/tick_breakdown.cpp
    src/integrations/server/asset_paks/asset_pak_builder.cpp
    src/integrations/server/asset_file_server.cpp
    src/integrations/server/client_package.cpp
    src/integrations/server/script_thread.cpp
    src/integrations/server/networking/engine.cpp
    src/integrations/server/devtools/network_commands.cpp
    src/integrations/server/devtools/server_devtools.cpp
    src/integrations/server/devtools/session_commands.cpp
    src/integrations/server/devtools/tick_commands.cpp
    src/integrations/server/devtools/tick_control.cpp
    src/integrations/server/devtools/voice_commands.cpp

    # JavaScript scripting (server module)
    src/integrations/server/scripting/module.cpp
    src/integrations/server/scripting/builtins/voice.cpp
    src/integrations/server/scripting/builtins/pending_connection.cpp
    src/integrations/server/scripting/builtins/player_limit_bindings.cpp

    src/voice/server/crowd_mixer.cpp
    src/voice/server/crowd_planner.cpp
    src/voice/server/crowd_talkers.cpp
    src/voice/server/voice_router.cpp
    src/voice/server/voice_server.cpp
)

set(FRAMEWORK_CLIENT_SRC
    src/graphics/renderer.cpp
    src/graphics/renderio.cpp
    src/graphics/types.cpp

    src/networking/network_client.cpp

    src/external/steam/wrapper.cpp
    src/external/discord/wrapper.cpp
    src/external/imgui/wrapper.cpp

    src/external/imgui/widgets/ui_base.cpp

    src/external/imgui/widgets/console.cpp

    src/integrations/client/instance.cpp
    src/integrations/client/asset_downloader.cpp
    src/integrations/client/masterlist_browser.cpp
    src/integrations/client/resource_packages.cpp
    src/integrations/client/networking/engine.cpp
    src/integrations/client/devtools/client_commands.cpp
    src/integrations/client/devtools/client_devtools.cpp
    src/integrations/client/devtools/overlay_commands.cpp
    src/integrations/client/devtools/simulated_speech.cpp
    src/integrations/client/ui/chat_box.cpp
    src/integrations/client/ui/media_prompt.cpp

    # JavaScript scripting (V8 engine for client)
    src/integrations/client/scripting/module.cpp
    src/integrations/client/scripting/builtins/web.cpp
    src/integrations/client/scripting/builtins/keybinds.cpp
    src/integrations/client/scripting/builtins/chat.cpp
    src/integrations/client/scripting/builtins/discord.cpp
    src/integrations/client/scripting/builtins/voice.cpp
    src/integrations/client/scripting/builtins/nametags.cpp
    src/integrations/client/scripting/builtins/fonts.cpp
    src/integrations/client/scripting/builtins/frames.cpp

    src/utils/key_names.cpp

    src/voice/client/mixer.cpp
    src/voice/client/microphone_leveller.cpp
    src/voice/client/audio_device.cpp
    src/voice/client/audio_thread_priority.cpp
    src/voice/client/frame_signal.cpp
    src/voice/client/noise_suppressor.cpp
    src/voice/client/spatial_mix.cpp
    src/voice/client/voice_streams.cpp
    src/voice/client/voice_transport.cpp
    src/voice/client/voice_client.cpp
)

# GUI (CEF-based)
list(APPEND FRAMEWORK_CLIENT_SRC
    src/gui/manager.cpp
    src/gui/clipboard.cpp
    src/gui/media_access.cpp
    src/gui/view.cpp
    src/gui/sdk.cpp
    src/gui/backend/view_d3d9.cpp
    src/gui/backend/view_d3d11.cpp
    src/gui/backend/view_d3d12.cpp
    src/gui/backend/shared_copy_d3d12.cpp
    src/gui/backend/view_texture_d3d12.cpp
    src/gui/cef/app.cpp
    src/gui/cef/renderer_app.cpp
    src/gui/cef/client.cpp
    src/gui/cef/view_group.cpp
    src/gui/cef/render_handler.cpp
    src/gui/cef/life_span_handler.cpp
    src/gui/cef/load_handler.cpp
    src/gui/cef/display_handler.cpp
    src/gui/resources/scheme.cpp
    src/gui/resources/mime.cpp
    src/gui/resources/resource_path.cpp
    src/gui/resources/resource_stream.cpp
    src/gui/resources/directory_provider.cpp
    src/gui/resources/memory_provider.cpp
    src/gui/resources/resource_handler.cpp
    src/gui/resources/resource_registry.cpp
)

# Append the platform-dependent files to the related lists
if(WIN32)
    list(APPEND FRAMEWORK_CLIENT_SRC
        src/graphics/backend/d3d9.cpp
        src/graphics/backend/d3d11.cpp
        src/graphics/backend/d3d12.cpp
        src/graphics/backend/d3d12_ui_compositor.cpp
        src/graphics/backend/d3d12_image.cpp
        src/external/imgui/dx12_textures.cpp
        src/utils/hooking/hook_function.cpp
        src/utils/hooking/hooking_patterns.cpp
        src/utils/hooking/pattern_table.cpp
        src/utils/hooking/hooking.cpp
        src/utils/game_module.cpp
        src/utils/memory.cpp
        src/utils/minidump.cpp
    )

endif()

# Additional libraries
find_package(OpenSSL REQUIRED)

# Build depending on the platform
add_library(Framework STATIC ${FRAMEWORK_SRC})

# Add services adapter to the project
add_subdirectory(src/services)

if(WIN32)
    # Build the loader and it's data
    add_library(FrameworkLoader
        STATIC
        src/launcher/gpu_preference.cpp
        src/launcher/project.cpp
        src/launcher/platforms/platforms.cpp
        src/launcher/rgl_bypass.cpp
        src/launcher/swap_chain_upgrade.cpp
        src/launcher/system_graphics.cpp
        src/utils/minidump.cpp
        src/launcher/loaders/exe_ldr.cpp
        src/launcher/loaders/process_identity.cpp
        src/launcher/loaders/image_snapshot.cpp
        src/launcher/loaders/image_snapshot_capture.cpp
        src/external/steam/wrapper.cpp
        src/external/epic/manifest.cpp
        src/external/microsoft_store/package.cpp
        src/external/rockstar/library.cpp
        src/external/epic/auth.cpp
        src/utils/hooking/hook_function.cpp
        src/utils/hooking/hooking_patterns.cpp
        src/utils/hooking/pattern_table.cpp
        src/utils/hooking/hooking.cpp
        src/utils/memory.cpp)
    target_link_options(FrameworkLoader PUBLIC /IGNORE:4254 /SAFESEH:NO /DYNAMICBASE:NO /LARGEADDRESSAWARE /FORCE:MULTIPLE /INCREMENTAL:NO /SUBSYSTEM:windows /LAST:.zdata /ENTRY:mainCRTStartup /MANIFEST:EMBED)
    # The image's stack reserve is the main thread's, and also every thread's created without a size of its own: the
    # Windows thread pool, std::thread, input and audio helpers. 12 MB each is a lot of a 32-bit game's address space
    # for threads that touch a few KB, so a launcher can set FW_LAUNCHER_STACK_RESERVE (bytes) to what its game needs.
    target_link_options(FrameworkLoader PUBLIC "/STACK:$<IF:$<BOOL:$<TARGET_PROPERTY:FW_LAUNCHER_STACK_RESERVE>>,$<TARGET_PROPERTY:FW_LAUNCHER_STACK_RESERVE>,12000000>,4096")

    if(FW_DLL_INJECTION)
        target_compile_definitions(FrameworkLoader PUBLIC FW_DLL_INJECTION)
    endif()

    # A launcher embeds the manifest fw_set_binary_identity() generated for it, else this generic one.
    # The architecture stays amd64 on every build, as the manifest this replaces always declared.
    set(FW_MANIFEST_NAME "MafiaHub.Framework.Launcher")
    set(FW_MANIFEST_VERSION "1.0.0.0")
    set(FW_MANIFEST_ARCH "amd64")
    set(FW_MANIFEST_DESCRIPTION "MafiaHub Framework Launcher")
    configure_file(src/launcher/launcher.manifest.in "${CMAKE_CURRENT_BINARY_DIR}/launcher.manifest" @ONLY)
    # The fallback manifest is read off a property so the exported SDK can point it at its own copy.
    set_property(TARGET FrameworkLoader PROPERTY FW_LAUNCHER_DEFAULT_MANIFEST "${CMAKE_CURRENT_BINARY_DIR}/launcher.manifest")
    target_link_options(FrameworkLoader PUBLIC "/MANIFESTINPUT:$<IF:$<BOOL:$<TARGET_PROPERTY:FW_LAUNCHER_MANIFEST>>,$<TARGET_PROPERTY:FW_LAUNCHER_MANIFEST>,$<TARGET_PROPERTY:FrameworkLoader,FW_LAUNCHER_DEFAULT_MANIFEST>>")

    # The game reservation is compiled into each launcher, sized by its FW_LAUNCHER_GAME_RESERVE
    target_sources(FrameworkLoader INTERFACE
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/launcher/game_reserve.cpp>
        $<INSTALL_INTERFACE:${FW_SDK_SHARE_DIR}/game_reserve.cpp>)

    if(CMAKE_CL_64)
        target_link_options(FrameworkLoader PUBLIC /BASE:0x140000000)
    else()
        target_link_options(FrameworkLoader PUBLIC /BASE:0x400000)
    endif()

    add_library(FrameworkLoaderData
        SHARED
        src/launcher/data/tls.cpp
        src/launcher/data/seh_win32.cpp)

    # Build the client
    add_library(FrameworkClient STATIC ${FRAMEWORK_CLIENT_SRC})
endif()

if(LIBNODE_AVAILABLE)
    add_library(FrameworkServer STATIC ${FRAMEWORK_SERVER_SRC})
endif()

# Custom defines
target_compile_definitions(Framework PUBLIC MG_ENABLE_LOG=0)

# The Framework's major version, for wire changes that must not ship before a major bump (the
# build token compares only the major; see NetworkPeer::BuildToken).
string(REGEX MATCH "^[0-9]+" FW_VERSION_MAJOR "${FW_VERSION}")
if(NOT FW_VERSION_MAJOR)
    message(FATAL_ERROR "VERSION '${FW_VERSION}' does not start with a major version number")
endif()
target_compile_definitions(Framework PUBLIC FW_VERSION_MAJOR=${FW_VERSION_MAJOR})

# The headers need C++23, so the requirement travels with the targets: a consumer that sets
# CXX_STANDARD lower on one of its own targets is raised to C++23 instead of slipping past
# fw_sdk_check_abi(), which only sees the directory-wide CMAKE_CXX_STANDARD.
foreach(_fw_lib Framework FrameworkClient FrameworkServer FrameworkLoader)
    if(TARGET ${_fw_lib})
        target_compile_features(${_fw_lib} PUBLIC cxx_std_23)
    endif()
endforeach()

# The RPC identifier salt is a runtime value since the Framework ships prebuilt: a project hands it
# to InstanceOptions::rpcIdentifierSalt from its own define (see networking/rpc/rpc_identifier.h).
if(DEFINED FW_RPC_IDENTIFIER_SALT AND NOT FW_RPC_IDENTIFIER_SALT STREQUAL "")
    message(STATUS "FW_RPC_IDENTIFIER_SALT is no longer compiled into the Framework; apply it to the project's own targets and InstanceOptions::rpcIdentifierSalt")
endif()

# External libraries & other stuff
macro(link_shared_deps target_name)
    # Framework source directories (PUBLIC for dependent projects)
    target_include_directories(${target_name} PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/services>
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
        $<INSTALL_INTERFACE:${FW_SDK_INCLUDE_DIR}/framework>
        $<INSTALL_INTERFACE:${FW_SDK_INCLUDE_DIR}/framework/services>
    )

    # Headers for the still-vendored trees. Everything from vcpkg arrives on its imported target.
    target_include_directories(${target_name} SYSTEM PRIVATE
        ${Framework_SOURCE_DIR}/vendors/physfs/src
        ${Framework_SOURCE_DIR}/vendors/semver
        ${Framework_SOURCE_DIR}/vendors/ftl/include
        ${FW_ASIO_INCLUDE_DIR}
    )
    target_compile_definitions(${target_name} PRIVATE ASIO_STANDALONE ASIO_NO_DEPRECATED)

    # Required libraries for apple systems
    if(APPLE)
        target_link_libraries(${target_name} "-framework CoreFoundation" "-framework Foundation" "-framework GSS" "-framework Security" "-framework CoreText" "-framework CoreGraphics" bsm)
    endif()

    # Windows-specific standard defines (target-scoped instead of global add_definitions)
    if(WIN32)
        target_compile_definitions(${target_name} PRIVATE _USE_MATH_DEFINES NOMINMAX)
    endif()

    # Global libraries (v8/v8pp excluded - linked explicitly to scripting targets only)
    target_link_libraries(${target_name} MafiaNet::MafiaNetStatic MafiaNet::flecs_static glm::glm spdlog::spdlog fmt::fmt cppfs::cppfs nlohmann_json::nlohmann_json nlohmann_json_schema_validator::validator sentry::sentry httplib OpenSSL::SSL OpenSSL::Crypto CURL::libcurl cxxopts::cxxopts function2::function2 semver Hash ftl Tracy::TracyClient physfs-static miniz::miniz)

    # Required libraries for windows
    if(WIN32)
        target_link_libraries(${target_name} unofficial::stackwalker::StackWalker)
    endif()
endmacro()

# Node.js inspector support for script debugging (auto-enabled for Debug builds)
option(FW_NODE_INSPECTOR "Enable Node.js inspector for script debugging" OFF)

# FrameworkNodeEngine - Object library for node_engine.cpp (requires full libnode)
if(LIBNODE_AVAILABLE)
    # This is separate because it needs NODE_WANT_INTERNALS and libuv headers which
    # cause Windows SDK errno conflicts (EINVAL/ERANGE undefined) when applied to PCH.
    add_library(FrameworkNodeEngine OBJECT src/scripting/node_engine.cpp src/scripting/node_runtime.cpp src/scripting/node_setup.cpp)

    # Apply the same shared dependencies as Framework
    target_include_directories(FrameworkNodeEngine PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/services>
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
    )
    # Link to libnode for headers (includes V8 and Node.js headers)
    # Also link spdlog for logging used by node_engine.cpp
    target_link_libraries(FrameworkNodeEngine PUBLIC libnode v8pp spdlog::spdlog fmt::fmt glm::glm nlohmann_json::nlohmann_json function2::function2)
    # Tracy's headers and TRACY_* definitions for the runtime zones; Framework links the client itself.
    target_link_libraries(FrameworkNodeEngine PRIVATE Tracy::TracyClient)

    # Node.js internal APIs require NODE_WANT_INTERNALS
    target_compile_definitions(FrameworkNodeEngine PRIVATE NODE_WANT_INTERNALS=1)

    # Match Framework compile definitions and features
    target_compile_definitions(FrameworkNodeEngine PRIVATE MG_ENABLE_LOG=0)
    if(WIN32)
        target_compile_definitions(FrameworkNodeEngine PRIVATE _USE_MATH_DEFINES NOMINMAX)
    endif()
    target_compile_features(FrameworkNodeEngine PRIVATE cxx_std_23)

    # Node.js inspector: enabled via explicit option OR Debug builds
    target_compile_definitions(FrameworkNodeEngine PRIVATE
        $<$<OR:$<BOOL:${FW_NODE_INSPECTOR}>,$<CONFIG:Debug>>:FW_NODE_INSPECTOR>)
endif()

# FrameworkV8Engine - Object library for v8_engine.cpp
# Standalone V8 engine for client-side scripting (no Node.js dependency).
# Uses V8 symbols from the v8 target (which links libnode for the V8 runtime).
add_library(FrameworkV8Engine OBJECT src/scripting/v8_engine.cpp)

target_include_directories(FrameworkV8Engine PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/services>
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
)
target_link_libraries(FrameworkV8Engine PUBLIC v8 v8pp spdlog::spdlog fmt::fmt glm::glm nlohmann_json::nlohmann_json function2::function2)
target_compile_definitions(FrameworkV8Engine PRIVATE MG_ENABLE_LOG=0)
if(WIN32)
    target_compile_definitions(FrameworkV8Engine PRIVATE _USE_MATH_DEFINES NOMINMAX)
endif()
target_compile_features(FrameworkV8Engine PRIVATE cxx_std_23)

# Link the solutions based on the platform
link_shared_deps(Framework)
target_link_libraries(Framework v8 v8pp)
# What voice is coded and played through: Opus as MafiaNet builds it, and speexdsp's jitter buffer
# (voice/speaker_stream.h). The client plays speakers with them, the server mixes crowds.
target_link_libraries(Framework MafiaNet::opus SpeexDSP::SpeexDSP)
if(LIBNODE_AVAILABLE)
    target_link_libraries(Framework libnode)
endif()

# The prebuilt MafiaHubServices (IMPORTED archive, created in src/services) references Framework
# symbols (Utils::Time) but can't declare that dependency there since Framework isn't defined yet.
# One-directional ordering only (Framework never links MafiaHubServices back): declare it here so
# order-dependent GNU ld places Framework after it.
if(TARGET MafiaHubServices)
    # Prebuilt = IMPORTED (only the INTERFACE keyword is allowed). Source build
    # from the submodule = normal target whose own CMakeLists already links with
    # the plain signature, so match it — mixing plain/keyword on one target errors.
    get_target_property(_mhs_imported MafiaHubServices IMPORTED)
    if(_mhs_imported)
        target_link_libraries(MafiaHubServices INTERFACE Framework)
    else()
        target_link_libraries(MafiaHubServices Framework)
    endif()
    unset(_mhs_imported)
endif()

# Include scripting engine objects in Framework
if(LIBNODE_AVAILABLE)
    target_sources(Framework PRIVATE $<TARGET_OBJECTS:FrameworkNodeEngine>)
endif()
target_sources(Framework PRIVATE $<TARGET_OBJECTS:FrameworkV8Engine>)

if(WIN32)
    link_shared_deps(FrameworkClient)
    target_link_libraries(FrameworkClient v8 v8pp)
    if(LIBNODE_AVAILABLE)
        target_link_libraries(FrameworkClient libnode)
    endif()
endif()

if(LIBNODE_AVAILABLE)
    link_shared_deps(FrameworkServer)
    target_link_libraries(FrameworkServer v8 v8pp MafiaHubServices libsig libnode)
    target_compile_definitions(FrameworkServer PRIVATE
        $<$<OR:$<BOOL:${FW_NODE_INSPECTOR}>,$<CONFIG:Debug>>:FW_NODE_INSPECTOR>)

    # FrameworkServer-specific includes
    target_include_directories(FrameworkServer SYSTEM PRIVATE
        ${Framework_SOURCE_DIR}/vendors/libsig
    )
endif()

# Platform-dependent post processing
if(WIN32)
    target_link_libraries(Framework ws2_32 dbghelp crypt32 winmm iphlpapi psapi userenv shlwapi)

    target_link_libraries(FrameworkClient MafiaHubServices DiscordSDK imgui::imgui ImGuizmo)

    # imgui's D3D12 backend is x64-only upstream (the vcpkg port marks dx12-binding !x86), and no
    # 32-bit title reaches a D3D12 renderer. The Framework's own D3D12 backend stays on both.
    if(NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
        target_compile_definitions(FrameworkClient PRIVATE FW_IMGUI_DX12)
    endif()

    set(CLIENT_SHARED_LIBS minhook::minhook SteamSDK udis86)
    target_link_libraries(FrameworkClient ${CLIENT_SHARED_LIBS})

    # Voice capture/playback. PUBLIC on the miniaudio side, so the feature-trimming defines
    # and the include directory reach anything that pulls in the voice client.
    target_link_libraries(FrameworkClient miniaudio)
    # The voice capture thread's MMCSS registration (voice/client/audio_thread_priority.cpp).
    target_link_libraries(FrameworkClient avrt)

    # FrameworkClient-specific includes (Windows graphics, hooking, external services)
    target_include_directories(FrameworkClient PRIVATE
        ${Framework_SOURCE_DIR}/vendors/imguizmo
        ${Framework_SOURCE_DIR}/vendors/steamworks/include
        ${Framework_SOURCE_DIR}/vendors/udis86
        ${Framework_SOURCE_DIR}/vendors/discord/src
    )

    link_shared_deps(FrameworkLoader)
    # winhttp + crypt32: Epic account auth (external/epic/auth.cpp) — OAuth over HTTPS + DPAPI.
    target_link_libraries(FrameworkLoader ${CLIENT_SHARED_LIBS} MafiaHubServices FrameworkLoaderData ntdll sfd winhttp crypt32)
    target_link_libraries(FrameworkLoaderData udis86 minhook::minhook)
    target_compile_definitions(FrameworkLoaderData PRIVATE _USE_MATH_DEFINES NOMINMAX)
    target_link_options(FrameworkLoaderData PUBLIC /EXPORT:CoreRT_SetupSEHHandler /EXPORT:GetThreadLocalStorage /EXPORT:CoreSetExceptionOverride /EXPORT:CoreRT_ForwardGameTlsCallbacks)

    # FrameworkLoader-specific includes
    target_include_directories(FrameworkLoader PRIVATE
        ${Framework_SOURCE_DIR}/vendors/ntdll
        ${Framework_SOURCE_DIR}/vendors/sfd
        ${Framework_SOURCE_DIR}/vendors/steamworks/include
        ${Framework_SOURCE_DIR}/vendors/udis86
    )

    # FrameworkLoaderData includes
    target_include_directories(FrameworkLoaderData PRIVATE
        ${Framework_SOURCE_DIR}/vendors/udis86
    )

    if(NOT CMAKE_CL_64)
        if(TARGET FrameworkServer)
            target_link_options(FrameworkServer PUBLIC "-SAFESEH:NO")
        endif()
    else()
        target_link_options(FrameworkClient PUBLIC "-SAFESEH:NO")
    endif()

    # CEF GUI integration (CEF target provides include dirs via INTERFACE)
    target_link_libraries(FrameworkClient CEF Microsoft::DirectXTK)

    # CEF subprocess executable
    # The renderer process must register the very same custom schemes as the
    # browser process, so it compiles the same registration unit.
    add_executable(cef_subprocess
        src/gui/cef/subprocess_main.cpp
        src/gui/cef/renderer_app.cpp
        src/gui/resources/scheme.cpp
    )
    target_link_libraries(cef_subprocess CEF)
    target_include_directories(cef_subprocess PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_compile_definitions(cef_subprocess PRIVATE _USE_MATH_DEFINES NOMINMAX)
    set_target_properties(cef_subprocess PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
        # Windowed subsystem (no black console window per CEF child) while keeping the int main() entry.
        LINK_FLAGS "/SUBSYSTEM:WINDOWS /ENTRY:mainCRTStartup"
    )
    # Every CEF child (renderer, GPU, utility) runs this exe. A 32-bit one without the flag gets 2 GB of
    # address space instead of 4: a heavy page's renderer then dies with Chromium's out-of-memory code and
    # CEF reloads the page from its first screen. 32-bit chrome.exe ships with it for the same reason.
    if(CMAKE_SIZEOF_VOID_P EQUAL 4)
        target_link_options(cef_subprocess PRIVATE /LARGEADDRESSAWARE)
    endif()
    # Shared by every project, so it carries the Framework's identity rather than a mod's
    fw_set_binary_identity(cef_subprocess PRODUCT "MafiaHub Framework" VERSION ${FW_VERSION} COMPANY "MafiaHub" DESCRIPTION "MafiaHub Framework Web Helper")
    if(TARGET CEFCopyDlls)
        add_dependencies(FrameworkClient CEFCopyDlls)
        add_dependencies(cef_subprocess CEFCopyDlls)
    endif()
    # clients need the subprocess exe at runtime; build it with every FrameworkClient consumer
    add_dependencies(FrameworkClient cef_subprocess)

    # Epic sign-in window, run by a launcher only when no stored sign-in refreshes, so launchers stay
    # CEF-free. It compiles auth.cpp itself rather than taking FrameworkLoader's PE-loader link setup.
    add_executable(epic_sign_in
        src/external/epic/sign_in_main.cpp
        src/external/epic/sign_in_view.cpp
        src/external/epic/auth.cpp
    )
    target_link_libraries(epic_sign_in CEF Framework winhttp crypt32)
    target_compile_definitions(epic_sign_in PRIVATE _USE_MATH_DEFINES NOMINMAX)
    set_target_properties(epic_sign_in PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
        LINK_FLAGS "/SUBSYSTEM:WINDOWS /ENTRY:mainCRTStartup"
    )
    fw_set_binary_identity(epic_sign_in PRODUCT "MafiaHub Framework" VERSION ${FW_VERSION} COMPANY "MafiaHub" DESCRIPTION "MafiaHub Framework Epic Sign-in")
    if(TARGET CEFCopyDlls)
        add_dependencies(epic_sign_in CEFCopyDlls)
    endif()
    # launchers spawn it from their own directory; build it with every FrameworkLoader consumer
    add_dependencies(FrameworkLoader epic_sign_in)

    # Ensure runtime DLLs are copied to bin directory for all client/server targets
    if(TARGET libnode_copy_dll)
        add_dependencies(FrameworkClient libnode_copy_dll)
        if(TARGET FrameworkServer)
            add_dependencies(FrameworkServer libnode_copy_dll)
        endif()
    endif()
    if(TARGET OpenSSLCopyStub)
        add_dependencies(FrameworkClient OpenSSLCopyStub)
        if(TARGET FrameworkServer)
            add_dependencies(FrameworkServer OpenSSLCopyStub)
        endif()
    endif()

    # Every server embeds libnode, and any resource it runs may require a native npm addon: those
    # look for Node's C API in the host executable (see cmake/NodeApiExports.cmake). Each
    # executable linking FrameworkServer exports it, forwarded to libnode.dll. The library builds
    # after the definition is written, so it exists by the time a server links.
    if(TARGET FrameworkServer AND TARGET libnode_node_api_def)
        add_dependencies(FrameworkServer libnode_node_api_def)
        # Read off a property so the exported SDK can point it at its installed copy.
        set_property(TARGET FrameworkServer PROPERTY FW_NODE_API_DEF "${LIBNODE_NODE_API_DEF}")
        target_link_options(FrameworkServer INTERFACE "/DEF:$<TARGET_PROPERTY:FrameworkServer,FW_NODE_API_DEF>")
        set_property(TARGET FrameworkServer APPEND PROPERTY INTERFACE_LINK_DEPENDS "$<BUILD_INTERFACE:${LIBNODE_NODE_API_DEF}>")
        install(FILES "${LIBNODE_NODE_API_DEF}" DESTINATION "${FW_SDK_SHARE_ARCH_DIR}")
    endif()

    # A server's tick thread is its main thread, and script runs there too, in that thread's own runtime. V8 lets a
    # script go 984 KB down its thread's stack, and the linker gives the main thread 1 MB: every executable linking
    # FrameworkServer reserves what the script threads are given instead (Utils::StackThread::kScriptStackBytes).
    # Reserved, not committed, and also what a thread created without a size reserves.
    if(TARGET FrameworkServer AND MSVC)
        target_link_options(FrameworkServer INTERFACE "/STACK:4194304")
    endif()
endif()

foreach(_fw_lib Framework FrameworkClient FrameworkServer FrameworkLoader FrameworkNodeEngine FrameworkV8Engine)
    if(TARGET ${_fw_lib})
        fw_apply_warnings(${_fw_lib})
    endif()
endforeach()
if(FW_UNITY_BUILD)
    foreach(_fw_lib Framework FrameworkServer)
        if(TARGET ${_fw_lib})
            set_target_properties(${_fw_lib} PROPERTIES UNITY_BUILD ON)
        endif()
    endforeach()
endif()

# A dedicated server has no browser, window or sound card.
if(TARGET FrameworkServer)
    fw_assert_not_linked(FrameworkServer FrameworkClient CEF imgui::imgui miniaudio DiscordSDK)
endif()

# ---------------------------------------------------------------------------
# Namespaced names, identical to the ones the installed SDK exports, so a project links
# Framework::Server whether the Framework is a subdirectory or a prebuilt archive.
# ---------------------------------------------------------------------------
set(_fw_sdk_targets Framework)
set_target_properties(Framework PROPERTIES EXPORT_NAME Framework)
add_library(Framework::Framework ALIAS Framework)
if(TARGET FrameworkServer)
    set_target_properties(FrameworkServer PROPERTIES EXPORT_NAME Server)
    add_library(Framework::Server ALIAS FrameworkServer)
    list(APPEND _fw_sdk_targets FrameworkServer)
endif()
if(TARGET FrameworkClient)
    set_target_properties(FrameworkClient PROPERTIES EXPORT_NAME Client)
    add_library(Framework::Client ALIAS FrameworkClient)
    set_target_properties(FrameworkLoader PROPERTIES EXPORT_NAME Loader)
    add_library(Framework::Loader ALIAS FrameworkLoader)
    set_target_properties(FrameworkLoaderData PROPERTIES EXPORT_NAME LoaderData)
    add_library(Framework::LoaderData ALIAS FrameworkLoaderData)
    list(APPEND _fw_sdk_targets FrameworkClient FrameworkLoader FrameworkLoaderData cef_subprocess epic_sign_in)
endif()

# ---------------------------------------------------------------------------
# SDK install rules (cmake/FrameworkInstall.cmake)
# ---------------------------------------------------------------------------
fw_sdk_install_targets(${_fw_sdk_targets})
# Headers keep their layout under include/framework; the services adapter's private sources and the
# download cache beside them are not headers a consumer sees.
install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/src/" DESTINATION "${FW_SDK_INCLUDE_DIR}/framework"
    FILES_MATCHING PATTERN "*.h" PATTERN "*.hpp" PATTERN "*.inl" PATTERN "*.ipp"
    PATTERN "services/src" EXCLUDE PATTERN "services/cache" EXCLUDE PATTERN "services/lib" EXCLUDE PATTERN "services/bin" EXCLUDE)
if(WIN32)
    install(FILES "${CMAKE_CURRENT_BINARY_DIR}/launcher.manifest" DESTINATION "${FW_SDK_SHARE_ARCH_DIR}")
    install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/src/launcher/game_reserve.cpp" DESTINATION "${FW_SDK_SHARE_DIR}")
endif()
