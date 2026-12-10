#pragma once

#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#define CFG_SSID_MAX   32   /* bytes, without the NUL */
#define CFG_PASS_MAX   63   /* WPA2/WPA3 passphrase */
#define CFG_AP_PASS_MIN 12  /* minimum for the board's own AP */

#define CFG_WG_KEY_B64 44   /* 32-byte WireGuard key in base64 */
#define CFG_HOST_MAX   63   /* endpoint name or IP */
#define CFG_IP_MAX     15   /* "255.255.255.255" */

typedef struct {
    char sta_ssid[CFG_SSID_MAX + 1];
    char sta_pass[CFG_PASS_MAX + 1];
    char ap_ssid[CFG_SSID_MAX + 1];
    char ap_pass[CFG_PASS_MAX + 1];
} router_cfg_t;

/* WireGuard tunnel configuration. The private and preshared keys are secret. */
typedef struct {
    char priv[CFG_WG_KEY_B64 + 1];     /* board private key (secret) */
    char peer_pub[CFG_WG_KEY_B64 + 1]; /* server public key */
    char psk[CFG_WG_KEY_B64 + 1];      /* optional preshared key (secret) */
    char host[CFG_HOST_MAX + 1];       /* endpoint: server IP or name */
    uint16_t port;                     /* endpoint UDP port */
    char local_ip[CFG_IP_MAX + 1];     /* board IP inside the tunnel */
    char peer_ip[CFG_IP_MAX + 1];      /* server IP inside the tunnel */
} wg_cfg_t;

/* Tunnel NVS keys */
#define CFG_K_WG_PRIV  "wg_priv"
#define CFG_K_WG_PEER  "wg_peer"
#define CFG_K_WG_PSK   "wg_psk"
#define CFG_K_WG_HOST  "wg_host"
#define CFG_K_WG_PORT  "wg_port"
#define CFG_K_WG_LIP   "wg_lip"
#define CFG_K_WG_PIP   "wg_pip"

/* Loads the configuration from NVS. Missing keys are left empty. */
esp_err_t cfg_load(router_cfg_t *cfg);
esp_err_t cfg_save_sta(const char *ssid, const char *pass);
esp_err_t cfg_save_ap(const char *ssid, const char *pass);
/* Disables the board's own AP by erasing its name and password. */
esp_err_t cfg_erase_ap(void);
esp_err_t cfg_erase(void);

/* Tunnel. Missing values are left empty (or at their defaults). */
esp_err_t cfg_load_wg(wg_cfg_t *cfg);
esp_err_t cfg_set_str(const char *key, const char *value);
esp_err_t cfg_set_u16(const char *key, uint16_t value);
esp_err_t cfg_erase_key(const char *key);

/* Wipes memory holding secrets in a way the compiler won't optimize away. */
void secure_zero(void *p, size_t n);
