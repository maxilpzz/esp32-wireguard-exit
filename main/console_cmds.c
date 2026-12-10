#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_console.h"
#include "esp_system.h"
#include "esp_wifi.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "sdkconfig.h"
#include "config_store.h"
#include "router.h"
#include "bridge.h"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "lwip/inet.h"

static const char *TAG = "console";

/*
 * Reads a secret from the console WITHOUT showing it (no echo, no asterisks).
 * Returns its length, or -1 if cancelled (Ctrl-C / Esc) or too long.
 */
static int read_secret(const char *prompt, char *out, size_t outlen)
{
    size_t n = 0;
    bool overflow = false;
    printf("%s", prompt);
    fflush(stdout);
    for (;;) {
        int c = fgetc(stdin);
        if (c == EOF) {
            clearerr(stdin);
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        if (c == '\r' || c == '\n') {
            if (n == 0 && !overflow) {
                continue; /* leftover Enter from the command line */
            }
            break;
        }
        if (c == 0x03 || c == 0x1b) { /* Ctrl-C or Esc */
            secure_zero(out, outlen);
            printf("\nCancelled.\n");
            return -1;
        }
        if (c == 0x7f || c == 0x08) { /* backspace */
            if (n > 0) {
                out[--n] = '\0';
            }
            continue;
        }
        if (c < 0x20 || c > 0x7e) {
            continue; /* WPA only accepts printable ASCII */
        }
        if (n < outlen - 1) {
            out[n++] = (char)c;
        } else {
            overflow = true;
        }
    }
    out[n] = '\0';
    printf("\n");
    if (overflow) {
        secure_zero(out, outlen);
        printf("Too long (maximum %d characters).\n", CFG_PASS_MAX);
        return -1;
    }
    return (int)n;
}

static bool valid_ssid(const char *ssid)
{
    size_t len = strlen(ssid);
    if (len == 0 || len > CFG_SSID_MAX) {
        printf("The network name must be 1 to %d bytes long.\n", CFG_SSID_MAX);
        return false;
    }
    return true;
}

static void apply(void)
{
    esp_err_t err = router_apply_config();
    if (err != ESP_OK) {
        printf("Error applying the configuration: %s\n", esp_err_to_name(err));
    }
}

/* uplink <ssid> [--open] */
static int cmd_uplink(int argc, char **argv)
{
    if (argc < 2 || argc > 3 || (argc == 3 && strcmp(argv[2], "--open") != 0)) {
        printf("Usage: uplink \"<network name>\" [--open]\n");
        return 1;
    }
    const char *ssid = argv[1];
    if (!valid_ssid(ssid)) {
        return 1;
    }
    char pass[CFG_PASS_MAX + 1] = {0};
    if (argc == 2) {
        int n = read_secret("Uplink WiFi password (will not be shown): ", pass, sizeof(pass));
        if (n < 0) {
            return 1;
        }
        if (n < 8) {
            secure_zero(pass, sizeof(pass));
            printf("A WPA2 password has at least 8 characters. For open networks use --open.\n");
            return 1;
        }
    }
    esp_err_t err = cfg_save_sta(ssid, pass);
    secure_zero(pass, sizeof(pass));
    if (err != ESP_OK) {
        printf("Could not save: %s\n", esp_err_to_name(err));
        return 1;
    }
    printf("Saved. Connecting to \"%s\"... (watch the LED or type 'status')\n", ssid);
    apply();
    return 0;
}

/* ap <ssid> | ap off */
static int cmd_ap(int argc, char **argv)
{
    if (argc != 2) {
        printf("Usage: ap \"<access point name>\"  |  ap off\n");
        return 1;
    }
    const char *ssid = argv[1];
    if (strcmp(ssid, "off") == 0) {
        esp_err_t e = cfg_erase_ap();
        if (e != ESP_OK) {
            printf("Could not disable it: %s\n", esp_err_to_name(e));
            return 1;
        }
        printf("Own access point disabled.\n");
        apply();
        return 0;
    }
    if (!valid_ssid(ssid)) {
        return 1;
    }
    char p1[CFG_PASS_MAX + 1] = {0};
    char p2[CFG_PASS_MAX + 1] = {0};
    int rc = 1;
    printf("Choose a long password (%d-%d characters) for YOUR access point.\n",
           CFG_AP_PASS_MIN, CFG_PASS_MAX);
    int n = read_secret("New password (will not be shown): ", p1, sizeof(p1));
    if (n < 0) {
        goto out;
    }
    if (n < CFG_AP_PASS_MIN) {
        printf("Too short: at least %d characters.\n", CFG_AP_PASS_MIN);
        goto out;
    }
    if (read_secret("Repeat it: ", p2, sizeof(p2)) < 0) {
        goto out;
    }
    if (strcmp(p1, p2) != 0) {
        printf("They don't match. Nothing was changed.\n");
        goto out;
    }
    esp_err_t err = cfg_save_ap(ssid, p1);
    if (err != ESP_OK) {
        printf("Could not save: %s\n", esp_err_to_name(err));
        goto out;
    }
    printf("Saved. Restarting WiFi: if you were connected to the AP, reconnect.\n");
    rc = 0;
out:
    secure_zero(p1, sizeof(p1));
    secure_zero(p2, sizeof(p2));
    if (rc == 0) {
        apply();
    }
    return rc;
}

static int cmd_status(int argc, char **argv)
{
    router_status_t st;
    router_get_status(&st);
    printf("\n== Uplink WiFi ==\n");
    if (!st.sta_configured) {
        printf("  not configured (use: uplink \"<network>\")\n");
    } else {
        printf("  network:   %s\n", st.sta_ssid);
        printf("  state:     %s\n", st.sta_connected ? "CONNECTED" : "disconnected / connecting");
        if (st.sta_connected) {
            printf("  local IP:  " IPSTR "\n", IP2STR(&st.sta_ip.ip));
            printf("  gateway:   " IPSTR "\n", IP2STR(&st.sta_ip.gw));
            printf("  signal:    %d dBm (channel %d)\n", st.rssi, st.channel);
        } else if (st.last_reason) {
            printf("  last failure: %s (%d), retries: %d\n",
                   router_reason_str(st.last_reason), st.last_reason, st.retries);
        }
        printf("  password:  stored on the board (not shown)\n");
    }
    printf("== Own access point ==\n");
    if (!st.ap_enabled) {
        printf("  disabled (use: ap \"<name>\")\n");
    } else {
        printf("  name:      %s (WPA2/WPA3)\n", st.ap_ssid);
        printf("  IP:        " IPSTR "\n", IP2STR(&st.ap_ip.ip));
        printf("  DNS given: " IPSTR "\n", IP2STR(&st.dns));
        printf("  clients:   %d\n", st.ap_clients);
    }
    bridge_status_t b;
    bridge_get_status(&b);
    printf("== Exit node (WireGuard + SOCKS5) ==\n");
    if (!b.configured) {
        printf("  not configured (use: wg)\n");
    } else {
        printf("  tunnel:    %s (for %llds)\n", bridge_state_str(b.state),
               (long long)(esp_timer_get_time() / 1000000 - b.state_since_s));
        printf("  endpoint:  %s:%u", b.host, b.port);
        if (b.endpoint_ip[0] && strcmp(b.endpoint_ip, b.host) != 0) {
            printf(" (%s)", b.endpoint_ip);
        }
        printf("\n  IPs:       board %s, server %s\n", b.local_ip, b.peer_ip);
        printf("  SOCKS5:    %s:%d, %lu active, %lu total, %lu refused\n", b.local_ip,
               CONFIG_SOCKS_PORT, (unsigned long)b.socks_active, (unsigned long)b.socks_total,
               (unsigned long)b.socks_refused);
        printf("  full redials: %lu\n", (unsigned long)b.redials);
    }
    printf("== System ==\n  free heap: %lu bytes, uptime %llds\n\n",
           (unsigned long)esp_get_free_heap_size(), (long long)(esp_timer_get_time() / 1000000));
    return 0;
}

static const char *auth_str(wifi_auth_mode_t m)
{
    switch (m) {
    case WIFI_AUTH_OPEN: return "open";
    case WIFI_AUTH_WEP: return "WEP";
    case WIFI_AUTH_WPA_PSK: return "WPA";
    case WIFI_AUTH_WPA2_PSK: return "WPA2";
    case WIFI_AUTH_WPA_WPA2_PSK: return "WPA/WPA2";
    case WIFI_AUTH_WPA3_PSK: return "WPA3";
    case WIFI_AUTH_WPA2_WPA3_PSK: return "WPA2/WPA3";
    case WIFI_AUTH_WPA2_ENTERPRISE: return "WPA2-Enterprise";
    default: return "other";
    }
}

static int cmd_scan(int argc, char **argv)
{
    wifi_scan_config_t sc = {.show_hidden = false};
    esp_err_t err = esp_wifi_scan_start(&sc, true);
    if (err != ESP_OK) {
        printf("Can't scan right now (%s). Try again in a few seconds.\n", esp_err_to_name(err));
        return 1;
    }
    uint16_t num = 20;
    wifi_ap_record_t *recs = calloc(num, sizeof(*recs));
    if (!recs) {
        esp_wifi_clear_ap_list();
        return 1;
    }
    esp_wifi_scan_get_ap_records(&num, recs);
    printf("\n%-32s  %5s  %3s  %s\n", "NETWORK", "dBm", "CH", "SECURITY");
    for (int i = 0; i < num; i++) {
        printf("%-32s  %5d  %3d  %s\n", (char *)recs[i].ssid, recs[i].rssi, recs[i].primary,
               auth_str(recs[i].authmode));
    }
    printf("\n");
    free(recs);
    return 0;
}

static int cmd_erase(int argc, char **argv)
{
    if (argc != 2 || strcmp(argv[1], "YES") != 0) {
        printf("This erases ALL configuration (networks, passwords and the tunnel key). To confirm: erase YES\n");
        return 1;
    }
    esp_err_t err = cfg_erase();
    if (err != ESP_OK) {
        printf("Could not erase: %s\n", esp_err_to_name(err));
        return 1;
    }
    printf("Configuration erased.\n");
    apply();
    return 0;
}

static int cmd_restart(int argc, char **argv)
{
    printf("Restarting...\n");
    fflush(stdout);
    vTaskDelay(pdMS_TO_TICKS(200));
    esp_restart();
    return 0;
}


/* ---------- wg: tunnel configuration ---------- */

static void wg_help(void)
{
    printf("Usage:\n"
           "  wg status                     state and public keys\n"
           "  wg genkey                     generate the board's key (only the public one is shown)\n"
           "  wg pubkey                     show the board's public key again\n"
           "  wg peer <public key>          the server's public key\n"
           "  wg endpoint <host> [port]     server IP or name (UDP port, default %d)\n"
           "  wg ip <board> <server>        IPs inside the tunnel (default %s and %s)\n"
           "  wg psk                        preshared key (asked for without showing it)\n"
           "  wg psk clear                  remove the preshared key\n"
           "  wg apply                      restart the board to use the new configuration\n",
           CONFIG_BRIDGE_DEFAULT_PORT, CONFIG_BRIDGE_DEFAULT_LOCAL_IP, CONFIG_BRIDGE_DEFAULT_PEER_IP);
}

static int saved(esp_err_t err)
{
    if (err != ESP_OK) {
        printf("Could not save: %s\n", esp_err_to_name(err));
        return 1;
    }
    printf("Saved. When you are done, type 'wg apply'.\n");
    return 0;
}

static bool valid_ipv4(const char *s)
{
    struct in_addr a;
    return inet_aton(s, &a) != 0;
}

static bool valid_host(const char *h)
{
    size_t n = strlen(h);
    if (n == 0 || n > CFG_HOST_MAX) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        char c = h[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' ||
              c == '-')) {
            return false;
        }
    }
    return true;
}

