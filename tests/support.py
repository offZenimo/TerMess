import os
import pathlib
import socket
import subprocess
import time

ROOT = pathlib.Path(__file__).resolve().parents[1]
BIN = ROOT / "build"
HOST = "127.0.0.1"
TIMEOUT = 4


def free_port():
    with socket.socket() as sock:
        sock.bind((HOST, 0))
        return sock.getsockname()[1]


class Server:
    def __init__(self, case, port=None, args=(), env=None):
        self.port = free_port() if port is None else port
        self.process = subprocess.Popen(
            [BIN / "termess-server", str(self.port), *args],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
            env=os.environ.copy() | (env or {}),
        )
        case.addCleanup(self.stop)
        deadline = time.monotonic() + TIMEOUT
        while time.monotonic() < deadline and self.process.poll() is None:
            try:
                with socket.create_connection((HOST, self.port), timeout=0.1):
                    return
            except OSError:
                time.sleep(0.02)
        raise AssertionError(f"Server did not start, exit={self.process.poll()}")

    def stop(self):
        if self.process.poll() is None:
            self.process.terminate()
            try:
                self.process.wait(timeout=TIMEOUT)
            except subprocess.TimeoutExpired:
                self.process.kill()
                self.process.wait(timeout=TIMEOUT)

    def connect(self, stack, name=None):
        sock = stack.enter_context(socket.create_connection((HOST, self.port), timeout=TIMEOUT))
        stream = stack.enter_context(sock.makefile("rb"))
        peer = Peer(sock, stream)
        if name is not None:
            peer.send(f"NAME {name}\n")
            response = peer.line()
            if response != "OK NAME":
                raise AssertionError(f"Could not register {name}: {response}")
        return peer


class Peer:
    def __init__(self, sock, stream):
        self.sock = sock
        self.stream = stream

    def send(self, data):
        self.sock.sendall(data.encode())

    def line(self):
        return self.stream.readline().decode().removesuffix("\n")
