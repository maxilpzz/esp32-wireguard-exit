#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "lwip/sockets.h"
#include "lwip/netdb.h"
#include "lwip/inet.h"
#include "sdkconfig.h"
#include "socks.h"
#include "bridge.h"
#include "router.h"

static const char *TAG = "socks";

#define RELAY_BUF 4096
#define HANDSHAKE_TIMEOUT_S 10
#define CONNECT_TIMEOUT_S 10

/* SOCKS5 replies (RFC 1928) */
#define REP_OK 0x00
#define REP_FAIL 0x01
#define REP_NOT_ALLOWED 0x02
#define REP_NET_UNREACH 0x03
#define REP_HOST_UNREACH 0x04
#define REP_REFUSED 0x05
#define REP_CMD_UNSUPPORTED 0x07
#define REP_ATYP_UNSUPPORTED 0x08

static struct in_addr s_listen_ip;
static struct in_addr s_peer_ip;
static SemaphoreHandle_t s_slots;

/* ---------- helpers ---------- */

static bool read_full(int fd, void *buf, size_t len)
{
    uint8_t *p = buf;
    while (len > 0) {
        int n = recv(fd, p, len, 0);
        if (n <= 0) {
            return false;
        }
        p += n;
        len -= n;
    }
    return true;
}

static bool write_full(int fd, const void *buf, size_t len)
{
    const uint8_t *p = buf;
    while (len > 0) {
        int n = send(fd, p, len, 0);
        if (n <= 0) {
            return false;
        }
        p += n;
        len -= n;
    }
    return true;
}

static void reply(int fd, uint8_t code)
{
    const uint8_t r[10] = {0x05, code, 0x00, 0x01, 0, 0, 0, 0, 0, 0};
    write_full(fd, r, sizeof(r));
}

static void set_timeout(int fd, int seconds)
{
    struct timeval tv = {.tv_sec = seconds, .tv_usec = 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
}

/* Destinations it never connects to: the host network's LAN and special ranges. */
static bool ip_blocked(uint32_t ip_host_order)
{
    static const struct {
        uint32_t net, mask;
    } blocked[] = {
        {0x00000000, 0xFF000000}, /* 0.0.0.0/8 */
        {0x0A000000, 0xFF000000}, /* 10.0.0.0/8 (includes the tunnel and the AP) */
        {0x64400000, 0xFFC00000}, /* 100.64.0.0/10 (CGNAT, Tailscale) */
        {0x7F000000, 0xFF000000}, /* 127.0.0.0/8 */
        {0xA9FE0000, 0xFFFF0000}, /* 169.254.0.0/16 */
        {0xAC100000, 0xFFF00000}, /* 172.16.0.0/12 */
        {0xC0000000, 0xFFFFFF00}, /* 192.0.0.0/24 */
        {0xC0A80000, 0xFFFF0000}, /* 192.168.0.0/16 */
        {0xC6120000, 0xFFFE0000}, /* 198.18.0.0/15 */
        {0xE0000000, 0xE0000000}, /* 224.0.0.0/3: multicast and reserved */
    };
    for (size_t i = 0; i < sizeof(blocked) / sizeof(blocked[0]); i++) {
        if ((ip_host_order & blocked[i].mask) == blocked[i].net) {
            return true;
        }
    }
    /* The uplink subnet, whatever it is */
    uint32_t net, mask;
    if (router_sta_subnet(&net, &mask) && mask != 0 && (ip_host_order & mask) == (net & mask)) {
        return true;
    }
    return false;
}

static bool port_allowed(uint16_t port)
{
    if (port == 0) {
        return false;
    }
#if CONFIG_SOCKS_ONLY_WEB_PORTS
    return port == 80 || port == 443;
#else
    return true;
#endif
}

static int connect_with_timeout(const struct sockaddr_in *dst)
{
    int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd < 0) {
        return -1;
    }
    int flags = fcntl(fd, F_GETFL, 0);
    fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    int rc = connect(fd, (const struct sockaddr *)dst, sizeof(*dst));
    if (rc < 0 && errno != EINPROGRESS) {
        close(fd);
        return -1;
    }
    if (rc < 0) {
        fd_set wfds;
        FD_ZERO(&wfds);
        FD_SET(fd, &wfds);
        struct timeval tv = {.tv_sec = CONNECT_TIMEOUT_S, .tv_usec = 0};
        rc = select(fd + 1, NULL, &wfds, NULL, &tv);
        int soerr = 0;
        socklen_t len = sizeof(soerr);
        if (rc <= 0 || getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &len) != 0 || soerr != 0) {
            close(fd);
            return -1;
        }
    }
    fcntl(fd, F_SETFL, flags);
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    return fd;
}

