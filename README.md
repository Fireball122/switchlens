# Switchlens

Use USB-C display glasses or a portable USB-C monitor with a Switch, no dock needed. Plug it into the console's own port, flip a switch in the overlay menu, and the picture moves over. Unplug and it comes back.

![On the HOME menu the overlay menu opens, Switchlens is picked and AR Display is turned on](docs/media/demo.webp)

**[Download Switchlens-v2.0.1.zip](https://github.com/Fireball122/switchlens/releases/latest/download/Switchlens-v2.0.1.zip)**

## Before you try it

Display output in 2.0.1 works on my console, but that's **one setup**: firmware 23.0.1, Atmosphere 1.12.1, emuMMC, one pair of glasses. Sleep, docks, chargers and other displays have mostly been tried only against a simulated console on a PC.

It runs at boot and messes with display output and sleep, so a bug can freeze the console or leave you with a black screen. Back up your SD card first and have a look at [if something breaks](#if-something-breaks). This isn't affiliated with Nintendo and comes with no warranty.

## What you need

- A Switch running [Atmosphere](https://github.com/Atmosphere-NX/Atmosphere) with an overlay menu already set up ([nx-ovlloader](https://github.com/ppkantorski/nx-ovlloader) plus Tesla Menu or [Ultrahand](https://github.com/ppkantorski/Ultrahand-Overlay), [guide here](https://consolemods.org/wiki/Switch:Overlay_Apps)).
- Original, V2 or OLED (OLED is untested). **The Switch Lite can't work**: it has no video output at all.
- Firmware 3.0.0 or newer. Joy-Con Support needs 7.0.0 or newer.
- A display that takes **DisplayPort over USB-C** ("DP Alt Mode") at 1080p or 720p. DisplayLink, HDMI and charge-only ports won't work.

## Install

1. Download the zip and extract it.
2. Drag the `atmosphere` and `switch` folders onto the root of your SD card. Say yes to merging.
3. Put the card back and boot.

On a Mac, be careful: Finder likes to *replace* folders instead of merging them, which would wipe your existing `atmosphere` folder. Hold Option while dropping and choose Merge.

**Coming from 1.0.0?** Delete `atmosphere/contents/420000000007E51C/` as well. While it's there and set to start at boot, the new version stays off.

## Using it

1. Open your overlay menu (usually L + D-pad down + right stick click) and pick **Switchlens**.
2. Plug in the display.
3. Turn on **AR Display**.

**AR Display** off gives the screen back to the console without unplugging. **Joy-Con Support** is on by default: while AR is on, Joy-Cons on the rails show up as one wireless Pro Controller, which is what gets Mario Kart 8 Deluxe working.

If the picture doesn't come up, the card at the top says why:

| Status | What it means |
|---|---|
| Docked | The console is using the port for a dock. |
| Not a display | It didn't start a video link: a charger, a USB hub, or a screen without DP Alt Mode. |
| Display not ready | Turn the display on, then replug it or toggle AR. |
| Could not switch | The console refused. Toggle AR off and on. |
| Not supported | Switch Lite, or firmware below 3.0.0. |
| USB-C not available | Reboot, then check the log. |
| Old version selected | A 1.x install is still set to start at boot. Turn off **Use old version** and reboot. |

## Things that don't work (yet)

- **No NFC through Joy-Con Support.** The virtual controller can't carry it. To scan a real amiibo, try sliding the right Joy-Con off the rail so it connects wirelessly like normal (untested with this). If it still won't scan, check whether emuiibo emulation is on, since it grabs all NFC.
- No gyro. Leave `controller.flag` at `0` or `1`; the other values are unfinished experiments.
- No HD rumble or IR camera through Joy-Con Support.

## If something breaks

- **Turn it off:** on a PC, rename `atmosphere/contents/420000000007E51D/flags/boot2.flag` to `boot2.flag.disabled`.
- **Freezes around sleep:** make an empty file called `switch/switchlens/no_psc.flag` and reboot.
- **Remove it:** delete `atmosphere/contents/420000000007E51D/`, `switch/.overlays/switchlens.ovl` and `switch/switchlens/`.

If you [open an issue](https://github.com/Fireball122/switchlens/issues), tell me your firmware, Atmosphere version, Switch model and display, and attach `switch/switchlens/log.txt` and `log_prev.txt` (plus anything new in `atmosphere/fatal_reports/` or `crash_reports/`).

## Building it yourself

You need devkitPro (devkitA64, libnx, switch-tools), Python 3 and [libtesla](https://github.com/WerWolv/libtesla).

```
python build.py all --libtesla /path/to/libtesla
python build.py zip
tests/run.sh        # Linux or WSL, needs g++
```

The tests run the real module against a fake console (slow displays, docks, chargers, unplugging mid-connect, sleeping at any moment). They can't prove real hardware behaves the same way.

How the USB-C trick works is written up in [docs/how-it-works.md](docs/how-it-works.md). The `probes/` folder is the throwaway code I used to figure it out.

## Credits

Built on [libnx](https://github.com/switchbrew/libnx), [libtesla](https://github.com/WerWolv/libtesla), Atmosphere and the Switchbrew docs.

GPL-2.0-or-later, see [LICENSE](LICENSE).
