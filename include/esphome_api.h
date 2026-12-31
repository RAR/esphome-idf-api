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
#include <stddef.h>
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

/**
 * Called with the time a client reported: seconds since 1970 UTC, and the
 * client's timezone as a POSIX TZ string ("" when it did not send one). Runs
 * on the server thread.
 */
typedef void (*esphome_api_clock_cb_t)(uint32_t epoch_seconds, const char *timezone, void *ctx);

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
    /**
     * Time from the clients (Home Assistant answers with its own clock). With
     * either field set, each client is asked for the time when it connects and
     * then every ESPHOME_API_TIME_SYNC_INTERVAL seconds.
     *
     * sync_clock sets the system clock, and the TZ environment variable when
     * the client sent a timezone, so localtime() gives the time of the Home
     * Assistant installation. Leave it off and use on_clock when the firmware
     * manages its own timezone. Host builds never touch the system clock.
     */
    bool sync_clock;
    esphome_api_clock_cb_t on_clock; /**< Optional. Called after the clock is set, when sync_clock is on. */
    void *clock_ctx;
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

/** Values match ESPHome's ColorMode. Channels are 0..1; colour temperature is in mireds. */
typedef enum {
    ESPHOME_API_COLOR_MODE_ON_OFF = 1,
    ESPHOME_API_COLOR_MODE_BRIGHTNESS = 3,
    ESPHOME_API_COLOR_MODE_WHITE = 7,
    ESPHOME_API_COLOR_MODE_COLOR_TEMPERATURE = 11,
    ESPHOME_API_COLOR_MODE_COLD_WARM_WHITE = 19,
    ESPHOME_API_COLOR_MODE_RGB = 35,
    ESPHOME_API_COLOR_MODE_RGB_WHITE = 39,
    ESPHOME_API_COLOR_MODE_RGB_COLOR_TEMPERATURE = 47,
    ESPHOME_API_COLOR_MODE_RGB_COLD_WARM_WHITE = 51,
} esphome_api_color_mode_t;

#define ESPHOME_API_LIGHT_MAX_COLOR_MODES 4
#define ESPHOME_API_LIGHT_MAX_EFFECTS 8
#define ESPHOME_API_LIGHT_EFFECT_LEN 32

typedef struct {
    bool on;
    float brightness;
    esphome_api_color_mode_t color_mode; /**< 0 means the light's first supported mode. */
    float color_brightness;
    float red, green, blue;
    float white;
    float color_temperature;
    float cold_white, warm_white;
    const char *effect; /**< NULL or "" for none. Copied when published. */
} esphome_api_light_state_t;

/**
 * What Home Assistant asked a light to do. Only the parts whose has_ flag is
 * set were requested; leave everything else as it is.
 */
typedef struct {
    bool has_on, on;
    bool has_brightness;
    float brightness;
    bool has_color_mode;
    esphome_api_color_mode_t color_mode;
    bool has_color_brightness;
    float color_brightness;
    bool has_rgb;
    float red, green, blue;
    bool has_white;
    float white;
    bool has_color_temperature;
    float color_temperature;
    bool has_cold_white;
    float cold_white;
    bool has_warm_white;
    float warm_white;
    bool has_transition;
    uint32_t transition_ms;
    bool has_flash;
    uint32_t flash_ms;
    bool has_effect;
    char effect[ESPHOME_API_LIGHT_EFFECT_LEN]; /**< "None" stops the running effect. */
} esphome_api_light_command_t;

/** Runs on the server thread. Report the result with esphome_api_light_publish(). */
typedef void (*esphome_api_light_cb_t)(esphome_api_entity_t *light, const esphome_api_light_command_t *command,
                                       void *ctx);

typedef struct {
    esphome_api_entity_config_t entity; /**< device_class is not used for lights. */
    /** Supported modes; unused slots stay 0. None listed means on/off only. */
    esphome_api_color_mode_t color_modes[ESPHOME_API_LIGHT_MAX_COLOR_MODES];
    float min_mireds;
    float max_mireds;
    /** Effect names; unused slots stay NULL. */
    const char *effects[ESPHOME_API_LIGHT_MAX_EFFECTS];
    esphome_api_light_cb_t on_command;
    void *ctx;
} esphome_api_light_config_t;

typedef enum {
    ESPHOME_API_COVER_IDLE = 0,
    ESPHOME_API_COVER_OPENING = 1,
    ESPHOME_API_COVER_CLOSING = 2,
} esphome_api_cover_operation_t;

typedef struct {
    float position; /**< 1.0 is fully open, 0.0 fully closed. */
    float tilt;     /**< Same convention; only used when the cover supports tilt. */
    esphome_api_cover_operation_t operation;
} esphome_api_cover_state_t;

/** Open is position 1.0 and close is position 0.0, whether or not positions are supported. */
typedef struct {
    bool has_position;
    float position;
    bool has_tilt;
    float tilt;
    bool stop;
} esphome_api_cover_command_t;

/** Runs on the server thread. Report progress with esphome_api_cover_publish(). */
typedef void (*esphome_api_cover_cb_t)(esphome_api_entity_t *cover, const esphome_api_cover_command_t *command,
                                       void *ctx);

typedef struct {
    esphome_api_entity_config_t entity;
    bool assumed_state;
    bool supports_position; /**< Can go to positions between open and closed. */
    bool supports_tilt;
    bool supports_stop;
    esphome_api_cover_cb_t on_command;
    void *ctx;
} esphome_api_cover_config_t;

#define ESPHOME_API_SELECT_MAX_OPTIONS 16

/**
 * Called when Home Assistant picks an option; option is one of the configured
 * names. Runs on the server thread. Report it with esphome_api_select_publish().
 */
typedef void (*esphome_api_select_cb_t)(esphome_api_entity_t *select, const char *option, void *ctx);

