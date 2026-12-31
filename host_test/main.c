/* Host build of the server with a few demo entities, for testing without hardware. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "esphome_api.h"

static void on_switch(esphome_api_entity_t *sw, bool state, void *ctx)
{
    (void)ctx;
    printf("switch command: %s\n", state ? "ON" : "OFF");
    fflush(stdout);
    esphome_api_switch_publish(sw, state);
}

static void on_number(esphome_api_entity_t *number, float value, void *ctx)
{
    (void)ctx;
    printf("number command: %g\n", (double)value);
    fflush(stdout);
    esphome_api_number_publish(number, value);
}

static void on_select(esphome_api_entity_t *select, const char *option, void *ctx)
{
    (void)ctx;
    esphome_api_select_publish(select, option);
}

/* Applies a light command the way a real driver would: only what was asked. */
static void on_light(esphome_api_entity_t *light, const esphome_api_light_command_t *cmd, void *ctx)
{
    static esphome_api_light_state_t st = { .brightness = 1.0f };
    static char effect[ESPHOME_API_LIGHT_EFFECT_LEN];
    (void)ctx;
    if (cmd->has_on) {
        st.on = cmd->on;
    }
    if (cmd->has_brightness) {
        st.brightness = cmd->brightness;
    }
    if (cmd->has_color_mode) {
        st.color_mode = cmd->color_mode;
    }
    if (cmd->has_rgb) {
        st.red = cmd->red;
        st.green = cmd->green;
        st.blue = cmd->blue;
    }
    if (cmd->has_color_temperature) {
        st.color_temperature = cmd->color_temperature;
    }
    if (cmd->has_effect) {
        snprintf(effect, sizeof(effect), "%s", cmd->effect);
        st.effect = effect;
    }
    printf("light command: on=%d transition=%u\n", st.on, cmd->has_transition ? (unsigned)cmd->transition_ms : 0);
    fflush(stdout);
    esphome_api_light_publish(light, &st);
}

static void on_cover(esphome_api_entity_t *cover, const esphome_api_cover_command_t *cmd, void *ctx)
{
    static esphome_api_cover_state_t st;
    (void)ctx;
    if (cmd->stop) {
        st.operation = ESPHOME_API_COVER_IDLE;
    } else if (cmd->has_position) {
        st.operation = cmd->position > st.position ? ESPHOME_API_COVER_OPENING : ESPHOME_API_COVER_CLOSING;
        st.position = cmd->position;
    }
    esphome_api_cover_publish(cover, &st);
}

static void on_climate(esphome_api_entity_t *climate, const esphome_api_climate_command_t *cmd, void *ctx)
{
    static esphome_api_climate_state_t st = { .current_temperature = 19.5f, .target_temperature = 21.0f };
    static char fan_mode[ESPHOME_API_CLIMATE_NAME_LEN];
    static char preset[ESPHOME_API_CLIMATE_NAME_LEN];
    (void)ctx;
    if (cmd->has_mode) {
        st.mode = cmd->mode;
        st.action = cmd->mode == ESPHOME_API_CLIMATE_MODE_HEAT ? ESPHOME_API_CLIMATE_ACTION_HEATING
                                                               : ESPHOME_API_CLIMATE_ACTION_OFF;
    }
    if (cmd->has_target_temperature) {
        st.target_temperature = cmd->target_temperature;
    }
    if (cmd->has_target_temperature_low) {
        st.target_temperature_low = cmd->target_temperature_low;
    }
    if (cmd->has_target_temperature_high) {
        st.target_temperature_high = cmd->target_temperature_high;
    }
    if (cmd->has_fan_mode) {
        st.fan_mode = cmd->fan_mode;
        fan_mode[0] = '\0';
    }
    if (cmd->has_custom_fan_mode) {
        snprintf(fan_mode, sizeof(fan_mode), "%s", cmd->custom_fan_mode);
    }
    if (cmd->has_swing_mode) {
        st.swing_mode = cmd->swing_mode;
    }
    if (cmd->has_preset) {
        st.preset = cmd->preset;
        preset[0] = '\0';
    }
    if (cmd->has_custom_preset) {
        snprintf(preset, sizeof(preset), "%s", cmd->custom_preset);
    }
    if (cmd->has_target_humidity) {
        st.target_humidity = cmd->target_humidity;
    }
    st.custom_fan_mode = fan_mode;
    st.custom_preset = preset;
    esphome_api_climate_publish(climate, &st);
}

