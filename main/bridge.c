#include <string.h>
#include <time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_task_wdt.h"
#include "esp_netif_sntp.h"
#include "lwip/tcpip.h"
#include "lwip/netdb.h"
#include "lwip/inet.h"
#include "mbedtls/base64.h"
#include "esp_wireguard.h"
#include "sdkconfig.h"
#include "bridge.h"
#include "router.h"
#include "socks.h"

static const char *TAG = "exit";

#define WG_KEY_LEN 32
#define VALID_TIME 1735689600 /* 2025-01-01: anything earlier means the clock isn't set */

/* Live configuration: esp_wireguard keeps pointers to these strings. */
static wg_cfg_t s_cfg;
static char s_endpoint_ip[CFG_IP_MAX + 1];
static wireguard_config_t s_wgc;
static wireguard_ctx_t s_ctx;

static bool s_configured;
static bool s_fatal;            /* configuration rejected by the stack: don't retry */
static volatile bridge_state_t s_state = BRIDGE_OFF;
static int64_t s_state_since;
static int64_t s_last_dial = -1;
static int64_t s_next_dial;
static int64_t s_down_since = -1; /* tunnel down while WiFi and time are fine */
static int64_t s_wifi_down_since = -1;
static uint32_t s_redials;
static volatile uint32_t s_socks_active, s_socks_total, s_socks_refused;
static char s_pubkey[CFG_WG_KEY_B64 + 1];

static int64_t uptime_s(void)
{
    return esp_timer_get_time() / 1000000;
}

const char *bridge_state_str(bridge_state_t s)
{
    switch (s) {
    case BRIDGE_OFF: return "not configured";
    case BRIDGE_WAIT_WIFI: return "waiting for the uplink WiFi";
    case BRIDGE_WAIT_TIME: return "waiting for the time (SNTP)";
    case BRIDGE_CONNECTING: return "connecting";
    case BRIDGE_UP: return "UP";
    case BRIDGE_DOWN: return "down (retrying)";
    default: return "?";
    }
}

static void set_state(bridge_state_t s)
{
    if (s == s_state) {
        return;
    }
    ESP_LOGI(TAG, "Tunnel: %s -> %s", bridge_state_str(s_state), bridge_state_str(s));
    s_state = s;
    s_state_since = uptime_s();
    router_refresh_led();
}

bool bridge_configured(void)
{
    return s_configured;
}

bool bridge_tunnel_up(void)
{
    return s_state == BRIDGE_UP;
}

void bridge_socks_count(int active_delta, bool refused, bool new_session)
{
    if (active_delta) {
        s_socks_active += active_delta;
    }
    if (refused) {
        s_socks_refused++;
    }
    if (new_session) {
        s_socks_total++;
    }
}

/* ---------- keys ---------- */

static bool decode_key(const char *b64, uint8_t out[WG_KEY_LEN])
{
    size_t len = 0;
    if (!b64 || strlen(b64) != CFG_WG_KEY_B64) {
        return false;
    }
    int rc = mbedtls_base64_decode(out, WG_KEY_LEN, &len, (const unsigned char *)b64, CFG_WG_KEY_B64);
    return rc == 0 && len == WG_KEY_LEN;
}

static bool encode_key(const uint8_t key[WG_KEY_LEN], char out[CFG_WG_KEY_B64 + 1])
{
    size_t olen = 0;
    int rc = mbedtls_base64_encode((unsigned char *)out, CFG_WG_KEY_B64 + 1, &olen, key, WG_KEY_LEN);
    return rc == 0 && olen == CFG_WG_KEY_B64;
}

bool bridge_key_valid(const char *b64)
{
    uint8_t k[WG_KEY_LEN];
    bool ok = decode_key(b64, k);
    secure_zero(k, sizeof(k));
    return ok;
}

static esp_err_t pub_from_priv_b64(const char *priv_b64, char pub_out[CFG_WG_KEY_B64 + 1])
{
    uint8_t priv[WG_KEY_LEN], pub[WG_KEY_LEN];
    esp_err_t err = ESP_ERR_INVALID_ARG;
    if (decode_key(priv_b64, priv)) {
        err = esp_wireguard_derive_public_key(priv, pub);
        if (err == ESP_OK && !encode_key(pub, pub_out)) {
            err = ESP_FAIL;
        }
    }
    secure_zero(priv, sizeof(priv));
    return err;
}

