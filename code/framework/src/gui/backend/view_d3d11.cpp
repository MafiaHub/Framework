/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2024, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "view_d3d11.h"
#include "logging/logger.h"

#include "graphics/backend/d3d11.h"
#include "gui/cef/render_handler.h"

namespace Framework::GUI {
    ViewD3D11::ViewD3D11(int id, Graphics::Renderer *graphicsRenderer, Manager *manager): View(id, graphicsRenderer, manager) {}

    ViewD3D11::~ViewD3D11() {
        // The entries hold the shared textures and SRVs; nothing else frees them
        if (auto *backend = _graphicsRenderer ? _graphicsRenderer->GetD3D11Backend() : nullptr) {
            for (const auto textureID : {_textureID, _popupTextureID, _cpuTextureID}) {
                if (textureID != 0) {
                    backend->DestroyTexture(textureID);
                }
            }
        }
    }

    Utils::Result<void, Framework::Error> ViewD3D11::Init(const std::string &url, int width, int height, int offsetX, int offsetY, bool gpuAccelerated) {
        // With a deferred context the draw runs at ExecuteCommandList, after the read
        // query recorded on the immediate context: a buffer would be handed back to
        // the copy while still waiting to be sampled
        auto *backend = _graphicsRenderer ? _graphicsRenderer->GetD3D11Backend() : nullptr;
        if (gpuAccelerated && backend && backend->GetDeferredContext()) {
            Framework::Logging::GetLogger("Web")->warn("ViewD3D11: accelerated paint does not support a deferred context, using the CPU path");
            gpuAccelerated = false;
        }
        return View::Init(url, width, height, offsetX, offsetY, gpuAccelerated);
    }

    namespace {
        // Points a backend texture entry at a shared copy and its view
        void BindSharedTexture(Graphics::D3D11Backend *backend, uint32_t textureID, const CEF::RenderHandler::SharedRead &read) {
            auto &texEntry       = backend->GetOrCreateTexture(textureID);
            texEntry.texture     = read.texture;
            texEntry.texture_srv = read.view;
        }
    } // namespace

    void ViewD3D11::CreateOrUpdateGeometry(uint32_t &geometryID, bool &created, int x, int y, int width, int height) {
        auto *backend = _graphicsRenderer->GetD3D11Backend();
        if (!backend) {
            return;
        }

        // Build a simple full-screen quad using the complex vertex format
        // that the existing D3D11 backend shaders expect
        struct Vertex {
            float pos[2];
            uint8_t color[4];
            float tex[2];
            float obj[2];
            float data0[4];
            float data1[4];
            float data2[4];
            float data3[4];
            float data4[4];
            float data5[4];
            float data6[4];
        };

        float left   = static_cast<float>(x);
        float top    = static_cast<float>(y);
        float right  = static_cast<float>(x + width);
        float bottom = static_cast<float>(y + height);

        Vertex vertices[4] = {};

        // Fill type 1 = Image
        auto fillVertex = [](Vertex &v) {
            memset(&v, 0, sizeof(v));
            v.color[0] = 255;
            v.color[1] = 255;
            v.color[2] = 255;
            v.color[3] = 255;
            v.data0[0] = 1.0f; // Fill Type: Image
        };

        fillVertex(vertices[0]);
        vertices[0].pos[0] = vertices[0].obj[0] = left;
        vertices[0].pos[1] = vertices[0].obj[1] = top;
        vertices[0].tex[0]                      = 0.0f;
        vertices[0].tex[1]                      = 0.0f;

        fillVertex(vertices[1]);
        vertices[1].pos[0] = vertices[1].obj[0] = right;
        vertices[1].pos[1] = vertices[1].obj[1] = top;
        vertices[1].tex[0]                      = 1.0f;
        vertices[1].tex[1]                      = 0.0f;

        fillVertex(vertices[2]);
        vertices[2].pos[0] = vertices[2].obj[0] = right;
        vertices[2].pos[1] = vertices[2].obj[1] = bottom;
        vertices[2].tex[0]                      = 1.0f;
        vertices[2].tex[1]                      = 1.0f;

        fillVertex(vertices[3]);
        vertices[3].pos[0] = vertices[3].obj[0] = left;
        vertices[3].pos[1] = vertices[3].obj[1] = bottom;
        vertices[3].tex[0]                      = 0.0f;
        vertices[3].tex[1]                      = 1.0f;

        uint32_t indices[] = {0, 1, 3, 1, 2, 3};

        Graphics::VertexBuffer vb;
        vb.format = Graphics::VertexBufferFormat::_2f_4ub_2f_2f_28f;
        vb.size   = sizeof(vertices);
        vb.data   = reinterpret_cast<uint8_t *>(vertices);

        Graphics::IndexBuffer ib;
        ib.size = sizeof(indices);
        ib.data = reinterpret_cast<uint8_t *>(indices);

        if (!created) {
            geometryID = backend->NextGeometryId();
            backend->CreateGeometry(geometryID, vb, ib);
            created = true;
        }
        else {
            backend->UpdateGeometry(geometryID, vb, ib);
        }
    }

