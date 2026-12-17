/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "utils/safe_win32.h"

#include <cstdint>
#include <d3d12.h>
#include <deque>
#include <unordered_map>
#include <vector>
#include <wrl/client.h>

struct ImTextureData;

namespace Framework::Graphics {
    class D3D12Backend;
}

namespace Framework::External::ImGUI {
    // ImGui's textures (the font atlas) on D3D12, uploaded in the overlay's own list. imgui_impl_dx12 would submit
    // each upload by itself and wait for the whole queue to drain, the game's work included, on the presenting thread.
    class DX12Textures final {
      public:
        // Uploads are carved from one buffer of this size; a larger one gets a buffer of its own.
        static constexpr UINT64 kUploadRingSize = 4ull * 1024 * 1024;

      private:
        struct Resource {
            Microsoft::WRL::ComPtr<ID3D12Resource> resource;
            int srvSlot  = -1; // none for an upload buffer
            UINT64 fence = 0;  // of the last list that may read it, once retired
        };
        std::unordered_map<ImTextureData *, Resource> _textures;
        std::vector<Resource> _retired;
        bool _failureLogged = false; // until an upload succeeds again

        // Where an upload's pixels are written, in the ring or a buffer of its own
        struct Staging {
            ID3D12Resource *buffer = nullptr;
            UINT64 offset          = 0;
            uint8_t *pixels        = nullptr;
        };

        // The ring's allocations, oldest first, each free once the frame fence reaches its fence
        struct RingSpan {
            UINT64 begin = 0;
            UINT64 end   = 0;
            UINT64 fence = 0;
        };
        Microsoft::WRL::ComPtr<ID3D12Resource> _ring;
        uint8_t *_ringPixels = nullptr;
        std::deque<RingSpan> _ringSpans;

        bool Upload(Graphics::D3D12Backend &backend, ImTextureData &data);
        // Null buffer when there is no memory for it.
        Staging AllocateStaging(Graphics::D3D12Backend &backend, UINT64 size);
        bool AllocateFromRing(Graphics::D3D12Backend &backend, UINT64 size, Staging &staging);

      public:
        // In a frame Begin() handed out, before the draws that sample the textures. Never waits. What fails is tried
        // again in the next frame. False when a texture could not be created: ImGui must not draw this frame.
        [[nodiscard]] bool Update(Graphics::D3D12Backend &backend);
        // With the GPU drained, and before ImGui_ImplDX12_Shutdown. ImGui asks for its textures again if it goes on.
        void Reset(Graphics::D3D12Backend &backend);
    };
} // namespace Framework::External::ImGUI