typedef struct {
    esphome_api_entity_config_t entity; /**< device_class is not used for selects. */
    /** Option names, copied; unused slots stay NULL. */
    const char *options[ESPHOME_API_SELECT_MAX_OPTIONS];
    esphome_api_select_cb_t on_command;
    void *ctx;
} esphome_api_select_config_t;

/** Builds a bit mask from enum values, for example ESPHOME_API_BIT(ESPHOME_API_CLIMATE_MODE_HEAT). */
#define ESPHOME_API_BIT(value) (1u << (value))

/** Values of the climate enums match ESPHome's. */
typedef enum {
    ESPHOME_API_CLIMATE_MODE_OFF = 0,
    ESPHOME_API_CLIMATE_MODE_HEAT_COOL = 1,
    ESPHOME_API_CLIMATE_MODE_COOL = 2,
    ESPHOME_API_CLIMATE_MODE_HEAT = 3,
    ESPHOME_API_CLIMATE_MODE_FAN_ONLY = 4,
    ESPHOME_API_CLIMATE_MODE_DRY = 5,
    ESPHOME_API_CLIMATE_MODE_AUTO = 6,
} esphome_api_climate_mode_t;

typedef enum {
    ESPHOME_API_CLIMATE_FAN_ON = 0,
    ESPHOME_API_CLIMATE_FAN_OFF = 1,
    ESPHOME_API_CLIMATE_FAN_AUTO = 2,
    ESPHOME_API_CLIMATE_FAN_LOW = 3,
    ESPHOME_API_CLIMATE_FAN_MEDIUM = 4,
    ESPHOME_API_CLIMATE_FAN_HIGH = 5,
    ESPHOME_API_CLIMATE_FAN_MIDDLE = 6,
    ESPHOME_API_CLIMATE_FAN_FOCUS = 7,
    ESPHOME_API_CLIMATE_FAN_DIFFUSE = 8,
    ESPHOME_API_CLIMATE_FAN_QUIET = 9,
} esphome_api_climate_fan_mode_t;

typedef enum {
    ESPHOME_API_CLIMATE_SWING_OFF = 0,
    ESPHOME_API_CLIMATE_SWING_BOTH = 1,
    ESPHOME_API_CLIMATE_SWING_VERTICAL = 2,
    ESPHOME_API_CLIMATE_SWING_HORIZONTAL = 3,
} esphome_api_climate_swing_mode_t;

/** What the device is doing right now, as opposed to the mode it is set to. */
typedef enum {
    ESPHOME_API_CLIMATE_ACTION_OFF = 0,
    ESPHOME_API_CLIMATE_ACTION_COOLING = 2,
    ESPHOME_API_CLIMATE_ACTION_HEATING = 3,
    ESPHOME_API_CLIMATE_ACTION_IDLE = 4,
    ESPHOME_API_CLIMATE_ACTION_DRYING = 5,
    ESPHOME_API_CLIMATE_ACTION_FAN = 6,
    ESPHOME_API_CLIMATE_ACTION_DEFROSTING = 7,
} esphome_api_climate_action_t;

typedef enum {
    ESPHOME_API_CLIMATE_PRESET_NONE = 0,
    ESPHOME_API_CLIMATE_PRESET_HOME = 1,
    ESPHOME_API_CLIMATE_PRESET_AWAY = 2,
    ESPHOME_API_CLIMATE_PRESET_BOOST = 3,
    ESPHOME_API_CLIMATE_PRESET_COMFORT = 4,
    ESPHOME_API_CLIMATE_PRESET_ECO = 5,
    ESPHOME_API_CLIMATE_PRESET_SLEEP = 6,
    ESPHOME_API_CLIMATE_PRESET_ACTIVITY = 7,
} esphome_api_climate_preset_t;

/** Which target temperatures a climate device takes. */
typedef enum {
    ESPHOME_API_CLIMATE_TARGET_SINGLE = 0,           /**< target_temperature */
    ESPHOME_API_CLIMATE_TARGET_RANGE = 1,            /**< target_temperature_low and _high */
    ESPHOME_API_CLIMATE_TARGET_SINGLE_AND_RANGE = 2, /**< either, depending on the mode */
} esphome_api_climate_target_t;

#define ESPHOME_API_CLIMATE_MAX_CUSTOM 8
#define ESPHOME_API_CLIMATE_NAME_LEN 32

/** Temperatures are in °C. Parts the device does not support are ignored. */
typedef struct {
    esphome_api_climate_mode_t mode;
    esphome_api_climate_action_t action;
    float current_temperature;
    float target_temperature;
    float target_temperature_low;
    float target_temperature_high;
    esphome_api_climate_fan_mode_t fan_mode;
    const char *custom_fan_mode; /**< When set, shown instead of fan_mode. Copied when published. */
    esphome_api_climate_swing_mode_t swing_mode;
    esphome_api_climate_preset_t preset;
    const char *custom_preset; /**< When set, shown instead of preset. Copied when published. */
    float current_humidity;
    float target_humidity;
} esphome_api_climate_state_t;

/** Only the parts whose has_ flag is set were requested. */
typedef struct {
    bool has_mode;
    esphome_api_climate_mode_t mode;
    bool has_target_temperature;
    float target_temperature;
    bool has_target_temperature_low;
    float target_temperature_low;
    bool has_target_temperature_high;
    float target_temperature_high;
    bool has_fan_mode;
    esphome_api_climate_fan_mode_t fan_mode;
    bool has_custom_fan_mode;
    char custom_fan_mode[ESPHOME_API_CLIMATE_NAME_LEN];
    bool has_swing_mode;
    esphome_api_climate_swing_mode_t swing_mode;
    bool has_preset;
    esphome_api_climate_preset_t preset;
    bool has_custom_preset;
    char custom_preset[ESPHOME_API_CLIMATE_NAME_LEN];
    bool has_target_humidity;
    float target_humidity;
} esphome_api_climate_command_t;

