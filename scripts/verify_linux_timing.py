"""Require scheduling code, libplacebo registry support and exact-package provenance."""

import argparse
from pathlib import Path

from verify_linux_dependencies import verify_links


def verify_linux_timing(binary: Path, libraries: Path, source: str, version: str) -> None:
    payload = binary.read_bytes()
    assert payload.startswith(b"\x7fELF\x02\x01") and payload[18:20] == b"\x3e\x00", (
        f"Expected an x86_64 ELF payload at {binary}"
    )
    for marker in (
        b"Vulkan VRR: scheduled FIFO",
        b"Vulkan VRR: absolute present timing unavailable",
        b"Vulkan VRR: timed swapchain unavailable",
        b"Moonlight package source: " + source.encode() + b"\0",
        version.encode() + b"\0",
    ):
        assert marker in payload, f"Missing Moonlight ELF marker {marker!r}"

    for marker in (
        b"Vulkan: Wayland presentation feedback enabled",
        b"does not support HDR10 (ST.2084 PQ)",
    ):
        assert marker in payload, f"Missing Moonlight ELF marker {marker!r}"

    placebo = sorted(libraries.glob("libplacebo.so.*"))
    assert placebo, f"Missing packaged libplacebo under {libraries}"
    assert all(b"VK_ERROR_PRESENT_TIMING_QUEUE_FULL_EXT" in library.read_bytes() for library in placebo), (
        "libplacebo was built with a Vulkan registry missing VK_EXT_present_timing"
    )
    verify_links(binary, libraries)
    print(f"{binary} matches source {source}, version {version}, and scheduled Vulkan timing")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    parser.add_argument("libraries", type=Path)
    parser.add_argument("source")
    parser.add_argument("version")
    args = parser.parse_args()
    verify_linux_timing(args.binary, args.libraries, args.source, args.version)
