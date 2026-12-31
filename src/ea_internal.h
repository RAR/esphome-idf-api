#pragma once

#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>

#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#include "esp_log.h"
#define EA_LOGI(fmt, ...) ESP_LOGI("esphome_api", fmt, ##__VA_ARGS__)
#define EA_LOGW(fmt, ...) ESP_LOGW("esphome_api", fmt, ##__VA_ARGS__)
#define EA_LOGE(fmt, ...) ESP_LOGE("esphome_api", fmt, ##__VA_ARGS__)
#else
#include <stdio.h>
#define EA_LOGI(fmt, ...) fprintf(stderr, "I esphome_api: " fmt "\n", ##__VA_ARGS__)
#define EA_LOGW(fmt, ...) fprintf(stderr, "W esphome_api: " fmt "\n", ##__VA_ARGS__)
#define EA_LOGE(fmt, ...) fprintf(stderr, "E esphome_api: " fmt "\n", ##__VA_ARGS__)
#endif

#ifndef CONFIG_ESPHOME_API_MAX_CLIENTS
#define CONFIG_ESPHOME_API_MAX_CLIENTS 3
#endif
#ifndef CONFIG_ESPHOME_API_MAX_ENTITIES
#define CONFIG_ESPHOME_API_MAX_ENTITIES 48
#endif
#ifndef CONFIG_ESPHOME_API_TIME_SYNC_INTERVAL
#define CONFIG_ESPHOME_API_TIME_SYNC_INTERVAL 900
#endif
#ifndef CONFIG_ESPHOME_API_TASK_STACK_SIZE
#define CONFIG_ESPHOME_API_TASK_STACK_SIZE 4096
#endif
#ifndef CONFIG_ESPHOME_API_LOG_BUFFER_SIZE
#define CONFIG_ESPHOME_API_LOG_BUFFER_SIZE 2048
#endif
#ifndef CONFIG_ESPHOME_API_POLL_INTERVAL_MS
#define CONFIG_ESPHOME_API_POLL_INTERVAL_MS 20
#endif

/* Noise encryption support: always on for host builds, a Kconfig choice on ESP-IDF. */
#if !defined(ESP_PLATFORM) || defined(CONFIG_ESPHOME_API_NOISE)
#define EA_NOISE 1
#else
#define EA_NOISE 0
#endif

/* API version announced in HelloResponse. Below 1.15 on purpose: from 1.15 on
 * clients expect DeviceCapabilitiesResponse to describe optional features. */
#define EA_API_VERSION_MAJOR 1
#define EA_API_VERSION_MINOR 14
#define EA_DEFAULT_ESPHOME_VERSION "2026.1.0"

/* Copied device identity; no string is ever NULL. */
typedef struct {
    char *name;
    char *friendly_name;
    char *mac_address;
    char *manufacturer;
    char *model;
    char *project_name;
    char *project_version;
    char *suggested_area;
    char *esphome_version;
    uint16_t port;
    bool encrypted;
    uint8_t psk[32];
} ea_device_t;

/* Platform hooks: ea_platform_idf.c on ESP-IDF, ea_platform_host.c elsewhere. */
void ea_platform_default_mac(char out[18]);
int ea_platform_mdns_start(const ea_device_t *device);
/* Sets the system clock, and the timezone (a POSIX TZ string) unless it is empty. */
void ea_platform_set_clock(uint32_t epoch_seconds, const char *timezone);
/* Starts feeding the platform's own log output to ea_log_capture(), if it has any. */
void ea_platform_log_start(void);

/*
 * Queues log text for the clients viewing logs. level is an
 * esphome_api_log_level_t, or EA_LOG_LEVEL_DETECT for output in ESP-IDF's
 * format, which may arrive in pieces and is cut into lines here. Never logs
 * and never takes the server's state lock.
 */
#define EA_LOG_LEVEL_DETECT (-1)
void ea_log_capture(int level, const char *format, va_list args);

/* "AA:BB:CC:DD:EE:FF" -> "aabbccddeeff", the form used in mDNS and the Noise hello. */
void ea_mac_compact(const char *mac, char out[13]);
