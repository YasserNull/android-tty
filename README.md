# Android TTY

---

## What is Android TTY?

**Android TTY** adds a **real terminal to Android**. It runs from the recovery, full screen, with root access and an on-screen touch keyboard.

The terminal does not need Android to boot and does not need an app. It runs directly on the recovery kernel.

## The Idea

The main idea is to have a terminal on an Android phone that is independent of the system, like a TTY on Linux, and that you can reach even when Android does not work.

### Dual Boot

The terminal does not replace the stock recovery, because the project adds **dual boot**: entering recovery shows a menu where you choose the terminal or the stock recovery. The same idea can grow into multi-boot and run other systems, **without touching the original Android system**.

### Not Tied to One Device

The project is meant to be dynamic: it takes the recovery image of a device, adds the terminal and the boot menu to it, and keeps the stock recovery inside.

> [!NOTE]
> The project is under development. The terminal and dual boot work, and have only been tested on the Samsung Galaxy Note10 Lite. The build currently rejects images from devices without a device profile.

## How Could This Project Be Useful?

These are only suggestions for what the project might be useful for. They are not included features, they have not been tested, and some may turn out not to be possible on every device.

- **Running Linux directly**: perhaps starting a Linux distribution on the phone without Android running underneath.
- **Running another system**: perhaps starting a different system through the multi-boot menu, next to the stock recovery.
- **Turning the phone into a server**: perhaps reusing an old phone as a small server.
- **Rescue and backup**: perhaps copying files or repairing partitions when Android does not boot.

What is possible depends on the kernel, drivers and SELinux policy of the device. For example, network sockets and `chroot` are denied on the tested device, so a server or a Linux distribution would need a solution for that first.

Only the terminal is included now.

## How Does It Work?

```text
Bootloader
   └── Recovery kernel
          └── Stock init
                 └── Boot menu  <── Supervisor
                        ├── TTY      : root terminal
                        ├── Recovery : stock recovery
                        └── ...      : other systems
```

1. **Patching**: the recovery image is unpacked, the terminal and boot menu are added to the ramdisk, and the image is packed again. The kernel and the stock recovery files stay the same, except `init.rc`, which is edited to show the menu first.
2. **Booting**: the stock `init` starts as usual and runs the menu before the recovery.
3. **Choosing**: the menu draws on the framebuffer and reads touch and keys from `/dev/input`. If nothing is chosen within 10 seconds, the stock recovery starts.
4. **Running the terminal**: a BusyBox root shell starts with colors, UTF-8 and programs such as `vi`, `less` and `top`. `exit` returns to the stock recovery.
5. **Monitoring**: the menu and the terminal keep sending a signal to the supervisor. If it stops, the stock recovery starts.

To learn more, see [How Android TTY works](docs/how_android_tty_works.md).

## Boot Protection

The boot menu and the supervisor are written in **Rust**, because they run at the most sensitive stage. Rust prevents many memory errors that cause crashes, and both are designed to return to the stock recovery instead of hanging. The terminal itself is written in C and runs under the Rust supervisor.

- **Automatic return**: if the menu or the terminal crashes or stops responding, the stock recovery starts.
- **Independent deadline**: if the supervisor itself fails, `init` starts the stock recovery.
- **File checks**: the SHA-256 of the menu and terminal files is checked before they run.
- **Image checks**: no image is created if the ramdisk is larger than the bootloader allows, or if any test fails.
- **No automatic flashing**: the project never writes to a partition by itself.

> [!WARNING]
> This lowers the risk of a **Bootloop** or **Hard Brick** but does not remove it. Protection starts after `init` runs, so it does not cover bootloader or kernel failures, or wrong commands typed in the terminal. Always keep the stock recovery and a restore method that you have tested.

## Building from Source

### Requirements

- Linux on ARM64 (AArch64), on a phone or a computer. An x86-64 PC needs an ARM64 virtual machine or container, which has not been tested yet
- Python 3, make and pkg-config
- `aarch64-linux-gnu-gcc` with static libc
- Rust and Cargo
- Static FreeType, DejaVu Mono fonts and the xterm-256color terminfo
- SETools (`sesearch`)

Put these two files in the project folder:

| File | Source |
|---|---|
| `recovery.img` | Stock recovery from the firmware of your device |
| `libmagiskboot.so` | From `lib/arm64-v8a` in the Magisk APK, with execute permission |

### Building the Image

```sh
python3 tools/prepare_terminal_deps.py
python3 tools/prepare_busybox.py
python3 tools/build_dualboot.py recovery.img
```

The first two commands are needed only once. The image is generated at:

```text
recovery-dualboot.img
```

The build runs all tests first and never changes `recovery.img`. To run the checks without creating an image, add `--validate-only`.

