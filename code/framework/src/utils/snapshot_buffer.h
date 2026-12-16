/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include <cmath>
#include <glm/ext.hpp>
#include <mafianet/get_time.h>
#include <utils/time.h>

namespace Framework::Utils {
    // Tunables for SnapshotBuffer. One instance can be shared by many buffers (e.g. all remote
    // players) so a whole entity class is tuned at once.
    struct SnapshotBufferConfig {
        float interpDelayMs      = 100.0f; // render-behind delay when adaptiveDelay is off
        float maxExtrapolationMs = 150.0f; // cap on velocity extrapolation during buffer underrun
        float warpBase           = 4.0f;   // teleport threshold (units) at standstill...
        float warpPerSpeed       = 4.0f;   // ...plus this much per unit/s of speed
        bool adaptiveDelay       = true;   // derive the delay from measured interval + jitter
        float minDelayMs         = 50.0f;
        float maxDelayMs         = 200.0f;
        // Cubic Hermite between samples, with Catmull-Rom tangents from the neighbouring samples, so the
        // path's velocity is continuous across each sample instead of turning a corner at every packet.
        // Off by default: the linear blend stays the reference.
        bool hermite = false;
        // On underrun, ease the extrapolated velocity out over maxExtrapolationMs instead of running at
        // full speed into the cap and stopping dead there.
        bool decayingExtrapolation = false;
    };

    // Per-remote ring buffer of timestamped snapshots. The receiver renders a fixed delay behind
    // the newest sample and interpolates between the two bracketing snapshots, which decouples
    // render rate from network rate and absorbs jitter. On buffer underrun it extrapolates along
    // the last velocity (capped); a jump beyond a speed-scaled threshold is treated as a teleport
    // and clears history so the sampler latches the new pose instead of sweeping across the map.
    //
    // Replicated components with ecs::Interpolate are interpolated by MafiaNet (read
    // Interpolated<T>); this is for state that is not, fed as it arrives and sampled every frame at
    // RenderTime(MafiaNet::GetTime()). The presentation clock slews toward the
    // adaptive delay instead of jumping whenever a packet changes that delay.
    //
    // TPolicy defines how snapshots blend:
    //   static glm::vec3 Position(const TSnapshot &);
    //   static glm::vec3 Velocity(const TSnapshot &);
    //   static TSnapshot Blend(const TSnapshot &a, const TSnapshot &b, float alpha, float spanMs);
    //   static TSnapshot Extrapolate(const TSnapshot &newest, float dtSeconds);
    // and, for SnapshotBufferConfig::hermite, optionally:
    //   static void SetPosition(TSnapshot &, const glm::vec3 &);
    //   static void SetVelocity(TSnapshot &, const glm::vec3 &unitsPerSecond); // the curve's own slope
    template <typename TSnapshot, typename TPolicy>
    class SnapshotBuffer final {
      public:
        SnapshotBuffer() = default;
        // config must outlive the buffer; nullptr uses the defaults
        explicit SnapshotBuffer(const SnapshotBufferConfig *config): _config(config) {}

        void Push(const TSnapshot &snapshot, MafiaNet::Time time) {
            if (time == 0) {
                return;
            }
            if (_count > 0) {
                const Entry &prev = Newest();
                if (time <= prev.time) {
                    return;
                }

                const float gap = static_cast<float>(time - prev.time);
                if (_avgIntervalMs == 0.0f) {
                    _avgIntervalMs = gap;
                }
                else {
                    _jitterMs      = glm::mix(_jitterMs, std::fabs(gap - _avgIntervalMs), 0.1f);
                    _avgIntervalMs = glm::mix(_avgIntervalMs, gap, 0.1f);
                }

                const float speed     = glm::length(TPolicy::Velocity(prev.snapshot));
                const float threshold = Config().warpBase + Config().warpPerSpeed * speed;
                if (glm::distance(TPolicy::Position(snapshot), TPolicy::Position(prev.snapshot)) > threshold) {
                    Clear();
                }
            }

            _ring[_head].snapshot = snapshot;
            _ring[_head].time     = time;
            _head                 = (_head + 1) % _capacity;
            if (_count < _capacity) {
                ++_count;
            }
        }

