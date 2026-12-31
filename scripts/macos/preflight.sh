#!/usr/bin/env bash
# Read-only environment check for the Apple Silicon port (no downloads or game data).
# Run from any directory: bash scripts/macos/preflight.sh
# Exit 0: required checks passed. Exit 1: one or more requirements failed.
set -u
failed=0
ok() { printf 'OK   %s\n' "$*"; }
warn() { printf 'WARN %s\n' "$*"; }
fail() { printf 'FAIL %s\n' "$*"; failed=1; }

if [ "$(uname -s)" != Darwin ]; then
    fail "This check requires macOS."
    exit 1
fi

arch="$(uname -m)"
if [ "$arch" = arm64 ]; then
    ok "Native Apple Silicon shell (arm64)"
elif [ "$(sysctl -n hw.optional.arm64 2>/dev/null || true)" = 1 ]; then
    fail "Shell is running under Rosetta; use a native arm64 Terminal."
else
    fail "Apple Silicon is required."
fi

version="$(sw_vers -productVersion 2>/dev/null || true)"
major="${version%%.*}"
rest="${version#*.}"
if [ "$rest" = "$version" ]; then
    minor=0
else
    minor="${rest%%.*}"
fi
case "$major:$minor" in
    *[!0-9:]*|:*|*:) fail "Could not determine macOS version." ;;
    *)
        if [ "$major" -gt 14 ] || { [ "$major" -eq 14 ] && [ "$minor" -ge 4 ]; }; then
            ok "macOS $version"
        else
            fail "macOS 14.4 or newer is required (found $version)."
        fi ;;
esac

if xcode-select -p >/dev/null 2>&1 && xcrun --find clang >/dev/null 2>&1; then
    ok "Apple command-line compiler available"
else
    fail "Xcode Command Line Tools/compiler not available."
fi

if [ -x /opt/homebrew/bin/brew ]; then
    brew_cmd=/opt/homebrew/bin/brew
else
    brew_cmd="$(command -v brew || true)"
fi
if [ -n "$brew_cmd" ] && [ "$("$brew_cmd" --prefix 2>/dev/null || true)" = /opt/homebrew ]; then
    ok "Native Homebrew prefix"
else
    fail "Native Homebrew (/opt/homebrew) not available."
fi

memory="$(sysctl -n hw.memsize 2>/dev/null || true)"
case "$memory" in
    ''|*[!0-9]*) warn "Could not determine memory." ;;
    *)
        gib=$((memory / 1073741824))
        if [ "$gib" -ge 16 ]; then ok "$gib GiB memory"; else warn "$gib GiB memory; 16 GiB recommended"; fi ;;
esac

repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
free="$(df -g "$repo" 2>/dev/null | awk 'NR==2 {print $4}')"
case "$free" in
    ''|*[!0-9]*) warn "Could not determine available disk space." ;;
    *)
        if [ "$free" -ge 60 ]; then ok "$free GiB free disk"; else warn "$free GiB free disk; about 60 GiB recommended"; fi ;;
esac
printf '\nNo files changed, no packages installed, no network requests.\n'
exit "$failed"
