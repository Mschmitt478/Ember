# SPDX-License-Identifier: MPL-2.0
"""Private, opt-in durable database state for the isolated solo lab.

A named volume is created only for a new manifest, with a unique label.
A resumed realm must use the exact engine, MySQL image and existing volume.
Never adopt an arbitrary database, reset a failed initialization, or
delete a player's volume automatically.
"""
import fcntl
import json
import os
from pathlib import Path
import re
import secrets
import stat
import uuid

import db_smoke as db

LABEL = "io.ember.solo-state"
MANIFEST = "state.json"
LOCK = "lock"
VERSION = 1


class SoloState:
    def __init__(self, path, engine, mysql):
        self.path = Path(path).absolute()
        self.engine = engine
        self.mysql = mysql
        self.data = None
        self.fresh = False
        self.created_volume = False
        self.lock = None

    @property
    def volume(self):
        return "ember-solo-state-" + self.data["id"]

    def _open_private(self, name, flags):
        fd = os.open(self.path / name, flags | os.O_NOFOLLOW | os.O_CLOEXEC, 0o600)
        try:
            info = os.fstat(fd)
            if not stat.S_ISREG(info.st_mode) or info.st_uid != os.getuid() or stat.S_IMODE(info.st_mode) != 0o600:
                raise db.SmokeError("Refusing non-private solo state file")
            return fd
        except BaseException:
            os.close(fd)
            raise

    def __enter__(self):
        try:
            self.path.mkdir(mode=0o700)
        except FileExistsError:
            pass
        info = self.path.lstat()
        if not stat.S_ISDIR(info.st_mode) or info.st_uid != os.getuid() or stat.S_IMODE(info.st_mode) != 0o700:
            raise db.SmokeError("The solo state directory must be owned by you, mode 0700 and not a symlink")
        self.lock = self._open_private(LOCK, os.O_RDWR | os.O_CREAT)
        try:
            try:
                fcntl.flock(self.lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
            except BlockingIOError:
                raise db.SmokeError("This solo realm is already running") from None
            if (self.path / MANIFEST).exists():
                with os.fdopen(self._open_private(MANIFEST, os.O_RDONLY), "r", encoding="utf-8") as stream:
                    try:
                        self.data = json.load(stream)
                    except ValueError:
                        raise db.SmokeError("Unreadable solo state manifest; it was not changed") from None
                self._validate()
                if self.data["phase"] != "ready":
                    raise db.SmokeError("Incomplete solo initialization; preserve its files and use a new empty state directory")
                self.verify_volume()
            else:
                if any(p.name != LOCK for p in self.path.iterdir()):
                    raise db.SmokeError("Refusing to initialize a non-empty unrecognized state directory")
                self.fresh = True
                self.data = dict(version=VERSION, phase="creating", id=uuid.uuid4().hex,
                                 engine=self.engine, mysql=self.mysql,
                                 db_password=secrets.token_hex(24), root_password=secrets.token_hex(24),
                                 game_password=secrets.token_hex(6).upper())
                self._save()
                if db.run(self.engine, "volume", "inspect", self.volume).returncode == 0:
                    raise db.SmokeError("Unexpected pre-existing solo volume; no data was overwritten")
                db.checked(db.run(self.engine, "volume", "create", "--label",
                                  f"{LABEL}={self.data['id']}", self.volume), "create private solo DB volume")
                self.verify_volume()
                self.created_volume = True
            users = db.checked(db.run(self.engine, "ps", "-a", "--filter", f"volume={self.volume}",
                                      "--format", "{{.Names}}"), "check solo volume is not in use")
            if users:
                raise db.SmokeError("A container already uses this solo volume; do not start a second MySQL")
            return self
        except BaseException:
            os.close(self.lock)
            self.lock = None
            raise

    def _validate(self):
        d = self.data
        expected_keys = {"version", "phase", "id", "engine", "mysql", "db_password", "root_password", "game_password"}
        if not isinstance(d, dict) or set(d) != expected_keys or d["version"] != VERSION:
            raise db.SmokeError("Unsupported solo state manifest")
        if d["engine"] != self.engine or d["mysql"] != self.mysql:
            raise db.SmokeError("Solo state requires the original container engine and MySQL image")
        patterns = {"id": r"[0-9a-f]{32}", "db_password": r"[0-9a-f]{48}",
                    "root_password": r"[0-9a-f]{48}", "game_password": r"[0-9A-F]{12}"}
        if any(not isinstance(d[k], str) or not re.fullmatch(pattern, d[k]) for k, pattern in patterns.items()):
            raise db.SmokeError("Malformed solo state identity or credentials")
        if d["phase"] not in ("creating", "ready"):
            raise db.SmokeError("Invalid solo state phase")

    def _save(self):
        name = ".state-" + uuid.uuid4().hex
        with os.fdopen(self._open_private(name, os.O_WRONLY | os.O_CREAT | os.O_EXCL), "w", encoding="utf-8") as stream:
            json.dump(self.data, stream, sort_keys=True)
            stream.write("\n")
            stream.flush()
            os.fsync(stream.fileno())
        os.replace(self.path / name, self.path / MANIFEST)
        fd = os.open(self.path, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW)
        try:
            os.fsync(fd)
        finally:
            os.close(fd)

    def ready(self):
        if not self.fresh or self.data["phase"] != "creating":
            raise db.SmokeError("Refusing to rewrite an existing solo manifest")
        self.data["phase"] = "ready"
        self._save()

    def verify_volume(self):
        result = db.run(self.engine, "volume", "inspect", "--format", "{{json .Labels}}", self.volume)
        try:
            labels = json.loads(result.stdout) if result.returncode == 0 else None
        except ValueError:
            labels = None
        if not isinstance(labels, dict) or labels.get(LABEL) != self.data["id"]:
            raise db.SmokeError("Solo database volume is missing or has the wrong identity; no replacement was created")

    def __exit__(self, *_args):
        if self.lock is not None:
            os.close(self.lock)
            self.lock = None
