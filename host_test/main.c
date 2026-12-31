/* Host build of the server with a few demo entities, for testing without hardware. */
#include <stdio.h>
#include <stdlib.h>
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
    if (!lamp || !plain_light || !blind || !mode) {
        return 1;
    }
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
    esphome_api_light_publish(lamp, &(esphome_api_light_state_t){ .on = true, .brightness = 0.5f, .red = 1.0f });
    for (int i = 0;; i++) {
        esphome_api_sensor_publish(temp, 20.0f + (float)(i % 50) * 0.1f);
        esphome_api_binary_sensor_publish(door, (i / 5) % 2);
        usleep(200000);
    }
}
