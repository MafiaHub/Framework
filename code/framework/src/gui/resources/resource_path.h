/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2024, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include <string>

namespace Framework::GUI::Resources {
    // Turns a URL path into the path a provider sees: percent-decoded, stripped
    // of query, fragment and leading slash, with "index.html" supplied for a
    // directory-shaped request. False for anything malformed or that could only
    // be an attempt to leave the root.
    //
    // This is the security boundary of the scheme, and it decides on the URL
    // before any provider maps it onto a filesystem. Free of CEF so the tests
    // can drive it directly.
    bool NormalizeResourcePath(const std::string &urlPath, std::string &normalized);

    // Whether a view a server's script creates may be pointed at |url|: the framework's own
    // scheme, or https on a host that is not the player's machine or network. Everything else is
    // refused: javascript: runs in the page already shown, file: reads the disk or a share, and
    // the browser's internal pages are not content. Judged on the text as given, so anything a
    // browser would first clean up (leading space, a tab inside the scheme) is refused too.
    bool IsScriptViewUrlAllowed(const std::string &url);

    // Whether a page in such a view may request |url|: an image, a script, a frame, a fetch, a
    // socket. Wider than what the view itself may be pointed at (plain http and WebSockets are
    // content too), but a host must still be public: a page a server chose does not get to talk
    // to services on the player's machine or network. data:, blob: and about: name no host and
    // pass; file: and the browser's internal schemes do not.
    bool IsScriptViewRequestAllowed(const std::string &url);
} // namespace Framework::GUI::Resources
