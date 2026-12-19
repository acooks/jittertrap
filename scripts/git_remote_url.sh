#!/bin/sh

is_git_repo=$(git status) || exit 0;

# The current branch's remote, else origin (e.g. a tag build's detached HEAD).
remote_url=$(git ls-remote --get-url || echo "unknown");

# Drop any credentials (user:token@), which would otherwise be shipped in the
# web UI, then escape / and & for the sed that uses the result.
echo "$remote_url" | sed -e 's#://[^/@]*@#://#' -e 's/[\/&]/\\&/g'
