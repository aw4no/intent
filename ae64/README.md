# Intent for the Everglide AE64 Pro

`AE64-Pro-INTENT-v0.33.bin` is the firmware the Intent app installs on an AE64 Pro (App & Updates → Install). You don't need to download it yourself.

**Not yet run on a real AE64 Pro.** It passes the full test suite below on a computer, against the compiled firmware. If anything goes wrong, open the AE64's full driver (Intent → Remap & Fn → Open the full AE64 driver), go to its Firmware page and put a factory image back.

## Where it comes from

| | |
|---|---|
| **Factory firmware** | Everglide's AE64 Pro v0.1.0.0. Not in this repository: the build takes it as input and patches it. |
| **[tuk3kCS/everglide-ae64-pro-webdriver](https://github.com/tuk3kCS/everglide-ae64-pro-webdriver) @ `c3c600e`** | The experimental base firmware (MIT, per-file notices): native Xbox/XInput controller with analog curves, Fn-layer RGB, USB persona switching. tuk3kCS also worked out the AE64 Pro's protocol. The Intent app loads three of his MIT modules unchanged (firmware flasher, gamepad model, gamepad protocol; marked in place in `core/index.html`). Intent's own AE64 connection (`ae64-hid.js` in the page) is written for Intent from the protocol's packet layouts. |
| **Intent (this repo)** | Intent Trigger (v0.11 to v0.18, `board/intent_trigger.h`, see `firmware-source/INTENT_TRIGGER.md`), live lighting (v0.19), the aw4no billboard (v0.20) Intent on lift (v0.21) held presses re-judged (v0.22) presses judged past the actuation point (v0.23) the speed finder's measurements (v0.24) the side LEDs from the studio (v0.25) immediate live frames (v0.26) one frame per lighting frame (v0.27) quick taps plus reliable saves (v0.28) and taps that register and can't stick (v0.29 to v0.31). |

The file-level notices (`SPDX-License-Identifier: MIT`) stay as they are. Build and test scripts in `firmware-source` without a notice are tuk3kCS's too and are here only so the firmware can be rebuilt; their licence is his to set.

## What v0.19 to v0.33 add

- **Every keystroke registers, Intent on all keys** (v0.33). A press let go before it was judged used to be dropped, so quick typing lost letters. Now its approach is measured (from leaving the top to the actuation point; six keys tracked, 12 B): at the speed line or faster it is a keystroke and goes out as a tap, a slower creep is still dropped. The tap lives in its slot until it is released, so one press always pairs with one release: pending (released 2 ms later, so the PC sees it), or held (pressed again meanwhile: stays down, released by the next native release, or when the key is found up). Tests: typed tap, repeated release, re-press held through many press calls, missed release edge, normal press afterwards, slow creep still dropped.

- **Quick taps taken back out** (v0.32). v0.28 to v0.31 tried to send a press that was let go before Intent judged it. On real hardware every variant either left keys stuck down or lost fast letters and Space. v0.32 is v0.27's key handling exactly (a press let go before it was judged is not sent), plus v0.28's save fix. The tap work stays out until it can be tested on a keyboard.

- **Taps the PC sees** (v0.31). v0.30's press and release in one call went out as no change at all on real hardware (fast letters and Space went missing). A tap is pressed at once and released 1.25 ms later (longer than a 1000 Hz report); a new press of the key before then releases the tap first and is then handled like any press, so one press always pairs with one release.

- **Taps that can't stick** (v0.30). v0.28/v0.29 held a tap's release back 2 ms; a re-press from the top in that window opened a new judged press whose own press added a second hold, and the key stayed down on the PC (seen on real hardware as O repeating by itself). A tap now goes out as press and release in the same call (each ledger change queues its own report), and nothing is kept, so nothing can be left held. Tests: a tap, a repeated release, and a re-press held right after.

- **No stuck keys from quick taps** (v0.29). When the keyboard called its release handler twice for one quick tap, v0.28 sent the tap's press twice and released it once: the key stayed down on the PC (it looked like the key had stopped typing, until the keyboard was unplugged). A repeated release of a tap that is already out now sends nothing.

- **Quick taps always register** (v0.28). A press let go before Intent had judged it used to be dropped, so a quick jiggle or short tap never reached the PC. Now a press that left the top less than 40 ms ago (or was already moving at half the speed line) is sent as a tap: pressed, held 2 ms so it can't fall between two USB reports, released. Only a slow creep that is let go again is still dropped. Six keys are tracked from the moment they leave the top (12 bytes). A re-press before the tap's release keeps the key down. Kind 7 in the Intent status.
- **Saves report the Intent record** (v0.28). `10 42` reports a failure only when the Intent record itself didn't stick; a failing check on another trailer (controller, Fn colours, per-profile RGB) no longer turns every Intent save into an error.

- **One frame per lighting frame** (v0.27). v0.26 asked the compositor for a new frame on every live row, up to 8 renders for one picture, which kept the keyboard busy drawing. The app now marks the last row of each frame (`10 50` byte 3 bit 0) and only that row asks for the frame (all three deadlines). Rows without the mark (older apps) wait for the keyboard's own 10 ms frame. `10 51` reports version 5.

- **Immediate live frames** (v0.26). A live row written to the key or side-LED override array now asks the native compositor for a frame at once (the frame deadline 0x8D260 = 0, plus the main 0x8D264 or strip 0x8D268 animation deadline, since every LED there is overridden), the same request the Fn colours use. Before, the new colours waited for the keyboard's own effect to draw its next frame, which made the app's lighting choppy. Stopping requests a frame too, so the keyboard's own lighting is back at once. `10 51` reports version 4.

- **Side LEDs** (v0.25). Live lighting rows 6, 7 and 8 (`10 50`, 15 + 15 + 8 cells) go to the 38 perimeter LEDs' override array in RAM (0x8CB1C, the Decorative1 descriptor at 0x8003C054, found in the stock image), B,G,R,FF like the keys. When the app stops or goes quiet, the strip's own overrides come back the way the stock loader at 0xB1C8 reads them (flash 0x800A2400 when the shared record is valid, else cleared); a native side-LED write (`05 04 01`) while streaming hands the LEDs back first, so the save that follows stores your colours and never a streamed frame. `10 51` reports version 3. Test: `board/test_live_rgb.c`.

- **Speed finder** (v0.24). Every judged press keeps its fastest 64 µm window (within 6.9 ms, so anything down to 10 mm/s is measured whatever the line is). A press let go before it fired is now reported too (kind 6, nothing sent) with that speed, and a press fired at the deep point reports it instead of an average. The app's "Tune to my presses" lifts the line to 1000 mm/s while you press (in RAM, not saved), so nothing fires fast and every slow and fast press is measured the same way; then it puts the line where it misjudges the fewest presses, in the middle of the widest gap, and restores your line. Four held presses at once again (each slot keeps its peak).

- **Judged past the actuation point** (v0.23). Up to v0.22 a press's speed was its transit from the top (0.04 mm) to the actuation point. On the AE64 the reading near the top isn't a faithful position: a slow, partial press could sit at 0 and then step past a shallow actuation point in one pass, and read as hundreds of mm/s. Now every press from the top waits at its actuation point and fires as soon as it has gone another 64 µm at your speed line or faster (64 µm at 200 mm/s is 0.32 ms). A single pass that jumps more than a finger can move (48 µm or more at over 500 mm/s) is thrown away and the window starts after it. A key that stops for 1 ms or eases off starts the window again, so a later real press is still caught. It still fires at the deep point at the latest, and if you let go first nothing is sent. The reported speed is the speed over that window; `10 40` byte 45 is now the time from the actuation point to firing (quarter ms). Five held presses at once (was four), in less RAM than before (the per-key timestamps are gone). Tests: `board/test_intent_trigger.c` (incl. reading steps of 80-400 µm, jitter of ±23 µm) and the board suites.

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
