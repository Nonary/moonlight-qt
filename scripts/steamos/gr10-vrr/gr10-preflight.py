#!/usr/bin/python3 -I
"""Steam Deck GR10 recovery and optional DRM state trace."""
import ctypes as C
import fcntl
import hashlib
import json
import os
import re
import select
import subprocess
import sys
import time
from dataclasses import dataclass
from pathlib import Path

DMI = Path("/sys/class/dmi/id")
DRM = Path("/sys/class/drm")
CONNECTOR = DRM / "card0-DP-1"
DEBUG = Path("/sys/kernel/debug/dri/0")
USB = Path("/sys/bus/usb/devices")
DRM_DEVICE = Path("/dev/dri/card0")
STATE = Path("/run/benq-gr10-vrr")
REQUEST = b"preflight-v2\n"
SETTLE_SECONDS = 0.6
RECOVERY_SECONDS = 27
COOLDOWN_SECONDS = 60


@dataclass(frozen=True)
class Dock:
    path: str
    serial: str
    bus: int
    address: int


@dataclass(frozen=True)
class Display:
    identity: str
    advertises_vrr: bool
    limits: tuple[int, int] | None
    capable: bool | None
    enabled: bool

    def has_vrr(self):
        return self.capable is True and self.limits not in (None, (0, 0))

    def no_vrr(self):
        return self.capable is False and self.limits is not None


def log(message):
    print(f"GR10 DP-1: {message}", file=sys.stderr, flush=True)


def read(path):
    try:
        return path.read_text().strip()
    except OSError:
        return ""


def read_edid():
    try:
        return (CONNECTOR / "edid").read_bytes()
    except OSError:
        return b""


def edid_digest():
    edid = read_edid()
    return hashlib.sha256(edid).hexdigest() if edid else ""


def find_dock():
    devices = [
        path for path in USB.iterdir()
        if read(path / "idVendor") == "04a5" and read(path / "idProduct") == "b103"
    ]
    if len(devices) != 1:
        return None, "ambiguous-dock" if devices else "no-supported-dock"
    dock = devices[0]
    path = re.fullmatch(r"(\d+)-(\d+(?:\.\d+)*)", dock.name)
    if not path:
        return None, "unknown-dock-route"
    # On a Deck, the one external DP path shares the single USB-C receptacle.
    # A controller behind another USB device does not identify that route unless
    # the root-attached hub itself identifies as part of the GR10.
    ports = path[2].split(".")
    if len(ports) > 1:
        hub = USB / f"{path[1]}-{ports[0]}"
        if (len(ports) != 2 or read(dock / "removable") != "fixed"
                or read(hub / "idVendor") != "04a5"
                or not re.search(r"\bGR10\b", read(hub / "product"), re.I)):
            return None, "unknown-dock-route"
    bus = read(dock / "busnum")
    address = read(dock / "devnum")
    if not bus.isdigit() or not address.isdigit() or bus != path[1]:
        return None, "unknown-dock-address"
    return Dock(dock.name, read(dock / "serial"), int(bus), int(address)), ""


