"""End-to-end test: drives the host build with aioesphomeapi, the client
library Home Assistant uses.

    make && python3 test_client.py        (needs: pip install aioesphomeapi)
"""
import asyncio
import base64
import math
import socket
import subprocess
import sys
import time
from pathlib import Path

from aioesphomeapi import (
    APIClient,
    CoverInfo,
    LightInfo,
    BinarySensorInfo,
    ButtonInfo,
    EncryptionPlaintextAPIError,
    InvalidEncryptionKeyAPIError,
    NumberInfo,
    RequiresEncryptionAPIError,
    SensorInfo,
    SwitchInfo,
    TextSensorInfo,
)
from noise.connection import NoiseConnection

PORT = 16053
KEY = "QRTIErOb/fcE9Ukd/5qA3RGYMn0Y+p06U58SCtOXvPc="
WRONG_KEY = "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA="
INITIAL = sorted(
    ["Add Entities", "Blind", "Front Door", "Lamp", "Level", "Mode", "Never Published", "Offset"]
    + ["Plain Light", "Relay", "Status", "Temperature"]
)
BINARY = Path(__file__).parent / "build" / "host_test"


async def wait_for(predicate, what, timeout=5.0):
    deadline = asyncio.get_running_loop().time() + timeout
    while not predicate():
        if asyncio.get_running_loop().time() > deadline:
            raise AssertionError(f"timed out waiting for {what}")
        await asyncio.sleep(0.02)


async def expect_error(error, psk):
    client = APIClient("127.0.0.1", PORT, None, noise_psk=psk)
    try:
        await client.connect(login=True)
    except error:
        return
    finally:
        await client.disconnect(force=True)
    raise AssertionError(f"expected {error.__name__}")


