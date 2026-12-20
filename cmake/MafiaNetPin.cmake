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
set(MAFIANET_PIN_VERSION "1.1.3") # Expired unreliable messages leave the send queue at once; RakVoice relay batching (off by default); a mutation waits two server passes at most. Wire-compatible with 1.1.1 while batching is off

set(MAFIANET_PIN_SHA256_linux-x86_64 "4ff1f6ce229d4bccb13e10c28aa5d080c6fc115f7623aade6e476c4faa4985bd")
set(MAFIANET_PIN_SHA256_macos-arm64 "6746dc4549f2803815174f1fe85be49533373af726e43ad2a0ef6f741266d759")
set(MAFIANET_PIN_SHA256_macos-x86_64 "55ca0355a8bc87863d083789cee9a26847822bd259798ea197d49a6de9910e10")
set(MAFIANET_PIN_SHA256_windows-x64 "a29b0bfe08fbcc38d56ef10d69c5dc30318a69c5a9e678e37f0bfa1c5b065944")
set(MAFIANET_PIN_SHA256_windows-x86 "de7a40933cdb196bafeae9fc8ea186495f70213e67136378146cf0c57bff04f5")