def edid_info(edid):
    if (len(edid) < 128 or edid[:8] != bytes.fromhex("00ffffffffffff00")
            or len(edid) != 128 * (edid[126] + 1)
            or any(sum(edid[i:i + 128]) % 256 for i in range(0, len(edid), 128))):
        return None
    # Use identity data that survives a changed EDID extension or mode list.
    descriptors = [edid[i:i + 18] for i in range(54, 126, 18)]
    identity = edid[8:16] + b"".join(
        d for d in descriptors if d[:4] in (b"\0\0\0\xfc", b"\0\0\0\xff")
    )
    advertises_vrr = False
    for i in range(128, len(edid), 128):
        block = edid[i:i + 128]
        if block[0] != 0x02 or not 4 <= block[2] <= 127:
            continue
        pos = 4
        while pos < block[2]:
            tag, size = block[pos] >> 5, block[pos] & 31
            end = pos + 1 + size
            if end > block[2]:
                break
            payload = block[pos + 1:end]
            pos = end
            # CTA-861 HDMI Forum VSDB and HDMI Forum Sink Capability Data Block.
            # Prefix the latter like the VSDB to share the gaming-field offsets.
            if tag == 7 and payload[:1] == b"\x79":
                payload = b"\xd8\x5d\xc4" + payload[3:]
                tag = 3
            if tag != 3:
                continue
            if payload[:3] == b"\xd8\x5d\xc4" and len(payload) >= 10:
                low = payload[8] & 0x3f
                high = ((payload[8] & 0xc0) << 2) | payload[9]
                advertises_vrr |= 0 < low <= 48 and (high == 0 or high >= 100)
            if payload[:3] == b"\x1a\x00\x00" and len(payload) >= 8:
                advertises_vrr |= bool(payload[4] & 1) and 0 < payload[5] < payload[6]
    return hashlib.sha256(identity).hexdigest(), advertises_vrr


def connector_vrr_capable(connector_id):
    # Read the connector capability with libdrm. VRR_ENABLED is a different
    # CRTC property and can legitimately be off before the stream starts.
    if not connector_id.isdigit():
        return None

    class Properties(C.Structure):
        _fields_ = [("count", C.c_uint32), ("ids", C.POINTER(C.c_uint32)),
                    ("values", C.POINTER(C.c_uint64))]

    class Property(C.Structure):
        _fields_ = [("id", C.c_uint32), ("flags", C.c_uint32), ("name", C.c_char * 32)]

    try:
        drm = C.CDLL("libdrm.so.2")
        fd = os.open(DRM_DEVICE, os.O_RDONLY | os.O_CLOEXEC)
    except OSError:
        return None
    try:
        drm.drmModeObjectGetProperties.argtypes = [C.c_int, C.c_uint32, C.c_uint32]
        drm.drmModeObjectGetProperties.restype = C.POINTER(Properties)
        drm.drmModeFreeObjectProperties.argtypes = [C.POINTER(Properties)]
        drm.drmModeGetProperty.argtypes = [C.c_int, C.c_uint32]
        drm.drmModeGetProperty.restype = C.POINTER(Property)
        drm.drmModeFreeProperty.argtypes = [C.POINTER(Property)]
        drm_mode_object_connector = 0xc0c0c0c0
        props = drm.drmModeObjectGetProperties(fd, int(connector_id), drm_mode_object_connector)
        if not props:
            return None
        try:
            for i in range(props.contents.count):
                prop = drm.drmModeGetProperty(fd, props.contents.ids[i])
                if not prop:
                    continue
                try:
                    if prop.contents.name == b"vrr_capable":
                        value = props.contents.values[i]
                        return bool(value) if value in (0, 1) else None
                finally:
                    drm.drmModeFreeProperty(prop)
        finally:
            drm.drmModeFreeObjectProperties(props)
    finally:
        os.close(fd)
    return None


def find_display(require_enabled=True):
    if read(DMI / "sys_vendor") != "Valve" or read(DMI / "product_name") not in ("Jupiter", "Galileo"):
        return None, "unsupported-hardware"
    connected = []
    for connector in DRM.glob("card*-*"):
        if re.fullmatch(r"card\d+-(eDP|LVDS|DSI)-\d+", connector.name):
            continue
        status = read(connector / "status")
        if status not in ("connected", "disconnected"):
            return None, "unknown-connector-status"
        if status == "connected":
            connected.append(connector)
    if connected != [CONNECTOR]:
        return None, "wrong-or-ambiguous-output"
    enabled = read(CONNECTOR / "enabled")
    if enabled not in ("enabled", "disabled"):
        return None, "unknown-output-state"
    if require_enabled and enabled != "enabled":
        return None, "selected-output-disabled"
    edid = edid_info(read_edid())
    if edid is None:
        return None, "unknown-display-identity"
    range_text = read(DEBUG / "DP-1/vrr_range")
    limits = re.fullmatch(r"Min:\s*(\d+)\nMax:\s*(\d+)", range_text)
    values = (int(limits[1]), int(limits[2])) if limits else None
    if values is None or (values != (0, 0) and not 0 < values[0] < values[1]):
        values = None
    capable = connector_vrr_capable(read(CONNECTOR / "connector_id"))
    return Display(*edid, values, capable, enabled == "enabled"), ""