async def run(psk):
    # Each kind of client/server mismatch gives the client a specific error,
    # which is what lets Home Assistant ask for a key or report a wrong one.
    if psk:
        await expect_error(RequiresEncryptionAPIError, None)
        await expect_error(InvalidEncryptionKeyAPIError, WRONG_KEY)
    else:
        await expect_error(EncryptionPlaintextAPIError, KEY)
    print("mismatch errors ok")

    stopped = asyncio.Event()

    async def on_stop(expected):
        assert expected, "server should announce the disconnect"
        stopped.set()

    client = APIClient("127.0.0.1", PORT, None, noise_psk=psk)
    await client.connect(on_stop=on_stop, login=True)

    info = await client.device_info()
    assert info.name == "host-test", info
    assert info.friendly_name == "Host Test", info
    assert info.mac_address == "02:00:00:00:00:01", info
    assert info.manufacturer == "Example" and info.model == "host", info
    assert info.project_name == "example.host_test" and info.project_version == "0.1.0", info
    assert info.esphome_version, info
    print("device info ok:", info.name, info.esphome_version, f"API {client.api_version}")

    entities, services = await client.list_entities_services()
    assert not services
    by_name = {e.name: e for e in entities}
    assert sorted(by_name) == INITIAL, by_name

    temp = by_name["Temperature"]
    assert isinstance(temp, SensorInfo)
    assert temp.unit_of_measurement == "°C" and temp.accuracy_decimals == 1
    assert temp.device_class == "temperature" and int(temp.state_class) == 1
    offset = by_name["Offset"]
    assert offset.accuracy_decimals == -1 and int(offset.entity_category) == 2
    door = by_name["Front Door"]
    assert isinstance(door, BinarySensorInfo)
    assert door.device_class == "door" and door.icon == "mdi:door"
    relay = by_name["Relay"]
    assert isinstance(relay, SwitchInfo)
    level = by_name["Level"]
    assert isinstance(level, NumberInfo)
    assert (level.min_value, level.max_value, level.step) == (0.0, 100.0, 0.5)
    assert level.unit_of_measurement == "%" and int(level.mode) == 2 and int(level.entity_category) == 1
    button = by_name["Add Entities"]
    assert isinstance(button, ButtonInfo) and button.device_class == "restart"
    lamp = by_name["Lamp"]
    assert isinstance(lamp, LightInfo) and lamp.icon == "mdi:lamp"
    assert [int(m) for m in lamp.supported_color_modes] == [35, 11], lamp
    assert lamp.effects == ["Rainbow", "Strobe"] and (lamp.min_mireds, lamp.max_mireds) == (153.0, 500.0)
    assert [int(m) for m in by_name["Plain Light"].supported_color_modes] == [1]
    blind = by_name["Blind"]
    assert isinstance(blind, CoverInfo) and blind.device_class == "blind"
    assert blind.supports_position and blind.supports_stop and not blind.supports_tilt
    status = by_name["Status"]
    assert isinstance(status, TextSensorInfo) and status.icon == "mdi:information"
    assert len({(type(e), e.key) for e in entities}) == len(entities)
    print("entities ok:", ", ".join(f"{e.name} (0x{e.key:08x})" for e in entities))

    states = {}
    history = []

    def on_state(state):
        states[state.key] = state
        history.append(state)

    client.subscribe_states(on_state)
    # The button has no state; the blind and the plain light have not published one.
    await wait_for(lambda: len(states) == 9, "initial states")
    await asyncio.sleep(0.1)
    assert len(states) == 9, states
    mode = by_name["Mode"]
    assert mode.options == ["Eco", "Comfort", "Boost"] and states[mode.key].state == "Eco"
    st = states[lamp.key]
    assert st.state is True and st.brightness == 0.5 and st.red == 1.0 and int(st.color_mode) == 35, st
    assert math.isclose(states[level.key].state, 42.5)
    assert states[status.key].state == "héllo" and not states[status.key].missing_state
    assert states[by_name["Never Published"].key].missing_state
    assert not states[temp.key].missing_state
    assert 19.9 < states[temp.key].state < 25.1
    assert math.isclose(states[offset.key].state, -40.0)
    assert states[relay.key].state is False
    print("initial states ok")

    first = states[temp.key].state
    await wait_for(lambda: states[temp.key].state != first, "a sensor update")
    door_first = states[door.key].state
    await wait_for(lambda: states[door.key].state != door_first, "a binary sensor update")
    print("state updates ok")

    client.switch_command(relay.key, True)
    await wait_for(lambda: states[relay.key].state is True, "switch on")
    client.switch_command(relay.key, False)
    await wait_for(lambda: states[relay.key].state is False, "switch off")
    client.number_command(level.key, 12.5)
    await wait_for(lambda: math.isclose(states[level.key].state, 12.5), "number command")
    print("switch and number commands ok")

    client.light_command(lamp.key, state=True, brightness=0.25, rgb=(0.0, 0.5, 1.0), effect="Rainbow")
    await wait_for(lambda: states[lamp.key].effect == "Rainbow", "light command")
    st = states[lamp.key]
    assert st.state and st.brightness == 0.25 and (st.red, st.green, st.blue) == (0.0, 0.5, 1.0), st
    client.light_command(lamp.key, color_mode=11, color_temperature=300.0, transition_length=1.5)
    await wait_for(lambda: int(states[lamp.key].color_mode) == 11, "light colour mode")
    st = states[lamp.key]
    assert st.color_temperature == 300.0 and st.brightness == 0.25 and st.state, st
    client.light_command(lamp.key, state=False)
    await wait_for(lambda: states[lamp.key].state is False, "light off")

    client.cover_command(blind.key, position=0.75)
    await wait_for(lambda: blind.key in states, "cover state")
    assert states[blind.key].position == 0.75 and int(states[blind.key].current_operation) == 1
    client.cover_command(blind.key, stop=True)
    await wait_for(lambda: int(states[blind.key].current_operation) == 0, "cover stop")
    client.cover_command(blind.key, position=0.0)
    await wait_for(lambda: states[blind.key].position == 0.0, "cover close")
    assert int(states[blind.key].current_operation) == 2

    client.select_command(mode.key, "Boost")
    await wait_for(lambda: states[mode.key].state == "Boost", "select command")
    client.select_command(mode.key, "Nonsense")  # not an option: ignored
    client.select_command(mode.key, "Comfort")
    await wait_for(lambda: states[mode.key].state == "Comfort", "second select command")
    assert [s.state for s in history if s.key == mode.key and type(s).__name__ == "SelectState"] == [
        "Eco", "Boost", "Comfort"]
    print("light, cover and select commands ok")

    # A second client gets its own full set of states.
    second = APIClient("127.0.0.1", PORT, None, noise_psk=psk)
    await second.connect(login=True)
    second_states = {}
    second.subscribe_states(lambda st: second_states.__setitem__(st.key, st))
    await wait_for(lambda: len(second_states) == 10, "second client states")
    assert second_states[blind.key].position == 0.0 and second_states[lamp.key].state is False
    assert math.isclose(second_states[level.key].state, 12.5)
    await second.disconnect()
    print("second client ok")

    # The button makes the server add two entities. Connected clients are
    # asked to reconnect, and the new entities are there when they do.
    client.button_command(button.key)
    await asyncio.wait_for(stopped.wait(), 5)
    assert set(states) <= {e.key for e in entities}, "state for an entity this client never listed"
    again = APIClient("127.0.0.1", PORT, None, noise_psk=psk)
    await again.connect(login=True)
    assert (await again.device_info()).name == "host-test"
    entities, _ = await again.list_entities_services()
    by_name = {e.name: e for e in entities}
    assert sorted(by_name) == sorted(INITIAL + ["Late Sensor", "Late Text"]), by_name
    again_states = {}
    again.subscribe_states(lambda st: again_states.__setitem__(st.key, st))
    await wait_for(lambda: len(again_states) == 12, "states after adding entities")
    assert math.isclose(again_states[by_name["Late Sensor"].key].state, 7.0)
    assert again_states[by_name["Late Text"].key].missing_state
    await again.disconnect()
    print("entities added at runtime ok")


