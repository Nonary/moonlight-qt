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
    # Preserve Moonlight's executable identity. main() restores the original
    # preload environment before starting anything that could launch a child.
    MOONLIGHT_FLATPAK_SAVED_PRELOAD="${LD_PRELOAD+x$LD_PRELOAD}" \
    LD_PRELOAD="$host_cxx${LD_PRELOAD:+:$LD_PRELOAD}" exec "$moonlight" "$@"
fi

exec "$moonlight" "$@"