/** Runs on the server thread. Report the result with esphome_api_climate_publish(). */
typedef void (*esphome_api_climate_cb_t)(esphome_api_entity_t *climate, const esphome_api_climate_command_t *command,
                                         void *ctx);

typedef struct {
    esphome_api_entity_config_t entity; /**< device_class is not used for climate devices. */
    uint32_t modes;       /**< Mask of ESPHOME_API_BIT(esphome_api_climate_mode_t). */
    uint32_t fan_modes;   /**< Mask of ESPHOME_API_BIT(esphome_api_climate_fan_mode_t), 0 for none. */
    uint32_t swing_modes; /**< Mask of ESPHOME_API_BIT(esphome_api_climate_swing_mode_t), 0 for none. */
    uint32_t presets;     /**< Mask of ESPHOME_API_BIT(esphome_api_climate_preset_t), 0 for none. */
    /** Extra fan modes and presets by name, under 32 bytes each; unused slots stay NULL. */
    const char *custom_fan_modes[ESPHOME_API_CLIMATE_MAX_CUSTOM];
    const char *custom_presets[ESPHOME_API_CLIMATE_MAX_CUSTOM];
    esphome_api_climate_target_t target;
    bool supports_current_temperature;
    bool supports_current_humidity;
    bool supports_target_humidity;
    bool supports_action;
    float min_temperature;
    float max_temperature;
    float temperature_step;         /**< Step of the target temperature, for example 0.5. */
    float current_temperature_step; /**< Resolution of the current temperature; 0 uses temperature_step. */
    float min_humidity;
    float max_humidity;
    esphome_api_climate_cb_t on_command;
    void *ctx;
} esphome_api_climate_config_t;

#define ESPHOME_API_FAN_MAX_PRESETS 8
#define ESPHOME_API_FAN_PRESET_LEN 32

typedef struct {
    bool on;
    bool oscillating;
    bool reverse;
    int speed_level;         /**< 1..speed_count */
    const char *preset_mode; /**< NULL or "" for none. Copied when published. */
} esphome_api_fan_state_t;

/** Only the parts whose has_ flag is set were requested. */
typedef struct {
    bool has_on, on;
    bool has_oscillating, oscillating;
    bool has_reverse, reverse;
    bool has_speed_level;
    int speed_level;
    bool has_preset_mode;
    char preset_mode[ESPHOME_API_FAN_PRESET_LEN];
} esphome_api_fan_command_t;

/** Runs on the server thread. Report the result with esphome_api_fan_publish(). */
typedef void (*esphome_api_fan_cb_t)(esphome_api_entity_t *fan, const esphome_api_fan_command_t *command, void *ctx);

typedef struct {
    esphome_api_entity_config_t entity; /**< device_class is not used for fans. */
    int speed_count; /**< Number of speed levels; 0 for a fan that is only on or off. */
    bool supports_oscillation;
    bool supports_direction;
    /** Preset names, under 32 bytes each; unused slots stay NULL. */
    const char *preset_modes[ESPHOME_API_FAN_MAX_PRESETS];
    esphome_api_fan_cb_t on_command;
    void *ctx;
} esphome_api_fan_config_t;

/** Values match ESPHome's LockState. */
typedef enum {
    ESPHOME_API_LOCK_STATE_NONE = 0,
    ESPHOME_API_LOCK_STATE_LOCKED = 1,
    ESPHOME_API_LOCK_STATE_UNLOCKED = 2,
    ESPHOME_API_LOCK_STATE_JAMMED = 3,
    ESPHOME_API_LOCK_STATE_LOCKING = 4,
    ESPHOME_API_LOCK_STATE_UNLOCKING = 5,
    ESPHOME_API_LOCK_STATE_OPENING = 6,
    ESPHOME_API_LOCK_STATE_OPEN = 7,
} esphome_api_lock_state_t;

typedef enum {
    ESPHOME_API_LOCK_UNLOCK = 0,
    ESPHOME_API_LOCK_LOCK = 1,
    ESPHOME_API_LOCK_OPEN = 2, /**< Unlatch; only sent when supports_open is set. */
} esphome_api_lock_command_t;

/**
 * Runs on the server thread. code is NULL unless the client sent one; checking
 * it is up to the application. Report the result with esphome_api_lock_publish().
 */
typedef void (*esphome_api_lock_cb_t)(esphome_api_entity_t *lock, esphome_api_lock_command_t command,
                                      const char *code, void *ctx);

typedef struct {
    esphome_api_entity_config_t entity; /**< device_class is not used for locks. */
    bool assumed_state;
    bool supports_open;
    bool requires_code;
    const char *code_format; /**< Regular expression the code must match, or NULL. */
    esphome_api_lock_cb_t on_command;
    void *ctx;
} esphome_api_lock_config_t;

/** A valve works like a cover without tilt: position 1.0 is fully open. */
typedef struct {
    float position;
    esphome_api_cover_operation_t operation;
} esphome_api_valve_state_t;

typedef struct {
    bool has_position;
    float position;
    bool stop;
} esphome_api_valve_command_t;

/** Runs on the server thread. Report progress with esphome_api_valve_publish(). */
typedef void (*esphome_api_valve_cb_t)(esphome_api_entity_t *valve, const esphome_api_valve_command_t *command,
                                       void *ctx);

typedef struct {
    esphome_api_entity_config_t entity;
    bool assumed_state;
    bool supports_position;
    bool supports_stop;
    esphome_api_valve_cb_t on_command;
    void *ctx;
} esphome_api_valve_config_t;

typedef enum {
    ESPHOME_API_TEXT_MODE_TEXT = 0,
    ESPHOME_API_TEXT_MODE_PASSWORD = 1,
} esphome_api_text_mode_t;

/**
 * Called when Home Assistant sets a text entity. Values outside the configured
 * length limits are dropped before this is called. Runs on the server thread.
 * Report the accepted value with esphome_api_text_publish().
 */
