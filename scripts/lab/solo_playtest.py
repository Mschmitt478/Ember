# SPDX-License-Identifier: MPL-2.0
"""Start a disposable 5875 solo realm on host loopback, from locally owned data.

Normal mode never downloads game assets or writes an existing database.
The synthetic CI mode uses the same bootstrap, generated credentials,
configuration and host listeners, without a game client.
"""
import argparse
import json
import os
from pathlib import Path
import re
import secrets
import shutil
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import time
import uuid

import db_smoke as db
from character_smoke import HEADER, DB_HOST, DB_USER, empty_table, check_cleanup
from dbc_preflight import REPO, required_tables
from fusion_smoke import INSTALL, DONE, read_template
from stack_smoke import make_profiles, make_combined_profile, write_config, synthetic_category
from solo_relay import PORTS, SoloRelay, relay_inside
from solo_state import SoloState

INSIDE = "/usr/src/ember/scripts/lab/solo_playtest.py"
USERNAME = "EMBERLAB"
CHARACTER = "Emberwalker"
ACCOUNT_ID = 9101
CHARACTER_ID = 9201
START_MAP = 0
START_ZONE = 12
# The stock Ember prototype's existing Elwynn starting location.
START = (-8949.9501953125, -132.4929962158203, 83.53119659423828, 0.0)
READY = "PASS: solo host-ready Fusion"
CLIENT_INPUT = Path("/local-input")


def partition_tables():
    root = REPO / "dbcs" / "definitions"
    client, server = [], []
    for table in required_tables(REPO):
        c = (root / "client" / (table + ".xml")).is_file()
        s = (root / "server" / (table + ".xml")).is_file()
        if c == s:
            raise db.SmokeError(f"Ambiguous or missing definition for {table}")
        (client if c else server).append(table)
    return client, server


def valid_dbc(blob, template=None):
    if len(blob) < HEADER.size:
        return False
    magic, count, fields, width, strings = HEADER.unpack_from(blob)
    if magic != b"WDBC" or not fields or not width or not strings or len(blob) != HEADER.size + count * width + strings:
        return False
    if template is not None:
        _, _, expected_fields, expected_width, _ = HEADER.unpack_from(template)
        if (fields, width) != (expected_fields, expected_width):
            return False
    return blob[-1] == 0


def archive_order(directory):
    """Order the base DBC archive before the standard numbered patch overlays."""
    result = {}
    for path in directory.iterdir():
        if not path.is_file():
            continue
        name = path.name.lower()
        if name == "dbc.mpq":
            index = 0
        elif name == "patch.mpq":
            index = 1
        elif match := re.fullmatch(r"patch-([2-9][0-9]*|1[0-9]+)\.mpq", name):
            index = int(match[1])
        else:
            continue
        if index in result:
            raise db.SmokeError("Duplicate base/patch MPQ archive name")
        result[index] = path
    if 0 not in result:
        raise db.SmokeError("No stock dbc.MPQ in Data. Use --dbc-dir with locally extracted DBCs instead.")
    return [result[index] for index in sorted(result)]


def copy_client_input(source, destination, kind):
    destination.mkdir()
    if kind == "dbc":
        required, _ = partition_tables()
        lookup = {}
        for path in source.iterdir():
            if path.is_file():
                name = path.name.lower()
                if name in lookup:
                    raise db.SmokeError("Ambiguous file names in extracted DBC directory")
                lookup[name] = path
        for table in required:
            name = table + ".dbc"
            if name.lower() not in lookup:
                raise db.SmokeError(f"Missing local client table: {name}")
            shutil.copyfile(lookup[name.lower()], destination / name)
    else:
        for path in archive_order(source):
            shutil.copyfile(path, destination / path.name.lower())


def regex_casefold(text):
    return "".join(f"[{c.lower()}{c.upper()}]" if c.isalpha() else re.escape(c) for c in text)


