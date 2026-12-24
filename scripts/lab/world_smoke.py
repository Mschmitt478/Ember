# SPDX-License-Identifier: MPL-2.0
"""Run the real Fusion world loop and reject an unknown map, without client data."""

import argparse
import configparser
import errno
import os
from pathlib import Path
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import time
import uuid

from character_smoke import HEADER, check_cleanup, empty_table
from dbc_preflight import REPO, required_tables
from fusion_smoke import DONE, INSTALL, SmokeError, make_profile, read_template
import db_smoke as db

INSIDE = "/usr/src/ember/scripts/lab/world_smoke.py"
PORT = 16012
MAP_ID = 4242
ABSENT_MAP = MAP_ID + 1
READY = "World Server started successfully"
TICK = "World map loop completed its first tick"
STOPPED = "World Server terminated"
UNKNOWN = f"Unknown map ID ({ABSENT_MAP}) specified"


def synthetic_map(blob):
    # Reuse the generator's layout and string block. Map.xml starts with
    # uint32 id, string_ref internal_name, and int32 instance_type (0 = NORMAL).
    # Check the header and current layout before replacing those two scalars.
    empty_table(blob)
    _, _, fields, width, _ = HEADER.unpack_from(blob)
    if width < 12 or width != fields * 4:
        raise SmokeError("Unexpected layout for the generated Map DBC.")
    blob = bytearray(blob)
    struct.pack_into("<I", blob, HEADER.size, MAP_ID)
    struct.pack_into("<i", blob, HEADER.size + 8, 0)
    return blob


def make_dbcs(work):
    target = work / "world-dbcs"
    target.mkdir()
    definitions = REPO / "dbcs" / "definitions"
    tables = required_tables(REPO, ("world",))
    if set(tables) != {"GameTips", "Map"}:
        raise SmokeError(f"Review changed world fixture requirements: {tables}")
    for table in tables:
        candidates = [base / (table + ".xml") for base in
                      (definitions / "client", definitions / "server")]
        paths = [path for path in candidates if path.is_file()]
        if len(paths) != 1:
            raise SmokeError(f"Missing or ambiguous DBC definition for {table}.")
        stem = target / table
        subprocess.run(
            [str(INSTALL / "tools" / "dbcparser"), "--dbc-gen", "-d", str(paths[0]),
             "-o", str(stem), "--verbosity", "error"],
            cwd=work, timeout=5, check=True,
        )
        file = stem.with_suffix(".dbc")
        blob = file.read_bytes()
        file.write_bytes(synthetic_map(blob) if table == "Map" else empty_table(blob))
    return target


def make_world_profile(install, work, dbcs, map_id):
    world = read_template(install / "configs" / "world.conf.dist")
    world["world"]["map_id"] = str(map_id)
    world["dbc"]["path"] = str(dbcs) + "/"
    world["network"]["interface"] = "127.0.0.1"
    world["spark"].update(address="127.0.0.1", port=str(PORT))
    path = work / "world.conf"
    with path.open("w", encoding="utf-8") as stream:
        world.write(stream)
    cfg = make_profile(install, work)
    fusion = read_template(cfg)
    fusion["mdns"]["active"] = "false"
    fusion["world"].update(active="true", config=str(path))
    with cfg.open("w", encoding="utf-8") as stream:
        fusion.write(stream)
    return cfg


def read_log(path):
    return path.read_text(encoding="utf-8", errors="replace")


