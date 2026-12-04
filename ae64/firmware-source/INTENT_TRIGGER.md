# Intent Trigger for AE64 Pro (experimental v0.18, on top of XInput v0.10)

A keyboard version of the Finalmouse SLX Intent Trigger. It uses a key's press speed as well as its depth:

- A **fast, deliberate** press fires at your normal actuation point. That can be very shallow, such as 0.10 mm.
- A **slow** press, such as a finger resting on WASD or creeping into a key, is held back until it reaches the **deep point** (default 1.00 mm).
- Only a press that **starts from the top** of the key (≤ 40 µm) is judged. A re-press of a key that is still down always passes straight through. That covers a rapid-trigger re-actuation and SOCD handing a held key back after its opposite is released. A press is also only judged while the record being processed is handling **its own press**: its `r+9` event is not key-up (11) or idle (0). v0.13 checked the `r+8` latch instead. Native processing sets that latch only after the press dispatch, so v0.13 never gated anything, and every key fired at the actuation point. Fixed in v0.14. SOCD hands A back while processing **D's release**, so that press is never judged by D's state or held on D's behalf. v0.11 and v0.12 could drop that hand-back: "A doesn't come back".
- **Release fallback (v0.13).** That hand-back is filed under D's owner ID. When a key-up (event 11) release finds no exact `(usage, owner)` entry, it releases the single held entry with that usage from a physical key whose own record is idle or key-up, so A can't stick when you let go of it. If more than one physical key holds that usage, if the owner is native or macro, or if the key is controller-suppressed, the native behaviour is kept. `board/test_socd_handback.c` covers every release and hand-back context. It models the post-dispatch latch. It fails on v0.12 (stuck A) and on v0.13 (no gating), and passes on v0.14.
- **SOCD override (v0.18, base-firmware bug).** The stock SOCD handler (`0x4EBA`) presses its own output with its own owner token `(row+1)×(col+1)`. It releases the **partner's** output with the partner's token, computed from the record (`0x4F0E–0x4F1E`). Since v0.7, the base firmware rewrote every owner to the key being processed, so that release never matched: A stayed held under D. In a text box this looks like "A doesn't come back". If a release's stock token belongs to another key that holds that usage (exactly one), v0.18 now releases that key's entry. If Intent Trigger is holding the current key's press at that moment, it fires first, so an override never leaves a gap. `native_socd()` in `board/test_socd_handback.c` models the stock handler with stock tokens. It fails on v0.17 and passes on v0.18 with Intent on and off.
- Releases, rapid trigger, Fn layers, other advanced keys, macros and the gamepad path are not changed.

Set actuation to 0.1 mm in the normal driver and leave Intent Trigger on. That gives you the "UltraClick" setup.

## How it works

| Piece | Where |
| --- | --- |
| Speed and decision logic, written as plain C with no stock RAM access | `board/intent_trigger.h` |
| Per-scan speed sampling after the stock scanner (`board_scan_hook`) | `intent_update()` in `board/board_port.c` |
| Press gate at the native normal-key append hook (`0x46EE`) | `board_keyboard_press_hook` |
| Dropping a deferred press on release (`0x484A`) | `board_keyboard_release_hook` |
| Replaying deferred presses after native key processing | `intent_flush()` in `board_key_process_hook` |
| Vendor command `10 40` / `10 41`, magic `INT1` | `intent_request()` |

Speed is measured as **transit time** (v0.16). Each key remembers when it was last at the top (≤ 40 µm). When it reaches its actuation point, its average speed is `(travel − 40 µm) / time since it left the top`. A deliberate tap to 0.1 mm averages ~40–50 mm/s. A resting finger is at 2–10 mm/s, and a key that left the top more than 50 ms ago counts as very slow. Sensor jitter only moves the start point by its own amplitude, so it can't make a creep look like a tap. The tests use ±23 µm of jitter, and slow presses never pass. v0.11–v0.15 measured speed over 0.5–1.5 ms windows instead, where a few µm of jitter read as tens of mm/s. That's why slow touches were judged fast on hardware. **Calibration status (v0.17).** The per-key status byte (performance record +8) is 0 = uncalibrated, 1 = calibrated, 2 = calibrated this session. Earlier builds, and the base firmware's gamepad path, accepted only 1. After a recalibration every key read as invalid: Intent Trigger treated it as a fresh tap and fired at once, reporting a constant 2×(travel − 40) mm/s. Both paths now accept 1 and 2, and an uncalibrated key is "not judged" (kind 4) instead of looking fast. A held press now fires **only at the deep point**; there is no "sped up" release. The default threshold is 25 mm/s. With actuation below ~0.07 mm, speed can't be judged, and presses pass.

