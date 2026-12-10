#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "esp_netif.h"
#include "config_store.h"

typedef struct {
    bool sta_configured;
    bool sta_connected;
    bool ap_enabled;
    char sta_ssid[CFG_SSID_MAX + 1];
    char ap_ssid[CFG_SSID_MAX + 1];
    esp_netif_ip_info_t sta_ip;
    esp_netif_ip_info_t ap_ip;
    esp_ip4_addr_t dns;
    int8_t rssi;
    uint8_t channel;
    int ap_clients;
    uint8_t last_reason;
    int retries;
} router_status_t;

esp_err_t router_init(void);
/* Re-reads NVS and restarts WiFi with the new configuration. */
esp_err_t router_apply_config(void);
void router_get_status(router_status_t *st);
const char *router_reason_str(uint8_t reason);
/* Recomputes the LED color (WiFi and tunnel). */
void router_refresh_led(void);
bool router_sta_connected(void);
bool router_sta_configured(void);
/* Uplink subnet in host byte order. false if not connected. */
bool router_sta_subnet(uint32_t *net, uint32_t *mask);
