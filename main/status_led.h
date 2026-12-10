#pragma once

typedef enum {
    LED_NEEDS_CONFIG, /* blue, slow blink: needs configuration */
    LED_CONNECTING,   /* amber, fast blink: connecting to the uplink WiFi */
    LED_CONNECTED,    /* solid green: WiFi OK and, if configured, tunnel OK */
    LED_TUNNEL_DOWN,  /* cyan, blinking: WiFi OK but the tunnel is down or connecting */
    LED_ERROR,        /* red, double flash: wrong password or network not found */
} led_state_t;

void status_led_init(void);
void status_led_set(led_state_t state);
