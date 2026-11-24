import subprocess
import unittest
from contextlib import ExitStack

from support import BIN, TIMEOUT, Server


class IntegrationTest(unittest.TestCase):
    def setUp(self):
        self.server = Server(self)

    def test_fragmented_commands_private_message_and_quit(self):
        with ExitStack() as stack:
            alice = self.server.connect(stack)
            bob = self.server.connect(stack, "bob")
            alice.send("NA")
            alice.send("ME alice\r\nSEND bob Привет!\nQUIT\n")
            self.assertEqual(alice.line(), "OK NAME")
            self.assertEqual(alice.line(), "OK SEND")
            self.assertEqual(alice.line(), "BYE")
            self.assertEqual(bob.line(), "MSG alice Привет!")

    def test_duplicate_nickname_and_offline_recipient(self):
        with ExitStack() as stack:
            self.server.connect(stack, "alice")
            peer = self.server.connect(stack)
            peer.send("SEND alice hey\nNAME alice\nNAME bob\nSEND offline hi\n")
            self.assertEqual(peer.line(), "ERR NAME_REQUIRED")
            self.assertEqual(peer.line(), "ERR NAME_IN_USE")
            self.assertEqual(peer.line(), "OK NAME")
            self.assertEqual(peer.line(), "ERR RECIPIENT_OFFLINE")

    def test_line_limit_disconnects_only_the_invalid_client(self):
        with ExitStack() as stack:
            peer = self.server.connect(stack, "alice")
            peer.send("X" * 1026 + "\n")
            self.assertEqual(peer.line(), "ERR LINE_TOO_LONG")
            self.assertEqual(peer.line(), "")
            self.server.connect(stack, "bob")

    def test_terminal_client_can_send_and_quit(self):
        with ExitStack() as stack:
            bob = self.server.connect(stack, "bob")
            result = subprocess.run(
                [BIN / "termess-client", "alice", str(self.server.port)],
                input="/msg bob hello\n/quit\n",
                text=True,
                capture_output=True,
                timeout=TIMEOUT,
            )
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn("Connected as alice.", result.stdout)
            self.assertIn("Sent.", result.stdout)
            self.assertEqual(bob.line(), "MSG alice hello")
