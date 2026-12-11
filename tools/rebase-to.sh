#!/bin/sh
# Prepare a kernel base move: fetch the target tag (bounded), check it,
# create the rebase branch from it, print the delta and the rebase command.
#
# Usage: tools/rebase-to.sh [-n|--dry-run] <target-tag> [old-base] [our-ref] [upstream-remote]
# Examples:
#   tools/rebase-to.sh -n v7.3.8 5200f5f493f79f14bbdc349e402a40dfb32f23c8
#   tools/rebase-to.sh v7.3.8 5200f5f493f79f14bbdc349e402a40dfb32f23c8
#   tools/rebase-to.sh v7.4 5c986616994475d0e5f56f22dfddd2fadcd2c07b
#
# The rebase itself is NOT run here. The command is printed, so conflicts are
# solved per topic in a controlled follow-up without overwriting existing branches.
set -eu

usage() {
	cat <<'EOF'
usage: tools/rebase-to.sh [-n|--dry-run] <target-tag> [old-base] [our-ref] [upstream-remote]

Examples:
  tools/rebase-to.sh -n v7.3.8 5200f5f493f79f14bbdc349e402a40dfb32f23c8
  tools/rebase-to.sh v7.3.8 5200f5f493f79f14bbdc349e402a40dfb32f23c8
  tools/rebase-to.sh v7.4 5c986616994475d0e5f56f22dfddd2fadcd2c07b

Environment:
  UPSTREAM_REMOTE   Fallback Git remote URL used to shallow-fetch <target-tag>
                    if the tag is not already resolved locally. Defaults to
                    linux-stable for vX.Y.Z tags, otherwise Linus's linux.git.
EOF
}

DRY_RUN=0
while [ $# -gt 0 ]; do
	case "$1" in
	-h|--help)
		usage
		exit 0
		;;
	-n|--dry-run)
		DRY_RUN=1
		shift
		;;
	--)
		shift
		break
		;;
	-*)
		echo "error: unknown option: $1" >&2
		usage >&2
		exit 2
		;;
	*)
		break
		;;
	esac
done

TARGET=${1:-}
if [ -z "$TARGET" ]; then
	usage >&2
	exit 2
fi
OLD=${2:-5200f5f493f79f14bbdc349e402a40dfb32f23c8}
OURS=${3:-origin/main}

if [ -n "${4:-}" ]; then
	UPSTREAM=$4
elif [ -n "${UPSTREAM_REMOTE:-}" ]; then
	UPSTREAM=$UPSTREAM_REMOTE
elif [ -n "${KERNEL_UPSTREAM:-}" ]; then
	UPSTREAM=$KERNEL_UPSTREAM
else
	case "$TARGET" in
	v[0-9]*.[0-9]*.[0-9]*)
		UPSTREAM=https://git.kernel.org/pub/scm/linux/kernel/git/stable/linux.git
		;;
	*)
		UPSTREAM=https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git
		;;
	esac
fi

VER_XY=$(printf '%s' "${TARGET#v}" | sed 's/-rc.*//' | cut -d. -f1,2)
BRANCH="rebase-${VER_XY}.x"
WORK_BRANCH="${BRANCH}-wip"

git rev-parse --is-inside-work-tree >/dev/null

if [ "$DRY_RUN" -eq 0 ]; then
	timeout 30 git fetch --filter=blob:none --no-tags origin '+refs/heads/main:refs/remotes/origin/main' </dev/null
fi

if git rev-parse --verify --quiet "$TARGET^{commit}" >/dev/null 2>&1; then
	TARGET_SHA=$(git rev-parse --verify "$TARGET^{commit}")
else
	if [ "$DRY_RUN" -eq 1 ]; then
		echo "dry-run: target tag $TARGET not found locally; would run:"
		echo "  timeout 120 git fetch --filter=blob:none --depth=1 --no-tags \"$UPSTREAM\" \"+refs/tags/$TARGET:refs/tags/$TARGET\""
		TARGET_SHA="<$TARGET>"
	else
		timeout 120 git fetch --filter=blob:none --depth=1 --no-tags "$UPSTREAM" "+refs/tags/$TARGET:refs/tags/$TARGET" </dev/null
		TARGET_SHA=$(git rev-parse --verify "$TARGET^{commit}")
	fi
fi

if git rev-parse --verify --quiet "$OLD^{commit}" >/dev/null 2>&1; then
	OLD_SHA=$(git rev-parse --verify "$OLD^{commit}")
	if git merge-base --is-ancestor "$OLD_SHA" "$OURS" >/dev/null 2>&1; then
		COMMITS=$(git rev-list --count "$OLD_SHA..$OURS")
	else
		COMMITS="$(git rev-list --count "$OURS") (shallow-truncated; $OLD_SHA not an ancestor)"
	fi
else
	if [ "$DRY_RUN" -eq 1 ]; then
		OLD_SHA="<$OLD>"
		COMMITS="unknown ($OLD not resolved locally; pass commit SHA if tag not fetched)"
	else
		echo "error: old base $OLD is not resolved locally (pass commit SHA if tag is absent)" >&2
		exit 1
	fi
fi

if git rev-parse --verify --quiet "$OLD^{tree}" >/dev/null 2>&1; then
	FILES=$(git diff --name-only "$OLD^{tree}" "$OURS^{tree}" | wc -l | tr -d ' ')
else
	FILES="unknown ($OLD tree not present locally)"
fi

echo "target:     $TARGET $TARGET_SHA"
echo "old base:   $OLD $OLD_SHA"
echo "ours:       $OURS"
echo "upstream:   $UPSTREAM"
echo "commits:    $COMMITS"
echo "files:      $FILES"

if [ "$DRY_RUN" -eq 1 ]; then
	if git show-ref --verify --quiet "refs/heads/$BRANCH"; then
		echo "dry-run:    branch $BRANCH already exists at $(git rev-parse --short "$BRANCH") (would preserve)"
	else
		echo "dry-run:    would create branch $BRANCH at $TARGET_SHA"
	fi
else
	if git show-ref --verify --quiet "refs/heads/$BRANCH"; then
		echo "branch:     $BRANCH already exists at $(git rev-parse --short "$BRANCH") (preserved)" >&2
	else
		git branch "$BRANCH" "$TARGET_SHA"
		echo "branch:     $BRANCH created from $TARGET ($TARGET_SHA)"
	fi
fi

echo
echo "Rebase command (run manually on a work branch; never overwrite $BRANCH):"
echo "  git checkout -b $WORK_BRANCH $OURS"
echo "  git rebase --onto $TARGET_SHA $OLD_SHA"
echo "  # after verifying build and topic commits, update $BRANCH with:"
echo "  git branch -f $BRANCH HEAD && git checkout $BRANCH"
