# Reviving a dead right half on the IROK MG75 V2

Case study from a real repair. The right half of an MG75 V2 stopped working after an interrupted firmware update. It was fixed by writing one 8-byte marker over SWD. Nothing here is official; it is what was observed on one board. Opening the keyboard and probing it is at your own risk, and these tools can brick a chip if misused.

## Symptom and cause

The board has two identical MCUs, each with its own flash: **U1** (left, the USB chip) and **U2** (right). The right half's bootloader starts its program only if the word `0x41544B38` ("8KTA") is at `0x08006000`. After the interrupted update that spot was blank, so U2 waited in its bootloader and the right half stayed dead. U2's own program (about 26 KB at `0x08008000`) was intact. Writing the marker brought it back.

The bootloaders differ: U1's is 16 KB and U2's is 22.6 KB, so do not copy one onto the other.

## What you need

- An ST-Link V2 style debugger (a cheap "Mini Debugger" worked) and three jumper wires
- OpenOCD 0.12 or newer (the xPack build; the scripts download it if it is not found)
- A scalpel or similar: the board has a conformal coating that must be scraped off the header rings for contact

## The debug header

Each MCU has a 6-hole header: **P1** next to U1, **P2** next to U2. Count holes from the **square pad** (hole 1). On P2, as found by trial:

| Hole | Use |
|------|-----|
| 1 (square) | very likely 3.3 V: do not connect anything |
| 2 | GND |
| 4 | SWCLK |
| 5 | SWDIO |
| 3, 6 | unknown, leave empty |

P1's square pad is at the opposite end of the board from P2. The MCU is a Cortex-M4 (DPIDR `0x2BA01477`); the exact part is unknown (markings removed).

## Procedure

1. Wire GND, SWCLK, SWDIO to P2 as above. Keyboard plugged in, debugger plugged in.
2. Run `tools/mg75-recovery/MG75-Rescue.bat` to make a read-only backup of the chip's flash (do this before anything else, for both chips if you can).
3. Run `tools/mg75-recovery/MG75-Fix.bat`. It checks the chip matches the expected state, optionally test-starts the program from RAM, then on typing `WRITE` programs the marker and reads it back.
4. Unplug the keyboard for a few seconds and plug it back in.

The write stops without changing anything if the chip does not match what was expected.

## Flash controller (this chip is not STM32-compatible)

Found by reading U2's own bootloader. Base `0x40022000`:

| Offset | Register |
|--------|----------|
| +0x04 | CTRL: bit0 lock, bit1 program, bit2 page erase, bit4 start |
| +0x08 | STATUS: bit1 busy; clear flags by writing `0x1003D` |
| +0x0C | ADDRESS (for erase) |
| +0x10 | KEY: write `0x45670123` then `0xCDEF89AB` |

Programming is 8 bytes at a time. A wrong write to the KEY register locks the controller until the chip is power-cycled, and OpenOCD's `reset halt` does not clear that. Unplug the keyboard USB between failed attempts.

## Things that went wrong

- STM32-style flash addresses and register offsets do not apply; guessing them produced bus faults.
- The first start after the write typed random keys for a moment; after a replug it was normal.
- The hand-started test (setting SP, VTOR and PC from the debugger) also worked and writes nothing to flash.

## Not covered

This was tested on one MG75 V2. The right-half program could not be compared with a reference copy.
