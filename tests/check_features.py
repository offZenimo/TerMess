import base64
import os
import pathlib
import select
import socket
import sqlite3
import subprocess
import tempfile
import time
import unittest
from contextlib import ExitStack, contextmanager

BIN = pathlib.Path(__file__).resolve().parents[1] / "build"
HOST = "127.0.0.1"
TIMEOUT = 6


def free_port():
    with socket.socket() as sock:
        sock.bind((HOST, 0))
        return sock.getsockname()[1]


def stop(process):
    if process.poll() is None:
        process.terminate()
        try:
            process.wait(timeout=TIMEOUT)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait(timeout=TIMEOUT)


@contextmanager
def serve(port, *args):
    with subprocess.Popen(
        [BIN / "termess-server", str(port), *map(str, args)],
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
    ) as process:
        try:
            assert select.select([process.stdout], [], [], TIMEOUT)[0], "Server did not start"
            startup = process.stdout.readline()
            assert startup.startswith(b"Listening on "), f"Server failed to start: {startup.decode(errors='replace').strip()}"
            yield process
        finally:
            stop(process)


class Peer:
    def __init__(self, stack, port):
        self.socket = stack.enter_context(socket.create_connection((HOST, port), timeout=TIMEOUT))
        self.stream = stack.enter_context(self.socket.makefile("rb"))

    def send(self, command):
        self.socket.sendall((command + "\n").encode())

    def line(self):
        return self.stream.readline().decode().removesuffix("\n")

    def exchange(self, command):
        self.send(command)
        return self.line()


