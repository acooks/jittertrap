#!/bin/sh

is_git_repo=$(git status) || exit 0;

# Build output inside a submodule (the bundled libdatachannel) is not a
# source change; a submodule moved to another commit still counts.
CLEAN=$(git diff-index --quiet --ignore-submodules=dirty HEAD &&
	git diff-index --quiet --cached HEAD || echo " *dirty*")

echo $CLEAN
