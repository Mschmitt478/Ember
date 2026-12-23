import json
import struct
import tempfile
from pathlib import Path
import unittest

from character_smoke import HEADER
from solo_playtest import (archive_order, copy_client_input, partition_tables,
                           parse_srpgen, regex_casefold, seed_sql, valid_dbc)
from db_smoke import SmokeError
import re


class SoloPlaytestTests(unittest.TestCase):
    def test_client_and_server_definitions_are_distinct(self):
        client, server = partition_tables()
        self.assertEqual(len(client) + len(server), 21)
        self.assertIn("Map", client)
        self.assertIn("CharStartSkills", server)
        self.assertNotIn("Map", server)

    def test_actual_layout_required(self):
        blob = HEADER.pack(b"WDBC", 1, 2, 8, 1) + bytes(8) + b"\0"
        self.assertTrue(valid_dbc(blob, blob))
        self.assertFalse(valid_dbc(blob[:-1], blob))
        self.assertFalse(valid_dbc(blob + b"\0", blob))
        other = HEADER.pack(b"WDBC", 1, 1, 4, 1) + bytes(4) + b"\0"
        self.assertFalse(valid_dbc(other, blob))

    def test_patch_overlay_order(self):
        with tempfile.TemporaryDirectory() as d:
            p = Path(d)
            for name in ("PATCH-3.MPQ", "patch.mpq", "dbc.MPQ", "patch-10.mpq", "texture.mpq", "patch-2.mpq"):
                (p / name).touch()
            self.assertEqual([x.name for x in archive_order(p)],
                             ["dbc.MPQ", "patch.mpq", "patch-2.mpq", "PATCH-3.MPQ", "patch-10.mpq"])
            (p / "DBC.mpq").touch()
            with self.assertRaises(SmokeError):
                archive_order(p)

    def test_regex_matches_only_table_paths(self):
        pattern = regex_casefold("DBFilesClient") + r"[\\/](?:" + regex_casefold("Map") + ")" + regex_casefold(".dbc")
        # Match archive paths case-insensitively, including literal MPQ separators.
        self.assertIsNotNone(re.fullmatch(pattern, r"DBFilesClient\Map.dbc"))
        self.assertIsNotNone(re.fullmatch(pattern, "dbfilesclient/MAP.DBC"))
        self.assertIsNone(re.fullmatch(pattern, r"..\DBFilesClient\Map.dbc"))
        self.assertIsNone(re.fullmatch(pattern, r"DBFilesClient\Map.dbc.exe"))

    def test_missing_client_table_fails_closed(self):
        with tempfile.TemporaryDirectory() as d:
            source = Path(d) / "source"
            source.mkdir()
            with self.assertRaises(SmokeError):
                copy_client_input(source, Path(d) / "copy", "dbc")

    def test_generated_salt_preserves_leading_zeroes(self):
        salt, verifier = parse_srpgen(json.dumps({"username":"EMBERLAB", "salt":"0xABCD", "verifier":"abc12"}))
        self.assertEqual(salt, "ABCD".zfill(64))
        self.assertEqual(verifier, "0xabc12")
        sql = seed_sql(salt, verifier)
        self.assertIn("UNHEX(", sql)
        self.assertIn("Emberwalker", sql)
        self.assertIn("0xabc12", sql)
        with self.assertRaises(SmokeError):
            parse_srpgen(json.dumps({"username":"wrong", "salt":"ab", "verifier":"21"}))
        with self.assertRaises(SmokeError):
            seed_sql("invalid", verifier)
        with self.assertRaises(SmokeError):
            parse_srpgen(json.dumps({"username":"EMBERLAB", "salt":"ab", "verifier":"0"}))


if __name__ == "__main__":
    unittest.main()
