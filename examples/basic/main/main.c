/*
 * Exposes one entity of each supported type to Home Assistant.
 * Set the Wi-Fi credentials under "Example Connection Configuration" in
 * menuconfig, and optionally an encryption key under "ESPHome API example".
 */
#include <stdio.h>
#include <time.h>

#include "esp_event.h"
#include "esp_system.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"
#include "protocol_examples_common.h"

#include "esphome_api.h"

static const char *TAG = "example";

static esphome_api_entity_t *s_relay_event;

static void on_relay_command(esphome_api_entity_t *sw, bool state, void *ctx)
{
    ESP_LOGI(TAG, "relay -> %s", state ? "ON" : "OFF");
    /* Drive the hardware here, then report the state it ended up in. */
    esphome_api_switch_publish(sw, state);
    esphome_api_event_fire(s_relay_event, state ? "turned_on" : "turned_off");
    /* The same on Home Assistant's event bus, for automations to trigger on. */
    esphome_api_homeassistant_call(&(esphome_api_ha_call_t){
        .name = "esphome.idf_demo_relay",
        .is_event = true,
        .data = (esphome_api_ha_field_t[]){ { "state", state ? "on" : "off" } },
        .data_count = 1,
    });
}

/* Mirrors a Home Assistant entity (sun.sun) in a text sensor of this device. */
static void on_sun_state(const char *entity_id, const char *attribute, const char *state, void *ctx)
{
    ESP_LOGI(TAG, "%s is %s", entity_id, state);
    esphome_api_text_sensor_publish(ctx, state);
}

static volatile int s_interval_s = 10;

static void on_interval_command(esphome_api_entity_t *number, float value, void *ctx)
{
    s_interval_s = (int)value;
    esphome_api_number_publish(number, (float)s_interval_s);
}

static void on_restart(esphome_api_entity_t *button, void *ctx)
{
    ESP_LOGI(TAG, "restart requested");
    esp_restart();
}

/*
 * A light with no hardware behind it: it applies what was asked to a state
 * struct and reports that. A real driver would set PWM duties or an LED strip
 * here.
 */
static void on_light_command(esphome_api_entity_t *light, const esphome_api_light_command_t *cmd, void *ctx)
{
    static esphome_api_light_state_t state = { .brightness = 1.0f, .red = 1.0f, .green = 1.0f, .blue = 1.0f };
    if (cmd->has_on) {
        state.on = cmd->on;
    }
    if (cmd->has_brightness) {
        state.brightness = cmd->brightness;
    }
    if (cmd->has_rgb) {
        state.red = cmd->red;
        state.green = cmd->green;
        state.blue = cmd->blue;
    }
    ESP_LOGI(TAG, "light -> %s, brightness %.2f, rgb %.2f/%.2f/%.2f", state.on ? "ON" : "OFF", state.brightness,
             state.red, state.green, state.blue);
    esphome_api_light_publish(light, &state);
}

/* A cover that arrives instantly; a real one would report OPENING/CLOSING while it moves. */
static void on_cover_command(esphome_api_entity_t *cover, const esphome_api_cover_command_t *cmd, void *ctx)
{
    static esphome_api_cover_state_t state;
    if (cmd->has_position) {
        state.position = cmd->position;
    }
    ESP_LOGI(TAG, "cover -> position %.2f%s", state.position, cmd->stop ? " (stop)" : "");
    esphome_api_cover_publish(cover, &state);
}

/* A thermostat that heats whenever its target is above the (fixed) room temperature. */
static void on_climate_command(esphome_api_entity_t *climate, const esphome_api_climate_command_t *cmd, void *ctx)
{
    static esphome_api_climate_state_t state = { .current_temperature = 20.0f, .target_temperature = 21.0f };
    if (cmd->has_mode) {
        state.mode = cmd->mode;
    }
    if (cmd->has_target_temperature) {
        state.target_temperature = cmd->target_temperature;
    }
    if (cmd->has_preset) {
        state.preset = cmd->preset;
    }
    state.action = state.mode == ESPHOME_API_CLIMATE_MODE_OFF ? ESPHOME_API_CLIMATE_ACTION_OFF :
                   state.target_temperature > state.current_temperature ? ESPHOME_API_CLIMATE_ACTION_HEATING :
                                                                         ESPHOME_API_CLIMATE_ACTION_IDLE;
    ESP_LOGI(TAG, "thermostat -> mode %d, target %.1f", (int)state.mode, state.target_temperature);
    esphome_api_climate_publish(climate, &state);
}

