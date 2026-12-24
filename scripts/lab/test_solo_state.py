# SPDX-License-Identifier: MPL-2.0
import json
import os
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest.mock import patch

import db_smoke as db
from solo_state import LABEL, MANIFEST, SoloState


class FakeEngine:
    def __init__(self):
        self.volumes = {}
        self.creates = 0
        self.users = ""

    def run(self, engine, *args, **kwargs):
        def result(code=0, output=""):
            return subprocess.CompletedProcess(args, code, output, "")
        if args[:2] == ("volume", "inspect"):
            label = self.volumes.get(args[-1])
            return result(1) if label is None else result(output=json.dumps(label))
        if args[:2] == ("volume", "create"):
            self.creates += 1
            key, value = args[3].split("=", 1)
            self.volumes[args[-1]] = {key: value}
            return result(output=args[-1])
        if args[:1] == ("ps",):
            return result(output=self.users)
        raise AssertionError(args)


class SoloStateTests(unittest.TestCase):
    def test_retained_state_reopens_same_volume_and_credentials_once(self):
        with tempfile.TemporaryDirectory() as d:
            path = Path(d) / "state"
            engine = FakeEngine()
            with patch("solo_state.db.run", engine.run):
                with SoloState(path, "podman", "mysql-id") as state:
                    self.assertTrue(state.fresh)
                    self.assertTrue(state.created_volume)
                    original = dict(state.data)
                    volume = state.volume
                    with self.assertRaises(db.SmokeError):
                        with SoloState(path, "podman", "mysql-id"):
                            pass
                    state.ready()
                    self.assertEqual(os.stat(path / MANIFEST).st_mode & 0o777, 0o600)
                with SoloState(path, "podman", "mysql-id") as state:
                    self.assertFalse(state.fresh)
                    self.assertEqual(state.volume, volume)
                    self.assertEqual(state.data["game_password"], original["game_password"])
                    self.assertEqual(state.data["root_password"], original["root_password"])
                self.assertEqual(engine.creates, 1)

    def test_never_adopt_or_replace_missing_mismatched_or_busy_database(self):
        with tempfile.TemporaryDirectory() as d:
            path = Path(d) / "state"
            engine = FakeEngine()
            with patch("solo_state.db.run", engine.run):
                with SoloState(path, "docker", "mysql-id") as state:
                    state.ready()
                    volume = state.volume
                    data = state.data["id"]
                for use_engine, use_image in (("podman","mysql-id"), ("docker","different")):
                    with self.assertRaises(db.SmokeError):
                        with SoloState(path, use_engine, use_image):
                            pass
                engine.volumes[volume] = {LABEL: "wrong"}
                with self.assertRaises(db.SmokeError):
                    with SoloState(path, "docker", "mysql-id"):
                        pass
                engine.volumes[volume] = {LABEL: data}
                engine.users = "old-mysql"
                with self.assertRaises(db.SmokeError):
                    with SoloState(path, "docker", "mysql-id"):
                        pass
                engine.users = ""
                del engine.volumes[volume]
                with self.assertRaises(db.SmokeError):
                    with SoloState(path, "docker", "mysql-id"):
                        pass
                self.assertEqual(engine.creates, 1)

    def test_incomplete_and_arbitrary_state_rejected(self):
        with tempfile.TemporaryDirectory() as d:
            path = Path(d) / "state"
            engine = FakeEngine()
            with patch("solo_state.db.run", engine.run):
                with SoloState(path, "docker", "mysql-id"):
                    pass
                with self.assertRaises(db.SmokeError):
                    with SoloState(path, "docker", "mysql-id"):
                        pass
                arbitrary = Path(d) / "arbitrary"
                arbitrary.mkdir(0o700)
                (arbitrary / "file").write_text("existing")
                with self.assertRaises(db.SmokeError):
                    with SoloState(arbitrary, "docker", "mysql-id"):
                        pass
                insecure = Path(d) / "insecure"
                insecure.mkdir(0o755)
                with self.assertRaises(db.SmokeError):
                    with SoloState(insecure, "docker", "mysql-id"):
                        pass
                self.assertEqual(engine.creates, 1)


if __name__ == "__main__":
    unittest.main()