def drm_clients():
    # amdgpu debugfs prints "command pid dev master ...". Comm may contain spaces.
    entries = read(DEBUG / "clients").splitlines()
    result = []
    for line in entries[1:]:
        fields = line.split()
        for index in range(1, len(fields) - 2):
            if fields[index].isdigit() and fields[index + 1] == "0":
                name = " ".join(fields[:index])
                master = fields[index + 2] == "y"
                if master or name in ("kwin_wayland", "gamescope", "moonlight", "tsukuyomi", "modetest"):
                    result.append((name, fields[index], master))
                break
    return sorted(set(result))


def aux_digest():
    # Sample the first two EDID blocks over DP AUX for the optional trace.
    # Discover the adapter dynamically; the connector's "ddc" link is a different bus.
    for adapter in CONNECTOR.glob("i2c-*"):
        if "aux" not in read(adapter / "name").lower():
            continue
        try:
            data = subprocess.check_output(
                ["/usr/bin/i2ctransfer", "-b", "-y", adapter.name[4:],
                 "w1@0x50", "0", "r128", "w1@0x50", "128", "r128"],
                stderr=subprocess.DEVNULL, timeout=1)
        except (OSError, subprocess.SubprocessError):
            return "read-unavailable"
        return hashlib.sha256(data).hexdigest() if len(data) == 256 else "short-read"
    return "no-aux-adapter"


def trace():
    previous = None
    follow_up = None
    while True:
        state = {"vt": read(Path("/sys/class/tty/tty0/active")), "drm_clients": drm_clients(),
                 "connector": read(CONNECTOR / "status"), "enabled": read(CONNECTOR / "enabled"),
                 "edid": edid_digest(), "vrr_range": read(DEBUG / "DP-1/vrr_range")}
        if state != previous:
            event = {"monotonic": time.monotonic(), **state}
            if state["edid"] and find_dock()[0] is not None and find_display()[0] is not None:
                event["aux_edid"] = aux_digest()
                follow_up = time.monotonic() + 2
            else:
                follow_up = None
            print(json.dumps(event), flush=True)
            previous = state
        elif follow_up is not None and time.monotonic() >= follow_up:
            print(json.dumps({"monotonic": time.monotonic(), **state,
                              "aux_edid": aux_digest(), "sample": "settled"}), flush=True)
            follow_up = None
        time.sleep(0.25 if state["edid"] else 1.0)


def ethernet_default():
    data = subprocess.check_output(["/usr/bin/ip", "-j", "route", "show", "default"], timeout=3)
    routes = sorted(json.loads(data), key=lambda r: r.get("metric", 0))
    if routes:
        iface = routes[0].get("dev", "")
        if iface and "/usb" in str((Path("/sys/class/net") / iface / "device").resolve()):
            return iface
    return ""


