#include <string.h>
#include "freertos/FreeRTOS.h"
#include "esp_log.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "lwip/ip4_addr.h"
#include "lwip/def.h"
#include "lwip/pbuf.h"
#include "dhcpserver/dhcpserver.h"
#include "sdkconfig.h"
#include "router.h"
#include "status_led.h"
#include "bridge.h"
#include "lwip_hooks.h"

static const char *TAG = "router";

static esp_netif_t *s_sta_netif;
static esp_netif_t *s_ap_netif;
static esp_timer_handle_t s_retry_timer;

static char s_sta_ssid[CFG_SSID_MAX + 1];
static char s_ap_ssid[CFG_SSID_MAX + 1];
static bool s_sta_configured;
static bool s_ap_enabled;
static volatile bool s_should_connect;
static volatile bool s_sta_connected;
static volatile uint8_t s_last_reason;
static volatile int s_retries;

/* Own AP subnet: unusual on purpose, so it won't clash with the uplink network */
#define AP_IP      ESP_IP4TOADDR(10, 44, 0, 1)
#define AP_NETMASK ESP_IP4TOADDR(255, 255, 255, 0)
#define FALLBACK_DNS ESP_IP4TOADDR(1, 1, 1, 1)

const char *router_reason_str(uint8_t reason)
{
    switch (reason) {
    case 0: return "-";
    case WIFI_REASON_AUTH_FAIL: return "authentication failed";
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT: return "wrong password (handshake)";
    case WIFI_REASON_HANDSHAKE_TIMEOUT: return "wrong password (handshake)";
    case WIFI_REASON_NO_AP_FOUND: return "network not found";
    case WIFI_REASON_NO_AP_FOUND_W_COMPATIBLE_SECURITY: return "incompatible security";
    case WIFI_REASON_NO_AP_FOUND_IN_AUTHMODE_THRESHOLD: return "security weaker than WPA2";
    case WIFI_REASON_NO_AP_FOUND_IN_RSSI_THRESHOLD: return "signal too weak";
    case WIFI_REASON_BEACON_TIMEOUT: return "signal lost";
    case WIFI_REASON_ASSOC_LEAVE: return "left voluntarily";
    case WIFI_REASON_CONNECTION_FAIL: return "connection failure";
    default: return "other";
    }
}

static bool reason_is_error(uint8_t r)
{
    return r == WIFI_REASON_AUTH_FAIL || r == WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT ||
           r == WIFI_REASON_HANDSHAKE_TIMEOUT || r == WIFI_REASON_NO_AP_FOUND ||
           r == WIFI_REASON_NO_AP_FOUND_W_COMPATIBLE_SECURITY ||
           r == WIFI_REASON_NO_AP_FOUND_IN_AUTHMODE_THRESHOLD;
}

void router_refresh_led(void)
{
    if (!s_sta_configured) {
        status_led_set(LED_NEEDS_CONFIG);
    } else if (!s_sta_connected) {
        status_led_set((s_retries >= 3 && reason_is_error(s_last_reason)) ? LED_ERROR : LED_CONNECTING);
    } else if (bridge_configured() && !bridge_tunnel_up()) {
        status_led_set(LED_TUNNEL_DOWN);
    } else {
        status_led_set(LED_CONNECTED);
    }
}

bool router_sta_connected(void)
{
    return s_sta_connected;
}

bool router_sta_configured(void)
{
    return s_sta_configured;
}

bool router_sta_subnet(uint32_t *net, uint32_t *mask)
{
    esp_netif_ip_info_t ip;
    if (!s_sta_connected || esp_netif_get_ip_info(s_sta_netif, &ip) != ESP_OK) {
        return false;
    }
    *net = lwip_ntohl(ip.ip.addr);
    *mask = lwip_ntohl(ip.netmask.addr);
    return true;
}