def extract_client_tables(work, source, tables):
    target = work / "extracted"
    target.mkdir()
    names = "|".join(regex_casefold(table) for table in tables)
    pattern = regex_casefold("DBFilesClient") + r"[\\/](?:" + names + ")" + regex_casefold(".dbc")
    expected = {(table + ".dbc").lower(): table + ".dbc" for table in tables}
    for index, archive in enumerate(archive_order(source)):
        temp = work / f"extraction-{index}"
        temp.mkdir()
        result = subprocess.run([str(INSTALL / "tools/mpqextract"), str(archive), pattern],
                                cwd=temp, text=True, capture_output=True, timeout=60, check=False)
        if result.returncode or "Extraction error:" in result.stdout:
            raise db.SmokeError(f"Could not extract required tables from {archive.name}; use --dbc-dir.")
        for file in temp.rglob("*"):
            if not file.is_file():
                continue
            name = file.relative_to(temp).as_posix().replace("\\", "/")
            match = re.fullmatch(r"DBFilesClient/(.+\.dbc)", name, re.IGNORECASE)
            if match and match[1].lower() in expected:
                shutil.copyfile(file, target / expected[match[1].lower()])
        # Archive outputs are local transient copies only.
        shutil.rmtree(temp)
    return target


def prepare_data(work, kind, source=CLIENT_INPUT):
    client, server = partition_tables()
    data = work / "solo-dbcs"
    data.mkdir()
    template = work / "templates"
    template.mkdir()
    if kind == "mpq":
        source = extract_client_tables(work, source, client)
    for table in client + server:
        definition = REPO / "dbcs" / "definitions" / ("client" if table in client else "server") / (table + ".xml")
        stem = template / table
        subprocess.run([str(INSTALL / "tools/dbcparser"), "--dbc-gen", "-d", str(definition),
                        "-o", str(stem), "--verbosity", "error"],
                       cwd=work, timeout=10, check=True)
        reference = stem.with_suffix(".dbc").read_bytes()
        if kind == "synthetic" or table in server:
            if table == "Map":
                blob = bytearray(reference)
                struct.pack_into("<I", blob, HEADER.size, START_MAP)
                struct.pack_into("<i", blob, HEADER.size + 8, 0)
            elif table == "Cfg_Categories":
                blob = synthetic_category(reference)
            else:
                blob = empty_table(reference)
        else:
            file = source / (table + ".dbc")
            if not file.is_file():
                raise db.SmokeError(f"Missing client DBC {table}; no synthetic substitution is allowed.")
            blob = file.read_bytes()
        if not valid_dbc(blob, reference):
            raise db.SmokeError(f"DBC framing/layout mismatch for {table}; use compatible 5875 data.")
        (data / (table + ".dbc")).write_bytes(blob)
    print(f"Prepared {len(client)} {'synthetic' if kind == 'synthetic' else 'local client'} and "
          f"{len(server)} generated server DBCs.", flush=True)
    return data


def parse_srpgen(output):
    """Use the unchanged upstream generator output; never print its values."""
    try:
        data = json.loads(output)
        if data["username"] != USERNAME:
            raise ValueError()
        salt = data["salt"].removeprefix("0x").removeprefix("0X")
        verifier = data["verifier"].removeprefix("0x").removeprefix("0X")
        if not re.fullmatch(r"[0-9a-fA-F]{1,64}", salt) or not re.fullmatch(r"[0-9a-fA-F]{1,64}", verifier):
            raise ValueError()
        if int(verifier, 16) == 0:
            raise ValueError()
        return salt.zfill(64), "0x" + verifier
    except (ValueError, KeyError, TypeError, AttributeError):
        raise db.SmokeError("Upstream srpgen returned invalid account material") from None


