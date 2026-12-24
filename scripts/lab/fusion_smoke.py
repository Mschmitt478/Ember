# SPDX-License-Identifier: MPL-2.0
"""Boot and gracefully stop Fusion with only its discovery service enabled."""
import argparse
import configparser
import os
from pathlib import Path
import signal
import socket
import subprocess
import sys
import tempfile
import time

INSTALL = Path("/usr/local/bin")
INSIDE = "/usr/src/ember/scripts/lab/fusion_smoke.py"
SERVICES = ("mdns", "account", "character", "realm", "login", "world")
READY = "MDNS-SD started successfully"
STOPPED = "MDNS-SD shutting down"
DONE = "Fusion terminated"
PORT = 16010


class SmokeError(Exception):
    pass


def read_template(path):
    config = configparser.ConfigParser(interpolation=None, inline_comment_prefixes=("#",))
    with path.open(encoding="utf-8") as stream:
        config.read_file(stream)
    return config


def make_profile(install, work):
    mdns = read_template(install / "configs" / "mdns.conf.dist")
    mdns["mdns"]["interface"] = "127.0.0.1"
    mdns["spark"].update(address="127.0.0.1", port=str(PORT))
    mdns["metrics"]["enabled"] = "false"
    mdns_path = work / "mdns.conf"
    with mdns_path.open("w", encoding="utf-8") as stream:
        mdns.write(stream)

    fusion = read_template(install / "configs" / "fusion.conf.dist")
    for service in SERVICES:
        fusion[service].update(
            active="true" if service == "mdns" else "false",
            config=str(mdns_path if service == "mdns" else work / (service + ".unused")),
            file=str(work / (service + ".log")),
        )
    fusion["console_log"].pop("history_file", None)
    fusion["console_log"].update(
        enable_input="false", verbosity="info", colours="false",
        history="false", history_path=str(work / "fusion.hist"),
    )
    fusion["remote_log"]["verbosity"] = "none"
    fusion["file_log"].update(verbosity="none", path=str(work / "fusion.log"))
    fusion_path = work / "fusion.conf"
    with fusion_path.open("w", encoding="utf-8") as stream:
        fusion.write(stream)
    return fusion_path


def run_inside():
    interfaces = {name for _, name in socket.if_nameindex()}
    if interfaces != {"lo"}:
        raise SmokeError("Refusing to run without container-only loopback (use --network none).")
    with tempfile.TemporaryDirectory(prefix="ember-fusion-") as temp:
        work = Path(temp)
        cfg = make_profile(INSTALL, work)
        log = work / "output.log"
        with log.open("wb") as output:
            process = subprocess.Popen(
                ["stdbuf", "-oL", "-eL", str(INSTALL / "fusion"), "--config", str(cfg)],
                cwd=work, env={**os.environ, "LD_LIBRARY_PATH": "/usr/local/lib"},
                stdin=subprocess.DEVNULL, stdout=output, stderr=subprocess.STDOUT,
            )
            try:
                deadline = time.monotonic() + 15
                while READY not in log.read_text(encoding="utf-8", errors="replace"):
                    if process.poll() is not None or time.monotonic() >= deadline:
                        raise SmokeError("Fusion exited or timed out before discovery reported ready.")
                    time.sleep(0.1)
                if process.poll() is not None:
                    raise SmokeError("Fusion did not stay up after readiness.")
                with socket.create_connection(("127.0.0.1", PORT), timeout=2):
                    pass
                print("Ready: discovery started and its RPC listener accepted loopback.", flush=True)
                process.send_signal(signal.SIGTERM)
                if process.wait(timeout=10):
                    raise SmokeError("Fusion did not exit with status 0 after SIGTERM.")
                finished = log.read_text(encoding="utf-8", errors="replace")
                if STOPPED not in finished or DONE not in finished:
                    raise SmokeError("Fusion exited without both shutdown markers.")
            finally:
                if process.poll() is None:
                    process.kill()
                    process.wait(timeout=5)
                print(log.read_text(encoding="utf-8", errors="replace"), end="", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--engine", choices=("docker", "podman"), default="docker")
    parser.add_argument("--image", default="ember-lab-fusion:local")
    parser.add_argument("--inside", action="store_true", help=argparse.SUPPRESS)
    args = parser.parse_args()
    try:
        if args.inside:
            run_inside()
        else:
            # Inspect first: never pull an image by accident when starting the smoke.
            image = subprocess.check_output(
                [args.engine, "image", "inspect", "--format", "{{.Id}}", args.image],
                text=True, timeout=15,
            ).strip()
            if not image:
                raise SmokeError("Build the local builder image before running the smoke.")
            print("Fusion builder image: " + image, flush=True)
            subprocess.run(
                [args.engine, "run", "--rm", "--network", "none", "--cap-drop", "ALL",
                 "--read-only", "--tmpfs", "/tmp:rw,size=32m",
                 "--entrypoint", "/usr/bin/python3", image, INSIDE, "--inside"],
                timeout=45, check=True,
            )
            print("PASS: Fusion booted discovery and shut it down cleanly. Login and world were not tested.")
    except (OSError, ValueError, KeyError, configparser.Error, SmokeError,
            subprocess.SubprocessError) as exc:
        print("Fusion smoke FAILED: " + str(exc), file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
