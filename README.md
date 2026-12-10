# esp32-wireguard-exit

**A residential exit node on a ~$10 ESP32-S3.** Plug the board into any USB charger at
a house, give it that house's WiFi, and your server can send traffic out through that
house's public IP: no ports opened, no router changes, works behind CGNAT.

```
your server ──socks5h://10.66.0.2:1080──▶ WireGuard tunnel (opened BY the board) ──▶ ESP32 ──▶ house WiFi ──▶ internet
```

The board dials a WireGuard tunnel **out** to your server and runs a small SOCKS5
server inside the tunnel. Because the board initiates the connection, it works on any
home network a phone would work on, including CGNAT (common on fiber and mobile ISPs).

Typical uses:

- use your home IP while travelling (streaming, banking, region-locked services);
- give a relative's house a small exit node instead of leaving a computer on;
- test how a service behaves from a residential connection in another region.

> **Only use it on networks you own or with the owner's explicit consent.** Everything
> sent through the board leaves with that network's public IP, and the owner is the one
> who answers for it.

## Features

- **WireGuard client** on ESP-IDF 5.4 (patched [`trombik/esp_wireguard`](https://github.com/trombik/esp_wireguard)),
  with persistent keepalive, SNTP time before the handshake, re-resolution of the
  endpoint name and full redials.
- **SOCKS5 server** (RFC 1928, `CONNECT`, remote DNS / `socks5h`) that only listens on
  the tunnel IP and only accepts the server's tunnel IP.
- **Never reaches the host network's LAN:** private, CGNAT, link-local and loopback
  destinations are refused, as is the uplink subnet itself. By default only ports
  80/443 are allowed.
- **Nothing coming through the tunnel is forwarded at IP level** (custom lwIP hook):
  the only way out is the SOCKS5.
- **Self-healing:** WiFi reconnects with backoff, the tunnel redials after 3 minutes
  without a session, the board restarts after 15 minutes of tunnel down or 30 minutes
  without WiFi, and a task watchdog catches hangs.
- **Secrets never shown:** WiFi password and keys are typed into a USB console that
  doesn't echo them. The WireGuard private key is **generated on the board** and never
  leaves it.
- **Status LED** (WS2812) and a console `status` command.
- **Optional travel router:** the board can also run its own WPA2/WPA3 access point
  with NAT to the uplink WiFi (off by default).

## Hardware

- **ESP32-S3** with PSRAM. Developed on an **ESP32-S3-N16R8** DevKitC-1 clone (16 MB
  flash, 8 MB octal PSRAM). Other S3 boards should work with `sdkconfig.defaults`
  adjusted.
- A USB-C **data** cable for setup, then any USB charger.
- 2.4 GHz WiFi with a normal password (WPA2/WPA3 Personal). Captive portals and
  WPA-Enterprise are not supported.

## Quick start

### 1. Install the firmware

**Easiest:** open the [browser installer](https://maxilpzz.github.io/esp32-wireguard-exit/)
in Chrome or Edge, connect the board and click *Install firmware*. Prebuilt images are
also attached to each [release](https://github.com/maxilpzz/esp32-wireguard-exit/releases)
(flash `esp32-wireguard-exit-esp32s3.bin` at offset `0x0`). Then open any serial
terminal on the board's port and continue with step 2.

**Or build it yourself.** Install [ESP-IDF v5.4.1](https://docs.espressif.com/projects/esp-idf/en/v5.4.1/esp32s3/get-started/index.html),
then:

```bash
. ~/esp/esp-idf/export.sh
```

```bash
idf.py build flash monitor -p /dev/cu.usbmodemXXXX
```

Use the board's native USB-C port (labelled **USB**). If flashing doesn't start: hold
**BOOT**, tap **RST**, release **BOOT** and retry. Exit the monitor with `Ctrl+]`.

To publish a new release, push a tag such as `v0.2.0`: the `release` workflow builds the
image, attaches it to the release and updates the installer page.

### 2. Connect the board to the WiFi

In the console (press Enter to see `wgexit>`):

```
uplink "Home WiFi"        # asks for the password without showing it
status
publicip                  # the public IP the board exits with
```

### 3. Set up the server

On any Linux host with a public IP (a small VPS is enough). First generate the board's
key, in the board console:

```
wg genkey                 # shows only the board's PUBLIC key
```

Then on the server:

```bash
sudo ./scripts/server-setup.sh <board public key>
```

It installs `wireguard-tools` if needed, creates the `wgexit` interface (`10.66.0.1`,
UDP 51820) with a single route to `10.66.0.2/32`, and prints the server's public key.
**Also allow UDP 51820 inbound in your cloud provider's firewall / security group.**
Details and the manual equivalent: [docs/server.md](docs/server.md).

Back on the board:

```
wg peer <server public key>
wg endpoint <server public IP or hostname>
wg apply                  # restarts the board
```

The LED turns solid green when WiFi and tunnel are up.

### 4. Use it

From the server:

```bash
curl --socks5-hostname 10.66.0.2:1080 https://api.ipify.org
```

prints the house's public IP. Point any SOCKS5-capable client (browser, `curl`,
`proxychains`, your own code) at `socks5h://10.66.0.2:1080`.

### Try it on your LAN first (optional)

Without a server, your own computer can play the server's role on the LAN:

```bash
./scripts/test-peer.sh up <board public key>
```

Then on the board `wg peer <printed key>`, `wg endpoint <printed LAN IP>`, `wg apply`,
and `./scripts/test-peer.sh check`. Remove it with `./scripts/test-peer.sh down`.

## Console reference

```
uplink "<network>"           uplink WiFi; asks for the password without showing it
uplink "<network>" --open    networks without a password
scan                         nearby networks
status                       WiFi, tunnel and SOCKS5 (never shows secrets)
publicip                     public IP of the uplink network

wg                           tunnel help
wg genkey [YES]              new board key; shows only the PUBLIC key
wg pubkey                    show the board's public key again
wg peer <public key>         the server's public key
wg endpoint <host> [port]    server IP or name (UDP, default 51820)
wg ip <board> <server>       tunnel IPs (default 10.66.0.2 and 10.66.0.1)
wg psk                       preshared key, not shown ('wg psk clear' removes it)
wg status                    what's missing, and the public keys
wg apply                     restart with the new configuration

ap "<name>"                  enable the board's own AP; password (12+) twice
ap off                       disable it
restart
erase YES                    erase ALL configuration, including the tunnel key
```

## LED

| Color | Meaning |
|---|---|
| Blue, slow blink | No uplink WiFi configured (`uplink`) |
| Amber, fast blink | Connecting to the uplink WiFi |
| Red, double flash | Wrong password or network not found (keeps retrying) |
| Cyan, blinking | WiFi up, tunnel down or connecting |
| Solid green | All good: WiFi and, if configured, tunnel |

If the LED stays dark, your board may have it on GPIO38: `idf.py menuconfig` →
*WiFi router* → LED GPIO.

## Performance

Throughput is modest: WireGuard's crypto runs in software and the radio shares airtime
between the uplink and the tunnel. Expect **a few Mbit/s at best** with good signal; with
a weak signal (around -85 dBm) it measured only 0.1–0.6 Mbit/s. Place the board close to
the router (`status` shows the signal in dBm). Fine for browsing, APIs and light
streaming; not for bulk downloads.

Up to 8 concurrent SOCKS5 connections by default (`menuconfig` → *Exit node*).

## Security

Read [SECURITY.md](SECURITY.md) for the full model. In short:

- The board opens no listening port on the house's network; the SOCKS5 exists only
  inside the tunnel and only for the server's tunnel IP. WireGuard authenticates it, so
  the SOCKS5 itself has no password.
- The server can't reach the house's devices through the board: private destinations
  are refused and tunnel traffic is never IP-forwarded.
- **NVS is not encrypted.** Whoever holds the board can read the WiFi password and the
  board's WireGuard private key from flash. If a board is lost: revoke its peer on the
  server and change the WiFi password. Flash encryption and secure boot are possible
  but burn eFuses (irreversible) and are not enabled here.

## Robustness

| Event | What the board does |
|---|---|
| WiFi drops | Reconnects with backoff (1 s, 2 s… 32 s) |
| No WiFi for 30 min | Restarts |
| No tunnel session for 3 min | Tears the tunnel down and redials, re-resolving the endpoint |
| Tunnel down for 15 min (WiFi up) | Restarts |
| Supervisor task hangs 30 s | Watchdog restarts the board |
| Power cut | Boots in ~2 s and reconnects on its own |

All timings are configurable in `idf.py menuconfig` → *Exit node*.

## Project layout

```
main/
  bridge.c        tunnel supervisor: state machine, SNTP, keys, redial/restart policy
  socks.c         SOCKS5 server with destination filtering
  router.c        WiFi uplink, optional AP + NAT, lwIP forwarding hook
  console_cmds.c  USB console commands (secret prompts without echo)
  config_store.c  NVS storage
  status_led.c    WS2812 status LED
components/esp_wireguard/   pinned, patched WireGuard (see PATCHES.md)
scripts/
  server-setup.sh   server side on any Linux VPS
  test-peer.sh      local test peer (macOS / Linux)
docs/server.md      manual server setup, revocation, troubleshooting
site/               browser installer (ESP Web Tools), deployed to GitHub Pages
```

## Credits and license

- WireGuard implementation: [`trombik/esp_wireguard`](https://github.com/trombik/esp_wireguard)
  (BSD-3-Clause), itself based on [wireguard-lwip](https://github.com/smartalock/wireguard-lwip).
  Local changes are documented in [components/esp_wireguard/PATCHES.md](components/esp_wireguard/PATCHES.md).
- Everything else: [PolyForm Noncommercial 1.0.0](LICENSE). Free for personal use,
  study, hobby projects and non-profit organizations; **commercial use is not allowed**
  without the author's written permission. Open an issue to ask.

"WireGuard" is a registered trademark of Jason A. Donenfeld. This project is not
affiliated with or endorsed by WireGuard.
