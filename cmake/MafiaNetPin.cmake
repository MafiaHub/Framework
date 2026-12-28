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
set(MAFIANET_PIN_VERSION "1.3.2") # Input-parsing security fixes, a 64 MiB receive backlog limit per connection, faster replication. Same wire format as 1.2.x (protocol 13, ECS wire 6)

set(MAFIANET_PIN_SHA256_linux-x86_64 "34d39fb90d1b549363790d5c6abf6e37b9d4ee7970e2ffb19688bd3d216d1ad0")
set(MAFIANET_PIN_SHA256_macos-arm64 "90f17fcf09c4b577a4da2f587779a2b479844c0e8bb17670c94e148fddb78427")
set(MAFIANET_PIN_SHA256_macos-x86_64 "7bf612c5ec369268f49be7939f582acb127752e3d8dbb96f2d626938aab02e4a")
set(MAFIANET_PIN_SHA256_windows-x64 "5da9f12ff501edbe7a6a4f651835b6cabee72d838e70b4180489e2fcd6ea7d3b")
set(MAFIANET_PIN_SHA256_windows-x86 "052decd52a629aa545f06be776236009a4ae4afb55e8e7f48273c1448ffec1f3")
