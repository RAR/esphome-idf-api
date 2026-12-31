/*
 * ESPHome native API server: plaintext and Noise framing, connection handling
 * and the entity registry. Uses only POSIX sockets and pthreads, so the same file
 * builds on ESP-IDF and on a desktop host.
 *
 * One thread owns every socket. Publish calls from other threads only update
 * the entity table under a mutex and set per-client dirty bits; the server
 * thread picks those up on its next pass.
 */
#include "esphome_api.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>

#include "ea_internal.h"
#include "ea_pb.h"
#if EA_NOISE
#include "ea_crypto.h"
#include "ea_noise.h"
#endif

#define EA_RX_BUF 512
#define EA_TX_BUF 2048
#define EA_MSG_MAX 1024
#define EA_FRAME_OVERHEAD 24 /* most a frame adds: Noise header, inner header and tag */
#define EA_TEXT_MAX 255      /* longest text sensor state, in bytes */
#define EA_LOG_LINE_MAX 255
#define EA_LOG_BUF CONFIG_ESPHOME_API_LOG_BUFFER_SIZE
#define EA_CAMERA_REQUEST_MS 5000      /* how long a request for camera images stays open */
#define EA_CAMERA_CHUNK (EA_MSG_MAX - 16) /* image bytes per message */
#define EA_CAMERA_CHUNKS_PER_PASS 32
#define EA_RELIST_DELAY_MS 500
#define EA_TIME_SYNC_MS ((int64_t)CONFIG_ESPHOME_API_TIME_SYNC_INTERVAL * 1000)

#define EA_KEEPALIVE_MS 60000       /* ping a client that has been silent this long */
#define EA_CLIENT_TIMEOUT_MS 150000 /* drop a client that has been silent this long */
#define EA_TX_STALL_MS 30000        /* drop a client that stops reading */

#ifdef MSG_NOSIGNAL
#define EA_SEND_FLAGS MSG_NOSIGNAL
#else
#define EA_SEND_FLAGS 0
#endif

enum {
    MSG_HELLO_REQUEST = 1,
    MSG_HELLO_RESPONSE = 2,
    MSG_AUTH_REQUEST = 3, /* removed in ESPHome 2026.1, still sent by older clients */
    MSG_AUTH_RESPONSE = 4,
    MSG_DISCONNECT_REQUEST = 5,
    MSG_DISCONNECT_RESPONSE = 6,
    MSG_PING_REQUEST = 7,
    MSG_PING_RESPONSE = 8,
    MSG_DEVICE_INFO_REQUEST = 9,
    MSG_DEVICE_INFO_RESPONSE = 10,
    MSG_LIST_ENTITIES_REQUEST = 11,
    MSG_LIST_ENTITIES_BINARY_SENSOR = 12,
    MSG_LIST_ENTITIES_COVER = 13,
    MSG_LIST_ENTITIES_FAN = 14,
    MSG_LIST_ENTITIES_LIGHT = 15,
    MSG_LIST_ENTITIES_SENSOR = 16,
    MSG_LIST_ENTITIES_SWITCH = 17,
    MSG_LIST_ENTITIES_TEXT_SENSOR = 18,
    MSG_LIST_ENTITIES_DONE = 19,
    MSG_SUBSCRIBE_STATES_REQUEST = 20,
    MSG_BINARY_SENSOR_STATE = 21,
    MSG_COVER_STATE = 22,
    MSG_FAN_STATE = 23,
    MSG_LIGHT_STATE = 24,
    MSG_SENSOR_STATE = 25,
    MSG_SWITCH_STATE = 26,
    MSG_TEXT_SENSOR_STATE = 27,
    MSG_SUBSCRIBE_LOGS_REQUEST = 28,
    MSG_SUBSCRIBE_LOGS_RESPONSE = 29,
    MSG_COVER_COMMAND = 30,
    MSG_FAN_COMMAND = 31,
    MSG_LIGHT_COMMAND = 32,
    MSG_SWITCH_COMMAND = 33,
    MSG_SUBSCRIBE_HA_ACTIONS = 34,
    MSG_HA_ACTION_REQUEST = 35,
    MSG_GET_TIME_REQUEST = 36,
    MSG_SUBSCRIBE_HA_STATES = 38,
    MSG_HA_STATE_SUBSCRIPTION = 39,
    MSG_HA_STATE = 40,
    MSG_GET_TIME_RESPONSE = 37,
    MSG_LIST_ENTITIES_SERVICES = 41,
    MSG_EXECUTE_SERVICE_REQUEST = 42,
    MSG_EXECUTE_SERVICE_RESPONSE = 131,
    MSG_LIST_ENTITIES_CAMERA = 43,
    MSG_CAMERA_IMAGE = 44,
    MSG_CAMERA_IMAGE_REQUEST = 45,
    MSG_LIST_ENTITIES_CLIMATE = 46,
    MSG_CLIMATE_STATE = 47,
    MSG_CLIMATE_COMMAND = 48,
    MSG_LIST_ENTITIES_NUMBER = 49,
    MSG_NUMBER_STATE = 50,
    MSG_NUMBER_COMMAND = 51,
    MSG_LIST_ENTITIES_SELECT = 52,
    MSG_SELECT_STATE = 53,
    MSG_SELECT_COMMAND = 54,
    MSG_LIST_ENTITIES_SIREN = 55,
    MSG_SIREN_STATE = 56,
    MSG_SIREN_COMMAND = 57,
    MSG_LIST_ENTITIES_LOCK = 58,
    MSG_LOCK_STATE = 59,
    MSG_LOCK_COMMAND = 60,
    MSG_LIST_ENTITIES_BUTTON = 61,
    MSG_BUTTON_COMMAND = 62,
    MSG_LIST_ENTITIES_MEDIA_PLAYER = 63,
    MSG_MEDIA_PLAYER_STATE = 64,
    MSG_MEDIA_PLAYER_COMMAND = 65,
    MSG_LIST_ENTITIES_ALARM = 94,
    MSG_ALARM_STATE = 95,
    MSG_ALARM_COMMAND = 96,
    MSG_LIST_ENTITIES_TEXT = 97,
    MSG_TEXT_STATE = 98,
    MSG_TEXT_COMMAND = 99,
    MSG_LIST_ENTITIES_DATE = 100,
    MSG_DATE_STATE = 101,
    MSG_DATE_COMMAND = 102,
    MSG_LIST_ENTITIES_TIME = 103,
    MSG_TIME_STATE = 104,
    MSG_TIME_COMMAND = 105,
    MSG_LIST_ENTITIES_EVENT = 107,
    MSG_EVENT = 108,
    MSG_LIST_ENTITIES_VALVE = 109,
    MSG_VALVE_STATE = 110,
    MSG_VALVE_COMMAND = 111,
    MSG_LIST_ENTITIES_DATETIME = 112,
    MSG_DATETIME_STATE = 113,
    MSG_DATETIME_COMMAND = 114,
    MSG_LIST_ENTITIES_UPDATE = 116,
    MSG_UPDATE_STATE = 117,
    MSG_UPDATE_COMMAND = 118,
    MSG_LIST_ENTITIES_WATER_HEATER = 132,
    MSG_WATER_HEATER_STATE = 133,
    MSG_WATER_HEATER_COMMAND = 134,
    MSG_DEVICE_CAPABILITIES_REQUEST = 149,
    MSG_DEVICE_CAPABILITIES_RESPONSE = 150,
};

typedef enum {
    EA_SENSOR,
    EA_BINARY_SENSOR,
    EA_SWITCH,
    EA_NUMBER,
    EA_BUTTON,
    EA_TEXT_SENSOR,
    EA_LIGHT,
    EA_COVER,
    EA_SELECT,
    EA_CLIMATE,
    EA_FAN,
    EA_LOCK,
    EA_VALVE,
    EA_TEXT,
    EA_EVENT,
    EA_ALARM,
    EA_DATE,
    EA_TIME,
    EA_DATETIME,
    EA_SIREN,
    EA_UPDATE,
    EA_WATER_HEATER,
    EA_MEDIA_PLAYER,
    EA_CAMERA,
    EA_ACTION, /* not an entity to clients, but listed, found and removed like one */
} ea_entity_type_t;

/* Extra data of the larger entity types, allocated only for those. */
typedef struct {
    int color_modes[ESPHOME_API_LIGHT_MAX_COLOR_MODES];
    char *effects[ESPHOME_API_LIGHT_MAX_EFFECTS];
    float min_mireds;
    float max_mireds;
    /* Guarded by s_lock. state.effect points at effect. */
    esphome_api_light_state_t state;
    char effect[ESPHOME_API_LIGHT_EFFECT_LEN];
} ea_light_t;

/* Covers and valves. */
typedef struct {
    bool supports_position;
    bool supports_tilt;
    bool supports_stop;
    esphome_api_cover_state_t state; /* guarded by s_lock */
} ea_cover_t;

/* Bits of ListEntitiesClimateResponse.feature_flags. */
enum {
    EA_CLIMATE_CURRENT_TEMPERATURE = 1 << 0,
    EA_CLIMATE_SUPPORTS_TWO_POINT = 1 << 1,
    EA_CLIMATE_REQUIRES_TWO_POINT = 1 << 2,
    EA_CLIMATE_CURRENT_HUMIDITY = 1 << 3,
    EA_CLIMATE_TARGET_HUMIDITY = 1 << 4,
    EA_CLIMATE_ACTION = 1 << 5,
};

typedef struct {
    uint32_t modes, fan_modes, swing_modes, presets; /* bit masks of enum values */
    char *custom_fan_modes[ESPHOME_API_CLIMATE_MAX_CUSTOM];
    char *custom_presets[ESPHOME_API_CLIMATE_MAX_CUSTOM];
    uint32_t features;
    float current_step;
    float min_humidity;
    float max_humidity;
    /* Guarded by s_lock. The state's strings point at the buffers below. */
    esphome_api_climate_state_t state;
    char custom_fan_mode[ESPHOME_API_CLIMATE_NAME_LEN];
    char custom_preset[ESPHOME_API_CLIMATE_NAME_LEN];
} ea_climate_t;

typedef struct {
    int speed_count;
    bool supports_oscillation;
    bool supports_direction;
    char *presets[ESPHOME_API_FAN_MAX_PRESETS];
    /* Guarded by s_lock. state.preset_mode points at preset. */
    esphome_api_fan_state_t state;
    char preset[ESPHOME_API_FAN_PRESET_LEN];
} ea_fan_t;

/* Guarded by s_lock. */
typedef struct {
    char current_version[32];
    char latest_version[32];
    char title[64];
    char release_summary[256];
    char release_url[128];
    bool in_progress;
    bool has_progress;
    float progress;
} ea_update_t;

/* Bits of ListEntitiesWaterHeaterResponse.supported_features. */
enum {
    EA_WATER_HEATER_CURRENT_TEMPERATURE = 1 << 0,
    EA_WATER_HEATER_TARGET_TEMPERATURE = 1 << 1,
    EA_WATER_HEATER_OPERATION_MODE = 1 << 2,
    EA_WATER_HEATER_AWAY = 1 << 3,
    EA_WATER_HEATER_ON_OFF = 1 << 4,
    EA_WATER_HEATER_TWO_POINT = 1 << 5,
};

/* Bits of WaterHeaterCommandRequest.has_fields, and of the state fields. */
enum {
    EA_WATER_HEATER_HAS_MODE = 1,
    EA_WATER_HEATER_HAS_TARGET = 2,
    EA_WATER_HEATER_HAS_STATE = 4, /* older form: away and on together */
    EA_WATER_HEATER_HAS_TARGET_LOW = 8,
    EA_WATER_HEATER_HAS_TARGET_HIGH = 16,
    EA_WATER_HEATER_HAS_ON = 32,
    EA_WATER_HEATER_HAS_AWAY = 64,
    EA_WATER_HEATER_STATE_AWAY = 1,
    EA_WATER_HEATER_STATE_ON = 2,
};

typedef struct {
    uint32_t modes;
    esphome_api_water_heater_state_t state; /* guarded by s_lock */
} ea_water_heater_t;

typedef struct {
    char format[16];
    uint32_t sample_rate;
    uint8_t num_channels;
    uint8_t sample_bytes;
    bool for_announcements;
} ea_media_format_t;

/* A camera image. refs is guarded by s_lock; the rest never changes. */
typedef struct {
    int refs;
    size_t len;
    uint8_t data[];
} ea_frame_t;

_Static_assert(ESPHOME_API_SIREN_MAX_TONES <= ESPHOME_API_SELECT_MAX_OPTIONS, "tones share the options array");
_Static_assert(ESPHOME_API_EVENT_MAX_TYPES <= ESPHOME_API_SELECT_MAX_OPTIONS, "event types share the options array");

/* Transport of a connection, chosen from the first byte the client sends. */
typedef enum {
    EA_PHASE_NEW,
    EA_PHASE_PLAIN,
    EA_PHASE_NOISE_HELLO,     /* waiting for the client's hello frame */
    EA_PHASE_NOISE_HANDSHAKE, /* waiting for the client's handshake message */
    EA_PHASE_NOISE_DATA,
} ea_phase_t;

struct esphome_api_entity {
    ea_entity_type_t type;
    uint32_t key;
    char *name;
    char *object_id;
    char *icon;
    char *device_class;
    char *unit;
    int accuracy_decimals;
    int state_class;
    int category;
    bool disabled_by_default;
    bool assumed_state;
    float min_value;
    float max_value;
    float step;
    int mode;         /* numbers and texts */
    bool supports_open; /* locks */
    bool requires_code; /* locks and alarm panels */
    bool requires_code_to_arm;
    bool supports_duration; /* sirens */
    bool supports_volume;
    uint32_t features; /* alarm panels, water heaters and media players */
    char *pattern;    /* texts: pattern; locks: code format; actions: description */
    uint8_t arg_count; /* actions; the names are in options */
    uint8_t arg_types[ESPHOME_API_ACTION_MAX_ARGS];
    union {
        esphome_api_action_cb_t on_action;
        esphome_api_switch_cb_t on_switch;
        esphome_api_number_cb_t on_number;
        esphome_api_button_cb_t on_press;
        esphome_api_light_cb_t on_light;
        esphome_api_cover_cb_t on_cover;
        esphome_api_select_cb_t on_select;
        esphome_api_climate_cb_t on_climate;
        esphome_api_fan_cb_t on_fan;
        esphome_api_lock_cb_t on_lock;
        esphome_api_valve_cb_t on_valve;
        esphome_api_text_cb_t on_text;
        esphome_api_alarm_cb_t on_alarm;
        esphome_api_date_cb_t on_date;
        esphome_api_time_cb_t on_time;
        esphome_api_datetime_cb_t on_datetime;
        esphome_api_siren_cb_t on_siren;
        esphome_api_update_cb_t on_update;
        esphome_api_water_heater_cb_t on_water_heater;
        esphome_api_media_player_cb_t on_media_player;
        esphome_api_camera_cb_t on_camera;
    } cb;
    void *ctx;
    ea_light_t *light;
    ea_cover_t *cover; /* covers and valves */
    ea_climate_t *climate;
    ea_fan_t *fan;
    ea_update_t *update;
    ea_water_heater_t *water_heater;
    ea_media_format_t *formats; /* media players: ESPHOME_API_MEDIA_MAX_FORMATS slots, empty name after the last */
    /* Selects, events and sirens: ESPHOME_API_SELECT_MAX_OPTIONS slots, NULL after the last. */
    char **options;

    /* Guarded by s_lock. */
    bool removed; /* gone for clients; freed by the server thread once they are told */
    bool has_state;
    float value; /* sensors and numbers; media player volume */
    bool on;     /* binary sensors, switches and sirens; media player mute */
    /* Lock, alarm and media player state; date and time as three bytes; datetime as epoch seconds. */
    uint32_t uval;
    ea_frame_t *frame; /* cameras: an image some client in dirty has yet to pick up */
    char *text;  /* text sensors, texts, selects and the last event type */
    uint32_t dirty; /* one bit per client slot that still needs this state */
};

typedef struct {
    int fd; /* -1 when the slot is free */
    bool hello;
    bool subscribed;
    bool listing;
    bool closing; /* close once the transmit buffer has drained */
    bool ping_sent;
    ea_phase_t phase;
    bool listed;       /* has read the entity list at least once */
    size_t list_index;
    size_t known;      /* entities this client has been told about; states are sent for these only */
    int log_level;     /* most verbose log level this client wants; 0 for none */
    int64_t time_at;   /* when to ask this client for the time; 0 for never */
    bool ha_actions;   /* takes Home Assistant actions and events */
    bool ha_states;    /* reports Home Assistant states */
    size_t ha_state_index; /* state subscriptions this client has been sent */
    int64_t cam_single_until; /* wants one camera image until then; 0 when not */
    int64_t cam_stream_until; /* wants camera images until then */
    ea_frame_t *cam_frame;    /* image being sent, holding a reference */
    size_t cam_offset;
    uint32_t cam_key;
    int64_t last_rx_ms;
    int64_t last_tx_progress_ms;
    size_t skip; /* payload bytes of an oversized frame still to discard */
    size_t rx_len;
    size_t tx_len;
    uint8_t rx[EA_RX_BUF];
    uint8_t tx[EA_TX_BUF];
#if EA_NOISE
    uint64_t nonce_rx;
    uint64_t nonce_tx;
    uint8_t key_rx[32]; /* holds the handshake hash until the handshake completes */
    uint8_t key_tx[32];
#endif
} ea_conn_t;

/* An encoded HomeassistantActionRequest waiting for the server thread. */
typedef struct ea_ha_call {
    struct ea_ha_call *next;
    size_t len;
    uint8_t data[];
} ea_ha_call_t;

/* A Home Assistant state the application follows. Never changed or freed once listed. */
typedef struct ea_ha_sub {
    struct ea_ha_sub *next; /* guarded by s_lock */
    char *entity_id;
    char *attribute;
    esphome_api_ha_state_cb_t on_state;
    void *ctx;
} ea_ha_sub_t;

typedef struct {
    ea_device_t device;
    /* Guarded by s_lock. Entries are only appended and never change once visible. */
    esphome_api_entity_t *entities[CONFIG_ESPHOME_API_MAX_ENTITIES];
    size_t entity_count;
    bool started;
    int64_t relist_at; /* when to make clients reconnect for a changed entity list; 0 if not pending */
    bool camera_wanted;
    int client_count;

    /* Guarded by s_lock. */
    ea_ha_call_t *ha_calls;
    ea_ha_call_t **ha_calls_end;
    size_t ha_call_count;
    int ha_action_clients;
    ea_ha_sub_t *ha_subs;
    ea_ha_sub_t **ha_subs_end;

    bool sync_clock;
    esphome_api_clock_cb_t on_clock;
    void *clock_ctx;

    /* The action call whose callback is running, for esphome_api_action_respond(). */
    ea_conn_t *call_conn;
    esphome_api_entity_t *call_action;
    uint32_t call_id;
    bool call_responded;
    pthread_t call_thread;

    int listen_fd;
    ea_conn_t conns[CONFIG_ESPHOME_API_MAX_CLIENTS];
    uint8_t scratch[EA_MSG_MAX];
#if EA_NOISE
    uint8_t tx_plain[EA_MSG_MAX + 4];
    uint8_t rx_plain[EA_RX_BUF];
#endif
} ea_state_t;

_Static_assert(CONFIG_ESPHOME_API_MAX_CLIENTS <= 32, "dirty mask holds at most 32 clients");

static ea_state_t *s;
static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;

/*
 * Log lines on their way to clients. They are written from any thread, also
 * from inside this file's own logging while s_lock is held, so they have a
 * lock of their own, and nothing logs or takes s_lock while holding it.
 * A record is: level, length (two bytes), text.
 */
