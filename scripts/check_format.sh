#!/usr/bin/env bash
# Checks the format of the C and C++ lines changed under code/framework/ since a commit, that one exactly. Default: where
# this branch left origin/develop.
# Changed lines only: what older code drifted stays as it is, as with the formatting hook in .claude/hooks/format.mjs.
#
#   scripts/check_format.sh [<commit>]
#
# Needs the clang-format pinned in mise.toml, with its git-clang-format, on PATH.

script_path=$(cd -P -- "$(dirname -- "$0")" && pwd -P)
cd "$script_path/.." || exit 1

base=${1:-$(git merge-base origin/develop HEAD)}
[ -n "$base" ] || exit 1
changed=$(git diff --name-only --diff-filter=ACMR "$base" -- code/framework) || exit 1
files=$(echo "$changed" | grep -E '\.(c|cc|cpp|h|hpp)$')
if [ -z "$files" ]; then
    echo "No C or C++ file changed under code/framework"
    exit 0
fi

diff=$(echo "$files" | tr '\n' '\0' | xargs -0 git clang-format --diff "$base" --)
status=$?
if echo "$diff" | grep -q '^@@'; then
    echo "$diff"
    echo
    echo "The lines above are not formatted. Run: git clang-format $base"
    exit 1
fi
if [ "$status" -ne 0 ]; then
    echo "$diff"
    echo "git clang-format failed ($status)"
    exit 1
fi
echo "Changed lines are formatted"