    void ViewD3D11::DrawPopup(Graphics::D3D11Backend *backend, Graphics::GPUState gpuState) {
        auto *renderHandler = GetRenderHandler();

        // Held for the whole read, as for the page texture
        const auto texLock = renderHandler->LockTexture();

        CefRect popupRect;
        if (!renderHandler->GetPopupRect(popupRect)) {
            return;
        }
        const auto popupRead = renderHandler->BeginPopupSharedRead();
        if (!popupRead.texture) {
            return;
        }

        if (_popupTextureID == 0) {
            _popupTextureID = backend->NextTextureId();
        }
        BindSharedTexture(backend, _popupTextureID, popupRead);

        CreateOrUpdateGeometry(_popupGeometryID, _popupGeometryCreated, _x + popupRect.x, _y + popupRect.y, popupRect.width, popupRect.height);

        gpuState.texture_1_id = _popupTextureID;
        backend->DrawGeometry(_popupGeometryID, 6, 0, gpuState);
        renderHandler->EndPopupSharedRead();
    }

    void ViewD3D11::Render() {
        if (!_browser || !IsOnScreen()) {
            return;
        }

        std::scoped_lock lock(_renderMutex);

        auto *backend = _graphicsRenderer->GetD3D11Backend();
        if (!backend) {
            return;
        }

        // Create/update geometry
        CreateOrUpdateGeometry(_geometryID, _geometryCreated, _x, _y, _width, _height);

        // Set up GPU state for rendering the quad
        Graphics::GPUState gpuState {};
        memset(&gpuState, 0, sizeof(gpuState));

        gpuState.viewport_width   = _width;
        gpuState.viewport_height  = _height;
        gpuState.enable_scissor   = false;
        gpuState.enable_blend     = true;
        gpuState.enable_texturing = true;
        gpuState.shader_type      = Graphics::ShaderType::Fill;
        gpuState.render_buffer_id = 0;

        // Set identity transform
        gpuState.transform = glm::mat4(1.0f);

        if (_gpuAccelerated) {
            // GPU path: use shared texture from CEF
            auto *renderHandler = GetRenderHandler();
            if (renderHandler) {
                // held for the whole read; OnAcceleratedPaint replaces the
                // buffers on a resize
                const auto texLock = renderHandler->LockTexture();

                if (const auto read = renderHandler->BeginSharedRead(); read.texture) {
                    if (_textureID == 0) {
                        _textureID = backend->NextTextureId();
                    }
                    BindSharedTexture(backend, _textureID, read);

                    gpuState.texture_1_id = _textureID;
                    backend->DrawGeometry(_geometryID, 6, 0, gpuState);
                    renderHandler->EndSharedRead();
                }
            }

            if (gpuState.texture_1_id != 0) {
                DrawPopup(backend, gpuState);
            }
            return;
        }
        else {
            // CPU path: use pixel data from CEF's OnPaint
            auto *renderHandler = GetRenderHandler();
            if (renderHandler) {
                // held for the whole read; OnPaint reallocates on resize
                const auto pixelLock = renderHandler->LockPixels();

                // Read once, so every size below describes the same frame.
                const int width       = _width;
                const int height      = _height;
                const auto &pixelData = renderHandler->GetPixelData();
                const size_t required = static_cast<size_t>(width) * static_cast<size_t>(height) * 4u;

                // Resize() moves the view at once, CEF reallocates on its next OnPaint. Between the
                // two the buffer has the old row length and may hold fewer pixels than the view, so
                // the last texture stays up until a paint matches.
                if (required != 0 && renderHandler->GetPixelWidth() == width && renderHandler->GetPixelHeight() == height && pixelData.size() >= required) {
                    Graphics::Bitmap bmp;
                    bmp.format = Graphics::BitmapFormat::BGRA8;
                    bmp.width  = width;
                    bmp.height = height;
                    bmp.pitch  = width * 4;
                    bmp.size   = static_cast<uint32_t>(required);
                    bmp.pixels = const_cast<uint8_t *>(pixelData.data());

                    // Sized at creation, so a resized view needs a new one.
                    if (_cpuTextureID != 0 && (_cpuTextureWidth != width || _cpuTextureHeight != height)) {
                        backend->DestroyTexture(_cpuTextureID);
                        _cpuTextureID = 0;
                    }

                    if (_cpuTextureID == 0) {
                        _cpuTextureID     = backend->NextTextureId();
                        _cpuTextureWidth  = width;
                        _cpuTextureHeight = height;
                        backend->CreateTexture(_cpuTextureID, bmp);
                    }
                    else if (renderHandler->IsPixelDataDirty()) {
                        backend->UpdateTexture(_cpuTextureID, bmp);
                        renderHandler->ClearPixelDataDirty();
                    }
                }
                gpuState.texture_1_id = _cpuTextureID;
            }
        }

        // The software path already has the popup in its pixels
        if (gpuState.texture_1_id != 0) {
            backend->DrawGeometry(_geometryID, 6, 0, gpuState);
        }
    }
} // namespace Framework::GUI
