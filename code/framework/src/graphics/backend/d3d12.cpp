/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2023, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "d3d12.h"

#include <logging/logger.h>
#include <utils/process_shutdown.h>

#include <wrl/client.h>

namespace Framework::Graphics {
    bool D3D12Backend::Init(const Framework::Graphics::RendererConfiguration &opts) {
        const auto swapChain    = opts.d3d12.swapchain;
        const auto commandQueue = opts.d3d12.commandQueue;
        _context                = opts.d3d12.deviceContext;
        // #1 get device from swapchain (maybe different device)
        Microsoft::WRL::ComPtr<ID3D12Device> deviceGuard;
        if (FAILED(swapChain->GetDevice(IID_PPV_ARGS(&deviceGuard)))) {
            return false;
        }
        ID3D12Device *pD3DDevice = deviceGuard.Get();

        _swapChain    = swapChain;
        _commandQueue = commandQueue;

        // #2 get count of buffers and the description the game thread reads
        {
            DXGI_SWAP_CHAIN_DESC1 desc {};
            if (FAILED(swapChain->GetDesc1(&desc))) {
                return false;
            }
            _frameBufferCount = desc.BufferCount;

            _frameContext.clear();
            _frameContext.resize(kFramesInFlight);

            std::lock_guard lock(_backBufferDescMutex);
            _backBufferDesc = {desc.Format, desc.Width, desc.Height, D3D12UICompositor::OutputOf(desc.Format, _outputColorSpace.load(std::memory_order_relaxed))};
        }

        // #3 create srv heap
        {
            D3D12_DESCRIPTOR_HEAP_DESC desc {};
            desc.Type           = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
            desc.NumDescriptors = _frameBufferCount + kExtraSrvSlots;
            desc.Flags          = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;

            if (pD3DDevice->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&_srvHeap)) != S_OK) {
                return false;
            }

