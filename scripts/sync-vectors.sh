#!/usr/bin/env bash
# The shared test vectors come from the strmqt-protocol repo, pinned to the
# commit in tests/vectors/PINNED. They are copied rather than a submodule:
# that repo is local only, so CI could not fetch a submodule of it.
#
#   scripts/sync-vectors.sh            check tests/vectors matches the pin
#   scripts/sync-vectors.sh <commit>   copy that commit's vectors and pin it
#
# STRMQT_PROTOCOL overrides the repo's path (default ~/Dev/strmqt-protocol).
# Never edit a vector here to make a test pass: change it in strmqt-protocol.
set -euo pipefail
cd "$(dirname "$0")/.."
REPO=${STRMQT_PROTOCOL:-$HOME/Dev/strmqt-protocol}
DEST=tests/vectors
if [ $# -ge 1 ]; then
    COMMIT=$(git -C "$REPO" rev-parse --short "$1")
    find "$DEST" -name '*.json' -delete
    git -C "$REPO" archive "$COMMIT" vectors | tar -x --strip-components=1 -C "$DEST" --exclude=SOURCE.md
    git -C "$REPO" show "$COMMIT:vectors/SOURCE.md" > "$DEST/SOURCE.md"
    echo "$COMMIT" > "$DEST/PINNED"
    echo "sync-vectors: copied strmqt-protocol $COMMIT"
    exit 0
fi
COMMIT=$(cat "$DEST/PINNED")
if [ ! -d "$REPO/.git" ]; then
    echo "sync-vectors: no strmqt-protocol at $REPO; not checked"; exit 0
fi
bad=0
while read -r f; do
    rel=${f#vectors/}
    if ! git -C "$REPO" show "$COMMIT:$f" | cmp -s - "$DEST/$rel"; then
        echo "sync-vectors: $DEST/$rel differs from strmqt-protocol $COMMIT"; bad=1
    fi
done < <(git -C "$REPO" ls-tree -r --name-only "$COMMIT" vectors | grep -v '/SOURCE.md$')
[ $bad = 0 ] && echo "sync-vectors: tests/vectors matches strmqt-protocol $COMMIT"
exit $bad
