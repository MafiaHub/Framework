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
set(MAFIANET_PIN_VERSION "1.1.0") # Network ids have a generation (ECS wire version 5): not wire-compatible with 1.0

set(MAFIANET_PIN_SHA256_linux-x86_64 "0e23b7255e2d6cf9cb4d79accf376c852bc0c6b6d31531c780466682b80d5881")
set(MAFIANET_PIN_SHA256_macos-arm64 "3da8270cdddd3909d9d1260cf047b6cc6af4ea371dcbde8817fee10a9a54ab43")
set(MAFIANET_PIN_SHA256_macos-x86_64 "3de74d10a81ada512399d0a8ba3fdd7aaa7decd8022352014bbfb1545756be1d")
set(MAFIANET_PIN_SHA256_windows-x64 "4d6e32825b8dd2058f575651e31893bf6e6c864c61dedf0165e016dc6b1779cb")
set(MAFIANET_PIN_SHA256_windows-x86 "85ef222440bbcaac1b3f1ddb96131aaf5496c74fcb176011fe0528111909fc61")
