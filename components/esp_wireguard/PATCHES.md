# esp_wireguard (pinned, patched local copy)

Upstream: https://github.com/trombik/esp_wireguard, version 0.9.0 from the Espressif
component registry (commit 9217c5be0836e908005301ad2c2d42009e560c0e). BSD-3-Clause
license (see LICENSE). It is vendored and pinned here so it can be reviewed and
patched. `examples/`, `component.mk` and `CHECKSUMS.json` were removed.

Changes made for this project (in `src/esp_wireguard.c`, `src/wireguardif.c` and
`include/esp_wireguard.h`, marked `PATCH esp32-wireguard-exit`):

1. Removed an `ESP_LOGD` that printed the preshared key.
2. If the endpoint is already an IP address, `getaddrinfo()` is not called. This lets
   `esp_wireguard_connect()` run while holding the lwIP core lock without
   deadlocking (the firmware resolves the name beforehand, outside the lock).
3. New `peer_allowed_ip` / `peer_allowed_mask` fields: source IPs accepted from the
   peer. Upstream accepted anything (0.0.0.0/0); the firmware only accepts the
   server's tunnel IP (/32).
4. New `esp_wireguard_derive_public_key()`: derives the public key from the private
   one, so the board can generate its key pair without the private key ever leaving it.
5. **Bug fix**, `src/wireguardif.c`: on receive, upstream compared the decrypted
   packet's **destination** IP with the peer's allowed IPs. WireGuard's cryptokey
   routing requires checking the **source** IP. With 0.0.0.0/0 this went unnoticed;
   with a restricted allowed IP (point 3) every packet was dropped.
