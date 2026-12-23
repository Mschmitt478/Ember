# SPDX-License-Identifier: MPL-2.0
"""Boot the existing six Ember Fusion services in dependency order on loopback."""
from pathlib import Path
import configparser
import os
import re
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import time

from character_smoke import HEADER, empty_table, write_character_profile
from dbc_preflight import REPO, required_tables
from fusion_smoke import INSTALL, DONE, SERVICES, make_profile, read_template
from world_smoke import synthetic_map, MAP_ID, TICK
import db_smoke as db

# Existing clients use these internal addresses. No gateway changes.
PORTS = {"mdns": 6010, "account": 6003, "character": 6001,
         "realm": 6002, "login": 6000, "world": 6005}
ORDER = ("mdns", "account", "character", "world", "realm", "login")
READY = {"mdns": "MDNS-SD", "account": "Account Daemon",
         "character": "Character Daemon", "world": "World Server",
         "realm": "Realm Gateway", "login": "Login Daemon"}


def synthetic_category(blob):
    empty_table(blob)
    _, _, fields, width, _ = HEADER.unpack_from(blob)
    if fields < 3 or width < 12 or width != fields * 4:
        raise db.SmokeError("Unexpected Cfg_Categories record layout")
    data = bytearray(blob)
    # The upstream login schema seeds realm category 1, region 3.
    struct.pack_into("<ii", data, HEADER.size, 1, 3)
    return data


def generate_dbcs(work):
    target = work / "stack-dbcs"
    target.mkdir()
    for table in required_tables(REPO, ("character", "realm", "login", "world")):
        paths = [p for p in (REPO / "dbcs/definitions/client" / (table + ".xml"),
                             REPO / "dbcs/definitions/server" / (table + ".xml")) if p.is_file()]
        if len(paths) != 1:
            raise db.SmokeError(f"Missing or ambiguous DBC definition for {table}")
        stem = target / table
        subprocess.run([str(INSTALL / "tools/dbcparser"), "--dbc-gen", "-d", str(paths[0]),
                        "-o", str(stem), "--verbosity", "error"],
                       cwd=work, timeout=5, check=True)
        path = stem.with_suffix(".dbc")
        blob = path.read_bytes()
        build = {"Map": synthetic_map, "Cfg_Categories": synthetic_category}.get(table, empty_table)
        path.write_bytes(build(blob))
    return target


def read_5875_template(path):
    # The upstream template repeats only the builds option. Keep 5875,
    # rejecting other duplicate options rather than relaxing parser checks.
    source = path.read_text(encoding="utf-8").splitlines(keepends=True)
    builds = [l for l in source if re.match(r"^builds\s*=", l)]
    if not any("5875" in l for l in builds):
        raise db.SmokeError("Template no longer includes the 5875 build")
    parser = configparser.ConfigParser(interpolation=None, inline_comment_prefixes=("#",))
    parser.read_string("".join(l for l in source if l not in builds or "5875" in l))
    return parser


def write_config(path, config, prefix=""):
    with path.open("w", encoding="utf-8") as stream:
        stream.write(prefix)
        config.write(stream)