def seed_sql(salt, verifier):
    # Defensive revalidation before interpolating the generator's local output.
    if not re.fullmatch(r"[0-9a-fA-F]{64}", salt) or not re.fullmatch(r"0x[0-9a-fA-F]{1,64}", verifier):
        raise db.SmokeError("Invalid generated test account")
    x, y, z, o = START
    return f"""
INSERT INTO users (id, username, s, v, email)
VALUES ({ACCOUNT_ID}, '{USERNAME}', UNHEX('{salt}'), '{verifier}', 'emberlab@example.invalid');
INSERT INTO characters
(id, account_id, realm_id, name, internal_name, race, class, gender, skin, face, hairstyle,
 haircolour, facialhair, level, zone, map, x, y, z, o, flags, first_login, pet_display, pet_level, pet_family)
VALUES ({CHARACTER_ID}, {ACCOUNT_ID}, 1, '{CHARACTER}', '{CHARACTER.lower()}', 1, 1, 0, 0, 0, 0,
 0, 0, 1, {START_ZONE}, {START_MAP}, {x}, {y}, {z}, {o}, 0, '0', '0', '0', '0');
"""


def build_profile(work, data, password):
    profiles = make_profiles(INSTALL, work, data, password)
    combined = make_combined_profile(work, profiles)
    cfg = read_template(combined)
    for name in ("login", "realm", "world"):
        path = Path(cfg[name]["config"])
        service = read_template(path)
        if name in ("login", "realm"):
            service["network"]["interface"] = "127.0.0.1"
        else:
            service["world"]["map_id"] = str(START_MAP)
        write_config(path, service)
    return combined


def inside(kind, resume=False, fixture_step=None):
    if fixture_step and kind != "synthetic":
        raise db.SmokeError("Fixture persistence modes require synthetic input")
    if {name for _, name in socket.if_nameindex()} != {"lo"}:
        raise db.SmokeError("Refusing solo Fusion outside its no-network namespace")
    password = sys.stdin.readline(64).strip()
    if not re.fullmatch(r"[0-9a-f]{48}", password):
        raise db.SmokeError("Missing disposable DB connection input")
    with tempfile.TemporaryDirectory(prefix="ember-solo-") as directory:
        work = Path(directory)
        data = prepare_data(work, kind)
        cfg = build_profile(work, data, password)
        process = None
        stop_requested = False

        def stop(_sig, _frame):
            nonlocal stop_requested
            stop_requested = True
            if process is not None and process.poll() is None:
                process.send_signal(signal.SIGTERM)

        signal.signal(signal.SIGTERM, stop)
        signal.signal(signal.SIGINT, stop)
        log = work / "fusion.stdout"
        with log.open("wb") as output:
            process = subprocess.Popen(["stdbuf", "-oL", "-eL", str(INSTALL / "fusion"), "--config", str(cfg)],
                                       cwd=work, stdin=subprocess.DEVNULL, stdout=output,
                                       stderr=subprocess.STDOUT,
                                       env={**os.environ, "LD_LIBRARY_PATH": "/usr/local/lib"})
        try:
            deadline = time.monotonic() + 45
            while not stop_requested:
                trace = log.read_text(encoding="utf-8", errors="replace")
                if process.poll() is not None or "[fatal]" in trace.lower():
                    raise db.SmokeError("Fusion exited before solo readiness")
                if ("Local Fusion startup complete" in trace and "Local world bridge published" in trace and
                    "Updating status for realm 1 (Ember, 127.0.0.1:8085)" in trace):
                    break
                if time.monotonic() >= deadline:
                    raise db.SmokeError("Timed out waiting for solo Fusion")
                time.sleep(0.1)
            if not stop_requested:
                # Do not print credentials or private DBC content. Check the
                # locally generated account's actual roster through live RPC.
                probe_mode = {"save": "--solo-persist", "disconnect": "--solo-disconnect", "periodic": "--solo-periodic", "restore": "--solo-restored"}.get(
                    fixture_step, "--solo-resume" if resume else "--solo")
                subprocess.run([str(INSTALL / "tools/ember-lab-character-list"), probe_mode],
                               cwd=work, timeout=25 if fixture_step else 10, check=True)
                print(READY, flush=True)
            if stop_requested and process.poll() is None:
                process.send_signal(signal.SIGTERM)
            code = process.wait()
            if code or DONE not in log.read_text(encoding="utf-8", errors="replace"):
                raise db.SmokeError("Solo Fusion did not stop normally")
            print("PASS: solo Fusion stopped normally.", flush=True)
        finally:
            if process.poll() is None:
                process.send_signal(signal.SIGTERM)
                try:
                    process.wait(timeout=15)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait(timeout=5)
            print(log.read_text(encoding="utf-8", errors="replace"), flush=True)


