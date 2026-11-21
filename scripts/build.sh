#!/bin/sh
# Builds the Schwung module: dist/move-display/ and dist/move-display-module.tar.gz
# (paths relative to module/). Cross-compiles in a container (docker or podman)
# unless an aarch64 cross gcc is already on PATH (as inside the container).
set -eu

MODULE_DIR=$(cd "$(dirname "$0")/.." && pwd)
CROSS_PREFIX=${CROSS_PREFIX:-aarch64-linux-gnu-}
ID=move-display

if ! command -v "${CROSS_PREFIX}gcc" >/dev/null 2>&1; then
    ENGINE=${CONTAINER_ENGINE:-$(command -v docker || command -v podman || true)}
    if [ -z "$ENGINE" ]; then
        echo "need ${CROSS_PREFIX}gcc, docker or podman" >&2
        exit 1
    fi
    "$ENGINE" build -t move-display-builder -f "$MODULE_DIR/scripts/Dockerfile" "$MODULE_DIR/scripts"
    # Output files owned by the calling user.
    case "$(basename "$ENGINE")" in
        podman) USERFLAGS="--userns=keep-id" ;;
        *) USERFLAGS="--user $(id -u):$(id -g)" ;;
    esac
    # shellcheck disable=SC2086
    exec "$ENGINE" run --rm $USERFLAGS -v "$MODULE_DIR:/build:z" -w /build \
        move-display-builder ./scripts/build.sh
fi

cd "$MODULE_DIR"
OUT=dist/$ID
rm -rf "$OUT" "dist/$ID-module.tar.gz"
mkdir -p "$OUT"

# Static: no dependency on the Move's glibc version.
"${CROSS_PREFIX}gcc" -std=c11 -O2 -Wall -Wextra -Wpedantic -static -s \
    -o "$OUT/move-display-d" daemon/move-display-d.c
chmod 755 "$OUT/move-display-d"
cp src/module.json src/ui.js src/help.json "$OUT/"

tar -C dist -czf "dist/$ID-module.tar.gz" "$ID"
echo "Tarball: module/dist/$ID-module.tar.gz"
