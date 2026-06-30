#!/usr/bin/env python3

import re
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]


class BootStandaloneVenusaLayoutTest(unittest.TestCase):
    def test_venusa_reserves_sram_tail_for_boot_scratch(self):
        content = (ROOT / "cmake" / "boot_standalone.cmake").read_text(encoding="utf-8")
        match = re.search(
            r'if\(_BOOT_STANDALONE_SOC STREQUAL "venusa"\)\s+'
            r'list\(APPEND _BOOT_STANDALONE_REQUIRED_CONFIGS(?P<body>.*?)\)\s+endif\(\)',
            content,
            re.DOTALL,
        )

        self.assertIsNotNone(match)
        body = match.group("body")
        self.assertIn("CONFIG_HARTID=0", body)
        self.assertIn("CONFIG_MEM_SRAM_SIZE=0x0007F000", body)


if __name__ == "__main__":
    unittest.main()