static pthread_mutex_t s_log_lock = PTHREAD_MUTEX_INITIALIZER;
static volatile int s_log_level; /* most verbose level any client wants; 0 while nobody listens */
static uint8_t *s_log_in;        /* EA_LOG_BUF bytes, filled by ea_log_capture() */
static uint8_t *s_log_out;       /* EA_LOG_BUF bytes, only touched by the server thread */
static size_t s_log_len;
static unsigned s_log_dropped;
static char s_log_partial[EA_LOG_LINE_MAX + 1]; /* a line that has not ended yet */
static size_t s_log_partial_len;

/* ---------------------------------------------------------------- helpers */

static int64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static char *dup_or_empty(const char *str)
{
    return strdup(str ? str : "");
}

/* "Living Room Temp" -> "living_room_temp", as ESPHome derives object ids. */
static char *make_object_id(const char *name)
{
    char *id = strdup(name);
    if (!id) {
        return NULL;
    }
    for (char *p = id; *p; p++) {
        unsigned char c = (unsigned char)*p;
        *p = (isalnum(c) && c < 0x80) ? (char)tolower(c) : '_';
    }
    return id;
}

static uint32_t fnv1_hash(const char *str)
{
    uint32_t hash = 2166136261u;
    for (; *str; str++) {
        hash *= 16777619u;
        hash ^= (uint8_t)*str;
    }
    return hash;
}

void ea_mac_compact(const char *mac, char out[13])
{
    size_t n = 0;
    for (; *mac && n < 12; mac++) {
        if (isxdigit((unsigned char)*mac)) {
            out[n++] = (char)tolower((unsigned char)*mac);
        }
    }
    out[n] = '\0';
}

static size_t entity_count(void)
{
    pthread_mutex_lock(&s_lock);
    size_t count = s->entity_count;
    pthread_mutex_unlock(&s_lock);
    return count;
}

/* ------------------------------------------------------------ connections */

/* ------------------------------------------------------------------- logs */

/* Caller holds s_log_lock. */
static void log_append(int level, const char *text, size_t len)
{
    while (len > 0 && (text[len - 1] == '\n' || text[len - 1] == '\r')) {
        len--;
    }
    if (len == 0 || level > s_log_level) {
        return;
    }
    if (s_log_len + 3 + len > EA_LOG_BUF) {
        s_log_dropped++;
        return;
    }
    uint8_t *rec = s_log_in + s_log_len;
    rec[0] = (uint8_t)level;
    rec[1] = (uint8_t)len;
    rec[2] = (uint8_t)(len >> 8);
    memcpy(rec + 3, text, len);
    s_log_len += 3 + len;
}

/* ESP-IDF lines look like "I (1234) tag: text", with a colour escape in front when colours are on. */
static int log_detect_level(const char *line)
{
    if (line[0] == '\033') {
        const char *end = strchr(line, 'm');
        line = end ? end + 1 : line;
    }
    switch (line[0]) {
    case 'E': return ESPHOME_API_LOG_ERROR;
    case 'W': return ESPHOME_API_LOG_WARN;
    case 'D': return ESPHOME_API_LOG_DEBUG;
    case 'V': return ESPHOME_API_LOG_VERBOSE;
    default: return ESPHOME_API_LOG_INFO;
    }
}

void ea_log_capture(int level, const char *format, va_list args)
{
    if (!s_log_level || !s_log_in || (level != EA_LOG_LEVEL_DETECT && level > s_log_level)) {
        return;
    }
    pthread_mutex_lock(&s_log_lock);
    if (level != EA_LOG_LEVEL_DETECT) {
        char line[EA_LOG_LINE_MAX + 1];
        int n = vsnprintf(line, sizeof(line), format, args);
        log_append(level, line, n < 0 ? 0 : (size_t)n > EA_LOG_LINE_MAX ? EA_LOG_LINE_MAX : (size_t)n);
    } else {
        size_t room = sizeof(s_log_partial) - s_log_partial_len;
        int n = vsnprintf(s_log_partial + s_log_partial_len, room, format, args);
        bool cut = n >= (int)room; /* too long: send what fits as a line of its own */
        s_log_partial_len += n < 0 ? 0 : cut ? room - 1 : (size_t)n;
        if (cut || (s_log_partial_len > 0 && s_log_partial[s_log_partial_len - 1] == '\n')) {
            log_append(log_detect_level(s_log_partial), s_log_partial, s_log_partial_len);
            s_log_partial_len = 0;
        }
    }
    pthread_mutex_unlock(&s_log_lock);
}

void esphome_api_log(esphome_api_log_level_t level, const char *format, ...)
{
    va_list args;
    va_start(args, format);
    ea_log_capture(level, format, args);
    va_end(args);
}

/* Caller holds s_lock. */
static void frame_unref(ea_frame_t *f)
{
    if (f && --f->refs == 0) {
        free(f);
    }
}

/* Works out the most verbose level any client wants. Capturing stops when it is 0. */
static void log_level_update(void)
{
    int level = 0;
    for (size_t i = 0; i < CONFIG_ESPHOME_API_MAX_CLIENTS; i++) {
        if (s->conns[i].fd >= 0 && s->conns[i].log_level > level) {
            level = s->conns[i].log_level;
        }
    }
    pthread_mutex_lock(&s_log_lock);
    s_log_level = level;
    if (!level) {
        s_log_len = 0;
        s_log_partial_len = 0;
        s_log_dropped = 0;
    }
    pthread_mutex_unlock(&s_log_lock);
}

/* Must not be called with s_lock held. */
static void conn_close(ea_conn_t *c)
{
    if (c->fd < 0) {
        return;
    }
    close(c->fd);
    c->fd = -1;
    if (c->log_level) {
        c->log_level = 0;
        log_level_update();
    }
    if (c->ha_actions) {
        c->ha_actions = false;
        pthread_mutex_lock(&s_lock);
        s->ha_action_clients--;
        pthread_mutex_unlock(&s_lock);
    }
    if (c->cam_frame) {
        pthread_mutex_lock(&s_lock);
        frame_unref(c->cam_frame);
        pthread_mutex_unlock(&s_lock);
        c->cam_frame = NULL;
    }
    if (c->hello) {
        pthread_mutex_lock(&s_lock);
        s->client_count--;
        pthread_mutex_unlock(&s_lock);
        EA_LOGI("client disconnected");
    }
}

static size_t conn_tx_free(const ea_conn_t *c)
{
    return EA_TX_BUF - c->tx_len;
}

static void conn_flush(ea_conn_t *c)
{
    while (c->fd >= 0 && c->tx_len > 0) {
        ssize_t n = send(c->fd, c->tx, c->tx_len, EA_SEND_FLAGS);
        if (n > 0) {
            memmove(c->tx, c->tx + n, c->tx_len - (size_t)n);
            c->tx_len -= (size_t)n;
            c->last_tx_progress_ms = now_ms();
        } else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            break;
        } else if (n < 0 && errno == EINTR) {
            continue;
        } else {
            conn_close(c);
        }
    }
}

/*
 * Queues one message. Plaintext frame: 0x00, varint payload size, varint
 * message type, payload. Noise frame: 0x01, 16-bit size, then the encrypted
 * form of 16-bit type, 16-bit payload size and payload. Never closes the
 * connection, because one caller holds s_lock.
 */
static bool conn_send(ea_conn_t *c, uint32_t type, const uint8_t *payload, size_t len)
{
    if (c->fd < 0 || len > EA_MSG_MAX || len + EA_FRAME_OVERHEAD > conn_tx_free(c)) {
        return false;
    }
    if (c->tx_len == 0) {
        c->last_tx_progress_ms = now_ms();
    }
    uint8_t *out = c->tx + c->tx_len;
    size_t n = 0;
#if EA_NOISE
    if (c->phase == EA_PHASE_NOISE_DATA) {
        uint8_t *plain = s->tx_plain;
        plain[0] = (uint8_t)(type >> 8);
        plain[1] = (uint8_t)type;
        plain[2] = (uint8_t)(len >> 8);
        plain[3] = (uint8_t)len;
        if (len) {
            memcpy(plain + 4, payload, len);
        }
        n = 4 + len + EA_AEAD_TAG_LEN;
        if (ea_crypto_aead_encrypt(c->key_tx, c->nonce_tx, NULL, 0, plain, 4 + len, out + 3) != 0) {
            EA_LOGE("encryption failed, closing");
            c->closing = true;
            return false;
        }
        c->nonce_tx++;
        out[0] = 0x01;
        out[1] = (uint8_t)(n >> 8);
        out[2] = (uint8_t)n;
        c->tx_len += 3 + n;
        return true;
    }
#endif
    out[n++] = 0x00;
    n += ea_varint_encode(out + n, len);
    n += ea_varint_encode(out + n, type);
    if (len) {
        memcpy(out + n, payload, len);
    }
    c->tx_len += n + len;
    return true;
}

static bool conn_send_writer(ea_conn_t *c, uint32_t type, const ea_pb_writer_t *w)
{
    if (w->overflow) {
        EA_LOGE("message %u does not fit in %d bytes, dropped", (unsigned)type, EA_MSG_MAX);
        return false;
    }
    return conn_send(c, type, w->buf, w->len);
}

/* A reply that must not be lost: a client too far behind to take it is dropped. */
static void conn_reply(ea_conn_t *c, uint32_t type, const ea_pb_writer_t *w)
{
    bool sent = w ? conn_send_writer(c, type, w) : conn_send(c, type, NULL, 0);
    if (!sent) {
        conn_close(c);
    }
}

#if EA_NOISE
/* Queues an unencrypted Noise frame, as used during the handshake. */
static bool conn_send_noise_raw(ea_conn_t *c, uint8_t first, const void *data, size_t len)
{
    if (c->fd < 0 || len + 4 > conn_tx_free(c)) {
        return false;
    }
    uint8_t *out = c->tx + c->tx_len;
    out[0] = 0x01;
    out[1] = (uint8_t)((len + 1) >> 8);
    out[2] = (uint8_t)(len + 1);
    out[3] = first;
    memcpy(out + 4, data, len);
    c->tx_len += len + 4;
    return true;
}
#endif

/* --------------------------------------------------------------- encoders */

/* A repeated enum field holding the values whose bits are set in mask. */
static void put_mask(ea_pb_writer_t *w, uint32_t field, uint32_t mask)
{
    for (uint32_t value = 0; mask; value++, mask >>= 1) {
        if (mask & 1) {
            ea_pb_put_varint_always(w, field, value);
        }
    }
}

static void put_strings(ea_pb_writer_t *w, uint32_t field, char *const *list, size_t max)
{
    for (size_t i = 0; i < max && list[i]; i++) {
        ea_pb_put_string(w, field, list[i]);
    }
}

static void encode_list_entity(ea_pb_writer_t *w, const esphome_api_entity_t *e, uint32_t *type)
{
    if (e->type == EA_ACTION) {
        *type = MSG_LIST_ENTITIES_SERVICES;
        ea_pb_put_string(w, 1, e->object_id);
        ea_pb_put_fixed32(w, 2, e->key);
        for (size_t i = 0; i < e->arg_count; i++) {
            uint8_t buf[64];
            ea_pb_writer_t sub;
            ea_pb_writer_init(&sub, buf, sizeof(buf));
            ea_pb_put_string(&sub, 1, e->options[i]);
            ea_pb_put_varint(&sub, 2, e->arg_types[i]);
            ea_pb_put_bytes(w, 3, sub.buf, sub.len);
        }
        ea_pb_put_varint(w, 4, e->features);
        ea_pb_put_string(w, 5, e->pattern);
        return;
    }
    ea_pb_put_string(w, 1, e->object_id);
    ea_pb_put_fixed32(w, 2, e->key);
    ea_pb_put_string(w, 3, e->name);
    switch (e->type) {
    case EA_SENSOR:
        *type = MSG_LIST_ENTITIES_SENSOR;
        ea_pb_put_string(w, 5, e->icon);
        ea_pb_put_string(w, 6, e->unit);
        ea_pb_put_int32(w, 7, e->accuracy_decimals);
        ea_pb_put_string(w, 9, e->device_class);
        ea_pb_put_varint(w, 10, (uint64_t)e->state_class);
        ea_pb_put_bool(w, 12, e->disabled_by_default);
        ea_pb_put_varint(w, 13, (uint64_t)e->category);
        break;
    case EA_BINARY_SENSOR:
        *type = MSG_LIST_ENTITIES_BINARY_SENSOR;
        ea_pb_put_string(w, 5, e->device_class);
        ea_pb_put_bool(w, 7, e->disabled_by_default);
        ea_pb_put_string(w, 8, e->icon);
        ea_pb_put_varint(w, 9, (uint64_t)e->category);
        break;
    case EA_SWITCH:
        *type = MSG_LIST_ENTITIES_SWITCH;
        ea_pb_put_string(w, 5, e->icon);
        ea_pb_put_bool(w, 6, e->assumed_state);
        ea_pb_put_bool(w, 7, e->disabled_by_default);
        ea_pb_put_varint(w, 8, (uint64_t)e->category);
        ea_pb_put_string(w, 9, e->device_class);
        break;
    case EA_NUMBER:
        *type = MSG_LIST_ENTITIES_NUMBER;
        ea_pb_put_string(w, 5, e->icon);
        ea_pb_put_float(w, 6, e->min_value);
        ea_pb_put_float(w, 7, e->max_value);
        ea_pb_put_float(w, 8, e->step);
        ea_pb_put_bool(w, 9, e->disabled_by_default);
        ea_pb_put_varint(w, 10, (uint64_t)e->category);
        ea_pb_put_string(w, 11, e->unit);
        ea_pb_put_varint(w, 12, (uint64_t)e->mode);
        ea_pb_put_string(w, 13, e->device_class);
        break;
    case EA_BUTTON:
    case EA_TEXT_SENSOR:
        *type = e->type == EA_BUTTON ? MSG_LIST_ENTITIES_BUTTON : MSG_LIST_ENTITIES_TEXT_SENSOR;
        ea_pb_put_string(w, 5, e->icon);
        ea_pb_put_bool(w, 6, e->disabled_by_default);
        ea_pb_put_varint(w, 7, (uint64_t)e->category);
        ea_pb_put_string(w, 8, e->device_class);
        break;
    case EA_SELECT:
        *type = MSG_LIST_ENTITIES_SELECT;
        ea_pb_put_string(w, 5, e->icon);
        put_strings(w, 6, e->options, ESPHOME_API_SELECT_MAX_OPTIONS);
        ea_pb_put_bool(w, 7, e->disabled_by_default);
        ea_pb_put_varint(w, 8, (uint64_t)e->category);
        break;
    case EA_LIGHT:
        *type = MSG_LIST_ENTITIES_LIGHT;
        for (size_t i = 0; i < ESPHOME_API_LIGHT_MAX_COLOR_MODES; i++) {
            ea_pb_put_varint(w, 12, (uint64_t)e->light->color_modes[i]); /* zero entries are omitted */
        }
        ea_pb_put_float(w, 9, e->light->min_mireds);
        ea_pb_put_float(w, 10, e->light->max_mireds);
        put_strings(w, 11, e->light->effects, ESPHOME_API_LIGHT_MAX_EFFECTS);
        ea_pb_put_bool(w, 13, e->disabled_by_default);
        ea_pb_put_string(w, 14, e->icon);
        ea_pb_put_varint(w, 15, (uint64_t)e->category);
        break;
    case EA_COVER:
        *type = MSG_LIST_ENTITIES_COVER;
        ea_pb_put_bool(w, 5, e->assumed_state);
        ea_pb_put_bool(w, 6, e->cover->supports_position);
        ea_pb_put_bool(w, 7, e->cover->supports_tilt);
        ea_pb_put_string(w, 8, e->device_class);
        ea_pb_put_bool(w, 9, e->disabled_by_default);
        ea_pb_put_string(w, 10, e->icon);
        ea_pb_put_varint(w, 11, (uint64_t)e->category);
        ea_pb_put_bool(w, 12, e->cover->supports_stop);
        break;
    case EA_VALVE:
        *type = MSG_LIST_ENTITIES_VALVE;
        ea_pb_put_string(w, 5, e->icon);
        ea_pb_put_bool(w, 6, e->disabled_by_default);
        ea_pb_put_varint(w, 7, (uint64_t)e->category);
        ea_pb_put_string(w, 8, e->device_class);
        ea_pb_put_bool(w, 9, e->assumed_state);
        ea_pb_put_bool(w, 10, e->cover->supports_position);
        ea_pb_put_bool(w, 11, e->cover->supports_stop);
        break;
    case EA_CLIMATE: {
        const ea_climate_t *cl = e->climate;
        *type = MSG_LIST_ENTITIES_CLIMATE;
        /* The booleans repeat feature_flags for clients older than API 1.13. */
        ea_pb_put_bool(w, 5, cl->features & EA_CLIMATE_CURRENT_TEMPERATURE);
        ea_pb_put_bool(w, 6, cl->features & (EA_CLIMATE_SUPPORTS_TWO_POINT | EA_CLIMATE_REQUIRES_TWO_POINT));
        put_mask(w, 7, cl->modes);
        ea_pb_put_float(w, 8, e->min_value);
        ea_pb_put_float(w, 9, e->max_value);
        ea_pb_put_float(w, 10, e->step);
        ea_pb_put_bool(w, 12, cl->features & EA_CLIMATE_ACTION);
        put_mask(w, 13, cl->fan_modes);
        put_mask(w, 14, cl->swing_modes);
        put_strings(w, 15, cl->custom_fan_modes, ESPHOME_API_CLIMATE_MAX_CUSTOM);
        put_mask(w, 16, cl->presets);
        put_strings(w, 17, cl->custom_presets, ESPHOME_API_CLIMATE_MAX_CUSTOM);
        ea_pb_put_bool(w, 18, e->disabled_by_default);
        ea_pb_put_string(w, 19, e->icon);
        ea_pb_put_varint(w, 20, (uint64_t)e->category);
        ea_pb_put_float(w, 21, cl->current_step);
        ea_pb_put_bool(w, 22, cl->features & EA_CLIMATE_CURRENT_HUMIDITY);
        ea_pb_put_bool(w, 23, cl->features & EA_CLIMATE_TARGET_HUMIDITY);
        ea_pb_put_float(w, 24, cl->min_humidity);
        ea_pb_put_float(w, 25, cl->max_humidity);
        ea_pb_put_varint(w, 27, cl->features);
        break;
    }
    case EA_FAN:
        *type = MSG_LIST_ENTITIES_FAN;
        ea_pb_put_bool(w, 5, e->fan->supports_oscillation);
        ea_pb_put_bool(w, 6, e->fan->speed_count > 0);
        ea_pb_put_bool(w, 7, e->fan->supports_direction);
        ea_pb_put_int32(w, 8, e->fan->speed_count);
        ea_pb_put_bool(w, 9, e->disabled_by_default);
        ea_pb_put_string(w, 10, e->icon);
        ea_pb_put_varint(w, 11, (uint64_t)e->category);
        put_strings(w, 12, e->fan->presets, ESPHOME_API_FAN_MAX_PRESETS);
        break;
    case EA_LOCK:
        *type = MSG_LIST_ENTITIES_LOCK;
        ea_pb_put_string(w, 5, e->icon);
        ea_pb_put_bool(w, 6, e->disabled_by_default);
        ea_pb_put_varint(w, 7, (uint64_t)e->category);
        ea_pb_put_bool(w, 8, e->assumed_state);
        ea_pb_put_bool(w, 9, e->supports_open);
        ea_pb_put_bool(w, 10, e->requires_code);
        ea_pb_put_string(w, 11, e->pattern);
        break;
    case EA_TEXT:
        *type = MSG_LIST_ENTITIES_TEXT;
        ea_pb_put_string(w, 5, e->icon);
        ea_pb_put_bool(w, 6, e->disabled_by_default);
        ea_pb_put_varint(w, 7, (uint64_t)e->category);
        ea_pb_put_varint(w, 8, (uint64_t)e->min_value);
        ea_pb_put_varint(w, 9, (uint64_t)e->max_value);
        ea_pb_put_string(w, 10, e->pattern);
        ea_pb_put_varint(w, 11, (uint64_t)e->mode);
        break;
    case EA_ALARM:
        *type = MSG_LIST_ENTITIES_ALARM;
        ea_pb_put_string(w, 5, e->icon);
        ea_pb_put_bool(w, 6, e->disabled_by_default);
        ea_pb_put_varint(w, 7, (uint64_t)e->category);
        ea_pb_put_varint(w, 8, e->features);
        ea_pb_put_bool(w, 9, e->requires_code);
        ea_pb_put_bool(w, 10, e->requires_code_to_arm);
        break;
    case EA_DATE:
    case EA_TIME:
    case EA_DATETIME:
    case EA_UPDATE:
        *type = e->type == EA_DATE ? MSG_LIST_ENTITIES_DATE : e->type == EA_TIME ? MSG_LIST_ENTITIES_TIME :
                e->type == EA_DATETIME ? MSG_LIST_ENTITIES_DATETIME : MSG_LIST_ENTITIES_UPDATE;
        ea_pb_put_string(w, 5, e->icon);
        ea_pb_put_bool(w, 6, e->disabled_by_default);
        ea_pb_put_varint(w, 7, (uint64_t)e->category);
        if (e->type == EA_UPDATE) {
            ea_pb_put_string(w, 8, e->device_class);
        }
        break;
    case EA_SIREN:
        *type = MSG_LIST_ENTITIES_SIREN;
        ea_pb_put_string(w, 5, e->icon);
        ea_pb_put_bool(w, 6, e->disabled_by_default);
        put_strings(w, 7, e->options, ESPHOME_API_SIREN_MAX_TONES);
        ea_pb_put_bool(w, 8, e->supports_duration);
        ea_pb_put_bool(w, 9, e->supports_volume);
        ea_pb_put_varint(w, 10, (uint64_t)e->category);
        break;
    case EA_WATER_HEATER:
        *type = MSG_LIST_ENTITIES_WATER_HEATER;
        ea_pb_put_string(w, 4, e->icon);
        ea_pb_put_bool(w, 5, e->disabled_by_default);
        ea_pb_put_varint(w, 6, (uint64_t)e->category);
        ea_pb_put_float(w, 8, e->min_value);
        ea_pb_put_float(w, 9, e->max_value);
        ea_pb_put_float(w, 10, e->step);
        put_mask(w, 11, e->water_heater->modes);
        ea_pb_put_varint(w, 12, e->features);
        break;
    case EA_MEDIA_PLAYER:
        *type = MSG_LIST_ENTITIES_MEDIA_PLAYER;
        ea_pb_put_string(w, 5, e->icon);
        ea_pb_put_bool(w, 6, e->disabled_by_default);
        ea_pb_put_varint(w, 7, (uint64_t)e->category);
        ea_pb_put_bool(w, 8, e->features & ESPHOME_API_MEDIA_FEATURE_PAUSE); /* for clients before API 1.11 */
        for (size_t i = 0; i < ESPHOME_API_MEDIA_MAX_FORMATS && e->formats[i].format[0]; i++) {
            const ea_media_format_t *fmt = &e->formats[i];
            uint8_t buf[48];
            ea_pb_writer_t sub;
            ea_pb_writer_init(&sub, buf, sizeof(buf));
            ea_pb_put_string(&sub, 1, fmt->format);
            ea_pb_put_varint(&sub, 2, fmt->sample_rate);
            ea_pb_put_varint(&sub, 3, fmt->num_channels);
            ea_pb_put_bool(&sub, 4, fmt->for_announcements);
            ea_pb_put_varint(&sub, 5, fmt->sample_bytes);
            ea_pb_put_bytes(w, 9, sub.buf, sub.len);
        }
        ea_pb_put_varint(w, 11, e->features);
        break;
    case EA_CAMERA:
        *type = MSG_LIST_ENTITIES_CAMERA;
        ea_pb_put_bool(w, 5, e->disabled_by_default);
        ea_pb_put_string(w, 6, e->icon);
        ea_pb_put_varint(w, 7, (uint64_t)e->category);
        break;
    case EA_ACTION:
        break; /* handled above */
    case EA_EVENT:
        *type = MSG_LIST_ENTITIES_EVENT;
        ea_pb_put_string(w, 5, e->icon);
        ea_pb_put_bool(w, 6, e->disabled_by_default);
        ea_pb_put_varint(w, 7, (uint64_t)e->category);
        ea_pb_put_string(w, 8, e->device_class);
        put_strings(w, 9, e->options, ESPHOME_API_EVENT_MAX_TYPES);
        break;
    }
}

