# Steering wheels (part G)

Status: 2026-12-09. Built and tested on synthetic devices (SDL virtual joysticks, a mock MOZA SDK); not yet driven
with a real wheel in a running game (the machine is not up). The design follows APB Arcade's (ours):
`docs/wheels.md`, `recomp/runtime/app/{input,moza,menu}.*` there.

## What works with what

Any wheel SDL sees as a joystick: direct drive (MOZA, Fanatec, Simucube, Logitech G Pro) and belt or gear driven
(Logitech G29/G920/G923, Thrustmaster T150/T300/TMX), with their own pedals or separate ones, plus any shifter,
handbrake or button box on another USB plug. Every control is a binding naming its device by SDL's GUID (stable
across replugging and USB ports), so the wheel, the pedals and a shifter can be three devices.

| | Tokyo Bus Guide (tbg1) | Tokyo Bus Guide 2 (tbg2) |
|---|---|---|
| The game's own wheel support | none | Logitech Driving Force through LGDEV (liblgdev): steering, two pedals, hat, 14 buttons, force feedback |
| How the wheel plays | as the DualShock 2: steering on the left stick's X, the pedals press two pressure-sensitive buttons (R2 and L2 by default: tbg1's accelerator and brake; R1 and L1 for tbg2 in `pad` mode) | `tbg2_mode = lgdev` (default): presented as a Driving Force (type 0x12), the game reads it itself; `pad`: as tbg1 |
| Force feedback | the player's centring spring and damper | the game's own effects (its centring spring, bumps) forwarded, plus the player's damper; the player's spring when the game has none playing |

### The games' controls (and why no H-pattern gearbox)

Both games drive automatic buses: steering, accelerator, brake, and buttons for the announcements, the indicators,
the mirrors and the horn. Traced in the games' code (2026-12-23):

- **tbg1** reads its pedals as pressures, in one of three controller layouts (`0x1323d0`; the layout byte `0x2580bc`,
  0 on a new file): 0 (default) the accelerator the larger of R1's and R2's pressures, the brake L1's and L2's (times
  1.5), the face buttons, Up, Down and Start its other controls (the table at `0x1c4560`); 1 the accelerator cross,
  the brake square; 2 the right stick's Y, down the accelerator and up the brake. In 1 and 2 what square, circle,
  triangle and cross do in 0 is on L1, R1, R2 and L2 (`0x131ee0`), so the doors are L2; the controls on the screen
  follow the byte. Circle is never a pedal.
- **tbg2** maps 31 actions (accelerator, brake, steering, horn, announcement, the hand signal, forward gear, reverse
  gear, four mirrors, indicators, hazards, headlights, four looks, two views, menu and six menu actions) through a key
  configuration per controller (`0x1e571d0`, 128 bytes each: "Analog", "GT Force", "GT Force Pro", for 1P and 2P),
  read by action number (`0x1ce000`..`0x1ce360`). "Analog"'s defaults: accelerator R1 and brake L1 (their pressures,
  `0x1ce0b0`), steering the left stick, forward gear Up and reverse gear Down (taken only at a standstill, `0x16a468`:
  the bus starts in forward), the indicators square and circle, the menu Start; circle and cross are also the menus'
  OK and cancel. The bus leaves its first stop once the boarding is over and the doors have shut on their own
  (about picture 8300 of `run_smoke.ps1`'s Tbg2Drive inputs); the accelerator held before that does nothing. That
  hold is the game's (2026-12-23): the accelerator's value reaches the game's input table (`0x1d10750`, 0.5 at half
  travel) and the driving code (`0x16a3d0`..`0x16ac0c`, action 6 read through `0x1ce0b0` and passed to `0x16b490`)
  takes it only once the bus's state allows; the attract mode's replay, whose inputs the game makes itself, waits at
  its stop the same way, and its bus state (the structure `*0x1ea8e0`) changes at the doors with no input given.
- tbg2's key configuration is chosen in its own options (the word at `*0x1d15b88`, bits 12-16; 0 "Analog" on a new
  game), not by the device: with a Driving Force connected the game still reads "Analog", the DualShock alone, so
  the wheel's steering and pedals did nothing until the player changed that option. In `lgdev` mode the wheel's
  steering and pedals now also reach the DualShock (the `pad` mapping: R1 and L1), and its two extra buttons as Up and
  Down (forward and reverse gear in "Analog" and "GT Force"), whichever configuration is chosen (`lgdev_pad_share`).