        // Returns false only when empty. When supplied, held identifies a
        // fixed pose (startup, before history, or the extrapolation cap), so
        // presentation can stop movement without changing received state.
        bool Sample(MafiaNet::Time renderTime, TSnapshot &out, bool *held = nullptr) const {
            if (held != nullptr) {
                *held = false;
            }
            if (_count == 0) {
                return false;
            }
            if (held != nullptr) {
                *held = true;
            }
            if (_count == 1) {
                out = At(0).snapshot;
                return true;
            }

            const Entry &oldest = At(0);
            const Entry &newest = Newest();

            // Behind the buffer: hold the oldest sample (better than guessing further into the past).
            if (renderTime <= oldest.time) {
                out = oldest.snapshot;
                return true;
            }

            // Ahead of the buffer (underrun): extrapolate from the newest along its velocity, capped.
            if (renderTime >= newest.time) {
                double dt        = Time::MsToSeconds(static_cast<double>(renderTime - newest.time));
                const double cap = Time::MsToSeconds(static_cast<double>(Config().maxExtrapolationMs));
                if (dt > cap) {
                    dt = cap;
                }
                if (held != nullptr) {
                    *held = dt >= cap;
                }
                if (Config().decayingExtrapolation && cap > 0.0) {
                    // Velocity falls off as (1 - t/cap): the distance covered is its integral, and it ends at rest.
                    const double t = dt / cap;
                    dt             = cap * (t - 0.5 * t * t);
                }
                out = TPolicy::Extrapolate(newest.snapshot, static_cast<float>(dt));
                return true;
            }

            // Interpolate between the bracketing pair.
            for (int i = 0; i < _count - 1; ++i) {
                const Entry &a = At(i);
                const Entry &b = At(i + 1);
                if (renderTime >= a.time && renderTime <= b.time) {
                    const float span  = static_cast<float>(b.time - a.time);
                    const float alpha = span > 0.0f ? static_cast<float>(renderTime - a.time) / span : 0.0f;
                    out               = TPolicy::Blend(a.snapshot, b.snapshot, alpha, span);
                    if constexpr (requires(TSnapshot &snapshot, glm::vec3 position) { TPolicy::SetPosition(snapshot, position); }) {
                        if (Config().hermite && span > 0.0f) {
                            const HermitePoint point = Hermite(i, alpha);
                            TPolicy::SetPosition(out, point.position);
                            // Blend's velocity is the chord's; the body moves along the curve.
                            if constexpr (requires(TSnapshot &snapshot, glm::vec3 velocity) { TPolicy::SetVelocity(snapshot, velocity); }) {
                                TPolicy::SetVelocity(out, point.velocity);
                            }
                        }
                    }
                    if (held != nullptr) {
                        *held = false;
                    }
                    return true;
                }
            }

            out = newest.snapshot;
            return true;
        }

        void Clear() {
            _head               = 0;
            _count              = 0;
            _avgIntervalMs      = 0.0f;
            _jitterMs           = 0.0f;
            _renderClockStarted = false;
        }

        bool Empty() const {
            return _count == 0;
        }

        float EffectiveDelayMs() const {
            if (!Config().adaptiveDelay || _avgIntervalMs == 0.0f) {
                return Config().interpDelayMs;
            }
            const float delay = _avgIntervalMs + 3.0f * _jitterMs;
            return glm::clamp(delay, Config().minDelayMs, Config().maxDelayMs);
        }

        // Move the presentation clock at 90..110% of wall time while its
        // delay adapts. Directly subtracting a new delay can reverse motion
        // on a late packet, or jump forward as jitter decays. Keep fractional
        // milliseconds so high frame rates do not round away the correction.
        MafiaNet::Time RenderTime(MafiaNet::Time now) {
            const double target = glm::max(0.0, static_cast<double>(now) - EffectiveDelayMs());
            if (!_renderClockStarted) {
                // Not while the target is clamped to zero: the clock would then advance from zero with
                // wall time and run ahead of a target still held back by the delay.
                if (target <= 0.0) {
                    return 0;
                }
                _renderClockStarted = true;
                _renderTimeMs       = target;
                _lastRenderNow      = now;
            }
            else if (now > _lastRenderNow) {
                const double elapsed = static_cast<double>(now - _lastRenderNow);
                _lastRenderNow       = now;
                _renderTimeMs += elapsed;
                _renderTimeMs += glm::clamp(target - _renderTimeMs, -elapsed * 0.1, elapsed * 0.1);
            }
            return static_cast<MafiaNet::Time>(_renderTimeMs);
        }

      private:
        struct HermitePoint {
            glm::vec3 position;
            glm::vec3 velocity; // units per second
        };