/* Caller holds s_lock. Buttons and cameras never get here; events only after one fired. */
static void encode_state(ea_pb_writer_t *w, const esphome_api_entity_t *e, uint32_t *type)
{
    ea_pb_put_fixed32(w, 1, e->key);
    switch (e->type) {
    case EA_SENSOR:
        *type = MSG_SENSOR_STATE;
        ea_pb_put_float(w, 2, e->has_state ? e->value : 0.0f);
        ea_pb_put_bool(w, 3, !e->has_state);
        break;
    case EA_BINARY_SENSOR:
        *type = MSG_BINARY_SENSOR_STATE;
        ea_pb_put_bool(w, 2, e->has_state && e->on);
        ea_pb_put_bool(w, 3, !e->has_state);
        break;
    case EA_SWITCH:
        *type = MSG_SWITCH_STATE;
        ea_pb_put_bool(w, 2, e->has_state && e->on);
        ea_pb_put_bool(w, 4, !e->has_state);
        break;
    case EA_NUMBER:
        *type = MSG_NUMBER_STATE;
        ea_pb_put_float(w, 2, e->has_state ? e->value : 0.0f);
        ea_pb_put_bool(w, 3, !e->has_state);
        break;
    case EA_EVENT:
        *type = MSG_EVENT;
        ea_pb_put_string(w, 2, e->text ? e->text : "");
        break;
    case EA_TEXT_SENSOR:
    case EA_SELECT:
    case EA_TEXT:
        *type = e->type == EA_SELECT ? MSG_SELECT_STATE : e->type == EA_TEXT ? MSG_TEXT_STATE : MSG_TEXT_SENSOR_STATE;
        ea_pb_put_string(w, 2, e->has_state && e->text ? e->text : "");
        ea_pb_put_bool(w, 3, !e->has_state);
        break;
    case EA_LIGHT: {
        const esphome_api_light_state_t *st = &e->light->state;
        *type = MSG_LIGHT_STATE;
        ea_pb_put_bool(w, 2, st->on);
        ea_pb_put_float(w, 3, st->brightness);
        ea_pb_put_float(w, 4, st->red);
        ea_pb_put_float(w, 5, st->green);
        ea_pb_put_float(w, 6, st->blue);
        ea_pb_put_float(w, 7, st->white);
        ea_pb_put_float(w, 8, st->color_temperature);
        ea_pb_put_string(w, 9, st->effect);
        ea_pb_put_float(w, 10, st->color_brightness);
        ea_pb_put_varint(w, 11, (uint64_t)st->color_mode);
        ea_pb_put_float(w, 12, st->cold_white);
        ea_pb_put_float(w, 13, st->warm_white);
        break;
    }
    case EA_COVER: {
        const esphome_api_cover_state_t *st = &e->cover->state;
        *type = MSG_COVER_STATE;
        ea_pb_put_varint(w, 2, st->position > 0.0f ? 0 : 1); /* legacy open/closed, for old clients */
        ea_pb_put_float(w, 3, st->position);
        ea_pb_put_float(w, 4, st->tilt);
        ea_pb_put_varint(w, 5, (uint64_t)st->operation);
        break;
    }
    case EA_VALVE:
        *type = MSG_VALVE_STATE;
        ea_pb_put_float(w, 2, e->cover->state.position);
        ea_pb_put_varint(w, 3, (uint64_t)e->cover->state.operation);
        break;
    case EA_CLIMATE: {
        const esphome_api_climate_state_t *st = &e->climate->state;
        *type = MSG_CLIMATE_STATE;
        if (!e->has_state) {
            ea_pb_put_bool(w, 17, true);
            break;
        }
        ea_pb_put_varint(w, 2, (uint64_t)st->mode);
        ea_pb_put_float(w, 3, st->current_temperature);
        ea_pb_put_float(w, 4, st->target_temperature);
        ea_pb_put_float(w, 5, st->target_temperature_low);
        ea_pb_put_float(w, 6, st->target_temperature_high);
        ea_pb_put_varint(w, 8, (uint64_t)st->action);
        ea_pb_put_varint(w, 9, (uint64_t)st->fan_mode);
        ea_pb_put_varint(w, 10, (uint64_t)st->swing_mode);
        ea_pb_put_string(w, 11, st->custom_fan_mode);
        ea_pb_put_varint(w, 12, (uint64_t)st->preset);
        ea_pb_put_string(w, 13, st->custom_preset);
        ea_pb_put_float(w, 14, st->current_humidity);
        ea_pb_put_float(w, 15, st->target_humidity);
        break;
    }
    case EA_FAN: {
        const esphome_api_fan_state_t *st = &e->fan->state;
        *type = MSG_FAN_STATE;
        ea_pb_put_bool(w, 2, st->on);
        ea_pb_put_bool(w, 3, st->oscillating);
        ea_pb_put_bool(w, 5, st->reverse);
        ea_pb_put_int32(w, 6, st->speed_level);
        ea_pb_put_string(w, 7, st->preset_mode);
        break;
    }
    case EA_LOCK:
        *type = MSG_LOCK_STATE;
        ea_pb_put_varint(w, 2, e->has_state ? (uint64_t)e->uval : 0); /* 0 is "none" */
        break;
    case EA_ALARM:
        *type = MSG_ALARM_STATE;
        ea_pb_put_varint(w, 2, e->uval);
        break;
    case EA_DATE:
    case EA_TIME:
        *type = e->type == EA_DATE ? MSG_DATE_STATE : MSG_TIME_STATE;
        ea_pb_put_bool(w, 2, !e->has_state);
        ea_pb_put_varint(w, 3, e->uval >> 16); /* year or hour */
        ea_pb_put_varint(w, 4, (e->uval >> 8) & 0xFF);
        ea_pb_put_varint(w, 5, e->uval & 0xFF);
        break;
    case EA_DATETIME:
        *type = MSG_DATETIME_STATE;
        ea_pb_put_bool(w, 2, !e->has_state);
        if (e->uval) {
            ea_pb_put_fixed32(w, 3, e->uval);
        }
        break;
    case EA_SIREN:
        *type = MSG_SIREN_STATE;
        ea_pb_put_bool(w, 2, e->on);
        break;
    case EA_UPDATE: {
        const ea_update_t *u = e->update;
        *type = MSG_UPDATE_STATE;
        ea_pb_put_bool(w, 2, !e->has_state);
        ea_pb_put_bool(w, 3, u->in_progress);
        ea_pb_put_bool(w, 4, u->has_progress);
        ea_pb_put_float(w, 5, u->progress);
        ea_pb_put_string(w, 6, u->current_version);
        ea_pb_put_string(w, 7, u->latest_version);
        ea_pb_put_string(w, 8, u->title);
        ea_pb_put_string(w, 9, u->release_summary);
        ea_pb_put_string(w, 10, u->release_url);
        break;
    }
    case EA_WATER_HEATER: {
        const esphome_api_water_heater_state_t *st = &e->water_heater->state;
        *type = MSG_WATER_HEATER_STATE;
        if (!e->has_state) {
            ea_pb_put_bool(w, 9, true);
            break;
        }
        ea_pb_put_float(w, 2, st->current_temperature);
        ea_pb_put_float(w, 3, st->target_temperature);
        ea_pb_put_varint(w, 4, (uint64_t)st->mode);
        ea_pb_put_varint(w, 6, (st->away ? EA_WATER_HEATER_STATE_AWAY : 0) | (st->on ? EA_WATER_HEATER_STATE_ON : 0));
        ea_pb_put_float(w, 7, st->target_temperature_low);
        ea_pb_put_float(w, 8, st->target_temperature_high);
        break;
    }
    case EA_MEDIA_PLAYER:
        *type = MSG_MEDIA_PLAYER_STATE;
        ea_pb_put_varint(w, 2, e->has_state ? e->uval : 0); /* 0 is "none" */
        ea_pb_put_float(w, 3, e->value);
        ea_pb_put_bool(w, 4, e->on);
        break;
    case EA_BUTTON:
    case EA_CAMERA:
    case EA_ACTION:
        break;
    }
}

/* --------------------------------------------------------------- handlers */

static void handle_hello(ea_conn_t *c, const uint8_t *data, size_t len)
{
    char client[48] = "";
    ea_pb_reader_t r;
    ea_pb_field_t f;
    ea_pb_reader_init(&r, data, len);
    while (ea_pb_next(&r, &f)) {
        if (f.number == 1 && f.wire == EA_WIRE_LEN) {
            size_t n = f.len < sizeof(client) - 1 ? f.len : sizeof(client) - 1;
            memcpy(client, f.data, n);
            client[n] = '\0';
        }
    }

    char server_info[33];
    strcpy(server_info, "esphome_api (ESP-IDF)");
    ea_pb_writer_t w;
    ea_pb_writer_init(&w, s->scratch, sizeof(s->scratch));
    ea_pb_put_varint(&w, 1, EA_API_VERSION_MAJOR);
    ea_pb_put_varint(&w, 2, EA_API_VERSION_MINOR);
    ea_pb_put_string(&w, 3, server_info);
    ea_pb_put_string(&w, 4, s->device.name);
    conn_reply(c, MSG_HELLO_RESPONSE, &w);

    if (c->fd >= 0 && !c->hello) {
        c->hello = true;
        c->time_at = now_ms(); /* ask straight away, if the time is wanted at all */
        pthread_mutex_lock(&s_lock);
        s->client_count++;
        pthread_mutex_unlock(&s_lock);
        EA_LOGI("client connected: %s", client);
    }
}

static void handle_device_info(ea_conn_t *c)
{
    const ea_device_t *d = &s->device;
    ea_pb_writer_t w;
    ea_pb_writer_init(&w, s->scratch, sizeof(s->scratch));
    ea_pb_put_string(&w, 2, d->name);
    ea_pb_put_string(&w, 3, d->mac_address);
    ea_pb_put_string(&w, 4, d->esphome_version);
    ea_pb_put_string(&w, 5, __DATE__ ", " __TIME__);
    ea_pb_put_string(&w, 6, d->model);
    if (*d->project_name) {
        ea_pb_put_string(&w, 8, d->project_name);
        ea_pb_put_string(&w, 9, d->project_version);
    }
    ea_pb_put_string(&w, 12, d->manufacturer);
    ea_pb_put_string(&w, 13, d->friendly_name);
    ea_pb_put_string(&w, 16, d->suggested_area);
    conn_reply(c, MSG_DEVICE_INFO_RESPONSE, &w);
}

static esphome_api_entity_t *find_entity(ea_entity_type_t type, uint32_t key)
{
    esphome_api_entity_t *e = NULL;
    pthread_mutex_lock(&s_lock);
    for (size_t i = 0; i < s->entity_count; i++) {
        if (s->entities[i]->type == type && s->entities[i]->key == key && !s->entities[i]->removed) {
            e = s->entities[i];
            break;
        }
    }
    pthread_mutex_unlock(&s_lock);
    if (!e) {
        EA_LOGW("command for unknown key 0x%08x", (unsigned)key);
    }
    return e;
}

static float field_float(const ea_pb_field_t *f)
{
    uint32_t bits = (uint32_t)f->value;
    float value;
    memcpy(&value, &bits, sizeof(value));
    return value;
}

static void handle_light_command(const uint8_t *data, size_t len)
{
    esphome_api_light_command_t cmd = { 0 };
    uint32_t key = 0;
    ea_pb_reader_t r;
    ea_pb_field_t f;
    ea_pb_reader_init(&r, data, len);
    while (ea_pb_next(&r, &f)) {
        bool flag = f.wire == EA_WIRE_VARINT && f.value != 0;
        float value = f.wire == EA_WIRE_FIXED32 ? field_float(&f) : 0.0f;
        switch (f.number) {
        case 1: key = (uint32_t)f.value; break;
        case 2: cmd.has_on = flag; break;
        case 3: cmd.on = flag; break;
        case 4: cmd.has_brightness = flag; break;
        case 5: cmd.brightness = value; break;
        case 6: cmd.has_rgb = flag; break;
        case 7: cmd.red = value; break;
        case 8: cmd.green = value; break;
        case 9: cmd.blue = value; break;
        case 10: cmd.has_white = flag; break;
        case 11: cmd.white = value; break;
        case 12: cmd.has_color_temperature = flag; break;
        case 13: cmd.color_temperature = value; break;
        case 14: cmd.has_transition = flag; break;
        case 15: cmd.transition_ms = (uint32_t)f.value; break;
        case 16: cmd.has_flash = flag; break;
        case 17: cmd.flash_ms = (uint32_t)f.value; break;
        case 18: cmd.has_effect = flag; break;
        case 19:
            if (f.wire == EA_WIRE_LEN) {
                size_t n = f.len < sizeof(cmd.effect) - 1 ? f.len : sizeof(cmd.effect) - 1;
                memcpy(cmd.effect, f.data, n);
            }
            break;
        case 20: cmd.has_color_brightness = flag; break;
        case 21: cmd.color_brightness = value; break;
        case 22: cmd.has_color_mode = flag; break;
        case 23: cmd.color_mode = (esphome_api_color_mode_t)f.value; break;
        case 24: cmd.has_cold_white = flag; break;
        case 25: cmd.cold_white = value; break;
        case 26: cmd.has_warm_white = flag; break;
        case 27: cmd.warm_white = value; break;
        default: break;
        }
    }
    esphome_api_entity_t *e = find_entity(EA_LIGHT, key);
    if (e && e->cb.on_light) {
        e->cb.on_light(e, &cmd, e->ctx);
    }
}

static void handle_cover_command(const uint8_t *data, size_t len)
{
    esphome_api_cover_command_t cmd = { 0 };
    uint32_t key = 0;
    bool has_legacy = false;
    uint32_t legacy = 0;
    ea_pb_reader_t r;
    ea_pb_field_t f;
    ea_pb_reader_init(&r, data, len);
    while (ea_pb_next(&r, &f)) {
        bool flag = f.wire == EA_WIRE_VARINT && f.value != 0;
        float value = f.wire == EA_WIRE_FIXED32 ? field_float(&f) : 0.0f;
        switch (f.number) {
        case 1: key = (uint32_t)f.value; break;
        case 2: has_legacy = flag; break;
        case 3: legacy = (uint32_t)f.value; break;
        case 4: cmd.has_position = flag; break;
        case 5: cmd.position = value; break;
        case 6: cmd.has_tilt = flag; break;
        case 7: cmd.tilt = value; break;
        case 8: cmd.stop = flag; break;
        default: break;
        }
    }
    if (has_legacy) { /* old clients: 0 open, 1 close, 2 stop */
        cmd.stop = legacy == 2;
        cmd.has_position = legacy < 2;
        cmd.position = legacy == 0 ? 1.0f : 0.0f;
    }
    esphome_api_entity_t *e = find_entity(EA_COVER, key);
    if (e && e->cb.on_cover) {
        e->cb.on_cover(e, &cmd, e->ctx);
    }
}

/* Copies a string field into a fixed buffer, cutting it short if it does not fit. */
static void field_string(const ea_pb_field_t *f, char *out, size_t cap)
{
    size_t n = 0;
    if (f->wire == EA_WIRE_LEN) {
        n = f->len < cap - 1 ? f->len : cap - 1;
        memcpy(out, f->data, n);
    }
    out[n] = '\0';
}

