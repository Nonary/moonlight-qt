"""Record and compare the requirements shared by the official Linux packages."""

import argparse
import hashlib
import json
from pathlib import Path
import re
import subprocess


ROOT = Path(__file__).resolve().parents[1]
MANIFEST = "packaging/flatpak/com.moonlight_stream.Moonlight.json"
CONTRACT = "linux-release-contract.json"
PLACEBO_PATCH = "app/deploy/linux/appimage/libplacebo-disable-internally-synchronized-queues.patch"
SHARED_MODULES = {
    "libplacebo": "libplacebo",
    "SDL3": "sdl",
    "SDL2-compat": "sdlcompat",
    "SDL2_ttf": "sdl_ttf",
    "dav1d": "dav1d",
    "ffmpeg": "ffmpeg",
    "vdpau-headers": "vdpau_headers",
}


def build_options(manifest, name):
    module = next(module for module in manifest["modules"] if module["name"] == name)
    options = module["build-options"]["config-opts"]
    # Flatpak links its audio and display libraries through the KDE runtime.
    # V4L2-request is used only on the Flatpak lane, whose SDK provides the
    # kernel headers for it. Packaging-specific stripping remains separate.
    package_options = {
        "SDL3": {"-DSDL_ALSA=OFF", "-DSDL_RPATH=OFF"},
        "ffmpeg": {"--fatal-warnings", "--disable-stripping",
                   "--enable-decoder=h264_v4l2m2m", "--enable-decoder=hevc_v4l2m2m",
                   "--enable-v4l2-request", "--enable-hwaccel=h264_v4l2request",
                   "--enable-hwaccel=hevc_v4l2request", "--enable-hwaccel=av1_v4l2request"},
    }
    return [option for option in options if option not in package_options.get(name, set())]


def shared_dependencies(manifest):
    modules = {module["name"]: module for module in manifest["modules"]}
    pins = {}
    for name, key in SHARED_MODULES.items():
        source = modules[name]["sources"][0]
        assert source["type"] == "git" and re.fullmatch("[0-9a-f]{40}", source["commit"]), name
        pins[key] = {field: source[field] for field in ("url", "commit")}
    headers = modules["vulkan-headers"]["sources"][0]
    revision = re.search(r"/([0-9a-f]{40})\.tar\.gz$", headers["url"])
    assert headers["type"] == "archive" and revision and re.fullmatch("[0-9a-f]{64}", headers["sha256"])
    pins["vulkan_headers"] = {
        "url": headers["url"], "commit": revision[1], "sha256": headers["sha256"],
    }
    assert "-Dvulkan=enabled" in modules["libplacebo"]["build-options"]["config-opts"]
    assert "-DSDL_WAYLAND=ON" in modules["SDL3"]["build-options"]["config-opts"]
    assert any(patch.get("type") == "patch" and Path(patch["path"]).name == Path(PLACEBO_PATCH).name
               for patch in modules["libplacebo"]["sources"])
    return pins


def release_contract(source, version, checkout=ROOT):
    def git(*args):
        return subprocess.check_output(["git", "-C", str(checkout), *args], text=True).rstrip("\n")

    assert re.fullmatch("[0-9a-f]{40}", source) and git("rev-parse", "HEAD") == source
    # Verify checkout status against each gitlink recursively. A +, -, or U
    # prefix indicates that the sources being built differ from those links.
    submodules = {}
    for line in git("submodule", "status", "--recursive").splitlines():
        match = re.fullmatch(r" ([0-9a-f]{40}) (.+?)(?: \(.*\))?", line)
        assert match, f"Submodule is missing or differs from {source}: {line}"
        submodules[match[2]] = match[1]
    manifest = json.loads(git("show", f"{source}:{MANIFEST}"))
    patch = subprocess.check_output(["git", "-C", str(checkout), "show", f"{source}:{PLACEBO_PATCH}"])
    return {
        "format": 1,
        "source": source,
        "version": version,
        "submodules": submodules,
        "dependencies": shared_dependencies(manifest),
        "build_options": {name: build_options(manifest, name)
                          for name in ("SDL3", "SDL2-compat", "libplacebo", "ffmpeg")},
        "requirements": {
            "scheduled_vulkan": True,
            "native_wayland": True,
            "libplacebo_gamescope_patch_sha256": hashlib.sha256(patch).hexdigest(),
        },
    }


def verify_contract(path, expected):
    actual = json.loads(path.read_text())
    differences = sorted(key for key in actual.keys() | expected.keys() if actual.get(key) != expected.get(key))
    assert not differences, f"{path}: Linux release contract differs in {', '.join(differences)}"


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--github-pins", action="store_true")
    parser.add_argument("--build-options")
    parser.add_argument("--source")
    parser.add_argument("--version")
    args = parser.parse_args()
    if args.github_pins:
        pins = shared_dependencies(json.loads((ROOT / MANIFEST).read_text()))
        for key, spec in pins.items():
            print(f"{key}={spec['commit']}")
            print(f"{key}_url={spec['url']}")
    elif args.build_options:
        print("\n".join(build_options(json.loads((ROOT / MANIFEST).read_text()), args.build_options)))
    elif args.source and args.version:
        print(json.dumps(release_contract(args.source, args.version), sort_keys=True, indent=2))
    else:
        parser.error("--source and --version are required to emit a release contract")
