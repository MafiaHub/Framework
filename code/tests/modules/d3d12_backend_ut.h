/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include <graphics/backend/d3d12.h>

#include <chrono>
#include <dxgi1_4.h>
#include <memory>
#include <vector>

namespace D3D12BackendTests {
    // Stands in for the game's swapchain. After Free() it models freed memory: the game
    // destroyed it and kept ticking, and any call into it is a use-after-free.
    class FakeSwapChain final: public IDXGISwapChain3 {
        Microsoft::WRL::ComPtr<ID3D12Device> _device;
        Microsoft::WRL::ComPtr<ID3D12Resource> _buffer;
        DXGI_SWAP_CHAIN_DESC1 _desc {};
        bool _freed = false;

        HRESULT Touch() {
            if (_freed) {
                ++callsAfterFree;
            }
            return E_NOTIMPL;
        }

      public:
        int callsAfterFree = 0;
        // Not 0, the backend's default, so a cached index is told apart from none.
        UINT currentIndex = 1;

        FakeSwapChain(ID3D12Device *device, DXGI_FORMAT format, UINT width, UINT height): _device(device) {
            _desc.BufferCount      = 2;
            _desc.SampleDesc.Count = 1;
            _desc.SwapEffect       = DXGI_SWAP_EFFECT_FLIP_DISCARD;
            Resize(format, width, height);
        }

        // What ResizeBuffers does: same object, new buffers.
        void Resize(DXGI_FORMAT format, UINT width, UINT height) {
            _desc.Format = format;
            _desc.Width  = width;
            _desc.Height = height;

            D3D12_HEAP_PROPERTIES heap {};
            heap.Type = D3D12_HEAP_TYPE_DEFAULT;
            D3D12_RESOURCE_DESC texture {};
            texture.Dimension        = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
            texture.Width            = width;
            texture.Height           = height;
            texture.DepthOrArraySize = 1;
            texture.MipLevels        = 1;
            texture.Format           = format;
            texture.SampleDesc.Count = 1;
            texture.Flags            = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
            _buffer.Reset();
            _device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &texture, D3D12_RESOURCE_STATE_PRESENT, nullptr, IID_PPV_ARGS(&_buffer));
        }

        void Free() {
            _freed = true;
        }

        HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void **object) override {
            *object = nullptr;
            Touch();
            return E_NOINTERFACE;
        }
        ULONG STDMETHODCALLTYPE AddRef() override {
            Touch();
            return 1;
        }
        ULONG STDMETHODCALLTYPE Release() override {
            Touch();
            return 1;
        }

        HRESULT STDMETHODCALLTYPE GetDevice(REFIID riid, void **device) override {
            Touch();
            return _device.CopyTo(riid, device);
        }
        HRESULT STDMETHODCALLTYPE GetBuffer(UINT, REFIID riid, void **surface) override {
            Touch();
            return _buffer ? _buffer.CopyTo(riid, surface) : E_FAIL;
        }
        HRESULT STDMETHODCALLTYPE GetDesc(DXGI_SWAP_CHAIN_DESC *desc) override {
            Touch();
            *desc                   = {};
            desc->BufferCount       = _desc.BufferCount;
            desc->BufferDesc.Width  = _desc.Width;
            desc->BufferDesc.Height = _desc.Height;
            desc->BufferDesc.Format = _desc.Format;
            desc->SampleDesc        = _desc.SampleDesc;
            desc->SwapEffect        = _desc.SwapEffect;
            return S_OK;
        }
        HRESULT STDMETHODCALLTYPE GetDesc1(DXGI_SWAP_CHAIN_DESC1 *desc) override {
            Touch();
            *desc = _desc;
            return S_OK;
        }
        UINT STDMETHODCALLTYPE GetCurrentBackBufferIndex() override {
            Touch();
            return currentIndex;
        }

        // Not used by the backend.
        HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void *) override {
            return Touch();
        }
        HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown *) override {
            return Touch();
        }
        HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT *, void *) override {
            return Touch();
        }
        HRESULT STDMETHODCALLTYPE GetParent(REFIID, void **) override {
            return Touch();
        }
        HRESULT STDMETHODCALLTYPE Present(UINT, UINT) override {
            return Touch();
        }
        HRESULT STDMETHODCALLTYPE SetFullscreenState(BOOL, IDXGIOutput *) override {
            return Touch();
        }
        HRESULT STDMETHODCALLTYPE GetFullscreenState(BOOL *, IDXGIOutput **) override {
            return Touch();
        }
        HRESULT STDMETHODCALLTYPE ResizeBuffers(UINT, UINT, UINT, DXGI_FORMAT, UINT) override {
            return Touch();
        }
        HRESULT STDMETHODCALLTYPE ResizeTarget(const DXGI_MODE_DESC *) override {
            return Touch();
        }
        HRESULT STDMETHODCALLTYPE GetContainingOutput(IDXGIOutput **) override {
            return Touch();
        }
        HRESULT STDMETHODCALLTYPE GetFrameStatistics(DXGI_FRAME_STATISTICS *) override {
            return Touch();
        }
        HRESULT STDMETHODCALLTYPE GetLastPresentCount(UINT *) override {
            return Touch();
        }
        HRESULT STDMETHODCALLTYPE GetFullscreenDesc(DXGI_SWAP_CHAIN_FULLSCREEN_DESC *) override {
            return Touch();
        }
        HRESULT STDMETHODCALLTYPE GetHwnd(HWND *) override {
            return Touch();
        }
        HRESULT STDMETHODCALLTYPE GetCoreWindow(REFIID, void **) override {
            return Touch();
        }
        HRESULT STDMETHODCALLTYPE Present1(UINT, UINT, const DXGI_PRESENT_PARAMETERS *) override {
            return Touch();
        }
        BOOL STDMETHODCALLTYPE IsTemporaryMonoSupported() override {
            Touch();
            return FALSE;
        }
        HRESULT STDMETHODCALLTYPE GetRestrictToOutput(IDXGIOutput **) override {
            return Touch();
        }
        HRESULT STDMETHODCALLTYPE SetBackgroundColor(const DXGI_RGBA *) override {
            return Touch();
        }
        HRESULT STDMETHODCALLTYPE GetBackgroundColor(DXGI_RGBA *) override {
            return Touch();
        }
        HRESULT STDMETHODCALLTYPE SetRotation(DXGI_MODE_ROTATION) override {
            return Touch();
        }
        HRESULT STDMETHODCALLTYPE GetRotation(DXGI_MODE_ROTATION *) override {
            return Touch();
        }
        HRESULT STDMETHODCALLTYPE SetSourceSize(UINT, UINT) override {
            return Touch();
        }
        HRESULT STDMETHODCALLTYPE GetSourceSize(UINT *, UINT *) override {
            return Touch();
        }
        HRESULT STDMETHODCALLTYPE SetMaximumFrameLatency(UINT) override {
            return Touch();
        }
        HRESULT STDMETHODCALLTYPE GetMaximumFrameLatency(UINT *) override {
            return Touch();
        }
        HANDLE STDMETHODCALLTYPE GetFrameLatencyWaitableObject() override {
            Touch();
            return nullptr;
        }
        HRESULT STDMETHODCALLTYPE SetMatrixTransform(const DXGI_MATRIX_3X2_F *) override {
            return Touch();
        }
        HRESULT STDMETHODCALLTYPE GetMatrixTransform(DXGI_MATRIX_3X2_F *) override {
            return Touch();
        }
        HRESULT STDMETHODCALLTYPE CheckColorSpaceSupport(DXGI_COLOR_SPACE_TYPE, UINT *) override {
            return Touch();
        }
        HRESULT STDMETHODCALLTYPE SetColorSpace1(DXGI_COLOR_SPACE_TYPE) override {
            return Touch();
        }
        HRESULT STDMETHODCALLTYPE ResizeBuffers1(UINT, UINT, UINT, DXGI_FORMAT, UINT, const UINT *, IUnknown *const *) override {
            return Touch();
        }
    };

    struct Device {
        Microsoft::WRL::ComPtr<ID3D12Device> device;
        Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue;

        bool Create() {
            Microsoft::WRL::ComPtr<IDXGIFactory4> factory;
            Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
            if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) || FAILED(factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter)))) {
                return false;
            }
            if (FAILED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)))) {
                return false;
            }
            D3D12_COMMAND_QUEUE_DESC desc {};
            return SUCCEEDED(device->CreateCommandQueue(&desc, IID_PPV_ARGS(&queue)));
        }
    };

    // The backend on a queue the test can hold up, like a GPU that has fallen behind.
    struct Overlay {
        Device warp;
        Microsoft::WRL::ComPtr<ID3D12Fence> gate;
        std::unique_ptr<FakeSwapChain> chain;
        Framework::Graphics::D3D12Backend backend;
        // Frames Begin handed out while a list it promises has finished still ran.
        int handedOutInUse = 0;

        ~Overlay() {
            backend.Shutdown();
        }

        bool Create() {
            if (!warp.Create() || FAILED(warp.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&gate)))) {
                return false;
            }
            chain = std::make_unique<FakeSwapChain>(warp.device.Get(), DXGI_FORMAT_B8G8R8A8_UNORM, 64, 64);
            Framework::Graphics::RendererConfiguration opts {};
            opts.d3d12.swapchain    = chain.get();
            opts.d3d12.commandQueue = warp.queue.Get();
            return backend.Init(opts);
        }

        // One frame as a Present hook runs it. True when Begin handed it out.
        bool Frame(UINT index) {
            chain->currentIndex = index;
            backend.Begin();
            const bool acquired = backend.GetCurrentBackBuffer() != nullptr;
            handedOutInUse += acquired && backend.GetFrameFence()->GetCompletedValue() + backend.NumFramesInFlight() < backend.GetPendingFrameFenceValue();
            backend.End();
            return acquired;
        }

        // The queue runs nothing submitted after this until the gate reaches the value.
        void HoldUntil(UINT64 value) {
            warp.queue->Wait(gate.Get(), value);
        }

        bool ReleaseAndDrain() {
            gate->Signal(UINT64_MAX - 1);
            return backend.WaitForGpu();
        }
    };

    inline bool HasBackBuffer(const Framework::Graphics::D3D12Backend &backend, DXGI_FORMAT format, UINT width, UINT height) {
        UINT actualWidth  = 0;
        UINT actualHeight = 0;
        return backend.GetBackBufferFormat() == format && backend.GetBackBufferSize(actualWidth, actualHeight) && actualWidth == width && actualHeight == height;
    }
} // namespace D3D12BackendTests

