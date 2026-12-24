# SPDX-License-Identifier: MPL-2.0
import tempfile
from pathlib import Path
import struct
import unittest

from character_smoke import HEADER
from fusion_smoke import SERVICES, read_template
from stack_smoke import ORDER, PORTS, make_profiles, make_combined_profile, synthetic_category

REPO = Path(__file__).resolve().parents[2]


class StackSmokeTest(unittest.TestCase):
    def test_only_category_and_region_are_changed(self):
        blob = HEADER.pack(b"WDBC", 1, 4, 16, 1) + bytes(16) + b"\0"
        data = synthetic_category(blob)
        self.assertEqual(struct.unpack_from("<ii", data, HEADER.size), (1, 3))
        self.assertEqual(blob[HEADER.size + 8:], data[HEADER.size + 8:])

    def test_all_profiles_use_existing_ports_and_only_loopback(self):
        with tempfile.TemporaryDirectory() as directory:
            work = Path(directory)
            profiles = make_profiles(REPO, work, work / "dbcs", "a" * 48)
            self.assertEqual(tuple(profiles), ORDER)
            for service in ORDER:
                cfg = read_template(profiles[service])
                self.assertEqual([n for n in SERVICES if cfg[n].getboolean("active")], [service])
                path = Path(cfg[service]["config"])
                if service == "character":
                    text = path.read_text()
                    self.assertIn("port = 6001", text)
                    self.assertIn("port = 6010", text)
                    continue
                sc = read_template(path)
                self.assertEqual(sc["spark"]["address"], "127.0.0.1")
                self.assertEqual(sc["spark"].getint("port"), PORTS[service])
                if service in ("realm", "login"):
                    self.assertEqual(sc["network"]["interface"], "127.0.0.1")
                    self.assertFalse(sc["stun"].getboolean("enabled"))
                    self.assertFalse(sc["forward"].getboolean("enabled"))
                    self.assertEqual(sc[service]["builds"], "1, 12, 1, 5875")
                if service == "login":
                    self.assertEqual(sc["integrity"], read_5875_integrity(REPO))


    def test_combined_profile_activation_and_failure_fixture(self):
        with tempfile.TemporaryDirectory() as directory:
            work = Path(directory)
            profiles = make_profiles(REPO, work, work / "dbcs", "a" * 48)
            cfg = read_template(make_combined_profile(work, profiles))
            self.assertTrue(cfg["lab"].getboolean("local_world"))
            self.assertEqual([n for n in ORDER if cfg[n].getboolean("active")], list(ORDER))
            rejected = read_template(make_combined_profile(work, profiles, reject=True))
            self.assertTrue(all(rejected[n]["config"] == cfg[n]["config"] for n in ORDER if n != "world"))
            valid_world = read_template(Path(cfg["world"]["config"]))
            invalid_world = read_template(Path(rejected["world"]["config"]))
            self.assertEqual(invalid_world["world"].getint("map_id"), valid_world["world"].getint("map_id") + 1)


def read_5875_integrity(repo):
    from stack_smoke import read_5875_template
    return read_5875_template(repo / "configs/login.conf.dist")["integrity"]
