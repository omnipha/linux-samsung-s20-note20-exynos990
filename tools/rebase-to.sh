#!/bin/sh
# Prepare a kernel base move: fetch the target tag, check it, create the
# rebase branch from it, print the delta and the rebase command.
#
# Usage: tools/rebase-to.sh <target-tag> <old-base> [our-ref]
# Example: tools/rebase-to.sh v7.3.8 v7.1-rc4
# Later:  tools/rebase-to.sh v7.4 v7.3.8
#
# The rebase itself is NOT run here. The command is printed, so conflicts are
# solved per topic in a controlled follow-up.
set -eu

TARGET=${1:?usage: rebase-to.sh <target-tag> <old-base> [our-ref]}
OLD=${2:?usage: rebase-to.sh <target-tag> <old-base> [our-ref]}
OURS=${3:-origin/main}
UPSTREAM=${KERNEL_UPSTREAM:-https://git.kernel.org/pub/scm/linux/kernel/git/stable/linux.git}
BRANCH="rebase-$(printf '%s' "$TARGET" | sed 's/^v//' | cut -d. -f1,2).x"

git rev-parse --is-inside-work-tree >/dev/null
timeout 30 git fetch --no-tags origin '+refs/heads/main:refs/remotes/origin/main' </dev/null

# Fetch only the target tag, commits and trees only. Blobs load on demand.
if ! git rev-parse --verify --quiet "$TARGET^{commit}" >/dev/null; then
	timeout 600 git fetch --filter=blob:none --no-tags "$UPSTREAM" \
		"+refs/tags/$TARGET:refs/tags/$TARGET" </dev/null
fi
TARGET_SHA=$(git rev-parse --verify "$TARGET^{commit}")
OLD_SHA=$(git rev-parse --verify "$OLD^{commit}")

git merge-base --is-ancestor "$OLD_SHA" "$OURS" || {
	echo "error: $OLD ($OLD_SHA) is not an ancestor of $OURS" >&2
	exit 1
}

COMMITS=$(git rev-list --count "$OLD_SHA..$OURS")
FILES=$(git diff --name-only "$OLD_SHA" "$OURS" | wc -l | tr -d ' ')

echo "target:     $TARGET $TARGET_SHA"
echo "old base:   $OLD $OLD_SHA"
echo "ours:       $OURS"
echo "delta:      $COMMITS commits, $FILES files above the old base"

if git show-ref --verify --quiet "refs/heads/$BRANCH"; then
	echo "branch $BRANCH already exists at $(git rev-parse --short "$BRANCH")" >&2
else
	git branch "$BRANCH" "$TARGET_SHA"
	echo "branch:     $BRANCH created from $TARGET"
fi

echo
echo "Rebase command (run it yourself, solve conflicts per topic):"
echo "  git checkout -B $BRANCH $OURS"
echo "  git rebase --onto $TARGET_SHA $OLD_SHA"