def restart_controller(dock, display, cancelled):
    # VIA's chip reset, as implemented in fwupd/plugins/vli/fu-vli-pd-device.c.
    usb = C.CDLL("libusb-1.0.so.0")
    usb.libusb_init.argtypes = [C.POINTER(C.c_void_p)]
    usb.libusb_open_device_with_vid_pid.argtypes = [C.c_void_p, C.c_uint16, C.c_uint16]
    usb.libusb_open_device_with_vid_pid.restype = C.c_void_p
    usb.libusb_control_transfer.argtypes = [
        C.c_void_p, C.c_uint8, C.c_uint8, C.c_uint16, C.c_uint16,
        C.c_void_p, C.c_uint16, C.c_uint,
    ]
    usb.libusb_get_device.argtypes = [C.c_void_p]
    usb.libusb_get_device.restype = C.c_void_p
    for get_usb_number in (usb.libusb_get_bus_number, usb.libusb_get_device_address):
        get_usb_number.argtypes = [C.c_void_p]
        get_usb_number.restype = C.c_uint8
    usb.libusb_close.argtypes = [C.c_void_p]
    usb.libusb_exit.argtypes = [C.c_void_p]
    context = C.c_void_p()
    if usb.libusb_init(C.byref(context)):
        raise RuntimeError("Could not initialize libusb.")
    handle = None
    try:
        handle = usb.libusb_open_device_with_vid_pid(context, 0x04A5, 0xB103)
        if not handle:
            raise RuntimeError("Could not open the GR10 PD controller.")
        device = usb.libusb_get_device(handle)
        if (usb.libusb_get_bus_number(device), usb.libusb_get_device_address(device)) != (dock.bus, dock.address):
            raise RuntimeError("GR10 USB address changed before reset.")

        def read_identity(request, value, length):
            data = (C.c_ubyte * length)()
            count = usb.libusb_control_transfer(handle, 0xC0, request, value, 0, data, length, 1000)
            if count != length:
                raise RuntimeError("Could not verify the PD controller identity.")
            return bytes(data)

        firmware = read_identity(0xE2, 1, 4)
        project = read_identity(0xE0, 0x1801, 1)[0]
        runtime = read_identity(0xE0, 0xF701, 1)[0] & 0x80
        if firmware[0] != 0x0C or project & 0xF0 != 0xA0 or not runtime:
            raise RuntimeError("Expected a VIA VL105 running its normal firmware.")
        current_display, _ = find_display()
        if (cancelled() or find_dock()[0] != dock or current_display != display):
            return None
        log("Restarting the verified GR10 controller")
        # The device can disappear before acknowledging. Verify the replug below.
        return usb.libusb_control_transfer(handle, 0x40, 0xB0, 0, 0, None, 0, 1000)
    finally:
        if handle:
            usb.libusb_close(handle)
        usb.libusb_exit(context)



def state_file():
    return STATE / "attempt.json"


def load_state():
    try:
        state = json.loads(state_file().read_text())
        if not isinstance(state, dict) or "attachment" not in state or "address" not in state:
            raise ValueError("Invalid GR10 recovery state")
        return state
    except FileNotFoundError:
        return {}


def save_state(state):
    pending = STATE / "attempt.tmp"
    pending.write_text(json.dumps(state))
    pending.replace(state_file())


def settled(seconds, cancelled):
    deadline = time.monotonic() + seconds
    while not cancelled():
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            return True
        time.sleep(min(remaining, 0.1))
    return False


def attachment_key(dock, display):
    return [dock.path, dock.serial, display.identity]


