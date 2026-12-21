# Steam Deck built-in gyro, accelerometer, back grips, trackpads and haptics

With **Settings → Controllers → "Steam Deck: send the built-in gyro and accelerometer"** on
(`steamdeckmotion`, `--[no-]steam-deck-motion`; off by default), Moonlight adds the Deck's own
IMU to the controller Steam Input gives it in Gaming Mode. The host sees one controller:
buttons, sticks and triggers from Steam's virtual pad, exactly as the Steam Input layout maps
them, plus the Deck's gyro and accelerometer.

**"Steam Deck: send the back grips, trackpads and stick touch"** (`steamdeckextras`,
`--[no-]steam-deck-extras`; off by default) adds the rest of what Steam's pad leaves out, the
same way: see [Back grips, trackpads and stick touch](#back-grips-trackpads-and-stick-touch).
The two options are independent. With the extras, **"Steam Deck: trackpad haptics from the
host"** plays Steam's haptics on the Deck's trackpads: see [Trackpad haptics](#trackpad-haptics).

Code: `app/streaming/input/steamdeck/` (SDL-free core, SDL hidapi device and reader thread).
Tests: `tests/steamdeckmotion/`.

## Why it is needed

Steam gives apps it launches a virtual gamepad for the Deck's controls (SDL hides the real
controller behind `SDL_GAMECONTROLLER_IGNORE_DEVICES`). The virtual pad has no motion sensors,
so Moonlight had nothing to forward. Reading the real controller instead would take its
buttons away from Steam Input: the overlay would no longer block game input, layout remaps
would stop applying, and the Steam and Quick Access buttons would reach the host.

So this reads **only the IMU** from the real controller (28de:1205, HID interface 2, the same
hidraw node Steam reads; both readers get every report) and attaches it to Steam's pad.

Steam switches the IMU off whenever the active layout does not use the gyro, and when its menu
or overlay opens or closes. The Steam Input layout can keep it on (below). As a fallback, with
**"Steam Deck: switch the gyro back on when Steam turns it off"** (`steamdeckkeepimuon`,
`--[no-]steam-deck-keep-imu-on`; off by default) on and while the host wants motion, Moonlight
re-sends the firmware's IMU setting once a second, at once when the reports show it switched
off, and every quarter second while it stays off:
`00 87 03 30 18 00` (report ID 0, `ID_SET_SETTINGS_VALUES`, one triple:
`SETTING_IMU_MODE` = `SEND_RAW_ACCEL | SEND_RAW_GYRO`). Dolphin's Steam Deck backend and
SteamDeckGyroDSU send the same thing. When the host stops asking for motion, Moonlight stops
sending it and leaves the IMU to Steam.

## Which pad gets the motion

SDL reads Steam's virtual gamepad info (`SteamVirtualGamepadInfo`, which the Flatpak mounts)
and reports the real controller's VID/PID for each virtual pad. Steam's pad for the Deck
therefore shows as `28de:1205` with no sensors, and that pad gets the motion. If SDL has no
virtual pad info, a plain Steam virtual pad (`28de:11ff`) is used only when it is the only one.

