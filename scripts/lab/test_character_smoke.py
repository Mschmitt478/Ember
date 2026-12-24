# SPDX-License-Identifier: MPL-2.0
import tempfile
import unittest
from pathlib import Path

import db_smoke
from character_smoke import DB_USER, HEADER, empty_table, write_character_profile
from fusion_smoke import SERVICES, read_template

REPO = Path(__file__).resolve().parents[2]


class CharacterSmokeTest(unittest.TestCase):
    def test_dummy_row_is_removed_without_changing_record_layout(self):
        sample = HEADER.pack(b"WDBC", 1, 2, 8, 4) + bytes(8) + b"\0aa\0"
        self.assertEqual(empty_table(sample), HEADER.pack(b"WDBC", 0, 2, 8, 1) + b"\0")
        with self.assertRaises(db_smoke.SmokeError):
            empty_table(sample[:-1])
        with self.assertRaises(db_smoke.SmokeError):
            empty_table(b"WDC1" + sample[4:])

    def test_only_discovery_and_character_are_enabled_and_use_loopback(self):
        with tempfile.TemporaryDirectory() as directory:
            work = Path(directory)
            profile = read_template(write_character_profile(REPO, work, work / "dbcs", "a" * 48))
            self.assertEqual([s for s in SERVICES if profile[s].getboolean("active")],
                             ["mdns", "character"])
            character = (work / "character.conf").read_text(encoding="utf-8")
            self.assertIn("defer_zone_placement = 0", character.split("[dbc]")[0])
            self.assertEqual(character.count("127.0.0.1"), 2)
            mysql = read_template(work / "mysql.conf")["mysql.db.login"]
            self.assertEqual(mysql["host"], "127.0.0.1")
            self.assertEqual(mysql["database"], "ember_login")
            self.assertEqual(mysql["username"], DB_USER)