static int wg_status(void)
{
    wg_cfg_t c;
    cfg_load_wg(&c);
    char pub[CFG_WG_KEY_B64 + 1] = "";
    bool has_priv = c.priv[0] && bridge_public_key(pub) == ESP_OK;
    printf("\n  board key:          %s\n", has_priv ? "stored (private; not shown)" : "MISSING (wg genkey)");
    if (has_priv) {
        printf("  board public key:   %s\n", pub);
    }
    printf("  server public key:  %s\n", c.peer_pub[0] ? c.peer_pub : "MISSING (wg peer)");
    if (c.host[0]) {
        printf("  endpoint:           %s:%u\n", c.host, c.port);
    } else {
        printf("  endpoint:           MISSING (wg endpoint)\n");
    }
    printf("  tunnel IPs:         board %s, server %s\n", c.local_ip, c.peer_ip);
    printf("  preshared key:      %s\n\n", c.psk[0] ? "stored (not shown)" : "no");
    secure_zero(&c, sizeof(c));
    printf("  at boot:            %s\n\n", bridge_configured() ? "configured" : "not configured");
    return 0;
}

static int cmd_wg(int argc, char **argv)
{
    if (argc < 2) {
        wg_help();
        return 1;
    }
    const char *sub = argv[1];

    if (strcmp(sub, "status") == 0 && argc == 2) {
        return wg_status();
    }
    if (strcmp(sub, "genkey") == 0 && (argc == 2 || argc == 3)) {
        wg_cfg_t c;
        cfg_load_wg(&c);
        bool exists = c.priv[0] != '\0';
        secure_zero(&c, sizeof(c));
        if (exists && (argc != 3 || strcmp(argv[2], "YES") != 0)) {
            printf("The board already has a key. If you generate another one, you must update its\n"
                   "public key on the server. To confirm: wg genkey YES\n");
            return 1;
        }
        char pub[CFG_WG_KEY_B64 + 1];
        esp_err_t err = bridge_generate_keypair(pub);
        if (err != ESP_OK) {
            printf("Could not generate it: %s\n", esp_err_to_name(err));
            return 1;
        }
        printf("New key stored on the board. The private key never leaves it.\n"
               "Board PUBLIC key (add it to the server):\n  %s\n", pub);
        printf("When you are done, type 'wg apply'.\n");
        return 0;
    }
    if (strcmp(sub, "pubkey") == 0 && argc == 2) {
        char pub[CFG_WG_KEY_B64 + 1];
        if (bridge_public_key(pub) != ESP_OK) {
            printf("No key yet. Use: wg genkey\n");
            return 1;
        }
        printf("Board public key:\n  %s\n", pub);
        return 0;
    }
    if (strcmp(sub, "peer") == 0 && argc == 3) {
        if (!bridge_key_valid(argv[2])) {
            printf("Not a valid WireGuard key (44 base64 characters).\n");
            return 1;
        }
        return saved(cfg_set_str(CFG_K_WG_PEER, argv[2]));
    }
    if (strcmp(sub, "endpoint") == 0 && (argc == 3 || argc == 4)) {
        if (!valid_host(argv[2])) {
            printf("Invalid host (letters, digits, '.' and '-').\n");
            return 1;
        }
        long port = CONFIG_BRIDGE_DEFAULT_PORT;
        if (argc == 4) {
            char *end = NULL;
            port = strtol(argv[3], &end, 10);
            if (!end || *end || port < 1 || port > 65535) {
                printf("Invalid port.\n");
                return 1;
            }
        }
        esp_err_t err = cfg_set_str(CFG_K_WG_HOST, argv[2]);
        if (err == ESP_OK) {
            err = cfg_set_u16(CFG_K_WG_PORT, (uint16_t)port);
        }
        return saved(err);
    }
    if (strcmp(sub, "ip") == 0 && argc == 4) {
        if (!valid_ipv4(argv[2]) || !valid_ipv4(argv[3]) || strcmp(argv[2], argv[3]) == 0) {
            printf("Invalid IPs.\n");
            return 1;
        }
        esp_err_t err = cfg_set_str(CFG_K_WG_LIP, argv[2]);
        if (err == ESP_OK) {
            err = cfg_set_str(CFG_K_WG_PIP, argv[3]);
        }
        return saved(err);
    }
    if (strcmp(sub, "psk") == 0 && argc == 3 && strcmp(argv[2], "clear") == 0) {
        return saved(cfg_erase_key(CFG_K_WG_PSK));
    }
    if (strcmp(sub, "psk") == 0 && argc == 2) {
        char psk[CFG_PASS_MAX + 1] = {0};
        int n = read_secret("Preshared key (will not be shown): ", psk, sizeof(psk));
        if (n < 0) {
            return 1;
        }
        if (!bridge_key_valid(psk)) {
            secure_zero(psk, sizeof(psk));
            printf("Not a valid key (44 base64 characters, like the output of 'wg genpsk').\n");
            return 1;
        }
        esp_err_t err = cfg_set_str(CFG_K_WG_PSK, psk);
        secure_zero(psk, sizeof(psk));
        return saved(err);
    }
    if (strcmp(sub, "apply") == 0 && argc == 2) {
        printf("Restarting to apply the tunnel configuration...\n");
        fflush(stdout);
        vTaskDelay(pdMS_TO_TICKS(300));
        esp_restart();
        return 0;
    }
    wg_help();
    return 1;
}

