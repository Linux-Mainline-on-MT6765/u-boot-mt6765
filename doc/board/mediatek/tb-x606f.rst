.. SPDX-License-Identifier: GPL-2.0-or-later

Lenovo Tab M10 FHD Plus (TB-X606F)
=================================

The stock Little Kernel (LK) bootloader loads U-Boot from the Android
``boot`` partition as an ARM64 Linux Image. The Lenovo preloader and TEE
are unchanged. This U-Boot target has not been tested on hardware.

Build
-----

Use an AArch64 cross compiler::

    make CROSS_COMPILE=aarch64-linux-gnu- mt6765_lenovo_tb_x606f_defconfig
    make CROSS_COMPILE=aarch64-linux-gnu- -j$(nproc)

Android boot image
------------------

Use the Linux board DTB with the TB-X606F LK overlay applied. LK reads
this DTB from the end of the kernel section, adds memory reservations
and passes its address in ``x0``. Do not append U-Boot's control DTB;
``u-boot.bin`` already contains it.

LK searches the last 512 KiB for the DTB. Pad between the gzip stream
and the DTB if the kernel section would otherwise be shorter. In Bash,
with GNU coreutils, gzip, cpio and AOSP ``mkbootimg``, run::

    set -euo pipefail
    mkdir lk-boot
    dtb=lenovo-lk.dtb
    test "$(od --endian=little -An -tx4 -j56 -N4 u-boot.bin | tr -d ' ')" = 644d5241
    read -r magic fdt_size < <(od --endian=big -An -tu4 -N8 "$dtb")
    test "$magic" -eq $((0xd00dfeed))
    test "$fdt_size" -eq "$(stat -Lc %s "$dtb")"
    test "$fdt_size" -ge 40 && test "$fdt_size" -le $((512 * 1024 - 2047)) || exit 1
    test "$(stat -Lc %s u-boot.bin)" -le $((120 * 1024 * 1024))
    gzip -9n < u-boot.bin > lk-boot/kernel
    min=$((512 * 1024 - fdt_size))
    if test "$(stat -c %s lk-boot/kernel)" -lt "$min"; then
        truncate -s "$min" lk-boot/kernel
    fi
    cat "$dtb" >> lk-boot/kernel
    cpio --quiet -o -H newc </dev/null | gzip -n -9 > lk-boot/ramdisk.gz
    mkbootimg --header_version 1 --pagesize 2048 --base 0x40000000 \
        --kernel_offset 0x80000 --ramdisk_offset 0x11b00000 --tags_offset 0x7880000 \
        --cmdline 'bootopt=64S3,32N2,64N2' --kernel lk-boot/kernel \
        --ramdisk lk-boot/ramdisk.gz -o lk-boot/boot.img
    test "$(stat -c %s lk-boot/boot.img)" -le 33554432

The empty ramdisk keeps the ramdisk address nonzero. LK skips load
address setup if it is zero. U-Boot loads the real initrd from disk.

Before writing ``boot``, back up the original partition off the device
and verify that it can be restored over USB through the preloader.
Keep ``recovery`` and all other partitions unchanged. Do not use this
image on other MT6765 devices.

Booting Linux
-------------

U-Boot reads ``/boot/extlinux/extlinux.conf`` on ext4. It tries eMMC
``userdata`` first, then the first microSD partition if the first attempt
returns. Both controllers use the 26 MHz crystal. MMC writes and the
persistent environment are disabled.

Use a raw AArch64 ``Image`` and an external initrd. Omit ``FDT`` and
``FDTDIR`` so U-Boot uses LK's device tree. U-Boot updates its command
line and initrd addresses and adds ``tb_x606f.uboot=1`` to the command
line. Rebuild the Android boot image if Linux needs a different DTB.
U-Boot uses RAM from ``0x48000000`` up to, but not including,
``0x70000000``. The extlinux menu, kernel and initrd load at
``0x50000000``, ``0x52000000`` and ``0x58000000``. Keep the kernel below
80 MiB and the initrd below 128 MiB.

LK leaves the watchdog running. U-Boot sets it to reset after ten
seconds and services it until Linux starts. If both boot attempts
return, U-Boot resets.

The console uses the framebuffer and UART0 at 921600 baud (8N1), with
input from UART0 only. U-Boot also writes boot messages to ramoops if
both device trees describe the same console buffer.

Using the SoC support on other boards
-------------------------------------

Enable ``MT6765_LK_ARM64`` only if the stock LK enters U-Boot using the
ARM64 Linux boot protocol. Verify the image format and watchdog behaviour
on the device. Boards that boot through the ARM32 trampoline can leave
this option disabled.

Use the board's Linux DT for the hardware wiring. Set ``u-boot,lk-fdt``
in the U-Boot control DT to the reserved region where LK writes the
DTB. Choose a U-Boot memory range and load addresses that do not overlap
LK's reserved regions. The Lenovo control DT uses wiring from downstream
Linux commit ``948e84ec2991`` and the framebuffer and ramoops layout
from its LK overlay.
