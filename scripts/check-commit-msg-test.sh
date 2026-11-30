#!/bin/sh
# Tests check-commit-msg.sh with good and bad messages.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
tmp=$(mktemp)
trap 'rm -f "$tmp"' EXIT
failed=0
expect() { # expect ok|bad MESSAGE [MODE]
    printf '%b' "$2" > "$tmp"
    if sh "$here/check-commit-msg.sh" "$tmp" ${3:-} 2> /dev/null; then got=ok; else got=bad; fi
    if [ "$got" != "$1" ]; then
        echo "FAIL: expected $1, got $got: $2"
        failed=1
    fi
}
signed='\n\nSigned-off-by: A <a@example.com>\n'
expect ok "feat: add the ring$signed"
expect ok "fix(core)!: drop late frames$signed"
expect ok "docs: plan (#12)$signed"
expect ok "Merge pull request #1 from a/b\n"
expect ok "ci: check titles" --subject-only
expect bad "ci: check titles\n"
expect bad "add the ring$signed"
expect bad "Feat: add the ring$signed"
expect bad "feat:add the ring$signed"
expect bad "feat(): add the ring$signed"
expect bad "wip: add the ring$signed"
expect bad "feat: $signed"
expect bad "update things" --subject-only
expect bad "feat: $(printf 'x%.0s' $(seq 1 100))$signed"
[ "$failed" = 0 ] && echo "all passed"
exit "$failed"
