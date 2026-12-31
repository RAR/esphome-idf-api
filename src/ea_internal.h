#pragma once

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
#define CONFIG_ESPHOME_API_MAX_ENTITIES 32
#endif
#ifndef CONFIG_ESPHOME_API_TASK_STACK_SIZE
#define CONFIG_ESPHOME_API_TASK_STACK_SIZE 4096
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

/* "AA:BB:CC:DD:EE:FF" -> "aabbccddeeff", the form used in mDNS and the Noise hello. */
void ea_mac_compact(const char *mac, char out[13]);
