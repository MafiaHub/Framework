/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2022, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

// Voice, without the client: that one is with the servers, whose inspection tests use its rig.
#include "unit.h"

#include "modules/voice_activity_ut.h"
#include "modules/voice_capture_ut.h"
#include "modules/voice_classroom_ut.h"
#include "modules/voice_mixer_ut.h"
#include "modules/voice_positions_ut.h"
#include "modules/voice_ptt_gate_ut.h"
#include "modules/voice_relay_delivery_ut.h"
#include "modules/voice_router_ut.h"
#include "modules/voice_stream_ut.h"

UNIT_GROUP(voice) {
    UNIT_MODULE(voice_router);
    UNIT_MODULE(voice_positions);
    UNIT_MODULE(voice_mixer);
    UNIT_MODULE(voice_ptt_gate);
    UNIT_MODULE(voice_activity);
    UNIT_MODULE(voice_stream);
    UNIT_MODULE(voice_classroom);
    UNIT_MODULE(voice_capture);
    UNIT_MODULE(voice_relay_delivery);
}