static void handle_valve_command(const uint8_t *data, size_t len)
{
    esphome_api_valve_command_t cmd = { 0 };
    uint32_t key = 0;
    ea_pb_reader_t r;
    ea_pb_field_t f;
    ea_pb_reader_init(&r, data, len);
    while (ea_pb_next(&r, &f)) {
        bool flag = f.wire == EA_WIRE_VARINT && f.value != 0;
        switch (f.number) {
        case 1: key = (uint32_t)f.value; break;
        case 2: cmd.has_position = flag; break;
        case 3: cmd.position = f.wire == EA_WIRE_FIXED32 ? field_float(&f) : 0.0f; break;
        case 4: cmd.stop = flag; break;
        default: break;
        }
    }
    esphome_api_entity_t *e = find_entity(EA_VALVE, key);
    if (e && e->cb.on_valve) {
        e->cb.on_valve(e, &cmd, e->ctx);
    }
}

static void handle_climate_command(const uint8_t *data, size_t len)
{
    esphome_api_climate_command_t cmd = { 0 };
    uint32_t key = 0;
    ea_pb_reader_t r;
    ea_pb_field_t f;
    ea_pb_reader_init(&r, data, len);
    while (ea_pb_next(&r, &f)) {
        bool flag = f.wire == EA_WIRE_VARINT && f.value != 0;
        float value = f.wire == EA_WIRE_FIXED32 ? field_float(&f) : 0.0f;
        switch (f.number) {
        case 1: key = (uint32_t)f.value; break;
        case 2: cmd.has_mode = flag; break;
        case 3: cmd.mode = (esphome_api_climate_mode_t)f.value; break;
        case 4: cmd.has_target_temperature = flag; break;
        case 5: cmd.target_temperature = value; break;
        case 6: cmd.has_target_temperature_low = flag; break;
        case 7: cmd.target_temperature_low = value; break;
        case 8: cmd.has_target_temperature_high = flag; break;
        case 9: cmd.target_temperature_high = value; break;
        case 12: cmd.has_fan_mode = flag; break;
        case 13: cmd.fan_mode = (esphome_api_climate_fan_mode_t)f.value; break;
        case 14: cmd.has_swing_mode = flag; break;
        case 15: cmd.swing_mode = (esphome_api_climate_swing_mode_t)f.value; break;
        case 16: cmd.has_custom_fan_mode = flag; break;
        case 17: field_string(&f, cmd.custom_fan_mode, sizeof(cmd.custom_fan_mode)); break;
        case 18: cmd.has_preset = flag; break;
        case 19: cmd.preset = (esphome_api_climate_preset_t)f.value; break;
        case 20: cmd.has_custom_preset = flag; break;
        case 21: field_string(&f, cmd.custom_preset, sizeof(cmd.custom_preset)); break;
        case 22: cmd.has_target_humidity = flag; break;
        case 23: cmd.target_humidity = value; break;
        default: break;
        }
    }
    esphome_api_entity_t *e = find_entity(EA_CLIMATE, key);
    if (e && e->cb.on_climate) {
        e->cb.on_climate(e, &cmd, e->ctx);
    }
}

static void handle_fan_command(const uint8_t *data, size_t len)
{
    esphome_api_fan_command_t cmd = { 0 };
    uint32_t key = 0;
    ea_pb_reader_t r;
    ea_pb_field_t f;
    ea_pb_reader_init(&r, data, len);
    while (ea_pb_next(&r, &f)) {
        bool flag = f.wire == EA_WIRE_VARINT && f.value != 0;
        switch (f.number) {
        case 1: key = (uint32_t)f.value; break;
        case 2: cmd.has_on = flag; break;
        case 3: cmd.on = flag; break;
        case 6: cmd.has_oscillating = flag; break;
        case 7: cmd.oscillating = flag; break;
        case 8: cmd.has_reverse = flag; break;
        case 9: cmd.reverse = flag; break;
        case 10: cmd.has_speed_level = flag; break;
        case 11: cmd.speed_level = (int)(int32_t)f.value; break;
        case 12: cmd.has_preset_mode = flag; break;
        case 13: field_string(&f, cmd.preset_mode, sizeof(cmd.preset_mode)); break;
        default: break; /* 4 and 5 are the three-speed form dropped in API 1.6 */
        }
    }
    esphome_api_entity_t *e = find_entity(EA_FAN, key);
    if (e && e->cb.on_fan) {
        e->cb.on_fan(e, &cmd, e->ctx);
    }
}

/* Number of characters in a UTF-8 string. */
static size_t utf8_length(const char *text)
{
    size_t n = 0;
    for (; *text; text++) {
        n += ((unsigned char)*text & 0xC0) != 0x80;
    }
    return n;
}

static void handle_water_heater_command(const uint8_t *data, size_t len)
{
    esphome_api_water_heater_command_t cmd = { 0 };
    uint32_t key = 0;
    uint32_t has = 0;
    uint32_t flags = 0;
    ea_pb_reader_t r;
    ea_pb_field_t f;
    ea_pb_reader_init(&r, data, len);
    while (ea_pb_next(&r, &f)) {
        float value = f.wire == EA_WIRE_FIXED32 ? field_float(&f) : 0.0f;
        switch (f.number) {
        case 1: key = (uint32_t)f.value; break;
        case 2: has = (uint32_t)f.value; break;
        case 3: cmd.mode = (esphome_api_water_heater_mode_t)f.value; break;
        case 4: cmd.target_temperature = value; break;
        case 6: flags = (uint32_t)f.value; break;
        case 7: cmd.target_temperature_low = value; break;
        case 8: cmd.target_temperature_high = value; break;
        default: break;
        }
    }
    cmd.has_mode = has & EA_WATER_HEATER_HAS_MODE;
    cmd.has_target_temperature = has & EA_WATER_HEATER_HAS_TARGET;
    cmd.has_target_temperature_low = has & EA_WATER_HEATER_HAS_TARGET_LOW;
    cmd.has_target_temperature_high = has & EA_WATER_HEATER_HAS_TARGET_HIGH;
    cmd.has_away = has & (EA_WATER_HEATER_HAS_AWAY | EA_WATER_HEATER_HAS_STATE);
    cmd.has_on = has & (EA_WATER_HEATER_HAS_ON | EA_WATER_HEATER_HAS_STATE);
    cmd.away = flags & EA_WATER_HEATER_STATE_AWAY;
    cmd.on = flags & EA_WATER_HEATER_STATE_ON;
    esphome_api_entity_t *e = find_entity(EA_WATER_HEATER, key);
    if (e && e->cb.on_water_heater) {
        e->cb.on_water_heater(e, &cmd, e->ctx);
    }
}

static void handle_media_player_command(const uint8_t *data, size_t len)
{
    esphome_api_media_player_command_t cmd = { 0 };
    uint32_t key = 0;
    /* The scratch buffer is free while a command is handled, and big enough for any URL that fits a frame. */
    char *url = (char *)s->scratch;
    url[0] = '\0';
    ea_pb_reader_t r;
    ea_pb_field_t f;
    ea_pb_reader_init(&r, data, len);
    while (ea_pb_next(&r, &f)) {
        bool flag = f.wire == EA_WIRE_VARINT && f.value != 0;
        switch (f.number) {
        case 1: key = (uint32_t)f.value; break;
        case 2: cmd.has_command = flag; break;
        case 3: cmd.command = (esphome_api_media_command_t)f.value; break;
        case 4: cmd.has_volume = flag; break;
        case 5: cmd.volume = f.wire == EA_WIRE_FIXED32 ? field_float(&f) : 0.0f; break;
        case 6: cmd.has_media_url = flag; break;
        case 7: field_string(&f, url, sizeof(s->scratch)); break;
        case 9: cmd.announcement = flag; break;
        default: break;
        }
    }
    cmd.media_url = cmd.has_media_url ? url : NULL;
    esphome_api_entity_t *e = find_entity(EA_MEDIA_PLAYER, key);
    if (e && e->cb.on_media_player) {
        e->cb.on_media_player(e, &cmd, e->ctx);
    }
}

/* A request names no camera: it asks every camera of the device for images. */
static void handle_camera_request(ea_conn_t *c, const uint8_t *data, size_t len)
{
    bool single = false;
    bool stream = false;
    ea_pb_reader_t r;
    ea_pb_field_t f;
    ea_pb_reader_init(&r, data, len);
    while (ea_pb_next(&r, &f)) {
        if (f.number == 1 && f.wire == EA_WIRE_VARINT) {
            single = f.value != 0;
        } else if (f.number == 2 && f.wire == EA_WIRE_VARINT) {
            stream = f.value != 0;
        }
    }
    if (!single && !stream) {
        return;
    }
    int64_t until = now_ms() + EA_CAMERA_REQUEST_MS;
    if (stream) {
        c->cam_stream_until = until;
    } else {
        c->cam_single_until = until;
    }
    pthread_mutex_lock(&s_lock);
    s->camera_wanted = true;
    pthread_mutex_unlock(&s_lock);
    size_t count = entity_count();
    for (size_t i = 0; i < count; i++) {
        esphome_api_entity_t *e = s->entities[i];
        pthread_mutex_lock(&s_lock);
        bool removed = e->removed;
        pthread_mutex_unlock(&s_lock);
        if (e->type == EA_CAMERA && e->cb.on_camera && !removed) {
            e->cb.on_camera(e, stream, e->ctx);
        }
    }
}

static void handle_siren_command(const uint8_t *data, size_t len)
{
    esphome_api_siren_command_t cmd = { 0 };
    uint32_t key = 0;
    ea_pb_reader_t r;
    ea_pb_field_t f;
    ea_pb_reader_init(&r, data, len);
    while (ea_pb_next(&r, &f)) {
        bool flag = f.wire == EA_WIRE_VARINT && f.value != 0;
        switch (f.number) {
        case 1: key = (uint32_t)f.value; break;
        case 2: cmd.has_on = flag; break;
        case 3: cmd.on = flag; break;
        case 4: cmd.has_tone = flag; break;
        case 5: field_string(&f, cmd.tone, sizeof(cmd.tone)); break;
        case 6: cmd.has_duration = flag; break;
        case 7: cmd.duration_s = (uint32_t)f.value; break;
        case 8: cmd.has_volume = flag; break;
        case 9: cmd.volume = f.wire == EA_WIRE_FIXED32 ? field_float(&f) : 0.0f; break;
        default: break;
        }
    }
    esphome_api_entity_t *e = find_entity(EA_SIREN, key);
    if (e && e->cb.on_siren) {
        e->cb.on_siren(e, &cmd, e->ctx);
    }
}

static bool date_valid(uint32_t year, uint32_t month, uint32_t day)
{
    return year <= UINT16_MAX && month >= 1 && month <= 12 && day >= 1 && day <= 31;
}

static bool time_valid(uint32_t hour, uint32_t minute, uint32_t second)
{
    return hour <= 23 && minute <= 59 && second <= 59;
}

/* Date, time, datetime and update commands: key, then up to three numbers. */
static void handle_numeric_command(ea_entity_type_t type, const uint8_t *data, size_t len)
{
    uint32_t key = 0;
    uint32_t v[3] = { 0, 0, 0 };
    ea_pb_reader_t r;
    ea_pb_field_t f;
    ea_pb_reader_init(&r, data, len);
    while (ea_pb_next(&r, &f)) {
        if (f.number == 1 && f.wire == EA_WIRE_FIXED32) {
            key = (uint32_t)f.value;
        } else if (f.number >= 2 && f.number <= 4 && (f.wire == EA_WIRE_VARINT || f.wire == EA_WIRE_FIXED32)) {
            v[f.number - 2] = f.value > UINT32_MAX ? UINT32_MAX : (uint32_t)f.value;
        }
    }
    esphome_api_entity_t *e = find_entity(type, key);
    if (!e) {
        return;
    }
    if (type == EA_DATE && date_valid(v[0], v[1], v[2])) {
        if (e->cb.on_date) {
            e->cb.on_date(e, (uint16_t)v[0], (uint8_t)v[1], (uint8_t)v[2], e->ctx);
        }
    } else if (type == EA_TIME && time_valid(v[0], v[1], v[2])) {
        if (e->cb.on_time) {
            e->cb.on_time(e, (uint8_t)v[0], (uint8_t)v[1], (uint8_t)v[2], e->ctx);
        }
    } else if (type == EA_DATETIME) {
        if (e->cb.on_datetime) {
            e->cb.on_datetime(e, v[0], e->ctx);
        }
    } else if (type == EA_UPDATE && (v[0] == ESPHOME_API_UPDATE_INSTALL || v[0] == ESPHOME_API_UPDATE_CHECK)) {
        if (e->cb.on_update) {
            e->cb.on_update(e, (esphome_api_update_command_t)v[0], e->ctx);
        }
    } else {
        EA_LOGW("\"%s\": command value out of range, dropped", e->name);
    }
}

/* The feature an alarm panel needs for a command; 0 if it needs none. */
static uint32_t alarm_feature(uint32_t command)
{
    switch (command) {
    case ESPHOME_API_ALARM_ARM_AWAY: return ESPHOME_API_ALARM_FEATURE_ARM_AWAY;
    case ESPHOME_API_ALARM_ARM_HOME: return ESPHOME_API_ALARM_FEATURE_ARM_HOME;
    case ESPHOME_API_ALARM_ARM_NIGHT: return ESPHOME_API_ALARM_FEATURE_ARM_NIGHT;
    case ESPHOME_API_ALARM_ARM_VACATION: return ESPHOME_API_ALARM_FEATURE_ARM_VACATION;
    case ESPHOME_API_ALARM_ARM_CUSTOM_BYPASS: return ESPHOME_API_ALARM_FEATURE_ARM_CUSTOM_BYPASS;
    case ESPHOME_API_ALARM_TRIGGER: return ESPHOME_API_ALARM_FEATURE_TRIGGER;
    default: return 0;
    }
}

/* Lock, alarm panel and text commands: key, then a number and/or a string. */
static void handle_string_command(ea_entity_type_t type, const uint8_t *data, size_t len)
{
    char text[EA_TEXT_MAX + 1] = "";
    uint32_t key = 0;
    uint32_t command = 0;
    bool has_code = false;
    ea_pb_reader_t r;
    ea_pb_field_t f;
    ea_pb_reader_init(&r, data, len);
    while (ea_pb_next(&r, &f)) {
        if (f.number == 1 && f.wire == EA_WIRE_FIXED32) {
            key = (uint32_t)f.value;
        } else if (f.number == 2 && f.wire == EA_WIRE_VARINT) {
            command = (uint32_t)f.value;
        } else if (f.number == 3 && f.wire == EA_WIRE_VARINT) {
            has_code = f.value != 0;
        } else if (f.number == (type == EA_LOCK ? 4u : type == EA_ALARM ? 3u : 2u) && f.wire == EA_WIRE_LEN) {
            if (f.len > EA_TEXT_MAX) {
                EA_LOGW("command text of %u bytes is too long, dropped", (unsigned)f.len);
                return;
            }
            field_string(&f, text, sizeof(text));
        }
    }
    esphome_api_entity_t *e = find_entity(type, key);
    if (!e) {
        return;
    }
    if (type == EA_LOCK) {
        if (command > ESPHOME_API_LOCK_OPEN || (command == ESPHOME_API_LOCK_OPEN && !e->supports_open)) {
            EA_LOGW("lock \"%s\": unsupported command %u", e->name, (unsigned)command);
        } else if (e->cb.on_lock) {
            /* Clients send the code without setting has_code, so a non-empty code counts too. */
            e->cb.on_lock(e, (esphome_api_lock_command_t)command, has_code || *text ? text : NULL, e->ctx);
        }
        return;
    }
    if (type == EA_ALARM) {
        uint32_t feature = alarm_feature(command);
        if (command > ESPHOME_API_ALARM_TRIGGER || (feature & ~e->features)) {
            EA_LOGW("alarm \"%s\": unsupported command %u", e->name, (unsigned)command);
        } else if (e->cb.on_alarm) {
            e->cb.on_alarm(e, (esphome_api_alarm_command_t)command, *text ? text : NULL, e->ctx);
        }
        return;
    }
    size_t chars = utf8_length(text);
    if (chars < (size_t)e->min_value || chars > (size_t)e->max_value) {
        EA_LOGW("text \"%s\": value of %u characters is outside %u..%u", e->name, (unsigned)chars,
                (unsigned)e->min_value, (unsigned)e->max_value);
    } else if (e->cb.on_text) {
        e->cb.on_text(e, text, e->ctx);
    }
}

static const char *select_option(const esphome_api_entity_t *e, const char *name, size_t len)
{
    for (size_t i = 0; i < ESPHOME_API_SELECT_MAX_OPTIONS && e->options[i]; i++) {
        if (strlen(e->options[i]) == len && memcmp(e->options[i], name, len) == 0) {
            return e->options[i];
        }
    }
    return NULL;
}

static void handle_select_command(const uint8_t *data, size_t len)
{
    uint32_t key = 0;
    const uint8_t *name = (const uint8_t *)"";
    size_t name_len = 0;
    ea_pb_reader_t r;
    ea_pb_field_t f;
    ea_pb_reader_init(&r, data, len);
    while (ea_pb_next(&r, &f)) {
        if (f.number == 1 && f.wire == EA_WIRE_FIXED32) {
            key = (uint32_t)f.value;
        } else if (f.number == 2 && f.wire == EA_WIRE_LEN) {
            name = f.data;
            name_len = f.len;
        }
    }
    esphome_api_entity_t *e = find_entity(EA_SELECT, key);
    if (!e) {
        return;
    }
    const char *option = select_option(e, (const char *)name, name_len);
    if (!option) {
        EA_LOGW("select \"%s\": unknown option requested", e->name);
    } else if (e->cb.on_select) {
        e->cb.on_select(e, option, e->ctx);
    }
}

/* Switch, number and button commands share a layout: key, then the value. */
static void handle_command(ea_entity_type_t type, const uint8_t *data, size_t len)
{
    uint32_t key = 0;
    bool on = false;
    float value = 0.0f;
    ea_pb_reader_t r;
    ea_pb_field_t f;
    ea_pb_reader_init(&r, data, len);
    while (ea_pb_next(&r, &f)) {
        if (f.number == 1 && f.wire == EA_WIRE_FIXED32) {
            key = (uint32_t)f.value;
        } else if (f.number == 2 && f.wire == EA_WIRE_VARINT) {
            on = f.value != 0;
        } else if (f.number == 2 && f.wire == EA_WIRE_FIXED32) {
            value = field_float(&f);
        }
    }
    esphome_api_entity_t *e = find_entity(type, key);
    if (!e) {
        return;
    }
    /* s_lock is not held here, so callbacks may publish. */
    if (type == EA_SWITCH && e->cb.on_switch) {
        e->cb.on_switch(e, on, e->ctx);
    } else if (type == EA_NUMBER && e->cb.on_number) {
        e->cb.on_number(e, value, e->ctx);
    } else if (type == EA_BUTTON && e->cb.on_press) {
        e->cb.on_press(e, e->ctx);
    }
}

/* ---------------------------------------------------------------- actions */

static void action_reply(ea_conn_t *c, uint32_t call_id, bool success, const char *error, const char *json)
{
    if (!call_id) {
        return; /* the caller is not waiting */
    }
    size_t json_len = json ? strlen(json) : 0;
    if (json_len > EA_MSG_MAX - 64) {
        EA_LOGE("action response of %u bytes is too large", (unsigned)json_len);
        success = false;
        error = "response too large";
        json_len = 0;
    }
    ea_pb_writer_t w;
    ea_pb_writer_init(&w, s->scratch, sizeof(s->scratch));
    ea_pb_put_varint(&w, 1, call_id);
    ea_pb_put_bool(&w, 2, success);
    if (!success) {
        char message[128];
        snprintf(message, sizeof(message), "%s", error && *error ? error : "action failed");
        ea_pb_put_string(&w, 3, message);
    }
    if (json_len) {
        ea_pb_put_bytes(&w, 4, json, json_len);
    }
    conn_reply(c, MSG_EXECUTE_SERVICE_RESPONSE, &w);
}

