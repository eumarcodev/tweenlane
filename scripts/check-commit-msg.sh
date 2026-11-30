#!/bin/sh
# Checks one commit message: Conventional Commits subject and DCO sign-off.
# Usage: check-commit-msg.sh FILE [--subject-only]
set -eu
file=$1
mode=${2:-full}
subject=$(sed -n '1p' "$file" | tr -d '\r')

case $subject in
"Merge "*) exit 0 ;;
esac

types='build|chore|ci|docs|feat|fix|perf|refactor|revert|style|test'
if ! printf '%s\n' "$subject" | grep -Eq "^($types)(\([a-z0-9._/-]+\))?!?: [^ ].*$"; then
    echo "Not a Conventional Commit: $subject" >&2
    echo "Expected: type(scope)!: description" >&2
    exit 1
fi
if [ "${#subject}" -gt 100 ]; then
    echo "Subject longer than 100 characters: $subject" >&2
    exit 1
fi
[ "$mode" = "--subject-only" ] && exit 0
if ! tr -d '\r' < "$file" | grep -Eq '^Signed-off-by: .+ <.+@.+>$'; then
    echo "Missing DCO sign-off (git commit -s): $subject" >&2
    exit 1
fi
