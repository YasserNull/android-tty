# Samsung Galaxy Note10 Lite (SM-N770F) Notes

Technical notes for this device. For a general description, see [How Android TTY works](how_android_tty_works.md).

| Property | Value |
|---|---|
| Chipset | Exynos 9810 |
| System | Android 13, build `N770FXXS9HXA3` |
| Kernel | 4.9.191 |
| Display | 1080x2400, fbdev |
| Image format | Android boot header v2 |

The values used for this device are in `tools/devices/samsung-sm-n770f.json`.

## Ramdisk Space

The bootloader places the ramdisk at `0x89000000`, then writes the device tree at `0x8A100000`. The space between them is 17,825,792 bytes, and the bootloader does not check whether the ramdisk exceeds it.

If the compressed ramdisk is larger, its end is overwritten and a **Bootloop** happens before any project code starts. The ramdisk is therefore compressed with xz instead of gzip, and the build rejects an image that does not fit.

Another bootloader version may use different addresses.

## Display

- Only `fb0` is used. `fb1` belongs to an external DisplayPort output.
- The display driver completes its information only after a mode set, and the kernel ignores a mode set equal to the current one. `FB_ACTIVATE_FORCE` is used for this reason.
- Nothing appears on the panel until `FBIOBLANK` unblanks it.
- The panel turns off when `fb0` is closed, and the stock recovery turns it on again.

## Network and Isolation

The kernel is built with `CONFIG_ANDROID_PARANOID_NETWORK`, so creating a network namespace fails with `ENOMEM`. The terminal therefore does not isolate the network or processes, and only uses its own mount namespace.

## SELinux

The device policy is not changed. The parts that matter to the terminal are:

| Allowed | Denied |
|---|---|
| Reading and writing partitions | Network sockets |
| Using `/dev/ptmx` and `/dev/pts` | Using a private devpts |
| Mounting over ramdisk folders | Mounting over `/dev`, `/proc` and `/sys` |
| Rebooting with `/system/bin/reboot` | `mknod` and `chroot` |

## Signature

- The patched image is not signed by Samsung and needs an unlocked bootloader.
- The project does not disable the AVB flags.
- MagiskBoot drops the last 16 bytes of the Samsung signature data, and the build restores them. This keeps the data but does not make the signature valid.

## Flashing

Convert the image to a file that Odin accepts, then flash it in the **AP** slot:

```sh
lz4 -B6 --content-size recovery-dualboot.img recovery.img.lz4
tar --format=ustar -cf recovery.tar recovery.img.lz4
```

> [!CAUTION]
> Keep the stock recovery of the same firmware version, and make sure your restore method works before flashing.

## Status

| Part | Status on the device |
|---|---|
| Menu, Power key and timeout | Works |
| Terminal and touch keyboard | Works |
| Returning to the stock recovery | Works |
| USB keyboard over OTG | Not tested |
