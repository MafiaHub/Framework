/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2022, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "alloc_counter.h"
#include "logging/logger.h"
#include "unit.h"

#include <cstdlib>
#include <new>

// Feeds FrameworkTests::AllocationScope. Every other form of new and delete defaults onto these two.
void *operator new(std::size_t size) {
    if (FrameworkTests::g_countAllocations) {
        ++FrameworkTests::g_allocations;
    }
    if (void *block = std::malloc(size == 0 ? 1 : size)) {
        return block;
    }
    throw std::bad_alloc();
}

void operator delete(void *block) noexcept {
    std::free(block);
}

void operator delete(void *block, std::size_t) noexcept {
    std::free(block);
}

/* TEST CATEGORIES */
#include "modules/asset_http_ut.h"
#include "modules/bitops_ut.h"
#include "modules/key_names_ut.h"
#include "modules/cef_runtime_files_ut.h"
#include "modules/client_package_ut.h"
#include "modules/connection_admission_ut.h"
#include "modules/account_key_ut.h"
#include "modules/connection_gate_ut.h"
#include "modules/entity_handle_ut.h"
#include "modules/entity_registry_ut.h"
#include "modules/fork_join_pool_ut.h"
#include "modules/gui_resources_ut.h"
#include "modules/input_state_ut.h"
#include "modules/nametag_ut.h"
#include "modules/network_packets_ut.h"
#include "modules/persistent_config_ut.h"
#include "modules/path_ut.h"
#include "modules/replication_threads_ut.h"
#include "modules/replication_ut.h"
#include "modules/resource_package_ut.h"
#include "modules/result_ut.h"
#include "modules/rpc_identifier_ut.h"
#include "modules/scripting_catalog_ut.h"
#include "modules/server_config_ut.h"
#include "modules/spsc_ring_ut.h"
#include "modules/state_bag_scripting_ut.h"
#include "modules/state_bag_ut.h"
#include "modules/state_machine_ut.h"
#include "modules/streamed_assets_ut.h"
#include "modules/string_utils_ut.h"
#include "modules/system_graphics_ut.h"
#include "modules/task_scheduler_ut.h"
#include "modules/text_label_ut.h"
#include "modules/thread_budget_ut.h"
#include "modules/token_bucket_ut.h"
#include "modules/tick_breakdown_ut.h"
#include "modules/logger_ut.h"
#include "modules/url_protocol_ut.h"
#include "modules/voice_activity_ut.h"
#include "modules/voice_mixer_ut.h"
#include "modules/voice_positions_ut.h"
#include "modules/voice_ptt_gate_ut.h"
#include "modules/voice_relay_delivery_ut.h"
#include "modules/voice_router_ut.h"
#include "modules/voice_stream_ut.h"
#include "modules/voice_classroom_ut.h"
#include "modules/voice_client_ut.h"
#include "modules/voice_capture_ut.h"
#include "modules/webserver_main_thread_ut.h"
#include "modules/world_lock_ut.h"
#include "modules/world_text_ut.h"
#include "modules/world_ut.h"

#ifdef _WIN32
#include "modules/d3d12_backend_ut.h"
#include "modules/d3d12_ui_compositor_ut.h"
#ifdef FW_IMGUI_DX12
#include "modules/dx12_textures_ut.h"
#endif
#include "modules/epic_manifest_ut.h"
#include "modules/world_text_layout_ut.h"
// The hooking layer, and so the pattern table, is Windows-only.
#include "modules/pattern_hints_ut.h"
#include "modules/pattern_table_ut.h"
#include "modules/physical_keys_ut.h"
#include "modules/polling_input_ut.h"
#include "modules/shared_copy_d3d12_ut.h"
#include "modules/view_texture_d3d12_ut.h"
#include "modules/window_input_ut.h"
#endif

// Scripting tests
#include "modules/engine_ut.h"
#include "modules/node_runtime_ut.h"
#include "modules/isolate_data_ut.h"
#include "modules/value_transfer_ut.h"
#include "modules/function_references_ut.h"
#include "modules/js_features_ut.h"
#include "modules/resource_manager_ut.h"
#include "modules/resource_isolation_ut.h"
#include "modules/resource_monitor_ut.h"
#include "modules/run_until_ut.h"
#include "modules/resource_ut.h"
#include "modules/time_ut.h"
#include "modules/timer_context_ut.h"
#include "modules/value_classes_ut.h"
// Starts and stops whole servers, which shuts the logger down with each: kept last.
#include "modules/packet_drain_ut.h"
#include "modules/devtools_ut.h"
#include "modules/client_inspection_ut.h"
#include "modules/server_threading_ut.h"
#include "modules/server_script_thread_ut.h"
#include "modules/server_packet_thread_ut.h"
#include "modules/server_inspection_ut.h"

