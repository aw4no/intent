# Intent for the Everglide AE64 Pro

`AE64-Pro-INTENT-v0.22.bin` is the firmware the Intent app installs on an AE64 Pro (App & Updates → Install). You don't need to download it yourself.

**Not yet run on a real AE64 Pro.** It passes the full test suite below on a computer, against the compiled firmware. If anything goes wrong, open the AE64's full driver (Intent → Remap & Fn → Open the full AE64 driver), go to its Firmware page and put a factory image back.

## Where it comes from

| | |
|---|---|
| **Factory firmware** | Everglide's AE64 Pro v0.1.0.0. Not in this repository: the build takes it as input and patches it. |
| **[tuk3kCS/everglide-ae64-pro-webdriver](https://github.com/tuk3kCS/everglide-ae64-pro-webdriver) @ `c3c600e`** | The experimental base firmware (MIT, per-file notices): native Xbox/XInput controller with analog curves, Fn-layer RGB, USB persona switching. tuk3kCS also worked out the AE64 Pro's protocol. The Intent app loads three of his MIT modules unchanged (firmware flasher, gamepad model, gamepad protocol; marked in place in `core/index.html`). Intent's own AE64 connection (`ae64-hid.js` in the page) is written for Intent from the protocol's packet layouts. |
| **Intent (this repo)** | Intent Trigger (v0.11 to v0.18, `board/intent_trigger.h`, see `firmware-source/INTENT_TRIGGER.md`), live lighting (v0.19), the aw4no billboard (v0.20) Intent on lift (v0.21) and held presses re-judged (v0.22). |

The file-level notices (`SPDX-License-Identifier: MIT`) stay as they are. Build and test scripts in `firmware-source` without a notice are tuk3kCS's too and are here only so the firmware can be rebuilt; their licence is his to set.

## What v0.19 to v0.22 add

- **Held presses are re-judged** (v0.22). A press that crosses the actuation point slowly used to wait for the deep point however it moved next. Now it keeps being measured while held: as soon as it covers 64 µm at your speed line or faster (inside a 2 ms window that restarts while it's slow), it fires, and the speed reported is that speed. A resting or creeping finger never moves that fast and still waits for the deep point. 64 µm is above the sensor's jitter, so noise can't set it off. The `10 40` reply adds byte 45: time since the key left the top, in quarter milliseconds (255 = long ago). No extra RAM: a held press's owner is always its key + 1, so the slot keeps its speed window there. Test: `board/test_intent_trigger.c`.

- **Live lighting** (`10 50` / `10 51`, magic `LIV1`). The app sends a frame one row at a time: `10 50 row 00 'L' 'I' 'V' '1'` then 15 cells of blue, green, red. Rows go into the Main RGB matrix in RAM only, never into flash, and get no reply. `10 51 00 LIV1` answers with the version (2) and whether a frame is showing; `10 51 01 LIV1` hands the LEDs back at once. With no frame for 2.5 s, or before any save, the profile's own colours come back. Test: `board/test_live_rgb.c`.
- **Intent on lift** (v0.21). A fast lift lets go at the key's release point; a slow, relaxing lift keeps the key held until it's really up (0.30 mm), so you don't stop by accident. A lift that speeds up is let go within about half a millisecond; pressing back down keeps the same hold. Its speed line defaults to the press line. Set with `10 41` bytes 22 (on) and 23-24 (speed, 0 = press speed), saved per profile (record v2; v1 records read as lift off). 24 B of RAM in the alignment gap in front of the board state. Test: `board/test_intent_lift.c`.
- **aw4no** (v0.20). Typing a-w-4-n-o runs a chrome AW4NO billboard right to left across the keys over black (about 3 s), on top of whatever lighting runs, then that lighting carries on. Two bytes of RAM (the patch reservation is full).

## Build and test

```
python3 build.py  --zig ZIG --stock XS117_C048P010_AE64Pro_App_v0.1.0.0_20260930a.bin --out OUT
python3 verify.py --zig ZIG --stock XS117_C048P010_AE64Pro_App_v0.1.0.0_20260930a.bin --image-dir OUT --work WORK
```

`verify.py` builds the host tests, runs every one of them, drives the browser client against the compiled firmware, and audits the image.
