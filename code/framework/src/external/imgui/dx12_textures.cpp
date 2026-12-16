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
            if (data->Status == ImTextureStatus_WantDestroy) {
                auto texture           = _textures.extract(data);
                texture.mapped().fence = backend.GetPendingFrameFenceValue();
                _retired.push_back(std::move(texture.mapped()));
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
        source.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        D3D12_RESOURCE_DESC bufferDesc {};
        bufferDesc.Dimension        = D3D12_RESOURCE_DIMENSION_BUFFER;
        bufferDesc.Height           = 1;
        bufferDesc.DepthOrArraySize = 1;
        bufferDesc.MipLevels        = 1;
        bufferDesc.SampleDesc.Count = 1;
        bufferDesc.Layout           = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        device->GetCopyableFootprints(&rectDesc, 0, 1, 0, &source.PlacedFootprint, nullptr, nullptr, &bufferDesc.Width);

        Resource buffer;
        uint8_t *pixels = nullptr;
        D3D12_HEAP_PROPERTIES heap {};
        heap.Type = D3D12_HEAP_TYPE_UPLOAD;
        const D3D12_RANGE noRead {};
        if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &bufferDesc, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&buffer.resource))) || FAILED(buffer.resource->Map(0, &noRead, reinterpret_cast<void **>(&pixels)))) {
            return false;
        }
        for (int y = 0; y < rect.h; ++y) {
            std::memcpy(pixels + static_cast<size_t>(y) * source.PlacedFootprint.Footprint.RowPitch, data.GetPixelsAt(rect.x, rect.y + y), static_cast<size_t>(rect.w) * data.BytesPerPixel);
        }

        if (create) {
            Resource texture;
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
        source.pResource = buffer.resource.Get();
        if (!create) {
            Graphics::TransitionResource(commands, target.pResource, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
        }
        commands->CopyTextureRegion(&target, rect.x, rect.y, 0, &source, nullptr);
        Graphics::TransitionResource(commands, target.pResource, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);

        buffer.fence = backend.GetPendingFrameFenceValue();
        _retired.push_back(std::move(buffer));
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
    }
} // namespace Framework::External::ImGUI
