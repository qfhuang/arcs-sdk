# TF OTA Source Notes

TF mode is intentionally not implemented by this skill. The validated procedure in this skill is the Flash first-boot flow for `samples/subsys/uboot/app_only_trigger`.

Do not claim TF PASS unless a separate TF-specific skill or script stages the TF media, verifies host/device package integrity, captures serial logs, and records a PASS summary.
