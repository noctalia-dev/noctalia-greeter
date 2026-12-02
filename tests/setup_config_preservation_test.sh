#!/bin/sh
set -eu

# Root-only setup runs against mkdtemp fixtures, with no privileges over the host.
if ! command -v unshare >/dev/null 2>&1 || ! unshare --user --map-root-user --mount true 2>/dev/null; then
    echo 'SKIP: setup preservation requires user and mount namespaces'
    exit 77
fi
exec unshare --user --map-root-user --mount --propagation private sh -c '
    mount -t tmpfs -o mode=1777,nosuid,nodev tmpfs /tmp
    exec "$@" --setup
' sh "$1"
