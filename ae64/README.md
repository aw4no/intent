# Intent for the Everglide AE64 Pro

`AE64-Pro-INTENT-v0.20.bin` is the firmware the Intent app installs on an AE64 Pro (App & Updates → Install). You don't need to download it yourself.

**Not yet run on a real AE64 Pro.** It passes the full test suite below on a computer, against the compiled firmware. If anything goes wrong, open the AE64's full driver (Intent → Remap & Fn → Open the full AE64 driver), go to its Firmware page and put a factory image back.

## Where it comes from

| | |
|---|---|
| **Factory firmware** | Everglide's AE64 Pro v0.1.0.0. Not in this repository: the build takes it as input and patches it. |
| **[tuk3kCS/everglide-ae64-pro-webdriver](https://github.com/tuk3kCS/everglide-ae64-pro-webdriver) @ `c3c600e`** (MIT) | The experimental base firmware: native Xbox/XInput controller with analog curves, Fn-layer RGB, USB persona switching. Also the WebHID protocol, firmware flasher and gamepad code the Intent app uses unchanged (`core/index.html`, marked in place). |
| **Intent (this repo)** | Intent Trigger (v0.11 to v0.18, `board/intent_trigger.h`, see `firmware-source/INTENT_TRIGGER.md`), live lighting (v0.19) and the aw4no billboard (v0.20). |

The file-level notices (`SPDX-License-Identifier: MIT`) stay as they are.

## What v0.19 and v0.20 add

- **Live lighting** (`10 50` / `10 51`, magic `LIV1`). The app sends a frame one row at a time: `10 50 row 00 'L' 'I' 'V' '1'` then 15 cells of blue, green, red. Rows go into the Main RGB matrix in RAM only, never into flash, and get no reply. `10 51 00 LIV1` answers with the version (2) and whether a frame is showing; `10 51 01 LIV1` hands the LEDs back at once. With no frame for 2.5 s, or before any save, the profile's own colours come back. Test: `board/test_live_rgb.c`.
- **aw4no** (v0.20). Typing a-w-4-n-o runs a chrome AW4NO billboard right to left across the keys over black (about 3 s), on top of whatever lighting runs, then that lighting carries on. Two bytes of RAM (the patch reservation is full).

## Build and test

```
python3 build.py  --zig ZIG --stock XS117_C048P010_AE64Pro_App_v0.1.0.0_20260930a.bin --out OUT
python3 verify.py --zig ZIG --stock XS117_C048P010_AE64Pro_App_v0.1.0.0_20260930a.bin --image-dir OUT --work WORK
```

`verify.py` builds the host tests, runs every one of them, drives the browser client against the compiled firmware, and audits the image.
