/* Platform hooks for ESP-IDF: default MAC address and mDNS advertisement. */
#include "ea_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

#include "esp_err.h"
#include "esp_mac.h"
#include "freertos/FreeRTOS.h"

#if CONFIG_ESPHOME_API_MDNS
#include "mdns.h"
#endif

void ea_platform_default_mac(char out[18])
{
    uint8_t mac[6] = { 0 };
    esp_efuse_mac_get_default(mac);
    snprintf(out, 18, "%02X:%02X:%02X:%02X:%02X:%02X", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
}

int ea_platform_mdns_start(const ea_device_t *device)
{
#if CONFIG_ESPHOME_API_MDNS
    esp_err_t err = mdns_init();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        EA_LOGE("mdns_init failed: %s", esp_err_to_name(err));
        return -1;
    }
    mdns_hostname_set(device->name);

    char mac[13];
    ea_mac_compact(device->mac_address, mac);

    mdns_txt_item_t txt[9];
    size_t count = 0;
    txt[count++] = (mdns_txt_item_t){ "mac", mac };
    txt[count++] = (mdns_txt_item_t){ "version", device->esphome_version };
    txt[count++] = (mdns_txt_item_t){ "platform", "ESP32" };
    txt[count++] = (mdns_txt_item_t){ "network", "wifi" };
    if (*device->friendly_name) {
        txt[count++] = (mdns_txt_item_t){ "friendly_name", device->friendly_name };
    }
    if (*device->model) {
        txt[count++] = (mdns_txt_item_t){ "board", device->model };
    }
    if (*device->project_name) {
        txt[count++] = (mdns_txt_item_t){ "project_name", device->project_name };
        txt[count++] = (mdns_txt_item_t){ "project_version", device->project_version };
    }

    if (device->encrypted) {
        /* Tells Home Assistant to ask for the key when the device is added. */
        txt[count++] = (mdns_txt_item_t){ "api_encryption", "Noise_NNpsk0_25519_ChaChaPoly_SHA256" };
    }

    err = mdns_service_add(device->name, "_esphomelib", "_tcp", device->port, txt, count);
    if (err != ESP_OK) {
        EA_LOGE("mdns_service_add failed: %s", esp_err_to_name(err));
        return -1;
    }
#else
    (void)device;
#endif
    return 0;
}

#if CONFIG_ESPHOME_API_FORWARD_ESP_LOG
static vprintf_like_t s_previous_vprintf;

/* Sees everything ESP_LOGx prints. It still goes to the console as before. */
static int log_hook(const char *format, va_list args)
{
    if (!xPortInIsrContext()) {
        va_list copy;
        va_copy(copy, args);
        ea_log_capture(EA_LOG_LEVEL_DETECT, format, copy);
        va_end(copy);
    }
    /* Another task may log before esp_log_set_vprintf() has returned the previous function. */
    vprintf_like_t previous = s_previous_vprintf;
    return previous ? previous(format, args) : vprintf(format, args);
}
#endif

void ea_platform_log_start(void)
{
#if CONFIG_ESPHOME_API_FORWARD_ESP_LOG
    if (!s_previous_vprintf) {
        s_previous_vprintf = esp_log_set_vprintf(log_hook);
    }
#endif
}

void ea_platform_set_clock(uint32_t epoch_seconds, const char *timezone)
{
    struct timeval tv = { .tv_sec = (time_t)epoch_seconds };
    settimeofday(&tv, NULL);
    if (*timezone) {
        const char *current = getenv("TZ");
        if (!current || strcmp(current, timezone) != 0) {
            setenv("TZ", timezone, 1);
            tzset();
        }
    }
}