esp_err_t bridge_generate_keypair(char pub_out[CFG_WG_KEY_B64 + 1])
{
    uint8_t priv[WG_KEY_LEN];
    char priv_b64[CFG_WG_KEY_B64 + 1];
    /* With the WiFi radio on, esp_fill_random returns hardware random numbers. */
    esp_fill_random(priv, sizeof(priv));
    priv[0] &= 248; /* X25519 clamping, same as wg genkey */
    priv[31] &= 127;
    priv[31] |= 64;
    esp_err_t err = encode_key(priv, priv_b64) ? ESP_OK : ESP_FAIL;
    if (err == ESP_OK) {
        err = pub_from_priv_b64(priv_b64, pub_out);
    }
    if (err == ESP_OK) {
        err = cfg_set_str(CFG_K_WG_PRIV, priv_b64);
    }
    secure_zero(priv, sizeof(priv));
    secure_zero(priv_b64, sizeof(priv_b64));
    return err;
}

esp_err_t bridge_public_key(char pub_out[CFG_WG_KEY_B64 + 1])
{
    wg_cfg_t c;
    esp_err_t err = cfg_load_wg(&c);
    if (err == ESP_OK) {
        err = c.priv[0] ? pub_from_priv_b64(c.priv, pub_out) : ESP_ERR_NOT_FOUND;
    }
    secure_zero(&c, sizeof(c));
    return err;
}

/* ---------- tunnel ---------- */

static bool resolve_endpoint(void)
{
    ip_addr_t tmp;
    if (ipaddr_aton(s_cfg.host, &tmp) == 1) {
        strlcpy(s_endpoint_ip, s_cfg.host, sizeof(s_endpoint_ip));
        return true;
    }
    struct addrinfo hints = {.ai_family = AF_INET, .ai_socktype = SOCK_DGRAM};
    struct addrinfo *res = NULL;
    if (getaddrinfo(s_cfg.host, NULL, &hints, &res) != 0 || !res) {
        ESP_LOGW(TAG, "Could not resolve the endpoint \"%s\"", s_cfg.host);
        return false;
    }
    char ip[CFG_IP_MAX + 1];
    inet_ntop(AF_INET, &((struct sockaddr_in *)res->ai_addr)->sin_addr, ip, sizeof(ip));
    freeaddrinfo(res);
    if (strcmp(ip, s_endpoint_ip) != 0) {
        ESP_LOGI(TAG, "Endpoint %s -> %s", s_cfg.host, ip);
    }
    strlcpy(s_endpoint_ip, ip, sizeof(s_endpoint_ip));
    return true;
}

static void tunnel_dial(int64_t now)
{
    s_last_dial = now;
    if (!resolve_endpoint()) {
        s_next_dial = now + 30;
        return;
    }
    LOCK_TCPIP_CORE();
    esp_err_t err = esp_wireguard_connect(&s_ctx);
    UNLOCK_TCPIP_CORE();
    if (err != ESP_OK) {
        if (s_ctx.netif == NULL) {
            /* The stack rejected the configuration (keys or IPs): retrying won't help. */
            ESP_LOGE(TAG, "Tunnel configuration rejected: check 'wg status' and restart");
            s_fatal = true;
        } else {
            ESP_LOGW(TAG, "Could not start the handshake: %s", esp_err_to_name(err));
        }
        s_next_dial = now + 30;
        return;
    }
    ESP_LOGI(TAG, "Handshake to %s:%u", s_endpoint_ip, s_cfg.port);
}

static void tunnel_hangup(void)
{
    if (s_ctx.netif) {
        LOCK_TCPIP_CORE();
        esp_wireguard_disconnect(&s_ctx);
        UNLOCK_TCPIP_CORE();
    }
}

static bool tunnel_peer_up(void)
{
    bool up = false;
    LOCK_TCPIP_CORE();
    if (s_ctx.netif) {
        up = esp_wireguardif_peer_is_up(&s_ctx) == ESP_OK;
    }
    UNLOCK_TCPIP_CORE();
    return up;
}

static void restart_because(const char *why)
{
    ESP_LOGE(TAG, "Restarting the board: %s", why);
    vTaskDelay(pdMS_TO_TICKS(500));
    esp_restart();
}

static void step(void)
{
    int64_t now = uptime_s();

    if (!router_sta_connected()) {
        if (s_wifi_down_since < 0) {
            s_wifi_down_since = now;
        }
        s_down_since = -1;
        if (s_configured) {
            set_state(BRIDGE_WAIT_WIFI);
        }
        if (router_sta_configured() &&
            now - s_wifi_down_since >= (int64_t)CONFIG_BRIDGE_WIFI_RESTART_MIN * 60) {
            restart_because("uplink WiFi down for too long");
        }
        return;
    }
    s_wifi_down_since = -1;

    if (!s_configured) {
        return;
    }
    if (time(NULL) < VALID_TIME) {
        set_state(BRIDGE_WAIT_TIME);
        return;
    }

    bool up = !s_fatal && tunnel_peer_up();
    if (up) {
        s_down_since = -1;
        set_state(BRIDGE_UP);
        return;
    }

    if (s_down_since < 0) {
        s_down_since = now;
    }
    set_state((s_state == BRIDGE_UP || s_state == BRIDGE_DOWN) ? BRIDGE_DOWN : BRIDGE_CONNECTING);

    if (!s_fatal) {
        if (!s_ctx.netif) {
            if (now >= s_next_dial) {
                tunnel_dial(now);
            }
        } else if (now - s_last_dial >= CONFIG_BRIDGE_REDIAL_S &&
                   now - s_down_since >= CONFIG_BRIDGE_REDIAL_S) {
            /* No session for a while: start over, resolving the name again in case
             * the server's IP has changed. */
            ESP_LOGW(TAG, "Tunnel not responding: redialing from scratch");
            tunnel_hangup();
            s_redials++;
            tunnel_dial(now);
        }
    }

    if (now - s_down_since >= (int64_t)CONFIG_BRIDGE_TUNNEL_RESTART_MIN * 60) {
        restart_because("tunnel down for too long");
    }
}