void esphome_api_action_respond(esphome_api_entity_t *action, bool success, const char *error_message,
                                const char *json)
{
    if (!s || !action || !s->call_conn || s->call_action != action || !pthread_equal(pthread_self(), s->call_thread)) {
        EA_LOGW("esphome_api_action_respond() outside the action's callback, ignored");
        return;
    }
    if (s->call_responded) {
        return;
    }
    s->call_responded = true;
    action_reply(s->call_conn, s->call_id, success, error_message, json);
}

typedef struct {
    uint8_t *base;
    size_t used;
    size_t size;
} ea_arena_t;

static void *arena_alloc(ea_arena_t *a, size_t size, size_t align)
{
    size_t start = (a->used + align - 1) & ~(align - 1);
    if (start > a->size || size > a->size - start) {
        return NULL;
    }
    a->used = start + size;
    return a->base + start;
}

static int32_t zigzag32(uint64_t value)
{
    uint32_t v = (uint32_t)value;
    return (int32_t)((v >> 1) ^ (0u - (v & 1)));
}

/* Decodes one ExecuteServiceArgument as the type the action declared. */
static bool action_decode_arg(ea_arena_t *a, int type, const uint8_t *data, size_t len,
                              esphome_api_action_value_t *out)
{
    static const uint8_t array_field[] = { 0, 0, 0, 0, 6, 7, 8, 9 };
    ea_pb_reader_t r;
    ea_pb_field_t f;
    out->type = (esphome_api_arg_type_t)type;
    out->s = "";

    uint32_t field = array_field[type];
    uint8_t wire = type == ESPHOME_API_ARG_FLOAT_ARRAY ? EA_WIRE_FIXED32
                   : type == ESPHOME_API_ARG_STRING_ARRAY ? EA_WIRE_LEN : EA_WIRE_VARINT;
    void *array = NULL;
    if (field) {
        size_t count = 0;
        ea_pb_reader_init(&r, data, len);
        while (ea_pb_next(&r, &f)) {
            count += f.number == field && f.wire == wire;
        }
        size_t item = type == ESPHOME_API_ARG_BOOL_ARRAY ? sizeof(bool)
                      : type == ESPHOME_API_ARG_STRING_ARRAY ? sizeof(char *) : 4;
        if (count) {
            array = arena_alloc(a, count * item, type == ESPHOME_API_ARG_STRING_ARRAY ? sizeof(char *) : item);
            if (!array) {
                return false;
            }
        }
        out->count = count;
    }

    size_t n = 0;
    ea_pb_reader_init(&r, data, len);
    while (ea_pb_next(&r, &f)) {
        if (field) {
            if (f.number != field || f.wire != wire) {
                continue;
            }
            if (type == ESPHOME_API_ARG_BOOL_ARRAY) {
                ((bool *)array)[n++] = f.value != 0;
            } else if (type == ESPHOME_API_ARG_INT_ARRAY) {
                ((int32_t *)array)[n++] = zigzag32(f.value);
            } else if (type == ESPHOME_API_ARG_FLOAT_ARRAY) {
                ((float *)array)[n++] = field_float(&f);
            }
        }
        if (f.wire == EA_WIRE_LEN && ((type == ESPHOME_API_ARG_STRING && f.number == 4) || (field == 9 && f.number == 9))) {
            char *text = arena_alloc(a, f.len + 1, 1);
            if (!text) {
                return false;
            }
            memcpy(text, f.data, f.len);
            text[f.len] = '\0';
            if (field) {
                ((const char **)array)[n++] = text;
            } else {
                out->s = text;
            }
        } else if (type == ESPHOME_API_ARG_BOOL && f.number == 1 && f.wire == EA_WIRE_VARINT) {
            out->b = f.value != 0;
        } else if (type == ESPHOME_API_ARG_INT && f.number == 5 && f.wire == EA_WIRE_VARINT) {
            out->i = zigzag32(f.value);
        } else if (type == ESPHOME_API_ARG_INT && f.number == 2 && f.wire == EA_WIRE_VARINT) {
            out->i = (int32_t)(uint32_t)f.value; /* clients older than API 1.3 */
        } else if (type == ESPHOME_API_ARG_FLOAT && f.number == 3 && f.wire == EA_WIRE_FIXED32) {
            out->f = field_float(&f);
        }
    }
    switch (type) {
    case ESPHOME_API_ARG_BOOL_ARRAY:
        out->bools = array;
        break;
    case ESPHOME_API_ARG_INT_ARRAY:
        out->ints = array;
        break;
    case ESPHOME_API_ARG_FLOAT_ARRAY:
        out->floats = array;
        break;
    case ESPHOME_API_ARG_STRING_ARRAY:
        out->strings = array;
        break;
    default:
        break;
    }
    return true;
}

static void handle_execute_service(ea_conn_t *c, const uint8_t *data, size_t len)
{
    uint32_t key = 0;
    uint32_t call_id = 0;
    bool wants_response = false;
    size_t sent = 0;
    ea_pb_reader_t r;
    ea_pb_field_t f;
    ea_pb_reader_init(&r, data, len);
    while (ea_pb_next(&r, &f)) {
        if (f.number == 1 && f.wire == EA_WIRE_FIXED32) {
            key = (uint32_t)f.value;
        } else if (f.number == 2 && f.wire == EA_WIRE_LEN) {
            sent++;
        } else if (f.number == 3 && f.wire == EA_WIRE_VARINT) {
            call_id = (uint32_t)f.value;
        } else if (f.number == 4 && f.wire == EA_WIRE_VARINT) {
            wants_response = f.value != 0;
        }
    }
    esphome_api_entity_t *e = find_entity(EA_ACTION, key);
    if (!e) {
        action_reply(c, call_id, false, "unknown action", NULL);
        return;
    }
    if (sent != e->arg_count) {
        EA_LOGW("action \"%s\" takes %u arguments, got %u", e->object_id, (unsigned)e->arg_count, (unsigned)sent);
        action_reply(c, call_id, false, "wrong number of arguments", NULL);
        return;
    }

    /*
     * The values and what they point to live in one block for the length of
     * the call. Nothing decodes to more than eight times its size on the wire.
     */
    size_t values_size = ESPHOME_API_ACTION_MAX_ARGS * sizeof(esphome_api_action_value_t);
    ea_arena_t arena = { .size = values_size + 8 * len + 64 };
    arena.base = calloc(1, arena.size);
    esphome_api_action_value_t *values = arena.base ? arena_alloc(&arena, values_size, 1) : NULL;
    bool ok = values != NULL;
    size_t n = 0;
    ea_pb_reader_init(&r, data, len);
    while (ok && ea_pb_next(&r, &f)) {
        if (f.number == 2 && f.wire == EA_WIRE_LEN) {
            ok = action_decode_arg(&arena, e->arg_types[n], f.data, f.len, &values[n]);
            n++;
        }
    }
    if (!ok) {
        EA_LOGE("out of memory for the arguments of action \"%s\"", e->object_id);
        action_reply(c, call_id, false, "out of memory", NULL);
        free(arena.base);
        return;
    }

    s->call_conn = c;
    s->call_action = e;
    s->call_id = call_id;
    s->call_responded = false;
    s->call_thread = pthread_self();
    if (e->cb.on_action) {
        esphome_api_action_call_t call = { .args = values, .arg_count = n, .wants_response = wants_response };
        e->cb.on_action(e, &call, e->ctx);
    }
    s->call_conn = NULL;
    if (!s->call_responded && c->fd >= 0) {
        action_reply(c, call_id, true, NULL, NULL);
    }
    free(arena.base);
}

/* --------------------------------------------------------- Home Assistant */

static ea_ha_sub_t *ha_sub_first(void)
{
    pthread_mutex_lock(&s_lock);
    ea_ha_sub_t *sub = s->ha_subs;
    pthread_mutex_unlock(&s_lock);
    return sub;
}

static ea_ha_sub_t *ha_sub_next(const ea_ha_sub_t *sub)
{
    pthread_mutex_lock(&s_lock);
    ea_ha_sub_t *next = sub->next;
    pthread_mutex_unlock(&s_lock);
    return next;
}

static void handle_ha_state(const uint8_t *data, size_t len)
{
    /* Three strings out of a message of at most EA_RX_BUF bytes fit the scratch buffer. */
    char *text = (char *)s->scratch;
    const char *part[3] = { "", "", "" }; /* entity id, state, attribute */
    size_t used = 0;
    ea_pb_reader_t r;
    ea_pb_field_t f;
    ea_pb_reader_init(&r, data, len);
    while (ea_pb_next(&r, &f)) {
        if (f.number >= 1 && f.number <= 3 && f.wire == EA_WIRE_LEN && used + f.len + 1 <= sizeof(s->scratch)) {
            memcpy(text + used, f.data, f.len);
            text[used + f.len] = '\0';
            part[f.number - 1] = text + used;
            used += f.len + 1;
        }
    }
    for (ea_ha_sub_t *sub = ha_sub_first(); sub; sub = ha_sub_next(sub)) {
        if (strcmp(sub->entity_id, part[0]) == 0 && strcmp(sub->attribute, part[2]) == 0) {
            sub->on_state(part[0], part[2], part[1], sub->ctx);
        }
    }
}

/* Tells a client about the state subscriptions it has not heard of yet. */
static void conn_service_ha_states(ea_conn_t *c)
{
    size_t index = 0;
    for (ea_ha_sub_t *sub = ha_sub_first(); sub; sub = ha_sub_next(sub), index++) {
        if (index < c->ha_state_index) {
            continue;
        }
        ea_pb_writer_t w;
        ea_pb_writer_init(&w, s->scratch, sizeof(s->scratch));
        ea_pb_put_string(&w, 1, sub->entity_id);
        ea_pb_put_string(&w, 2, sub->attribute);
        if (!conn_send_writer(c, MSG_HA_STATE_SUBSCRIPTION, &w)) {
            return; /* transmit buffer full; the rest on the next pass */
        }
        c->ha_state_index = index + 1;
    }
}

/* Sends the queued actions and events to the clients that take them. */
static void ha_calls_drain(void)
{
    pthread_mutex_lock(&s_lock);
    ea_ha_call_t *call = s->ha_calls;
    s->ha_calls = NULL;
    s->ha_calls_end = &s->ha_calls;
    s->ha_call_count = 0;
    pthread_mutex_unlock(&s_lock);
    while (call) {
        for (size_t i = 0; i < CONFIG_ESPHOME_API_MAX_CLIENTS; i++) {
            ea_conn_t *c = &s->conns[i];
            if (c->fd < 0 || !c->ha_actions || c->closing) {
                continue;
            }
            if (conn_tx_free(c) < call->len + EA_FRAME_OVERHEAD) {
                conn_flush(c);
            }
            if (c->fd >= 0 && !conn_send(c, MSG_HA_ACTION_REQUEST, call->data, call->len)) {
                EA_LOGW("client is behind, Home Assistant action dropped");
            }
        }
        ea_ha_call_t *next = call->next;
        free(call);
        call = next;
    }
}

/* ------------------------------------------------------------------- time */

static void handle_time_response(const uint8_t *data, size_t len)
{
    uint32_t epoch = 0;
    char timezone[64] = "";
    ea_pb_reader_t r;
    ea_pb_field_t f;
    ea_pb_reader_init(&r, data, len);
    while (ea_pb_next(&r, &f)) {
        if (f.number == 1 && f.wire == EA_WIRE_FIXED32) {
            epoch = (uint32_t)f.value;
        } else if (f.number == 2 && f.wire == EA_WIRE_LEN && f.len < sizeof(timezone)) {
            memcpy(timezone, f.data, f.len);
            timezone[f.len] = '\0';
        }
    }
    if (!epoch) {
        return;
    }
    if (s->sync_clock) {
        ea_platform_set_clock(epoch, timezone);
    }
    if (s->on_clock) {
        s->on_clock(epoch, timezone, s->clock_ctx);
    }
}

static void handle_message(ea_conn_t *c, uint32_t type, const uint8_t *data, size_t len)
{
    switch (type) {
    case MSG_HELLO_REQUEST:
        handle_hello(c, data, len);
        return;
    case MSG_DISCONNECT_REQUEST:
        conn_reply(c, MSG_DISCONNECT_RESPONSE, NULL);
        c->closing = true;
        return;
    case MSG_DISCONNECT_RESPONSE:
        conn_close(c);
        return;
    case MSG_PING_REQUEST:
        conn_reply(c, MSG_PING_RESPONSE, NULL);
        return;
    case MSG_PING_RESPONSE:
        return;
    default:
        break;
    }

    if (!c->hello) {
        EA_LOGW("message %u before hello, closing", (unsigned)type);
        conn_close(c);
        return;
    }

    switch (type) {
    case MSG_AUTH_REQUEST:
        /* No password support; an empty response means "accepted". */
        conn_reply(c, MSG_AUTH_RESPONSE, NULL);
        break;
    case MSG_DEVICE_INFO_REQUEST:
        handle_device_info(c);
        break;
    case MSG_DEVICE_CAPABILITIES_REQUEST:
        conn_reply(c, MSG_DEVICE_CAPABILITIES_RESPONSE, NULL);
        break;
    case MSG_LIST_ENTITIES_REQUEST:
        c->listing = true;
        c->list_index = 0;
        break;
    case MSG_SUBSCRIBE_STATES_REQUEST: {
        uint32_t bit = 1u << (uint32_t)(c - s->conns);
        pthread_mutex_lock(&s_lock);
        for (size_t i = 0; i < s->entity_count; i++) {
            if (s->entities[i]->type == EA_EVENT) {
                s->entities[i]->dirty &= ~bit; /* an event fired before this client came is not for it */
            } else if (s->entities[i]->type != EA_BUTTON && s->entities[i]->type != EA_CAMERA &&
                       s->entities[i]->type != EA_ACTION) {
                s->entities[i]->dirty |= bit;
            }
        }
        if (!c->listed) {
            c->known = s->entity_count; /* a client that subscribes without listing gets everything */
        }
        pthread_mutex_unlock(&s_lock);
        c->subscribed = true;
        break;
    }
    case MSG_SWITCH_COMMAND:
        handle_command(EA_SWITCH, data, len);
        break;
    case MSG_NUMBER_COMMAND:
        handle_command(EA_NUMBER, data, len);
        break;
    case MSG_BUTTON_COMMAND:
        handle_command(EA_BUTTON, data, len);
        break;
    case MSG_SELECT_COMMAND:
        handle_select_command(data, len);
        break;
    case MSG_LIGHT_COMMAND:
        handle_light_command(data, len);
        break;
    case MSG_COVER_COMMAND:
        handle_cover_command(data, len);
        break;
    case MSG_VALVE_COMMAND:
        handle_valve_command(data, len);
        break;
    case MSG_CLIMATE_COMMAND:
        handle_climate_command(data, len);
        break;
    case MSG_FAN_COMMAND:
        handle_fan_command(data, len);
        break;
    case MSG_LOCK_COMMAND:
        handle_string_command(EA_LOCK, data, len);
        break;
    case MSG_TEXT_COMMAND:
        handle_string_command(EA_TEXT, data, len);
        break;
    case MSG_ALARM_COMMAND:
        handle_string_command(EA_ALARM, data, len);
        break;
    case MSG_DATE_COMMAND:
        handle_numeric_command(EA_DATE, data, len);
        break;
    case MSG_TIME_COMMAND:
        handle_numeric_command(EA_TIME, data, len);
        break;
    case MSG_DATETIME_COMMAND:
        handle_numeric_command(EA_DATETIME, data, len);
        break;
    case MSG_UPDATE_COMMAND:
        handle_numeric_command(EA_UPDATE, data, len);
        break;
    case MSG_SIREN_COMMAND:
        handle_siren_command(data, len);
        break;
    case MSG_WATER_HEATER_COMMAND:
        handle_water_heater_command(data, len);
        break;
    case MSG_MEDIA_PLAYER_COMMAND:
        handle_media_player_command(data, len);
        break;
    case MSG_CAMERA_IMAGE_REQUEST:
        handle_camera_request(c, data, len);
        break;
    case MSG_SUBSCRIBE_LOGS_REQUEST: {
        ea_pb_reader_t r;
        ea_pb_field_t f;
        int level = 0;
        ea_pb_reader_init(&r, data, len);
        while (ea_pb_next(&r, &f)) {
            if (f.number == 1 && f.wire == EA_WIRE_VARINT) {
                level = f.value > ESPHOME_API_LOG_VERY_VERBOSE ? ESPHOME_API_LOG_VERY_VERBOSE : (int)f.value;
            }
        }
        c->log_level = level;
        log_level_update();
        break;
    }
    case MSG_EXECUTE_SERVICE_REQUEST:
        handle_execute_service(c, data, len);
        break;
    case MSG_GET_TIME_RESPONSE:
        handle_time_response(data, len);
        break;
    case MSG_SUBSCRIBE_HA_ACTIONS:
        if (!c->ha_actions) {
            c->ha_actions = true;
            pthread_mutex_lock(&s_lock);
            s->ha_action_clients++;
            pthread_mutex_unlock(&s_lock);
        }
        break;
    case MSG_SUBSCRIBE_HA_STATES:
        c->ha_states = true;
        c->ha_state_index = 0;
        break;
    case MSG_HA_STATE:
        handle_ha_state(data, len);
        break;
    default:
        break; /* nothing else is implemented */
    }
}

/* ------------------------------------------------------------- receive path */

static void conn_consume(ea_conn_t *c, size_t n)
{
    memmove(c->rx, c->rx + n, c->rx_len - n);
    c->rx_len -= n;
}

/* Each frame handler returns true if it consumed a frame and more may follow. */
static bool plain_frame(ea_conn_t *c)
{
    if (c->rx[0] != 0x00) {
        EA_LOGW("bad frame preamble, closing");
        conn_close(c);
        return false;
    }
    uint64_t size, type;
    int n1 = ea_varint_decode(c->rx + 1, c->rx_len - 1, &size);
    if (n1 == 0) {
        return false;
    }
    int n2 = n1 > 0 ? ea_varint_decode(c->rx + 1 + n1, c->rx_len - 1 - (size_t)n1, &type) : -1;
    if (n2 == 0) {
        return false;
    }
    if (n1 < 0 || n2 < 0 || size > 0x100000 || type > 0xFFFF) {
        EA_LOGW("malformed frame header, closing");
        conn_close(c);
        return false;
    }
    size_t header = 1 + (size_t)n1 + (size_t)n2;
    if (size > EA_RX_BUF - header) {
        /* Nothing this server understands is that large: discard it. */
        conn_consume(c, header);
        c->skip = (size_t)size;
        return true;
    }
    if (c->rx_len < header + size) {
        return false;
    }
    handle_message(c, (uint32_t)type, c->rx + header, (size_t)size);
    if (c->fd < 0) {
        return false;
    }
    conn_consume(c, header + (size_t)size);
    return true;
}

