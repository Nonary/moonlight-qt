# Flatpak packaging (SteamOS / Steam Deck)

This directory builds the VRR-pacing fork of Moonlight as a Flatpak. The
manifest is derived from the official Flathub packaging and pins the dependencies used for the release build. The preparation script
fills in the application commit and version for each build.

The Flatpak builds libplacebo separately from Moonlight. Its module therefore
explicitly applies Moonlight's Gamescope WSI workaround for gamescope#2261;
merely carrying that patch in the Moonlight source commit does not apply it to
the separately fetched libplacebo source.

The gamescope WSI Vulkan layer JSON lets Vulkan present directly to Gamescope
instead of through XWayland in SteamOS Gaming Mode. The manifest also keeps
libdrm enabled so Moonlight can read the real display refresh rate rather than
Gamescope's synthetic XWayland mode.

When Steam Input emulates an Xbox controller on SteamOS, SDL reads the file
named by `SteamVirtualGamepadInfo` to identify the physical controller for each
slot. The package grants read-only access to this file in Steam’s standard
data directory so Moonlight can show the active controller’s button prompts.

## Build

Build from a committed checkout. Use a staging directory so the generated
manifest and staged patches do not change the checkout:

```sh
source_dir=$(git rev-parse --show-toplevel)
source_sha=$(git rev-parse HEAD)
version=6.2.0-daily.203-flatpak.5
stage=$(mktemp -d)
git archive "$source_sha" | tar -x -C "$stage"
cd "$stage"
python3 scripts/prepare-flatpak.py "$source_sha" "$version" --nightly --local-source "$source_dir"
flatpak install --user flathub org.flatpak.Builder org.kde.Sdk//6.10 org.kde.Platform//6.10
flatpak run --filesystem="$source_dir":ro --filesystem="$stage":rw org.flatpak.Builder \
    --user --force-clean --sandbox --install-deps-from=flathub --ccache \
    --repo=repo builddir packaging/flatpak/com.moonlight_stream.Moonlight.json
python3 scripts/verify-flatpak.py builddir/files "$source_sha" "$version"
flatpak build-bundle repo "Moonlight-$version-x86_64.flatpak" com.moonlight_stream.Moonlight master
```

Use a commit that includes the shared Moonlight fixes intended for this
build. The Git source and its pinned submodules must be fetchable by Flatpak
Builder. For a hosted nightly, pass the same full source SHA to the workflow.

## Install

```sh
flatpak install --user --reinstall \
    "./Moonlight-$version-x86_64.flatpak"
```

The bundle installs as `com.moonlight_stream.Moonlight` on branch `master`.
The regular Flathub build uses branch `stable`; recreate a stale Steam shortcut
after installation so Gaming Mode launches the intended user build.

## GitHub release builds

The `Build release artifacts` workflow builds Windows, macOS, AppImage, and
Flatpak packages on GitHub runners. Push a `release/<version>` branch (for
example `release/6.1.0-vrr14`), or dispatch the workflow with `ci_version`.
The Flatpak job replaces the application commit and version in its
working manifest with the workflow's exact commit and release version, while
preserving dependency pins and the Gamescope patch. It verifies the exported
manifest before uploading the bundle. Windows packaging runs the deterministic
VRR tests and includes the replay and trace decoder in the portable ZIP.

## BenQ GR10 dock recovery on Steam Deck

Install or update the recovery helper from a Desktop Mode terminal. The updated
Moonlight and helper use a new socket protocol. If you previously installed the
helper, rerun the installer from the updated package. For the nightly Flatpak:

```sh
sudo bash "$(flatpak info --show-location com.moonlight_stream.Moonlight//master)/files/share/moonlight/gr10-vrr/install.sh"
```

With the dock connected directly to the Deck, open **Settings → Video**, enable
VRR and V-sync, and select **Restart BenQ dock to restore VRR**. Moonlight checks
the selected external display before launching. The helper verifies that the
output belongs to a directly attached GR10 and that the display supports VRR but
the kernel currently reports it unavailable. It accepts any valid restored range.
If the display's current EDID has lost its VRR advertisement, the helper can use
a working range recorded on an earlier opted-in launch with the same display.

The helper tries one reset per loss of capability. It verifies the display and
any previously active USB Ethernet route after the dock reconnects. Cancel stops
the launch and any pending recovery wait. If a reset command already reached the
dock, the dock finishes restarting. If recovery is skipped or fails, Moonlight
uses its standard presentation checks and attempts the stream. To see the reason
and result, check the Moonlight log for `BenQ GR10 preflight` and the helper's
journal for `GR10 DP-1`.