int main() {
    UNIT_CREATE("FrameworkTests");

    Framework::Logging::GetInstance()->PauseLogging(true);

    UNIT_MODULE(asset_http);
    UNIT_MODULE(bitops);
    UNIT_MODULE(key_names);
    UNIT_MODULE(path);
    UNIT_MODULE(string_utils);
    UNIT_MODULE(system_graphics);
    UNIT_MODULE(world_text);
    UNIT_MODULE(text_label);
    UNIT_MODULE(tick_breakdown);
    UNIT_MODULE(logger);
    UNIT_MODULE(result);
    UNIT_MODULE(network_packets);
    UNIT_MODULE(replication_threads);
    UNIT_MODULE(replication);
    UNIT_MODULE(fork_join_pool);
    UNIT_MODULE(task_scheduler);
    UNIT_MODULE(thread_budget);
    UNIT_MODULE(token_bucket);
    UNIT_MODULE(webserver_main_thread);
    UNIT_MODULE(world_lock);
    UNIT_MODULE(world);
    UNIT_MODULE(client_package);
    UNIT_MODULE(input_state);
    UNIT_MODULE(entity_registry);
    UNIT_MODULE(state_bag);
    UNIT_MODULE(state_bag_scripting);
    UNIT_MODULE(scripting_catalog);
    UNIT_MODULE(rpc_identifier);
    UNIT_MODULE(state_machine);
    UNIT_MODULE(persistent_config);
    UNIT_MODULE(server_config);
    UNIT_MODULE(url_protocol);
    UNIT_MODULE(voice_router);
    UNIT_MODULE(voice_positions);
    UNIT_MODULE(spsc_ring);
    UNIT_MODULE(voice_mixer);
    UNIT_MODULE(voice_ptt_gate);
    UNIT_MODULE(voice_activity);
    UNIT_MODULE(voice_stream);
    UNIT_MODULE(voice_classroom);
    UNIT_MODULE(voice_client);
    UNIT_MODULE(voice_capture);
    UNIT_MODULE(voice_relay_delivery);
    UNIT_MODULE(gui_resources);
    UNIT_MODULE(resource_package);
    UNIT_MODULE(streamed_assets);
#ifdef _WIN32
    UNIT_MODULE(d3d12_backend);
    UNIT_MODULE(d3d12_ui_compositor);
    UNIT_MODULE(view_texture_d3d12);
    UNIT_MODULE(shared_copy_d3d12);
#ifdef FW_IMGUI_DX12
    UNIT_MODULE(dx12_textures);
#endif
    UNIT_MODULE(epic_manifest);
    UNIT_MODULE(world_text_layout);
    UNIT_MODULE(pattern_hints);
    UNIT_MODULE(pattern_table);
    UNIT_MODULE(physical_keys);
    UNIT_MODULE(window_input);
    UNIT_MODULE(polling_input);
#endif

    // Scripting tests
    UNIT_MODULE(engine);
    UNIT_MODULE(node_runtime);
    UNIT_MODULE(isolate_data);
    UNIT_MODULE(value_transfer);
    UNIT_MODULE(value_classes);
    UNIT_MODULE(function_references);
    UNIT_MODULE(resource);
    UNIT_MODULE(resource_manager);
    UNIT_MODULE(resource_lifecycle);
    UNIT_MODULE(resource_manager_callbacks);
    UNIT_MODULE(resource_isolation);
    UNIT_MODULE(resource_monitor);
    UNIT_MODULE(run_until);
    UNIT_MODULE(js_features);
    UNIT_MODULE(time_compare);
    UNIT_MODULE(timer_context);
    UNIT_MODULE(account_key);
    UNIT_MODULE(connection_gate);
    UNIT_MODULE(cef_runtime_files);
    UNIT_MODULE(connection_admission);
    UNIT_MODULE(nametag);
    UNIT_MODULE(entity_handle);
    UNIT_MODULE(devtools);
    UNIT_MODULE(client_inspection);
    UNIT_MODULE(packet_drain);
    UNIT_MODULE(server_threading);
    UNIT_MODULE(server_script_thread);
    UNIT_MODULE(server_packet_thread);
    UNIT_MODULE(server_inspection);

    return UNIT_RUN();
}