static void on_fan(esphome_api_entity_t *fan, const esphome_api_fan_command_t *cmd, void *ctx)
{
    static esphome_api_fan_state_t st;
    static char preset[ESPHOME_API_FAN_PRESET_LEN];
    (void)ctx;
    if (cmd->has_on) {
        st.on = cmd->on;
    }
    if (cmd->has_oscillating) {
        st.oscillating = cmd->oscillating;
    }
    if (cmd->has_reverse) {
        st.reverse = cmd->reverse;
    }
    if (cmd->has_speed_level) {
        st.speed_level = cmd->speed_level;
    }
    if (cmd->has_preset_mode) {
        snprintf(preset, sizeof(preset), "%s", cmd->preset_mode);
    }
    st.preset_mode = preset;
    esphome_api_fan_publish(fan, &st);
}

/* The lock wants the code 1234 to unlock and reports a jam for anything else. */
static void on_lock(esphome_api_entity_t *lock, esphome_api_lock_command_t command, const char *code, void *ctx)
{
    (void)ctx;
    if (command == ESPHOME_API_LOCK_LOCK) {
        esphome_api_lock_publish(lock, ESPHOME_API_LOCK_STATE_LOCKED);
    } else if (!code || strcmp(code, "1234") != 0) {
        esphome_api_lock_publish(lock, ESPHOME_API_LOCK_STATE_JAMMED);
    } else {
        esphome_api_lock_publish(lock, command == ESPHOME_API_LOCK_OPEN ? ESPHOME_API_LOCK_STATE_OPEN
                                                                        : ESPHOME_API_LOCK_STATE_UNLOCKED);
    }
}

static void on_valve(esphome_api_entity_t *valve, const esphome_api_valve_command_t *cmd, void *ctx)
{
    static esphome_api_valve_state_t st;
    (void)ctx;
    if (cmd->stop) {
        st.operation = ESPHOME_API_COVER_IDLE;
    } else if (cmd->has_position) {
        st.operation = cmd->position > st.position ? ESPHOME_API_COVER_OPENING : ESPHOME_API_COVER_CLOSING;
        st.position = cmd->position;
    }
    esphome_api_valve_publish(valve, &st);
}

static esphome_api_entity_t *s_doorbell;

/* Setting the text also fires the doorbell event named by the new value, if there is one. */
static void on_text(esphome_api_entity_t *text, const char *value, void *ctx)
{
    (void)ctx;
    esphome_api_text_publish(text, value);
    esphome_api_event_fire(s_doorbell, value);
}

/* The panel disarms only with the code 4321. */
static void on_alarm(esphome_api_entity_t *alarm, esphome_api_alarm_command_t command, const char *code, void *ctx)
{
    (void)ctx;
    if (command == ESPHOME_API_ALARM_DISARM) {
        if (code && strcmp(code, "4321") == 0) {
            esphome_api_alarm_publish(alarm, ESPHOME_API_ALARM_STATE_DISARMED);
        }
    } else if (command == ESPHOME_API_ALARM_TRIGGER) {
        esphome_api_alarm_publish(alarm, ESPHOME_API_ALARM_STATE_TRIGGERED);
    } else {
        esphome_api_alarm_publish(alarm, command == ESPHOME_API_ALARM_ARM_AWAY ? ESPHOME_API_ALARM_STATE_ARMED_AWAY
                                                                               : ESPHOME_API_ALARM_STATE_ARMED_HOME);
    }
}

static void on_date(esphome_api_entity_t *date, uint16_t year, uint8_t month, uint8_t day, void *ctx)
{
    (void)ctx;
    esphome_api_date_publish(date, year, month, day);
}

static void on_time(esphome_api_entity_t *time, uint8_t hour, uint8_t minute, uint8_t second, void *ctx)
{
    (void)ctx;
    esphome_api_time_publish(time, hour, minute, second);
}

static void on_datetime(esphome_api_entity_t *datetime, uint32_t epoch_seconds, void *ctx)
{
    (void)ctx;
    esphome_api_datetime_publish(datetime, epoch_seconds);
}

