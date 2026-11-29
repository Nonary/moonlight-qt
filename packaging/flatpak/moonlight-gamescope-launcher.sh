#!/bin/sh

moonlight=/app/libexec/moonlight
layer=/var/run/host/usr/lib/libVkLayer_FROG_gamescope_wsi_x86_64.so
host_cxx=/var/run/host/usr/lib/libstdc++.so.6
loader=/lib64/ld-linux-x86-64.so.2
probe=/app/libexec/probe-gamescope-wsi

if [ "${ENABLE_GAMESCOPE_WSI:-}" = 1 ] && [ "${DISABLE_GAMESCOPE_WSI:-}" != 1 ] &&
   [ -r "$layer" ] && [ -r "$host_cxx" ] &&
   ! "$probe" && "$loader" --preload "$host_cxx" "$probe"; then
    # An absolute library path keeps the rest of the sandbox runtime in use.
    # --preload applies only to Moonlight and leaves its child environments alone.
    exec "$loader" --preload "$host_cxx" "$moonlight" "$@"
fi

exec "$moonlight" "$@"