typedef void (*esphome_api_text_cb_t)(esphome_api_entity_t *text, const char *value, void *ctx);

/** An editable text field, as opposed to the read-only text sensor. */
typedef struct {
    esphome_api_entity_config_t entity; /**< device_class is not used for texts. */
    uint8_t min_length;  /**< In characters. */
    uint8_t max_length;  /**< In characters; 0 means 255. */
    const char *pattern; /**< Regular expression Home Assistant checks input against, or NULL. */
    esphome_api_text_mode_t mode;
    esphome_api_text_cb_t on_command;
    void *ctx;
} esphome_api_text_config_t;

#define ESPHOME_API_EVENT_MAX_TYPES 16

/** A stateless event such as a button's "single_click"; see esphome_api_event_fire(). */
typedef struct {
    esphome_api_entity_config_t entity;
    /** Event type names, copied; unused slots stay NULL. At least one is needed. */
    const char *event_types[ESPHOME_API_EVENT_MAX_TYPES];
} esphome_api_event_config_t;

/** Values match ESPHome's AlarmControlPanelState. */
typedef enum {
    ESPHOME_API_ALARM_STATE_DISARMED = 0,
    ESPHOME_API_ALARM_STATE_ARMED_HOME = 1,
    ESPHOME_API_ALARM_STATE_ARMED_AWAY = 2,
    ESPHOME_API_ALARM_STATE_ARMED_NIGHT = 3,
    ESPHOME_API_ALARM_STATE_ARMED_VACATION = 4,
    ESPHOME_API_ALARM_STATE_ARMED_CUSTOM_BYPASS = 5,
    ESPHOME_API_ALARM_STATE_PENDING = 6,
    ESPHOME_API_ALARM_STATE_ARMING = 7,
    ESPHOME_API_ALARM_STATE_DISARMING = 8,
    ESPHOME_API_ALARM_STATE_TRIGGERED = 9,
} esphome_api_alarm_state_t;

typedef enum {
    ESPHOME_API_ALARM_DISARM = 0,
    ESPHOME_API_ALARM_ARM_AWAY = 1,
    ESPHOME_API_ALARM_ARM_HOME = 2,
    ESPHOME_API_ALARM_ARM_NIGHT = 3,
    ESPHOME_API_ALARM_ARM_VACATION = 4,
    ESPHOME_API_ALARM_ARM_CUSTOM_BYPASS = 5,
    ESPHOME_API_ALARM_TRIGGER = 6,
} esphome_api_alarm_command_t;

/** What an alarm control panel can do besides disarming; combine with |. */
typedef enum {
    ESPHOME_API_ALARM_FEATURE_ARM_HOME = 1 << 0,
    ESPHOME_API_ALARM_FEATURE_ARM_AWAY = 1 << 1,
    ESPHOME_API_ALARM_FEATURE_ARM_NIGHT = 1 << 2,
    ESPHOME_API_ALARM_FEATURE_TRIGGER = 1 << 3,
    ESPHOME_API_ALARM_FEATURE_ARM_CUSTOM_BYPASS = 1 << 4,
    ESPHOME_API_ALARM_FEATURE_ARM_VACATION = 1 << 5,
} esphome_api_alarm_feature_t;

/**
 * Runs on the server thread. code is NULL unless the client sent one; checking
 * it is up to the application. Commands the panel does not list in features
 * are dropped. Report the result with esphome_api_alarm_publish().
 */
typedef void (*esphome_api_alarm_cb_t)(esphome_api_entity_t *alarm, esphome_api_alarm_command_t command,
                                       const char *code, void *ctx);

typedef struct {
    esphome_api_entity_config_t entity; /**< device_class is not used for alarm panels. */
    uint32_t features;                  /**< Mask of esphome_api_alarm_feature_t. */
    bool requires_code;                 /**< Home Assistant asks for a code to disarm. */
    bool requires_code_to_arm;
    esphome_api_alarm_cb_t on_command;
    void *ctx;
} esphome_api_alarm_config_t;

/** Runs on the server thread. Report the accepted value with esphome_api_date_publish(). */
typedef void (*esphome_api_date_cb_t)(esphome_api_entity_t *date, uint16_t year, uint8_t month, uint8_t day,
                                      void *ctx);
/** Runs on the server thread. Report the accepted value with esphome_api_time_publish(). */
typedef void (*esphome_api_time_cb_t)(esphome_api_entity_t *time, uint8_t hour, uint8_t minute, uint8_t second,
                                      void *ctx);
/** Runs on the server thread. Report the accepted value with esphome_api_datetime_publish(). */
typedef void (*esphome_api_datetime_cb_t)(esphome_api_entity_t *datetime, uint32_t epoch_seconds, void *ctx);

/** A date the user can set, with no time zone attached. Out-of-range commands are dropped. */
typedef struct {
    esphome_api_entity_config_t entity; /**< device_class is not used. */
    esphome_api_date_cb_t on_command;
    void *ctx;
} esphome_api_date_config_t;

/** A time of day the user can set. */
typedef struct {
    esphome_api_entity_config_t entity; /**< device_class is not used. */
    esphome_api_time_cb_t on_command;
    void *ctx;
} esphome_api_time_config_t;

/** A point in time the user can set, in seconds since 1970 UTC. */
typedef struct {
    esphome_api_entity_config_t entity; /**< device_class is not used. */
    esphome_api_datetime_cb_t on_command;
    void *ctx;
} esphome_api_datetime_config_t;

#define ESPHOME_API_SIREN_MAX_TONES 16
#define ESPHOME_API_SIREN_TONE_LEN 32

/** Only the parts whose has_ flag is set were requested. */
typedef struct {
    bool has_on, on;
    bool has_tone;
    char tone[ESPHOME_API_SIREN_TONE_LEN];
    bool has_duration;
    uint32_t duration_s;
    bool has_volume;
    float volume; /**< 0..1 */
} esphome_api_siren_command_t;

