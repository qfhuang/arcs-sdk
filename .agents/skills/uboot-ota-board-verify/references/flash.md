# Flash OTA First-Boot Verification

Use this reference only for `--source flash`.

## Correct Burn Model

The app must run before boot receives the OTA request:

1. Build a recovery boot configured to jump to the app slot at `0x30040000` on CP core.
2. Build the default app-only trigger payload.
3. Generate `ota.txz` from `samples/subsys/uboot/app_only_trigger/res/config.json`.
4. Create a full first-boot firmware by padding `boot.bin` to `0x40000` and appending the app payload.
5. Burn the full firmware to `0x0` and `ota.txz` to `0x600000` in one cskburn session.
6. Capture first boot: app logs first, then boot logs after the app reboots.
7. Reset once more and confirm the upgraded firmware still runs.

## Truth Checks

- App path is `samples/subsys/uboot/app_only_trigger`.
- App payload header load address is `0x30040000`.
- Full firmware burn address is `0x0`.
- OTA package burn address is `0x600000`.
- `CONFIG_SAMPLE_BOOT_OTA_FLASH_PACKAGE_SIZE` matches the generated `ota.txz` byte size.

## Required Serial Markers

- `APP-only OTA trigger sample running`
- `APP-only OTA source: flash`
- `APP-only OTA request saved, rebooting`
- `boot running...`
- `ota: txz update start`
- `ota: src=0x30600000 size=0xfde4`
- `ota: txz update success`
- `ota: lifecycle updated, reboot`
- `APP-only OTA upgraded firmware running`

## Common Failures

- `boot reason: app invalid`: boot-only or mismatched boot/app address was burned first.
- Missing app markers: the full first-boot image was not burned at `0x0` or the app payload is not appended at `0x40000`.
- Missing `ota: src=0x30600000`: `ota.txz` was not staged at flash offset `0x600000`.
- Package size mismatch: regenerate `ota.txz` and update the sample Kconfig if the static resource changes.
- Unicode decode errors during capture: treat serial logs as bytes, not UTF-8 text streams.
