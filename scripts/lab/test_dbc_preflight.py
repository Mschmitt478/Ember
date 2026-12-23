# SPDX-License-Identifier: MPL-2.0
import importlib.util
from pathlib import Path
import tempfile
import unittest


MODULE = Path(__file__).with_name("dbc_preflight.py")
SPEC = importlib.util.spec_from_file_location("dbc_preflight", MODULE)
preflight = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(preflight)


class FixturePreflight(unittest.TestCase):
    def test_current_source_declares_all_service_inputs(self):
        actual = preflight.required_tables(preflight.REPO)
        self.assertEqual(sorted(set(actual)), actual)
        self.assertTrue({"Cfg_Categories", "AddonData", "ChrRaces", "Map"} <= set(actual))

    def test_missing_and_wrong_format_are_distinct(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "Valid.dbc").write_bytes(b"WDBC" + bytes(16))
            (root / "Wrong.dbc").write_bytes(b"WDC1" + bytes(16))
            (root / "Short.dbc").write_bytes(b"WDBC")
            self.assertEqual(
                preflight.check_fixtures(root, ["Valid", "Missing", "Wrong", "Short"]),
                ["Missing.dbc: missing or not a regular file",
                 "Wrong.dbc: not a complete WDBC header",
                 "Short.dbc: not a complete WDBC header"],
            )

    def test_non_file_is_not_a_fixture(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "Map.dbc").mkdir()
            self.assertEqual(preflight.check_fixtures(root, ["Map"]),
                             ["Map.dbc: missing or not a regular file"])

    def test_future_malformed_source_declaration_fails_closed(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            header = root / "src" / "login" / "DBCRequired.h"
            header.parent.mkdir(parents=True)
            header.write_text('std::array<std::string_view, 2> dbcs_required { "OnlyOne" };')
            with self.assertRaises(ValueError):
                preflight.required_tables(root)


if __name__ == "__main__":
    unittest.main()