/* Private, CGNAT and link-local ranges: where the host network's devices live. */
static bool __attribute__((unused)) is_private(uint32_t ip)
{
    return (ip & 0xFF000000u) == 0x0A000000u ||  /* 10.0.0.0/8 */
           (ip & 0xFFF00000u) == 0xAC100000u ||  /* 172.16.0.0/12 */
           (ip & 0xFFFF0000u) == 0xC0A80000u ||  /* 192.168.0.0/16 */
           (ip & 0xFFC00000u) == 0x64400000u ||  /* 100.64.0.0/10 */
           (ip & 0xFFFF0000u) == 0xA9FE0000u;    /* 169.254.0.0/16 */
}

/*
 * lwIP hook: decides which packets get forwarded. Only traffic from the board's own
 * AP clients (10.44.0.0/24) is routed, and never into the tunnel. Nothing that arrives
 * through the WireGuard tunnel is ever forwarded: the server can only egress through
 * the SOCKS5, which applies its own filters. Unless ROUTER_AP_ALLOW_PRIVATE is set,
 * AP clients can't reach private addresses either, so they never see the host
 * network's LAN. Returns 0 (drop) or -1 (normal lwIP decision).
 */
int router_ip4_canforward(struct pbuf *p, uint32_t dest_host_order)
{
    if (p == NULL || p->len < 20) {
        return 0;
    }
    const uint8_t *h = (const uint8_t *)p->payload;
    uint32_t src = ((uint32_t)h[12] << 24) | ((uint32_t)h[13] << 16) | ((uint32_t)h[14] << 8) | h[15];
    if ((src & 0xFFFFFF00u) != 0x0A2C0000u) { /* source outside 10.44.0.0/24 */
        return 0;
    }
    if ((dest_host_order & 0xFFFFFF00u) == 0x0A2C0000u) { /* inside the AP subnet */
        return -1;
    }
    if ((dest_host_order & 0xFF000000u) == 0x0A000000u) { /* other 10.x: the tunnel */
        return 0;
    }
#if !CONFIG_ROUTER_AP_ALLOW_PRIVATE
    if (is_private(dest_host_order)) { /* the host network's LAN */
        return 0;
    }
#endif
    return -1;
}

/* Gives AP clients the uplink's DNS server, or 1.1.1.1 if there is none yet or (with
 * LAN access blocked) if that server is a private address the clients can't reach. */
static void ap_update_dns(void)
{
    esp_netif_dns_info_t dns = {0};
    if (esp_netif_get_dns_info(s_sta_netif, ESP_NETIF_DNS_MAIN, &dns) != ESP_OK ||
        dns.ip.type != ESP_IPADDR_TYPE_V4 || dns.ip.u_addr.ip4.addr == 0
#if !CONFIG_ROUTER_AP_ALLOW_PRIVATE
        || is_private(lwip_ntohl(dns.ip.u_addr.ip4.addr))
#endif
    ) {
        dns.ip.type = ESP_IPADDR_TYPE_V4;
        dns.ip.u_addr.ip4.addr = FALLBACK_DNS;
    }
    esp_netif_dhcps_stop(s_ap_netif);
    esp_netif_set_dns_info(s_ap_netif, ESP_NETIF_DNS_MAIN, &dns);
    dhcps_offer_t offer = OFFER_DNS;
    esp_netif_dhcps_option(s_ap_netif, ESP_NETIF_OP_SET, ESP_NETIF_DOMAIN_NAME_SERVER,
                           &offer, sizeof(offer));
    esp_netif_dhcps_start(s_ap_netif);
    ESP_LOGI(TAG, "DNS for AP clients: " IPSTR, IP2STR(&dns.ip.u_addr.ip4));
}

static void retry_cb(void *arg)
{
    if (s_should_connect && !s_sta_connected) {
        esp_wifi_connect();
    }
}

