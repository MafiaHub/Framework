/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2022, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

// What exists on Windows only: Direct3D, input, the hooking layer.
#include "unit.h"

#include "modules/d3d12_backend_ut.h"
#include "modules/d3d12_ui_compositor_ut.h"
#ifdef FW_IMGUI_DX12
#include "modules/dx12_textures_ut.h"
#endif
#include "modules/epic_manifest_ut.h"
#include "modules/media_prompt_ut.h"
#include "modules/world_text_layout_ut.h"
// The hooking layer, and so the pattern table, is Windows-only.
#include "modules/pattern_hints_ut.h"
#include "modules/pattern_table_ut.h"
#include "modules/physical_keys_ut.h"
#include "modules/polling_input_ut.h"
#include "modules/shared_copy_d3d12_ut.h"
#include "modules/view_texture_d3d12_ut.h"
#include "modules/window_input_ut.h"

UNIT_GROUP(windows) {
    UNIT_MODULE(d3d12_backend);
    UNIT_MODULE(d3d12_ui_compositor);
    UNIT_MODULE(view_texture_d3d12);
    UNIT_MODULE(shared_copy_d3d12);
#ifdef FW_IMGUI_DX12
    UNIT_MODULE(dx12_textures);
#endif
    UNIT_MODULE(epic_manifest);
    UNIT_MODULE(media_prompt);
    UNIT_MODULE(world_text_layout);
    UNIT_MODULE(pattern_hints);
    UNIT_MODULE(pattern_table);
    UNIT_MODULE(physical_keys);
    UNIT_MODULE(window_input);
    UNIT_MODULE(polling_input);
}
