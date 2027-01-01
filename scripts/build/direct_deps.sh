#!/usr/bin/env bash
# Fetches the pinned third-party sources the HLE runtime is built from on macOS
# and Linux into third_party/ (gitignored): Dynarmic with AXRB's patches
# (direct/patches), mimalloc, zlib, the OpenXR headers and the Boost headers
# Dynarmic needs. Safe to rerun. The Windows counterpart is direct_deps.ps1; a
# third_party/dynarmic that one of them made is understood by the other.
#
# usage: direct_deps.sh [--reset-dynarmic]
#
# Changes made in third_party/dynarmic are never discarded unless
# --reset-dynarmic is given, and then they are saved to out/deps first.
#
# Needs git, curl and unzip (on macOS: the Command Line Tools).
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
third="$root/third_party"
downloads="$root/out/deps"
reset=0
for argument in "$@"; do
  case "$argument" in
    --reset-dynarmic) reset=1 ;;
    *) sed -n '2,/^set -/p' "${BASH_SOURCE[0]}" | sed '$d; s/^# \{0,1\}//' >&2; exit 2 ;;
  esac
done
mkdir -p "$third" "$downloads"

fail() { echo "direct_deps.sh: $*" >&2; exit 1; }
sha256() { if command -v shasum >/dev/null; then shasum -a 256 "$1"; else sha256sum "$1"; fi | cut -d' ' -f1; }

# A checkout of `commit` in third_party/<name>; an existing one must be at it.
checkout() { # name url commit
  local tree="$third/$1"
  if [ ! -e "$tree/.git" ]; then
    git -c core.autocrlf=false clone --quiet --filter=blob:none --no-checkout "$2" "$tree"
    git -C "$tree" -c core.autocrlf=false -c advice.detachedHead=false checkout --quiet --detach "$3"
    echo "Fetched third_party/$1"
  fi
  local head; head="$(git -C "$tree" rev-parse HEAD)"
  [ "$head" = "$3" ] || fail "third_party/$1 is at $head; AXRB needs $3."
}

checkout mimalloc https://github.com/microsoft/mimalloc.git 8c532c32c3c96e5ba1f2283e032f69ead8add00f # v2.1.7
checkout zlib https://github.com/madler/zlib.git 51b7f2abdade71cd9bb0e7a373ef2610ec6f9daf # v1.3.1

# --- Dynarmic: the pinned sources plus direct/patches ---------------------------

dynarmic="$third/dynarmic"
pinned=a41c380246d3d9f9874f0f792d234dc0cc17c180
checkout dynarmic https://github.com/lioncash/dynarmic.git "$pinned"
stamp="$dynarmic/.axrb-patches"
work="$(mktemp -d "${TMPDIR:-/tmp}/axrb-deps.XXXXXX")"
trap 'rm -rf "$work"' EXIT

dgit() { git -C "$dynarmic" -c core.autocrlf=false -c core.safecrlf=false "$@"; }
# In name order, but the arm64 host backend builds on all the others.
last=dynarmic-arm64-host.patch
patches=()
while IFS= read -r name; do patches+=("$name"); done < <(
  cd "$root/direct/patches"
  ls dynarmic-*.patch | grep -vx "$last" | LC_ALL=C sort
  ls "$last")

# The trees by content: that of the patched sources, made in an index of its own
# so that a patch that does not apply fails before a file is touched, and that
# of the files as they are.
export GIT_INDEX_FILE="$work/patched.index"
dgit read-tree "$pinned"
wanted_set=
for name in "${patches[@]}"; do
  dgit apply --cached --ignore-whitespace --whitespace=nowarn "$root/direct/patches/$name" ||
    fail "$name does not apply to the pinned Dynarmic with the patches before it. third_party/dynarmic was not changed."
  wanted_set="$wanted_set${wanted_set:+;}$name $(sha256 "$root/direct/patches/$name" | tr a-f A-F)"
