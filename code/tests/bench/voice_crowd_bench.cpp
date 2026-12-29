/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

// What a crowd that all talks at once costs a server, and what it does to everyone's replication.
//
// The server is this process, alone: the real NetworkServer, replication and VoiceServer, ticking at 60Hz
// with every player's avatar moving. The players are real NetworkClients in processes of their own, so the
// CPU time reported is the server's. They stand in a square formation, one every `spacing` units, and each
// sends a voice frame every 20ms. Two spans are measured: everyone silent, then everyone talking.
//
//  - lag: how old an avatar's position is when a client applies it (both read the same clock);
//  - cpu: cores' worth of CPU time the server process used, and its busiest thread's, which when it nears
//    1.00 is RakPeer's network thread with no time left for anything else;
//  - out, datagrams: what the server sent, headers included;
//  - voice: what one client is sent, how much of the talkers around it that covers, and how late.
//
// Loopback has no uplink to fill. `kbps` caps each connection at that rate, as a server whose own uplink is
// shared by all of them would be. `crowds` 0 relays everyone one by one, however many talk.
//
//   FrameworkVoiceCrowdBench [players=200] [spacing=1.0] [kbps=0] [talkers=players] [crowds=1]
//   FrameworkVoiceCrowdBench --mixer [talkers=200] [groups=56]
//
// The second measures the mixer alone, by how many threads share the work: what one frame of 20ms takes.

#include "logging/logger.h"
#include "networking/network_client.h"
#include "networking/network_server.h"
#include "networking/replication/client_entities.h"
#include "networking/replication/components.h"
#include "networking/replication/entity_registry.h"
#include "networking/replication/replication_manager.h"
#include "networking/replication/world.h"
#include "voice/server/crowd_mixer.h"
#include "voice/server/voice_server.h"
#include "voice/voice_config.h"
#include "voice/voice_uplink.h"

#include <mafianet/message_identifiers.h>
#include <mafianet/plugin_interface2.h>
#include <mafianet/statistics.h>
#include <mafianet/voice.h>

