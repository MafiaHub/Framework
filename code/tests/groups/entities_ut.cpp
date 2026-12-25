/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2022, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

// Replicated entities, what scripts see of them and of values, and the resources scripts run in and arrive with.
#include "unit.h"

#include "modules/connection_admission_ut.h"
#include "modules/connection_gate_ut.h"
#include "modules/entity_handle_ut.h"
#include "modules/js_features_ut.h"
#include "modules/network_packets_ut.h"
#include "modules/replication_ut.h"
#include "modules/resource_isolation_ut.h"
#include "modules/resource_manager_ut.h"
#include "modules/resource_monitor_ut.h"
#include "modules/resource_package_ut.h"
#include "modules/run_until_ut.h"
#include "modules/script_limits_ut.h"
#include "modules/state_bag_scripting_ut.h"
#include "modules/text_label_ut.h"
#include "modules/value_classes_ut.h"
#include "modules/value_transfer_ut.h"

UNIT_GROUP(entities) {
    UNIT_MODULE(entity_handle);
    UNIT_MODULE(text_label);
    UNIT_MODULE(state_bag_scripting);
    UNIT_MODULE(resource_package);
    UNIT_MODULE(connection_gate);
    UNIT_MODULE(value_classes);
    UNIT_MODULE(value_transfer);
    UNIT_MODULE(resource_manager);
    UNIT_MODULE(resource_lifecycle);
    UNIT_MODULE(resource_manager_callbacks);
    UNIT_MODULE(resource_isolation);
    UNIT_MODULE(resource_monitor);
    UNIT_MODULE(script_limits);
    UNIT_MODULE(run_until);
    UNIT_MODULE(js_features);
    UNIT_MODULE(connection_admission);
    UNIT_MODULE(network_packets);
    UNIT_MODULE(replication);
}