done
wanted="$(dgit write-tree)"
working_tree() {
  GIT_INDEX_FILE="$work/now.index" dgit read-tree "$pinned"
  GIT_INDEX_FILE="$work/now.index" dgit add -A -- . ':(exclude).axrb-patches'
  GIT_INDEX_FILE="$work/now.index" dgit write-tree
}
actual="$(working_tree)"
unset GIT_INDEX_FILE
same() { [ "$1" = "$2" ] || dgit diff --quiet --ignore-cr-at-eol "$1" "$2"; }
difference() { # from to file
  dgit diff --binary --full-index --no-color --no-ext-diff --no-textconv --no-renames "--output=$3" "$1" "$2"
}
move() { # from to: the tree holds exactly `from`
  difference "$1" "$2" "$work/move.patch"
  dgit apply --whitespace=nowarn "$work/move.patch"
  local now; now="$(working_tree)"
  [ "$now" = "$2" ] || fail "third_party/dynarmic holds tree $now after the update, not $2."
}
made_by=  # the tree an earlier patch set made, recorded in the stamp
if [ -f "$stamp" ]; then
  made_by="$(tr -d '\r' < "$stamp" | sed -n '2s/^tree \([0-9a-f]\{40,64\}\)$/\1/p')"
  [ -z "$made_by" ] || dgit rev-parse --verify --quiet "$made_by^{tree}" >/dev/null || made_by=
fi

record=1
if same "$actual" "$wanted"; then
  :
elif same "$actual" "$(dgit rev-parse --verify "$pinned^{tree}")"; then
  move "$actual" "$wanted"
  echo "Applied ${patches[*]}"
elif [ -n "$made_by" ] && same "$actual" "$made_by"; then
  move "$actual" "$wanted"
  echo "Updated third_party/dynarmic from an earlier patch set (it held no other changes)"
elif [ "$reset" = 1 ]; then
  saved="$downloads/dynarmic-local-$(date -u +%Y%m%d-%H%M%S).patch"
  difference "$pinned" "$actual" "$saved"
  move "$actual" "$wanted"
  echo "Replaced third_party/dynarmic. What it held, as a patch to the pinned sources: $saved"
elif [ -f "$stamp" ] && [ "$(head -n 1 "$stamp" | tr -d '\r')" = "$wanted_set" ]; then
  record=0
  echo "warning: third_party/dynarmic has changes that are not in direct/patches; it was left as it is:" >&2
  dgit diff --stat=100 --ignore-cr-at-eol --no-color --no-renames "$wanted" "$actual" >&2
else
  fail "third_party/dynarmic holds changes that are not in direct/patches. It was not changed. --reset-dynarmic replaces it, after saving what it holds to out/deps."
fi
[ "$record" = 0 ] || printf '%s\ntree %s\n' "$wanted_set" "$wanted" > "$stamp"

# --- headers ----------------------------------------------------------------------

if [ ! -f "$third/openxr-headers/include/openxr/openxr.h" ]; then  # release 1.1.60
  git init --quiet "$work/openxr"
  git -C "$work/openxr" fetch --quiet --depth 1 https://github.com/KhronosGroup/OpenXR-SDK.git 64f2b37c8c6da3d83c9b4d11865ba1fb752cb8ec
  mkdir -p "$third/openxr-headers"
  git -C "$work/openxr" archive FETCH_HEAD include LICENSE | tar -x -C "$third/openxr-headers"
  echo "Fetched third_party/openxr-headers"
fi

if [ ! -f "$third/boost_1_84_0/boost/version.hpp" ] || [ ! -f "$third/boost_1_84_0/LICENSE_1_0.txt" ]; then
  archive="$downloads/boost_1_84_0.zip"
  digest=cc77eb8ed25da4d596b25e77e4dbb6c5afaac9cddd00dc9ca947b6b268cc76a4
  if [ ! -f "$archive" ] || [ "$(sha256 "$archive")" != "$digest" ]; then
    echo "Downloading Boost 1.84 (200 MB)"
    curl --fail --location --silent --show-error --output "$archive" https://archives.boost.io/release/1.84.0/source/boost_1_84_0.zip
  fi
  if [ "$(sha256 "$archive")" != "$digest" ]; then
    rm -f "$archive"
    fail "the Boost archive does not match the pinned SHA-256."
  fi
  unzip -q -o "$archive" 'boost_1_84_0/boost/*' boost_1_84_0/LICENSE_1_0.txt -d "$third"
  echo "Unpacked third_party/boost_1_84_0"
fi
echo "Dependencies are ready."
