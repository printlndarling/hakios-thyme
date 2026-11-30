# Upstream bootloaders on thyme

Reviewed the latest default branches on 2026-11-30. Keep the verified ABL → Mu-Silicium → thyme `xnuloader` →
XNU path as the baseline. OpenDuet is a candidate for a smaller RAM-boot shim. U-Boot is a candidate for
recovery and image loading once a thyme profile exists.

## OpenCore 0.7.0 and OpenDuet

- [`f6ce870`](https://github.com/oosexgang/xnu-opencore/commit/f6ce870d39b4f38bdafbb49fa5cf1804f4cf0afb) is the
  only commit. The host tools read an Android device dump, generate `board.dts` and `soc.dtsi`, and validate
  `EFI/OC/config.plist`. The plist selects assets and sets XNU boot arguments and RAM-disk settings. The stock
  DTB retained for ABL is a separate input. SM8250 detection exists, and the device list omits thyme. Use the
  generator to compare device-tree properties with our verified profile. Keep the local loader, drivers, XNU
  8796.121.2 and matching root images. Upstream auto-discovery looks for a different kernel layout, including
  `xnu-12377-hakios`. [EFI layout][oc-config] · [Board generator][oc-board] · [Kernel discovery][oc-kernel]
- LLVM builds a relocatable ARM64 image. ABL enters it as a Linux kernel with a DTB in `x0`. OpenDuet maps RAM
  and reservations, enters EL1, copies XNUP to `0xF0000000`, and starts `loader.efi` from the container. The
  packer gzips OpenDuet and XNUP. Header v0/v1 append the DTB, v2 carries a DTB section, and v3/v4 use the
  device's `vendor_boot` DTB path. Its EFI surface covers memory, ABL's framebuffer via GOP, and PSCI reset. Key
  reads return `EFI_NOT_READY`. Storage and USB device protocols need separate implementations.
  `ExitBootServices` returns success without a service teardown. [OpenDuet][duet] · [Image packer][duet-pack]
- The OpenCore-style picker runs in **OpenLaunchd**, after XNU mounts its RAM disk. Its countdown, labels and
  menu presentation can inform a firmware UI. The host `boot --secs` flow expects a timed return with a write to
  `logdump`. Use the local no-flash loader and capture policy for any thyme RAM experiment.
  [OpenLaunchd][launchd] · [Host boot command][oc-boot]

## HakiOS UEFI and U-Boot

- [`93e98ee`](https://github.com/oosexgang/hakios-uefi/commit/93e98ee8f8b9ca42f43dbbfd91b10566ba8d328c) adds
  FAT32 SD loading. The 15-commit history includes earlier Redwood USB work and a move to board profiles. The
  latest tree is an overlay for pinned U-Boot v2026.07 with a template profile. A thyme profile would have to
  prove the stock ABL handoff, RAM and reserved regions, display and keys, SPMI, UFS and the DWC3 gadget
  controller. [Board guide][ub-board] · [History][ub-history]
- `hakios load` takes the previous loader's RAM disk, a memory address or a USB fastboot download. It checks
  HKUB entry bounds and CRCs, optionally imports an environment and places XNUP in RAM. `hakios boot` calls
  `bootefi` on the loader. FAT32 SD is an optional board path. `hakios sum` reads and hashes named partitions on
  exposed block devices. The bundled menu starts HakiOS, loads SD, opens a shell or shows board info and resets.
  There is no Android handoff in it, and the current command table has no earlier `slot` or `bootloader`
  command. HKUB CRCs and partition hashes check integrity. An installed boot path still needs the stock ABL/AVB
  trust and rollback rules verified on thyme. [Loader command][ub-load] · [Default environment][ub-env]
- The USB gadget exports the HakiOS EFI protocol `0ebd8a1f-88b5-4b1e-a659-8d79f2942b31`. The current thyme
  loader looks up Qualcomm's `d9d9ce48-44b8-4f49-8e3e-2a3b927dc6c1` GUID. Reusing upstream recovery needs an
  explicit protocol adapter and a tested controller release before XNU takes over. HDB remains an XNU/userland
  transport and needs its own LAN and USB regressions. [EFI USB][ub-usb] ·
  [Local loader](../../../xnuloader/loader.c)

## What the experiments establish

Both upstream firmware paths started the current single-core XNU 8796.121.2 QEMU build and completed the
RAM archive regression, including xattrs and recovery of the previous archive slot. The OpenCore sample plist validated. Host packing checks
decoded the ARM64 image and XNUP and confirmed DTB placement for Android headers v0–v4. The bare OpenDuet CI
check reached MMU setup. A separate payload run used the local QEMU loader and an XNUP container. The pinned
U-Boot overlay was built with an isolated QEMU profile and booted the same payload via HKUB. Flipping a payload
byte in a second HKUB stopped it at the CRC check before EFI. These runs used no phone or phone disk.

| Thyme work | Decision |
| --- | --- |
| RAM Edition | Keep Mu-Silicium as the verified path. Use a separate OpenDuet RAM image only after confirming thyme's DTB, framebuffer, memory reservations and recovery/reset. Test Android return and an unchanged `logdump` before expanding scope. |
| CPU0, eight cores and deep sleep | Native UFS reads already bypass CPU0 with `ufs_native=1`. CPU0 still handles remaining firmware services and kernel return. OpenDuet's PSCI reset does not implement CPU bring-up or suspend. Release CPU0 after validating storage, PMIC/charging telemetry, DWC3 and watchdog ownership, then test all eight XNU CPUs together and PSCI suspend/resume with the broadcast timer, context restore and cluster votes. [Power validation](power-validation.md) |
| Installed Edition | Reuse HKUB packaging and readback ideas where useful. Keep the local native UFS and guarded `darwin` writers. The QEMU results do not establish real UFS LUN/DMA handoff, persistence, or verified Android return from an installed slot. [Install gates](../../../docs/install-safe.md) |

## Android/HakiOS Boot Manager

The selector has to run **before either OS**. Start on Android with a **five-second** countdown. Volume keys
select and the power key confirms. On timeout, or if display, input or HakiOS validation fails, use the stock
Android path. Prove the original ABL/AVB handoff and thyme's PM8150 keys separately in a RAM experiment. Arm a
watchdog before HakiOS handoff and make each HakiOS selection a one-attempt state. Verify that a crash or reset
before the success milestone reaches Android without a computer or a boot loop. Keep the original Android slot
available throughout the authorized install and recovery tests.

[oc-config]: https://github.com/oosexgang/xnu-opencore/blob/f6ce870d39b4f38bdafbb49fa5cf1804f4cf0afb/Docs/Configuration.md
[oc-board]: https://github.com/oosexgang/xnu-opencore/blob/f6ce870d39b4f38bdafbb49fa5cf1804f4cf0afb/Library/OcBoardLib.py
[oc-kernel]: https://github.com/oosexgang/xnu-opencore/blob/f6ce870d39b4f38bdafbb49fa5cf1804f4cf0afb/Library/OcHakiosLib.py
[duet]: https://github.com/oosexgang/xnu-opencore/tree/f6ce870d39b4f38bdafbb49fa5cf1804f4cf0afb/Platform/OpenDuet
[duet-pack]: https://github.com/oosexgang/xnu-opencore/blob/f6ce870d39b4f38bdafbb49fa5cf1804f4cf0afb/Library/OcDuetLib.py
[launchd]: https://github.com/oosexgang/xnu-opencore/blob/f6ce870d39b4f38bdafbb49fa5cf1804f4cf0afb/Platform/OpenLaunchd/OpenLaunchd.c
[oc-boot]: https://github.com/oosexgang/xnu-opencore/blob/f6ce870d39b4f38bdafbb49fa5cf1804f4cf0afb/Platform/OpenCore/OpenCoreBoot.py
[ub-board]: https://github.com/oosexgang/hakios-uefi/blob/93e98ee8f8b9ca42f43dbbfd91b10566ba8d328c/docs/porting-a-board.md
[ub-history]: https://github.com/oosexgang/hakios-uefi/commits/93e98ee8f8b9ca42f43dbbfd91b10566ba8d328c/
[ub-load]: https://github.com/oosexgang/hakios-uefi/blob/93e98ee8f8b9ca42f43dbbfd91b10566ba8d328c/u-boot/files/cmd/hakios.c
[ub-env]: https://github.com/oosexgang/hakios-uefi/blob/93e98ee8f8b9ca42f43dbbfd91b10566ba8d328c/u-boot/files/board/hakios.env
[ub-usb]: https://github.com/oosexgang/hakios-uefi/blob/93e98ee8f8b9ca42f43dbbfd91b10566ba8d328c/u-boot/files/lib/efi_loader/efi_hakios_usb.c
