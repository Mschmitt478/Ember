# SPDX-License-Identifier: MPL-2.0
"""Two fixed host-loopback connections into the disposable no-network realm.

This is a transparent byte stream, not an authentication or game-protocol
implementation. The server and all game data remain in a --network none
namespace. No Docker socket is mounted into either container.
"""
import contextlib
import os
import select
import socket
import socketserver
import struct
import subprocess
import sys
import threading

PORTS = (3724, 8085)
READY_BYTE = b"\x01"
INSIDE_SCRIPT = "/usr/src/ember/scripts/lab/solo_playtest.py"


def pump(sock, source, sink, stopped=lambda: False):
    """Copy raw data in both directions, with bounded read chunks."""
    reading = True
    while not stopped():
        readable, _, _ = select.select([sock, source] if reading else [sock], [], [], 0.5)
        if sock in readable:
            data = sock.recv(65536)
            if not data:
                break
            remaining = memoryview(data)
            while remaining:
                sent = sink.write(remaining)
                if not sent:
                    raise OSError("Relay stream closed")
                remaining = remaining[sent:]
            sink.flush()
        if reading and source in readable:
            data = os.read(source.fileno(), 65536)
            if not data:
                with contextlib.suppress(OSError):
                    sock.shutdown(socket.SHUT_WR)
                reading = False
            else:
                sock.sendall(data)


def relay_inside(port):
    if port not in PORTS or {name for _, name in socket.if_nameindex()} != {"lo"}:
        raise ValueError("Solo relay requires the isolated loopback namespace and a fixed game port.")
    with socket.create_connection(("127.0.0.1", port), timeout=3) as target:
        target.settimeout(None)
        sys.stdout.buffer.write(READY_BYTE)
        sys.stdout.buffer.flush()
        pump(target, sys.stdin.buffer, sys.stdout.buffer)


class Handler(socketserver.BaseRequestHandler):
    def handle(self):
        server = self.server
        if not server.slots.acquire(blocking=False):
            return
        process = None
        try:
            process = subprocess.Popen(
                [server.engine, "exec", "-i", server.container, "/usr/bin/python3",
                 INSIDE_SCRIPT, "--relay", str(server.server_address[1])],
                stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, bufsize=0)
            # The byte is generated only after a genuine connection to Fusion.
            # It is consumed here and never sent to the WoW client.
            if not select.select([process.stdout], [], [], 10)[0] or os.read(process.stdout.fileno(), 1) != READY_BYTE:
                return
            server.connected.set()
            pump(self.request, process.stdout, process.stdin, server.stopped.is_set)
        except (OSError, ValueError, subprocess.SubprocessError):
            # A local disconnect is normal; the caller will see EOF.
            pass
        finally:
            if process is not None:
                with contextlib.suppress(OSError):
                    process.stdin.close()
                if process.poll() is None:
                    with contextlib.suppress(OSError):
                        process.terminate()
                    try:
                        process.wait(timeout=3)
                    except subprocess.TimeoutExpired:
                        process.kill()
                        process.wait(timeout=3)
                process.stdout.close()
            server.slots.release()


class RelayServer(socketserver.ThreadingTCPServer):
    allow_reuse_address = True
    daemon_threads = True

    def __init__(self, engine, container, port):
        self.engine = engine
        self.container = container
        self.stopped = threading.Event()
        self.connected = threading.Event()
        self.slots = threading.BoundedSemaphore(4)
        super().__init__(("127.0.0.1", port), Handler)


class SoloRelay:
    def __init__(self, engine, container):
        self.engine = engine
        self.container = container
        self.servers = []
        self.threads = []

    def __enter__(self):
        try:
            for port in PORTS:
                self.servers.append(RelayServer(self.engine, self.container, port))
            for server in self.servers:
                thread = threading.Thread(target=server.serve_forever, kwargs={"poll_interval": 0.1},
                                          daemon=True)
                thread.start()
                self.threads.append(thread)
            return self
        except BaseException:
            self.close()
            raise

    def close(self):
        for server in self.servers:
            server.stopped.set()
        for server in self.servers[:len(self.threads)]:
            server.shutdown()
        for server in self.servers:
            server.server_close()
        for thread in self.threads:
            thread.join(timeout=2)
        self.servers.clear()
        self.threads.clear()

    def __exit__(self, *_args):
        self.close()

    def verify(self):
        for server in self.servers:
            port = server.server_address[1]
            with socket.create_connection(("127.0.0.1", port), timeout=10) as client:
                if not server.connected.wait(timeout=10):
                    raise OSError(f"Host relay could not reach actual Fusion listener on {port}")
                if port == 8085:
                    # The normal initial realm challenge is sent before login.
                    # Verify its framing/opcode only; never log the random seed.
                    header = receive_exact(client, 4)
                    if struct.unpack(">H", header[:2])[0] != 6 or struct.unpack("<H", header[2:])[0] != 0x1ec:
                        raise OSError("Realm listener did not send the expected initial challenge")
                    receive_exact(client, 4)


def receive_exact(sock, length):
    data = bytearray()
    while len(data) < length:
        chunk = sock.recv(length - len(data))
        if not chunk:
            raise OSError("Realm listener closed before the initial packet")
        data.extend(chunk)
    return bytes(data)
