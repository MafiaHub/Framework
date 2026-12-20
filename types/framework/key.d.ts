/**
 * Client-side keybinding API. **Client only** — not available on the server.
 *
 * Binds a physical key to a handler that fires on key-down, key-up, or both
 * edges. Binds are resource-owned: they are cleared automatically when the
 * resource stops. Handlers only fire while the game is in the foreground and
 * no UI (chat box, menu, focused web view) is capturing input.
 *
 * Key names are case-insensitive. Recognised names:
 * - Letters `a`–`z`, digits `0`–`9`
 * - Function keys `f1`–`f12`
 * - Arrows `up` `down` `left` `right`
 * - Modifiers `shift` `lshift` `rshift`, `ctrl`/`control` `lctrl` `rctrl`,
 *   `alt` `lalt` `ralt`
 * - Editing `space` `enter`/`return` `escape`/`esc` `tab` `backspace`
 *   `insert` `delete` `home` `end` `pageup` `pagedown` `capslock`
 * - Punctuation `minus` `equals` `leftbracket` `rightbracket` `backslash`
 *   `semicolon` `quote` `backquote` `comma` `period` `slash`, or the character
 *   itself (`-`, `=`, ...), and `intlbackslash` (beside the left shift on ISO
 *   keyboards)
 * - Numpad `numpad0`–`numpad9` (aliases `num0`–`num9`) `numpadadd`
 *   `numpadsubtract` `numpadmultiply` `numpaddivide` `numpaddecimal`
 * - Mouse `mouse1` (left) `mouse2` (right) `mouse3` (middle) `mouse4` `mouse5`
 * - Wheel `wheelup` `wheeldown`: each notch fires `"down"` then `"up"`, and
 *   the game still receives it. Never held, so `isDown` is always `false`.
 *   Needs a game input adapter that reports the wheel (the framework's does).
 *
 * Letters, digits and punctuation identify physical positions on a US keyboard. Use
 * `getLabel` to show the corresponding label in the player's current layout.
 *
 * @example
 * // Toggle a HUD on key-down:
 * Key.bind("f6", "down", () => toggleHud());
 *
 * // Hold-to-act (fires on both edges); state is "down" then "up":
 * Key.bind("b", "both", (key, state) => setAiming(state === "down"));
 *
 * // State omitted defaults to "down":
 * Key.bind("h", () => honk());
 */
declare const Key: {
    /**
     * Bind a handler to a key.
     * @param key Case-insensitive key name (see the {@link Key} table).
     * @param state `"down"`, `"up"`, or `"both"`. If omitted, defaults to `"down"`.
     * @param handler Called as `handler(key, state)` where `state` is the actual
     *   edge that fired (`"down"` or `"up"`).
     * @returns `true` once bound. Throws on an unknown key name or bad state.
     */
    bind(key: string, state: "down" | "up" | "both", handler: (key: string, state: "down" | "up") => void): boolean;
    bind(key: string, handler: (key: string, state: "down" | "up") => void): boolean;

    /**
     * Remove binds for a key. With no filters, removes every handler on that key.
     * @param state Optional: only remove binds registered with this state.
     * @param handler Optional: only remove this exact handler function.
     * @returns `true` if at least one bind was removed.
     */
    unbind(key: string, state?: "down" | "up" | "both", handler?: (key: string, state: "down" | "up") => void): boolean;

    /**
     * Live physical state of a key. Returns `false` while UI owns input or the
     * game window is in the background (same gate as bind dispatch).
     */
    isDown(key: string): boolean;

    /**
     * Display label for a physical key using the current keyboard layout.
     * For example, `getLabel("y")` returns `"Z"` on German QWERTZ.
     * Works while menus/web views own input and without registering a binding.
     * Query again when refreshing a prompt so layout changes are reflected.
     * Labels are display text; keep using the original key name for bindings.
     * @returns Uppercase printable text, or an English name such as `"Enter"`
     *   or `"Mouse 1"`. Falls back to the uppercase canonical key name if the
     *   layout cannot translate it. Ignores held modifiers and Caps Lock.
     * @throws If the key is unknown or the argument is not a string.
     */
    getLabel(key: string): string;
};
