/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "shared_copy_d3d12.h"

#include "graphics/backend/d3d12.h"
#include "graphics/backend/d3d12_barrier.h"
#include "logging/logger.h"
#include "utils/process_shutdown.h"
#include "utils/profiler.h"

#include <algorithm>
#include <utility>

namespace Framework::GUI {
    namespace {
        constexpr ULONGLONG kLateCopyMs = 1000;

        // A texture that does not open is tried again soon, then slowly: one from another adapter never does (see
        // use-adapter-luid), but a paint can also meet a GPU process that is restarting or a device short of memory.
        // Drawing this one view on the CPU instead is not possible: CEF fixes shared textures when it makes the browser.
        constexpr int kQuickOpenTries         = 4;
        constexpr ULONGLONG kQuickOpenRetryMs = 250;
        constexpr ULONGLONG kOpenRetryMs      = 1000;
    } // namespace

    Microsoft::WRL::ComPtr<ID3D12Resource> CreatePageTextureD3D12(ID3D12Device *device, UINT width, UINT height, D3D12_RESOURCE_STATES state) {
        D3D12_HEAP_PROPERTIES heap {};
        heap.Type = D3D12_HEAP_TYPE_DEFAULT;

        D3D12_RESOURCE_DESC desc {};
        desc.Dimension        = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        desc.Width            = width;
        desc.Height           = height;
        desc.DepthOrArraySize = 1;
        desc.MipLevels        = 1;
        desc.Format           = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.Layout           = D3D12_TEXTURE_LAYOUT_UNKNOWN;

        Microsoft::WRL::ComPtr<ID3D12Resource> texture;
        (void)device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, state, nullptr, IID_PPV_ARGS(&texture));
        return texture;
    }

    bool WaitForFenceD3D12(ID3D12Fence *fence, UINT64 value, ULONGLONG deadline) {
        if (fence->GetCompletedValue() >= value) {
            return true;
        }
        const HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!event) {
            return false;
        }
        if (SUCCEEDED(fence->SetEventOnCompletion(value, event))) {
            const ULONGLONG now = GetTickCount64();
            WaitForSingleObject(event, now < deadline ? static_cast<DWORD>(deadline - now) : 0);
        }
        CloseHandle(event);
        // The fence decides, not the event: a timed-out wait leaves its registration armed
        return fence->GetCompletedValue() >= value;
    }

    std::shared_ptr<SharedCopyQueueD3D12> SharedCopyQueueD3D12::Get(ID3D12Device *device) {
        // Views can be made from more than one thread
        static std::mutex mutex;
        static std::weak_ptr<SharedCopyQueueD3D12> current;
        std::scoped_lock lock(mutex);
        if (auto shared = current.lock(); shared && shared->device.Get() == device) {
            return shared;
        }

        auto shared    = std::make_shared<SharedCopyQueueD3D12>();
        shared->device = device;
        // DIRECT, not COPY: D3D12's validation rejects the popup's region copy on a COPY list, and with the GPU saturated
        // a copy on this queue still lands well within a frame
        D3D12_COMMAND_QUEUE_DESC desc {};
        desc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        if (FAILED(device->CreateCommandQueue(&desc, IID_PPV_ARGS(&shared->queue))) || FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&shared->fence)))) {
            return nullptr;
        }
        current = shared;
        return shared;
    }

    SharedCopyD3D12::SharedCopyD3D12(Graphics::D3D12Backend &backend, std::shared_ptr<SharedCopyQueueD3D12> queue): _backend(backend), _queue(std::move(queue)) {}

    std::unique_ptr<SharedCopyD3D12> SharedCopyD3D12::Create(Graphics::D3D12Backend &backend) {
        auto *device = backend.GetDevice();
        auto queue   = device ? SharedCopyQueueD3D12::Get(device) : nullptr;
        if (!queue) {
            return nullptr;
        }
        std::unique_ptr<SharedCopyD3D12> copy(new SharedCopyD3D12(backend, std::move(queue)));
        return copy->CreateList() ? std::move(copy) : nullptr;
    }

    bool SharedCopyD3D12::CreateList() {
        auto *device = _queue->device.Get();
        _list.Reset();
        return SUCCEEDED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&_allocator))) && SUCCEEDED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, _allocator.Get(), nullptr, IID_PPV_ARGS(&_list))) && SUCCEEDED(_list->Close());
    }

    bool SharedCopyD3D12::IsUnused() {
        if (!_queue->signalled) {
            _queue->Signal();
        }
        std::scoped_lock lock(_mutex);
        const auto frames = _backend.GetFrameFence()->GetCompletedValue();
        return _queue->fence->GetCompletedValue() >= _copyValue && std::ranges::all_of(_staging, [frames](const Staging &staging) {
            return staging.readFence <= frames;
        });
    }

    void SharedCopyD3D12::Release(std::unique_ptr<SharedCopyD3D12> copy) {
        // The queues died with the process's other threads
        if (copy->IsUnused() || Utils::IsProcessShutdownInProgress()) {
            return;
        }
        UINT64 lastCopy = 0;
        UINT64 lastRead = 0;
        {
            std::scoped_lock lock(copy->_mutex);
            lastCopy = copy->_copyValue;
            for (const Staging &staging : copy->_staging) {
                lastRead = std::max(lastRead, staging.readFence);
            }
        }
        const auto deadline = GetTickCount64() + kReleaseTimeoutMsD3D12;
        const bool done     = copy->_queue->signalled && WaitForFenceD3D12(copy->_queue->fence.Get(), lastCopy, deadline) && WaitForFenceD3D12(copy->_backend.GetFrameFence(), lastRead, deadline);
        if (!done && !copy->IsUnused()) {
            Framework::Logging::GetLogger("Web")->warn("ViewD3D12: GPU still uses the shared copies, leaking them (teardown)");
            (void)copy.release();
        }
    }

    bool SharedCopyD3D12::EnsureTexture(Texture &texture, UINT width, UINT height) {
        if (texture.resource && texture.width == width && texture.height == height) {
            return true;
        }
        texture = {};

        // Rests in COMMON between submissions, so the game's list can promote it to
        // COPY_SOURCE implicitly and it decays back once that list has run.
        texture.resource = CreatePageTextureD3D12(_queue->device.Get(), width, height, D3D12_RESOURCE_STATE_COMMON);
        if (!texture.resource) {
            if (_retry.Fail()) {
                Framework::Logging::GetLogger("Web")->error("ViewD3D12: failed to create shared copy texture {}x{}", width, height);
            }
            return false;
        }
        texture.width  = width;
        texture.height = height;
        return true;
    }

    bool SharedCopyD3D12::Land() {
        if (_copySlot < 0) {
            return true;
        }
        if (_queue->fence->GetCompletedValue() < _copyValue) {
            return false;
        }
        _latest = std::exchange(_copySlot, -1);
        _fresh  = true;
        return true;
    }

    void SharedCopyD3D12::FollowPopup(uint32_t generation) {
        if (std::exchange(_popupGeneration, generation) == generation) {
            return;
        }
        _painted.popup.Reset();
        _popupOpening  = {};
        _popupOutdated = true;
    }

    void SharedCopyD3D12::Paint(HANDLE handle, bool popup, uint32_t popupGeneration) {
        FW_PROFILE_SCOPE_N("Cef::OnAcceleratedPaint");
        if (popup) {
            FollowPopup(popupGeneration);
        }
        auto &opening  = popup ? _popupOpening : _pageOpening;
        const auto now = GetTickCount64();
        if (now < opening.tryAt) {
            return;
        }
        Microsoft::WRL::ComPtr<ID3D12Resource> source;
        if (FAILED(_queue->device->OpenSharedHandle(handle, IID_PPV_ARGS(&source)))) {
            // Nothing opens on a removed device either; Update reports that one
            if (++opening.failures == kQuickOpenTries && _queue->fence->GetCompletedValue() != UINT64_MAX) {
                Framework::Logging::GetLogger("Web")->error("ViewD3D12: could not open CEF's shared texture {} times in a row; the view keeps its last picture and tries on once a second", opening.failures);
            }
            opening.tryAt = opening.askAt = now + (opening.failures < kQuickOpenTries ? kQuickOpenRetryMs : kOpenRetryMs);
            return;
        }
        opening = {};
        if (popup) {
            _painted.popup = std::move(source);
            return;
        }
        _painted.page = std::move(source);
        _pageHeld     = false;
    }

    bool SharedCopyD3D12::NeedsPaint(bool popup) {
        auto &opening  = popup ? _popupOpening : _pageOpening;
        const auto now = GetTickCount64();
        if (opening.failures == 0 || now < opening.askAt) {
            return false;
        }
        opening.askAt = now + kOpenRetryMs;
        return true;
    }

    bool SharedCopyD3D12::IsBehind() {
        std::scoped_lock lock(_mutex);
        // Not for a popup on hold: the page paint it waits for may need the next frame
        return !Land() || (_pageHeld && _painted.page);
    }

    void SharedCopyD3D12::Update(const POINT *popupAt, uint32_t popupGeneration) {
        _pageHeld = true;
        FollowPopup(popupGeneration);

        // A removed device reports every fence value as reached
        if (_queue->fence->GetCompletedValue() == UINT64_MAX) {
            if (!std::exchange(_queue->removedLogged, true)) {
                Framework::Logging::GetLogger("Web")->error("ViewD3D12: the D3D12 device was removed; web views stop updating");
            }
            return;
        }
        if (!_queue->signalled) {
            _queue->Signal();
        }

        {
            std::scoped_lock lock(_mutex);
            if (!Land()) {
                if (GetTickCount64() - _copyIssued > kLateCopyMs && !std::exchange(_queue->lateLogged, true)) {
                    Framework::Logging::GetLogger("Web")->warn("ViewD3D12: a shared texture copy is still running after {} ms, the GPU is behind", kLateCopyMs);
                }
                return;
            }
        }
        _copying = {};

        // No copy of ours is running from here on, so what it used may go
        if (!popupAt) {
            _painted.popup.Reset();
            _page  = {};
            _popup = {};
        }
        if (std::exchange(_popupOutdated, false)) {
            _popup = {};
        }
        // A popup waits for the page under it: RenderHandler asks for that paint when it opens
        if (!_painted.page && !(_painted.popup && _page.resource)) {
            return;
        }
        if (!_retry.IsDue()) {
            return;
        }

        FW_PROFILE_SCOPE_N("Cef::SharedCopy");
        UINT width  = _page.width;
        UINT height = _page.height;
        if (_painted.page) {
            const auto desc = _painted.page->GetDesc();
            width           = static_cast<UINT>(desc.Width);
            height          = desc.Height;
        }

        // The first free one, so the rest of the ring only gets textures when the GPU runs frames behind
        int slot = -1;
        {
            std::array<Texture, kStagingTextures> outgrown; // freed after the lock, which Present takes too
            std::scoped_lock lock(_mutex);
            const auto finished = _backend.GetFrameFence()->GetCompletedValue();
            for (int i = 0; i < kStagingTextures; i++) {
                if (i == _latest || _staging[i].readFence > finished) {
                    continue;
                }
                slot          = slot < 0 ? i : slot;
                auto &texture = _staging[i].texture;
                if (texture.width != width || texture.height != height) {
                    outgrown[i] = std::exchange(texture, {});
                }
            }
        }
        if (slot < 0) {
            return;
        }
        auto &staging = _staging[slot].texture;
        if (!EnsureTexture(staging, width, height)) {
            return;
        }
        if (popupAt && !EnsureTexture(_page, width, height)) {
            return;
        }
        if (_painted.popup) {
            const auto desc = _painted.popup->GetDesc();
            if (!EnsureTexture(_popup, static_cast<UINT>(desc.Width), desc.Height)) {
                return;
            }
        }

        // The paints stay, for the next try with a new list
        const auto recordingFailed = [this](const char *step) {
            _list.Reset();
            if (_retry.Fail()) {
                Framework::Logging::GetLogger("Web")->error("ViewD3D12: shared copy list {} failed", step);
            }
        };
        if ((!_list && !CreateList()) || FAILED(_allocator->Reset()) || FAILED(_list->Reset(_allocator.Get(), nullptr))) {
            recordingFailed("reset");
            return;
        }
        auto *list = _list.Get();

        // Refreshes a kept copy if it was painted, and leaves it readable
        const auto refresh = [list](ID3D12Resource *copy, ID3D12Resource *source) {
            if (!source) {
                Graphics::TransitionResource(list, copy, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
                return;
            }
            Graphics::TransitionResource(list, copy, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
            list->CopyResource(copy, source);
            Graphics::TransitionResource(list, copy, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE);
        };

        Graphics::TransitionResource(list, staging.resource.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
        if (popupAt) {
            refresh(_page.resource.Get(), _painted.page.Get());
            list->CopyResource(staging.resource.Get(), _page.resource.Get());
            Graphics::TransitionResource(list, _page.resource.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
        }
        else {
            list->CopyResource(staging.resource.Get(), _painted.page.Get());
        }
        if (_popup.resource) {
            refresh(_popup.resource.Get(), _painted.popup.Get());
            const int x0 = std::max(0L, popupAt->x);
            const int y0 = std::max(0L, popupAt->y);
            const int x1 = std::min(static_cast<int>(width), static_cast<int>(popupAt->x) + static_cast<int>(_popup.width));
            const int y1 = std::min(static_cast<int>(height), static_cast<int>(popupAt->y) + static_cast<int>(_popup.height));
            if (x1 > x0 && y1 > y0) {
                D3D12_TEXTURE_COPY_LOCATION dst {};
                dst.pResource = staging.resource.Get();
                dst.Type      = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
                D3D12_TEXTURE_COPY_LOCATION src {};
                src.pResource = _popup.resource.Get();
                src.Type      = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
                const D3D12_BOX box {static_cast<UINT>(x0 - popupAt->x), static_cast<UINT>(y0 - popupAt->y), 0, static_cast<UINT>(x1 - popupAt->x), static_cast<UINT>(y1 - popupAt->y), 1};
                list->CopyTextureRegion(&dst, static_cast<UINT>(x0), static_cast<UINT>(y0), 0, &src, &box);
            }
            Graphics::TransitionResource(list, _popup.resource.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
        }
        Graphics::TransitionResource(list, staging.resource.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);

        if (FAILED(list->Close())) {
            recordingFailed("close");
            return;
        }

        ID3D12CommandList *lists[] {list};
        _queue->queue->ExecuteCommandLists(1, lists);
        ++_queue->fenceValue;
        _queue->Signal();
        _copying = std::exchange(_painted, {});
        _retry   = {};

        if (!std::exchange(_activeLogged, true)) {
            Framework::Logging::GetLogger("Web")->debug("ViewD3D12: accelerated paint active ({}x{})", width, height);
        }

        std::scoped_lock lock(_mutex);
        _copySlot   = slot;
        _copyValue  = _queue->fenceValue;
        _copyIssued = GetTickCount64();
    }

    SharedCopyD3D12::Frame SharedCopyD3D12::Acquire(bool again) {
        std::scoped_lock lock(_mutex);
        Land();
        if (_latest < 0 || !(_fresh || again)) {
            return {};
        }
        _fresh            = false;
        auto &staging     = _staging[_latest];
        staging.readFence = _backend.GetPendingFrameFenceValue();
        return {staging.texture.resource.Get(), staging.texture.width, staging.texture.height};
    }
} // namespace Framework::GUI
