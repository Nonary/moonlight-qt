"""Fetch pinned AppImage packing tools and verify the shipped Type 2 runtime."""

import argparse
import hashlib
import os
from pathlib import Path
import re
import subprocess
from tempfile import TemporaryDirectory


RUNTIME = "runtime-x86_64"
RUNTIME_SIZE = 944632
TOOLS = {
    # The linuxdeploy release also contains the output plugin and appimagetool.
    "linuxdeploy-x86_64.AppImage": (
        "linuxdeploy/linuxdeploy/releases/download/1-alpha-20251107-1",
        "c20cd71e3a4e3b80c3483cef793cda3f4e990aca14014d23c544ca3ce1270b4d",
    ),
    "linuxdeploy-plugin-qt-x86_64.AppImage": (
        "linuxdeploy/linuxdeploy-plugin-qt/releases/download/1-alpha-20250213-1",
        "15106be885c1c48a021198e7e1e9a48ce9d02a86dd0a1848f00bdbf3c1c92724",
    ),
    RUNTIME: (
        "AppImage/type2-runtime/releases/download/20251108",
        "2fca8b443c92510f1483a883f60061ad09b46b978b2631c807cd873a47ec260d",
    ),
}

# Type 2 update and signature metadata plus appimagetool's legacy MD5 slot.
# The pinned upstream runtime has zeros in each of these sections.
MUTABLE_SECTIONS = {".digest_md5", ".upd_info", ".sha256_sig", ".sig_key"}


def download_tools(directory: Path) -> None:
    directory.mkdir(parents=True, exist_ok=True)
    with TemporaryDirectory(dir=directory) as scratch:
        for name, (release, expected) in TOOLS.items():
            url = f"https://github.com/{release}/{name}"
            fetched = Path(scratch) / name
            subprocess.run(["curl", "--fail", "--silent", "--show-error", "--location",
                            "--retry", "3", "--output", str(fetched), url], check=True)
            digest = hashlib.sha256(fetched.read_bytes()).hexdigest()
            if digest != expected:
                raise ValueError(f"{url}: SHA-256 {digest} differs from {expected}")
            if name.endswith(".AppImage"):
                fetched.chmod(0o755)
            fetched.replace(directory / name)
            print(f"Verified {url} sha256:{digest}")


def verify_runtime(image: Path) -> None:
    with image.open("rb") as stream:
        prefix = bytearray(stream.read(RUNTIME_SIZE))
        if prefix[:4] != b"\x7fELF" or prefix[8:11] != b"AI\x02" or stream.read(4) != b"hsqs":
            raise ValueError(f"{image}: no Type 2 AppImage payload at the pinned runtime boundary")

    headers = subprocess.check_output(
        ["readelf", "-SW", str(image)], text=True, env={**os.environ, "LC_ALL": "C"}
    )
    normalized = set()
    for section, offset, size in re.findall(
        r"^\s*\[\s*\d+\]\s+(\S+)\s+PROGBITS\s+[0-9a-f]+\s+([0-9a-f]+)\s+([0-9a-f]+)",
        headers, re.MULTILINE,
    ):
        if section not in MUTABLE_SECTIONS:
            continue
        start, length = int(offset, 16), int(size, 16)
        if section in normalized or start < 64 or length <= 0 or start + length > RUNTIME_SIZE:
            raise ValueError(f"{image}: invalid metadata section {section}")
        prefix[start:start + length] = bytes(length)
        normalized.add(section)

    digest = hashlib.sha256(prefix).hexdigest()
    if normalized != MUTABLE_SECTIONS or digest != TOOLS[RUNTIME][1]:
        raise ValueError(f"{image}: AppImage runtime prefix differs from the pinned Type 2 runtime")
    print(f"Verified Type 2 runtime at {RUNTIME_SIZE} bytes, normalized sha256:{digest}", flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("action", choices=("download", "verify"))
    parser.add_argument("path", type=Path)
    args = parser.parse_args()
    if args.action == "download":
        download_tools(args.path)
    else:
        verify_runtime(args.path)