/** Runs on the server thread. Report the result with esphome_api_siren_publish(). */
typedef void (*esphome_api_siren_cb_t)(esphome_api_entity_t *siren, const esphome_api_siren_command_t *command,
                                       void *ctx);

typedef struct {
    esphome_api_entity_config_t entity; /**< device_class is not used for sirens. */
    /** Tone names, under 32 bytes each; unused slots stay NULL. */
    const char *tones[ESPHOME_API_SIREN_MAX_TONES];
    bool supports_duration;
    bool supports_volume;
    esphome_api_siren_cb_t on_command;
    void *ctx;
} esphome_api_siren_config_t;

typedef enum {
    ESPHOME_API_UPDATE_INSTALL = 1,
    ESPHOME_API_UPDATE_CHECK = 2,
} esphome_api_update_command_t;

/**
 * Strings are copied when published and cut to 31 bytes (versions), 63
 * (title), 255 (summary) and 127 (URL). NULL means empty. Home Assistant
 * offers the update when latest_version differs from current_version.
 */
typedef struct {
    const char *current_version;
    const char *latest_version;
    const char *title;
    const char *release_summary;
    const char *release_url;
    bool in_progress;
    bool has_progress;
    float progress; /**< 0..100, used when has_progress is set */
} esphome_api_update_state_t;

/** Runs on the server thread. Report progress and the outcome with esphome_api_update_publish(). */
typedef void (*esphome_api_update_cb_t)(esphome_api_entity_t *update, esphome_api_update_command_t command,
                                        void *ctx);

/** A firmware (or other) update Home Assistant can show and start. */
typedef struct {
    esphome_api_entity_config_t entity; /**< device_class is usually "firmware". */
    esphome_api_update_cb_t on_command;
    void *ctx;
} esphome_api_update_config_t;

/** Values match ESPHome's WaterHeaterMode. */
typedef enum {
    ESPHOME_API_WATER_HEATER_MODE_OFF = 0,
    ESPHOME_API_WATER_HEATER_MODE_ECO = 1,
    ESPHOME_API_WATER_HEATER_MODE_ELECTRIC = 2,
    ESPHOME_API_WATER_HEATER_MODE_PERFORMANCE = 3,
    ESPHOME_API_WATER_HEATER_MODE_HIGH_DEMAND = 4,
    ESPHOME_API_WATER_HEATER_MODE_HEAT_PUMP = 5,
    ESPHOME_API_WATER_HEATER_MODE_GAS = 6,
} esphome_api_water_heater_mode_t;

/** Temperatures are in °C. Parts the device does not support are ignored. */
typedef struct {
    esphome_api_water_heater_mode_t mode;
    float current_temperature;
    float target_temperature;
    float target_temperature_low;
    float target_temperature_high;
    bool away;
    bool on;
} esphome_api_water_heater_state_t;

/** Only the parts whose has_ flag is set were requested. */
typedef struct {
    bool has_mode;
    esphome_api_water_heater_mode_t mode;
    bool has_target_temperature;
    float target_temperature;
    bool has_target_temperature_low;
    float target_temperature_low;
    bool has_target_temperature_high;
    float target_temperature_high;
    bool has_away, away;
    bool has_on, on;
} esphome_api_water_heater_command_t;

/** Runs on the server thread. Report the result with esphome_api_water_heater_publish(). */
typedef void (*esphome_api_water_heater_cb_t)(esphome_api_entity_t *water_heater,
                                              const esphome_api_water_heater_command_t *command, void *ctx);

/** Needs Home Assistant 2026.2 or later. */
typedef struct {
    esphome_api_entity_config_t entity; /**< device_class is not used for water heaters. */
    uint32_t modes; /**< Mask of ESPHOME_API_BIT(esphome_api_water_heater_mode_t), 0 for none. */
    bool supports_current_temperature;
    bool supports_two_point_target_temperature; /**< Low and high targets instead of one. */
    bool supports_away;
    bool supports_on_off;
    float min_temperature;
    float max_temperature;
    float temperature_step;
    esphome_api_water_heater_cb_t on_command;
    void *ctx;
} esphome_api_water_heater_config_t;

/** Values match ESPHome's MediaPlayerState. */
typedef enum {
    ESPHOME_API_MEDIA_STATE_NONE = 0,
    ESPHOME_API_MEDIA_STATE_IDLE = 1,
    ESPHOME_API_MEDIA_STATE_PLAYING = 2,
    ESPHOME_API_MEDIA_STATE_PAUSED = 3,
    ESPHOME_API_MEDIA_STATE_ANNOUNCING = 4,
    ESPHOME_API_MEDIA_STATE_OFF = 5,
    ESPHOME_API_MEDIA_STATE_ON = 6,
} esphome_api_media_state_t;

/** Values match ESPHome's MediaPlayerCommand. */
typedef enum {
    ESPHOME_API_MEDIA_PLAY = 0,
    ESPHOME_API_MEDIA_PAUSE = 1,
    ESPHOME_API_MEDIA_STOP = 2,
    ESPHOME_API_MEDIA_MUTE = 3,
    ESPHOME_API_MEDIA_UNMUTE = 4,
    ESPHOME_API_MEDIA_TOGGLE = 5,
    ESPHOME_API_MEDIA_VOLUME_UP = 6,
    ESPHOME_API_MEDIA_VOLUME_DOWN = 7,
    ESPHOME_API_MEDIA_ENQUEUE = 8,
    ESPHOME_API_MEDIA_REPEAT_ONE = 9,
    ESPHOME_API_MEDIA_REPEAT_OFF = 10,
    ESPHOME_API_MEDIA_CLEAR_PLAYLIST = 11,
    ESPHOME_API_MEDIA_TURN_ON = 12,
    ESPHOME_API_MEDIA_TURN_OFF = 13,
} esphome_api_media_command_t;

