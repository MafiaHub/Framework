/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "d3d12_backend_ut.h"

#include <external/imgui/dx12_textures.h>
#include <graphics/backend/d3d12_barrier.h>

#include <algorithm>
#include <atomic>
#include <imgui.h>
#include <imgui_impl_dx12.h>
#include <string>
#include <thread>

namespace DX12TexturesTests {

    // Text on the overlay, as Wrapper draws it. imgui_impl_dx12 can upload the atlas instead, as the reference.
    struct Text {
        D3D12BackendTests::Overlay overlay;
        Framework::External::ImGUI::DX12Textures textures;
        Microsoft::WRL::ComPtr<ID3D12Resource> readback;
        ImGuiContext *previous = ImGui::GetCurrentContext();
        ImGuiContext *context  = ImGui::CreateContext();
        bool ready             = false;
        // Cleared when a draw it rendered used a texture without an ID
        bool texturesValid = true;
        bool ours;

        explicit Text(bool ours): ours(ours) {
            ImGui::SetCurrentContext(context);
            if (!overlay.Create()) {
                return;
            }
            D3D12_HEAP_PROPERTIES heap {};
            heap.Type = D3D12_HEAP_TYPE_READBACK;
            D3D12_RESOURCE_DESC buffer {};
            buffer.Dimension        = D3D12_RESOURCE_DIMENSION_BUFFER;
            buffer.Width            = 256 * 64;
            buffer.Height           = 1;
            buffer.DepthOrArraySize = 1;
            buffer.MipLevels        = 1;
            buffer.SampleDesc.Count = 1;
            buffer.Layout           = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
            if (FAILED(overlay.warp.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback)))) {
                return;
            }

            ImGuiIO &io    = ImGui::GetIO();
            io.IniFilename = nullptr;
            io.DisplaySize = ImVec2(64, 64);
            io.Fonts->AddFontDefaultVector();
            ImGui_ImplDX12_InitInfo info {};
            info.Device               = overlay.backend.GetDevice();
            info.CommandQueue         = overlay.backend.GetCommandQueue();
            info.NumFramesInFlight    = overlay.backend.NumFramesInFlight();
            info.RTVFormat            = DXGI_FORMAT_B8G8R8A8_UNORM;
            info.SrvDescriptorHeap    = overlay.backend.GetSRVHeap();
            info.UserData             = &overlay.backend;
            info.SrvDescriptorAllocFn = [](ImGui_ImplDX12_InitInfo *init, D3D12_CPU_DESCRIPTOR_HANDLE *cpu, D3D12_GPU_DESCRIPTOR_HANDLE *gpu) {
                auto *backend  = static_cast<Framework::Graphics::D3D12Backend *>(init->UserData);
                const int slot = backend->AllocateSRVSlot();
                *cpu           = backend->GetSRVSlotCPUHandle(slot);
                *gpu           = backend->GetSRVSlotGPUHandle(slot);
            };
            info.SrvDescriptorFreeFn = [](ImGui_ImplDX12_InitInfo *, D3D12_CPU_DESCRIPTOR_HANDLE, D3D12_GPU_DESCRIPTOR_HANDLE) {};
            ready                    = ImGui_ImplDX12_Init(&info);
        }

        ~Text() {
            if (ready) {
                textures.Reset(overlay.backend);
                ImGui_ImplDX12_Shutdown();
            }
            ImGui::DestroyContext(context);
            ImGui::SetCurrentContext(previous);
        }

        // The game thread's half of a frame. Returns the atlas texture it draws with.
        int Build(const std::string &text, float size) {
            ImGui_ImplDX12_NewFrame();
            ImGui::NewFrame();
            ImGui::GetForegroundDrawList()->AddText(nullptr, size, ImVec2(1, 1), IM_COL32_WHITE, text.c_str());
            ImGui::Render();
            return ImGui::GetIO().Fonts->TexData->UniqueID;
        }

        bool Draw(const std::string &text, float size) {
            Build(text, size);

            auto &backend = overlay.backend;
            backend.Begin();
            auto *target = backend.GetCurrentBackBuffer();
            if (!target) {
                return false;
            }
            auto *commands = backend.GetGraphicsCommandList();
            constexpr float kBlack[4] {};
            commands->ClearRenderTargetView(backend.GetCurrentRenderTarget(), kBlack, 0, nullptr);
            auto *drawData = ImGui::GetDrawData();
            bool updated   = true;
            if (ours) {
                updated            = textures.Update(backend);
                drawData->Textures = nullptr;
            }
            if (ours && updated) {
                // Read without GetTexID(), which asserts on the very case this looks for
                for (const ImDrawList *list : drawData->CmdLists) {
                    for (const ImDrawCmd &command : list->CmdBuffer) {
                        const ImTextureRef &texture = command.TexRef;
                        const ImTextureID id        = texture._TexData ? texture._TexData->TexID : texture._TexID;
                        texturesValid               = texturesValid && (command.UserCallback || id != ImTextureID_Invalid);
                    }
                }
            }
            if (updated) {
                ImGui_ImplDX12_RenderDrawData(drawData, commands);
            }

            D3D12_TEXTURE_COPY_LOCATION source {};
            source.pResource = target;
            source.Type      = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            D3D12_TEXTURE_COPY_LOCATION destination {};
            destination.pResource                 = readback.Get();
            destination.Type                      = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
            destination.PlacedFootprint.Footprint = {DXGI_FORMAT_B8G8R8A8_UNORM, 64, 64, 1, 256};
            Framework::Graphics::TransitionResource(commands, target, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
            commands->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
            Framework::Graphics::TransitionResource(commands, target, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
            backend.End();
            return updated;
        }

        // The last frame drawn. Only with the queue drained.
        std::string Picture() {
            void *mapped = nullptr;
            if (FAILED(readback->Map(0, nullptr, &mapped))) {
                return {};
            }
            std::string picture(static_cast<const char *>(mapped), 256 * 64);
            const D3D12_RANGE noWrites {};
            readback->Unmap(0, &noWrites);
            return picture;
        }
    };
} // namespace DX12TexturesTests

