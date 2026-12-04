<div align="center">

<img src="docs/icon.png" width="96" alt="">

# Intent

**Hall-effect firmware that reads what you meant. Plus a config app and a lighting studio, for the IROK MG75 V2 and the Everglide AE64 Pro.**

[Download for Windows](https://github.com/aw4no/intent/releases/latest) · [Open in the browser](https://aw4no.github.io/intent/) · [What's new](#whats-new)

![Intent](docs/intent.png)

</div>

---

## What it does

| | |
|---|---|
| **Intent Trigger** | Fast presses fire at your actuation point. Slow, resting-finger presses wait until the key is really deep, so you stop misfiring while you hold a finger on W. The same on release. |
| **Rapid Trigger, SOCD, DKS, mod-tap, gamepad** | Per key, saved on the keyboard. Works on any PC, no app needed once it's set. |
| **Switches** | Enter your switch's travel and magnet curve, save it as a profile, put it on any keys. Actuation, Rapid Trigger and Intent then mean real millimetres of *that* switch. |
| **Live calibration** | Press Calibrate: the board turns red, each key turns green as you press it fully. Keys that didn't calibrate properly get a reminder. |
| **Lighting Studio** | Layers like a photo editor: text, GIFs, video, music, your screen, the time of day. Drawn at high resolution over the real key positions. |
| **Gaming mode** | An ambient lamp: the colours of your screen, lit up by the game's sound. Explosions flare from below, shots flash white-hot, footsteps glow on their side. |
| **Soundtrack moods** | Gaming mode listens to the music the way a lighting crew would: tempo, key, crescendos, percussion. Calm exploration breathes slowly like light through water; a beautiful theme blooms with every crescendo; a boss fight hits on the beat with embers rising. |
| **Game HUD on the keys** | Draw a box around your health bar once. The F-row shows it live, the chunk you just lost lingers in white, and the whole board gets a heartbeat when you're low. |
| **Auto Switch** | Looks follow the program in front: Valorant → competitive, YouTube or Spotify → music. Any other game gets its own theme from its icon: the icon lands on the keys, melts into its colours and the game's name runs across once. |
| **Xbox controller** | Map keys to sticks, triggers and buttons, analog by depth. Press Apply and the board turns into a controller, each button showing the key that drives it. |
| **One-click updates** | One button updates the app, one flashes the keyboard. |

<p align="center"><img src="docs/gaming-moods.png" width="720" alt="Calm, battle and beautiful moods on the keys"></p>

## Install

> Coming from **MG75 Studio**? Quit it from the tray and delete its folder. Intent takes over its looks, rules and settings by itself.

1. **Download** `Intent-win64.zip` from [Releases](https://github.com/aw4no/intent/releases/latest) and unzip it anywhere (for example `C:\Apps\Intent`).
2. **Run** `Intent.exe`. It starts with Windows from now on, hidden in the tray.
3. **Flash the keyboard**: open **App & Updates** and press **Flash keyboard**. Keep the cable in for about a minute.

That's it. Future versions arrive by themselves: a badge appears on **App & Updates**, and you press **Update app** or **Flash keyboard**.

No install? The [browser version](https://aw4no.github.io/intent/) does everything except Auto Switch, updates and no-click screen capture (Chrome or Edge, WebHID).

## Updates

<p align="center"><img src="docs/flash.png" width="49%" alt="Flashing"> <img src="docs/app-update.png" width="49%" alt="App update"></p>

- **App:** every file is checked against its SHA-256 from `update.json` before anything is replaced. The new version goes in next to the old one and is swapped in one step. If a new version ever fails to start, the app falls back to the version it was installed with.
- **Keyboard:** Intent downloads and checks the firmware updater, then drives IROK's own updater for you (opens it, presses Download, follows its progress, closes it) and checks the keyboard's build number when it comes back. The flashing itself is IROK's tool, unchanged. The bootloader lives in a part of the chip that flashing never touches, so an interrupted flash can simply be run again.
- **Settings, calibration and profiles stay** on the keyboard across updates.
- **Going back:** *Other firmware* on the App & Updates tab flashes an older Intent build or IROK's original firmware (it asks twice before putting the original back).

## Everglide AE64 Pro

Intent also drives the **Everglide AE64 Pro**. Plug it in, press Connect keyboard and pick it: the app switches to the AE64's own layout and pages.

| | |
|---|---|
| **Intent Trigger** | The same idea on the AE64: fast presses fire at your actuation point, slow ones wait for the deep point. Tune to my presses measures your own taps. Needs the Intent firmware for the AE64 (App & Updates, one click). |
| **Lighting Studio, Gaming mode, HUD, Auto Switch** | Everything in the studio runs on the AE64 too, sampled at its real key positions (the spacebar gets five lights). Auto Switch can also switch its onboard profile. Key press glow is drawn on top. |
| **Rapid Trigger, SOCD, Xbox controller, switches, calibration, key check, polling rate** | Set from Intent, saved on the keyboard. |
| **Everything else** | Key mapping, Fn layers, macros, DKS and the gamepad map open in the AE64's full driver, in its own window. Intent pauses while it's open. |
| **aw4no** | Type it: a chrome AW4NO billboard runs across the keys, then your lighting carries on. Runs inside the keyboard. |

The AE64 side is built on [tuk3kCS/everglide-ae64-pro-webdriver](https://github.com/tuk3kCS/everglide-ae64-pro-webdriver) at revision `c3c600e` (MIT): its WebHID protocol, firmware flasher and gamepad code are used unchanged, and its experimental firmware (native Xbox controller, Fn RGB) is the base of Intent's AE64 firmware. Intent adds Intent Trigger, live lighting from the studio and the aw4no billboard on top; the source is in [`ae64/firmware-source`](ae64/firmware-source). The Intent firmware for the AE64 passes its full test suite on the computer but **has not yet run on a real AE64 Pro**: if anything goes wrong, the full driver's Firmware page puts a factory image back.

## Screens

<p align="center"><img src="docs/switches.png" width="49%" alt="Switches"> <img src="docs/auto-switch.png" width="49%" alt="Auto Switch"></p>
<p align="center"><img src="docs/hud-picker.png" width="70%" alt="Picking the health bar"></p>

## What's new

See [`update.json`](update.json) for the current version and its notes.

## Good to know

- Unofficial. Not made by, or affiliated with, IROK or Everglide. Flashing custom firmware is at your own risk.
- Screen and sound are read on your PC only, to light the keys. Nothing is recorded or sent anywhere.
- Windows only for the app (screen + sound capture, focused-window detection). The browser page works in Chrome or Edge on any OS.

## Repository layout

```
update.json                 versions + SHA-256 of every file (the app reads this)
core/                       the app's updatable part: page, logic, icons
firmware/                   the MG75 firmware updater
ae64/                       the AE64 Pro: Intent firmware image and its source (MIT, see ae64/README.md)
index.html                  the browser version (GitHub Pages)
docs/                       screenshots
```