def varint(value):
    out = bytearray()
    while True:
        byte, value = value & 0x7F, value >> 7
        out.append(byte | (0x80 if value else 0))
        if not value:
            return bytes(out)


def frame(msg_type, payload=b""):
    return b"\x00" + varint(len(payload)) + varint(msg_type) + payload


def recv_frame(sock):
    def read(n):
        data = b""
        while len(data) < n:
            chunk = sock.recv(n - len(data))
            if not chunk:
                raise EOFError
            data += chunk
        return data

    def read_varint():
        value = shift = 0
        while True:
            byte = read(1)[0]
            value |= (byte & 0x7F) << shift
            shift += 7
            if not byte & 0x80:
                return value

    assert read(1) == b"\x00"
    size = read_varint()
    msg_type = read_varint()
    return msg_type, read(size)


def is_closed(sock):
    try:
        return sock.recv(1) == b""
    except ConnectionError:
        return True


def read_all(sock):
    data = b""
    try:
        while chunk := sock.recv(4096):
            data += chunk
    except ConnectionError:
        pass
    return data


class RawNoise:
    """A bare Noise client, for framing cases the client library never produces."""

    def __init__(self, sock, psk, trickle=False):
        self.sock = sock
        self.proto = NoiseConnection.from_name(b"Noise_NNpsk0_25519_ChaChaPoly_SHA256")
        self.proto.set_as_initiator()
        self.proto.set_psks(base64.b64decode(psk))
        self.proto.set_prologue(b"NoiseAPIInit\x00\x00")
        self.proto.start_handshake()
        data = b"\x01\x00\x00" + self.raw_frame(b"\x00" + self.proto.write_message())
        if trickle:
            for byte in data:
                sock.sendall(bytes([byte]))
                time.sleep(0.002)
        else:
            sock.sendall(data)
        hello = self.recv_raw()
        assert hello == b"\x01host-test\x00020000000001\x00", hello
        reply = self.recv_raw()
        assert reply[:1] == b"\x00", reply
        self.proto.read_message(reply[1:])

    @staticmethod
    def raw_frame(payload):
        return b"\x01" + len(payload).to_bytes(2, "big") + payload

    def recv_raw(self):
        header = b""
        while len(header) < 3:
            header += self.sock.recv(3 - len(header)) or (_ for _ in ()).throw(EOFError)
        assert header[0] == 1
        size, data = int.from_bytes(header[1:], "big"), b""
        while len(data) < size:
            data += self.sock.recv(size - len(data)) or (_ for _ in ()).throw(EOFError)
        return data

    def message(self, msg_type, payload=b""):
        plain = msg_type.to_bytes(2, "big") + len(payload).to_bytes(2, "big") + payload
        return self.raw_frame(self.proto.encrypt(plain))

    def recv(self):
        plain = self.proto.decrypt(self.recv_raw())
        size = int.from_bytes(plain[2:4], "big")
        assert len(plain) == 4 + size
        return int.from_bytes(plain[:2], "big"), plain[4:]


