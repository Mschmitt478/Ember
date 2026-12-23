# SPDX-License-Identifier: MPL-2.0
"""Boot Fusion discovery + character services with disposable MySQL and no game assets."""
import argparse
import os
from pathlib import Path
import re
import secrets
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import time
import uuid

import db_smoke as db
from dbc_preflight import REPO, required_tables
from fusion_smoke import INSTALL, DONE, PORT, READY, STOPPED, make_profile, read_template

INSIDE = "/usr/src/ember/scripts/lab/character_smoke.py"
DB_USER = "ember_character_smoke"
DB_HOST = "127.0.0.1"
CHAR_PORT = 16011
CHAR_READY = "Character Daemon started successfully"
CHAR_STOPPED = "Character Daemon shutting down"
HEADER = struct.Struct("<4sIIII")
PASS = ("PASS: two isolated Fusion character boots connected to seeded MySQL and shut down. "
        "No client login, character operation, or world entry was tested.")


def empty_table(blob):
    """Drop the generator's dummy row but preserve its field count and record width."""
    if len(blob) < HEADER.size:
        raise db.SmokeError("Generated DBC has no complete header")
    magic, count, fields, width, strings = HEADER.unpack_from(blob)
    if (magic != b"WDBC" or count != 1 or not fields or not width or not strings
            or len(blob) != HEADER.size + width + strings):
        raise db.SmokeError("Generated DBC is not a one-row Ember template")
    return HEADER.pack(magic, 0, fields, width, 1) + b"\0"


def generate_tables(work):
    target = work / "empty-dbcs"
    target.mkdir()
    search = REPO / "dbcs" / "definitions"
    tables = required_tables(REPO, ("character",))
    for table in tables:
        matches = [path for path in (search / "client" / (table + ".xml"),
                                    search / "server" / (table + ".xml")) if path.is_file()]
        if len(matches) != 1:
            raise db.SmokeError(f"Missing or ambiguous DBC definition for {table}")
        # dbcparser appends ".dbc" to a file stem, not a directory path.
        stem = target / table
        subprocess.run(
            [str(INSTALL / "tools" / "dbcparser"), "--dbc-gen", "-d", str(matches[0]),
             "-o", str(stem), "--verbosity", "error"],
            cwd=work, timeout=5, check=True,
        )
        file = stem.with_suffix(".dbc")
        file.write_bytes(empty_table(file.read_bytes()))
    print(f"Generated {len(tables)} empty character DBCs from Ember definitions.", flush=True)
    return target


def write_character_profile(install, work, data, password):
    # Boost accepts global keys before INI sections; ConfigParser does not.
    global_options, sections = (install / "configs" / "character.conf.dist").read_text(
        encoding="utf-8").split("[dbc]", 1)
    cfg = work / "character.conf"
    cfg.write_text("[dbc]" + sections, encoding="utf-8")
    character = read_template(cfg)
    character["dbc"]["path"] = str(data) + "/"
    character["spark"].update(address="127.0.0.1", port=str(CHAR_PORT))
    character["nsd"].update(host="127.0.0.1", port=str(PORT))
    character["database"].update(config_path=str(work / "mysql.conf"),
                                 min_connections="1", max_connections="1")
    character["monitor"]["enabled"] = "false"
    character["metrics"]["enabled"] = "false"
    with cfg.open("w", encoding="utf-8") as stream:
        stream.write(global_options)
        character.write(stream)

    (work / "mysql.conf").write_text(
        "[mysql.db.login]\nusername = " + DB_USER + "\npassword = " + password
        + f"\ndatabase = ember_login\nhost = {DB_HOST}\nport = 3306\n", encoding="utf-8",
    )
    fusion_path = make_profile(install, work)
    fusion = read_template(fusion_path)
    fusion["character"].update(active="true", config=str(cfg))
    with fusion_path.open("w", encoding="utf-8") as stream:
        fusion.write(stream)
    return fusion_path