#include <sys/resource.h>
#include <unistd.h>
#ifdef __APPLE__
#include <mach/mach.h>
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace {
    struct Human final {
        static constexpr const char *kTypeName = "Bench::Human";
    };

    constexpr int kClientsPerProcess = 25;
    constexpr int64_t kSettleMs      = 2000;
    constexpr int64_t kSpanMs        = 6000;
    constexpr int kSpans             = 2; // silent, talking

    // Milliseconds on the clock every process of this machine reads.
    int64_t NowUs() {
        return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    }

    double Percentile(std::vector<float> &samples, double p) {
        if (samples.empty()) {
            return 0.0;
        }
        const size_t at = std::min(samples.size() - 1, static_cast<size_t>(p * static_cast<double>(samples.size())));
        std::nth_element(samples.begin(), samples.begin() + static_cast<std::ptrdiff_t>(at), samples.end());
        return samples[at];
    }

    // ------------------------------------------------------------------ players

    // The voice a player is sent, on RakPeer's network thread.
    class Ear final: public MafiaNet::PluginInterface2 {
      public:
        std::atomic<bool> measuring {false};
        int64_t baseUs = 0;
        uint64_t bytes = 0, packets = 0, voices = 0;
        // Talker or crowd -> frames of theirs that came.
        std::unordered_map<uint64_t, uint32_t> heard;
        std::vector<float> ageMs;

        MafiaNet::PluginReceiveResult OnReceiveNetworkThread(MafiaNet::Packet *packet) override {
            if (packet->length < 2 || packet->data[0] != ID_RAKVOICE_RELAY_DATA) {
                return MafiaNet::RR_CONTINUE_PROCESSING;
            }
            if (!measuring.load(std::memory_order_acquire)) {
                return MafiaNet::RR_STOP_PROCESSING_AND_DEALLOCATE;
            }
            packets++;
            bytes += packet->length;
            if (packet->data[1] == MafiaNet::RAKVOICE_RELAY_BATCH_VERSION) {
                uint32_t offset = MafiaNet::RAKVOICE_RELAY_BATCH_HEADER_SIZE;
                while (offset + sizeof(uint16_t) <= packet->length) {
                    uint16_t length = 0;
                    std::memcpy(&length, packet->data + offset, sizeof(length));
                    offset += sizeof(length);
                    Take(packet->data + offset, std::min<uint32_t>(length, packet->length - offset));
                    offset += length;
                }
            }
            else {
                Take(packet->data, packet->length);
            }
            return MafiaNet::RR_STOP_PROCESSING_AND_DEALLOCATE;
        }

      private:
        void Take(const unsigned char *frame, uint32_t length) {
            if (length <= MafiaNet::RAKVOICE_RELAY_HEADER_SIZE || frame[1] != MafiaNet::RAKVOICE_RELAY_FORMAT_VERSION) {
                return;
            }
            uint64_t origin   = 0;
            uint16_t sequence = 0;
            std::memcpy(&origin, frame + MafiaNet::RAKVOICE_RELAY_OFFSET_ORIGIN, sizeof(origin));
            std::memcpy(&sequence, frame + MafiaNet::RAKVOICE_RELAY_OFFSET_SEQUENCE, sizeof(sequence));
            voices++;
            heard[origin]++;
            if (voices % 16 == 0) {
                ageMs.push_back(static_cast<float>(NowUs() - baseUs) / 1000.0f - static_cast<float>(sequence) * 20.0f);
            }
        }
    };

    std::vector<std::vector<uint8_t>> EncodeSpeech() {
        Framework::Voice::VoiceUplink uplink;
        std::vector<std::vector<uint8_t>> packets;
        std::array<int16_t, Framework::Voice::kFrameSamples> pcm {};
        for (int frame = 0; frame < 250; frame++) {
            for (uint32_t i = 0; i < Framework::Voice::kFrameSamples; i++) {
                const double t = (static_cast<double>(frame) * Framework::Voice::kFrameSamples + i) / Framework::Voice::kSampleRate;
                const double s = std::sin(1131.0 * t) + 0.5 * std::sin(2262.0 * t) + 0.3 * std::sin(7917.0 * t);
                pcm[i]         = static_cast<int16_t>(6000.0 * (0.6 + 0.4 * std::sin(18.8 * t)) * s);
            }
            const auto packet = uplink.Encode(pcm.data());
            if (!packet.empty()) {
                packets.emplace_back(packet.begin(), packet.end());
            }
        }
        return packets;
    }

    // --players <port> <count> <talkers> <base us> <report file>
    int RunPlayers(char **args) {
        const int port         = std::atoi(args[0]);
        const int count        = std::atoi(args[1]);
        const int talkers      = std::atoi(args[2]);
        const int64_t baseUs   = std::atoll(args[3]);
        const std::string path = args[4];

        std::vector<std::unique_ptr<Framework::Networking::NetworkClient>> clients;
        std::vector<std::unique_ptr<Ear>> ears;
        for (int i = 0; i < count; i++) {
            clients.push_back(std::make_unique<Framework::Networking::NetworkClient>("127.0.0.1"));
            clients.back()->SetBuildToken(Framework::Networking::NetworkPeer::kBuildVerificationDisabledToken);
            if (!clients.back()->Connect("127.0.0.1", port, "", "")) {
                return 1;
            }
            ears.push_back(std::make_unique<Ear>());
            ears.back()->baseUs = baseUs;
            clients.back()->GetPeer()->AttachPlugin(ears.back().get());
        }

        // The server writes when each span starts, once everyone is in.
        int64_t startUs = 0;
        std::thread([&startUs] {
            long long at = 0;
            if (std::scanf("%lld", &at) == 1) {
                std::atomic_ref<int64_t>(startUs).store(at);
            }
        }).detach();

        std::atomic<bool> stop {false};
        std::thread mouths([&] {
            const auto speech = EncodeSpeech();
            uint16_t last     = 0;
            while (!stop) {
                const int64_t start = std::atomic_ref<int64_t>(startUs).load();
                const auto sequence = static_cast<uint16_t>((NowUs() - baseUs) / 20000);
                if (start == 0 || NowUs() < start + (kSettleMs + kSpanMs) * 1000 || sequence == last) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    continue;
                }
                last = sequence;
                for (int i = 0; i < std::min(count, talkers); i++) {
                    MafiaNet::RakPeerInterface *peer = clients[static_cast<size_t>(i)]->GetPeer();
                    const auto &payload              = speech[(sequence + static_cast<size_t>(i) * 7) % speech.size()];
                    std::vector<char> frame(MafiaNet::RAKVOICE_RELAY_HEADER_SIZE + payload.size());
                    const uint64_t self                             = peer->GetMyGUID().g;
                    frame[0]                                        = static_cast<char>(ID_RAKVOICE_RELAY_DATA);
                    frame[MafiaNet::RAKVOICE_RELAY_OFFSET_VERSION]  = MafiaNet::RAKVOICE_RELAY_FORMAT_VERSION;
                    std::memcpy(frame.data() + MafiaNet::RAKVOICE_RELAY_OFFSET_ORIGIN, &self, sizeof(self));
                    std::memcpy(frame.data() + MafiaNet::RAKVOICE_RELAY_OFFSET_SEQUENCE, &sequence, sizeof(sequence));
                    std::memcpy(frame.data() + MafiaNet::RAKVOICE_RELAY_HEADER_SIZE, payload.data(), payload.size());
                    MafiaNet::DatagramSendOptions options;
                    options.priority    = MafiaNet::Priority::Immediate;
                    options.reliability = MafiaNet::Reliability::Unreliable;
                    options.lifetimeMs  = Framework::Voice::kFrameLifetimeMs;
                    peer->SendDatagram(frame.data(), static_cast<int>(frame.size()), options, peer->GetGUIDFromIndex(0));
                }
            }
        });

        std::ofstream report(path);
        // Each avatar's last stamp as each client saw it: a new one is a position that just arrived.
        std::vector<std::unordered_map<uint64_t, float>> stamps(clients.size());
        std::array<std::vector<float>, kSpans> lag;
        const int64_t giveUpUs = NowUs() + 90'000'000;
        while (NowUs() < giveUpUs) {
            const int64_t start = std::atomic_ref<int64_t>(startUs).load();
            const int64_t inMs  = start == 0 ? -1 : (NowUs() - start) / 1000;
            const int span      = inMs < 0 ? -1 : static_cast<int>(inMs / (kSettleMs + kSpanMs));
            const bool measured = inMs >= 0 && inMs % (kSettleMs + kSpanMs) >= kSettleMs;
            if (span >= kSpans) {
                break;
            }
            for (size_t i = 0; i < clients.size(); i++) {
                clients[i]->Update();
                ears[i]->measuring.store(measured && span == 1, std::memory_order_release);
                Framework::Networking::Replication::ClientEntities entities(*clients[i]->GetReplicationManager());
                const float nowMs = static_cast<float>(NowUs() - baseUs) / 1000.0f;
                entities.ForEach<Human>([&](flecs::entity entity) {
                    const auto *transform = entity.try_get<Framework::Networking::Replication::Transform>();
                    float &stamp          = stamps[i][entity.id()];
                    if (transform != nullptr && transform->position.y != stamp) {
                        stamp = transform->position.y;
                        if (measured) {
                            lag[static_cast<size_t>(span)].push_back(nowMs - stamp);
                        }
                    }
                });
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        stop = true;
        mouths.join();

        for (int span = 0; span < kSpans; span++) {
            auto &samples = lag[static_cast<size_t>(span)];
            report << samples.size() << ' ' << Percentile(samples, 0.5) << ' ' << Percentile(samples, 0.99) << ' ' << Percentile(samples, 1.0) << '\n';
        }
        std::vector<float> ages;
        uint64_t bytes = 0, packets = 0, voices = 0, streams = 0;
        for (size_t i = 0; i < clients.size(); i++) {
            clients[i]->GetPeer()->DetachPlugin(ears[i].get());
            bytes += ears[i]->bytes;
            packets += ears[i]->packets;
            voices += ears[i]->voices;
            streams += ears[i]->heard.size();
            ages.insert(ages.end(), ears[i]->ageMs.begin(), ears[i]->ageMs.end());
        }
        report << bytes << ' ' << packets << ' ' << voices << ' ' << streams << ' ' << Percentile(ages, 0.5) << ' ' << Percentile(ages, 0.99) << '\n';
        report.close();
        std::_Exit(0);
    }

    // ------------------------------------------------------------------ server

    double ProcessCpuSeconds() {
        rusage usage {};
        getrusage(RUSAGE_SELF, &usage);
        return static_cast<double>(usage.ru_utime.tv_sec + usage.ru_stime.tv_sec) + static_cast<double>(usage.ru_utime.tv_usec + usage.ru_stime.tv_usec) / 1e6;
    }

    // CPU seconds of each thread of this process, by thread. Empty where it is not known how to ask.
    std::unordered_map<uint64_t, double> ThreadCpuSeconds() {
        std::unordered_map<uint64_t, double> seconds;
#ifdef __APPLE__
        thread_act_array_t threads   = nullptr;
        mach_msg_type_number_t count = 0;
        if (task_threads(mach_task_self(), &threads, &count) == KERN_SUCCESS) {
            for (mach_msg_type_number_t i = 0; i < count; i++) {
                thread_basic_info_data_t info {};
                mach_msg_type_number_t size = THREAD_BASIC_INFO_COUNT;
                if (thread_info(threads[i], THREAD_BASIC_INFO, reinterpret_cast<thread_info_t>(&info), &size) == KERN_SUCCESS) {
                    seconds[threads[i]] = info.user_time.seconds + info.system_time.seconds + (info.user_time.microseconds + info.system_time.microseconds) / 1e6;
                }
                mach_port_deallocate(mach_task_self(), threads[i]);
            }
            vm_deallocate(mach_task_self(), reinterpret_cast<vm_address_t>(threads), count * sizeof(thread_act_t));
        }
#endif
        return seconds;
    }

    struct Meter {
        double cpu = 0.0;
        std::unordered_map<uint64_t, double> threads;
        uint64_t bytes = 0, datagrams = 0, expired = 0;
        int64_t atUs = 0;

        static Meter Read(MafiaNet::RakPeerInterface *peer, const std::vector<MafiaNet::RakNetGUID> &guids) {
            Meter meter;
            for (const MafiaNet::RakNetGUID &guid : guids) {
                MafiaNet::RakNetStatistics statistics {};
                MafiaNet::DatagramStatistics datagrams {};
                const MafiaNet::SystemAddress address = peer->GetSystemAddressFromGuid(guid);
                if (peer->GetStatistics(address, &statistics) != nullptr) {
                    meter.bytes += statistics.runningTotal[MafiaNet::ACTUAL_BYTES_SENT];
                    meter.expired += statistics.expiredUnreliableMessages;
                }
                if (peer->GetDatagramStatistics(address, &datagrams)) {
                    meter.datagrams += datagrams.sent;
                }
            }
            meter.cpu     = ProcessCpuSeconds();
            meter.threads = ThreadCpuSeconds();
            meter.atUs    = NowUs();
            return meter;
        }
    };

    int RunServer(const char *self, int players, float spacing, int kbps, int talkers, bool crowds) {
        auto server  = std::make_unique<Framework::Networking::NetworkServer>();
        int32_t port = 0;
        Framework::Networking::AdmissionSettings admission;
        admission.pendingConnections           = static_cast<uint32_t>(players);
        admission.pendingConnectionsPerAddress = static_cast<uint32_t>(players);
        for (int attempt = 0; attempt < 8 && port == 0; ++attempt) {
            const int32_t candidate = 42000 + static_cast<int32_t>((NowUs() / 7 + attempt * 977) % 20000);
            if (server->Init("127.0.0.1", candidate, players, "", admission)) {
                port = candidate;
            }
            else {
                server = std::make_unique<Framework::Networking::NetworkServer>();
            }
        }
        if (port == 0) {
            return 1;
        }
        server->SetBuildToken(Framework::Networking::NetworkPeer::kBuildVerificationDisabledToken);
        if (kbps > 0) {
            server->GetPeer()->SetPerConnectionOutgoingBandwidthLimit(static_cast<unsigned>(kbps) * 1000);
        }
        Framework::Networking::Replication::ReplicationManager *manager = server->GetReplicationManager();
        manager->ConfigureGrid(100.0f, -2000.0f, 2000.0f);
        manager->Start();
        Framework::Networking::Replication::World &world = manager->GetWorld();
        auto voice                                       = std::make_unique<Framework::Voice::VoiceServer>();
        if (!voice->Init(server.get())) {
            return 1;
        }

        Framework::Voice::CrowdSettings settings;
        settings.enabled = crowds;
        voice->SetCrowdSettings(settings);

        const int64_t baseUs = NowUs();
        std::vector<FILE *> processes;
        std::vector<std::string> reports;
        for (int first = 0; first < players; first += kClientsPerProcess) {
            const int count = std::min(kClientsPerProcess, players - first);
            reports.push_back((std::filesystem::temp_directory_path() / ("fw-voice-crowd-" + std::to_string(getpid()) + "-" + std::to_string(first))).string());
            const std::string command = std::string("'") + self + "' --players " + std::to_string(port) + ' ' + std::to_string(count) + ' ' + std::to_string(std::max(0, talkers - first)) + ' ' + std::to_string(baseUs) + " '" + reports.back() + "'";
            processes.push_back(popen(command.c_str(), "w"));
        }

        std::vector<MafiaNet::RakNetGUID> guids;
        const int64_t deadline = NowUs() + 60'000'000;
        while (static_cast<int>(guids.size()) < players && NowUs() < deadline) {
            server->Update();
            server->DrainPackets();
            guids.clear();
            std::vector<MafiaNet::SystemAddress> addresses;
            std::vector<MafiaNet::RakNetGUID> connected;
            server->GetPeer()->GetSystemList(addresses, connected);
            for (const MafiaNet::RakNetGUID &guid : connected) {
                if (manager->HasConnection(MafiaNet::ToPeerGuid(guid))) {
                    guids.push_back(guid);
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        if (static_cast<int>(guids.size()) < players) {
            std::fprintf(stderr, "only %zu of %d players got in\n", guids.size(), players);
            return 1;
        }

        const int side = static_cast<int>(std::ceil(std::sqrt(players)));
        std::vector<Framework::Networking::Replication::EntityId> avatars;
        std::vector<glm::vec3> posts;
        for (int i = 0; i < players; i++) {
            posts.emplace_back(static_cast<float>(i % side) * spacing, 0.0f, static_cast<float>(i / side) * spacing);
            const Framework::Networking::Replication::EntityId id = world.Create<Human>().Id();
            world.Write(id).Modify<Framework::Networking::Replication::Streaming>([](Framework::Networking::Replication::Streaming &streaming) {
                streaming.range = 500.0f;
            });
            manager->SetOwner(id, MafiaNet::ToPeerGuid(guids[static_cast<size_t>(i)]));
            manager->SetViewer(MafiaNet::ToPeerGuid(guids[static_cast<size_t>(i)]), id);
            avatars.push_back(id);
        }

        const int64_t startUs = NowUs() + 1'000'000;
        for (FILE *process : processes) {
            std::fprintf(process, "%lld\n", static_cast<long long>(startUs));
            std::fflush(process);
        }

        std::array<Meter, kSpans> from, to;
        std::array<std::vector<float>, kSpans> ticks;
        int64_t next = NowUs();
        while (NowUs() < startUs + kSpans * (kSettleMs + kSpanMs) * 1000) {
            const int64_t inMs = (NowUs() - startUs) / 1000;
            const int span     = inMs < 0 ? -1 : static_cast<int>(inMs / (kSettleMs + kSpanMs));
            if (span >= 0 && span < kSpans) {
                const auto at = static_cast<size_t>(span);
                if (inMs % (kSettleMs + kSpanMs) >= kSettleMs && from[at].atUs == 0) {
                    from[at] = Meter::Read(server->GetPeer(), guids);
                }
                if (inMs % (kSettleMs + kSpanMs) >= kSettleMs + kSpanMs - 200 && to[at].atUs == 0) {
                    to[at] = Meter::Read(server->GetPeer(), guids);
                }
            }

            const int64_t tickUs = NowUs();
            for (int i = 0; i < players; i++) {
                world.Write(avatars[static_cast<size_t>(i)]).Modify<Framework::Networking::Replication::Transform>([&](Framework::Networking::Replication::Transform &transform) {
                    // A little milling about, and in the height the time of writing. Voice is told the posts.
                    const float phase    = static_cast<float>(tickUs - baseUs) / 1e6f + static_cast<float>(i);
                    transform.position   = posts[static_cast<size_t>(i)] + glm::vec3(0.2f * std::sin(phase), 0.0f, 0.2f * std::cos(phase));
                    transform.position.y = static_cast<float>(tickUs - baseUs) / 1000.0f;
                });
            }
            voice->WithRouter([&](Framework::Voice::VoiceRouter &router) {
                for (int i = 0; i < players; i++) {
                    router.SetPlayerPosition(static_cast<uint64_t>(MafiaNet::ToPeerGuid(guids[static_cast<size_t>(i)])), posts[static_cast<size_t>(i)]);
                }
            });
            server->Update();
            server->DrainPackets();
            voice->Update();
            if (span >= 0 && span < kSpans) {
                ticks[static_cast<size_t>(span)].push_back(static_cast<float>(NowUs() - tickUs) / 1000.0f);
            }

            next = std::max(next + 16'667, NowUs());
            std::this_thread::sleep_for(std::chrono::microseconds(std::max<int64_t>(0, next - NowUs())));
        }

        const Framework::Voice::CrowdMixer::Stats mixer = voice->GetCrowdStats();
        // What each talker's voice is owed to: everyone in range of them but themselves.
        uint64_t owed = 0;
        voice->WithRouter([&](Framework::Voice::VoiceRouter &router) {
            std::vector<uint64_t> recipients;
            for (int i = 0; i < std::min(players, talkers); i++) {
                router.ComputeRecipients(static_cast<uint64_t>(MafiaNet::ToPeerGuid(guids[static_cast<size_t>(i)])), recipients);
                owed += recipients.size();
            }
        });

        bool valid = std::ranges::all_of(to, [](const Meter &meter) {
            return meter.atUs != 0;
        });
        for (FILE *process : processes) {
            valid = pclose(process) == 0 && valid;
        }
        std::array<std::array<double, 4>, kSpans> lag {}; // samples, and the worst process's p50, p99, max
        double bytes = 0, packets = 0, voices = 0, streams = 0, ageP50 = 0, ageP99 = 0;
        for (const std::string &path : reports) {
            std::ifstream report(path);
            for (auto &span : lag) {
                std::array<double, 4> read {};
                report >> read[0] >> read[1] >> read[2] >> read[3];
                span[0] += read[0];
                for (size_t i = 1; i < 4; i++) {
                    span[i] = std::max(span[i], read[i]);
                }
            }
            std::array<double, 6> read {};
            for (double &value : read) {
                report >> value;
            }
            bytes += read[0];
            packets += read[1];
            voices += read[2];
            streams += read[3];
            ageP50 = std::max(ageP50, read[4]);
            ageP99 = std::max(ageP99, read[5]);
            valid = valid && !report.fail();
            report.close();
            std::filesystem::remove(path);
        }

        if (!valid) {
            std::fprintf(stderr, "A span was missed or a player process failed: nothing to report\n");
            std::_Exit(1);
        }
        std::printf("\n%d players %.1f apart, %d talking, crowds %s, %s\n", players, static_cast<double>(spacing), talkers, crowds ? "mixed" : "relayed", kbps > 0 ? (std::to_string(kbps) + " kbit/s per connection").c_str() : "no bandwidth limit");
        std::printf("%-8s | %8s %8s %8s %9s | %8s %8s | %9s %9s | %8s %8s\n", "", "lag p50", "p99", "max ms", "updates/s", "cpu", "busiest", "Mbit/s", "dgrams/s", "tick p50", "p99 ms");
        for (size_t span = 0; span < kSpans; span++) {
            const double seconds = static_cast<double>(to[span].atUs - from[span].atUs) / 1e6;
            double busiest       = 0.0;
            for (const auto &[thread, cpu] : to[span].threads) {
                const auto before = from[span].threads.find(thread);
                busiest           = std::max(busiest, cpu - (before != from[span].threads.end() ? before->second : 0.0));
            }
            std::printf("%-8s | %8.1f %8.1f %8.1f %9.0f | %8.2f %8s | %9.1f %9.0f | %8.2f %8.2f\n", span == 0 ? "silent" : "talking", lag[span][1], lag[span][2], lag[span][3], lag[span][0] / (kSpanMs / 1000.0),
                (to[span].cpu - from[span].cpu) / seconds, to[span].threads.empty() ? "n/a" : std::to_string(busiest / seconds).substr(0, 4).c_str(), static_cast<double>(to[span].bytes - from[span].bytes) * 8.0 / 1e6 / seconds, static_cast<double>(to[span].datagrams - from[span].datagrams) / seconds, Percentile(ticks[span], 0.5),
                Percentile(ticks[span], 0.99));
        }
        const double seconds = kSpanMs / 1000.0;
        std::printf("voice per player: %.0f kbit/s, %.0f packets/s, %.1f streams; voices one by one: %.1f%% of what is owed; late by p50 %.0f, p99 %.0f ms; dropped unsent %llu\n", bytes * 8.0 / 1000.0 / seconds / players, packets / seconds / players, streams / players,
            owed > 0 ? 100.0 * voices / (static_cast<double>(owed) * seconds * 50.0) : 0.0, ageP50, ageP99, static_cast<unsigned long long>(to[1].expired - from[1].expired));
        if (mixer.groups > 0) {
            std::printf("mixer: %u groups of %u talkers, %.2f ms of every 20\n", mixer.groups, mixer.talkers, mixer.tickUs / 1000.0);
        }
        std::fflush(stdout);
        std::_Exit(0);
    }

    int RunMixer(uint32_t talkers, uint32_t groups) {
        // Something voice-like: a few harmonics under a syllable's rise and fall, and breath.
        constexpr uint32_t kFrames = 300;
        constexpr uint32_t kSpare  = 50; // let the streams fill first
        std::vector<std::vector<std::vector<uint8_t>>> packets(8);
        for (size_t voice = 0; voice < packets.size(); voice++) {
            Framework::Voice::VoiceUplink uplink;
            uint32_t noise = 12345 + static_cast<uint32_t>(voice);
            for (uint32_t frame = 0; frame < kFrames; frame++) {
                std::array<int16_t, Framework::Voice::kFrameSamples> pcm {};
                for (uint32_t i = 0; i < pcm.size(); i++) {
                    const double t = static_cast<double>(frame * Framework::Voice::kFrameSamples + i) / Framework::Voice::kSampleRate;
                    double sample  = 0.0;
                    for (int harmonic = 1; harmonic < 20; harmonic++) {
                        sample += std::sin(6.283185 * (100.0 + 15.0 * static_cast<double>(voice)) * harmonic * t) / harmonic;
                    }
                    noise  = noise * 1664525 + 1013904223;
                    sample = sample * (0.6 + 0.4 * std::sin(6.283185 * 4.0 * t)) + static_cast<double>(noise >> 24) / 1000.0;
                    pcm[i] = static_cast<int16_t>(4000.0 * sample);
                }
                const auto packet = uplink.Encode(pcm.data());
                packets[voice].emplace_back(packet.begin(), packet.end());
            }
        }

        for (const int32_t workers : {0, 1, 3}) {
            Framework::Voice::CrowdMixer mixer(workers);
            auto plan = std::make_shared<Framework::Voice::CrowdPlan>();
            for (uint32_t group = 0; group < groups; group++) {
                Framework::Voice::CrowdGroup made;
                for (uint32_t member = 0; member < 8; member++) {
                    made.members.push_back((group * 8 + member) % talkers);
                }
                std::sort(made.members.begin(), made.members.end());
                made.voice = made.members.front();
                made.depth = group; // voices repeat: each group is a mix of its own all the same
                for (uint64_t listener = 0; listener < 100; listener++) {
                    made.listeners.push_back(1000 + listener);
                }
                plan->groups.push_back(std::move(made));
                plan->voices.push_back({0, 1000});
            }
            mixer.SetPlan(plan);
            std::vector<float> spent;
            for (uint32_t frame = 0; frame < kFrames; frame++) {
                const int64_t nowMs = 1000 + frame * 20;
                for (uint32_t talker = 0; talker < talkers; talker++) {
                    const auto &packet = packets[talker % packets.size()][frame];
                    mixer.Push(talker, static_cast<uint16_t>(frame), packet.data(), static_cast<uint32_t>(packet.size()), nowMs);
                }
                const int64_t start = NowUs();
                mixer.Tick(nowMs, [](uint64_t, const uint8_t *, uint32_t) {});
                if (frame >= kSpare) {
                    spent.push_back(static_cast<float>(NowUs() - start) / 1000.0f);
                }
            }
            std::printf("%u talkers, %u groups, %d threads: %.2f ms per frame, p99 %.2f\n", talkers, groups, workers + 1, Percentile(spent, 0.5), Percentile(spent, 0.99));
        }
        return 0;
    }
} // namespace

int main(int argc, char **argv) {
    Framework::Logging::GetInstance()->PauseLogging(true);
    Framework::Networking::Replication::EntityRegistry::Get().Register<Human>();
    if (argc == 7 && std::strcmp(argv[1], "--players") == 0) {
        return RunPlayers(argv + 2);
    }
    if (argc > 1 && std::strcmp(argv[1], "--mixer") == 0) {
        return RunMixer(argc > 2 ? static_cast<uint32_t>(std::max(1, std::atoi(argv[2]))) : 200, argc > 3 ? static_cast<uint32_t>(std::atoi(argv[3])) : 56);
    }
    const int players   = argc > 1 ? std::atoi(argv[1]) : 200;
    const float spacing = argc > 2 ? static_cast<float>(std::atof(argv[2])) : 1.0f;
    const int kbps      = argc > 3 ? std::atoi(argv[3]) : 0;
    const int talkers   = argc > 4 ? std::atoi(argv[4]) : players;
    const bool crowds   = argc <= 5 || std::atoi(argv[5]) != 0;
    return RunServer(argv[0], players, spacing, kbps, talkers, crowds);
}