def run_inside(reject, local_bridge=False):
    if {name for _, name in socket.if_nameindex()} != {"lo"}:
        raise SmokeError("Refusing to run outside an isolated loopback namespace.")
    with tempfile.TemporaryDirectory(prefix="ember-world-") as directory:
        work = Path(directory)
        data = make_dbcs(work)
        cfg = make_world_profile(INSTALL, work, data, ABSENT_MAP if reject else MAP_ID)
        if local_bridge:
            profile = read_template(cfg)
            profile["lab"] = {"local_world": "true"}
            with cfg.open("w", encoding="utf-8") as output:
                profile.write(output)
        log = work / "stdout.log"
        with log.open("wb") as output:
            process = subprocess.Popen(
                ["stdbuf", "-oL", "-eL", str(INSTALL / "fusion"), "--config", str(cfg)],
                cwd=work, env={**os.environ, "LD_LIBRARY_PATH": "/usr/local/lib"},
                stdin=subprocess.DEVNULL, stdout=output, stderr=subprocess.STDOUT,
            )
            try:
                deadline = time.monotonic() + 15
                while True:
                    trace = read_log(log)
                    if process.poll() is not None or "[fatal]" in trace.lower():
                        raise SmokeError("Fusion exited or logged a fatal error before the expected result.")
                    observed = UNKNOWN in trace if reject else READY in trace and TICK in trace
                    if observed:
                        break
                    if time.monotonic() >= deadline:
                        raise SmokeError("Timed out waiting for the world result.")
                    time.sleep(0.1)
                if reject:
                    with socket.socket() as probe:
                        probe.settimeout(2)
                        if probe.connect_ex(("127.0.0.1", PORT)) != errno.ECONNREFUSED:
                            raise SmokeError("Unknown map was not rejected before opening the world listener.")
                    print(f"Rejected absent map {ABSENT_MAP} before opening a listener.", flush=True)
                else:
                    with socket.create_connection(("127.0.0.1", PORT), timeout=2):
                        pass
                    print(f"World map {MAP_ID}: first tick observed and loopback listener ready.", flush=True)
                process.send_signal(signal.SIGTERM)
                if process.wait(timeout=10):
                    raise SmokeError("Fusion did not exit cleanly after SIGTERM.")
                trace = read_log(log)
                if DONE not in trace or "[fatal]" in trace.lower():
                    raise SmokeError("Fusion did not report a normal shutdown.")
                if reject and (READY in trace or TICK in trace):
                    raise SmokeError("Unknown map unexpectedly reached world readiness.")
                if not reject and STOPPED not in trace:
                    raise SmokeError("World service did not report a normal shutdown.")
                if "Local static scenario loaded" in trace:
                    raise SmokeError("Default world unexpectedly loaded a scenario seed.")
                if local_bridge != ("Local world bridge published" in trace):
                    raise SmokeError("Fusion local bridge opt-in did not match actual service behavior.")
            finally:
                if process.poll() is None:
                    process.kill()
                    process.wait(timeout=5)
                print(read_log(log), end="", flush=True)


def run_bridge_inside():
    if {name for _, name in socket.if_nameindex()} != {"lo"}:
        raise SmokeError("Refusing local world probe outside isolated loopback")
    with tempfile.TemporaryDirectory(prefix="ember-world-bridge-") as directory:
        work = Path(directory)
        data = make_dbcs(work)
        make_world_profile(INSTALL, work, data, MAP_ID)
        seed = work / "scenario.seed"
        seed.write_text((REPO / "scripts/lab/scenarios/map-4242.seed").read_text(encoding="ascii"), encoding="ascii")
        world_cfg = work / "world.conf"
        profile = read_template(world_cfg)
        profile["world"]["scenario_file"] = str(seed)
        with world_cfg.open("w", encoding="utf-8") as output:
            profile.write(output)
        probe = str(INSTALL / "tools" / "ember-lab-local-world")
        subprocess.run([probe, str(world_cfg)], cwd=work, timeout=15, check=True)
        subprocess.run([probe, str(world_cfg), "--reject-without-opt-in"], cwd=work, timeout=10, check=True)
        seed.write_text("ember-scenario 1\nobject 8100 4242 12 34 56\n"
                        "actor 8100 4242 12 34 57\n", encoding="ascii")
        subprocess.run([probe, str(world_cfg), "--reject-scenario"], cwd=work, timeout=10, check=True)
        seed.write_text("ember-scenario 1\nobject 8100 4242 12 34 56\n"
                        "actor 8101 4242 12 34 57\nobjective 42 8100 8101\n", encoding="ascii")
        subprocess.run([probe, str(world_cfg), "--reject-objective"], cwd=work, timeout=10, check=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--engine", choices=("docker", "podman"), default="docker")
    parser.add_argument("--image", default="ember-lab-fusion:local")
    parser.add_argument("--inside", choices=("valid", "missing", "bridge", "fusion_bridge"), help=argparse.SUPPRESS)
    args = parser.parse_args()
    try:
        if args.inside:
            if args.inside == "bridge":
                run_bridge_inside()
            else:
                run_inside(args.inside == "missing", args.inside == "fusion_bridge")
            return 0
        image = db.checked(db.run(args.engine, "image", "inspect", "--format", "{{.Id}}", args.image),
                           "locate the local Fusion builder image")
        if not image:
            raise SmokeError("Build the local Fusion image before running the smoke.")
        print(f"Fusion builder image: {image}", flush=True)
        for scenario in ("valid", "valid", "missing", "fusion_bridge", "bridge", "bridge"):
            name = "ember-world-smoke-" + uuid.uuid4().hex
            try:
                subprocess.run(
                    [args.engine, "run", "--rm", "--name", name, "--network", "none",
                     "--cap-drop", "ALL", "--read-only", "--tmpfs", "/tmp:rw,size=32m",
                     "--entrypoint", "/usr/bin/python3", image, INSIDE, "--inside", scenario],
                    timeout=45, check=True,
                )
            finally:
                check_cleanup(args.engine, name)
        print("PASS: two fresh world loops ticked; the missing map was rejected. No player entered through the network.")
        print("PASS: Fusion opt-in published the local mailbox; two real World Service instances processed work and stopped.")
        return 0
    except (OSError, ValueError, KeyError, configparser.Error, SmokeError, db.SmokeError,
            subprocess.SubprocessError) as exc:
        print(f"World smoke FAILED: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
