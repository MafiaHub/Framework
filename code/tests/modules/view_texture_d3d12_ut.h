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
    using namespace SharedCopyD3D12Tests;
    using Framework::GUI::ViewTextureD3D12;

    // One game frame that paints the view in memory, as ViewD3D12::Render does. Not drained.
    inline bool Upload(Game &game, ViewTextureD3D12 &picture, uint32_t color, UINT width, UINT height = kSize) {
        const std::vector<uint32_t> pixels(static_cast<size_t>(width) * height, color);
        game.backend.Begin();
        const bool uploaded = picture.Upload(reinterpret_cast<const uint8_t *>(pixels.data()), width, height);
        game.backend.End();
        return uploaded;
    }

    // Records a read of a texture that rests in PIXEL_SHADER_RESOURCE, as a draw of the view would.
    inline Drawn Read(Game &game, ID3D12Resource *texture) {
        const auto desc = texture->GetDesc();
        Drawn drawn;
        drawn.width       = static_cast<UINT>(desc.Width);
        drawn.readback    = game.CreateBuffer(D3D12_HEAP_TYPE_READBACK, desc.Height);
        const auto target = Game::Footprint(drawn.readback.Get(), drawn.width, desc.Height);
        const auto source = Game::Subresource(texture);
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
    using namespace ViewTextureD3D12Tests;

    IT("keeps a resized view's old picture until ImGui stopped drawing it and the last list that could has run", {
        Game game;
        EQUALS(game.Create(), true);
        auto picture     = std::make_unique<ViewTextureD3D12>(game.backend);
        const auto slots = game.backend.GetFreeSRVSlotCount();

        bool painted = Upload(game, *picture, kRed, kSize);
        ComPtr<ID3D12Resource> old(picture->Get());
        const auto oldHandle = picture->GetHandle().ptr;
        picture->OnImGuiFrame();

        // The frame that resizes swaps at once, with the new picture filled.
        painted              = painted && Upload(game, *picture, kGreen, kSize * 2);
        const bool swapped   = picture->Is(kSize * 2, kSize) && picture->GetHandle().ptr != oldHandle;
        const bool drained   = game.backend.WaitForGpu();
        const bool untilDraw = IsHeld(old.Get());

        // Presents go on drawing ImGui's last frame, which still has the old picture, until the next one is built.
        game.Hold(game.warp.queue.Get());
        const auto lastDraw = Read(game, old.Get());
        picture->OnImGuiFrame();
        picture->OnImGuiFrame();
        const bool untilFence   = IsHeld(old.Get());
        const auto slotsWhile   = game.backend.GetFreeSRVSlotCount();
        const bool secondResize = Upload(game, *picture, kBlue, kSize);

        game.Resume();
        const bool ran = game.backend.WaitForGpu();
        picture->OnImGuiFrame();
        const bool freed     = !IsHeld(old.Get());
        const auto slotsFree = game.backend.GetFreeSRVSlotCount();
        const auto current   = Read(game, picture->Get());
        const bool done      = game.backend.WaitForGpu();
        ViewTextureD3D12::Release(std::move(picture));

        EQUALS(painted && swapped, true);
        EQUALS(drained && ran && done, true);
        EQUALS(untilDraw, true);
        EQUALS(untilFence, true);
        EQUALS(slotsWhile, slots - 2);
        EQUALS(secondResize, false);
        EQUALS(lastDraw.Pixel(0, 0), kRed);
        EQUALS(freed, true);
        EQUALS(slotsFree, slots - 1);
        EQUALS(current.Pixel(kSize * 2 - 1, kSize - 1), kGreen);
        EQUALS(game.backend.GetFreeSRVSlotCount(), slots);
    });

    IT("keeps the old picture when no new one is to be had, leaves ImGui its slots, and tries again a second later", {
        Game game;
        EQUALS(game.Create(), true);
        auto picture        = std::make_unique<ViewTextureD3D12>(game.backend);
        const auto allSlots = game.backend.GetFreeSRVSlotCount();
        bool painted        = Upload(game, *picture, kRed, kSize);
        auto *old           = picture->Get();

        // Other views hold all but the last few slots.
        std::vector<int> taken;
        while (game.backend.GetFreeSRVSlotCount() > 8) {
            taken.push_back(game.backend.AllocateSRVSlot());
        }
        const bool withoutSlot = Upload(game, *picture, kGreen, kSize * 2);
        const bool keptPicture = picture->Get() == old && picture->GetHandle().ptr != 0;
        const auto leftOver    = game.backend.GetFreeSRVSlotCount();
        for (const int slot : taken) {
            game.backend.FreeSRVSlot(slot);
        }
        const bool atOnce = Upload(game, *picture, kGreen, kSize * 2);
        Sleep(1050);
        const bool later = Upload(game, *picture, kGreen, kSize * 2);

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
        const auto shown      = Read(game, picture->Get());
        drained               = game.backend.WaitForGpu() && drained;
        ViewTextureD3D12::Release(std::move(picture));

        EQUALS(painted && drained, true);
        EQUALS(withoutSlot, false);
        EQUALS(keptPicture, true);
        EQUALS(leftOver, 8u);
        EQUALS(atOnce, false);
        EQUALS(later, true);
        EQUALS(slots, allSlots - 1);
        EQUALS(refused, false);
        EQUALS(keptSecond, true);
        EQUALS(shown.Pixel(kSize * 2 - 1, 0), kGreen);
    });

    IT("uploads only into buffers no frame on the GPU still reads", {
        Game game;
        EQUALS(game.Create(), true);
        auto picture = std::make_unique<ViewTextureD3D12>(game.backend);

        game.Hold(game.warp.queue.Get());
        const bool first   = Upload(game, *picture, kRed, kSize);
        const auto asRed   = Read(game, picture->Get());
        const bool second  = Upload(game, *picture, kGreen, kSize);
        const auto asGreen = Read(game, picture->Get());
        const bool third   = Upload(game, *picture, kRed, kSize);
        const bool fourth  = Upload(game, *picture, kBlue, kSize);
        game.Resume();
        bool drained       = game.backend.WaitForGpu();
        const bool retried = Upload(game, *picture, kBlue, kSize);
        const auto asBlue  = Read(game, picture->Get());
        drained            = game.backend.WaitForGpu() && drained;
        ViewTextureD3D12::Release(std::move(picture));

        EQUALS(first && second && third, true);
        EQUALS(fourth, false);
        EQUALS(retried && drained, true);
        EQUALS(asRed.Pixel(0, 0), kRed);
        EQUALS(asGreen.Pixel(0, 0), kGreen);
        EQUALS(asBlue.Pixel(0, 0), kBlue);
    });

    IT("lets go of a closed view once the lists from before have run, however much is queued since", {
        Game game;
        EQUALS(game.Create(), true);
        auto picture = std::make_unique<ViewTextureD3D12>(game.backend);
        auto copy    = SharedCopyD3D12::Create(game.backend);
        EQUALS(copy != nullptr, true);
        const bool sent = game.Paint(*copy, kRed);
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
        ViewTextureD3D12::Release(std::move(picture));
        SharedCopyD3D12::Release(std::move(copy));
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
