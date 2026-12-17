/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "shared_copy_d3d12_ut.h"

#include <gui/backend/view_texture_d3d12.h>

#include <vector>

namespace ViewTextureD3D12Tests {

    // One game frame that paints the view in memory, as ViewD3D12::Render does. Not drained.
    inline bool Upload(SharedCopyD3D12Tests::Game &game, Framework::GUI::ViewTextureD3D12 &picture, uint32_t color, UINT width, UINT height = SharedCopyD3D12Tests::kSize) {
        const std::vector<uint32_t> pixels(static_cast<size_t>(width) * height, color);
        game.backend.Begin();
        const bool uploaded = picture.Upload(reinterpret_cast<const uint8_t *>(pixels.data()), width, height);
        game.backend.End();
        return uploaded;
    }

    // Records a read of a texture that rests in PIXEL_SHADER_RESOURCE, as a draw of the view would.
    inline SharedCopyD3D12Tests::Drawn Read(SharedCopyD3D12Tests::Game &game, ID3D12Resource *texture) {
        const auto desc = texture->GetDesc();
        SharedCopyD3D12Tests::Drawn drawn;
        drawn.width       = static_cast<UINT>(desc.Width);
        drawn.readback    = game.CreateBuffer(D3D12_HEAP_TYPE_READBACK, desc.Height);
        const auto target = SharedCopyD3D12Tests::Game::Footprint(drawn.readback.Get(), drawn.width, desc.Height);
        const auto source = SharedCopyD3D12Tests::Game::Subresource(texture);
        game.backend.Begin();
        auto *list = game.backend.GetGraphicsCommandList();
        Framework::Graphics::TransitionResource(list, texture, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_SOURCE);
        list->CopyTextureRegion(&target, 0, 0, 0, &source, nullptr);
        Framework::Graphics::TransitionResource(list, texture, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        game.backend.End();
        return drawn;
    }

    // Whether somebody besides the caller's one raw reference still holds the texture.
    inline bool IsHeld(ID3D12Resource *texture) {
        texture->AddRef();
        return texture->Release() > 1;
    }
} // namespace ViewTextureD3D12Tests

// Held queues run again and drain before any check can fail, so a failing one never frees what they still read.
MODULE(view_texture_d3d12, {

    IT("keeps a resized view's old picture until ImGui stopped drawing it and the last list that could has run", {
        SharedCopyD3D12Tests::Game game;
        EQUALS(game.Create(), true);
        auto picture     = std::make_unique<Framework::GUI::ViewTextureD3D12>(game.backend);
        const auto slots = game.backend.GetFreeSRVSlotCount();

        bool painted = ViewTextureD3D12Tests::Upload(game, *picture, SharedCopyD3D12Tests::kRed, SharedCopyD3D12Tests::kSize);
        Microsoft::WRL::ComPtr<ID3D12Resource> old(picture->Get());
        const auto oldHandle = picture->GetHandle().ptr;
        picture->OnImGuiFrame();

        // The frame that resizes swaps at once, with the new picture filled.
        painted              = painted && ViewTextureD3D12Tests::Upload(game, *picture, SharedCopyD3D12Tests::kGreen, SharedCopyD3D12Tests::kSize * 2);
        const bool swapped   = picture->Is(SharedCopyD3D12Tests::kSize * 2, SharedCopyD3D12Tests::kSize) && picture->GetHandle().ptr != oldHandle;
        const bool drained   = game.backend.WaitForGpu();
        const bool untilDraw = ViewTextureD3D12Tests::IsHeld(old.Get());

        // Presents go on drawing ImGui's last frame, which still has the old picture, until the next one is built.
        game.Hold(game.warp.queue.Get());
        const auto lastDraw = ViewTextureD3D12Tests::Read(game, old.Get());
        picture->OnImGuiFrame();
        picture->OnImGuiFrame();
        const bool untilFence   = ViewTextureD3D12Tests::IsHeld(old.Get());
        const auto slotsWhile   = game.backend.GetFreeSRVSlotCount();
        const bool secondResize = ViewTextureD3D12Tests::Upload(game, *picture, SharedCopyD3D12Tests::kBlue, SharedCopyD3D12Tests::kSize);

        game.Resume();
        const bool ran = game.backend.WaitForGpu();
        picture->OnImGuiFrame();
        const bool freed     = !ViewTextureD3D12Tests::IsHeld(old.Get());
        const auto slotsFree = game.backend.GetFreeSRVSlotCount();
        const auto current   = ViewTextureD3D12Tests::Read(game, picture->Get());
        const bool done      = game.backend.WaitForGpu();
        Framework::GUI::ViewTextureD3D12::Release(std::move(picture));

        EQUALS(painted && swapped, true);
        EQUALS(drained && ran && done, true);
        EQUALS(untilDraw, true);
        EQUALS(untilFence, true);
        EQUALS(slotsWhile, slots - 2);
        EQUALS(secondResize, false);
        EQUALS(lastDraw.Pixel(0, 0), SharedCopyD3D12Tests::kRed);
        EQUALS(freed, true);
        EQUALS(slotsFree, slots - 1);
        EQUALS(current.Pixel(SharedCopyD3D12Tests::kSize * 2 - 1, SharedCopyD3D12Tests::kSize - 1), SharedCopyD3D12Tests::kGreen);
        EQUALS(game.backend.GetFreeSRVSlotCount(), slots);
    });

    IT("keeps the old picture when no new one is to be had, leaves ImGui its slots, and tries again a second later", {
        SharedCopyD3D12Tests::Game game;
        EQUALS(game.Create(), true);
        auto picture        = std::make_unique<Framework::GUI::ViewTextureD3D12>(game.backend);
        const auto allSlots = game.backend.GetFreeSRVSlotCount();
        bool painted        = ViewTextureD3D12Tests::Upload(game, *picture, SharedCopyD3D12Tests::kRed, SharedCopyD3D12Tests::kSize);
        auto *old           = picture->Get();

        // Other views hold all but the last few slots.
        std::vector<int> taken;
        while (game.backend.GetFreeSRVSlotCount() > 8) {
            taken.push_back(game.backend.AllocateSRVSlot());
        }
        const bool withoutSlot = ViewTextureD3D12Tests::Upload(game, *picture, SharedCopyD3D12Tests::kGreen, SharedCopyD3D12Tests::kSize * 2);
        const bool keptPicture = picture->Get() == old && picture->GetHandle().ptr != 0;
        const auto leftOver    = game.backend.GetFreeSRVSlotCount();
        for (const int slot : taken) {
            game.backend.FreeSRVSlot(slot);
        }
        const bool atOnce = ViewTextureD3D12Tests::Upload(game, *picture, SharedCopyD3D12Tests::kGreen, SharedCopyD3D12Tests::kSize * 2);
        Sleep(1050);
        const bool later = ViewTextureD3D12Tests::Upload(game, *picture, SharedCopyD3D12Tests::kGreen, SharedCopyD3D12Tests::kSize * 2);

        // A size D3D12 refuses stands in for one there is no memory for. The first resize has to be over for it to get that far.
        picture->OnImGuiFrame();
        game.backend.Begin();
        game.backend.End();
        bool drained = game.backend.WaitForGpu();
        picture->OnImGuiFrame();
        auto *second     = picture->Get();
        const auto slots = game.backend.GetFreeSRVSlotCount();
        game.backend.Begin();
        const bool refused = picture->Copy({nullptr, 1u << 27, 1});
        game.backend.End();
        const bool keptSecond = picture->Get() == second && game.backend.GetFreeSRVSlotCount() == slots;
        const auto shown      = ViewTextureD3D12Tests::Read(game, picture->Get());
        drained               = game.backend.WaitForGpu() && drained;
        Framework::GUI::ViewTextureD3D12::Release(std::move(picture));

        EQUALS(painted && drained, true);
        EQUALS(withoutSlot, false);
        EQUALS(keptPicture, true);
        EQUALS(leftOver, 8u);
        EQUALS(atOnce, false);
        EQUALS(later, true);
        EQUALS(slots, allSlots - 1);
        EQUALS(refused, false);
        EQUALS(keptSecond, true);
        EQUALS(shown.Pixel(SharedCopyD3D12Tests::kSize * 2 - 1, 0), SharedCopyD3D12Tests::kGreen);
    });

    IT("uploads only into buffers no frame on the GPU still reads", {
        SharedCopyD3D12Tests::Game game;
        EQUALS(game.Create(), true);
        auto picture = std::make_unique<Framework::GUI::ViewTextureD3D12>(game.backend);

        game.Hold(game.warp.queue.Get());
        const bool first   = ViewTextureD3D12Tests::Upload(game, *picture, SharedCopyD3D12Tests::kRed, SharedCopyD3D12Tests::kSize);
        const auto asRed   = ViewTextureD3D12Tests::Read(game, picture->Get());
        const bool second  = ViewTextureD3D12Tests::Upload(game, *picture, SharedCopyD3D12Tests::kGreen, SharedCopyD3D12Tests::kSize);
        const auto asGreen = ViewTextureD3D12Tests::Read(game, picture->Get());
        const bool third   = ViewTextureD3D12Tests::Upload(game, *picture, SharedCopyD3D12Tests::kRed, SharedCopyD3D12Tests::kSize);
        const bool fourth  = ViewTextureD3D12Tests::Upload(game, *picture, SharedCopyD3D12Tests::kBlue, SharedCopyD3D12Tests::kSize);
        game.Resume();
        bool drained       = game.backend.WaitForGpu();
        const bool retried = ViewTextureD3D12Tests::Upload(game, *picture, SharedCopyD3D12Tests::kBlue, SharedCopyD3D12Tests::kSize);
        const auto asBlue  = ViewTextureD3D12Tests::Read(game, picture->Get());
        drained            = game.backend.WaitForGpu() && drained;
        Framework::GUI::ViewTextureD3D12::Release(std::move(picture));

        EQUALS(first && second && third, true);
        EQUALS(fourth, false);
        EQUALS(retried && drained, true);
        EQUALS(asRed.Pixel(0, 0), SharedCopyD3D12Tests::kRed);
        EQUALS(asGreen.Pixel(0, 0), SharedCopyD3D12Tests::kGreen);
        EQUALS(asBlue.Pixel(0, 0), SharedCopyD3D12Tests::kBlue);
    });

    IT("lets go of a closed view once the lists from before have run, however much is queued since", {
        SharedCopyD3D12Tests::Game game;
        EQUALS(game.Create(), true);
        auto picture = std::make_unique<Framework::GUI::ViewTextureD3D12>(game.backend);
        auto copy    = Framework::GUI::SharedCopyD3D12::Create(game.backend);
        EQUALS(copy != nullptr, true);
        const bool sent = game.Paint(*copy, SharedCopyD3D12Tests::kRed);
        game.Settle(*copy);

        // The last frame with the view in it, then one the game queues after the view was closed.
        game.Hold(game.warp.queue.Get());
        const auto withView = game.gateValue;
        game.backend.Begin();
        const bool copied = picture->Copy(copy->Acquire(false));
        game.backend.End();
        const auto start       = GetTickCount64();
        const bool usedPicture = !picture->IsUnused();
        const bool usedCopy    = !copy->IsUnused();
        game.Hold(game.warp.queue.Get());
        game.backend.Begin();
        game.backend.End();
        const bool stillUsed = !picture->IsUnused();

        game.gate->Signal(withView);
        while ((!picture->IsUnused() || !copy->IsUnused()) && GetTickCount64() - start < 2000) {
            Sleep(1);
        }
        const bool unused  = picture->IsUnused() && copy->IsUnused();
        const auto closing = GetTickCount64();
        Framework::GUI::ViewTextureD3D12::Release(std::move(picture));
        Framework::GUI::SharedCopyD3D12::Release(std::move(copy));
        const auto waited = GetTickCount64() - closing;

        game.Resume();
        const bool drained = game.backend.WaitForGpu();
        EQUALS(sent && copied, true);
        EQUALS(usedPicture && usedCopy && stillUsed, true);
        EQUALS(unused, true);
        LESSER(waited, 100u);
        EQUALS(drained, true);
    });
});