The pad is announced with gyro and accelerometer capabilities and as `LI_CTYPE_STEAM` (a Valve
controller with an Xbox layout). Steam presents its virtual pads as Xbox controllers, and
Sunshine-family hosts turn an Xbox-type pad into an Xbox 360 controller before they look at
motion, which would drop it. With the Steam type, `gamepad = auto` picks a DualShock 4
(ViGEmBus) or a DualSense (Vibepollo's driver) because the pad has motion. Games then show
PlayStation prompts, which is why the option is off by default. An explicit host choice
(`ds4`, `vhf_ds5`, `vhf_switch`) is honoured as usual. `x360` drops motion.

The motion goes out under the pad's controller number at the rate the host asks for
(`ConnListenerSetMotionEventState`, decimated from the Deck's 250 Hz), in SDL's gamepad axes
and units: the same values a raw Deck pad through SDL's own Steam Deck driver would produce.

In single-controller mode every pad is player 1. If a pad with a gyro of its own (a DualSense,
say) is also player 1, that pad keeps the motion and the Deck's is not sent, so two motion
sources never mix.

## Back grips, trackpads and stick touch

With the extras option on, the same reader also takes from each state report what Steam's
virtual pad does not carry, and sends it with the flags the Steam Controller (2026) driver uses
(`docs/steam_controller.md`), so a host treats it the same way:

| Deck | Sent as |
|---|---|
| R4, L4, R5, L5 | `PADDLE1`..`PADDLE4` (Xbox Elite order: upper right, upper left, lower right, lower left) |
| Left / right pad click | `LEFT_PAD_CLICK_FLAG` / `RIGHT_PAD_CLICK_FLAG`, plus `TOUCHPAD_FLAG` |
| L2 / R2 pulled fully (the firmware's digital trigger bits) | `LEFT_TRIGGER_CLICK_FLAG` / `RIGHT_TRIGGER_CLICK_FLAG` |
| Left / right stick touched (capacitive) | `LEFT_STICK_TOUCH_FLAG` / `RIGHT_STICK_TOUCH_FLAG` |
| Left / right trackpad touch, position, pressure | touchpad 0, finger 0 in the left half / finger 1 in the right half ("split pads") |

The pad is announced with `LI_CCAP_TOUCHPAD | LI_CCAP_STICK_TOUCH | LI_CCAP_SC26_BUTTONS` and
these button flags. A Vibepollo host with its virtual gamepad driver (VHF) then emulates a
**Steam Controller**: two trackpads, back grips, stick touch and, with the motion option, the
gyro, all of which Steam on the host can map. Other Sunshine-family hosts create a DualShock 4
for a pad with a touchpad: both trackpads land on its touchpad halves and the grips are dropped.

The extras are merged into the state Moonlight sends for Steam's pad: every state Moonlight sends
for it carries the grips and clicks currently held, and a grip pressed on its own re-sends the
pad's last state with the grip added, so the host always sees one consistent controller. Both
happen under one lock, in order.

**Set the Deck's Steam Input layout for Moonlight to leave the back grips and both trackpads
unbound.** Otherwise Steam acts on them as well (the default layout makes the right trackpad a
mouse), and the host gets them twice. The Steam and Quick Access buttons are never sent from the
raw controller.

## Trackpad haptics

With the extras on, **"Steam Deck: trackpad haptics from the host"** (`steamdeckhaptics`,
`--[no-]steam-deck-haptics`; off by default) also announces `LI_CCAP_STEAM_HAPTIC`. A Vibepollo
host then relays the haptic output reports Steam on the host sends to the virtual Steam
Controller (0x80 rumble, 0x81 pulse, 0x82 tick/click command, 0x83 LFO tone, 0x84 log sweep,
0x85 script; see `docs/steam_controller.md`), and Moonlight plays them on the Deck's trackpad
actuators. Without it, Vibepollo turns those reports into plain rumble (at least 50 ms per
pulse), which Steam on the Deck plays as short buzzes.

Each report is translated to the Deck-era feature report for the same effect (SDL's
`controller_structs.h`, framed like the IMU setting):

| From the host | To the Deck |
|---|---|
| 0x80 rumble | `0xEB` `ID_TRIGGER_RUMBLE_CMD` (same fields, speeds before gains) |
| 0x81 pulse | `0x8F` `ID_TRIGGER_HAPTIC_PULSE` (on → duration, off → interval, repeat → count) |
| 0x82 command | `0xEA` `ID_TRIGGER_HAPTIC_CMD` (off, tick, click, ... with its gain) |
| 0x83 / 0x84 / 0x85 | `0xEA` tone / log sweep / script |

Both number the sides alike: pulses 0 = right, 1 = left; commands 0 = left, 1 = right; 2 = both
(felt on a Deck OLED; SDL's header comment for `MsgTriggerHaptic` says otherwise and is wrong
for the Deck). The side byte passes through. Durations are clamped so a long effect never
becomes the Deck's "forever".

The relay callback only queues (at most 32 writes; a newer rumble replaces a queued one, and a
stop always gets in). The reader thread writes between two reads, so only it touches the device
and a haptic waits at most one report (4 ms). When the pad goes away or the stream ends, queued
effects are dropped and both pads and the rumble are silenced. With this option the host sends
game rumble as 0x80 reports too, so rumble also plays on the Deck's actuators instead of going
through Steam's pad.

## Behaviour

- With background gamepad input off, the gyro and extras stop while the window is unfocused,
  like the pad's buttons. A gyro that was moving gets one zero sample, touches are lifted and
  held grips released.
- The Deck's motion and extras keep flowing while Steam's own overlay or Quick Access menu is
  open; only the buttons Steam's pad carries are blocked by Steam there.
- The real controller is only read, except for two opt-in writes: the IMU setting (keep-alive
  option) and the host's haptics (haptics option). No lizard mode, trackpad or watchdog
  settings. Without the haptics option, rumble still goes to Steam's pad through SDL.
- Without a Deck (no 28de:1205 interface 2), the option does nothing.
- Give Moonlight's Steam Input layout an always-on gyro binding that does nothing visible: Gyro
  to Mouse with sensitivity 0.01 and dots per 360 at 1 px. Steam then keeps the IMU on during
  play (in testing, sensitivity 0 behaved like no binding). Its menu still switches the IMU off
  briefly. If the gyro stops, for example after the menu, or the layout has no gyro binding,
  turn on the keep-alive option: it switches the IMU back on within a few reports.
- No launch options are needed. If Moonlight's Steam shortcut has one from an older gyro guide
  (such as `env -u SDL_GAMECONTROLLER_IGNORE_DEVICES %command%`), remove it: it makes SDL open
  the real controller itself, and these options then stay inactive.

## Log lines

```
Steam Deck motion: opened /dev/hidraw2 (interface 2)
Gamepad 0 (player 0) is: Steam Deck (VID/PID: 0x28de/0x1205) ...
Steam Deck motion: player 0 gets the Deck's gyro and accelerometer (Steam's pad for the Deck's controls)
Sending controller arrival: player 0 type 4 caps 0x... buttons 0x...
Steam Deck motion: 2500 reports (0 with the IMU off), sent 1000 gyro / 1000 accel, IMU on sent 10 times (0 failed), player 0
```

`type 4` is `LI_CTYPE_STEAM`; the caps include `0x30` (accelerometer and gyro), and with the
extras `0x1408` (touchpad, stick touch, Steam Controller buttons). With the extras the attach line
names them, and a second counters line reads `Steam Deck extras: N grip/click/stick-touch
changes, N trackpad events, player 0`. With the haptics the caps also include `0x800`
(`LI_CCAP_STEAM_HAPTIC`), and a third counters line reads `Steam Deck haptics: rumble N, pulse
L/R/both N/N/N, command L/R/both N/N/N, other N, dropped N, write failures N, player 0`. The
counters lines repeat every 10 s while anything is sent. Others: `no Steam Deck controls found ... off
for this session`, `cannot open ... check the hidraw permissions`, `several Steam virtual pads
and no virtual gamepad info to tell which is the Deck`, `player N already has a pad with its
own gyro`, and `... stopped answering; looking for the controls again`.

## Tests

`tests/steamdeckmotion/tst_steamdeckmotion` runs the decoder (SDL's axis order and scaling,
button bits and pad coordinates), the IMU feature report (byte-identical to Dolphin's), pad
matching, the link's keep-alive, IMU-off recovery, rate decimation, focus, detach and
per-player rate rules, and for the extras the button merging with Steam's pad state, the
re-send rules, the split trackpads, and release on focus loss and detach, and for the haptics
the exact bytes of every translation, rejected reports, the queue's coalescing and stop rules,
routing by player and the stop on detach, with a virtual clock.
No SDL or device is needed:

```sh
mkdir -p build/tests-steamdeckmotion && cd build/tests-steamdeckmotion
qmake6 ../../tests/steamdeckmotion/steamdeckmotion.pro CONFIG+=release && make && ./tst_steamdeckmotion
```