- The gears and the paddles (`0x183e88`, the game's conversion of the Driving Force's report into its codes): LGDEV's
  bits 0x10000000 and 0x20000000 are the codes 0x22 and 0x23, which only "GT Force Pro" binds (forward and reverse
  gear); "GT Force" puts the gears on the DualShock's Up and Down (codes 4 and 5 from the pad), the hat's directions
  are codes 4-7 from the wheel. Checked headless (2026-12-23): `wheel-extra2` at a standstill, then `accel=50`, drives
  the bus backwards off its stop (NEXT 183.6 m to 185.5 m) in "Analog".

So a shifter is useful only as a box of buttons (or tbg2's forward and reverse gear): bind its gates to any of the controller's buttons on the
Wheel page (e.g. the doors to a gate you can find without looking). tbg2's Driving Force has two buttons beyond the
DualShock's (LGDEV bits 0x10000000/0x20000000, read by the game's conversion at 0x183e88; on the real wheel,
inferred, the paddles): `button_extra1`/`extra2`, shown only for tbg2: forward and reverse gear (above).

## Steering

The wheel's angle is its axis (or, optionally, MOZA's physical angle) scaled by the **rotation** the wheel is set to
in its own software (900 degrees: the axis's ends are 450 degrees each way). The **steering range** is how many of
those degrees give the game's full lock (540 by default: 270 each way; a bus's wheel turns far, but a full 900 is
tiring for a game whose lock is reached often). A **centre dead zone** (degrees) and a centre reading
(`steering_centre`, "This is the centre" on the page) correct a wheel that rests off-centre; `steering_invert` turns
the other way. Beyond the range the game's lock holds (no wrapping). With the axis as the angle source the range is at most the rotation (an axis
turns no further: a 270-degree wheel left at 540 reaches the game's full lock at its stops). `steering_of_angle`/`angle_of_axis` in
`pad_wheel.hpp`.

**MOZA physical angle** (`angle_source = moza`, 64-bit Windows only): as APB's, the player's own `MOZA_SDK.dll`
(MOZA SDK 1.0.1.8, MSVC2022-64; path `moza_sdk`, else next to the executable) is loaded at run time and only
`installMozaSDK`, `removeMozaSDK` and `getHIDData` are called; only HIDData's first float (the wheel's angle in
degrees) is read. Error 5 (missed samples) still gives an angle; other errors show on the page with a Retry. No
motor, range or calibration commands are sent. Nothing of MOZA's is in the repository; the test uses a mock DLL.

## Pedals

Each pedal is an axis with a released (`rest`) and floored (`full`) reading and dead zones at both ends (percent
of the travel): "Find and calibrate" on the page listens for the axis moved most and records its range while the
player presses it all the way and lets go. Unbound pedals on a device SDL calls a wheel are its axes 1 and 2
(most bases with their own pedals), released where first seen: in the axis's first report, not in the 0 SDL says before
it (`reported`), which a pedal resting at its axis's end took for half pressed or floored. No pedal is pressed until then. **Combined** pedals (one axis for both, old
wheels): the accelerator's side and the brake's are either side of the resting reading. Inverted pedals need
nothing: `rest` above or below `full` both work. Dead zones are at most 45% at each end (the page's sliders stop there; the
file's 0-100 is applied as at most 45); combined pedals have the brake side's own (`brake_deadzone_*`), on the page too. `pedal_travel`/`split_combined_pedals`.

## Buttons

The steering device's own buttons map by default (`default_buttons`) as a PlayStation-layout wheel's (G29/T300's
order: cross, square, circle, triangle, R1, L1, R2, L2, select, start, R3, L3; its first hat the D-pad). Any of the
DualShock's 16 buttons (and tbg2's two extras) can be bound to any device's button, hat direction, or axis pressed
past half way (a handbrake): `button_<name>`. The page names each binding's device (the connected one with that GUID, or "a device not
connected"); a "Find it" or "Bind" still waiting when the menu closes is cancelled. "Bind" listens for a newly pressed button or hat (held ones are
ignored) or an axis moved past 0.6.

## Force feedback

