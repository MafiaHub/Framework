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
set(MAFIANET_PIN_VERSION "1.1.2") # Expired unreliable messages leave the send queue at once; RakVoice relay batching (off by default). Wire-compatible with 1.1.1 while batching is off

set(MAFIANET_PIN_SHA256_linux-x86_64 "aca1f9077fdb80a2c6a63c0c64e0fb70c57614752eccbb01a4294aa51be6eaf1")
set(MAFIANET_PIN_SHA256_macos-arm64 "588ea1b9ba709b5053579d04521c25e755e67b23d0806002637c5fecff6365d1")
set(MAFIANET_PIN_SHA256_macos-x86_64 "b031cabb58c1aa262b01d0bca8f46bd9aeac8ee1cf90544bd76a3b340f45c497")
set(MAFIANET_PIN_SHA256_windows-x64 "eebf13a2bec157d662e39ff192ccbd0936c8a5767c4f34e702cacd00af9354c7")
set(MAFIANET_PIN_SHA256_windows-x86 "fd774574b874e9ac982516ec8a089656dd02aa6cefe98268780fb9784010744e")
