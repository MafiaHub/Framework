/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "view_texture_d3d12.h"

#include "graphics/backend/d3d12.h"
#include "graphics/backend/d3d12_barrier.h"
#include "logging/logger.h"
#include "utils/process_shutdown.h"

#include <cstring>
#include <utility>

namespace Framework::GUI {
    namespace {
        // ImGui's font atlas takes its slots from the views', and without one the whole overlay stays away. Each outgrown
        // atlas keeps its slot until the GPU is done with it, so a burst of new glyphs needs several at once.
        constexpr size_t kSlotsLeftForImGui = 8;
    } // namespace

    ViewTextureD3D12::~ViewTextureD3D12() {
        Free(_current);
        Free(_replaced);
    }

    void ViewTextureD3D12::Release(std::unique_ptr<ViewTextureD3D12> picture) {
        // The queues died with the process's other threads
        if (picture->IsUnused() || Utils::IsProcessShutdownInProgress()) {
            return;
        }
        if (!WaitForFenceD3D12(picture->_backend.GetFrameFence(), *picture->_lastUse, GetTickCount64() + kReleaseTimeoutMsD3D12)) {
            Framework::Logging::GetLogger("Web")->warn("ViewD3D12: GPU still uses the view's textures, leaking them (teardown)");
            (void)picture.release();
        }
    }

    void ViewTextureD3D12::Free(Picture &picture) {
        if (picture.srvSlot >= 0) {
            _backend.FreeSRVSlot(picture.srvSlot);
        }
        picture = {};
    }

    bool ViewTextureD3D12::EnsureSize(UINT width, UINT height) {
        if (Is(width, height)) {
            return true;
        }
        // One replaced picture at a time, so a view never holds more than two slots
        if (_replaced.texture || !_retry.IsDue()) {
            return false;
        }

        Picture next {nullptr, _backend.GetFreeSRVSlotCount() > kSlotsLeftForImGui ? _backend.AllocateSRVSlot() : -1, width, height};
        if (next.srvSlot >= 0) {
            next.texture = CreatePageTextureD3D12(_backend.GetDevice(), width, height, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        }
        if (!next.texture) {
            if (_retry.Fail()) {
                Framework::Logging::GetLogger("Web")->error("ViewD3D12: no {} for a {}x{} picture, keeping the old one", next.srvSlot < 0 ? "SRV slot" : "memory", width, height);
            }
            Free(next);
            return false;
        }
        _backend.GetDevice()->CreateShaderResourceView(next.texture.Get(), nullptr, _backend.GetSRVSlotCPUHandle(next.srvSlot));

        _replaced      = std::exchange(_current, std::move(next));
        _replacedFence = 0;
        Framework::Logging::GetLogger("Web")->debug("ViewD3D12: picture created {}x{}, srv slot {}", width, height, _current.srvSlot);
        return true;
    }

    void ViewTextureD3D12::Record(const D3D12_TEXTURE_COPY_LOCATION &source) {
        auto *list = _backend.GetGraphicsCommandList();
        D3D12_TEXTURE_COPY_LOCATION target {};
        target.pResource = _current.texture.Get();
        target.Type      = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        Graphics::TransitionResource(list, _current.texture.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
        list->CopyTextureRegion(&target, 0, 0, 0, &source, nullptr);
        Graphics::TransitionResource(list, _current.texture.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        _retry = {};
    }

    bool ViewTextureD3D12::Copy(const SharedCopyD3D12::Frame &frame) {
        if (!EnsureSize(frame.width, frame.height)) {
            return false;
        }
        D3D12_TEXTURE_COPY_LOCATION source {};
        source.pResource = frame.texture;
        source.Type      = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        Record(source);
        return true;
    }

    bool ViewTextureD3D12::Upload(const uint8_t *pixels, UINT width, UINT height) {
        const UINT rowBytes = width * 4;
        const UINT pitch    = (rowBytes + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1) & ~(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1);
        const UINT64 size   = static_cast<UINT64>(pitch) * height;

        UploadBuffer *upload = nullptr;
        const auto finished  = _backend.GetFrameFence()->GetCompletedValue();
        for (auto &buffer : _uploadBuffers) {
            if (buffer.readFence > finished) {
                continue;
            }
            if (buffer.size != size) {
                buffer = {};
            }
            upload = upload ? upload : &buffer;
        }
        if (!upload) {
            return false;
        }

        if (!upload->resource) {
            if (!_retry.IsDue()) {
                return false;
            }
            D3D12_HEAP_PROPERTIES heap {};
            heap.Type = D3D12_HEAP_TYPE_UPLOAD;

            D3D12_RESOURCE_DESC desc {};
            desc.Dimension        = D3D12_RESOURCE_DIMENSION_BUFFER;
            desc.Width            = size;
            desc.Height           = 1;
            desc.DepthOrArraySize = 1;
            desc.MipLevels        = 1;
            desc.SampleDesc.Count = 1;
            desc.Layout           = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

            const D3D12_RANGE noRead {0, 0};
            if (FAILED(_backend.GetDevice()->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&upload->resource))) || FAILED(upload->resource->Map(0, &noRead, reinterpret_cast<void **>(&upload->mapped)))) {
                *upload = {};
                if (_retry.Fail()) {
                    Framework::Logging::GetLogger("Web")->error("ViewD3D12: no memory for a {}x{} upload buffer, keeping the old picture", width, height);
                }
                return false;
            }
            upload->size = size;
        }
        if (!EnsureSize(width, height)) {
            return false;
        }

        for (UINT y = 0; y < height; y++) {
            // Upload memory may be write-combined: only write to it. CEF's
            // premultiplied alpha is handled by the image draw's GPU blend state.
            std::memcpy(upload->mapped + static_cast<size_t>(y) * pitch, pixels + static_cast<size_t>(y) * rowBytes, rowBytes);
        }
        upload->readFence = _backend.GetPendingFrameFenceValue();

        D3D12_TEXTURE_COPY_LOCATION source {};
        source.pResource                 = upload->resource.Get();
        source.Type                      = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        source.PlacedFootprint.Footprint = {DXGI_FORMAT_B8G8R8A8_UNORM, width, height, 1, pitch};
        Record(source);
        return true;
    }

    void ViewTextureD3D12::OnImGuiFrame() {
        if (!_replaced.texture) {
            return;
        }
        if (_replacedFence == 0) {
            _replacedFence = _backend.GetPendingFrameFenceValue();
        }
        else if (_backend.GetFrameFence()->GetCompletedValue() >= _replacedFence) {
            Free(_replaced);
        }
    }

    bool ViewTextureD3D12::IsUnused() {
        if (!_lastUse) {
            _lastUse = _backend.GetPendingFrameFenceValue() - 1;
        }
        return _backend.GetFrameFence()->GetCompletedValue() >= *_lastUse;
    }

    D3D12_GPU_DESCRIPTOR_HANDLE ViewTextureD3D12::GetHandle() const {
        return _backend.GetSRVSlotGPUHandle(_current.srvSlot);
    }
} // namespace Framework::GUI