        // The point `alpha` of the way through segment i (between At(i) and At(i + 1)), and the curve's
        // slope there. Tangents are Catmull-Rom: the slope through the neighbours, or the segment's own
        // slope at either end.
        HermitePoint Hermite(int i, float alpha) const {
            const Entry &a   = At(i);
            const Entry &b   = At(i + 1);
            const glm::vec3 pa = TPolicy::Position(a.snapshot);
            const glm::vec3 pb = TPolicy::Position(b.snapshot);
            const float span   = static_cast<float>(b.time - a.time);
            const glm::vec3 segment = (pb - pa) / span;
            glm::vec3 ma = segment, mb = segment;
            if (i > 0) {
                const Entry &p = At(i - 1);
                ma             = (pb - TPolicy::Position(p.snapshot)) / static_cast<float>(b.time - p.time);
            }
            if (i + 2 < _count) {
                const Entry &n = At(i + 2);
                mb             = (TPolicy::Position(n.snapshot) - pa) / static_cast<float>(n.time - a.time);
            }
            const float t = alpha, t2 = t * t, t3 = t2 * t;
            const float h00 = 2.0f * t3 - 3.0f * t2 + 1.0f, h10 = t3 - 2.0f * t2 + t;
            const float h01 = -2.0f * t3 + 3.0f * t2, h11 = t3 - t2;
            // d/dt of the basis, over the span in ms, then per second.
            const float d00 = 6.0f * t2 - 6.0f * t, d10 = 3.0f * t2 - 4.0f * t + 1.0f;
            const float d01 = -6.0f * t2 + 6.0f * t, d11 = 3.0f * t2 - 2.0f * t;
            const glm::vec3 slopePerMs = (d00 * pa + d10 * span * ma + d01 * pb + d11 * span * mb) / span;
            return {h00 * pa + h10 * span * ma + h01 * pb + h11 * span * mb, slopePerMs * 1000.0f};
        }

        static constexpr int _capacity = 32;

        struct Entry {
            TSnapshot snapshot {};
            MafiaNet::Time time = 0;
        };

        const SnapshotBufferConfig &Config() const {
            static const SnapshotBufferConfig defaults {};
            return _config ? *_config : defaults;
        }

        // i in [0, _count): 0 = oldest
        const Entry &At(int i) const {
            const int idx = ((_head - _count + i) % _capacity + _capacity) % _capacity;
            return _ring[idx];
        }

        const Entry &Newest() const {
            return At(_count - 1);
        }

        const SnapshotBufferConfig *_config = nullptr;

        Entry _ring[_capacity];
        int _head  = 0; // next write slot
        int _count = 0;

        float _avgIntervalMs = 0.0f;
        float _jitterMs      = 0.0f;

        bool _renderClockStarted      = false;
        MafiaNet::Time _lastRenderNow = 0;
        double _renderTimeMs          = 0.0;
    };

    // Default instantiation for a pose: the fields of Replication::Transform, for a mod that
    // interpolates one itself rather than reading Interpolated<Transform>.
    struct TransformSnapshot {
        glm::vec3 position = glm::vec3(0.0f);
        glm::vec3 velocity = glm::vec3(0.0f);
        glm::quat rotation = glm::identity<glm::quat>();
    };

    struct TransformSnapshotPolicy {
        static glm::vec3 Position(const TransformSnapshot &s) {
            return s.position;
        }
        static glm::vec3 Velocity(const TransformSnapshot &s) {
            return s.velocity;
        }
        static TransformSnapshot Blend(const TransformSnapshot &a, const TransformSnapshot &b, float alpha, float spanMs) {
            TransformSnapshot out = b;
            out.position          = glm::mix(a.position, b.position, alpha);
            out.rotation          = glm::slerp(a.rotation, b.rotation, alpha);
            // Derived on-screen velocity: actual displacement over the bracket.
            out.velocity = spanMs > 0.0f ? (b.position - a.position) * (1000.0f / spanMs) : b.velocity;
            return out;
        }
        static void SetPosition(TransformSnapshot &s, const glm::vec3 &position) {
            s.position = position;
        }
        static void SetVelocity(TransformSnapshot &s, const glm::vec3 &velocity) {
            s.velocity = velocity;
        }
        static TransformSnapshot Extrapolate(const TransformSnapshot &newest, float dtSeconds) {
            TransformSnapshot out = newest;
            out.position += newest.velocity * dtSeconds;
            return out;
        }
    };

    using TransformSnapshotBuffer = SnapshotBuffer<TransformSnapshot, TransformSnapshotPolicy>;
} // namespace Framework::Utils
