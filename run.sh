#!/usr/bin/env bash
# Build tracker-ce core for the host from a branch and run the Phase-0 smoke boot.
# usage: ./run.sh [branch] [update-ticks]   (default: current HEAD, 2000 ticks)
# Note: builds from the branch's committed state (uncommitted edits in tracker-ce
# are not picked up until committed).
set -euo pipefail
cd "$(dirname "$0")"

BRANCH="${1:-HEAD}"
CE="$(cd ../tracker-ce && pwd)"
WANT="$(git -C "$CE" rev-parse "$BRANCH^{commit}")"

if [ ! -d src-ce ]; then
	git -C "$CE" worktree prune
	git -C "$CE" worktree add --detach src-ce "$WANT"
elif [ "$(git -C src-ce rev-parse HEAD)" != "$WANT" ]; then
	git -C src-ce checkout .            # drop the portability patchset
	git -C src-ce checkout --detach "$WANT"
	rm -rf build                          # branches differ in headers only make cannot see
fi

make -j"$(nproc)" BRANCH="$BRANCH"
./build/tracker-mini-linux SD "${2:-0}" ${3:+"$3"}