/* The status text sensor shows what the siren was asked to do. */
static void on_siren(esphome_api_entity_t *siren, const esphome_api_siren_command_t *cmd, void *ctx)
{
    char text[96];
    snprintf(text, sizeof(text), "siren tone=%s duration=%u volume=%.2f", cmd->has_tone ? cmd->tone : "-",
             cmd->has_duration ? (unsigned)cmd->duration_s : 0, cmd->has_volume ? (double)cmd->volume : 0.0);
    esphome_api_text_sensor_publish(ctx, text);
    if (cmd->has_on) {
        esphome_api_siren_publish(siren, cmd->on);
    }
}

static void on_update(esphome_api_entity_t *update, esphome_api_update_command_t command, void *ctx)
{
    (void)ctx;
    if (command == ESPHOME_API_UPDATE_CHECK) {
        esphome_api_update_publish(update, &(esphome_api_update_state_t){
            .current_version = "1.0.0",
            .latest_version = "1.1.0",
            .title = "Host Test Firmware",
            .release_summary = "Fixes",
            .release_url = "https://example.com/release",
        });
    } else {
        esphome_api_update_publish(update, &(esphome_api_update_state_t){
            .current_version = "1.0.0",
            .latest_version = "1.1.0",
            .in_progress = true,
            .has_progress = true,
            .progress = 40.0f,
        });
    }
}

/* Pressing the button adds two entities while clients are connected. */
static void on_press(esphome_api_entity_t *button, void *ctx)
{
    (void)button;
    (void)ctx;
    static int presses;
    printf("button pressed\n");
    fflush(stdout);
    if (presses++ == 0) {
        esphome_api_entity_t *late = esphome_api_add_sensor(&(esphome_api_sensor_config_t){
            .entity = { .name = "Late Sensor" },
        });
        esphome_api_add_text_sensor(&(esphome_api_entity_config_t){ .name = "Late Text" });
        esphome_api_sensor_publish(late, 7.0f);
    }
}