def raw_noise_tests():
    connect = lambda: socket.create_connection(("127.0.0.1", PORT), 2)
    hello = b"\x0a\x03raw"

    # Handshake and requests delivered one byte at a time.
    with connect() as sock:
        noise = RawNoise(sock, KEY, trickle=True)
        for byte in noise.message(1, hello) + noise.message(7):
            sock.sendall(bytes([byte]))
            time.sleep(0.002)
        assert noise.recv()[0] == 2
        assert noise.recv()[0] == 8

    # An oversized and an unknown message are skipped, and the nonces stay in step.
    with connect() as sock:
        noise = RawNoise(sock, KEY)
        sock.sendall(noise.message(1, hello) + noise.message(35, b"x" * 5000) + noise.message(9999, b"abc"))
        sock.sendall(noise.message(7))
        assert noise.recv()[0] == 2
        assert noise.recv()[0] == 8

    # A message before hello, a corrupted frame and a replayed frame close the connection.
    with connect() as sock:
        noise = RawNoise(sock, KEY)
        sock.sendall(noise.message(9))
        assert is_closed(sock)
    with connect() as sock:
        noise = RawNoise(sock, KEY)
        bad = bytearray(noise.message(1, hello))
        bad[-1] ^= 1
        sock.sendall(bad)
        assert is_closed(sock)
    with connect() as sock:
        noise = RawNoise(sock, KEY)
        ping = noise.message(1, hello)  # the same bytes twice
        sock.sendall(ping + ping)
        read_all(sock)  # returns once the server has closed the connection

    # A wrong key is refused with the reason ESPHome gives; garbage is dropped.
    with connect() as sock:
        proto = NoiseConnection.from_name(b"Noise_NNpsk0_25519_ChaChaPoly_SHA256")
        proto.set_as_initiator()
        proto.set_psks(base64.b64decode(WRONG_KEY))
        proto.set_prologue(b"NoiseAPIInit\x00\x00")
        proto.start_handshake()
        sock.sendall(b"\x01\x00\x00" + RawNoise.raw_frame(b"\x00" + proto.write_message()))
        assert read_all(sock).endswith(b"\x01Handshake MAC failure")
    with connect() as sock:
        sock.sendall(b"GET / HTTP/1.1\r\n\r\n")
        assert is_closed(sock)
    with connect() as sock:
        sock.sendall(b"\x01\xff\xff" + b"x" * 100)
        assert is_closed(sock)

    # A plaintext client is told, in a Noise frame, that it needs a key.
    with connect() as sock:
        sock.sendall(frame(1, hello))
        assert read_all(sock) == RawNoise.raw_frame(b"\x01Bad indicator byte")
    print("raw noise framing ok")


def raw_tests():
    """Framing edge cases the client library never produces."""
    hello = frame(1, b"\x0a\x03raw")

    # A request delivered one byte at a time.
    with socket.create_connection(("127.0.0.1", PORT), 2) as sock:
        for byte in hello + frame(7):
            sock.sendall(bytes([byte]))
            time.sleep(0.002)
        assert recv_frame(sock)[0] == 2
        assert recv_frame(sock)[0] == 8

    # An oversized and an unknown message are skipped; the connection survives.
    with socket.create_connection(("127.0.0.1", PORT), 2) as sock:
        sock.sendall(hello + frame(35, b"x" * 5000) + frame(9999, b"abc") + frame(7))
        assert recv_frame(sock)[0] == 2
        assert recv_frame(sock)[0] == 8

    # Anything but hello, ping or disconnect before hello closes the connection.
    with socket.create_connection(("127.0.0.1", PORT), 2) as sock:
        sock.sendall(frame(9))
        assert is_closed(sock)

    # So do garbage and a malformed header.
    for data in (b"GET / HTTP/1.1\r\n\r\n", b"\x00" + b"\xff" * 12):
        with socket.create_connection(("127.0.0.1", PORT), 2) as sock:
            sock.sendall(data)
            assert is_closed(sock)

    # A Noise client gets a plaintext frame back, which tells it no key is set.
    with socket.create_connection(("127.0.0.1", PORT), 2) as sock:
        sock.sendall(b"\x01\x00\x00")
        assert read_all(sock) == frame(5)

    # More connections than client slots: the extra ones are turned away and
    # the slots are usable again afterwards.
    socks = [socket.create_connection(("127.0.0.1", PORT), 2) for _ in range(6)]
    time.sleep(0.2)
    for sock in socks:
        sock.close()
    time.sleep(0.2)
    with socket.create_connection(("127.0.0.1", PORT), 2) as sock:
        sock.sendall(hello + frame(5))
        assert recv_frame(sock)[0] == 2
        assert recv_frame(sock)[0] == 6
        assert is_closed(sock)
    print("raw framing ok")


def run_mode(psk):
    print("---", "encrypted" if psk else "plaintext")
    server = subprocess.Popen([str(BINARY), str(PORT)] + ([psk] if psk else []), stdout=subprocess.DEVNULL)
    try:
        for _ in range(100):  # wait for the server to start listening
            try:
                socket.create_connection(("127.0.0.1", PORT), 0.2).close()
                break
            except OSError:
                time.sleep(0.05)
        time.sleep(0.1)
        raw_noise_tests() if psk else raw_tests()
        asyncio.run(asyncio.wait_for(run(psk), 60))
    finally:
        server.terminate()
        server.wait()
    if server.returncode not in (0, -15):
        sys.exit(f"server exited with {server.returncode}")


def main():
    run_mode(None)
    run_mode(KEY)
    print("PASS")


if __name__ == "__main__":
    main()
