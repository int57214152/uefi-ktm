# ktm UEFI platform

Board: OnePlus Ace 6 (PLQ110, ktm, SM8750). Platform package:
`Platforms/OnePlus/ktmPkg`.

This repository is a fork of Project-Silicium/Mu-Silicium that adds the ktm
platform. The device repository is
[int57214152/UniXNU-ktm](https://github.com/int57214152/UniXNU-ktm); its
`board.toml` `[firmware]` section selects this checkout.

## Baseline and contents

- Base: Mu-Silicium `6b3d90b79e191e08171bfedd3980234a7e49d340` (Version 4.1),
  branch `ktm`.
- Core changes: BootShim container header, Qualcomm `PlatformPei`/`ShimLoader`
  entry arguments, Silicium SEC entry and exception handling.
- ktm package: `DeviceBuild.py`, `ktm.dsc`, `ktm.fdf`, configuration and memory
  map libraries, the boot manager, the UniXNU ramdisk driver and the USB log
  drivers.
- Resources: `Resources/Configs/ktm.toml` and two MuPatches diagnostics.

## Inputs that are not redistributed

`Binaries/ktm` (the board DXE and RAW driver set) must be extracted from this
phone's B-slot UEFI firmware. The requirement is recorded in the device
repository's `proprietary-files.txt`; no other device's binary drivers are
included here and no vendor binary is committed to this repository.

## Verified

- Host compilation and final volume module readback pass.
- The UniXNU menu boots on the device and accepts modal key input; see
  `docs/uefi.md` in the device repository for image hashes and scope.

## Not verified

- Scanout parameters beyond the inherited SimpleFb path (32 bpp, stride equal to
  width) and long duration scanout.
- Memory ownership after the ABL handoff and the exact firmware device tree.
- Kernel handoff from this firmware to XNU.

## Build entry

From the device repository, `scripts/package.sh` runs the packaging action and
passes this checkout as `--uefi`:

```sh
scripts/package.sh --os ipados-17.7.11-21H461 --uefi ../uefi-ktm
```

The board DXE and RAW set must exist under `Binaries/ktm` before the firmware
volume can be assembled.