class FeatureTest(unittest.TestCase):
    def test_history_day_reads_older_messages_only_for_participants(self):
        port = free_port()
        with tempfile.TemporaryDirectory() as temp:
            database = pathlib.Path(temp).resolve() / "old-history.sqlite"
            with serve(port, HOST, 16, database), ExitStack() as stack:
                for name in ("alice", "bob", "eve"):
                    peer = Peer(stack, port)
                    self.assertEqual(peer.exchange(f"AUTH {name} " + name[0] * 64), "OK NAME")
            start = 1_780_358_400
            end = start + 86400
            with sqlite3.connect(database) as db:
                db.executemany("INSERT INTO messages(sender,recipient,body,sent_at,deleted) VALUES(?,?,?,?,?)", [
                    ("alice", "bob", "unknown date", 0, 0),
                    ("alice", "bob", "previous day", start - 1, 0),
                    ("bob", "alice", "first of target day", start, 0),
                    ("alice", "bob", "", start + 1, 1),
                    ("eve", "bob", "separate conversation", start + 2, 0),
                    ("alice", "bob", "next day", end, 0),
                ] + [("alice", "bob", f"recent {i}", end + i + 1, 0) for i in range(25)])
            with serve(port, HOST, 16, database), ExitStack() as stack:
                alice, eve = Peer(stack, port), Peer(stack, port)
                for peer, name in [(alice, "alice"), (eve, "eve")]:
                    self.assertEqual(peer.exchange(f"AUTH {name} " + name[0] * 64), "OK NAME")
                    self.assertEqual(peer.exchange("CAPS CHAT_ACTIONS3"), "OK CAPS CHAT_ACTIONS3")
                alice.send("HISTORY bob")
                lines = []
                while (line := alice.line()) != "OK HISTORY":
                    lines.append(line)
                self.assertFalse(any("first of target day" in line for line in lines))
                self.assertEqual(alice.exchange(f"HISTORY_DAY bob {start} {end}"),
                                 "HISTORY 3 bob alice 0 SENT BODY first of target day")
                self.assertEqual(alice.line(), f"SENT_AT 3 {start}")
                self.assertEqual(alice.line(), "OK HISTORY_DAY")
                self.assertEqual(eve.exchange(f"HISTORY_DAY alice {start} {end}"), "OK HISTORY_DAY")
                self.assertEqual(alice.exchange(f"HISTORY_DAY bob {end} {start}"), "ERR USAGE_HISTORY")
                self.assertEqual(alice.exchange(f"HISTORY_DAY bob {start} {end + 10800}"), "ERR USAGE_HISTORY")

    def test_scheduled_message_and_poll_persist_or_expire_as_expected(self):
        port = free_port()
        with tempfile.TemporaryDirectory() as temp:
            database = pathlib.Path(temp).resolve() / "interaction.sqlite"
            for restart in (False, True):
                with ExitStack() as stack:
                    stack.enter_context(serve(port, HOST, 16, database))
                    alice, bob = Peer(stack, port), Peer(stack, port)
                    for peer, name in [(alice, "alice"), (bob, "bob")]:
                        self.assertEqual(peer.exchange(f"AUTH {name} " + name[0] * 64), "OK NAME")
                        self.assertEqual(peer.exchange("CAPS CHAT_ACTIONS3"), "OK CAPS CHAT_ACTIONS3")
                    if not restart:
                        self.assertEqual(alice.exchange("POLL_CREATE USER bob Day?|Monday|Tuesday"), "STATE 1 SENT")
                        self.assertRegex(alice.line(), r"^SENT_AT 1 \d+$")
                        self.assertEqual(alice.line(), "POLL_STATE 1 -1 0 0 |Monday|Tuesday")
                        self.assertEqual(bob.line(), "MSG2 1 alice 0 Day?")
                        self.assertRegex(bob.line(), r"^SENT_AT 1 \d+$")
                        self.assertEqual(bob.line(), "POLL_STATE 1 -1 0 0 |Monday|Tuesday")
                        self.assertEqual(bob.exchange("VOTE 1 2"), "ERR INVALID_POLL")
                        self.assertEqual(bob.exchange("VOTE 1 1"), "POLL_STATE 1 1 0 1 |Monday|Tuesday")
                        self.assertEqual(bob.line(), "OK VOTE 1")
                        self.assertEqual(alice.line(), "POLL_STATE 1 -1 0 1 |Monday|Tuesday")
                        self.assertEqual(alice.exchange("CHAT_TTL USER bob 60"), "TIMER USER bob 60")
                        self.assertEqual(alice.line(), "OK CHAT_TTL")
                        self.assertEqual(bob.line(), "TIMER USER alice 60")
                        self.assertEqual(alice.exchange("SEND_TTL bob 2 0 expires"), "STATE 2 SENT")
                        sent = int(alice.line().split()[-1])
                        deadline = int(alice.line().split()[-1])
                        self.assertEqual(deadline, sent + 2)
                        self.assertEqual(bob.line(), "MSG2 2 alice 0 expires")
                        self.assertEqual(bob.line(), f"SENT_AT 2 {sent}")
                        self.assertEqual(bob.line(), f"EXPIRES_AT 2 {deadline}")
                    else:
                        self.assertEqual(bob.exchange("CHAT_TTL USER alice"), "TIMER USER alice 60")
                        self.assertEqual(bob.line(), "OK CHAT_TTL")
                        self.assertEqual(bob.exchange("HISTORY alice"), "HISTORY 1 alice bob 0 SENT BODY Day?")
                        self.assertRegex(bob.line(), r"^SENT_AT 1 \d+$")
                        self.assertEqual(bob.line(), "POLL_STATE 1 1 0 1 |Monday|Tuesday")
                        self.assertEqual(bob.line(), "HISTORY 2 alice bob 0 SENT DELETED")
                        self.assertEqual(bob.line(), f"SENT_AT 2 {sent}")
                        self.assertEqual(bob.line(), "OK HISTORY")
                        self.assertEqual(bob.exchange("VOTE 1 0"), "POLL_STATE 1 0 1 0 |Monday|Tuesday")
                        self.assertEqual(bob.line(), "OK VOTE 1")
                        self.assertEqual(alice.line(), "POLL_STATE 1 -1 1 0 |Monday|Tuesday")
                if not restart:
                    time.sleep(max(0, deadline - time.time()) + 0.1)

    def test_public_poll_voters_are_visible_only_to_participants_after_restart(self):
        port = free_port()
        with tempfile.TemporaryDirectory() as temp:
            path = pathlib.Path(temp).resolve() / "poll.sqlite"
            for restart in (False, True):
                with serve(port, HOST, 16, path), ExitStack() as stack:
                    alice, bob, eve = (Peer(stack, port) for _ in range(3))
                    for peer, name in [(alice, "alice"), (bob, "bob"), (eve, "eve")]:
                        self.assertEqual(peer.exchange(f"AUTH {name} " + name[0] * 64), "OK NAME")
                        self.assertEqual(peer.exchange("CAPS CHAT_ACTIONS3"), "OK CAPS CHAT_ACTIONS3")
                    if not restart:
                        for suffix, message_id in [("_PUBLIC", 1), ("", 2)]:
                            self.assertEqual(alice.exchange(f"POLL_CREATE USER{suffix} bob Day?|Mon|Tue"),
                                             f"STATE {message_id} SENT")
                            self.assertRegex(alice.line(), rf"^SENT_AT {message_id} \d+$")
                            self.assertEqual(alice.line(), f"POLL_STATE {message_id} -1 0 0 |Mon|Tue")
                            self.assertEqual(bob.line(), f"MSG2 {message_id} alice 0 Day?")
                            self.assertRegex(bob.line(), rf"^SENT_AT {message_id} \d+$")
                            self.assertEqual(bob.line(), f"POLL_STATE {message_id} -1 0 0 |Mon|Tue")
                            if suffix:
                                self.assertEqual(alice.line(), "POLL_PUBLIC 1")
                                self.assertEqual(bob.line(), "POLL_PUBLIC 1")
                        self.assertEqual(bob.exchange("VOTE 1 1"), "POLL_STATE 1 1 0 1 |Mon|Tue")
                        self.assertEqual(bob.line(), "POLL_PUBLIC 1")
                        self.assertEqual(bob.line(), "OK VOTE 1")
                        self.assertEqual(alice.line(), "POLL_STATE 1 -1 0 1 |Mon|Tue")
                        self.assertEqual(alice.line(), "POLL_PUBLIC 1")
                    self.assertEqual(alice.exchange("POLL_VOTERS 1 1"), "POLL_VOTER 1 bob")
                    self.assertEqual(alice.line(), "OK POLL_VOTERS 1")
                    self.assertEqual(eve.exchange("POLL_VOTERS 1 1"), "ERR INVALID_POLL")
                    self.assertEqual(alice.exchange("POLL_VOTERS 2 1"), "ERR INVALID_POLL")

    def test_shared_room_timer_and_votes(self):
        port = free_port()
        with serve(port), ExitStack() as stack:
            alice, bob = (Peer(stack, port) for _ in range(2))
            for peer, name in [(alice, "alice"), (bob, "bob")]:
                self.assertEqual(peer.exchange(f"NAME {name}"), "OK NAME")
                self.assertEqual(peer.exchange("CAPS CHAT_ACTIONS3"), "OK CAPS CHAT_ACTIONS3")
                self.assertEqual(peer.exchange("JOIN room"), "OK JOIN room")
            self.assertEqual(alice.line(), "ROOM_MEMBER room JOIN bob")
            self.assertEqual(alice.exchange("CHAT_TTL ROOM room 2"), "TIMER ROOM room 2")
            self.assertEqual(alice.line(), "OK CHAT_TTL")
            self.assertEqual(bob.line(), "TIMER ROOM room 2")
            self.assertTrue(bob.exchange("POLL_CREATE ROOM room Day?|Mo|Tu").startswith("ROOM2 room -1 bob 0 "))
            self.assertRegex(bob.line(), r"^EXPIRES_AT -1 \d+$")
            self.assertEqual(bob.line(), "POLL_STATE -1 -1 0 0 |Mo|Tu")
            self.assertEqual(bob.line(), "OK POST_POLL room")
            self.assertTrue(alice.line().startswith("ROOM2 room -1 bob 0 "))
            self.assertRegex(alice.line(), r"^EXPIRES_AT -1 \d+$")
            self.assertEqual(alice.line(), "POLL_STATE -1 -1 0 0 |Mo|Tu")
            self.assertEqual(alice.exchange("VOTE -1 0"), "POLL_STATE -1 0 1 0 |Mo|Tu")
            self.assertEqual(alice.line(), "OK VOTE -1")
            self.assertEqual(bob.line(), "POLL_STATE -1 -1 1 0 |Mo|Tu")
            self.assertEqual(alice.line(), "DELETED -1")
            self.assertEqual(bob.line(), "DELETED -1")

    def test_forward_to_room_keeps_author_and_respects_membership(self):
        port = free_port()
        with serve(port), ExitStack() as stack:
            alice, bob, cara = (Peer(stack, port) for _ in range(3))
            for peer, name in [(alice, "alice"), (bob, "bob"), (cara, "cara")]:
                self.assertEqual(peer.exchange(f"NAME {name}"), "OK NAME")
                self.assertEqual(peer.exchange("CAPS CHAT_ACTIONS3"), "OK CAPS CHAT_ACTIONS3")
            self.assertEqual(alice.exchange("SEND2 bob Forward me"), "STATE -1 SENT")
            self.assertRegex(alice.line(), r"^SENT_AT -1 \d+$")
            self.assertEqual(bob.line(), "MSG2 -1 alice 0 Forward me")
            self.assertRegex(bob.line(), r"^SENT_AT -1 \d+$")
            self.assertEqual(bob.exchange("FORWARD_ROOM team -1"), "ERR NOT_IN_ROOM")
            self.assertEqual(bob.exchange("JOIN team"), "OK JOIN team")
            self.assertEqual(cara.exchange("JOIN team"), "OK JOIN team")
            self.assertEqual(bob.line(), "ROOM_MEMBER team JOIN cara")
            self.assertEqual(cara.exchange("FORWARD_ROOM team -1"), "ERR MESSAGE_NOT_FOUND")
            for suffix, message_id, source in [("", -2, "alice"), (" anonymous", -3, "~")]:
                self.assertRegex(bob.exchange(f"FORWARD_ROOM team -1{suffix}"),
                                 rf"^ROOM2 team {message_id} bob 0 \d+ Forward me$")
                self.assertEqual(bob.line(), f"ROOM_FORWARD {message_id} {source}")
                self.assertEqual(bob.line(), "OK POST_FORWARD team")
                self.assertRegex(cara.line(), rf"^ROOM2 team {message_id} bob 0 \d+ Forward me$")
                self.assertEqual(cara.line(), f"ROOM_FORWARD {message_id} {source}")

    def test_avatar_upload_survives_restart_and_can_be_removed(self):
        port = free_port()
        with tempfile.TemporaryDirectory() as temp:
            path = pathlib.Path(temp).resolve() / "avatar.sqlite"
            jpeg_data = "/9j/2Q=="
            for restart in (False, True):
                with serve(port, HOST, 16, path), ExitStack() as stack:
                    alice, guest = (Peer(stack, port) for _ in range(2))
                    self.assertEqual(alice.exchange("AUTH alice " + "a" * 64), "OK NAME")
                    self.assertEqual(guest.exchange("NAME guest"), "OK NAME")
                    self.assertEqual(guest.exchange("SETPROFILE_IMAGE BEGIN"), "ERR AUTH_REQUIRED")
                    if not restart:
                        self.assertEqual(alice.exchange("SETPROFILE_IMAGE BEGIN"), "OK SETPROFILE")
                        self.assertEqual(alice.exchange("SETPROFILE_IMAGE CHUNK invalid"), "OK SETPROFILE")
                        self.assertEqual(alice.exchange("SETPROFILE_IMAGE END"), "ERR INVALID_PROFILE")
                        self.assertEqual(alice.exchange("SETPROFILE_IMAGE BEGIN"), "OK SETPROFILE")
                        self.assertEqual(alice.exchange(f"SETPROFILE_IMAGE CHUNK {jpeg_data}"), "OK SETPROFILE")
                        self.assertEqual(alice.exchange("SETPROFILE_IMAGE END"), "OK SETPROFILE")
                    self.assertEqual(guest.exchange("PROFILE2 alice"), "PROFILE alice\t\t\t")
                    self.assertEqual(guest.line(), f"PROFILE_IMAGE {jpeg_data}")
                    self.assertEqual(guest.line(), "OK PROFILE2")
                    self.assertEqual(guest.exchange("PROFILE alice"), "PROFILE alice\t\t\t")
                    if restart:
                        self.assertEqual(alice.exchange("SETPROFILE avatar"), "OK SETPROFILE")
                        self.assertEqual(guest.exchange("PROFILE2 alice"), "PROFILE alice\t\t\t")
                        self.assertEqual(guest.line(), "OK PROFILE2")

    def test_room_actions_and_legacy_chat_can_share_a_room(self):
        port = free_port()
        with serve(port), ExitStack() as stack:
            alice, bob, legacy, newcomer = (Peer(stack, port) for _ in range(4))
            for peer, name in [(alice, "alice"), (bob, "bob"), (legacy, "lite"), (newcomer, "cara")]:
                self.assertEqual(peer.exchange(f"NAME {name}"), "OK NAME")
                if peer != legacy:
                    self.assertEqual(peer.exchange("CAPS CHAT_ACTIONS3"), "OK CAPS CHAT_ACTIONS3")
            self.assertEqual(alice.exchange("JOIN team"), "OK JOIN team")
            self.assertEqual(bob.exchange("JOIN team"), "OK JOIN team")
            self.assertEqual(alice.line(), "ROOM_MEMBER team JOIN bob")
            self.assertEqual(legacy.exchange("JOIN team"), "OK JOIN team")
            self.assertEqual(alice.line(), "ROOM_MEMBER team JOIN lite")
            self.assertEqual(bob.line(), "ROOM_MEMBER team JOIN lite")
            alice.send("MEMBERS team")
            self.assertEqual({alice.line() for _ in range(3)}, {"MEMBER team alice", "MEMBER team bob", "MEMBER team lite"})
            self.assertEqual(alice.line(), "OK MEMBERS team")

            frame = alice.exchange("POST2 team 0 first")
            parts = frame.split(" ", 6)
            self.assertEqual(parts[:5], ["ROOM2", "team", "-1", "alice", "0"])
            self.assertGreater(int(parts[5]), 0)
            self.assertEqual(parts[6], "first")
            self.assertEqual(alice.line(), "OK POST2 team")
            self.assertEqual(bob.line(), frame)
            self.assertEqual(legacy.line(), "ROOM team alice first")
            self.assertEqual(newcomer.exchange("JOIN team"), "OK JOIN team")
            self.assertEqual(alice.line(), "ROOM_MEMBER team JOIN cara")
            self.assertEqual(bob.line(), "ROOM_MEMBER team JOIN cara")
            self.assertEqual(newcomer.exchange("READERS -1"), "ERR MESSAGE_NOT_FOUND")
            self.assertEqual(bob.exchange("DELETE -1"), "ERR MESSAGE_NOT_FOUND")
            self.assertEqual(bob.exchange("READ -1"), "OK READ -1")
            self.assertEqual(alice.exchange("READERS -1"), "READER -1 bob")
            self.assertEqual(alice.line(), "OK READERS -1")
            self.assertEqual(bob.exchange("REACT -1 fire"), "ROOM_DETAIL -1 0 fire fire")
            self.assertEqual(bob.line(), "OK REACT -1")
            self.assertEqual(alice.line(), "ROOM_DETAIL -1 0 - fire")
            self.assertEqual(alice.exchange("PIN -1"), "ROOM_DETAIL -1 1 - fire")
            self.assertEqual(alice.line(), "OK PIN -1")
            self.assertEqual(bob.line(), "ROOM_DETAIL -1 1 fire fire")
            self.assertTrue(bob.exchange("POST2 team -1 reply").startswith("ROOM2 team -2 bob -1 "))
            self.assertEqual(bob.line(), "OK POST2 team")
            self.assertTrue(alice.line().endswith(" reply"))
            self.assertTrue(newcomer.line().endswith(" reply"))
            self.assertEqual(legacy.line(), "ROOM team bob reply")
            self.assertEqual(alice.exchange("DELETE -1"), "DELETED -1")
            self.assertEqual(alice.line(), "OK DELETE -1")
            self.assertEqual(bob.line(), "DELETED -1")
            self.assertEqual(bob.exchange("LEAVE team"), "OK LEAVE team")
            self.assertEqual(alice.line(), "ROOM_MEMBER team LEAVE bob")
            self.assertEqual(bob.exchange("READERS -2"), "ERR MESSAGE_NOT_FOUND")

    def test_message_timestamp_survives_server_restart(self):
        port = free_port()
        with tempfile.TemporaryDirectory() as temp:
            database = pathlib.Path(temp).resolve() / "timestamps.sqlite"
            for restart in (False, True):
                with ExitStack() as stack:
                    stack.enter_context(serve(port, HOST, 16, database))
                    alice = Peer(stack, port)
                    self.assertEqual(alice.exchange("AUTH alice " + "a" * 64), "OK NAME")
                    self.assertEqual(alice.exchange("CAPS CHAT_ACTIONS3"), "OK CAPS CHAT_ACTIONS3")
                    if not restart:
                        bob = Peer(stack, port)
                        self.assertEqual(bob.exchange("AUTH bob " + "b" * 64), "OK NAME")
                        self.assertEqual(alice.exchange("SEND2 bob hello"), "STATE 1 SENT")
                        timestamp = alice.line()
                        self.assertRegex(timestamp, r"^SENT_AT 1 [1-9][0-9]+$")
                        self.assertEqual(bob.line(), "MSG2 1 alice 0 hello")
                    else:
                        self.assertEqual(alice.exchange("HISTORY bob"), "HISTORY 1 alice bob 0 SENT BODY hello")
                        self.assertEqual(alice.line(), timestamp)
                        self.assertEqual(alice.line(), "OK HISTORY")

    def test_account_block_list_applies_to_text_and_files_after_restart(self):
        port = free_port()
        with tempfile.TemporaryDirectory() as temp:
            database = pathlib.Path(temp).resolve() / "blocklist.sqlite"
            for restarting in (False, True):
                with ExitStack() as stack:
                    stack.enter_context(serve(port, HOST, 16, database))
                    alice = Peer(stack, port)
                    self.assertEqual(alice.exchange("AUTH alice " + "a" * 64), "OK NAME")
                    if restarting:
                        self.assertEqual(alice.exchange("SEND2 bob queued text"), "ERR RECIPIENT_OFFLINE")
                    bob = Peer(stack, port)
                    self.assertEqual(bob.exchange("AUTH bob " + "b" * 64), "OK NAME")
                    if not restarting:
                        self.assertEqual(bob.exchange("BLOCK bob"), "ERR INVALID_BLOCK_TARGET")
                        self.assertEqual(bob.exchange("BLOCK alice"), "OK BLOCK alice")
                    self.assertEqual(bob.exchange("BLOCKS"), "BLOCKED alice")
                    self.assertEqual(bob.line(), "OK BLOCKS")
                    self.assertEqual(alice.exchange("SEND2 bob hello"), "ERR RECIPIENT_OFFLINE")
                    self.assertEqual(bob.exchange("SEND2 alice hello"), "ERR CONTACT_BLOCKED")
                    self.assertEqual(alice.exchange("CAPS FILES"), "OK CAPS FILES")
                    self.assertEqual(bob.exchange("CAPS FILES"), "OK CAPS FILES")
                    self.assertEqual(alice.exchange("FILE BEGIN USER bob 0 ZmlsZQ=="), "ERR FILE_NO_RECIPIENT")
                    if restarting:
                        self.assertEqual(bob.exchange("UNBLOCK alice"), "OK UNBLOCK alice")
                        self.assertEqual(bob.exchange("BLOCKS"), "OK BLOCKS")
                        self.assertEqual(alice.exchange("SEND2 bob restored"), "STATE 1 SENT")
                        self.assertEqual(bob.line(), "MSG2 1 alice 0 restored")

    def test_guest_receipts_group_presence_and_reply_authorization(self):
        port = free_port()
        with serve(port), ExitStack() as stack:
            alice, bob, cara = (Peer(stack, port) for _ in range(3))
            self.assertEqual(alice.exchange("SEND2 bob unauthorized"), "ERR NAME_REQUIRED")
            for peer, name in [(alice, "alice"), (bob, "bob"), (cara, "cara")]:
                self.assertEqual(peer.exchange(f"NAME {name}"), "OK NAME")
            self.assertEqual(bob.exchange("STATUS away"), "OK STATUS")
            self.assertEqual(alice.exchange("FIND B"), "USER bob away")
            self.assertEqual(alice.line(), "OK FIND")
            self.assertEqual(alice.exchange("WHO missing"), "USER missing offline")

            self.assertEqual(bob.exchange("POST team hello"), "ERR NOT_IN_ROOM")
            self.assertEqual(alice.exchange("JOIN team"), "OK JOIN team")
            self.assertEqual(bob.exchange("JOIN team"), "OK JOIN team")
            self.assertEqual(alice.exchange("POST team привет"), "OK POST team")
            self.assertEqual(bob.line(), "ROOM team alice привет")
            self.assertEqual(bob.exchange("LEAVE team"), "OK LEAVE team")
            self.assertEqual(cara.exchange("WHO alice"), "USER alice online")

            self.assertEqual(alice.exchange("SEND2 bob hello"), "STATE -1 SENT")
            self.assertEqual(bob.line(), "MSG2 -1 alice 0 hello")
            self.assertEqual(cara.exchange("READ -1"), "ERR MESSAGE_NOT_FOUND")
            bob.send("ACK -1\nACK -1")
            self.assertEqual(alice.line(), "STATE -1 DELIVERED")
            self.assertEqual(bob.exchange("READ -1"), "OK READ -1")
            self.assertEqual(alice.line(), "STATE -1 READ")
            self.assertEqual(cara.exchange("REPLY bob -1 peek"), "ERR MESSAGE_NOT_FOUND")
            self.assertEqual(bob.exchange("REPLY alice -1 reply"), "STATE -2 SENT")
            self.assertEqual(alice.line(), "MSG2 -2 bob -1 reply")
            self.assertEqual(bob.exchange("EDIT -1 blocked"), "ERR MESSAGE_NOT_FOUND")
            self.assertEqual(alice.exchange("EDIT -1 updated"), "OK EDIT -1")
            self.assertEqual(bob.line(), "EDITED -1 updated")
            self.assertEqual(alice.exchange("DELETE -1"), "OK DELETE -1")
            self.assertEqual(bob.line(), "DELETED -1")
            self.assertEqual(alice.exchange("REPLY bob -1 deleted"), "ERR MESSAGE_NOT_FOUND")

    def test_account_profiles_history_and_owner_checks_survive_restart(self):
        port = free_port()
        with tempfile.TemporaryDirectory() as directory:
            database = pathlib.Path(directory).resolve() / "messages.db"
            with serve(port, HOST, 64, database), ExitStack() as stack:
                alice, bob, guest = (Peer(stack, port) for _ in range(3))
                self.assertEqual(alice.exchange("AUTH alice " + "a" * 64), "OK NAME")
                self.assertEqual(bob.exchange("AUTH bob " + "b" * 64), "OK NAME")
                self.assertEqual(guest.exchange("NAME guest"), "OK NAME")
                self.assertEqual(guest.exchange("HISTORY alice"), "ERR AUTH_REQUIRED")
                self.assertEqual(bob.exchange("SETPROFILE display Robert"), "OK SETPROFILE")
                self.assertEqual(bob.exchange("SETPROFILE bio Building TerMess"), "OK SETPROFILE")
                self.assertEqual(bob.exchange("SETPROFILE avatar https://example.test/avatar.png"), "OK SETPROFILE")
                self.assertEqual(alice.exchange("FIND rob"), "USER bob online")
                self.assertEqual(alice.line(), "OK FIND")
                self.assertEqual(bob.exchange("QUIT"), "BYE")
                self.assertEqual(bob.line(), "")
                self.assertEqual(alice.exchange("SEND bob persisted"), "STATE 1 SENT")

            self.assertEqual(database.stat().st_mode & 0o777, 0o600)
            with serve(port, HOST, 64, database), ExitStack() as stack:
                bob, alice, attacker = (Peer(stack, port) for _ in range(3))
                self.assertEqual(attacker.exchange("NAME bob"), "ERR AUTH_REQUIRED")
                self.assertEqual(attacker.exchange("AUTH bob " + "c" * 64), "ERR AUTH_FAILED")
                self.assertEqual(bob.exchange("AUTH bob " + "b" * 64), "OK NAME")
                self.assertEqual(alice.exchange("AUTH alice " + "a" * 64), "OK NAME")
                self.assertEqual(alice.exchange("PROFILE bob"),
                                 "PROFILE bob\tRobert\tBuilding TerMess\thttps://example.test/avatar.png")
                self.assertEqual(bob.exchange("HISTORY alice"), "HISTORY 1 alice bob 0 SENT BODY persisted")
                self.assertEqual(bob.line(), "OK HISTORY")
                self.assertEqual(alice.exchange("READ 1"), "ERR MESSAGE_NOT_FOUND")
                bob.send("ACK 1")
                self.assertEqual(alice.line(), "STATE 1 DELIVERED")
                self.assertEqual(bob.exchange("READ 1"), "OK READ 1")
                self.assertEqual(alice.line(), "STATE 1 READ")
                self.assertEqual(bob.exchange("HISTORY bob"), "OK HISTORY")
                self.assertEqual(alice.exchange("DELETE 1"), "OK DELETE 1")
                self.assertEqual(bob.line(), "DELETED 1")
                self.assertEqual(bob.exchange("HISTORY alice"), "HISTORY 1 alice bob 0 READ DELETED")
                self.assertEqual(bob.line(), "OK HISTORY")

    def test_chat_actions_migrate_and_preserve_message_metadata(self):
        port = free_port()
        with tempfile.TemporaryDirectory() as directory:
            database = pathlib.Path(directory).resolve() / "messages.db"
            with sqlite3.connect(database) as legacy:
                legacy.executescript("""
                    CREATE TABLE accounts (
                        username TEXT PRIMARY KEY NOT NULL, token TEXT NOT NULL,
                        display_name TEXT NOT NULL DEFAULT '', bio TEXT NOT NULL DEFAULT '',
                        avatar TEXT NOT NULL DEFAULT ''
                    );
                    CREATE TABLE messages (
                        id INTEGER PRIMARY KEY,
                        sender TEXT NOT NULL REFERENCES accounts(username),
                        recipient TEXT NOT NULL REFERENCES accounts(username),
                        body TEXT NOT NULL, reply_to INTEGER NOT NULL DEFAULT 0,
                        status INTEGER NOT NULL DEFAULT 0, deleted INTEGER NOT NULL DEFAULT 0
                    );
                    PRAGMA user_version=1;
                """)
                legacy.executemany("INSERT INTO accounts(username, token) VALUES (?, ?)",
                                   [(nick, nick[0] * 64) for nick in ("alice", "bob", "cara")])
                legacy.executemany("INSERT INTO messages(sender, recipient, body) VALUES ('alice', 'bob', ?)",
                                   [(f"old-{index}",) for index in range(1, 26)])
            legacy.close()
            database.chmod(0o600)
            with serve(port, HOST, 64, database), ExitStack() as stack:
                alice, bob, cara = (Peer(stack, port) for _ in range(3))
                for peer, nick in [(alice, "alice"), (bob, "bob"), (cara, "cara")]:
                    self.assertEqual(peer.exchange(f"AUTH {nick} " + nick[0] * 64), "OK NAME")
                    self.assertEqual(peer.exchange("CAPS CHAT_ACTIONS"), "OK CAPS CHAT_ACTIONS")

                self.assertEqual(cara.exchange("PIN 1"), "ERR MESSAGE_NOT_FOUND")
                self.assertEqual(cara.exchange("FORWARD bob 1"), "ERR MESSAGE_NOT_FOUND")
                self.assertEqual(bob.exchange("REACT 1 unsupported"), "ERR INVALID_REACTION")
                self.assertEqual(alice.exchange("PIN 1"), "DETAIL 1 1 - - -")
                self.assertEqual(alice.line(), "OK PIN 1")
                self.assertEqual(bob.line(), "DETAIL 1 1 - - -")
                self.assertEqual(bob.exchange("REACT 1 heart"), "DETAIL 1 1 - heart -")
                self.assertEqual(bob.line(), "OK REACT 1")
                self.assertEqual(alice.line(), "DETAIL 1 1 - heart -")

                self.assertEqual(bob.exchange("FORWARD cara 1"), "FORWARDED 26 old-1")
                self.assertEqual(bob.line(), "STATE 26 SENT")
                self.assertEqual(bob.line(), "DETAIL 26 0 - - alice")
                self.assertEqual(cara.line(), "MSG2 26 bob 0 old-1")
                self.assertEqual(cara.line(), "DETAIL 26 0 - - alice")

            with serve(port, HOST, 64, database), ExitStack() as stack:
                alice, bob = (Peer(stack, port) for _ in range(2))
                self.assertEqual(alice.exchange("AUTH alice " + "a" * 64), "OK NAME")
                self.assertEqual(bob.exchange("AUTH bob " + "b" * 64), "OK NAME")
                self.assertEqual(bob.exchange("CAPS CHAT_ACTIONS"), "OK CAPS CHAT_ACTIONS")
                self.assertEqual(bob.exchange("HISTORY alice"), "HISTORY 1 alice bob 0 SENT BODY old-1")
                self.assertEqual(bob.line(), "DETAIL 1 1 - heart -")
                for index in range(6, 26):
                    self.assertEqual(bob.line(), f"HISTORY {index} alice bob 0 SENT BODY old-{index}")
                self.assertEqual(bob.line(), "OK HISTORY")

                self.assertEqual(alice.exchange("HISTORY bob"), "HISTORY 6 alice bob 0 SENT BODY old-6")
                for index in range(7, 26):
                    self.assertEqual(alice.line(), f"HISTORY {index} alice bob 0 SENT BODY old-{index}")
                self.assertEqual(alice.line(), "OK HISTORY")
                self.assertEqual(bob.exchange("UNPIN 1"), "DETAIL 1 0 - heart -")
                self.assertEqual(bob.line(), "OK UNPIN 1")
                self.assertEqual(bob.exchange("REACT 1 -"), "DETAIL 1 0 - - -")
                self.assertEqual(bob.line(), "OK REACT 1")

    def test_anonymous_forwarding_stays_anonymous_and_emoji_syncs(self):
        port = free_port()
        with serve(port), ExitStack() as stack:
            alice, bob, cara, legacy = (Peer(stack, port) for _ in range(4))
            for peer, nick in ((alice, "alice"), (bob, "bob"), (cara, "cara"), (legacy, "legacy")):
                self.assertEqual(peer.exchange(f"NAME {nick}"), "OK NAME")
                capability = "CHAT_ACTIONS" if peer is legacy else "CHAT_ACTIONS2"
                self.assertEqual(peer.exchange(f"CAPS {capability}"), f"OK CAPS {capability}")

            self.assertEqual(alice.exchange("SEND2 bob original text"), "STATE -1 SENT")
            self.assertEqual(bob.line(), "MSG2 -1 alice 0 original text")
            self.assertEqual(bob.exchange("REACT -1 fire"), "DETAIL -1 0 - fire -")
            self.assertEqual(bob.line(), "OK REACT -1")
            self.assertEqual(alice.line(), "DETAIL -1 0 - fire -")
            self.assertEqual(bob.exchange("FORWARD cara -1 invalid"), "ERR INVALID_FORWARD_MODE")
            self.assertEqual(bob.exchange("FORWARD cara -1 anonymous"), "FORWARDED -2 original text")
            self.assertEqual(bob.line(), "STATE -2 SENT")
            self.assertEqual(bob.line(), "DETAIL -2 0 - - ~")
            self.assertEqual(cara.line(), "MSG2 -2 bob 0 original text")
            self.assertEqual(cara.line(), "DETAIL -2 0 - - ~")

            self.assertEqual(cara.exchange("FORWARD legacy -2"), "FORWARDED -3 original text")
            self.assertEqual(cara.line(), "STATE -3 SENT")
            self.assertEqual(cara.line(), "DETAIL -3 0 - - ~")
            self.assertEqual(legacy.line(), "MSG2 -3 cara 0 original text")
            self.assertEqual(legacy.line(), "DETAIL -3 0 - - -")

    def test_file_relay_preserves_bytes_and_checks_recipient_capabilities(self):
        port = free_port()
        name = base64.b64encode("отчёт.bin".encode()).decode()
        with serve(port), ExitStack() as stack:
            alice, bob, cara, legacy = (Peer(stack, port) for _ in range(4))
            for peer, nick in [(alice, "alice"), (bob, "bob"), (cara, "cara"), (legacy, "legacy")]:
                self.assertEqual(peer.exchange(f"NAME {nick}"), "OK NAME")
                if peer is not legacy:
                    self.assertEqual(peer.exchange("CAPS FILES"), "OK CAPS FILES")
            self.assertEqual(legacy.exchange(f"FILE BEGIN USER alice 0 {name}"), "ERR FILE_UNSUPPORTED")
            self.assertEqual(alice.exchange(f"FILE BEGIN USER legacy 0 {name}"), "ERR FILE_UNSUPPORTED")
            self.assertEqual(alice.exchange(f"FILE BEGIN USER missing 0 {name}"), "ERR FILE_NO_RECIPIENT")
            self.assertEqual(alice.exchange(f"FILE BEGIN USER bob 5242881 {name}"), "ERR FILE_INVALID")

            file_id = alice.exchange(f"FILE BEGIN USER bob 5 {name}").split()[-1]
            self.assertEqual(bob.line(), f"FILE START {file_id} alice - 5 {name}")
            for data in (b"\x00\xff", b"Ab\n"):
                chunk = base64.b64encode(data).decode()
                self.assertEqual(alice.exchange(f"FILE DATA {file_id} {chunk}"), f"OK FILE DATA {file_id}")
                self.assertEqual(bob.line(), f"FILE DATA {file_id} {chunk}")
            self.assertEqual(alice.exchange(f"FILE END {file_id}"), f"OK FILE END {file_id}")
            self.assertEqual(bob.line(), f"FILE END {file_id}")

            file_id = alice.exchange(f"FILE BEGIN USER bob 2 {name}").split()[-1]
            self.assertEqual(bob.line(), f"FILE START {file_id} alice - 2 {name}")
            self.assertEqual(alice.exchange(f"FILE DATA {file_id} !@#$"), f"ERR FILE_INVALID {file_id}")
            self.assertEqual(bob.line(), f"FILE CANCEL {file_id}")

            for peer in (alice, bob, cara):
                self.assertEqual(peer.exchange("JOIN team"), "OK JOIN team")
            file_id = alice.exchange(f"FILE BEGIN ROOM team 0 {name}").split()[-1]
            for peer in (bob, cara):
                self.assertEqual(peer.line(), f"FILE START {file_id} alice team 0 {name}")
            self.assertEqual(alice.exchange(f"FILE END {file_id}"), f"OK FILE END {file_id}")
            for peer in (bob, cara):
                self.assertEqual(peer.line(), f"FILE END {file_id}")

            file_id = alice.exchange(f"FILE BEGIN ROOM team 1 {name}").split()[-1]
            for peer in (bob, cara):
                self.assertEqual(peer.line(), f"FILE START {file_id} alice team 1 {name}")
            bob.send("LEAVE team")
            self.assertEqual(bob.line(), f"FILE CANCEL {file_id}")
            self.assertEqual(bob.line(), "OK LEAVE team")
            self.assertEqual(cara.line(), f"FILE CANCEL {file_id}")
            self.assertEqual(alice.line(), f"ERR FILE_PEER_LOST {file_id}")

            self.assertEqual(alice.exchange("CAPS FILES2"), "OK CAPS FILES2")
            larger = 5 * 1024 * 1024 + 1
            caption = base64.b64encode("Подпись".encode()).decode()
            self.assertEqual(alice.exchange(f"FILE BEGIN USER bob {larger} {name}"), "ERR FILE_RECIPIENT_LIMIT")
            self.assertEqual(alice.exchange(f"FILE BEGIN USER bob 0 {name} {caption}"), "ERR FILE_RECIPIENT_LIMIT")
            self.assertEqual(bob.exchange("CAPS FILES2"), "OK CAPS FILES2")
            self.assertEqual(alice.exchange(f"FILE BEGIN USER bob {10 * 1024 * 1024 + 1} {name}"), "ERR FILE_INVALID")
            file_id = alice.exchange(f"FILE BEGIN USER bob {larger} {name} {caption}").split()[-1]
            self.assertEqual(bob.line(), f"FILE START {file_id} alice - {larger} {name} {caption}")
            self.assertEqual(alice.exchange(f"FILE CANCEL {file_id}"), f"OK FILE CANCEL {file_id}")
            self.assertEqual(bob.line(), f"FILE CANCEL {file_id}")

    def test_terminal_reconnects_after_server_restart(self):
        port = free_port()
        with ExitStack() as stack:
            server = stack.enter_context(serve(port))
            client = stack.enter_context(subprocess.Popen(
                [BIN / "termess-client", "alice", str(port), HOST],
                stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            ))
            stack.callback(stop, client)
            self.assertTrue(select.select([client.stdout], [], [], TIMEOUT)[0])
            self.assertIn(b"Connected as alice.", client.stdout.readline())
            stop(server)
            stack.enter_context(serve(port))
            self.assertTrue(select.select([client.stdout], [], [], TIMEOUT)[0])
            self.assertIn(b"Connected as alice.", client.stdout.readline())
            output, error = client.communicate(b"/quit\n", timeout=TIMEOUT)
            self.assertEqual(client.returncode, 0, (output, error))
            self.assertIn(b"Reconnecting", error)

    def test_command_line_connection_limit_and_rejection_of_lan_accounts(self):
        port = free_port()
        with serve(port, HOST, 1), ExitStack() as stack:
            first = Peer(stack, port)
            self.assertEqual(first.exchange("NAME a"), "OK NAME")
            refused = Peer(stack, port)
            self.assertEqual(refused.line(), "")
            self.assertEqual(first.exchange("QUIT"), "BYE")
            self.assertEqual(first.line(), "")
            retry = Peer(stack, port)
            self.assertEqual(retry.exchange("NAME b"), "OK NAME")

        result = subprocess.run(
            [BIN / "termess-server", str(port), "0.0.0.0", "16", "unused.db"],
            capture_output=True, timeout=TIMEOUT,
        )
        self.assertEqual(result.returncode, 1)
        self.assertIn(b"requires a 127.0.0.1", result.stderr)

    def test_terminal_device_key_and_delivery_receipt(self):
        port = free_port()
        with tempfile.TemporaryDirectory() as directory, serve(
            port, HOST, 16, pathlib.Path(directory).resolve() / "messages.db"
        ), ExitStack() as stack:
            key = pathlib.Path(directory) / "bob.key"
            key.write_text("b" * 64 + "\n")
            key.chmod(0o600)
            alice = Peer(stack, port)
            self.assertEqual(alice.exchange("AUTH alice " + "a" * 64), "OK NAME")
            client = stack.enter_context(subprocess.Popen(
                [BIN / "termess-client", "bob", str(port)],
                stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                env=os.environ.copy() | {"TERMESS_DEVICE_KEY_FILE": str(key)},
            ))
            stack.callback(stop, client)
            self.assertTrue(select.select([client.stdout], [], [], TIMEOUT)[0])
            self.assertIn(b"Connected as bob.", client.stdout.readline())
            self.assertEqual(alice.exchange("SEND2 bob test"), "STATE 1 SENT")
            self.assertEqual(alice.line(), "STATE 1 DELIVERED")
            output, error = client.communicate(b"/read 1\n/quit\n", timeout=TIMEOUT)
            self.assertEqual(client.returncode, 0, error)
            self.assertIn(b"[1] alice: test", output)
            self.assertEqual(alice.line(), "STATE 1 READ")


if __name__ == "__main__":
    unittest.main()
