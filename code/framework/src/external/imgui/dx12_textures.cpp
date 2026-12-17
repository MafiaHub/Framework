/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "dx12_textures.h"

#include "graphics/backend/d3d12.h"
#include "graphics/backend/d3d12_barrier.h"

#include <cstring>
#include <imgui.h>
#include <logging/logger.h>

namespace Framework::External::ImGUI {
    namespace {
        constexpr UINT64 AlignPlacement(UINT64 value) {
            return (value + D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT - 1) & ~static_cast<UINT64>(D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT - 1);
        }

        Microsoft::WRL::ComPtr<ID3D12Resource> CreateUploadBuffer(ID3D12Device *device, UINT64 size, uint8_t **pixels) {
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
            Microsoft::WRL::ComPtr<ID3D12Resource> buffer;
            const D3D12_RANGE noRead {};
            if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&buffer))) || FAILED(buffer->Map(0, &noRead, reinterpret_cast<void **>(pixels)))) {
                return nullptr;
            }
            return buffer;
        }
    } // namespace

    bool DX12Textures::Update(Graphics::D3D12Backend &backend) {
        const UINT64 finished = backend.GetFrameFence()->GetCompletedValue();
        std::erase_if(_retired, [&backend, finished](const Resource &old) {
            if (old.fence > finished) {
                return false;
            }
            if (old.srvSlot >= 0) {
                backend.FreeSRVSlot(old.srvSlot);
            }
            return true;
        });

        bool drawable = true;
        for (ImTextureData *data : ImGui::GetPlatformIO().Textures) {
            // Only once this frame's draws no longer use it: ImDrawCmd reads the texture's ID when it is rendered
            if (data->Status == ImTextureStatus_WantDestroy && data->UnusedFrames > 0) {
                if (auto texture = _textures.extract(data); !texture.empty()) {
                    texture.mapped().fence = backend.GetPendingFrameFenceValue();
                    _retired.push_back(std::move(texture.mapped()));
                }
                data->SetTexID(ImTextureID_Invalid);
                data->SetStatus(ImTextureStatus_Destroyed);
            }
            else if (data->Status == ImTextureStatus_WantCreate || data->Status == ImTextureStatus_WantUpdates) {
                if (Upload(backend, *data)) {
                    _failureLogged = false;
                    continue;
                }
                // A failed update only leaves its new glyphs blank.
                drawable = drawable && data->Status == ImTextureStatus_WantUpdates;
                if (!_failureLogged) {
                    _failureLogged = true;
                    Logging::GetLogger("ImGui")->error("DX12 UI texture upload failed; trying again every frame");
                }
            }
        }
        return drawable;
    }

    bool DX12Textures::AllocateFromRing(Graphics::D3D12Backend &backend, UINT64 size, Staging &staging) {
        if (size > kUploadRingSize) {
            return false;
        }
        if (!_ring) {
            _ring = CreateUploadBuffer(backend.GetDevice(), kUploadRingSize, &_ringPixels);
            if (!_ring) {
                return false;
            }
        }
        const UINT64 finished = backend.GetFrameFence()->GetCompletedValue();
        while (!_ringSpans.empty() && _ringSpans.front().fence <= finished) {
            _ringSpans.pop_front();
        }

        UINT64 begin = 0;
        if (!_ringSpans.empty()) {
            const UINT64 oldest = _ringSpans.front().begin;
            begin               = AlignPlacement(_ringSpans.back().end);
            if (_ringSpans.back().end > oldest) {
                // Free behind the newest span to the end, and from the start to the oldest
                if (begin + size > kUploadRingSize) {
                    if (size > oldest) {
                        return false;
                    }
                    begin = 0;
                }
            }
            else if (begin + size > oldest) {
                // Wrapped: free only between the newest span and the oldest
                return false;
            }
        }

        _ringSpans.push_back({begin, begin + size, backend.GetPendingFrameFenceValue()});
        staging = {_ring.Get(), begin, _ringPixels + begin};
        return true;
    }

    DX12Textures::Staging DX12Textures::AllocateStaging(Graphics::D3D12Backend &backend, UINT64 size) {
        Staging staging;
        if (AllocateFromRing(backend, size, staging)) {
            return staging;
        }
        // Larger than the ring, or the ring is full: a buffer of its own, freed once this frame has run
        Resource buffer;
        buffer.resource = CreateUploadBuffer(backend.GetDevice(), size, &staging.pixels);
        if (!buffer.resource) {
            return {};
        }
        staging.buffer = buffer.resource.Get();
        buffer.fence   = backend.GetPendingFrameFenceValue();
        _retired.push_back(std::move(buffer));
        return staging;
    }

    bool DX12Textures::Upload(Graphics::D3D12Backend &backend, ImTextureData &data) {
        auto *device      = backend.GetDevice();
        auto *commands    = backend.GetGraphicsCommandList();
        const bool create = data.Status == ImTextureStatus_WantCreate;
        // Asked first: AllocateSRVSlot logs every refusal, and this one is repeated each frame.
        if (create && backend.GetFreeSRVSlotCount() == 0) {
            return false;
        }

        D3D12_RESOURCE_DESC desc {};
        desc.Dimension        = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        desc.Width            = static_cast<UINT64>(data.Width);
        desc.Height           = static_cast<UINT>(data.Height);
        desc.DepthOrArraySize = 1;
        desc.MipLevels        = 1;
        desc.Format           = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.SampleDesc.Count = 1;

        ImTextureRect rect = data.UpdateRect;
        if (create) {
            rect = {0, 0, static_cast<unsigned short>(data.Width), static_cast<unsigned short>(data.Height)};
        }
        auto rectDesc   = desc;
        rectDesc.Width  = rect.w;
        rectDesc.Height = rect.h;
        D3D12_TEXTURE_COPY_LOCATION source {};
        source.Type      = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        UINT64 rectBytes = 0;
        device->GetCopyableFootprints(&rectDesc, 0, 1, 0, &source.PlacedFootprint, nullptr, nullptr, &rectBytes);

        const Staging staging = AllocateStaging(backend, rectBytes);
        if (!staging.buffer) {
            return false;
        }
        for (int y = 0; y < rect.h; ++y) {
            std::memcpy(staging.pixels + static_cast<size_t>(y) * source.PlacedFootprint.Footprint.RowPitch, data.GetPixelsAt(rect.x, rect.y + y), static_cast<size_t>(rect.w) * data.BytesPerPixel);
        }
        source.pResource              = staging.buffer;
        source.PlacedFootprint.Offset = staging.offset;

        if (create) {
            Resource texture;
            D3D12_HEAP_PROPERTIES heap {};
            heap.Type = D3D12_HEAP_TYPE_DEFAULT;
            if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&texture.resource)))) {
                return false;
            }
            texture.srvSlot = backend.AllocateSRVSlot();
            if (texture.srvSlot < 0) {
                return false;
            }
            device->CreateShaderResourceView(texture.resource.Get(), nullptr, backend.GetSRVSlotCPUHandle(texture.srvSlot));
            data.SetTexID(backend.GetSRVSlotGPUHandle(texture.srvSlot).ptr);
            _textures.emplace(&data, std::move(texture));
        }

        D3D12_TEXTURE_COPY_LOCATION target {};
        target.Type      = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        target.pResource = _textures.at(&data).resource.Get();
        if (!create) {
            Graphics::TransitionResource(commands, target.pResource, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
        }
        commands->CopyTextureRegion(&target, rect.x, rect.y, 0, &source, nullptr);
        Graphics::TransitionResource(commands, target.pResource, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);

        data.SetStatus(ImTextureStatus_OK);
        return true;
    }

    void DX12Textures::Reset(Graphics::D3D12Backend &backend) {
        for (const auto &[data, texture] : _textures) {
            backend.FreeSRVSlot(texture.srvSlot);
            data->SetTexID(ImTextureID_Invalid);
            data->SetStatus(ImTextureStatus_Destroyed);
        }
        _textures.clear();
        for (const Resource &old : _retired) {
            if (old.srvSlot >= 0) {
                backend.FreeSRVSlot(old.srvSlot);
            }
        }
        _retired.clear();
        _ringSpans.clear();
        _ring.Reset();
        _ringPixels = nullptr;
    }
} // namespace Framework::External::ImGUI
