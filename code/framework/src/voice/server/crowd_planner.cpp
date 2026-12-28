/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "crowd_planner.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <limits>
#include <tuple>
#include <utility>

namespace Framework::Voice {
    namespace {
        // A group wider than groupSize is mixed only past this many times its own radius: nearer, the
        // directions its members speak from can be told apart.
        constexpr float kFarGroupDistance = 2.0f;

        // How much nearer to the middle of the group last time's voice counts, on distance squared, and
        // somebody talking now: their avatar's mouth is the one that moves with the mix.
        constexpr float kKeptVoice    = 0.25f;
        constexpr float kTalkingVoice = 0.25f;
    } // namespace

    void CrowdPlanner::Begin(const std::vector<Speaker> &speakers, const CrowdSettings &settings) {
        _settings              = settings;
        _settings.groupSize    = std::max(_settings.groupSize, 2u);
        _settings.farGroupSize = std::max(_settings.farGroupSize, _settings.groupSize);
        _speakers              = &speakers;
        _order.clear();
        _nodes.clear();
        _roots.clear();
        _unmixable.clear();

        for (uint32_t i = 0; i < speakers.size(); i++) {
            (speakers[i].mixable ? _order : _unmixable).push_back(i);
        }

        // One tree per virtual world and range: whoever hears one member of it from some distance hears
        // them all, and the client fades a mix over the range of the one it goes out as.
        const auto kind = [&speakers](uint32_t i) {
            return std::tuple(speakers[i].world, speakers[i].range);
        };
        std::ranges::sort(_order, [&](uint32_t a, uint32_t b) {
            return std::tuple(kind(a), speakers[a].guid) < std::tuple(kind(b), speakers[b].guid);
        });
        for (uint32_t begin = 0; begin < _order.size();) {
            uint32_t end = begin + 1;
            while (end < _order.size() && kind(_order[end]) == kind(_order[begin])) {
                end++;
            }
            _roots.push_back(static_cast<int32_t>(_nodes.size()));
            Node &root = _nodes.emplace_back();
            root.begin = begin;
            root.end   = end;
            begin      = end;
        }
        // Grows as it goes: a node's halves are split in their turn.
        for (size_t i = 0; i < _nodes.size(); i++) {
            Split(i);
        }
    }

    void CrowdPlanner::Split(size_t index) {
        ChooseVoice(_nodes[index]);
        const uint32_t begin = _nodes[index].begin;
        const uint32_t end   = _nodes[index].end;
        const uint32_t depth = _nodes[index].depth;
        if (end - begin <= _settings.groupSize) {
            return;
        }

        glm::vec3 low(std::numeric_limits<float>::max());
        glm::vec3 high(std::numeric_limits<float>::lowest());
        for (uint32_t at = begin; at < end; at++) {
            low  = glm::min(low, (*_speakers)[_order[at]].position);
            high = glm::max(high, (*_speakers)[_order[at]].position);
        }
        const glm::vec3 spread = high - low;
        int axis               = 0;
        for (int other = 1; other < 3; other++) {
            axis = spread[other] > spread[axis] ? other : axis;
        }

        const uint32_t middle = begin + (end - begin) / 2;
        std::nth_element(_order.begin() + begin, _order.begin() + middle, _order.begin() + end, [&](uint32_t a, uint32_t b) {
            const Speaker &first  = (*_speakers)[a];
            const Speaker &second = (*_speakers)[b];
            return std::tuple(first.position[axis], first.guid) < std::tuple(second.position[axis], second.guid);
        });

        _nodes[index].left  = static_cast<int32_t>(_nodes.size());
        _nodes[index].right = _nodes[index].left + 1;
        for (const auto &[from, to] : {std::pair(begin, middle), std::pair(middle, end)}) {
            Node &half = _nodes.emplace_back();
            half.begin = from;
            half.end   = to;
            half.depth = depth + 1;
        }
    }

    void CrowdPlanner::ChooseVoice(Node &node) const {
        const std::vector<Speaker> &speakers = *_speakers;
        glm::vec3 middle(0.0f);
        for (uint32_t at = node.begin; at < node.end; at++) {
            middle += speakers[_order[at]].position / static_cast<float>(node.end - node.begin);
        }

        float best = std::numeric_limits<float>::max();
        for (uint32_t at = node.begin; at < node.end; at++) {
            const Speaker &speaker = speakers[_order[at]];
            const glm::vec3 off    = speaker.position - middle;
            const float score      = glm::dot(off, off) * (speaker.talking ? kTalkingVoice : 1.0f) * (_voices.contains(speaker.guid) ? kKeptVoice : 1.0f);
            if (at == node.begin || score < best) {
                best       = score;
                node.voice = _order[at];
            }
        }
        for (uint32_t at = node.begin; at < node.end; at++) {
            node.radius = std::max(node.radius, glm::length(speakers[_order[at]].position - speakers[node.voice].position));
        }
    }

