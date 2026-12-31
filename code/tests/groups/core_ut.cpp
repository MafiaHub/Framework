/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2022, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

// The utilities, and what of the GUI and the client needs no engine.
#include "unit.h"

#include "modules/bitops_ut.h"
#include "modules/cef_runtime_files_ut.h"
#include "modules/fork_join_pool_ut.h"
#include "modules/gui_resources_ut.h"
#include "modules/input_state_ut.h"
#include "modules/key_names_ut.h"
#include "modules/logger_ut.h"
#include "modules/media_access_ut.h"
#include "modules/nametag_ut.h"
#include "modules/path_ut.h"
#include "modules/persistent_config_ut.h"
#include "modules/result_ut.h"
#include "modules/spsc_ring_ut.h"
#include "modules/state_machine_ut.h"
#include "modules/streamed_assets_ut.h"
#include "modules/string_utils_ut.h"
#include "modules/system_graphics_ut.h"
#include "modules/task_scheduler_ut.h"
#include "modules/thread_budget_ut.h"
#include "modules/tick_breakdown_ut.h"
#include "modules/token_bucket_ut.h"
#include "modules/url_protocol_ut.h"
#include "modules/world_text_ut.h"

UNIT_GROUP(core) {
    UNIT_MODULE(bitops);
    UNIT_MODULE(key_names);
    UNIT_MODULE(path);
    UNIT_MODULE(string_utils);
    UNIT_MODULE(system_graphics);
    UNIT_MODULE(world_text);
    UNIT_MODULE(tick_breakdown);
    UNIT_MODULE(logger);
    UNIT_MODULE(result);
    UNIT_MODULE(fork_join_pool);
    UNIT_MODULE(task_scheduler);
    UNIT_MODULE(thread_budget);
    UNIT_MODULE(token_bucket);
    UNIT_MODULE(input_state);
    UNIT_MODULE(state_machine);
    UNIT_MODULE(persistent_config);
    UNIT_MODULE(url_protocol);
    UNIT_MODULE(spsc_ring);
    UNIT_MODULE(gui_resources);
    UNIT_MODULE(media_access);
    UNIT_MODULE(cef_runtime_files);
    UNIT_MODULE(streamed_assets);
    UNIT_MODULE(nametag);
}
