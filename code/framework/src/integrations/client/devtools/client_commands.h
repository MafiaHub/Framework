/*
 * MafiaHub source-available license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE.txt file in the source repository for information regarding licensing.
 */

#pragma once

namespace Framework::Devtools {
    class Registry;
} // namespace Framework::Devtools

namespace Framework::Networking {
    class NetworkClient;
} // namespace Framework::Networking

namespace Framework::Voice {
    class VoiceClient;
} // namespace Framework::Voice

namespace Framework::Integrations::Client {
    // net.status, voice.status: what a client knows of its connection and its voice. Both outlive the commands.
    void RegisterClientCommands(Framework::Devtools::Registry &registry, Framework::Networking::NetworkClient &network, Framework::Voice::VoiceClient &voice);
} // namespace Framework::Integrations::Client
