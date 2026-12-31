"""Exercise the Flatpak Gamescope launcher with a staged app and fake host libraries."""

import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


PACKAGING = Path(__file__).resolve().parents[2] / 'packaging/flatpak'
LOADER = Path('/lib64/ld-linux-x86-64.so.2')
LAYER = 'libVkLayer_FROG_gamescope_wsi_x86_64.so'
MANIFEST = 'VkLayer_FROG_gamescope_wsi.x86_64.json'
NEGOTIATE = 'int vkNegotiateLoaderLayerInterfaceVersion(void)'

FAKE_MOONLIGHT = """#!/usr/bin/env python3
import json
import os
import sys

print(json.dumps([sys.argv[1:], os.getenv('VK_ADD_IMPLICIT_LAYER_PATH'),
                  os.getenv('VK_IMPLICIT_LAYER_PATH'), os.getenv('LD_PRELOAD'),
                  os.getenv('MOONLIGHT_FLATPAK_SAVED_PRELOAD')]))
"""


@unittest.skipUnless(LOADER.is_file() and shutil.which('cc'), 'requires x86_64 glibc and cc')
class FlatpakGamescopeWsiTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.app = self.root / 'app'
        self.host = self.root / 'host'
        self.app.joinpath('bin').mkdir(parents=True)
        self.host.mkdir()
        self.os_release = self.host / 'os-release'
        self.os_release.write_text('ID=fedora\nVERSION_ID=45\n')
        moonlight = self.app / 'bin/moonlight'
        moonlight.write_text(FAKE_MOONLIGHT)
        moonlight.chmod(0o755)

        sources = self.root / 'sources'
        shutil.copytree(PACKAGING, sources)
        for name in ('moonlight-gamescope-launcher.sh', 'probe-gamescope-wsi.c'):
            path = sources / name
            source = path.read_text().replace('/app/', f'{self.app}/')
            source = source.replace('/var/run/host/', f'{self.host}/')
            path.write_text(source.replace('/run/host/', f'{self.host}/'))

        manifest = json.loads((sources / 'com.moonlight_stream.Moonlight.json').read_text())
        module = next(module for module in manifest['modules'] if module['name'] == 'gamescope-wsi')
        for command in module['build-commands']:
            if command.startswith('c++ '):  # The Steam overlay probe is unrelated to launch.
                continue
            subprocess.run(['/bin/sh', '-ec', command.replace('/app/', f'{self.app}/')],
                           cwd=sources, env={'PATH': os.defpath}, check=True)

    def shared_library(self, libdir, name, source):
        path = self.host / 'usr' / libdir / name
        path.parent.mkdir(parents=True, exist_ok=True)
        subprocess.run(['cc', '-shared', '-fPIC', '-x', 'c', '-o', str(path), '-'],
                       input=source, text=True, check=True)
        return str(path)

    def add_layer(self, libdir, needs_preload=False):
        source = f'{NEGOTIATE} {{ return 0; }}'
        if needs_preload:
            source = 'extern int test_dependency(void);\n' + NEGOTIATE
            source += ' { return test_dependency(); }'
        return self.shared_library(libdir, LAYER, source)

    def launch(self, **overrides):
        env = dict(PATH=os.defpath, ENABLE_GAMESCOPE_WSI='1',
                   VK_ADD_IMPLICIT_LAYER_PATH='/existing', **overrides)
        result = subprocess.run([self.app / 'bin/moonlight', '--', 'two words'],
                                env=env, text=True, capture_output=True, check=True)
        args, added, override, preload, saved = json.loads(result.stdout)
        self.assertEqual(args, ['--', 'two words'])
        self.assertEqual(override, overrides.get('VK_IMPLICIT_LAYER_PATH'))
        return added, preload, saved

    def assert_selected(self, launch, directory, host_library, preload=None, saved=None):
        path = self.app / directory
        self.assertEqual(launch, (f'{path}:/existing', preload, saved))
        layer = json.loads((path / MANIFEST).read_text())['layer']
        self.assertEqual(layer['name'], 'VK_LAYER_FROG_gamescope_wsi_x86_64')
        self.assertEqual(layer['library_path'], f'{host_library}/{LAYER}')
        self.assertEqual(layer['enable_environment'], {'ENABLE_GAMESCOPE_WSI': '1'})
        self.assertEqual(layer['disable_environment'], {'DISABLE_GAMESCOPE_WSI': '1'})

    def test_fedora_lib64_loads_without_host_cxx(self):
        self.add_layer('lib64')
        self.assert_selected(self.launch(), 'share/moonlight/gamescope-wsi/lib64',
                             '/run/host/usr/lib64')

    def test_fedora_lib64_retries_with_matching_host_cxx(self):
        self.add_layer('lib64', needs_preload=True)
        cxx = self.shared_library('lib64', 'libstdc++.so.6',
                                  'int test_dependency(void) { return 0; }')
        self.assert_selected(self.launch(), 'share/moonlight/gamescope-wsi/lib64',
                             '/run/host/usr/lib64', preload=cxx, saved='')

    def test_steamos_310_prefers_lib_when_both_layouts_work(self):
        self.os_release.write_text('ID=steamos\nVERSION_ID="3.10.1"\n')
        self.add_layer('lib')
        self.add_layer('lib64')
        self.assert_selected(self.launch(), 'share/vulkan/implicit_layer.d',
                             '/var/run/host/usr/lib')

    def test_steamos_310_preload_preserves_inherited_value(self):
        self.os_release.write_text('ID=steamos\nVERSION_ID=3.10.2\n')
        self.add_layer('lib', needs_preload=True)
        cxx = self.shared_library('lib', 'libstdc++.so.6',
                                  'int test_dependency(void) { return 0; }')
        inherited = self.shared_library('lib', 'existing.so', 'int sentinel;')
        self.assert_selected(self.launch(LD_PRELOAD=inherited), 'share/vulkan/implicit_layer.d',
                             '/var/run/host/usr/lib', preload=f'{cxx}:{inherited}',
                             saved=f'x{inherited}')

    def test_missing_host_layer_preserves_normal_search(self):
        self.assertEqual(self.launch(), ('/existing', None, None))

    def test_unloadable_layer_preserves_normal_search(self):
        self.add_layer('lib64', needs_preload=True)
        self.assertEqual(self.launch(), ('/existing', None, None))
        self.shared_library('lib64', 'libstdc++.so.6', 'int unrelated;')
        self.assertEqual(self.launch(), ('/existing', None, None))

    def test_missing_negotiation_symbol_preserves_normal_search(self):
        self.shared_library('lib64', LAYER, 'int unrelated;')
        self.assertEqual(self.launch(), ('/existing', None, None))

    def test_explicit_search_override_wins(self):
        self.add_layer('lib64', needs_preload=True)
        self.shared_library('lib64', 'libstdc++.so.6',
                            'int test_dependency(void) { return 0; }')
        inherited = self.shared_library('lib64', 'existing.so', 'int sentinel;')
        for path in ('/custom', ''):
            with self.subTest(path=path):
                self.assertEqual(self.launch(VK_IMPLICIT_LAYER_PATH=path, LD_PRELOAD=inherited),
                                 ('/existing', inherited, None))

    def test_disabled_wsi_does_not_select_lib64(self):
        self.add_layer('lib64', needs_preload=True)
        self.shared_library('lib64', 'libstdc++.so.6',
                            'int test_dependency(void) { return 0; }')
        for value in ('1', '', '0'):
            with self.subTest(value=value):
                self.assertEqual(self.launch(DISABLE_GAMESCOPE_WSI=value),
                                 ('/existing', None, None))

    def test_other_steamos_release_preserves_normal_lib_search(self):
        self.os_release.write_text('ID=steamos\nVERSION_ID=3.9.1\n')
        self.add_layer('lib')
        self.assertEqual(self.launch(), ('/existing', None, None))

        (self.host / 'usr/lib64').symlink_to('lib', target_is_directory=True)
        self.shared_library('lib', 'libstdc++.so.6',
                            'int test_dependency(void) { return 0; }')
        for needs_preload in (False, True):
            with self.subTest(needs_preload=needs_preload):
                self.add_layer('lib', needs_preload=needs_preload)
                self.assertEqual(self.launch(), ('/existing', None, None))