/** What a media player can do; combine with |. Values match Home Assistant's. */
typedef enum {
    ESPHOME_API_MEDIA_FEATURE_PAUSE = 1 << 0,
    ESPHOME_API_MEDIA_FEATURE_VOLUME_SET = 1 << 2,
    ESPHOME_API_MEDIA_FEATURE_VOLUME_MUTE = 1 << 3,
    ESPHOME_API_MEDIA_FEATURE_TURN_ON = 1 << 7,
    ESPHOME_API_MEDIA_FEATURE_TURN_OFF = 1 << 8,
    ESPHOME_API_MEDIA_FEATURE_PLAY_MEDIA = 1 << 9,
    ESPHOME_API_MEDIA_FEATURE_VOLUME_STEP = 1 << 10,
    ESPHOME_API_MEDIA_FEATURE_STOP = 1 << 12,
    ESPHOME_API_MEDIA_FEATURE_CLEAR_PLAYLIST = 1 << 13,
    ESPHOME_API_MEDIA_FEATURE_PLAY = 1 << 14,
    ESPHOME_API_MEDIA_FEATURE_BROWSE_MEDIA = 1 << 17,
    ESPHOME_API_MEDIA_FEATURE_REPEAT_SET = 1 << 18,
    ESPHOME_API_MEDIA_FEATURE_MEDIA_ANNOUNCE = 1 << 20,
    ESPHOME_API_MEDIA_FEATURE_MEDIA_ENQUEUE = 1 << 21,
} esphome_api_media_feature_t;

#define ESPHOME_API_MEDIA_MAX_FORMATS 4

/**
 * An audio format the player can decode. When any are listed, Home Assistant
 * converts media to one of them before handing over the URL.
 */
typedef struct {
    const char *format;    /**< "flac", "wav", "mp3"...; NULL ends the list. Under 16 bytes. */
    uint32_t sample_rate;  /**< In Hz. */
    uint8_t num_channels;
    uint8_t sample_bytes;  /**< Bytes per sample, for example 2 for 16-bit. */
    bool for_announcements; /**< Used for announcements instead of ordinary media. */
} esphome_api_media_format_t;

typedef struct {
    esphome_api_media_state_t state;
    float volume; /**< 0..1 */
    bool muted;
} esphome_api_media_player_state_t;

/** Only the parts whose has_ flag is set were requested. */
typedef struct {
    bool has_command;
    esphome_api_media_command_t command;
    bool has_volume;
    float volume;
    bool has_media_url;
    const char *media_url; /**< What to play; valid only during the callback. */
    bool announcement;     /**< Play media_url over whatever is playing, then resume. */
} esphome_api_media_player_command_t;

/**
 * Runs on the server thread. Fetching and playing the media is the
 * application's job. Report changes with esphome_api_media_player_publish().
 */
typedef void (*esphome_api_media_player_cb_t)(esphome_api_entity_t *media_player,
                                              const esphome_api_media_player_command_t *command, void *ctx);

typedef struct {
    esphome_api_entity_config_t entity; /**< device_class is not used for media players. */
    uint32_t features; /**< Mask of esphome_api_media_feature_t. */
    esphome_api_media_format_t formats[ESPHOME_API_MEDIA_MAX_FORMATS];
    esphome_api_media_player_cb_t on_command;
    void *ctx;
} esphome_api_media_player_config_t;

/**
 * Called when a client wants a picture from the device's cameras: one image,
 * or (stream) images for the next five seconds; clients repeat the request to
 * keep a stream going. Runs on the server thread, so only start the capture
 * here; hand the result to esphome_api_camera_publish() from any thread.
 */
typedef void (*esphome_api_camera_cb_t)(esphome_api_entity_t *camera, bool stream, void *ctx);

typedef struct {
    esphome_api_entity_config_t entity; /**< device_class is not used for cameras. */
    esphome_api_camera_cb_t on_request; /**< Optional; esphome_api_camera_wanted() can be polled instead. */
    void *ctx;
} esphome_api_camera_config_t;

#define ESPHOME_API_ACTION_MAX_ARGS 8

/** Argument types of an action. */
typedef enum {
    ESPHOME_API_ARG_BOOL = 0,
    ESPHOME_API_ARG_INT = 1,
    ESPHOME_API_ARG_FLOAT = 2,
    ESPHOME_API_ARG_STRING = 3,
    ESPHOME_API_ARG_BOOL_ARRAY = 4,
    ESPHOME_API_ARG_INT_ARRAY = 5,
    ESPHOME_API_ARG_FLOAT_ARRAY = 6,
    ESPHOME_API_ARG_STRING_ARRAY = 7,
} esphome_api_arg_type_t;

typedef struct {
    const char *name; /**< As Home Assistant shows it: lower case, digits and underscores. At most 47 bytes. */
    esphome_api_arg_type_t type;
} esphome_api_action_arg_t;

/** One argument of a call. Only the fields of its type are set. */
typedef struct {
    esphome_api_arg_type_t type;
    bool b;        /**< ESPHOME_API_ARG_BOOL */
    int32_t i;     /**< ESPHOME_API_ARG_INT */
    float f;       /**< ESPHOME_API_ARG_FLOAT */
    const char *s; /**< ESPHOME_API_ARG_STRING; never NULL for that type */
    size_t count;  /**< Number of elements, for the array types. */
    const bool *bools;
    const int32_t *ints;
    const float *floats;
    const char *const *strings;
} esphome_api_action_value_t;

/** What the caller gets back from an action. */
typedef enum {
    ESPHOME_API_RESPONSE_NONE = 0,     /**< Nothing; the caller does not wait. */
    ESPHOME_API_RESPONSE_OPTIONAL = 1, /**< Data when the caller asks for it. */
    ESPHOME_API_RESPONSE_ONLY = 2,     /**< Always data. */
    ESPHOME_API_RESPONSE_STATUS = 100, /**< Success or an error message, no data. */
} esphome_api_action_response_t;