On the steering device through SDL haptics (`SDL_OpenHapticFromJoystick`), with SDL's own autocentre turned off:
three effects on the steering axis, kept running and updated each frame:
- a **spring** (`SDL_HAPTIC_SPRING`): the player's `centring` (percent), or tbg2's own condition effect while it
  plays (coefficient and saturation from its first axis block, centre from its offset, 0-255 scaled to SDL's);
- a **damper** (`SDL_HAPTIC_DAMPER`): `damper` percent, weight against turning quickly;
- a **constant force**: tbg2's other effects (constant, ramp, square/sine/triangle/saw), added up as LGDEV's
  `force()` gives them each frame.
A driver without a spring or damper gets them computed here (`software_force`, from the wheel's position and speed)
into the constant force; a device with no force motor at all gets the constant part as rumble. `force_strength`
scales everything, `force_invert` turns the motor the other way (a wheel whose driver reports the opposite sign;
`steering_invert` turns the forces with the axis, so neither leaves a software spring pushing away from the centre:
`device_force`),
`game_forces = off` ignores tbg2's effects. No force while the menu is open or the window is unfocused
(`pause(true)`).

**tbg1** has no force feedback of its own. Synthesizing road feel from the bus's speed was considered: the speed
variable was not found in this pass (it is not in the pad or IOP traffic), so tbg1 gets the spring and damper only.
When part E/I find the speed, `WheelForce` can carry it: e.g. a spring growing with speed and a small periodic
rumble, through the same `set_force`.

**tbg2's LGDEV effects** (as LGDEV.IRX and the game use them): the game downloads a condition effect (type 7,
spring, coefficient 0x80 on a type 0x11 wheel else 0x28) when it opens the wheel, and plays 1 (ramp), 3 (sine,
period 400 ms) and 0 (constant) for bumps and collisions. Their layouts are in `iop_lgdev.cpp`; inferred: the sign
(positive pushes right), constant's direction word (ignored: one axis), the second axis block (ignored). Types 8+
are fatal (the game doesn't make them).

## Settings: `[wheel]` in tokyobus.ini

`settings_wheel.hpp` (`WheelSettings`, `set_wheel_setting`, `wheel_settings_text`), written with comments:

| key | default | |
|---|---|---|
| `enabled` | on | off: no wheel at all |
| `steering` | none | `axis:<guid>:<n>:0` (none: the first wheel's axis 0) |
| `angle_source`, `moza_sdk` | axis, empty | `moza`: MOZA's physical angle; the DLL's path |
| `rotation` | 900 | degrees lock to lock, as the wheel is set (90-3600) |
| `steering_range` | 540 | degrees of the wheel for the game's full lock (30-3600) |
| `steering_deadzone`, `steering_centre`, `steering_invert` | 0, 0, off | degrees; axis reading; |
| `combined_pedals` | off | one axis for both pedals |
| `accelerator`, `brake` (+ `_rest`, `_full`, `_deadzone_low`, `_deadzone_high`, `_gentle`) | none, 0, 0, 3, 3, 0 | an axis binding, its readings, percent; `_gentle` up to 100: light presses lighter |
| `button_<cross..right, extra1, extra2>` | none | `button:<guid>:<n>`, `hat:<guid>:<n>:<1/2/4/8>`, `axis:<guid>:<n>:<+1/-1>` |
| `default_buttons` | on | the wheel's own buttons as a PlayStation wheel's |
| `force_feedback`, `force_strength`, `centring`, `damper` | on, 70, 30, 10 | percent |
| `game_forces`, `force_invert` | on, off | |
| `tbg2_mode` | lgdev | `lgdev` or `pad` |
| `pad_accelerator`, `pad_brake`, `pad_steering_gain` | r2, l2, 1 (tbg2: r1, l1, 1) | the wheel as the DualShock 2 (in tbg1's second and third controller layouts the pedals move with the game's: cross and square, the right stick; `pedal_controls`); an older file's `circle, cross` (the earlier default, neither game's pedals) reads as the game's default |

## Hooks other parts add

Part A's `settings.*` and `menu.*` were being edited, so the wheel lives in its own files; three small hooks:

**Part A, `settings.hpp`/`settings.cpp`** (and `tokyobus_settings` links `tokyobus_wheel_core`, from 32-iop.cmake:
`target_link_libraries(tokyobus_settings PUBLIC tokyobus_wheel_core)`):
```cpp
#include "settings_wheel.hpp"                        // settings.hpp
WheelSettings wheel;                                 // in struct Settings
// parse_settings: "wheel" among the known sections, and
if (section == "wheel") { std::string why; if (!set_wheel_setting(out.wheel, name, value, why)) return fail(why); return true; }
// settings_text:
t += "\n[wheel]\n" + wheel_settings_text(s.wheel);
```

**Part A, `menu.cpp`** (linking `tokyobus_wheel`), a tab beside Play, with the machine's `WheelInput`:
```cpp
#include "menu_wheel.hpp"
if (ImGui::BeginTabItem("Wheel")) { if (tokyobus::wheel_page(s_.wheel, wheel_input, game_is_tbg2)) changed = true; ImGui::EndTabItem(); }
```
The page already calls `wheel_input.configure(s)` when something changes; saving is as for the other pages.

**Part I, the machine** (owns one `tokyobus::WheelInput wheel(settings.wheel);` after SDL's video is up), once a
frame on the main thread after SDL's events are pumped:
```cpp
const tokyobus::WheelState w = wheel.poll(frame_seconds);
if (game == Game::kTbg2 && settings.wheel.tbg2_mode == "lgdev") {
    iop.lgdev().set_input(w);                    // the game sees the Driving Force (hot plug included)
    wheel.set_force(iop.lgdev().force());        // its effects; call in the guest's context (the IOP isn't thread-safe)
} else {
    iop.pads().set_wheel(0, w, settings.wheel.pad);  // tbg1, tbg2's pad mode: the wheel as the DualShock 2
    wheel.set_force({});                         // the player's spring and damper
}
wheel.pause(menu_open || !window_focused);
```
With no wheel (or `enabled = off`) `poll` returns a disconnected state: LGDEV answers "no device" and the pad is
untouched.

## Code

- `pad_wheel.hpp/.cpp`: `WheelState`, `WheelForce`, `WheelPadMapping`, the maths (`apply_wheel_to_pad`,
  angles, pedals, `mix_force`, `software_force`). Library `tokyobus_wheel_core` (no SDL).
- `settings_wheel.hpp/.cpp`: `WheelBinding` (`text`/`parse`/`describe`), `PedalSettings`, `WheelSettings`, the
  section. `tokyobus_wheel_core`.
- `iop_lgdev.hpp/.cpp`: LGDEV (docs/iop.md has its protocol). `pad.hpp/.cpp`: `Pads::set_wheel`. `tokyobus_iop`.
- `pad_wheel_sdl.hpp/.cpp`: `WheelInput` (devices, bindings, listening, meters, haptics, rumble fallback).
  `pad_wheel_moza.hpp/.cpp`: `MozaAngle`. `menu_wheel.hpp/.cpp`: the page. Library `tokyobus_wheel` (QILIN_HOST).

## Verified, and open

`wheel_test` (MSVC /W4 /WX; Clang 19 via zig for x86-64 Linux and arm64 macOS, -Werror): the maths (angles,
ranges, dead zones, pedals, combined pedals, the pad mapping with pressures and gain, the force mix with the game's
spring replacing the player's, strength, inversion, the software spring/damper); the settings written and read back
field for field, bad values refused; `WheelInput` on an SDL virtual wheel (3 axes, 14 buttons, a hat, rumble) and a
virtual shifter: automatic wheel choice, steering at 135 degrees = half lock, rotation and inversion changes, the
wheel's own pedals with auto rest, default buttons and hat, a shifter button bound to R1 and the hat to extra 1,
rumble carrying the game's force and stopping on pause, "Find it" for steering, a pedal (its range) and a button
(a held button ignored), a calibrated brake, `enabled = off`; on Windows x64 `MozaAngle` and `WheelInput`'s MOZA
source against the mock DLL (install/remove counted, angle, error 5 accepted, error 2 refused). `iop_test`: LGDEV
end to end (see docs/iop.md) and the wheel through padman.

Open:
- Not tried with real wheels or the running games: the force direction (`force_invert` is the escape hatch), the
  feel of the default strengths, the LGDEV paddle bits, which pedal is which in tbg2 (accelerator = position +0xE,
  brake = +0x10; "GT Force"'s key configuration reads them as its codes 0x18 and 0x19, forward and reverse gear on the
  hat's up and down).
- SDL haptic spring/damper support varies by driver (Logitech's and Fanatec's Windows drivers do conditions; some
  wheels on Linux/macOS do only constant force: then the software spring/damper is used, at frame rate).
- tbg1 road feel from the bus's speed (not found yet).
- The page's "Find it" state is one per process (one menu).