#if EA_NOISE
static bool noise_frame(ea_conn_t *c)
{
    if (c->rx[0] != 0x01) {
        EA_LOGW("bad frame preamble, closing");
        conn_close(c);
        return false;
    }
    if (c->rx_len < 3) {
        return false;
    }
    size_t size = ((size_t)c->rx[1] << 8) | c->rx[2];
    if (size > EA_RX_BUF - 3) {
        if (c->phase != EA_PHASE_NOISE_DATA) {
            EA_LOGW("oversized handshake frame, closing");
            conn_close(c);
            return false;
        }
        /* Discard it unread; it still used up a nonce. */
        conn_consume(c, 3);
        c->skip = size;
        c->nonce_rx++;
        return true;
    }
    if (c->rx_len < 3 + size) {
        return false;
    }
    const uint8_t *frame = c->rx + 3;

    switch (c->phase) {
    case EA_PHASE_NOISE_HELLO: {
        /* Reply: chosen protocol (0x01), node name and MAC, both NUL-terminated. */
        char hello[80];
        char mac[13];
        ea_mac_compact(s->device.mac_address, mac);
        int n = snprintf(hello, sizeof(hello), "%.63s%c%s", s->device.name, '\0', mac);
        if (ea_noise_prologue(frame, size, c->key_rx) != 0 || !conn_send_noise_raw(c, 0x01, hello, (size_t)n + 1)) {
            conn_close(c);
            return false;
        }
        c->phase = EA_PHASE_NOISE_HANDSHAKE;
        break;
    }
    case EA_PHASE_NOISE_HANDSHAKE: {
        uint8_t h[32];
        uint8_t reply[EA_NOISE_MSG2_LEN];
        memcpy(h, c->key_rx, sizeof(h));
        if (size < 1 || frame[0] != 0x00 ||
            ea_noise_respond(h, s->device.psk, frame + 1, size - 1, reply, c->key_rx, c->key_tx) != 0) {
            static const char reason[] = "Handshake MAC failure";
            EA_LOGW("handshake failed: the client's encryption key does not match");
            conn_send_noise_raw(c, 0x01, reason, sizeof(reason) - 1);
            c->closing = true;
            return false;
        }
        if (!conn_send_noise_raw(c, 0x00, reply, sizeof(reply))) {
            conn_close(c);
            return false;
        }
        c->nonce_rx = c->nonce_tx = 0;
        c->phase = EA_PHASE_NOISE_DATA;
        break;
    }
    default: {
        if (ea_crypto_aead_decrypt(c->key_rx, c->nonce_rx, NULL, 0, frame, size, s->rx_plain) != 0) {
            EA_LOGW("frame failed to decrypt, closing");
            conn_close(c);
            return false;
        }
        c->nonce_rx++;
        size_t plain_len = size - EA_AEAD_TAG_LEN;
        const uint8_t *p = s->rx_plain;
        size_t len = plain_len >= 4 ? ((size_t)p[2] << 8) | p[3] : 0;
        if (plain_len < 4 || len > plain_len - 4) {
            EA_LOGW("malformed frame, closing");
            conn_close(c);
            return false;
        }
        handle_message(c, ((uint32_t)p[0] << 8) | p[1], p + 4, len);
        if (c->fd < 0) {
            return false;
        }
        break;
    }
    }
    conn_consume(c, 3 + size);
    return true;
}
#endif

/* Decides between plaintext and Noise from the first byte of a connection. */
static bool conn_pick_transport(ea_conn_t *c)
{
    uint8_t first = c->rx[0];
    if (first == 0x00 && !s->device.encrypted) {
        c->phase = EA_PHASE_PLAIN;
        return true;
    }
#if EA_NOISE
    if (first == 0x01 && s->device.encrypted) {
        c->phase = EA_PHASE_NOISE_HELLO;
        return true;
    }
    if (first == 0x00) {
        /* A Noise-framed refusal is how a plaintext client learns that it needs a key. */
        static const char reason[] = "Bad indicator byte";
        EA_LOGW("client connected without encryption, refusing");
        conn_send_noise_raw(c, 0x01, reason, sizeof(reason) - 1);
        c->closing = true;
        return false;
    }
#endif
    if (first == 0x01) {
        /* Any plaintext frame tells an encrypting client that this device has no key set. */
        EA_LOGW("client expects encryption, but no key is configured; refusing");
        conn_send(c, MSG_DISCONNECT_REQUEST, NULL, 0);
        c->closing = true;
        return false;
    }
    EA_LOGW("bad frame preamble, closing");
    conn_close(c);
    return false;
}

static void conn_process_rx(ea_conn_t *c)
{
    while (c->fd >= 0 && !c->closing) {
        if (c->skip) {
            size_t n = c->skip < c->rx_len ? c->skip : c->rx_len;
            conn_consume(c, n);
            c->skip -= n;
            if (c->skip) {
                return;
            }
        }
        if (c->rx_len == 0) {
            return;
        }
        if (c->phase == EA_PHASE_NEW && !conn_pick_transport(c)) {
            return;
        }
        bool more;
#if EA_NOISE
        more = c->phase == EA_PHASE_PLAIN ? plain_frame(c) : noise_frame(c);
#else
        more = plain_frame(c);
#endif
        if (!more) {
            return;
        }
    }
}

static void conn_read(ea_conn_t *c)
{
    if (c->closing) {
        c->rx_len = 0; /* nothing more is handled; make room so that a full buffer does not read as end of stream */
    }
    ssize_t n = recv(c->fd, c->rx + c->rx_len, EA_RX_BUF - c->rx_len, 0);
    if (n > 0) {
        c->rx_len += (size_t)n;
        c->last_rx_ms = now_ms();
        c->ping_sent = false;
        conn_process_rx(c);
    } else if (n == 0 || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
        conn_close(c);
    }
}

/* ---------------------------------------------------------- periodic work */

static bool conn_wants_image(const ea_conn_t *c, int64_t now)
{
    return c->fd >= 0 && (now < c->cam_single_until || now < c->cam_stream_until);
}

/* Picks up a waiting camera image if the client asked for one, and sends some of it. */
static void conn_service_camera(ea_conn_t *c, int64_t now)
{
    if (!c->cam_frame && conn_wants_image(c, now)) {
        uint32_t bit = 1u << (uint32_t)(c - s->conns);
        pthread_mutex_lock(&s_lock);
        for (size_t i = 0; i < c->known; i++) {
            esphome_api_entity_t *e = s->entities[i];
            if (e->type == EA_CAMERA && e->frame && (e->dirty & bit) && !e->removed) {
                e->dirty &= ~bit;
                e->frame->refs++;
                c->cam_frame = e->frame;
                c->cam_offset = 0;
                c->cam_key = e->key;
                c->cam_single_until = 0;
                break;
            }
        }
        pthread_mutex_unlock(&s_lock);
    }
    /* The image cannot change while this connection holds a reference, so no lock is needed to read it. */
    for (int i = 0; i < EA_CAMERA_CHUNKS_PER_PASS && c->cam_frame; i++) {
        if (conn_tx_free(c) < EA_MSG_MAX + EA_FRAME_OVERHEAD) {
            conn_flush(c); /* closing the connection also drops cam_frame */
            if (c->fd < 0 || conn_tx_free(c) < EA_MSG_MAX + EA_FRAME_OVERHEAD) {
                break;
            }
        }
        const ea_frame_t *frame = c->cam_frame;
        size_t n = frame->len - c->cam_offset;
        if (n > EA_CAMERA_CHUNK) {
            n = EA_CAMERA_CHUNK;
        }
        bool done = c->cam_offset + n == frame->len;
        ea_pb_writer_t w;
        ea_pb_writer_init(&w, s->scratch, sizeof(s->scratch));
        ea_pb_put_fixed32(&w, 1, c->cam_key);
        ea_pb_put_bytes(&w, 2, frame->data + c->cam_offset, n);
        ea_pb_put_bool(&w, 3, done);
        if (!conn_send_writer(c, MSG_CAMERA_IMAGE, &w)) {
            break;
        }
        c->cam_offset += n;
        if (done) {
            pthread_mutex_lock(&s_lock);
            frame_unref(c->cam_frame);
            pthread_mutex_unlock(&s_lock);
            c->cam_frame = NULL;
        }
    }
}

/* Drops camera images nobody is waiting for. Runs after every connection has had its turn. */
static void camera_cleanup(int64_t now)
{
    uint32_t waiting = 0;
    for (size_t i = 0; i < CONFIG_ESPHOME_API_MAX_CLIENTS; i++) {
        if (conn_wants_image(&s->conns[i], now)) {
            waiting |= 1u << i;
        }
    }
    pthread_mutex_lock(&s_lock);
    s->camera_wanted = waiting != 0;
    for (size_t i = 0; i < s->entity_count; i++) {
        esphome_api_entity_t *e = s->entities[i];
        if (e->type == EA_CAMERA && e->frame) {
            e->dirty &= waiting;
            if (!e->dirty) {
                frame_unref(e->frame);
                e->frame = NULL;
            }
        }
    }
    pthread_mutex_unlock(&s_lock);
}

static void log_send(int level, const uint8_t *text, size_t len)
{
    for (size_t i = 0; i < CONFIG_ESPHOME_API_MAX_CLIENTS; i++) {
        ea_conn_t *c = &s->conns[i];
        if (c->fd >= 0 && c->hello && c->log_level >= level) {
            if (conn_tx_free(c) < len + 8 + EA_FRAME_OVERHEAD) {
                conn_flush(c); /* make room if the socket will take what is queued */
            }
            ea_pb_writer_t w;
            ea_pb_writer_init(&w, s->scratch, sizeof(s->scratch));
            ea_pb_put_varint_always(&w, 1, (uint64_t)level);
            ea_pb_put_bytes(&w, 3, text, len);
            conn_send_writer(c, MSG_SUBSCRIBE_LOGS_RESPONSE, &w); /* a client that is behind misses the line */
        }
    }
}

/* Moves the captured log lines out from under their lock, then sends them. */
static void log_drain(void)
{
    if (!s_log_level) {
        return;
    }
    pthread_mutex_lock(&s_log_lock);
    size_t len = s_log_len;
    unsigned dropped = s_log_dropped;
    memcpy(s_log_out, s_log_in, len);
    s_log_len = 0;
    s_log_dropped = 0;
    pthread_mutex_unlock(&s_log_lock);

    for (size_t at = 0; at + 3 <= len;) {
        size_t n = s_log_out[at + 1] | (size_t)s_log_out[at + 2] << 8;
        log_send(s_log_out[at], s_log_out + at + 3, n);
        at += 3 + n;
    }
    if (dropped) {
        char note[48];
        int n = snprintf(note, sizeof(note), "(%u log lines dropped)", dropped);
        log_send(ESPHOME_API_LOG_WARN, (const uint8_t *)note, (size_t)n);
    }
}

static void conn_service(ea_conn_t *c, int64_t now)
{
    if (c->fd < 0) {
        return;
    }
    ea_pb_writer_t w;
    uint32_t type = 0;

    if (c->listing) {
        size_t count = entity_count();
        while (c->list_index < count && conn_tx_free(c) >= EA_MSG_MAX + EA_FRAME_OVERHEAD) {
            const esphome_api_entity_t *e = s->entities[c->list_index++];
            pthread_mutex_lock(&s_lock);
            bool removed = e->removed;
            pthread_mutex_unlock(&s_lock);
            if (removed) {
                continue;
            }
            ea_pb_writer_init(&w, s->scratch, sizeof(s->scratch));
            encode_list_entity(&w, e, &type);
            conn_send_writer(c, type, &w);
        }
        if (c->list_index >= count && conn_send(c, MSG_LIST_ENTITIES_DONE, NULL, 0)) {
            c->listing = false;
            c->listed = true;
            c->known = c->list_index;
        }
    }

    if (c->subscribed) {
        uint32_t bit = 1u << (uint32_t)(c - s->conns);
        pthread_mutex_lock(&s_lock);
        for (size_t i = 0; i < c->known; i++) {
            esphome_api_entity_t *e = s->entities[i];
            if (!(e->dirty & bit) || e->type == EA_CAMERA) {
                continue;
            }
            if (e->removed) {
                e->dirty &= ~bit;
                continue;
            }
            if (!e->has_state && (e->type == EA_LIGHT || e->type == EA_COVER || e->type == EA_FAN ||
                                  e->type == EA_VALVE || e->type == EA_SIREN || e->type == EA_ALARM)) {
                e->dirty &= ~bit; /* these cannot say "no state yet", so say nothing */
                continue;
            }
            ea_pb_writer_init(&w, s->scratch, sizeof(s->scratch));
            encode_state(&w, e, &type);
            if (!conn_send_writer(c, type, &w)) {
                break; /* transmit buffer full; retry on the next pass */
            }
            e->dirty &= ~bit;
        }
        pthread_mutex_unlock(&s_lock);
    }

    if (c->time_at && now >= c->time_at && c->hello && !c->closing && (s->sync_clock || s->on_clock) &&
        conn_send(c, MSG_GET_TIME_REQUEST, NULL, 0)) {
        c->time_at = EA_TIME_SYNC_MS ? now + EA_TIME_SYNC_MS : 0;
    }

    if (c->ha_states && !c->closing) {
        conn_service_ha_states(c);
    }
    conn_service_camera(c, now);
    conn_flush(c);
    if (c->fd < 0) {
        return;
    }

    if (c->closing && c->tx_len == 0) {
        conn_close(c);
    } else if (c->tx_len > 0 && now - c->last_tx_progress_ms > EA_TX_STALL_MS) {
        EA_LOGW("client stopped reading, closing");
        conn_close(c);
    } else if (now - c->last_rx_ms > EA_CLIENT_TIMEOUT_MS) {
        EA_LOGW("client timed out, closing");
        conn_close(c);
    } else if (now - c->last_rx_ms > EA_KEEPALIVE_MS && !c->ping_sent) {
        c->ping_sent = conn_send(c, MSG_PING_REQUEST, NULL, 0);
    }
}

static void set_nonblocking(int fd)
{
    int flags = fcntl(fd, F_GETFL, 0);
    fcntl(fd, F_SETFL, (flags < 0 ? 0 : flags) | O_NONBLOCK);
}

static void accept_client(void)
{
    int fd = accept(s->listen_fd, NULL, NULL);
    if (fd < 0) {
        return;
    }
    ea_conn_t *c = NULL;
    for (size_t i = 0; i < CONFIG_ESPHOME_API_MAX_CLIENTS; i++) {
        if (s->conns[i].fd < 0) {
            c = &s->conns[i];
            break;
        }
    }
    if (!c) {
        EA_LOGW("too many clients, rejecting connection");
        close(fd);
        return;
    }
    int one = 1;
    set_nonblocking(fd);
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
#ifdef SO_NOSIGPIPE
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
    memset(c, 0, sizeof(*c));
    c->fd = fd;
    c->last_rx_ms = c->last_tx_progress_ms = now_ms();
}

static void entity_free(esphome_api_entity_t *e);

/*
 * Frees the removed entities and closes the gaps they leave. Caller holds
 * s_lock, and no connection may be relying on positions in the table.
 */
static void entities_compact(void)
{
    size_t kept = 0;
    for (size_t i = 0; i < s->entity_count; i++) {
        esphome_api_entity_t *e = s->entities[i];
        if (e->removed) {
            frame_unref(e->frame); /* a connection may still be sending it */
            e->frame = NULL;
            entity_free(e);
        } else {
            s->entities[kept++] = e;
        }
    }
    s->entity_count = kept;
}

static void *server_thread(void *arg)
{
    (void)arg;
    for (;;) {
        fd_set readfds, writefds;
        FD_ZERO(&readfds);
        FD_ZERO(&writefds);
        FD_SET(s->listen_fd, &readfds);
        int max_fd = s->listen_fd;
        for (size_t i = 0; i < CONFIG_ESPHOME_API_MAX_CLIENTS; i++) {
            ea_conn_t *c = &s->conns[i];
            if (c->fd < 0) {
                continue;
            }
            FD_SET(c->fd, &readfds);
            if (c->tx_len > 0) {
                FD_SET(c->fd, &writefds);
            }
            if (c->fd > max_fd) {
                max_fd = c->fd;
            }
        }
        struct timeval tv = {
            .tv_sec = CONFIG_ESPHOME_API_POLL_INTERVAL_MS / 1000,
            .tv_usec = (CONFIG_ESPHOME_API_POLL_INTERVAL_MS % 1000) * 1000,
        };
        int ready = select(max_fd + 1, &readfds, &writefds, NULL, &tv);
        if (ready < 0 && errno != EINTR) {
            EA_LOGE("select failed: errno %d", errno);
            usleep(100000);
            continue;
        }
        if (ready > 0) {
            for (size_t i = 0; i < CONFIG_ESPHOME_API_MAX_CLIENTS; i++) {
                ea_conn_t *c = &s->conns[i];
                if (c->fd >= 0 && FD_ISSET(c->fd, &readfds)) {
                    conn_read(c);
                }
            }
            if (FD_ISSET(s->listen_fd, &readfds)) {
                accept_client();
            }
        }
        int64_t now = now_ms();
        log_drain();
        ha_calls_drain();
        for (size_t i = 0; i < CONFIG_ESPHOME_API_MAX_CLIENTS; i++) {
            conn_service(&s->conns[i], now);
        }
        camera_cleanup(now);

        pthread_mutex_lock(&s_lock);
        bool relist = s->relist_at && now >= s->relist_at;
        if (relist) {
            s->relist_at = 0;
        }
        pthread_mutex_unlock(&s_lock);
        if (relist) {
            /* Clients only read the entity list when they connect. */
            for (size_t i = 0; i < CONFIG_ESPHOME_API_MAX_CLIENTS; i++) {
                ea_conn_t *c = &s->conns[i];
                if (c->fd >= 0 && c->hello && !c->closing) {
                    EA_LOGI("entity list changed, asking client to reconnect");
                    conn_send(c, MSG_DISCONNECT_REQUEST, NULL, 0);
                    c->closing = true;
                }
                /* Positions in the entity table are about to change. */
                c->listing = false;
                c->subscribed = false;
                c->list_index = 0;
                c->known = 0;
            }
            pthread_mutex_lock(&s_lock);
            entities_compact();
            pthread_mutex_unlock(&s_lock);
        }
    }
    return NULL;
}

/* -------------------------------------------------------------- public API */

static void state_free(ea_state_t *st)
{
    ea_device_t *d = &st->device;
    free(d->name);
    free(d->friendly_name);
    free(d->mac_address);
    free(d->manufacturer);
    free(d->model);
    free(d->project_name);
    free(d->project_version);
    free(d->suggested_area);
    free(d->esphome_version);
    free(st);
}

int esphome_api_init(const esphome_api_config_t *config)
{
    if (s || !config || !config->name || !*config->name) {
        return -1;
    }
    ea_state_t *st = calloc(1, sizeof(*st));
    if (!st) {
        return -1;
    }
    char mac[18];
    ea_platform_default_mac(mac);

    ea_device_t *d = &st->device;
    d->name = dup_or_empty(config->name);
    d->friendly_name = dup_or_empty(config->friendly_name);
    d->mac_address = dup_or_empty(config->mac_address ? config->mac_address : mac);
    d->manufacturer = dup_or_empty(config->manufacturer);
    d->model = dup_or_empty(config->model);
    d->project_name = dup_or_empty(config->project_name);
    d->project_version = dup_or_empty(config->project_version);
    d->suggested_area = dup_or_empty(config->suggested_area);
    d->esphome_version = dup_or_empty(config->esphome_version ? config->esphome_version : EA_DEFAULT_ESPHOME_VERSION);
    d->port = config->port ? config->port : ESPHOME_API_DEFAULT_PORT;
    if (config->encryption_key) {
#if EA_NOISE
        uint8_t key[33];
        if (ea_base64_decode(config->encryption_key, key, sizeof(key)) != 32) {
            EA_LOGE("encryption_key must be 32 bytes in base64");
            state_free(st);
            return -1;
        }
        if (ea_crypto_init() != 0) {
            EA_LOGE("crypto initialisation failed");
            state_free(st);
            return -1;
        }
        memcpy(d->psk, key, 32);
        d->encrypted = true;
#else
        EA_LOGE("encryption_key is set but ESPHOME_API_NOISE is disabled");
        state_free(st);
        return -1;
#endif
    }
    if (!d->name || !d->friendly_name || !d->mac_address || !d->manufacturer || !d->model || !d->project_name ||
        !d->project_version || !d->suggested_area || !d->esphome_version) {
        state_free(st);
        return -1;
    }
    st->ha_calls_end = &st->ha_calls;
    st->ha_subs_end = &st->ha_subs;
    st->sync_clock = config->sync_clock;
    st->on_clock = config->on_clock;
    st->clock_ctx = config->clock_ctx;
    st->listen_fd = -1;
    for (size_t i = 0; i < CONFIG_ESPHOME_API_MAX_CLIENTS; i++) {
        st->conns[i].fd = -1;
    }
    s = st;
    return 0;
}

