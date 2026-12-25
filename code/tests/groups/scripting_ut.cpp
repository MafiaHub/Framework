/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2022, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

// The scripting engine, its runtimes and resources.
#include "unit.h"

#include "modules/engine_ut.h"
#include "modules/function_references_ut.h"
#include "modules/isolate_data_ut.h"
#include "modules/js_features_ut.h"
#include "modules/node_runtime_ut.h"
#include "modules/resource_ut.h"
#include "modules/scripting_catalog_ut.h"
#include "modules/time_ut.h"
#include "modules/timer_context_ut.h"

UNIT_GROUP(scripting) {
    UNIT_MODULE(engine);
    UNIT_MODULE(node_runtime);
    UNIT_MODULE(isolate_data);
    UNIT_MODULE(function_references);
    UNIT_MODULE(resource);
    UNIT_MODULE(js_features);
    UNIT_MODULE(time_compare);
    UNIT_MODULE(timer_context);
    UNIT_MODULE(scripting_catalog);
}
