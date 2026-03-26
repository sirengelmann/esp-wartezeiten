// ==============================================
// File: main/sd_config.h
// ==============================================
#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    char *ssid;
    char *password;
    int  wake_hours;
    int  wake_minutes;
    bool wake_hours_set;
    bool wake_minutes_set;
} sd_wifi_config_t;

/**
 * Attempt to load Wi-Fi credentials and wake interval from SD card.
 * Returns true on success and fills cfg (caller must free cfg->ssid/password).
 * Returns false on any failure (no card, no file, parse error, etc.).
 * Wake interval fields may still be populated even if Wi-Fi credentials are absent.
 */
bool sd_config_load_wifi(sd_wifi_config_t *cfg);

#ifdef __cplusplus
}
#endif
