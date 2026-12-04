/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include <optional>
#include <utility>

namespace Framework::Integrations::Client::Scripting::Builtins {
    // What a setting of the player's was before a server's script first changed it, so the
    // session's end can put it back: a script's choice lasts as long as its server does.
    template <typename T>
    class SessionSetting final {
      public:
        // Call with the current value before every scripted change. Only the first one is kept.
        void Remember(T current) {
            if (!_before) {
                _before = std::move(current);
            }
        }

        // Hands the remembered value to |apply| and forgets it. Nothing happens when no script
        // changed the setting.
        template <typename Apply>
        void Restore(Apply &&apply) {
            if (_before) {
                std::forward<Apply>(apply)(std::move(*_before));
                _before.reset();
            }
        }

        // Forgets without restoring.
        void Forget() {
            _before.reset();
        }

      private:
        std::optional<T> _before;
    };
} // namespace Framework::Integrations::Client::Scripting::Builtins
