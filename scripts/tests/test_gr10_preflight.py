import importlib.util
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch


SCRIPT = Path(__file__).resolve().parents[1] / "steamos/gr10-vrr/gr10-preflight.py"
SPEC = importlib.util.spec_from_file_location("gr10_preflight", SCRIPT)
gr10 = importlib.util.module_from_spec(SPEC)
sys.modules[SPEC.name] = gr10
SPEC.loader.exec_module(gr10)


def edid(model, vrr=None, freesync=False):
    base = bytearray(128)
    base[:8] = bytes.fromhex("00ffffffffffff00")
    base[8:16] = bytes.fromhex("1e6d") + model.to_bytes(2, "little") + bytes.fromhex("12345678")
    base[126] = int(vrr is not None)
    base[127] = -sum(base) % 256
    if vrr is None:
        return bytes(base)
    low, high = vrr
    if freesync:
        payload = bytes.fromhex("1a00000101") + bytes([low, high, 0])
    else:
        payload = bytes.fromhex("d85dc40100000000") + bytes([low | (high >> 8) << 6, high & 255])
    extension = bytearray(128)
    extension[:4] = bytes([2, 3, 5 + len(payload), 0])
    extension[4] = 0x60 | len(payload)
    extension[5:5 + len(payload)] = payload
    extension[127] = -sum(extension) % 256
    return bytes(base + extension)


class Clock:
    def __init__(self):
        self.now = 500.0

    def monotonic(self):
        return self.now

    def sleep(self, seconds):
        self.now += seconds


