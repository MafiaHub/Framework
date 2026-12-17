/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "d3d12_backend_ut.h"

#include <graphics/backend/d3d12_barrier.h>
#include <gui/backend/shared_copy_d3d12.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <memory>

namespace SharedCopyD3D12Tests {

    constexpr UINT kSize       = 8;
    constexpr uint32_t kRed    = 0xFFFF0000;
    constexpr uint32_t kGreen  = 0xFF00FF00;
    constexpr uint32_t kBlue   = 0xFF0000FF;
    constexpr uint32_t kNoDraw = 0;
    constexpr uint32_t kNotRun = 1; // the GPU never finished the frame, so there is nothing to read

    // What one game frame drew from a copy. Read it once the frame has run.
    struct Drawn {
        Microsoft::WRL::ComPtr<ID3D12Resource> readback;
        UINT width = 0;
        bool ran   = true;

        uint32_t Pixel(UINT x, UINT y) const {
            if (!ran) {
                return kNotRun;
            }
            if (!readback) {
                return kNoDraw;
            }
            void *mapped = nullptr;
            readback->Map(0, nullptr, &mapped);
            uint32_t pixel;
            std::memcpy(&pixel, static_cast<const uint8_t *>(mapped) + y * D3D12_TEXTURE_DATA_PITCH_ALIGNMENT + x * 4, sizeof(pixel));
            readback->Unmap(0, nullptr);
            return pixel;
        }
    };

    // A game on WARP whose queue, and the copies' queue, can be held up like a GPU that has fallen behind.
    struct Game {
        D3D12BackendTests::Device warp;
        std::unique_ptr<D3D12BackendTests::FakeSwapChain> chain;
        Framework::Graphics::D3D12Backend backend;
        Microsoft::WRL::ComPtr<ID3D12Fence> gate;
        UINT64 gateValue = 0;

        ~Game() {
            backend.Shutdown();
        }

