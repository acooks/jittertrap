#!/bin/sh
# Print the notes for one release: its section of CHANGELOG.md, without the
# heading. Fails if there is none.
#
#   scripts/release-notes.sh 0.09 > notes.md
set -eu

version=${1:?usage: $0 VERSION}
changelog=$(dirname "$0")/../CHANGELOG.md

awk -v h="## $version" '
	$0 == h { found = 1; next }
	found && /^## / { exit }
	found { print }
	END { exit !found }
' "$changelog"