def recover(cancelled, initial_dock, initial_display, state):
    if not settled(SETTLE_SECONDS, cancelled):
        return "skipped cancelled"
    dock, dock_reason = find_dock()
    display, display_reason = find_display()
    if dock != initial_dock or display is None or display.identity != initial_display.identity:
        return f"skipped {dock_reason or display_reason or 'attachment-changed'}"
    if display.has_vrr():
        state.update(attempted=False, capable=True, resetting=False)
        save_state(state)
        return f"healthy {display.limits[0]}-{display.limits[1]}Hz"
    if not display.no_vrr() or (not display.advertises_vrr and not state.get("capable")):
        return "skipped capability-changed"

    interface = ethernet_default()
    if cancelled():
        return "skipped cancelled"
    last_attempt = state.get("last_attempt")
    state.update(attempted=True, last_attempt=time.monotonic(), resetting=True)
    save_state(state)
    log("connector lost its VRR range; attempting one reset")
    transfer = restart_controller(dock, display, cancelled)
    if transfer is None:
        state.update(attempted=False, resetting=False, last_attempt=last_attempt)
        save_state(state)
        return "skipped cancelled" if cancelled() else "skipped attachment-changed"
    log(f"controller reset request returned {transfer}; waiting for re-enumeration")

    deadline = time.monotonic() + RECOVERY_SECONDS
    reprobed = False
    saw_departure = False
    observed_replug = False
    restored = None
    while time.monotonic() < deadline and settled(0.5, cancelled):
        restored = None
        current, _ = find_dock()
        if current is None:
            saw_departure = True
            continue
        if (current.path, current.serial) != (dock.path, dock.serial):
            return "failed dock-changed"
        if current.address == dock.address:
            continue
        if not observed_replug:
            observed_replug = True
            state.update(address=current.address, resetting=False)
            save_state(state)
        elif current.address != state["address"]:
            return "failed dock-changed"
        display, _ = find_display(require_enabled=False)
        if display is None:
            continue
        if display.identity != initial_display.identity:
            return "failed display-changed"
        if not display.enabled or not display.has_vrr():
            if not reprobed:
                try:
                    (DEBUG / "DP-1/trigger_hotplug").write_text("1\n")
                except OSError as error:
                    log(f"hotplug reprobe unavailable: {error}")
                reprobed = True
            continue
        restored = f"{display.limits[0]}-{display.limits[1]}Hz"
        if not interface or ethernet_default() == interface:
            state.update(attempted=False, capable=True, resetting=False)
            save_state(state)
            return f"restored {restored} network-ready"
    if cancelled():
        return "skipped cancelled"
    if restored:
        state.update(attempted=False, capable=True, resetting=False)
        save_state(state)
        return f"restored {restored} network-unavailable"
    if not saw_departure and not observed_replug:
        state.update(resetting=False)
        save_state(state)
    return "failed range-unavailable" if observed_replug else "failed dock-did-not-reenumerate"


def preflight(cancelled):
    with (STATE / "recovery.lock").open("a+") as lock:
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            return "skipped recovery-in-progress"
        if cancelled():
            return "skipped cancelled"
        dock, reason = find_dock()
        if dock is None:
            return f"skipped {reason}"
        display, reason = find_display()
        if display is None:
            return f"skipped {reason}"

        state = load_state()
        key = attachment_key(dock, display)
        if state.get("attachment") != key:
            state = {"attachment": key, "address": dock.address, "last_attempt": state.get("last_attempt")}
        elif state["address"] != dock.address:
            # A delayed replug from our own reset is still the same episode.
            if not state.get("resetting"):
                state["attempted"] = False
            state.update(address=dock.address, resetting=False)
            save_state(state)

        if display.has_vrr():
            state.update(attempted=False, capable=True, resetting=False)
            save_state(state)
            return f"healthy {display.limits[0]}-{display.limits[1]}Hz"
        if display.capable is None:
            return "skipped connector-vrr-capability-unavailable"
        if not display.no_vrr():
            return "skipped connector-vrr-range-unavailable"
        if not display.advertises_vrr and not state.get("capable"):
            return "skipped no-evidence-of-vrr-capable-display"
        if state.get("attempted"):
            return "skipped already-attempted"
        last = state.get("last_attempt")
        if last is not None and time.monotonic() - last < COOLDOWN_SECONDS:
            return "skipped cooldown"
        return recover(cancelled, dock, display, state)


def run_preflight(cancelled):
    try:
        result = preflight(cancelled)
    except (OSError, RuntimeError, ValueError, subprocess.SubprocessError) as error:
        log(f"preflight error: {error}")
        result = "failed preflight-error"
    log(result)
    return result


if __name__ == "__main__":
    if sys.argv[1:] == ["trace"]:
        trace()
    elif sys.argv[1:] == ["manual"] and os.geteuid() == 0:
        print(run_preflight(lambda: False), flush=True)
    elif sys.argv[1:] == ["preflight"] and sys.stdin.buffer.readline(len(REQUEST) + 1) == REQUEST:
        poll = select.poll()
        poll.register(sys.stdin, select.POLLHUP | select.POLLERR)
        print(run_preflight(lambda: bool(poll.poll(0))), flush=True)
    else:
        sys.exit(2)
