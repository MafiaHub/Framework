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
set(MAFIANET_PIN_VERSION "1.4.0") # Connection slots can be added to a running peer. Same wire format as 1.2.x (protocol 13, ECS wire 6)

set(MAFIANET_PIN_SHA256_linux-x86_64 "fda379148596e15df069d5e7c839ba0d920e7c10f0e6c5f17fcec62db596797a")
set(MAFIANET_PIN_SHA256_macos-arm64 "96b62907815eabecac3eea5fb87f6654843c96bab5d90221c26971cc92927c75")
set(MAFIANET_PIN_SHA256_macos-x86_64 "db009c040ad089f4d7d407e5c1c66478bb4416c8470583808aab5c1057b32ce9")
set(MAFIANET_PIN_SHA256_windows-x64 "1912ed5f879950667c7b7f08fa929265d8d2f14609502a8b0277b41c73d52f88")
set(MAFIANET_PIN_SHA256_windows-x86 "aab049a91f4513aa8f42006085090e7e78df926e660785ca11f3665760185d49")
