/*
 * Exposes one entity of each supported type to Home Assistant.
 * Set the Wi-Fi credentials under "Example Connection Configuration" in
 * menuconfig, and optionally an encryption key under "ESPHome API example".
 */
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

static void on_relay_command(esphome_api_entity_t *sw, bool state, void *ctx)
{
    ESP_LOGI(TAG, "relay -> %s", state ? "ON" : "OFF");
    /* Drive the hardware here, then report the state it ended up in. */
    esphome_api_switch_publish(sw, state);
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

/* Entities can be added while clients are connected; they reconnect to see them. */
static void on_add_sensor(esphome_api_entity_t *button, void *ctx)
{
    static esphome_api_entity_t *extra;
    if (!extra) {
        extra = esphome_api_add_sensor(&(esphome_api_sensor_config_t){
            .entity = { .name = "Added Later", .icon = "mdi:plus" },
        });
    }
    esphome_api_sensor_publish(extra, (float)(esp_timer_get_time() / 1000000));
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

    esphome_api_init(&(esphome_api_config_t){
        .name = "idf-demo",
        .friendly_name = "IDF Demo",
        .manufacturer = "Espressif",
        .model = CONFIG_IDF_TARGET,
        .project_name = "example.idf_demo",
        .project_version = "0.2.0",
        .encryption_key = CONFIG_EXAMPLE_API_ENCRYPTION_KEY[0] ? CONFIG_EXAMPLE_API_ENCRYPTION_KEY : NULL,
    });

    esphome_api_entity_t *uptime = esphome_api_add_sensor(&(esphome_api_sensor_config_t){
        .entity = { .name = "Uptime", .device_class = "duration", .category = ESPHOME_API_CATEGORY_DIAGNOSTIC },
        .unit_of_measurement = "s",
        .state_class = ESPHOME_API_STATE_CLASS_TOTAL_INCREASING,
    });
    esphome_api_entity_t *heap = esphome_api_add_sensor(&(esphome_api_sensor_config_t){
        .entity = { .name = "Free Heap", .icon = "mdi:memory", .category = ESPHOME_API_CATEGORY_DIAGNOSTIC },
        .unit_of_measurement = "kB",
        .accuracy_decimals = 1,
        .state_class = ESPHOME_API_STATE_CLASS_MEASUREMENT,
    });
    esphome_api_entity_t *client = esphome_api_add_binary_sensor(&(esphome_api_entity_config_t){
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
    esphome_api_add_button(&(esphome_api_button_config_t){
        .entity = { .name = "Restart", .device_class = "restart", .category = ESPHOME_API_CATEGORY_CONFIG },
        .on_press = on_restart,
    });
    esphome_api_add_button(&(esphome_api_button_config_t){
        .entity = { .name = "Add Sensor" },
        .on_press = on_add_sensor,
    });

    if (esphome_api_start() != 0) {
        ESP_LOGE(TAG, "esphome_api_start failed");
        return;
    }
    esphome_api_switch_publish(relay, false);
    esphome_api_number_publish(interval, (float)s_interval_s);
    esphome_api_light_publish(light, &(esphome_api_light_state_t){ .brightness = 1.0f, .red = 1.0f, .green = 1.0f,
                                                                    .blue = 1.0f });
    esphome_api_cover_publish(cover, &(esphome_api_cover_state_t){ .position = 0.0f });
    esphome_api_text_sensor_publish(reset_reason, esp_reset_reason() == ESP_RST_POWERON ? "power on" :
                                                  esp_reset_reason() == ESP_RST_SW ? "software" : "other");

    for (;;) {
        esphome_api_sensor_publish(uptime, (float)(esp_timer_get_time() / 1000000));
        esphome_api_sensor_publish(heap, (float)heap_caps_get_free_size(MALLOC_CAP_DEFAULT) / 1024.0f);
        esphome_api_binary_sensor_publish(client, esphome_api_client_count() > 1);
        vTaskDelay(pdMS_TO_TICKS(s_interval_s * 1000));
    }
}