static void on_wifi_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    switch (id) {
    case WIFI_EVENT_STA_START:
        if (s_should_connect) {
            ESP_LOGI(TAG, "Connecting to the uplink WiFi \"%s\"...", s_sta_ssid);
            esp_wifi_connect();
        }
        router_refresh_led();
        break;
    case WIFI_EVENT_STA_DISCONNECTED: {
        wifi_event_sta_disconnected_t *ev = data;
        s_sta_connected = false;
        s_last_reason = ev->reason;
        if (s_should_connect) {
            int shift = s_retries < 5 ? s_retries : 5;
            uint64_t delay_ms = 1000ULL << shift; /* 1 s, 2 s ... 32 s */
            s_retries++;
            ESP_LOGW(TAG, "Uplink WiFi disconnected (reason %d: %s). Retrying in %llus",
                     ev->reason, router_reason_str(ev->reason), delay_ms / 1000);
            esp_timer_stop(s_retry_timer);
            esp_timer_start_once(s_retry_timer, delay_ms * 1000);
        }
        router_refresh_led();
        break;
    }
    case WIFI_EVENT_AP_START: {
        esp_err_t err = esp_netif_napt_enable(s_ap_netif);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Could not enable NAT: %s", esp_err_to_name(err));
        } else {
            ESP_LOGI(TAG, "AP \"%s\" up at 10.44.0.1, NAT enabled", s_ap_ssid);
        }
        break;
    }
    case WIFI_EVENT_AP_STACONNECTED:
        ESP_LOGI(TAG, "A device joined the AP");
        break;
    case WIFI_EVENT_AP_STADISCONNECTED:
        ESP_LOGI(TAG, "A device left the AP");
        break;
    default:
        break;
    }
}

static void on_ip_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *ev = data;
        s_sta_connected = true;
        s_retries = 0;
        s_last_reason = 0;
        ESP_LOGI(TAG, "Connected to the uplink WiFi. Local IP " IPSTR ", gateway " IPSTR,
                 IP2STR(&ev->ip_info.ip), IP2STR(&ev->ip_info.gw));
        if (s_ap_enabled) {
            ap_update_dns();
        }
        router_refresh_led();
    } else if (id == IP_EVENT_STA_LOST_IP) {
        s_sta_connected = false;
        router_refresh_led();
    }
}

esp_err_t router_apply_config(void)
{
    router_cfg_t cfg;
    esp_err_t err = cfg_load(&cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Could not read the configuration: %s", esp_err_to_name(err));
        return err;
    }

    s_should_connect = false;
    esp_timer_stop(s_retry_timer);
    esp_wifi_stop();
    s_sta_connected = false;
    s_retries = 0;
    s_last_reason = 0;

    s_sta_configured = cfg.sta_ssid[0] != '\0';
    s_ap_enabled = cfg.ap_ssid[0] != '\0' && strlen(cfg.ap_pass) >= CFG_AP_PASS_MIN;
    strlcpy(s_sta_ssid, cfg.sta_ssid, sizeof(s_sta_ssid));
    strlcpy(s_ap_ssid, cfg.ap_ssid, sizeof(s_ap_ssid));

    ESP_ERROR_CHECK(esp_wifi_set_mode(s_ap_enabled ? WIFI_MODE_APSTA : WIFI_MODE_STA));

    wifi_config_t sta = {0};
    if (s_sta_configured) {
        memcpy(sta.sta.ssid, cfg.sta_ssid, strlen(cfg.sta_ssid));
        memcpy(sta.sta.password, cfg.sta_pass, strlen(cfg.sta_pass));
        sta.sta.threshold.authmode = cfg.sta_pass[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
        sta.sta.pmf_cfg.capable = true;
        sta.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;
        sta.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
        sta.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;
    }
    err = esp_wifi_set_config(WIFI_IF_STA, &sta);
    secure_zero(&sta, sizeof(sta));

    if (err == ESP_OK && s_ap_enabled) {
        wifi_config_t ap = {0};
        size_t ssid_len = strlen(cfg.ap_ssid);
        memcpy(ap.ap.ssid, cfg.ap_ssid, ssid_len);
        ap.ap.ssid_len = ssid_len;
        memcpy(ap.ap.password, cfg.ap_pass, strlen(cfg.ap_pass));
        ap.ap.channel = 1; /* follows the uplink's channel automatically */
        ap.ap.authmode = WIFI_AUTH_WPA2_WPA3_PSK;
        ap.ap.pairwise_cipher = WIFI_CIPHER_TYPE_CCMP;
        ap.ap.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;
        ap.ap.pmf_cfg.capable = true;
        ap.ap.max_connection = CONFIG_ROUTER_AP_MAX_CLIENTS;
        err = esp_wifi_set_config(WIFI_IF_AP, &ap);
        secure_zero(&ap, sizeof(ap));
    }
    secure_zero(&cfg, sizeof(cfg));
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "WiFi configuration rejected: %s", esp_err_to_name(err));
        return err;
    }

    s_should_connect = s_sta_configured;
    router_refresh_led();
    if (!s_sta_configured) {
        ESP_LOGW(TAG, "No uplink WiFi yet. Type 'help' in the console (command 'uplink').");
    }
    if (!s_ap_enabled) {
        ESP_LOGI(TAG, "Own AP disabled (enable it with the 'ap' command).");
    }
    err = esp_wifi_start();
    esp_wifi_set_ps(WIFI_PS_NONE); /* no power saving: better throughput */
    return err;
}