/* ---------- session ---------- */

static void relay(int a, int b)
{
    uint8_t *buf = heap_caps_malloc(RELAY_BUF, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) {
        buf = malloc(RELAY_BUF);
    }
    if (!buf) {
        return;
    }
    int idle = 0;
    int maxfd = (a > b ? a : b) + 1;
    for (;;) {
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(a, &rfds);
        FD_SET(b, &rfds);
        struct timeval tv = {.tv_sec = 1, .tv_usec = 0};
        int rc = select(maxfd, &rfds, NULL, NULL, &tv);
        if (rc < 0) {
            break;
        }
        if (rc == 0) {
            if (++idle >= CONFIG_SOCKS_IDLE_TIMEOUT_S) {
                break;
            }
            continue;
        }
        idle = 0;
        int fds[2] = {a, b};
        bool done = false;
        for (int i = 0; i < 2 && !done; i++) {
            if (FD_ISSET(fds[i], &rfds)) {
                int n = recv(fds[i], buf, RELAY_BUF, 0);
                if (n <= 0 || !write_full(fds[1 - i], buf, n)) {
                    done = true;
                }
            }
        }
        if (done) {
            break;
        }
    }
    free(buf);
}

/* Reads the SOCKS5 request and opens the outbound connection. Returns the socket or -1. */
static int handshake(int c)
{
    uint8_t hdr[2];
    uint8_t methods[255];
    if (!read_full(c, hdr, 2) || hdr[0] != 0x05 || hdr[1] == 0 || !read_full(c, methods, hdr[1])) {
        return -1;
    }
    bool noauth = memchr(methods, 0x00, hdr[1]) != NULL;
    const uint8_t sel[2] = {0x05, noauth ? 0x00 : 0xFF};
    if (!write_full(c, sel, 2) || !noauth) {
        return -1;
    }

    uint8_t req[4];
    if (!read_full(c, req, 4) || req[0] != 0x05) {
        return -1;
    }
    if (req[1] != 0x01) { /* CONNECT only */
        reply(c, REP_CMD_UNSUPPORTED);
        return -1;
    }

    struct sockaddr_in dst = {.sin_family = AF_INET};
    uint8_t port_be[2];
    if (req[3] == 0x01) { /* IPv4 */
        uint8_t ip[4];
        if (!read_full(c, ip, 4) || !read_full(c, port_be, 2)) {
            return -1;
        }
        memcpy(&dst.sin_addr.s_addr, ip, 4);
    } else if (req[3] == 0x03) { /* domain name: resolved here (socks5h) */
        uint8_t len;
        char name[256];
        if (!read_full(c, &len, 1) || len == 0 || !read_full(c, name, len) ||
            !read_full(c, port_be, 2)) {
            return -1;
        }
        name[len] = '\0';
        struct addrinfo hints = {.ai_family = AF_INET, .ai_socktype = SOCK_STREAM};
        struct addrinfo *res = NULL;
        if (getaddrinfo(name, NULL, &hints, &res) != 0 || !res) {
            reply(c, REP_HOST_UNREACH);
            return -1;
        }
        dst.sin_addr = ((struct sockaddr_in *)res->ai_addr)->sin_addr;
        freeaddrinfo(res);
    } else { /* IPv6 or other: the board only egresses over IPv4 */
        reply(c, REP_ATYP_UNSUPPORTED);
        return -1;
    }
    uint16_t port = ((uint16_t)port_be[0] << 8) | port_be[1];
    dst.sin_port = htons(port);

    if (ip_blocked(ntohl(dst.sin_addr.s_addr)) || !port_allowed(port)) {
        bridge_socks_count(0, true, false);
        reply(c, REP_NOT_ALLOWED);
        return -1;
    }

    int out = connect_with_timeout(&dst);
    if (out < 0) {
        reply(c, errno == ECONNREFUSED ? REP_REFUSED : REP_HOST_UNREACH);
        return -1;
    }
    reply(c, REP_OK);
    return out;
}