static void entity_free(esphome_api_entity_t *e)
{
    free(e->name);
    free(e->object_id);
    free(e->icon);
    free(e->device_class);
    free(e->unit);
    if (e->light) {
        for (size_t i = 0; i < ESPHOME_API_LIGHT_MAX_EFFECTS; i++) {
            free(e->light->effects[i]);
        }
    }
    free(e->light);
    free(e->cover);
    if (e->climate) {
        for (size_t i = 0; i < ESPHOME_API_CLIMATE_MAX_CUSTOM; i++) {
            free(e->climate->custom_fan_modes[i]);
            free(e->climate->custom_presets[i]);
        }
    }
    free(e->climate);
    if (e->fan) {
        for (size_t i = 0; i < ESPHOME_API_FAN_MAX_PRESETS; i++) {
            free(e->fan->presets[i]);
        }
    }
    free(e->fan);
    free(e->update);
    free(e->water_heater);
    free(e->formats);
    free(e->frame);
    free(e->pattern);
    free(e->text);
    if (e->options) {
        for (size_t i = 0; i < ESPHOME_API_SELECT_MAX_OPTIONS; i++) {
            free(e->options[i]);
        }
    }
    free(e->options);
    free(e);
}

/* Builds an entity that is not visible to the server yet. */
static esphome_api_entity_t *entity_new(ea_entity_type_t type, const esphome_api_entity_config_t *config,
                                        const char *unit)
{
    if (!s || !config || !config->name || !*config->name) {
        return NULL;
    }
    esphome_api_entity_t *e = calloc(1, sizeof(*e));
    if (!e) {
        return NULL;
    }
    e->type = type;
    e->name = dup_or_empty(config->name);
    e->object_id = make_object_id(config->name);
    e->icon = dup_or_empty(config->icon);
    e->device_class = dup_or_empty(config->device_class);
    e->unit = dup_or_empty(unit);
    e->category = config->category;
    e->disabled_by_default = config->disabled_by_default;
    if (!e->name || !e->object_id || !e->icon || !e->device_class || !e->unit) {
        entity_free(e);
        return NULL;
    }
    e->key = fnv1_hash(e->object_id);
    return e;
}

/* Makes a fully built entity visible. Takes ownership; returns NULL on failure. */
static esphome_api_entity_t *entity_register(esphome_api_entity_t *e)
{
    if (!e) {
        return NULL;
    }
    /* An entity whose description does not fit a message could never be listed. */
    uint8_t *buf = malloc(EA_MSG_MAX);
    bool fits = false;
    if (buf) {
        ea_pb_writer_t w;
        uint32_t type = 0;
        ea_pb_writer_init(&w, buf, EA_MSG_MAX);
        encode_list_entity(&w, e, &type);
        fits = !w.overflow;
        free(buf);
    }
    if (!fits) {
        EA_LOGE("entity \"%s\": names and options take more than %d bytes together", e->name, EA_MSG_MAX);
        entity_free(e);
        return NULL;
    }
    bool clash = false;
    bool full = false;
    pthread_mutex_lock(&s_lock);
    for (size_t i = 0; i < s->entity_count && !clash; i++) {
        clash = s->entities[i]->type == e->type && s->entities[i]->key == e->key && !s->entities[i]->removed;
    }
    if (!clash) {
        full = s->entity_count >= CONFIG_ESPHOME_API_MAX_ENTITIES;
        if (!full) {
            s->entities[s->entity_count++] = e;
            if (s->started) {
                s->relist_at = now_ms() + EA_RELIST_DELAY_MS;
            }
        }
    }
    pthread_mutex_unlock(&s_lock);
    if (clash) {
        EA_LOGE("entity \"%s\" clashes with one of the same type and name", e->name);
    } else if (full) {
        EA_LOGE("entity table full (%d), raise ESPHOME_API_MAX_ENTITIES", CONFIG_ESPHOME_API_MAX_ENTITIES);
    } else {
        return e;
    }
    entity_free(e);
    return NULL;
}

/*
 * Copies up to max names into dst. With name_cap, names that would not fit a
 * command buffer of that size are refused. Returns false on failure; the
 * caller frees the entity, which frees what was copied.
 */
static bool copy_strings(char **dst, const char *const *src, size_t max, size_t name_cap)
{
    for (size_t i = 0; i < max && src[i]; i++) {
        if (name_cap && strlen(src[i]) >= name_cap) {
            EA_LOGE("name \"%s\" is too long (limit %u bytes)", src[i], (unsigned)(name_cap - 1));
            return false;
        }
        dst[i] = strdup(src[i]);
        if (!dst[i]) {
            return false;
        }
    }
    return true;
}

#define EA_HA_CALLS_MAX 8 /* actions and events waiting for the server thread */

static void put_ha_fields(ea_pb_writer_t *w, uint32_t field, const esphome_api_ha_field_t *list, size_t count,
                          uint8_t *tmp)
{
    for (size_t i = 0; list && i < count; i++) {
        ea_pb_writer_t sub;
        ea_pb_writer_init(&sub, tmp, EA_MSG_MAX);
        ea_pb_put_string(&sub, 1, list[i].key ? list[i].key : "");
        ea_pb_put_string(&sub, 2, list[i].value ? list[i].value : "");
        if (sub.overflow) {
            w->overflow = true;
            return;
        }
        ea_pb_put_bytes(w, field, sub.buf, sub.len);
    }
}

int esphome_api_homeassistant_call(const esphome_api_ha_call_t *call)
{
    if (!s || !call || !call->name || !*call->name) {
        return -1;
    }
    pthread_mutex_lock(&s_lock);
    bool wanted = s->ha_action_clients > 0 && s->ha_call_count < EA_HA_CALLS_MAX;
    pthread_mutex_unlock(&s_lock);
    if (!wanted) {
        return -1;
    }
    ea_ha_call_t *node = malloc(sizeof(*node) + EA_MSG_MAX);
    uint8_t *tmp = malloc(EA_MSG_MAX);
    if (!node || !tmp) {
        free(node);
        free(tmp);
        return -1;
    }
    ea_pb_writer_t w;
    ea_pb_writer_init(&w, node->data, EA_MSG_MAX);
    ea_pb_put_string(&w, 1, call->name);
    put_ha_fields(&w, 2, call->data, call->data_count, tmp);
    put_ha_fields(&w, 3, call->templates, call->template_count, tmp);
    put_ha_fields(&w, 4, call->variables, call->variable_count, tmp);
    ea_pb_put_bool(&w, 5, call->is_event);
    free(tmp);
    if (w.overflow) {
        EA_LOGE("Home Assistant call \"%s\" does not fit in %d bytes", call->name, EA_MSG_MAX);
        free(node);
        return -1;
    }
    node->next = NULL;
    node->len = w.len;
    ea_ha_call_t *fit = realloc(node, sizeof(*node) + w.len);
    if (fit) {
        node = fit;
    }
    pthread_mutex_lock(&s_lock);
    *s->ha_calls_end = node;
    s->ha_calls_end = &node->next;
    s->ha_call_count++;
    pthread_mutex_unlock(&s_lock);
    return 0;
}

int esphome_api_homeassistant_subscribe(const char *entity_id, const char *attribute, esphome_api_ha_state_cb_t on_state,
                                        void *ctx)
{
    if (!s || !entity_id || !*entity_id || !on_state || strlen(entity_id) > 255 ||
        (attribute && strlen(attribute) > 127)) {
        return -1;
    }
    ea_ha_sub_t *sub = calloc(1, sizeof(*sub));
    if (sub) {
        sub->entity_id = strdup(entity_id);
        sub->attribute = dup_or_empty(attribute);
    }
    if (!sub || !sub->entity_id || !sub->attribute) {
        if (sub) {
            free(sub->entity_id);
            free(sub->attribute);
        }
        free(sub);
        return -1;
    }
    sub->on_state = on_state;
    sub->ctx = ctx;
    pthread_mutex_lock(&s_lock);
    *s->ha_subs_end = sub;
    s->ha_subs_end = &sub->next;
    pthread_mutex_unlock(&s_lock);
    return 0;
}

void esphome_api_remove(esphome_api_entity_t *entity)
{
    if (!s || !entity) {
        return;
    }
    pthread_mutex_lock(&s_lock);
    if (!entity->removed) {
        entity->removed = true;
        if (s->started) {
            s->relist_at = now_ms() + EA_RELIST_DELAY_MS;
        } else {
            entities_compact(); /* no server thread yet, so nothing else can be using it */
        }
    }
    pthread_mutex_unlock(&s_lock);
}

esphome_api_entity_t *esphome_api_add_action(const esphome_api_action_config_t *config)
{
    esphome_api_entity_t *e =
        config ? entity_new(EA_ACTION, &(esphome_api_entity_config_t){ .name = config->name }, NULL) : NULL;
    if (!e) {
        return NULL;
    }
    const char *names[ESPHOME_API_ACTION_MAX_ARGS + 1] = { NULL };
    for (size_t i = 0; i < ESPHOME_API_ACTION_MAX_ARGS && config->args[i].name; i++) {
        if ((unsigned)config->args[i].type > ESPHOME_API_ARG_STRING_ARRAY) {
            EA_LOGE("action \"%s\": argument \"%s\" has an unknown type", e->name, config->args[i].name);
            entity_free(e);
            return NULL;
        }
        names[i] = config->args[i].name;
        e->arg_types[i] = (uint8_t)config->args[i].type;
        e->arg_count++;
    }
    e->options = calloc(ESPHOME_API_SELECT_MAX_OPTIONS, sizeof(char *));
    e->pattern = dup_or_empty(config->description);
    if (!e->options || !e->pattern || !copy_strings(e->options, names, ESPHOME_API_ACTION_MAX_ARGS, 48)) {
        entity_free(e);
        return NULL;
    }
    e->features = (uint32_t)config->response;
    e->cb.on_action = config->on_call;
    e->ctx = config->ctx;
    return entity_register(e);
}

esphome_api_entity_t *esphome_api_add_sensor(const esphome_api_sensor_config_t *config)
{
    esphome_api_entity_t *e = config ? entity_new(EA_SENSOR, &config->entity, config->unit_of_measurement) : NULL;
    if (e) {
        e->accuracy_decimals = config->accuracy_decimals;
        e->state_class = config->state_class;
    }
    return entity_register(e);
}

esphome_api_entity_t *esphome_api_add_binary_sensor(const esphome_api_entity_config_t *config)
{
    return entity_register(entity_new(EA_BINARY_SENSOR, config, NULL));
}

esphome_api_entity_t *esphome_api_add_switch(const esphome_api_switch_config_t *config)
{
    esphome_api_entity_t *e = config ? entity_new(EA_SWITCH, &config->entity, NULL) : NULL;
    if (e) {
        e->assumed_state = config->assumed_state;
        e->cb.on_switch = config->on_command;
        e->ctx = config->ctx;
    }
    return entity_register(e);
}

esphome_api_entity_t *esphome_api_add_number(const esphome_api_number_config_t *config)
{
    esphome_api_entity_t *e = config ? entity_new(EA_NUMBER, &config->entity, config->unit_of_measurement) : NULL;
    if (e) {
        e->min_value = config->min_value;
        e->max_value = config->max_value;
        e->step = config->step;
        e->mode = config->mode;
        e->cb.on_number = config->on_command;
        e->ctx = config->ctx;
    }
    return entity_register(e);
}

esphome_api_entity_t *esphome_api_add_button(const esphome_api_button_config_t *config)
{
    esphome_api_entity_t *e = config ? entity_new(EA_BUTTON, &config->entity, NULL) : NULL;
    if (e) {
        e->cb.on_press = config->on_press;
        e->ctx = config->ctx;
    }
    return entity_register(e);
}

esphome_api_entity_t *esphome_api_add_text_sensor(const esphome_api_entity_config_t *config)
{
    return entity_register(entity_new(EA_TEXT_SENSOR, config, NULL));
}

esphome_api_entity_t *esphome_api_add_select(const esphome_api_select_config_t *config)
{
    esphome_api_entity_t *e = config ? entity_new(EA_SELECT, &config->entity, NULL) : NULL;
    if (!e) {
        return NULL;
    }
    e->options = calloc(ESPHOME_API_SELECT_MAX_OPTIONS, sizeof(char *));
    if (!e->options || !copy_strings(e->options, config->options, ESPHOME_API_SELECT_MAX_OPTIONS, 0)) {
        entity_free(e);
        return NULL;
    }
    if (!e->options[0]) {
        EA_LOGE("select \"%s\" needs at least one option", e->name);
        entity_free(e);
        return NULL;
    }
    e->cb.on_select = config->on_command;
    e->ctx = config->ctx;
    return entity_register(e);
}

esphome_api_entity_t *esphome_api_add_light(const esphome_api_light_config_t *config)
{
    esphome_api_entity_t *e = config ? entity_new(EA_LIGHT, &config->entity, NULL) : NULL;
    if (!e) {
        return NULL;
    }
    ea_light_t *l = e->light = calloc(1, sizeof(*l));
    if (!l) {
        entity_free(e);
        return NULL;
    }
    for (size_t i = 0; i < ESPHOME_API_LIGHT_MAX_COLOR_MODES; i++) {
        l->color_modes[i] = config->color_modes[i];
    }
    if (!l->color_modes[0]) {
        l->color_modes[0] = ESPHOME_API_COLOR_MODE_ON_OFF;
    }
    if (!copy_strings(l->effects, config->effects, ESPHOME_API_LIGHT_MAX_EFFECTS, 0)) {
        entity_free(e);
        return NULL;
    }
    l->min_mireds = config->min_mireds;
    l->max_mireds = config->max_mireds;
    l->state.effect = l->effect;
    e->cb.on_light = config->on_command;
    e->ctx = config->ctx;
    return entity_register(e);
}

esphome_api_entity_t *esphome_api_add_cover(const esphome_api_cover_config_t *config)
{
    esphome_api_entity_t *e = config ? entity_new(EA_COVER, &config->entity, NULL) : NULL;
    if (!e) {
        return NULL;
    }
    ea_cover_t *c = e->cover = calloc(1, sizeof(*c));
    if (!c) {
        entity_free(e);
        return NULL;
    }
    c->supports_position = config->supports_position;
    c->supports_tilt = config->supports_tilt;
    c->supports_stop = config->supports_stop;
    e->assumed_state = config->assumed_state;
    e->cb.on_cover = config->on_command;
    e->ctx = config->ctx;
    return entity_register(e);
}

esphome_api_entity_t *esphome_api_add_climate(const esphome_api_climate_config_t *config)
{
    esphome_api_entity_t *e = config ? entity_new(EA_CLIMATE, &config->entity, NULL) : NULL;
    if (!e) {
        return NULL;
    }
    ea_climate_t *cl = e->climate = calloc(1, sizeof(*cl));
    if (!cl ||
        !copy_strings(cl->custom_fan_modes, config->custom_fan_modes, ESPHOME_API_CLIMATE_MAX_CUSTOM,
                      ESPHOME_API_CLIMATE_NAME_LEN) ||
        !copy_strings(cl->custom_presets, config->custom_presets, ESPHOME_API_CLIMATE_MAX_CUSTOM,
                      ESPHOME_API_CLIMATE_NAME_LEN)) {
        entity_free(e);
        return NULL;
    }
    cl->modes = config->modes ? config->modes : ESPHOME_API_BIT(ESPHOME_API_CLIMATE_MODE_OFF);
    cl->fan_modes = config->fan_modes;
    cl->swing_modes = config->swing_modes;
    cl->presets = config->presets;
    cl->features = (config->supports_current_temperature ? EA_CLIMATE_CURRENT_TEMPERATURE : 0) |
                   (config->target == ESPHOME_API_CLIMATE_TARGET_RANGE ? EA_CLIMATE_REQUIRES_TWO_POINT : 0) |
                   (config->target == ESPHOME_API_CLIMATE_TARGET_SINGLE_AND_RANGE ? EA_CLIMATE_SUPPORTS_TWO_POINT : 0) |
                   (config->supports_current_humidity ? EA_CLIMATE_CURRENT_HUMIDITY : 0) |
                   (config->supports_target_humidity ? EA_CLIMATE_TARGET_HUMIDITY : 0) |
                   (config->supports_action ? EA_CLIMATE_ACTION : 0);
    e->min_value = config->min_temperature;
    e->max_value = config->max_temperature;
    e->step = config->temperature_step;
    cl->current_step = config->current_temperature_step != 0.0f ? config->current_temperature_step
                                                                 : config->temperature_step;
    cl->min_humidity = config->min_humidity;
    cl->max_humidity = config->max_humidity;
    cl->state.custom_fan_mode = cl->custom_fan_mode;
    cl->state.custom_preset = cl->custom_preset;
    e->cb.on_climate = config->on_command;
    e->ctx = config->ctx;
    return entity_register(e);
}

esphome_api_entity_t *esphome_api_add_fan(const esphome_api_fan_config_t *config)
{
    esphome_api_entity_t *e = config ? entity_new(EA_FAN, &config->entity, NULL) : NULL;
    if (!e) {
        return NULL;
    }
    ea_fan_t *fan = e->fan = calloc(1, sizeof(*fan));
    if (!fan ||
        !copy_strings(fan->presets, config->preset_modes, ESPHOME_API_FAN_MAX_PRESETS, ESPHOME_API_FAN_PRESET_LEN)) {
        entity_free(e);
        return NULL;
    }
    fan->speed_count = config->speed_count > 0 ? config->speed_count : 0;
    fan->supports_oscillation = config->supports_oscillation;
    fan->supports_direction = config->supports_direction;
    fan->state.preset_mode = fan->preset;
    e->cb.on_fan = config->on_command;
    e->ctx = config->ctx;
    return entity_register(e);
}

esphome_api_entity_t *esphome_api_add_lock(const esphome_api_lock_config_t *config)
{
    esphome_api_entity_t *e = config ? entity_new(EA_LOCK, &config->entity, NULL) : NULL;
    if (!e) {
        return NULL;
    }
    e->pattern = dup_or_empty(config->code_format);
    if (!e->pattern) {
        entity_free(e);
        return NULL;
    }
    e->assumed_state = config->assumed_state;
    e->supports_open = config->supports_open;
    e->requires_code = config->requires_code;
    e->cb.on_lock = config->on_command;
    e->ctx = config->ctx;
    return entity_register(e);
}

esphome_api_entity_t *esphome_api_add_valve(const esphome_api_valve_config_t *config)
{
    esphome_api_entity_t *e = config ? entity_new(EA_VALVE, &config->entity, NULL) : NULL;
    if (!e) {
        return NULL;
    }
    ea_cover_t *c = e->cover = calloc(1, sizeof(*c));
    if (!c) {
        entity_free(e);
        return NULL;
    }
    c->supports_position = config->supports_position;
    c->supports_stop = config->supports_stop;
    e->assumed_state = config->assumed_state;
    e->cb.on_valve = config->on_command;
    e->ctx = config->ctx;
    return entity_register(e);
}

