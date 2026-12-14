#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Build Platy APRS for the CardputerZero in a Debian trixie arm64 container.
#   linux/build.sh          -> linux/build/platy-aprs (LCD) and platy-aprs-gtk (desktop)
#   linux/build.sh --deb    ...and dist/platy-aprs-cardputer-zero-<VERSION>_arm64.deb
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/.." && pwd)"
IMAGE=platy-czero-build
DEB=false
[[ "${1:-}" == "--deb" ]] && { DEB=true; shift; }
# The image is built once and reused: it is tagged with a hash of the
# Dockerfile, so it is rebuilt only when the Dockerfile changes. The Dockerfile
# copies nothing in, so it is sent alone, without linux/ (and its build tree) as
# the build context. linux/build/ persists on the host through the bind mount,
# so CMake rebuilds only what changed and the fetched libraries stay cached.
TAG="$(shasum -a 256 "$HERE/Dockerfile" 2>/dev/null || sha256sum "$HERE/Dockerfile")"
IMAGE="$IMAGE:${TAG:0:12}"
if ! docker image inspect "$IMAGE" >/dev/null 2>&1; then
  echo "building image $IMAGE (Dockerfile changed or first run)"
  docker build --platform linux/arm64 -q -t "$IMAGE" - <"$HERE/Dockerfile" >/dev/null
fi
docker run --rm --platform linux/arm64 -v "$ROOT":/src -w /src/linux "$IMAGE" \
  bash -c 'cmake -S . -B build -DCMAKE_BUILD_TYPE=Release >/dev/null && cmake --build build -j"$(nproc)"'"$($DEB && echo ' && cd build && rm -f ./*.deb && cpack -G DEB >/dev/null')"
echo "built: $HERE/build/platy-aprs, $HERE/build/platy-aprs-gtk"
if $DEB; then
  mkdir -p "$ROOT/dist"
  for deb in "$HERE"/build/platy-aprs-cardputer-zero-*_arm64.deb; do
    cp "$deb" "$ROOT/dist/"
    echo "packaged: dist/$(basename "$deb")"
  done
fi
