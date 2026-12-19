#!/bin/sh

moonlight=/app/libexec/moonlight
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
    # Put the selected manifest first while respecting a search-path override.
    if [ -z "${VK_IMPLICIT_LAYER_PATH:-}" ]; then
        export VK_ADD_IMPLICIT_LAYER_PATH="$1${VK_ADD_IMPLICIT_LAYER_PATH:+:$VK_ADD_IMPLICIT_LAYER_PATH}"
    fi
}

try_host_wsi()
{
    local libdir=$1 manifest_dir=$2 layer host_cxx
    shift 2
    layer=$libdir/libVkLayer_FROG_gamescope_wsi_x86_64.so
    host_cxx=$libdir/libstdc++.so.6

    [ -r "$layer" ] || return 1
    if "$probe" "$layer"; then
        prefer_host_wsi "$manifest_dir"
        exec "$moonlight" "$@"
    fi
    if [ -r "$host_cxx" ] && "$loader" --preload "$host_cxx" "$probe" "$layer"; then
        prefer_host_wsi "$manifest_dir"
        # An absolute library path keeps the rest of the sandbox runtime in use.
        # Preserve Moonlight's executable identity. main() restores the original
        # preload environment before starting anything that could launch a child.
        MOONLIGHT_FLATPAK_SAVED_PRELOAD="${LD_PRELOAD+x$LD_PRELOAD}" \
        LD_PRELOAD="$host_cxx${LD_PRELOAD:+:$LD_PRELOAD}" exec "$moonlight" "$@"
    fi
}

if [ "${ENABLE_GAMESCOPE_WSI:-}" = 1 ] && [ "${DISABLE_GAMESCOPE_WSI:-}" != 1 ]; then
    if is_steamos_310; then
        try_host_wsi /var/run/host/usr/lib /app/share/vulkan/implicit_layer.d "$@"
    fi
    # A lib64 alias would bypass the SteamOS version guard for the same directory.
    # Vulkan honors the presence of either variable, even with an empty value.
    if [ -z "${VK_IMPLICIT_LAYER_PATH+x}" ] && [ -z "${DISABLE_GAMESCOPE_WSI+x}" ] &&
       ! [ /run/host/usr/lib64 -ef /var/run/host/usr/lib ]; then
        try_host_wsi /run/host/usr/lib64 /app/share/moonlight/gamescope-wsi/lib64 "$@"
    fi
fi

exec "$moonlight" "$@"
