#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "config_store.h"

/*
 * Exit node: a WireGuard tunnel opened by the board towards your server, plus a
 * SOCKS5 server listening on the board's tunnel IP. Whatever the server sends
 * through the SOCKS5 leaves through this house's WiFi.
 */

typedef enum {
    BRIDGE_OFF,        /* tunnel not configured */
    BRIDGE_WAIT_WIFI,  /* waiting for the uplink WiFi */
    BRIDGE_WAIT_TIME,  /* waiting for the time (SNTP); WireGuard needs it */
    BRIDGE_CONNECTING, /* handshake in progress */
    BRIDGE_UP,         /* tunnel up */
    BRIDGE_DOWN,       /* tunnel down, retrying */
} bridge_state_t;

typedef struct {
    bool configured;
    bool has_psk;
    bridge_state_t state;
    char pubkey[CFG_WG_KEY_B64 + 1];   /* board public key (not secret) */
    char peer_pub[CFG_WG_KEY_B64 + 1]; /* server public key (not secret) */
    char host[CFG_HOST_MAX + 1];
    char endpoint_ip[CFG_IP_MAX + 1];  /* IP the host resolved to */
    uint16_t port;
    char local_ip[CFG_IP_MAX + 1];
    char peer_ip[CFG_IP_MAX + 1];
    int64_t state_since_s;  /* seconds since boot when the current state began */
    uint32_t redials;       /* full tunnel redials */
    uint32_t socks_active;
    uint32_t socks_total;
    uint32_t socks_refused; /* blocked destinations, full capacity or disallowed sources */
} bridge_status_t;

/* Starts the supervisor task (and the SOCKS5 server if the tunnel is configured). */
void bridge_start(void);
bool bridge_configured(void);
bool bridge_tunnel_up(void);
void bridge_get_status(bridge_status_t *st);
const char *bridge_state_str(bridge_state_t s);

/* Validates a base64 WireGuard key (32 bytes). */
bool bridge_key_valid(const char *b64);
/* Generates a new key pair, stores the private key in NVS and returns the public key. */
esp_err_t bridge_generate_keypair(char pub_out[CFG_WG_KEY_B64 + 1]);
/* Derives the public key from the stored private key. */
esp_err_t bridge_public_key(char pub_out[CFG_WG_KEY_B64 + 1]);

/* SOCKS5 server counters (updated by socks.c). */
void bridge_socks_count(int active_delta, bool refused, bool new_session);
