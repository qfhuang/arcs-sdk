---
name: uboot-ota-board-verify
description: Use when working in this repository and the user wants real-board validation of the samples/subsys/uboot/app_only_trigger Flash OTA flow on arcs_evb, especially when first boot must run a full boot+app image and the app must request entry into boot/recovery OTA.
---

# U-Boot OTA Board Verify

This skill verifies the app-driven Flash OTA flow on a real `arcs_evb` board.

## Scope

- Boot source: `samples/subsys/uboot/recovery_basic`
- App source: `samples/subsys/uboot/app_only_trigger`
- Board: `arcs_evb`
- Supported source: `flash`
- Evidence root: `.cache/uboot_ota_board_verify`

TF mode is not part of this validated flow. Do not claim TF PASS from this skill.

## Core Rule

The first burn must be a full firmware image at `0x0`: boot padded to `0x40000`, then the app-only payload appended. The app must run first, save the OTA request, and reboot into boot. A boot-only first burn that reports `app invalid` is a verification-procedure failure, not an app OTA PASS.

## Workflow

1. Read `references/flash.md`.
2. Run:

```bash
bash .agents/skills/uboot-ota-board-verify/scripts/run_verify.sh --source flash
```

Optional overrides:

```bash
bash .agents/skills/uboot-ota-board-verify/scripts/run_verify.sh \
  --source flash --serial /dev/ttyACM0 --board arcs_evb
```

3. Read `summary.txt` in the run directory before reporting status.

## PASS Contract

Only report PASS when `summary.txt` says `status=PASS` and the evidence logs include:

- `APP-only OTA trigger sample running`
- `APP-only OTA source: flash`
- `APP-only OTA request saved, rebooting`
- `boot running...`
- `ota: src=0x30600000 size=0xfde4`
- `ota: txz update success`
- `ota: lifecycle updated, reboot`
- `APP-only OTA upgraded firmware running` after OTA and after a second reset