### Building on the Phone

You can build directly on an Android phone with [Termux](https://termux.dev). The phone is already ARM64, so no cross-compiling is needed, and `libmagiskboot.so` from the Magisk APK runs as it is. The project was built this way.

1. Install Debian 13 in Termux and open it:

```sh
pkg install proot-distro
proot-distro install debian
proot-distro login debian
```

2. Install the requirements inside Debian:

```sh
apt update
apt install git python3 build-essential pkg-config cargo rustc \
  libfreetype-dev libpng-dev libbrotli-dev libbz2-dev zlib1g-dev \
  fonts-dejavu-core fonts-dejavu-mono setools
```

3. Get the project, put `recovery.img` and `libmagiskboot.so` in its folder, and make the second one executable:

```sh
git clone https://github.com/YasserNull/android-tty
cd android-tty
chmod +x libmagiskboot.so
```

4. Run the build commands from [Building the Image](#building-the-image).

> [!NOTE]
> Build inside Debian, not in Termux itself, because the project needs static Linux libraries. Root is not needed for building.

## Modifying the Project

| To change | Edit |
|---|---|
| Menu appearance and labels | `src/dual-boot/display.rs` |
| Menu options and timeout | `src/dual-boot/lib.rs` |
| Touch and key handling in the menu | `src/dual-boot/input.rs` |
| Starting a system and monitoring it | `src/dual-boot/menu.rs` and `src/dual-boot/supervisor.rs` |
| `init` services | `src/dual-boot/init.dualboot.rc` |
| Touch keyboard layout | `src/touch_keyboard.c` |
| Terminal colors, fonts and drawing | `src/terminal.c` |
| Terminal files and programs | `tools/build_tty.py` |
| Font size, margins and device values | `tools/devices/` |

### Adding a System

1. Add an option to `Choice` in `lib.rs` and its label in `display.rs`.
2. Give the option an exit code in `menu.rs`, and start it in `supervisor.rs`.
3. Add its files to the image in `tools/build_dualboot.py`.
4. Make it send the monitoring signal, as described in [How Android TTY works](docs/how_android_tty_works.md#monitoring-signal).

### Adding a Device

1. Copy the file in `tools/devices/` and set the values of your device.
2. Set `PROFILE` in `tools/build_dualboot.py` to the new file.
3. Build. The checks stop with the reason if the kernel, the SELinux policy or the image format is not supported.

> [!CAUTION]
> The ramdisk limit depends on the bootloader. A wrong value can cause a **Bootloop**.

## Troubleshooting

### 1. Test in the Emulator

Try the image in **QEMU** before flashing it. The patched ramdisk runs with a generic ARM64 Linux kernel, because the phone's kernel does not run in the emulator:

```sh
qemu-system-aarch64 -M virt -cpu cortex-a72 -m 1024 \
  -kernel vmlinuz -initrd ramdisk.cpio \
  -append "console=ttyAMA0 androidboot.hardware=<hardware> androidboot.boot_recovery=1" \
  -device virtio-gpu-pci,xres=1080,yres=2400 \
  -device virtio-keyboard-pci -device virtio-multitouch-pci \
  -serial file:boot.log
```

The kernel must support the virtio display and input devices, or their modules must be added to the ramdisk.

The emulator shows errors in the menu, `init`, SELinux and the terminal. It does not show bootloader problems, display and touch driver problems, or limits of the phone's kernel.

### 2. Read the Logs

Every step and the reason for every error is written to the kernel log with the `dualboot:` prefix.

- **Emulator**: in `boot.log`.
- **Phone**: in `/cache/recovery` after entering the stock recovery. Reading it needs root.

```sh
grep "dualboot:" /cache/recovery/last_kmsg
```

A normal start looks like this:

```text
dualboot: menu shown
dualboot: menu result Tty after Touch(1)
dualboot: tty: terminal 60x42 ready
dualboot: tty: touchscreen: /dev/input/event1
```

To find what SELinux denied:

```sh
grep "avc:.*denied" /cache/recovery/last_kmsg
```

### 3. Find the Cause

| What you see | Where to look |
|---|---|
| Bootloop or stuck on the logo, no log | Ramdisk size, or the bootloader and image verification |
| Stock recovery starts without the menu | The last `dualboot:` message about the display or input |
| The menu appears but the terminal does not start | `dualboot: TTY` and `avc: denied` messages |
| Works in the emulator but not on the phone | Differences between the two kernels |

After a fix, test in the emulator first, then on the phone.

## License

The project is licensed under the [GPLv3](LICENSE).

## Donate

You can support the project via [Ko-fi](https://ko-fi.com/yassernull).