    void CrowdPlanner::Serve(uint64_t listener, const std::vector<Reach> &reach, std::vector<uint32_t> &alone) {
        for (const uint32_t speaker : _unmixable) {
            if (reach[speaker].audible) {
                alone.push_back(speaker);
            }
        }

        const size_t count = _order.size();
        _audibleBefore.assign(count + 1, 0);
        _toleratedBefore.assign(count + 1, 0);
        for (size_t at = 0; at < count; at++) {
            const Reach &one         = reach[_order[at]];
            _audibleBefore[at + 1]   = _audibleBefore[at] + (one.audible ? 1 : 0);
            _toleratedBefore[at + 1] = _toleratedBefore[at] + (one.tolerated ? 1 : 0);
        }

        // The leaves by their nearest audible member; the first of them are opened.
        _nearLeaves.clear();
        for (size_t i = 0; i < _nodes.size(); i++) {
            const Node &node = _nodes[i];
            if (node.left >= 0 || _audibleBefore[node.end] == _audibleBefore[node.begin]) {
                continue;
            }
            float nearest = std::numeric_limits<float>::max();
            for (uint32_t at = node.begin; at < node.end; at++) {
                if (reach[_order[at]].audible) {
                    nearest = std::min(nearest, reach[_order[at]].rank);
                }
            }
            _nearLeaves.push_back({nearest, static_cast<int32_t>(i)});
        }
        std::ranges::sort(_nearLeaves, [](const NearLeaf &a, const NearLeaf &b) {
            return std::tie(a.rank, a.node) < std::tie(b.rank, b.node);
        });
        _opened.assign(count, 0);
        size_t oneByOne = alone.size();
        for (const NearLeaf &leaf : _nearLeaves) {
            if (oneByOne >= _settings.nearVoices) {
                break;
            }
            const Node &node = _nodes[leaf.node];
            std::fill(_opened.begin() + node.begin, _opened.begin() + node.end, uint8_t {1});
            oneByOne += _audibleBefore[node.end] - _audibleBefore[node.begin];
        }
        _openedBefore.assign(count + 1, 0);
        for (size_t at = 0; at < count; at++) {
            _openedBefore[at + 1] = _openedBefore[at] + _opened[at];
        }

        _toVisit = _roots;
        while (!_toVisit.empty()) {
            Node &node = _nodes[_toVisit.back()];
            _toVisit.pop_back();
            if (_audibleBefore[node.end] == _audibleBefore[node.begin]) {
                continue;
            }
            if (CanMix(node, reach)) {
                node.listeners.push_back(listener);
                continue;
            }
            if (node.left >= 0) {
                _toVisit.push_back(node.right);
                _toVisit.push_back(node.left);
                continue;
            }
            for (uint32_t at = node.begin; at < node.end; at++) {
                if (reach[_order[at]].audible) {
                    alone.push_back(_order[at]);
                }
            }
        }
    }

    bool CrowdPlanner::CanMix(const Node &node, const std::vector<Reach> &reach) const {
        const uint32_t size = node.end - node.begin;
        // One audible voice is not worth a mix: alone it costs the same, and keeps its quality.
        if (size > _settings.farGroupSize || _audibleBefore[node.end] - _audibleBefore[node.begin] < 2 || _openedBefore[node.end] != _openedBefore[node.begin]) {
            return false;
        }
        // Everyone in it is somebody they may hear, and it plays from somebody they do.
        if (_toleratedBefore[node.end] - _toleratedBefore[node.begin] != size || !reach[node.voice].audible) {
            return false;
        }
        // The rank may be scaled down, which only errs towards smaller groups.
        const float clear = node.radius * kFarGroupDistance;
        return node.left < 0 || reach[node.voice].rank >= clear * clear;
    }

    void CrowdPlanner::Finish(std::vector<CrowdGroup> &out) {
        out.clear();
        _voices.clear();
        for (Node &node : _nodes) {
            if (node.listeners.empty()) {
                continue;
            }
            CrowdGroup &group = out.emplace_back();
            group.voice       = (*_speakers)[node.voice].guid;
            group.depth       = node.depth;
            group.listeners   = std::move(node.listeners);
            for (uint32_t at = node.begin; at < node.end; at++) {
                group.members.push_back((*_speakers)[_order[at]].guid);
            }
            std::ranges::sort(group.members);
            _voices.insert(group.voice);
        }
        _speakers = nullptr;
    }
} // namespace Framework::Voice
