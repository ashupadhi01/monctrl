# monctrl

Switch a DDC/CI monitor's picture mode between **Custom** and **Cinema** from the
command line. The monitor exposes picture mode as the vendor-specific VCP code
`0x15`:

| Mode   | VCP 0x15 value |
|--------|----------------|
| Custom | `0x0B`         |
| Cinema | `0x30`         |

The value is not listed in the monitor's DDC capabilities string, so `monctrl`
speaks the DDC/CI protocol directly over `/dev/i2c-N`; it does not depend on
`ddcutil`.

## Files

- `src/monctrl.c` → `monctrl` executable (C, no dependencies beyond libc)
  - finds the connected/enabled external display via `/sys/class/drm/*/ddc`
    (no hardcoded I2C bus number),
  - reads/writes VCP `0x15` using DDC/CI `Get VCP` / `Set VCP`, with retries and
    read-back verification,
  - prints the resulting mode (`custom`, `cinema`, or `unknown`).
- `udev/60-monctrl-i2c.rules` — grants the active local user (logind `uaccess`)
  read/write access to `/dev/i2c-N` buses under display controllers, so no root
  is needed at runtime.

## CLI

```sh
monctrl get              # custom | cinema | unknown
monctrl set cinema       # or: monctrl set custom | 0x30
monctrl toggle           # custom <-> cinema (other/unknown -> cinema)
monctrl -v get           # diagnostics: bus, connector, raw value
monctrl --bus 5 get      # override auto-detection (also MONCTRL_BUS=5)
```

`install.sh` puts the binary in `~/.local/bin/monctrl` (make sure
`~/.local/bin` is in your `PATH`).

## Install / uninstall

```sh
./install.sh              # builds, installs binary, installs udev rule via sudo
# or, using a GUI polkit prompt for the udev step:
SUDO=pkexec ./install.sh
```

```sh
./uninstall.sh            # add SUDO=pkexec if needed
```

## Notes

- Tested on Ubuntu 26.04, GNOME 50.1, AMD amdgpu HDMI DDC bus.
- DDC/CI reads/writes take ~50 ms each; a toggle (read → set → verify read)
  takes roughly 150–250 ms.
