"""Verify the actual AppImage and Flatpak blobs before a release can advance."""

import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile

from appimage_tools import verify_runtime
from linux_release_contract import CONTRACT, release_contract, verify_contract
from verify_linux_timing import verify_linux_timing


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source")
    parser.add_argument("version")
    parser.add_argument("appimage", type=Path)
    parser.add_argument("flatpak", type=Path)
    args = parser.parse_args()

    expected = release_contract(args.source, args.version)
    appimage = args.appimage.resolve(strict=True)
    flatpak = args.flatpak.resolve(strict=True)
    verify_runtime(appimage)
    with tempfile.TemporaryDirectory(prefix="moonlight-linux-release-") as temp:
        root = Path(temp)
        appimage.chmod(appimage.stat().st_mode | 0o100)
        subprocess.run([str(appimage), "--appimage-extract"], cwd=root, stdout=subprocess.DEVNULL, check=True)
        app = root / "squashfs-root"
        assert (app / "AppRun").is_file(), "Missing AppImage entry point"
        verify_linux_timing(app / "usr/bin/moonlight", app / "usr/lib", args.source, args.version)
        verify_contract(app / "usr/share/moonlight" / CONTRACT, expected)

        repo = f"--repo={root / 'repo'}"
        subprocess.run(["ostree", repo, "init", "--mode=archive"], check=True)
        subprocess.run(["flatpak", "build-import-bundle", str(root / "repo"), str(flatpak)], check=True)
        ref = "app/com.moonlight_stream.Moonlight/x86_64/master"
        refs = subprocess.check_output(["ostree", repo, "refs"], text=True).splitlines()
        assert refs == [ref], f"Unexpected Flatpak ref: {refs}"
        export = root / "flatpak"
        subprocess.run(["ostree", repo, "checkout", "--user-mode", ref, str(export)], check=True)
        subprocess.run([
            sys.executable, str(Path(__file__).with_name("verify-flatpak.py")),
            str(export / "files"), args.source, args.version,
        ], check=True)
        verify_contract(export / "files/share/moonlight" / CONTRACT, expected)

    for artifact in (appimage, flatpak):
        with artifact.open("rb") as stream:
            digest = sha256(stream)
        print(f"{digest}  {artifact.name}")
    print(json.dumps(expected, indent=2, sort_keys=True))


def sha256(stream):
    digest = hashlib.sha256()
    for block in iter(lambda: stream.read(1024 * 1024), b""):
        digest.update(block)
    return digest.hexdigest()


if __name__ == "__main__":
    main()