static void on_fan_command(esphome_api_entity_t *fan, const esphome_api_fan_command_t *cmd, void *ctx)
{
    static esphome_api_fan_state_t state = { .speed_level = 1 };
    if (cmd->has_on) {
        state.on = cmd->on;
    }
    if (cmd->has_speed_level) {
        state.speed_level = cmd->speed_level;
    }
    if (cmd->has_oscillating) {
        state.oscillating = cmd->oscillating;
    }
    ESP_LOGI(TAG, "fan -> %s, speed %d", state.on ? "ON" : "OFF", state.speed_level);
    esphome_api_fan_publish(fan, &state);
}

static void on_lock_command(esphome_api_entity_t *lock, esphome_api_lock_command_t command, const char *code,
                            void *ctx)
{
    ESP_LOGI(TAG, "lock -> %s", command == ESPHOME_API_LOCK_LOCK ? "lock" : "unlock");
    esphome_api_lock_publish(lock, command == ESPHOME_API_LOCK_LOCK ? ESPHOME_API_LOCK_STATE_LOCKED :
                                                                      ESPHOME_API_LOCK_STATE_UNLOCKED);
}

static void on_note_command(esphome_api_entity_t *text, const char *value, void *ctx)
{
    ESP_LOGI(TAG, "note -> \"%s\"", value);
    esphome_api_text_publish(text, value);
}

/* Entities can be added while clients are connected; they reconnect to see them. */
static esphome_api_entity_t *s_extra;

static void on_add_sensor(esphome_api_entity_t *button, void *ctx)
{
    if (!s_extra) {
        s_extra = esphome_api_add_sensor(&(esphome_api_sensor_config_t){
            .entity = { .name = "Added Later", .icon = "mdi:plus" },
        });
    }
    esphome_api_sensor_publish(s_extra, (float)(esp_timer_get_time() / 1000000));
}

static void on_remove_sensor(esphome_api_entity_t *button, void *ctx)
{
    esphome_api_remove(s_extra);
    s_extra = NULL;
}

/* Home Assistant's clock has just been copied to the system clock. */
static void on_clock(uint32_t epoch_seconds, const char *timezone, void *ctx)
{
    static bool logged;
    if (!logged) {
        logged = true;
        char text[32];
        time_t now = (time_t)epoch_seconds;
        struct tm local;
        strftime(text, sizeof(text), "%Y-%m-%d %H:%M:%S", localtime_r(&now, &local));
        ESP_LOGI(TAG, "clock set: %s (%s)", text, *timezone ? timezone : "no timezone");
    }
}

static esphome_api_entity_t *s_note;

/* Action esphome.idf_demo_set_note: text. */
static void on_set_note(esphome_api_entity_t *action, const esphome_api_action_call_t *call, void *ctx)
{
    ESP_LOGI(TAG, "set_note(\"%s\")", call->args[0].s);
    esphome_api_text_publish(s_note, call->args[0].s);
}

/* Action esphome.idf_demo_get_status: returns data to the caller. */
static void on_get_status(esphome_api_entity_t *action, const esphome_api_action_call_t *call, void *ctx)
{
    char json[96];
    snprintf(json, sizeof(json), "{\"uptime\":%lld,\"free_heap\":%u,\"time\":%lld}",
             (long long)(esp_timer_get_time() / 1000000), (unsigned)heap_caps_get_free_size(MALLOC_CAP_DEFAULT),
             (long long)time(NULL));
    esphome_api_action_respond(action, true, NULL, json);
}

static esphome_api_entity_t *s_uptime;
static esphome_api_entity_t *s_heap;
static esphome_api_entity_t *s_client;

