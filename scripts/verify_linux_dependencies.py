"""Verify linked dependencies and exercise codec and presenter capabilities without a GPU."""

import argparse
import ctypes as C
import os
from pathlib import Path
import re
import subprocess


REQUIRED_LINKS = {
    "libSDL2-2.0.so.0",
    "libSDL2_ttf-2.0.so.0",
    "libavcodec.so.62",
    "libavutil.so.60",
    "libswscale.so.9",
    "libplacebo.so.365",
}


def needed(elf):
    entries = subprocess.check_output(["readelf", "-d", str(elf)], text=True, env={**os.environ, "LC_ALL": "C"})
    return set(re.findall(r"\(NEEDED\).*\[([^\]]+)\]", entries))


def verify_links(binary, libraries):
    missing = REQUIRED_LINKS - needed(binary)
    assert not missing, f"Missing ELF links: {sorted(missing)}"
    for soname in sorted(REQUIRED_LINKS | {"libSDL3.so.0"}):
        assert (libraries / soname).is_file(), f"Missing packaged library {soname}"
    assert b"libSDL3.so.0\0" in (libraries / "libSDL2-2.0.so.0").read_bytes(), (
        "SDL2 library does not resolve SDL3 through sdl2-compat"
    )
    assert {"libshaderc_shared.so.1", "libvulkan.so.1"} <= needed(libraries / "libplacebo.so.365"), (
        "libplacebo Vulkan loader or shader compiler link missing"
    )
    assert {"libavutil.so.60", "libva.so.2"} <= needed(libraries / "libavcodec.so.62"), (
        "FFmpeg VAAPI support or libavutil link missing"
    )


class HwConfig(C.Structure):
    _fields_ = [("pixel_format", C.c_int), ("methods", C.c_int), ("device_type", C.c_int)]


class VkFeature(C.Structure):
    _fields_ = [("type", C.c_uint32), ("next", C.c_void_p), ("enabled", C.c_uint32)]


def verify_loaded_libraries(libraries):
    def load(name):
        return C.CDLL(str(libraries / name))

    avutil = load("libavutil.so.60")
    avcodec = load("libavcodec.so.62")
    avutil.av_hwdevice_get_type_name.argtypes = [C.c_int]
    avutil.av_hwdevice_get_type_name.restype = C.c_char_p
    avcodec.avcodec_find_decoder_by_name.argtypes = [C.c_char_p]
    avcodec.avcodec_find_decoder_by_name.restype = C.c_void_p
    avcodec.avcodec_get_hw_config.argtypes = [C.c_void_p, C.c_int]
    avcodec.avcodec_get_hw_config.restype = C.POINTER(HwConfig)
    for codec in (b"h264", b"hevc", b"av1"):
        decoder = avcodec.avcodec_find_decoder_by_name(codec)
        assert decoder, f"FFmpeg decoder missing: {codec!r}"
        backends = set()
        for index in range(64):
            config = avcodec.avcodec_get_hw_config(decoder, index)
            if not config:
                break
            backend = avutil.av_hwdevice_get_type_name(config.contents.device_type)
            if backend:
                backends.add(backend)
        missing = {b"vulkan", b"vaapi", b"vdpau"} - backends
        assert not missing, f"{codec!r} missing FFmpeg hardware backends: {sorted(missing)!r}"
        print(codec.decode(), "hardware backends", ", ".join(name.decode() for name in sorted(backends)))
    assert avcodec.avcodec_find_decoder_by_name(b"libdav1d"), "FFmpeg libdav1d decoder missing"

    placebo = load("libplacebo.so.365")
    feature = VkFeature.in_dll(placebo, "pl_vulkan_recommended_features")
    while feature.next:
        feature = VkFeature.from_address(feature.next)
        # VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_INTERNALLY_SYNCHRONIZED_QUEUES_FEATURES_KHR
        if feature.type == 1000504000:
            assert not feature.enabled, "libplacebo requests internally synchronized queues on Gamescope"
    print("Installed libplacebo leaves internally synchronized queues disabled")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    parser.add_argument("libraries", type=Path)
    parser.add_argument("--load", action="store_true")
    args = parser.parse_args()
    libraries = args.libraries.resolve()
    verify_links(args.binary, libraries)
    if args.load:
        verify_loaded_libraries(libraries)
