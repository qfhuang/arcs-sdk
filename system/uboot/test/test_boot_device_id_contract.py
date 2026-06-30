#!/usr/bin/env python3

import re
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
MAIN_C = ROOT / "src" / "main.c"


def read_main() -> str:
    return MAIN_C.read_text(encoding="utf-8")


class BootDeviceIdContractTest(unittest.TestCase):
    def test_venusa_device_id_uses_efuse_and_aon_fallback(self):
        content = read_main()

        self.assertIn("venusa_device_id_str_get", content)
        self.assertIn("REG_AUTO_LOAD_02", content)
        self.assertIn("REG_AUTO_LOAD_03", content)
        self.assertIn("REG_AON_CHIP_VER", content)
        self.assertNotIn('strcpy(id_str, "n/a")', content)

        venusa_body = re.search(
            r"static const char \*venusa_device_id_str_get\(void\)(?P<body>.*?)\n}\n#endif",
            content,
            re.DOTALL,
        )
        self.assertIsNotNone(venusa_body)
        self.assertNotIn("trng_get", venusa_body.group("body"))
        self.assertNotRegex(venusa_body.group("body"), r"\\b0u\\s*,\\s*0u\\b")

    def test_blank_arcs_id_registers_still_build_non_empty_id(self):
        content = read_main()
        match = re.search(
            r"if \(\*id1 == 0 && \*id2 == 0\) \{(?P<body>.*?)\} else \{",
            content,
            re.DOTALL,
        )

        self.assertIsNotNone(match)
        body = match.group("body")
        self.assertRegex(body, r"(snprintf|sprintf)\s*\(\s*id_str")
        self.assertNotIn("trng_get", body)


if __name__ == "__main__":
    unittest.main()
