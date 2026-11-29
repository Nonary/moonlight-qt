"""Check release provenance and the compiled scheduled Vulkan presenter."""

import configparser
import json
from pathlib import Path
import sys


root = Path(sys.argv[1])
source, version = sys.argv[2:]
manifest = json.loads((root / 'manifest.json').read_text())
modules = {module['name']: module for module in manifest['modules']}

assert modules['moonlight']['sources'][0]['commit'] == source
assert modules['moonlight']['sources'][1]['commands'] == [f'echo {version} > app/version.txt']
assert any(
    entry['type'] == 'patch' and
    'libplacebo-disable-internally-synchronized-queues.patch' in entry['path']
    for entry in modules['libplacebo']['sources']
), 'Missing libplacebo Gamescope compatibility patch'

metadata = configparser.ConfigParser(interpolation=None)
metadata.read(root.parent / 'metadata')
assert 'xdg-data/Steam/config/virtualgamepadinfo.txt:ro' in metadata['Context']['filesystems'].split(';'), (
    'Missing read-only Steam Input controller identity file in Flatpak permissions'
)

entrypoint = root / 'bin/moonlight'
assert entrypoint.is_file(), 'Missing Flatpak entry point'
wrapped_binary = root / 'libexec/moonlight'
binary = wrapped_binary if wrapped_binary.is_file() else entrypoint
payload = binary.read_bytes()
assert payload.startswith(b'\x7fELF'), 'Missing Moonlight ELF payload'
assert version.encode() in payload, 'Moonlight version missing from executable'
for diagnostic in (
    b'Vulkan VRR: scheduled FIFO',
    b'Vulkan VRR: absolute present timing unavailable',
    b'Vulkan VRR: timed swapchain unavailable',
):
    assert diagnostic in payload, f'Compiled Vulkan timing diagnostic missing: {diagnostic!r}'
