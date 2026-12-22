import os
import pathlib
import socket
import ssl
import subprocess
import tempfile
import unittest

from support import BIN, HOST, TIMEOUT, free_port


class TlsTest(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.directory = pathlib.Path(directory.name)

    def certificate(self, name, ip):
        cert = self.directory / (name + ".pem")
        key = self.directory / (name + ".key")
        subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes",
                        "-days", "1", "-subj", "/CN=TerMess", "-addext",
                        "subjectAltName=IP:" + ip, "-keyout", key, "-out", cert],
                       check=True, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
        return cert, key

    def start(self, cert, key, room_token=None):
        self.port = free_port()
        env = dict(os.environ, TERMESS_TLS_CERT=str(cert), TERMESS_TLS_KEY=str(key))
        if room_token is not None:
            env["TERMESS_ROOM_TOKEN"] = room_token
        server = subprocess.Popen([BIN / "termess-server", str(self.port)],
                                  env=env, stdout=subprocess.PIPE)
        self.addCleanup(server.stdout.close)
        self.addCleanup(server.wait, TIMEOUT)
        self.addCleanup(server.terminate)
        self.assertIn(b"Listening", server.stdout.readline())

    def client(self, ca, commands="/quit\n"):
        return subprocess.run([BIN / "termess-client", "alice", str(self.port)],
                              input=commands, capture_output=True, text=True, timeout=10,
                              env=dict(os.environ, TERMESS_TLS_CA=str(ca)))

    def test_delivery_and_trust(self):
        cert, key = self.certificate("server", HOST)
        self.start(cert, key)
        ctx = ssl.create_default_context(cafile=str(cert))
        with socket.create_connection((HOST, self.port), timeout=TIMEOUT) as raw:
            with ctx.wrap_socket(raw, server_hostname=HOST) as bob, bob.makefile("rb") as stream:
                bob.sendall(b"NAME bob\n")
                self.assertEqual(stream.readline(), b"OK NAME\n")
                result = self.client(cert, "/msg bob encrypted\n/quit\n")
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertEqual(stream.readline(), b"MSG alice encrypted\n")
        unrelated, _ = self.certificate("unrelated", HOST)
        self.assertNotEqual(self.client(unrelated).returncode, 0)

    def test_tls_listener_rejects_plaintext(self):
        cert, key = self.certificate("server", HOST)
        self.start(cert, key)
        with socket.create_connection((HOST, self.port), timeout=TIMEOUT) as raw:
            raw.sendall(b"NAME alice\n")
            try:
                reply = raw.recv(4096)
            except ConnectionResetError:
                reply = b""
            self.assertNotIn(b"OK NAME", reply)
        self.assertEqual(self.client(cert).returncode, 0)

    def test_room_requires_invitation_over_tls(self):
        token = "a" * 48
        cert, key = self.certificate("room", HOST)
        self.start(cert, key, room_token=token)
        ctx = ssl.create_default_context(cafile=str(cert))

        def exchange(frame):
            with socket.create_connection((HOST, self.port), timeout=TIMEOUT) as raw:
                with ctx.wrap_socket(raw, server_hostname=HOST) as peer, peer.makefile("rb") as stream:
                    peer.sendall(frame)
                    return stream.readline()

        self.assertEqual(exchange(b"NAME alice\n"), b"ERR INVITE_REQUIRED\n")
        self.assertEqual(exchange(b"INVITE " + b"b" * 48 + b" alice\n"), b"ERR INVITE_REQUIRED\n")
        self.assertEqual(exchange(f"INVITE {token} alice\n".encode()), b"OK NAME\n")

    def test_ip_mismatch(self):
        cert, key = self.certificate("wrong-ip", "192.0.2.1")
        self.start(cert, key)
        result = self.client(cert)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("TLS", result.stderr)

    def test_network_bind_requires_tls(self):
        env = os.environ.copy()
        for key in ("TERMESS_TLS_CERT", "TERMESS_TLS_KEY"):
            env.pop(key, None)
        result = subprocess.run([BIN / "termess-server", str(free_port()), "0.0.0.0"],
                                capture_output=True, env=env, timeout=TIMEOUT)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn(b"TERMESS_TLS_CERT", result.stderr)