/** A call of an action. Everything in it is valid only during the callback. */
typedef struct {
    const esphome_api_action_value_t *args; /**< In the order the action declared them. */
    size_t arg_count;
    bool wants_response; /**< The caller asked for response data. */
} esphome_api_action_call_t;

/**
 * Called on the server thread when a client runs the action. For an action
 * with a response, call esphome_api_action_respond() before returning; when
 * the callback does not, the caller is told the action succeeded.
 */
typedef void (*esphome_api_action_cb_t)(esphome_api_entity_t *action, const esphome_api_action_call_t *call,
                                        void *ctx);

/**
 * An action that Home Assistant can call, where it appears as
 * `esphome.<device name>_<action name>` (what ESPHome's YAML calls
 * `api: actions:`). The name is lower-cased and anything but letters and
 * digits becomes an underscore.
 */
typedef struct {
    const char *name;        /**< Required. */
    const char *description; /**< Optional; shown in Home Assistant's action picker. */
    esphome_api_action_arg_t args[ESPHOME_API_ACTION_MAX_ARGS]; /**< NULL name after the last one. */
    esphome_api_action_response_t response;
    esphome_api_action_cb_t on_call;
    void *ctx;
} esphome_api_action_config_t;

/** Sets the device identity. Call once, before anything else. Returns 0 or -1. */
int esphome_api_init(const esphome_api_config_t *config);

/**
 * Entity registration. Call after esphome_api_init(), from any thread.
 * Returns NULL on failure (not initialised, table full, or a name that
 * clashes with another entity of the same type).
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
esphome_api_entity_t *esphome_api_add_select(const esphome_api_select_config_t *config);
esphome_api_entity_t *esphome_api_add_light(const esphome_api_light_config_t *config);
esphome_api_entity_t *esphome_api_add_cover(const esphome_api_cover_config_t *config);
esphome_api_entity_t *esphome_api_add_climate(const esphome_api_climate_config_t *config);
esphome_api_entity_t *esphome_api_add_fan(const esphome_api_fan_config_t *config);
esphome_api_entity_t *esphome_api_add_lock(const esphome_api_lock_config_t *config);
esphome_api_entity_t *esphome_api_add_valve(const esphome_api_valve_config_t *config);
esphome_api_entity_t *esphome_api_add_text(const esphome_api_text_config_t *config);
esphome_api_entity_t *esphome_api_add_event(const esphome_api_event_config_t *config);
esphome_api_entity_t *esphome_api_add_alarm(const esphome_api_alarm_config_t *config);
esphome_api_entity_t *esphome_api_add_date(const esphome_api_date_config_t *config);
esphome_api_entity_t *esphome_api_add_time(const esphome_api_time_config_t *config);
esphome_api_entity_t *esphome_api_add_datetime(const esphome_api_datetime_config_t *config);
esphome_api_entity_t *esphome_api_add_siren(const esphome_api_siren_config_t *config);
esphome_api_entity_t *esphome_api_add_update(const esphome_api_update_config_t *config);
esphome_api_entity_t *esphome_api_add_water_heater(const esphome_api_water_heater_config_t *config);
esphome_api_entity_t *esphome_api_add_media_player(const esphome_api_media_player_config_t *config);
esphome_api_entity_t *esphome_api_add_camera(const esphome_api_camera_config_t *config);
esphome_api_entity_t *esphome_api_add_action(const esphome_api_action_config_t *config);

/**
 * Removes an entity or action. The pointer must not be used afterwards, and
 * another thread must not be publishing to it at the same time. Safe from a
 * callback, also the entity's own. As with adding, connected clients are
 * asked to reconnect so that they read the new list; Home Assistant then
 * shows the entity as no longer provided by the device, and it can be
 * deleted there. The slot in the entity table becomes free again about half
 * a second later, when the clients are told.
 */
void esphome_api_remove(esphome_api_entity_t *entity);

/**
 * Starts listening and, on ESP-IDF, advertises the device over mDNS. The
 * network stack must be initialised first. Returns 0 or -1.
 */
int esphome_api_start(void);

/**
 * State updates. Safe from any thread. Clients get the latest value; several
 * updates in quick succession may be merged into one. Until the first publish
 * an entity is reported as having no state ("unknown" in Home Assistant);
 * lights, covers, fans, valves, sirens and alarm panels are not reported at
 * all until then, because the protocol cannot say "unknown" for them.
 */
void esphome_api_sensor_publish(esphome_api_entity_t *sensor, float value);
void esphome_api_binary_sensor_publish(esphome_api_entity_t *binary_sensor, bool state);
void esphome_api_switch_publish(esphome_api_entity_t *sw, bool state);
void esphome_api_number_publish(esphome_api_entity_t *number, float value);
/** The text is copied; anything beyond 255 bytes is cut off. */
void esphome_api_text_sensor_publish(esphome_api_entity_t *text_sensor, const char *text);
/** Ignored unless option is one of the select's configured options. */
void esphome_api_select_publish(esphome_api_entity_t *select, const char *option);
void esphome_api_light_publish(esphome_api_entity_t *light, const esphome_api_light_state_t *state);
void esphome_api_cover_publish(esphome_api_entity_t *cover, const esphome_api_cover_state_t *state);
void esphome_api_climate_publish(esphome_api_entity_t *climate, const esphome_api_climate_state_t *state);
void esphome_api_fan_publish(esphome_api_entity_t *fan, const esphome_api_fan_state_t *state);
void esphome_api_lock_publish(esphome_api_entity_t *lock, esphome_api_lock_state_t state);
void esphome_api_valve_publish(esphome_api_entity_t *valve, const esphome_api_valve_state_t *state);
/** The text is copied; anything beyond 255 bytes is cut off. */
void esphome_api_text_publish(esphome_api_entity_t *text, const char *value);
void esphome_api_alarm_publish(esphome_api_entity_t *alarm, esphome_api_alarm_state_t state);
/** Ignored unless month is 1..12 and day is 1..31. */
void esphome_api_date_publish(esphome_api_entity_t *date, uint16_t year, uint8_t month, uint8_t day);
/** Ignored unless hour is 0..23 and minute and second are 0..59. */
void esphome_api_time_publish(esphome_api_entity_t *time, uint8_t hour, uint8_t minute, uint8_t second);
void esphome_api_datetime_publish(esphome_api_entity_t *datetime, uint32_t epoch_seconds);
void esphome_api_siren_publish(esphome_api_entity_t *siren, bool on);
void esphome_api_update_publish(esphome_api_entity_t *update, const esphome_api_update_state_t *state);
void esphome_api_water_heater_publish(esphome_api_entity_t *water_heater,
                                      const esphome_api_water_heater_state_t *state);
