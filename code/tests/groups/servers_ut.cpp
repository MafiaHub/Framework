/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2022, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

// Whole servers and clients, the devtools that look inside them, and the voice modules that share the clients' rigs.
#include "unit.h"

#include "modules/client_inspection_ut.h"
#include "modules/devtools_ut.h"
#include "modules/packet_drain_ut.h"
#include "modules/server_inspection_ut.h"
#include "modules/server_packet_thread_ut.h"
#include "modules/server_script_thread_ut.h"
#include "modules/server_threading_ut.h"
#include "modules/voice_capture_ut.h"
#include "modules/voice_classroom_ut.h"
#include "modules/voice_client_ut.h"
#include "modules/voice_crowd_ut.h"
#include "modules/voice_stream_ut.h"

UNIT_GROUP(servers) {
    UNIT_MODULE(devtools);
    UNIT_MODULE(voice_client);
    UNIT_MODULE(client_inspection);
    UNIT_MODULE(packet_drain);
    UNIT_MODULE(server_threading);
    UNIT_MODULE(server_script_thread);
    UNIT_MODULE(server_packet_thread);
    UNIT_MODULE(server_inspection);
    UNIT_MODULE(voice_stream);
    UNIT_MODULE(voice_classroom);
    UNIT_MODULE(voice_crowd);
    UNIT_MODULE(voice_capture);
}