static void session_task(void *arg)
{
    int c = (int)(intptr_t)arg;
    bridge_socks_count(1, false, true);
    int one = 1;
    setsockopt(c, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    set_timeout(c, HANDSHAKE_TIMEOUT_S);
    int out = handshake(c);
    if (out >= 0) {
        /* Reads only happen when select() says so; the timeout avoids hanging while
         * writing to a side that stopped reading. */
        set_timeout(c, 30);
        set_timeout(out, 30);
        relay(c, out);
        close(out);
    }
    shutdown(c, SHUT_RDWR);
    close(c);
    bridge_socks_count(-1, false, false);
    xSemaphoreGive(s_slots);
    vTaskDelete(NULL);
}

/* ---------- listener ---------- */

static void listen_task(void *arg)
{
    for (;;) {
        int ls = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (ls < 0) {
            vTaskDelay(pdMS_TO_TICKS(2000));
            continue;
        }
        int one = 1;
        setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
        struct sockaddr_in addr = {
            .sin_family = AF_INET,
            .sin_port = htons(CONFIG_SOCKS_PORT),
            .sin_addr = s_listen_ip,
        };
        if (bind(ls, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(ls, 4) != 0) {
            close(ls);
            vTaskDelay(pdMS_TO_TICKS(2000));
            continue;
        }
        ESP_LOGI(TAG, "SOCKS5 listening on %s:%d", inet_ntoa(s_listen_ip), CONFIG_SOCKS_PORT);

        for (;;) {
            struct sockaddr_in peer;
            socklen_t plen = sizeof(peer);
            int c = accept(ls, (struct sockaddr *)&peer, &plen);
            if (c < 0) {
                break; /* recreate the listening socket */
            }
            if (peer.sin_addr.s_addr != s_peer_ip.s_addr) {
                /* Only the server, from inside the tunnel */
                bridge_socks_count(0, true, false);
                close(c);
                continue;
            }
            if (xSemaphoreTake(s_slots, 0) != pdTRUE) {
                bridge_socks_count(0, true, false);
                close(c); /* at capacity: the client sees an immediate failure */
                continue;
            }
            if (xTaskCreate(session_task, "socks_s", 5120, (void *)(intptr_t)c, 4, NULL) != pdPASS) {
                xSemaphoreGive(s_slots);
                bridge_socks_count(0, true, false);
                close(c);
            }
        }
        close(ls);
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}

void socks_start(const char *listen_ip, const char *allowed_peer_ip)
{
    if (inet_aton(listen_ip, &s_listen_ip) == 0 || inet_aton(allowed_peer_ip, &s_peer_ip) == 0) {
        ESP_LOGE(TAG, "Invalid tunnel IPs: SOCKS5 disabled");
        return;
    }
    s_slots = xSemaphoreCreateCounting(CONFIG_SOCKS_MAX_SESSIONS, CONFIG_SOCKS_MAX_SESSIONS);
    xTaskCreate(listen_task, "socks", 4096, NULL, 5, NULL);
}
