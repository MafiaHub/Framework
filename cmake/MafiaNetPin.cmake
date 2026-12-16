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
set(MAFIANET_PIN_VERSION "1.0.0") # ECS-first replication on Flecs, built-in RPC, encrypted IPv6 transport; ReplicaManager3/RPC4 removed (major: protocol 8, new API/ABI)

set(MAFIANET_PIN_SHA256_linux-x86_64 "82b59438b14aabf229ff4f1ddd2210fe07d648411c9ba9ea656c69db0ccbd900")
set(MAFIANET_PIN_SHA256_macos-arm64 "a27db8aecfb50f8021efe1ceb2ed08c60bd85c5be77b2dbd86b88b47e90d3304")
set(MAFIANET_PIN_SHA256_macos-x86_64 "fcf942fa4d8725554f55016af1f9779de72683b64d8ee9caec7a14056b9a0cb6")
set(MAFIANET_PIN_SHA256_windows-x64 "28873b219bb61c529cab3354e1cbc3de9174dbff454fd27ebd6b17d59ddf12de")
set(MAFIANET_PIN_SHA256_windows-x86 "52b02d09668e7f37f7247d9e04c5574ad64d32592e3a4a28a477be29c63ac2b5")