class RecoveryTests(unittest.TestCase):
    def setUp(self):
        root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.dmi = root / "dmi"
        self.usb = root / "usb"
        self.drm = root / "drm"
        self.connector = self.drm / "card0-DP-1"
        self.debug = root / "debug"
        self.state = root / "state"
        self.clock = Clock()
        for path in (self.usb, self.state):
            path.mkdir()
        self.enterContext(patch.multiple(
            gr10, DMI=self.dmi, USB=self.usb, DRM=self.drm, CONNECTOR=self.connector,
            DEBUG=self.debug, STATE=self.state,
            time=SimpleNamespace(monotonic=self.clock.monotonic, sleep=self.clock.sleep),
        ))
        self.capability = self.enterContext(patch.object(gr10, "connector_vrr_capable", return_value=True))
        self.reset = self.enterContext(patch.object(gr10, "restart_controller", return_value=-4))
        self.routes = self.enterContext(patch.object(gr10, "ethernet_default", return_value=""))
        self.enterContext(patch.object(gr10, "log"))
        self.put(self.dmi, "sys_vendor", "Valve")
        self.put(self.dmi, "product_name", "Galileo")
        self.put(self.drm / "card0-eDP-1", "status", "connected")
        self.put(self.connector, "status", "connected")
        self.put(self.connector, "enabled", "enabled")
        self.put(self.connector, "connector_id", "154")
        self.attach("1-1", 2)
        self.set_range(40, 120)
        self.set_display(37, (40, 120))

    def put(self, directory, name, value):
        directory.mkdir(parents=True, exist_ok=True)
        if isinstance(value, bytes):
            (directory / name).write_bytes(value)
        else:
            (directory / name).write_text(value + "\n")

    def attach(self, path, address):
        device = self.usb / path
        self.put(device, "idVendor", "04a5")
        self.put(device, "idProduct", "b103")
        self.put(device, "busnum", path.split("-")[0])
        self.put(device, "devnum", str(address))

    def set_display(self, model, vrr=None, freesync=False):
        self.put(self.connector, "edid", edid(model, vrr, freesync))

    def set_range(self, low, high, capable=True):
        self.capability.return_value = capable
        self.put(self.debug / "DP-1", "vrr_range", f"Min: {low}\nMax: {high}")

    def run_check(self, cancelled=lambda: False):
        return gr10.run_preflight(cancelled)

    def test_multiple_healthy_displays_and_ranges(self):
        for model, limits in ((37, (40, 120)), (96, (48, 144)), (11, (50, 165))):
            with self.subTest(model=model):
                self.set_display(model)
                self.set_range(*limits)
                self.assertEqual(self.run_check(), f"healthy {limits[0]}-{limits[1]}Hz")
        self.reset.assert_not_called()

    def test_first_launch_with_advertised_vrr_and_verified_loss(self):
        for model, limits, freesync in ((37, (40, 120), False), (96, (48, 360), False), (11, (50, 165), True)):
            with self.subTest(model=model):
                self.set_display(model, limits, freesync)
                self.set_range(0, 0, capable=False)
                self.assertEqual(self.run_check(), "failed dock-did-not-reenumerate")
                self.clock.sleep(gr10.COOLDOWN_SECONDS)
        self.assertEqual(self.reset.call_count, 3)

    def test_previously_healthy_edid_can_lose_its_vrr_block(self):
        self.assertEqual(self.run_check(), "healthy 40-120Hz")
        self.set_display(37)
        self.set_range(0, 0, capable=False)
        self.assertEqual(self.run_check(), "failed dock-did-not-reenumerate")
        self.reset.assert_called_once()

    def test_unknown_fixed_and_conflicting_states_do_not_reset(self):
        self.capability.return_value = None
        self.assertEqual(self.run_check(), "skipped connector-vrr-capability-unavailable")
        self.set_range(0, 0, capable=True)
        self.assertEqual(self.run_check(), "skipped connector-vrr-range-unavailable")
        self.capability.return_value = False
        (self.debug / "DP-1/vrr_range").unlink()
        self.assertEqual(self.run_check(), "skipped connector-vrr-range-unavailable")
        self.set_range(0, 0, capable=False)
        self.set_display(37)
        self.assertEqual(self.run_check(), "skipped no-evidence-of-vrr-capable-display")
        self.put(self.connector, "edid", b"invalid")
        self.assertEqual(self.run_check(), "skipped unknown-display-identity")
        self.reset.assert_not_called()

    def test_wrong_ambiguous_disabled_and_disconnected_output(self):
        self.put(self.drm / "card0-HDMI-A-1", "status", "connected")
        self.assertEqual(self.run_check(), "skipped wrong-or-ambiguous-output")
        self.put(self.drm / "card0-HDMI-A-1", "status", "disconnected")
        self.put(self.connector, "enabled", "disabled")
        self.assertEqual(self.run_check(), "skipped selected-output-disabled")
        self.put(self.connector, "status", "disconnected")
        self.assertEqual(self.run_check(), "skipped wrong-or-ambiguous-output")
        self.reset.assert_not_called()

    def test_other_device_multiple_docks_and_indirect_attachment(self):
        self.put(self.usb / "1-1", "idProduct", "b104")
        self.assertEqual(self.run_check(), "skipped no-supported-dock")
        self.attach("1-1.2", 3)
        self.assertEqual(self.run_check(), "skipped unknown-dock-route")
        self.attach("1-2", 4)
        self.assertEqual(self.run_check(), "skipped ambiguous-dock")
        self.reset.assert_not_called()

    def test_controller_on_fixed_port_of_recognized_gr10_hub(self):
        root = self.usb / "1-1"
        self.put(root, "idProduct", "0101")
        self.put(root, "product", "BenQ GR10")
        self.attach("1-1.2", 3)
        self.assertEqual(self.run_check(), "skipped unknown-dock-route")
        self.put(self.usb / "1-1.2", "removable", "fixed")
        self.assertEqual(self.run_check(), "healthy 40-120Hz")
        self.reset.assert_not_called()

    def test_non_deck_is_skipped(self):
        self.put(self.dmi, "product_name", "Other hardware")
        self.assertEqual(self.run_check(), "skipped unsupported-hardware")
        self.reset.assert_not_called()

    def test_range_and_wired_route_must_return_to_same_attachment(self):
        self.set_range(0, 0, capable=False)
        self.routes.side_effect = ["enp1", "", "enp1"]

        def reconnect(*_):
            self.attach("1-1", 3)
            self.set_range(48, 144)
            return -4

        self.reset.side_effect = reconnect
        self.assertEqual(self.run_check(), "restored 48-144Hz network-ready")
        self.assertEqual(self.routes.call_count, 3)
        self.assertFalse(gr10.load_state()["attempted"])

    def test_reprobe_targets_same_display_after_reenumeration(self):
        self.set_range(0, 0, capable=False)
        hotplug = self.debug / "DP-1/trigger_hotplug"

        def reconnect(*_):
            self.attach("1-1", 3)
            self.put(self.connector, "enabled", "disabled")
            return -4

        def settle(_seconds, _cancelled):
            self.clock.sleep(0.5)
            if hotplug.exists():
                self.put(self.connector, "enabled", "enabled")
                self.set_range(48, 144)
            return True

        self.reset.side_effect = reconnect
        with patch.object(gr10, "settled", side_effect=settle):
            self.assertEqual(self.run_check(), "restored 48-144Hz network-ready")
        self.assertEqual(hotplug.read_text(), "1\n")

    def test_restore_without_network_is_reported(self):
        self.set_range(0, 0, capable=False)
        self.routes.side_effect = lambda: "enp1" if self.reset.call_count == 0 else ""

        def reconnect(*_):
            self.attach("1-1", 3)
            self.set_range(48, 120)
            return -4

        self.reset.side_effect = reconnect
        self.assertEqual(self.run_check(), "restored 48-120Hz network-unavailable")
        self.assertFalse(gr10.load_state()["attempted"])

    def test_reconnect_to_different_display_cannot_verify_recovery(self):
        self.set_range(0, 0, capable=False)

        def reconnect(*_):
            self.attach("1-1", 3)
            self.set_display(96, (48, 144))
            self.set_range(48, 144)
            return -4

        self.reset.side_effect = reconnect
        self.assertEqual(self.run_check(), "failed display-changed")
        self.assertTrue(gr10.load_state()["attempted"])

    def test_failed_reset_is_not_repeated_after_reenumeration_or_cooldown(self):
        self.set_range(0, 0, capable=False)

        def reconnect(*_):
            self.attach("1-1", 3)
            return -4

        self.reset.side_effect = reconnect
        self.assertEqual(self.run_check(), "failed range-unavailable")
        self.clock.sleep(gr10.COOLDOWN_SECONDS)
        self.assertEqual(self.run_check(), "skipped already-attempted")
        self.reset.assert_called_once()
        self.attach("1-1", 4)
        self.assertEqual(self.run_check(), "failed range-unavailable")
        self.assertEqual(self.reset.call_count, 2)

    def test_verified_recovery_clears_episode_but_honors_cooldown(self):
        self.set_range(0, 0, capable=False)
        self.assertEqual(self.run_check(), "failed dock-did-not-reenumerate")
        self.set_range(40, 120)
        self.assertEqual(self.run_check(), "healthy 40-120Hz")
        self.set_range(0, 0, capable=False)
        self.assertEqual(self.run_check(), "skipped cooldown")
        self.clock.sleep(gr10.COOLDOWN_SECONDS)
        self.assertEqual(self.run_check(), "failed dock-did-not-reenumerate")
        self.assertEqual(self.reset.call_count, 2)

    def test_cancel_before_reset_and_after_transfer(self):
        self.set_range(0, 0, capable=False)
        self.assertEqual(self.run_check(lambda: self.clock.now > 500), "skipped cancelled")
        self.reset.assert_not_called()
        self.assertEqual(self.run_check(lambda: self.reset.call_count > 0), "skipped cancelled")
        self.assertEqual(self.run_check(), "skipped already-attempted")
        self.reset.assert_called_once()

    def test_missing_helper_state_leaves_presentation_to_moonlight(self):
        self.state.rmdir()
        self.assertEqual(self.run_check(), "failed preflight-error")
        self.reset.assert_not_called()

    def test_helper_error_is_bounded_and_not_retried(self):
        self.set_range(0, 0, capable=False)
        self.reset.side_effect = RuntimeError("controller verification failed")
        self.assertEqual(self.run_check(), "failed preflight-error")
        self.assertEqual(self.run_check(), "skipped already-attempted")


class ProtocolTests(unittest.TestCase):
    def test_old_helper_socket_cannot_be_mistaken_for_current(self):
        source = SCRIPT.parents[3]
        socket = SCRIPT.with_name("benq-gr10-vrr.socket").read_text()
        app = (source / "app/backend/systemproperties.h").read_text()
        self.assertIn("/run/benq-gr10-vrr/preflight-v2.sock", socket)
        self.assertIn("/run/benq-gr10-vrr/preflight-v2.sock", app)

    def test_legacy_requests_and_caller_controlled_paths_are_rejected(self):
        for request in (b"preflight DP-1\n", b"preflight-v2 /dev/sda\n"):
            result = subprocess.run([sys.executable, "-I", SCRIPT, "preflight"],
                                    input=request, capture_output=True, timeout=5)
            self.assertEqual(result.returncode, 2)
            self.assertEqual(result.stdout, b"")


if __name__ == "__main__":
    unittest.main()
