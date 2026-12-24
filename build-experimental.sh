#!/bin/bash
#
#  build-experimental.sh
#  Builds WhateverGreen on macOS, the same way CI does:
#  MacKernelSDK and the Lilu SDK are fetched next to the project, then xcodebuild runs.
#
#  Run it inside a WhateverGreen git checkout to build the branch that is checked out, or anywhere else:
#  outside a checkout (e.g. the script downloaded on its own, or a GitHub ZIP without .git) it clones the
#  Personal-(UHD-620) branch (or --branch) into ./WhateverGreen-experimental (or --dir) and builds there; later
#  runs update that clone.
#
#  Usage: ./build-experimental.sh [options]
#    -c, --config <Debug|Release|all>  Configuration to build (default: all)
#    -b, --branch <name>               Switch to this branch first (default: the one checked out)
#    -p, --pull                        Fetch and fast-forward the branch from origin first
#    -r, --refresh-deps                Fetch MacKernelSDK and Lilu SDK again
#        --clean                       Remove the build directory first
#        --analyze                     Also run the Clang static analyzer, as CI does
#        --lilu <version>              Lilu SDK release to use (default: the one installed, else the latest)
#    -d, --dir <path>                  Clone location outside a checkout (default: ./WhateverGreen-experimental)
#    -h, --help                        Show this help
#
#  Requires macOS with Xcode (xcodebuild) and git. Built zips end up in build/<Config>/.
#

set -euo pipefail

DEFAULT_BRANCH="Personal-(UHD-620)" # for a new clone
BRANCH=""
REPO_URL="https://github.com/amane1234/WhateverGreen.git"
CLONE_DIR="$PWD/WhateverGreen-experimental"
LILU_VERSION="${LILU_VERSION:-}"
CONFIG="all"
PULL=0
REFRESH=0
CLEAN=0
ANALYZE=0

usage() {
  sed -n '2,/^$/p' "$0" | sed 's/^#//; s/^ //'
}

while [ $# -gt 0 ]; do
  case "$1" in
    -c|--config)
      [ $# -ge 2 ] || { echo "ERROR: $1 needs a value" >&2; exit 1; }
      CONFIG="$2"; shift 2 ;;
    -b|--branch)
      [ $# -ge 2 ] || { echo "ERROR: $1 needs a value" >&2; exit 1; }
      BRANCH="$2"; shift 2 ;;
    -p|--pull) PULL=1; shift ;;
    -r|--refresh-deps) REFRESH=1; shift ;;
    --clean) CLEAN=1; shift ;;
    --analyze) ANALYZE=1; shift ;;
    --lilu)
      [ $# -ge 2 ] || { echo "ERROR: $1 needs a value" >&2; exit 1; }
      LILU_VERSION="$2"; shift 2 ;;
    -d|--dir)
      [ $# -ge 2 ] || { echo "ERROR: $1 needs a value" >&2; exit 1; }
      CLONE_DIR="$2"; shift 2 ;;
    -h|--help) usage; exit 0 ;;
    *) echo "ERROR: unknown option $1" >&2; usage >&2; exit 1 ;;
  esac
done

case "$CONFIG" in
  Debug|Release) CONFIGS=("$CONFIG") ;;
  all) CONFIGS=(Debug Release) ;;
  *) echo "ERROR: --config must be Debug, Release or all" >&2; exit 1 ;;
esac

if [ "$(uname)" != "Darwin" ]; then
  echo "ERROR: WhateverGreen is a macOS kext; build it on macOS with Xcode." >&2
  exit 1
fi
for tool in git xcodebuild curl unzip; do
  command -v "$tool" >/dev/null || { echo "ERROR: $tool not found" >&2; exit 1; }
done

# --- Checkout -----------------------------------------------------------------
# Use the checkout the script lives in; otherwise clone (or reuse) one at CLONE_DIR.
# BASH_SOURCE is empty when the script is piped into bash; fall back to the current directory
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]:-$PWD/x}")" && pwd)"
ROOT=""
if top="$(git -C "$SCRIPT_DIR" rev-parse --show-toplevel 2>/dev/null)" && [ -d "$top/WhateverGreen.xcodeproj" ]; then
  ROOT="$top"
elif [ -d "$CLONE_DIR/.git" ]; then
  ROOT="$(cd "$CLONE_DIR" && pwd)"
  echo "==> Using existing clone $ROOT"
  BRANCH="${BRANCH:-$DEFAULT_BRANCH}"
  PULL=1
elif [ -e "$CLONE_DIR" ]; then
  echo "ERROR: $CLONE_DIR exists but is not a git checkout; remove it or pass --dir <path>." >&2
  exit 1
else
  BRANCH="${BRANCH:-$DEFAULT_BRANCH}"
  echo "==> Not inside a WhateverGreen git checkout; cloning $BRANCH into $CLONE_DIR"
  git clone --branch "$BRANCH" "$REPO_URL" "$CLONE_DIR"
  ROOT="$(cd "$CLONE_DIR" && pwd)"
fi
cd "$ROOT"