def make_profiles(install, work, data, password):
    # Character helper creates the same read-only DB input used by the previous smoke.
    write_character_profile(install, work, data, password)
    configs = {}
    for name in ORDER:
        if name == "character":
            character = work / "character.conf"
            source = character.read_text(encoding="utf-8")
            prefix, sections = source.split("[dbc]", 1)
            cfg = configparser.ConfigParser(interpolation=None)
            cfg.read_string("[dbc]" + sections)
        elif name in ("realm", "login"):
            prefix = ""
            cfg = read_5875_template(install / "configs" / (name + ".conf.dist"))
        else:
            prefix = ""
            cfg = read_template(install / "configs" / (name + ".conf.dist"))
        cfg["spark"].update(address="127.0.0.1", port=str(PORTS[name]))
        if name == "mdns":
            cfg["mdns"]["interface"] = "127.0.0.1"
        if "nsd" in cfg:
            cfg["nsd"].update(host="127.0.0.1", port=str(PORTS["mdns"]))
        if "dbc" in cfg:
            cfg["dbc"]["path"] = str(data) + "/"
        if "database" in cfg:
            cfg["database"]["config_path"] = str(work / "mysql.conf")
            for key in ("min_connections", "max_connections"):
                if key in cfg["database"]:
                    cfg["database"][key] = "1"
        if name in ("login", "realm"):
            cfg["network"]["interface"] = "127.0.0.1"
            # No external discovery or automatic router changes in this offline fixture.
            cfg["stun"].update(enabled="false", server="127.0.0.1")
            cfg["forward"]["enabled"] = "false"
        if name == "realm":
            cfg["journal"]["path"] = str(work / "realm.journal")
            cfg["misc"]["concurrency"] = "1"
        if name == "world":
            cfg["network"]["interface"] = "127.0.0.1"
            cfg["world"]["map_id"] = str(MAP_ID)
        path = work / (name + ".service.conf")
        write_config(path, cfg, prefix)
        configs[name] = path

    # Separate process per service, using the exact same Fusion binary.
    # This preserves existing startup ordering rather than relying on races.
    base = read_template(make_profile(install, work))
    profiles = {}
    for name in ORDER:
        for candidate in SERVICES:
            base[candidate].update(active="true" if candidate == name else "false",
                                   config=str(configs[candidate]))
        path = work / (name + ".fusion.conf")
        write_config(path, base)
        profiles[name] = path
    return profiles


def make_combined_profile(work, profiles, reject=False):
    base = read_template(profiles["mdns"])
    base["lab"] = {"local_world": "true"}
    for name in ORDER:
        service_profile = read_template(profiles[name])
        base[name].update(active="true", config=service_profile[name]["config"])
    if reject:
        world = read_template(Path(base["world"]["config"]))
        world["world"]["map_id"] = str(MAP_ID + 1)
        missing = work / "world.missing.conf"
        write_config(missing, world)
        base["world"]["config"] = str(missing)
    path = work / ("combined.missing.conf" if reject else "combined.fusion.conf")
    write_config(path, base)
    return path


def read_log(path):
    return path.read_text(encoding="utf-8", errors="replace")


def wait_ready(name, proc, log):
    deadline = time.monotonic() + 20
    marker = READY[name] + " started successfully"
    while True:
        trace = read_log(log)
        if proc.poll() is not None or "[fatal]" in trace.lower():
            raise db.SmokeError(f"{name} exited or logged a fatal error before readiness")
        if marker in trace and (name != "world" or TICK in trace):
            # The login's ordinary RealmClient must have received a real realm update.
            if name != "login" or "Updating status for realm 1 (Ember, 127.0.0.1:8085)" in trace:
                break
        if time.monotonic() >= deadline:
            raise db.SmokeError(f"Timed out waiting for {name} readiness/realm advertisement")
        time.sleep(0.1)
    # Actual client-facing listeners, not merely internal TCP probes.
    if name in ("realm", "login"):
        public_port = 8085 if name == "realm" else 3724
        with socket.create_connection(("127.0.0.1", public_port), timeout=2):
            pass
    print(f"Ready: {name} ({PORTS[name]})", flush=True)