esphome_api_entity_t *esphome_api_add_text(const esphome_api_text_config_t *config)
{
    esphome_api_entity_t *e = config ? entity_new(EA_TEXT, &config->entity, NULL) : NULL;
    if (!e) {
        return NULL;
    }
    e->pattern = dup_or_empty(config->pattern);
    if (!e->pattern) {
        entity_free(e);
        return NULL;
    }
    e->min_value = (float)config->min_length;
    e->max_value = config->max_length ? (float)config->max_length : (float)EA_TEXT_MAX;
    e->mode = config->mode;
    e->cb.on_text = config->on_command;
    e->ctx = config->ctx;
    return entity_register(e);
}

esphome_api_entity_t *esphome_api_add_event(const esphome_api_event_config_t *config)
{
    esphome_api_entity_t *e = config ? entity_new(EA_EVENT, &config->entity, NULL) : NULL;
    if (!e) {
        return NULL;
    }
    e->options = calloc(ESPHOME_API_SELECT_MAX_OPTIONS, sizeof(char *));
    if (!e->options || !copy_strings(e->options, config->event_types, ESPHOME_API_EVENT_MAX_TYPES, 0)) {
        entity_free(e);
        return NULL;
    }
    if (!e->options[0]) {
        EA_LOGE("event \"%s\" needs at least one event type", e->name);
        entity_free(e);
        return NULL;
    }
    return entity_register(e);
}

esphome_api_entity_t *esphome_api_add_alarm(const esphome_api_alarm_config_t *config)
{
    esphome_api_entity_t *e = config ? entity_new(EA_ALARM, &config->entity, NULL) : NULL;
    if (e) {
        e->features = config->features;
        e->requires_code = config->requires_code;
        e->requires_code_to_arm = config->requires_code_to_arm;
        e->cb.on_alarm = config->on_command;
        e->ctx = config->ctx;
    }
    return entity_register(e);
}

esphome_api_entity_t *esphome_api_add_date(const esphome_api_date_config_t *config)
{
    esphome_api_entity_t *e = config ? entity_new(EA_DATE, &config->entity, NULL) : NULL;
    if (e) {
        e->cb.on_date = config->on_command;
        e->ctx = config->ctx;
    }
    return entity_register(e);
}

esphome_api_entity_t *esphome_api_add_time(const esphome_api_time_config_t *config)
{
    esphome_api_entity_t *e = config ? entity_new(EA_TIME, &config->entity, NULL) : NULL;
    if (e) {
        e->cb.on_time = config->on_command;
        e->ctx = config->ctx;
    }
    return entity_register(e);
}

esphome_api_entity_t *esphome_api_add_datetime(const esphome_api_datetime_config_t *config)
{
    esphome_api_entity_t *e = config ? entity_new(EA_DATETIME, &config->entity, NULL) : NULL;
    if (e) {
        e->cb.on_datetime = config->on_command;
        e->ctx = config->ctx;
    }
    return entity_register(e);
}

esphome_api_entity_t *esphome_api_add_siren(const esphome_api_siren_config_t *config)
{
    esphome_api_entity_t *e = config ? entity_new(EA_SIREN, &config->entity, NULL) : NULL;
    if (!e) {
        return NULL;
    }
    e->options = calloc(ESPHOME_API_SELECT_MAX_OPTIONS, sizeof(char *));
    if (!e->options ||
        !copy_strings(e->options, config->tones, ESPHOME_API_SIREN_MAX_TONES, ESPHOME_API_SIREN_TONE_LEN)) {
        entity_free(e);
        return NULL;
    }
    e->supports_duration = config->supports_duration;
    e->supports_volume = config->supports_volume;
    e->cb.on_siren = config->on_command;
    e->ctx = config->ctx;
    return entity_register(e);
}

esphome_api_entity_t *esphome_api_add_update(const esphome_api_update_config_t *config)
{
    esphome_api_entity_t *e = config ? entity_new(EA_UPDATE, &config->entity, NULL) : NULL;
    if (!e) {
        return NULL;
    }
    e->update = calloc(1, sizeof(*e->update));
    if (!e->update) {
        entity_free(e);
        return NULL;
    }
    e->cb.on_update = config->on_command;
    e->ctx = config->ctx;
    return entity_register(e);
}

esphome_api_entity_t *esphome_api_add_water_heater(const esphome_api_water_heater_config_t *config)
{
    esphome_api_entity_t *e = config ? entity_new(EA_WATER_HEATER, &config->entity, NULL) : NULL;
    if (!e) {
        return NULL;
    }
    e->water_heater = calloc(1, sizeof(*e->water_heater));
    if (!e->water_heater) {
        entity_free(e);
        return NULL;
    }
    e->water_heater->modes = config->modes;
    e->features = EA_WATER_HEATER_TARGET_TEMPERATURE |
                  (config->supports_current_temperature ? EA_WATER_HEATER_CURRENT_TEMPERATURE : 0) |
                  (config->modes ? EA_WATER_HEATER_OPERATION_MODE : 0) |
                  (config->supports_away ? EA_WATER_HEATER_AWAY : 0) |
                  (config->supports_on_off ? EA_WATER_HEATER_ON_OFF : 0) |
                  (config->supports_two_point_target_temperature ? EA_WATER_HEATER_TWO_POINT : 0);
    e->min_value = config->min_temperature;
    e->max_value = config->max_temperature;
    e->step = config->temperature_step;
    e->cb.on_water_heater = config->on_command;
    e->ctx = config->ctx;
    return entity_register(e);
}

esphome_api_entity_t *esphome_api_add_media_player(const esphome_api_media_player_config_t *config)
{
    esphome_api_entity_t *e = config ? entity_new(EA_MEDIA_PLAYER, &config->entity, NULL) : NULL;
    if (!e) {
        return NULL;
    }
    e->formats = calloc(ESPHOME_API_MEDIA_MAX_FORMATS, sizeof(*e->formats));
    if (!e->formats) {
        entity_free(e);
        return NULL;
    }
    for (size_t i = 0; i < ESPHOME_API_MEDIA_MAX_FORMATS && config->formats[i].format; i++) {
        const esphome_api_media_format_t *in = &config->formats[i];
        if (!*in->format || strlen(in->format) >= sizeof(e->formats[i].format)) {
            EA_LOGE("media player \"%s\": bad format name", e->name);
            entity_free(e);
            return NULL;
        }
        strcpy(e->formats[i].format, in->format);
        e->formats[i].sample_rate = in->sample_rate;
        e->formats[i].num_channels = in->num_channels;
        e->formats[i].sample_bytes = in->sample_bytes;
        e->formats[i].for_announcements = in->for_announcements;
    }
    e->features = config->features;
    e->cb.on_media_player = config->on_command;
    e->ctx = config->ctx;
    return entity_register(e);
}

esphome_api_entity_t *esphome_api_add_camera(const esphome_api_camera_config_t *config)
{
    esphome_api_entity_t *e = config ? entity_new(EA_CAMERA, &config->entity, NULL) : NULL;
    if (e) {
        e->cb.on_camera = config->on_request;
        e->ctx = config->ctx;
    }
    return entity_register(e);
}

int esphome_api_start(void)
{
    if (!s || s->listen_fd >= 0) {
        return -1;
    }
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        EA_LOGE("socket failed: errno %d", errno);
        return -1;
    }
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in addr = { 0 };
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(s->device.port);
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0 || listen(fd, 2) < 0) {
        EA_LOGE("cannot listen on port %u: errno %d", (unsigned)s->device.port, errno);
        close(fd);
        return -1;
    }
    set_nonblocking(fd);
    s->listen_fd = fd;

    pthread_attr_t attr;
    pthread_attr_init(&attr);
#ifdef ESP_PLATFORM
    pthread_attr_setstacksize(&attr, CONFIG_ESPHOME_API_TASK_STACK_SIZE);
#endif
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    /* Set before the thread exists: from here on, removed entities are freed by that thread only. */
    pthread_mutex_lock(&s_lock);
    s->started = true;
    size_t count = s->entity_count;
    pthread_mutex_unlock(&s_lock);
    pthread_t thread;
    int err = pthread_create(&thread, &attr, server_thread, NULL);
    pthread_attr_destroy(&attr);
    if (err) {
        EA_LOGE("cannot start server thread: %d", err);
        pthread_mutex_lock(&s_lock);
        s->started = false;
        pthread_mutex_unlock(&s_lock);
        close(fd);
        s->listen_fd = -1;
        return -1;
    }

    /* Logs are optional: without the buffers nothing is captured. */
    uint8_t *log_in = malloc(EA_LOG_BUF);
    uint8_t *log_out = malloc(EA_LOG_BUF);
    if (log_in && log_out) {
        pthread_mutex_lock(&s_log_lock);
        s_log_out = log_out;
        s_log_in = log_in;
        pthread_mutex_unlock(&s_log_lock);
        ea_platform_log_start();
    } else {
        free(log_in);
        free(log_out);
    }

    if (ea_platform_mdns_start(&s->device) != 0) {
        EA_LOGW("mDNS advertisement failed; add the device to Home Assistant by address");
    }
    EA_LOGI("\"%s\" listening on port %u with %u entities%s", s->device.name, (unsigned)s->device.port,
            (unsigned)count, s->device.encrypted ? ", encrypted" : "");
    return 0;
}

static void publish(esphome_api_entity_t *e, ea_entity_type_t type, float value, bool on)
{
    if (!e || e->type != type) {
        return;
    }
    pthread_mutex_lock(&s_lock);
    e->value = value;
    e->on = on;
    e->has_state = true;
    e->dirty = UINT32_MAX;
    pthread_mutex_unlock(&s_lock);
}

void esphome_api_sensor_publish(esphome_api_entity_t *sensor, float value)
{
    publish(sensor, EA_SENSOR, value, false);
}

void esphome_api_binary_sensor_publish(esphome_api_entity_t *binary_sensor, bool state)
{
    publish(binary_sensor, EA_BINARY_SENSOR, 0.0f, state);
}

void esphome_api_switch_publish(esphome_api_entity_t *sw, bool state)
{
    publish(sw, EA_SWITCH, 0.0f, state);
}

void esphome_api_number_publish(esphome_api_entity_t *number, float value)
{
    publish(number, EA_NUMBER, value, false);
}

static void publish_text(esphome_api_entity_t *e, const char *text);

void esphome_api_text_sensor_publish(esphome_api_entity_t *text_sensor, const char *text)
{
    if (text_sensor && text_sensor->type == EA_TEXT_SENSOR && text) {
        publish_text(text_sensor, text);
    }
}

void esphome_api_select_publish(esphome_api_entity_t *select, const char *option)
{
    if (select && select->type == EA_SELECT && option && select_option(select, option, strlen(option))) {
        publish_text(select, option);
    }
}

void esphome_api_text_publish(esphome_api_entity_t *text, const char *value)
{
    if (text && text->type == EA_TEXT && value) {
        publish_text(text, value);
    }
}

void esphome_api_event_fire(esphome_api_entity_t *event, const char *type)
{
    if (event && event->type == EA_EVENT && type && select_option(event, type, strlen(type))) {
        publish_text(event, type);
    }
}

static void publish_text(esphome_api_entity_t *e, const char *text)
{
    size_t len = strlen(text);
    if (len > EA_TEXT_MAX) {
        len = EA_TEXT_MAX;
        while (len > 0 && ((unsigned char)text[len] & 0xC0) == 0x80) {
            len--; /* do not cut a UTF-8 sequence in half */
        }
    }
    char *copy = malloc(len + 1);
    if (!copy) {
        return;
    }
    memcpy(copy, text, len);
    copy[len] = '\0';
    pthread_mutex_lock(&s_lock);
    char *old = e->text;
    e->text = copy;
    e->has_state = true;
    e->dirty = UINT32_MAX;
    pthread_mutex_unlock(&s_lock);
    free(old);
}

void esphome_api_light_publish(esphome_api_entity_t *light, const esphome_api_light_state_t *state)
{
    if (!light || light->type != EA_LIGHT || !state) {
        return;
    }
    ea_light_t *l = light->light;
    pthread_mutex_lock(&s_lock);
    l->state = *state;
    snprintf(l->effect, sizeof(l->effect), "%s", state->effect ? state->effect : "");
    l->state.effect = l->effect;
    if (!l->state.color_mode) {
        l->state.color_mode = (esphome_api_color_mode_t)l->color_modes[0];
    }
    light->has_state = true;
    light->dirty = UINT32_MAX;
    pthread_mutex_unlock(&s_lock);
}

void esphome_api_cover_publish(esphome_api_entity_t *cover, const esphome_api_cover_state_t *state)
{
    if (!cover || cover->type != EA_COVER || !state) {
        return;
    }
    pthread_mutex_lock(&s_lock);
    cover->cover->state = *state;
    cover->has_state = true;
    cover->dirty = UINT32_MAX;
    pthread_mutex_unlock(&s_lock);
}

void esphome_api_valve_publish(esphome_api_entity_t *valve, const esphome_api_valve_state_t *state)
{
    if (!valve || valve->type != EA_VALVE || !state) {
        return;
    }
    pthread_mutex_lock(&s_lock);
    valve->cover->state.position = state->position;
    valve->cover->state.operation = state->operation;
    valve->has_state = true;
    valve->dirty = UINT32_MAX;
    pthread_mutex_unlock(&s_lock);
}

void esphome_api_climate_publish(esphome_api_entity_t *climate, const esphome_api_climate_state_t *state)
{
    if (!climate || climate->type != EA_CLIMATE || !state) {
        return;
    }
    ea_climate_t *cl = climate->climate;
    pthread_mutex_lock(&s_lock);
    cl->state = *state;
    snprintf(cl->custom_fan_mode, sizeof(cl->custom_fan_mode), "%s", state->custom_fan_mode ? state->custom_fan_mode : "");
    snprintf(cl->custom_preset, sizeof(cl->custom_preset), "%s", state->custom_preset ? state->custom_preset : "");
    cl->state.custom_fan_mode = cl->custom_fan_mode;
    cl->state.custom_preset = cl->custom_preset;
    climate->has_state = true;
    climate->dirty = UINT32_MAX;
    pthread_mutex_unlock(&s_lock);
}

void esphome_api_fan_publish(esphome_api_entity_t *fan, const esphome_api_fan_state_t *state)
{
    if (!fan || fan->type != EA_FAN || !state) {
        return;
    }
    ea_fan_t *f = fan->fan;
    pthread_mutex_lock(&s_lock);
    f->state = *state;
    snprintf(f->preset, sizeof(f->preset), "%s", state->preset_mode ? state->preset_mode : "");
    f->state.preset_mode = f->preset;
    fan->has_state = true;
    fan->dirty = UINT32_MAX;
    pthread_mutex_unlock(&s_lock);
}

void esphome_api_lock_publish(esphome_api_entity_t *lock, esphome_api_lock_state_t state)
{
    if (!lock || lock->type != EA_LOCK) {
        return;
    }
    pthread_mutex_lock(&s_lock);
    lock->uval = (uint32_t)state;
    lock->has_state = true;
    lock->dirty = UINT32_MAX;
    pthread_mutex_unlock(&s_lock);
}

static void publish_uval(esphome_api_entity_t *e, ea_entity_type_t type, uint32_t value)
{
    if (!e || e->type != type) {
        return;
    }
    pthread_mutex_lock(&s_lock);
    e->uval = value;
    e->has_state = true;
    e->dirty = UINT32_MAX;
    pthread_mutex_unlock(&s_lock);
}

void esphome_api_alarm_publish(esphome_api_entity_t *alarm, esphome_api_alarm_state_t state)
{
    publish_uval(alarm, EA_ALARM, (uint32_t)state);
}

void esphome_api_date_publish(esphome_api_entity_t *date, uint16_t year, uint8_t month, uint8_t day)
{
    if (date_valid(year, month, day)) {
        publish_uval(date, EA_DATE, (uint32_t)year << 16 | (uint32_t)month << 8 | day);
    }
}

void esphome_api_time_publish(esphome_api_entity_t *time, uint8_t hour, uint8_t minute, uint8_t second)
{
    if (time_valid(hour, minute, second)) {
        publish_uval(time, EA_TIME, (uint32_t)hour << 16 | (uint32_t)minute << 8 | second);
    }
}

void esphome_api_datetime_publish(esphome_api_entity_t *datetime, uint32_t epoch_seconds)
{
    publish_uval(datetime, EA_DATETIME, epoch_seconds);
}

void esphome_api_siren_publish(esphome_api_entity_t *siren, bool on)
{
    publish(siren, EA_SIREN, 0.0f, on);
}

/* Copies a string into a fixed buffer without cutting a UTF-8 sequence in half. */
static void copy_text(char *out, size_t cap, const char *text)
{
    size_t len = text ? strlen(text) : 0;
    if (len > cap - 1) {
        len = cap - 1;
        while (len > 0 && ((unsigned char)text[len] & 0xC0) == 0x80) {
            len--;
        }
    }
    if (len) {
        memcpy(out, text, len);
    }
    out[len] = '\0';
}

void esphome_api_update_publish(esphome_api_entity_t *update, const esphome_api_update_state_t *state)
{
    if (!update || update->type != EA_UPDATE || !state) {
        return;
    }
    ea_update_t *u = update->update;
    pthread_mutex_lock(&s_lock);
    copy_text(u->current_version, sizeof(u->current_version), state->current_version);
    copy_text(u->latest_version, sizeof(u->latest_version), state->latest_version);
    copy_text(u->title, sizeof(u->title), state->title);
    copy_text(u->release_summary, sizeof(u->release_summary), state->release_summary);
    copy_text(u->release_url, sizeof(u->release_url), state->release_url);
    u->in_progress = state->in_progress;
    u->has_progress = state->has_progress;
    u->progress = state->progress;
    update->has_state = true;
    update->dirty = UINT32_MAX;
    pthread_mutex_unlock(&s_lock);
}

void esphome_api_water_heater_publish(esphome_api_entity_t *water_heater,
                                      const esphome_api_water_heater_state_t *state)
{
    if (!water_heater || water_heater->type != EA_WATER_HEATER || !state) {
        return;
    }
    pthread_mutex_lock(&s_lock);
    water_heater->water_heater->state = *state;
    water_heater->has_state = true;
    water_heater->dirty = UINT32_MAX;
    pthread_mutex_unlock(&s_lock);
}

void esphome_api_media_player_publish(esphome_api_entity_t *media_player,
                                      const esphome_api_media_player_state_t *state)
{
    if (!media_player || media_player->type != EA_MEDIA_PLAYER || !state) {
        return;
    }
    pthread_mutex_lock(&s_lock);
    media_player->uval = (uint32_t)state->state;
    media_player->value = state->volume;
    media_player->on = state->muted;
    media_player->has_state = true;
    media_player->dirty = UINT32_MAX;
    pthread_mutex_unlock(&s_lock);
}

int esphome_api_camera_publish(esphome_api_entity_t *camera, const void *jpeg, size_t len)
{
    if (!camera || camera->type != EA_CAMERA || !jpeg || !len) {
        return -1;
    }
    if (!esphome_api_camera_wanted()) {
        return 0;
    }
    ea_frame_t *frame = malloc(sizeof(*frame) + len);
    if (!frame) {
        return -1;
    }
    frame->refs = 1;
    frame->len = len;
    memcpy(frame->data, jpeg, len);
    pthread_mutex_lock(&s_lock);
    frame_unref(camera->frame);
    camera->frame = frame;
    camera->dirty = UINT32_MAX;
    pthread_mutex_unlock(&s_lock);
    return 0;
}

bool esphome_api_camera_wanted(void)
{
    if (!s) {
        return false;
    }
    pthread_mutex_lock(&s_lock);
    bool wanted = s->camera_wanted;
    pthread_mutex_unlock(&s_lock);
    return wanted;
}

int esphome_api_client_count(void)
{
    if (!s) {
        return 0;
    }
    pthread_mutex_lock(&s_lock);
    int count = s->client_count;
    pthread_mutex_unlock(&s_lock);
    return count;
}
