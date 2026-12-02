#!/bin/sh
set -eu

# Subordinate IDs let the child check real non-root access and file ownership.
# No account, PAM policy, service or persistent host state is changed.
if ! command -v unshare >/dev/null 2>&1 || ! unshare --user --map-auto --map-root-user --mount true 2>/dev/null; then
    echo 'SKIP: preparation checks require user namespaces with subordinate UID/GID mappings'
    exit 77
fi
exec unshare --user --map-auto --map-root-user --mount --propagation private sh -c '
    mount -t tmpfs -o mode=1777,nosuid,nodev tmpfs /tmp
    exec "$@"
' sh "$1"
