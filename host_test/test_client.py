"""End-to-end test: drives the host build with aioesphomeapi, the client
library Home Assistant uses.

    make && python3 test_client.py        (needs: pip install aioesphomeapi)
"""
import asyncio
import base64
import json
import math
import socket
import subprocess
import sys
import time
from pathlib import Path

from aioesphomeapi import (
    UserService,
    APIClient,
    APIVersion,
    CameraInfo,
    MediaPlayerInfo,
    WaterHeaterInfo,
    AlarmControlPanelInfo,
    DateInfo,
    DateTimeInfo,
    SirenInfo,
    TimeInfo,
    UpdateInfo,
    ClimateInfo,
    CoverInfo,
    EventInfo,
    FanInfo,
    LockInfo,
    TextInfo,
    ValveInfo,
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
    + ["Plain Light", "Relay", "Status", "Temperature", "Thermostat", "Plain Climate", "Ceiling Fan"]
    + ["Front Lock", "Plain Lock", "Water Valve", "Label", "Doorbell"]
    + ["House Alarm", "Holiday", "Wake Time", "Next Run", "Siren", "Firmware", "Boiler", "Speaker", "Camera"]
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

    client = APIClient("127.0.0.1", PORT, None, noise_psk=psk, timezone="Europe/Amsterdam")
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
    actions = {a.name: a for a in services}
    assert sorted(actions) == ["call_ha", "check", "echo_args", "get_clock", "get_ha", "set_level", "tidy"], actions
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
    # Nor have the fan, the valve, the siren and the alarm panel, and an event is not a state.
    await wait_for(lambda: len(states) == 20, "initial states")
    await asyncio.sleep(0.1)
    assert len(states) == 20, sorted(type(s).__name__ for s in states.values())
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

    thermo = by_name["Thermostat"]
    assert isinstance(thermo, ClimateInfo), thermo
    assert [int(m) for m in thermo.supported_modes] == [0, 1, 3], thermo
    assert [int(m) for m in thermo.supported_fan_modes] == [0, 3], thermo
    assert [int(m) for m in thermo.supported_swing_modes] == [0, 2], thermo
    assert [int(m) for m in thermo.supported_presets] == [0, 5], thermo
    assert thermo.supported_custom_fan_modes == ["Turbo"], thermo
    assert thermo.supported_custom_presets == ["Party", "Frost Guard"], thermo
    assert (thermo.visual_min_temperature, thermo.visual_max_temperature) == (5.0, 30.0), thermo
    assert (thermo.visual_target_temperature_step, thermo.visual_current_temperature_step) == (0.5, 0.1), thermo
    assert (thermo.visual_min_humidity, thermo.visual_max_humidity) == (30.0, 70.0), thermo
    # current temperature, supports two-point, target humidity, action
    assert thermo.feature_flags == 1 | 2 | 16 | 32, thermo
    assert thermo.supported_feature_flags_compat(APIVersion(1, 12)) == 1 | 4 | 16 | 32, thermo
    plain = by_name["Plain Climate"]
    assert plain.feature_flags == 4 and [int(m) for m in plain.supported_modes] == [0], plain
    assert states[thermo.key].missing_state and states[plain.key].missing_state
    client.climate_command(thermo.key, mode=3, target_temperature=22.5, fan_mode=3, swing_mode=2, preset=5,
                           target_humidity=45.0)
    await wait_for(lambda: not states[thermo.key].missing_state, "climate state")
    st = states[thermo.key]
    assert (int(st.mode), int(st.action), int(st.fan_mode), int(st.swing_mode), int(st.preset)) == (3, 3, 3, 2, 5), st
    assert (st.target_temperature, st.current_temperature, st.target_humidity) == (22.5, 19.5, 45.0), st
    assert st.custom_fan_mode == "" and st.custom_preset == "", st
    client.climate_command(thermo.key, mode=1, target_temperature_low=18.0, target_temperature_high=24.0,
                           custom_fan_mode="Turbo", custom_preset="Frost Guard")
    await wait_for(lambda: states[thermo.key].custom_preset == "Frost Guard", "climate custom preset")
    st = states[thermo.key]
    assert (int(st.mode), int(st.action), st.custom_fan_mode) == (1, 0, "Turbo"), st
    assert (st.target_temperature_low, st.target_temperature_high, st.target_temperature) == (18.0, 24.0, 22.5), st
    client.climate_command(thermo.key, mode=0, fan_mode=0, preset=0)
    await wait_for(lambda: int(states[thermo.key].mode) == 0, "climate off")
    st = states[thermo.key]
    assert st.custom_fan_mode == "" and st.custom_preset == "" and int(st.fan_mode) == 0, st

    fan = by_name["Ceiling Fan"]
    assert isinstance(fan, FanInfo) and fan.supports_speed and fan.supported_speed_count == 4, fan
    assert fan.supports_oscillation and fan.supports_direction, fan
    assert fan.supported_preset_modes == ["Breeze", "Sleep"], fan
    assert fan.key not in states
    client.fan_command(fan.key, state=True, speed_level=3, oscillating=True, direction=1)
    await wait_for(lambda: fan.key in states, "fan state")
    st = states[fan.key]
    assert st.state and st.oscillating and st.speed_level == 3 and int(st.direction) == 1, st
    client.fan_command(fan.key, preset_mode="Breeze", direction=0)
    await wait_for(lambda: states[fan.key].preset_mode == "Breeze", "fan preset")
    st = states[fan.key]
    assert st.state and st.speed_level == 3 and int(st.direction) == 0, st
    client.fan_command(fan.key, state=False)
    await wait_for(lambda: states[fan.key].state is False, "fan off")

    lock = by_name["Front Lock"]
    assert isinstance(lock, LockInfo) and lock.supports_open and lock.requires_code, lock
    assert lock.code_format == r"^\d{4}$", lock
    plain_lock = by_name["Plain Lock"]
    assert not plain_lock.supports_open and not plain_lock.requires_code and plain_lock.code_format == ""
    assert int(states[lock.key].state) == 1 and int(states[plain_lock.key].state) == 0
    client.lock_command(lock.key, 0)  # unlock without the code
    await wait_for(lambda: int(states[lock.key].state) == 3, "lock jammed")
    client.lock_command(lock.key, 0, code="1234")
    await wait_for(lambda: int(states[lock.key].state) == 2, "unlock")
    client.lock_command(lock.key, 2, code="1234")
    await wait_for(lambda: int(states[lock.key].state) == 7, "lock open")
    client.lock_command(lock.key, 1)
    await wait_for(lambda: int(states[lock.key].state) == 1, "lock")
    client.lock_command(plain_lock.key, 2, code="1234")  # cannot open: ignored
    client.lock_command(plain_lock.key, 1)
    await wait_for(lambda: int(states[plain_lock.key].state) == 1, "plain lock")
    assert [int(s.state) for s in history if s.key == plain_lock.key] == [0, 1]

    valve = by_name["Water Valve"]
    assert isinstance(valve, ValveInfo) and valve.device_class == "water", valve
    assert valve.supports_position and valve.supports_stop and not valve.assumed_state, valve
    assert valve.key not in states
    client.valve_command(valve.key, position=0.5)
    await wait_for(lambda: valve.key in states, "valve state")
    assert states[valve.key].position == 0.5 and int(states[valve.key].current_operation) == 1
    client.valve_command(valve.key, stop=True)
    await wait_for(lambda: int(states[valve.key].current_operation) == 0, "valve stop")
    print("climate, fan, lock and valve commands ok")

    label = by_name["Label"]
    assert isinstance(label, TextInfo) and (label.min_length, label.max_length) == (2, 12), label
    assert label.pattern == "[a-zé_]*" and int(label.mode) == 0 and int(label.entity_category) == 1, label
    assert states[label.key].state == "initial" and not states[label.key].missing_state
    bell = by_name["Doorbell"]
    assert isinstance(bell, EventInfo) and bell.device_class == "doorbell", bell
    assert bell.event_types == ["single_click", "double_click"], bell
    assert bell.key not in states, "an event fired before the client connected"
    client.text_command(label.key, "x")  # too short: dropped
    client.text_command(label.key, "thirteen_char")  # too long: dropped
    client.text_command(label.key, "ééééééééé_12")  # 12 characters in 21 bytes
    await wait_for(lambda: states[label.key].state == "ééééééééé_12", "text command")
    client.text_command(label.key, "single_click")  # the host program fires the event of that name
    await wait_for(lambda: bell.key in states, "event")
    assert states[bell.key].event_type == "single_click"
    assert [s.state for s in history if s.key == label.key] == ["initial", "ééééééééé_12", "single_click"]
    assert sum(1 for s in history if s.key == bell.key) == 1
    print("text and event ok")

    alarm = by_name["House Alarm"]
    assert isinstance(alarm, AlarmControlPanelInfo) and alarm.supported_features == 1 | 2 | 8, alarm
    assert alarm.requires_code and not alarm.requires_code_to_arm, alarm
    assert alarm.key not in states
    client.alarm_control_panel_command(alarm.key, 3)  # arm night: not a feature of this panel, dropped
    client.alarm_control_panel_command(alarm.key, 1)  # arm away
    await wait_for(lambda: alarm.key in states, "alarm state")
    assert int(states[alarm.key].state) == 2, states[alarm.key]
    client.alarm_control_panel_command(alarm.key, 0, code="0000")  # wrong code: stays armed
    client.alarm_control_panel_command(alarm.key, 6)  # trigger
    await wait_for(lambda: int(states[alarm.key].state) == 9, "alarm triggered")
    client.alarm_control_panel_command(alarm.key, 0, code="4321")
    await wait_for(lambda: int(states[alarm.key].state) == 0, "alarm disarmed")
    assert [int(s.state) for s in history if s.key == alarm.key] == [2, 9, 0]

    date, wake, run_at = by_name["Holiday"], by_name["Wake Time"], by_name["Next Run"]
    assert isinstance(date, DateInfo) and isinstance(wake, TimeInfo) and isinstance(run_at, DateTimeInfo)
    assert date.icon == "mdi:calendar"
    assert states[date.key].missing_state and states[run_at.key].missing_state
    st = states[wake.key]
    assert not st.missing_state and (st.hour, st.minute, st.second) == (6, 30, 0), st
    client.date_command(date.key, 2027, 2, 30)  # the server checks ranges, not the calendar
    await wait_for(lambda: not states[date.key].missing_state, "date command")
    st = states[date.key]
    assert (st.year, st.month, st.day) == (2027, 2, 30), st
    client.date_command(date.key, 2027, 0, 5)  # no month 0: dropped
    client.time_command(wake.key, 23, 60, 0)  # no minute 60: dropped
    client.time_command(wake.key, 0, 0, 59)
    await wait_for(lambda: states[wake.key].second == 59, "time command")
    st = states[wake.key]
    assert (st.hour, st.minute) == (0, 0), st
    client.datetime_command(run_at.key, 4102444800)  # 2100-01-01, beyond 2038
    await wait_for(lambda: not states[run_at.key].missing_state, "datetime command")
    assert states[run_at.key].epoch_seconds == 4102444800, states[run_at.key]
    assert len([s for s in history if s.key == date.key]) == 2

    siren = by_name["Siren"]
    assert isinstance(siren, SirenInfo) and siren.tones == ["Beep", "Wail"], siren
    assert siren.supports_duration and siren.supports_volume, siren
    assert siren.key not in states
    client.siren_command(siren.key, state=True, tone="Wail", volume=0.5, duration=30)
    await wait_for(lambda: siren.key in states, "siren state")
    assert states[siren.key].state is True
    await wait_for(lambda: states[status.key].state == "siren tone=Wail duration=30 volume=0.50", "siren details")
    client.siren_command(siren.key, state=False)
    await wait_for(lambda: states[siren.key].state is False, "siren off")

    update = by_name["Firmware"]
    assert isinstance(update, UpdateInfo) and update.device_class == "firmware", update
    assert states[update.key].missing_state
    client.update_command(update.key, 2)  # check
    await wait_for(lambda: not states[update.key].missing_state, "update check")
    st = states[update.key]
    assert (st.current_version, st.latest_version, st.title) == ("1.0.0", "1.1.0", "Host Test Firmware"), st
    assert (st.release_summary, st.release_url) == ("Fixes", "https://example.com/release"), st
    assert not st.in_progress and not st.has_progress
    client.update_command(update.key, 1)  # install
    await wait_for(lambda: states[update.key].in_progress, "update install")
    st = states[update.key]
    assert st.has_progress and st.progress == 40.0 and st.title == "", st
    print("alarm, date, time, siren and update ok")

    boiler = by_name["Boiler"]
    assert isinstance(boiler, WaterHeaterInfo) and [int(m) for m in boiler.supported_modes] == [0, 1, 6], boiler
    assert (boiler.min_temperature, boiler.max_temperature, boiler.target_temperature_step) == (30.0, 65.0, 1.0)
    # current temperature, target temperature, operation mode, away, on/off
    assert boiler.supported_features == 1 | 2 | 4 | 8 | 16, boiler
    assert states[boiler.key].missing_state
    client.water_heater_command(boiler.key, mode=6, target_temperature=55.0, on=True)
    await wait_for(lambda: not states[boiler.key].missing_state, "water heater state")
    st = states[boiler.key]
    assert (int(st.mode), st.target_temperature, st.current_temperature, st.state) == (6, 55.0, 48.0, 2), st
    client.water_heater_command(boiler.key, away=True)
    await wait_for(lambda: states[boiler.key].state == 3, "water heater away")
    client.water_heater_command(boiler.key, on=False, away=False)
    await wait_for(lambda: states[boiler.key].state == 0, "water heater off")
    assert int(states[boiler.key].mode) == 6 and states[boiler.key].target_temperature == 55.0

    speaker = by_name["Speaker"]
    assert isinstance(speaker, MediaPlayerInfo) and speaker.supports_pause, speaker
    assert speaker.feature_flags == (1 << 9) | 1 | (1 << 12) | 4 | 8 | (1 << 20), speaker
    fmts = [(f.format, f.sample_rate, f.num_channels, int(f.purpose), f.sample_bytes) for f in speaker.supported_formats]
    assert fmts == [("flac", 48000, 2, 0, 2), ("wav", 16000, 1, 1, 2)], fmts
    assert int(states[speaker.key].state) == 0
    url = "http://192.0.2.1:8123/api/esphome/ffmpeg_proxy/device/" + "a" * 64 + ".flac"
    client.media_player_command(speaker.key, media_url=url, volume=0.25)
    await wait_for(lambda: int(states[speaker.key].state) == 2, "media playing")
    assert states[speaker.key].volume == 0.25 and not states[speaker.key].muted
    await wait_for(lambda: states[status.key].state == "play " + url, "media url")
    client.media_player_command(speaker.key, command=1)
    await wait_for(lambda: int(states[speaker.key].state) == 3, "media paused")
    client.media_player_command(speaker.key, command=3)
    await wait_for(lambda: states[speaker.key].muted, "media muted")
    client.media_player_command(speaker.key, media_url="http://192.0.2.1/tts.wav", announcement=True)
    await wait_for(lambda: int(states[speaker.key].state) == 4, "announcement")
    await wait_for(lambda: states[status.key].state == "announce http://192.0.2.1/tts.wav", "announcement url")
    client.media_player_command(speaker.key, command=2)
    await wait_for(lambda: int(states[speaker.key].state) == 1, "media stopped")

    def image(n):
        return bytes((i + n) % 251 for i in range(n))

    camera = by_name["Camera"]
    assert isinstance(camera, CameraInfo) and camera.icon == "mdi:camera", camera
    assert camera.key not in states
    client.request_single_image()
    await wait_for(lambda: camera.key in states, "camera image")
    assert states[camera.key].data == image(5000), len(states[camera.key].data)
    await asyncio.sleep(0.5)
    assert sum(1 for s in history if s.key == camera.key) == 1, "one request, one image"
    client.request_image_stream()
    await wait_for(lambda: sum(1 for s in history if s.key == camera.key) >= 4, "camera stream")
    assert all(s.data == image(3000) for s in history if s.key == camera.key and len(s.data) != 5000)
    assert sum(1 for s in history if s.key == camera.key and len(s.data) == 5000) == 1
    print("water heater, media player and camera ok")

    # Logs: only lines at the requested level or below, and nothing after unsubscribing.
    logs = []
    client.subscribe_logs(lambda m: logs.append((int(m.level), bytes(m.message))), log_level=3)
    await asyncio.sleep(0.2)
    client.switch_command(relay.key, True)
    await wait_for(lambda: (3, b"relay -> ON") in logs, "info log line")
    assert not any(b"detail" in text for _, text in logs), logs
    client.subscribe_logs(lambda m: None, log_level=5)
    await asyncio.sleep(0.2)
    client.switch_command(relay.key, False)
    await wait_for(lambda: (5, b"relay detail 0") in logs, "debug log line")
    assert logs.index((3, b"relay -> OFF")) < logs.index((5, b"relay detail 0"))
    client.number_command(level.key, 99.0)
    await wait_for(lambda: any(b"log lines dropped" in text for _, text in logs), "dropped notice")
    flood = [text for lvl, text in logs if text.startswith(b"flood")]
    assert 5 < len(flood) < 100 and flood[0] == b"flood 000 " + b"0" * 100, len(flood)
    dropped = next(text for _, text in logs if b"dropped" in text)
    assert dropped == b"(%d log lines dropped)" % (100 - len(flood)), (dropped, len(flood))
    client.subscribe_logs(lambda m: None, log_level=0)
    await asyncio.sleep(0.2)
    count = len(logs)
    client.switch_command(relay.key, True)
    await wait_for(lambda: states[relay.key].state is True, "switch on after logs")
    client.switch_command(relay.key, False)
    await wait_for(lambda: states[relay.key].state is False, "switch off after logs")
    await asyncio.sleep(0.2)
    assert len(logs) == count, logs[count:]
    client.number_command(level.key, 12.5)
    await wait_for(lambda: math.isclose(states[level.key].state, 12.5), "number restored")
    print("logs ok")

    # Actions: every argument type arrives, and the answer finds its caller.
    echo = actions["echo_args"]
    assert echo.description == "Returns its arguments" and int(echo.supports_response) == 1
    assert [(a.name, int(a.type)) for a in echo.args] == [
        ("flag", 0), ("count", 1), ("ratio", 2), ("label", 3),
        ("flags", 4), ("counts", 5), ("ratios", 6), ("labels", 7),
    ], echo.args
    sent = {
        "flag": True, "count": -123456, "ratio": 2.5, "label": "héllo",
        "flags": [True, False, True], "counts": [1, -2, 2147483647, -2147483648],
        "ratios": [0.5, -1.25], "labels": ["a", "", "long " * 20],
    }
    reply = await client.execute_service(echo, sent, return_response=True)
    assert reply.success and not reply.error_message, reply
    assert json.loads(reply.response_data) == {
        "n": 8, "wants": 1, "b": 1, "i": -123456, "f": 2.5, "s": "héllo",
        "bools": [1, 0, 1], "ints": sent["counts"], "floats": sent["ratios"], "strings": sent["labels"],
    }, reply.response_data
    empty = {"flag": False, "count": 0, "ratio": 0.0, "label": "", "flags": [], "counts": [], "ratios": [], "labels": []}
    reply = await client.execute_service(echo, empty, return_response=False)
    assert json.loads(reply.response_data) == {
        "n": 8, "wants": 0, "b": 0, "i": 0, "f": 0, "s": "", "bools": [], "ints": [], "floats": [], "strings": [],
    }, reply.response_data
    check = actions["check"]
    assert int(check.supports_response) == 100 and int(actions["tidy"].supports_response) == 0
    reply = await client.execute_service(check, {"ok": True}, return_response=False)
    assert reply.success and not reply.response_data, reply
    reply = await client.execute_service(check, {"ok": False}, return_response=False)
    assert not reply.success and reply.error_message == "not ok", reply
    await client.execute_service(actions["set_level"], {"value": 33.5})
    await wait_for(lambda: math.isclose(states[level.key].state, 33.5), "action without a response")
    client.number_command(level.key, 12.5)
    await wait_for(lambda: math.isclose(states[level.key].state, 12.5), "number restored after action")
    # A call with too few arguments is refused, and so is one for no action.
    short = UserService(name="echo_args", key=echo.key, args=echo.args[:3])
    reply = await client.execute_service(short, sent, return_response=True)
    assert not reply.success and reply.error_message == "wrong number of arguments", reply
    reply = await client.execute_service(UserService(name="nope", key=1, args=[]), {}, return_response=True)
    assert not reply.success and reply.error_message == "unknown action", reply
    print("actions ok")

    # The server asked for the time when this client connected.
    reply = await client.execute_service(actions["get_clock"], {}, return_response=True)
    clock = json.loads(reply.response_data)
    assert abs(clock["epoch"] - time.time()) < 60, clock
    assert clock["timezone"] == "CET-1CEST,M3.5.0,M10.5.0/3", clock
    print("time ok:", clock["timezone"])

    # The device runs a Home Assistant action and fires an event, but only
    # once a client has said that it takes them.
    reply = await client.execute_service(actions["call_ha"], {}, return_response=True)
    assert json.loads(reply.response_data) == {"action": -1, "event": -1, "big": -1}, reply.response_data
    calls = []
    client.subscribe_service_calls(calls.append)
    await asyncio.sleep(0.2)
    reply = await client.execute_service(actions["call_ha"], {}, return_response=True)
    assert json.loads(reply.response_data) == {"action": 0, "event": 0, "big": -1}, reply.response_data
    await wait_for(lambda: len(calls) == 2, "home assistant calls")
    assert calls[0].service == "light.turn_on" and not calls[0].is_event, calls[0]
    assert calls[0].data == {"entity_id": "light.kitchen", "brightness": "128"}, calls[0]
    assert calls[0].data_template == {"color_temp": "{{ warmth }}"} and calls[0].variables == {"warmth": "300"}
    assert calls[1].service == "esphome.host_test" and calls[1].is_event and calls[1].data == {"reason": "tést"}
    await asyncio.sleep(0.2)
    assert len(calls) == 2, calls
    print("home assistant calls ok")

    # The device follows Home Assistant states: two from the start, and one
    # it asked for just now, which arrives without a reconnect.
    wanted = []
    client.subscribe_home_assistant_states(lambda entity, attr: wanted.append((entity, attr or None)))
    await wait_for(lambda: len(wanted) == 3, "state subscriptions")
    assert wanted == [("sensor.outside", None), ("light.kitchen", "brightness"), ("sensor.late", None)], wanted
    client.send_home_assistant_state("sensor.outside", None, "-3.5")
    client.send_home_assistant_state("light.kitchen", "brightness", "200")
    client.send_home_assistant_state("light.kitchen", None, "on")  # not asked for
    client.send_home_assistant_state("sensor.late", None, "")
    reply = await client.execute_service(actions["get_ha"], {}, return_response=True)
    assert json.loads(reply.response_data) == {
        "states": "state|sensor.outside||-3.5;attr|light.kitchen|brightness|200;late|sensor.late||"
    }, reply.response_data
    print("home assistant states ok")

    # A second client gets its own full set of states.
    second = APIClient("127.0.0.1", PORT, None, noise_psk=psk)
    await second.connect(login=True)
    second_states = {}
    second.subscribe_states(lambda st: second_states.__setitem__(st.key, st))
    await wait_for(lambda: len(second_states) == 25, "second client states")
    await asyncio.sleep(0.5)
    assert camera.key not in second_states, "an image reached a client that did not ask"
    assert len(second_states) == 25 and bell.key not in second_states, "an old event reached a new client"
    assert int(second_states[thermo.key].mode) == 0 and second_states[fan.key].preset_mode == "Breeze"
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
    await wait_for(lambda: len(again_states) == 27, "states after adding entities")
    assert math.isclose(again_states[by_name["Late Sensor"].key].state, 7.0)
    assert again_states[by_name["Late Text"].key].missing_state

    # An action removes "Late Text" and the action "check", and replaces
    # "Late Sensor". Clients are asked to reconnect once more.
    gone = asyncio.Event()

    async def on_gone(expected):
        assert expected, "server should announce the disconnect"
        gone.set()

    await again.disconnect()
    again = APIClient("127.0.0.1", PORT, None, noise_psk=psk)
    await again.connect(on_stop=on_gone, login=True)
    entities, services = await again.list_entities_services()
    again_states = {}
    again.subscribe_states(lambda st: again_states.__setitem__(st.key, st))
    await wait_for(lambda: len(again_states) == 27, "states before removing entities")
    await again.execute_service(next(a for a in services if a.name == "tidy"), {})
    await asyncio.wait_for(gone.wait(), 5)
    last = APIClient("127.0.0.1", PORT, None, noise_psk=psk)
    await last.connect(login=True)
    entities, services = await last.list_entities_services()
    by_name = {e.name: e for e in entities}
    assert sorted(by_name) == sorted(INITIAL + ["Late Sensor"]), by_name
    assert by_name["Late Sensor"].unit_of_measurement == "V", by_name["Late Sensor"]
    assert sorted(a.name for a in services) == ["call_ha", "echo_args", "get_clock", "get_ha", "set_level", "tidy"]
    last_states = {}
    last.subscribe_states(lambda st: last_states.__setitem__(st.key, st))
    await wait_for(lambda: len(last_states) == 26, "states after removing entities")
    await asyncio.sleep(0.3)
    assert len(last_states) == 26 and set(last_states) <= {e.key for e in entities}, "state for a removed entity"
    assert math.isclose(last_states[by_name["Late Sensor"].key].state, 9.0)
    reply = await last.execute_service(UserService(name="check", key=check.key, args=check.args),
                                       {"ok": True}, return_response=False)
    assert not reply.success and reply.error_message == "unknown action", reply
    await last.disconnect()
    print("entities added and removed at runtime ok")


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

    while True:
        assert read(1) == b"\x00"
        size = read_varint()
        msg_type = read_varint()
        payload = read(size)
        if msg_type != 36:  # the server asks every client for the time; not what these tests are about
            return msg_type, payload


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
        while True:
            plain = self.proto.decrypt(self.recv_raw())
            size = int.from_bytes(plain[2:4], "big")
            assert len(plain) == 4 + size
            if plain[:2] != b"\x00\x24":  # skip the server's request for the time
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
