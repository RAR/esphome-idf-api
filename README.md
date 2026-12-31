# esphome_api

A small, standalone server for the [ESPHome native API](https://esphome.io/components/api/),
packaged as an ESP-IDF component. It lets a plain ESP-IDF project appear in Home
Assistant through the ESPHome integration: no MQTT broker, discovery over mDNS,
and state pushed over one TCP connection.

It is an independent implementation written against ESPHome's `api.proto`. It
contains no ESPHome source code and does not depend on the ESPHome framework.

## Status

| Feature | State |
|---|---|
| Plaintext transport | Done |
| Noise encryption (`Noise_NNpsk0_25519_ChaChaPoly_SHA256`) | Done |
| Sensor, binary sensor, text sensor, switch, number, select, text, button, event | Done |
| Light, cover, valve, fan, climate, lock, siren, alarm control panel | Done |
| Date, time, datetime, update, water heater | Done |
| Media player (commands and state; playback is the application's) | Done |
| Camera (JPEG images on request, single or stream) | Done |
| Adding and removing entities after start | Done |
| mDNS advertisement (`_esphomelib._tcp`) | Done |
| Logs (ESP_LOGx output forwarded to log viewers) | Done |
| Time from Home Assistant (system clock and timezone) | Done |
| Actions that Home Assistant can call, with arguments and responses | Done |
| Calling Home Assistant actions, firing its events and following its states from the device | Done |

The protocol core is tested on a desktop host against `aioesphomeapi`, the
client library Home Assistant uses, in both plaintext and encrypted mode. The
component and `examples/basic` build without warnings for `esp32s3` on ESP-IDF
5.5.6, and client checks pass against an ESP32-S3 in encrypted mode for the
entity types in the example. Select, valve, siren, alarm control panel,
date/time, update, water heater, media player and camera have only been run
on the host.
The same board has been added to Home Assistant's ESPHome integration both in
plaintext and with an encryption key.
ESP-IDF 6 is untested.

Without an encryption key, anyone on the network can read states and operate
switches. Set one unless the network is trusted.

## Use

Add the component to a project, for example in `main/idf_component.yml`:

```yaml
dependencies:
  esphome_api:
    path: ../components/esphome_api   # or git: <repository url>
```

With a `path` dependency the component takes the name of its directory, so
clone or copy it into a directory called `esphome_api` (or change the key to
match). `examples/basic` works from any checkout directory.

```c
#include "esphome_api.h"

static void on_relay(esphome_api_entity_t *sw, bool state, void *ctx)
{
    gpio_set_level(RELAY_GPIO, state);
    esphome_api_switch_publish(sw, state);
}

void app_main(void)
{
    /* ... bring up the network first ... */

    esphome_api_init(&(esphome_api_config_t){ .name = "my-device", .friendly_name = "My Device" });

    esphome_api_entity_t *temp = esphome_api_add_sensor(&(esphome_api_sensor_config_t){
        .entity = { .name = "Temperature", .device_class = "temperature" },
        .unit_of_measurement = "°C",
        .accuracy_decimals = 1,
        .state_class = ESPHOME_API_STATE_CLASS_MEASUREMENT,
    });
    esphome_api_add_switch(&(esphome_api_switch_config_t){
        .entity = { .name = "Relay" },
        .on_command = on_relay,
    });

    esphome_api_start();
    esphome_api_sensor_publish(temp, 21.4f);
}
```

Home Assistant should then discover the device. If it does not, add it by hand
under Settings > Devices & services > ESPHome with the device's address and
port 6053.

### Encryption

Pass a key to accept only encrypted connections:

```c
esphome_api_init(&(esphome_api_config_t){
    .name = "my-device",
    .encryption_key = "…",   /* openssl rand -base64 32 */
});
```

It is the same key format as ESPHome's `api: encryption: key:`, and Home
Assistant asks for it when the device is added. A client with no key or the
wrong key gets the same errors an ESPHome device gives, so Home Assistant's
"enter the key" and "wrong key" prompts work. Changing a device from plaintext
to encrypted makes Home Assistant ask for the key on its next connection.

The key is a pre-shared secret compiled into the firmware (or wherever the
application stores it); there is no key provisioning over the API.

See `include/esphome_api.h` for the full API and `examples/basic` for a
complete project.

## Behaviour worth knowing

- Home Assistant reads the entity list once per connection, and the protocol
  cannot announce a new entity. Adding one after `esphome_api_start()`
  therefore makes the server ask connected clients to disconnect; they
  reconnect within a few seconds and pick up the new list. Register what is
  known up front before starting, to avoid that reconnect.
- `esphome_api_remove()` takes an entity or action away, with the same
  reconnect. Home Assistant keeps the entity, marked as no longer provided by
  the device, until it is deleted there. The pointer is invalid once the call
  returns. The slot in the entity table is reused about half a second later,
  so a full table cannot take a replacement before then.
- Entity keys are derived from entity names. Renaming an entity creates a new
  entity in Home Assistant.
- Publish calls are thread-safe and never block on the network. Clients receive
  the latest value, within `ESPHOME_API_POLL_INTERVAL_MS` (20 ms by default).
  Several updates inside that window are merged, so a binary sensor pulse
  shorter than the interval can be missed.
- Command callbacks run on the server thread. Keep them short. They may
  publish states and add entities.
- No entity changes state by itself when commanded: publish the new state
  from the callback (or later) once the change is applied.
- A light command carries only what Home Assistant asked to change (see the
  `has_` flags). Transitions, flashes and effects are passed through for the
  application to implement; the component does no fading itself.
- Lights, covers, valves, fans, sirens and alarm panels have no "unknown" state in the protocol, so
  nothing is sent for them until their first publish. Publish an initial state
  after starting.
- Climate, fan, cover and valve commands work like light commands: only the
  parts with a `has_` flag were requested.
- A lock's or alarm panel's code is passed to the callback as received;
  checking it is the application's job. A text value outside the configured length limits is
  dropped before the callback.
- An event is sent to the clients connected when it fires and is not stored.
  Two events on one entity within the poll interval are merged into the later
  one, so do not rely on it for bursts.
- A media player command hands the application a URL; fetching, decoding and
  playing it is the application's job. Commands larger than the 512-byte
  receive buffer, which bounds the URL length, are skipped.
- Camera images are sent only to clients that asked. Poll
  `esphome_api_camera_wanted()` (or use the request callback), capture a JPEG
  and pass it to `esphome_api_camera_publish()`, which copies it; the copy is
  freed once sent. Images go out in 1 kB messages, so this suits small frames
  rather than high frame rates.
- While a client is viewing logs (ESPHome dashboard, `esphome logs`),
  everything printed with `ESP_LOGx` at or below the level it asked for is
  also sent to it; console output is unchanged. `esphome_api_log()` sends
  other text. Nothing is captured while nobody is viewing, lines are cut at
  255 bytes, and lines that arrive faster than the buffer drains are dropped
  and reported as a count. Logging from interrupt handlers is not forwarded.
- With `sync_clock` set in the configuration, each client is asked for the
  time when it connects and every 15 minutes after (menuconfig), and the
  answer sets the system clock and `TZ`, so `localtime()` matches the Home
  Assistant installation. Any client's answer is taken, also a log viewer's.
  Use `on_clock` without `sync_clock` to handle the time yourself.
- An action (`esphome_api_add_action()`) appears in Home Assistant as
  `esphome.<device>_<name>`, with up to eight arguments (bool, int, float,
  string, and arrays of those). Argument values are valid only during the
  callback. An action with a response must answer from inside its callback
  with `esphome_api_action_respond()`; there is no way to answer later, so
  it does not suit work that takes long. A call and its arguments must fit
  the 512-byte receive buffer, and response data must fit in about 950 bytes.
- `esphome_api_homeassistant_call()` runs a Home Assistant action or fires
  an event (name starting with `esphome.`). Actions are ignored by Home
  Assistant until "Allow the device to perform Home Assistant actions" is
  switched on in the device's options; events are not. The call is not
  stored: it returns -1 when no client is connected to take it, and the
  outcome in Home Assistant is not reported back.
- `esphome_api_homeassistant_subscribe()` follows the state, or one
  attribute, of a Home Assistant entity. The callback gets the value as text
  when Home Assistant connects and on every change.
- Date and time commands are range-checked (month 1..12, day 1..31, hour
  0..23) but not checked against the calendar.
- Options (client slots, entity limit, stack size, mDNS, encryption support)
  are under "ESPHome native API" in menuconfig. Encryption support enables
  ChaCha20-Poly1305 in mbedtls and uses its PSA Crypto API.

## Host test

```sh
cd host_test
make
pip install aioesphomeapi
python3 test_client.py
```

This builds the same server sources for the host with sanitizers enabled and
runs a real client against them, plus raw-socket checks of the framing, once
in plaintext and once encrypted. It needs OpenSSL 3 for the host crypto
backend (found through Homebrew on macOS). The encryption key in the test is a
fixed dummy; do not use it on a device.

`python3 fuzz.py [seconds] [seed]` sends malformed and random messages to the
same sanitizer build (plaintext only) and passes when the server is still
answering at the end. Both run on every push (`.github/workflows/test.yml`),
together with ESP-IDF builds of the example.

## Layout

| Path | Contents |
|---|---|
| `include/esphome_api.h` | Public API |
| `src/ea_server.c` | Framing, connections, entity registry |
| `src/ea_pb.c` | Minimal protobuf writer and reader |
| `src/ea_noise.c` | Noise handshake (responder side) |
| `src/ea_crypto_psa.c` | Crypto primitives on ESP-IDF (PSA Crypto) |
| `src/ea_crypto_openssl.c` | Crypto primitives for the host build |
| `src/ea_platform_idf.c` | MAC address and mDNS on ESP-IDF |
| `src/ea_platform_host.c` | Stubs for the host build |
| `host_test/` | Host build and end-to-end test |
| `examples/basic/` | Example ESP-IDF project |
