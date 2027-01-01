# The GUI resource units under test are free of any CEF dependency on purpose,
# so they compile straight into the test binary rather than pulling in
# FrameworkClient and a browser.
add_executable(FrameworkTests
        framework_ut.cpp
        groups/core_ut.cpp
        groups/entities_ut.cpp
        groups/networking_ut.cpp
        groups/scripting_ut.cpp
        groups/servers_ut.cpp
        groups/voice_ut.cpp
        ../framework/src/voice/client/mixer.cpp
        ../framework/src/voice/client/microphone_leveller.cpp
        ../framework/src/voice/client/voice_streams.cpp
        ../framework/src/voice/client/spatial_mix.cpp
        ../framework/src/voice/client/voice_transport.cpp
        # The voice client itself, on devices of the test's own (voice_test_devices.cpp) in place of
        # audio_device.cpp and miniaudio: no microphone, and a sound card that is a thread.
        ../framework/src/voice/client/voice_client.cpp
        ../framework/src/voice/client/frame_signal.cpp
        ../framework/src/voice/client/audio_thread_priority.cpp
        ../framework/src/voice/client/noise_suppressor.cpp
        voice_test_devices.cpp
        ../framework/src/gui/resources/resource_path.cpp
        ../framework/src/gui/resources/mime.cpp
        ../framework/src/gui/resources/resource_stream.cpp
        ../framework/src/gui/resources/directory_provider.cpp
        ../framework/src/gui/resources/memory_provider.cpp
        ../framework/src/gui/media_access.cpp
        # Free of CEF and of Integrations::Client::Instance, so the package mounter is testable
        # without linking FrameworkClient.
        ../framework/src/integrations/client/resource_packages.cpp
        # Plain HTTP and hashing, so the asset download is testable against the server's file route.
        ../framework/src/integrations/client/asset_downloader.cpp
        # The transport half of the client, for the admission handshake over loopback. It needs
        # nothing of FrameworkClient beyond itself.
        ../framework/src/networking/network_client.cpp
        ../framework/src/integrations/client/devtools/client_commands.cpp
        ../framework/src/integrations/client/devtools/simulated_speech.cpp
        # Key name <-> code table; its Windows layout lookups sit behind _WIN32.
        ../framework/src/utils/key_names.cpp)