def inside(enumerate_fixture, persist_fixture=False):
    if {name for _, name in socket.if_nameindex()} != {"lo"}:
        raise db.SmokeError("Refusing to start: disposable database namespace must be loopback-only")
    password = sys.stdin.readline(64).strip()
    if not re.fullmatch(r"[0-9a-f]{48}", password):
        raise db.SmokeError("Missing one-time database fixture input")
    with tempfile.TemporaryDirectory(prefix="ember-character-") as temp:
        work = Path(temp)
        data = generate_tables(work)
        config = write_character_profile(INSTALL, work, data, password)
        # Cold restart the actual Character Service against the same disposable database.
        probe_modes = ("--persist", "--restored") if persist_fixture else (("" if enumerate_fixture else None),)
        for probe_arg in probe_modes:
            log = work / ("fusion" + (probe_arg or "") + ".log")
            with log.open("wb") as output:
                process = subprocess.Popen(
                    ["stdbuf", "-oL", "-eL", str(INSTALL / "fusion"), "--config", str(config)],
                    cwd=work, env={**os.environ, "LD_LIBRARY_PATH": "/usr/local/lib"},
                    stdin=subprocess.DEVNULL, stdout=output, stderr=subprocess.STDOUT,
                )
                try:
                    deadline = time.monotonic() + 25
                    while True:
                        trace = log.read_text(encoding="utf-8", errors="replace")
                        if process.poll() is not None or "[fatal]" in trace.lower():
                            raise db.SmokeError("A Fusion service failed before reporting ready")
                        if READY in trace and CHAR_READY in trace:
                            break
                        if time.monotonic() >= deadline:
                            raise db.SmokeError("Fusion timed out waiting for discovery and character readiness")
                        time.sleep(0.1)
                    for port in (PORT, CHAR_PORT):
                        with socket.create_connection(("127.0.0.1", port), timeout=2):
                            pass
                    print("Ready: discovery and character listeners accepted loopback.", flush=True)
                    if probe_arg is not None:
                        subprocess.run(
                            [str(INSTALL / "tools" / "ember-lab-character-list")] + ([probe_arg] if probe_arg else []),
                            cwd=work, timeout=25, check=True,
                        )
                    process.send_signal(signal.SIGTERM)
                    if process.wait(timeout=12):
                        raise db.SmokeError("Fusion did not exit with status 0 after SIGTERM")
                    trace = log.read_text(encoding="utf-8", errors="replace")
                    if not all(marker in trace for marker in (STOPPED, CHAR_STOPPED, DONE)):
                        raise db.SmokeError("Missing discovery, character, or Fusion shutdown marker")
                    if "[fatal]" in trace.lower():
                        raise db.SmokeError("A Fusion service logged a fatal error")
                finally:
                    if process.poll() is None:
                        process.kill()
                        process.wait(timeout=5)
                    print(log.read_text(encoding="utf-8", errors="replace"), end="", flush=True)


def check_cleanup(engine, name):
    result = db.run(engine, "rm", "--force", "--volumes", name)
    if result.returncode and not any(
        marker in result.stderr.lower() for marker in ("no such container", "no container with name or id")
    ):
        db.checked(result, "remove " + name)


