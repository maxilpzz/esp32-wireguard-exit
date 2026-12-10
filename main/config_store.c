#include <string.h>
#include "nvs.h"
#include "sdkconfig.h"
#include "config_store.h"

#define NS "routercfg"

void secure_zero(void *p, size_t n)
{
    volatile unsigned char *v = (volatile unsigned char *)p;
    while (n--) {
        *v++ = 0;
    }
}

static void get_str(nvs_handle_t h, const char *key, char *out, size_t outlen)
{
    size_t len = outlen;
    if (nvs_get_str(h, key, out, &len) != ESP_OK) {
        out[0] = '\0';
    }
}

esp_err_t cfg_load(router_cfg_t *cfg)
{
    memset(cfg, 0, sizeof(*cfg));
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READONLY, &h);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        return ESP_OK; /* no configuration yet */
    }
    if (err != ESP_OK) {
        return err;
    }
    get_str(h, "sta_ssid", cfg->sta_ssid, sizeof(cfg->sta_ssid));
    get_str(h, "sta_pass", cfg->sta_pass, sizeof(cfg->sta_pass));
    get_str(h, "ap_ssid", cfg->ap_ssid, sizeof(cfg->ap_ssid));
    get_str(h, "ap_pass", cfg->ap_pass, sizeof(cfg->ap_pass));
    nvs_close(h);
    return ESP_OK;
}

esp_err_t cfg_load_wg(wg_cfg_t *cfg)
{
    memset(cfg, 0, sizeof(*cfg));
    strlcpy(cfg->local_ip, CONFIG_BRIDGE_DEFAULT_LOCAL_IP, sizeof(cfg->local_ip));
    strlcpy(cfg->peer_ip, CONFIG_BRIDGE_DEFAULT_PEER_IP, sizeof(cfg->peer_ip));
    cfg->port = CONFIG_BRIDGE_DEFAULT_PORT;

    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READONLY, &h);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        return ESP_OK;
    }
    if (err != ESP_OK) {
        return err;
    }
    get_str(h, CFG_K_WG_PRIV, cfg->priv, sizeof(cfg->priv));
    get_str(h, CFG_K_WG_PEER, cfg->peer_pub, sizeof(cfg->peer_pub));
    get_str(h, CFG_K_WG_PSK, cfg->psk, sizeof(cfg->psk));
    get_str(h, CFG_K_WG_HOST, cfg->host, sizeof(cfg->host));
    char ip[CFG_IP_MAX + 1];
    get_str(h, CFG_K_WG_LIP, ip, sizeof(ip));
    if (ip[0]) {
        strlcpy(cfg->local_ip, ip, sizeof(cfg->local_ip));
    }
    get_str(h, CFG_K_WG_PIP, ip, sizeof(ip));
    if (ip[0]) {
        strlcpy(cfg->peer_ip, ip, sizeof(cfg->peer_ip));
    }
    uint16_t port;
    if (nvs_get_u16(h, CFG_K_WG_PORT, &port) == ESP_OK && port != 0) {
        cfg->port = port;
    }
    nvs_close(h);
    return ESP_OK;
}

static esp_err_t with_rw(esp_err_t (*fn)(nvs_handle_t, const void *), const void *arg)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    err = fn(h, arg);
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    return err;
}

typedef struct {
    const char *k1, *v1, *k2, *v2;
} pair_t;

static esp_err_t do_pair(nvs_handle_t h, const void *arg)
{
    const pair_t *p = arg;
    esp_err_t err = nvs_set_str(h, p->k1, p->v1);
    if (err == ESP_OK && p->k2) {
        err = nvs_set_str(h, p->k2, p->v2);
    }
    return err;
}

esp_err_t cfg_save_sta(const char *ssid, const char *pass)
{
    pair_t p = {"sta_ssid", ssid, "sta_pass", pass};
    return with_rw(do_pair, &p);
}

esp_err_t cfg_save_ap(const char *ssid, const char *pass)
{
    pair_t p = {"ap_ssid", ssid, "ap_pass", pass};
    return with_rw(do_pair, &p);
}

esp_err_t cfg_set_str(const char *key, const char *value)
{
    pair_t p = {key, value, NULL, NULL};
    return with_rw(do_pair, &p);
}

typedef struct {
    const char *key;
    uint16_t value;
} u16_arg_t;

static esp_err_t do_u16(nvs_handle_t h, const void *arg)
{
    const u16_arg_t *a = arg;
    return nvs_set_u16(h, a->key, a->value);
}

esp_err_t cfg_set_u16(const char *key, uint16_t value)
{
    u16_arg_t a = {key, value};
    return with_rw(do_u16, &a);
}

static esp_err_t do_erase_key(nvs_handle_t h, const void *arg)
{
    esp_err_t err = nvs_erase_key(h, (const char *)arg);
    return err == ESP_ERR_NVS_NOT_FOUND ? ESP_OK : err;
}

esp_err_t cfg_erase_key(const char *key)
{
    return with_rw(do_erase_key, key);
}

static esp_err_t do_erase_ap(nvs_handle_t h, const void *arg)
{
    esp_err_t err = do_erase_key(h, "ap_ssid");
    if (err == ESP_OK) {
        err = do_erase_key(h, "ap_pass");
    }
    return err;
}

esp_err_t cfg_erase_ap(void)
{
    return with_rw(do_erase_ap, NULL);
}

static esp_err_t do_erase_all(nvs_handle_t h, const void *arg)
{
    return nvs_erase_all(h);
}

esp_err_t cfg_erase(void)
{
    return with_rw(do_erase_all, NULL);
}
