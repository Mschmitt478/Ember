# SPDX-License-Identifier: MPL-2.0
"""Seed and verify Ember's own MySQL schemas in an isolated, disposable container."""
import argparse
import os
from pathlib import Path
import secrets
import subprocess
import sys
import time
import uuid

REPO = Path(__file__).resolve().parents[2]
IMAGE = "docker.io/library/mysql:8.0"
LOGIN_EXPECTED = [
    "ember\t127.0.0.1\t8085",
    "characters\t1", "schema_history\t1", "users\t1",
    "0", "characters",
]
LOGIN_QUERY = """
SELECT name, ip, port FROM realms ORDER BY id;
SELECT table_name, COUNT(*) FROM information_schema.tables
 WHERE table_schema=DATABASE() AND table_name IN ('characters','schema_history','users')
 GROUP BY table_name ORDER BY table_name;
SELECT COUNT(*) FROM characters;
SELECT table_name FROM information_schema.key_column_usage
 WHERE table_schema=DATABASE() AND table_name='characters'
   AND referenced_table_name='realms' AND column_name='realm_id';
"""
WORLD_QUERY = """
SELECT table_name FROM information_schema.tables
 WHERE table_schema=DATABASE() AND table_name='schema_history';
SELECT COUNT(*) FROM schema_history;
"""


class SmokeError(Exception):
    pass


def run(engine, *args, timeout=30, input_text=None, env=None):
    return subprocess.run(
        [engine, *args], input=input_text, text=True, capture_output=True,
        timeout=timeout, env=env, check=False,
    )


def checked(result, step):
    if result.returncode:
        raise SmokeError(f"{step} failed: {result.stderr.strip() or result.stdout.strip()}")
    return result.stdout.strip()


def sql(engine, name, statement, database=None, timeout=30):
    # The password stays inside this throwaway container. SQL is sent on stdin.
    return run(
        engine, "exec", "-i", name, "sh", "-ec",
        'export MYSQL_PWD="$MYSQL_ROOT_PASSWORD"; exec mysql --protocol=socket -uroot -BN "$@"',
        "mysql", *([database] if database else []), input_text=statement, timeout=timeout,
    )


def wait_ready(engine, name, seconds):
    deadline = time.monotonic() + seconds
    while (remaining := deadline - time.monotonic()) > 0:
        try:
            result = run(
                engine, "exec", name, "sh", "-ec",
                '[ "$(cat /proc/1/comm)" = mysqld ] && '
                'export MYSQL_PWD="$MYSQL_ROOT_PASSWORD" && '
                'exec mysql --protocol=socket -uroot -BN -e "SELECT 1"',
                timeout=min(remaining, 5),
            )
            if result.returncode == 0 and result.stdout.strip() == "1":
                return
        except subprocess.TimeoutExpired:
            pass
        time.sleep(min(1, max(0, deadline - time.monotonic())))
    raise SmokeError(f"MySQL did not become ready in {seconds} seconds")


def smoke(engine, image_id, startup_timeout):
    name = "ember-db-smoke-" + uuid.uuid4().hex
    env = {**os.environ, "MYSQL_ROOT_PASSWORD": secrets.token_hex(24)}
    try:
        checked(run(
            engine, "run", "--detach", "--name", name, "--network", "none",
            "--tmpfs", "/var/lib/mysql:rw,exec,size=1g",
            "--env", "MYSQL_ROOT_PASSWORD", image_id,
            env=env, timeout=45,
        ), "start disposable MySQL")
        wait_ready(engine, name, startup_timeout)
        checked(sql(engine, name, "CREATE DATABASE ember_login; CREATE DATABASE ember_world;"),
                "create lab databases")
        for schema in ("login", "world"):
            source = REPO / "sql" / "mysql" / schema / "schema.sql"
            checked(sql(engine, name, source.read_text(encoding="utf-8"), "ember_" + schema),
                    f"import {schema} schema")
        login = checked(sql(engine, name, LOGIN_QUERY, "ember_login"), "query login").lower()
        world = checked(sql(engine, name, WORLD_QUERY, "ember_world"), "query world")
        if login.splitlines() != LOGIN_EXPECTED:
            raise SmokeError(f"unexpected login seed: {login!r}")
        if world.splitlines() != ["schema_history", "0"]:
            raise SmokeError(f"unexpected world seed: {world!r}")
        return "Ember realm at 127.0.0.1:8085, character-to-realm FK, empty world history"
    finally:
        # Name is unique to this invocation. Never clean up a shared engine or named volume.
        result = run(engine, "rm", "--force", "--volumes", name, timeout=30)
        if result.returncode and "no such container" not in result.stderr.lower() \
                and "no container with name or id" not in result.stderr.lower():
            raise SmokeError(f"could not remove disposable container {name}: {result.stderr.strip()}")


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--engine", choices=("docker", "podman"), default="docker")
    parser.add_argument("--startup-timeout", type=int, default=120, metavar="SECONDS")
    args = parser.parse_args(argv)
    if not 1 <= args.startup_timeout <= 600:
        parser.error("--startup-timeout must be 1–600 seconds")
    try:
        image = run(args.engine, "image", "inspect", "--format", "{{.Id}}", IMAGE)
        if image.returncode:
            print(f"Fetching {IMAGE} (first run only)...", flush=True)
            checked(run(args.engine, "pull", IMAGE, timeout=300), "pull MySQL image")
            image = run(args.engine, "image", "inspect", "--format", "{{.Id}}", IMAGE)
        image_id = checked(image, "inspect MySQL image")
        print(f"MySQL image: {image_id}", flush=True)
        results = []
        for index in (1, 2):
            results.append(smoke(args.engine, image_id, args.startup_timeout))
            print(f"Seed {index}/2 OK and removed: {results[-1]}", flush=True)
        if results[0] != results[1]:
            raise SmokeError("fresh seeds disagreed")
    except (OSError, SmokeError, subprocess.TimeoutExpired) as exc:
        print(f"Database smoke FAILED: {exc}", file=sys.stderr)
        return 1
    print("PASS: two clean MySQL seeds matched. Fusion and client login were not tested.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
