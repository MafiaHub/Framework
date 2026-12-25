/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2022, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

// The transport, the replicated world, server settings, and the HTTP downloads. Replication itself is with the entities,
// which use its rig.
#include "unit.h"

#include "modules/account_key_ut.h"
#include "modules/asset_http_ut.h"
#include "modules/client_package_ut.h"
#include "modules/entity_registry_ut.h"
#include "modules/replication_threads_ut.h"
#include "modules/rpc_identifier_ut.h"
#include "modules/server_config_ut.h"
#include "modules/state_bag_ut.h"
#include "modules/webserver_main_thread_ut.h"
#include "modules/world_ut.h"
#include "modules/world_lock_ut.h"

UNIT_GROUP(networking) {
    UNIT_MODULE(asset_http);
    UNIT_MODULE(client_package);
    UNIT_MODULE(replication_threads);
    UNIT_MODULE(webserver_main_thread);
    UNIT_MODULE(world_lock);
    UNIT_MODULE(world);
    UNIT_MODULE(entity_registry);
    UNIT_MODULE(state_bag);
    UNIT_MODULE(rpc_identifier);
    UNIT_MODULE(server_config);
    UNIT_MODULE(account_key);
}
