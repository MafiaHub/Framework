/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2023, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "backend.h"
#include "d3d12_image.h"

#include "d3d12_ui_compositor.h"

#include <atomic>
#include <memory>
#include <mutex>
#include <vector>

namespace Framework::Graphics {
    class D3D12Backend final: public Backend<ID3D12Device *, ID3D12DeviceContext *, IDXGISwapChain3 *, ID3D12CommandQueue *> {
      public:
        // Shader-visible SRV slots reserved past the ImGui font descriptors,
        // handed to web views via AllocateSRVSlot.
        static constexpr UINT kExtraSrvSlots = 64;

        // Overlay lists that can be on the GPU at once. Not the back buffer count: our lists queue behind
        // the game's work, and frame generation presents up to 6 times per game frame. Enough for a GPU
        // 3 game frames behind (18), plus one more game frame.
        static constexpr UINT kFramesInFlight = 24;

      private:
        // Valid only on the render thread, inside Present: the game can free its swapchain
        // (exit, mode change) and keep ticking before a Present hands us the replacement.
        IDXGISwapChain3 *_swapChain             = nullptr;
        UINT _frameBufferCount                  = 0;
        UINT _currentFrameIndex                 = 0;
        ID3D12DescriptorHeap *_rtvHeap          = nullptr;
        ID3D12DescriptorHeap *_srvHeap          = nullptr;
        ID3D12GraphicsCommandList *_commandList = nullptr;
        // Held: the game, or a frame generation provider, can free it before the last WaitForGpu().
        Microsoft::WRL::ComPtr<ID3D12CommandQueue> _commandQueue;

        // Signalled on the game's queue after each overlay list, so resources a
        // frame reads can be held until that frame has run.
        ID3D12Fence *_frameFence = nullptr;
        std::atomic<UINT64> _frameFenceValue {0}; // the GUI reads it on the game thread
        bool _signalOwed      = false;
        bool _removedLogged   = false;
        UINT _skippedFrames   = 0; // since the last log of them
        UINT64 _skipsLoggedAt = 0;

        UINT _srvDescriptorSize = 0;
        UINT _srvHeapSize       = 0;
        std::vector<UINT> _freeSrvSlots;
        std::vector<bool> _srvSlotInUse;
        mutable std::mutex _srvMutex;

        struct FrameContext {
            ID3D12CommandAllocator *_commandAllocator = nullptr;
        };

        // A ring advanced by each submitted list, so a context's last list is the one kFramesInFlight back.
        std::vector<FrameContext> _frameContext;
        // One is enough: a list records an RTV's contents when it is bound, so Begin() may rewrite it for the next frame.
        D3D12_CPU_DESCRIPTOR_HANDLE _renderTargetDescriptor {};
        D3D12_RESOURCE_BARRIER _barrier {};

        // acquired fresh in Begin(), released in End(); never held across frames
        // so the game can resize/recreate the swapchain freely
        ID3D12Resource *_currentBackBuffer = nullptr;
        D3D12Image _premultipliedImage;

        // The swapchain's description, read on the render thread for the game thread.
        struct BackBufferDesc {
            DXGI_FORMAT format                 = DXGI_FORMAT_UNKNOWN;
            UINT width                         = 0;
            UINT height                        = 0;
            D3D12UICompositor::Output uiOutput = D3D12UICompositor::Output::Sdr;
        };
        BackBufferDesc _backBufferDesc;
        mutable std::mutex _backBufferDescMutex;
        std::atomic<DXGI_COLOR_SPACE_TYPE> _outputColorSpace {DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709};

        void RefreshBackBufferDesc();
        const FrameContext &CurrentFrameContext() const {
            return _frameContext[_frameFenceValue % kFramesInFlight];
        }

      public:
        bool Init(const Framework::Graphics::RendererConfiguration &opts) override;
        void Shutdown() override;
        void Update() override;
        // Never waits. GetCurrentBackBuffer() is set after it only when every overlay list submitted
        // NumFramesInFlight() or more frames ago has finished on the GPU; otherwise the frame is skipped.
        void Begin();
        void End();
        int NumFramesInFlight() const;

        // Render thread only. Repoint after the game recreates its swapchain (fullscreen / mode toggles).
        IDXGISwapChain3 *GetSwapChain() const {
            return _swapChain;
        }
        void SetSwapChain(IDXGISwapChain3 *swapChain);

