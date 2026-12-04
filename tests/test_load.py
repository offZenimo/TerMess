import unittest
from contextlib import ExitStack

from support import Server


class LoadTest(unittest.TestCase):
    def test_32_clients_send_20_messages_each(self):
        server = Server(self)
        with ExitStack() as stack:
            peers = [server.connect(stack, f"user{i}") for i in range(32)]
            for index, peer in enumerate(peers):
                recipient = (index + 1) % len(peers)
                peer.send("".join(f"SEND user{recipient} message {seq}\n" for seq in range(20)))

            for index, peer in enumerate(peers):
                previous = (index - 1) % len(peers)
                expected = ["OK SEND"] * 20
                expected.extend(f"MSG user{previous} message {seq}" for seq in range(20))
                self.assertCountEqual([peer.line() for _ in range(40)], expected)