def verify_isolation(engine, database):
    raw = db.checked(db.run(engine, "inspect", "--format", "{{json .HostConfig.PortBindings}}", database),
                     "inspect disposable port bindings")
    if json.loads(raw):
        raise db.SmokeError("Refusing any container-published ports")
    mode = db.checked(db.run(engine, "inspect", "--format", "{{.HostConfig.NetworkMode}}", database),
                      "verify no-network namespace")
    if mode.strip() != "none":
        raise db.SmokeError("Refusing a Docker network for solo Fusion")


def operator(engine, image, mysql, kind, source=None, state=None, fixture_step=None):
    key = uuid.uuid4().hex
    database = "ember-solo-db-" + key
    service = "ember-solo-fusion-" + key
    db_password = state.data["db_password"] if state else secrets.token_hex(24)
    root_password = state.data["root_password"] if state else secrets.token_hex(24)
    game_password = state.data["game_password"] if state else secrets.token_hex(6).upper()
    fresh = not state or state.fresh
    storage = ["--volume", f"{state.volume}:/var/lib/mysql"] if state else ["--tmpfs", "/var/lib/mysql:rw,exec,size=1g"]
    database_started = False
    salt = verifier = ""
    process = None
    with tempfile.TemporaryDirectory(prefix="ember-solo-host-") as directory:
        work = Path(directory)
        trace_path = work / "solo.log"
        mounts = []
        if kind != "synthetic":
            stage = work / "input"
            copy_client_input(source, stage, kind)
            # Only relabel our own temporary copies on SELinux Podman,
            # never the user's original WoW installation or extracted files.
            suffix = ":ro,Z" if engine == "podman" else ":ro"
            mounts = ["--volume", f"{stage}:{CLIENT_INPUT}{suffix}"]
        try:
            if fresh:
                try:
                    generated = db.run(engine, "run", "--rm", "--network", "none", "--cap-drop", "ALL",
                                       "--read-only", "--entrypoint", str(INSTALL / "tools/srpgen"), image,
                                       "--username", USERNAME, "--password", game_password, "--json", timeout=20)
                except subprocess.TimeoutExpired:
                    raise db.SmokeError("Upstream credential generator timed out") from None
                if generated.returncode:
                    raise db.SmokeError("Upstream credential generator failed")
                salt, verifier = parse_srpgen(generated.stdout)
            db.checked(db.run(engine, "run", "--detach", "--name", database, "--network", "none",
                              *storage,
                              "--env", "MYSQL_ROOT_PASSWORD", mysql,
                              "--bind-address=127.0.0.1", "--mysqlx=OFF",
                              env={**os.environ, "MYSQL_ROOT_PASSWORD": root_password}, timeout=45),
                       "start isolated solo database")
            database_started = True
            verify_isolation(engine, database)
            db.wait_ready(engine, database, 120)
            if fresh:
                db.checked(db.sql(engine, database, "CREATE DATABASE ember_login;"), "create disposable DB")
                schema = (REPO / "sql/mysql/login/schema.sql").read_text(encoding="utf-8")
                db.checked(db.sql(engine, database, schema, "ember_login"), "import upstream login schema")
                if db.sql(engine, database, seed_sql(salt, verifier), "ember_login").returncode:
                    raise db.SmokeError("Could not create the generated local account/character")
                sql = (
                    f"CREATE USER '{DB_USER}'@'{DB_HOST}' IDENTIFIED BY '{db_password}'; "
                    f"GRANT SELECT ON ember_login.* TO '{DB_USER}'@'{DB_HOST}'; "
                    f"GRANT UPDATE (x,y,z,o) ON ember_login.characters TO '{DB_USER}'@'{DB_HOST}';"
                )
                provision = db.sql(engine, database, sql)
                if provision.returncode:
                    detail = provision.stderr.replace(db_password, "<redacted>").strip()
                    raise db.SmokeError("Could not provision disposable service database user: " + detail)
            result = db.sql(engine, database,
                f"SELECT u.username,LENGTH(u.s),c.name,c.map,c.level FROM users u JOIN characters c "
                f"ON u.id=c.account_id WHERE u.id={ACCOUNT_ID} AND c.id={CHARACTER_ID};", "ember_login")
            if result.returncode or result.stdout.strip() != f"{USERNAME}\t32\t{CHARACTER}\t0\t1":
                raise db.SmokeError("Generated account or starter character failed DB verification")
            if state and fresh:
                state.ready()
            print("Verified local account and one level-one human warrior in isolated MySQL.", flush=True)
            print("PASS: retained solo database reopened." if state and not fresh else
                  "PASS: new solo database initialized.", flush=True)
            with trace_path.open("wb") as output:
                process = subprocess.Popen(
                    [engine, "run", "--rm", "-i", "--name", service, "--network", "container:" + database,
                     "--read-only", "--cap-drop", "ALL", "--tmpfs", "/tmp:rw,size=256m",
                     *mounts, "--entrypoint", "/usr/bin/python3", image, INSIDE, "--inside", kind,
                     *(["--resume-roster"] if not fresh else []),
                     *(["--fixture-step", fixture_step] if fixture_step else [])],
                    stdin=subprocess.PIPE, stdout=output, stderr=subprocess.STDOUT)
                process.stdin.write((db_password + "\n").encode())
                process.stdin.close()
            deadline = time.monotonic() + (180 if kind == "mpq" else 90)
            while True:
                trace = trace_path.read_text(encoding="utf-8", errors="replace")
                if process.poll() is not None:
                    raise db.SmokeError("Solo server exited before host readiness")
                if READY in trace:
                    break
                if time.monotonic() >= deadline:
                    raise db.SmokeError("Solo server did not reach readiness")
                time.sleep(0.2)
            with SoloRelay(engine, service) as relay:
                relay.verify()
                print("PASS: host loopback reached real isolated login/realm listeners and received the normal initial realm challenge.", flush=True)
                if kind == "synthetic":
                    print("PASS: disposable starter roster and host endpoints verified; no stock client login.", flush=True)
                else:
                    print(f"Local account: {USERNAME}\n{'Persistent' if state else 'Temporary'} password: {game_password}\n"
                          f"Realm: Ember | character: {CHARACTER}\n"
                          "In your offline 5875 client's realmlist.wtf use: set realmlist 127.0.0.1\n"
                          + ("Leave this terminal running while testing. Ctrl-C stops the server but retains your realm."
                             if state else "Leave this terminal running while testing. Ctrl-C stops and deletes this disposable realm."),
                          flush=True)
                    try:
                        process.wait()
                    except KeyboardInterrupt:
                        pass
            if process.poll() is None:
                db.checked(db.run(engine, "stop", "--time", "20", service, timeout=30), "stop solo Fusion")
            code = process.wait(timeout=30)
            trace = trace_path.read_text(encoding="utf-8", errors="replace")
            if code or "PASS: solo Fusion stopped normally." not in trace:
                raise db.SmokeError("Solo server did not confirm clean shutdown")
            print("PASS: solo playtest stack stopped.", flush=True)
        finally:
            if process is not None:
                if process.poll() is None:
                    db.run(engine, "stop", "--time", "15", service, timeout=25)
                    try:
                        process.wait(timeout=20)
                    except subprocess.TimeoutExpired:
                        process.kill()
                        process.wait(timeout=5)
                if trace_path.is_file():
                    trace = trace_path.read_text(encoding="utf-8", errors="replace")
                    for value in (game_password, db_password, root_password, salt, verifier):
                        if value:
                            trace = trace.replace(value, "<redacted>")
                    print(trace, flush=True)
            try:
                check_cleanup(engine, service)
            finally:
                if state:
                    # Stop MySQL cleanly before removing the container, and
                    # never request volume removal for persistent state.
                    if database_started:
                        db.checked(db.run(engine, "stop", "--time", "30", database, timeout=40),
                                   "stop retained solo database")
                        db.checked(db.run(engine, "rm", database), "remove solo database container")
                    state.verify_volume()
                else:
                    check_cleanup(engine, database)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--engine", choices=("docker", "podman"), default="docker")
    parser.add_argument("--image", default="ember-lab-fusion:local")
    parser.add_argument("--inside", choices=("dbc", "mpq", "synthetic"), help=argparse.SUPPRESS)
    parser.add_argument("--relay", choices=PORTS, type=int, help=argparse.SUPPRESS)
    parser.add_argument("--resume-roster", action="store_true", help=argparse.SUPPRESS)
    parser.add_argument("--fixture-step", choices=("save", "disconnect", "periodic", "restore"), help=argparse.SUPPRESS)
    parser.add_argument("--state-dir", type=Path, help="opt-in private persistent solo realm directory (0700)")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--dbc-dir", type=Path, help="already extracted, local 5875 client DBC directory")
    mode.add_argument("--client-data", type=Path, help="locally owned stock 5875 Data directory")
    mode.add_argument("--synthetic-check", action="store_true", help="isolated CI/bootstrap check with no client")
    mode.add_argument("--persistent-check", action="store_true", help="isolated synthetic save/restart volume check")
    args = parser.parse_args()
    try:
        if args.relay:
            relay_inside(args.relay)
            return 0
        if args.inside:
            inside(args.inside, args.resume_roster, args.fixture_step)
            return 0
        if args.dbc_dir:
            kind, source = "dbc", args.dbc_dir.resolve()
        elif args.client_data:
            kind, source = "mpq", args.client_data.resolve()
        elif args.synthetic_check or args.persistent_check:
            kind, source = "synthetic", None
        else:
            parser.error("provide --client-data or --dbc-dir (or --synthetic-check for CI)")
        if source is not None and not source.is_dir():
            raise db.SmokeError("Local client input directory missing")
        image = db.checked(db.run(args.engine, "image", "inspect", "--format", "{{.Id}}", args.image),
                           "locate prebuilt Ember builder image")
        mysql = db.checked(db.run(args.engine, "image", "inspect", "--format", "{{.Id}}", db.IMAGE),
                           "locate pre-pulled MySQL image")
        if args.state_dir and (args.synthetic_check or args.persistent_check):
            parser.error("synthetic checks cannot use player state")
        if args.persistent_check:
            # This test owns a random, labeled volume and a private temporary
            # directory. Never touch a pre-existing player volume.
            for save_mode in ("save", "disconnect", "periodic"):
                with tempfile.TemporaryDirectory(prefix="ember-solo-state-fixture-") as directory:
                    state_path = Path(directory) / "state"
                    state = SoloState(state_path, args.engine, mysql)
                    try:
                        with state:
                            operator(args.engine, image, mysql, kind, state=state, fixture_step=save_mode)
                        with SoloState(state_path, args.engine, mysql) as restored:
                            operator(args.engine, image, mysql, kind, state=restored, fixture_step="restore")
                        print(f"PASS: isolated solo database volume and saved character survived cold full-stack restart ({save_mode}).", flush=True)
                    finally:
                        if state.created_volume:
                            state.verify_volume()
                            db.checked(db.run(args.engine, "volume", "rm", state.volume), "remove only the generated fixture volume")
        elif args.state_dir:
            with SoloState(args.state_dir, args.engine, mysql) as state:
                operator(args.engine, image, mysql, kind, source, state)
        else:
            operator(args.engine, image, mysql, kind, source)
        return 0
    except (db.SmokeError, OSError, ValueError, KeyError, subprocess.SubprocessError) as exc:
        print(f"Solo playtest FAILED: {exc}", file=sys.stderr)
        return 1
    except KeyboardInterrupt:
        return 130


if __name__ == "__main__":
    sys.exit(main())
