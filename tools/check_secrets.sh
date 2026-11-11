#!/usr/bin/env bash
# RULE 0 backstop. .gitignore is the actual control — git refuses to stage an ignored file
# without -f, so secrets.h, local/ and CLAUDE.local.md cannot reach a commit by accident.
# This catches the mistake gitignore cannot: a real address or credential typed into a tracked
# file. It cannot recognise a Casambi network key or a unit's uuid by shape — synthetic ones are
# test fixtures — so the network document must never be copied into the tree at all.
#
# **It reads tracked files in the working tree, and nothing else.** Not commit messages, not
# history, not staged-but-unwritten content. A value already committed is past this gate and
# the only remedy then is rewriting history before the repository is published. Read your own
# diff; this catches shapes, not intent.
#
#   tools/check_secrets.sh

set -uo pipefail
cd "$(git rev-parse --show-toplevel)" || exit 2

fail=0

# --- textual shapes --------------------------------------------------------------------
content=$(git grep -nI '' -- . ':!tools/check_secrets.sh' 2>/dev/null)

# No \b: git's regex engine matches nothing on it, which would silently disable the check.
ipv4='[0-9]{1,3}\.[0-9]{1,3}\.[0-9]{1,3}\.[0-9]{1,3}'
mac='[0-9a-fA-F]{2}(:[0-9a-fA-F]{2}){5}'
# The separator has to allow bare whitespace as well as = and :, because the shape a value in
# secrets.h takes is `#define WIFI_PASSWORD "..."`.
cred='(PASSWORD|PASSWD|SECRET|TOKEN|API_?KEY|PSK|SSID)[[:space:]"]*([=:]|[[:space:]]+")[[:space:]]*"?[A-Za-z0-9._/+-]{6,}'
# Tailscale's CGNAT range. An address there is always a real host on someone's tailnet and
# never a documentation example, so it gets its own pattern rather than relying on the
# generic one — which the allowlist below would otherwise have to be careful not to widen.
tailscale='100\.(6[4-9]|[7-9][0-9]|1[0-1][0-9]|12[0-7])\.[0-9]{1,3}\.[0-9]{1,3}'
# The host names this project is developed on. Neither belongs in a tracked file; the
# machine-specific instructions live in the gitignored CLAUDE.local.md.
hosts='(\.local\b.*[0-9]{1,3}\.)'

# Bracketed dots rather than backslash-escaped ones: this string is passed to awk with -v,
# which processes escape sequences in the assignment and turns every `\.` into a warning and
# a bare `.` — quietly widening the allowlist to match any character.
allow='192[.]0[.]2[.]|198[.]51[.]100[.]|203[.]0[.]113[.]|0[.]0[.]0[.]0|127[.]0[.]0[.]1|255[.]255[.]255[.]255|<[A-Z_]+>|your-|placeholder|xx:xx|change-me|00:00:5[eE]:00:53:'

for pat in "$ipv4" "$mac" "$cred" "$tailscale" "$hosts"; do
  # The allowlist is matched against the line's text only. git grep prefixes every hit with
  # "path:line:", and matching that too would exempt whole files whose *path* happens to
  # contain an allowed word.
  hits=$(printf '%s\n' "$content" | grep -E "$pat" \
         | awk -v allow="$allow" '{ text = $0; sub(/^[^:]*:[0-9]+:/, "", text);
                                    if (text !~ allow) print }')
  if [ -n "$hits" ]; then
    printf 'SUSPECT /%s/\n%s\n' "$pat" "$hits" | sed 's/^/        /'
    fail=1
  fi
done

if [ "$fail" -ne 0 ]; then
  echo "RULE 0: use <SERVER_IP> or an RFC 5737 address (192.0.2.x). Real values go in local/." >&2
  exit 1
fi
echo clean
