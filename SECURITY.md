# Security model

## What it protects

- **The house's network from the server.** The SOCKS5 refuses private (10/8,
  172.16/12, 192.168/16), CGNAT (100.64/10), loopback, link-local, multicast/reserved
  and benchmark ranges, plus the uplink subnet itself, so the server can't reach the
  house router, NAS, cameras or computers. By default only ports 80 and 443 are
  allowed. Traffic arriving through the tunnel is never IP-forwarded (lwIP
  `LWIP_HOOK_IP4_CANFORWARD` in `main/router.c`): the SOCKS5 is the only way out.
- **The board from the house's network.** The board opens no port on the house's
  network: no web UI, no SSH, no OTA. The SOCKS5 binds only to the tunnel IP and only
  accepts the server's tunnel IP.
- **The tunnel.** WireGuard authenticates both ends with their keys (and an optional
  preshared key). The board only accepts packets whose inner source is the server's
  tunnel IP (/32). This needed a fix in the vendored library, which checked the
  destination instead of the source: see `components/esp_wireguard/PATCHES.md`.
- **Secrets at the console.** Passwords and keys are read without echo, wiped from RAM
  after use, and never printed: `status` and `wg status` show public keys only. The
  board's private key is generated on the board. Debug logs are compiled out
  (`CONFIG_LOG_MAXIMUM_LEVEL_INFO`), and a library log line that printed the preshared
  key was removed.
- **The board's own AP**, if enabled, requires WPA2/WPA3 with a 12+ character password.
  Its clients can only reach the internet, not the uplink's LAN, unless
  `ROUTER_AP_ALLOW_PRIVATE` is turned on in `menuconfig`.

## What it doesn't protect

- **Physical access.** NVS is not encrypted: whoever holds the board can dump flash
  and read the uplink WiFi password and the board's WireGuard private key. Mitigation:
  revoke the board's peer on the server (see `docs/server.md`) and change the WiFi
  password. Flash encryption + secure boot would close this, but they burn eFuses
  (irreversible) and make reflashing over USB harder, so they are deliberately not
  enabled.
- **A compromised server.** Whoever controls the server can browse the web with the
  house's IP (that's the point of the device), but still can't reach the house's LAN.
- **Use of the house's IP.** Sites see the house's public IP. Rate limits, blocks or
  abuse reports land on that household. Only deploy it with the owner's consent.
- **SOCKS5 authentication.** There is none: access control is the WireGuard tunnel plus
  the source-IP check. Don't expose the SOCKS5 port beyond the tunnel.
- **IPv6.** Not supported; IPv6 SOCKS5 requests are refused.

## Reporting

Please report vulnerabilities privately through GitHub's
[security advisories](../../security/advisories/new) instead of a public issue.
