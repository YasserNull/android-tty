# How Android TTY Works

This document describes the stages from patching the recovery image to running the terminal and returning to the stock recovery.

## 1. Patching the Recovery Image

A recovery image contains a kernel and a ramdisk, a small file system that runs from memory. The project changes only the ramdisk:

1. It backs up the stock image and unpacks it.
2. It checks the kernel configuration and the SELinux policy for what is needed.
3. It builds the terminal, the menu and the supervisor, and runs the tests.
4. It adds the files to the ramdisk and packs the image.
5. It unpacks the result again and compares it with the original. The image is accepted only if everything passes.

### Added Files

| File | Purpose |
|---|---|
| `/init.dualboot.rc` | Service definitions for `init` |
| `/dualboot/boot-supervisor` | Supervisor (Rust) |
| `/dualboot/boot-menu` | Boot menu (Rust) |
| `/dualboot/tty/` | Terminal, BusyBox and fonts |
| `/dualboot/tty.manifest` | SHA-256 list of the terminal files |
| `/system/etc/passwd` and `/system/etc/group` | Root user for the terminal |

The only stock file that changes is `init.rc`, in two places: it imports `init.dualboot.rc`, and the recovery service no longer starts by itself before the menu.

## 2. Booting

```text
Stock init
   ├── dualboot-deadline   : 6 second deadline
   └── dualboot-supervisor : supervisor
          ├── boot-menu    : menu
          └── tty          : terminal
```

The stock `init` starts as usual, then runs two services:

- **Deadline**: a separate service that does not depend on the project's executables. If it is not renewed and expires, the stock recovery starts.
- **Supervisor**: checks the SHA-256 of the menu and starts it.

## 3. Boot Menu

The menu draws directly on `/dev/graphics/fb0` and reads touch and keys from `/dev/input`. Devices and the screen size are detected at runtime.

| Input | Action |
|---|---|
| Volume Up | Previous option |
| Volume Down | Next option |
| Power | Confirm |
| Touch an option and release | Start it |
| Both volume keys | Start the stock recovery |

If 10 seconds pass without confirming, the stock recovery starts even if TTY was highlighted.

## 4. Terminal

When TTY is chosen, the supervisor checks every terminal file and starts it.

- **Access**: it runs as root and can access partitions. No partition is mounted automatically.
- **Terminal**: libvterm handles commands and colors, and FreeType draws the fonts. BusyBox runs in a real PTY, so programs such as `vi`, `less` and `top` work.
- **Touch keyboard**: a letter layer and a symbol layer. Shift, Ctrl and Alt apply to the next key, and pressing Shift twice locks it. Holding a key repeats it.
- **USB keyboard**: detected every second, so it can be connected at any time.
- **Scrolling**: drag above the keyboard.

The terminal has its own mount namespace, so a partition mounted inside it is unmounted on exit. `/root` and `/run` are in memory only, and their content is lost.

The stock SELinux policy is not changed, so it can deny some operations even to root.

### Leaving

| Method | Result |
|---|---|
| `exit` or both volume keys | Start the stock recovery |
| `reboot` | Reboot |
| `poweroff` | Power off |

Leaving also stops every command running in the background.

## 5. Monitoring and Automatic Return

The menu and the terminal keep sending a signal to the supervisor, which renews the `init` deadline.

| Event | Result |
|---|---|
| The menu or terminal does not start within 3 seconds | Stock recovery starts |
| The signal stops for 2 seconds | Stock recovery starts |
| The menu or terminal crashes | Stock recovery starts |
| The supervisor fails | `init` starts the stock recovery |
| The SHA-256 of a file is different | The file does not run and the stock recovery starts |

The signal comes from the terminal itself, not from the program running in it, so a long command or an idle session is not closed.

The deadline is 6 seconds, but `init` can delay its renewal, so returning can take about 11 seconds in the worst case.

`init` then starts the stock recovery with its original settings. The menu and terminal do not start again until the next boot.

### Monitoring Signal

The started program receives a Unix datagram socket on file descriptor 3. Each packet is 9 bytes: one type byte and a 64-bit little-endian sequence number that increases every time.

| Type | When |
|---|---|
| `R` | Once, when the program is ready, within 3 seconds |
| `H` | While running, at most 2 seconds apart |

A repeated number or an unknown packet ends the session. Send the signal from the main loop of the program, so that it stops when the program hangs.

## 6. Logs

Every stage writes to the kernel log with the `dualboot:` prefix:

```sh
grep "dualboot:" /cache/recovery/last_kmsg
```

## 7. Limits of the Protection

Protection starts when `init` runs the two services, so it does not cover:

- A bootloader that rejects the image.
- A ramdisk larger than the bootloader allows.
- A kernel crash or a driver that hangs.
- Wrong commands typed in the terminal.

## 8. What Differs Between Devices

| Part | Reason |
|---|---|
| Ramdisk space | Set by the bootloader |
| Display | Only fbdev works now, not DRM |
| SELinux policy | Differs by vendor and version |
| Kernel configuration | A needed feature such as PTY may be missing |
| Font size and margins | Depend on the screen size |

Device values are in `tools/devices/`. For the tested device, see the [SM-N770F notes](samsung_sm_n770f.md).