# --- Branch -------------------------------------------------------------------
current="$(git rev-parse --abbrev-ref HEAD)"
BRANCH="${BRANCH:-$current}"
if [ "$BRANCH" = "HEAD" ] && [ "$PULL" -eq 1 ]; then
  echo "ERROR: no branch is checked out (detached HEAD); pass --branch <name> to pull one." >&2
  exit 1
fi
if [ "$current" != "$BRANCH" ] || [ "$PULL" -eq 1 ]; then
  if ! git diff --quiet || ! git diff --cached --quiet; then
    echo "ERROR: uncommitted changes; commit or stash them before switching or pulling $BRANCH." >&2
    exit 1
  fi
fi
if [ "$PULL" -eq 1 ]; then
  echo "==> Fetching $BRANCH from origin"
  git fetch origin "$BRANCH"
fi
if [ "$current" != "$BRANCH" ]; then
  echo "==> Switching from $current to $BRANCH"
  if git show-ref --verify --quiet "refs/heads/$BRANCH"; then
    git checkout "$BRANCH"
  else
    git fetch origin "$BRANCH"
    git checkout -b "$BRANCH" --track "origin/$BRANCH"
  fi
fi
if [ "$PULL" -eq 1 ]; then
  git merge --ff-only "origin/$BRANCH"
fi

# --- Dependencies ---------------------------------------------------------------
if [ "$REFRESH" -eq 1 ]; then
  echo "==> Removing MacKernelSDK and Lilu.kext"
  rm -rf MacKernelSDK Lilu.kext
fi

if [ ! -d MacKernelSDK/Headers ]; then
  echo "==> Cloning MacKernelSDK"
  rm -rf MacKernelSDK
  git clone --depth 1 https://github.com/acidanthera/MacKernelSDK.git MacKernelSDK
fi

# The Lilu SDK is the DEBUG release's Lilu.kext (headers and library), as Lilu's bootstrap.sh installs
# it in prebuilt mode. Done here rather than by eval'ing that script, which does not run under set -u.
# The version is kept next to the SDK, so that a different --lilu replaces it.
installed="$(cat Lilu.kext/.sdk-version 2>/dev/null || true)"
if [ ! -f Lilu.kext/Contents/Resources/Headers/kern_api.hpp ] ||
   { [ -n "$LILU_VERSION" ] && [ "$LILU_VERSION" != "$installed" ]; }; then
  lilu="$LILU_VERSION"
  if [ -z "$lilu" ]; then
    echo "==> Looking up the latest Lilu release"
    lilu="$(git ls-remote --tags --refs https://github.com/acidanthera/Lilu.git |
      sed -n 's|.*refs/tags/\([0-9][0-9]*\.[0-9][0-9]*\.[0-9][0-9]*\)$|\1|p' |
      sort -t. -k1,1n -k2,2n -k3,3n | tail -n 1)"
    [ -n "$lilu" ] || { echo "ERROR: could not determine the latest Lilu release" >&2; exit 1; }
  fi
  zip="Lilu-$lilu-DEBUG.zip"
  echo "==> Installing Lilu SDK $lilu ($zip)"
  tmp="$(mktemp -d)"
  trap 'rm -rf "$tmp"' EXIT
  if ! curl -Lf --retry 3 -o "$tmp/$zip" "https://github.com/acidanthera/Lilu/releases/download/$lilu/$zip"; then
    echo "ERROR: could not download $zip" >&2
    exit 1
  fi
  unzip -q "$tmp/$zip" -d "$tmp/x"
  if [ ! -f "$tmp/x/Lilu.kext/Contents/Resources/Headers/kern_api.hpp" ]; then
    echo "ERROR: $zip has no Lilu SDK (Lilu.kext/Contents/Resources/Headers)" >&2
    exit 1
  fi
  rm -rf Lilu.kext
  mv "$tmp/x/Lilu.kext" Lilu.kext
  echo "$lilu" > Lilu.kext/.sdk-version
fi

# --- Build ----------------------------------------------------------------------
if [ "$CLEAN" -eq 1 ]; then
  echo "==> Removing build/"
  rm -rf build
fi

commit="$(git rev-parse --short HEAD)"
echo "==> Building $BRANCH @ $commit (${CONFIGS[*]})"
for cfg in "${CONFIGS[@]}"; do
  echo "==> xcodebuild -configuration $cfg"
  xcodebuild -configuration "$cfg"
done

if [ "$ANALYZE" -eq 1 ]; then
  for cfg in "${CONFIGS[@]}"; do
    out="$ROOT/clang-analyze/$cfg"
    rm -rf "$out"
    echo "==> Clang analyzer ($cfg)"
    xcodebuild analyze -quiet -scheme WhateverGreen -configuration "$cfg" \
      CLANG_ANALYZER_OUTPUT=plist-html CLANG_ANALYZER_OUTPUT_DIR="$out"
    if [ -n "$(find "$out" -name '*.html' 2>/dev/null)" ]; then
      echo "ERROR: analyzer reported issues in $cfg; see $out" >&2
      exit 1
    fi
  done
fi

echo
echo "==> Done: $BRANCH @ $commit"
for cfg in "${CONFIGS[@]}"; do
  for zip in build/"$cfg"/*.zip; do
    if [ -e "$zip" ]; then echo "    $ROOT/$zip"; fi
  done
done
