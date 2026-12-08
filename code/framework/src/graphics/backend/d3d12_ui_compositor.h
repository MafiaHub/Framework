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
#include <dxgi1_4.h>
#include <wrl/client.h>

namespace Framework::Graphics {
    // ImGui and browser content use display-encoded sRGB. Compose them there first, then
    // convert the completed, premultiplied overlay into the swapchain's color space.
    class D3D12UICompositor {
      public:
        enum class Output : uint8_t {
            Sdr,   // drawn straight into the back buffer
            ScRgb, // linear BT.709 on a float target, 1.0 = 80 nits
            Hdr10  // PQ-encoded BT.2020: blended in linear light against a copy of the frame
        };

        static Output OutputOf(DXGI_FORMAT backBufferFormat, DXGI_COLOR_SPACE_TYPE colorSpace) {
            if (backBufferFormat == DXGI_FORMAT_R16G16B16A16_FLOAT) {
                return Output::ScRgb;
            }
            return colorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020 ? Output::Hdr10 : Output::Sdr;
        }

        static DXGI_FORMAT RenderFormat(Output output, DXGI_FORMAT backBufferFormat) {
            return output == Output::Sdr ? backBufferFormat : DXGI_FORMAT_R8G8B8A8_UNORM;
        }

      private:
        Microsoft::WRL::ComPtr<ID3D12Resource> _surface;
        Microsoft::WRL::ComPtr<ID3D12Resource> _scene; // Hdr10 only: the frame under the overlay
        Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> _rtvHeap;
        Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> _srvHeap;
        Microsoft::WRL::ComPtr<ID3D12RootSignature> _rootSignature;
        Microsoft::WRL::ComPtr<ID3DBlob> _vs, _psScRgb, _psHdr10;
        Microsoft::WRL::ComPtr<ID3D12PipelineState> _pipeline;
        UINT _width               = 0;
        UINT _height              = 0;
        Output _output            = Output::Sdr;
        DXGI_FORMAT _targetFormat = DXGI_FORMAT_UNKNOWN;

      public:
        bool Matches(UINT width, UINT height, Output output, DXGI_FORMAT targetFormat) const {
            return _surface && _width == width && _height == height && _output == output && _targetFormat == targetFormat;
        }

        // Output must not be Sdr. The caller must drain the GPU before resizing or releasing these resources.
        HRESULT Resize(ID3D12Device *device, UINT width, UINT height, Output output, DXGI_FORMAT targetFormat);
        void Reset();
        void Begin(ID3D12GraphicsCommandList *commands);
        // target is the back buffer (in RENDER_TARGET state) and targetView its RTV. 1.0 brightness
        // puts UI white at 80 nits.
        void Composite(ID3D12GraphicsCommandList *commands, ID3D12Resource *target, D3D12_CPU_DESCRIPTOR_HANDLE targetView, float brightnessScale);
    };
} // namespace Framework::Graphics