def smoke(engine, builder_id, mysql_id, startup_timeout, enumerate_fixture, stack_fixture=False, combined_fixture=False, persist_fixture=False):
    key = uuid.uuid4().hex
    database = "ember-character-db-" + key
    service = "ember-character-fusion-" + key
    password = secrets.token_hex(24)
    try:
        db.checked(db.run(
            engine, "run", "--detach", "--name", database, "--network", "none",
            "--tmpfs", "/var/lib/mysql:rw,exec,size=1g",
            "--env", "MYSQL_ROOT_PASSWORD", mysql_id,
            f"--bind-address={DB_HOST}", "--mysqlx=OFF",
            env={**os.environ, "MYSQL_ROOT_PASSWORD": secrets.token_hex(24)}, timeout=45,
        ), "start disposable character database")
        db.wait_ready(engine, database, startup_timeout)
        db.checked(db.sql(engine, database, "CREATE DATABASE ember_login;"), "create character database")
        schema = (REPO / "sql" / "mysql" / "login" / "schema.sql").read_text(encoding="utf-8")
        db.checked(db.sql(engine, database, schema, "ember_login"), "import character database schema")
        seed = db.checked(db.sql(engine, database, db.LOGIN_QUERY, "ember_login"), "verify character seed")
        if seed.lower().splitlines() != db.LOGIN_EXPECTED:
            raise db.SmokeError("Character seed failed the existing schema checks")
        if enumerate_fixture or persist_fixture:
            fixture = Path(__file__).with_name("character_list_fixture.sql").read_text(encoding="utf-8")
            db.checked(db.sql(engine, database, fixture, "ember_login"), "insert synthetic roster")
        # This user exists only in this isolated, disposable database.
        provision = (
            f"CREATE USER '{DB_USER}'@'{DB_HOST}' IDENTIFIED BY '{password}'; "
            f"GRANT SELECT ON ember_login.* TO '{DB_USER}'@'{DB_HOST}';"
        )
        if persist_fixture:
            provision += f" GRANT UPDATE (x,y,z,o) ON ember_login.characters TO '{DB_USER}'@'{DB_HOST}';"
        result = db.sql(engine, database, provision)
        if result.returncode:
            raise db.SmokeError("Could not provision the disposable read-only fixture user")
        extra = ["--persist"] if persist_fixture else (["--combined"] if combined_fixture else (["--stack"] if stack_fixture else (["--enumerate"] if enumerate_fixture else [])))
        result = db.run(
            engine, "run", "--rm", "-i", "--name", service, "--network", "container:" + database,
            "--cap-drop", "ALL", "--read-only", "--tmpfs", "/tmp:rw,size=32m",
            "--entrypoint", "/usr/bin/python3", builder_id, INSIDE, "--inside", *extra,
            input_text=password + "\n", timeout=180 if (stack_fixture or combined_fixture or persist_fixture) else 70,
        )
        print(result.stdout, end="", flush=True)
        db.checked(result, "run the isolated Fusion character profile")
        if persist_fixture:
            stored = db.checked(db.sql(engine, database,
                "SELECT id,account_id,realm_id,map,x,y,z,o,level FROM characters WHERE id=9201;", "ember_login"),
                "verify the saved position directly")
            if stored != "9201\t9101\t1\t4242\t15.5\t-30.25\t56.75\t2\t7":
                raise db.SmokeError("Persisted character location or identity differs from expected row")
        count_query = (
            "SELECT COALESCE(SUM(TOTAL_CONNECTIONS),0) FROM performance_schema.accounts "
            f"WHERE USER='{DB_USER}'"
        )
        count = int(db.checked(db.sql(engine, database, count_query), "verify MySQL connection count"))
        if count < 1:
            raise db.SmokeError("MySQL saw no successful connections from the character service")
        print(f"MySQL verified {count} successful connection(s) from the fixture user.", flush=True)
    finally:
        try:
            check_cleanup(engine, service)
        finally:
            check_cleanup(engine, database)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--engine", choices=("docker", "podman"), default="docker")
    parser.add_argument("--image", default="ember-lab-fusion:local")
    parser.add_argument("--startup-timeout", type=int, default=120, metavar="SECONDS")
    parser.add_argument("--enumerate", action="store_true",
                        help="also verify the ordinary internal character-list RPC with synthetic data")
    parser.add_argument("--persist", action="store_true",
                        help="checkpoint a map-acknowledged position and cold-restart the Character Service")
    parser.add_argument("--stack", action="store_true",
                        help="boot all six existing services and verify realm advertisement")
    parser.add_argument("--combined", action="store_true",
                        help="verify ordered single-process Fusion startup, stopping, and failed-world unwind")
    parser.add_argument("--inside", action="store_true", help=argparse.SUPPRESS)
    args = parser.parse_args()
    if not 1 <= args.startup_timeout <= 600:
        parser.error("--startup-timeout must be 1–600 seconds")
    try:
        if sum((args.stack, args.enumerate, args.combined, args.persist)) > 1:
            parser.error("--stack, --combined, --enumerate and --persist are separate smoke modes")
        if args.inside:
            if args.stack or args.combined:
                from stack_smoke import inside as stack_inside
                stack_inside(combined=args.combined)
            else:
                inside(args.enumerate, args.persist)
            return 0
        image = db.checked(db.run(args.engine, "image", "inspect", "--format", "{{.Id}}", args.image),
                           "locate the locally built Fusion image")
        mysql = db.run(args.engine, "image", "inspect", "--format", "{{.Id}}", db.IMAGE)
        if mysql.returncode:
            db.checked(db.run(args.engine, "pull", db.IMAGE, timeout=300), "pull MySQL image")
            mysql = db.run(args.engine, "image", "inspect", "--format", "{{.Id}}", db.IMAGE)
        mysql_id = db.checked(mysql, "inspect MySQL image")
        print(f"Fusion builder: {image}; MySQL: {mysql_id}", flush=True)
        for attempt in (1, 2):
            smoke(args.engine, image, mysql_id, args.startup_timeout, args.enumerate, args.stack, args.combined, args.persist)
            print(f"Boot {attempt}/2 verified; both containers removed.", flush=True)
    except (db.SmokeError, OSError, ValueError, KeyError, subprocess.SubprocessError) as exc:
        print(f"Character smoke FAILED: {exc}", file=sys.stderr)
        return 1
    if args.persist:
        print("PASS: both isolated database fixtures saved the scoped final position and restored it after cold Character Service restart.")
        return 0
    if args.combined:
        print("PASS: two fresh combined six-service stacks advertised the realm and rejected an absent world.")
        return 0
    if args.stack:
        print("PASS: two fresh six-service stacks advertised the seeded realm and shut down.")
        return 0
    print("PASS: both isolated Fusion boots returned the seeded character, replayed its spawn, movement and in-memory departure/re-entry in a map runner, and shut down. "
          "No client login, live world-service entry or saved database position was tested." if args.enumerate else PASS)
    return 0


if __name__ == "__main__":
    sys.exit(main())