/* Usage: host_test [port] [base64 encryption key] */
int main(int argc, char **argv)
{
    uint16_t port = argc > 1 ? (uint16_t)atoi(argv[1]) : ESPHOME_API_DEFAULT_PORT;

    if (esphome_api_init(&(esphome_api_config_t){
            .name = "host-test",
            .friendly_name = "Host Test",
            .manufacturer = "Example",
            .model = "host",
            .project_name = "example.host_test",
            .project_version = "0.1.0",
            .port = port,
            .encryption_key = argc > 2 ? argv[2] : NULL,
        }) != 0) {
        return 1;
    }

    esphome_api_entity_t *temp = esphome_api_add_sensor(&(esphome_api_sensor_config_t){
        .entity = { .name = "Temperature", .device_class = "temperature" },
        .unit_of_measurement = "°C",
        .accuracy_decimals = 1,
        .state_class = ESPHOME_API_STATE_CLASS_MEASUREMENT,
    });
    esphome_api_entity_t *offset = esphome_api_add_sensor(&(esphome_api_sensor_config_t){
        .entity = { .name = "Offset", .category = ESPHOME_API_CATEGORY_DIAGNOSTIC },
        .accuracy_decimals = -1,
    });
    esphome_api_entity_t *door = esphome_api_add_binary_sensor(&(esphome_api_entity_config_t){
        .name = "Front Door",
        .device_class = "door",
        .icon = "mdi:door",
    });
    esphome_api_entity_t *never = esphome_api_add_binary_sensor(&(esphome_api_entity_config_t){
        .name = "Never Published",
    });
    esphome_api_entity_t *relay = esphome_api_add_switch(&(esphome_api_switch_config_t){
        .entity = { .name = "Relay" },
        .on_command = on_switch,
    });
    esphome_api_entity_t *level = esphome_api_add_number(&(esphome_api_number_config_t){
        .entity = { .name = "Level", .category = ESPHOME_API_CATEGORY_CONFIG },
        .unit_of_measurement = "%",
        .min_value = 0.0f,
        .max_value = 100.0f,
        .step = 0.5f,
        .mode = ESPHOME_API_NUMBER_MODE_SLIDER,
        .on_command = on_number,
    });
    esphome_api_entity_t *button = esphome_api_add_button(&(esphome_api_button_config_t){
        .entity = { .name = "Add Entities", .device_class = "restart" },
        .on_press = on_press,
    });
    esphome_api_entity_t *status = esphome_api_add_text_sensor(&(esphome_api_entity_config_t){
        .name = "Status",
        .icon = "mdi:information",
    });
    esphome_api_entity_t *lamp = esphome_api_add_light(&(esphome_api_light_config_t){
        .entity = { .name = "Lamp", .icon = "mdi:lamp" },
        .color_modes = { ESPHOME_API_COLOR_MODE_RGB, ESPHOME_API_COLOR_MODE_COLOR_TEMPERATURE },
        .min_mireds = 153.0f,
        .max_mireds = 500.0f,
        .effects = { "Rainbow", "Strobe" },
        .on_command = on_light,
    });
    esphome_api_entity_t *plain_light = esphome_api_add_light(&(esphome_api_light_config_t){
        .entity = { .name = "Plain Light" },
    });
    esphome_api_entity_t *blind = esphome_api_add_cover(&(esphome_api_cover_config_t){
        .entity = { .name = "Blind", .device_class = "blind" },
        .supports_position = true,
        .supports_stop = true,
        .on_command = on_cover,
    });
    esphome_api_entity_t *mode = esphome_api_add_select(&(esphome_api_select_config_t){
        .entity = { .name = "Mode", .category = ESPHOME_API_CATEGORY_CONFIG },
        .options = { "Eco", "Comfort", "Boost" },
        .on_command = on_select,
    });
    esphome_api_entity_t *thermostat = esphome_api_add_climate(&(esphome_api_climate_config_t){
        .entity = { .name = "Thermostat" },
        .modes = ESPHOME_API_BIT(ESPHOME_API_CLIMATE_MODE_OFF) | ESPHOME_API_BIT(ESPHOME_API_CLIMATE_MODE_HEAT) |
                 ESPHOME_API_BIT(ESPHOME_API_CLIMATE_MODE_HEAT_COOL),
        .fan_modes = ESPHOME_API_BIT(ESPHOME_API_CLIMATE_FAN_ON) | ESPHOME_API_BIT(ESPHOME_API_CLIMATE_FAN_LOW),
        .swing_modes = ESPHOME_API_BIT(ESPHOME_API_CLIMATE_SWING_OFF) |
                       ESPHOME_API_BIT(ESPHOME_API_CLIMATE_SWING_VERTICAL),
        .presets = ESPHOME_API_BIT(ESPHOME_API_CLIMATE_PRESET_NONE) | ESPHOME_API_BIT(ESPHOME_API_CLIMATE_PRESET_ECO),
        .custom_fan_modes = { "Turbo" },
        .custom_presets = { "Party", "Frost Guard" },
        .target = ESPHOME_API_CLIMATE_TARGET_SINGLE_AND_RANGE,
        .supports_current_temperature = true,
        .supports_target_humidity = true,
        .supports_action = true,
        .min_temperature = 5.0f,
        .max_temperature = 30.0f,
        .temperature_step = 0.5f,
        .current_temperature_step = 0.1f,
        .min_humidity = 30.0f,
        .max_humidity = 70.0f,
        .on_command = on_climate,
    });
    esphome_api_entity_t *plain_climate = esphome_api_add_climate(&(esphome_api_climate_config_t){
        .entity = { .name = "Plain Climate" },
        .target = ESPHOME_API_CLIMATE_TARGET_RANGE,
    });
    esphome_api_entity_t *fan = esphome_api_add_fan(&(esphome_api_fan_config_t){
        .entity = { .name = "Ceiling Fan" },
        .speed_count = 4,
        .supports_oscillation = true,
        .supports_direction = true,
        .preset_modes = { "Breeze", "Sleep" },
        .on_command = on_fan,
    });
    esphome_api_entity_t *lock = esphome_api_add_lock(&(esphome_api_lock_config_t){
        .entity = { .name = "Front Lock" },
        .supports_open = true,
        .requires_code = true,
        .code_format = "^\\d{4}$",
        .on_command = on_lock,
    });
    esphome_api_entity_t *plain_lock = esphome_api_add_lock(&(esphome_api_lock_config_t){
        .entity = { .name = "Plain Lock" },
        .on_command = on_lock,
    });
    esphome_api_entity_t *valve = esphome_api_add_valve(&(esphome_api_valve_config_t){
        .entity = { .name = "Water Valve", .device_class = "water" },
        .supports_position = true,
        .supports_stop = true,
        .on_command = on_valve,
    });
    esphome_api_entity_t *label = esphome_api_add_text(&(esphome_api_text_config_t){
        .entity = { .name = "Label", .category = ESPHOME_API_CATEGORY_CONFIG },
        .min_length = 2,
        .max_length = 12,
        .pattern = "[a-zé_]*",
        .on_command = on_text,
    });
    s_doorbell = esphome_api_add_event(&(esphome_api_event_config_t){
        .entity = { .name = "Doorbell", .device_class = "doorbell" },
        .event_types = { "single_click", "double_click" },
    });
    if (!lamp || !plain_light || !blind || !mode || !thermostat || !plain_climate || !fan || !lock || !plain_lock ||
        !valve || !label || !s_doorbell) {
        return 1;
    }
    esphome_api_entity_t *alarm = esphome_api_add_alarm(&(esphome_api_alarm_config_t){
        .entity = { .name = "House Alarm" },
        .features = ESPHOME_API_ALARM_FEATURE_ARM_HOME | ESPHOME_API_ALARM_FEATURE_ARM_AWAY |
                    ESPHOME_API_ALARM_FEATURE_TRIGGER,
        .requires_code = true,
        .on_command = on_alarm,
    });
    esphome_api_entity_t *date = esphome_api_add_date(&(esphome_api_date_config_t){
        .entity = { .name = "Holiday", .icon = "mdi:calendar" },
        .on_command = on_date,
    });
    esphome_api_entity_t *alarm_time = esphome_api_add_time(&(esphome_api_time_config_t){
        .entity = { .name = "Wake Time" },
        .on_command = on_time,
    });
    esphome_api_entity_t *datetime = esphome_api_add_datetime(&(esphome_api_datetime_config_t){
        .entity = { .name = "Next Run" },
        .on_command = on_datetime,
    });
    esphome_api_entity_t *siren = esphome_api_add_siren(&(esphome_api_siren_config_t){
        .entity = { .name = "Siren" },
        .tones = { "Beep", "Wail" },
        .supports_duration = true,
        .supports_volume = true,
        .on_command = on_siren,
        .ctx = status,
    });
    esphome_api_entity_t *update = esphome_api_add_update(&(esphome_api_update_config_t){
        .entity = { .name = "Firmware", .device_class = "firmware" },
        .on_command = on_update,
    });
    if (!alarm || !date || !alarm_time || !datetime || !siren || !update) {
        return 1;
    }
    /* Out of range, so ignored. */
    esphome_api_date_publish(date, 2026, 13, 1);
    esphome_api_time_publish(alarm_time, 24, 0, 0);
    esphome_api_time_publish(alarm_time, 6, 30, 0);
    /* Refused: an event without types, and a fan preset too long for the command buffer. */
    if (esphome_api_add_event(&(esphome_api_event_config_t){ .entity = { .name = "No Types" } }) ||
        esphome_api_add_fan(&(esphome_api_fan_config_t){
            .entity = { .name = "Bad Fan" },
            .preset_modes = { "a preset name that is longer than 31 bytes" },
        })) {
        return 1;
    }
    /* Fired before any client connects, so no client may ever see it. */
    esphome_api_event_fire(s_doorbell, "double_click");
    /* A select without options is refused, and so is publishing an option it does not have. */
    if (esphome_api_add_select(&(esphome_api_select_config_t){ .entity = { .name = "Empty" } })) {
        return 1;
    }
    esphome_api_select_publish(mode, "Turbo");
    esphome_api_select_publish(mode, "Eco");
    if (!temp || !offset || !door || !never || !relay || !level || !button || !status) {
        return 1;
    }
    /* A second entity with the same name and type must be refused. */
    if (esphome_api_add_text_sensor(&(esphome_api_entity_config_t){ .name = "Status" })) {
        return 1;
    }
    if (esphome_api_start() != 0) {
        return 1;
    }

    esphome_api_sensor_publish(offset, -40.0f);
    esphome_api_switch_publish(relay, false);
    esphome_api_number_publish(level, 42.5f);
    esphome_api_text_sensor_publish(status, "héllo");
    esphome_api_text_publish(label, "initial");
    esphome_api_lock_publish(lock, ESPHOME_API_LOCK_STATE_LOCKED);
    esphome_api_light_publish(lamp, &(esphome_api_light_state_t){ .on = true, .brightness = 0.5f, .red = 1.0f });
    for (int i = 0;; i++) {
        esphome_api_sensor_publish(temp, 20.0f + (float)(i % 50) * 0.1f);
        esphome_api_binary_sensor_publish(door, (i / 5) % 2);
        usleep(200000);
    }
}
