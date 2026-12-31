#!/usr/bin/env python3
"""Throws malformed and random messages at the host server (plaintext).

The server is built with the address and undefined-behaviour sanitizers, so
a memory error ends it; the run passes when it is still answering at the end.
Usage: fuzz.py [seconds] [seed]
"""
import random
import socket
import struct
import subprocess
import sys
import time
from pathlib import Path

PORT = 16054
BINARY = Path(__file__).parent / "build" / "host_test"
# Every message the server acts on, and a few it does not know.
TYPES = [1, 3, 5, 7, 8, 9, 11, 20, 28, 30, 31, 32, 33, 34, 37, 38, 40, 42, 45, 48, 51, 54, 57, 60, 62, 65,
         96, 99, 102, 105, 111, 114, 118, 134, 149, 2, 6, 35, 41, 130, 9999]


def varint(value):
    out = bytearray()
    while True:
        out.append((value & 0x7F) | (0x80 if value > 0x7F else 0))
        value >>= 7
        if not value:
            return bytes(out)


def frame(msg_type, payload=b""):
    return b"\x00" + varint(len(payload)) + varint(msg_type) + payload


def field(rng, keys, depth=0):
    number = rng.choice([1, 1, 2, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 20, 27, 2**29 - 1])
    wire = rng.choice([0, 0, 2, 2, 5, 5, 1, rng.randrange(8)])
    tag = varint((number << 3) | wire)
    if wire == 0:
        return tag + varint(rng.choice([0, 1, 2, 3, 7, 100, 255, 2**31, 2**32 - 1, 2**64 - 1, rng.getrandbits(40)]))
    if wire == 5:
        if number == 1 and keys and rng.random() < 0.9:
            return tag + struct.pack("<I", rng.choice(keys))
        return tag + rng.choice([struct.pack("<f", rng.uniform(-1e6, 1e6)), rng.randbytes(4),
                                 struct.pack("<f", float("nan")), struct.pack("<f", float("inf"))])
    if wire == 1:
        return tag + rng.randbytes(8)
    if wire == 2:
        if depth < 2 and rng.random() < 0.4:
            body = b"".join(field(rng, keys, depth + 1) for _ in range(rng.randrange(6)))
        else:
            body = rng.choice([b"", b"Eco", b"1234", b"\xff\xfe", b"%s%n%x", rng.randbytes(rng.randrange(1, 300))])
        length = len(body) if rng.random() < 0.95 else rng.choice([len(body) + 5, 2**32, 2**63])
        return tag + varint(length) + body
    return tag + rng.randbytes(rng.randrange(4))


# The command message for each kind of list entry.
COMMANDS = {13: 30, 14: 31, 15: 32, 17: 33, 41: 42, 43: 45, 46: 48, 49: 51, 52: 54, 55: 57, 58: 60, 61: 62,
            63: 65, 94: 96, 97: 99, 100: 102, 103: 105, 109: 111, 112: 114, 116: 118, 132: 134}


def message(rng, targets):
    keys = [key for _, key in targets]
    payload = b"".join(field(rng, keys) for _ in range(rng.randrange(12)))
    roll = rng.random()
    if roll > 0.4:  # a command for an entity that exists, with random content
        command, key = rng.choice(targets)
        if command == 42:  # an action: the right number of arguments now and then, with any content
            payload = b""
            for _ in range(rng.choice([0, 1, 1, 3, 8, 8, 8, 9])):
                arg = b"".join(field(rng, keys, 1) for _ in range(rng.randrange(8)))
                payload += b"\x12" + varint(len(arg)) + arg
            payload += rng.choice([b"", b"\x18\x05", b"\x18\x05\x20\x01"])
        return frame(command, b"\x0d" + struct.pack("<I", key) + payload)
    if roll < 0.03:
        return b"\x00" + varint(rng.choice([2**20, 2**40, 600, 5000])) + varint(rng.choice(TYPES)) + payload
    if roll < 0.05:
        return rng.randbytes(rng.randrange(1, 40))
    return frame(rng.choice(TYPES), payload)


def entity_keys(sock):
    """Lists the entities and returns their keys (field 2, fixed32, of every list message)."""
    sock.sendall(frame(1, b"\x0a\x04fuzz") + frame(11))
    data, targets = b"", []
    sock.settimeout(2)
    while True:
        chunk = sock.recv(65536)
        if not chunk:
            break
        data += chunk
        if data.endswith(frame(19)):
            break
    pos = 0
    while pos < len(data):
        size, shift, pos = 0, 0, pos + 1
        while True:
            byte = data[pos]; pos += 1
            size |= (byte & 0x7F) << shift; shift += 7
            if not byte & 0x80:
                break
        msg_type, shift = 0, 0
        while True:
            byte = data[pos]; pos += 1
            msg_type |= (byte & 0x7F) << shift; shift += 7
            if not byte & 0x80:
                break
        body = data[pos:pos + size]
        at = body.find(b"\x15")
        if msg_type in COMMANDS and at >= 0 and at + 5 <= len(body):
            targets.append((COMMANDS[msg_type], struct.unpack("<I", body[at + 1:at + 5])[0]))
        pos += size
    return targets


def alive():
    with socket.create_connection(("127.0.0.1", PORT), 2) as sock:
        sock.settimeout(5)
        sock.sendall(frame(1, b"\x0a\x04ping") + frame(7))
        data = b""
        while frame(8) not in data:
            chunk = sock.recv(4096)
            if not chunk:
                return False
            data += chunk
        return True


def main():
    seconds = float(sys.argv[1]) if len(sys.argv) > 1 else 20
    seed = int(sys.argv[2]) if len(sys.argv) > 2 else random.randrange(2**32)
    rng = random.Random(seed)
    print("seed", seed)
    log = open(Path(__file__).parent / "build" / "fuzz.log", "w")
    server = subprocess.Popen([str(BINARY), str(PORT)], stdout=subprocess.DEVNULL, stderr=log)
    sent = 0
    try:
        for _ in range(100):
            try:
                socket.create_connection(("127.0.0.1", PORT), 0.2).close()
                break
            except OSError:
                time.sleep(0.05)
        with socket.create_connection(("127.0.0.1", PORT), 2) as sock:
            targets = entity_keys(sock)
        assert len(targets) > 20, targets
        end = time.time() + seconds
        while time.time() < end:
            try:
                with socket.create_connection(("127.0.0.1", PORT), 2) as sock:
                    sock.settimeout(0.003)
                    if rng.random() < 0.9:
                        sock.sendall(frame(1, b"\x0a\x04fuzz"))
                    for extra in (11, 20, 28, 34, 38):
                        if rng.random() < 0.3:
                            sock.sendall(frame(extra, b"\x08\x07" if extra == 28 else b""))
                    for _ in range(rng.randrange(1, 60)):
                        sock.sendall(message(rng, targets))
                        sent += 1
                        try:
                            sock.recv(65536)
                        except TimeoutError:
                            pass
            except (ConnectionError, TimeoutError):
                pass  # the server may close a connection that sends nonsense
            if server.poll() is not None:
                break
        ok = server.poll() is None and alive()
    finally:
        server.terminate()
        server.wait()
        log.close()
    print(sent, "messages sent")
    if not ok or server.returncode not in (0, -15):
        print((Path(__file__).parent / "build" / "fuzz.log").read_text()[-6000:])
        sys.exit(f"FAIL: server died or stopped answering (seed {seed})")
    print("PASS")


if __name__ == "__main__":
    main()
