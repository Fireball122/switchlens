# Switchlens

Use USB-C display glasses with a Switch, no dock needed. Plug the glasses into the console's own port, flip a switch in the overlay menu, and the picture moves to the glasses. Unplug and it comes back.

![Mock-up: the Switch boots, the Switchlens overlay is opened, AR Display is turned on and the picture moves to the glasses](docs/media/demo.webp)

<sub>That's a mock-up on a stock photo, not a recording of my console. The overlay is redrawn from the real overlay code.</sub>

**[Download Switchlens-v1.0.0.zip](https://github.com/Fireball122/switchlens/releases/latest/download/Switchlens-v1.0.0.zip)**

## Before you try it

I've only tested this on **one setup**: firmware 23.0.1, Atmosphere 1.12.1, emuMMC, one pair of glasses. It may or may not work on yours. Lite and OLED are untested (I don't expect the Lite to work, it has no docked video output).

It runs at boot and messes with display output and sleep, so a bug can freeze the console or leave you with a black screen. Back up your SD card first and have a look at [if something breaks](#if-something-breaks). This isn't affiliated with Nintendo and comes with no warranty.

## Install

You need a Switch running [Atmosphere](https://github.com/Atmosphere-NX/Atmosphere) with an overlay menu already set up ([nx-ovlloader](https://github.com/ppkantorski/nx-ovlloader) plus Tesla Menu or [Ultrahand](https://github.com/ppkantorski/Ultrahand-Overlay), [guide here](https://consolemods.org/wiki/Switch:Overlay_Apps)), and glasses that take DisplayPort over USB-C.

1. Download the zip and extract it.
2. Drag the `atmosphere` and `switch` folders onto the root of your SD card. Say yes to merging.
3. Put the card back and boot.

That's it, everything lands where it needs to be.

On a Mac, be careful: Finder likes to *replace* folders instead of merging them, which would wipe your existing `atmosphere` folder. Hold Option while dropping and choose Merge.

## Using it

1. Open your overlay menu (usually L + D-pad down + right stick click) and pick **Switchlens**.
2. Plug in the glasses. The card at the top should say they're connected.
3. Turn on **AR Display**.

**Joy-Con Support** is on by default. While AR is on, Joy-Cons on the rails show up as one wireless Pro Controller, which is what gets Mario Kart 8 Deluxe working. Turn it off if it causes trouble.

Sleep and wake work: it gets out of the way while the console sleeps and reconnects afterwards.

## Things that don't work (yet)

- No gyro.
- No Joy-Con NFC while Joy-Con Support is on. If real amiibo won't scan, also check whether emuiibo emulation is on, since it grabs all NFC.
- If you unplug the glasses and plug in a charger, it can mistake the charger for the glasses and keep retrying for a bit.
- Handing the screen back after a wake can fail. Reboot if the console screen stays black.

## If something breaks

- **Turn the module off:** on a PC, rename `atmosphere/contents/420000000007E51C/flags/boot2.flag` to `boot2.flag.disabled`.
- **Freezes on wake:** make an empty file called `switch/ar_glasses/no_psc.flag` and reboot.
- **Remove it:** delete `atmosphere/contents/420000000007E51C/`, `switch/.overlays/switchlens.ovl` and `switch/ar_glasses/`.

If you [open an issue](https://github.com/Fireball122/switchlens/issues), tell me your firmware, Atmosphere version, Switch model and glasses, and attach `switch/ar_glasses/log.txt` and `log_prev.txt` (plus anything new in `atmosphere/fatal_reports/` or `crash_reports/`).

## Building it yourself

You need devkitPro (devkitA64, libnx, switch-tools), Python 3 and [libtesla](https://github.com/WerWolv/libtesla).

```
python build.py all --libtesla /path/to/libtesla
python build.py zip
```

The download is the build that has been run on real hardware. The source on `main` is a bit newer: it has an unfinished gyro path that's switched off, so leave `controller.flag` at `0` or `1`.

How the USB-C trick works is written up in [docs/how-it-works.md](docs/how-it-works.md). The `probes/` folder is the throwaway code I used to figure it out.

## Credits

Built on [libnx](https://github.com/switchbrew/libnx), [libtesla](https://github.com/WerWolv/libtesla), Atmosphere and the Switchbrew docs. Switch photo in the mock-up is [from Wikimedia Commons](https://commons.wikimedia.org/wiki/File:Nintendo_Switch_with_purple_and_orange_Joy-Cons.jpg) (CC0).

GPL-2.0-or-later, see [LICENSE](LICENSE).