void esphome_api_media_player_publish(esphome_api_entity_t *media_player,
                                      const esphome_api_media_player_state_t *state);

/**
 * Hands a JPEG image to the clients that asked for one. The image is copied
 * and the copy is freed once it has been sent; if no client is waiting it is
 * dropped. An image published while a client is still receiving the previous
 * one replaces any other image waiting for that client. Returns 0, or -1 if
 * there is no memory for the copy.
 */
int esphome_api_camera_publish(esphome_api_entity_t *camera, const void *jpeg, size_t len);

/** True while some client is waiting for a camera image or streaming. */
bool esphome_api_camera_wanted(void);

/**
 * Sends an event to the clients connected right now; type must be one of the
 * entity's event types. Nothing is stored, so a client that connects later
 * does not see it. The server sends about every 20 ms, and a second event on
 * the same entity before the first has gone out replaces it.
 */
void esphome_api_event_fire(esphome_api_entity_t *event, const char *type);

/** Values match ESPHome's LogLevel. */
typedef enum {
    ESPHOME_API_LOG_ERROR = 1,
    ESPHOME_API_LOG_WARN = 2,
    ESPHOME_API_LOG_INFO = 3,
    ESPHOME_API_LOG_CONFIG = 4,
    ESPHOME_API_LOG_DEBUG = 5,
    ESPHOME_API_LOG_VERBOSE = 6,
    ESPHOME_API_LOG_VERY_VERBOSE = 7,
} esphome_api_log_level_t;

/**
 * Sends a log line to the clients that are viewing logs at this level or a
 * more verbose one (the "Logs" view of the ESPHome dashboard, `esphome logs`,
 * or Home Assistant's own log when enabled for the device). Safe from any
 * thread, but not from an interrupt handler. Lines are cut at 255 bytes, and
 * dropped when nobody is listening or when they arrive faster than they can
 * be sent.
 *
 * On ESP-IDF the output of ESP_LOGx is forwarded automatically (see
 * ESPHOME_API_FORWARD_ESP_LOG in menuconfig), so this is only needed for text
 * that does not go through ESP_LOGx.
 */
void esphome_api_log(esphome_api_log_level_t level, const char *format, ...) __attribute__((format(printf, 2, 3)));

/**
 * Answers the call being handled; valid only inside the action's callback.
 * On failure, error_message says why (Home Assistant shows it). json is the
 * response data, a JSON object as text, for actions that return data; NULL
 * for none. Does nothing when the caller is not waiting for an answer.
 */
void esphome_api_action_respond(esphome_api_entity_t *action, bool success, const char *error_message,
                                const char *json);

typedef struct {
    const char *key;
    const char *value;
} esphome_api_ha_field_t;

/** A Home Assistant action for the device to run, or an event for it to fire. */
typedef struct {
    /** An action such as "light.turn_on", or an event name, which must start with "esphome.". */
    const char *name;
    bool is_event;
    const esphome_api_ha_field_t *data; /**< Action data, or the event's data. */
    size_t data_count;
    const esphome_api_ha_field_t *templates; /**< Action data whose values Home Assistant renders as templates. */
    size_t template_count;
    const esphome_api_ha_field_t *variables; /**< Variables for those templates. */
    size_t variable_count;
} esphome_api_ha_call_t;

/**
 * Asks Home Assistant to run an action or fire an event. Safe from any
 * thread; everything is copied. Returns 0 when the request is on its way to
 * at least one client, and -1 when none is connected that takes such
 * requests, when too many are waiting, or when it does not fit a message
 * (about 1 kB). Whether Home Assistant ran it is not reported.
 *
 * Home Assistant ignores actions from a device until "Allow the device to
 * perform Home Assistant actions" is switched on in the device's options
 * under Settings > Devices & services > ESPHome. Events need no permission.
 */
int esphome_api_homeassistant_call(const esphome_api_ha_call_t *call);

/**
 * Called on the server thread with the state of a Home Assistant entity, or
 * of one of its attributes: once when a client connects and then on every
 * change. The strings are valid only during the call. attribute is "" for
 * the state itself.
 */
typedef void (*esphome_api_ha_state_cb_t)(const char *entity_id, const char *attribute, const char *state,
                                          void *ctx);

/**
 * Follows a Home Assistant entity such as "sensor.outside_temperature".
 * attribute may be NULL for the entity's state. May be called at any time;
 * connected clients are told without a reconnect. Subscriptions cannot be
 * cancelled. Returns 0 or -1.
 */
int esphome_api_homeassistant_subscribe(const char *entity_id, const char *attribute, esphome_api_ha_state_cb_t on_state,
                                        void *ctx);

/** Number of clients that have completed the hello handshake. */
int esphome_api_client_count(void);

#ifdef __cplusplus
}
#endif
