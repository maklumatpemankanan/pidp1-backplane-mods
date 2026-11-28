#!/bin/bash
#
# Adds the ESP32 IoT backplane mod to the PDP-1 simulator (submodule
# src/blincolnlights). Called by install/install.sh before compiling,
# can also be run by hand.
#
#   apply_backplane.sh            apply the mod (safe to run repeatedly)
#   apply_backplane.sh --revert   restore the submodule to upstream state
#   apply_backplane.sh --check    only check, change nothing
#
# Contents:
#   src/pdp1_backplane.c|h            new files, copied to pdp1/
#   blincolnlights-backplane.patch    changes to main.c, pdp1.c, pdp1.h, Makefile,
#                                     typtelnet.c
#
# Exit: 0 = OK, 1 = patch does not fit the upstream sources (anymore).

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
base="$(dirname "$here")"
sub="$base/src/blincolnlights"
patch="$here/blincolnlights-backplane.patch"

if [ ! -f "$sub/pdp1/pdp1.c" ]; then
	echo "backplane: $sub is empty - run 'git submodule update --init' first" >&2
	exit 1
fi

is_applied() {
	git -C "$sub" apply --reverse --check "$patch" >/dev/null 2>&1
}

case "${1:-}" in
--revert)
	if is_applied; then
		git -C "$sub" apply --reverse "$patch" || exit 1
		echo "backplane: patch removed"
	fi
	rm -f "$sub/pdp1/pdp1_backplane.c" "$sub/pdp1/pdp1_backplane.h"
	exit 0
	;;
--check)
	if is_applied; then
		echo "backplane: already applied"
	elif git -C "$sub" apply --check "$patch" 2>/dev/null; then
		echo "backplane: can be applied"
	else
		echo "backplane: patch does NOT fit the current upstream sources" >&2
		exit 1
	fi
	exit 0
	;;
esac

# always refresh the new files, so edits to them always reach the build
cp "$here/src/pdp1_backplane.c" "$here/src/pdp1_backplane.h" "$sub/pdp1/" || exit 1

if is_applied; then
	echo "backplane: patch already applied"
	exit 0
fi

if git -C "$sub" apply "$patch"; then
	echo "backplane: patch applied"
	exit 0
fi

echo >&2
echo "backplane: ERROR - the patch does not fit src/blincolnlights." >&2
echo "           Upstream probably changed main.c/pdp1.c; the patch has" >&2
echo "           to be updated (see backplane/README.md)." >&2
exit 1