MODULE(d3d12_backend, {
    IT("answers back buffer queries without touching a swapchain the game already freed", {
        D3D12BackendTests::Device warp;
        EQUALS(warp.Create(), true);

        D3D12BackendTests::FakeSwapChain chain(warp.device.Get(), DXGI_FORMAT_B8G8R8A8_UNORM, 1280, 720);
        Framework::Graphics::RendererConfiguration opts {};
        opts.d3d12.swapchain    = &chain;
        opts.d3d12.commandQueue = warp.queue.Get();

        Framework::Graphics::D3D12Backend backend;
        EQUALS(backend.Init(opts), true);
        EQUALS(D3D12BackendTests::HasBackBuffer(backend, DXGI_FORMAT_B8G8R8A8_UNORM, 1280, 720), true);

        // ResizeBuffers keeps the pointer; the next frame picks the change up.
        chain.Resize(DXGI_FORMAT_R10G10B10A2_UNORM, 1920, 1080);
        backend.Begin();
        const bool acquired = backend.GetCurrentBackBuffer() != nullptr;
        backend.End();
        // Drained before any check, so a failing one never frees what the queue still reads.
        const bool drained = backend.WaitForGpu();
        EQUALS(acquired, true);
        EQUALS(drained, true);
        EQUALS(D3D12BackendTests::HasBackBuffer(backend, DXGI_FORMAT_R10G10B10A2_UNORM, 1920, 1080), true);

        // The game frees its swapchain (exit, mode change) and keeps ticking before any Present.
        chain.Free();
        EQUALS(D3D12BackendTests::HasBackBuffer(backend, DXGI_FORMAT_R10G10B10A2_UNORM, 1920, 1080), true);
        EQUALS(backend.GetCurrentFrameIndex(), 1u);
        EQUALS(chain.callsAfterFree, 0);

        // The next Present hands over the replacement.
        D3D12BackendTests::FakeSwapChain replacement(warp.device.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT, 2560, 1440);
        backend.SetSwapChain(&replacement);
        EQUALS(D3D12BackendTests::HasBackBuffer(backend, DXGI_FORMAT_R16G16B16A16_FLOAT, 2560, 1440), true);

        backend.Shutdown();
        EQUALS(chain.callsAfterFree, 0);
    });

    // Each test below lets the queue run and drains it before any check can fail.

    IT("draws every present of 4x frame generation while the GPU is three game frames behind", {
        D3D12BackendTests::Overlay overlay;
        EQUALS(overlay.Create(), true);

        constexpr UINT64 kPresents = 60;
        constexpr UINT64 kBehind   = 4 * 3;
        std::vector<UINT64> lastList; // of ours, as of each present
        UINT64 drawn = 0;
        for (UINT64 present = 0; present < kPresents; ++present) {
            // The provider's queue goes on only once a later Present has returned: waiting in Begin would hang.
            overlay.HoldUntil(present + kBehind + 1);
            drawn += overlay.Frame(static_cast<UINT>(present % 2));
            lastList.push_back(overlay.backend.GetPendingFrameFenceValue() - 1);
            overlay.gate->Signal(present + 1);
            if (present >= kBehind) {
                overlay.backend.GetFrameFence()->SetEventOnCompletion(lastList[present - kBehind], nullptr);
            }
        }
        const bool drained = overlay.ReleaseAndDrain();

        EQUALS(drained, true);
        EQUALS(overlay.handedOutInUse, 0);
        EQUALS(drawn, kPresents);
    });

    IT("skips frames without waiting while the GPU is stuck, and draws again after it", {
        D3D12BackendTests::Overlay overlay;
        EQUALS(overlay.Create(), true);
        const int contexts = overlay.backend.NumFramesInFlight();

        overlay.HoldUntil(1);
        const auto start = std::chrono::steady_clock::now();
        int acquired     = 0;
        for (int i = 0; i < contexts * 4; ++i) {
            acquired += overlay.Frame(static_cast<UINT>(i % 2));
        }
        const auto stuckMs = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
        const bool drained = overlay.ReleaseAndDrain();
        int resumed        = 0;
        for (int i = 0; i < contexts; ++i) {
            resumed += overlay.Frame(static_cast<UINT>(i % 2));
        }
        const bool idle = overlay.backend.WaitForGpu();

        EQUALS(drained, true);
        EQUALS(idle, true);
        EQUALS(overlay.handedOutInUse, 0);
        EQUALS(acquired, contexts);
        LESSER(stuckMs, 1000);
        EQUALS(resumed, contexts);
    });

    IT("holds the command queue from Init to Shutdown, as the game may free its own first", {
        D3D12BackendTests::Overlay freedFirst;
        EQUALS(freedFirst.Create(), true);
        const bool held    = freedFirst.warp.queue.Reset() > 0;
        const bool drained = held && freedFirst.backend.WaitForGpu();
        EQUALS(held, true);
        EQUALS(drained, true);

        D3D12BackendTests::Overlay freedLast;
        EQUALS(freedLast.Create(), true);
        freedLast.backend.Shutdown();
        EQUALS(freedLast.warp.queue.Reset(), 0ul);
    });

    IT("draws on a replacement swapchain with more buffers than the first", {
        D3D12BackendTests::Overlay overlay;
        EQUALS(overlay.Create(), true);
        const bool acquired = overlay.Frame(5);
        const bool drained  = overlay.backend.WaitForGpu();
        EQUALS(acquired, true);
        EQUALS(drained, true);
    });

    IT("draws again after a command list that failed to close", {
        D3D12BackendTests::Overlay overlay;
        EQUALS(overlay.Create(), true);

        overlay.backend.Begin();
        auto *broken = overlay.backend.GetGraphicsCommandList();
        D3D12_RESOURCE_BARRIER barrier {}; // of no resource, which Close answers with an error
        barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
        broken->ResourceBarrier(1, &barrier);
        overlay.backend.End();
        int drawn    = 0;
        bool drained = true;
        for (int i = 0; i < overlay.backend.NumFramesInFlight() + 1; ++i) {
            drawn += overlay.Frame(static_cast<UINT>(i % 2));
            // Each one, or a slow WARP falls a whole ring behind and a frame is skipped
            drained = overlay.backend.WaitForGpu() && drained;
        }

        // A frame is handed out and signalled even when its list is dropped, so the GPU itself shows that one ran
        D3D12_HEAP_PROPERTIES heap {};
        heap.Type = D3D12_HEAP_TYPE_READBACK;
        D3D12_RESOURCE_DESC desc {};
        desc.Dimension        = D3D12_RESOURCE_DIMENSION_BUFFER;
        desc.Width            = sizeof(UINT);
        desc.Height           = 1;
        desc.DepthOrArraySize = 1;
        desc.MipLevels        = 1;
        desc.SampleDesc.Count = 1;
        desc.Layout           = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        Microsoft::WRL::ComPtr<ID3D12Resource> written;
        overlay.warp.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&written));
        overlay.backend.Begin();
        Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList2> list;
        overlay.backend.GetGraphicsCommandList()->QueryInterface(IID_PPV_ARGS(&list));
        const D3D12_WRITEBUFFERIMMEDIATE_PARAMETER write {written->GetGPUVirtualAddress(), 42};
        list->WriteBufferImmediate(1, &write, nullptr);
        overlay.backend.End();
        drained      = overlay.backend.WaitForGpu() && drained;
        void *mapped = nullptr;
        written->Map(0, nullptr, &mapped);
        const UINT ran = *static_cast<const UINT *>(mapped);
        written->Unmap(0, nullptr);

        EQUALS(drained, true);
        EQUALS(drawn, overlay.backend.NumFramesInFlight() + 1);
        EQUALS(ran, 42u);
        EQUALS(overlay.backend.GetFrameFence()->GetCompletedValue(), overlay.backend.GetPendingFrameFenceValue() - 1);
    });

    IT("stops drawing once the device is removed", {
        D3D12BackendTests::Overlay overlay;
        EQUALS(overlay.Create(), true);
        Microsoft::WRL::ComPtr<ID3D12Device5> device;
        EQUALS(SUCCEEDED(overlay.warp.device.As(&device)), true);

        const bool before = overlay.Frame(0);
        device->RemoveDevice();
        const bool after = overlay.Frame(1);

        EQUALS(before, true);
        EQUALS(after, false);
    });
});
