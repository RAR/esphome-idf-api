/*
 * esphome_api - a small, standalone server for the ESPHome native API.
 *
 * Lets a plain ESP-IDF project show up in Home Assistant through the ESPHome
 * integration, without using the ESPHome firmware framework.
 *
 * Typical use:
 *
 *   esphome_api_init(&(esphome_api_config_t){ .name = "my-device" });
 *   esphome_api_entity_t *t = esphome_api_add_sensor(&(esphome_api_sensor_config_t){
 *       .entity = { .name = "Temperature", .device_class = "temperature" },
 *       .unit_of_measurement = "°C", .accuracy_decimals = 1 });
 *   esphome_api_start();              // after the network is up
 *   esphome_api_sensor_publish(t, 21.4f);
 *
 * All publish functions are thread-safe and never block on the network.
 * Entities can also be added after esphome_api_start(); see below.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ESPHOME_API_DEFAULT_PORT 6053

typedef struct esphome_api_entity esphome_api_entity_t;

typedef enum {
    ESPHOME_API_CATEGORY_NONE = 0,
    ESPHOME_API_CATEGORY_CONFIG = 1,
    ESPHOME_API_CATEGORY_DIAGNOSTIC = 2,
} esphome_api_entity_category_t;

typedef enum {
    ESPHOME_API_STATE_CLASS_NONE = 0,
    ESPHOME_API_STATE_CLASS_MEASUREMENT = 1,
    ESPHOME_API_STATE_CLASS_TOTAL_INCREASING = 2,
    ESPHOME_API_STATE_CLASS_TOTAL = 3,
    ESPHOME_API_STATE_CLASS_MEASUREMENT_ANGLE = 4,
} esphome_api_state_class_t;

/** Device identity. Every string is copied; NULL means "not set". */
typedef struct {
    const char *name;            /**< Required. Hostname-style node name, at most 31 characters. */
    const char *friendly_name;   /**< Shown as the device name in Home Assistant. */
    const char *mac_address;     /**< "AA:BB:CC:DD:EE:FF". NULL uses the base MAC on ESP-IDF. */
    const char *manufacturer;
    const char *model;
    const char *project_name;    /**< "author.project"; Home Assistant shows project_version as firmware. */
    const char *project_version;
    const char *suggested_area;
    const char *esphome_version; /**< Version reported to Home Assistant. NULL uses a built-in default. */
    uint16_t port;               /**< 0 uses ESPHOME_API_DEFAULT_PORT. */
    /**
     * Base64 form of a 32-byte key, the same format as ESPHome's
     * `api: encryption: key:`. When set, only encrypted (Noise) connections
     * are accepted. NULL means plaintext only.
     */
    const char *encryption_key;
} esphome_api_config_t;

/** Fields shared by every entity type. Only name is required. */
typedef struct {
    const char *name;            /**< Unique per entity type, at most 120 characters. */
    const char *icon;            /**< For example "mdi:thermometer". */
    const char *device_class;    /**< A Home Assistant device class, for example "temperature". */
    esphome_api_entity_category_t category;
    bool disabled_by_default;
} esphome_api_entity_config_t;

typedef struct {
    esphome_api_entity_config_t entity;
    const char *unit_of_measurement;
    int8_t accuracy_decimals;
    esphome_api_state_class_t state_class;
} esphome_api_sensor_config_t;

/**
 * Called when Home Assistant asks a switch to change. It runs on the server
 * thread, so keep it short. The switch does not change state by itself: call
 * esphome_api_switch_publish() (from here or later) to report the new state.
 */
typedef void (*esphome_api_switch_cb_t)(esphome_api_entity_t *sw, bool state, void *ctx);

typedef struct {
    esphome_api_entity_config_t entity;
    bool assumed_state;
    esphome_api_switch_cb_t on_command;
    void *ctx;
} esphome_api_switch_config_t;

typedef enum {
    ESPHOME_API_NUMBER_MODE_AUTO = 0,
    ESPHOME_API_NUMBER_MODE_BOX = 1,
    ESPHOME_API_NUMBER_MODE_SLIDER = 2,
} esphome_api_number_mode_t;

/**
 * Called when Home Assistant sets a number. Runs on the server thread. As
 * with switches, report the accepted value with esphome_api_number_publish().
 */
typedef void (*esphome_api_number_cb_t)(esphome_api_entity_t *number, float value, void *ctx);

typedef struct {
    esphome_api_entity_config_t entity;
    const char *unit_of_measurement;
    float min_value;
    float max_value;
    float step;
    esphome_api_number_mode_t mode;
    esphome_api_number_cb_t on_command;
    void *ctx;
} esphome_api_number_config_t;

/** Called when Home Assistant presses a button. Runs on the server thread. */
typedef void (*esphome_api_button_cb_t)(esphome_api_entity_t *button, void *ctx);

typedef struct {
    esphome_api_entity_config_t entity;
    esphome_api_button_cb_t on_press;
    void *ctx;
} esphome_api_button_config_t;

/** Sets the device identity. Call once, before anything else. Returns 0 or -1. */
int esphome_api_init(const esphome_api_config_t *config);

/**
 * Entity registration. Call after esphome_api_init(), from any thread.
 * Returns NULL on failure (not initialised, table full, or a name that
 * clashes with another entity of the same type). Entities cannot be removed.
 *
 * The protocol has no way to announce a new entity to a connected client, so
 * adding one after esphome_api_start() makes the server ask its clients to
 * disconnect; they reconnect and read the new list. Additions made within
 * half a second of each other cause a single reconnect.
 */
esphome_api_entity_t *esphome_api_add_sensor(const esphome_api_sensor_config_t *config);
esphome_api_entity_t *esphome_api_add_binary_sensor(const esphome_api_entity_config_t *config);
esphome_api_entity_t *esphome_api_add_switch(const esphome_api_switch_config_t *config);
esphome_api_entity_t *esphome_api_add_number(const esphome_api_number_config_t *config);
esphome_api_entity_t *esphome_api_add_button(const esphome_api_button_config_t *config);
esphome_api_entity_t *esphome_api_add_text_sensor(const esphome_api_entity_config_t *config);

/**
 * Starts listening and, on ESP-IDF, advertises the device over mDNS. The
 * network stack must be initialised first. Returns 0 or -1.
 */
int esphome_api_start(void);

/**
 * State updates. Safe from any thread. Clients get the latest value; several
 * updates in quick succession may be merged into one. Until the first publish
 * an entity is reported as having no state ("unknown" in Home Assistant).
 */
void esphome_api_sensor_publish(esphome_api_entity_t *sensor, float value);
void esphome_api_binary_sensor_publish(esphome_api_entity_t *binary_sensor, bool state);
void esphome_api_switch_publish(esphome_api_entity_t *sw, bool state);
void esphome_api_number_publish(esphome_api_entity_t *number, float value);
/** The text is copied; anything beyond 255 bytes is cut off. */
void esphome_api_text_sensor_publish(esphome_api_entity_t *text_sensor, const char *text);

/** Number of clients that have completed the hello handshake. */
int esphome_api_client_count(void);

#ifdef __cplusplus
}
#endif