            // Manage slots that are not reserved for ImGui and headroom
            _srvDescriptorSize = pD3DDevice->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
            _srvHeapSize       = desc.NumDescriptors;
            _srvSlotInUse.assign(_srvHeapSize, false);
            _freeSrvSlots.clear();
            const auto extraSrvStart = _frameBufferCount - 1;
            for (UINT i = kExtraSrvSlots; i > 0; i--) {
                _freeSrvSlots.push_back(extraSrvStart + i);
            }
        }

        // #3 create rtv heap
        {
            D3D12_DESCRIPTOR_HEAP_DESC desc {};
            desc.Type           = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
            desc.NumDescriptors = kFramesInFlight;
            desc.Flags          = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
            desc.NodeMask       = 1;

            if (pD3DDevice->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&_rtvHeap)) != S_OK) {
                return false;
            }

            const auto rtvDescriptorSize          = pD3DDevice->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
            D3D12_CPU_DESCRIPTOR_HANDLE rtvHandle = _rtvHeap->GetCPUDescriptorHandleForHeapStart();

            // reserve one RTV slot per frame; the back buffer is bound fresh in Begin()
            for (UINT i = 0; i < kFramesInFlight; i++) {
                _frameContext[i]._mainRenderTargetDescriptor = rtvHandle;
                rtvHandle.ptr += rtvDescriptorSize;
            }
        }

        {
            for (size_t i = 0; i < kFramesInFlight; i++) {
                if (pD3DDevice->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&_frameContext[i]._commandAllocator)) != S_OK) {
                    return false;
                }
            }

            if (pD3DDevice->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, _frameContext[0]._commandAllocator, nullptr, IID_PPV_ARGS(&_commandList)) != S_OK || _commandList->Close() != S_OK) {
                return false;
            }
        }

        if (FAILED(pD3DDevice->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&_frameFence)))) {
            return false;
        }
        _frameFenceValue = 0;

        _device = deviceGuard.Detach();

        Framework::Logging::GetLogger(FRAMEWORK_INNER_GRAPHICS)->info("D3D12 device {}", fmt::ptr(_device));
        return true;
    }

    void D3D12Backend::Shutdown() {
        _premultipliedImage = D3D12Image {};
        // release objects; Init can fail partway through, so any of these may
        // still be null
        if (_currentBackBuffer) {
            _currentBackBuffer->Release();
            _currentBackBuffer = nullptr;
        }
        if (_rtvHeap) {
            _rtvHeap->Release();
            _rtvHeap = nullptr;
        }
        if (_srvHeap) {
            _srvHeap->Release();
            _srvHeap = nullptr;
        }
        if (_frameFence) {
            _frameFence->Release();
            _frameFence = nullptr;
        }
        if (_commandList) {
            _commandList->Release();
            _commandList = nullptr;
        }
        for (auto &frameContext : _frameContext) {
            if (frameContext._commandAllocator) {
                frameContext._commandAllocator->Release();
                frameContext._commandAllocator = nullptr;
            }
        }
        _commandQueue.Reset();
        if (_device) {
            _device->Release();
            _device = nullptr;
        }
    }

    void D3D12Backend::SetSwapChain(IDXGISwapChain3 *swapChain) {
        _swapChain = swapChain;
        RefreshBackBufferDesc();
    }

    void D3D12Backend::RefreshBackBufferDesc() {
        // On a failed read keep the last good values: an UNKNOWN format would rebuild ImGui's pipeline for nothing.
        DXGI_SWAP_CHAIN_DESC1 desc {};
        if (!_swapChain || FAILED(_swapChain->GetDesc1(&desc))) {
            return;
        }
        std::lock_guard lock(_backBufferDescMutex);
        _backBufferDesc = {desc.Format, desc.Width, desc.Height, D3D12UICompositor::OutputOf(desc.Format, _outputColorSpace.load(std::memory_order_relaxed))};
    }

    void D3D12Backend::Begin() {
        // Every frame: ResizeBuffers keeps the pointer, and a new swapchain can reuse a freed one's address.
        RefreshBackBufferDesc();

        _currentFrameIndex = _swapChain->GetCurrentBackBufferIndex();

        // A removed device completes every fence with UINT64_MAX.
        const UINT64 finished = _frameFence->GetCompletedValue();
        if (finished == UINT64_MAX) {
            if (!_removedLogged) {
                _removedLogged = true;
                Framework::Logging::GetLogger(FRAMEWORK_INNER_GRAPHICS)->error("D3D12Backend::Begin, device removed ({:#x}); the overlay stops drawing", static_cast<unsigned>(_device->GetDeviceRemovedReason()));
            }
            return;
        }
        // The next End makes up for a Signal that failed, but after a whole ring of them this frame, and with it that End, would never come
        if (_signalOwed) {
            _signalOwed = FAILED(_commandQueue->Signal(_frameFence, _frameFenceValue));
        }
        // Skipped, not waited for: a frame generation provider presents from its own thread, and the
        // queue may be waiting for that thread.
        const bool busy = finished + kFramesInFlight < GetPendingFrameFenceValue();
        _skippedFrames += busy;
        if (const UINT64 now = GetTickCount64(); _skippedFrames > 0 && now - _skipsLoggedAt >= 60'000) {
            Framework::Logging::GetLogger(FRAMEWORK_INNER_GRAPHICS)->warn("D3D12Backend::Begin, {} overlay frames skipped, the GPU still ran the one {} frames back", _skippedFrames, kFramesInFlight);
            _skippedFrames = 0;
            _skipsLoggedAt = now;
        }
        if (busy) {
            return;
        }
        const auto &currentFrameContext = CurrentFrameContext();
        if (FAILED(currentFrameContext._commandAllocator->Reset())) {
            Framework::Logging::GetLogger(FRAMEWORK_INNER_GRAPHICS)->error("D3D12Backend::Begin, command allocator Reset failed; skipping frame");
            return;
        }

        // acquire the back buffer fresh, release in End(); never held across
        // frames so our ref doesn't block the game's ResizeBuffers
        _currentBackBuffer = nullptr;
        if (FAILED(_swapChain->GetBuffer(_currentFrameIndex, IID_PPV_ARGS(&_currentBackBuffer)))) {
            _currentBackBuffer = nullptr;
            Framework::Logging::GetLogger(FRAMEWORK_INNER_GRAPHICS)->error("D3D12Backend::Begin, GetBuffer failed; skipping frame");
            return;
        }
        _device->CreateRenderTargetView(_currentBackBuffer, nullptr, currentFrameContext._mainRenderTargetDescriptor);

        _barrier.Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        _barrier.Flags                  = D3D12_RESOURCE_BARRIER_FLAG_NONE;
        _barrier.Transition.pResource   = _currentBackBuffer;
        _barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        _barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
        _barrier.Transition.StateAfter  = D3D12_RESOURCE_STATE_RENDER_TARGET;

        // A list whose Close failed never resets again, so a new one takes its place
        if (FAILED(_commandList->Reset(currentFrameContext._commandAllocator, nullptr))) {
            ID3D12GraphicsCommandList *list = nullptr;
            if (FAILED(_device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, currentFrameContext._commandAllocator, nullptr, IID_PPV_ARGS(&list)))) {
                Framework::Logging::GetLogger(FRAMEWORK_INNER_GRAPHICS)->error("D3D12Backend::Begin, command list Reset failed; skipping frame");
                _currentBackBuffer->Release();
                _currentBackBuffer = nullptr;
                return;
            }
            _commandList->Release();
            _commandList = list;
        }
        _commandList->ResourceBarrier(1, &_barrier);
        _commandList->OMSetRenderTargets(1, &currentFrameContext._mainRenderTargetDescriptor, FALSE, nullptr);
        _commandList->SetDescriptorHeaps(1, &_srvHeap);
    }

    void D3D12Backend::End() {
        if (!_currentBackBuffer) {
            return; // Begin() failed to acquire this frame
        }

        _barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
        _barrier.Transition.StateAfter  = D3D12_RESOURCE_STATE_PRESENT;
        _commandList->ResourceBarrier(1, &_barrier);
        if (SUCCEEDED(_commandList->Close())) {
            _commandQueue->ExecuteCommandLists(1, (ID3D12CommandList **)&_commandList);
        }
        else {
            // Executing a command list that failed to close is invalid.
            Framework::Logging::GetLogger(FRAMEWORK_INNER_GRAPHICS)->error("D3D12Backend::End, command list Close failed; dropping frame");
        }
        // Signalled even for a dropped frame, so a value handed out is always reached.
        _signalOwed = FAILED(_commandQueue->Signal(_frameFence, ++_frameFenceValue));

        // Drop our per-frame reference; the swapchain still owns the buffer.
        _currentBackBuffer->Release();
        _currentBackBuffer = nullptr;
    }

    void D3D12Backend::Update() {}

    int D3D12Backend::NumFramesInFlight() const {
        return kFramesInFlight;
    }

    DXGI_FORMAT D3D12Backend::GetBackBufferFormat() const {
        std::lock_guard lock(_backBufferDescMutex);
        return _backBufferDesc.format;
    }

    D3D12UICompositor::Output D3D12Backend::GetUIOutput() const {
        std::lock_guard lock(_backBufferDescMutex);
        return _backBufferDesc.uiOutput;
    }

    bool D3D12Backend::GetBackBufferSize(UINT &width, UINT &height) const {
        std::lock_guard lock(_backBufferDescMutex);
        if (_backBufferDesc.width == 0 || _backBufferDesc.height == 0) {
            return false;
        }
        width  = _backBufferDesc.width;
        height = _backBufferDesc.height;
        return true;
    }

    int D3D12Backend::AllocateSRVSlot() {
        std::lock_guard<std::mutex> lock(_srvMutex);
        if (!_srvHeap) {
            Framework::Logging::GetLogger(FRAMEWORK_INNER_GRAPHICS)->error("D3D12Backend::AllocateSRVSlot, no descriptor heap");
            return -1;
        }
        if (_freeSrvSlots.empty()) {
            Framework::Logging::GetLogger(FRAMEWORK_INNER_GRAPHICS)->error("D3D12Backend::AllocateSRVSlot, heap exhausted");
            return -1;
        }
        const auto slot = _freeSrvSlots.back();
        _freeSrvSlots.pop_back();
        _srvSlotInUse[slot] = true;
        return static_cast<int>(slot);
    }

    void D3D12Backend::FreeSRVSlot(int slot) {
        std::lock_guard<std::mutex> lock(_srvMutex);
        // reject out-of-pool indices and double-frees so a bad id can never
        // re-enter the free list and alias a live slot
        if (slot < static_cast<int>(_frameBufferCount) || slot >= static_cast<int>(_srvHeapSize)) {
            Framework::Logging::GetLogger(FRAMEWORK_INNER_GRAPHICS)->error("D3D12Backend::FreeSRVSlot, slot {} out of pool range", slot);
            return;
        }
        if (!_srvSlotInUse[slot]) {
            Framework::Logging::GetLogger(FRAMEWORK_INNER_GRAPHICS)->error("D3D12Backend::FreeSRVSlot, slot {} not allocated", slot);
            return;
        }
        _srvSlotInUse[slot] = false;
        _freeSrvSlots.push_back(static_cast<UINT>(slot));
    }

    D3D12_CPU_DESCRIPTOR_HANDLE D3D12Backend::GetSRVSlotCPUHandle(int slot) const {
        if (!_srvHeap || slot < 0 || slot >= static_cast<int>(_srvHeapSize)) {
            return {};
        }
        auto handle = _srvHeap->GetCPUDescriptorHandleForHeapStart();
        handle.ptr += static_cast<SIZE_T>(slot) * _srvDescriptorSize;
        return handle;
    }

    D3D12_GPU_DESCRIPTOR_HANDLE D3D12Backend::GetSRVSlotGPUHandle(int slot) const {
        if (!_srvHeap || slot < 0 || slot >= static_cast<int>(_srvHeapSize)) {
            return {};
        }
        auto handle = _srvHeap->GetGPUDescriptorHandleForHeapStart();
        handle.ptr += static_cast<UINT64>(slot) * _srvDescriptorSize;
        return handle;
    }

    size_t D3D12Backend::GetFreeSRVSlotCount() const {
        std::lock_guard<std::mutex> lock(_srvMutex);
        return _freeSrvSlots.size();
    }

    bool D3D12Backend::WaitForGpu() {
        if (!_commandQueue || !_device) {
            return true; // nothing to drain
        }

        // teardown: device/queue are gone, so the fence can't signal; freeing is
        // safe since in-flight work died with the queue's threads
        if (Framework::Utils::IsProcessShutdownInProgress()) {
            return true;
        }

        Microsoft::WRL::ComPtr<ID3D12Fence> fence;
        if (FAILED(_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)))) {
            Framework::Logging::GetLogger(FRAMEWORK_INNER_GRAPHICS)->error("D3D12Backend::WaitForGpu, CreateFence failed");
            return false;
        }

        const HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!event) {
            Framework::Logging::GetLogger(FRAMEWORK_INNER_GRAPHICS)->error("D3D12Backend::WaitForGpu, CreateEvent failed");
            return false;
        }

        bool drained = false;
        if (FAILED(_commandQueue->Signal(fence.Get(), 1))) {
            // likely device removed; can't confirm the drain, so report failure
            Framework::Logging::GetLogger(FRAMEWORK_INNER_GRAPHICS)->error("D3D12Backend::WaitForGpu, queue Signal failed (device removed?)");
        }
        else if (fence->GetCompletedValue() >= 1) {
            drained = true;
        }
        else if (SUCCEEDED(fence->SetEventOnCompletion(1, event))) {
            // a live GPU signals in single-digit ms; a timeout means a wedged
            // queue, exactly when freeing its resources is unsafe — so fail
            if (WaitForSingleObject(event, 500) == WAIT_OBJECT_0 || fence->GetCompletedValue() >= 1) {
                drained = true;
            }
            else {
                Framework::Logging::GetLogger(FRAMEWORK_INNER_GRAPHICS)->error("D3D12Backend::WaitForGpu, fence wait timed out");
            }
        }
        else {
            Framework::Logging::GetLogger(FRAMEWORK_INNER_GRAPHICS)->error("D3D12Backend::WaitForGpu, SetEventOnCompletion failed");
        }
        CloseHandle(event);
        return drained;
    }
} // namespace Framework::Graphics
