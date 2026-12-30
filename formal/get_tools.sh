#!/usr/bin/env bash
# Fetches the two checkers, pinned by checksum, into formal/.tools (ignored by git). Nothing is installed elsewhere.
#   formal/get_tools.sh        TLC, the TLA+ model checker (2 MB, needs Java)
#   formal/get_tools.sh lean   Lean 4 as well (600 MB to download, 2.8 GB on disk)
set -euo pipefail
cd "$(dirname "$0")"
mkdir -p .tools
fetch() {  # url, sha256, file
  if [ -f "$3" ] && echo "$2  $3" | sha256sum -c --quiet 2>/dev/null; then return; fi
  curl -fsSL -o "$3.part" "$1"
  echo "$2  $3.part" | sha256sum -c --quiet
  mv "$3.part" "$3"
}
fetch https://github.com/tlaplus/tlaplus/releases/download/v1.7.4/tla2tools.jar \
  936a262061c914694dfd669a543be24573c45d5aa0ff20a8b96b23d01e050e88 .tools/tla2tools.jar
if [ "${1:-}" = lean ] && [ ! -x .tools/lean/bin/lean ]; then
  [ "$(uname -sm)" = "Linux x86_64" ] || { echo "this package is for Linux x86-64; on other systems install Lean 4.33 with elan and set LEAN"; exit 1; }
  command -v zstd >/dev/null || { echo "needs zstd (apt-get install zstd)"; exit 1; }
  fetch https://conda.anaconda.org/conda-forge/linux-64/lean4-4.33.0-h6c1889d_0.conda \
    cb623d648243b9668c8753fb2efd61a00163cf92eb133ccdfd51bc48c2023f29 .tools/lean.conda
  rm -rf .tools/lean.tmp && mkdir -p .tools/lean.tmp
  python3 -m zipfile -e .tools/lean.conda .tools/lean.tmp
  mkdir .tools/lean.tmp/root
  zstd -dcq .tools/lean.tmp/pkg-*.tar.zst | tar -x --no-same-owner -C .tools/lean.tmp/root
  mv .tools/lean.tmp/root .tools/lean
  rm -rf .tools/lean.tmp .tools/lean.conda
fi
echo "tools ready in formal/.tools"
