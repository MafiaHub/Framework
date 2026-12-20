# MafiaNet dependency pin.
#
# Deliberately its own file rather than a line inside vendors/CMakeLists.txt.
# MafiaNet's message-id enum is positional: inserting an id shifts every id after
# it and breaks every peer built against the old header. Framework's release
# tooling classifies a version bump by which paths a change touches
# (.github/bump_version.sh), so the pin needs a path of its own that means
# exactly one thing -- "the wire format may have moved" -- instead of being
# buried among unrelated vendor edits.
#
# Raising this pin across a MAJOR or MINOR MafiaNet version is a breaking change
# for the Framework too, and bump_version.sh treats a change to this file as a
# major bump on that basis. A PATCH-only bump is wire-compatible by MafiaNet's own
# versioning, but still lands here so the pin has a single home.
#
# Note it must NOT live under vendors/: .gitignore carries `vendors/**/*.cmake`,
# which would silently exclude it from the repository.

# The pin names a MafiaNet release whose precompiled per-platform archives are
# downloaded at configure time (see vendors/CMakeLists.txt). A tag is a mutable
# ref, so the version alone would not pin anything; the SHA-256 of each archive
# is what actually fixes the content -- file(DOWNLOAD EXPECTED_HASH) fails the
# configure if an archive is ever repointed or tampered with. When bumping,
# update the version and all five hashes together (they are printed by the
# MafiaNet release pipeline, or: shasum -a 256 MafiaNet-<ver>-*).
#
# Plain set(), not CACHE entries: a cached value survives in an existing build
# tree, so bumping the pin here and reconfiguring incrementally would silently
# keep the old release. This file is the single source of truth, and there is no
# reason to let -D override the wire format of the protocol.
set(MAFIANET_PIN_VERSION "1.1.1") # Datagrams with a lifetime and one payload for many connections; RakVoice relays never late. Wire-compatible with 1.1.0

set(MAFIANET_PIN_SHA256_linux-x86_64 "f287a117f4e0bbed16dc2a11f4413f1e7117da122dfaeed9a94aa710b0e4e942")
set(MAFIANET_PIN_SHA256_macos-arm64 "30277488e7726ae370e1c9d282d9616b90a00d7ebd6d48814791aaf6d2ea4769")
set(MAFIANET_PIN_SHA256_macos-x86_64 "be1b7559df7e67fdfb953e7c569d7260e7cd16374014a2fb29f24f40d415c980")
set(MAFIANET_PIN_SHA256_windows-x64 "bf9fcd638b642db6d5bc39579105fed9f0f25f79bf6b4063b1546f38a06166f9")
set(MAFIANET_PIN_SHA256_windows-x86 "dbdac047397ce27f08c8158274cf7210e9d7af5d4028d0aa15fd48345cbe76f4")