        bool Create() {
            if (!warp.Create() || FAILED(warp.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&gate)))) {
                return false;
            }
            chain = std::make_unique<D3D12BackendTests::FakeSwapChain>(warp.device.Get(), DXGI_FORMAT_B8G8R8A8_UNORM, 64, 64);
            Framework::Graphics::RendererConfiguration opts {};
            opts.d3d12.swapchain    = chain.get();
            opts.d3d12.commandQueue = warp.queue.Get();
            return backend.Init(opts);
        }

        Microsoft::WRL::ComPtr<ID3D12Resource> CreateBuffer(D3D12_HEAP_TYPE type, UINT height) {
            D3D12_HEAP_PROPERTIES heap {};
            heap.Type = type;
            D3D12_RESOURCE_DESC desc {};
            desc.Dimension        = D3D12_RESOURCE_DIMENSION_BUFFER;
            desc.Width            = D3D12_TEXTURE_DATA_PITCH_ALIGNMENT * height;
            desc.Height           = 1;
            desc.DepthOrArraySize = 1;
            desc.MipLevels        = 1;
            desc.SampleDesc.Count = 1;
            desc.Layout           = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
            Microsoft::WRL::ComPtr<ID3D12Resource> buffer;
            warp.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, type == D3D12_HEAP_TYPE_UPLOAD ? D3D12_RESOURCE_STATE_GENERIC_READ : D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&buffer));
            return buffer;
        }

        static D3D12_TEXTURE_COPY_LOCATION Footprint(ID3D12Resource *buffer, UINT width, UINT height) {
            D3D12_TEXTURE_COPY_LOCATION location {};
            location.pResource                 = buffer;
            location.Type                      = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
            location.PlacedFootprint.Footprint = {DXGI_FORMAT_B8G8R8A8_UNORM, width, height, 1, D3D12_TEXTURE_DATA_PITCH_ALIGNMENT};
            return location;
        }

        static D3D12_TEXTURE_COPY_LOCATION Subresource(ID3D12Resource *texture) {
            D3D12_TEXTURE_COPY_LOCATION location {};
            location.pResource = texture;
            location.Type      = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            return location;
        }

        // Paints one color as CEF does: into a shared texture whose handle closes when the paint returns.
        bool Paint(Framework::GUI::SharedCopyD3D12 &copy, uint32_t color, bool popup = false, UINT size = kSize, uint32_t generation = 1) {
            D3D12_HEAP_PROPERTIES heap {};
            heap.Type = D3D12_HEAP_TYPE_DEFAULT;
            D3D12_RESOURCE_DESC desc {};
            desc.Dimension        = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
            desc.Width            = size;
            desc.Height           = size;
            desc.DepthOrArraySize = 1;
            desc.MipLevels        = 1;
            desc.Format           = DXGI_FORMAT_B8G8R8A8_UNORM;
            desc.SampleDesc.Count = 1;
            Microsoft::WRL::ComPtr<ID3D12Resource> texture;
            const auto upload = CreateBuffer(D3D12_HEAP_TYPE_UPLOAD, size);
            if (!upload || FAILED(warp.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_SHARED, &desc, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&texture)))) {
                return false;
            }
            void *mapped = nullptr;
            upload->Map(0, nullptr, &mapped);
            for (UINT y = 0; y < size; ++y) {
                for (UINT x = 0; x < size; ++x) {
                    std::memcpy(static_cast<uint8_t *>(mapped) + y * D3D12_TEXTURE_DATA_PITCH_ALIGNMENT + x * 4, &color, sizeof(color));
                }
            }

            // Chromium draws on a device of its own, so its work never waits behind a held queue
            Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue;
            Microsoft::WRL::ComPtr<ID3D12CommandAllocator> allocator;
            Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> list;
            Microsoft::WRL::ComPtr<ID3D12Fence> fence;
            D3D12_COMMAND_QUEUE_DESC queueDesc {};
            warp.device->CreateCommandQueue(&queueDesc, IID_PPV_ARGS(&queue));
            warp.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator));
            warp.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr, IID_PPV_ARGS(&list));
            warp.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence));
            const auto target = Subresource(texture.Get());
            const auto source = Footprint(upload.Get(), size, size);
            Framework::Graphics::TransitionResource(list.Get(), texture.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
            list->CopyTextureRegion(&target, 0, 0, 0, &source, nullptr);
            Framework::Graphics::TransitionResource(list.Get(), texture.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
            list->Close();
            ID3D12CommandList *lists[] {list.Get()};
            queue->ExecuteCommandLists(1, lists);
            queue->Signal(fence.Get(), 1);
            fence->SetEventOnCompletion(1, nullptr);

            HANDLE handle = nullptr;
            if (FAILED(warp.device->CreateSharedHandle(texture.Get(), nullptr, GENERIC_ALL, nullptr, &handle))) {
                return false;
            }
            copy.Paint(handle, popup, generation);
            CloseHandle(handle);
            return true;
        }

        // Records what a view draws from the copy onto the backend's open list, as ViewD3D12 does.
        Drawn Draw(Framework::GUI::SharedCopyD3D12 &copy, bool again = false) {
            Drawn drawn;
            const auto frame = copy.Acquire(again);
            if (!frame.texture) {
                return drawn;
            }
            drawn.width       = frame.width;
            drawn.readback    = CreateBuffer(D3D12_HEAP_TYPE_READBACK, frame.height);
            const auto target = Footprint(drawn.readback.Get(), frame.width, frame.height);
            const auto source = Subresource(frame.texture);
            backend.GetGraphicsCommandList()->CopyTextureRegion(&target, 0, 0, 0, &source, nullptr);
            return drawn;
        }

        // One whole game frame, drained.
        Drawn Frame(Framework::GUI::SharedCopyD3D12 &copy) {
            backend.Begin();
            auto drawn = Draw(copy);
            backend.End();
            drawn.ran = backend.WaitForGpu();
            return drawn;
        }

        // The queue runs nothing submitted from here on until Resume.
        void Hold(ID3D12CommandQueue *queue) {
            queue->Wait(gate.Get(), ++gateValue);
        }

        void Resume() {
            gate->Signal(gateValue);
        }

        // Ticks a copy, and waits for whatever that submitted.
        void Settle(Framework::GUI::SharedCopyD3D12 &copy, const POINT *popupAt = nullptr, uint32_t generation = 1) {
            const auto queue = Framework::GUI::SharedCopyQueueD3D12::Get(warp.device.Get());
            queue->fence->SetEventOnCompletion(queue->fenceValue, nullptr);
            copy.Update(popupAt, generation);
            queue->fence->SetEventOnCompletion(queue->fenceValue, nullptr);
        }
    };
} // namespace SharedCopyD3D12Tests