/*
 * A function of its own, so that the entity descriptions, which are sizeable
 * as locals, are off the main task's stack again while it does other work.
 */
static __attribute__((noinline)) bool start_api(void)
{
    esphome_api_init(&(esphome_api_config_t){
        .name = "idf-demo",
        .friendly_name = "IDF Demo",
        .manufacturer = "Espressif",
        .model = CONFIG_IDF_TARGET,
        .project_name = "example.idf_demo",
        .project_version = "0.2.0",
        .esphome_version = "IDF-API 2026.12.0",
        .encryption_key = CONFIG_EXAMPLE_API_ENCRYPTION_KEY[0] ? CONFIG_EXAMPLE_API_ENCRYPTION_KEY : NULL,
        .sync_clock = true,
        .on_clock = on_clock,
    });

    s_uptime = esphome_api_add_sensor(&(esphome_api_sensor_config_t){
        .entity = { .name = "Uptime", .device_class = "duration", .category = ESPHOME_API_CATEGORY_DIAGNOSTIC },
        .unit_of_measurement = "s",
        .state_class = ESPHOME_API_STATE_CLASS_TOTAL_INCREASING,
    });
    s_heap = esphome_api_add_sensor(&(esphome_api_sensor_config_t){
        .entity = { .name = "Free Heap", .icon = "mdi:memory", .category = ESPHOME_API_CATEGORY_DIAGNOSTIC },
        .unit_of_measurement = "kB",
        .accuracy_decimals = 1,
        .state_class = ESPHOME_API_STATE_CLASS_MEASUREMENT,
    });
    s_client = esphome_api_add_binary_sensor(&(esphome_api_entity_config_t){
        .name = "Second Client Connected",
        .device_class = "connectivity",
    });
    esphome_api_entity_t *relay = esphome_api_add_switch(&(esphome_api_switch_config_t){
        .entity = { .name = "Relay" },
        .on_command = on_relay_command,
    });

    esphome_api_entity_t *interval = esphome_api_add_number(&(esphome_api_number_config_t){
        .entity = { .name = "Report Interval", .icon = "mdi:timer", .category = ESPHOME_API_CATEGORY_CONFIG },
        .unit_of_measurement = "s",
        .min_value = 1,
        .max_value = 60,
        .step = 1,
        .mode = ESPHOME_API_NUMBER_MODE_BOX,
        .on_command = on_interval_command,
    });
    esphome_api_entity_t *reset_reason = esphome_api_add_text_sensor(&(esphome_api_entity_config_t){
        .name = "Reset Reason",
        .category = ESPHOME_API_CATEGORY_DIAGNOSTIC,
    });
    esphome_api_entity_t *light = esphome_api_add_light(&(esphome_api_light_config_t){
        .entity = { .name = "Demo Light" },
        .color_modes = { ESPHOME_API_COLOR_MODE_RGB },
        .on_command = on_light_command,
    });
    esphome_api_entity_t *cover = esphome_api_add_cover(&(esphome_api_cover_config_t){
        .entity = { .name = "Demo Cover", .device_class = "shade" },
        .supports_position = true,
        .on_command = on_cover_command,
    });
    esphome_api_entity_t *thermostat = esphome_api_add_climate(&(esphome_api_climate_config_t){
        .entity = { .name = "Demo Thermostat" },
        .modes = ESPHOME_API_BIT(ESPHOME_API_CLIMATE_MODE_OFF) | ESPHOME_API_BIT(ESPHOME_API_CLIMATE_MODE_HEAT),
        .presets = ESPHOME_API_BIT(ESPHOME_API_CLIMATE_PRESET_HOME) | ESPHOME_API_BIT(ESPHOME_API_CLIMATE_PRESET_AWAY),
        .supports_current_temperature = true,
        .supports_action = true,
        .min_temperature = 5.0f,
        .max_temperature = 30.0f,
        .temperature_step = 0.5f,
        .on_command = on_climate_command,
    });
    esphome_api_entity_t *fan = esphome_api_add_fan(&(esphome_api_fan_config_t){
        .entity = { .name = "Demo Fan" },
        .speed_count = 3,
        .supports_oscillation = true,
        .on_command = on_fan_command,
    });
    esphome_api_entity_t *lock = esphome_api_add_lock(&(esphome_api_lock_config_t){
        .entity = { .name = "Demo Lock" },
        .on_command = on_lock_command,
    });
    esphome_api_entity_t *note = esphome_api_add_text(&(esphome_api_text_config_t){
        .entity = { .name = "Note", .category = ESPHOME_API_CATEGORY_CONFIG },
        .max_length = 40,
        .on_command = on_note_command,
    });
    s_relay_event = esphome_api_add_event(&(esphome_api_event_config_t){
        .entity = { .name = "Relay Event" },
        .event_types = { "turned_on", "turned_off" },
    });
    esphome_api_add_button(&(esphome_api_button_config_t){
        .entity = { .name = "Restart", .device_class = "restart", .category = ESPHOME_API_CATEGORY_CONFIG },
        .on_press = on_restart,
    });
    esphome_api_add_button(&(esphome_api_button_config_t){
        .entity = { .name = "Add Sensor" },
        .on_press = on_add_sensor,
    });
    esphome_api_add_button(&(esphome_api_button_config_t){
        .entity = { .name = "Remove Sensor" },
        .on_press = on_remove_sensor,
    });
    esphome_api_add_action(&(esphome_api_action_config_t){
        .name = "set_note",
        .description = "Sets the Note text",
        .args = { { "text", ESPHOME_API_ARG_STRING } },
        .on_call = on_set_note,
    });
    esphome_api_add_action(&(esphome_api_action_config_t){
        .name = "get_status",
        .description = "Returns uptime, free heap and the device's clock",
        .response = ESPHOME_API_RESPONSE_ONLY,
        .on_call = on_get_status,
    });
    s_note = note;

    esphome_api_entity_t *sun = esphome_api_add_text_sensor(&(esphome_api_entity_config_t){
        .name = "Sun in Home Assistant",
        .icon = "mdi:weather-sunny",
    });
    esphome_api_homeassistant_subscribe("sun.sun", NULL, on_sun_state, sun);

    if (esphome_api_start() != 0) {
        ESP_LOGE(TAG, "esphome_api_start failed");
        return false;
    }
    esphome_api_switch_publish(relay, false);
    esphome_api_number_publish(interval, (float)s_interval_s);
    esphome_api_light_publish(light, &(esphome_api_light_state_t){ .brightness = 1.0f, .red = 1.0f, .green = 1.0f,
                                                                    .blue = 1.0f });
    esphome_api_cover_publish(cover, &(esphome_api_cover_state_t){ .position = 0.0f });
    esphome_api_climate_publish(thermostat, &(esphome_api_climate_state_t){ .current_temperature = 20.0f,
                                                                           .target_temperature = 21.0f });
    esphome_api_fan_publish(fan, &(esphome_api_fan_state_t){ .speed_level = 1 });
    esphome_api_lock_publish(lock, ESPHOME_API_LOCK_STATE_LOCKED);
    esphome_api_text_publish(note, "");
    esphome_api_text_sensor_publish(reset_reason, esp_reset_reason() == ESP_RST_POWERON ? "power on" :
                                                  esp_reset_reason() == ESP_RST_SW ? "software" : "other");
    return true;
}

void app_main(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        /* NVS left by other firmware, or in an older format. */
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    ESP_ERROR_CHECK(example_connect());

    if (!start_api()) {
        return;
    }
    for (;;) {
        esphome_api_sensor_publish(s_uptime, (float)(esp_timer_get_time() / 1000000));
        esphome_api_sensor_publish(s_heap, (float)heap_caps_get_free_size(MALLOC_CAP_DEFAULT) / 1024.0f);
        esphome_api_binary_sensor_publish(s_client, esphome_api_client_count() > 1);
        vTaskDelay(pdMS_TO_TICKS(s_interval_s * 1000));
    }
}