Wherever something is uncertain, the gate does nothing and lets the press through:
- the clock isn't calibrated or the counter isn't running
- a key's sensor or calibration is invalid
- all 4 deferral slots are in use
- Intent Trigger is turned off (any pending presses are fired at that point)

RAM: the state is 128 B. Patch state now ends at `0x8B954`, inside the `0x8B960` reservation.

## Settings (saved per onboard profile since v0.12)

Each profile stores a 32-byte record at profile offset `0x1F00`, after the Main RGB record. The record holds `INT1`, the version, the profile, the settings and a CRC-32. It is loaded at boot and on every profile switch. Like the other trailers, it is re-programmed after every native keymap save, because that save erases the profile tail. If the record is missing or invalid, the profile falls back to the defaults (on, 1.00 mm, 80 mm/s).

These commands use the same 64-byte vendor report as the rest of the driver (report ID 0, usage page `FFB0`). Bytes are little-endian.

```
read : 10 40 01 00 'I' 'N' 'T' '1'
write: 10 41 01 00 'I' 'N' 'T' '1' en 00 deepLo deepHi spdLo spdHi mask[8]   (RAM)
save : 10 42 01 00 'I' 'N' 'T' '1'   (native save of the active profile + all trailers; skipped if already saved)
reply: [8] status (0 = OK) [10] enabled [11] clock calibrated
       [12..13] deep µm [14..15] speed µm/ms [16..23] key mask [24..27] cycles/ms [28] pending
       [29] RAM matches this profile's flash record [30] active profile
       [31] last-press seq [32] key [33] kind (1 at once, 3 held→deep, 4 not judged)
       [34..35] fired at µm [36..37] transit speed µm/ms (0 = very slow, 0xFFFF = too close to the top to judge)
```

The limits are: deep point 100–2000 µm, speed 10–1000 µm/ms. Key mask bits follow the driver's logical key order (0–63).

Example from the DevTools console with the keyboard open in Chrome:

```js
const [kb] = (await navigator.hid.getDevices()).filter(d => d.productId === 0x300a && d.collections.some(c => c.usagePage === 0xffb0));
await kb.open().catch(() => {});
kb.oninputreport = e => console.log([...new Uint8Array(e.data.buffer)].map(b => b.toString(16).padStart(2, "0")).join(" "));
const pkt = new Uint8Array(64);
pkt.set([0x10, 0x41, 1, 0, 0x49, 0x4e, 0x54, 0x31, 1, 0]);        // enable
new DataView(pkt.buffer).setUint16(10, 1000, true);               // deep point 1.00 mm
new DataView(pkt.buffer).setUint16(12, 80, true);                 // 80 mm/s
pkt.fill(0xff, 14, 22);                                           // all keys
await kb.sendReport(0, pkt);
```

## Build, test, flash

```powershell
gcc -std=c11 -O2 -Wall -Wextra -I firmware/custom/ae64-xinput/source/board firmware/custom/ae64-xinput/source/board/test_intent_trigger.c -o test_intent; ./test_intent
python firmware/custom/ae64-xinput/source/build.py --zig C:\path\to\zig.exe --stock firmware/XS117_C048P010_AE64Pro_App_v0.1.0.0_20260930a.bin --out build/ae64-intent
python firmware/custom/ae64-xinput/source/verify.py --wasi --zig C:\path\to\zig.exe --stock firmware/XS117_C048P010_AE64Pro_App_v0.1.0.0_20260930a.bin --image-dir build/ae64-intent --work build/verification
```

`build.py` still names its output `...-v0.10.bin`. The device reports `0.18.0.0`, so rename the file to `...-INTENT-v0.18.bin` before adding it to `firmware/` and running `node scripts/build-firmware-catalog.cjs`.

**Untested on hardware.** Before you flash, make sure you can get back to a factory image through the driver's Firmware tab. Check for these on the first boot:
1. Normal typing works, and the read command reports `[11] = 1` (clock calibrated) with cycles/ms ≈ 480000.
2. A slow press on a 0.1 mm key fires only near 1 mm. A quick tap fires immediately.
3. Rapid trigger spam and holding keys feel the same as before. Gamepad mode still works.