def run_combined(work, profiles, reject=False):
    path = make_combined_profile(work, profiles, reject)
    log = work / ("combined.missing.stdout" if reject else "combined.stdout")
    with log.open("wb") as out:
        proc = subprocess.Popen(
            ["stdbuf", "-oL", "-eL", str(INSTALL / "fusion"), "--config", str(path)],
            cwd=work, env={**os.environ, "LD_LIBRARY_PATH": "/usr/local/lib"},
            stdin=subprocess.DEVNULL, stdout=out, stderr=subprocess.STDOUT)
    try:
        if reject:
            if proc.wait(timeout=40) == 0:
                raise db.SmokeError("Combined Fusion accepted an unknown map")
            trace = read_log(log)
            if ("Local Fusion startup failed: world did not remain ready" not in trace or
                "Local Fusion startup complete" in trace or
                "Local Fusion service ready: realm" in trace or
                "Local Fusion service ready: login" in trace or
                READY["realm"] + " started successfully" in trace or
                READY["login"] + " started successfully" in trace or
                "Local world bridge published" in trace):
                raise db.SmokeError("Invalid world did not prevent dependent client services")
            for name in ("character", "account", "mdns"):
                if "Local Fusion service stopped: " + name not in trace:
                    raise db.SmokeError("Failed local startup did not unwind an initialized provider")
            print("PASS: combined Fusion refused absent map before starting realm/login and stopped providers.", flush=True)
            return
        for name in ORDER:
            wait_ready(name, proc, log)
        deadline = time.monotonic() + 5
        while "Local Fusion startup complete" not in read_log(log):
            if proc.poll() is not None or time.monotonic() >= deadline:
                raise db.SmokeError("Combined Fusion never reported completion")
            time.sleep(0.05)
        trace = read_log(log)
        ready = ["Local Fusion service ready: " + name for name in ORDER]
        if (not all(marker in trace for marker in ready) or
            [trace.index(marker) for marker in ready] != sorted(trace.index(marker) for marker in ready) or
            "Local world bridge published" not in trace):
            raise db.SmokeError("Missing or out-of-order readiness or real world bridge")
        print("PASS: one Fusion process booted all six services in dependency order; login advertised realm and world bridge is published.", flush=True)
        proc.send_signal(signal.SIGTERM)
        if proc.wait(timeout=35) or DONE not in read_log(log) or "[fatal]" in read_log(log).lower():
            raise db.SmokeError("Combined Fusion failed clean shutdown")
        trace = read_log(log)
        stopped = ["Local Fusion service stopped: " + name for name in reversed(ORDER)]
        if (not all(marker in trace for marker in stopped) or
            [trace.index(marker) for marker in stopped] != sorted(trace.index(marker) for marker in stopped)):
            raise db.SmokeError("Missing reverse dependency shutdown")
        print("PASS: one Fusion process stopped all six services in reverse dependency order. No client login.", flush=True)
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait(timeout=5)
        print(f"--- combined ({'missing map' if reject else 'valid'}) ---\n{read_log(log)}", flush=True)


def inside(combined=False):
    if {name for _, name in socket.if_nameindex()} != {"lo"}:
        raise db.SmokeError("Refusing to boot outside isolated loopback")
    password = sys.stdin.readline(64).strip()
    if not re.fullmatch(r"[0-9a-f]{48}", password):
        raise db.SmokeError("Missing disposable database fixture input")
    with tempfile.TemporaryDirectory(prefix="ember-stack-") as directory:
        work = Path(directory)
        profiles = make_profiles(INSTALL, work, generate_dbcs(work), password)
        if combined:
            run_combined(work, profiles)
            run_combined(work, profiles, reject=True)
            return
        running = []
        try:
            for name in ORDER:
                log = work / (name + ".stdout")
                with log.open("wb") as out:
                    proc = subprocess.Popen(
                        ["stdbuf", "-oL", "-eL", str(INSTALL / "fusion"), "--config", str(profiles[name])],
                        cwd=work, env={**os.environ, "LD_LIBRARY_PATH": "/usr/local/lib"},
                        stdin=subprocess.DEVNULL, stdout=out, stderr=subprocess.STDOUT)
                running.append((name, proc, log))
                wait_ready(name, proc, log)
            if any(proc.poll() is not None for _, proc, _ in running):
                raise db.SmokeError("A service stopped before the full stack became ready")
            print("PASS: login observed the advertised realm while all six services were running.", flush=True)
            for name, proc, log in reversed(running):
                proc.send_signal(signal.SIGTERM)
                if proc.wait(timeout=15) or DONE not in read_log(log) or "[fatal]" in read_log(log).lower():
                    raise db.SmokeError(f"{name} failed clean shutdown")
            print("PASS: all six Fusion services stopped normally. No client login was attempted.", flush=True)
        finally:
            for name, proc, log in reversed(running):
                if proc.poll() is None:
                    proc.kill()
                    proc.wait(timeout=5)
                print(f"--- {name} ---\n{read_log(log)}", flush=True)