esp_err_t router_init(void)
{
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    s_sta_netif = esp_netif_create_default_wifi_sta();
    s_ap_netif = esp_netif_create_default_wifi_ap();

    wifi_init_config_t wcfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&wcfg));
    /* Credentials live only in our own NVS namespace, not in the driver's */
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    esp_log_level_set("wifi", ESP_LOG_WARN);
    esp_log_level_set("wifi_init", ESP_LOG_WARN);
    esp_log_level_set("phy_init", ESP_LOG_WARN);

    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_wifi_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, ESP_EVENT_ANY_ID, on_ip_event, NULL));

    esp_netif_ip_info_t ip = {0};
    ip.ip.addr = AP_IP;
    ip.gw.addr = AP_IP;
    ip.netmask.addr = AP_NETMASK;
    esp_netif_dhcps_stop(s_ap_netif);
    ESP_ERROR_CHECK(esp_netif_set_ip_info(s_ap_netif, &ip));
    ap_update_dns(); /* also starts the DHCP server */

    const esp_timer_create_args_t targs = {.callback = retry_cb, .name = "sta_retry"};
    ESP_ERROR_CHECK(esp_timer_create(&targs, &s_retry_timer));

    return router_apply_config();
}

void router_get_status(router_status_t *st)
{
    memset(st, 0, sizeof(*st));
    st->sta_configured = s_sta_configured;
    st->sta_connected = s_sta_connected;
    st->ap_enabled = s_ap_enabled;
    strlcpy(st->sta_ssid, s_sta_ssid, sizeof(st->sta_ssid));
    strlcpy(st->ap_ssid, s_ap_ssid, sizeof(st->ap_ssid));
    st->last_reason = s_last_reason;
    st->retries = s_retries;
    esp_netif_get_ip_info(s_sta_netif, &st->sta_ip);
    esp_netif_get_ip_info(s_ap_netif, &st->ap_ip);
    esp_netif_dns_info_t dns;
    if (esp_netif_get_dns_info(s_ap_netif, ESP_NETIF_DNS_MAIN, &dns) == ESP_OK) {
        st->dns = dns.ip.u_addr.ip4;
    }
    wifi_ap_record_t rec;
    if (s_sta_connected && esp_wifi_sta_get_ap_info(&rec) == ESP_OK) {
        st->rssi = rec.rssi;
        st->channel = rec.primary;
    }
    wifi_sta_list_t list;
    if (s_ap_enabled && esp_wifi_ap_get_sta_list(&list) == ESP_OK) {
        st->ap_clients = list.num;
    }
}
