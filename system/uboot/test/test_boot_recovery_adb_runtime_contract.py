#!/usr/bin/env python3

import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
MAIN_C = ROOT / "src" / "main.c"
SYSLOG_C = ROOT / "src" / "syslog.c"


class BootRecoveryAdbRuntimeContractTest(unittest.TestCase):
    def test_recovery_adb_replays_start_marker_after_runner_attaches_uart(self):
        content = MAIN_C.read_text(encoding="utf-8")
        loop_pos = content.find("while (1) {")
        replay_pos = content.find("adb_start_marker_replay_count", loop_pos)

        self.assertGreaterEqual(loop_pos, 0)
        self.assertGreater(replay_pos, loop_pos)
        self.assertIn("BOOT_ADB_RUNTIME_RESULT_STARTED", content)
        self.assertIn("boot_adb_runtime_reason_string(adb_boot_info_raw)", content)
        self.assertIn("state=ready", content)

    def test_boot_syslog_pinmux_is_soc_specific(self):
        content = SYSLOG_C.read_text(encoding="utf-8")
        log_io_start = content.find("static void __log_io_config")
        self.assertGreaterEqual(log_io_start, 0)
        log_io_body = content[log_io_start:content.find("\n}", log_io_start)]

        self.assertIn("CONFIG_SOC_VENUSA", log_io_body)
        self.assertIn("CONFIG_BOOT_UART_TX_PIN", log_io_body)
        self.assertIn("CSK_IOMUX_PAD_A", log_io_body)


if __name__ == "__main__":
    unittest.main()