/* ---------- publicip: the public IP this network exits with ---------- */

static int cmd_publicip(int argc, char **argv)
{
    char body[48] = {0};
    esp_http_client_config_t cfg = {
        .url = "https://api.ipify.org",
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = 8000,
    };
    esp_http_client_handle_t h = esp_http_client_init(&cfg);
    if (!h) {
        return 1;
    }
    esp_err_t err = esp_http_client_open(h, 0);
    int len = -1;
    if (err == ESP_OK && esp_http_client_fetch_headers(h) >= 0 &&
        esp_http_client_get_status_code(h) == 200) {
        len = esp_http_client_read(h, body, sizeof(body) - 1);
    }
    esp_http_client_cleanup(h);
    if (len <= 0) {
        printf("Request failed (is the uplink WiFi connected?).\n");
        return 1;
    }
    body[len] = '\0';
    printf("Public IP of this network: %s\n", body);
    return 0;
}

void console_start(void)
{
    esp_console_repl_t *repl = NULL;
    esp_console_repl_config_t rcfg = ESP_CONSOLE_REPL_CONFIG_DEFAULT();
    rcfg.prompt = "wgexit>";
    rcfg.max_cmdline_length = 128;
    rcfg.task_stack_size = 8192;
#if CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
    esp_console_dev_usb_serial_jtag_config_t jcfg = ESP_CONSOLE_DEV_USB_SERIAL_JTAG_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_console_new_repl_usb_serial_jtag(&jcfg, &rcfg, &repl));
