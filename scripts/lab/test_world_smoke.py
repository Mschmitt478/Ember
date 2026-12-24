# SPDX-License-Identifier: MPL-2.0
import struct
import tempfile
import unittest
from pathlib import Path

from fusion_smoke import SERVICES, read_template
from world_smoke import ABSENT_MAP, HEADER, MAP_ID, PORT, make_world_profile, synthetic_map
from dbc_preflight import REPO


class WorldSmokeTest(unittest.TestCase):
    def test_fixture_only_changes_id_and_instance_type(self):
        strings = b"\0Synthetic map\0"
        row = struct.pack("<IIII", 1, 1, 1, 0)
        blob = HEADER.pack(b"WDBC", 1, 4, len(row), len(strings)) + row + strings
        rendered = synthetic_map(blob)
        self.assertEqual(rendered[:HEADER.size], blob[:HEADER.size])
        self.assertEqual(struct.unpack_from("<IIII", rendered, HEADER.size), (MAP_ID, 1, 0, 0))
        self.assertEqual(rendered[HEADER.size+len(row):], strings)

    def test_only_world_enabled_in_profile(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            config = read_template(make_world_profile(REPO, root, root / "dbcs", ABSENT_MAP))
            self.assertEqual([s for s in SERVICES if config[s].getboolean("active")], ["world"])
            world = read_template(Path(config["world"]["config"]))
            self.assertEqual(world["world"].getint("map_id"), ABSENT_MAP)
            self.assertEqual(world["network"]["interface"], "127.0.0.1")
            self.assertEqual(world["spark"]["address"], "127.0.0.1")
            self.assertEqual(world["spark"].getint("port"), PORT)
