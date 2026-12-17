/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include <utils/safe_win32.h>

#include <array>
#include <cstdint>
#include <d3d12.h>
#include <memory>
#include <mutex>
#include <utility>
#include <wrl/client.h>

namespace Framework::Graphics {
    class D3D12Backend;
}

namespace Framework::GUI {
    // A full-size BGRA8 texture, as every stage from CEF's paint to the game's frame keeps one. Null when D3D12 refuses it.
    [[nodiscard]] Microsoft::WRL::ComPtr<ID3D12Resource> CreatePageTextureD3D12(ID3D12Device *device, UINT width, UINT height, D3D12_RESOURCE_STATES state);

    // Teardown: blocks until |fence| reaches |value| or GetTickCount64() passes |deadline|. True once it is reached.
    [[nodiscard]] bool WaitForFenceD3D12(ID3D12Fence *fence, UINT64 value, ULONGLONG deadline);

    // How long a teardown waits for the GPU before it leaks what it would free.
    constexpr ULONGLONG kReleaseTimeoutMsD3D12 = 500;

    // An allocation that failed is tried again about once a second, and logged once until one succeeds (= {}).
    struct AllocationRetry {
        ULONGLONG at = 0;
        bool failed  = false;

        [[nodiscard]] bool IsDue() const {
            return GetTickCount64() >= at;
        }
        // True for the failure to log
        [[nodiscard]] bool Fail() {
            at = GetTickCount64() + 1000;
            return !std::exchange(failed, true);
        }
    };

    // The one queue all shared copies on a device submit to. The copies hold it, so it goes with the last of them.
    // Pump thread only, like the paints.
    struct SharedCopyQueueD3D12 {
        Microsoft::WRL::ComPtr<ID3D12Device> device;
        Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue;
        Microsoft::WRL::ComPtr<ID3D12Fence> fence;
        UINT64 fenceValue  = 0;
        bool signalled     = true;
        bool lateLogged    = false;
        bool removedLogged = false;

        // Has the fence follow everything submitted so far. Called again after a failure (on a live device, for want of
        // memory): until then nothing tells that a copy has landed, and it counts as running.
        void Signal() {
            signalled = SUCCEEDED(queue->Signal(fence.Get(), fenceValue));
        }

        // The queue in use on this device, or a new one. Null when D3D12 refuses it.
        [[nodiscard]] static std::shared_ptr<SharedCopyQueueD3D12> Get(ID3D12Device *device);
    };

    // Brings a view's accelerated paints into the game's frame. The pump thread has the GPU copy them from CEF's textures
    // into a staging ring and never waits for that; the render thread reads the newest copy that has landed. Free of
    // CEF, so the tests compile it without a browser.
    class SharedCopyD3D12 final {
      public:
        // The latest frame, one being copied, and two the game's queued frames still read. Created on first use, so a
        // GPU that keeps up needs two; one that is further behind than this gets fewer page updates.
        static constexpr int kStagingTextures = 4;

        struct Frame {
            ID3D12Resource *texture = nullptr;
            UINT width              = 0;
            UINT height             = 0;
        };

      private:
        struct Texture {
            Microsoft::WRL::ComPtr<ID3D12Resource> resource;
            UINT width  = 0;
            UINT height = 0;
        };

        // CEF's own textures, held until their copy has run, or the GPU would lose them under it. CEF lends them for the
        // length of a paint and the copy runs later: Chromium keeps its newest capture out of the pool until a newer one
        // succeeds, so it draws into one again with the second capture after it at the earliest. IsBehind holds that off,
        // and should it happen anyway (popups ask for captures of their own), the newer one's paint replaces the tear.
        struct Sources {
            Microsoft::WRL::ComPtr<ID3D12Resource> page;
            Microsoft::WRL::ComPtr<ID3D12Resource> popup;
        };

        // Free to write once the game frame that read it has run, i.e. the backend's frame fence reached readFence.
        struct Staging {
            Texture texture;
            UINT64 readFence = 0;
        };

        Graphics::D3D12Backend &_backend;
        std::shared_ptr<SharedCopyQueueD3D12> _queue;
        Microsoft::WRL::ComPtr<ID3D12CommandAllocator> _allocator;
        Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> _list;

        Sources _painted; // newest paints, not copied yet
        Sources _copying; // read by the copy in flight
        // Set while the painted page has already missed a tick
        bool _pageHeld     = false;
        bool _activeLogged = false;
        AllocationRetry _retry;

        // An element's paints in a row whose texture did not open, when to try the next, and when to ask CEF for one
        struct Opening {
            int failures    = 0;
            ULONGLONG tryAt = 0;
            ULONGLONG askAt = 0;
        };
        Opening _pageOpening;
        Opening _popupOpening;

        // A page and its popup repaint apart, so both are kept while a popup is open
        Texture _page;
        Texture _popup;
        uint32_t _popupGeneration = 0;
        // Set while _popup holds the pixels of an earlier popup, which a running copy may still read
        bool _popupOutdated = false;

        // Guards what follows and every readFence. The render thread only touches the latest slot's texture.
        std::mutex _mutex;
        std::array<Staging, kStagingTextures> _staging;
        int _latest           = -1;
        bool _fresh           = false;
        int _copySlot         = -1;
        UINT64 _copyValue     = 0;
        ULONGLONG _copyIssued = 0;

        SharedCopyD3D12(Graphics::D3D12Backend &backend, std::shared_ptr<SharedCopyQueueD3D12> queue);

        // The allocator and list, the latter closed. Made anew when recording failed: such a list never resets again.
        bool CreateList();
        bool EnsureTexture(Texture &texture, UINT width, UINT height);
        // Drops what belongs to another popup than this one
        void FollowPopup(uint32_t generation);
        // Publishes a copy that has landed. False while one is still running. _mutex held.
        bool Land();

      public:
        // Null when the device refuses the copy's objects.
        [[nodiscard]] static std::unique_ptr<SharedCopyD3D12> Create(Graphics::D3D12Backend &backend);

        // Frees a copy nothing reads anymore. Otherwise (a shutdown) waits for the GPU, bounded, and leaks the copy when
        // that does not help: freeing what the GPU reads removes the device.
        static void Release(std::unique_ptr<SharedCopyD3D12> copy);

        // Pump thread, once the view is neither painted nor rendered anymore: whether the GPU is done with the copy.
        // Signals the copy queue again if its last Signal failed.
        [[nodiscard]] bool IsUnused();

        // Pump thread. Takes over CEF's texture, whose handle is only valid during the paint. |popupGeneration| is the
        // render handler's, here and in Update.
        void Paint(HANDLE handle, bool popup, uint32_t popupGeneration);

        // Pump thread, every tick: whether to have CEF paint the page or the popup again, because a texture did not open
        // and its paint is lost.
        [[nodiscard]] bool NeedsPaint(bool popup);

        // Pump thread, before the tick's Update: whether a page paint of an earlier tick is not copied yet. Asking CEF for
        // another frame then could have Chromium draw into the texture being read.
        [[nodiscard]] bool IsBehind();

        // Pump thread, every tick. Copies the newest paints unless the GPU still holds what that takes, in which case
        // they wait for a later tick. |popupAt| is where the popup sits over the page, null while none is open.
        void Update(const POINT *popupAt, uint32_t popupGeneration);

        // Render thread, between the backend's Begin and End. The newest landed frame, its texture in COMMON and left
        // alone until this frame has run; none when the last one was already handed out, unless |again|.
        [[nodiscard]] Frame Acquire(bool again);
    };
} // namespace Framework::GUI