#else
    esp_console_dev_uart_config_t ucfg = ESP_CONSOLE_DEV_UART_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_console_new_repl_uart(&ucfg, &rcfg, &repl));
#endif

    const esp_console_cmd_t cmds[] = {
        {.command = "status", .help = "Show the state (never shows passwords or private keys)", .func = cmd_status},
        {.command = "scan", .help = "List nearby WiFi networks", .func = cmd_scan},
        {.command = "uplink", .hint = "\"<network>\" [--open]",
         .help = "Set the uplink WiFi; asks for the password without showing it", .func = cmd_uplink},
        {.command = "ap", .hint = "\"<name>\"",
         .help = "Set up your own access point (WPA2/WPA3, 12+ characters) or 'ap off'", .func = cmd_ap},
        {.command = "wg", .hint = "<subcommand>",
         .help = "Configure the WireGuard tunnel to your server (type 'wg' for help)", .func = cmd_wg},
        {.command = "publicip", .help = "Show the public IP the uplink network exits with", .func = cmd_publicip},
        {.command = "erase", .hint = "YES", .help = "Erase all stored configuration (including the tunnel key)", .func = cmd_erase},
        {.command = "restart", .help = "Restart the board", .func = cmd_restart},
    };
    for (size_t i = 0; i < sizeof(cmds) / sizeof(cmds[0]); i++) {
        ESP_ERROR_CHECK(esp_console_cmd_register(&cmds[i]));
    }
    ESP_ERROR_CHECK(esp_console_register_help_command());
    ESP_LOGI(TAG, "Console ready. Type 'help' to list the commands.");
    ESP_ERROR_CHECK(esp_console_start_repl(repl));
}