        // Bounded, shader-visible SRV slot pool shared with ImGui's heap (so handles
        // double as ImTextureID). AllocateSRVSlot returns -1 when exhausted; the
        // getters return a null handle for any out-of-range slot.
        int AllocateSRVSlot();

        // Frees an SRV slot from a given slot handle
        void FreeSRVSlot(int slot);

        // Retrieves a CPU Descriptor handle from a given @p slot handle
        D3D12_CPU_DESCRIPTOR_HANDLE GetSRVSlotCPUHandle(int slot) const;

        // Retrieves a GPU Descriptor handle from a given @p slot handle
        D3D12_GPU_DESCRIPTOR_HANDLE GetSRVSlotGPUHandle(int slot) const;

        // Returns number of free SRV slots
        size_t GetFreeSRVSlotCount() const;

        // TODO: Backend not implemented yet
        void BeginDrawing() {}
        void EndDrawing() {}
        void BindTexture(uint8_t texture_unit, uint32_t texture_id) {}
        void BindRenderBuffer(uint32_t render_buffer_id) {}
        void ClearRenderBuffer(uint32_t render_buffer_id) {}
        void DrawGeometry(uint32_t geometry_id, uint32_t indices_count, uint32_t indices_offset, const GPUState &state) {}
        void CreateTexture(uint32_t texture_id, Bitmap bitmap) {};
        void UpdateTexture(uint32_t texture_id, Bitmap bitmap) {};
        void DestroyTexture(uint32_t texture_id) {};
        void CreateRenderBuffer(uint32_t render_buffer_id, const RenderBuffer &buffer) {};
        void DestroyRenderBuffer(uint32_t render_buffer_id) {};
        void CreateGeometry(uint32_t geometry_id, const VertexBuffer &vertices, const IndexBuffer &indices) {};
        void UpdateGeometry(uint32_t geometry_id, const VertexBuffer &vertices, const IndexBuffer &indices) {};
        void DestroyGeometry(uint32_t geometry_id) {};
        void SetViewport(uint32_t width, uint32_t height) {};
        glm::mat4 ApplyProjection(const glm::mat4 &transform, float screen_width, float screen_height) {
            return {};
        };
        ID3D12DescriptorHeap *GetSRVHeap() const {
            return _srvHeap;
        }

        ID3D12CommandQueue *GetCommandQueue() const {
            return _commandQueue.Get();
        }

        ID3D12Fence *GetFrameFence() const {
            return _frameFence;
        }

        // The value End() signals once the list being recorded now has executed.
        UINT64 GetPendingFrameFenceValue() const {
            return _frameFenceValue + 1;
        }

        ID3D12GraphicsCommandList *GetGraphicsCommandList() const {
            return _commandList;
        }

        // The back buffer index the last Begin() read. Says nothing about which frames the GPU has
        // finished: track a per-frame resource with GetPendingFrameFenceValue().
        UINT GetCurrentFrameIndex() const {
            return _currentFrameIndex;
        }

        // Any thread. As of the last Init, SetSwapChain or Begin; never reads the swapchain.
        DXGI_FORMAT GetBackBufferFormat() const;
        bool GetBackBufferSize(UINT &width, UINT &height) const;

        // Any thread. The color space the host set on the swapchain (IDXGISwapChain3::SetColorSpace1),
        // which DXGI cannot report back: a PQ one on a 10-bit buffer makes the overlay HDR10.
        // Takes effect at the next Begin.
        void SetOutputColorSpace(DXGI_COLOR_SPACE_TYPE colorSpace) {
            _outputColorSpace.store(colorSpace, std::memory_order_relaxed);
        }
        // Any thread. How the overlay reaches the back buffer, as of the last Begin.
        D3D12UICompositor::Output GetUIOutput() const;

        D3D12Image &GetPremultipliedImage() {
            return _premultipliedImage;
        }

        ID3D12Resource *GetCurrentBackBuffer() const {
            return _currentBackBuffer;
        }

        D3D12_CPU_DESCRIPTOR_HANDLE GetCurrentRenderTarget() const {
            return _renderTargetDescriptor;
        }

        // Drain the GPU queue before freeing resources in-flight lists may use.
        // Returns false if the drain can't be confirmed (caller should keep the
        // resources); returns true during teardown, where freeing is always safe.
        [[nodiscard]] bool WaitForGpu();
    };
} // namespace Framework::Graphics
