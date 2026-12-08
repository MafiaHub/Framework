/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "utils/safe_win32.h"

#include <d3d12.h>
#include <dxgicommon.h>
#include <dxgiformat.h>
#include <wrl/client.h>

namespace Framework::Graphics {
    // ImGui and browser content use display-encoded sRGB. Compose them there first,
    // then convert the completed, premultiplied overlay for an HDR target: linear
    // scRGB, or HDR10 (BT.2020 primaries, SMPTE ST 2084 "PQ" encoding).
    class D3D12UICompositor {
      public:
        // How the overlay reaches the back buffer.
        enum class Output {
            Direct, // SDR: ImGui and CEF draw straight into the back buffer
            ScRGB,  // R16G16B16A16_FLOAT, linear BT.709 where 1.0 is 80 nits
            HDR10,  // R10G10B10A2_UNORM in DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020
        };

        // A 10-bit back buffer is HDR10 only when the swapchain's color space says so;
        // the same format also carries plain SDR.
        static Output OutputFor(DXGI_FORMAT backBufferFormat, DXGI_COLOR_SPACE_TYPE colorSpace) {
            if (backBufferFormat == DXGI_FORMAT_R16G16B16A16_FLOAT) {
                return Output::ScRGB;
            }
            if (backBufferFormat == DXGI_FORMAT_R10G10B10A2_UNORM && colorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020) {
                return Output::HDR10;
            }
            return Output::Direct;
        }

        // The format ImGui and CEF render into: the compositor's sRGB surface for an HDR
        // output, otherwise the back buffer itself.
        static DXGI_FORMAT RenderFormat(DXGI_FORMAT backBufferFormat, DXGI_COLOR_SPACE_TYPE colorSpace) {
            return OutputFor(backBufferFormat, colorSpace) == Output::Direct ? backBufferFormat : DXGI_FORMAT_R8G8B8A8_UNORM;
        }

      private:
        Microsoft::WRL::ComPtr<ID3D12Resource> _surface;
        Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> _rtvHeap;
        Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> _srvHeap;
        Microsoft::WRL::ComPtr<ID3D12RootSignature> _rootSignature;
        Microsoft::WRL::ComPtr<ID3D12PipelineState> _scRGBPipeline;
        Microsoft::WRL::ComPtr<ID3D12PipelineState> _hdr10Pipeline;
        UINT _width  = 0;
        UINT _height = 0;

      public:

        bool Matches(UINT width, UINT height) const {
            return _surface && _width == width && _height == height;
        }

        // The caller must drain the GPU before resizing or releasing these resources.
        HRESULT Resize(ID3D12Device *device, UINT width, UINT height);
        void Reset();
        void Begin(ID3D12GraphicsCommandList *commands);
        // output is ScRGB or HDR10, matching target's format. brightnessScale 1.0 puts
        // UI white at 80 nits in either.
        void Composite(ID3D12GraphicsCommandList *commands, D3D12_CPU_DESCRIPTOR_HANDLE target, Output output, float brightnessScale);
    };
} // namespace Framework::Graphics