// Held queues run again and drain before any check can fail, so a failing one never frees what they still read.
MODULE(shared_copy_d3d12, {

    IT("takes the paints of every view through one queue, which goes with the last of them", {
        SharedCopyD3D12Tests::Game game;
        EQUALS(game.Create(), true);
        auto red   = Framework::GUI::SharedCopyD3D12::Create(game.backend);
        auto green = Framework::GUI::SharedCopyD3D12::Create(game.backend);
        auto blue  = Framework::GUI::SharedCopyD3D12::Create(game.backend);
        EQUALS(red && green && blue, true);

        auto queue         = Framework::GUI::SharedCopyQueueD3D12::Get(game.warp.device.Get());
        const bool painted = game.Paint(*red, SharedCopyD3D12Tests::kRed) && game.Paint(*green, SharedCopyD3D12Tests::kGreen) && game.Paint(*blue, SharedCopyD3D12Tests::kBlue);
        red->Update(nullptr, 1);
        green->Update(nullptr, 1);
        blue->Update(nullptr, 1);
        const auto submitted = queue->fenceValue;
        queue->fence->SetEventOnCompletion(submitted, nullptr);
        const auto fromRed   = game.Frame(*red);
        const auto fromGreen = game.Frame(*green);
        const auto fromBlue  = game.Frame(*blue);
        const auto repeated  = game.Frame(*blue);

        const std::weak_ptr<Framework::GUI::SharedCopyQueueD3D12> left = queue;
        queue.reset();
        Framework::GUI::SharedCopyD3D12::Release(std::move(red));
        Framework::GUI::SharedCopyD3D12::Release(std::move(green));
        const bool keptForBlue = !left.expired();
        Framework::GUI::SharedCopyD3D12::Release(std::move(blue));

        EQUALS(painted, true);
        EQUALS(submitted, 3u);
        EQUALS(fromRed.Pixel(0, 0), SharedCopyD3D12Tests::kRed);
        EQUALS(fromGreen.Pixel(0, 0), SharedCopyD3D12Tests::kGreen);
        EQUALS(fromBlue.Pixel(SharedCopyD3D12Tests::kSize - 1, SharedCopyD3D12Tests::kSize - 1), SharedCopyD3D12Tests::kBlue);
        EQUALS(repeated.Pixel(0, 0), SharedCopyD3D12Tests::kNoDraw);
        EQUALS(keptForBlue, true);
        EQUALS(left.expired(), true);
    });

    IT("never stalls the painting thread behind a held queue, and still shows the last paint once it runs", {
        SharedCopyD3D12Tests::Game game;
        EQUALS(game.Create(), true);
        auto copy  = Framework::GUI::SharedCopyD3D12::Create(game.backend);
        auto other = Framework::GUI::SharedCopyD3D12::Create(game.backend);
        EQUALS(copy && other, true);
        const auto queue = Framework::GUI::SharedCopyQueueD3D12::Get(game.warp.device.Get());

        game.Hold(queue->queue.Get());
        bool painted         = game.Paint(*copy, SharedCopyD3D12Tests::kRed) && game.Paint(*other, SharedCopyD3D12Tests::kRed);
        ULONGLONG longest    = 0;
        int framesAsked      = 0;
        const uint32_t seq[] = {SharedCopyD3D12Tests::kGreen, SharedCopyD3D12Tests::kRed, SharedCopyD3D12Tests::kBlue};
        for (const auto color : seq) {
            const auto start = GetTickCount64();
            framesAsked += copy->IsBehind() ? 0 : 1;
            copy->Update(nullptr, 1);
            other->Update(nullptr, 1);
            longest = std::max(longest, GetTickCount64() - start);
            painted = painted && game.Paint(*copy, color);
        }
        copy->Update(nullptr, 1);
        const auto submitted = queue->fenceValue;
        const auto whileHeld = game.Frame(*copy);

        // Nothing is painted from here on: the page has gone still.
        game.Resume();
        queue->fence->SetEventOnCompletion(queue->fenceValue, nullptr);
        const bool behindOnBlue = copy->IsBehind();
        game.Settle(*copy);
        const bool caughtUp   = !copy->IsBehind();
        const auto afterwards = game.Frame(*copy);

        Framework::GUI::SharedCopyD3D12::Release(std::move(copy));
        Framework::GUI::SharedCopyD3D12::Release(std::move(other));
        EQUALS(painted, true);
        LESSER(longest, 100u);
        // The one before the copy was submitted: a second could have Chromium draw into the texture it reads.
        EQUALS(framesAsked, 1);
        EQUALS(behindOnBlue, true);
        EQUALS(caughtUp, true);
        EQUALS(submitted, 2u);
        EQUALS(whileHeld.Pixel(0, 0), SharedCopyD3D12Tests::kNoDraw);
        EQUALS(afterwards.Pixel(0, 0), SharedCopyD3D12Tests::kBlue);
    });

    IT("writes no texture a game frame still reads, and holds a paint back when that leaves none", {
        SharedCopyD3D12Tests::Game game;
        EQUALS(game.Create(), true);
        auto copy = Framework::GUI::SharedCopyD3D12::Create(game.backend);
        EQUALS(copy != nullptr, true);

        // A frame on a held queue reads red, then more paints than the ring has textures arrive.
        bool painted = game.Paint(*copy, SharedCopyD3D12Tests::kRed);
        game.Settle(*copy);
        game.Hold(game.warp.queue.Get());
        game.backend.Begin();
        const auto inFlight = game.Draw(*copy);
        game.backend.End();
        for (int i = 0; i < Framework::GUI::SharedCopyD3D12::kStagingTextures + 1; ++i) {
            painted = painted && game.Paint(*copy, SharedCopyD3D12Tests::kGreen);
            game.Settle(*copy);
        }
        game.Resume();
        const bool drained = game.backend.WaitForGpu();

        // One frame reads every texture of the ring: the next paint has to wait for it.
        game.backend.Begin();
        SharedCopyD3D12Tests::Drawn reads[Framework::GUI::SharedCopyD3D12::kStagingTextures];
        reads[0] = game.Draw(*copy);
        for (int i = 1; i < Framework::GUI::SharedCopyD3D12::kStagingTextures; ++i) {
            painted = painted && game.Paint(*copy, SharedCopyD3D12Tests::kRed);
            game.Settle(*copy);
            reads[i] = game.Draw(*copy);
        }
        painted = painted && game.Paint(*copy, SharedCopyD3D12Tests::kBlue);
        game.Settle(*copy);
        const auto early  = game.Draw(*copy);
        const bool behind = copy->IsBehind();
        game.backend.End();
        const bool ran = game.backend.WaitForGpu();
        game.Settle(*copy);
        const auto afterwards = game.Frame(*copy);

        Framework::GUI::SharedCopyD3D12::Release(std::move(copy));
        EQUALS(painted, true);
        EQUALS(drained && ran, true);
        EQUALS(inFlight.Pixel(0, 0), SharedCopyD3D12Tests::kRed);
        EQUALS(reads[0].Pixel(0, 0), SharedCopyD3D12Tests::kGreen);
        EQUALS(reads[Framework::GUI::SharedCopyD3D12::kStagingTextures - 1].Pixel(0, 0), SharedCopyD3D12Tests::kRed);
        EQUALS(early.Pixel(0, 0), SharedCopyD3D12Tests::kNoDraw);
        EQUALS(behind, true);
        EQUALS(afterwards.Pixel(0, 0), SharedCopyD3D12Tests::kBlue);
    });

    IT("draws the popup over the page where it sits, and leaves nothing of it behind", {
        SharedCopyD3D12Tests::Game game;
        EQUALS(game.Create(), true);
        auto copy = Framework::GUI::SharedCopyD3D12::Create(game.backend);
        EQUALS(copy != nullptr, true);

        bool painted = game.Paint(*copy, SharedCopyD3D12Tests::kRed);
        game.Settle(*copy);
        (void)game.Frame(*copy);

        // Opened partly outside the page. RenderHandler asks for the page again, and its paint may come second.
        const POINT at {static_cast<LONG>(SharedCopyD3D12Tests::kSize) - 2, -1};
        painted = painted && game.Paint(*copy, SharedCopyD3D12Tests::kGreen, true, 4);
        game.Settle(*copy, &at);
        const bool waiting = copy->IsBehind();
        const auto alone   = game.Frame(*copy);
        painted            = painted && game.Paint(*copy, SharedCopyD3D12Tests::kRed);
        game.Settle(*copy, &at);
        const auto open = game.Frame(*copy);

        // The popup repaints alone, then closes.
        painted = painted && game.Paint(*copy, SharedCopyD3D12Tests::kBlue, true, 4);
        game.Settle(*copy, &at);
        const auto repainted = game.Frame(*copy);
        painted              = painted && game.Paint(*copy, SharedCopyD3D12Tests::kRed);
        game.Settle(*copy);
        const auto closed = game.Frame(*copy);

        Framework::GUI::SharedCopyD3D12::Release(std::move(copy));
        EQUALS(painted, true);
        EQUALS(alone.Pixel(0, 0), SharedCopyD3D12Tests::kNoDraw);
        EQUALS(waiting, false);
        EQUALS(open.Pixel(SharedCopyD3D12Tests::kSize - 2, 0), SharedCopyD3D12Tests::kGreen);
        EQUALS(open.Pixel(SharedCopyD3D12Tests::kSize - 1, 2), SharedCopyD3D12Tests::kGreen);
        EQUALS(open.Pixel(SharedCopyD3D12Tests::kSize - 1, 3), SharedCopyD3D12Tests::kRed);
        EQUALS(open.Pixel(SharedCopyD3D12Tests::kSize - 3, 0), SharedCopyD3D12Tests::kRed);
        EQUALS(repainted.Pixel(SharedCopyD3D12Tests::kSize - 2, 0), SharedCopyD3D12Tests::kBlue);
        EQUALS(repainted.Pixel(0, 0), SharedCopyD3D12Tests::kRed);
        EQUALS(closed.Pixel(SharedCopyD3D12Tests::kSize - 2, 0), SharedCopyD3D12Tests::kRed);
    });

    IT("shows nothing of a popup in the one that opened in its place while a copy ran", {
        SharedCopyD3D12Tests::Game game;
        EQUALS(game.Create(), true);
        auto copy = Framework::GUI::SharedCopyD3D12::Create(game.backend);
        EQUALS(copy != nullptr, true);
        const auto queue = Framework::GUI::SharedCopyQueueD3D12::Get(game.warp.device.Get());
        const POINT at {0, 0};

        bool painted = game.Paint(*copy, SharedCopyD3D12Tests::kRed) && game.Paint(*copy, SharedCopyD3D12Tests::kGreen, true, 4, 1);
        game.Settle(*copy, &at, 1);
        const auto first = game.Frame(*copy);

        // Closed and opened again before a tick could see it closed. The page is asked for at once, the popup paints later.
        game.Hold(queue->queue.Get());
        painted = painted && game.Paint(*copy, SharedCopyD3D12Tests::kRed);
        copy->Update(&at, 1);
        painted = painted && game.Paint(*copy, SharedCopyD3D12Tests::kRed);
        copy->Update(&at, 3);
        game.Resume();
        game.Settle(*copy, &at, 3);
        const auto between = game.Frame(*copy);
        painted            = painted && game.Paint(*copy, SharedCopyD3D12Tests::kBlue, true, 4, 3);
        game.Settle(*copy, &at, 3);
        const auto second = game.Frame(*copy);

        // This one even painted before the tick that sees the change.
        painted = painted && game.Paint(*copy, SharedCopyD3D12Tests::kRed) && game.Paint(*copy, SharedCopyD3D12Tests::kGreen, true, 4, 5);
        game.Settle(*copy, &at, 5);
        const auto third = game.Frame(*copy);

        Framework::GUI::SharedCopyD3D12::Release(std::move(copy));
        EQUALS(painted, true);
        EQUALS(first.Pixel(0, 0), SharedCopyD3D12Tests::kGreen);
        EQUALS(between.Pixel(0, 0), SharedCopyD3D12Tests::kRed);
        EQUALS(second.Pixel(0, 0), SharedCopyD3D12Tests::kBlue);
        EQUALS(second.Pixel(SharedCopyD3D12Tests::kSize - 1, SharedCopyD3D12Tests::kSize - 1), SharedCopyD3D12Tests::kRed);
        EQUALS(third.Pixel(0, 0), SharedCopyD3D12Tests::kGreen);
    });

    IT("follows a resize while a frame still reads the old size", {
        SharedCopyD3D12Tests::Game game;
        EQUALS(game.Create(), true);
        auto copy = Framework::GUI::SharedCopyD3D12::Create(game.backend);
        EQUALS(copy != nullptr, true);

        bool painted = game.Paint(*copy, SharedCopyD3D12Tests::kRed);
        game.Settle(*copy);
        game.Hold(game.warp.queue.Get());
        game.backend.Begin();
        const auto before = game.Draw(*copy);
        game.backend.End();
        // Twice: the first leaves the old texture the latest until it lands, the second could free it.
        for (int i = 0; i < 2; ++i) {
            painted = painted && game.Paint(*copy, SharedCopyD3D12Tests::kGreen, false, SharedCopyD3D12Tests::kSize * 2);
            game.Settle(*copy);
        }
        game.Resume();
        const bool drained = game.backend.WaitForGpu();
        const auto after   = game.Frame(*copy);

        Framework::GUI::SharedCopyD3D12::Release(std::move(copy));
        EQUALS(painted, true);
        EQUALS(drained, true);
        EQUALS(before.Pixel(SharedCopyD3D12Tests::kSize - 1, SharedCopyD3D12Tests::kSize - 1), SharedCopyD3D12Tests::kRed);
        EQUALS(after.width, SharedCopyD3D12Tests::kSize * 2);
        EQUALS(after.Pixel(SharedCopyD3D12Tests::kSize * 2 - 1, SharedCopyD3D12Tests::kSize * 2 - 1), SharedCopyD3D12Tests::kGreen);
    });

    IT("asks for a new paint when a texture did not open, and shows that one", {
        SharedCopyD3D12Tests::Game game;
        EQUALS(game.Create(), true);
        auto copy = Framework::GUI::SharedCopyD3D12::Create(game.backend);
        EQUALS(copy != nullptr, true);

        bool painted = game.Paint(*copy, SharedCopyD3D12Tests::kRed);
        game.Settle(*copy);
        const auto before = game.Frame(*copy);
        const bool quiet  = !copy->NeedsPaint(false);
        copy->Paint(nullptr, false, 1);
        const bool tooSoon = copy->NeedsPaint(false);
        Sleep(300);
        const bool asked      = copy->NeedsPaint(false);
        const bool askedTwice = copy->NeedsPaint(false);
        painted               = painted && game.Paint(*copy, SharedCopyD3D12Tests::kGreen);
        game.Settle(*copy);
        const auto after     = game.Frame(*copy);
        const bool satisfied = !copy->NeedsPaint(false);

        Framework::GUI::SharedCopyD3D12::Release(std::move(copy));
        EQUALS(painted, true);
        EQUALS(before.Pixel(0, 0), SharedCopyD3D12Tests::kRed);
        EQUALS(quiet, true);
        EQUALS(tooSoon, false);
        EQUALS(asked, true);
        EQUALS(askedTwice, false);
        EQUALS(after.Pixel(0, 0), SharedCopyD3D12Tests::kGreen);
        EQUALS(satisfied, true);
    });

    IT("asks for the page and the popup apart, and for a popup only while it is open", {
        SharedCopyD3D12Tests::Game game;
        EQUALS(game.Create(), true);
        auto popupLost = Framework::GUI::SharedCopyD3D12::Create(game.backend);
        auto pageLost  = Framework::GUI::SharedCopyD3D12::Create(game.backend);
        EQUALS(popupLost && pageLost, true);

        // Whichever opens must not hide that the other did not.
        popupLost->Paint(nullptr, true, 1);
        pageLost->Paint(nullptr, false, 1);
        Sleep(300);
        const bool painted    = game.Paint(*popupLost, SharedCopyD3D12Tests::kRed) && game.Paint(*pageLost, SharedCopyD3D12Tests::kGreen, true, 4, 1);
        const bool popupAsked = popupLost->NeedsPaint(true) && !popupLost->NeedsPaint(false);
        const bool pageAsked  = pageLost->NeedsPaint(false) && !pageLost->NeedsPaint(true);

        game.Settle(*popupLost, nullptr, 2);
        Sleep(1050);
        const bool askedClosed = popupLost->NeedsPaint(true);

        Framework::GUI::SharedCopyD3D12::Release(std::move(popupLost));
        Framework::GUI::SharedCopyD3D12::Release(std::move(pageLost));
        EQUALS(painted, true);
        EQUALS(popupAsked, true);
        EQUALS(pageAsked, true);
        EQUALS(askedClosed, false);
    });

    IT("stops submitting once the device is removed", {
        SharedCopyD3D12Tests::Game game;
        EQUALS(game.Create(), true);
        auto copy = Framework::GUI::SharedCopyD3D12::Create(game.backend);
        Microsoft::WRL::ComPtr<ID3D12Device5> device;
        EQUALS(copy && SUCCEEDED(game.warp.device.As(&device)), true);

        const auto queue   = Framework::GUI::SharedCopyQueueD3D12::Get(game.warp.device.Get());
        const bool painted = game.Paint(*copy, SharedCopyD3D12Tests::kRed);
        copy->Update(nullptr, 1);
        const auto before    = queue->fenceValue;
        const bool repainted = game.Paint(*copy, SharedCopyD3D12Tests::kGreen);
        device->RemoveDevice();
        copy->Update(nullptr, 1);
        copy->Paint(nullptr, false, 1);
        copy->Update(nullptr, 1);
        const auto submitted = queue->fenceValue;
        const auto start     = GetTickCount64();
        Framework::GUI::SharedCopyD3D12::Release(std::move(copy));
        const auto waited = GetTickCount64() - start;

        EQUALS(painted && repainted, true);
        EQUALS(before, 1u);
        EQUALS(submitted, before);
        LESSER(waited, 100u);
    });

    // Last: D3D12 hands out one device per adapter and process, and what this one leaks holds on to it.
    IT("keeps what a running copy uses when its view goes away", {
        SharedCopyD3D12Tests::Game game;
        EQUALS(game.Create(), true);
        auto copy = Framework::GUI::SharedCopyD3D12::Create(game.backend);
        EQUALS(copy != nullptr, true);

        const auto queue = Framework::GUI::SharedCopyQueueD3D12::Get(game.warp.device.Get());
        game.Hold(queue->queue.Get());
        const bool painted = game.Paint(*copy, SharedCopyD3D12Tests::kRed);
        copy->Update(nullptr, 1);
        const auto start = GetTickCount64();
        Framework::GUI::SharedCopyD3D12::Release(std::move(copy));
        const auto waited = GetTickCount64() - start;
        // Held by what was leaked too, not by this test alone.
        const bool kept = queue.use_count() > 1;

        game.Resume();
        queue->fence->SetEventOnCompletion(queue->fenceValue, nullptr);
        const auto device = game.warp.device->GetDeviceRemovedReason();

        EQUALS(painted, true);
        EQUALS(kept, true);
        LESSER(waited, 1000u);
        EQUALS(device, S_OK);
    });
});