static void bridge_task(void *arg)
{
    ESP_ERROR_CHECK(esp_task_wdt_add(NULL));
    for (;;) {
        esp_task_wdt_reset();
        step();
        vTaskDelay(pdMS_TO_TICKS(2000));
    }
}

void bridge_get_status(bridge_status_t *st)
{
    memset(st, 0, sizeof(*st));
    st->configured = s_configured;
    st->has_psk = s_cfg.psk[0] != '\0';
    st->state = s_state;
    strlcpy(st->pubkey, s_pubkey, sizeof(st->pubkey));
    strlcpy(st->peer_pub, s_cfg.peer_pub, sizeof(st->peer_pub));
    strlcpy(st->host, s_cfg.host, sizeof(st->host));
    strlcpy(st->endpoint_ip, s_endpoint_ip, sizeof(st->endpoint_ip));
    st->port = s_cfg.port;
    strlcpy(st->local_ip, s_cfg.local_ip, sizeof(st->local_ip));
    strlcpy(st->peer_ip, s_cfg.peer_ip, sizeof(st->peer_ip));
    st->state_since_s = s_state_since;
    st->redials = s_redials;
    st->socks_active = s_socks_active;
    st->socks_total = s_socks_total;
    st->socks_refused = s_socks_refused;
}

void bridge_start(void)
{
    /* Time via SNTP: WireGuard rejects handshakes with old timestamps. */
    esp_sntp_config_t sntp = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
    esp_netif_sntp_init(&sntp);

    if (cfg_load_wg(&s_cfg) != ESP_OK) {
        ESP_LOGE(TAG, "Could not read the tunnel configuration");
    }
    ip_addr_t a;
    s_configured = bridge_key_valid(s_cfg.priv) && bridge_key_valid(s_cfg.peer_pub) &&
                   s_cfg.host[0] && s_cfg.port &&
                   ipaddr_aton(s_cfg.local_ip, &a) == 1 && ipaddr_aton(s_cfg.peer_ip, &a) == 1 &&
                   (s_cfg.psk[0] == '\0' || bridge_key_valid(s_cfg.psk));

    if (s_cfg.priv[0] && pub_from_priv_b64(s_cfg.priv, s_pubkey) != ESP_OK) {
        s_pubkey[0] = '\0';
    }

    if (s_configured) {
        wireguard_config_t def = ESP_WIREGUARD_CONFIG_DEFAULT();
        s_wgc = def;
        s_wgc.private_key = s_cfg.priv;
        s_wgc.public_key = s_cfg.peer_pub;
        s_wgc.preshared_key = s_cfg.psk[0] ? s_cfg.psk : NULL;
        s_wgc.allowed_ip = s_cfg.local_ip;          /* board IP inside the tunnel */
        s_wgc.allowed_ip_mask = "255.255.255.0";
        s_wgc.peer_allowed_ip = s_cfg.peer_ip;      /* only traffic from the server is accepted */
        s_wgc.peer_allowed_mask = "255.255.255.255";
        s_wgc.endpoint = s_endpoint_ip;
        s_wgc.port = s_cfg.port;
        s_wgc.persistent_keepalive = CONFIG_BRIDGE_KEEPALIVE_S;
        if (esp_wireguard_init(&s_wgc, &s_ctx) != ESP_OK) {
            ESP_LOGE(TAG, "Could not initialize WireGuard");
            s_configured = false;
        }
    }

    if (s_configured) {
        ESP_LOGI(TAG, "Tunnel configured to %s:%u (tunnel IP %s)", s_cfg.host, s_cfg.port,
                 s_cfg.local_ip);
        socks_start(s_cfg.local_ip, s_cfg.peer_ip);
    } else {
        ESP_LOGW(TAG, "Tunnel not configured. Use 'wg' in the console.");
    }
    xTaskCreate(bridge_task, "exit", 6144, NULL, 5, NULL);
}