# The pattern table, the base-relocation helpers and the Epic manifest scan live in
# FrameworkClient/FrameworkLoader, neither of which the tests link. Compile them and the
# standalone D3D12 backend, compositor and view textures directly; their regressions use WARP without a game or browser.
if(WIN32)
    target_sources(FrameworkTests PRIVATE
        groups/windows_ut.cpp
        ../framework/src/utils/hooking/pattern_table.cpp
        ../framework/src/utils/hooking/hooking_patterns.cpp
        ../framework/src/utils/hooking/hooking.cpp
        ../framework/src/graphics/backend/d3d12.cpp
        ../framework/src/graphics/backend/d3d12_ui_compositor.cpp
        ../framework/src/gui/backend/shared_copy_d3d12.cpp
        ../framework/src/gui/backend/view_texture_d3d12.cpp
        ../framework/src/external/imgui/dx12_textures.cpp
        ../framework/src/integrations/client/ui/media_prompt.cpp
        ../framework/src/external/epic/manifest.cpp)
    target_link_libraries(FrameworkTests d3d12 dxgi d3dcompiler imgui::imgui avrt)
    # As for FrameworkClient: imgui's D3D12 backend is x64-only.
    if(NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
        target_compile_definitions(FrameworkTests PRIVATE FW_IMGUI_DX12)
    endif()

    add_executable(FrameworkSentryTests sentry_ut.cpp)
    target_include_directories(FrameworkSentryTests PRIVATE ../framework/src)
    target_link_libraries(FrameworkSentryTests PRIVATE Framework)
    add_custom_target(RunFrameworkSentryTests
        COMMAND $<TARGET_FILE:FrameworkSentryTests>
        WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
        DEPENDS FrameworkSentryTests)
endif()

target_include_directories(FrameworkTests PRIVATE . ../framework/src)
target_link_libraries(FrameworkTests Framework FrameworkServer libnode)
target_link_libraries(FrameworkTests SpeexDSP::SpeexDSP MafiaNet::opus MafiaNet::rnnoise)

# What tools/fwdev-mcp's end-to-end test runs (docs/devtools.md).
add_executable(FrameworkDevtoolsHost devtools_host.cpp)
target_include_directories(FrameworkDevtoolsHost PRIVATE ../framework/src)
target_link_libraries(FrameworkDevtoolsHost Framework FrameworkServer libnode)

# Not a test: what a server tick's replication costs as players gather (see the file). Build it in
# RelWithDebInfo or Release.
# The client transport is compiled in, as for FrameworkTests, so the bench links without
# FrameworkClient (which is not built on every platform).
add_executable(FrameworkReplicationBench bench/replication_bench.cpp ../framework/src/networking/network_client.cpp)
target_include_directories(FrameworkReplicationBench PRIVATE ../framework/src)
target_link_libraries(FrameworkReplicationBench Framework FrameworkServer libnode)

# Not a test: what a crowd that all talks at once costs a server, and does to its replication (see the
# file). Build it in RelWithDebInfo or Release. It runs its players as processes of their own (popen).
if(NOT WIN32)
    add_executable(FrameworkVoiceCrowdBench bench/voice_crowd_bench.cpp
        ../framework/src/networking/network_client.cpp)
    target_include_directories(FrameworkVoiceCrowdBench PRIVATE ../framework/src)
    target_link_libraries(FrameworkVoiceCrowdBench Framework FrameworkServer libnode)
endif()

# Not a test: what copying a value between two resources costs (see the file). Build it in
# RelWithDebInfo or Release.
add_executable(FrameworkValueTransferBench bench/value_transfer_bench.cpp)
target_include_directories(FrameworkValueTransferBench PRIVATE ../framework/src)
target_link_libraries(FrameworkValueTransferBench Framework FrameworkServer libnode)
target_compile_definitions(FrameworkValueTransferBench PRIVATE NODE_WANT_INTERNALS=1)

# Not a test: what the scripting layer's hot paths cost, from starting a runtime to wrapping an entity
# (see the file). Build it in RelWithDebInfo or Release.
add_executable(FrameworkScriptingBench bench/scripting_bench.cpp)
target_include_directories(FrameworkScriptingBench PRIVATE ../framework/src)
target_link_libraries(FrameworkScriptingBench Framework FrameworkServer libnode)
target_compile_definitions(FrameworkScriptingBench PRIVATE NODE_WANT_INTERNALS=1 FW_SCRIPTING_BENCH_RESOURCES="${CMAKE_CURRENT_BINARY_DIR}/scripting_bench_resources")

# Not a test: what a log call costs its caller while the outputs keep up, fall behind and stall (see the
# file). Build it in RelWithDebInfo or Release.
add_executable(FrameworkLoggingBench bench/logging_bench.cpp)
target_include_directories(FrameworkLoggingBench PRIVATE ../framework/src)
target_link_libraries(FrameworkLoggingBench Framework)


# Tests use Node.js APIs through the scripting engine
target_compile_definitions(FrameworkTests PRIVATE NODE_WANT_INTERNALS=1)
# Opens ReplicationManager to replication_test_world.h's TestAccess, for these two targets alone.
target_compile_definitions(FrameworkTests PRIVATE FW_TESTING=1)
target_compile_definitions(FrameworkReplicationBench PRIVATE FW_TESTING=1)

# One ctest test per module of a test binary, found when ctest runs (ctest_discover.cmake).
enable_testing()
function(fw_discover_unit_tests target)
    cmake_parse_arguments(PARSE_ARGV 1 ARG "" "LONG" "")
    set(_script "${CMAKE_CURRENT_BINARY_DIR}/${target}-ctest")
    file(GENERATE OUTPUT "${_script}-$<CONFIG>.cmake" CONTENT "set(FW_TEST_BINARY [[$<TARGET_FILE:${target}>]])
set(FW_TEST_SUITE ${target})
set(FW_TEST_SCRATCH [[${CMAKE_CURRENT_BINARY_DIR}/scratch/${target}]])
set(FW_TEST_LONG [[${ARG_LONG}]])
include([[${CMAKE_CURRENT_SOURCE_DIR}/ctest_discover.cmake]])
")
    # ctest names the configuration only for a multi-configuration build, or when given -C.
    file(WRITE "${_script}.cmake" "if(CTEST_CONFIGURATION_TYPE)
    include(\"${_script}-\${CTEST_CONFIGURATION_TYPE}.cmake\")
else()
    include(\"${_script}-${CMAKE_BUILD_TYPE}.cmake\")
endif()
")
    set_property(DIRECTORY APPEND PROPERTY TEST_INCLUDE_FILES "${_script}.cmake")
endfunction()

fw_discover_unit_tests(FrameworkTests LONG "^(server_packet_thread|server_script_thread|asset_http|voice_relay_delivery|server_inspection)$")
fw_discover_unit_tests(FrameworkClientScriptingTests)
set_property(DIRECTORY APPEND PROPERTY TEST_INCLUDE_FILES "${CMAKE_CURRENT_SOURCE_DIR}/ctest_require_modules.cmake")
add_test(NAME download_cef
    COMMAND ${CMAKE_COMMAND} "-DSCRATCH=${CMAKE_CURRENT_BINARY_DIR}/download-cef-ut" -P "${CMAKE_CURRENT_SOURCE_DIR}/download_cef_ut.cmake")

# How many modules run side by side. Most of their time is spent waiting on a socket or a timer.
cmake_host_system_information(RESULT _fw_cores QUERY NUMBER_OF_LOGICAL_CORES)
set(FW_TEST_JOBS "${_fw_cores}" CACHE STRING "Test modules RunFrameworkTests runs side by side")
add_custom_target(RunFrameworkTests
        COMMAND ${CMAKE_CTEST_COMMAND} --test-dir "${CMAKE_CURRENT_BINARY_DIR}" -C $<CONFIG> --parallel ${FW_TEST_JOBS} --output-on-failure --no-tests=error
        DEPENDS FrameworkTests FrameworkClientScriptingTests
        USES_TERMINAL VERBATIM)
if(WIN32)
    add_dependencies(RunFrameworkTests RunFrameworkSentryTests)
endif()

# NodeEngine and V8Engine each initialize V8's process-wide platform, so exercise
# the client runtime in its own process.
add_executable(FrameworkClientScriptingTests client_scripting_ut.cpp
    # Fonts.register's checks, without the atlas it hands families to.
    ../framework/src/integrations/client/scripting/builtins/fonts.cpp
    ../framework/src/integrations/client/scripting/builtins/frames.cpp
    # The transport half of the client, as for FrameworkTests: a client's world to wrap entities from.
    ../framework/src/networking/network_client.cpp
    # The Voice builtin, and the voice client it sets, on the test's devices as for FrameworkTests.
    ../framework/src/integrations/client/scripting/builtins/voice.cpp
    ../framework/src/voice/client/audio_thread_priority.cpp
    ../framework/src/voice/client/frame_signal.cpp
    ../framework/src/voice/client/mixer.cpp
    ../framework/src/voice/client/microphone_leveller.cpp
    ../framework/src/voice/client/noise_suppressor.cpp
    ../framework/src/voice/client/spatial_mix.cpp
    ../framework/src/voice/client/voice_client.cpp
    ../framework/src/voice/client/voice_streams.cpp
    ../framework/src/voice/client/voice_transport.cpp
    voice_test_devices.cpp
    ../framework/src/utils/key_names.cpp)
target_include_directories(FrameworkClientScriptingTests PRIVATE . ../framework/src)
if(WIN32)
    # Key.bind dispatch, without linking the rest of FrameworkClient.
    target_sources(FrameworkClientScriptingTests PRIVATE
        ../framework/src/integrations/client/scripting/builtins/keybinds.cpp)
    target_link_libraries(FrameworkClientScriptingTests avrt)
endif()
target_link_libraries(FrameworkClientScriptingTests Framework FrameworkServer libnode)
target_link_libraries(FrameworkClientScriptingTests SpeexDSP::SpeexDSP MafiaNet::opus MafiaNet::rnnoise)

# The SDK smoke test: install this build into a prefix, then configure and build a consumer project
# against that prefix alone (code/tests/sdk-consumer), the way a mod does through
# cmake/FrameworkBootstrap.cmake. The vcpkg checkout is shared so the consumer's manifest install
# comes out of the same binary cache.
set(_fw_sdk_prefix "${CMAKE_BINARY_DIR}/sdk")
set(_fw_sdk_consumer "${CMAKE_BINARY_DIR}/sdk-consumer")
set(_fw_sdk_consumer_args
    -G "${CMAKE_GENERATOR}"
    "-DCMAKE_BUILD_TYPE=$<CONFIG>"
    "-DCMAKE_MAKE_PROGRAM=${CMAKE_MAKE_PROGRAM}"
    "-DCMAKE_C_COMPILER=${CMAKE_C_COMPILER}"
    "-DCMAKE_CXX_COMPILER=${CMAKE_CXX_COMPILER}"
    "-DFW_SDK_ROOT=${_fw_sdk_prefix}"
    "-DFW_VCPKG_ROOT=${FW_VCPKG_ROOT_RESOLVED}")
if(CMAKE_PROJECT_INCLUDE_BEFORE)
    list(APPEND _fw_sdk_consumer_args "-DCMAKE_PROJECT_INCLUDE_BEFORE=${CMAKE_PROJECT_INCLUDE_BEFORE}")
endif()
add_custom_target(FrameworkSdkSmoke
    COMMAND ${CMAKE_COMMAND} -E rm -rf "${_fw_sdk_prefix}"
    COMMAND ${CMAKE_COMMAND} --install "${CMAKE_BINARY_DIR}" --prefix "${_fw_sdk_prefix}" --config $<CONFIG>
    COMMAND ${CMAKE_COMMAND} -S "${CMAKE_CURRENT_SOURCE_DIR}/sdk-consumer" -B "${_fw_sdk_consumer}" ${_fw_sdk_consumer_args}
    COMMAND ${CMAKE_COMMAND} --build "${_fw_sdk_consumer}" --config $<CONFIG>
    COMMENT "Installing the SDK to ${_fw_sdk_prefix} and building code/tests/sdk-consumer against it"
    VERBATIM USES_TERMINAL)
# Every exported target must exist before the install runs, including vendors nothing on this
# platform links (libsig without a server, for instance).
get_property(_fw_sdk_smoke_deps GLOBAL PROPERTY FW_SDK_EXPORTED_TARGETS)
list(APPEND _fw_sdk_smoke_deps TracyClient)
if(TARGET libnode_node_api_def)
    list(APPEND _fw_sdk_smoke_deps libnode_node_api_def)
endif()
add_dependencies(FrameworkSdkSmoke ${_fw_sdk_smoke_deps})

# Native input primitives can be tested without building or launching clients.
add_executable(FrameworkInputTests input_ut.cpp)
target_include_directories(FrameworkInputTests PRIVATE . ../framework/src)
if(WIN32)
    target_link_libraries(FrameworkInputTests PRIVATE user32)
endif()
add_custom_target(RunFrameworkInputTests
    COMMAND $<TARGET_FILE:FrameworkInputTests>
    DEPENDS FrameworkInputTests)
