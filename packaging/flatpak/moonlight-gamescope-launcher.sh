#!/bin/sh

moonlight=/app/libexec/moonlight
layer=/var/run/host/usr/lib/libVkLayer_FROG_gamescope_wsi_x86_64.so
host_cxx=/var/run/host/usr/lib/libstdc++.so.6
loader=/lib64/ld-linux-x86-64.so.2
probe=/app/libexec/probe-gamescope-wsi

is_steamos_310()
{
    local id= version= key value patch
    # Flatpak exposes the real host release here, independently of the runtime.
    [ -r /run/host/os-release ] || return 1
    while IFS='=' read -r key value; do
        case "$value" in
            \"*\"|\'*\') value=${value#?}; value=${value%?} ;;
        esac
        case "$key" in
            ID) id=$value ;;
            VERSION_ID) version=$value ;;
        esac
    done < /run/host/os-release

    [ "$id" = steamos ] || return 1
    case "$version" in
        3.10.*) patch=${version#3.10.} ;;
        *) return 1 ;;
    esac
    case "$patch" in
        ''|*[!0-9]*) return 1 ;;
        *) return 0 ;;
    esac
}

prefer_host_wsi()
{
    # Flatpak's runtime extension directory is searched before /app/share.
    # Put our manifest first while respecting an explicit search-path override.
    if [ -z "${VK_IMPLICIT_LAYER_PATH:-}" ]; then
        export VK_ADD_IMPLICIT_LAYER_PATH="/app/share/vulkan/implicit_layer.d${VK_ADD_IMPLICIT_LAYER_PATH:+:$VK_ADD_IMPLICIT_LAYER_PATH}"
    fi
}

if [ "${ENABLE_GAMESCOPE_WSI:-}" = 1 ] && [ "${DISABLE_GAMESCOPE_WSI:-}" != 1 ] &&
   [ -r "$layer" ] && is_steamos_310; then
    if "$probe"; then
        prefer_host_wsi
    elif [ -r "$host_cxx" ] && "$loader" --preload "$host_cxx" "$probe"; then
        prefer_host_wsi
        # An absolute library path keeps the rest of the sandbox runtime in use.
        # Preserve Moonlight's executable identity. main() restores the original
        # preload environment before starting anything that could launch a child.
        MOONLIGHT_FLATPAK_SAVED_PRELOAD="${LD_PRELOAD+x$LD_PRELOAD}" \
        LD_PRELOAD="$host_cxx${LD_PRELOAD:+:$LD_PRELOAD}" exec "$moonlight" "$@"
    fi
fi

exec "$moonlight" "$@"
