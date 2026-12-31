# Half-Life for Analogue Pocket

A native port of Valve's **Half-Life** (1998) to the
[Analogue Pocket](https://www.analogue.co/pocket), built on the
[openfpgaOS SDK](https://github.com/openfpgaOS/openfpgaSDK) 1.3. The engine is
[Xash3D FWGS](https://github.com/FWGS/xash3d-fwgs) with
[hlsdk-portable](https://github.com/FWGS/hlsdk-portable) game code, running on
the RISC-V soft CPU. The openfpgaOS os30 GPU draws the world, models and effects
with its hardware geometry, depth and fragment units, and sound effects play on
the 32-voice hardware mixer.

This is a preview release (0.6.x). In the simulator's gameplay tests every
campaign map loads, and combat, saves and level transitions work; performance
on the Pocket is still being measured. The memory runs at 158.3 MHz, which has
only been tested on one Pocket; if yours crashes or shows picture errors, go
back to 0.6.0 (142.5 MHz) or 0.5.2 (95 MHz).

Game data is **not** included. You need your own copy of Half-Life, for
example the Steam version.

## Installing

1. Download `halflife-vX.Y.Z.zip` from the releases page and unzip it onto the
   root of the SD card, merging into `Assets/`, `Cores/` and `Platforms/`.
2. Convert your game data into one archive. On a computer with Python 3, clone
   this repository and point it at your `valve` folder (Steam on Linux:
   `~/.local/share/Steam/steamapps/common/Half-Life/valve`):

   ```sh
   make -C src/halflife prepare-data VALVE=/path/to/Half-Life/valve
   ```

   This writes `build/game-data/hlvalve.pak` and leaves your installation
   unchanged.
3. Copy `hlvalve.pak` to `Assets/halflife/common/` on the SD card.

The core appears under **openFPGA → Half-Life**.

## Controls

L1 and R1 are modifiers, and Select adds the extra actions Half-Life needs.

| Button | Alone | With L1 | With R1 | With Select |
| --- | --- | --- | --- | --- |
| D-pad Up/Down | Walk forward/back | | | Look up/down |
| D-pad Left/Right | Turn | Strafe | | Turn |
| A | Fire | | Look up | Alternate fire |
| B | Use | | Look down | Last weapon |
| X | Jump | | Next weapon | Flashlight |
| Y | Crouch | | Previous weapon | Reload |
| L / R | | | | Previous/next weapon |
| Start | Pause menu | | | Quicksave |

On a controller in the dock, the left stick walks and strafes, the right stick
looks, R2 fires, L2 is alternate fire, R3 selects the last weapon and L3 locks
crouch. The left stick also moves through the menus. Quickload is in the menu
(Load Game).

An Xbox Wireless Controller works the same way without the dock, through a
ChisLink on the link port. It connects by itself after the start, which can take
30 seconds. The first time, hold its pair button until the light blinks fast.
View is Select and Menu is Start; the letter buttons keep their letters.

A keyboard and a mouse in the dock work as well, in any USB port.

## Resolution

**Options → Video → Resolution** offers 320x240 (the default), 512x480 and
640x480. The higher ones are sharper but slower. In simulation, 640x480 lost 10
to 17% of the frame rate in two fights and 41% in a quiet room; 512x480 lost 5
to 12% and 29%. The setting is kept with your saves.

## Saves

Saves and settings are kept on the SD card under `Saves/halflife/`, in two
alternating banks, so a failed write never loses the previous save. About three
or four large saves fit. When space runs out, the oldest automatic save is
removed first; saves you made are never removed. Quit from the game's menu to
finish saving.

## Building

```sh
make -C src/halflife fetch    # clone Xash3D FWGS and hlsdk-portable
make build   CORE=halflife    # Pocket ELF and SD-card tree
make test    CORE=halflife    # host and simulator tests
make package CORE=halflife    # release ZIP in releases/pocket/ (no Valve data)
```

`make package` needs a passing gameplay sweep and RTL check for the exact ELF
(`make -C src/halflife gpu-qualify`, which uses the data from `prepare-data`).

This repository is a fork of the openfpgaOS SDK. The game lives in
`src/halflife/`; `src/sdk/`, `src/apps/`, `scripts/`, `tools/qsim/` and
`runtime/` come from the SDK. See [GETTING_STARTED.md](GETTING_STARTED.md),
and [src/halflife/README.md](src/halflife/README.md) for the port's internals.

## License

Xash3D FWGS is GPL-3.0 and hlsdk-portable is under the Half-Life SDK license;
see `NOTICE` and `LICENSES/`. The SDK and the openfpgaOS runtime are
Apache-2.0. Each release ZIP includes the corresponding engine source.
Half-Life is a trademark of Valve Corporation; this port is not affiliated
with or endorsed by Valve.
