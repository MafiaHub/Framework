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
set(MAFIANET_PIN_VERSION "1.0.2") # Presentation decodes once and leaves entities at rest alone; crowd passes stop allocating per (client, entity). Wire-compatible with 1.0.1

set(MAFIANET_PIN_SHA256_linux-x86_64 "f5ef2df9874bccbdb113c5d86311a930685ec71693fb2d94f380cbc82f365f0e")
set(MAFIANET_PIN_SHA256_macos-arm64 "2071542837b0804ad329935148aa6b8646f4b45bd816f4e62dce66de0f9990b2")
set(MAFIANET_PIN_SHA256_macos-x86_64 "a92a40771181ccde1ac0c045392b2ee87bee2af755a305014ba9abecb4bbede0")
set(MAFIANET_PIN_SHA256_windows-x64 "a1ac3528616971b717d038a79bbf4e4dc5936bc43678fbbce3aff05f774746e6")
set(MAFIANET_PIN_SHA256_windows-x86 "eab341de907d4d3c20163f0df8b6dbc876244e9b964394851f4af8a29af7a657")
