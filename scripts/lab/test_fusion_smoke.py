# SPDX-License-Identifier: MPL-2.0
import tempfile
import unittest
from pathlib import Path

from fusion_smoke import SERVICES, make_profile, read_template

REPO = Path(__file__).resolve().parents[2]


class FusionProfileTest(unittest.TestCase):
    def test_profile_uses_only_loopback_discovery_and_does_not_edit_templates(self):
        original = REPO / "configs" / "fusion.conf.dist"
        contents = original.read_bytes()
        with tempfile.TemporaryDirectory() as temp:
            config = make_profile(REPO, Path(temp))
            fusion = read_template(config)
            self.assertEqual([s for s in SERVICES if fusion[s].getboolean("active")], ["mdns"])
            self.assertTrue(all(not Path(fusion[s]["config"]).exists() for s in SERVICES[1:]))
            self.assertFalse(fusion["console_log"].getboolean("enable_input"))
            self.assertNotIn("history_file", fusion["console_log"])
            self.assertEqual(Path(fusion["console_log"]["history_path"]).parent, Path(temp))
            self.assertEqual(fusion["remote_log"]["verbosity"], "none")
            mdns = read_template(Path(fusion["mdns"]["config"]))
            self.assertEqual(mdns["mdns"]["interface"], "127.0.0.1")
            self.assertEqual(mdns["spark"]["address"], "127.0.0.1")
            self.assertFalse(mdns["metrics"].getboolean("enabled"))
        self.assertEqual(original.read_bytes(), contents)
