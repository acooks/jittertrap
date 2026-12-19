#!/bin/sh

is_git_repo=$(git status) || exit 0;

# The current branch's remote, else origin (e.g. a tag build's detached HEAD).
remote_url=$(git ls-remote --get-url || echo "unknown");

# use sed to escape the / characters. "&" corresponds to the found pattern.
echo $remote_url | sed -e 's/[\/&]/\\&/g'
