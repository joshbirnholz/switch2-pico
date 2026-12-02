# Switch2-Pico for Decky Loader

Quick controls for the Switch2-Pico dongle from the Steam Deck's Quick Access
menu (Decky Loader), on a Steam Deck or any SteamOS / Linux machine with Decky.

* At the top, one button with the connected controller (battery icons) and
  the profile in use (its button, name and emulated controller); it opens
  the profiles. With no controller connected it shows just that, and opens
  Paired controllers.
* **Profile** for the connected controller type: a pop-up list with each
  profile's button and emulated controller. Pick one to use it; the pencil
  edits one (name, its button (moving it, or swapping it with the profile
  already there), emulated controller, button mapping, sticks, rumble,
  Mouse Mode, the gyro mouse, and Delete, which asks first); **Add a profile** makes a new
  one on a free button with that controller's defaults. Changes are saved
  right away.
* **Button mapping** for the connected controller: its extra buttons
  (Capture, C, GL / GR, the Joy-Con 2 SL / SR) in the panel, and **Show all**
  for every button; pick what each sends from a list with button icons.
  In Show all the changes apply together on leaving (**Save**, or Back on
  the controller); **Cancel** asks before discarding them.
* **Remap from the controller** (C + GL / GR or SL / SR) where available.
* **Quick Access menu from the controller**: a button mapped to **Quick
  Access Menu (Decky)** (here or on the configuration page) opens Steam's
  Quick Access menu, or closes it when it's open. The plugin asks the dongle
  for presses every 50 ms, and turns on the dongle's *Show additional Decky
  options* so the configuration page lists this output. Provisional.
* **Mouse Mode** for Joy-Con 2 (Xbox 360 and SInput profiles): on / off, speed, scrolling.
* **Gyro mouse** for Joy-Con 2 (Xbox 360 and SInput profiles, firmware
  0.21.0 or newer): on / off, speed, the buttons that turn it on and off and
  the ones that recenter it (a list of the controller's buttons; pick any
  number of them), mouse buttons on the Joy-Con, and inverted axes. Also in
  the profile editor.
* **udev rule and waking the PC**: on start the plugin installs the
  repository's `tools/70-switch2-pico.rules` as
  `/etc/udev/rules.d/70-switch2-pico.rules` (replacing an older copy), so
  Steam can read the dongle through hidraw in SInput and Switch 2 Pro modes and a button press
  on the controller can wake the PC from sleep. While the dongle's *Wake a
  sleeping PC from the controller* setting is on, it also turns on USB wake-up
  for the dongle that's plugged in, every hub above it and the USB controller,
  so waking works without replugging the dongle. While the setting is off, it
  turns the dongle's wake-up off (on some PCs an armed dongle wakes the PC as
  soon as it goes to sleep).
* **Steam missing the SInput controller**: when a controller connects, the
  dongle comes back on USB, and Steam sometimes opens the new device a moment
  before udev has given it access. Steam then can't open it and treats it as
  a generic gamepad (wrong button labels, Home doesn't work) until it
  restarts. The plugin watches Steam's log for this and makes the dongle's
  USB interface disappear and reappear, so Steam tries again, up to 5 times.
* **Test Microphone** (Pico 2 W, Pro Controller 2, SInput or Switch 2 Pro mode, supported
  firmware): a popup with live mic and playback levels. **Begin Recording**
  will record five seconds and play it through the controller’s headphones
  at reduced volume. The recording stays in dongle RAM and is discarded
  afterward. The popup will close automatically after playback. Cancel/Close
  will stop the test early. Close other apps using the
  dongle’s audio first; the test will leave the PC’s audio routing alone.
* **Motion server (DSU)**: the connected controller's gyro and accelerometer
  for emulators (Cemu, Dolphin, Ryujinx, the Yuzu / Citra forks...), which
  under Steam Input only see Steam's virtual controller. A cemuhook / DSU
  server on UDP port 26761 (settable; 26760 is SteamDeckGyroDSU's), with the
  controller in slot 0; in the emulator, add the DSU server 127.0.0.1 and
  that port. Motion only (buttons and sticks come through Steam Input). It
  reads the emulated controller's input reports from its hidraw node, next to
  Steam, so it works in SInput, DualSense (Edge), Switch Pro and Switch 2
  Pro modes (the Xbox 360 and GameCube adapter reports have no motion). In
  Switch 2 Pro mode it reads whichever report Steam asked for; the motion
  only flows while Steam (or another host program) has the controller open. Off by default.
* **Paired controllers**: pair a controller, forget one or all.
* **Reboot dongle**.
* **Firmware updates**: checks GitHub on start and once a day, and installs
  the update over USB.
* **Plugin updates**: checks for a newer version of itself the same way and
  installs it through Decky's own installer (as Decky's store does), which
  reloads the plugin.
* Notifications: a profile switch (C + Home), a firmware or plugin update
  found by the automatic check (Steam itself shows controller connects and
  low batteries). **Check for updates** shows its result under the button
  instead, with the Update buttons, until the plugin is opened again.

## How it talks to the dongle

Over USB, through the dongle's configuration interface ("Switch2-Pico
Config", the one the configuration page uses with WebUSB) and the same API
(`core/src/web_api.c`). The backend (`main.py`) uses Linux usbdevfs directly,
so it needs no extra Python packages; it runs as root (Decky flag `root`)
to install the udev rule and turn on USB wake-up. The interface is claimed only during each
request, so the configuration page in a browser can still be used (but not
at the same moment).

Firmware updates use `latest.json` and the `.uf2` files CI publishes to
GitHub Pages (`https://joshbirnholz.github.io/switch2-pico/fw/`), the same
ones the configuration page's Update button uses. CI also builds this plugin
and publishes it at `…/decky/` (`latest.json` with its version and SHA-256,
and `Switch2-Pico.zip`); the plugin compares that version with its own
(`package.json`), so bump `version` there for a release. Both are published
from the default branch.

## Install

1. Build (or take `Switch2-Pico.zip` from a release):
   ```sh
   pnpm install
   pnpm build
   ./package.sh          # -> out/Switch2-Pico.zip
   ```
2. On the Deck: Decky settings → enable **Developer mode**, then Developer →
   **Install Plugin from ZIP File** and pick `Switch2-Pico.zip`.

## Icons

Button icons are Kenney's [Input Prompts](https://kenney.nl/assets/input-prompts)
(CC0), embedded by `scripts/gen_icons.py` into `src/kenney.ts`:

```sh
python3 scripts/gen_icons.py /path/to/kenney_input-prompts
```