MODULE(dx12_textures, {

    IT("uploads a new glyph without waiting for a busy queue, and draws it right", {
        DX12TexturesTests::Text expected(false);
        EQUALS(expected.ready, true);
        const bool expectedDrawn = expected.Draw("A", 20) && expected.overlay.backend.WaitForGpu();
        const auto onlyA         = expected.Picture();
        const bool expectedAgain = expected.Draw("AB", 20) && expected.overlay.backend.WaitForGpu();
        const auto both          = expected.Picture();

        DX12TexturesTests::Text text(true);
        EQUALS(text.ready, true);
        const bool first = text.Draw("A", 20) && text.overlay.backend.WaitForGpu();
        text.overlay.HoldUntil(1);
        // Opens the queue after 2 s, so a Draw that waits fails the test and does not hang it.
        std::atomic_bool returned = false;
        std::thread watchdog([&] {
            for (int i = 0; i < 200 && !returned; ++i) {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            text.overlay.gate->Signal(1);
        });
        const auto start  = std::chrono::steady_clock::now();
        const bool second = text.Draw("AB", 20);
        const auto drawMs = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
        returned          = true;
        watchdog.join();
        const bool drained = text.overlay.ReleaseAndDrain();
        const auto picture = text.Picture();

        EQUALS(expectedDrawn, true);
        EQUALS(expectedAgain, true);
        EQUALS(onlyA != both, true);
        EQUALS(first, true);
        EQUALS(second, true);
        EQUALS(drained, true);
        LESSER(drawMs, 1000);
        EQUALS(picture == both, true);
    });

    IT("draws an atlas that grew twice while no frame was rendered", {
        // Wide glyphs only: the first ones drawn are what fits the 64x64 target.
        const std::string letters = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789";
        const auto grow           = [&letters](DX12TexturesTests::Text &text) {
            std::vector<int> atlases;
            bool drawn = text.Draw("A", 20);
            // A loading screen, or a GPU too far behind: the game goes on building frames, nothing draws them.
            for (float size = 20; size <= 120; size += 20) {
                atlases.push_back(text.Build(letters, size));
            }
            atlases.erase(std::unique(atlases.begin(), atlases.end()), atlases.end());
            drawn = text.Draw("AB", 30) && drawn;
            return drawn && text.overlay.backend.WaitForGpu() ? atlases.size() : 0;
        };
        DX12TexturesTests::Text expected(false);
        EQUALS(expected.ready, true);
        const auto expectedAtlases = grow(expected);
        DX12TexturesTests::Text text(true);
        EQUALS(text.ready, true);
        const auto atlases = grow(text);

        GREATEREQ(atlases, 3u); // the one it had, one never rendered, and the next
        EQUALS(atlases, expectedAtlases);
        EQUALS(text.texturesValid, true);
        EQUALS(text.Picture() == expected.Picture(), true);
    });

    IT("draws nothing until a texture it needs can be created", {
        DX12TexturesTests::Text expected(false);
        EQUALS(expected.ready, true);
        const bool expectedDrawn = expected.Draw("A", 20) && expected.overlay.backend.WaitForGpu();

        DX12TexturesTests::Text text(true);
        EQUALS(text.ready, true);
        auto &backend = text.overlay.backend;
        std::vector<int> taken;
        while (backend.GetFreeSRVSlotCount() > 0) {
            taken.push_back(backend.AllocateSRVSlot());
        }
        const bool refused = !text.Draw("A", 20) && !text.Draw("A", 20);
        for (const int slot : taken) {
            backend.FreeSRVSlot(slot);
        }
        const bool drawn   = text.Draw("A", 20);
        const bool drained = backend.WaitForGpu();

        EQUALS(expectedDrawn, true);
        EQUALS(refused, true);
        EQUALS(drawn, true);
        EQUALS(drained, true);
        EQUALS(text.Picture() == expected.Picture(), true);
    });

    IT("keeps an outgrown atlas until the lists that read it have run, and returns every SRV slot", {
        const std::string pangram = "The quick brown fox jumps over the lazy dog 0123456789";
        DX12TexturesTests::Text text(true);
        EQUALS(text.ready, true);
        const auto freeSlots = text.overlay.backend.GetFreeSRVSlotCount();
        bool drawn           = true;
        size_t fewestFree    = freeSlots;
        // The GPU stays a few frames behind while every size adds glyphs and the atlas grows.
        for (UINT64 frame = 1; frame <= 40; ++frame) {
            text.overlay.HoldUntil(frame);
            drawn      = text.Draw(pangram, 10.0f + 2.0f * static_cast<float>(frame)) && drawn;
            fewestFree = std::min(fewestFree, text.overlay.backend.GetFreeSRVSlotCount());
            if (frame > 8) {
                text.overlay.gate->Signal(frame - 8);
                text.overlay.backend.GetFrameFence()->SetEventOnCompletion(frame - 8, nullptr);
            }
        }
        const bool drained = text.overlay.ReleaseAndDrain();
        text.textures.Reset(text.overlay.backend);

        EQUALS(drawn, true);
        EQUALS(drained, true);
        EQUALS(text.texturesValid, true);
        LESSER(fewestFree, freeSlots - 1);
        EQUALS(text.overlay.backend.GetFreeSRVSlotCount(), freeSlots);
    });

    IT("draws the same glyphs as imgui_impl_dx12 when uploads share the ring with frames still on the GPU", {
        const std::string pangram = "The quick brown fox jumps over the lazy dog 0123456789";
        const auto run            = [&pangram](DX12TexturesTests::Text &text, bool behind) {
            bool drawn = true;
            for (UINT64 frame = 1; frame <= 40; ++frame) {
                if (behind) {
                    text.overlay.HoldUntil(frame);
                }
                drawn = text.Draw(pangram, 10.0f + 3.0f * static_cast<float>(frame)) && drawn;
                if (behind && frame > 6) {
                    text.overlay.gate->Signal(frame - 6);
                    text.overlay.backend.GetFrameFence()->SetEventOnCompletion(frame - 6, nullptr);
                }
            }
            return drawn && (behind ? text.overlay.ReleaseAndDrain() : text.overlay.backend.WaitForGpu());
        };
        DX12TexturesTests::Text expected(false);
        EQUALS(expected.ready, true);
        const bool expectedDrawn = run(expected, false);
        DX12TexturesTests::Text text(true);
        EQUALS(text.ready, true);
        const bool drawn = run(text, true);

        EQUALS(expectedDrawn, true);
        EQUALS(drawn, true);
        EQUALS(text.texturesValid, true);
        EQUALS(text.Picture() == expected.Picture(), true);
    });
});
