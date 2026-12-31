"""Check release provenance and the compiled scheduled Vulkan presenter."""

import configparser
import json
import os
from pathlib import Path
import re
import sys

from linux_release_contract import CONTRACT, shared_dependencies
from verify_linux_timing import verify_linux_timing


root = Path(sys.argv[1])
source, version = sys.argv[2:]
manifest = json.loads((root / 'manifest.json').read_text())
modules = {module['name']: module for module in manifest['modules']}

assert modules['moonlight']['sources'][0]['commit'] == source
assert manifest['id'] == 'com.moonlight_stream.Moonlight'
assert manifest['runtime'] == 'org.kde.Platform'
assert manifest['sdk'] == 'org.kde.Sdk'
assert manifest['runtime-version'] == '6.10'
assert manifest['command'] == 'moonlight'
assert modules['moonlight']['sources'][1]['commands'] == [f'echo {version} > app/version.txt']
assert any(
    entry['type'] == 'patch' and
    'libplacebo-disable-internally-synchronized-queues.patch' in entry['path']
    for entry in modules['libplacebo']['sources']
), 'Missing libplacebo Gamescope compatibility patch'

metadata = configparser.ConfigParser(interpolation=None)
metadata.read(root.parent / 'metadata')
assert metadata['Application']['name'] == manifest['id']
for field in ("sdk", "runtime"):
    ref = f"{manifest[field]}/x86_64/{manifest['runtime-version']}"
    assert metadata['Application'][field] == ref
    commit = manifest[f"{field}-commit"]
    assert re.fullmatch(r"[0-9a-f]{64}", commit) and int(commit, 16), f"Invalid Flatpak {field} commit"
    expected = os.environ.get(f"FLATPAK_BUILD_{field.upper()}_COMMIT")
    assert expected is None or expected == commit, f"Flatpak {field} differs from the build deployment"
    print(f"Flatpak {field} {ref} commit {commit}")
assert metadata['Application']['command'] == manifest['command']

layer = json.loads((root / 'share/vulkan/implicit_layer.d/VkLayer_FROG_gamescope_wsi.x86_64.json').read_text())['layer']
assert layer['library_path'] == '/var/run/host/usr/lib/libVkLayer_FROG_gamescope_wsi_x86_64.so'
assert layer['enable_environment'] == {'ENABLE_GAMESCOPE_WSI': '1'}
assert layer['disable_environment'] == {'DISABLE_GAMESCOPE_WSI': '1'}
assert (root / 'libexec/probe-gamescope-wsi').is_file(), 'Missing Gamescope layer load probe'
filesystems = metadata['Context']['filesystems'].split(';')
assert 'xdg-data/Steam/config/virtualgamepadinfo.txt:ro' in filesystems, (
    'Missing read-only Steam Input controller identity file in Flatpak permissions'
)
assert not any(entry.split(':', 1)[0].split('/')[:2] == ['xdg-run', 'gamescope-stats']
               for entry in filesystems), 'Gamescope stats symlink must not be exported'

entrypoint = root / 'bin/moonlight'
assert entrypoint.is_file() and entrypoint.stat().st_mode & 0o111, 'Missing executable Flatpak launcher'
assert b'exec "$moonlight" "$@"' in entrypoint.read_bytes(), 'Missing launcher handoff'
verify_linux_timing(root / 'libexec/moonlight', root / 'lib', source, version)
contract = json.loads((root / 'share/moonlight' / CONTRACT).read_text())
assert contract['source'] == source and contract['version'] == version
assert contract['dependencies'] == shared_dependencies(manifest)
